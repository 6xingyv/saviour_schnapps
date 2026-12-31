#pragma once
#include "store.hpp"

namespace ss {
inline unsigned char *base;
template <class T> T entry(unsigned rva) { return reinterpret_cast<T>(base + rva); }

// Returns true only when executing inside an active scrThread with a non-null CGameScriptHandler.
// CREATE_ITEMSET (0x3e83890) / DESTROY_ITEMSET (0x3e83b00) dereference [0xa54d90()] and crash if called on
// the main thread outside a script (e.g. during onSaveSerialize).
inline bool hasActiveScriptHandler() { return base && entry<void *(*)()>(0x00a54d90)() != nullptr; }

struct Ctx {
    U *args, *result;
    int count, returns;
};
using Handler = void (*)(Ctx *);

struct alignas(16) Val {
    U a, b;
    bool operator==(const Val &) const = default;
    bool valid() const { return a != 0 || b != 0; }
    unsigned lo() const { return unsigned(a); }
    float real() const { return bit_cast<float>(lo()); }
};

inline Val invoke(Handler f, initializer_list<U> args = {}) {
    alignas(16) U data[16]{}, out[8]{};
    copy(args.begin(), args.end(), data);
    Ctx c{data, out, int(args.size()), 2};
    f(&c);
    return {out[0], out[1]};
}

inline Val call(unsigned rva, initializer_list<U> args = {}) {
    return invoke(reinterpret_cast<Handler>(base + rva), args);
}

inline bool exists(Val p) { return p.valid() && call(0x3c07510, {p.a, p.b}).lo() != 0; }
inline Val player() { return call(0x4504480); }
inline U model(Val p) { return call(0x3c0a460, {p.a, p.b}).a; }
inline unsigned characterHash() { return call(0x4500a90).lo(); }

constexpr unsigned joaatCstr(const char *s) {
    unsigned h = 0;
    for (; *s; ++s) {
        unsigned char c = static_cast<unsigned char>(*s);
        if (c >= 'A' && c <= 'Z')
            c = static_cast<unsigned char>(c + 32);
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

constexpr unsigned kSlotDuffleBack = joaatCstr("human_duffle_back");
constexpr unsigned kSlotLeftHand = joaatCstr("human_left_hand");

// Dual-protagonist (Partner / PERSCHAR) & carriable bag helpers (1.0.2.1 RVAs verified in game_scarlett_master.exe).
inline Val partnerPed() { return call(0x4500980); }
inline unsigned partnerCharHash() { return call(0x45009e0).lo(); }
inline bool switchPartnerActive() { return call(0x4503d50).lo() != 0; }
inline Val queryPerschar(unsigned hash) {
    return (hash && hasActiveScriptHandler()) ? call(0x4bd3b00, {hash}) : Val{};
}
inline Val perscharPed(Val pc) { return pc.valid() ? call(0x4bce040, {pc.a, pc.b}) : Val{}; }
inline Val perscharPos(Val pc) { return pc.valid() ? call(0x4bce0b0, {pc.a, pc.b}) : Val{}; }
inline Val attachedAtSlot(Val ent, unsigned slotHash) {
    return (exists(ent) && slotHash) ? call(0x3c098b0, {ent.a, ent.b, slotHash}) : Val{};
}
inline unsigned objectItemHash(Val obj) { return exists(obj) ? call(0x44bf1c0, {obj.a, obj.b}).lo() : 0u; }
inline Val carrierAsPed(Val ent) { return exists(ent) ? call(0x4bca850, {ent.a, ent.b}) : Val{}; }

inline Val resolvePartnerPed(unsigned charHash = 0) {
    Val pp = partnerPed();
    if (exists(pp))
        return pp;
    if (!charHash)
        charHash = partnerCharHash();
    Val pc = queryPerschar(charHash);
    if (pc.valid()) {
        Val pp2 = perscharPed(pc);
        if (exists(pp2))
            return pp2;
    }
    return {};
}

inline int findPedSeat(Val ped, Val v) {
    if (!exists(ped) || !exists(v))
        return -1;
    if (call(0x4a85110, {v.a, v.b, U(-1LL)}) == ped)
        return -1;
    int maxSeats = int(call(0x4a86cf0, {model(v)}).lo());
    if (maxSeats < 2 || maxSeats > 16)
        maxSeats = 8;
    for (int seatIdx = 0; seatIdx < maxSeats - 1; ++seatIdx) {
        if (call(0x4a85110, {v.a, v.b, U(seatIdx)}) == ped)
            return seatIdx;
    }
    return 0;
}

inline Val car(Val p) {
    if (!call(0x4bf5e90, {p.a, p.b, 0, 0, 0}).lo())
        return {};
    return call(0x4bf5050, {p.a, p.b, 0});
}

// Verified 1.0.2.1 danger check: IS_PED_DEAD_OR_DYING(ped, 1) || IS_PLAYER_BEING_ARRESTED(ped, 1) (0x3e8bb00).
inline bool dangerous(Val p) {
    return !exists(p) || call(0x4bd0030, {p.a, p.b, 1}).lo() != 0 || call(0x3e8bb00, {p.a, p.b, 1}).lo() != 0;
}

inline bool fadedOut() { return call(0x3cd4910).lo() != 0; }
inline bool visible() { return call(0x3cd48c0).lo() != 0 && !fadedOut() && !call(0x4bf56c0).lo(); }

inline bool standsOnGround(U vehModel) {
    return !call(0x4a897e0, {vehModel}).lo() && !call(0x4a89960, {vehModel}).lo() &&
           !call(0x4a898a0, {vehModel}).lo();
}

constexpr unsigned kVehicleIdDecor = 0x45EEBD7Du;

inline unsigned vehicleDecorId(Val v) {
    if (!exists(v))
        return 0;
    if (!call(0x3cda590, {kVehicleIdDecor, 3}).lo())
        return 0;
    if (!call(0x3cda370, {v.a, v.b, kVehicleIdDecor}).lo())
        return 0;
    return call(0x3cda430, {v.a, v.b, kVehicleIdDecor}).lo();
}

// Tracked player boosts (updated via native hooks on _SET_PLAYER_*_BOOST_ACTIVE and _STAT_CHARACTER_CONDITION_EVENT).
struct TrackedBoost {
    atomic<U> pedLo{0}, pedHi{0};
    atomic<bool> on{false};
};
inline TrackedBoost trackedBoost[3];
inline atomic<bool> ownBoostCall{false};
inline atomic<unsigned> scriptBoosts{0};
inline atomic<unsigned> conditionFlags{0};

inline float abilityFull(Val ped, bool boosted) {
    int rank = int(call(0x4bf3be0, {ped.a, ped.b, 33}).lo());
    return (float(rank) + (boosted ? 5.0f : 0.0f)) / 5.0f;
}

inline Val xyz(const Pose &s) {
    Val dst{};
    memcpy(&dst, &s.x, 12);
    return dst;
}

inline Val vxyz(float x, float y, float z) {
    Val dst{};
    float v[3]{x, y, z};
    memcpy(&dst, v, 12);
    return dst;
}

inline void setPerscharPos(Val pc, float x, float y, float z) {
    if (!pc.valid() || !isfinite(x) || !isfinite(y) || !isfinite(z) || abs(x) >= 50000.0f || abs(y) >= 50000.0f ||
        (abs(x) + abs(y) <= 1.0f))
        return;
    Val pos = vxyz(x, y, z);
    call(0x4bdaf40, {pc.a, pc.b, pos.a, pos.b});
}

inline SavedVehicle captureVehicleState(Val v) {
    SavedVehicle sv{};
    if (!exists(v))
        return sv;
    sv.model = model(v);
    if (!sv.model)
        return sv;
    sv.vehId = vehicleDecorId(v);
    auto vpos = call(0x3c09d00, {v.a, v.b, 1});
    memcpy(&sv.vx, &vpos, 12);
    sv.vheading = call(0x3c09ed0, {v.a, v.b}).real();
    auto rot = call(0x3c0a7b0, {v.a, v.b, 2});
    memcpy(&sv.rx, &rot, 12);
    auto vel = call(0x3c0a880, {v.a, v.b, U(-1LL)});
    memcpy(sv.velocity, &vel, 12);
    sv.engine = call(0x4a865d0, {v.a, v.b}).real();
    sv.body = call(0x4a86150, {v.a, v.b}).real();
    sv.tank = call(0x4a87020, {v.a, v.b}).real();
    float cap = 0.0f, lvl = 0.0f;
    call(0x4a86fc0, {v.a, v.b, U(&cap), U(&lvl)});
    sv.petrol = cap > 0.0f ? (lvl / cap) : -1.0f;
    sv.dirt = call(0x4a863a0, {v.a, v.b}).real();
    for (unsigned t = 0; t < 8; ++t)
        if (call(0x4a8aaf0, {v.a, v.b, t, 0}).lo())
            sv.vehTyres |= 1u << t;
    sv.engineOn = call(0x4a839c0, {v.a, v.b}).lo() ? 1u : 0u;
    sv.water = call(0x3c0e0a0, {v.a, v.b}).lo() ? 1u : 0u;
    sv.airborne = (!sv.water && !standsOnGround(sv.model) && call(0x3c0ded0, {v.a, v.b}).lo()) ? 1u : 0u;
    return sv;
}

inline void capturePedBag(Val ped, unsigned &outSlot, U &outModel, unsigned &outItemHash) {
    outSlot = 0;
    outModel = 0;
    outItemHash = 0;
    if (!exists(ped))
        return;
    for (unsigned slot : {kSlotDuffleBack, kSlotLeftHand}) {
        Val bag = attachedAtSlot(ped, slot);
        if (exists(bag)) {
            outSlot = slot;
            outModel = model(bag);
            outItemHash = objectItemHash(bag);
            return;
        }
    }
}

inline void ensureWeapon(Val p, unsigned weaponHash);

#include "extras.inl"

inline Pose capture(Val p) {
    Pose s{};
    if (!exists(p))
        return s;
    s.model = model(p);
    s.character = characterHash();
    s.hp = int(call(0x3c09f50, {p.a, p.b}).lo());
    s.maxHp = int(call(0x3c0a3e0, {p.a, p.b}).lo());
    if (s.hp <= 0)
        return {};
    auto pedPos = call(0x3c09d00, {p.a, p.b, 1});
    memcpy(&s.x, &pedPos, 12);
    s.yaw = call(0x3c09ed0, {p.a, p.b}).real();
    s.interior = int(call(0x3e85e00, {p.a, p.b}).lo());
    for (int b = 0; b < 3; ++b)
        if (trackedBoost[b].on.load() && trackedBoost[b].pedLo.load() == p.a && trackedBoost[b].pedHi.load() == p.b)
            s.boosts |= 1u << b;
    float full = abilityFull(p, (s.boosts & 4u) != 0u);
    s.ability = full > 0.0f ? call(0x4501440, {p.a, p.b, 0}).real() / full : -1.0f;
    for (unsigned z = 0; z < 6; ++z)
        s.armour[z] = call(0x4bcb960, {p.a, p.b, z}).real();

    Val inNow = car(p);
    Val v = inNow.valid() ? inNow : call(0x4bcb520, {p.a, p.b});
    if (exists(v) && (inNow.valid() || call(0x4a89b90, {v.a, v.b, 0, 0}).lo())) {
        auto vpos = call(0x3c09d00, {v.a, v.b, 1});
        float vc[3]{};
        memcpy(vc, &vpos, 12);
        float dx = vc[0] - s.x, dy = vc[1] - s.y;
        if (inNow.valid() || dx * dx + dy * dy < 60.0f * 60.0f) {
            s.hasVehicle = 1;
            s.inVehicle = inNow.valid() ? 1u : 0u;
            s.vehicle = model(v);
            s.vehId = vehicleDecorId(v);
            s.vx = vc[0];
            s.vy = vc[1];
            s.vz = vc[2];
            s.vheading = call(0x3c09ed0, {v.a, v.b}).real();
            auto rot = call(0x3c0a7b0, {v.a, v.b, 2});
            memcpy(&s.rx, &rot, 12);
            auto vel = call(0x3c0a880, {v.a, v.b, U(-1LL)});
            memcpy(s.velocity, &vel, 12);
            s.engine = call(0x4a865d0, {v.a, v.b}).real();
            s.body = call(0x4a86150, {v.a, v.b}).real();
            s.tank = call(0x4a87020, {v.a, v.b}).real();
            float cap = 0.0f, lvl = 0.0f;
            call(0x4a86fc0, {v.a, v.b, U(&cap), U(&lvl)});
            s.petrol = cap > 0.0f ? (lvl / cap) : -1.0f;
            s.dirt = call(0x4a863a0, {v.a, v.b}).real();
            for (unsigned t = 0; t < 8; ++t)
                if (call(0x4a8aaf0, {v.a, v.b, t, 0}).lo())
                    s.vehTyres |= 1u << t;
            s.engineOn = call(0x4a839c0, {v.a, v.b}).lo() ? 1u : 0u;
            s.water = call(0x3c0e0a0, {v.a, v.b}).lo() ? 1u : 0u;
            s.airborne = (!s.water && !standsOnGround(s.vehicle) && call(0x3c0ded0, {v.a, v.b}).lo()) ? 1u : 0u;
            s.seat = -1;
            if (s.inVehicle) {
                if (call(0x4a85110, {v.a, v.b, U(-1LL)}) == p)
                    s.seat = -1;
                else {
                    int maxSeats = int(call(0x4a86cf0, {s.vehicle}).lo());
                    if (maxSeats < 2 || maxSeats > 16)
                        maxSeats = 8;
                    s.seat = 0;
                    for (int seatIdx = 0; seatIdx < maxSeats - 1; ++seatIdx) {
                        if (call(0x4a85110, {v.a, v.b, U(seatIdx)}) == p) {
                            s.seat = seatIdx;
                            break;
                        }
                    }
                }
            }
        }
    }

    s.h = int(call(0x3cd0e10).lo());
    s.m = int(call(0x3cd0e60).lo());
    s.s = int(call(0x3cd0f00).lo());
    unsigned wPrev = 0, wNext = 0;
    float wBlend = 0.0f;
    call(0x3e889d0, {U(&wPrev), U(&wNext), U(&wBlend)});
    if (wNext) {
        s.weatherPrev = wPrev;
        s.weatherNext = wNext;
        s.weatherBlend = wBlend;
        s.hasWeather = 1;
    } else {
        s.weatherNext = call(0x3e86ec0).lo();
        s.weatherPrev = s.weatherNext;
        s.weatherBlend = 0.0f;
        s.hasWeather = s.weatherNext ? 1u : 0u;
    }
    alignas(16) U weapon[8]{};
    if (call(0x4a82950, {p.a, p.b, U(weapon), 0, 0}).lo())
        s.weapon = unsigned(weapon[0]);
    clothes(p, s);
    return s;
}

inline ExtPose captureExt(Val p, const Pose &basePose, const ExtPose *scriptFallback = nullptr) {
    ExtPose ext{};
    if (!exists(p) || !basePose.valid())
        return ext;

    const bool canUseScriptRes = hasActiveScriptHandler();
    capturePedBag(p, ext.playerBagSlot, ext.playerBagModel, ext.playerBagItemHash);

    Val playerVeh = car(p);
    if (!exists(playerVeh))
        playerVeh = call(0x4bcb520, {p.a, p.b});

    // Capture other playable character (Partner: Jason / Lucia) via PERSCHAR + live partner ped.
    const unsigned pHash = partnerCharHash();
    if (pHash) {
        auto &pt = ext.partner;
        pt.charHash = pHash;
        pt.switchActive = switchPartnerActive() ? 1u : 0u;

        if (canUseScriptRes) {
            Val pc = queryPerschar(pHash);
            if (pc.valid()) {
                auto pp = perscharPos(pc);
                float pcPos[3]{};
                memcpy(pcPos, &pp, 12);
                if (isfinite(pcPos[0]) && isfinite(pcPos[1]) && isfinite(pcPos[2]) &&
                    (abs(pcPos[0]) + abs(pcPos[1]) > 1.0f) && abs(pcPos[0]) < 50000.0f && abs(pcPos[1]) < 50000.0f) {
                    pt.persX = pcPos[0];
                    pt.persY = pcPos[1];
                    pt.persZ = pcPos[2];
                    pt.hasPersPos = 1;
                    pt.x = pcPos[0];
                    pt.y = pcPos[1];
                    pt.z = pcPos[2];
                    pt.valid = 1;
                }
            }
        } else if (scriptFallback && scriptFallback->partner.valid && scriptFallback->partner.charHash == pHash &&
                   scriptFallback->partner.hasPersPos) {
            pt.persX = scriptFallback->partner.persX;
            pt.persY = scriptFallback->partner.persY;
            pt.persZ = scriptFallback->partner.persZ;
            pt.hasPersPos = 1;
            pt.x = pt.persX;
            pt.y = pt.persY;
            pt.z = pt.persZ;
            pt.valid = 1;
        }

        Val ppPed = canUseScriptRes ? resolvePartnerPed(pHash) : partnerPed();
        if (exists(ppPed) && ppPed != p) {
            auto livePos = call(0x3c09d00, {ppPed.a, ppPed.b, 1});
            float lc[3]{};
            memcpy(lc, &livePos, 12);
            if (isfinite(lc[0]) && isfinite(lc[1]) && isfinite(lc[2]) && (abs(lc[0]) + abs(lc[1]) > 1.0f) &&
                abs(lc[0]) < 50000.0f && abs(lc[1]) < 50000.0f) {
                pt.pedSpawned = 1;
                pt.pedModel = model(ppPed);
                pt.x = lc[0];
                pt.y = lc[1];
                pt.z = lc[2];
                pt.yaw = call(0x3c09ed0, {ppPed.a, ppPed.b}).real();
                if (!pt.hasPersPos) {
                    pt.persX = lc[0];
                    pt.persY = lc[1];
                    pt.persZ = lc[2];
                    pt.hasPersPos = 1;
                }
                pt.valid = 1;
                capturePedBag(ppPed, pt.bagSlot, pt.bagModel, pt.bagItemHash);

                Val pIn = car(ppPed);
                Val pVeh = exists(pIn) ? pIn : call(0x4bcb520, {ppPed.a, ppPed.b});
                if (exists(pIn)) {
                    pt.inVehicle = 1;
                    pt.seat = findPedSeat(ppPed, pIn);
                    if (exists(playerVeh) && pIn == playerVeh) {
                        pt.sameVehicle = 1;
                    } else {
                        SavedVehicle sv = captureVehicleState(pIn);
                        if (sv.valid()) {
                            pt.hasVehicle = 1;
                            pt.vehicle = sv;
                        }
                    }
                } else if (exists(pVeh) && (!exists(playerVeh) || pVeh != playerVeh)) {
                    SavedVehicle sv = captureVehicleState(pVeh);
                    if (sv.valid()) {
                        float dx = sv.vx - pt.x, dy = sv.vy - pt.y;
                        if (sv.vehId || dx * dx + dy * dy < 120.0f * 120.0f) {
                            pt.hasVehicle = 1;
                            pt.vehicle = sv;
                        }
                    }
                }
            }
        }
    }

    // Collect all tracked vehicles (personal vehicles for both protagonists + AmbientVehicleSaveData vehicles
    // tagged with kVehicleIdDecor 0x45EEBD7D) within 400m of player and around partner.
    vector<pair<float, SavedVehicle>> found;
    auto addVeh = [&](const SavedVehicle &sv, float dist2) {
        if (!sv.valid())
            return;
        for (const auto &it : found) {
            if (sv.vehId && it.second.vehId == sv.vehId)
                return;
            if (!sv.vehId && !it.second.vehId && it.second.model == sv.model) {
                float dx = it.second.vx - sv.vx, dy = it.second.vy - sv.vy;
                if (dx * dx + dy * dy < 4.0f)
                    return;
            }
        }
        found.emplace_back(dist2, sv);
    };

    // Always prioritize partner's distinct vehicle and player's own tracked vehicle first (main-thread safe).
    if (ext.partner.valid && ext.partner.hasVehicle && ext.partner.vehicle.valid()) {
        float dx = ext.partner.vehicle.vx - basePose.x;
        float dy = ext.partner.vehicle.vy - basePose.y;
        addVeh(ext.partner.vehicle, dx * dx + dy * dy * 0.25f);
    }
    if (exists(playerVeh) && vehicleDecorId(playerVeh)) {
        SavedVehicle sv = captureVehicleState(playerVeh);
        if (sv.valid()) {
            float dx = sv.vx - basePose.x, dy = sv.vy - basePose.y;
            addVeh(sv, dx * dx + dy * dy);
        }
    }

    if (canUseScriptRes) {
        auto scanArea = [&](float cx, float cy, float cz, float radius) {
            U set = call(0x3e83890, {1}).a;
            if (!set)
                return;
            Val at = vxyz(cx, cy, cz);
            int n = int(call(0x3c096b0, {at.a, at.b, bit_cast<unsigned>(radius), set, 2}).lo());
            int sz = n > 0 ? int(call(0x3e85fe0, {set}).lo()) : 0;
            for (int k = 0; k < sz && k < 512; ++k) {
                U item = call(0x3e85c20, {U(k), set}).a;
                Val h = call(0x3e88100, {item});
                if (!exists(h))
                    continue;
                unsigned vid = vehicleDecorId(h);
                if (!vid)
                    continue;
                SavedVehicle sv = captureVehicleState(h);
                if (!sv.valid())
                    continue;
                float dx = sv.vx - basePose.x, dy = sv.vy - basePose.y;
                addVeh(sv, dx * dx + dy * dy);
            }
            call(0x3e83b00, {set});
        };

        scanArea(basePose.x, basePose.y, basePose.z, 400.0f);
        if (ext.partner.valid) {
            float pdx = ext.partner.x - basePose.x, pdy = ext.partner.y - basePose.y;
            if (pdx * pdx + pdy * pdy > 150.0f * 150.0f)
                scanArea(ext.partner.x, ext.partner.y, ext.partner.z, 180.0f);
        }
    } else if (scriptFallback && scriptFallback->vehicleCount) {
        // Main-thread serialization cannot call CREATE_ITEMSET (0x3e83890); merge the fresh script-thread scan.
        const unsigned n = min<unsigned>(scriptFallback->vehicleCount, kMaxSavedVehicles);
        for (unsigned k = 0; k < n; ++k) {
            const auto &sv = scriptFallback->vehicles[k];
            if (!sv.valid())
                continue;
            float dx = sv.vx - basePose.x, dy = sv.vy - basePose.y;
            addVeh(sv, dx * dx + dy * dy);
        }
    }

    sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    ext.vehicleCount = unsigned(min<size_t>(found.size(), kMaxSavedVehicles));
    for (unsigned i = 0; i < ext.vehicleCount; ++i)
        ext.vehicles[i] = found[i].second;

    return ext;
}

inline void ensureWeapon(Val p, unsigned weaponHash) {
    if (!exists(p))
        return;
    if (call(0x4a8b730, {p.a, p.b, 0}).lo()) {
        call(0x4a81440, {p.a, p.b, 1});
        call(0x4a90af0, {p.a, p.b, 0});
    }
    if (!weaponHash || weaponHash == 0x5595784Fu)
        return;
    if (!call(0x4a881d0, {p.a, p.b, weaponHash, 0, 0}).lo())
        return;
    alignas(16) U cur[8]{};
    if (!call(0x4a82950, {p.a, p.b, U(cur), 0, 0}).lo() || unsigned(cur[0]) != weaponHash)
        call(0x4a8eca0, {p.a, p.b, weaponHash, 1, 0, 0, 0, 4});
}

inline void applyPedState(const Pose &s, Val p, Handler setClock, bool heldInPlace, float *outErr = nullptr) {
    if (!s.valid() || model(p) != s.model)
        return;
    if (s.character && characterHash() != s.character)
        return;
    auto curPos = call(0x3c09d00, {p.a, p.b, 1});
    float pc[3]{};
    memcpy(pc, &curPos, 12);
    float dx = pc[0] - s.x, dy = pc[1] - s.y, dz = pc[2] - s.z;
    if (outErr) {
        outErr[0] = dx;
        outErr[1] = dy;
        outErr[2] = dz;
    }
    if (!heldInPlace && (dx * dx + dy * dy > 0.04f || fabsf(dz) > 0.15f) && call(0x3c0ce60, {p.a, p.b}).lo()) {
        Val pos = xyz(s);
        call(0x3c135b0, {p.a, p.b, pos.a, pos.b, bit_cast<unsigned>(s.yaw), 0, 0, 0});
    }
    call(0x3c13b80, {p.a, p.b, bit_cast<unsigned>(s.yaw)});
    constexpr unsigned boostRva[3]{0x4507f50u, 0x4508430u, 0x45082a0u};
    for (int b = 0; b < 3; ++b) {
        if ((s.boosts & (1u << b)) && !trackedBoost[b].on.load()) {
            ownBoostCall = true;
            call(boostRva[b], {p.a, p.b, 1, 1});
            ownBoostCall = false;
            trackedBoost[b].pedLo = p.a;
            trackedBoost[b].pedHi = p.b;
            trackedBoost[b].on = true;
        }
    }
    if (s.ability >= 0.0f && isfinite(s.ability)) {
        call(0x4508320, {p.a, p.b, 0, 0});
        call(0x44fcbf0, {p.a, p.b, 0, bit_cast<unsigned>(min(s.ability, 1.0f)), 0, 1});
    }
    for (unsigned z = 0; z < 6; ++z) {
        if (isfinite(s.armour[z]) && s.armour[z] > 0.0f && s.armour[z] > call(0x4bcb960, {p.a, p.b, z}).real())
            call(0x4bca200, {p.a, p.b, bit_cast<unsigned>(s.armour[z]), z, 0});
    }
    int maxHp = int(call(0x3c0a3e0, {p.a, p.b}).lo());
    int targetHp = (maxHp > 0 && s.hp > maxHp) ? maxHp : s.hp;
    if (targetHp > 0)
        call(0x3c13be0, {p.a, p.b, unsigned(targetHp), 0, 0, 0, 0});
    ensureWeapon(p, s.weapon);
    int curH = int(call(0x3cd0e10).lo()), curM = int(call(0x3cd0e60).lo());
    if (curH * 60 + curM + 720 >= s.h * 60 + s.m)
        invoke(setClock, {unsigned(s.h), unsigned(s.m), unsigned(s.s), 0});
    if (s.hasWeather && s.weatherNext) {
        float blend = isfinite(s.weatherBlend) ? clamp(s.weatherBlend, 0.0f, 1.0f) : 0.0f;
        call(0x3e92010, {s.weatherPrev ? s.weatherPrev : s.weatherNext, s.weatherNext, bit_cast<unsigned>(blend), 0});
    }
}
} // namespace ss
