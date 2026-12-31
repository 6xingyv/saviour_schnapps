#include "native.hpp"
#include "mission_names.hpp"
#include "checkpoint.hpp"
#include "vm_patch.hpp"
#include "rbf0.hpp"
#include <MinHook.h>
#include <psapi.h>
#include <intrin.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <map>
#include <set>
#include "signatures.hpp"

namespace ss {
fs::path home;
recursive_mutex guard;
unique_ptr<Store> db;
atomic<bool> ready = false;
unsigned activeTab = 0, wantedTab = 0; // Save/Load: 0=Story, 1=Manual, 2=Auto, 3=Exit; Replay: 0=Mid-Mission, 1=Missions, 2=Live, 3=Pinned
int activeIoSlot = -1;                 // Logical Saviour Schnapps slot (0..82) currently routed via proxy slot 0
unsigned activeIoBank = 0;
bool activeIoLegacyJ83 = false;
bool activeIoOccupied = false;
bool activeIoConfirmPending = false;   // Waiting on native 0x28bc620 / 0x28bc720 Load/Save confirmation alert
U activeIoAt = 0;
U activeIoConfirmedAt = 0;             // Set when native confirmation alert explicitly returned Accept (2/3/4/5)
int focus = -1;
U now() { return GetTickCount64(); }
U nextTick = 0, nextRequest = 0;
bool precise = true, events = true;

void log(const string &s) {
    static mutex lock;
    lock_guard l(lock);
    ofstream(home / "SaviourSchnapps.log", ios::app) << now() << " " << s << "\n";
}

const char *poolTitleUtf8(unsigned tab);
void noticeUtf8(string s);
void noticeLocalized(string zh, string en);
bool useZhUi();
void clearActiveIoIfIdle();
bool normal(Ctx *c, int n = 0);

template <class T> T get(void *p, size_t offset) {
    T x{};
    SIZE_T read = 0;
    if (p)
        ReadProcessMemory(GetCurrentProcess(), static_cast<char *>(p) + offset, &x, sizeof x, &read);
    return read == sizeof x ? x : T{};
}

bool busy() {
    auto job = get<void *>(base, 0x78b2680);
    return !job || get<unsigned>(job, 8) == 1 || get<unsigned>(base, 0x78ccaec) != 0;
}

enum Kind { Story, Auto, Exit, Manual, Native };

struct Write {
    Kind kind;
    int id;
    unsigned bank;
    U before, start;
    Pose pose;
    bool opened = false;
    void *operation = nullptr;
    int completion = 0;
    U dataHash = 0, headerHash = 0;
    bool interrupted = false;
    U token = 0, event = 0;
    unsigned missionNode = 0;
    unsigned trigger = TriggerManual;
    string label;
    void *expected = nullptr;
    void *job = nullptr;
    bool workerDone = false;
    ExtPose ext{};
    string name() const { return kind == Native ? "SARC0015" : nameOf(id, bank); }
};

optional<Write> writing;
U transaction = 0;
thread_local U submitting = 0;
atomic<DWORD> scriptThread{};

struct RequestScope {
    U previous;
    explicit RequestScope(U token) : previous(exchange(submitting, token)) {}
    ~RequestScope() { submitting = previous; }
};

int deleting = -1;
U deleteAt = 0, deleteSerial = 0;
bool deleteIntent = false;
int deleteTarget = -1;

struct Read {
    int id = -1;
    Pose pose{};
    U selected = 0, opened = 0, spawn = 0, stable = 0;
    U serial = 0;
    void *operation = nullptr;
    bool pedKnown = false;
    bool vanillaOnly = false;
    bool findLogged = false;
    bool findPartnerLogged = false;
    bool bagGuardLogged = false;
    U pedLo = 0, pedHi = 0;
    ExtPose ext{};
};
Read loading;
U vanillaLoadReadAt = 0;
ExtPose cachedExt{};
U cachedExtAt = 0;
unsigned cachedExtChar = 0;

// Direct lock-free read of IS_LOADING_SCREEN_ACTIVE backing dword (verified at 0x4f862d0 -> [base + 0x7453ed0]).
bool loadingScreenNow() { return base && get<unsigned>(base, 0x7453ed0) != 0; }

void clearActiveIoIfIdle() {
    const U t = now();
    const bool loadPending = loading.selected && (t - loading.selected < 60000);
    const bool confirmAccepted = activeIoConfirmedAt && (t - activeIoConfirmedAt < 15000);
    if (!writing && deleting < 0 && !loading.opened && !loading.operation && !loadPending &&
        !activeIoConfirmPending && !confirmAccepted) {
        activeIoSlot = -1;
        activeIoLegacyJ83 = false;
        activeIoOccupied = false;
        activeIoConfirmedAt = 0;
        deleteIntent = false;
        deleteTarget = -1;
    }
}

Handler timer, autosave, mission, missionFlagFn, clockSet, respawn, findSpawn;
Handler deadFn, bustedFn, playingFn, slotCount, removeItemsFn, removeItemFn;
Handler moveItemFn, filledCarryFn, deleteCarriableFn;
Handler regStructFn, regCallbackFn, boostFn0, boostFn1, boostFn2, conditionFn;

struct SaveCallback {
    unsigned char kinds;
    unsigned char pad[3];
    unsigned script;
    unsigned delegateId;
};
static_assert(sizeof(SaveCallback) == 12);
struct SaveCallbackList {
    unsigned capacity, count;
    const SaveCallback *data;
};
void (*runCallbacksFn)(unsigned, const SaveCallback *, unsigned);
atomic<bool> vehicleStructSeen{false};
atomic<bool> vehicleCallbackKnown{false};
atomic<unsigned> vehicleCallbackScript{0}, vehicleCallbackDelegate{0};
constexpr U kAmbientVehicleSaveData = 0x9BE7E597C5321AD9ULL;

U screenAt = 0;
bool loadingScreen = false;
void (*reset)(), (*selectRow)(void *, void *), (*highlight)(void *, unsigned);

struct Info {
    const char *name, *label;
    unsigned count;
    U size, time;
    bool sync;
};
static_assert(sizeof(Info) == 48);
using Callback = bool (*)(const Info *, void *);
int (*listFn)(void *, void *, Callback), (*infoFn)(void *, const char *, void *, Callback),
    (*openFn)(void *, const char *, void **), (*delFn)(void *, const char *, void *);
unsigned char (*slotDamagedFn)(unsigned);
unsigned char (*slotEmptyFn)(unsigned);
int (*loadConfirmPollFn)();
int (*saveConfirmPollFn)();
int (*checkQuotaFn)(unsigned char, int);

struct ListCtx {
    void *user;
    Callback cb;
};

// Always hide Saviour Schnapps SS0* (and legacy J83*) containers from vanilla 16-slot enumeration.
bool filterListVanillaOnly(const Info *info, void *context) {
    auto &ctx = *static_cast<ListCtx *>(context);
    if (!info || !info->name)
        return ctx.cb(info, ctx.user);
    if (isOwnContainerName(info->name))
        return true;
    return ctx.cb(info, ctx.user);
}

struct ProxyInfoCtx {
    void *user;
    Callback cb;
    string expectedPhysical;
};

bool filterProxyInfo(const Info *info, void *context) {
    auto &ctx = *static_cast<ProxyInfoCtx *>(context);
    if (!info || !info->name)
        return ctx.cb(info, ctx.user);
    if (ctx.expectedPhysical == info->name) {
        Info copy = *info;
        copy.name = "SARC0000";
        return ctx.cb(&copy, ctx.user);
    }
    return ctx.cb(info, ctx.user);
}

int onList(void *p, void *user, Callback cb) {
    if (!ready || !cb)
        return listFn(p, user, cb);
    ListCtx ctx{user, cb};
    return listFn(p, &ctx, filterListVanillaOnly);
}

int onInfo(void *p, const char *n, void *user, Callback cb) {
    if (!ready || !n)
        return infoFn(p, n, user, cb);
    string physical;
    {
        lock_guard l(guard);
        if (activeIoSlot >= 0 && !writing && nativeRow(n) == 0)
            physical = activeIoLegacyJ83 ? legacyNameOf(activeIoSlot, activeIoBank) : nameOf(activeIoSlot, activeIoBank);
    }
    if (physical.empty())
        return infoFn(p, n, user, cb);
    ProxyInfoCtx ctx{user, cb, physical};
    return infoFn(p, physical.c_str(), cb ? &ctx : user, cb ? filterProxyInfo : nullptr);
}

thread_local bool updateOpen = false;

int onOpen(void *p, const char *n, void **out) {
    if (!ready || !n || updateOpen)
        return openFn(p, n, out);
    const bool readContainer = U(_ReturnAddress()) - U(base) == 0x28d180d && out;
    string physical = n;
    U serial = 0;
    int armedId = -1;
    bool armedFromSarc15 = false;
    int openedNativeRow = -1;
    {
        lock_guard l(guard);
        const int r = nativeRow(n);
        openedNativeRow = r;
        if (activeIoSlot >= 0 && !writing && r == 0) {
            int i = activeIoSlot;
            physical = activeIoLegacyJ83 ? legacyNameOf(i, activeIoBank) : nameOf(i, activeIoBank);
            auto e = db->book.slots[i];
            if (readContainer && loading.id == i && loading.serial == e.seq && now() - loading.selected < 90000) {
                loading.ext = db->extOf(i, e.seq);
                serial = e.seq;
                armedId = i;
            }
        } else if (readContainer && r == 15 && activeIoSlot < 0 && db && precise) {
            try {
                U ver = latest(folder(db->root, "SARC0015"));
                if (ver) {
                    U h = Image::read(db->root, "SARC0015", ver).hash();
                    int best = -1;
                    for (int i = 62; i < 83; ++i) {
                        const auto &e = db->book.slots[i];
                        if (e.seq && e.hash == h && e.pose.valid() &&
                            (best < 0 || e.seq > db->book.slots[best].seq))
                            best = i;
                    }
                    if (best >= 0) {
                        const auto &e = db->book.slots[best];
                        loading = {best, e.pose, now()};
                        loading.serial = e.seq;
                        loading.ext = db->extOf(best, e.seq);
                        serial = e.seq;
                        armedId = best;
                        armedFromSarc15 = true;
                    }
                }
            } catch (const exception &) {
            }
        }
    }
    int result = openFn(p, physical.c_str(), out);
    if (serial && result >= 0 && *out) {
        lock_guard l(guard);
        if (loading.serial == serial && !loading.opened) {
            loading.operation = reinterpret_cast<void *>(U(out) - 0xc0);
            log(format("load-open id={} serial={} physical={} sarc15={} pos=({:.2f},{:.2f},{:.2f}) bag={:x} partner={} vehs={}",
                       armedId, serial, physical, armedFromSarc15, loading.pose.x, loading.pose.y, loading.pose.z,
                       loading.ext.playerBagSlot, loading.ext.partner.valid, loading.ext.vehicleCount));
        }
    } else if (readContainer && !serial && openedNativeRow >= 0 && openedNativeRow <= 15 && result >= 0 && *out) {
        lock_guard l(guard);
        vanillaLoadReadAt = now();
    }
    return result;
}

bool (*readPollFn)(void *, bool *, unsigned *);

int onDelete(void *p, const char *n, void *async) {
    if (!ready || !n)
        return delFn(p, n, async);
    string physical = n;
    int target = -1;
    {
        lock_guard l(guard);
        int r = nativeRow(n);
        if (r == 0 && activeIoSlot >= 0) {
            int i = activeIoSlot;
            if (i < 0 || i >= 83 || i != deleteTarget || db->book.slots[i].locked ||
                db->book.isBaseSlotProtected(i) || writing || !deleteIntent)
                return E_ACCESSDENIED;
            target = deleting = i;
            deleteSerial = db->book.slots[i].seq;
            deleteAt = now();
            deleteIntent = false;
            physical = containerOf(i, db->book.slots[i]);
        } else if (deleteIntent && deleteTarget >= 0 && r >= 0) {
            return E_ACCESSDENIED;
        }
    }
    const int result = delFn(p, physical.c_str(), async);
    if (target >= 0 && result < 0) {
        lock_guard l(guard);
        if (deleting == target)
            deleting = -1;
        clearActiveIoIfIdle();
        log(format("delete rejected id={} result={:x}", target, unsigned(result)));
    }
    return result;
}

unsigned char onSlotDamaged(unsigned slotId) {
    const U ret = U(_ReturnAddress()) - U(base);
    if (ready && slotId == 0 && ret == 0x28bc5f5) {
        lock_guard l(guard);
        if (activeIoSlot >= 0)
            return activeIoOccupied ? 0u : 1u;
    }
    return slotDamagedFn(slotId);
}

unsigned char onSlotEmpty(unsigned slotId) {
    const U ret = U(_ReturnAddress()) - U(base);
    if (ready && slotId == 0 && (ret == 0x28bc7c3 || ret == 0x289b2b7)) {
        lock_guard l(guard);
        if (activeIoSlot >= 0)
            return activeIoOccupied ? 0u : 1u;
    }
    return slotEmptyFn(slotId);
}

// Authoritative Load/Delete confirmation poll (0x28bc620):
//   1 = dialog open, 2 = confirmed load, 3 = confirmed delete, 0/7 = cancelled/aborted.
int onLoadConfirmPoll() {
    const int res = loadConfirmPollFn();
    if (ready && res != 1) {
        lock_guard l(guard);
        if (activeIoConfirmPending) {
            activeIoConfirmPending = false;
            if (res == 2 || res == 3) {
                activeIoConfirmedAt = now();
                log(format("load-confirm accepted res={} slot={} bank={} leg={}", res, activeIoSlot, activeIoBank,
                           activeIoLegacyJ83 ? 1 : 0));
            } else if (!loading.opened && !loading.operation && deleting < 0) {
                loading = {};
                activeIoConfirmedAt = 0;
                deleteIntent = false;
                deleteTarget = -1;
                clearActiveIoIfIdle();
                log(format("load-confirm cancelled res={}", res));
            }
        }
    }
    return res;
}

// Authoritative Save/Overwrite/Delete confirmation poll (0x28bc720):
//   1 = waiting, 4 = confirmed delete, 5 = pre-save check succeeded (starts 0x28bc000 write),
//   0 = cancelled, 6 = pre-save check failed, 7 = aborted.
int onSaveConfirmPoll() {
    const int res = saveConfirmPollFn();
    if (ready && res != 1) {
        lock_guard l(guard);
        if (activeIoConfirmPending) {
            activeIoConfirmPending = false;
            if (res == 4 || res == 5) {
                activeIoConfirmedAt = now();
                log(format("save-confirm accepted res={} slot={} bank={}", res, activeIoSlot, activeIoBank));
            } else {
                const unsigned errCode = get<unsigned>(base, 0x692cf10);
                const int quotaRem = get<int>(base, 0x78b4acc);
                const unsigned listCnt = get<unsigned>(base, 0x9df77d0);
                if (writing && writing->kind == Manual && !writing->opened && !writing->expected && !busy())
                    writing.reset();
                if (deleting < 0 && !loading.opened && !loading.operation) {
                    activeIoConfirmedAt = 0;
                    deleteIntent = false;
                    deleteTarget = -1;
                    clearActiveIoIfIdle();
                }
                if (res == 6) {
                    noticeLocalized("救世干酒 · 手动保存预检失败，请检查磁盘空间后重试",
                                    "Saviour Schnapps - Manual save pre-check failed; please retry.");
                }
                log(format("save-confirm ended res={} err={} quotaRem={} listCnt={}", res, errCode, quotaRem, listCnt));
            }
        }
    }
    return res;
}

// Manual-save State 8/9 storage quota check (0x2895010):
// Xbox XGameSave enforces a small fixed title quota designed for 16 vanilla slots; with 83 Saviour Schnapps slots
// on PC storage, bypass the simulated Xbox cap when writing to our managed slots after verifying >= 64 MB real free
// space on the actual Windows drive.
int onCheckQuota(unsigned char startReq, int neededBytes) {
    if (ready && db) {
        bool ownSave = false;
        fs::path rootPath;
        {
            lock_guard l(guard);
            if (activeIoSlot >= 0 && writing && writing->kind == Manual) {
                ownSave = true;
                rootPath = db->root;
            }
        }
        if (ownSave) {
            ULARGE_INTEGER avail{};
            const bool hasSpace =
                GetDiskFreeSpaceExW(rootPath.c_str(), &avail, nullptr, nullptr) &&
                avail.QuadPart >= (64ULL << 20);
            if (hasSpace) {
                if (startReq)
                    return 1; // State 8 -> advance to State 9
                *reinterpret_cast<int *>(base + 0x78b4acc) = 64 * 1024 * 1024;
                return 0; // State 9 -> quota satisfied -> State 0x28940cf -> SaveConfirmPoll returns 5!
            }
        }
    }
    return checkQuotaFn(startReq, neededBytes);
}

bool normal(Ctx *c, int n) { return ready && c && (!n || (c->count == n && c->args)); }

#include "thumbs.hpp"
void pumpThumbUploads() { thumbs::pumpUiUpload(); }
#include "replay.hpp"
#include "tabs.inl"

bool onReadPoll(void *operation, bool *success, unsigned *size) {
    bool terminal = readPollFn(operation, success, size);
    if (ready && terminal && operation && success && size) {
        lock_guard l(guard);
        if (loading.operation == operation && loading.id >= 0) {
            if (*success && *size && loading.serial == db->book.slots[loading.id].seq &&
                now() - loading.selected < 90000) {
                loading.operation = nullptr;
                loading.opened = now();
                replay::noteBaseSlotLoaded(loading.id, loading.serial);
                if (replay::armed.active && replay::armed.baseLoadQueued && replay::armed.baseSlotId == loading.id)
                    replay::armed.baseLoadConfirmed = true;
                log(format("load verified serial={} size={}", loading.serial, *size));
            } else {
                loading = {};
                log("discarded failed or stale restore");
            }
            activeIoSlot = -1;
            activeIoLegacyJ83 = false;
            activeIoOccupied = false;
            activeIoConfirmPending = false;
            activeIoConfirmedAt = 0;
        }
    }
    return terminal;
}

void onReset() {
    U ret = U(_ReturnAddress()) - U(base);
    if (ready) {
        lock_guard l(guard);
        auto reason = get<unsigned>(base, 0x9df77c4);
        bool load = ret == 0x289cbf2 && reason == 1, save = ret == 0x289a0c3 && reason == 2;
        if ((load || save) && !tabs.building && !get<unsigned>(base, 0x78ccaec)) {
            if (writing && writing->kind == Manual && !writing->expected && !busy())
                writing.reset();
            if (!writing && deleting < 0) {
                if (save)
                    activeTab = 1;
                else if (activeTab >= 4)
                    activeTab = 0;
                wantedTab = activeTab;
                focus = -1;
                tabs.focusedRow = -1;
                tabs.focusedUiId = 0;
                loading = {};
                activeIoConfirmPending = false;
                activeIoConfirmedAt = 0;
                clearActiveIoIfIdle();
                log(format("query tab={} load={}", activeTab, load));
            }
        }
    }
    reset();
}

void onHighlight(void *menu, unsigned row) {
    highlight(menu, row);
    if (!ready)
        return;
    lock_guard l(guard);
    // Never clear activeIoSlot/loading/writing here: when a native Load/Save confirm dialog closes on Accept,
    // SCRN_SaveLoadGame briefly fires onHighlight before onClear/onOpen. Cancel is tracked authoritatively via
    // onLoadConfirmPoll (0x28bc620) and onSaveConfirmPoll (0x28bc720).
    const bool ioHandoff =
        activeIoConfirmPending || (activeIoSlot >= 0 && activeIoConfirmedAt && now() - activeIoConfirmedAt < 5000);
    if (!tabs.menu && !ioHandoff && tabs.clearedMenu != menu && get<unsigned>(menu, 0xf4) && now() > tabs.until) {
        clearActiveIoIfIdle();
        tabs.attach(menu, "highlight");
    }
    tabs.focusedRow = int(row);
    tabs.lastHighlightAt = now();
    unsigned count = get<unsigned>(menu, 0xf4);
    unsigned uiId = 0;
    if (row < count && count <= 256) {
        auto rows = get<void *>(menu, 0xf8);
        auto item = get<void *>(rows, size_t(row) * 8);
        if (item)
            uiId = get<unsigned>(item, 0x30);
    }
    tabs.focusedUiId = uiId;
    focus = isSlotUiId(uiId) ? int(uiId - kSlotUiIdBase) : -1;
}

void start(Kind kind, int i, Pose pose, U eventKey = 0, unsigned missionNode = 0, unsigned trigger = TriggerManual,
           string_view label = {}, ExtPose ext = {}) {
    if (i < 0 || i > 82 || db->book.slots[i].locked || writing)
        throw runtime_error("locked or busy");
    Write w{kind, i, db->book.slots[i].bank ^ 1, 0, now(), pose};
    w.before = latest(folder(db->root, w.name()));
    w.token = ++transaction;
    w.event = eventKey;
    w.missionNode = missionNode;
    w.trigger = trigger;
    w.label = string(label);
    w.ext = ext;
    writing = std::move(w);
    log(format("begin kind={} id={} container={} previous={} trigger={}", int(kind), i, writing->name(),
               writing->before, trigger));
}

struct Event {
    Kind kind;
    U key, due, expire;
    unsigned missionNode = 0;
    unsigned trigger = TriggerNone;
    string label;
};

deque<Event> queue;
set<U> activeMissionScripts;
atomic<bool> missionFlagActive{false};
bool failed = false, settle = false;
enum class Loss { none, suspected, death, arrest, missionFail, recovering };
Loss loss = Loss::none;
U lossEpoch = 0;
set<pair<Kind, U>> committedEvents;

bool protectedAuto() { return loss != Loss::none || settle || loading.spawn || loadingScreen; }

void request(Kind kind, U key, U delay = 0, unsigned missionNode = 0, unsigned trigger = TriggerNone,
             string label = {}) {
    if (kind == Auto && loss != Loss::none)
        return;
    if (queue.size() >= 12)
        return;
    if (kind != Exit && key && committedEvents.contains({kind, key}))
        return;
    if (kind == Story && key && db && db->book.hasCommittedKey(0, 32, key))
        return;
    if (kind == Auto && key && db && db->book.hasCommittedKey(62, 20, key))
        return;
    if (writing && writing->kind == kind && writing->event == key && key)
        return;
    if (any_of(queue.begin(), queue.end(), [&](const Event &e) { return e.kind == kind && e.key == key && key; }))
        return;
    Event ev{kind, key, now() + delay, now() + 45000, missionNode, trigger, std::move(label)};
    if (kind == Exit || kind == Story) {
        auto pos = find_if(queue.begin(), queue.end(),
                           [&](const Event &e) { return kind == Exit ? e.kind != Exit : e.kind == Auto; });
        queue.insert(pos, std::move(ev));
    } else {
        queue.push_back(std::move(ev));
    }
}

void tryDispatchQueuedSave(bool urgent);

void unsafe() {
    failed = true;
    if (writing && (writing->kind == Auto || writing->kind == Native || writing->kind == Exit))
        writing->interrupted = true;
    erase_if(queue, [](const Event &e) { return e.kind == Auto || e.kind == Exit; });
}

void beginLoss(Loss cause);
#include "flow.inl"

void onMission(Ctx *c) {
    if (normal(c, 1) && events && c->args[0]) {
        if (story.observeFast() && get<unsigned char>(base, 0x98f84a8) == 0)
            tryDispatchQueuedSave(true);
    }
    mission(c);
    if (!normal(c, 1) || !events)
        return;
    U script = call(0x445e0b0).lo(), key = (script << 32) | call(0x4468ff0).lo();
    lock_guard l(guard);
    if (c->args[0])
        activeMissionScripts.insert(key);
    else
        activeMissionScripts.erase(key);
    log(format("mission save-block flag={} script/thread={:x}", bool(c->args[0]), key));
}

void onMissionFlag(Ctx *c) {
    const bool turningOn = normal(c, 1) && events && c->args[0] != 0 && !missionFlagActive.load(memory_order_acquire);
    const bool turningOff = normal(c, 1) && events && c->args[0] == 0 && missionFlagActive.load(memory_order_acquire);
    if (turningOn) {
        if (story.observeFast())
            tryDispatchQueuedSave(true);
    }
    missionFlagFn(c);
    if (!normal(c, 1) || !events)
        return;
    bool on = c->args[0] != 0;
    missionFlagActive.store(on, memory_order_release);
    if (turningOff) {
        lock_guard l(guard);
        erase_if(queue, [](const Event &e) { return e.kind == Story; });
    }
    log(format("SET_MISSION_FLAG={}", on));
}

void tracePending(const char *edge) {
    auto program = sharedProgram.load(memory_order_acquire);
    auto controller = storyController.load(memory_order_acquire);
    if (!controller || !program || typeOfObj(controller) != record(program, 17881))
        return;
    auto manager = field(controller, 0x18);
    if (!manager || typeOfObj(manager) != record(program, 8660))
        return;
    auto count = field<int>(manager, 0x38);
    auto scheduled = field<unsigned char>(manager, 0x3f);
    auto cross = field<unsigned char>(manager, 0x40);
    if (field(controller, 0x18) == manager && typeOfObj(manager) == record(program, 8660))
        log(format("loss={} {} pending={} scheduled={} cross={}", lossEpoch, edge, count, scheduled, cross));
}

optional<unsigned> playerState() {
    auto owner = get<void *>(base, 0xab56e38);
    unsigned key = get<unsigned>(owner, 0x9c);
    if ((key & 0x3e0000u) != 0x60000u)
        return {};
    auto stride = get<unsigned>(base, 0xabbeecc);
    auto map = get<void *>(base, 0xabbeed8);
    auto pool = get<void *>(base, 0xabbeee8);
    if (!stride || !map || !pool)
        return {};
    auto offset = 2ULL * (0x33ULL + (key & 0x1ffffULL) * stride);
    WORD index = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), static_cast<char *>(map) + offset, &index, sizeof index, nullptr) ||
        index == 0xffff)
        return {};
    auto first = get<unsigned char *>(pool, 0x330);
    auto width = get<U>(pool, 0x338);
    if (!first || width < 0x1088 || width > 0x1000000)
        return {};
    auto info = get<unsigned char *>(first, width * index + 0x1080);
    unsigned value = 0;
    if (!info || !ReadProcessMemory(GetCurrentProcess(), info + 0xb8, &value, sizeof value, nullptr) ||
        owner != get<void *>(base, 0xab56e38) || key != get<unsigned>(owner, 0x9c) ||
        info != get<unsigned char *>(first, width * index + 0x1080))
        return {};
    return value;
}

