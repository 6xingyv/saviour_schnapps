#pragma once
// Runtime live mission/checkpoint tracker, 0x2AF7/0x6894 GC splicer, Mid-Mission Checkpoint Save,
// and native two-mode Mission Replay (Standalone Replay vs Continue Story) for Saviour Schnapps.
// Included inside namespace ss from plugin.cpp (after store.hpp, native.hpp, checkpoint.hpp, vm_patch.hpp, mission_names.hpp).

namespace replay {

// Verified GTA VI build 1794606036 RVAs (all independently disassembled and verified against game_scarlett_master.exe).
constexpr unsigned kRvaCheckpointGlobal = 0x076D02ACu;
constexpr unsigned kRvaActiveCpSlotA = 0x07450D60u; // {u32 cpHash, u32 unk, u32 tick, char scene[0x74] @ +0x0C}
constexpr unsigned kRvaThreadTable = 0x09DF7858u;
constexpr unsigned kRvaThreadCount = 0x09DF7860u;
constexpr unsigned kRvaScriptStore = 0x09DD7BC8u;
constexpr unsigned kRvaActivityPool = 0x0A922EC8u;

constexpr unsigned kRvaGcPin = 0x05171EC0u;
constexpr unsigned kRvaGcUnpin = 0x05171EF0u;
constexpr unsigned kRvaGcCopy = 0x014A2400u;
constexpr unsigned kRvaWrapperType = 0x07EFFE70u;
constexpr unsigned kRvaWrapperVtable = 0x063AE580u;
constexpr unsigned kRvaArrayType = 0x0ABC4750u;
constexpr unsigned kRvaByteType = 0x0ABC40F0u;
constexpr unsigned kRvaTempRoots = 0x0ABC3B80u;
constexpr unsigned kRvaTempRootsEnd = 0x0ABC3CB0u;
constexpr unsigned kTempRootsStride = 0x30u;

constexpr unsigned kRvaUiEventMgrPtr = 0x078AEF38u;
constexpr unsigned kRvaUiEventMgrPost = 0x01B96760u;
constexpr unsigned kUiMsgAccepted = 0xB841988Cu;
constexpr unsigned kUiMsgSourceTag = 0x26D96F23u;
constexpr unsigned kChanProgressMenu = 0x14B6FFAAu; // joaat("progress_menu")

constexpr unsigned kRvaQueueDirectLoad = 0x0289CD50u;

enum class ReplayMode : unsigned { None = 0, Standalone = 1, ContinueStory = 2 };

struct LaunchArgs {
    uint32_t flags;
    uint32_t pad;
    uint64_t stackSize;
    uint64_t *payload;
    uint64_t count;
};

struct TriggerSample {
    U atMs = 0;
    float x = 0, y = 0, z = 0, heading = 0;
    bool valid = false;
};

struct LiveMissionState {
    unsigned scriptHash = 0;
    unsigned contentId = 0;
    unsigned threadId = 0;
    unsigned checkpointHash = 0;
    unsigned checkpointOrd = 0;
    unsigned lastActiveSlotATick = 0;
    bool active = false;
    bool hasTrigger = false;
    float tx = 0, ty = 0, tz = 0, th = 0;
    string missionName;
    string scene;
};

struct ArmedJump {
    bool active = false;
    ReplayMode mode = ReplayMode::None;
    unsigned missionScript = 0;
    unsigned missionContentId = 0;
    unsigned checkpointHash = 0;
    int baseSlotId = -1;
    U baseSlotSeq = 0;
    U armedAt = 0;
    bool baseLoadQueued = false;
    bool baseLoadConfirmed = false;
    bool baseLoadDone = false;
    bool replayPosted = false;
    bool gateOpen = false;
    bool spliced = false;
    unsigned splicedThreadId = 0;
    U splicedAt = 0;
    int pendingActivityHandle = 0;
    bool storyFlagsApplied = false;
};

inline atomic<bool> enabled{true};
inline atomic<int> lastLoadedBaseSlot{-1};
inline atomic<U> lastLoadedBaseSeq{0};
inline atomic<unsigned> lastMissionContentId{0};

inline mutex patchLock;
inline void *bridgeStubPage = nullptr;
inline uint32_t bridgeStubRva = 0;
inline bool revivalApplied = false;
inline bool revivalRefused = false;
inline U revivalRetryAt = 0;
inline vmpatch::ReplayPatchBundle patchBundle{};

inline LiveMissionState live;
inline ArmedJump armed;
inline TriggerSample freeroamRing[32]{};
inline unsigned freeroamRingPos = 0;
inline U lastRingSampleAt = 0;
inline unsigned staleFreeroamCp = 0;

// Hook originals
inline uint32_t (*launchByHashFn)(uint32_t, LaunchArgs *) = nullptr;
inline uint32_t (*threadStartFn)(uint32_t, LaunchArgs *) = nullptr;
inline Handler setCheckpointFn = nullptr;
inline Handler stageReportFn = nullptr;
inline Handler termThreadFn = nullptr;
inline Handler reqThreadExitFn = nullptr;

inline string resolveMissionLabel(unsigned scriptHash, unsigned contentId) {
    string_view nm = lookupMissionScriptName(scriptHash);
    if (!nm.empty())
        return string(nm);
    if (contentId)
        return format("{} {:08X}", useZhUi() ? "任务" : "Mission", contentId);
    return format("{} {:08X}", useZhUi() ? "脚本" : "Script", scriptHash);
}

inline void noteBaseSlotLoaded(int slotId, U seq) {
    if (slotId >= 0 && slotId < 83 && seq) {
        lastLoadedBaseSlot.store(slotId, memory_order_release);
        lastLoadedBaseSeq.store(seq, memory_order_release);
    }
}

inline void noteStoryNodeStarted(unsigned nodeId) {
    if (nodeId) {
        lastMissionContentId.store(nodeId, memory_order_release);
        lock_guard l(guard);
        if (live.active && !live.contentId)
            live.contentId = nodeId;
    }
}

// ---- Safe memory helpers for script store & GC wrapper ----
inline bool readSafe(uintptr_t addr, void *dst, size_t n) {
    if (!addr || !dst || !n)
        return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(addr), dst, n, &got) && got == n;
}

template <class T> inline bool readVal(uintptr_t addr, T &out) { return readSafe(addr, &out, sizeof(T)); }

