#pragma once
// Clean-room RAGE 9 script VM bytecode encoder & native Mission Replay revival patch builder
// for GTA VI build 1794606036 (Xbox Series 1.0.2.1).
//
// Encoding verified directly in game_scarlett_master.exe (0x03DE2560 VM interpreter):
//   decoded_op      = uint16_t(encoded_op * 0x3315)      -> encode: uint16_t(op * 0x843D)
//   decoded_byte[i] = uint8_t((enc ^ key(i)) * 0x6D)     -> encode: uint8_t((byte * 0x65) ^ key(i))
//   key(i)          = (((8 + i) & 15) << 4) | ((5 ^ i) & 15)
//
// Portable header (no Windows dependencies) so offline checks can verify bytecode assembly.

#include <cstdint>
#include <vector>

namespace ss::vmpatch {

enum Op : uint16_t {
    OpNop = 0,
    OpArgGet0 = 2,
    OpArgGet1 = 3,
    OpArgGet2 = 4,
    OpArgGetWide = 8,
    OpLocalGet0 = 13,
    OpLocalGet1 = 14,
    OpLocalGet3 = 16,
    OpLocalGetWide = 21,
    OpLocalAddr = 22,
    OpLocalSet0 = 24,
    OpLocalSet2 = 26,
    OpPush0 = 33,
    OpPush1 = 34,
    OpPush4 = 37,
    OpPush6 = 39,
    OpPushU8 = 45,
    OpPushI32 = 46,
    OpPushBit = 51,
    OpDup = 53,
    OpObjGetI32 = 60,
    OpObjGetI64 = 62,
    OpThisGetI64 = 63,
    OpObjAddr = 65,
    OpPtrGetI32 = 84,
    OpThisRawGetI64 = 87,
    OpObjSetRef = 103,
    OpObjSetN = 104,
    OpPtrSetI32 = 115,
    OpMakeDelegate = 126,
    OpDrop = 128,
    OpEnter = 131,
    OpCall = 133,
    OpCallMethod = 136,
    OpOp138 = 138,
    OpCallNative = 139,
    OpCast = 141,
    OpRet = 144,
    OpRetValue = 145,
    OpOp147 = 147,
    OpNew = 151,
    OpJmp = 157,
    OpJz = 160,
    OpJzI64 = 161,
    OpJnz = 163,
    OpJneI32 = 169,
    OpOp367 = 367,
    OpOp368 = 368,
};

constexpr uint16_t kInvOpMul = 0x843Du;
constexpr uint8_t kInvByteMul = 0x65u;
static_assert(((0x3315u * kInvOpMul) & 0xFFFFu) == 1u);
static_assert(((0x6Du * kInvByteMul) & 0xFFu) == 1u);

inline uint8_t operandMask(size_t i) {
    return static_cast<uint8_t>((((8u + i) & 15u) << 4) | ((5u ^ i) & 15u));
}

inline uint8_t encodeOperand(uint8_t plain, size_t idx) {
    return static_cast<uint8_t>(uint8_t(plain * kInvByteMul) ^ operandMask(idx));
}

inline uint8_t decodeOperand(uint8_t encoded, size_t idx) {
    return static_cast<uint8_t>(uint8_t(encoded ^ operandMask(idx)) * 0x6Du);
}

class Encoder {
  public:
    explicit Encoder(uint32_t basePc) : origin_(basePc) {}

    uint32_t pc() const { return origin_ + uint32_t(buf_.size()); }
    const std::vector<uint8_t> &bytes() const { return buf_; }
    bool ok() const { return ok_; }

    void emit(Op op, std::initializer_list<uint8_t> operands = {}) {
        const uint16_t enc = static_cast<uint16_t>(uint32_t(op) * kInvOpMul);
        buf_.push_back(uint8_t(enc & 0xFFu));
        buf_.push_back(uint8_t(enc >> 8));
        size_t idx = 0;
        for (uint8_t b : operands)
            buf_.push_back(encodeOperand(b, idx++));
    }