void beginLoss(Loss cause) {
    if (loss == cause || (cause == Loss::suspected && loss != Loss::none))
        return;
    if (loss == Loss::none || loss == Loss::recovering)
        ++lossEpoch;
    loss = cause;
    loading = {};
    unsafe();
    tracePending("blocked");
    log(format("player transition loss={} state={}", lossEpoch, int(loss)));
}

void onDead(Ctx *c) {
    deadFn(c);
    if (normal(c)) {
        lock_guard l(guard);
        beginLoss(playerState() == 1u ? Loss::death : Loss::suspected);
    }
}

void onBusted(Ctx *c) {
    bustedFn(c);
    if (normal(c)) {
        lock_guard l(guard);
        beginLoss(playerState() == 2u ? Loss::arrest : Loss::suspected);
    }
}

void onPlaying(Ctx *c) {
    playingFn(c);
    if (normal(c)) {
        lock_guard l(guard);
        if (loss != Loss::none && playerState() == 0u)
            loss = Loss::recovering;
    }
}

bool loadCarriableGuardActive() {
    if (!precise)
        return false;
    const U t = now();
    if (loading.spawn && t - loading.spawn < 30000)
        return true;
    if (loadingScreen || loadingScreenNow()) {
        if (loading.opened && t - loading.opened < 90000)
            return true;
        if (vanillaLoadReadAt && t - vanillaLoadReadAt < 90000)
            return true;
    }
    return false;
}

