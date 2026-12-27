// Real story-flow VM observer, mission outcome/attempt tracker, and verified sleep/wake chain.
// Revalidates cached VM objects after every possible GC. Read-only against VM memory.
#include "story_ids.hpp"

using Address = uintptr_t;
atomic<Address> sharedProgram{};
atomic<Address> storyController{};
Address (*initFn)(void *);

Address onInit(void *program) {
    auto result = initFn(program);
    if (get<unsigned>(program, 0x10) == 0x08d17348u)
        sharedProgram.store(Address(program), memory_order_release);
    return result;
}

template <class T = Address> T field(Address p, unsigned offset = 0) {
    return get<T>(reinterpret_cast<void *>(p), offset);
}
constexpr U typeMask = 0x00ffffffffffffffULL;
Address typeOfObj(Address object) { return object ? (field(object) & typeMask) : 0; }
Address record(Address program, unsigned id) {
    if (!program)
        return 0;
    Address table = field(program, 0x30);
    return table ? (table + Address(id) * 0x88ULL) : 0;
}

struct MissionAttempt {
    unsigned nodeId = 0;
    unsigned attemptSeq = 0;
    U guidLo = 0, guidHi = 0;
    Address deferred = 0;
    U eventKey = 0;
    bool listening = false;
    bool storyQueued = false;
    bool failed = false;
    bool cancelled = false;
    bool completed = false;
};

struct StoryState {
    atomic<Address> controller{0}, binder{0};
    Address context = 0;
    int ticking = -1;
    U retry = 0, binderRetry = 0;
    set<unsigned> finished;
    set<unsigned> prevAvailable;
    map<unsigned, unsigned> nodeAttemptCounter;
    map<unsigned, MissionAttempt> activeMissions;
    U fallbackAttemptCounter = 0;

    Address validateController(Address c, Address prog) {
        if (!c || !prog || typeOfObj(c) != record(prog, 17881) || typeOfObj(field(c, 8)) != record(prog, 3830))
            return 0;
        Address r = field(c, 16), s = typeOfObj(field(c, 32)), owner = field(s, 0x50);
        if (!s || !owner || field<unsigned>(owner, 16) != 0x17ca1d94u || s != record(owner, 3869) ||
            typeOfObj(r) != record(prog, 15749))
            return 0;
        Address ctx = field(r, 8);
        return typeOfObj(ctx) == record(prog, 19552) && typeOfObj(field(ctx, 16)) == record(prog, 14843) ? r : 0;
    }

    Address validateBinder(Address b, Address runner, Address prog) {
        if (!b || !runner || !prog || typeOfObj(b) != record(prog, 20563))
            return 0;
        if (field(b, 8) != runner)
            return 0;
        Address exec = field(b, 16);
        return exec && typeOfObj(exec) == record(prog, 12027) ? exec : 0;
    }

