// Native 100% event-driven fwui Save/Load & Mission Replay/Checkpoints menu controller.
// Zero keyboard/gamepad polling: all Tab, Lock/Pin, Sort, Delete, and Mid-Mission Save actions
// arrive via native RAGE fwui ScriptEventOp -> UiEventMgr::Post (0x01B96760) or onUiRoute.
void (*frameFn)(), (*clearFn)(void *), (*populateFn)(void *), (*modeFn)(void *, unsigned),
    (*rowFn)(void *, void *);
void (*rowFillFn)(void *, unsigned, unsigned);
bool (*delLoadReqFn)(unsigned), (*delSaveReqFn)(unsigned);
bool (*delTaskFn)(void *);

// Directly inspects the UI app table at [base + 0x999abd8] (entries +0x20, u16 count +0x28, stride 0x10).
enum class PauseState { Unknown, Closed, Open };

PauseState uiAppState(unsigned hash) {
    auto mgr = get<void *>(base, 0x999abd8);
    if (!mgr)
        return PauseState::Unknown;
    auto entries = get<unsigned char *>(mgr, 0x20);
    unsigned count = get<unsigned short>(mgr, 0x28);
    if (!entries || count > 512)
        return PauseState::Unknown;
    for (unsigned i = 0; i < count; ++i) {
        unsigned h = get<unsigned>(entries, size_t(i) * 0x10);
        if (h != hash)
            continue;
        auto comp = get<unsigned char *>(entries, size_t(i) * 0x10 + 8);
        if (!comp)
            return PauseState::Unknown;
        unsigned char state = get<unsigned char>(comp, 0x3a);
        unsigned short flags16 = get<unsigned short>(comp, 0x38);
        unsigned flags32 = get<unsigned>(comp, 0x34);
        bool open = state == 2 && flags16 == 0 && ((flags32 & 2u) || !(flags32 & 1u));
        return open ? PauseState::Open : PauseState::Closed;
    }
    return PauseState::Unknown;
}

bool pauseMenuVisible() { return uiAppState(0x01c46ad2u) == PauseState::Open; }

// Synthetic UI row IDs inside SCRN_SaveLoadGame (0..15 remain reserved for vanilla SARC0000..SARC0015).
constexpr unsigned kSlotUiIdBase = 0x100u;        // 0x100..0x152 : 83 logical Saviour Schnapps slots
constexpr unsigned kUiIdSaveLiveCp = 0x200u;      // 0x200        : one-click Mid-Mission Checkpoint Save action
constexpr unsigned kUiIdLiveStatus = 0x201u;      // 0x201        : read-only Live Mission status banner
constexpr unsigned kCheckpointUiIdBase = 0x300u;  // 0x300..0x33F : CheckpointSave[0..63]
constexpr unsigned kReplayUiIdBase = 0x400u;      // 0x400..0xFFF : ReplayMissionEntry[m] * 32 + cpIdx (0..19)

inline bool isSlotUiId(unsigned uiId) { return uiId >= kSlotUiIdBase && uiId < kSlotUiIdBase + 83u; }
inline bool isCheckpointUiId(unsigned uiId) {
    return uiId >= kCheckpointUiIdBase && uiId < kCheckpointUiIdBase + unsigned(kMaxCheckpoints);
}
inline bool isReplayUiId(unsigned uiId) {
    return uiId >= kReplayUiIdBase &&
           uiId < kReplayUiIdBase + unsigned(kMaxReplayMissions) * 32u;
}
inline int replayMissionFromUiId(unsigned uiId) { return int((uiId - kReplayUiIdBase) / 32u); }
inline int replayCpFromUiId(unsigned uiId) { return int((uiId - kReplayUiIdBase) % 32u); }

void refreshSlotRow(void *row, int id, unsigned mode);
void refreshVanillaRow(void *row, unsigned slotId, unsigned mode);
void refreshCheckpointRow(void *row, int cpIdx);
void refreshReplayRow(void *row, int mIdx, int cpIdx);
void refreshLiveCpActionRow(void *row, bool actionRow);
void commitNativeUiNode(void *node);
void refreshEmptyTabBanner(void *menu, unsigned tab, unsigned mode, bool replayMode);
void syncNativeTabBar(unsigned tab, bool replayMode);
void clearNativeTabBar();

// Replay UI mode state (armed when Pause Menu's "Mission Replay & Checkpoints" fires SS_OPEN_REPLAY).
atomic<bool> replayUiArmed{false};
atomic<U> replayUiArmedAt{0};
bool replayUiMode = false;
bool sortAscending = false;