bool stashGuardActive(unsigned invId) {
    if ((invId & 0xFFFFFFF0u) != 0xC0000000u)
        return false;
    return loadCarriableGuardActive();
}

void inventoryCount(Ctx *c) {
    slotCount(c);
    if (!normal(c, 3) || !c->result)
        return;
    unsigned inv = unsigned(c->args[0]), slotId = unsigned(c->args[2]);
    if (slotId != 0x7a78c04du && slotId != 0x1d2757a5u && slotId != 0x2ae8f328u && slotId != 0xb0d77466u)
        return;
    lock_guard l(guard);
    if (stashGuardActive(inv))
        *c->result = 0;
}

void onRemoveItems(Ctx *c) {
    if (normal(c, 2) && c->result) {
        lock_guard l(guard);
        if (stashGuardActive(unsigned(c->args[0]))) {
            *c->result = 0;
            return;
        }
    }
    removeItemsFn(c);
}

void onRemoveItem(Ctx *c) {
    if (normal(c, 2) && c->result) {
        lock_guard l(guard);
        if (stashGuardActive(unsigned(c->args[0]))) {
            *c->result = 0;
            return;
        }
    }
    removeItemFn(c);
}

void onMoveItem(Ctx *c) {
    if (normal(c, 2) && c->result) {
        bool block = false;
        {
            lock_guard l(guard);
            block = stashGuardActive(unsigned(c->args[0]));
            if (block && !loading.bagGuardLogged) {
                loading.bagGuardLogged = true;
                log(format("stash-guard blocked inventory move inv={:x}", unsigned(c->args[0])));
            }
        }
        if (block) {
            *c->result = 0;
            return;
        }
    }
    moveItemFn(c);
}