    template <class Pred> Address scanVmHeap(Address needle, Pred pred) {
        if (!needle)
            return 0;
        vector<U> chunk(65536);
        set<void *> seen;
        for (unsigned off : {0xabce1e8u, 0xabce178u}) {
            auto p = get<void *>(base, off);
            MEMORY_BASIC_INFORMATION m{};
            if (!p || !VirtualQuery(p, &m, sizeof m) || !seen.insert(m.AllocationBase).second)
                continue;
            auto begin = Address(m.AllocationBase);
            U limit = 512ULL << 20;
            for (Address q = begin;
                 limit && VirtualQuery(reinterpret_cast<void *>(q), &m, sizeof m) &&
                 Address(m.AllocationBase) == begin;
                 q += m.RegionSize) {
                if (m.State != MEM_COMMIT || m.Protect != PAGE_READWRITE)
                    continue;
                for (U pos = q; limit && pos < q + m.RegionSize;) {
                    auto size = min<U>({limit, q + m.RegionSize - pos, chunk.size() * 8});
                    if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(pos), chunk.data(), size,
                                          nullptr))
                        for (size_t j = 0; j < size / 8; ++j)
                            if ((chunk[j] & typeMask) == needle && pred(pos + j * 8))
                                return pos + j * 8;
                    pos += size;
                    limit -= size;
                }
            }
        }
        return 0;
    }

    Address locateController(Address prog) {
        if (!prog || field<unsigned>(prog, 16) != 0x08d17348u || !field(prog, 0x30))
            return 0;
        return scanVmHeap(record(prog, 17881), [&](Address cand) { return validateController(cand, prog) != 0; });
    }

    Address locateBinder(Address runner, Address prog) {
        if (!runner || !prog || field<unsigned>(prog, 16) != 0x08d17348u || !field(prog, 0x30))
            return 0;
        return scanVmHeap(record(prog, 20563),
                          [&](Address cand) { return validateBinder(cand, runner, prog) != 0; });
    }

    optional<set<unsigned>> nodes(Address ctx, unsigned offset) {
        auto d = field(ctx, offset), a = field(d, 16);
        unsigned n = field<unsigned>(d, 24), step = field<unsigned>(a, 16);
        if (!d || !a || n > 50000 || step < 16 || step > 64 || field<unsigned>(typeOfObj(d), 0x34) != 0x8000004au)
            return nullopt;
        vector<unsigned char> data(size_t(n) * step);
        if (n && !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(a + 40), data.data(), data.size(),
                                    nullptr))
            return nullopt;
        set<unsigned> result;
        for (unsigned j = 0; j < n; j++) {
            int key[3];
            memcpy(key, data.data() + size_t(j) * step, 12);
            if (key[0] >= 0 && binary_search(begin(storyIds), end(storyIds), unsigned(key[2])))
                result.insert(unsigned(key[2]));
        }
        if (field(d, 16) != a || field<unsigned>(d, 24) != n)
            return nullopt;
        return result;
    }

    struct BehaviourSnapshot {
        unsigned nodeId = 0;
        U guidLo = 0, guidHi = 0;
        Address deferred = 0;
        U storedResult = 0;
        bool listening = false;
    };

    // Reads Executor+0x28 Dictionary<int nodeId, {descriptor T15850, behaviour T4883}> safely.
    optional<vector<BehaviourSnapshot>> readBehaviours(Address exec) {
        Address d = field(exec, 0x28);
        if (!d || field<unsigned>(typeOfObj(d), 0x34) != 0x8000004au)
            return nullopt;
        Address arr = field(d, 16);
        unsigned n = field<unsigned>(d, 24);
        unsigned step = field<unsigned>(arr, 16);
        unsigned keyOff = field<unsigned char>(d, 0x29);
        unsigned valOff = field<unsigned short>(d, 0x2c);
        if (!arr || n > 4096 || step < 24 || step > 128 || keyOff + 4 > step || valOff + 16 > step)
            return nullopt;
        vector<unsigned char> raw(size_t(n) * step);
        if (n && !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(arr + 40), raw.data(), raw.size(),
                                    nullptr))
            return nullopt;
        vector<BehaviourSnapshot> out;
        for (unsigned j = 0; j < n; ++j) {
            const unsigned char *entry = raw.data() + size_t(j) * step;
            int hashCode = 0;
            memcpy(&hashCode, entry, 4);
            if (hashCode < 0)
                continue;
            unsigned nodeId = 0;
            memcpy(&nodeId, entry + keyOff, 4);
            if (!binary_search(begin(storyIds), end(storyIds), nodeId))
                continue;
            Address beh = 0;
            memcpy(&beh, entry + valOff + 8, 8);
            if (!beh)
                continue;
            Address behType = typeOfObj(beh);
            if (!behType || field<U>(behType, 0x10) != 0xC9B96DA99E566EC4ULL)
                continue;
            BehaviourSnapshot snap{};
            snap.nodeId = field<unsigned>(beh, 0x08);
            if (snap.nodeId != nodeId)
                continue;
            snap.deferred = field(beh, 0x10);
            snap.guidLo = field<U>(beh, 0x58);
            snap.guidHi = field<U>(beh, 0x60);
            snap.storedResult = field<U>(beh, 0x78);
            snap.listening = field<unsigned char>(beh, 0x7e) != 0;
            out.push_back(snap);
        }
        if (field(d, 16) != arr || field<unsigned>(d, 24) != n)
            return nullopt;
        return out;
    }

    U makeAttemptKey(unsigned nodeId, U guidLo, U guidHi, unsigned attemptSeq) {
        U data[4]{U(nodeId), guidLo, guidHi, U(attemptSeq) ^ 0x53544F5259000001ULL};
        return digest(data, sizeof data);
    }

    void resetForLoad() {
        activeMissions.clear();
        prevAvailable.clear();
        ticking = -1;
        context = 0;
    }

    void onMissionOutcome(unsigned missionId, U guidLo, U guidHi, unsigned outcome, unsigned firstTime) {
        constexpr unsigned kFailedHash = 0xFF6220A6u;
        constexpr unsigned kCancelledHash = 0xD56F86B2u;
        // Match active attempt by content GUID or missionId if present.
        unsigned matchedNode = 0;
        unsigned matchedAttempt = 0;
        for (auto &[nid, att] : activeMissions) {
            if ((guidLo || guidHi) && att.guidLo == guidLo && att.guidHi == guidHi) {
                matchedNode = nid;
                matchedAttempt = att.attemptSeq;
                break;
            }
        }
        if (outcome == kFailedHash) {
            if (matchedNode)
                activeMissions[matchedNode].failed = true;
            beginLoss(Loss::missionFail);
            settle = true;
            log(format("mission-event FAILED id={:08x} node={:08x} attempt={}", missionId, matchedNode,
                       matchedAttempt));
            return;
        }
        if (outcome == kCancelledHash) {
            if (matchedNode) {
                activeMissions[matchedNode].cancelled = true;
                U key = activeMissions[matchedNode].eventKey;
                erase_if(queue, [&](const Event &e) { return e.kind == Story && e.key == key; });
                activeMissions.erase(matchedNode);
            }
            log(format("mission-event CANCELLED id={:08x} node={:08x}", missionId, matchedNode));
            return;
        }
        // Genuine mission completion! Purge any deferred Story-start save for this attempt so it can never misfire post-mission.
        if (matchedNode) {
            U sKey = activeMissions[matchedNode].eventKey;
            erase_if(queue, [&](const Event &e) { return e.kind == Story && e.key == sKey; });
            activeMissions[matchedNode].completed = true;
        }
        replay::onMissionCompleted(matchedNode ? matchedNode : missionId);
        U keyData[4]{U(missionId), guidLo, guidHi, U(matchedAttempt) ^ 0x4155544F4D495353ULL};
        U eventKey = digest(keyData, sizeof keyData);
        if (loss == Loss::none && !failed) {
            request(Auto, eventKey, 0, matchedNode ? matchedNode : missionId, TriggerAutoMission,
                    format("{:08X}", missionId));
        }
        log(format("mission-event PASSED id={:08x} node={:08x} first={} outcome={:08x}", missionId, matchedNode,
                   firstTime, outcome));
    }

    void locateIfNeeded() {
        Address prog = sharedProgram.load(memory_order_acquire);
        if (!prog)
            return;
        Address ctl = controller.load(memory_order_acquire);
        Address r = validateController(ctl, prog);
        if (!r && now() >= retry) {
            retry = now() + 8000;
            Address found = locateController(prog);
            if (found && validateController(found, prog)) {
                controller.store(found, memory_order_release);
                storyController.store(found, memory_order_release);
                ctl = found;
                log("story runner located");
            }
            r = validateController(ctl, prog);
        }
        if (!r)
            return;
        Address bnd = binder.load(memory_order_acquire);
        Address exec = validateBinder(bnd, r, prog);
        if (!exec && now() >= binderRetry) {
            binderRetry = now() + 10000;
            Address foundB = locateBinder(r, prog);
            if (foundB && validateBinder(foundB, r, prog)) {
                binder.store(foundB, memory_order_release);
                log("story executor binder located");
            }
        }
    }

    // Fast synchronous observation using already-located VM pointers (no GC heap scan).
    // Safe to call directly on the script thread (onMissionFlag / onMission / tick) for Frame-0 story capture.
    // Returns true if a new Story attempt was queued on this call.
    bool observeFast() {
        Address prog = sharedProgram.load(memory_order_acquire);
        Address ctl = controller.load(memory_order_acquire);
        Address r = validateController(ctl, prog);
        if (!r || field<unsigned char>(ctl, 56))
            return false;
        Address exec = validateBinder(binder.load(memory_order_acquire), r, prog);
        Address ctx = field(r, 8);
        int flag = field<unsigned char>(r, 32);
        if (flag > 1)
            return false;
        auto result = nodes(ctx, 32), available = nodes(ctx, 24);
        if (!result || !available || validateController(ctl, prog) != r || field(r, 8) != ctx)
            return false;
        optional<vector<BehaviourSnapshot>> behaviours;
        if (exec)
            behaviours = readBehaviours(exec);

        bool queuedStory = false;
        lock_guard l(guard);
        if (context == ctx && ticking >= 0 && !loading.spawn && !loadingScreen) {
            // 1. Primary path: real Executor Behaviour tracking (supports non-linear, concurrent, repeatable, retry, cancel).
            if (behaviours) {
                set<unsigned> liveNodes;
                for (const auto &b : *behaviours) {
                    liveNodes.insert(b.nodeId);
                    auto it = activeMissions.find(b.nodeId);
                    const bool newAttempt =
                        it == activeMissions.end() ||
                        (b.listening && !b.storedResult &&
                         (it->second.deferred != b.deferred || it->second.guidLo != b.guidLo ||
                          it->second.guidHi != b.guidHi || it->second.failed || it->second.completed));
                    if (newAttempt && b.listening && !b.storedResult) {
                        unsigned seq = ++nodeAttemptCounter[b.nodeId];
                        MissionAttempt att{};
                        att.nodeId = b.nodeId;
                        att.attemptSeq = seq;
                        att.guidLo = b.guidLo;
                        att.guidHi = b.guidHi;
                        att.deferred = b.deferred;
                        att.eventKey = makeAttemptKey(b.nodeId, b.guidLo, b.guidHi, seq);
                        att.listening = true;
                        activeMissions[b.nodeId] = att;
                        replay::noteStoryNodeStarted(b.nodeId);
                        if (loss == Loss::none && !settle && !db->book.hasCommittedKey(0, 32, att.eventKey)) {
                            request(Story, att.eventKey, 0, b.nodeId, TriggerStoryStart,
                                    format("{:08X}#{}", b.nodeId, seq));
                            activeMissions[b.nodeId].storyQueued = true;
                            queuedStory = true;
                            log(format("story-attempt start node={:08x} attempt={} key={:016x} block={}", b.nodeId,
                                       seq, att.eventKey, get<unsigned char>(base, 0x98f84a8)));
                        }
                    } else if (it != activeMissions.end()) {
                        it->second.listening = b.listening;
                    }
                }
                // Detect cancelled / ended nodes leaving executor; purge any stale deferred Story saves.
                for (auto it = activeMissions.begin(); it != activeMissions.end();) {
                    if (!liveNodes.contains(it->first)) {
                        U key = it->second.eventKey;
                        erase_if(queue, [&](const Event &e) { return e.kind == Story && e.key == key; });
                        if (!it->second.completed && !result->contains(it->first)) {
                            log(format("story-attempt ended/cancelled node={:08x} attempt={}", it->first,
                                       it->second.attemptSeq));
                        }
                        it = activeMissions.erase(it);
                    } else {
                        ++it;
                    }
                }
            } else if (!flag && ticking == 1 && !available->empty()) {
                // Fallback when Binder has not yet been located on the GC heap: keyed by real available story node set.
                vector<unsigned> sortedNodes(available->begin(), available->end());
                U key = digest(sortedNodes.data(), sortedNodes.size() * sizeof(unsigned),
                               (++fallbackAttemptCounter) ^ 0x53544F5259464200ULL);
                if (loss == Loss::none && !settle && !db->book.hasCommittedKey(0, 32, key)) {
                    unsigned primaryNode = sortedNodes.front();
                    request(Story, key, 0, primaryNode, TriggerStoryStart,
                            format("{:08X}", primaryNode));
                    queuedStory = true;
                    log(format("story-runner-pause node={:08x} count={} key={:016x} block={}", primaryNode,
                               sortedNodes.size(), key, get<unsigned char>(base, 0x98f84a8)));
                }
            }

            // 2. Real runner resume & newly finished story nodes -> purge stale Story starts & queue Auto completion save.
            if (flag && !ticking) {
                erase_if(queue, [](const Event &e) { return e.kind == Story; });
                vector<unsigned> newlyFinished;
                for (unsigned id : *result)
                    if (!finished.contains(id))
                        newlyFinished.push_back(id);
                if (!newlyFinished.empty() && loss == Loss::none && !failed) {
                    replay::onMissionCompleted(newlyFinished.front());
                    U key = digest(newlyFinished.data(), newlyFinished.size() * sizeof(unsigned),
                                   0x46494E4953480001ULL);
                    if (!db->book.hasCommittedKey(62, 20, key)) {
                        request(Auto, key, 0, newlyFinished.front(), TriggerAutoMission,
                                format("{:08X}", newlyFinished.front()));
                    }
                }
                log(format("runner resumed newlyFinished={} loss={} failed={}", newlyFinished.size(), int(loss),
                           failed));
            }
        }
        context = ctx;
        ticking = flag;
        finished = std::move(*result);
        prevAvailable = std::move(*available);
        return queuedStory;
    }

    void observe() {
        locateIfNeeded();
        observeFast();
    }
} story;