    void emitVec(Op op, const std::vector<uint8_t> &operands) {
        const uint16_t enc = static_cast<uint16_t>(uint32_t(op) * kInvOpMul);
        buf_.push_back(uint8_t(enc & 0xFFu));
        buf_.push_back(uint8_t(enc >> 8));
        for (size_t i = 0; i < operands.size(); ++i)
            buf_.push_back(encodeOperand(operands[i], i));
    }

    void op(Op o) { emit(o); }
    void op8(Op o, uint8_t a) { emit(o, {a}); }
    void op88(Op o, uint8_t a, uint8_t b) { emit(o, {a, b}); }
    void enter(uint8_t args, uint8_t locals) { op8(OpEnter, uint8_t((args << 4) | (locals & 0x0Fu))); }
    void pushI32(uint32_t v) { emit(OpPushI32, {u8(v, 0), u8(v, 8), u8(v, 16), u8(v, 24)}); }
    void call(uint8_t importIdx, uint32_t targetPc) {
        emit(OpCall, {importIdx, u8(targetPc, 0), u8(targetPc, 8), u8(targetPc, 16), u8(targetPc, 24)});
    }
    void callNative(uint32_t handlerRva, uint8_t argc, uint8_t retc) {
        emit(OpCallNative, {u8(handlerRva, 0), u8(handlerRva, 8), u8(handlerRva, 16), u8(handlerRva, 24), argc, retc});
    }
    void callMethod(uint8_t argc, uint16_t iface, uint8_t slot) {
        emit(OpCallMethod, {argc, u8(iface, 0), u8(iface, 8), slot});
    }
    void newObj(uint32_t typeId, uint8_t k) {
        emit(OpNew, {u8(typeId, 0), u8(typeId, 8), u8(typeId, 16), u8(typeId, 24), k});
    }
    void makeDelegate(uint32_t targetPc, uint8_t importIdx) {
        emit(OpMakeDelegate, {0, u8(targetPc, 0), u8(targetPc, 8), u8(targetPc, 16), importIdx});
    }

    size_t jmp() { return addJump(OpJmp, 1); }
    size_t jz() { return addJump(OpJz, 1); }
    size_t jnz() { return addJump(OpJnz, 1); }
    size_t jzI64() { return addJump(OpJzI64, 4); }
    size_t jneI32() { return addJump(OpJneI32, 4); }

    void resolve(size_t id) {
        if (id >= jumps_.size()) {
            ok_ = false;
            return;
        }
        const auto &j = jumps_[id];
        const int64_t rel = int64_t(buf_.size()) - int64_t(j.operandPos);
        if ((j.width == 1 && (rel < -128 || rel > 127)) || rel < INT32_MIN || rel > INT32_MAX) {
            ok_ = false;
            return;
        }
        const uint32_t u = uint32_t(int32_t(rel));
        for (size_t i = 0; i < j.width; ++i)
            buf_[j.operandPos + i] = encodeOperand(uint8_t(u >> (8u * i)), i);
    }

  private:
    static uint8_t u8(uint32_t v, unsigned shift) { return uint8_t((v >> shift) & 0xFFu); }
    struct Jump {
        size_t operandPos;
        size_t width;
    };
    size_t addJump(Op o, size_t width) {
        emitVec(o, std::vector<uint8_t>(width, 0));
        jumps_.push_back(Jump{buf_.size() - width, width});
        return jumps_.size() - 1;
    }