thread_local bool inCarriableHook = false;

void onFilledCarrySlots(Ctx *c) {
    if (normal(c, 2) && c->result && !inCarriableHook) {
        bool active = false;
        unsigned partnerHash = 0;
        {
            lock_guard l(guard);
            active = loadCarriableGuardActive();
            partnerHash = loading.ext.partner.valid ? loading.ext.partner.charHash : 0u;
        }
        if (active) {
            inCarriableHook = true;
            Val q{c->args[0], c->args[1]};
            Val pl = player();
            Val pt = resolvePartnerPed(partnerHash);
            bool match = q.valid() && ((exists(pl) && q == pl) || (exists(pt) && q == pt));
            inCarriableHook = false;
            if (match) {
                lock_guard l(guard);
                if (!loading.bagGuardLogged) {
                    loading.bagGuardLogged = true;
                    log("carriable-guard hid filled carry slots during load");
                }
                *c->result = 0;
                return;
            }
        }
    }
    filledCarryFn(c);
}

void onDeleteCarriable(Ctx *c) {
    if (normal(c, 1) && c->args[0] && !inCarriableHook) {
        bool active = false;
        unsigned partnerHash = 0;
        {
            lock_guard l(guard);
            active = loadCarriableGuardActive();
            partnerHash = loading.ext.partner.valid ? loading.ext.partner.charHash : 0u;
        }
        if (active) {
            inCarriableHook = true;
            Val ent = get<Val>(reinterpret_cast<void *>(c->args[0]), 0);
            bool block = false;
            unsigned itemHash = 0;
            if (exists(ent)) {
                Val pl = player();
                Val pt = resolvePartnerPed(partnerHash);
                Val carPed = carrierAsPed(ent);
                if (carPed.valid() && ((exists(pl) && carPed == pl) || (exists(pt) && carPed == pt)))
                    block = true;
                if (!block && exists(pl) &&
                    (attachedAtSlot(pl, kSlotDuffleBack) == ent || attachedAtSlot(pl, kSlotLeftHand) == ent))
                    block = true;
                if (!block && exists(pt) &&
                    (attachedAtSlot(pt, kSlotDuffleBack) == ent || attachedAtSlot(pt, kSlotLeftHand) == ent))
                    block = true;
                if (block)
                    itemHash = objectItemHash(ent);
            }
            inCarriableHook = false;
            if (block) {
                log(format("carriable-delete blocked item={:x}", itemHash));
                return;
            }
        }
    }
    deleteCarriableFn(c);
}

void onRegStruct(Ctx *c) {
    if (normal(c, 4) && c->args[3]) {
        U handle = get<U>(reinterpret_cast<void *>(c->args[3]), 0x10);
        U typePtr = handle & ~7ULL;
        if ((handle & 3u) != 1u && typePtr &&
            get<U>(reinterpret_cast<void *>(typePtr), 0x10) == kAmbientVehicleSaveData)
            vehicleStructSeen.store(true, memory_order_release);
    }
    regStructFn(c);
}

void onRegCallback(Ctx *c) {
    bool isVeh = vehicleStructSeen.exchange(false, memory_order_acq_rel) && normal(c, 2) && unsigned(c->args[1]) == 7u;
    regCallbackFn(c);
    if (!isVeh || !base)
        return;
    auto list = reinterpret_cast<const SaveCallbackList *>(base + 0x7bc4788);
    if (!list->count || !list->data)
        return;
    const SaveCallback &last = list->data[list->count - 1u];
    vehicleCallbackScript.store(last.script, memory_order_release);
    vehicleCallbackDelegate.store(last.delegateId, memory_order_release);
    vehicleCallbackKnown.store(true, memory_order_release);
    log(format("vehicle save callback bound script={:08x} delegate={:08x}", last.script, last.delegateId));
}

void onRunCallbacks(unsigned count, const SaveCallback *list, unsigned kind) {
    unsigned k = kind & 0xffu;
    unsigned at = count;
    bool redirect = false;
    {
        lock_guard l(guard);
        redirect = precise && loading.opened && loading.pose.valid() && now() - loading.opened < 120000;
    }
    if (redirect && (k & 4u) && !(k & 3u) && vehicleCallbackKnown.load(memory_order_acquire) && list) {
        unsigned scr = vehicleCallbackScript.load(memory_order_relaxed);
        unsigned del = vehicleCallbackDelegate.load(memory_order_relaxed);
        for (at = 0; at < count; ++at)
            if (list[at].script == scr && list[at].delegateId == del && (list[at].kinds & 2u))
                break;
    }
    if (at >= count) {
        runCallbacksFn(count, list, kind);
        return;
    }
    runCallbacksFn(at, list, kind);
    runCallbacksFn(1u, list + at, 2u);
    runCallbacksFn(count - at - 1u, list + at + 1u, kind);
    log(format("vehicle save callback invoked as checkpoint kind=2 (was {})", k));
}

void handleBoost(int b, Ctx *c, Handler orig) {
    if (normal(c, 4) && !ownBoostCall.load(memory_order_relaxed)) {
        bool on = unsigned(c->args[2]) != 0u;
        auto &e = trackedBoost[b];
        if (on || (e.pedLo.load() == c->args[0] && e.pedHi.load() == c->args[1])) {
            e.pedLo.store(c->args[0], memory_order_relaxed);
            e.pedHi.store(c->args[1], memory_order_relaxed);
            e.on.store(on, memory_order_relaxed);
        }
        if (on)
            scriptBoosts.fetch_or(1u << b, memory_order_relaxed);
    }
    orig(c);
}

void onBoost0(Ctx *c) { handleBoost(0, c, boostFn0); }
void onBoost1(Ctx *c) { handleBoost(1, c, boostFn1); }
void onBoost2(Ctx *c) { handleBoost(2, c, boostFn2); }