struct Tabs {
    void *menu = nullptr;
    void *clearedMenu = nullptr;
    U vt = 0, list = 0, until = 0;
    U lastHighlightAt = 0;
    unsigned mode = 2;
    int focusedRow = -1;
    unsigned focusedUiId = 0;
    bool building = false;
    bool needInitialRebuild = false;
    bool pauseSeenOpen = false;
    unsigned pauseClosedSamples = 0;
    atomic<bool> pendingRowRefresh{false};
    atomic<bool> pendingTabReload{false};

    bool live() {
        if (!menu || !vt || !list || mode > 1)
            return false;
        return get<U>(menu, 0) == vt && get<U>(menu, 0xd8) == list && get<unsigned>(menu, 0x208) == mode;
    }

    void close(const char *reason = nullptr) {
        bool wasOpen = menu != nullptr;
        menu = nullptr;
        focus = -1;
        focusedRow = -1;
        focusedUiId = 0;
        needInitialRebuild = false;
        pauseSeenOpen = false;
        pauseClosedSamples = 0;
        wantedTab = activeTab;
        if (wasOpen) {
            if (reason && (strcmp(reason, "pause-closed") == 0 || strcmp(reason, "clear") == 0))
                replayUiMode = false;
            if (reason && strcmp(reason, "pause-closed") == 0)
                clearNativeTabBar();
            if (reason)
                log(format("tab-close reason={} tab={} replay={}", reason, activeTab, replayUiMode ? 1 : 0));
        }
    }

    void watchPause() {
        if (!menu || building) {
            pauseSeenOpen = false;
            pauseClosedSamples = 0;
            return;
        }
        PauseState st = uiAppState(0x01c46ad2u);
        if (st == PauseState::Open) {
            pauseSeenOpen = true;
            pauseClosedSamples = 0;
            return;
        }
        if (st == PauseState::Closed && pauseSeenOpen && ++pauseClosedSamples >= 5)
            close("pause-closed");
    }

    void attach(void *m, const char *source = "unknown") {
        if (!m || building)
            return;
        unsigned mMode = get<unsigned>(m, 0x208);
        if (mMode > 1)
            return;
        if (clearedMenu == m)
            clearedMenu = nullptr;
        bool changed = (menu != m || mode != mMode);
        menu = m;
        mode = mMode;
        vt = get<U>(m, 0);
        list = get<U>(m, 0xd8);
        pauseSeenOpen = false;
        pauseClosedSamples = 0;
        if (changed) {
            // Check if Pause Menu's "Mission Replay & Checkpoints" armed Replay UI mode within the last 5 seconds.
            if (mMode == 1 && replayUiArmed.exchange(false, memory_order_acq_rel) &&
                now() - replayUiArmedAt.load(memory_order_acquire) < 5000) {
                replayUiMode = true;
                activeTab = 0; // Mid-Mission Checkpoints tab
            } else {
                replayUiMode = false;
                if (mode == 0)
                    activeTab = 1; // Save Game opens on Manual pool
                else if (activeTab >= 4)
                    activeTab = 0;
            }
            wantedTab = activeTab;
            log(format("tab-attach src={} mode={} tab={} replay={}", source, mode, activeTab, replayUiMode ? 1 : 0));
        }
    }

    void choose(int dir) {
        if (deleting >= 0 || !live() || building || writing || now() < until)
            return;
        unsigned prev = wantedTab;
        wantedTab = (wantedTab + 4u + unsigned(dir + 4)) % 4u;
        until = now() + 120;
        log(format("tab-choose dir={} mode={} replay={} {}->{}", dir, mode, replayUiMode ? 1 : 0, prev, wantedTab));
    }

    void refreshFocusedRow() {
        if (!live() || focusedRow < 0)
            return;
        unsigned count = get<unsigned>(menu, 0xf4);
        if (unsigned(focusedRow) >= count || count > 256)
            return;
        auto rows = get<void *>(menu, 0xf8);
        auto item = get<void *>(rows, size_t(focusedRow) * 8);
        if (!item)
            return;
        unsigned uiId = get<unsigned>(item, 0x30);
        if (isSlotUiId(uiId)) {
            refreshSlotRow(item, int(uiId - kSlotUiIdBase), mode);
            commitNativeUiNode(item);
            highlight(menu, unsigned(focusedRow));
        } else if (isCheckpointUiId(uiId)) {
            refreshCheckpointRow(item, int(uiId - kCheckpointUiIdBase));
            commitNativeUiNode(item);
            highlight(menu, unsigned(focusedRow));
        } else if (isReplayUiId(uiId)) {
            refreshReplayRow(item, replayMissionFromUiId(uiId), replayCpFromUiId(uiId));
            commitNativeUiNode(item);
            highlight(menu, unsigned(focusedRow));
        }
    }

