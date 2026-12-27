// Called from the scripting thread only. Persistent values never contain live game handles.
template <class T> T entry(unsigned rva) { return reinterpret_cast<T>(base + rva); }

inline void clothes(Val ped, Pose &out) {
    unsigned id = call(0x3e8f4a0).lo();
    if (id == UINT_MAX)
        return;
    if (call(0x3e83710, {ped.a, ped.b, id}).lo()) {
        using Lock = void (*)(void *);
        void *gate = base + 0x7895ab8;
        entry<Lock>(0x4b40)(gate);
        auto rec = entry<unsigned char *(*)(unsigned)>(0x2772490)(id);
        if (rec) {
            unsigned n = 0;
            void *items = nullptr;
            memcpy(&n, rec + 0x4c, 4);
            memcpy(&items, rec + 0x50, 8);
            if (items && n && n <= size(out.items) &&
                ReadProcessMemory(GetCurrentProcess(), items, out.items, n * 8, nullptr))
                out.count = n;
        }
        entry<Lock>(0x4d9dab0)(gate);
    }
    call(0x3e8ee50, {id});
}

inline Val findSavedVehicle(const Pose &s, float *outDist = nullptr) {
    Val best{};
    float radius = s.vehId ? 800.0f : 12.0f;
    float bestD2 = radius * radius * 4.0f;
    U set = call(0x3e83890, {1}).a;
    if (set) {
        Val at = vxyz(s.vx, s.vy, s.vz);
        int n = int(call(0x3c096b0, {at.a, at.b, bit_cast<unsigned>(radius), set, 2}).lo());
        int sz = n > 0 ? int(call(0x3e85fe0, {set}).lo()) : 0;
        for (int k = 0; k < sz && k < 512; ++k) {
            U item = call(0x3e85c20, {U(k), set}).a;
            Val h = call(0x3e88100, {item});
            if (!exists(h) || model(h) != s.vehicle)
                continue;
            if (s.vehId && vehicleDecorId(h) != s.vehId)
                continue;
            auto p = call(0x3c09d00, {h.a, h.b, 1});
            float c[3]{};
            memcpy(c, &p, 12);
            float dx = c[0] - s.vx, dy = c[1] - s.vy, d2 = dx * dx + dy * dy;
            if (d2 < bestD2) {
                bestD2 = d2;
                best = h;
            }
        }
        call(0x3e83b00, {set});
    }
    if (!best.valid() && !s.vehId) {
        Val at = vxyz(s.vx, s.vy, s.vz);
        Val nearVeh = call(0x4a824c0, {at.a, at.b, bit_cast<unsigned>(8.0f), s.vehicle, 70});
        if (exists(nearVeh) && model(nearVeh) == s.vehicle) {
            best = nearVeh;
            bestD2 = 0.0f;
        }
    }
    if (outDist)
        *outDist = best.valid() ? sqrtf(bestD2) : 1e9f;
    return best;
}

struct Extras {
    Pose saved{};
    U since = 0;
    unsigned collection = UINT_MAX;
    int outfitPhase = 0; // 0 idle, 1 wait, 2 load, 3 verify
    int outfitTries = 0;
    U outfitAt = 0;
    int vehicleStep = 0; // 0 wait game vehicle, 1 model requested, 2 spawn submitted, 3 done
    U heldVehLo = 0, heldVehHi = 0;
    bool held = false;
    bool rearmWeapon = false;
    U rearmUntil = 0;
    U posGuardUntil = 0;
    int posSnaps = 0;

    void releaseHold(Val ped) {
        if (!held)
            return;
        held = false;
        if (exists(ped))
            call(0x3c08a00, {ped.a, ped.b, 0});
        Val hv{heldVehLo, heldVehHi};
        if (exists(hv))
            call(0x3c08a00, {hv.a, hv.b, 0});
        heldVehLo = heldVehHi = 0;
    }