// ---- Verified Sleep / Wake state machine (shared.cs:1525990-1526835, storyhubs.cs:36463-36491) ----
enum class SleepPhase { Idle, Sleeping, AwakeWaitingBedExit };
SleepPhase sleepPhase = SleepPhase::Idle;
int sleepSoundId = -1;
bool sleepWakeGoalCleared = false;
U sleepSessionSeq = 0;
U sleepWakeAt = 0;

Handler soundCreateFn, soundStopFn, deactivateGoalFn, scriptEventFn, bindingFn;

void commitSleepWakeAuto(const char *reason) {
    if (sleepPhase != SleepPhase::AwakeWaitingBedExit)
        return;
    sleepPhase = SleepPhase::Idle;
    sleepWakeAt = 0;
    if (loss == Loss::none && !failed) {
        U key = 0x534C454550000000ULL | sleepSessionSeq;
        request(Auto, key, 0, 0, TriggerAutoSleep, "");
        log(format("sleep-wake auto queued ({}) session={}", reason, sleepSessionSeq));
    }
}

void onSoundCreate(Ctx *c) {
    soundCreateFn(c);
    if (!normal(c) || !c->args || !c->result || !events)
        return;
    const unsigned hash = unsigned(c->args[0]);
    if (hash == 0x7D62031Eu || hash == 0x22507A5Au) {
        int sid = int(*c->result);
        if (sid >= 0) {
            lock_guard l(guard);
            sleepPhase = SleepPhase::Sleeping;
            sleepSoundId = sid;
            sleepWakeGoalCleared = false;
            ++sleepSessionSeq;
            log(format("sleep-start hash={:08x} soundId={} session={}", hash, sid, sleepSessionSeq));
        }
    }
}

