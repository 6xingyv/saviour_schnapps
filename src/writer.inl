// Provider-facing write routing & full save-queue task tracking.
// Only change the provider-facing container name inside onUpdate; the serialized payload keeps its SARC name.
Handler crossFn;
bool (*enqueueFn)(void *);
bool (*workerFn)(void *);
bool (*worker0BFn)(void *);
bool (*worker10Fn)(void *);
void (*saveSerializeFn)();
unsigned (*saveGateFn)(void *);
bool (*submitFn)(void *, const void *, void *, unsigned);
bool (*writeFn)(void *), (*pollFn)(void *, bool *);
int (*updateFn)(void *, const char *), (*blobFn)(void *, const char *, const void *, unsigned);

thread_local U workerToken = 0;
atomic<void *> crossOp{};
atomic<bool> worker10Busy{false};
atomic<U> queueSeenByKind[32]{};
atomic<U> queueSeenOther{0};

bool isKnownTaskKind(unsigned kind) {
    switch (kind) {
    case 0x00: case 0x01: case 0x02: case 0x03:
    case 0x0a: case 0x0b: case 0x0c: case 0x0f:
    case 0x10: case 0x11: case 0x14: case 0x15:
    case 0x16: case 0x17: case 0x18: case 0x19:
    case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        return true;
    default:
        return false;
    }
}

bool onEnqueue(void *job) {
    if (!ready || !job)
        return enqueueFn(job);
    const unsigned kind = get<unsigned>(job, 12);
    const U caller = U(_ReturnAddress()) - U(base);
    const U vtableAddr = get<U>(job, 0);
    const U table = vtableAddr >= U(base) ? vtableAddr - U(base) : 0;
    const U token = submitting;
    if (kind < 32)
        queueSeenByKind[kind].fetch_add(1, memory_order_relaxed);
    else
        queueSeenOther.fetch_add(1, memory_order_relaxed);

    if (kind == 0xc && token && caller == 0x28bb52c && table == 0x62fb500 &&
        get<void *>(base, 0x78b2680) == job) {
        lock_guard l(guard);
        if (writing && writing->token == token && !writing->job)
            writing->job = job;
    } else if (kind == 0xb && table == 0x62fbe90) {
        lock_guard l(guard);
        if (writing && writing->kind == Manual && !writing->job)
            writing->job = job;
    }
    const bool accepted = enqueueFn(job);
    if (kind == 0xc && token && !accepted) {
        lock_guard l(guard);
        if (writing && writing->token == token)
            writing->job = nullptr;
    }
    if (kind == 0x12 || !isKnownTaskKind(kind)) {
        U w = table ? get<U>(base, table + 8) - U(base) : 0;
        U c = table ? get<U>(base, table + 0x10) - U(base) : 0;
        U q = table ? get<U>(base, table + 0x18) - U(base) : 0;
        log(format("queue-special kind={:#x} token={} caller={:x} vtable={:x} worker={:x} cleanup={:x} query={:x} accepted={}",
                   kind, token, caller, table, w, c, q, accepted));
    } else {
        log(format("queue token={} kind={:#x} caller={:x} vtable={:x} accepted={}",
                   token, kind, caller, table, accepted));
    }
    return accepted;
}

bool onWorker(void *job) {
    U token = 0;
    if (ready && job) {
        lock_guard l(guard);
        if (writing && writing->job == job && !writing->workerDone)
            token = writing->token;
    }
    const U previous = exchange(workerToken, token);
    const bool done = workerFn(job);
    workerToken = previous;
    if (token && done) {
        lock_guard l(guard);
        if (writing && writing->token == token) {
            writing->workerDone = true;
            const unsigned workerResult = get<unsigned>(job, 0x18);
            // Worker finishing with +0x18==1 does NOT prove provider disk success;
            // only onPoll(state==5) + disk digest verification can commit.
            if (workerResult != 1 || !writing->opened)
                writing->completion = -1;
            log(format("worker0c token={} done=1 result={} opened={}", token, workerResult, writing->opened));
        }
    }
    return done;
}

bool onWorker0B(void *job) {
    U token = 0;
    if (ready && job) {
        lock_guard l(guard);
        if (writing && writing->kind == Manual && (!writing->job || writing->job == job) && !writing->workerDone) {
            writing->job = job;
            token = writing->token;
        }
    }
    const U previous = exchange(workerToken, token);
    const bool done = worker0BFn(job);
    workerToken = previous;
    if (token && done) {
        lock_guard l(guard);
        if (writing && writing->token == token) {
            writing->workerDone = true;
            if (!writing->opened)
                writing->completion = -1;
            log(format("worker0b token={} done=1 opened={}", token, writing->opened));
        }
    }
    return done;
}