    void close() {
        releaseHold(player());
        if (collection != UINT_MAX)
            call(0x3e8ee50, {collection});
        if (vehicleStep == 1 || vehicleStep == 2)
            call(0x4460770, {saved.vehicle});
        *this = {};
    }

    void begin(const Pose &s) {
        close();
        saved = s;
        since = GetTickCount64();
        outfitPhase = (s.count && s.count <= size(s.items)) ? 1 : 0;
        outfitAt = since;
        rearmWeapon = (s.weapon != 0 && s.weapon != 0x5595784Fu);
        rearmUntil = since + 3500;
        posGuardUntil = (!s.inVehicle && s.valid()) ? (since + 1500) : 0;
        posSnaps = 0;
    }

    void holdForSpecialPhase(Val ped) {
        if (!since || !saved.hasVehicle || !saved.inVehicle || !(saved.airborne || saved.water))
            return;
        if (!exists(ped))
            return;
        auto cur = call(0x3c09d00, {ped.a, ped.b, 1});
        float pc[3]{};
        memcpy(pc, &cur, 12);
        float dx = pc[0] - saved.x, dy = pc[1] - saved.y;
        if (dx * dx + dy * dy > 225.0f)
            return;
        call(0x3c08a00, {ped.a, ped.b, 1});
        held = true;
        if (saved.airborne) {
            Val hv{heldVehLo, heldVehHi};
            if (!exists(hv)) {
                hv = findSavedVehicle(saved);
                if (exists(hv)) {
                    heldVehLo = hv.a;
                    heldVehHi = hv.b;
                    Val pos = vxyz(saved.vx, saved.vy, saved.vz);
                    call(0x3c135b0, {hv.a, hv.b, pos.a, pos.b, bit_cast<unsigned>(saved.vheading), 0, 0, 0});
                }
            }
            if (exists(hv))
                call(0x3c08a00, {hv.a, hv.b, 1});
        }
    }

    bool submitVehicleSpawn() {
        alignas(16) unsigned char req[192]{};
        auto put = [&](unsigned at, auto val) { memcpy(req + at, &val, sizeof val); };
        const bool ground = standsOnGround(saved.vehicle);
        put(0, saved.vehicle);
        put(28, -1);
        put(32, saved.vx);
        put(36, saved.vy);
        put(40, ground ? saved.vz + 0.35f : saved.vz);
        put(48, saved.vheading);
        req[58] = req[69] = 1;
        put(84, 3.0f);
        put(96, 9);
        put(104, req + 112);
        put(180, -1);
        alignas(16) U callbacks[12]{};
        int status = 0;
        auto id = entry<unsigned (*)(void *, void *, int *)>(0x4abe250)(req, callbacks, &status);
        return id != UINT_MAX;
    }