constexpr unsigned joaatLower(const char *s) {
    unsigned h = 0;
    for (; *s; ++s) {
        h += static_cast<unsigned char>(*s);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

void onCondition(Ctx *c) {
    if (normal(c, 2)) {
        unsigned cond = unsigned(c->args[1]);
        unsigned bits = cond == joaatLower("hungry") ? 1u
                        : cond == joaatLower("tired") ? 2u
                        : cond == 0xC277344Cu         ? 3u
                                                      : 0u;
        if (bits)
            conditionFlags.fetch_or(bits, memory_order_relaxed);
    }
    conditionFn(c);
}

#include "writer.inl"
#include "strip.inl"

void onSelect(void *menu, void *event) {
    if (ready) {
        bool invokeProxy = false;
        bool proxyLoad = false;
        bool proxyAlt = false;
        bool openReplayDialog = false;
        unsigned rpScript = 0, rpContent = 0, rpCp = 0;
        int rpBaseSlot = -1;
        U rpBaseSeq = 0;
        string rpTitle;
        bool triggerSaveCp = false;

        try {
            lock_guard l(guard);
            if (tabs.building || deleting >= 0 || wantedTab != activeTab || now() < tabs.until)
                return;
            if (tabs.lastHighlightAt && now() - tabs.lastHighlightAt < 320)
                return;

            unsigned rowIdx = get<unsigned>(event, 0x28);
            unsigned count = get<unsigned>(menu, 0xf4);
            if (rowIdx >= count || count > 256)
                return;
            auto rows = get<void *>(menu, 0xf8);
            auto item = get<void *>(rows, size_t(rowIdx) * 8);
            if (!item)
                return;

            unsigned uiId = get<unsigned>(item, 0x30);
            bool load = get<unsigned>(menu, 0x208) == 1;
            bool alt = get<U>(event, 0x18) != 0;

            deleteIntent = false;
            deleteTarget = -1;
            loading = {};

            if (uiId == kUiIdSaveLiveCp) {
                triggerSaveCp = true;
            } else if (uiId == kUiIdLiveStatus) {
                return;
            } else if (isCheckpointUiId(uiId)) {
                int cpIdx = int(uiId - kCheckpointUiIdBase);
                if (alt) {
                    if (db->deleteCheckpoint(cpIdx)) {
                        thumbs::onCheckpointDeleted(cpIdx);
                        tabs.pendingTabReload.store(true, memory_order_release);
                        noticeLocalized("救世干酒 · 已删除任务中途检查点存档",
                                        "Saviour Schnapps - Mid-mission checkpoint deleted.");
                    } else {
                        noticeLocalized("救世干酒 · 检查点已收藏锁定，无法删除",
                                        "Saviour Schnapps - Checkpoint is pinned/locked.");
                    }
                    return;
                }
                const auto c = db->book.checkpoints[cpIdx];
                if (!c.seq)
                    return;
                openReplayDialog = true;
                rpScript = c.missionScriptHash;
                rpContent = c.missionContentId;
                rpCp = c.checkpointHash;
                rpBaseSlot = c.baseSlotId;
                rpBaseSeq = c.baseSlotSeq;
                rpTitle = c.missionName[0] ? string(c.missionName)
                                           : replay::resolveMissionLabel(c.missionScriptHash, c.missionContentId);
            } else if (isReplayUiId(uiId)) {
                if (alt)
                    return;
                int mIdx = replayMissionFromUiId(uiId);
                int cpIdx = replayCpFromUiId(uiId);
                if (mIdx < 0 || mIdx >= kMaxReplayMissions)
                    return;
                const auto &m = db->book.replays[mIdx];
                if (!m.missionScriptHash || cpIdx < 0 || unsigned(cpIdx) >= m.cpCount)
                    return;
                openReplayDialog = true;
                rpScript = m.missionScriptHash;
                rpContent = m.missionContentId;
                rpCp = m.cpHashes[cpIdx];
                rpBaseSlot = m.lastBaseSlotId;
                rpBaseSeq = m.lastBaseSlotSeq;
                rpTitle = m.missionName[0] ? string(m.missionName)
                                           : replay::resolveMissionLabel(m.missionScriptHash, m.missionContentId);
            } else if (uiId < kSlotUiIdBase) {
                // Preserved vanilla SARC0000..SARC0015 row.
                if (!load && !alt)
                    return;
                activeIoSlot = -1;
                activeIoLegacyJ83 = false;
                activeIoOccupied = false;
                activeIoConfirmPending = false;
                activeIoConfirmedAt = 0;
                tabs.close("select-vanilla");
                tabs.until = now() + 500;
            } else if (isSlotUiId(uiId)) {
                int i = int(uiId - kSlotUiIdBase);
                if (writing && writing->kind == Manual && !writing->expected && !busy())
                    writing.reset();
                if (i < 0 || i >= 83 || writing || ((alt || !load) && db->book.slots[i].locked)) {
                    noticeLocalized("救世干酒 · 槽位已锁定、不可用或保存忙",
                                    "Saviour Schnapps - Slot is locked, unavailable, or busy.");
                    return;
                }
                if (alt) {
                    if (db->book.isBaseSlotProtected(i)) {
                        noticeLocalized("救世干酒 · 该槽位正被任务中途检查点引用，请先删除对应检查点",
                                        "Saviour Schnapps - Slot is referenced by a mid-mission checkpoint.");
                        return;
                    }
                    if (!db->matches(i))
                        return;
                    deleteTarget = i;
                    deleteIntent = true;
                    activeIoSlot = i;
                    activeIoBank = db->book.slots[i].bank;
                    activeIoLegacyJ83 = db->book.slots[i].legacyJ83 != 0;
                    activeIoOccupied = true;
                    activeIoAt = now();
                } else if (load) {
                    if (!db->matches(i)) {
                        noticeLocalized("救世干酒 · 存档文件与索引校验不符",
                                        "Saviour Schnapps - Save file does not match index.");
                        return;
                    }
                    loading = {i, db->book.slots[i].pose, now()};
                    loading.serial = db->book.slots[i].seq;
                    loading.ext = db->extOf(i, db->book.slots[i].seq);
                    activeIoSlot = i;
                    activeIoBank = db->book.slots[i].bank;
                    activeIoLegacyJ83 = db->book.slots[i].legacyJ83 != 0;
                    activeIoOccupied = true;
                    activeIoAt = now();
                } else {
                    if (i < 32 || i >= 62) {
                        noticeLocalized("救世干酒 · 请切换到「手动」标签页保存",
                                        "Saviour Schnapps - Switch to the Manual tab to save.");
                        return;
                    }
                    bool occ = (db->book.slots[i].seq != 0);
                    start(Manual, i, Pose{}, 0, 0, TriggerManual, "");
                    activeIoSlot = i;
                    activeIoBank = writing->bank;
                    activeIoLegacyJ83 = false;
                    activeIoOccupied = occ;
                    activeIoAt = now();
                }
                activeIoConfirmPending = true;
                activeIoConfirmedAt = 0;
                log(format("select-slot id={} load={} alt={} occ={} bank={} leg={}", i, load, alt, activeIoOccupied,
                           activeIoBank, activeIoLegacyJ83 ? 1 : 0));
                tabs.close("select");
                tabs.until = now() + 500;
                invokeProxy = true;
                proxyLoad = load;
                proxyAlt = alt;
            }
        } catch (const exception &e) {
            log(e.what());
            return;
        }

        if (triggerSaveCp) {
            nativeui::handleMidMissionSaveTrigger();
            return;
        }
        if (openReplayDialog) {
            nativeui::openReplayModeAlert(rpScript, rpContent, rpCp, rpBaseSlot, rpBaseSeq, std::move(rpTitle));
            return;
        }
        if (invokeProxy) {
            if (proxyLoad)
                entry<void (*)(unsigned, unsigned)>(0x28bc5e0)(0u, proxyAlt ? 1u : 0u);
            else
                entry<void (*)(unsigned, unsigned)>(0x28bc700)(0u, proxyAlt ? 1u : 0u);
            return;
        }
    }
    selectRow(menu, event);
}

void onAuto(Ctx *c) {
    if (!normal(c) || !c->result) {
        autosave(c);
        return;
    }
    auto p = player();
    auto state = playerState();
    bool danger = dangerous(p) || state == 1u || state == 2u;
    U token = 0;
    {
        lock_guard l(guard);
        if (danger && exists(p))
            beginLoss(state == 1u ? Loss::death : state == 2u ? Loss::arrest : Loss::suspected);
        if (danger || protectedAuto() || writing || tabs.building || deleting >= 0) {
            *c->result = 0;
            log(format("native save deferred loss={} state={} settle={}", lossEpoch, int(loss), settle));
            return;
        }
        try {
            int i = db->book.next(62, 20);
            if (i >= 0) {
                Pose snap = precise ? capture(p) : Pose{};
                ExtPose snapExt = (precise && snap.valid()) ? captureExt(p, snap) : ExtPose{};
                start(Native, i, snap, 0, 0, TriggerAutoNative, "", snapExt);
                token = writing->token;
                thumbs::requestCaptureForWrite(token, true);
            }
        } catch (const exception &e) {
            log(e.what());
        }
    }
    RequestScope scope(token);
    autosave(c);
    lock_guard l(guard);
    if (writing && writing->token == token && (!*c->result || !writing->job))
        writing.reset();
}

void onSpawn(Ctx *c) {
    respawn(c);
    if (!normal(c) || !c->result)
        return;
    lock_guard l(guard);
    extras.close();
    cachedExt = {};
    cachedExtAt = 0;
    cachedExtChar = 0;
    activeMissionScripts.clear();
    queue.clear();
    story.resetForLoad();
    sleepPhase = SleepPhase::Idle;
    sleepSoundId = -1;
    sleepWakeGoalCleared = false;
    settle = false;
    failed = false;
    for (auto &b : trackedBoost)
        b.on.store(false, memory_order_relaxed);
    if (loss != Loss::none && playerState() == 0u)
        loss = Loss::recovering;

    const U t = now();
    const bool liveScreen = loadingScreenNow() || call(0x3cce040).lo() != 0;
    if (liveScreen) {
        loadingScreen = true;
        screenAt = t;
    }
    const bool inLoad = liveScreen || loadingScreen || (screenAt && t - screenAt < 60000);
    float eng[3]{};
    memcpy(eng, c->result, 12);

    if (precise && loading.opened && t - loading.opened < 180000 && loading.pose.valid() &&
        (inLoad || t - loading.opened < 30000)) {
        committedEvents.clear();
        vanillaLoadReadAt = 0;
        loading.spawn = t;
        loading.stable = 0;
        loading.pedKnown = false;
        loading.vanillaOnly = false;
        loading.findLogged = false;
        loading.findPartnerLogged = false;
        auto pos = xyz(loading.pose);
        memcpy(c->result, &pos, 12);
        log(format("bound respawn id={} saved=({:.2f},{:.2f},{:.2f}) engine=({:.2f},{:.2f},{:.2f}) air={} water={} live={}",
                   loading.id, loading.pose.x, loading.pose.y, loading.pose.z, eng[0], eng[1], eng[2],
                   loading.pose.airborne, loading.pose.water, liveScreen));
        return;
    }
    if (precise && inLoad && isfinite(eng[0]) && isfinite(eng[1]) && isfinite(eng[2]) &&
        (fabsf(eng[0]) + fabsf(eng[1]) > 1.0f)) {
        committedEvents.clear();
        vanillaLoadReadAt = 0;
        loading = {};
        loading.spawn = t;
        loading.vanillaOnly = true;
        log(format("bound vanilla respawn engine=({:.2f},{:.2f},{:.2f}) live={}", eng[0], eng[1], eng[2], liveScreen));
        return;
    }
    if (loading.opened || loading.selected)
        log(format("onSpawn skipped id={} opened={} inLoad={} valid={}", loading.id, loading.opened != 0, inLoad,
                   loading.pose.valid()));
    vanillaLoadReadAt = 0;
    loading = {};
}

void onFind(Ctx *c) {
    if (normal(c, 10) && c->result) {
        bool active = false;
        bool hasPartner = false;
        unsigned partnerHash = 0;
        {
            lock_guard l(guard);
            if (loading.spawn && now() - loading.spawn < 30000) {
                active = true;
                hasPartner = loading.ext.partner.valid != 0;
                partnerHash = loading.ext.partner.charHash;
            }
        }
        if (active) {
            float pos[3]{};
            memcpy(pos, c->args + 3, 12);
            if (isfinite(pos[0]) && isfinite(pos[1])) {
                Val qPed{c->args[1], c->args[2]};
                Val pl = player();
                Val pt = hasPartner ? resolvePartnerPed(partnerHash) : Val{};
                bool isPlayer = exists(pl) && qPed == pl;
                bool isPartner = hasPartner && exists(pt) && qPed == pt;
                if (!isPlayer && !exists(pl)) {
                    lock_guard l(guard);
                    if (!loading.pedKnown) {
                        loading.pedLo = qPed.a;
                        loading.pedHi = qPed.b;
                        loading.pedKnown = true;
                        isPlayer = true;
                    } else if (qPed.a == loading.pedLo && qPed.b == loading.pedHi) {
                        isPlayer = true;
                    }
                }
                if (isPlayer || isPartner) {
                    lock_guard l(guard);
                    if (isPlayer && !loading.findLogged) {
                        loading.findLogged = true;
                        log(format("onFind blocked player relocation vanilla={} near=({:.1f},{:.1f},{:.1f})",
                                   loading.vanillaOnly, pos[0], pos[1], pos[2]));
                    } else if (isPartner && !loading.findPartnerLogged) {
                        loading.findPartnerLogged = true;
                        log(format("onFind blocked partner relocation near=({:.1f},{:.1f},{:.1f})",
                                   pos[0], pos[1], pos[2]));
                    }
                    *c->result = 0;
                    return;
                }
            }
        }
    }
    findSpawn(c);
}

void tryDispatchQueuedSave(bool urgent) {
    unique_lock l(guard, try_to_lock);
    if (!l)
        return;
    U t = now();
    if (loadingScreen || call(0x3cce040).lo() != 0)
        return;
    auto p = player();
    if (!exists(p))
        return;
    auto state = playerState();
    if (state == 1u || state == 2u || dangerous(p) || !visible())
        return;
    erase_if(queue, [&](const Event &e) { return e.expire < t; });
    auto blocked = [&] {
        if (queue.empty() || deleting >= 0 || tabs.building || tabs.live() || writing || busy())
            return true;
        const auto &front = queue.front();
        if (!urgent && front.kind == Auto && t < nextRequest)
            return true;
        if (front.kind != Exit && protectedAuto())
            return true;
        if (get<unsigned char>(base, 0x98f84a8) != 0)
            return true;
        return false;
    };
    if (blocked())
        return;
    l.unlock();
    bool pending = call(0x44600c0).lo() != 0;
    l.lock();
    if (pending || blocked() || player() != p || dangerous(p))
        return;
    auto event = queue.front();
    if (!urgent && t < event.due)
        return;
    int i = event.kind == Exit ? 82 : event.kind == Story ? db->book.next(0, 32) : db->book.next(62, 20);
    if (i < 0 || db->book.slots[i].locked) {
        queue.pop_front();
        if (event.kind == Exit) {
            nativeui::exitWorkflowPending.store(false, memory_order_release);
            noticeLocalized("救世干酒 · 退出槽已锁定，已取消退出",
                            "Saviour Schnapps - Exit slot locked, exit cancelled.");
        } else {
            noticeLocalized("救世干酒 · 没有可用槽位", "Saviour Schnapps - No unlocked slot available.");
        }
        return;
    }
    Pose snap = precise ? capture(p) : Pose{};
    ExtPose snapExt = (precise && snap.valid()) ? captureExt(p, snap) : ExtPose{};
    start(event.kind, i, snap, event.key, event.missionNode, event.trigger, event.label, snapExt);
    const U token = writing->token;
    thumbs::requestCaptureForWrite(token, true);
    RequestScope scope(token);
    nextRequest = t + 2000;
    l.unlock();
    bool ok = invoke(autosave).lo() != 0;
    l.lock();
    if (!writing || writing->token != token)
        return;
    if (!ok || !writing->job) {
        bool wasExit = (writing->kind == Exit);
        writing.reset();
        if (wasExit) {
            nativeui::exitWorkflowPending.store(false, memory_order_release);
            noticeLocalized("救世干酒 · 无法启动退出存档，已取消退出",
                            "Saviour Schnapps - Failed to start Exit save.");
            log("exit-workflow failed to enqueue native autosave");
        }
        return;
    }
    if (!queue.empty() && queue.front().kind == event.kind && queue.front().key == event.key)
        queue.pop_front();
}

void tick() {
    unique_lock l(guard, try_to_lock);
    if (!l || now() < nextTick)
        return;
    U t = now();
    nextTick = t + 100;
    loadingScreen = loadingScreenNow() || call(0x3cce040).lo() != 0;
    if (loadingScreen) {
        thumbs::setLiveCaptureAllowed(false);
        loading.stable = 0;
        screenAt = t;
        return;
    }
    auto p = player();
    if (!exists(p)) {
        thumbs::setLiveCaptureAllowed(false);
        loading.stable = 0;
        return;
    }
    auto state = playerState();
    if (state == 1u || state == 2u || dangerous(p)) {
        thumbs::setLiveCaptureAllowed(false);
        loading.stable = 0;
        beginLoss(state == 1u ? Loss::death : state == 2u ? Loss::arrest : Loss::suspected);
        return;
    }
    if (!visible()) {
        thumbs::setLiveCaptureAllowed(false);
        loading.stable = 0;
        return;
    }
    thumbs::setLiveCaptureAllowed(!loading.spawn && !pauseMenuVisible() && !fadedOut());
    if (loading.spawn) {
        if (t - loading.spawn > 45000) {
            extras.releaseHold(p);
            loading = {};
            return;
        }
        if (loading.vanillaOnly) {
            if (!loading.stable)
                loading.stable = t;
            if (t - loading.stable > 1500) {
                loading = {};
                log("vanilla in-place spawn settled");
            }
            return;
        }
        if (model(p) != loading.pose.model || (get<unsigned char>(base, 0x7bc37f9) & 4)) {
            loading.stable = 0;
            return;
        }
        auto pos = xyz(loading.pose);
        call(0x4469e80, {pos.a, pos.b});
        if (loading.pose.airborne || loading.pose.water) {
            extras.saved = loading.pose;
            extras.since = t;
            extras.holdForSpecialPhase(p);
        }
        if (!loading.stable)
            loading.stable = t;
        if (t - loading.stable > 1200 && call(0x3c0ce60, {p.a, p.b}).lo()) {
            bool held = extras.held;
            float err[3]{};
            int restoredId = loading.id;
            ExtPose loadedExt = loading.ext;
            applyPedState(loading.pose, p, clockSet, held, err);
            extras.begin(loading.pose, loadedExt);
            if (held)
                extras.holdForSpecialPhase(p);
            loading = {};
            Val curBag = attachedAtSlot(p, kSlotDuffleBack);
            if (!exists(curBag))
                curBag = attachedAtSlot(p, kSlotLeftHand);
            log(format("exact restore applied id={} err=({:.2f},{:.2f},{:.2f}) held={} bag={:x}->attached={} partner={} vehs={}",
                       restoredId, err[0], err[1], err[2], held, loadedExt.playerBagSlot, exists(curBag) ? 1 : 0,
                       loadedExt.partner.valid, loadedExt.vehicleCount));
        }
        return;
    }
    if (loss != Loss::none || settle) {
        if (state != 0u || !call(0x4503310, {0}).lo() || fadedOut() || pauseMenuVisible())
            return;
        if (loss != Loss::none) {
            tracePending("playing");
            log(format("player playing cleared loss={}", lossEpoch));
            loss = Loss::none;
        }
        if (settle) {
            log("settlement cleared on verified free gameplay");
            settle = false;
        }
        failed = false;
    }
    if (sleepPhase == SleepPhase::AwakeWaitingBedExit && sleepWakeAt && t - sleepWakeAt >= 4000 &&
        state == 0u && call(0x4503310, {0}).lo() && !fadedOut() && !pauseMenuVisible()) {
        commitSleepWakeAuto("free-control-fallback");
    }
    extras.update(p);
    const bool refreshExt = precise && !pauseMenuVisible() && !fadedOut() && hasActiveScriptHandler() &&
                            (!cachedExtAt || t - cachedExtAt >= 500);
    l.unlock();
    if (refreshExt) {
        Pose probe{};
        probe.model = model(p);
        probe.character = characterHash();
        probe.hp = int(call(0x3c09f50, {p.a, p.b}).lo());
        auto pedPos = call(0x3c09d00, {p.a, p.b, 1});
        memcpy(&probe.x, &pedPos, 12);
        probe.yaw = call(0x3c09ed0, {p.a, p.b}).real();
        if (probe.valid()) {
            ExtPose snapExt = captureExt(p, probe);
            lock_guard cl(guard);
            cachedExt = snapExt;
            cachedExtAt = t;
            cachedExtChar = probe.character;
        }
    }
    replay::tickScriptThread(p);
    bool urgentStory = events && story.observeFast();
    tryDispatchQueuedSave(urgentStory);
}

void onTimer(Ctx *c) {
    timer(c);
    if (!normal(c))
        return;
    static thread_local bool inside = false;
    if (inside)
        return;
    inside = true;
    scriptThread.store(GetCurrentThreadId(), memory_order_relaxed);
    try {
        tick();
        drainNativeToasts();
    } catch (const exception &e) {
        log(e.what());
    }
    inside = false;
}

void monitor() {
    lock_guard l(guard);
    U verifiedAt = nativeui::exitVerifiedAt.load(memory_order_acquire);
    if (verifiedAt && now() - verifiedAt >= 350) {
        nativeui::exitVerifiedAt.store(0, memory_order_release);
        nativeui::exitWorkflowPending.store(false, memory_order_release);
        nativeui::triggerVerifiedProcessExit();
        return;
    }
    if (deleting >= 0) {
        auto &e = db->book.slots[deleting];
        if (deleteSerial != e.seq || now() - deleteAt > 30000) {
            deleting = -1;
            activeIoConfirmPending = false;
            activeIoConfirmedAt = 0;
            clearActiveIoIfIdle();
        } else if (!latest(folder(db->root, containerOf(deleting, e)))) {
            auto b = db->book;
            b.slots[deleting] = {};
            db->replace(b);
            db->clearExt(deleting);
            thumbs::onSlotDeleted(deleting);
            noticeLocalized(format("救世干酒 · 已删除 #{:02}", deleting + 1),
                            format("Saviour Schnapps - Deleted #{:02}", deleting + 1));
            log(format("deleted {}", deleting));
            deleting = -1;
            activeIoConfirmPending = false;
            activeIoConfirmedAt = 0;
            clearActiveIoIfIdle();
            if (tabs.live())
                tabs.pendingTabReload.store(true, memory_order_release);
        }
    }
    if (!writing) {
        if (nativeui::exitWorkflowPending.load(memory_order_acquire) &&
            !nativeui::exitVerifiedAt.load(memory_order_acquire) &&
            none_of(queue.begin(), queue.end(), [](const Event &e) { return e.kind == Exit; })) {
            nativeui::exitWorkflowPending.store(false, memory_order_release);
            noticeLocalized("救世干酒 · 退出存档超时或取消，未退出游戏",
                            "Saviour Schnapps - Exit save timed out or cancelled.");
            log("exit-workflow aborted before write");
        }
        return;
    }
    auto w = *writing;
    if (now() - w.start > 90000 && !busy()) {
        writing.reset();
        activeIoConfirmPending = false;
        activeIoConfirmedAt = 0;
        clearActiveIoIfIdle();
        if (w.kind == Exit)
            nativeui::exitWorkflowPending.store(false, memory_order_release);
        noticeLocalized(w.kind == Exit ? "救世干酒 · 退出存档超时，已取消退出" : "救世干酒 · 存档超时",
                        w.kind == Exit ? "Saviour Schnapps - Exit save timed out." : "Saviour Schnapps - Save timed out.");
        log("expired transaction");
        return;
    }
    if (w.completion < 0 || (w.interrupted && !busy() && (!w.expected || w.completion))) {
        writing.reset();
        activeIoConfirmPending = false;
        activeIoConfirmedAt = 0;
        clearActiveIoIfIdle();
        if (w.kind == Exit)
            nativeui::exitWorkflowPending.store(false, memory_order_release);
        log("discarded failed or interrupted write");
        noticeLocalized(w.kind == Exit ? "救世干酒 · 退出存档失败，已取消退出" : "救世干酒 · 存档已取消",
                        w.kind == Exit ? "Saviour Schnapps - Exit save failed." : "Saviour Schnapps - Save cancelled.");
        return;
    }
    if (w.completion != 1 || w.interrupted || !w.dataHash || !w.headerHash)
        return;
    U ver = latest(folder(db->root, w.name()));
    if (ver > w.before && !busy() && w.opened) {
        bool isExit = (w.kind == Exit);
        try {
            auto img = Image::read(db->root, w.name(), ver);
            if (!w.dataHash || !w.headerHash || digest(img.data.data(), img.data.size()) != w.dataHash ||
                digest(img.header.data(), img.header.size()) != w.headerHash)
                throw runtime_error("submitted blobs differ from disk");
            if (w.kind == Native)
                ver = img.publish(db->root, nameOf(w.id, w.bank));
            string commitLabel = w.label;
            if (w.id >= 62 && w.id < 82) {
                string nativeTitle = img.headerTitleUtf8();
                if (!nativeTitle.empty())
                    commitLabel = std::move(nativeTitle);
            } else if (commitLabel.empty()) {
                string nativeTitle = img.headerTitleUtf8();
                if (!nativeTitle.empty())
                    commitLabel = std::move(nativeTitle);
            }
            db->commit(w.id, w.bank, ver, w.pose, img.hash(), w.event, w.missionNode, w.trigger, commitLabel, &w.ext);
        } catch (...) {
            writing.reset();
            activeIoConfirmPending = false;
            activeIoConfirmedAt = 0;
            clearActiveIoIfIdle();
            if (isExit)
                nativeui::exitWorkflowPending.store(false, memory_order_release);
            noticeLocalized(isExit ? "救世干酒 · 退出槽校验失败，已取消退出" : "救世干酒 · 校验失败，已保留原槽位",
                            isExit ? "Saviour Schnapps - Exit slot verification failed."
                                   : "Saviour Schnapps - Verification failed; previous slot kept.");
            throw;
        }
        const U committedSeq = db->book.slots[w.id].seq;
        replay::noteBaseSlotLoaded(w.id, committedSeq);
        writing.reset();
        activeIoConfirmPending = false;
        activeIoConfirmedAt = 0;
        clearActiveIoIfIdle();
        if (w.kind != Manual)
            thumbs::onSlotCommitted(w.id, committedSeq, w.token);
        if (w.event && (w.kind == Auto || w.kind == Story))
            committedEvents.emplace(w.kind, w.event);
        noticeLocalized(format("救世干酒 · 已保存 #{:02} ({})", w.id + 1, triggerNameUtf8(w.trigger, true)),
                        format("Saviour Schnapps - Saved #{:02} ({})", w.id + 1, triggerNameUtf8(w.trigger, false)));
        log(format("committed id={} version={} sequence={} trigger={}", w.id, ver, db->book.serial, w.trigger));
        if (isExit) {
            if (db->matches(82)) {
                try {
                    const auto &exitSlot = db->book.slots[82];
                    auto exitImg = Image::read(db->root, containerOf(82, exitSlot), exitSlot.version);
                    U mirrorVer = exitImg.publishAutosaveMirror(db->root);
                    if (Image::read(db->root, "SARC0015", mirrorVer).hash() == exitImg.hash())
                        log(format("exit snapshot mirrored to SARC0015 version={}", mirrorVer));
                } catch (const exception &e) {
                    log(format("exit SARC0015 mirror warning: {}", e.what()));
                }
                noticeLocalized("救世干酒 · 退出槽校验成功，正在退出游戏…",
                                "Saviour Schnapps - Exit slot verified. Exiting...");
                nativeui::exitVerifiedAt.store(now(), memory_order_release);
                log("exit snapshot verified on disk, scheduling verified process exit");
            } else {
                nativeui::exitWorkflowPending.store(false, memory_order_release);
                noticeLocalized("救世干酒 · 退出槽二次校验未通过，取消退出",
                                "Saviour Schnapps - Exit slot secondary check failed.");
                log("exit snapshot failed secondary matches(82) verification");
            }
        }
    }
}

bool valid(unsigned char *image) {
    static unsigned lastLoggedMismatch = 0;
    for (auto &sig : signatures) {
        unsigned char data[16]{};
        if (!ReadProcessMemory(GetCurrentProcess(), image + sig.rva, data, sizeof data, nullptr) ||
            digest(data, 16) != sig.hash) {
            if (lastLoggedMismatch != sig.rva) {
                lastLoggedMismatch = sig.rva;
                log(format("signature mismatch rva=0x{:x} expected={:016x} actual={:016x}", sig.rva, sig.hash,
                           digest(data, 16)));
            }
            return false;
        }
    }
    return true;
}

unsigned char *findGame() {
    HMODULE mods[1024]{};
    DWORD len = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &len))
        for (unsigned i = 0; i < min<unsigned>(1024, len / sizeof(HMODULE)); ++i) {
            auto p = reinterpret_cast<unsigned char *>(mods[i]);
            auto nt = get<IMAGE_NT_HEADERS64>(p, get<DWORD>(p, 60));
            if (nt.FileHeader.TimeDateStamp == 1794606036 && nt.OptionalHeader.SizeOfImage == 0xb06d000 &&
                valid(p))
                return p;
        }
    return nullptr;
}