inline bool writeCodeBytes(uintptr_t addr, const void *src, size_t n) {
    if (!addr || !src || !n)
        return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void *>(addr), n, PAGE_EXECUTE_READWRITE, &oldProt))
        return false;
    memcpy(reinterpret_cast<void *>(addr), src, n);
    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void *>(addr), n, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void *>(addr), n);
    return true;
}

// Locates encoded script bytecode in the resident ScriptStore (0x09DD7BC8) by program hash & expected size.
inline uintptr_t findResidentProgramCode(uint32_t programHash, uint32_t expectedSize) {
    if (!base)
        return 0;
    const uintptr_t store = uintptr_t(base) + kRvaScriptStore;
    uintptr_t slots = 0;
    uint32_t stride = 0, bucketCount = 0;
    uintptr_t rows = 0, buckets = 0;
    if (!readVal(store + 0x38, slots) || !readVal(store + 0x40, stride) || !slots || stride < 8 || stride > 256)
        return 0;
    if (!readVal(store + 0x80, rows) || !readVal(store + 0x90, buckets) || !readVal(store + 0x98, bucketCount) ||
        !rows || !buckets || !bucketCount || bucketCount > 65536)
        return 0;

    uint32_t idx = 0xFFFFFFFFu;
    const uint32_t bkt = programHash % bucketCount;
    if (!readVal(buckets + uintptr_t(bkt) * 4u, idx))
        return 0;

    for (unsigned step = 0; step < 64 && idx != 0xFFFFFFFFu; ++step) {
        uint32_t row[3]{};
        if (!readSafe(rows + uintptr_t(idx) * 12u, row, sizeof row))
            return 0;
        if (row[0] == programHash) {
            const uint32_t slotIdx = row[1] & 0x003FFFFFu;
            uintptr_t prog = 0;
            if (!readVal(slots + uintptr_t(slotIdx) * stride, prog) || !prog)
                return 0;
            uint32_t h = 0, sz = 0;
            uintptr_t code = 0;
            if (readVal(prog + 0x10, h) && h == programHash && readVal(prog + 0xE8, code) &&
                readVal(prog + 0xF8, sz) && code && sz == expectedSize)
                return code;
            return 0;
        }
        idx = row[2];
    }
    return 0;
}

inline bool isThreadAlive(uint32_t scriptHash, uint32_t tid) {
    if (!base || !scriptHash)
        return false;
    uintptr_t table = 0;
    uint16_t count = 0;
    if (!readVal(uintptr_t(base) + kRvaThreadTable, table) || !readVal(uintptr_t(base) + kRvaThreadCount, count) ||
        !table || count > 512)
        return false;
    for (uint16_t i = 0; i < count; ++i) {
        uintptr_t thr = 0;
        if (!readVal(table + uintptr_t(i) * 8u, thr) || !thr)
            continue;
        uint32_t h = 0, id = 0;
        uint8_t st = 4;
        if (readVal(thr + 0x2B8, h) && h == scriptHash && readVal(thr + 0x344, st) && st < 4) {
            if (!tid || (readVal(thr + 0x348, id) && id == tid))
                return true;
        }
    }
    return false;
}

// ---- GC Byte-Array Wrapper Read & Spliced Rewrite ----
inline bool readGcWrapperBytes(uintptr_t wrapper, vector<uint8_t> &outBytes) {
    outBytes.clear();
    if (!base || !wrapper)
        return false;
    uintptr_t wType = 0, wVt = 0, arr = 0;
    if (!readVal(wrapper + 0x00, wType) || !readVal(wrapper + 0x08, wVt) || !readVal(wrapper + 0x20, arr))
        return false;
    if (wType != uintptr_t(base) + kRvaWrapperType || wVt != uintptr_t(base) + kRvaWrapperVtable || !arr)
        return false;
    uintptr_t aType = 0, elemType = 0;
    uint32_t len = 0;
    if (!readVal(arr + 0x00, aType) || !readVal(arr + 0x20, elemType) || !readVal(arr + 0x08, len))
        return false;
    if (aType != uintptr_t(base) + kRvaArrayType || elemType != uintptr_t(base) + kRvaByteType)
        return false;
    if (len < envelope::kOffSlotTable || len > (2u << 20))
        return false;
    outBytes.resize(len);
    return readSafe(arr + 0x28, outBytes.data(), len);
}