    bool rebuild() {
        if (!live() || !db)
            return false;
        auto binding = entry<void *(*)()>(0x2397d90)();
        if (!binding)
            return false;
        auto createRow = entry<void *(*)(void *, unsigned)>(0x2397db0);

        unsigned vanillaIds[16];
        fill(begin(vanillaIds), end(vanillaIds), UINT_MAX);
        entry<void (*)(unsigned *, unsigned)>(0x289ce60)(vanillaIds, 16);
        unsigned vanillaMask = 0;
        for (unsigned id : vanillaIds)
            if (id <= 15)
                vanillaMask |= (1u << id);

        building = true;
        focus = -1;
        focusedRow = -1;
        focusedUiId = 0;
        clearFn(menu);

        auto addSlotRow = [&](int logicalId) {
            if (void *r = createRow(menu, kSlotUiIdBase + unsigned(logicalId))) {
                refreshSlotRow(r, logicalId, mode);
                commitNativeUiNode(r);
            }
        };
        auto addVanillaRow = [&](unsigned nativeId) {
            unsigned event[8]{};
            event[4] = nativeId;
            rowFn(menu, event);
        };
        auto addCheckpointRow = [&](int cpIdx) {
            if (void *r = createRow(menu, kCheckpointUiIdBase + unsigned(cpIdx))) {
                refreshCheckpointRow(r, cpIdx);
                commitNativeUiNode(r);
            }
        };
        auto addReplayRow = [&](int mIdx, int cpIdx) {
            unsigned uiId = kReplayUiIdBase + unsigned(mIdx) * 32u + unsigned(cpIdx);
            if (void *r = createRow(menu, uiId)) {
                refreshReplayRow(r, mIdx, cpIdx);
                commitNativeUiNode(r);
            }
        };
        auto addLiveActionRow = [&](bool actionRow) {
            if (void *r = createRow(menu, actionRow ? kUiIdSaveLiveCp : kUiIdLiveStatus)) {
                refreshLiveCpActionRow(r, actionRow);
                commitNativeUiNode(r);
            }
        };

        auto collectSlotsSorted = [&](int first, int count) {
            vector<int> out;
            out.reserve(size_t(count));
            for (int id = first; id < first + count; ++id)
                if (db->book.slots[id].seq != 0)
                    out.push_back(id);
            sort(out.begin(), out.end(), [&](int a, int b) {
                return sortAscending ? (db->book.slots[a].seq < db->book.slots[b].seq)
                                     : (db->book.slots[a].seq > db->book.slots[b].seq);
            });
            return out;
        };
        auto collectCheckpointsSorted = [&](bool pinnedOnly) {
            vector<int> out;
            for (int i = 0; i < kMaxCheckpoints; ++i) {
                const auto &c = db->book.checkpoints[i];
                if (c.seq && (!pinnedOnly || c.locked))
                    out.push_back(i);
            }
            sort(out.begin(), out.end(), [&](int a, int b) {
                return sortAscending ? (db->book.checkpoints[a].seq < db->book.checkpoints[b].seq)
                                     : (db->book.checkpoints[a].seq > db->book.checkpoints[b].seq);
            });
            return out;
        };
        auto collectReplaysSorted = [&](bool pinnedOnly) {
            vector<int> out;
            for (int i = 0; i < kMaxReplayMissions; ++i) {
                const auto &m = db->book.replays[i];
                if (m.missionScriptHash && m.cpCount > 0 && (!pinnedOnly || m.pinned))
                    out.push_back(i);
            }
            sort(out.begin(), out.end(), [&](int a, int b) {
                return sortAscending ? (db->book.replays[a].lastPlayedSeq < db->book.replays[b].lastPlayedSeq)
                                     : (db->book.replays[a].lastPlayedSeq > db->book.replays[b].lastPlayedSeq);
            });
            return out;
        };

        if (replayUiMode) {
            if (activeTab == 0) {
                // Tab 0: Mid-Mission Checkpoint Saves (plus live quick-save / status row so the screen never looks blank)
                auto cps = collectCheckpointsSorted(false);
                if (replay::live.active && replay::live.checkpointHash)
                    addLiveActionRow(true);
                else if (cps.empty())
                    addLiveActionRow(false);
                for (int idx : cps)
                    addCheckpointRow(idx);
            } else if (activeTab == 1) {
                // Tab 1: Discovered Missions & Playable Checkpoints (cap total rows <= 120 for smooth scrolling)
                unsigned added = 0;
                for (int mIdx : collectReplaysSorted(false)) {
                    const auto &m = db->book.replays[mIdx];
                    for (unsigned cp = 0; cp < m.cpCount && cp < kMaxReplayCheckpoints && added < 120; ++cp, ++added)
                        addReplayRow(mIdx, int(cp));
                }
            } else if (activeTab == 2) {
                // Tab 2: Live Active Mission + One-Click Mid-Mission Checkpoint Save
                addLiveActionRow(true);
                addLiveActionRow(false);
                if (replay::live.active && replay::live.scriptHash) {
                    for (int mIdx = 0; mIdx < kMaxReplayMissions; ++mIdx) {
                        const auto &m = db->book.replays[mIdx];
                        if (m.missionScriptHash == replay::live.scriptHash) {
                            for (unsigned cp = 0; cp < m.cpCount && cp < kMaxReplayCheckpoints; ++cp)
                                addReplayRow(mIdx, int(cp));
                            break;
                        }
                    }
                }
            } else if (activeTab == 3) {
                // Tab 3: Pinned / Favorited Checkpoints & Missions
                for (int idx : collectCheckpointsSorted(true))
                    addCheckpointRow(idx);
                unsigned added = 0;
                for (int mIdx : collectReplaysSorted(true)) {
                    const auto &m = db->book.replays[mIdx];
                    for (unsigned cp = 0; cp < m.cpCount && cp < kMaxReplayCheckpoints && added < 64; ++cp, ++added)
                        addReplayRow(mIdx, int(cp));
                }
            }
        } else {
            if (activeTab == 0) {
                for (int id : collectSlotsSorted(0, 32))
                    addSlotRow(id);
            } else if (activeTab == 1) {
                if (mode == 0) {
                    // When mid-mission in Save Game, show a top row for Mid-Mission Checkpoint Save!
                    if (replay::live.active && replay::live.checkpointHash)
                        addLiveActionRow(true);
                    for (int id = 32; id < 62; ++id)
                        addSlotRow(id);
                    for (unsigned nid : vanillaIds)
                        if (nid < 15)
                            addVanillaRow(nid);
                } else {
                    for (int id : collectSlotsSorted(32, 30))
                        addSlotRow(id);
                    for (unsigned nid : vanillaIds)
                        if (nid < 15)
                            addVanillaRow(nid);
                }
            } else if (activeTab == 2) {
                if (vanillaMask & 0x8000u)
                    addVanillaRow(15);
                for (int id : collectSlotsSorted(62, 20))
                    addSlotRow(id);
            } else if (activeTab == 3) {
                if (db->book.slots[82].seq != 0)
                    addSlotRow(82);
            }
        }

        unsigned tag = 0;
        entry<void (*)(unsigned *)>(0x14f55e0)(&tag);
        entry<void (*)(void *, void *, unsigned *, unsigned)>(0x1517f60)(binding, static_cast<char *>(menu) + 0xd8,
                                                                         &tag, 2);
        building = false;
        needInitialRebuild = false;

        syncNativeTabBar(activeTab, replayUiMode);

        unsigned n = get<unsigned>(menu, 0xf4);
        if (n > 0 && n <= 256) {
            highlight(menu, 0);
            focusedRow = 0;
            auto rows = get<void *>(menu, 0xf8);
            auto item0 = get<void *>(rows, 0);
            focusedUiId = item0 ? get<unsigned>(item0, 0x30) : 0u;
            focus = isSlotUiId(focusedUiId) ? int(focusedUiId - kSlotUiIdBase) : -1;
            lastHighlightAt = now();
        } else {
            refreshEmptyTabBanner(menu, activeTab, mode, replayUiMode);
        }
        log(format("tab-rebuild replay={} tab={} mode={} sortAsc={} rows={}", replayUiMode ? 1 : 0, activeTab, mode,
                   sortAscending ? 1 : 0, n));
        return true;
    }