void install() {
    if (MH_Initialize() != MH_OK)
        throw runtime_error("MinHook init");
    vector<void *> hooks;
    auto add = [&](unsigned rva, auto target, auto &old) {
        void *ptr = base + rva;
        if (MH_CreateHook(ptr, reinterpret_cast<void *>(target), reinterpret_cast<void **>(&old)) != MH_OK)
            throw runtime_error(format("hook creation {:x}", rva));
        hooks.push_back(ptr);
    };

    // Player state, death/arrest, and mission flags
    add(0x3e90f30, onBusted, bustedFn);
    add(0x3e90f70, onDead, deadFn);
    add(0x3e90fb0, onPlaying, playingFn);
    add(0x3e90e40, onMission, mission);
    add(0x3e90df0, onMissionFlag, missionFlagFn);

    // Story VM, real mission outcome & sleep/wake chain, settlement banner
    add(0x3e09470, onInit, initFn);
    add(0x44cd080, onBinding, bindingFn);
    add(0x4465310, onScriptEvent, scriptEventFn);
    add(0x4bf1b10, onSoundCreate, soundCreateFn);
    add(0x4bf1d60, onSoundStop, soundStopFn);
    add(0x3c06ea0, onDeactivateGoalContext, deactivateGoalFn);

    // Mid-mission checkpoint tracker, 0x2AF7/0x6894 splicer, and native Mission Replay revival
    using replay::launchByHashFn;
    using replay::onLaunchByHash;
    using replay::onRequestThreadExit;
    using replay::onSetCheckpoint;
    using replay::onStageReport;
    using replay::onTerminateThread;
    using replay::onThreadStart;
    using replay::reqThreadExitFn;
    using replay::setCheckpointFn;
    using replay::stageReportFn;
    using replay::termThreadFn;
    using replay::threadStartFn;
    add(0x29de990, onLaunchByHash, launchByHashFn);
    add(0x3dec030, onThreadStart, threadStartFn);
    add(0x3e82630, onSetCheckpoint, setCheckpointFn);
    add(0x44bdfc0, onStageReport, stageReportFn);
    add(0x4468b10, onTerminateThread, termThreadFn);
    add(0x4461290, onRequestThreadExit, reqThreadExitFn);

    // Exact load: read verification, respawn, inventory/carriable stash guard, vehicle checkpoint callback, boosts
    add(0x28d36d0, onReadPoll, readPollFn);
    add(0x4461c00, onSpawn, respawn);
    add(0x3c18f90, onFind, findSpawn);
    add(0x3e8a0d0, inventoryCount, slotCount);
    add(0x4a8c000, onRemoveItems, removeItemsFn);
    add(0x4a8bfa0, onRemoveItem, removeItemFn);
    add(0x3e8afa0, onMoveItem, moveItemFn);
    add(0x3c0bbc0, onFilledCarrySlots, filledCarryFn);
    add(0x3c06f40, onDeleteCarriable, deleteCarriableFn);
    add(0x450b390, onRegStruct, regStructFn);
    add(0x450b2e0, onRegCallback, regCallbackFn);
    add(0x29dc250, onRunCallbacks, runCallbacksFn);
    add(0x4507f50, onBoost0, boostFn0);
    add(0x4508430, onBoost1, boostFn1);
    add(0x45082a0, onBoost2, boostFn2);
    add(0x4463490, onCondition, conditionFn);

    // Native Save/Load menu & proxy slot-0 integration
    add(0x85e840, onFrame, frameFn);
    add(0x2397330, onClear, clearFn);
    add(0x2397840, onMode, modeFn);
    add(0x23978a0, onPopulate, populateFn);
    add(0x23977e0, onRow, rowFn);
    add(0x23980e0, onRowFill, rowFillFn);
    add(0x2397b90, onSelect, selectRow);
    add(0x2397c20, onHighlight, highlight);
    add(0x2893d00, onReset, reset);
    add(0x2896d50, onSlotDamaged, slotDamagedFn);
    add(0x2894fe0, onSlotEmpty, slotEmptyFn);
    add(0x28bc620, onLoadConfirmPoll, loadConfirmPollFn);
    add(0x28bc720, onSaveConfirmPoll, saveConfirmPollFn);
    add(0x2895010, onCheckQuota, checkQuotaFn);
    add(0x28bbf50, onDeleteLoadReq, delLoadReqFn);
    add(0x28bbf10, onDeleteSaveReq, delSaveReqFn);
    add(0x28d3a10, onDeleteTask, delTaskFn);

    // 100% Native event-driven fwui UI: RBF0 DOM patcher, UiEventMgr::Post, custom labels & native Alerts (zero polling)
    using nativeui::alertBtnFn;
    using nativeui::onAlertButton;
    using nativeui::onTextLookup;
    using nativeui::onUiAttach;
    using nativeui::onUiEventPost;
    using nativeui::onUiRead;
    using nativeui::onUiRoute;
    using nativeui::textLookupFn;
    using nativeui::uiAttachFn;
    using nativeui::uiEventPostFn;
    using nativeui::uiReadFn;
    using nativeui::uiRouteFn;
    add(0x37580d0, onTextLookup, textLookupFn);
    add(0x9df920, onUiRead, uiReadFn);
    add(0x57e5ab0, onUiAttach, uiAttachFn);
    add(0x22bee30, onUiRoute, uiRouteFn);
    add(0x1b96760, onUiEventPost, uiEventPostFn);
    add(0x2358620, onAlertButton, alertBtnFn);

    // Native UIImage / TxdStore thumbnail rendering hooks for live scene screenshots
    using thumbs::assetResolveFn;
    using thumbs::onAssetResolve;
    using thumbs::onTexAddRef;
    using thumbs::onTexReady;
    using thumbs::onTexRelease;
    using thumbs::onTexSize;
    using thumbs::texAddRefFn;
    using thumbs::texReadyFn;
    using thumbs::texReleaseFn;
    using thumbs::texSizeFn;
    add(0x4037a10, onAssetResolve, assetResolveFn);
    add(0x13b8a20, onTexReady, texReadyFn);
    add(0x15be960, onTexSize, texSizeFn);
    add(0x19699d0, onTexAddRef, texAddRefFn);
    add(0x19e9f70, onTexRelease, texReleaseFn);

    // Provider routing, full save-queue tracking (all kinds incl. 0x0B/0x0C/0x10/0x12), exact serialize capture, async write & poll
    add(0x55df62c, onList, listFn);
    add(0x55df588, onInfo, infoFn);
    add(0x55df6c0, onOpen, openFn);
    add(0x55df48c, onDelete, delFn);
    add(0x1bfa970, onEnqueue, enqueueFn);
    add(0x2899eb0, onWorker0B, worker0BFn);
    add(0x28b80b0, onWorker, workerFn);
    add(0x289fa50, onWorker10, worker10Fn);
    add(0x289b6d0, onSaveSerialize, saveSerializeFn);
    add(0x289c4f0, onSaveGate, saveGateFn);
    add(0x28d2630, onSubmit, submitFn);
    add(0x4460fb0, onCross, crossFn);
    add(0x28d1ea0, onWrite, writeFn);
    add(0x28d2100, onUpdate, updateFn);
    add(0x55dfb5c, onBlob, blobFn);
    add(0x28d27f0, onPoll, pollFn);
    add(0x4461180, onAuto, autosave);
    add(0x3e85810, onTimer, timer);
    clockSet = entry<Handler>(0x3cd69a0);

    for (auto h : hooks)
        if (MH_QueueEnableHook(h) != MH_OK)
            throw runtime_error("hook queue");
    if (MH_ApplyQueued() != MH_OK) {
        MH_DisableHook(MH_ALL_HOOKS);
        throw runtime_error("enable failed");
    }
    ready = true;
}