inline uintptr_t resolvePinnedWrapper(int32_t pinIdx) {
    if (!base || pinIdx < 0)
        return 0;
    __try {
        // gs:[0x58] -> TLS array, +0x28 -> game TLS block -> +0x1458 -> temp-root table index.
        auto *tlsArray = reinterpret_cast<uintptr_t *>(__readgsqword(0x58));
        if (!tlsArray)
            return 0;
        uintptr_t tlsBlock = *reinterpret_cast<uintptr_t *>(reinterpret_cast<uint8_t *>(tlsArray) + 0x28);
        if (!tlsBlock)
            return 0;
        int32_t tblIdx = *reinterpret_cast<int32_t *>(tlsBlock + 0x1458);
        const int32_t maxTables = int32_t((kRvaTempRootsEnd - kRvaTempRoots) / kTempRootsStride);
        if (tblIdx < 0 || tblIdx >= maxTables)
            return 0;
        uintptr_t tbl = uintptr_t(base) + kRvaTempRoots + uintptr_t(tblIdx) * kTempRootsStride;
        int32_t cap = 0;
        uintptr_t slots = 0;
        if (!readVal(tbl + 0x04, cap) || !readVal(tbl + 0x08, slots) || !slots || pinIdx >= cap)
            return 0;
        uintptr_t obj = 0;
        return readVal(slots + uintptr_t(pinIdx) * 8u, obj) ? obj : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline int32_t gcPinRaw(uintptr_t wrapper) {
    __try {
        using PinFn = int32_t (*)(uintptr_t);
        return entry<PinFn>(kRvaGcPin)(wrapper);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

inline void gcUnpinRaw(int32_t pinIdx) {
    __try {
        using UnpinFn = void (*)(int32_t);
        entry<UnpinFn>(kRvaGcUnpin)(pinIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

inline bool gcCopyRaw(uintptr_t pinnedWrapper, const uint8_t *data, size_t len) {
    __try {
        using CopyFn = void (*)(uintptr_t, const uint8_t *, size_t);
        entry<CopyFn>(kRvaGcCopy)(pinnedWrapper + 0x10, data, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool rewriteGcWrapperRaw(uintptr_t wrapper, const vector<uint8_t> &expectedOrig,
                                const vector<uint8_t> &modified) {
    if (!base || !wrapper || modified.empty())
        return false;
    const int32_t pinIdx = gcPinRaw(wrapper);
    if (pinIdx < 0)
        return false;

    bool ok = false;
    uintptr_t pinned = resolvePinnedWrapper(pinIdx);
    vector<uint8_t> verify;
    if (pinned && readGcWrapperBytes(pinned, verify) && verify == expectedOrig) {
        if (gcCopyRaw(pinned, modified.data(), modified.size())) {
            pinned = resolvePinnedWrapper(pinIdx);
            if (pinned && readGcWrapperBytes(pinned, verify) && verify == modified) {
                ok = true;
            } else if (pinned) {
                gcCopyRaw(pinned, expectedOrig.data(), expectedOrig.size());
            }
        }
    }
    gcUnpinRaw(pinIdx);
    return ok;
}

// ---- Per-request Story Resume (Continue Story) toggle patching ----
inline bool writeToggleSite(uintptr_t code, const vmpatch::ToggleSite &s, const vector<uint8_t> &want,
                            const vector<uint8_t> &altAllowed) {
    if (!code || want.size() != s.vanilla.size() || altAllowed.size() != s.vanilla.size())
        return false;
    const size_t total = s.before.size() + s.vanilla.size() + s.after.size();
    vector<uint8_t> cur(total);
    if (!readSafe(code + s.offset - s.before.size(), cur.data(), total))
        return false;
    if (memcmp(cur.data(), s.before.data(), s.before.size()) != 0 ||
        memcmp(cur.data() + s.before.size() + s.vanilla.size(), s.after.data(), s.after.size()) != 0)
        return false;
    const uint8_t *mid = cur.data() + s.before.size();
    if (memcmp(mid, want.data(), want.size()) == 0)
        return true;
    if (memcmp(mid, altAllowed.data(), altAllowed.size()) != 0)
        return false;
    return writeCodeBytes(code + s.offset, want.data(), want.size());
}

inline int readActivityRecordState(int handle) {
    if (!base || handle <= 0)
        return -1;
    uintptr_t pool = 0;
    if (!readVal(uintptr_t(base) + kRvaActivityPool, pool) || !pool)
        return -1;
    uintptr_t records = 0;
    uint32_t stride = 0;
    if (!readVal(pool + 0x00, records) || !readVal(pool + 0x08, stride) || !records || stride < 8 || stride > 4096)
        return -1;
    const uint32_t idx = uint32_t(handle) >> 8;
    if (idx > 4096)
        return -1;
    int st = -1;
    return readVal(records + uintptr_t(idx) * stride, st) ? st : -1;
}

inline bool setContinueStoryFlags(bool enableStoryMode) {
    lock_guard pl(patchLock);
    const uintptr_t sh = findResidentProgramCode(vmpatch::kSharedScriptHash, vmpatch::kSharedCodeSize);
    const uintptr_t hub = findResidentProgramCode(vmpatch::kHubScriptHash, vmpatch::kHubCodeSize);
    if (!sh || !hub)
        return false;
    const auto op0 = vmpatch::encodeSingleOp(vmpatch::OpPush0);
    const auto op1 = vmpatch::encodeSingleOp(vmpatch::OpPush1);
    const auto op6 = vmpatch::encodeSingleOp(vmpatch::OpPush6);

    bool ok = true;
    ok &= writeToggleSite(sh, vmpatch::kSiteReplayFlag, enableStoryMode ? op0 : op1, enableStoryMode ? op1 : op0);
    ok &= writeToggleSite(sh, vmpatch::kSiteSandboxFlag, enableStoryMode ? op0 : op1, enableStoryMode ? op1 : op0);
    ok &= writeToggleSite(sh, vmpatch::kSiteGoalCtx, enableStoryMode ? op0 : op1, enableStoryMode ? op1 : op0);
    if (!enableStoryMode)
        writeToggleSite(hub, vmpatch::kSiteActivityStart, op1, op6);
    log(format("replay story-resume-flags={} ok={}", enableStoryMode ? 1 : 0, ok ? 1 : 0));
    return ok;
}

inline void setActivityStartEvent6(bool useEvent6) {
    lock_guard pl(patchLock);
    const uintptr_t hub = findResidentProgramCode(vmpatch::kHubScriptHash, vmpatch::kHubCodeSize);
    if (!hub)
        return;
    const auto op1 = vmpatch::encodeSingleOp(vmpatch::OpPush1);
    const auto op6 = vmpatch::encodeSingleOp(vmpatch::OpPush6);
    writeToggleSite(hub, vmpatch::kSiteActivityStart, useEvent6 ? op6 : op1, useEvent6 ? op1 : op6);
}

// ---- Native Bridge Handler invoked by revived 17CA1D94 Replay bytecode ----
inline void bridgeHandler(Ctx *c) {
    if (!c || !c->args || c->count < 2)
        return;
    const uint64_t value = c->args[0];
    const uint32_t tag = uint32_t(c->args[1]);
    uint64_t ret = 0;

    switch (tag) {
    case vmpatch::TagRequestSeen:
        log(format("replay-bridge request-seen contentId={:08x}", uint32_t(value)));
        break;
    case vmpatch::TagLookup:
        log(format("replay-bridge content-lookup found={}", value != 0 ? 1 : 0));
        break;
    case vmpatch::TagClassCreated:
        log(format("replay-bridge receiver-1182 created obj={:x}", value));
        break;
    case vmpatch::TagConfirm:
        log("replay-bridge confirm -> starting replay runner");
        break;
    case vmpatch::TagRunner:
        log(format("replay-bridge runner result={}", value));
        break;
    case vmpatch::TagActivity: {
        lock_guard l(guard);
        if (armed.active && armed.replayPosted) {
            armed.pendingActivityHandle = int(uint32_t(value));
            armed.gateOpen = true;
            if (armed.storyFlagsApplied) {
                // Request dictionary has been built & read; revert Continue Story flags back to vanilla immediately.
                armed.storyFlagsApplied = false;
                setContinueStoryFlags(false);
            }
            log(format("replay-bridge activity-registered handle={:x} mode={}", uint32_t(value), int(armed.mode)));
        }
        break;
    }
    case vmpatch::TagReady: {
        lock_guard l(guard);
        const bool match = armed.active && armed.mode == ReplayMode::Standalone && armed.pendingActivityHandle > 0 &&
                           int(uint32_t(value)) == armed.pendingActivityHandle;
        ret = match ? 1ULL : 0ULL;
        break;
    }
    case vmpatch::TagMissionIntro: {
        lock_guard l(guard);
        // Skip optional lead-in intro when launching an armed mission checkpoint directly.
        const bool skip = armed.active && armed.gateOpen && armed.missionScript != 0 &&
                          (uint32_t(value) == armed.missionScript || uint32_t(value) == armed.missionContentId);
        ret = skip ? 1ULL : 0ULL;
        break;
    }
    case vmpatch::TagPreflight:
        ret = value; // Pass preflight result unchanged.
        break;
    case vmpatch::TagAdopt: {
        lock_guard l(guard);
        if (armed.active && armed.mode == ReplayMode::ContinueStory && armed.replayPosted && value != 0) {
            const int h = int(uint32_t(value));
            const int st = readActivityRecordState(h);
            if (st == 6)
                setActivityStartEvent6(true);
            armed.pendingActivityHandle = h;
            ret = value;
            log(format("replay-bridge adopt existing story activity handle={:x} state={}", h, st));
        } else {
            ret = 0; // Vanilla behavior: return null when already open for non-ContinueStory requests.
        }
        break;
    }
    default:
        break;
    }

    if (c->result)
        *c->result = ret;
}

inline bool ensureBridgeStubAllocated() {
    if (bridgeStubPage && bridgeStubRva)
        return true;
    if (!base)
        return false;
    // VM call_native computes (base + uint32_t(rva)) at 0x03DE7411 -> stub must lie within [base, base + 4GB).
    const uintptr_t imgBase = uintptr_t(base);
    const uintptr_t startProbe = (imgBase + 0x0B080000ULL) & ~0xFFFFULL;
    const uintptr_t endProbe = imgBase + 0xF0000000ULL;
    void *page = nullptr;
    for (uintptr_t addr = startProbe; addr < endProbe; addr += 0x10000ULL) {
        page = VirtualAlloc(reinterpret_cast<void *>(addr), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (page)
            break;
    }
    if (!page)
        return false;

    // Emit: mov rax, imm64 (&bridgeHandler); jmp rax (12 bytes)
    uint8_t stub[16]{};
    stub[0] = 0x48;
    stub[1] = 0xB8;
    const uint64_t target = reinterpret_cast<uint64_t>(&bridgeHandler);
    memcpy(stub + 2, &target, 8);
    stub[10] = 0xFF;
    stub[11] = 0xE0;
    memcpy(page, stub, sizeof stub);
    FlushInstructionCache(GetCurrentProcess(), page, sizeof stub);

    bridgeStubPage = page;
    bridgeStubRva = uint32_t(uintptr_t(page) - imgBase);
    patchBundle = vmpatch::buildReplayRevivalPatch(bridgeStubRva);
    log(format("replay bridge stub allocated rva={:08x} bundleOk={} hubBlob={}", bridgeStubRva, patchBundle.ok,
               patchBundle.hubBlob.size()));
    return patchBundle.ok;
}

inline bool applyReplayRevivalPatch(const char *reason, bool force = false) {
    if (!enabled.load(memory_order_acquire) || !base)
        return false;
    lock_guard pl(patchLock);
    if (revivalRefused)
        return false;
    if (!force && revivalApplied)
        return true;
    if (!force && now() < revivalRetryAt)
        return false;
    revivalRetryAt = now() + 4000;

    if (!ensureBridgeStubAllocated() || !patchBundle.ok) {
        revivalRefused = true;
        return false;
    }

    const uintptr_t hubCode = findResidentProgramCode(vmpatch::kHubScriptHash, vmpatch::kHubCodeSize);
    const uintptr_t mainCode = findResidentProgramCode(vmpatch::kMainScriptHash, vmpatch::kMainCodeSize);
    if (!hubCode || !mainCode)
        return false;

    // Verify expected original bytes (or already-patched bytes) before writing anything.
    static constexpr uint8_t kMainOrig[7] = {0xB1, 0xB3, 0xE0, 0xEA, 0x64, 0xE5, 0xC1};
    uint8_t curMain[7]{};
    if (!readSafe(mainCode + vmpatch::kMainInitCallOff, curMain, 7))
        return false;
    const bool mainVanilla = memcmp(curMain, kMainOrig, 7) == 0;
    const bool mainPatched = memcmp(curMain, patchBundle.mainCall.data(), 7) == 0;
    if (!mainVanilla && !mainPatched) {
        revivalRefused = true;
        log("replay-patch refused: main call site mismatch");
        return false;
    }

    for (const auto &site : patchBundle.hubSites) {
        vector<uint8_t> cur(site.original.size());
        if (!readSafe(hubCode + site.offset, cur.data(), cur.size()))
            return false;
        if (cur != site.original && cur != site.replacement) {
            revivalRefused = true;
            log(format("replay-patch refused: hub site {:x} mismatch", site.offset));
            return false;
        }
    }

    // Apply all patches atomically (hub blob + delegate + activity sites + main call).
    bool ok = writeCodeBytes(hubCode + vmpatch::kHubBlobOff, patchBundle.hubBlob.data(), patchBundle.hubBlob.size());
    ok &= writeCodeBytes(hubCode + vmpatch::kHubDelegateOff, patchBundle.hubDelegate.data(),
                         patchBundle.hubDelegate.size());
    for (const auto &site : patchBundle.hubSites)
        ok &= writeCodeBytes(hubCode + site.offset, site.replacement.data(), site.replacement.size());
    ok &= writeCodeBytes(mainCode + vmpatch::kMainInitCallOff, patchBundle.mainCall.data(),
                         patchBundle.mainCall.size());

    revivalApplied = ok;
    log(format("replay-patch applied ({}) ok={} hub={:x} main={:x}", reason, ok ? 1 : 0, hubCode, mainCode));
    return ok;
}

// ---- Native UiEventMgr::Post helper to invoke revived progress_menu (0x14B6FFAA) ----
inline bool postReplayUiEvent(uint32_t missionContentId) {
    if (!base || !missionContentId)
        return false;
    __try {
        uintptr_t mgr = 0;
        if (!readVal(uintptr_t(base) + kRvaUiEventMgrPtr, mgr) || !mgr)
            return false;
        uint32_t msg[6]{kUiMsgAccepted, missionContentId, kUiMsgSourceTag, 0, 0, 0};
        using PostFn = void (*)(uintptr_t, uint32_t, const uint32_t *);
        entry<PostFn>(kRvaUiEventMgrPost)(mgr, kChanProgressMenu, msg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- Hooks: ScriptThreadStart (0x03DEC030), LaunchByHash (0x029DE990), Checkpoints, Terminate Veto ----
inline uint32_t onThreadStart(uint32_t scriptHash, LaunchArgs *args) {
    if (ready && scriptHash == vmpatch::kMainScriptHash) {
        {
            lock_guard l(guard);
            if (armed.active && armed.replayPosted)
                armed.gateOpen = true;
        }
        applyReplayRevivalPatch("main-thread-start", true);
    }
    return threadStartFn(scriptHash, args);
}

inline uint32_t onLaunchByHash(uint32_t scriptHash, LaunchArgs *args) {
    bool didSplice = false;
    uint32_t splicedCp = 0;
    bool isMissionEnvelope = false;
    uint32_t envelopeCp = 0;

    if (ready && scriptHash == vmpatch::kMainScriptHash) {
        {
            lock_guard l(guard);
            if (armed.active && armed.replayPosted)
                armed.gateOpen = true;
        }
        applyReplayRevivalPatch("main-launch-by-hash", true);
    }

    if (ready && args && args->count == 1 && args->payload) {
        uintptr_t wrapper = 0;
        vector<uint8_t> gcBytes;
        if (readVal(uintptr_t(args->payload), wrapper) && readGcWrapperBytes(wrapper, gcBytes)) {
            envelope::ParsedEnvelope parsed;
            if (envelope::parse2AF7(gcBytes.data(), gcBytes.size(), parsed)) {
                isMissionEnvelope = parsed.hasParentRpc && !parsed.hasTriggerArea;
                envelopeCp = parsed.existingCheckpoint;

                bool shouldSplice = false;
                uint32_t targetCp = 0;
                {
                    lock_guard l(guard);
                    if (armed.active && armed.missionScript == scriptHash && armed.checkpointHash != 0 &&
                        (armed.gateOpen || !armed.replayPosted)) {
                        shouldSplice = true;
                        targetCp = armed.checkpointHash;
                    }
                }
                if (shouldSplice) {
                    vector<uint8_t> modified;
                    envelope::SpliceMode sm = envelope::SpliceMode::Failed;
                    if (envelope::spliceCheckpoint2AF7(gcBytes.data(), gcBytes.size(), targetCp, modified, &sm) &&
                        rewriteGcWrapperRaw(wrapper, gcBytes, modified)) {
                        didSplice = true;
                        splicedCp = targetCp;
                        log(format("2af7-splice script={:08x} cp={:08x} mode={} len={}->{}", scriptHash, targetCp,
                                   int(sm), gcBytes.size(), modified.size()));
                    } else {
                        log(format("2af7-splice FAILED script={:08x} cp={:08x}", scriptHash, targetCp));
                    }
                }
            }
        }
    }

    const uint32_t tid = launchByHashFn(scriptHash, args);

    if (ready && tid && (isMissionEnvelope || didSplice)) {
        lock_guard l(guard);
        live.scriptHash = scriptHash;
        live.threadId = tid;
        live.active = true;
        live.missionName = resolveMissionLabel(scriptHash, lastMissionContentId.load(memory_order_acquire));
        live.contentId = lastMissionContentId.load(memory_order_acquire);
        live.checkpointHash = didSplice ? splicedCp : envelopeCp;
        live.checkpointOrd = didSplice ? 1u : 0u;
        live.scene.clear();

        // Snapshot pre-trigger freeroam coordinates (~1.5s prior) for future checkpoint records.
        live.hasTrigger = false;
        const U curT = now();
        for (unsigned k = 0; k < 32; ++k) {
            const auto &s = freeroamRing[(freeroamRingPos + 31u - k) % 32u];
            if (s.valid && curT - s.atMs >= 1000 && curT - s.atMs <= 9000) {
                live.hasTrigger = true;
                live.tx = s.x;
                live.ty = s.y;
                live.tz = s.z;
                live.th = s.heading;
                break;
            }
        }

        if (didSplice) {
            armed.spliced = true;
            armed.splicedThreadId = tid;
            armed.splicedAt = curT;
            armed.gateOpen = false;
            armed.active = false;
            noticeLocalized(format("救世干酒 · 已从检查点 {:08X} 启动 {}", splicedCp, live.missionName),
                            format("Saviour Schnapps - Launched {} at CP {:08X}", live.missionName, splicedCp));
        }

        if (db) {
            int baseId = lastLoadedBaseSlot.load(memory_order_acquire);
            U baseSeq = lastLoadedBaseSeq.load(memory_order_acquire);
            db->recordReplayCheckpoint(scriptHash, live.contentId, live.checkpointHash, live.missionName, live.scene,
                                       baseId, baseSeq, false);
        }
        log(format("mission-launch script={:08x} ({}) tid={} content={:08x} cp={:08x} spliced={}", scriptHash,
                   live.missionName, tid, live.contentId, live.checkpointHash, didSplice ? 1 : 0));
    }

    return tid;
}

// Native hook on _0x9E1672BF38BA217A (0x03E82630): invoked by both universal mission controllers when entering a checkpoint.
inline void onSetCheckpoint(Ctx *c) {
    setCheckpointFn(c);
    if (!normal(c, 2))
        return;
    const uint32_t cpHash = uint32_t(c->args[0]);
    if (!cpHash)
        return;
    const uint32_t scriptHash = call(0x445e0b0).lo();
    const uint32_t tid = call(0x4468ff0).lo();
    if (!scriptHash || scriptHash == vmpatch::kMainScriptHash || scriptHash == vmpatch::kHubScriptHash ||
        scriptHash == vmpatch::kSharedScriptHash)
        return;

    lock_guard l(guard);
    if (!live.active || live.scriptHash != scriptHash) {
        live.scriptHash = scriptHash;
        live.threadId = tid;
        live.active = true;
        live.missionName = resolveMissionLabel(scriptHash, lastMissionContentId.load(memory_order_acquire));
        if (!live.contentId)
            live.contentId = lastMissionContentId.load(memory_order_acquire);
        live.checkpointOrd = 0;
    }
    if (live.checkpointHash != cpHash) {
        live.checkpointHash = cpHash;
        ++live.checkpointOrd;
        // Refresh scene string from engine telemetry slot A if available.
        char sceneBuf[0x75]{};
        if (readSafe(uintptr_t(base) + kRvaActiveCpSlotA + 0x0C, sceneBuf, 0x74)) {
            sceneBuf[0x74] = 0;
            if (sceneBuf[0] >= 0x20 && sceneBuf[0] < 0x7F)
                live.scene = sceneBuf;
        }
        if (db) {
            int baseId = lastLoadedBaseSlot.load(memory_order_acquire);
            U baseSeq = lastLoadedBaseSeq.load(memory_order_acquire);
            db->recordReplayCheckpoint(scriptHash, live.contentId, cpHash, live.missionName, live.scene, baseId,
                                       baseSeq, false);
        }
        log(format("checkpoint-enter script={:08x} ({}) cp={:08x} ord={} scene={}", scriptHash, live.missionName,
                   cpHash, live.checkpointOrd, live.scene));
    }
}

// Native hook on _0xE16D7CEF323886E4 (0x044BDFC0): secondary stage completion observer.
inline void onStageReport(Ctx *c) {
    stageReportFn(c);
    if (!normal(c) || c->count < 4 || !c->args)
        return;
    constexpr uint32_t kHashStage = 0xB646BEA1u; // joaat("Stage")
    if (uint32_t(c->args[0]) != kHashStage)
        return;
    const uint32_t cpHash = uint32_t(c->args[2]);
    if (!cpHash)
        return;
    const uint32_t scriptHash = call(0x445e0b0).lo();
    if (!scriptHash)
        return;
    lock_guard l(guard);
    if (live.active && live.scriptHash == scriptHash && !live.checkpointHash) {
        live.checkpointHash = cpHash;
        if (db)
            db->recordReplayCheckpoint(scriptHash, live.contentId, cpHash, live.missionName, live.scene,
                                       lastLoadedBaseSlot.load(memory_order_acquire),
                                       lastLoadedBaseSeq.load(memory_order_acquire), false);
    }
}

// Veto hub proximity kills strictly for our freshly-spliced mission thread during checkpoint teleport settle (15s).
inline bool shouldVetoKill(uint32_t targetTid) {
    if (!targetTid)
        return false;
    lock_guard l(guard);
    if (!armed.spliced || !armed.splicedThreadId || targetTid != armed.splicedThreadId)
        return false;
    if (now() - armed.splicedAt > 15000) {
        armed.splicedThreadId = 0;
        return false;
    }
    const uint32_t callerTid = call(0x4468ff0).lo();
    // Never block the mission thread from terminating itself.
    return callerTid != 0 && callerTid != targetTid;
}

inline void onTerminateThread(Ctx *c) {
    if (normal(c, 1) && shouldVetoKill(uint32_t(c->args[0]))) {
        log(format("replay vetoed TERMINATE_THREAD tid={}", uint32_t(c->args[0])));
        return;
    }
    termThreadFn(c);
}

inline void onRequestThreadExit(Ctx *c) {
    if (normal(c, 1) && shouldVetoKill(uint32_t(c->args[0]))) {
        log(format("replay vetoed _REQUEST_THREAD_EXIT tid={}", uint32_t(c->args[0])));
        return;
    }
    reqThreadExitFn(c);
}

// ---- Mid-Mission Checkpoint Save (called from UI thread or script thread) ----
inline bool saveMidMissionCheckpoint() {
    lock_guard l(guard);
    if (!db)
        return false;
    if (!live.active || !live.scriptHash || !live.checkpointHash) {
        noticeLocalized("救世干酒 · 当前未处于可记录检查点的任务中",
                        "Saviour Schnapps - No active mission checkpoint to save.");
        return false;
    }
    // Pick best valid base save slot: prefer last loaded/committed slot, else newest valid slot in the 83-slot book.
    int baseId = -1;
    int pref = lastLoadedBaseSlot.load(memory_order_acquire);
    if (pref >= 0 && pref < 83 && db->matches(pref))
        baseId = pref;
    if (baseId < 0) {
        // Prefer newest Story-start slot matching current contentId, then newest valid slot overall.
        U bestSeq = 0;
        for (int i = 0; i < 83; ++i) {
            const auto &e = db->book.slots[i];
            if (!e.seq || !db->matches(i))
                continue;
            const bool storyMatch = (i < 32 && live.contentId && e.missionNode == live.contentId);
            if (storyMatch && e.seq > bestSeq) {
                baseId = i;
                bestSeq = e.seq;
            }
        }
        if (baseId < 0) {
            for (int i = 0; i < 83; ++i) {
                const auto &e = db->book.slots[i];
                if (e.seq && db->matches(i) && e.seq > bestSeq) {
                    baseId = i;
                    bestSeq = e.seq;
                }
            }
        }
    }
    if (baseId < 0) {
        noticeLocalized("救世干酒 · 请先至少创建一个基础存档再保存任务中途检查点",
                        "Saviour Schnapps - Create at least one base save first.");
        return false;
    }

    const Entry &baseEntry = db->book.slots[baseId];
    CheckpointSave rec{};
    rec.timestamp = U(time(nullptr));
    rec.missionScriptHash = live.scriptHash;
    rec.missionContentId = live.contentId;
    rec.checkpointHash = live.checkpointHash;
    rec.checkpointOrd = live.checkpointOrd ? live.checkpointOrd : 1u;
    rec.baseSlotId = baseId;
    rec.baseSlotSeq = baseEntry.seq;
    rec.baseSlotHash = baseEntry.hash;
    rec.hasTrigger = live.hasTrigger ? 1u : 0u;
    rec.tx = live.tx;
    rec.ty = live.ty;
    rec.tz = live.tz;
    rec.th = live.th;
    if (baseEntry.pose.valid()) {
        rec.clockH = baseEntry.pose.h;
        rec.clockM = baseEntry.pose.m;
        rec.hp = baseEntry.pose.hp;
        rec.maxHp = baseEntry.pose.maxHp;
        rec.liveX = baseEntry.pose.x;
        rec.liveY = baseEntry.pose.y;
        rec.liveZ = baseEntry.pose.z;
    }
    copyStrField(rec.missionName, sizeof(rec.missionName), live.missionName);
    copyStrField(rec.cpLabel, sizeof(rec.cpLabel), format("#{} [{:08X}]", rec.checkpointOrd, rec.checkpointHash));
    copyStrField(rec.scene, sizeof(rec.scene), live.scene);

    U cpSeq = 0;
    int idx = db->recordCheckpoint(rec, &cpSeq);
    if (idx < 0) {
        noticeLocalized("救世干酒 · 任务中途检查点槽已满（请先删除或解锁旧记录）",
                        "Saviour Schnapps - Checkpoint save table full.");
        return false;
    }
    thumbs::onCheckpointSaved(idx, cpSeq);
    noticeLocalized(format("救世干酒 · 已保存中途检查点 {} (基础槽 #{:02})", live.missionName, baseId + 1),
                    format("Saviour Schnapps - Mid-mission CP saved: {} (Base #{:02})", live.missionName, baseId + 1));
    log(format("checkpoint-save idx={} seq={} mission={:08x} ({}) content={:08x} cp={:08x} base=#{:02}", idx, cpSeq,
               rec.missionScriptHash, rec.missionName, rec.missionContentId, rec.checkpointHash, baseId + 1));
    return true;
}

// ---- Request Two-Mode Mission Replay or Mid-Mission Checkpoint Restore ----
inline bool startReplayOrRestore(ReplayMode mode, unsigned missionScript, unsigned missionContentId,
                                 unsigned checkpointHash, int baseSlotId = -1, U baseSlotSeq = 0) {
    lock_guard l(guard);
    if (!enabled.load(memory_order_acquire) || !db) {
        noticeLocalized("救世干酒 · 任务重玩功能已在配置中关闭", "Saviour Schnapps - Mission Replay is disabled.");
        return false;
    }
    if (!missionScript || !checkpointHash) {
        noticeLocalized("救世干酒 · 缺少任务脚本或检查点哈希", "Saviour Schnapps - Missing mission/checkpoint hash.");
        return false;
    }
    if (!missionContentId) {
        // Look up cached contentId from replay catalog if available.
        for (const auto &r : db->book.replays) {
            if (r.missionScriptHash == missionScript && r.missionContentId) {
                missionContentId = r.missionContentId;
                break;
            }
        }
    }
    if (!missionContentId) {
        noticeLocalized("救世干酒 · 尚未捕获该任务的剧情节点 ID，请先触发一次该任务",
                        "Saviour Schnapps - Mission content ID not yet captured for this script.");
        return false;
    }

    if (mode == ReplayMode::ContinueStory && baseSlotId >= 0) {
        if (baseSlotId >= 83 || !db->matches(baseSlotId) ||
            (baseSlotSeq && db->book.slots[baseSlotId].seq != baseSlotSeq)) {
            noticeLocalized("救世干酒 · 关联的基础存档槽已变更或校验失败，无法继续主线",
                            "Saviour Schnapps - Linked base save slot is missing or changed.");
            return false;
        }
    }

    armed = {};
    armed.active = true;
    armed.mode = mode;
    armed.missionScript = missionScript;
    armed.missionContentId = missionContentId;
    armed.checkpointHash = checkpointHash;
    armed.baseSlotId = (mode == ReplayMode::ContinueStory) ? baseSlotId : -1;
    armed.baseSlotSeq = (mode == ReplayMode::ContinueStory) ? baseSlotSeq : 0;
    armed.armedAt = now();
    armed.baseLoadDone = (armed.baseSlotId < 0);

    const char *modeZh = (mode == ReplayMode::Standalone) ? "独立重玩" : "继续主线";
    const char *modeEn = (mode == ReplayMode::Standalone) ? "Standalone Replay" : "Continue Story";
    noticeLocalized(format("救世干酒 · 已准备{} {:08X} @ {:08X}", modeZh, missionScript, checkpointHash),
                    format("Saviour Schnapps - Armed {} {:08X} @ {:08X}", modeEn, missionScript, checkpointHash));
    log(format("replay-arm mode={} script={:08x} content={:08x} cp={:08x} baseSlot={}", int(mode), missionScript,
               missionContentId, checkpointHash, armed.baseSlotId));
    return true;
}

// ---- Per-tick Script Thread State Machine (called from tick() in plugin.cpp) ----
inline void tickScriptThread(Val ped) {
    if (!ready || !base)
        return;

    // 1. Lazily ensure native Mission Replay revival patch is in place once programs are resident.
    if (enabled.load(memory_order_acquire) && !revivalApplied && !revivalRefused)
        applyReplayRevivalPatch("script-tick", false);

    const U t = now();

    // 2. Poll live checkpoint globals & scrThread liveness.
    {
        lock_guard l(guard);
        if (live.active && !isThreadAlive(live.scriptHash, live.threadId)) {
            log(format("mission-ended script={:08x} ({}) tid={}", live.scriptHash, live.missionName, live.threadId));
            live.active = false;
            live.threadId = 0;
            staleFreeroamCp = live.checkpointHash;
        }

        uint32_t cpGlobal = 0, cpSlotA = 0, tickSlotA = 0;
        readVal(uintptr_t(base) + kRvaCheckpointGlobal, cpGlobal);
        readVal(uintptr_t(base) + kRvaActiveCpSlotA + 0x00, cpSlotA);
        readVal(uintptr_t(base) + kRvaActiveCpSlotA + 0x08, tickSlotA);

        if (!live.active) {
            if (cpGlobal)
                staleFreeroamCp = cpGlobal;
            // Sample freeroam trigger pose ring every 300ms.
            if (exists(ped) && t - lastRingSampleAt >= 300 && !loading.spawn && !loadingScreen) {
                lastRingSampleAt = t;
                auto pPos = call(0x3c09d00, {ped.a, ped.b, 1});
                float xyzBuf[3]{};
                memcpy(xyzBuf, &pPos, 12);
                float yaw = call(0x3c09ed0, {ped.a, ped.b}).real();
                if (isfinite(xyzBuf[0]) && isfinite(xyzBuf[1]) && (fabsf(xyzBuf[0]) + fabsf(xyzBuf[1]) > 1.0f)) {
                    freeroamRing[freeroamRingPos % 32u] = {t, xyzBuf[0], xyzBuf[1], xyzBuf[2], yaw, true};
                    ++freeroamRingPos;
                }
            }
        } else {
            const uint32_t candidate = (tickSlotA != live.lastActiveSlotATick && cpSlotA) ? cpSlotA
                                       : (cpGlobal && cpGlobal != staleFreeroamCp)       ? cpGlobal
                                                                                         : 0u;
            if (candidate && candidate != live.checkpointHash) {
                live.checkpointHash = candidate;
                live.lastActiveSlotATick = tickSlotA;
                ++live.checkpointOrd;
                char sceneBuf[0x75]{};
                if (readSafe(uintptr_t(base) + kRvaActiveCpSlotA + 0x0C, sceneBuf, 0x74)) {
                    sceneBuf[0x74] = 0;
                    if (sceneBuf[0] >= 0x20 && sceneBuf[0] < 0x7F)
                        live.scene = sceneBuf;
                }
                if (db)
                    db->recordReplayCheckpoint(live.scriptHash, live.contentId, candidate, live.missionName, live.scene,
                                               lastLoadedBaseSlot.load(memory_order_acquire),
                                               lastLoadedBaseSeq.load(memory_order_acquire), false);
                log(format("checkpoint-telemetry script={:08x} cp={:08x} ord={} scene={}", live.scriptHash, candidate,
                           live.checkpointOrd, live.scene));
            }
        }
    }

    // 3. Drive pending Replay / Mid-Mission Checkpoint Restore state machine.
    int queueBaseLoadSlot = -1;
    bool postNow = false;
    bool isContinueStory = false;
    uint32_t contentToPost = 0;
    {
        lock_guard l(guard);
        if (!armed.active)
            return;
        if (t - armed.armedAt > 120000) {
            if (armed.storyFlagsApplied) {
                armed.storyFlagsApplied = false;
                setContinueStoryFlags(false);
            }
            armed = {};
            noticeLocalized("救世干酒 · 任务检查点跳转超时，已取消",
                            "Saviour Schnapps - Mission checkpoint launch timed out.");
            log("replay-arm timed out");
            return;
        }

        // Phase 1: If loading a Mid-Mission Checkpoint Save, load its base save via proxy slot 0 first.
        if (!armed.baseLoadDone) {
            if (!armed.baseLoadQueued) {
                if (writing || deleting >= 0 || busy() || loadingScreen)
                    return;
                const int bid = armed.baseSlotId;
                if (bid < 0 || bid >= 83 || !db || !db->matches(bid)) {
                    armed = {};
                    return;
                }
                loading = {bid, db->book.slots[bid].pose, t};
                loading.serial = db->book.slots[bid].seq;
                activeIoSlot = bid;
                activeIoBank = db->book.slots[bid].bank;
                activeIoLegacyJ83 = db->book.slots[bid].legacyJ83 != 0;
                activeIoOccupied = true;
                activeIoAt = t;
                armed.baseLoadQueued = true;
                queueBaseLoadSlot = bid;
                log(format("replay-base-load queued baseSlot=#{:02} seq={}", bid + 1, loading.serial));
            } else {
                // Wait until base load has actually opened/spawned and settled cleanly into live gameplay.
                if (armed.baseLoadConfirmed && !loading.opened && !loading.spawn && !loading.selected &&
                    !loadingScreen && !busy() && t - armed.armedAt >= 2000 && call(0x4503310, {0}).lo() != 0 &&
                    !fadedOut()) {
                    armed.baseLoadDone = true;
                    log("replay-base-load settled -> proceeding to mission checkpoint launch");
                }
            }
        } else if (!armed.replayPosted) {
            // Phase 2: Post native Replay request to progress_menu (0x14B6FFAA).
            if (loadingScreen || busy() || fadedOut() || !call(0x4503310, {0}).lo())
                return;
            if (!applyReplayRevivalPatch("replay-dispatch", false)) {
                armed = {};
                noticeLocalized("救世干酒 · 原生重玩补丁未就绪，已取消",
                                "Saviour Schnapps - Native replay patch unavailable.");
                return;
            }
            isContinueStory = (armed.mode == ReplayMode::ContinueStory);
            if (isContinueStory) {
                if (!setContinueStoryFlags(true)) {
                    armed = {};
                    return;
                }
                armed.storyFlagsApplied = true;
            } else {
                setContinueStoryFlags(false);
            }
            armed.replayPosted = true;
            armed.gateOpen = false;
            contentToPost = armed.missionContentId;
            postNow = true;
        }
    }

    if (queueBaseLoadSlot >= 0) {
        // Invoke native QueueDirectLoad(0) on proxy slot 0 (Save/Load hooks route slot 0 -> activeIoSlot).
        entry<void (*)(int)>(kRvaQueueDirectLoad)(0);
        return;
    }
    if (postNow && contentToPost) {
        const bool ok = postReplayUiEvent(contentToPost);
        log(format("replay-post channel=0x14B6FFAA content={:08x} continueStory={} ok={}", contentToPost,
                   isContinueStory ? 1 : 0, ok ? 1 : 0));
        if (!ok) {
            lock_guard l(guard);
            if (armed.storyFlagsApplied) {
                armed.storyFlagsApplied = false;
                setContinueStoryFlags(false);
            }
            armed = {};
        }
    }
}

inline void onMissionCompleted(unsigned missionNode) {
    lock_guard l(guard);
    if (!db)
        return;
    if (live.active && live.scriptHash) {
        db->recordReplayCheckpoint(live.scriptHash, missionNode ? missionNode : live.contentId, live.checkpointHash,
                                   live.missionName, live.scene, lastLoadedBaseSlot.load(memory_order_acquire),
                                   lastLoadedBaseSeq.load(memory_order_acquire), true);
    } else if (missionNode) {
        for (auto &r : db->book.replays) {
            if (r.missionContentId == missionNode && r.missionScriptHash) {
                db->recordReplayCheckpoint(r.missionScriptHash, missionNode, 0, r.missionName, "",
                                           lastLoadedBaseSlot.load(memory_order_acquire),
                                           lastLoadedBaseSeq.load(memory_order_acquire), true);
                break;
            }
        }
    }
}

} // namespace replay
