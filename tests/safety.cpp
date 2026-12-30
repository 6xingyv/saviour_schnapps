// Offline compile & logic safety check for Saviour Schnapps (Store, 0x2AF7/0x6894 splicer, VM bytecode encoder).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "checkpoint.hpp"
#include "mission_names.hpp"
#include "store.hpp"
#include "vm_patch.hpp"
#include <cassert>
#include <cstdio>

using namespace ss;

int main() {
    // 1. Store, 83-slot indexing, base-slot protection, mid-mission checkpoint & replay catalog checks.
    auto scratch =
        fs::temp_directory_path() / format("SaviourSchnapps-check-{}-{}", GetCurrentProcessId(), GetTickCount64());
    assert(fs::create_directory(scratch));
    auto root = scratch / "profile";
    fs::create_directory(root);
    Store s(root);
    int n = 0;
    for (int page = 1; page <= 8; ++page)
        for (int r = 0; r < 15; r++)
            if (indexOf(page, r) >= 0)
                assert(indexOf(page, r) == n++);
    assert(n == 83 && nativeRow("SARC0015") == 15 && nativeRow("SARC0016") == -1);

    Image img{string(4096, 'a'), string(296, 'b')};
    unsigned fields[2]{6, 4096};
    memcpy(img.header.data(), fields, sizeof fields);
    auto name = nameOf(0, 1);
    auto v = img.publish(root, name);
    auto mv = img.publishAutosaveMirror(root);
    assert(mv == 1 && Image::read(root, "SARC0015", mv).hash() == img.hash());
    ExtPose ext0{};
    ext0.playerBagSlot = 0x2A0DE6F6u;
    ext0.playerBagModel = 0x11223344u;
    ext0.partner.valid = 1;
    ext0.partner.charHash = 0xA1B2C3D4u;
    ext0.partner.hasPersPos = 1;
    ext0.partner.persX = 120.5f;
    ext0.partner.persY = -450.25f;
    ext0.partner.persZ = 18.0f;
    ext0.vehicleCount = 1;
    ext0.vehicles[0].model = 0x55667788u;
    ext0.vehicles[0].vehId = 42;
    ext0.vehicles[0].vx = 125.0f;
    ext0.vehicles[0].vy = -440.0f;
    ext0.vehicles[0].vz = 18.2f;
    s.commit(0, 1, v, {}, img.hash(), 0, 0, TriggerManual, "Test", &ext0);
    assert(Store(root).matches(0) && s.book.next(0, 32) == 1);
    auto reloaded = Store(root);
    auto loadedExt = reloaded.extOf(0, reloaded.book.slots[0].seq);
    assert(loadedExt.seq == reloaded.book.slots[0].seq && loadedExt.playerBagSlot == 0x2A0DE6F6u &&
           loadedExt.partner.valid == 1 && loadedExt.partner.charHash == 0xA1B2C3D4u &&
           loadedExt.vehicleCount == 1 && loadedExt.vehicles[0].vehId == 42);
    assert(reloaded.extOf(0, reloaded.book.slots[0].seq + 1).seq == 0);
    reloaded.clearExt(0);
    assert(Store(root).extOf(0, reloaded.book.slots[0].seq).seq == 0);
    s = Store(root);

    // Record a mid-mission checkpoint referencing slot 0 -> slot 0 becomes base-protected.
    CheckpointSave cp{};
    cp.missionScriptHash = 0x73E0C081u; // bankheistfinale
    cp.missionContentId = 0x10BB0C98u;
    cp.checkpointHash = 0x12345678u;
    cp.checkpointOrd = 2;
    cp.baseSlotId = 0;
    cp.baseSlotSeq = s.book.slots[0].seq;
    cp.baseSlotHash = s.book.slots[0].hash;
    U cpSeq = 0;
    int cpIdx = s.recordCheckpoint(cp, &cpSeq);
    assert(cpIdx == 0 && cpSeq == 1 && Store(root).book.isBaseSlotProtected(0));
    assert(lookupMissionScriptName(0x73E0C081u) == "bankheistfinale");

    s.toggle(0);
    assert(Store(root).book.slots[0].locked);
    for (auto &row : s.book.slots)
        row.locked = 1;
    assert(s.book.next(0, 32) == -1 && s.book.next(62, 20) == -1);
    s = Store(root);
    s.toggle(0);
    try {
        s.commit(0, 0, 9, {}, img.hash());
        assert(false);
    } catch (const exception &) {
    }
    assert(Store(root).matches(0));
    ofstream(folder(root, name) / "v1" / "1", ios::binary) << string(296, 'x');
    assert(!s.matches(0));
    fs::remove_all(scratch);

    // 2. Portable 0x2AF7/0x6894 envelope splice round-trip check.
    envelope::ParsedEnvelope baseEnv{};
    envelope::writeLe<uint64_t>(baseEnv.headPrefix + 0x00, envelope::kTagLaunchEnvelope2AF7);
    envelope::writeLe<uint64_t>(baseEnv.headPrefix + 0x08, 2ULL);
    envelope::writeLe<uint64_t>(baseEnv.headPrefix + 0x18, envelope::kTagMapHeader0842);
    envelope::writeLe<uint64_t>(baseEnv.headPrefix + 0x28, envelope::kTagMapBody0109);
    envelope::writeLe<uint64_t>(baseEnv.midBytes + 0x10, envelope::kTagMapEntry04B8);
    baseEnv.entries.push_back({envelope::kKeyParentRpc37FB, envelope::kTagBlobHeader, vector<uint8_t>(12, 0x11)});
    baseEnv.entries.push_back({envelope::kKeyService0FAC, envelope::kTagBlobHeader, vector<uint8_t>(16, 0x22)});
    auto raw2 = envelope::serialize2AF7(baseEnv);

    vector<uint8_t> spliced;
    envelope::SpliceMode sm = envelope::SpliceMode::Failed;
    assert(envelope::spliceCheckpoint2AF7(raw2.data(), raw2.size(), 0xCAFEBABEu, spliced, &sm));
    assert(sm == envelope::SpliceMode::Inserted);
    envelope::ParsedEnvelope parsed3{};
    assert(envelope::parse2AF7(spliced.data(), spliced.size(), parsed3));
    assert(parsed3.entries.size() == 3 && parsed3.hasCheckpoint && parsed3.existingCheckpoint == 0xCAFEBABEu);

    vector<uint8_t> patched;
    assert(envelope::spliceCheckpoint2AF7(spliced.data(), spliced.size(), 0xDEADBEEFu, patched, &sm));
    assert(sm == envelope::SpliceMode::PatchedInPlace && patched.size() == spliced.size());

    // 3. VM Replay revival patch assembly check.
    auto bundle = vmpatch::buildReplayRevivalPatch(0x0B080000u);
    assert(bundle.ok && !bundle.hubBlob.empty() && bundle.mainCall.size() == 7 && bundle.hubDelegate.size() == 7);

    puts("SaviourSchnapps safety OK");
}