void onDeactivateGoalContext(Ctx *c) {
    deactivateGoalFn(c);
    if (!normal(c) || !c->args || !events)
        return;
    const unsigned ctxHash = unsigned(c->args[0]);
    if (ctxHash == 0x56D88D2Eu || ctxHash == 0xE2B88C6Au || ctxHash == 0x95D37E3Du) {
        lock_guard l(guard);
        if (sleepPhase == SleepPhase::Sleeping) {
            sleepWakeGoalCleared = true;
            log(format("sleep-wake-goal cleared ctx={:08x} session={}", ctxHash, sleepSessionSeq));
        }
    }
}

void onSoundStop(Ctx *c) {
    soundStopFn(c);
    if (!normal(c) || !c->args || !events)
        return;
    const int sid = int(c->args[0]);
    lock_guard l(guard);
    if (sleepPhase == SleepPhase::Sleeping && sid >= 0 && sid == sleepSoundId) {
        if (sleepWakeGoalCleared && loss == Loss::none && !failed) {
            sleepPhase = SleepPhase::AwakeWaitingBedExit;
            sleepWakeAt = now();
            log(format("sleep-wake confirmed soundId={} session={} awaiting bed-exit event", sid, sleepSessionSeq));
        } else {
            // Stopped without func_4F6A80 wake context deactivation -> aborted sleep, do NOT save.
            sleepPhase = SleepPhase::Idle;
            sleepWakeAt = 0;
            log(format("sleep-aborted soundId={} wakeCleared={} session={}", sid, sleepWakeGoalCleared,
                       sleepSessionSeq));
        }
        sleepSoundId = -1;
        sleepWakeGoalCleared = false;
    }
}