// Hook on 0x289b6d0 (called exclusively by 0x289a590 case 11 right before 0x50f6bb0 dispatches save serialization).
// Runs synchronously on the main game thread for both Manual (0x0B) and Autosave (0x0C) transactions -> 0ms skew.
void onSaveSerialize() {
    if (ready && precise) {
        bool needCapture = false;
        bool captureThumb = false;
        bool hasFallback = false;
        bool fallbackFromCache = false;
        unsigned fallbackChar = 0;
        ExtPose fallbackExt{};
        U token = 0;
        {
            lock_guard l(guard);
            if (writing && !writing->opened &&
                (!workerToken || workerToken == writing->token)) {
                needCapture = true;
                captureThumb = (writing->kind != Manual);
                token = writing->token;
                if (writing->ext.partner.valid || writing->ext.vehicleCount) {
                    fallbackExt = writing->ext;
                    hasFallback = true;
                } else if (cachedExtAt) {
                    fallbackExt = cachedExt;
                    fallbackChar = cachedExtChar;
                    hasFallback = true;
                    fallbackFromCache = true;
                }
            }
        }
        if (needCapture) {
            if (captureThumb)
                thumbs::requestCaptureForWrite(token, true);
            Val p = player();
            Pose live = capture(p);
            if (live.valid()) {
                const bool useFallback =
                    hasFallback && (!fallbackFromCache || !fallbackChar || fallbackChar == live.character);
                ExtPose liveExt = captureExt(p, live, useFallback ? &fallbackExt : nullptr);
                lock_guard l(guard);
                if (writing && writing->token == token && !writing->opened) {
                    writing->pose = live;
                    writing->ext = liveExt;
                    log(format("serialize-capture token={} kind={} x={:.1f} y={:.1f} z={:.1f} hp={} bag={:x} partner={} vehs={}",
                               token, int(writing->kind), live.x, live.y, live.z, live.hp, liveExt.playerBagSlot,
                               liveExt.partner.valid, liveExt.vehicleCount));
                }
            }
        }
    }
    saveSerializeFn();
}

// Hook on 0x289c4f0: the sole reader of save-block byte [0x98f84a8] in the savegame engine (returns 2 when blocked).
// Observes save-block aborts deterministically without bypassing [0x98f84a8] (which protects non-protagonist ped swaps).
unsigned onSaveGate(void *gateObj) {
    const unsigned res = saveGateFn(gateObj);
    if (ready && res == 2 && get<unsigned char>(base, 0x98f84a8) != 0) {
        lock_guard l(guard);
        if (writing && !writing->opened && (!workerToken || workerToken == writing->token)) {
            writing->completion = -1;
            log(format("save-gate aborted by native save-block [0x98f84a8]=1 token={} kind={}",
                       writing->token, int(writing->kind)));
        }
    }
    return res;
}

bool onWorker10(void *job) {
    if (ready && job)
        worker10Busy.store(true, memory_order_release);
    const bool done = worker10Fn(job);
    if (ready && job && done) {
        worker10Busy.store(false, memory_order_release);
        log(format("worker10 done=1 state={} status={}", get<unsigned>(job, 0x10), get<unsigned>(job, 0x14)));
    }
    return done;
}