    void step() {
        watchPause();
        if (deleting >= 0 || !live() || building || writing)
            return;
        if (pendingRowRefresh.exchange(false, memory_order_acq_rel))
            refreshFocusedRow();

        bool forceReload = pendingTabReload.exchange(false, memory_order_acq_rel);
        bool initReady = needInitialRebuild && get<unsigned>(base, 0x78b4ac0) == 7 &&
                         get<unsigned>(base, 0x78ccaec) == 0;
        if (wantedTab == activeTab && !forceReload && !initReady)
            return;

        activeTab = wantedTab % 4u;
        rebuild();
    }
} tabs;

void drainNativeToasts();
void pumpThumbUploads();

void onFrame() {
    frameFn();
    if (!ready)
        return;
    if (loadingScreenNow()) {
        lock_guard l(guard);
        loadingScreen = true;
        screenAt = now();
    }
    {
        unique_lock l(guard, try_to_lock);
        if (l)
            tabs.step();
    }
    pumpThumbUploads();
    drainNativeToasts();
}

void onClear(void *m) {
    lock_guard l(guard);
    if (!tabs.building) {
        tabs.clearedMenu = m;
        if (m == tabs.menu) {
            const bool manualConfirmed =
                activeIoConfirmPending || (activeIoConfirmedAt && now() - activeIoConfirmedAt < 15000);
            if (writing && writing->kind == Manual && !writing->opened && !writing->expected && !busy() &&
                !manualConfirmed)
                writing.reset();
            clearActiveIoIfIdle();
            tabs.close("clear");
        }
    }
    clearFn(m);
}

