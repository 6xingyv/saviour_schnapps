#pragma once
// Clean-room 0x08D17348::0x2AF7 mission launch envelope parser/splicer & 0x08D17348::0x6894 checkpoint injector.
// Part 1 (ss::envelope): completely portable (no Windows/game pointers) so offline safety checks can verify it.
// Part 2 (ss::checkpoint): live mission & checkpoint telemetry + GC wrapper rewrite (enabled when SS_WITH_GAME_RUNTIME is defined).

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace ss::envelope {

// Verified RAGE 9 script serializer tags & type hashes (Decompiled/Scripts/project.json, shared.cs, gamemodes.cs):
//   0x08D17348::0x2AF7 = type_60DDE71F5A40222D (mission launch envelope)
//   0x08D17348::0x6894 = type_E9CB98105C3E68A7 (72-byte checkpoint jump parameter)
//   0x08D17348::0x37FB = type_7DD40C3B2ED9079E (parent RPC descriptor)
//   0x08D17348::0x0FAC = type_233C8D59889E32F0 (service id)
//   0x08D17348::0x2835 = area pre-trigger script tag
constexpr uint64_t kTagLaunchEnvelope2AF7 = 0x08D1734800002AF7ULL;
constexpr uint64_t kTagMapHeader0842 = 0xE435BF6C00000842ULL;
constexpr uint64_t kTagMapBody0109 = 0xE435BF6C00000109ULL;
constexpr uint64_t kTagMapEntry04B8 = 0xE435BF6C000004B8ULL;
constexpr uint64_t kTagCheckpoint6894 = 0x08D1734800006894ULL;
constexpr uint64_t kTagBlobHeader = 0x00000000C0000039ULL;

constexpr uint64_t kKeyParentRpc37FB = 0x7DD40C3B2ED9079EULL;
constexpr uint64_t kKeyCheckpoint6894 = 0xE9CB98105C3E68A7ULL;
constexpr uint64_t kKeyService0FAC = 0x233C8D59889E32F0ULL;
constexpr uint64_t kKeyTriggerArea2835 = 0x5AB60D79146B6B3CULL;

constexpr size_t kOffCount64 = 0x38;
constexpr size_t kOffMiddle = 0x40;
constexpr size_t kOffCount32 = 0x58;
constexpr size_t kOffSlotTable = 0x5C;
constexpr size_t kEntryPrefixLen = 0x24;
constexpr size_t kCheckpointBlobLen = 72;

template <class T> inline T readLe(const uint8_t *p) {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

template <class T> inline void appendLe(std::vector<uint8_t> &out, T v) {
    uint8_t buf[sizeof(T)];
    std::memcpy(buf, &v, sizeof(T));
    out.insert(out.end(), buf, buf + sizeof(T));
}

template <class T> inline void writeLe(uint8_t *p, T v) { std::memcpy(p, &v, sizeof(T)); }

struct MapEntry {
    uint64_t keyHash = 0;
    uint64_t blobTag = 0;
    std::vector<uint8_t> blob;
};

struct ParsedEnvelope {
    uint8_t headPrefix[kOffCount64]{};
    uint8_t midBytes[kOffCount32 - kOffMiddle]{};
    std::vector<MapEntry> entries;
    bool canonicalSlots = true;
    bool hasParentRpc = false;
    bool hasTriggerArea = false;
    bool hasCheckpoint = false;
    uint32_t existingCheckpoint = 0;
};

inline std::vector<uint8_t> makeCheckpoint6894Blob(uint32_t checkpointHash) {
    std::vector<uint8_t> blob(kCheckpointBlobLen, 0);
    // Matches gamemodes.cs::func_152632 construction of type_E9CB98105C3E68A7:
    //   +0x00 u64 tag = 0x08D1734800006894
    //   +0x08 u32 enable = 1 (f_8 = true)
    //   +0x0C u32 checkpointHash (f_C)
    //   +0x18..+0x33 zeros (default pos / flags)
    //   +0x34 u32 jump = 1 (f_34 = true)
    writeLe<uint64_t>(blob.data() + 0x00, kTagCheckpoint6894);
    writeLe<uint32_t>(blob.data() + 0x08, 1u);
    writeLe<uint32_t>(blob.data() + 0x0C, checkpointHash);
    writeLe<uint32_t>(blob.data() + 0x34, 1u);
    return blob;
}

inline bool parse2AF7(const uint8_t *src, size_t len, ParsedEnvelope &out) {
    out = {};
    if (!src || len < kOffSlotTable || len > (4u << 20))
        return false;
    if (readLe<uint64_t>(src + 0x00) != kTagLaunchEnvelope2AF7)
        return false;
    if (readLe<uint64_t>(src + 0x08) != 2ULL)
        return false;
    if (readLe<uint64_t>(src + 0x18) != kTagMapHeader0842)
        return false;
    if (readLe<uint64_t>(src + 0x28) != kTagMapBody0109)
        return false;
    if (readLe<uint64_t>(src + 0x50) != kTagMapEntry04B8)
        return false;

    const uint64_t count64 = readLe<uint64_t>(src + kOffCount64);
    const uint32_t count32 = readLe<uint32_t>(src + kOffCount32);
    if (count64 != uint64_t(count32) || count32 > 64u)
        return false;
    if (size_t(count32) * 8u > len - kOffSlotTable)
        return false;

    std::memcpy(out.headPrefix, src, kOffCount64);
    std::memcpy(out.midBytes, src + kOffMiddle, kOffCount32 - kOffMiddle);

    for (uint32_t i = 0; i < count32; ++i) {
        if (readLe<uint64_t>(src + kOffSlotTable + size_t(i) * 8u) != uint64_t(2u * i + 5u))
            out.canonicalSlots = false;
    }

    size_t pos = kOffSlotTable + size_t(count32) * 8u;
    out.entries.reserve(count32);
    uint32_t cpCount = 0;

    for (uint32_t i = 0; i < count32; ++i) {
        if (pos + kEntryPrefixLen > len)
            return false;
        const uint64_t entryTag = readLe<uint64_t>(src + pos + 0x00);
        const uint64_t keyHash = readLe<uint64_t>(src + pos + 0x08);
        const uint64_t slotIdx = readLe<uint64_t>(src + pos + 0x10);
        const uint64_t blobTag = readLe<uint64_t>(src + pos + 0x18);
        const uint32_t blobLen = readLe<uint32_t>(src + pos + 0x20);
        if (entryTag != kTagMapEntry04B8 || blobLen > (1u << 20))
            return false;
        if (slotIdx != uint64_t(2u * i + 6u))
            out.canonicalSlots = false;
        pos += kEntryPrefixLen;
        if (pos + blobLen > len)
            return false;

        MapEntry e;
        e.keyHash = keyHash;
        e.blobTag = blobTag;
        e.blob.assign(src + pos, src + pos + blobLen);
        pos += blobLen;

        if (keyHash == kKeyParentRpc37FB)
            out.hasParentRpc = true;
        else if (keyHash == kKeyTriggerArea2835)
            out.hasTriggerArea = true;
        else if (keyHash == kKeyCheckpoint6894) {
            ++cpCount;
            out.hasCheckpoint = true;
            if (blobLen >= 0x10 && readLe<uint64_t>(e.blob.data()) == kTagCheckpoint6894)
                out.existingCheckpoint = readLe<uint32_t>(e.blob.data() + 0x0C);
        }
        out.entries.push_back(std::move(e));
    }

    if (pos != len || cpCount > 1u)
        return false;
    return true;
}

inline std::vector<uint8_t> serialize2AF7(const ParsedEnvelope &env) {
    const uint32_t n = uint32_t(env.entries.size());
    std::vector<uint8_t> out;
    out.reserve(kOffSlotTable + size_t(n) * 64u);
    out.insert(out.end(), env.headPrefix, env.headPrefix + kOffCount64);
    appendLe<uint64_t>(out, uint64_t(n));
    out.insert(out.end(), env.midBytes, env.midBytes + (kOffCount32 - kOffMiddle));
    appendLe<uint32_t>(out, n);
    for (uint32_t i = 0; i < n; ++i)
        appendLe<uint64_t>(out, uint64_t(2u * i + 5u));
    for (uint32_t i = 0; i < n; ++i) {
        const auto &e = env.entries[i];
        appendLe<uint64_t>(out, kTagMapEntry04B8);
        appendLe<uint64_t>(out, e.keyHash);
        appendLe<uint64_t>(out, uint64_t(2u * i + 6u));
        appendLe<uint64_t>(out, e.blobTag);
        appendLe<uint32_t>(out, uint32_t(e.blob.size()));
        out.insert(out.end(), e.blob.begin(), e.blob.end());
    }
    return out;
}

enum class SpliceMode { Failed = 0, Inserted = 1, PatchedInPlace = 2, Replaced = 3 };

// Inserts or updates the 0x08D17348::0x6894 checkpoint parameter inside a 0x2AF7 launch envelope,
// preserving the map's low-32-bit key ordering and canonical slot renumbering (2*i+5, 2*i+6).
inline bool spliceCheckpoint2AF7(const uint8_t *src, size_t len, uint32_t checkpointHash,
                                 std::vector<uint8_t> &outBytes, SpliceMode *outMode = nullptr) {
    if (outMode)
        *outMode = SpliceMode::Failed;
    if (!checkpointHash)
        return false;
    ParsedEnvelope env;
    if (!parse2AF7(src, len, env))
        return false;

    const std::vector<uint8_t> cpBlob = makeCheckpoint6894Blob(checkpointHash);
    SpliceMode mode = SpliceMode::Inserted;
    bool found = false;

    for (auto &e : env.entries) {
        if (e.keyHash == kKeyCheckpoint6894) {
            found = true;
            const bool sameCanonical = (e.blob.size() == kCheckpointBlobLen &&
                                        readLe<uint64_t>(e.blob.data()) == kTagCheckpoint6894);
            e.blobTag = kTagBlobHeader;
            e.blob = cpBlob;
            mode = sameCanonical ? SpliceMode::PatchedInPlace : SpliceMode::Replaced;
            break;
        }
    }

    if (!found) {
        MapEntry added;
        added.keyHash = kKeyCheckpoint6894;
        added.blobTag = kTagBlobHeader;
        added.blob = cpBlob;

        // RAGE 9 script map entries are ordered by the low 32 bits of their type key hash.
        const uint32_t targetLow = uint32_t(kKeyCheckpoint6894 & 0xFFFFFFFFULL);
        auto it = env.entries.begin();
        while (it != env.entries.end() && uint32_t(it->keyHash & 0xFFFFFFFFULL) < targetLow)
            ++it;
        env.entries.insert(it, std::move(added));
        mode = SpliceMode::Inserted;
    }

    outBytes = serialize2AF7(env);
    // Round-trip sanity check on the generated envelope.
    ParsedEnvelope check;
    if (!parse2AF7(outBytes.data(), outBytes.size(), check) || !check.hasCheckpoint ||
        check.existingCheckpoint != checkpointHash || !check.canonicalSlots) {
        outBytes.clear();
        return false;
    }
    if (outMode)
        *outMode = mode;
    return true;
}

} // namespace ss::envelope
