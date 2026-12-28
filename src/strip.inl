// 100% Native Event-Driven fwui Integration for Saviour Schnapps (ZERO key/pad polling, ZERO GDI window):
// 1. Native game i18n lookup via text_of_label (0xb85cf0) + auto CJK/Latin font detection
// 2. Native RBF0 DOM injection (0x9df920) for BOTH SCRN_SaveLoadGame (4-tab rage__fwuiTabHeaderControl +
//    uiScreenHotkeyBehavior footer prompts) AND pause_menu_main (2 native rows: Mission Replay & Checkpoints + Save & Exit)
// 3. Native UiEventMgr::Post (0x01B96760) hook handling private channel SAVIOUR_SCHNAPPS:
//    Tab switching (LB/RB, Q/E), Lock/Favorite (Y/R), Sort flip (Tab/RS), Mid-Mission Save, Pause row actions
// 4. Native fullscreen Alerts (0x23598b0):
//    - Exit Save Alert (CriticalMessageBackground2 = 0x9E2894F1) with IB_CONFIRM / IB_CANCEL
//    - 3-Button Mission Replay / Mid-Mission Restore Alert (InformativeMessageBackground1 = 0x5F9E8F30)
//      choosing Continue Story [A] vs Standalone Replay [X] vs Cancel [B]
// 5. Native HUD Toast notifications (type 11) & post-verification clean process exit.
namespace nativeui {

constexpr unsigned joaatCi(const char *s) {
    unsigned h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
        h += static_cast<unsigned char>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

// ---- 0. Native i18n text reader (0xb85cf0) & language mode ----
constexpr unsigned kNativeSettingsLabel = 0x2226FB22u; // PM_INDX_SET
constexpr unsigned kNativeEmptyLabel = 0xF45BEB96u;    // SG_EMPTY
constexpr unsigned kNativeBtnConfirm = 0xE0F1F6FDu;    // IB_CONFIRM
constexpr unsigned kNativeBtnCancel = 0xF42BE355u;     // IB_CANCEL
constexpr unsigned kNativeAlertBgCritical2 = 0x9E2894F1u; // CriticalMessageBackground2
constexpr unsigned kNativeAlertBgInfo1 = 0x5F9E8F30u;     // InformativeMessageBackground1
constexpr unsigned kActionSave = 0x09C5D8D5u;          // save_game
constexpr unsigned kActionOverwrite = 0xE8D688FDu;     // overwrite_game
constexpr unsigned kActionLoad = 0x7C5901EFu;          // load_game
constexpr U kAskAnyTable = 0xFFFFFFFF00000000ULL;

// Private native fwui ScriptEventOp channels & message hashes (dedicated channel per action avoids msg[1] index collisions)
constexpr unsigned kChanSaviour = joaatCi("SAVIOUR_SCHNAPPS");
constexpr unsigned kChanOpenReplay = joaatCi("SS_OPEN_REPLAY");
constexpr unsigned kChanOpenExit = joaatCi("SS_OPEN_EXIT");
constexpr unsigned kChanActLock = joaatCi("SS_ACT_LOCK");
constexpr unsigned kChanActSort = joaatCi("SS_ACT_SORT");
constexpr unsigned kChanActCpSave = joaatCi("SS_ACT_CP_SAVE");

constexpr unsigned kUiMsgAccepted = 0xB841988Cu;
constexpr unsigned kUiMsgNextTab = 0x29EB385Cu; // RB / E
constexpr unsigned kUiMsgPrevTab = 0xD4E9057Du; // LB / Q

// Alert button hashes (verified at 0x2208821..0x22088b7)
constexpr unsigned kBtnA = 0xBECD815Au; // Button 0 (Accept / Continue Story / Confirm)
constexpr unsigned kBtnB = 0x946F81F8u; // Button 1 (Cancel)
constexpr unsigned kBtnX = 0x2C7A6CD3u; // Button 2 (Standalone Replay)

atomic<int> langPref{0};    // 0 = auto, 1 = zh, 2 = en
atomic<int> detectedZh{-1}; // -1 unknown, 0 Latin, 1 CJK

bool readNativeLabelRaw(unsigned hash, char *out, size_t cap) {
    if (!base || !hash || !out || cap < 2)
        return false;
    out[0] = 0;
    __try {
        U tbl = kAskAnyTable;
        const char *txt = entry<const char *(*)(U *, unsigned, unsigned char)>(0xb85cf0)(&tbl, hash, 0);
        if (!txt || !txt[0])
            return false;
        size_t n = 0;
        while (txt[n] && n + 1 < cap) {
            out[n] = txt[n];
            ++n;
        }
        out[n] = 0;
        return n > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

string nativeLabel(unsigned hash, const char *fallback) {
    char buf[160]{};
    if (readNativeLabelRaw(hash, buf, sizeof buf))
        return string(buf);
    return fallback ? string(fallback) : string{};
}

bool containsCjkUtf8(string_view s) {
    for (size_t i = 0; i + 2 < s.size(); ++i) {
        unsigned char b0 = static_cast<unsigned char>(s[i]);
        unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        if (b0 >= 0xE3 && b0 <= 0xE9 && (b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80)
            return true;
    }
    return false;
}

bool useZh() {
    int pref = langPref.load(memory_order_relaxed);
    if (pref == 1)
        return true;
    if (pref == 2)
        return false;
    int cached = detectedZh.load(memory_order_acquire);
    if (cached >= 0)
        return cached != 0;
    char buf[96]{};
    if (readNativeLabelRaw(kNativeSettingsLabel, buf, sizeof buf)) {
        int isCjk = containsCjkUtf8(buf) ? 1 : 0;
        detectedZh.store(isCjk, memory_order_release);
        return isCjk != 0;
    }
    return false;
}

const char *poolName(unsigned tab) {
    if (tab >= size(pools))
        return "";
    return useZh() ? pools[tab].utf8Zh : pools[tab].utf8En;
}

const char *replayTabName(unsigned tab) {
    static constexpr const char *kZh[4] = {"中途存档", "任务重玩", "当前任务", "已收藏"};
    static constexpr const char *kEn[4] = {"Mid-Mission", "Missions", "Live", "Pinned"};
    if (tab >= 4)
        return "";
    return useZh() ? kZh[tab] : kEn[tab];
}

// ---- 1. Native HUD Toast queue (type 11) ----
mutex toastMutex;
deque<string> toastQueue;
atomic<U> lastToastMs{0};

void enqueueToast(string text) {
    if (text.empty())
        return;
    lock_guard l(toastMutex);
    if (toastQueue.size() >= 8)
        toastQueue.pop_front();
    toastQueue.push_back(std::move(text));
}

bool postToastRaw(const char *utf8) {
    __try {
        using LockFn = void (*)(void *);
        using MgrFn = void *(*)();
        using AllocFn = void *(*)(U);
        using CtorFn = void *(*)(void *);
        using SetStrFn = void (*)(void *, const char *);
        using PostFn = unsigned (*)(void *, unsigned, void *);
        void *lockObj = base + 0xAAD44E0;
        entry<LockFn>(0x4b40)(lockObj);
        void *mgr = entry<MgrFn>(0x1390610)();
        bool ok = false;
        if (mgr) {
            void *mem = entry<AllocFn>(0x4f97130)(0x68);
            if (mem) {
                memset(mem, 0, 0x68);
                void *rec = entry<CtorFn>(0x5a7a130)(mem);
                if (rec) {
                    auto *p = static_cast<unsigned char *>(rec);
                    unsigned zero = 0, type11 = 11;
                    float secs = 4.2f;
                    memcpy(p + 0x34, &zero, 4);
                    memcpy(p + 0x38, &zero, 4);
                    memcpy(p + 0x3c, &zero, 4);
                    memcpy(p + 0x40, &zero, 4);
                    memcpy(p + 0x48, &type11, 4);
                    memcpy(p + 0x4c, &secs, 4);
                    entry<SetStrFn>(0xc1b970)(p + 0x60, utf8);
                    entry<PostFn>(0x1ca1cd0)(mgr, 11, rec);
                    ok = true;
                }
            }
        }
        entry<LockFn>(0x4d9dab0)(lockObj);
        return ok;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void drainToasts() {
    if (!ready || !base)
        return;
    U t = now();
    if (t - lastToastMs.load(memory_order_relaxed) < 150)
        return;
    string next;
    {
        lock_guard l(toastMutex);
        if (toastQueue.empty())
            return;
        next = std::move(toastQueue.front());
        toastQueue.pop_front();
    }
    lastToastMs.store(t, memory_order_relaxed);
    postToastRaw(next.c_str());
}

// ---- 2. Native Custom Text Lookup Table (0x37580d0) ----
constexpr unsigned kLabelPauseReplay = joaatCi("SS_PAUSE_REPLAY");
constexpr unsigned kLabelPauseExit = joaatCi("SS_PAUSE_EXIT");
constexpr unsigned kLabelHintLock = joaatCi("SS_HINT_LOCK");
constexpr unsigned kLabelHintSort = joaatCi("SS_HINT_SORT");
constexpr unsigned kLabelHintCpSave = joaatCi("SS_HINT_CPSAVE");
constexpr unsigned kLabelExitTitle = 0x53534301u;
constexpr unsigned kLabelReplayTitle = 0x53534302u;
constexpr unsigned kLabelBtnContinue = 0x53534303u;
constexpr unsigned kLabelBtnStandalone = 0x53534304u;

constexpr unsigned kLabelTabOff[4] = {joaatCi("SS_TAB_0_OFF"), joaatCi("SS_TAB_1_OFF"), joaatCi("SS_TAB_2_OFF"),
                                      joaatCi("SS_TAB_3_OFF")};
constexpr unsigned kLabelTabOn[4] = {joaatCi("SS_TAB_0_ON"), joaatCi("SS_TAB_1_ON"), joaatCi("SS_TAB_2_ON"),
                                     joaatCi("SS_TAB_3_ON")};
constexpr unsigned kLabelRTabOff[4] = {joaatCi("SS_RTAB_0_OFF"), joaatCi("SS_RTAB_1_OFF"), joaatCi("SS_RTAB_2_OFF"),
                                       joaatCi("SS_RTAB_3_OFF")};
constexpr unsigned kLabelRTabOn[4] = {joaatCi("SS_RTAB_0_ON"), joaatCi("SS_RTAB_1_ON"), joaatCi("SS_RTAB_2_ON"),
                                      joaatCi("SS_RTAB_3_ON")};

// Fixed-address description banks (2 * 256 entries so pointers never dangle and live edits invalidate UI cache).
constexpr unsigned kLabelDescBase0 = 0x53534400u;
constexpr unsigned kLabelDescBase1 = 0x53534600u;
constexpr int kDescCount = 256; // 0..82 slots, 83 empty banner, 84..99 vanilla, 100..163 checkpoints, 164..255 replay/live
constexpr U kAnyTextTable = 0xFFFFFFFEA5B67FD4ULL;

struct TextEntry {
    void **vtable;
    const char *text;
};

void __fastcall textEntryWrite(TextEntry *self, U, unsigned char *record) {
    if (self && record)
        *reinterpret_cast<const char **>(record + 0x18) = self->text;
}

void *textVtable[2]{nullptr, reinterpret_cast<void *>(&textEntryWrite)};

// Immutable static label tables (save/load tabs + replay tabs + pause rows + footer hints + alert buttons).
TextEntry staticZh[] = {
    {textVtable, "检查点"},                        // 0: SS_PAUSE_REPLAY (pure-text row in Game submenu)
    {textVtable, "保存并退出 (救世干酒)"},          // 1: SS_PAUSE_EXIT
    {textVtable, "锁定/收藏"},                     // 2: SS_HINT_LOCK
    {textVtable, "切换排序"},                      // 3: SS_HINT_SORT
    {textVtable, "任务中途存检查点"},              // 4: SS_HINT_CPSAVE
    {textVtable, "救世干酒 · 退出存档"},           // 5: Exit Alert title
    {textVtable, "救世干酒 · 任务重玩与检查点"},    // 6: Replay Alert title
    {textVtable, "继续主线"},                      // 7: Continue Story button
    {textVtable, "独立重玩"},                      // 8: Standalone Replay button
    {textVtable, "剧情"},                          // 9..12: Save/Load tabs
    {textVtable, "手动"},
    {textVtable, "自动"},
    {textVtable, "退出"},
    {textVtable, "中途存档"},                      // 13..16: Replay tabs
    {textVtable, "任务重玩"},
    {textVtable, "当前任务"},
    {textVtable, "已收藏"},
};
TextEntry staticEn[] = {
    {textVtable, "Checkpoints"},                   // 0
    {textVtable, "Save & Exit (Saviour Schnapps)"},// 1
    {textVtable, "Lock / Favorite"},               // 2
    {textVtable, "Flip Sort"},                     // 3
    {textVtable, "Mid-Mission Save"},              // 4
    {textVtable, "Saviour Schnapps - Exit Save"},  // 5
    {textVtable, "Saviour Schnapps - Replay / CP"},// 6
    {textVtable, "Continue Story"},                // 7
    {textVtable, "Standalone Replay"},             // 8
    {textVtable, "Story"},                         // 9..12
    {textVtable, "Manual"},
    {textVtable, "Auto"},
    {textVtable, "Exit"},
    {textVtable, "Mid-Mission"},                   // 13..16
    {textVtable, "Missions"},
    {textVtable, "Live"},
    {textVtable, "Pinned"},
};

char descBuf[kDescCount * 2][512]{};
TextEntry descEntries[kDescCount * 2]{};
unsigned char descParity[kDescCount]{};
once_flag descInitOnce;

void ensureDescTable() {
    call_once(descInitOnce, [] {
        for (int i = 0; i < kDescCount * 2; ++i) {
            descEntries[i].vtable = textVtable;
            descEntries[i].text = descBuf[i];
        }
    });
}

unsigned setDescText(int key, string_view utf8) {
    ensureDescTable();
    if (key < 0 || key >= kDescCount)
        return 0;
    unsigned bank = (descParity[key] ^= 1u);
    int idx = int(bank) * kDescCount + key;
    size_t len = min<size_t>(utf8.size(), sizeof(descBuf[idx]) - 1);
    memcpy(descBuf[idx], utf8.data(), len);
    descBuf[idx][len] = 0;
    return (bank ? kLabelDescBase1 : kLabelDescBase0) + unsigned(key);
}

void *(*textLookupFn)(U *, unsigned, unsigned char, U *);

void *onTextLookup(U *table, unsigned hash, unsigned char exact, U *found) {
    int idx = -1;
    if (hash == kLabelPauseReplay)
        idx = 0;
    else if (hash == kLabelPauseExit)
        idx = 1;
    else if (hash == kLabelHintLock)
        idx = 2;
    else if (hash == kLabelHintSort)
        idx = 3;
    else if (hash == kLabelHintCpSave)
        idx = 4;
    else if (hash == kLabelExitTitle)
        idx = 5;
    else if (hash == kLabelReplayTitle)
        idx = 6;
    else if (hash == kLabelBtnContinue)
        idx = 7;
    else if (hash == kLabelBtnStandalone)
        idx = 8;
    else {
        for (int i = 0; i < 4; ++i) {
            if (hash == kLabelTabOff[i] || hash == kLabelTabOn[i]) {
                idx = 9 + i;
                break;
            }
            if (hash == kLabelRTabOff[i] || hash == kLabelRTabOn[i]) {
                idx = 13 + i;
                break;
            }
        }
    }
    if (idx >= 0) {
        if (table)
            *table = kAnyTextTable;
        if (found)
            *found = kAnyTextTable;
        return useZh() ? &staticZh[idx] : &staticEn[idx];
    }
    if (hash >= kLabelDescBase0 && hash < kLabelDescBase0 + unsigned(kDescCount)) {
        ensureDescTable();
        if (table)
            *table = kAnyTextTable;
        if (found)
            *found = kAnyTextTable;
        return &descEntries[hash - kLabelDescBase0];
    }
    if (hash >= kLabelDescBase1 && hash < kLabelDescBase1 + unsigned(kDescCount)) {
        ensureDescTable();
        if (table)
            *table = kAnyTextTable;
        if (found)
            *found = kAnyTextTable;
        return &descEntries[kDescCount + (hash - kLabelDescBase1)];
    }
    return textLookupFn(table, hash, exact, found);
}

// ---- 3. Native Save/Load & Replay Row Formatting ----
void setAtStringRaw(void *atStr, const char *utf8) {
    __try {
        entry<void (*)(void *, const char *)>(0xc1b970)(atStr, utf8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

string readAtStringRaw(void *atStr) {
    const char *ptr = get<const char *>(atStr, 0);
    if (!ptr)
        return {};
    char buf[192]{};
    SIZE_T got = 0;
    ReadProcessMemory(GetCurrentProcess(), ptr, buf, sizeof(buf) - 1, &got);
    buf[sizeof(buf) - 1] = 0;
    return string(buf);
}

void commitUiNodeRaw(void *node) {
    if (!node || !base)
        return;
    __try {
        void *uiMgr = get<void *>(base, 0x68784a8);
        if (uiMgr)
            entry<void (*)(void *, void *)>(0x56fb590)(uiMgr, node);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void writeRowFieldsRaw(void *row, U textureId, unsigned descHash, unsigned actionHash, unsigned char occupied,
                       unsigned char canDelete, unsigned char canAction, unsigned texDict = 0) {
    __try {
        auto *p = static_cast<unsigned char *>(row);
        *reinterpret_cast<unsigned *>(p + 0x50) = texDict;
        *reinterpret_cast<U *>(p + 0x58) = textureId;
        *reinterpret_cast<unsigned *>(p + 0x60) = descHash;
        *reinterpret_cast<unsigned *>(p + 0x64) = actionHash;
        p[0x68] = occupied;
        p[0x69] = occupied ? 0u : 1u;
        p[0x6a] = 0u;
        p[0x6b] = canDelete;
        p[0x6c] = canAction;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Resolves native mission/chapter artwork ({row+0x50, row+0x58}) from the 296-byte Save Game Header +0x18 flags,
// matching vanilla onRowFill (0x239818f -> 0x2896f20 -> 0x2897160 -> [base+0x7bdbff0] -> 0x1787c50).
bool lookupNativeArtworkRaw(unsigned metaFlags, unsigned &outDict, U &outTex) {
    outDict = 0;
    outTex = 0;
    const unsigned artKey = (metaFlags >> 8) & 0x3FFu;
    if (!base || !artKey)
        return false;
    __try {
        auto *tbl = *reinterpret_cast<unsigned char *const *>(base + 0x7bdbff0);
        if (!tbl)
            return false;
        const unsigned short count = *reinterpret_cast<const unsigned short *>(tbl + 0x28);
        void *const data = *reinterpret_cast<void *const *>(tbl + 0x20);
        if (!count || !data)
            return false;
        auto *meta = entry<unsigned char *(*)(void *, unsigned short, unsigned)>(0x1787c50)(data, count, artKey);
        if (!meta)
            return false;
        outDict = *reinterpret_cast<const unsigned *>(meta + 0x0c);
        outTex = *reinterpret_cast<const U *>(meta + 0x18);
        return outTex != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outDict = 0;
        outTex = 0;
        return false;
    }
}

void writeVanillaDescRaw(void *row, U overrideTex, unsigned descHash, unsigned mode) {
    __try {
        auto *p = static_cast<unsigned char *>(row);
        if (overrideTex)
            *reinterpret_cast<U *>(p + 0x58) = overrideTex;
        *reinterpret_cast<unsigned *>(p + 0x60) = descHash;
        if (mode == 0)
            p[0x6c] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void writeEmptyBannerFieldsRaw(void *hi, unsigned descHash) {
    __try {
        auto *p = static_cast<unsigned char *>(hi);
        *reinterpret_cast<unsigned *>(p + 0x50) = 0;
        *reinterpret_cast<U *>(p + 0x58) = 0;
        *reinterpret_cast<unsigned *>(p + 0x60) = descHash;
        p[0x68] = 0;
        p[0x69] = 1;
        p[0x6a] = 0;
        p[0x6b] = 0;
        p[0x6c] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

struct HeaderTitleCacheEntry {
    U seq = 0;
    unsigned metaFlags = 0;
    string title;
};
HeaderTitleCacheEntry headerTitleCache[83]{};

const HeaderTitleCacheEntry &cachedHeaderMeta(int id, const Entry &e) {
    static const HeaderTitleCacheEntry empty{};
    if (id < 0 || id >= 83 || !e.seq || !db)
        return empty;
    auto &c = headerTitleCache[id];
    if (c.seq == e.seq)
        return c;
    c.seq = e.seq;
    c.metaFlags = 0;
    c.title.clear();
    try {
        auto img = Image::read(db->root, containerOf(id, e), e.version);
        c.title = img.headerTitleUtf8();
        c.metaFlags = img.headerMetaFlags();
    } catch (const exception &) {
    }
    return c;
}

string cachedHeaderTitle(int id, const Entry &e) { return cachedHeaderMeta(id, e).title; }

void formatSlotRow(void *row, int id, unsigned mode) {
    if (!row || id < 0 || id >= 83 || !db)
        return;
    const bool zh = useZh();
    const int pIdx = poolOfSlot(id);
    if (pIdx < 0)
        return;
    const int localNo = id - pools[pIdx].first + 1;
    const Entry e = db->book.slots[id];
    const bool occupied = (e.seq != 0);
    const bool isManualPool = (pIdx == 1);
    const bool cpRef = occupied && db->book.isBaseSlotProtected(id);
    const string nativeEmpty = nativeLabel(kNativeEmptyLabel, zh ? "空存档槽" : "Empty");
    const char *sortStr = zh ? (sortAscending ? "正序(旧→新)" : "倒序(新→旧)")
                             : (sortAscending ? "Oldest First" : "Newest First");

    string title, colDate, colTime, desc;
    if (occupied) {
        string marks;
        if (e.locked)
            marks += zh ? " ★" : " [LOCK]";
        if (cpRef)
            marks += zh ? " [基]" : " [BASE]";
        string baseName = e.label[0] ? string(e.label) : cachedHeaderTitle(id, e);
        if (baseName.empty())
            baseName = triggerNameUtf8(e.trigger, zh);
        if (pIdx == 3) {
            const char *exitPrefix = zh ? "退出存档" : "Exit Save";
            title = (baseName != triggerNameUtf8(e.trigger, zh)) ? format("{} · {}{}", exitPrefix, baseName, marks)
                                                                 : format("{} #83{}", exitPrefix, marks);
        } else if (pIdx == 2)
            title = format("{}{}", baseName, marks);
        else
            title = format("{:02}. {}{}", localNo, baseName, marks);

        string realDateStr, realTimeStr, realFullStr;
        if (e.timestamp >= 946684800ULL && e.timestamp < 4102444800ULL) {
            time_t tt = static_cast<time_t>(e.timestamp);
            tm lt{};
            if (localtime_s(&lt, &tt) == 0) {
                realDateStr = format("{:02}/{:02}", lt.tm_mon + 1, lt.tm_mday);
                realTimeStr = format("{:02}:{:02}", lt.tm_hour, lt.tm_min);
                realFullStr = format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", lt.tm_year + 1900, lt.tm_mon + 1,
                                     lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);
            }
        }
        colDate = !realDateStr.empty() ? realDateStr : triggerShortUtf8(e.trigger, zh);
        colTime = !realTimeStr.empty()
                      ? realTimeStr
                      : (e.pose.valid() ? format("{:02}:{:02}", e.pose.h, e.pose.m) : format("#{}", e.seq));

        if (zh) {
            desc = format("救世干酒 · {} #{:02}（全局槽 #{:02} · 序号 #{} · {}）\n来源：{} · 状态：{}",
                          pools[pIdx].utf8Zh, localNo, id + 1, e.seq, sortStr, triggerNameUtf8(e.trigger, true),
                          e.locked ? "已锁定/收藏" : (cpRef ? "被任务中途检查点引用（受保护）" : "可覆盖/删除"));
            if (!realFullStr.empty())
                desc += format("\n保存时间：{}", realFullStr);
            if (e.pose.valid()) {
                desc += format("\n游戏时间：{:02}:{:02}:{:02} · 生命：{}/{}", e.pose.h, e.pose.m, e.pose.s, e.pose.hp,
                               e.pose.maxHp);
                desc += format("\n状态：{}{}{}",
                               e.pose.inVehicle ? "车内" : (e.pose.hasVehicle ? "载具附近" : "步行"),
                               e.pose.airborne ? "（空中）" : (e.pose.water ? "（水上）" : ""),
                               e.pose.count ? format(" · 服装部件 {}", e.pose.count) : "");
                desc += format("\n坐标：({:.1f}, {:.1f}, {:.1f})", e.pose.x, e.pose.y, e.pose.z);
            } else {
                desc += "\n存档状态：原生状态快照";
            }
            if (!mode && !isManualPool)
                desc += "\n\n仅「手动」标签页支持手动保存；此页可浏览、删除或锁定。";
        } else {
            desc = format("Saviour Schnapps - {} #{:02} (Slot #{:02}, Seq #{}, {})\nTrigger: {} | Status: {}",
                          pools[pIdx].utf8En, localNo, id + 1, e.seq, sortStr, triggerNameUtf8(e.trigger, false),
                          e.locked ? "Locked / Favorite" : (cpRef ? "Protected Base Save" : "Editable"));
            if (!realFullStr.empty())
                desc += format("\nSaved At: {}", realFullStr);
            if (e.pose.valid()) {
                desc += format("\nClock: {:02}:{:02}:{:02} | Health: {}/{}", e.pose.h, e.pose.m, e.pose.s, e.pose.hp,
                               e.pose.maxHp);
                desc += format("\nState: {}{}{}",
                               e.pose.inVehicle ? "In Vehicle" : (e.pose.hasVehicle ? "Vehicle" : "On Foot"),
                               e.pose.airborne ? " (Air)" : (e.pose.water ? " (Water)" : ""),
                               e.pose.count ? format(" | Outfit {}", e.pose.count) : "");
                desc += format("\nPosition: ({:.1f}, {:.1f}, {:.1f})", e.pose.x, e.pose.y, e.pose.z);
            } else {
                desc += "\nState: Native snapshot";
            }
            if (!mode && !isManualPool)
                desc += "\n\nManual saving is only enabled on the Manual tab.";
        }
    } else {
        const char *lockMark = e.locked ? (zh ? " ★" : " [LOCK]") : "";
        title = format("{:02}. {}{}", localNo, nativeEmpty, lockMark);
        colDate.clear();
        colTime.clear();
        desc = zh
                   ? format("救世干酒 · {} #{:02}（全局槽 #{:02}）\n状态：{}\n\n选择此槽位可保存当前精确位置与原生进度。",
                            pools[pIdx].utf8Zh, localNo, id + 1, e.locked ? "已锁定" : "空槽（可保存）")
                   : format("Saviour Schnapps - {} #{:02} (Slot #{:02})\nStatus: {}\n\nSelect to save current exact state here.",
                            pools[pIdx].utf8En, localNo, id + 1, e.locked ? "Locked" : "Empty (Ready)");
    }

    const unsigned descHash = setDescText(id, desc);
    const unsigned actionHash = (mode == 1) ? kActionLoad : (occupied ? kActionOverwrite : kActionSave);
    const unsigned char canDelete = (occupied && !e.locked && !cpRef) ? 1u : 0u;
    const unsigned char canAction = (mode == 1) ? (occupied ? 1u : 0u) : ((isManualPool && !e.locked) ? 1u : 0u);
    unsigned texDict = 0;
    U thumbKey = 0ULL;
    if (occupied) {
        // Manual saves always use the exact native chapter artwork (matching vanilla manual saves).
        // Auto/Story/Exit saves use live DX12 gameplay screenshots, falling back to native artwork if no thumb exists.
        if (!isManualPool)
            thumbKey = thumbs::requestSlotThumb(id, e.seq);
        if (!thumbKey) {
            const auto &hm = cachedHeaderMeta(id, e);
            lookupNativeArtworkRaw(hm.metaFlags, texDict, thumbKey);
        }
    }

    auto *p = static_cast<unsigned char *>(row);
    setAtStringRaw(p + 0x38, title.c_str());
    setAtStringRaw(p + 0x40, colDate.c_str());
    setAtStringRaw(p + 0x48, colTime.c_str());
    writeRowFieldsRaw(row, thumbKey, descHash, actionHash, occupied ? 1u : 0u, canDelete, canAction, texDict);
}

void formatVanillaRow(void *row, unsigned slotId, unsigned mode) {
    if (!row || slotId > 15)
        return;
    const bool zh = useZh();
    auto *p = static_cast<unsigned char *>(row);
    if (slotId < 15) {
        string curTitle = readAtStringRaw(p + 0x38);
        const char *prefix = zh ? "[原生] " : "[Native] ";
        if (!curTitle.starts_with("[原生]") && !curTitle.starts_with("[Native]")) {
            string nextTitle = string(prefix) + curTitle;
            setAtStringRaw(p + 0x38, nextTitle.c_str());
        }
    }
    U overrideTex = 0;
    if (slotId == 15 && db) {
        try {
            U ver = latest(folder(db->root, "SARC0015"));
            if (ver) {
                U h = Image::read(db->root, "SARC0015", ver).hash();
                int best = -1;
                for (int i = 62; i < 82; ++i) {
                    const auto &e = db->book.slots[i];
                    if (e.seq && e.hash == h && (best < 0 || e.seq > db->book.slots[best].seq))
                        best = i;
                }
                if (best >= 0)
                    overrideTex = thumbs::requestSlotThumb(best, db->book.slots[best].seq);
            }
        } catch (const exception &) {
        }
    }
    string desc = zh ? format("游戏原生存档槽 SARC{:04}（受保护，未被救世干酒覆盖）", slotId)
                     : format("Original native save slot SARC{:04} (preserved intact)", slotId);
    const unsigned descHash = setDescText(84 + int(slotId), desc);
    writeVanillaDescRaw(row, overrideTex, descHash, mode);
}

void formatCheckpointRow(void *row, int cpIdx) {
    if (!row || cpIdx < 0 || cpIdx >= kMaxCheckpoints || !db)
        return;
    const auto &c = db->book.checkpoints[cpIdx];
    if (!c.seq)
        return;
    const bool zh = useZh();
    const char *star = c.locked ? (zh ? " ★" : " [PIN]") : "";
    string mName = c.missionName[0] ? string(c.missionName)
                                    : replay::resolveMissionLabel(c.missionScriptHash, c.missionContentId);
    string title = zh ? format("{} · 检查点 #{}{}", mName, c.checkpointOrd, star)
                      : format("{} - Checkpoint #{}{}", mName, c.checkpointOrd, star);
    string colDate = zh ? format("基#{:02}", c.baseSlotId + 1) : format("B#{:02}", c.baseSlotId + 1);
    string colTime = format("{:08X}", c.checkpointHash);
    string cpTag = zh ? format("检查点 #{} [{:08X}]", c.checkpointOrd, c.checkpointHash)
                      : format("Checkpoint #{} [{:08X}]", c.checkpointOrd, c.checkpointHash);

    string cpSavedStr;
    if (c.timestamp >= 946684800ULL && c.timestamp < 4102444800ULL) {
        time_t tt = static_cast<time_t>(c.timestamp);
        tm lt{};
        if (localtime_s(&lt, &tt) == 0)
            cpSavedStr = format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                                lt.tm_hour, lt.tm_min, lt.tm_sec);
    }

    string desc;
    if (zh) {
        desc = format("任务中途检查点存档（序号 #{}）\n任务：{} ({:08X})\n{} · 场景：{}\n关联基础槽：#{:02}（序号 #{}）\n状态：{}",
                      c.seq, mName, c.missionScriptHash, cpTag, c.scene[0] ? c.scene : "-", c.baseSlotId + 1,
                      c.baseSlotSeq, c.locked ? "已收藏/锁定" : "可删除");
        if (!cpSavedStr.empty())
            desc += format("\n保存时间：{}", cpSavedStr);
        desc += format("\n\n说明：读档将先加载基础存档 #{:02}，再通过 0x2AF7/0x6894 从该检查点重新启动任务（恢复检查点状态，而非帧瞬间世界快照）。\n选择可切换「继续主线」或「独立重玩」。",
                       c.baseSlotId + 1);
    } else {
        desc = format("Mid-Mission Checkpoint Save (Seq #{})\nMission: {} ({:08X})\n{} | Scene: {}\nBase Save Slot: #{:02} (Seq #{})\nStatus: {}",
                      c.seq, mName, c.missionScriptHash, cpTag, c.scene[0] ? c.scene : "-", c.baseSlotId + 1,
                      c.baseSlotSeq, c.locked ? "Pinned / Locked" : "Deletable");
        if (!cpSavedStr.empty())
            desc += format("\nSaved At: {}", cpSavedStr);
        desc += format("\n\nNote: Loading restores Base Slot #{:02} first, then relaunches the mission at this checkpoint via 0x2AF7/0x6894 (restores checkpoint state, not a mid-frame entity snapshot).\nSelect to choose Continue Story or Standalone Replay.",
                       c.baseSlotId + 1);
    }
    const unsigned descHash = setDescText(100 + cpIdx, desc);
    U thumbKey = thumbs::requestCheckpointThumb(cpIdx, c.seq);
    if (!thumbKey && c.baseSlotId >= 0 && c.baseSlotId < 83 && db->book.slots[c.baseSlotId].seq == c.baseSlotSeq)
        thumbKey = thumbs::requestSlotThumb(c.baseSlotId, c.baseSlotSeq);

    auto *p = static_cast<unsigned char *>(row);
    setAtStringRaw(p + 0x38, title.c_str());
    setAtStringRaw(p + 0x40, colDate.c_str());
    setAtStringRaw(p + 0x48, colTime.c_str());
    writeRowFieldsRaw(row, thumbKey, descHash, kActionLoad, 1u, c.locked ? 0u : 1u, 1u);
}

void formatReplayRow(void *row, int mIdx, int cpIdx) {
    if (!row || mIdx < 0 || mIdx >= kMaxReplayMissions || !db)
        return;
    const auto &m = db->book.replays[mIdx];
    if (!m.missionScriptHash || cpIdx < 0 || unsigned(cpIdx) >= m.cpCount)
        return;
    const bool zh = useZh();
    const unsigned cpHash = m.cpHashes[cpIdx];
    string mName = m.missionName[0] ? string(m.missionName)
                                    : replay::resolveMissionLabel(m.missionScriptHash, m.missionContentId);
    const char *star = m.pinned ? (zh ? " ★" : " [PIN]") : "";
    string title = zh ? format("{} · 检查点 #{}{}", mName, cpIdx + 1, star)
                      : format("{} - Checkpoint #{}{}", mName, cpIdx + 1, star);
    string colDate = m.completed ? (zh ? "已通" : "Done") : (zh ? "已遇" : "Seen");
    string colTime = format("{:08X}", cpHash);

    string desc;
    if (zh) {
        desc = format("原生任务重玩 · {}\n脚本哈希：{:08X} · 节点 ID：{:08X}\n检查点 #{}/{}：{:08X}\n场景：{}\n\n选择后可区分两种模式：\n• 独立重玩（原生沙盒重玩，结束后恢复主线存档）\n• 继续主线（在当前主线会话从该检查点继续推进）",
                      mName, m.missionScriptHash, m.missionContentId, cpIdx + 1, m.cpCount, cpHash,
                      m.cpScene[cpIdx][0] ? m.cpScene[cpIdx] : "-");
    } else {
        desc = format("Native Mission Replay - {}\nScript: {:08X} | Content ID: {:08X}\nCheckpoint #{}/{}: {:08X}\nScene: {}\n\nSelect to choose mode:\n- Standalone Replay (sandboxed native replay; restores story afterward)\n- Continue Story (launches checkpoint in the live story session)",
                      mName, m.missionScriptHash, m.missionContentId, cpIdx + 1, m.cpCount, cpHash,
                      m.cpScene[cpIdx][0] ? m.cpScene[cpIdx] : "-");
    }
    const int descSlot = 164 + ((mIdx * 7 + cpIdx) % 88);
    const unsigned descHash = setDescText(descSlot, desc);
    U thumbKey = 0;
    if (m.lastBaseSlotId >= 0 && m.lastBaseSlotId < 83 && db->book.slots[m.lastBaseSlotId].seq == m.lastBaseSlotSeq)
        thumbKey = thumbs::requestSlotThumb(m.lastBaseSlotId, m.lastBaseSlotSeq);

    auto *p = static_cast<unsigned char *>(row);
    setAtStringRaw(p + 0x38, title.c_str());
    setAtStringRaw(p + 0x40, colDate.c_str());
    setAtStringRaw(p + 0x48, colTime.c_str());
    writeRowFieldsRaw(row, thumbKey, descHash, kActionLoad, 1u, 0u, 1u);
}

void formatLiveCpActionRow(void *row, bool actionRow) {
    if (!row)
        return;
    const bool zh = useZh();
    const bool inMission = replay::live.active && replay::live.scriptHash && replay::live.checkpointHash;
    string title, colDate, colTime, desc;
    if (actionRow) {
        title = zh ? "★ 保存当前任务检查点（任务中途存档）" : "* Save Mid-Mission Checkpoint";
        colDate = inMission ? (zh ? "可保存" : "Ready") : (zh ? "未在任务" : "Idle");
        colTime = inMission ? format("{:08X}", replay::live.checkpointHash) : "--";
        if (zh) {
            desc = inMission
                       ? format("立即记录当前任务的检查点与实时游戏画面截图：\n任务：{} ({:08X})\n检查点 #{}：{:08X}\n场景：{}\n\n注意：任务中途存档保存的是「基础存档 + 任务脚本 ID + 检查点哈希」，读档时先加载基础存档再从该检查点重启任务。",
                                replay::live.missionName, replay::live.scriptHash, replay::live.checkpointOrd,
                                replay::live.checkpointHash, replay::live.scene.empty() ? "-" : replay::live.scene)
                       : "当前未处于激活的任务检查点中。进入主线或支线任务并触发首个检查点后即可在此保存中途检查点。";
        } else {
            desc = inMission
                       ? format("Capture current mission checkpoint & live screenshot:\nMission: {} ({:08X})\nCheckpoint #{}: {:08X}\nScene: {}\n\nNote: Mid-mission saves record Base Save + Mission Script + Checkpoint Hash; loading restores the base save then restarts the mission at this checkpoint.",
                                replay::live.missionName, replay::live.scriptHash, replay::live.checkpointOrd,
                                replay::live.checkpointHash, replay::live.scene.empty() ? "-" : replay::live.scene)
                       : "Not currently inside an active mission checkpoint. Start a mission and reach a checkpoint to save mid-mission.";
        }
    } else {
        title = zh ? (inMission ? format("当前进行中：{}", replay::live.missionName) : "当前状态：自由漫游")
                   : (inMission ? format("Active: {}", replay::live.missionName) : "Status: Free Roam");
        colDate = replay::revivalApplied ? (zh ? "重玩就绪" : "Replay OK") : (zh ? "等待主脚本" : "Waiting");
        colTime = inMission ? (zh ? format("检查点 #{}", replay::live.checkpointOrd)
                                  : format("CP #{}", replay::live.checkpointOrd))
                            : "--";
        desc = zh
                   ? format("救世干酒 · 任务追踪与原生重玩状态\n原生重玩补丁：{}\n当前任务脚本：{:08X} · 节点 ID：{:08X}\n当前检查点：{:08X}",
                            replay::revivalApplied ? "已激活" : (replay::revivalRefused ? "字节校验未通过" : "待激活"),
                            replay::live.scriptHash, replay::live.contentId, replay::live.checkpointHash)
                   : format("Saviour Schnapps - Live Mission & Replay Telemetry\nNative Replay Revival: {}\nActive Script: {:08X} | Content ID: {:08X}\nLive Checkpoint: {:08X}",
                            replay::revivalApplied ? "Active" : (replay::revivalRefused ? "Refused" : "Pending"),
                            replay::live.scriptHash, replay::live.contentId, replay::live.checkpointHash);
    }
    const unsigned descHash = setDescText(actionRow ? 254 : 255, desc);
    auto *p = static_cast<unsigned char *>(row);
    setAtStringRaw(p + 0x38, title.c_str());
    setAtStringRaw(p + 0x40, colDate.c_str());
    setAtStringRaw(p + 0x48, colTime.c_str());
    writeRowFieldsRaw(row, 0ULL, descHash, kActionSave, 1u, 0u, (actionRow && inMission) ? 1u : 0u);
}

void formatEmptyTabBanner(void *menu, unsigned tab, unsigned mode, bool replayMode) {
    if (!menu || tab >= 4)
        return;
    const bool zh = useZh();
    const char *pName = replayMode ? replayTabName(tab) : poolName(tab);
    string title = zh ? format("{} · 暂无记录", pName) : format("{} - Empty", pName);
    string desc;
    if (replayMode) {
        if (zh) {
            desc = format("救世干酒 · {}（当前 0 条记录）\n", pName);
            if (tab == 0)
                desc += "在任务进行中可通过「当前任务」标签页或保存菜单记录中途检查点存档。";
            else if (tab == 1)
                desc += "游玩任务时将自动收录已触发的剧情任务与检查点，供随时独立重玩或继续主线。";
            else if (tab == 2)
                desc += "当前未处于可记录检查点的任务中。";
            else
                desc += "使用原生收藏热键可将常用检查点与任务固定到此标签页。";
        } else {
            desc = format("Saviour Schnapps - {} (0 entries)\n", pName);
            if (tab == 0)
                desc += "Use the Live tab or Save menu during a mission to record a mid-mission checkpoint save.";
            else if (tab == 1)
                desc += "Played missions and their checkpoints are automatically cataloged here for Replay.";
            else if (tab == 2)
                desc += "Not currently inside a mission checkpoint.";
            else
                desc += "Press the Lock / Favorite prompt on any checkpoint or mission to pin it here.";
        }
    } else {
        if (zh) {
            desc = format("救世干酒 · {}存档池（容量 {} 槽，当前 0 个存档）\n", pName, pools[tab].count);
            if (tab == 0)
                desc += "任务开始时将自动创建剧情存档。";
            else if (tab == 1)
                desc += mode ? "请先在「保存游戏」的手动标签页中创建手动存档。" : "可在此保存手动存档。";
            else if (tab == 2)
                desc += "原生自动存档、任务完成及睡醒后将自动写入此池。";
            else
                desc += "通过暂停菜单「保存并退出 (救世干酒)」可写入退出槽 #83。";
        } else {
            desc = format("Saviour Schnapps - {} Pool (0 / {} slots)\n", pName, pools[tab].count);
            if (tab == 0)
                desc += "Story saves are created automatically when missions begin.";
            else if (tab == 1)
                desc += mode ? "Create manual saves from Save Game -> Manual tab." : "Save to manual slots here.";
            else if (tab == 2)
                desc += "Native autosaves, mission completions, and sleep wakeups save here.";
            else
                desc += "Use Pause Menu -> Save & Exit (Saviour Schnapps) to write Exit Slot #83.";
        }
    }
    const unsigned descHash = setDescText(83, desc);
    auto *hi = static_cast<unsigned char *>(menu) + 0x210;
    setAtStringRaw(hi + 0x38, title.c_str());
    setAtStringRaw(hi + 0x40, "");
    setAtStringRaw(hi + 0x48, "");
    writeEmptyBannerFieldsRaw(hi, descHash);
    commitUiNodeRaw(hi);
}

// ---- 4. Native Tab Bar Binding, UiEventMgr::Post & Alerts ----
constexpr size_t kChildCount = 0x16C, kChildren = 0x170, kLabelOff = 0x198;

U (*uiReadFn)(void *, void *, const unsigned char *, int, U, U);
void (*uiAttachFn)(void *, void *, unsigned char);
int (*uiRouteFn)(void *, void *);
void (*uiEventPostFn)(uintptr_t, uint32_t, const uint32_t *);
void (*alertBtnFn)(void *, void *);

atomic<bool> uiHookOff{false};
U exitAlertHandle = 0;
U replayAlertHandle = 0;
U lastAlertClosedAt = 0;
U lastTabEventAt = 0;

struct PendingReplayAlert {
    bool valid = false;
    unsigned missionScript = 0;
    unsigned missionContentId = 0;
    unsigned checkpointHash = 0;
    int baseSlotId = -1;
    U baseSlotSeq = 0;
    string title;
};
PendingReplayAlert pendingReplayAlert;

atomic<bool> exitWorkflowPending{false};
atomic<U> exitVerifiedAt{0};
U exitRequestSeq = 0;

struct TabShardWidgets {
    void *trpOff = nullptr;
    void *trpOn = nullptr;
    void *txtOff = nullptr;
    void *txtOn = nullptr;
};
TabShardWidgets tabShards[4]{};
bool tabBarValid = false;
bool tabBarLastReplayMode = false;

template <class T> T rawAt(void *p, size_t off) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(p) + off);
}

void *vtableSafe(void *p) {
    __try {
        return p ? rawAt<void *>(p, 0) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool inGameImage(void *ptr) {
    if (!ptr || !base)
        return false;
    U p = U(ptr), b = U(base);
    return p >= b && p < b + 0x0B06D000ULL;
}

void clearTabBarCache() {
    tabBarValid = false;
    for (auto &s : tabShards)
        s = {};
}

bool collectTabShards(void *node, int depth, int *budget, TabShardWidgets out[4], unsigned &foundMask) {
    if (!node || depth > 28 || --(*budget) < 0 || !entry<void *(*)(void *)>(0x593240)(node))
        return false;
    unsigned n = rawAt<unsigned>(node, kChildCount);
    void **kids = rawAt<void **>(node, kChildren);
    if (!kids || n > 512)
        return false;

    void *vtText1 = base + 0x61a2c90;
    void *vtText2 = base + 0x61a38e0;
    if (n >= 3 && kids[0] && entry<void *(*)(void *)>(0x593240)(kids[0])) {
        void *txtOff = nullptr, *txtOn = nullptr;
        int matchIdx = -1;
        for (unsigned i = 1; i < n; ++i) {
            void *c = kids[i];
            if (!c)
                continue;
            void *vt = rawAt<void *>(c, 0);
            if (vt != vtText1 && vt != vtText2)
                continue;
            unsigned h = rawAt<unsigned>(c, kLabelOff);
            for (int t = 0; t < 4; ++t) {
                if (h == kLabelTabOff[t] || h == kLabelRTabOff[t]) {
                    txtOff = c;
                    matchIdx = t;
                } else if (h == kLabelTabOn[t] || h == kLabelRTabOn[t]) {
                    txtOn = c;
                    matchIdx = t;
                }
            }
        }
        if (matchIdx >= 0 && txtOff && txtOn) {
            unsigned pn = rawAt<unsigned>(kids[0], kChildCount);
            void **pkids = rawAt<void **>(kids[0], kChildren);
            if (pn >= 2 && pkids && pkids[0] && pkids[1]) {
                out[matchIdx] = {pkids[0], pkids[1], txtOff, txtOn};
                foundMask |= (1u << matchIdx);
                return foundMask == 0xFu;
            }
        }
    }

    for (unsigned i = 0; i < n; ++i)
        if (collectTabShards(kids[i], depth + 1, budget, out, foundMask))
            return true;
    return false;
}

bool bindSaveLoadTabBarSafe(void *root) {
    __try {
        int budget = 8192;
        TabShardWidgets found[4]{};
        unsigned mask = 0;
        collectTabShards(root, 0, &budget, found, mask);
        if (mask != 0xFu)
            return false;
        for (int i = 0; i < 4; ++i)
            tabShards[i] = found[i];
        tabBarValid = true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void setWidgetVisibleRaw(void *w, bool visible) {
    *reinterpret_cast<unsigned char *>(static_cast<unsigned char *>(w) + 0x154) = visible ? 1u : 0u;
    entry<void (*)(void *)>(0x669ec0)(w);
}

void syncTabBarVisuals(unsigned active, bool isReplay) {
    if (!tabBarValid || !base || active >= 4)
        return;
    __try {
        void *vtText1 = base + 0x61a2c90;
        void *vtText2 = base + 0x61a38e0;
        for (int i = 0; i < 4; ++i) {
            const auto &s = tabShards[i];
            if (!s.trpOff || !s.trpOn || !s.txtOff || !s.txtOn) {
                clearTabBarCache();
                return;
            }
            void *vtOff = rawAt<void *>(s.txtOff, 0);
            void *vtOn = rawAt<void *>(s.txtOn, 0);
            unsigned hOff = rawAt<unsigned>(s.txtOff, kLabelOff);
            unsigned hOn = rawAt<unsigned>(s.txtOn, kLabelOff);
            if ((vtOff != vtText1 && vtOff != vtText2) || (vtOn != vtText1 && vtOn != vtText2) ||
                (hOff != kLabelTabOff[i] && hOff != kLabelRTabOff[i]) ||
                (hOn != kLabelTabOn[i] && hOn != kLabelRTabOn[i]) ||
                !inGameImage(rawAt<void *>(s.trpOff, 0)) || !inGameImage(rawAt<void *>(s.trpOn, 0))) {
                clearTabBarCache();
                return;
            }
        }
        tabBarLastReplayMode = isReplay;
        for (int i = 0; i < 4; ++i) {
            const bool isOn = (unsigned(i) == active);
            setWidgetVisibleRaw(tabShards[i].trpOn, isOn);
            setWidgetVisibleRaw(tabShards[i].trpOff, !isOn);
            setWidgetVisibleRaw(tabShards[i].txtOn, isOn);
            setWidgetVisibleRaw(tabShards[i].txtOff, !isOn);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        clearTabBarCache();
    }
}

U pushExitAlertSafe() {
    struct AlertButtons {
        unsigned labels[5];
        unsigned char hold, pad[3];
    } buttons{{kNativeBtnConfirm, kNativeBtnCancel, 0, 0, 0}, 0, {}};
    static_assert(sizeof(AlertButtons) == 0x18);
    __try {
        void *mgr = entry<void *(*)()>(0x53d54b0)();
        if (!mgr)
            return 0;
        const char *body = useZh()
                               ? "将当前进度保存到第 83 号退出槽，并仅在磁盘写入与校验全部成功后退出游戏。"
                               : "Save current progress to Exit Slot #83 and exit only after disk verification succeeds.";
        return entry<U (*)(void *, unsigned, const char *, const void *, unsigned char, unsigned)>(0x23598b0)(
            mgr, kLabelExitTitle, body, &buttons, 0, kNativeAlertBgCritical2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

U pushAlertRaw(unsigned titleHash, const char *body, const void *buttons, unsigned bgPreset) {
    __try {
        void *mgr = entry<void *(*)()>(0x53d54b0)();
        if (!mgr)
            return 0;
        return entry<U (*)(void *, unsigned, const char *, const void *, unsigned char, unsigned)>(0x23598b0)(
            mgr, titleHash, body, buttons, 0, bgPreset);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

U pushReplayChoiceAlertSafe(const PendingReplayAlert &req) {
    // 3-button native Alert: Button 0 [A] = Continue Story, Button 1 [B] = Cancel, Button 2 [X] = Standalone Replay.
    struct AlertButtons {
        unsigned labels[5];
        unsigned char hold, pad[3];
    } buttons{{kLabelBtnContinue, kNativeBtnCancel, kLabelBtnStandalone, 0, 0}, 0, {}};
    static_assert(sizeof(AlertButtons) == 0x18);
    string body;
    if (useZh()) {
        body = format("{}\n检查点：{:08X}", req.title, req.checkpointHash);
        if (req.baseSlotId >= 0)
            body += format("（基础槽 #{:02}）", req.baseSlotId + 1);
        body += "\n\n• 继续主线：加载基础存档并在当前主线会话从该检查点继续\n• 独立重玩：进入原生重玩沙盒，完成后自动恢复主线进度";
    } else {
        body = format("{}\nCheckpoint: {:08X}", req.title, req.checkpointHash);
        if (req.baseSlotId >= 0)
            body += format(" (Base Slot #{:02})", req.baseSlotId + 1);
        body += "\n\n- Continue Story: restore base save and continue the live storyline from this checkpoint\n- Standalone Replay: launch sandboxed native replay (restores story afterward)";
    }
    return pushAlertRaw(kLabelReplayTitle, body.c_str(), &buttons, kNativeAlertBgInfo1);
}

void removeAlertSafe(void *mgr, U handle) {
    __try {
        if (mgr && handle)
            entry<void (*)(void *, U)>(0x2358900)(mgr, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool closeAllUiSafe() {
    __try {
        return entry<bool (*)()>(0x44f8570)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

U readAlertHandleSafe(void *payload) {
    __try {
        return payload ? rawAt<U>(payload, 8) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

unsigned readAlertBtnSafe(void *payload) {
    __try {
        return payload ? rawAt<unsigned>(payload, 0x10) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void openReplayModeAlert(unsigned missionScript, unsigned missionContentId, unsigned checkpointHash, int baseSlotId,
                         U baseSlotSeq, string title) {
    PendingReplayAlert req{true, missionScript, missionContentId, checkpointHash, baseSlotId, baseSlotSeq,
                           std::move(title)};
    U handle = pushReplayChoiceAlertSafe(req);
    if (handle) {
        lock_guard l(guard);
        pendingReplayAlert = std::move(req);
        replayAlertHandle = handle;
        log(format("replay-alert opened handle={:x} script={:08x} cp={:08x} baseSlot={}", handle, missionScript,
                   checkpointHash, baseSlotId));
    }
}

void handleLockFocused() {
    lock_guard l(guard);
    if (!tabs.live() || tabs.building || writing || deleting >= 0 || !db)
        return;
    const unsigned uiId = tabs.focusedUiId;
    if (isSlotUiId(uiId)) {
        int id = int(uiId - kSlotUiIdBase);
        db->toggle(id);
        tabs.pendingRowRefresh.store(true, memory_order_release);
        bool lockedNow = db->book.slots[id].locked != 0;
        noticeLocalized(format("救世干酒 · #{:02} {}", id + 1, lockedNow ? "已锁定/收藏" : "已解锁"),
                        format("Saviour Schnapps - #{:02} {}", id + 1, lockedNow ? "Locked" : "Unlocked"));
    } else if (isCheckpointUiId(uiId)) {
        int cpIdx = int(uiId - kCheckpointUiIdBase);
        bool pinned = db->toggleCheckpointLock(cpIdx);
        tabs.pendingRowRefresh.store(true, memory_order_release);
        noticeLocalized(format("救世干酒 · 检查点 {}", pinned ? "已收藏锁定" : "已取消收藏"),
                        format("Saviour Schnapps - Checkpoint {}", pinned ? "Pinned" : "Unpinned"));
    } else if (isReplayUiId(uiId)) {
        int mIdx = replayMissionFromUiId(uiId);
        bool pinned = db->toggleReplayPin(mIdx);
        tabs.pendingRowRefresh.store(true, memory_order_release);
        noticeLocalized(format("救世干酒 · 任务 {}", pinned ? "已收藏" : "已取消收藏"),
                        format("Saviour Schnapps - Mission {}", pinned ? "Pinned" : "Unpinned"));
    }
}

void handleSortFlip() {
    lock_guard l(guard);
    if (!tabs.live() || tabs.building || writing || deleting >= 0)
        return;
    sortAscending = !sortAscending;
    tabs.pendingTabReload.store(true, memory_order_release);
    noticeLocalized(sortAscending ? "救世干酒 · 排序：旧 → 新" : "救世干酒 · 排序：新 → 旧",
                    sortAscending ? "Saviour Schnapps - Sort: Oldest First" : "Saviour Schnapps - Sort: Newest First");
}

void handleMidMissionSaveTrigger() {
    if (replay::saveMidMissionCheckpoint()) {
        lock_guard l(guard);
        if (tabs.live())
            tabs.pendingTabReload.store(true, memory_order_release);
    }
}

bool readUiEventPairRaw(const uint32_t *msg, uint32_t &evType, uint32_t &evVal) {
    __try {
        evType = msg[0];
        evVal = msg[1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- Native UiEventMgr::Post Hook (0x01B96760): 100% event-driven fwui dispatcher ----
atomic<U> lastHotkeyLockAt{0};
atomic<U> lastHotkeySortAt{0};
atomic<U> lastHotkeyCpSaveAt{0};

void onUiEventPost(uintptr_t mgr, uint32_t channel, const uint32_t *msg) {
    if (ready && msg) {
        if (channel == kChanSaviour) {
            uint32_t evType = 0, evVal = 0;
            if (!readUiEventPairRaw(msg, evType, evVal))
                return;
            log(format("fwui-event ch=SAVIOUR_SCHNAPPS type={:08x} val={:08x}", evType, evVal));
            if (evType == kUiMsgPrevTab) {
                lock_guard l(guard);
                lastTabEventAt = now();
                tabs.choose(-1);
            } else if (evType == kUiMsgNextTab) {
                lock_guard l(guard);
                lastTabEventAt = now();
                tabs.choose(1);
            }
            return;
        }
        if (channel == kChanOpenReplay) {
            uint32_t evType = 0, evVal = 0;
            if (readUiEventPairRaw(msg, evType, evVal)) {
                log(format("fwui-event ch=SS_OPEN_REPLAY type={:08x} val={:08x}", evType, evVal));
                if (evType == kUiMsgAccepted) {
                    replayUiArmedAt.store(now(), memory_order_release);
                    replayUiArmed.store(true, memory_order_release);
                    log("game-menu Checkpoints clicked -> armed replayUiMode");
                }
            }
            return;
        }
        if (channel == kChanOpenExit) {
            uint32_t evType = 0, evVal = 0;
            if (readUiEventPairRaw(msg, evType, evVal)) {
                log(format("fwui-event ch=SS_OPEN_EXIT type={:08x} val={:08x}", evType, evVal));
                if (evType == kUiMsgAccepted) {
                    bool openNow = false;
                    {
                        lock_guard l(guard);
                        if (!exitAlertHandle && now() - lastAlertClosedAt >= 450)
                            openNow = true;
                    }
                    if (openNow) {
                        U handle = pushExitAlertSafe();
                        lock_guard l(guard);
                        exitAlertHandle = handle;
                        log(format("pause-menu exit-save alert opened handle={:x}", handle));
                    }
                }
            }
            return;
        }
        if (channel == kChanActLock) {
            const U t = now();
            if (t - lastHotkeyLockAt.load(memory_order_relaxed) >= 150) {
                lastHotkeyLockAt.store(t, memory_order_relaxed);
                log("fwui-event ch=SS_ACT_LOCK -> toggle lock/favorite");
                handleLockFocused();
            }
            return;
        }
        if (channel == kChanActSort) {
            const U t = now();
            if (t - lastHotkeySortAt.load(memory_order_relaxed) >= 150) {
                lastHotkeySortAt.store(t, memory_order_relaxed);
                log("fwui-event ch=SS_ACT_SORT -> flip sort");
                handleSortFlip();
            }
            return;
        }
        if (channel == kChanActCpSave) {
            const U t = now();
            if (t - lastHotkeyCpSaveAt.load(memory_order_relaxed) >= 250) {
                lastHotkeyCpSaveAt.store(t, memory_order_relaxed);
                log("fwui-event ch=SS_ACT_CP_SAVE -> save mid-mission checkpoint");
                handleMidMissionSaveTrigger();
            }
            return;
        }
    }
    uiEventPostFn(mgr, channel, msg);
}

U onUiRead(void *loader, void *out, const unsigned char *buf, int size, U a5, U a6) {
    vector<uint8_t> patched;
    const unsigned char *readBuf = buf;
    int readSize = size;
    if (ready && !uiHookOff.load() && buf && size >= 32 && size < (8 << 20)) {
        unsigned head = 0;
        if (ReadProcessMemory(GetCurrentProcess(), buf, &head, 4, nullptr) && head == 0x30464252u) {
            const char *b = reinterpret_cast<const char *>(buf);
            const char *e = b + size;
            static constexpr char kSaveLoad[] = "SCRN_SaveLoadGame";
            static constexpr char kHeader[] = "GRD_MenuHeader";
            static constexpr char kPauseStack[] = "STACK_Navigation_Root_Index";
            static constexpr char kGameStack[] = "STACK_Navigation_SaveGame_Index";
            if (search(b, e, kSaveLoad, kSaveLoad + sizeof(kSaveLoad) - 1) != e &&
                search(b, e, kHeader, kHeader + sizeof(kHeader) - 1) != e) {
                const bool forReplay = replayUiArmed.load(memory_order_acquire) &&
                                       (now() - replayUiArmedAt.load(memory_order_acquire) < 5000);
                if (rbf0::injectSaveLoadEnhancements(buf, size_t(size), patched, forReplay) && !patched.empty() &&
                    patched.size() < (8u << 20)) {
                    readBuf = patched.data();
                    readSize = int(patched.size());
                    log(format("saveload-ui native 4-tab + hotkeys injected replay={} ({} -> {} bytes)",
                               forReplay ? 1 : 0, size, readSize));
                }
            } else if (search(b, e, kPauseStack, kPauseStack + sizeof(kPauseStack) - 1) != e ||
                       search(b, e, kGameStack, kGameStack + sizeof(kGameStack) - 1) != e) {
                if (rbf0::injectPauseMenuEntries(buf, size_t(size), patched) && !patched.empty() &&
                    patched.size() < (8u << 20)) {
                    readBuf = patched.data();
                    readSize = int(patched.size());
                    log(format("pause-menu native Exit + Game/Checkpoints rows injected ({} -> {} bytes)", size,
                               readSize));
                }
            }
        }
    }
    return uiReadFn(loader, out, readBuf, readSize, a5, a6);
}

void onUiAttach(void *node, void *root, unsigned char first) {
    uiAttachFn(node, root, first);
    if (ready && !uiHookOff.load() && root) {
        lock_guard l(guard);
        const bool isReplay = replayUiMode ||
                              (replayUiArmed.load(memory_order_acquire) &&
                               now() - replayUiArmedAt.load(memory_order_acquire) < 5000);
        if (bindSaveLoadTabBarSafe(root)) {
            syncTabBarVisuals(isReplay ? 0u : activeTab, isReplay);
            log(format("saveload-ui 4-tab bar bound activeTab={} replay={}", isReplay ? 0u : activeTab,
                       isReplay ? 1 : 0));
        }
    }
}

// Secondary native fwui event fallback (zero polling): catches ItemNavigatePage if routed outside TabHeaderControl.
int onUiRoute(void *router, void *event) {
    if (ready && !uiHookOff.load() && event && vtableSafe(event) == (base + 0x6318be0)) {
        lock_guard l(guard);
        if (tabs.live() && now() - lastTabEventAt >= 80) {
            unsigned char dirByte = get<unsigned char>(event, 0x10);
            int dir = (dirByte == 0) ? -1 : 1;
            lastTabEventAt = now();
            tabs.choose(dir);
            return 1;
        }
    }
    return uiRouteFn(router, event);
}

void onAlertButton(void *mgr, void *payload) {
    const U handle = ready ? readAlertHandleSafe(payload) : 0;
    if (handle) {
        bool isExit = false;
        bool isReplay = false;
        PendingReplayAlert replayReq{};
        {
            lock_guard l(guard);
            if (handle == exitAlertHandle) {
                isExit = true;
                exitAlertHandle = 0;
                lastAlertClosedAt = now();
            } else if (handle == replayAlertHandle) {
                isReplay = true;
                replayReq = pendingReplayAlert;
                pendingReplayAlert = {};
                replayAlertHandle = 0;
                lastAlertClosedAt = now();
            }
        }
        if (isExit) {
            const unsigned btn = readAlertBtnSafe(payload);
            removeAlertSafe(mgr, handle);
            if (btn == kBtnA) {
                bool started = false;
                {
                    lock_guard l(guard);
                    if (deleting >= 0 || writing) {
                        enqueueToast(useZh() ? "救世干酒 · 当前有存档或删除正在进行，请稍候"
                                             : "Saviour Schnapps - Save or delete already in progress.");
                    } else if (db->book.slots[82].locked) {
                        enqueueToast(useZh() ? "救世干酒 · 第83号退出槽已锁定，请先解锁"
                                             : "Saviour Schnapps - Exit slot #83 is locked.");
                    } else {
                        exitWorkflowPending.store(true, memory_order_release);
                        request(Exit, ++exitRequestSeq, 0, 0, TriggerExit, "");
                        started = true;
                        enqueueToast(useZh() ? "救世干酒 · 正在写入退出槽并校验…"
                                             : "Saviour Schnapps - Writing and verifying Exit slot...");
                        log(format("exit-workflow confirmed seq={}", exitRequestSeq));
                    }
                }
                if (started)
                    closeAllUiSafe();
            } else {
                enqueueToast(useZh() ? "救世干酒 · 已取消保存并退出" : "Saviour Schnapps - Save & Exit cancelled.");
                log(format("exit-workflow cancelled btn={:08x}", btn));
            }
            return;
        }
        if (isReplay) {
            const unsigned btn = readAlertBtnSafe(payload);
            removeAlertSafe(mgr, handle);
            if (btn == kBtnA || btn == kBtnX) {
                const auto mode = (btn == kBtnX) ? replay::ReplayMode::Standalone : replay::ReplayMode::ContinueStory;
                if (replay::startReplayOrRestore(mode, replayReq.missionScript, replayReq.missionContentId,
                                                 replayReq.checkpointHash, replayReq.baseSlotId,
                                                 replayReq.baseSlotSeq)) {
                    closeAllUiSafe();
                }
            } else {
                enqueueToast(useZh() ? "救世干酒 · 已取消任务重玩" : "Saviour Schnapps - Mission Replay cancelled.");
            }
            return;
        }
    }
    alertBtnFn(mgr, payload);
}

void triggerVerifiedProcessExit() {
    log("exit-workflow verified on disk; terminating process cleanly (ExitProcess + 1200ms watchdog)");
    HANDLE wd = CreateThread(
        nullptr, 0,
        [](void *) -> DWORD {
            Sleep(1200);
            TerminateProcess(GetCurrentProcess(), 0);
            return 0;
        },
        nullptr, 0, nullptr);
    if (wd)
        CloseHandle(wd);
    ExitProcess(0);
}

} // namespace nativeui

bool useZhUi() { return nativeui::useZh(); }
const char *poolTitleUtf8(unsigned tab) { return nativeui::poolName(tab); }
void noticeUtf8(string s) { nativeui::enqueueToast(std::move(s)); }
void noticeLocalized(string zh, string en) { nativeui::enqueueToast(nativeui::useZh() ? std::move(zh) : std::move(en)); }
void drainNativeToasts() { nativeui::drainToasts(); }
void refreshSlotRow(void *row, int id, unsigned mode) { nativeui::formatSlotRow(row, id, mode); }
void refreshVanillaRow(void *row, unsigned slotId, unsigned mode) { nativeui::formatVanillaRow(row, slotId, mode); }
void refreshCheckpointRow(void *row, int cpIdx) { nativeui::formatCheckpointRow(row, cpIdx); }
void refreshReplayRow(void *row, int mIdx, int cpIdx) { nativeui::formatReplayRow(row, mIdx, cpIdx); }
void refreshLiveCpActionRow(void *row, bool actionRow) { nativeui::formatLiveCpActionRow(row, actionRow); }
void commitNativeUiNode(void *node) { nativeui::commitUiNodeRaw(node); }
void refreshEmptyTabBanner(void *menu, unsigned tab, unsigned mode, bool replayMode) {
    nativeui::formatEmptyTabBanner(menu, tab, mode, replayMode);
}
void syncNativeTabBar(unsigned tab, bool replayMode) { nativeui::syncTabBarVisuals(tab, replayMode); }
void clearNativeTabBar() { nativeui::clearTabBarCache(); }