    uint32_t origin_ = 0;
    std::vector<uint8_t> buf_;
    std::vector<Jump> jumps_;
    bool ok_ = true;
};

inline std::vector<uint8_t> encodeSingleOp(Op o) {
    Encoder e(0);
    e.op(o);
    return e.bytes();
}

// Script program hashes & bytecode sizes verified for GTA VI build 1794606036.
constexpr uint32_t kMainScriptHash = 0x5B5EEFFEu;
constexpr uint32_t kHubScriptHash = 0x17CA1D94u;    // gamemodes
constexpr uint32_t kSharedScriptHash = 0x08D17348u; // shared

constexpr uint32_t kMainCodeSize = 0x0005B326u;
constexpr uint32_t kHubCodeSize = 0x002EDE2Du;
constexpr uint32_t kSharedCodeSize = 0x009D2547u;

// Verified patch offsets inside 17CA1D94 (gamemodes) and 5B5EEFFE (main).
constexpr uint32_t kHubBlobOff = 0x049C6Au;
constexpr uint32_t kHubBlobEnd = 0x049DE8u;
constexpr uint32_t kHubDelegateOff = 0x1D7991u;
constexpr uint32_t kMainInitCallOff = 0x051530u;
constexpr uint32_t kActivityRegOff = 0x2DD995u;
constexpr uint32_t kPreflightOff = 0x231C3Au;
constexpr uint32_t kAdoptOff = 0x1D4171u;
constexpr uint32_t kActivityFlagsNativeRva = 0x04A91170u;

enum BridgeTag : uint32_t {
    TagRequestSeen = 1,
    TagLookup = 2,
    TagClassCreated = 3,
    TagConfirm = 4,
    TagRunner = 5,
    TagActivity = 6,
    TagReady = 7,
    TagMissionIntro = 8,
    TagPreflight = 9,
    TagAdopt = 10,
};

struct BytePatchSite {
    uint32_t offset = 0;
    std::vector<uint8_t> original;
    std::vector<uint8_t> replacement;
};

struct ReplayPatchBundle {
    std::vector<BytePatchSite> hubSites;
    std::vector<uint8_t> hubBlob;
    std::vector<uint8_t> mainCall;
    std::vector<uint8_t> hubDelegate;
    uint32_t pcConfirm = 0, pcReceiver = 0, pcFactory = 0, pcActivityReg = 0;
    bool ok = false;
};

inline ReplayPatchBundle buildReplayRevivalPatch(uint32_t bridgeNativeRva) {
    ReplayPatchBundle b;
    Encoder a(kHubBlobOff);

    // 1. Confirm thunk (replaces confirmation dialog: invokes 08D17348 replay runner directly).
    b.pcConfirm = a.pc();
    a.enter(1, 0);
    a.op(OpArgGet0);
    a.pushI32(TagConfirm);
    a.callNative(bridgeNativeRva, 2, 0);
    a.op8(OpThisGetI64, 8);
    a.op(OpArgGet0);
    a.makeDelegate(0x049E46u, 0);
    a.op88(OpOp367, 0, 2);
    a.call(4, 0x0DFF76u); // E435BF6C::func_0dff76
    a.pushI32(TagRunner);
    a.callNative(bridgeNativeRva, 2, 0);
    a.op(OpRet);

    // 2. progress_menu (0x14B6FFAA) receiver thunk: resolves content DB record and starts Confirm thunk.
    b.pcReceiver = a.pc();
    a.enter(2, 0);
    a.op(OpArgGet1);
    a.op8(OpPtrGetI32, 0);
    a.pushI32(0xB841988Cu); // item_selected
    const size_t skipNotAccept = a.jneI32();
    a.op(OpArgGet1);
    a.op8(OpPtrGetI32, 8);
    a.pushI32(TagRequestSeen);
    a.callNative(bridgeNativeRva, 2, 0);
    a.op88(OpArgGetWide, 0, 2);
    a.op8(OpPtrGetI32, 8);
    a.op88(OpOp368, 1, 2);
    a.op8(OpPtrSetI32, 0);
    a.op8(OpLocalAddr, 0);
    a.call(0, 0x049A45u); // content DB lookup
    a.op(OpDup);
    a.pushI32(TagLookup);
    a.callNative(bridgeNativeRva, 2, 0);
    const size_t skipNotFound = a.jz();
    a.op(OpArgGet0);
    a.op88(OpLocalGetWide, 0, 2);
    a.op88(OpObjSetN, 0x18, 0x10);
    a.op(OpArgGet0);
    a.call(0, b.pcConfirm);
    a.resolve(skipNotAccept);
    a.resolve(skipNotFound);
    a.op(OpPush0);
    a.op(OpRetValue);

    // 3. Factory thunk invoked right after 5B5EEFFE registers replay service 08D17348::4861.
    b.pcFactory = a.pc();
    a.enter(3, 0);
    a.op(OpArgGet0);
    a.op(OpArgGet1);
    a.op(OpArgGet2);
    a.call(1, 0x5707A6u); // 08D17348::func_5707a6
    a.newObj(0x049Eu, 1); // 17CA1D94 class 1182
    a.op(OpLocalSet0);
    a.op(OpArgGet2);
    a.op8(OpObjSetRef, 0x00);
    a.op(OpLocalGet0);
    a.newObj(0xC63Fu, 1);
    a.newObj(0xCA5Bu, 1);
    a.op(OpPush0);
    a.op8(OpOp147, 0x2E);
    a.op8(OpObjSetRef, 0x00);
    a.op8(OpObjSetRef, 0x10);
    a.op8(OpObjSetRef, 0x08);
    a.op8(OpThisGetI64, 0);
    a.op8(OpObjGetI64, 0);
    a.op(OpLocalGet0);
    a.callMethod(2, 0xC726u, 0x0Du);
    a.op(OpLocalGet0);
    a.pushI32(TagClassCreated);
    a.callNative(bridgeNativeRva, 2, 0);
    a.op(OpRet);

    // 4. Activity registration observer (common to both Standalone Replay & Continue Story).
    b.pcActivityReg = a.pc();
    a.enter(2, 0);
    a.op(OpArgGet0);
    a.op(OpPush0);
    a.callNative(kActivityFlagsNativeRva, 2, 0);
    a.op(OpArgGet1);
    a.op8(OpObjGetI32, 16);
    a.op8(OpPushU8, uint8_t(TagActivity));
    a.callNative(bridgeNativeRva, 2, 0);
    a.op(OpRet);

    // 5. Readiness predicate override strictly for pending Standalone Replay activity.
    const uint32_t pcReady = a.pc();
    a.enter(1, 0);
    a.op(OpArgGet0);
    a.op8(OpObjGetI32, 72);
    a.callNative(0x04A83660u, 1, 1);
    const size_t notReady = a.jz();
    a.op(OpPush1);
    a.op(OpRetValue);
    a.resolve(notReady);
    a.op(OpArgGet0);
    a.op8(OpObjGetI32, 72);
    a.op8(OpPushU8, uint8_t(TagReady));
    a.callNative(bridgeNativeRva, 2, 1);
    a.op(OpRetValue);

    // 6. Suspend veto strictly for pending Standalone Replay activity in state 6.
    const uint32_t pcSuspend = a.pc();
    a.enter(3, 0);
    a.op(OpArgGet1);
    a.op8(OpObjGetI32, 72);
    a.op8(OpPushU8, uint8_t(TagReady));
    a.callNative(bridgeNativeRva, 2, 1);
    const size_t passThrough = a.jz();
    a.op(OpPush0);
    a.op(OpRetValue);
    a.resolve(passThrough);
    a.op88(OpArgGetWide, 0, 3);
    a.call(0, 0x2E73E7u);
    a.op(OpRetValue);

    // Site A: 17CA1D94::func_2dce66 @ 0x2DD995 (13 bytes)
    {
        const std::vector<uint8_t> orig = {0x27, 0x58, 0x11, 0xDD, 0x0B, 0x1F, 0xCD,
                                           0xB5, 0x21, 0x0A, 0x22, 0x0B, 0xD0};
        Encoder chk(kActivityRegOff + 3), repl(kActivityRegOff + 3);
        chk.op(OpPush0);
        chk.callNative(kActivityFlagsNativeRva, 2, 0);
        repl.op8(OpThisRawGetI64, 0x40);
        repl.call(0, b.pcActivityReg);
        if (chk.bytes() != std::vector<uint8_t>(orig.begin() + 3, orig.end()) || repl.bytes().size() != 10)
            return b;
        std::vector<uint8_t> patched(orig.begin(), orig.begin() + 3);
        patched.insert(patched.end(), repl.bytes().begin(), repl.bytes().end());
        b.hubSites.push_back({kActivityRegOff, orig, std::move(patched)});
    }

    // Site B: Readiness predicate call sites @ 0x2341AB and 0x23421A
    for (uint32_t site : {0x2341ABu, 0x23421Au}) {
        Encoder old(site), nw(site);
        old.op(OpArgGet1);
        old.op8(OpObjGetI32, 72);
        old.callNative(0x04A83660u, 1, 1);
        nw.op(OpArgGet1);
        nw.call(0, pcReady);
        nw.op(OpNop);
        nw.op(OpNop);
        if (old.bytes().size() != nw.bytes().size())
            return b;
        b.hubSites.push_back({site, old.bytes(), nw.bytes()});
    }

    // Site C: State-6 event-6 suspend call @ 0x2E6FFA
    {
        Encoder old(0x2E6FFAu), nw(0x2E6FFAu);
        old.call(0, 0x2E73E7u);
        nw.call(0, pcSuspend);
        b.hubSites.push_back({0x2E6FFAu, old.bytes(), nw.bytes()});
    }

    // Site D: Optional lead-in intro skip for armed checkpoint target @ 0x2414CD
    {
        const std::vector<uint8_t> orig = {
            0xBB, 0xF0, 0xFD, 0xFB, 0xFF, 0xE7, 0xC2, 0xA7, 0xB6, 0xA4, 0x80, 0x1E, 0x7B, 0xE1, 0x4A,
            0x7B, 0xE1, 0xEF, 0x01, 0xD9, 0xEF, 0x5E, 0x68, 0x40, 0x4F, 0xC2, 0x48, 0x22, 0xA0, 0x87,
            0xB1, 0x14, 0xB7, 0x30, 0x94, 0xA7, 0xB6, 0x3E, 0x5D, 0x1C, 0xDD, 0x0B, 0x18, 0x1B, 0xDC,
            0x32, 0x1C, 0x69, 0x19, 0xD2, 0xDC, 0x32, 0xB1, 0x99, 0xD5, 0x98, 0x7B, 0xA7, 0xB6, 0xC1};
        Encoder nw(0x2414CDu);
        nw.op8(OpThisRawGetI64, 72);
        nw.op8(OpObjGetI32, 0);
        nw.op8(OpPushU8, uint8_t(TagMissionIntro));
        nw.callNative(bridgeNativeRva, 2, 1);
        const size_t normal = nw.jz();
        nw.op(OpPush0);
        const size_t skip = nw.jmp();
        nw.resolve(normal);
        nw.op8(OpThisRawGetI64, 24);
        nw.newObj(0x9EBAu, 1);
        nw.op(OpDrop);
        nw.callMethod(2, 0xC39Eu, 4);
        nw.op(OpDup);
        const size_t absent = nw.jzI64();
        nw.emit(OpCast, {0x59, 0xC3, 0, 0, 0});
        nw.op(OpNop);
        nw.resolve(absent);
        nw.resolve(skip);
        if (!nw.ok() || nw.bytes().size() != orig.size())
            return b;
        b.hubSites.push_back({0x2414CDu, orig, nw.bytes()});
    }

    // Site E: Preflight observer @ 0x231C3A (passes result unchanged through bridge)
    {
        const std::vector<uint8_t> orig = {
            0x56, 0x3B, 0x7D, 0x93, 0x9D, 0xE2, 0x48, 0x85, 0xD3, 0x20, 0xA6, 0x30, 0x56, 0x3B, 0xB1, 0xB3, 0x85, 0xEC,
            0x2F, 0xAC, 0xC1, 0xDD, 0x0B, 0x32, 0x6E, 0x69, 0x19, 0xC7, 0xD0, 0x43, 0xD7, 0x32, 0x30, 0x56, 0x3B, 0xB1,
            0xB3, 0x85, 0xEC, 0x2F, 0xAC, 0xC1, 0xDD, 0x0B, 0x32, 0x6E, 0x69, 0x19, 0x7C, 0x1A, 0x90, 0x32, 0x6E};
        Encoder nw(kPreflightOff);
        nw.op(OpLocalGet1);
        nw.op8(OpObjAddr, 0x38);
        nw.op88(OpOp138, 0x00, 0x3B);
        const size_t cancelled = nw.jnz();
        nw.op(OpLocalGet3);
        nw.op8(OpPushU8, uint8_t(TagPreflight));
        nw.callNative(bridgeNativeRva, 2, 1);
        const size_t passed = nw.jnz();
        nw.resolve(cancelled);
        nw.op(OpLocalGet1);
        nw.call(0, 0x12E818u);
        nw.op(OpPush0);
        nw.op(OpLocalSet2);
        const size_t done = nw.jmp();
        nw.resolve(passed);
        nw.op(OpPush1);
        nw.op(OpLocalSet2);
        nw.op(OpNop);
        const size_t pad = nw.jmp();
        nw.resolve(pad);
        nw.resolve(done);
        if (!nw.ok() || nw.bytes().size() != orig.size())
            return b;
        b.hubSites.push_back({kPreflightOff, orig, nw.bytes()});
    }

    // Site F: Existing story activity adoption for Continue Story @ 0x1D4171
    {
        const std::vector<uint8_t> orig = {
            0x03, 0x8B, 0xED, 0x7B, 0xE1, 0x08, 0xE8, 0x21, 0x4F, 0x5E, 0x3E, 0x5D, 0x77, 0x1F, 0xCD, 0xC5, 0x9C, 0x0A,
            0x22, 0xEE, 0xB5, 0x20, 0xA6, 0x39, 0x3E, 0x5D, 0x4F, 0xD5, 0xBD, 0x11, 0x94, 0x93, 0xBF, 0x8D, 0xE6};
        Encoder nw(kAdoptOff);
        nw.op88(OpArgGetWide, 2, 2);
        nw.op8(OpLocalAddr, 10);
        nw.callNative(0x04A96840u, 3, 1);
        const size_t createNew = nw.jz();
        nw.op88(OpLocalGetWide, 10, 1);
        nw.op8(OpPushU8, uint8_t(TagAdopt));
        nw.callNative(bridgeNativeRva, 2, 1);
        nw.op(OpRetValue);
        nw.resolve(createNew);
        if (!nw.ok() || nw.bytes().size() != orig.size())
            return b;
        b.hubSites.push_back({kAdoptOff, orig, nw.bytes()});
    }

    b.hubBlob = a.bytes();
    Encoder m(kMainInitCallOff);
    m.call(3, b.pcFactory); // import 3 of 5B5EEFFE = 17CA1D94
    b.mainCall = m.bytes();

    Encoder d(kHubDelegateOff);
    d.makeDelegate(b.pcReceiver, 0);
    b.hubDelegate = d.bytes();

    b.ok = a.ok() && m.ok() && d.ok() && (kHubBlobOff + b.hubBlob.size() <= kHubBlobEnd);
    return b;
}

// Per-request toggle descriptors (guarded by pre/post byte context; always restored back to vanilla).
struct ToggleSite {
    uint32_t offset;
    std::vector<uint8_t> before;
    std::vector<uint8_t> vanilla;
    std::vector<uint8_t> after;
};

// 08D17348::func_68153e: replay request dictionary flags (push_1 -> push_0 for Continue Story live session).
inline const ToggleSite kSiteReplayFlag{0x68198Au, {0x67, 0x67, 0x85}, {0x1A, 0x90}, {0x81, 0xF7, 0x30}};  // 0xECF98670
inline const ToggleSite kSiteSandboxFlag{0x681920u, {0x67, 0x67, 0x85}, {0x1A, 0x90}, {0x81, 0xF7, 0x30}}; // 0x248B4050
// 08D17348::func_703f7d: existing goal-context returns success (push_1 -> push_0) during Continue Story.
inline const ToggleSite kSiteGoalCtx{0x703FB6u, {0x20, 0xA6, 0xD2}, {0x1A, 0x90}, {0x32, 0x6E, 0x2C, 0x95, 0xC2}};
// 17CA1D94::func_2c9944: re-resolve state-6 activity with event 6 (push_1 -> push_6) during Continue Story.
inline const ToggleSite kSiteActivityStart{0x2C99FFu, {0x01, 0xD9, 0x77, 0x5E}, {0x1A, 0x90},
                                           {0xB1, 0xB3, 0x85, 0xB7, 0xF8, 0x90, 0xC1}};

} // namespace ss::vmpatch