    void finishVehicle(Val ped, Val v, float dist, bool created) {
        releaseHold(ped);
        const bool air = saved.airborne != 0;
        const bool ground = standsOnGround(saved.vehicle);
        auto vcur = call(0x3c09d00, {v.a, v.b, 1});
        float vc[3]{};
        memcpy(vc, &vcur, 12);
        if (air || created || dist > 0.35f || fabsf(vc[2] - saved.vz) > 0.25f) {
            Val pos = vxyz(saved.vx, saved.vy, ground ? saved.vz + 0.3f : saved.vz);
            call(0x3c135b0, {v.a, v.b, pos.a, pos.b, bit_cast<unsigned>(saved.vheading), 0, 0, 0});
            if (ground)
                call(0x4a94020, {v.a, v.b, 1, 0, 0});
            else {
                Val rot = vxyz(saved.rx, saved.ry, saved.rz);
                call(0x3c14d00, {v.a, v.b, rot.a, rot.b, 2, 1});
            }
        }
        if (isfinite(saved.body) && saved.body >= 0.0f && saved.body <= 1.0f)
            call(0x4a91fd0, {v.a, v.b, bit_cast<unsigned>(saved.body)});
        if (isfinite(saved.engine) && saved.engine >= 0.0f && saved.engine <= 1.0f)
            call(0x4a93100, {v.a, v.b, bit_cast<unsigned>(saved.engine)});
        if (isfinite(saved.tank) && saved.tank >= 0.0f && saved.tank <= 1.0f)
            call(0x4a94170, {v.a, v.b, bit_cast<unsigned>(saved.tank)});
        if (isfinite(saved.petrol) && saved.petrol >= 0.0f && saved.petrol <= 1.0f)
            call(0x4a90d90, {v.a, v.b, bit_cast<unsigned>(saved.petrol)});
        if (isfinite(saved.dirt) && saved.dirt >= 0.0f && saved.dirt <= 1.0f)
            call(0x4a92aa0, {v.a, v.b, bit_cast<unsigned>(saved.dirt)});
        for (unsigned t = 0; t < 8; ++t) {
            if ((saved.vehTyres & (1u << t)) && !call(0x4a8aaf0, {v.a, v.b, t, 0}).lo())
                call(0x4a94c70, {v.a, v.b, t, 0, bit_cast<unsigned>(1000.0f)});
        }
        if (saved.inVehicle) {
            int seat = saved.seat;
            if (seat < -1 || seat > 15)
                seat = -1;
            if (call(0x4a8a720, {v.a, v.b, U(int64_t(seat))}).lo() || call(0x4a85110, {v.a, v.b, U(int64_t(seat))}) == ped)
                call(0x4bfa240, {ped.a, ped.b, v.a, v.b, U(int64_t(seat))});
            else if (call(0x4a8a720, {v.a, v.b, U(-1LL)}).lo())
                call(0x4bfa240, {ped.a, ped.b, v.a, v.b, U(-1LL)});
            if (saved.engineOn)
                call(0x4a93160, {v.a, v.b, 1, 1, 0});
            if (air) {
                if (call(0x4a898a0, {saved.vehicle}).lo())
                    call(0x4a8fc00, {v.a, v.b});
                if (hypot(saved.velocity[0], saved.velocity[1], saved.velocity[2]) < 250.0f) {
                    Val vel = vxyz(saved.velocity[0], saved.velocity[1], saved.velocity[2]);
                    call(0x3c14f10, {v.a, v.b, vel.a, vel.b});
                }
            }
        }
        if (vehicleStep == 1 || vehicleStep == 2)
            call(0x4460770, {saved.vehicle});
        vehicleStep = 3;
        saved.hasVehicle = 0;
    }

    void updateVehicle(Val ped, U elapsed) {
        if (!saved.hasVehicle || !saved.vehicle || vehicleStep == 3)
            return;
        float dist = 1e9f;
        Val v = car(ped);
        if (exists(v) && model(v) == saved.vehicle) {
            dist = 0.0f;
            finishVehicle(ped, v, dist, vehicleStep == 2);
            return;
        }
        v = findSavedVehicle(saved, &dist);
        if (exists(v)) {
            finishVehicle(ped, v, dist, vehicleStep == 2);
            return;
        }
        // Wait for the game's vehicle script (invoked with checkpoint kind 2) before spawning a replacement.
        U waitMs = saved.vehId ? 6500 : 1800;
        if (elapsed < waitMs)
            return;
        if (saved.vehId && !saved.inVehicle) {
            vehicleStep = 3;
            saved.hasVehicle = 0;
            return;
        }
        if (vehicleStep == 0) {
            call(0x4461060, {saved.vehicle});
            vehicleStep = 1;
        } else if (vehicleStep == 1 && call(0x44695e0, {saved.vehicle}).lo() && submitVehicleSpawn()) {
            vehicleStep = 2;
        }
    }