DWORD WINAPI run(void *module) {
    try {
        wchar_t path[32768]{};
        GetModuleFileNameW(static_cast<HMODULE>(module), path, 32768);
        home = fs::path(path).parent_path();
        auto ini = home / "SaviourSchnapps.ini";
        precise = GetPrivateProfileIntW(L"SaviourSchnapps", L"Restore", 1, ini.c_str()) != 0;
        events = GetPrivateProfileIntW(L"SaviourSchnapps", L"Events", 1, ini.c_str()) != 0;
        replay::enabled.store(GetPrivateProfileIntW(L"SaviourSchnapps", L"Replay", 1, ini.c_str()) != 0,
                              memory_order_release);
        wchar_t langBuf[32]{};
        GetPrivateProfileStringW(L"SaviourSchnapps", L"Language", L"auto", langBuf, 32, ini.c_str());
        if (_wcsicmp(langBuf, L"zh") == 0)
            nativeui::langPref.store(1, memory_order_relaxed);
        else if (_wcsicmp(langBuf, L"en") == 0)
            nativeui::langPref.store(2, memory_order_relaxed);
        else
            nativeui::langPref.store(0, memory_order_relaxed);
        GetPrivateProfileStringW(L"SaviourSchnapps", L"SCID", L"", path, 32768, ini.c_str());
        fs::path root = path;
        if (root.empty()) {
            GetEnvironmentVariableW(L"APPDATA", path, 32768);
            fs::path users = fs::path(path) / "app.skuza.vodka/data/7952987A/saves";
            for (auto &u : fs::directory_iterator(users)) {
                auto candidate = u.path() / "00000000-0000-0000-0000-00007952987a";
                if (fs::is_directory(candidate)) {
                    if (!root.empty())
                        throw runtime_error("multiple profiles: specify SCID");
                    root = candidate;
                }
            }
        }
        if (!root.is_absolute() || !fs::is_directory(root))
            throw runtime_error("SCID unavailable");
        db = make_unique<Store>(root);
        thumbs::init(root);
        if (db->importedLegacy)
            log(format("imported legacy Save83.bin index cleanly (serial={})", db->book.serial));
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto fence = CreateMutexW(nullptr, TRUE, L"Local\\SaviourSchnapps-7952987A");
        if (!fence || GetLastError() == ERROR_ALREADY_EXISTS)
            throw runtime_error("already running");
        log("Saviour Schnapps waiting for build 1794606036");
        for (int i = 0; i < 600 && !base; ++i) {
            base = findGame();
            if (!base)
                Sleep(200);
        }
        if (!base)
            throw runtime_error("image or signature mismatch");
        install();
        log("hooks active (Saviour Schnapps: event-driven fwui, exact load, live thumbs, 0x2AF7/0x6894 & native Replay)");
        U check = 0;
        for (;;) {
            try {
                thumbs::pollBackground();
                if (now() > check) {
                    check = now() + 250;
                    thumbs::ensureDx12Hooked();
                    monitor();
                    if (events)
                        story.locateIfNeeded();
                }
            } catch (const exception &e) {
                log(e.what());
                Sleep(500);
            }
            Sleep(30);
        }
    } catch (const exception &e) {
        log(e.what());
    }
    return 0;
}
} // namespace ss

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, void *) {
    if (reason == DLL_PROCESS_ATTACH) {
        HMODULE pin{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(dll), &pin))
            return FALSE;
        HANDLE t = CreateThread(nullptr, 0, ss::run, dll, 0, nullptr);
        if (!t)
            return FALSE;
        CloseHandle(t);
    }
    return TRUE;
}