bool onSubmit(void *op, const void *descriptor, void *data, unsigned size) {
    if (!ready || !op || !descriptor || U(_ReturnAddress()) - U(base) != 0x289b903)
        return submitFn(op, descriptor, data, size);
    auto raw = get<array<char, 42>>(const_cast<void *>(descriptor), 0x128);
    raw.back() = 0;
    const int row = nativeRow(raw.data());
    U token = 0;
    {
        lock_guard l(guard);
        if (writing && !writing->opened && !writing->expected) {
            const bool manual = writing->kind == Manual && row == 0 && activeIoSlot == writing->id;
            const bool automatic = row == 15 && workerToken && workerToken == writing->token;
            if (manual || automatic) {
                if (writing->interrupted || (automatic && writing->kind != Exit && protectedAuto())) {
                    writing->completion = -1;
                    log(format("submit rejected token={} kind={} interrupted={} protected={}",
                               writing->token, int(writing->kind), writing->interrupted, protectedAuto()));
                    return false;
                }
                writing->expected = op;
                token = writing->token;
            }
        }
        if (!token && row == 0 && activeIoSlot >= 0) {
            log("submit blocked: unbound proxy manual row");
            return false;
        }
        if (!token && row == 15) {
            if (protectedAuto() || (writing && writing->kind != Native && writing->kind != Manual)) {
                log("submit blocked: native autosave during protected/unsafe state");
                return false;
            }
            // A native SARC0015 autosave without a matching onAuto caller may still be archived without a pose.
            if (!writing && deleting < 0) {
                try {
                    int id = db->book.next(62, 20);
                    if (id >= 0) {
                        start(Native, id, {}, 0, 0, TriggerAutoNative, "");
                        writing->expected = op;
                        token = writing->token;
                    }
                } catch (const exception &e) {
                    log(e.what());
                }
            }
        }
    }
    const bool started = submitFn(op, descriptor, data, size);
    if (!started && token) {
        lock_guard l(guard);
        if (writing && writing->token == token) {
            writing->completion = -1;
            log(format("submit sync failed token={}", token));
        }
    }
    return started;
}

struct Route {
    void *op;
    string name;
    U token = 0;
    U data = 0, header = 0;
};
thread_local Route *route = nullptr;

void onCross(Ctx *c) {
    crossFn(c);
    if (normal(c) && c->result)
        log(format("type10 cross-slot request accepted={}", *c->result));
}

int onUpdate(void *op, const char *name) {
    const bool prior = exchange(updateOpen, true);
    if (route && op == route->op)
        name = route->name.c_str();
    const int result = updateFn(op, name);
    updateOpen = prior;
    return result;
}

int onBlob(void *update, const char *key, const void *data, unsigned size) {
    if (route && key && data && size && size <= 32 * 1024 * 1024 &&
        get<void *>(route->op, 0xc8) == update) {
        if (!strcmp(key, "Save Game Data"))
            route->data = digest(data, size);
        else if (!strcmp(key, "Save Game Header") && size == 296)
            route->header = digest(data, size);
    }
    return blobFn(update, key, data, size);
}

bool onWrite(void *op) {
    if (!ready || !op)
        return writeFn(op);
    auto raw = get<array<char, 42>>(op, 0x3d8);
    raw.back() = 0;
    const string_view n(raw.data());
    if (n == "PlayerCrossSlot") {
        crossOp.store(op, memory_order_release);
        log("cross-slot write started");
    }
    const int row = nativeRow(n);
    if (row < 0)
        return writeFn(op);
    Route local{op, {}};
    {
        lock_guard l(guard);
        if (writing && !writing->opened && writing->expected == op &&
            (writing->kind == Manual ? (row == 0 && activeIoSlot == writing->id) : row == 15)) {
            local.name = writing->name();
            local.token = writing->token;
            writing->operation = op;
            writing->opened = true;
            log(format("write-begin token={} {} -> {}", writing->token, n, local.name));
        } else if (row == 0 && activeIoSlot >= 0) {
            // A stale/cancelled Saviour Schnapps manual selection must never fall through to a vanilla SARC0000 overwrite.
            log("rejected unbound SaviourSchnapps proxy write");
            return false;
        }
    }
    if (local.name.empty())
        return writeFn(op);
    auto prior = exchange(route, &local);
    const bool submitted = writeFn(op);
    route = prior;
    lock_guard l(guard);
    if (writing && writing->token == local.token && writing->operation == op) {
        writing->dataHash = local.data;
        writing->headerHash = local.header;
        if (!submitted || !local.data || !local.header) {
            writing->completion = -1;
            log(format("write-submit failed token={} submitted={} dataHash={} headerHash={}",
                       local.token, submitted, local.data != 0, local.header != 0));
        } else {
            log(format("write-submitted async token={} waiting terminal poll", local.token));
        }
    }
    return submitted;
}

bool onPoll(void *op, bool *success) {
    const bool terminal = pollFn(op, success);
    if (ready && terminal && success) {
        void *expected = op;
        if (crossOp.compare_exchange_strong(expected, nullptr))
            log(format("cross-slot terminal success={}", *success));
        lock_guard l(guard);
        if (writing && writing->operation == op && !writing->completion) {
            writing->completion = *success ? 1 : -1;
            log(format("write-terminal token={} completed=1 success={}", writing->token, *success));
        }
    }
    return terminal;
}
