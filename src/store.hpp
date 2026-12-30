#pragma once
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ss {
namespace fs = std::filesystem;
using namespace std;
using U = uint64_t;

enum class Group : unsigned { Native = 0, Story = 1, Manual = 2, Auto = 3, Exit = 4 };

struct Page {
    int first, count;
    Group group;
    const wchar_t *name;
    const char *utf8Zh;
    const char *utf8En;
};

// 83 logical slots across 4 groups: 32 Story (0..31), 30 Manual (32..61), 20 Auto (62..81), 1 Exit (82).
constexpr Page pages[] = {
    {-1, 15, Group::Native, L"原生", "原生", "Native"},
    {0, 15, Group::Story, L"剧情 1/3", "剧情 1/3", "Story 1/3"},
    {15, 15, Group::Story, L"剧情 2/3", "剧情 2/3", "Story 2/3"},
    {30, 2, Group::Story, L"剧情 3/3", "剧情 3/3", "Story 3/3"},
    {32, 15, Group::Manual, L"手动 1/2", "手动 1/2", "Manual 1/2"},
    {47, 15, Group::Manual, L"手动 2/2", "手动 2/2", "Manual 2/2"},
    {62, 15, Group::Auto, L"自动 1/2", "自动 1/2", "Auto 1/2"},
    {77, 5, Group::Auto, L"自动 2/2", "自动 2/2", "Auto 2/2"},
    {82, 1, Group::Exit, L"退出", "退出", "Exit"},
};

inline int indexOf(int page, int row) {
    return page > 0 && page < 9 && row >= 0 && row < pages[page].count ? pages[page].first + row : -1;
}

struct Pool {
    int first, count;
    Group group;
    const char *utf8Zh;
    const char *utf8En;
};

// Direct 4-tab layout matching the 4 logical Saviour Schnapps pools.
constexpr Pool pools[4] = {
    {0, 32, Group::Story, "剧情", "Story"},
    {32, 30, Group::Manual, "手动", "Manual"},
    {62, 20, Group::Auto, "自动", "Auto"},
    {82, 1, Group::Exit, "退出", "Exit"},
};

inline int poolOfSlot(int id) {
    if (id >= 0 && id < 32)
        return 0;
    if (id >= 32 && id < 62)
        return 1;
    if (id >= 62 && id < 82)
        return 2;
    if (id == 82)
        return 3;
    return -1;
}

inline int nativeRow(string_view s) {
    if (s.size() != 8 || !s.starts_with("SARC00") || s[6] < '0' || s[6] > '1' || s[7] < '0' || s[7] > '9')
        return -1;
    int i = (s[6] - '0') * 10 + s[7] - '0';
    return i <= 15 ? i : -1;
}

enum TriggerTag : unsigned {
    TriggerNone = 0,
    TriggerManual = 1,
    TriggerStoryStart = 2,
    TriggerAutoNative = 3,
    TriggerAutoMission = 4,
    TriggerAutoSleep = 5,
    TriggerExit = 6,
    TriggerMidMissionCp = 7,
};

inline const char *triggerNameUtf8(unsigned tag, bool zh) {
    if (zh) {
        switch (tag) {
        case TriggerManual: return "手动存档";
        case TriggerStoryStart: return "剧情任务";
        case TriggerAutoNative: return "原生自动";
        case TriggerAutoMission: return "任务完成";
        case TriggerAutoSleep: return "睡醒自动";
        case TriggerExit: return "退出存档";
        case TriggerMidMissionCp: return "任务中途检查点";
        default: return "空槽";
        }
    }
    switch (tag) {
    case TriggerManual: return "Manual";
    case TriggerStoryStart: return "Story";
    case TriggerAutoNative: return "Autosave";
    case TriggerAutoMission: return "Mission Clear";
    case TriggerAutoSleep: return "Sleep Wake";
    case TriggerExit: return "Exit Save";
    case TriggerMidMissionCp: return "Mid-Mission Checkpoint";
    default: return "Empty";
    }
}

inline const char *triggerShortUtf8(unsigned tag, bool zh) {
    if (zh) {
        switch (tag) {
        case TriggerManual: return "手动";
        case TriggerStoryStart: return "剧情";
        case TriggerAutoNative: return "自动";
        case TriggerAutoMission: return "任务";
        case TriggerAutoSleep: return "睡醒";
        case TriggerExit: return "退出";
        case TriggerMidMissionCp: return "检查点";
        default: return "空槽";
        }
    }
    switch (tag) {
    case TriggerManual: return "Manual";
    case TriggerStoryStart: return "Story";
    case TriggerAutoNative: return "Auto";
    case TriggerAutoMission: return "Mission";
    case TriggerAutoSleep: return "Sleep";
    case TriggerExit: return "Exit";
    case TriggerMidMissionCp: return "Checkpoint";
    default: return "Empty";
    }
}

struct Pose {
    float x = 0, y = 0, z = 0, yaw = 0;
    U model = 0, vehicle = 0;
    unsigned character = 0;
    unsigned weapon = 0;
    unsigned weatherPrev = 0, weatherNext = 0;
    float weatherBlend = 0.0f;
    unsigned hasWeather = 0;
    unsigned hasVehicle = 0, inVehicle = 0, engineOn = 0;
    unsigned vehId = 0, vehTyres = 0;
    int seat = -1;
    float vx = 0, vy = 0, vz = 0, vheading = 0;
    float rx = 0, ry = 0, rz = 0;
    float engine = -1.0f, body = -1.0f, tank = -1.0f, petrol = -1.0f, dirt = -1.0f;
    float velocity[3]{};
    unsigned airborne = 0, water = 0;
    unsigned boosts = 0;
    float ability = -1.0f;
    float armour[6]{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    int interior = 0;
    unsigned count = 0;
    U items[128]{};
    int hp = 0, maxHp = 0, h = 0, m = 0, s = 0;

    bool valid() const {
        return model && hp > 0 && hp < 100000 && isfinite(yaw) && isfinite(x) && isfinite(y) && isfinite(z) &&
               abs(x) < 50000.0f && abs(y) < 50000.0f && abs(z) < 50000.0f && (abs(x) + abs(y) > 1.0f) &&
               unsigned(h) < 24 && unsigned(m) < 60 && unsigned(s) < 60;
    }
};

// Extended per-slot state persisted in backwards-compatible sidecar <SCID>.SaviourSchnapps.ext.bin
// (keeps <SCID>.SaviourSchnapps.bin 100% binary-compatible across v0.1.0 / v0.1.1 / newer builds).
constexpr int kMaxSavedVehicles = 8;

struct SavedVehicle {
    U model = 0;
    unsigned vehId = 0;
    unsigned vehTyres = 0;
    unsigned engineOn = 0;
    unsigned airborne = 0, water = 0;
    float vx = 0, vy = 0, vz = 0, vheading = 0;
    float rx = 0, ry = 0, rz = 0;
    float engine = -1.0f, body = -1.0f, tank = -1.0f, petrol = -1.0f, dirt = -1.0f;
    float velocity[3]{};

    bool valid() const {
        return model != 0 && isfinite(vx) && isfinite(vy) && isfinite(vz) && isfinite(vheading) &&
               abs(vx) < 50000.0f && abs(vy) < 50000.0f && abs(vz) < 50000.0f && (abs(vx) + abs(vy) > 1.0f);
    }
};

struct PartnerPose {
    unsigned valid = 0;
    unsigned charHash = 0;     // PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH()
    unsigned switchActive = 0; // PLAYER::_IS_SWITCH_PARTNER_ACTIVE()
    unsigned pedSpawned = 0;   // Partner ped existed at save serialization time
    unsigned inVehicle = 0;
    unsigned sameVehicle = 0;  // 1 = riding in active protagonist's vehicle
    int seat = -1;
    U pedModel = 0;
    float x = 0, y = 0, z = 0, yaw = 0;
    float persX = 0, persY = 0, persZ = 0;
    unsigned hasPersPos = 0;
    unsigned hasVehicle = 0;
    SavedVehicle vehicle{};
    unsigned bagSlot = 0;      // Hash("human_duffle_back") or Hash("human_left_hand")
    U bagModel = 0;
    unsigned bagItemHash = 0;
};

struct ExtPose {
    U seq = 0; // Must match Entry::seq to be applied on load
    unsigned playerBagSlot = 0;
    U playerBagModel = 0;
    unsigned playerBagItemHash = 0;
    PartnerPose partner{};
    unsigned vehicleCount = 0;
    SavedVehicle vehicles[kMaxSavedVehicles]{};
};

struct ExtBook {
    U magic = 0x5353455800000001ULL;
    ExtPose slots[83]{};
    U checksum = 0;
};

struct Entry {
    U seq = 0, hash = 0, version = 0;
    U eventKey = 0;
    U timestamp = 0;
    unsigned missionNode = 0;
    unsigned trigger = 0;
    Pose pose{};
    unsigned bank = 0, locked = 0;
    char label[64]{};
    unsigned legacyJ83 = 0; // 1 = physical container is legacy J83xxx00/01 (read-only import from Save83.bin)
};

// Exact binary layout of legacy <SCID>.Save83.bin (112,904 bytes) for 100% read-only non-destructive import.
struct LegacySave83Entry {
    U seq = 0, hash = 0, version = 0;
    U eventKey = 0;
    U timestamp = 0;
    unsigned missionNode = 0;
    unsigned trigger = 0;
    Pose pose{};
    unsigned bank = 0, locked = 0;
    char label[64]{};
};

struct LegacySave83Book {
    U magic = 0x5338330000000001ULL;
    U serial = 0;
    LegacySave83Entry slots[83]{};
    U checksum = 0;
};
static_assert(sizeof(LegacySave83Book) == 112904);

// Mid-mission checkpoint save: references a valid base save slot + {missionScriptHash, checkpointHash}.
// Loading restores the base save and relaunches the mission directly at that checkpoint (NOT a mid-frame entity dump).
constexpr int kMaxCheckpoints = 64;
struct CheckpointSave {
    U seq = 0;
    U timestamp = 0;
    unsigned missionScriptHash = 0;
    unsigned missionContentId = 0; // story node / content DB hash (used by native progress_menu Replay channel)
    unsigned checkpointHash = 0;
    unsigned checkpointOrd = 0;
    int baseSlotId = -1;     // logical Saviour Schnapps slot (0..82) used as base save
    U baseSlotSeq = 0;       // sequence number of that base slot when captured
    U baseSlotHash = 0;      // content hash of that base slot
    unsigned hasTrigger = 0;
    float tx = 0, ty = 0, tz = 0, th = 0;
    unsigned locked = 0;     // also serves as Favorite / Pinned
    int clockH = 0, clockM = 0, hp = 0, maxHp = 0;
    float liveX = 0, liveY = 0, liveZ = 0;
    char missionName[64]{};
    char cpLabel[64]{};
    char scene[64]{};
};

// Discovered mission & checkpoint catalog for native Mission Replay (Standalone Replay / Continue Story).
constexpr int kMaxReplayMissions = 96;
constexpr int kMaxReplayCheckpoints = 20;
struct ReplayMissionEntry {
    unsigned missionScriptHash = 0;
    unsigned missionContentId = 0;
    U lastPlayedSeq = 0;
    unsigned completed = 0;
    unsigned pinned = 0;
    int lastBaseSlotId = -1;
    U lastBaseSlotSeq = 0;
    unsigned cpCount = 0;
    unsigned cpHashes[kMaxReplayCheckpoints]{};
    char cpScene[kMaxReplayCheckpoints][32]{};
    char missionName[64]{};
};

inline void copyStrField(char *dst, size_t cap, string_view src) {
    if (!dst || !cap)
        return;
    size_t n = min(src.size(), cap - 1);
    if (n)
        memcpy(dst, src.data(), n);
    dst[n] = 0;
}

struct Book {
    U magic = 0x5353434800000001ULL; // "SSCH" v1 (clean Saviour Schnapps index, no legacy Save83 migration)
    U serial = 0;
    Entry slots[83]{};
    U cpSerial = 0;
    CheckpointSave checkpoints[kMaxCheckpoints]{};
    U replaySerial = 0;
    ReplayMissionEntry replays[kMaxReplayMissions]{};

    bool isBaseSlotProtected(int slotId) const {
        if (slotId < 0 || slotId >= 83)
            return false;
        const U seq = slots[slotId].seq;
        if (!seq)
            return false;
        for (const auto &cp : checkpoints) {
            if (cp.seq && cp.baseSlotId == slotId && cp.baseSlotSeq == seq)
                return true;
        }
        return false;
    }

    int next(int start, int count) const {
        int best = -1;
        // Pass 1: prefer unlocked slots not currently referenced as a base save by any mid-mission checkpoint.
        for (int i = start; i < start + count; ++i)
            if (!slots[i].locked && !isBaseSlotProtected(i) && (best < 0 || slots[i].seq < slots[best].seq))
                best = i;
        if (best >= 0)
            return best;
        // Pass 2: if every unlocked slot in the ring is referenced, fall back to the oldest unlocked slot.
        for (int i = start; i < start + count; ++i)
            if (!slots[i].locked && (best < 0 || slots[i].seq < slots[best].seq))
                best = i;
        return best;
    }

    int newestValidBaseSlot(int preferredSlot = -1) const {
        if (preferredSlot >= 0 && preferredSlot < 83 && slots[preferredSlot].seq)
            return preferredSlot;
        int best = -1;
        for (int i = 0; i < 83; ++i)
            if (slots[i].seq && (best < 0 || slots[i].seq > slots[best].seq))
                best = i;
        return best;
    }

    bool hasCommittedKey(int start, int count, U key) const {
        if (!key)
            return false;
        for (int i = start; i < start + count; ++i)
            if (slots[i].seq && slots[i].eventKey == key)
                return true;
        return false;
    }

    U checksum = 0;
};

inline U digest(const void *ptr, size_t n, U h = 14695981039346656037ULL) {
    auto b = static_cast<const unsigned char *>(ptr);
    while (n--)
        h = (h ^ *b++) * 1099511628211ULL;
    return h;
}

// 8-character physical container name ("SS0" for new Saviour Schnapps writes; "J83" for imported legacy slots).
inline string nameOf(int id, unsigned bank) { return format("SS0{:03}{:02}", id, bank); }
inline string legacyNameOf(int id, unsigned bank) { return format("J83{:03}{:02}", id, bank); }
inline string containerOf(int id, const Entry &e) {
    return e.legacyJ83 ? legacyNameOf(id, e.bank) : nameOf(id, e.bank);
}

inline bool isOwnContainerName(string_view s) {
    return s.starts_with("SS0") || s.starts_with("J83");
}

inline fs::path folder(const fs::path &root, const string &name) {
    return root / format("{}~{:016x}", name, digest(name.data(), name.size()));
}

inline bool writeFile(const fs::path &p, const void *bytes, DWORD n) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD done = 0;
    bool ok = WriteFile(f, bytes, n, &done, nullptr) && done == n && FlushFileBuffers(f);
    CloseHandle(f);
    return ok;
}

inline U latest(const fs::path &dir) {
    U n = 0;
    if (!fs::exists(dir))
        return 0;
    for (auto &d : fs::directory_iterator(dir)) {
        auto s = d.path().filename().string();
        if (s.size() < 2 || s.size() > 19 || s[0] != 'v' || s[1] == '0' ||
            s.find_first_not_of("0123456789", 1) != string::npos || !d.is_directory())
            continue;
        n = max<U>(n, stoull(s.substr(1)));
    }
    return n;
}

inline string manifest(const string &name) {
    string out;
    for (auto s : {name.c_str(), name.c_str(), "Save Game Data", "Save Game Header"}) {
        DWORD n = DWORD(strlen(s));
        out.append(reinterpret_cast<const char *>(&n), 4);
        out.append(s, n);
    }
    return out;
}

inline string bytes(const fs::path &p) {
    auto n = fs::file_size(p);
    if (!n || n > 32 * 1024 * 1024)
        throw runtime_error("invalid blob size");
    string s(n, 0);
    if (!ifstream(p, ios::binary).read(s.data(), n))
        throw runtime_error("read failed");
    return s;
}

struct Image {
    string data, header;

    U hash() const { return digest(header.data(), header.size(), digest(data.data(), data.size())); }

    U headerTimestamp() const {
        if (header.size() < 0x18)
            return 0;
        U ts = 0;
        memcpy(&ts, header.data() + 0x10, sizeof ts);
        return ts;
    }

    // Native 296-byte Save Game Header stores chapter/artwork flags at +0x18 (0x28d16e4 -> slotInfo +0x134 -> 0x2896f20).
    unsigned headerMetaFlags() const {
        if (header.size() < 0x1c)
            return 0;
        unsigned v = 0;
        memcpy(&v, header.data() + 0x18, sizeof v);
        return v;
    }

    // Native 296-byte Save Game Header stores the engine-written UTF-16LE title at +0x24..+0x123.
    string headerTitleUtf8() const {
        if (header.size() < 0x26)
            return {};
        wchar_t wide[129]{};
        size_t maxChars = min<size_t>(128, (header.size() - 0x24) / 2);
        size_t len = 0;
        for (; len < maxChars; ++len) {
            uint16_t ch = 0;
            memcpy(&ch, header.data() + 0x24 + len * 2, 2);
            if (!ch)
                break;
            wide[len] = wchar_t(ch);
        }
        if (!len)
            return {};
        int need = WideCharToMultiByte(CP_UTF8, 0, wide, int(len), nullptr, 0, nullptr, nullptr);
        if (need <= 0)
            return {};
        string out(size_t(need), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide, int(len), out.data(), need, nullptr, nullptr);
        return out;
    }

    static Image read(const fs::path &root, const string &name, U ver) {
        auto p = folder(root, name) / format("v{}", ver);
        if (!ver || bytes(p / "blobs") != string("\2\0\0\0", 4) || bytes(p / "manifest") != manifest(name))
            throw runtime_error("container mismatch");
        Image img{bytes(p / "0"), bytes(p / "1")};
        if (img.data.size() < 1024 || img.header.size() != 296)
            throw runtime_error("incomplete save");
        unsigned fields[2];
        memcpy(fields, img.header.data(), sizeof fields);
        if (fields[0] != 6 || fields[1] != img.data.size())
            throw runtime_error("invalid game header or payload length");
        return img;
    }

    U publishTo(const fs::path &root, const string &name) const {
        auto dir = folder(root, name);
        fs::create_directories(dir);
        U v = latest(dir) + 1;
        auto p = dir / format("v{}.new-{}", v, GetTickCount64()), dest = dir / format("v{}", v);
        auto m = manifest(name);
        DWORD count = 2;
        if (!fs::create_directory(p) || !writeFile(p / "0", data.data(), DWORD(data.size())) ||
            !writeFile(p / "1", header.data(), DWORD(header.size())) ||
            !writeFile(p / "manifest", m.data(), DWORD(m.size())) || !writeFile(p / "blobs", &count, 4) ||
            !MoveFileExW(p.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH))
            throw runtime_error("publish failed");
        return v;
    }

    U publish(const fs::path &root, const string &name) const {
        if (!name.starts_with("SS0"))
            throw runtime_error("reserved destination");
        return publishTo(root, name);
    }

    // Mirrors a verified Exit save into the native rolling autosave slot (SARC0015)
    // so the next game launch automatically resumes from the Exit save.
    U publishAutosaveMirror(const fs::path &root) const { return publishTo(root, "SARC0015"); }
};

struct Store {
    fs::path root, file, extFile;
    Book book;
    ExtBook extBook;

    bool importedLegacy = false;

    explicit Store(fs::path p)
        : root(p), file(p.parent_path() / (p.filename().wstring() + L".SaviourSchnapps.bin")),
          extFile(p.parent_path() / (p.filename().wstring() + L".SaviourSchnapps.ext.bin")) {
        if (fs::exists(file)) {
            auto s = bytes(file);
            if (s.size() != sizeof book)
                throw runtime_error("index size");
            memcpy(&book, s.data(), sizeof book);
            if (book.magic != Book{}.magic || book.checksum != digest(&book, offsetof(Book, checksum)))
                throw runtime_error("invalid index");
        } else {
            // Non-destructive read-only import of legacy <SCID>.Save83.bin so existing saves stay immediately available.
            fs::path legacyFile = p.parent_path() / (p.filename().wstring() + L".Save83.bin");
            if (fs::exists(legacyFile)) {
                try {
                    auto s = bytes(legacyFile);
                    if (s.size() == sizeof(LegacySave83Book)) {
                        LegacySave83Book oldBook{};
                        memcpy(&oldBook, s.data(), sizeof oldBook);
                        if (oldBook.magic == 0x5338330000000001ULL &&
                            oldBook.checksum == digest(&oldBook, offsetof(LegacySave83Book, checksum))) {
                            Book migrated{};
                            migrated.serial = oldBook.serial;
                            for (int i = 0; i < 83; ++i) {
                                const auto &src = oldBook.slots[i];
                                auto &dst = migrated.slots[i];
                                dst.seq = src.seq;
                                dst.hash = src.hash;
                                dst.version = src.version;
                                dst.eventKey = src.eventKey;
                                dst.timestamp = src.timestamp;
                                dst.missionNode = src.missionNode;
                                dst.trigger = src.trigger;
                                dst.pose = src.pose;
                                dst.bank = src.bank;
                                dst.locked = src.locked;
                                memcpy(dst.label, src.label, sizeof(dst.label));
                                dst.legacyJ83 = src.seq ? 1u : 0u;
                            }
                            replace(migrated);
                            importedLegacy = true;
                        }
                    }
                } catch (const exception &) {
                }
            }
        }
        if (fs::exists(extFile)) {
            try {
                auto s = bytes(extFile);
                if (s.size() == sizeof extBook) {
                    ExtBook loaded{};
                    memcpy(&loaded, s.data(), sizeof loaded);
                    if (loaded.magic == ExtBook{}.magic &&
                        loaded.checksum == digest(&loaded, offsetof(ExtBook, checksum)))
                        extBook = loaded;
                }
            } catch (const exception &) {
            }
        }
    }

    void replace(Book b) {
        b.checksum = digest(&b, offsetof(Book, checksum));
        fs::path temp = file.wstring() + format(L".{}.tmp", GetCurrentProcessId());
        if (!writeFile(temp, &b, sizeof b) ||
            !MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
            throw runtime_error("index commit failed");
        book = b;
    }

    void replaceExt(ExtBook eb) {
        eb.checksum = digest(&eb, offsetof(ExtBook, checksum));
        fs::path temp = extFile.wstring() + format(L".{}.tmp", GetCurrentProcessId());
        if (!writeFile(temp, &eb, sizeof eb) ||
            !MoveFileExW(temp.c_str(), extFile.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
            return;
        extBook = eb;
    }

    ExtPose extOf(int i, U seq) const {
        if (i < 0 || i >= 83 || !seq)
            return {};
        const auto &ep = extBook.slots[i];
        return ep.seq == seq ? ep : ExtPose{};
    }

    void clearExt(int i) {
        if (i < 0 || i >= 83 || !extBook.slots[i].seq)
            return;
        auto eb = extBook;
        eb.slots[i] = {};
        replaceExt(eb);
    }

    void toggle(int i) {
        if (i < 0 || i >= 83)
            return;
        auto b = book;
        b.slots[i].locked ^= 1;
        replace(b);
    }

    bool matches(int i) const try {
        if (i < 0 || i >= 83)
            return false;
        auto e = book.slots[i];
        if (!e.seq)
            return false;
        auto n = containerOf(i, e);
        return latest(folder(root, n)) == e.version && Image::read(root, n, e.version).hash() == e.hash;
    } catch (const exception &) {
        return false;
    }

    void commit(int i, unsigned bank, U v, Pose pose, U expected, U eventKey = 0, unsigned missionNode = 0,
                unsigned trigger = TriggerManual, string_view label = {}, const ExtPose *ext = nullptr) {
        if (i < 0 || i >= 83)
            throw runtime_error("invalid slot");
        auto b = book;
        auto &e = b.slots[i];
        if (e.locked || bank != (e.bank ^ 1))
            throw runtime_error("slot unavailable");
        auto n = nameOf(i, bank);
        auto img = Image::read(root, n, v);
        if (img.hash() != expected || latest(folder(root, n)) != v)
            throw runtime_error("version changed");
        Entry nextEntry{};
        nextEntry.seq = ++b.serial;
        nextEntry.hash = img.hash();
        nextEntry.version = v;
        nextEntry.eventKey = eventKey;
        nextEntry.timestamp = img.headerTimestamp();
        nextEntry.missionNode = missionNode;
        nextEntry.trigger = trigger;
        nextEntry.pose = pose;
        nextEntry.bank = bank;
        nextEntry.locked = 0;
        copyStrField(nextEntry.label, sizeof(nextEntry.label), label);
        e = nextEntry;
        replace(b);
        auto eb = extBook;
        if (ext) {
            eb.slots[i] = *ext;
            eb.slots[i].seq = nextEntry.seq;
        } else {
            eb.slots[i] = {};
        }
        replaceExt(eb);
    }

    // Records a mid-mission checkpoint save (deduplicating same mission + checkpoint + base slot).
    // Returns index in checkpoints[0..kMaxCheckpoints-1], or -1 if no slot is available.
    int recordCheckpoint(const CheckpointSave &in, U *outSeq = nullptr) {
        if (!in.missionScriptHash || !in.checkpointHash)
            return -1;
        auto b = book;
        int idx = -1;
        // Deduplicate existing entry with identical (missionScript, checkpointHash, baseSlotId, baseSlotSeq).
        for (int i = 0; i < kMaxCheckpoints; ++i) {
            const auto &c = b.checkpoints[i];
            if (c.seq && c.missionScriptHash == in.missionScriptHash && c.checkpointHash == in.checkpointHash &&
                c.baseSlotId == in.baseSlotId && c.baseSlotSeq == in.baseSlotSeq) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            for (int i = 0; i < kMaxCheckpoints; ++i) {
                if (!b.checkpoints[i].seq) {
                    idx = i;
                    break;
                }
            }
        }
        if (idx < 0) {
            // Evict oldest unlocked checkpoint save.
            for (int i = 0; i < kMaxCheckpoints; ++i) {
                if (!b.checkpoints[i].locked &&
                    (idx < 0 || b.checkpoints[i].seq < b.checkpoints[idx].seq))
                    idx = i;
            }
        }
        if (idx < 0)
            return -1;
        const unsigned keepLock = b.checkpoints[idx].seq ? b.checkpoints[idx].locked : 0u;
        CheckpointSave rec = in;
        rec.seq = ++b.cpSerial;
        rec.locked = keepLock;
        b.checkpoints[idx] = rec;
        replace(b);
        if (outSeq)
            *outSeq = rec.seq;
        return idx;
    }

    bool toggleCheckpointLock(int idx) {
        if (idx < 0 || idx >= kMaxCheckpoints || !book.checkpoints[idx].seq)
            return false;
        auto b = book;
        b.checkpoints[idx].locked ^= 1u;
        replace(b);
        return b.checkpoints[idx].locked != 0;
    }

    bool deleteCheckpoint(int idx) {
        if (idx < 0 || idx >= kMaxCheckpoints || !book.checkpoints[idx].seq || book.checkpoints[idx].locked)
            return false;
        auto b = book;
        b.checkpoints[idx] = {};
        replace(b);
        return true;
    }

    // Records a mission & checkpoint into the persistent Replay catalog.
    int recordReplayCheckpoint(unsigned missionScriptHash, unsigned missionContentId, unsigned checkpointHash,
                               string_view missionName, string_view scene, int baseSlotId, U baseSlotSeq,
                               bool markCompleted = false) {
        if (!missionScriptHash)
            return -1;
        auto b = book;
        int idx = -1;
        for (int i = 0; i < kMaxReplayMissions; ++i) {
            if (b.replays[i].missionScriptHash == missionScriptHash) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            for (int i = 0; i < kMaxReplayMissions; ++i) {
                if (!b.replays[i].missionScriptHash) {
                    idx = i;
                    break;
                }
            }
        }
        if (idx < 0) {
            for (int i = 0; i < kMaxReplayMissions; ++i) {
                if (!b.replays[i].pinned &&
                    (idx < 0 || b.replays[i].lastPlayedSeq < b.replays[idx].lastPlayedSeq))
                    idx = i;
            }
        }
        if (idx < 0)
            return -1;
        auto &m = b.replays[idx];
        m.missionScriptHash = missionScriptHash;
        if (missionContentId)
            m.missionContentId = missionContentId;
        m.lastPlayedSeq = ++b.replaySerial;
        if (markCompleted)
            m.completed = 1;
        if (baseSlotId >= 0 && baseSlotSeq) {
            m.lastBaseSlotId = baseSlotId;
            m.lastBaseSlotSeq = baseSlotSeq;
        }
        if (!missionName.empty() && !m.missionName[0])
            copyStrField(m.missionName, sizeof(m.missionName), missionName);
        if (checkpointHash) {
            bool found = false;
            for (unsigned k = 0; k < m.cpCount && k < kMaxReplayCheckpoints; ++k) {
                if (m.cpHashes[k] == checkpointHash) {
                    if (!scene.empty() && !m.cpScene[k][0])
                        copyStrField(m.cpScene[k], sizeof(m.cpScene[k]), scene);
                    found = true;
                    break;
                }
            }
            if (!found && m.cpCount < kMaxReplayCheckpoints) {
                unsigned k = m.cpCount++;
                m.cpHashes[k] = checkpointHash;
                copyStrField(m.cpScene[k], sizeof(m.cpScene[k]), scene);
            }
        }
        replace(b);
        return idx;
    }

    bool toggleReplayPin(int idx) {
        if (idx < 0 || idx >= kMaxReplayMissions || !book.replays[idx].missionScriptHash)
            return false;
        auto b = book;
        b.replays[idx].pinned ^= 1u;
        replace(b);
        return b.replays[idx].pinned != 0;
    }
};
} // namespace ss