void onMode(void *m, unsigned v) {
    {
        lock_guard l(guard);
        if (m == tabs.menu && !tabs.building) {
            const bool manualConfirmed =
                activeIoConfirmPending || (activeIoConfirmedAt && now() - activeIoConfirmedAt < 15000);
            if (writing && writing->kind == Manual && !writing->opened && !writing->expected && !busy() &&
                !manualConfirmed)
                writing.reset();
            clearActiveIoIfIdle();
            tabs.close("mode");
        }
    }
    modeFn(m, v);
    if (ready && m && v <= 1) {
        lock_guard l(guard);
        if (!tabs.building) {
            tabs.attach(m, "mode");
            tabs.needInitialRebuild = true;
            syncNativeTabBar(activeTab, replayUiMode);
        }
    }
}

void onPopulate(void *m) {
    lock_guard l(guard);
    if (tabs.clearedMenu == m)
        tabs.clearedMenu = nullptr;
    populateFn(m);
    if (ready && !tabs.building) {
        clearActiveIoIfIdle();
        tabs.attach(m, "populate");
        tabs.rebuild();
    }
}

void onRow(void *m, void *event) {
    {
        lock_guard l(guard);
        if (tabs.clearedMenu == m)
            tabs.clearedMenu = nullptr;
    }
    rowFn(m, event);
    if (!ready || !m)
        return;
    lock_guard l(guard);
    if (!tabs.building) {
        if (!tabs.menu)
            tabs.attach(m, "row");
        tabs.needInitialRebuild = true;
    }
}

void onRowFill(void *row, unsigned slotId, unsigned mode) {
    rowFillFn(row, slotId, mode);
    if (!ready || !row)
        return;
    lock_guard l(guard);
    if (tabs.building && slotId <= 15)
        refreshVanillaRow(row, slotId, mode);
}

bool authorizeNativeDelete(unsigned slotId, bool fromLoad) {
    lock_guard l(guard);
    if (activeIoSlot < 0)
        return true; // Pure vanilla slot delete
    if (slotId != 0)
        return false;
    int id = activeIoSlot;
    if (id < 0 || id >= 83 || !db->matches(id) || db->book.slots[id].locked || db->book.isBaseSlotProtected(id) ||
        writing || tabs.building || deleting >= 0) {
        noticeLocalized("救世干酒 · 槽位已锁定、被任务中途存档引用、空槽或保存忙，无法删除",
                        "Saviour Schnapps - Slot is locked, referenced by a checkpoint, empty, or busy.");
        log(format("native delete blocked load={} proxy={} id={}", fromLoad, slotId, id));
        return false;
    }
    deleteTarget = id;
    deleteIntent = true;
    log(format("native delete authorized load={} proxy={} id={}", fromLoad, slotId, id));
    return true;
}

bool onDeleteLoadReq(unsigned slotId) {
    if (ready && !authorizeNativeDelete(slotId, true))
        return false;
    return delLoadReqFn(slotId);
}

bool onDeleteSaveReq(unsigned slotId) {
    if (ready && !authorizeNativeDelete(slotId, false))
        return false;
    return delSaveReqFn(slotId);
}

bool onDeleteTask(void *op) {
    if (ready && op)
        log("native delete task dispatched");
    return delTaskFn(op);
}