    void updateOutfit(Val ped, U nowMs) {
        if (!outfitPhase || !saved.count || saved.count > size(saved.items))
            return;
        if (outfitPhase == 1) {
            if (nowMs - outfitAt < 2000)
                return;
            collection = call(0x3e8f4a0).lo();
            if (collection == UINT_MAX) {
                outfitPhase = 0;
                return;
            }
            unsigned inserted = 0;
            for (unsigned i = 0; i < saved.count; ++i)
                if (call(0x3e82810, {collection, saved.items[i]}).lo())
                    ++inserted;
            alignas(32) U done[4]{}, fail[4]{};
            if (!inserted || !entry<bool (*)(unsigned, unsigned char, void *, void *)>(0x27993d0)(collection, 6, done, fail)) {
                call(0x3e8ee50, {collection});
                collection = UINT_MAX;
                outfitPhase = 0;
                return;
            }
            outfitPhase = 2;
            outfitAt = nowMs;
            return;
        }
        if (outfitPhase == 2) {
            Val appearance = call(0x3e84bb0, {collection});
            if (appearance.valid() && call(0x3e89020, {appearance.a, appearance.b}).lo()) {
                call(0x3e82a30, {ped.a, ped.b, appearance.a, appearance.b, 0});
                call(0x3e8ee50, {collection});
                collection = UINT_MAX;
                ++outfitTries;
                outfitPhase = 3;
                outfitAt = nowMs;
            } else if (nowMs - outfitAt > 8000) {
                call(0x3e8ee50, {collection});
                collection = UINT_MAX;
                outfitPhase = 0;
            }
            return;
        }
        if (outfitPhase == 3) {
            if (nowMs - outfitAt < 2800)
                return;
            Pose cur{};
            clothes(ped, cur);
            bool same = cur.count == saved.count;
            if (same) {
                U a[128]{}, b[128]{};
                memcpy(a, cur.items, cur.count * sizeof(U));
                memcpy(b, saved.items, saved.count * sizeof(U));
                sort(a, a + cur.count);
                sort(b, b + saved.count);
                same = equal(a, a + cur.count, b);
            }
            if (same || outfitTries >= 2) {
                outfitPhase = 0;
            } else {
                outfitPhase = 1;
                outfitAt = nowMs - 2000;
            }
        }
    }

    void update(Val ped) {
        if (!since)
            return;
        U t = GetTickCount64();
        U elapsed = t - since;
        if (elapsed > 20000 || model(ped) != saved.model) {
            close();
            return;
        }
        if (rearmWeapon) {
            if (t >= rearmUntil)
                rearmWeapon = false;
            else {
                alignas(16) U cur[8]{};
                if (!call(0x4a82950, {ped.a, ped.b, U(cur), 0, 0}).lo() || unsigned(cur[0]) == 0 ||
                    unsigned(cur[0]) == 0x5595784Fu) {
                    ensureWeapon(ped, saved.weapon);
                    rearmWeapon = false;
                }
            }
        }
        if (posGuardUntil && t < posGuardUntil && posSnaps < 3 && !saved.inVehicle && !held &&
            call(0x3c0ce60, {ped.a, ped.b}).lo()) {
            auto cur = call(0x3c09d00, {ped.a, ped.b, 1});
            float pc[3]{};
            memcpy(pc, &cur, 12);
            float dx = pc[0] - saved.x, dy = pc[1] - saved.y, dz = pc[2] - saved.z;
            if (dx * dx + dy * dy > 0.12f || fabsf(dz) > 0.25f) {
                Val pos = xyz(saved);
                call(0x3c135b0, {ped.a, ped.b, pos.a, pos.b, bit_cast<unsigned>(saved.yaw), 0, 0, 0});
                call(0x3c13b80, {ped.a, ped.b, bit_cast<unsigned>(saved.yaw)});
                ++posSnaps;
            }
        }
        updateVehicle(ped, elapsed);
        updateOutfit(ped, t);
        if (!saved.hasVehicle && !outfitPhase && !rearmWeapon && (!posGuardUntil || t >= posGuardUntil))
            close();
    }
} extras;