// ---- Verified SCRIPT._SUBMIT_SCRIPT_EVENT (0x4465310) ----
void onScriptEvent(Ctx *c) {
    if (normal(c, 2) && events && c->args[0] && c->args[1]) {
        const Address payload = Address(c->args[0]);
        const Address typeObj = Address(c->args[1]);
        const U handle = field<U>(typeObj, 0x10);
        const Address typePtr = handle & ~7ULL;
        const U typeHash = (handle && (handle & 3u) != 1u && typePtr) ? field<U>(typePtr, 0x10) : 0;
        if (typeHash == 0x3DB29ABF7A2FA13AULL) {
            unsigned missionId = field<unsigned>(payload, 0x00);
            U guidLo = field<U>(payload, 0x04);
            U guidHi = field<U>(payload, 0x0c);
            unsigned outcome = field<unsigned>(payload, 0x14);
            unsigned firstTime = field<unsigned char>(payload, 0x18);
            lock_guard l(guard);
            story.onMissionOutcome(missionId, guidLo, guidHi, outcome, firstTime);
        } else if (typeHash == 0x41D94D32EDEC9BF7ULL) {
            unsigned a = field<unsigned>(payload, 0x00);
            unsigned b = field<unsigned>(payload, 0x04);
            if (a == 10u && b == 1u) {
                lock_guard l(guard);
                if (sleepPhase == SleepPhase::AwakeWaitingBedExit)
                    commitSleepWakeAuto("bed-exit-event");
            }
        }
    }
    scriptEventFn(c);
}

// ---- Verified UI result / settlement screen binding (0x44cd080, shared.func_2034A9) ----
void onBinding(Ctx *c) {
    static thread_local U title = 0;
    if (normal(c, 3)) {
        unsigned id = unsigned(c->args[0]);
        U p = c->args[2];
        if (id == 0x6667156du && title && p == title + 8) {
            auto rec = typeOfObj(title - 0x30), prog = field(rec, 0x50);
            if (field<unsigned>(prog, 16) == 0x08d17348u) {
                sharedProgram.store(prog, memory_order_release);
                unsigned why = field<unsigned>(title, 0x64);
                lock_guard l(guard);
                if (why == 1 || why == 2 || why == 5) {
                    settle = true;
                    beginLoss(why == 2 ? Loss::arrest : why == 1 ? Loss::death : Loss::missionFail);
                    log(format("negative result banner why={}", why));
                } else if (why != 0) {
                    settle = true;
                    log(format("settlement banner active why={}", why));
                }
            }
        }
        title = id == 0xf19be298u ? p : 0;
    }
    bindingFn(c);
}
