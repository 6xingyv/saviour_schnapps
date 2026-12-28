#pragma once

// Live DX12 backbuffer screenshot capture + WIC JPEG persistence + native RAGE TxdStore/UIImage rendering.
// Supports both regular 83-slot thumbnails (slot 0..82) and mid-mission checkpoint thumbnails (slot 128..191).
// Included inside namespace ss from plugin.cpp (after global <d3d12.h>, <dxgi1_6.h>, <wincodec.h>, <wrl/client.h>).
namespace thumbs {

constexpr uint32_t kThumbW = 512;
constexpr uint32_t kThumbH = 288;
constexpr size_t kThumbBytes = size_t(kThumbW) * kThumbH * 4;
// Synthetic 64-bit TiledTextureId namespace ("SSTH" in high 32 bits) -- disjoint from all native hashes.
constexpr U kThumbKeyMagic = 0x5353544800000000ULL;
constexpr unsigned kThumbTexHash = 0x53535448u;
constexpr int kCpThumbSlotBase = 128; // 128..191 map to CheckpointSave[0..63]
constexpr int kMaxThumbSlotId = kCpThumbSlotBase + kMaxCheckpoints;
constexpr size_t kMaxGpuThumbs = 48;

inline U makeKey(int slotId, U seq) {
    return kThumbKeyMagic | (U(unsigned(slotId) & 0xFFu) << 24) | (seq & 0xFFFFFFULL);
}

inline bool isThumbKey(U key) { return (key & 0xFFFFFFFF00000000ULL) == kThumbKeyMagic; }

struct RgbaFrame {
    uint32_t w = 0, h = 0;
    vector<uint8_t> rgba;
    U capturedAt = 0;
    U token = 0;
    bool valid() const { return w == kThumbW && h == kThumbH && rgba.size() == kThumbBytes; }
};

struct UploadJob {
    int slotId = -1;
    U seq = 0;
    U key = 0;
    uint32_t w = 0, h = 0;
    vector<uint8_t> rgba;
};

struct LiveThumb {
    U key = 0;
    unsigned txdSlot = 0x3fffffu;
    uint32_t w = kThumbW, h = kThumbH;
    U lastUsed = 0;
};

inline fs::path thumbDir;
inline fs::path legacyThumbDir;
inline mutex stateLock;
inline atomic<bool> initialized{false};
inline atomic<bool> dx12Hooked{false};
inline atomic<bool> uploadDisabled{false};
inline atomic<bool> canCaptureLive{false};

// Capture request flags (read lock-free on DX12 Present fast path).
inline atomic<U> reqWriteToken{0};
inline atomic<U> lastRollingMs{0};
inline atomic<bool> readbackPending{false};

// Latest captured frames.
inline RgbaFrame rollingFrame;
inline RgbaFrame tokenFrame;

// Background JPEG decode queue -> UI thread GPU upload queue -> uploaded TxdStore map.
inline deque<pair<int, U>> decodeQueue;
inline set<U> decodeScheduled;
inline deque<UploadJob> uploadQueue;
inline map<U, LiveThumb> liveMap;
inline map<U, bool> diskCache;

inline fs::path thumbPath(int slotId, U seq) {
    if (slotId >= kCpThumbSlotBase)
        return thumbDir / format(L"cp{:02}_seq{}.jpg", slotId - kCpThumbSlotBase, seq);
    return thumbDir / format(L"s{:02}_seq{}.jpg", slotId, seq);
}

inline fs::path existingThumbPath(int slotId, U seq) {
    error_code ec;
    fs::path p = thumbPath(slotId, seq);
    if (fs::is_regular_file(p, ec))
        return p;
    if (slotId < kCpThumbSlotBase && !legacyThumbDir.empty()) {
        fs::path lp = legacyThumbDir / format(L"s{:02}_seq{}.jpg", slotId, seq);
        if (fs::is_regular_file(lp, ec))
            return lp;
    }
    return {};
}

inline void init(const fs::path &saveRoot) {
    lock_guard l(stateLock);
    thumbDir = saveRoot.parent_path() / (saveRoot.filename().wstring() + L".SaviourSchnapps.thumbs");
    legacyThumbDir = saveRoot.parent_path() / (saveRoot.filename().wstring() + L".Save83.thumbs");
    error_code ec;
    fs::create_directories(thumbDir, ec);
    diskCache.clear();
    initialized.store(true, memory_order_release);
}

inline void setLiveCaptureAllowed(bool allowed) { canCaptureLive.store(allowed, memory_order_release); }

inline void requestCaptureForWrite(U token, bool liveOnly) {
    if (!initialized.load(memory_order_acquire) || !dx12Hooked.load(memory_order_acquire) || !token)
        return;
    if (liveOnly && !canCaptureLive.load(memory_order_acquire))
        return;
    reqWriteToken.store(token, memory_order_release);
}

// ---- WIC JPEG encode / decode (built-in Windows windowscodecs.dll, zero third-party deps) ----
inline bool saveJpegWic(const fs::path &dest, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!rgba || !w || !h)
        return false;
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return false;

    fs::path tmp = dest;
    tmp += format(L".{}.tmp", GetCurrentProcessId());
    {
        ComPtr<IWICStream> stream;
        if (FAILED(factory->CreateStream(&stream)))
            return false;
        if (FAILED(stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE)))
            return false;

        ComPtr<IWICBitmapEncoder> encoder;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)))
            return false;
        if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
            return false;

        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> props;
        if (FAILED(encoder->CreateNewFrame(&frame, &props)))
            return false;
        if (props) {
            PROPBAG2 opt{};
            opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT var{};
            var.vt = VT_R4;
            var.fltVal = 0.88f;
            props->Write(1, &opt, &var);
        }
        if (FAILED(frame->Initialize(props.Get())))
            return false;
        if (FAILED(frame->SetSize(w, h)))
            return false;
        WICPixelFormatGUID dstFmt = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&dstFmt)))
            return false;

        ComPtr<IWICBitmap> srcBmp;
        const UINT stride = w * 4;
        if (FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppRGBA, stride, stride * h,
                                                   const_cast<BYTE *>(rgba), &srcBmp)))
            return false;

        ComPtr<IWICFormatConverter> conv;
        if (FAILED(factory->CreateFormatConverter(&conv)))
            return false;
        if (FAILED(conv->Initialize(srcBmp.Get(), dstFmt, WICBitmapDitherTypeNone, nullptr, 0.0,
                                    WICBitmapPaletteTypeCustom)))
            return false;
        if (FAILED(frame->WriteSource(conv.Get(), nullptr)))
            return false;
        if (FAILED(frame->Commit()) || FAILED(encoder->Commit()))
            return false;
    }
    if (!MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

inline bool loadJpegWic(const fs::path &src, vector<uint8_t> &outRgba, uint32_t &outW, uint32_t &outH) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(src.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                  &decoder)))
        return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)))
        return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w != kThumbW || h != kThumbH)
        return false;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)))
        return false;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    outRgba.resize(size_t(w) * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(outRgba.size()), outRgba.data())))
        return false;
    // Guarantee opaque alpha so native UI compositing never treats captured pixels as transparent.
    for (size_t i = 3; i < outRgba.size(); i += 4)
        outRgba[i] = 255;
    outW = w;
    outH = h;
    return true;
}

inline void removeOldFilesForSlot(int slotId, U keepSeq) {
    if (thumbDir.empty() || slotId < 0 || slotId >= kMaxThumbSlotId)
        return;
    const wstring prefix = (slotId >= kCpThumbSlotBase)
                               ? format(L"cp{:02}_seq", slotId - kCpThumbSlotBase)
                               : format(L"s{:02}_seq", slotId);
    const wstring keepName = keepSeq ? thumbPath(slotId, keepSeq).filename().wstring() : wstring{};
    error_code ec;
    for (auto &ent : fs::directory_iterator(thumbDir, ec)) {
        if (!ent.is_regular_file(ec))
            continue;
        auto name = ent.path().filename().wstring();
        if (name.starts_with(prefix) && name != keepName)
            fs::remove(ent.path(), ec);
    }
}

inline void onSlotCommitted(int slotId, U seq, U writeToken) {
    if (!initialized.load(memory_order_acquire) || slotId < 0 || slotId >= kMaxThumbSlotId || !seq)
        return;
    RgbaFrame picked;
    {
        lock_guard l(stateLock);
        if (writeToken && tokenFrame.valid() && tokenFrame.token == writeToken)
            picked = tokenFrame;
        else if (rollingFrame.valid() && now() - rollingFrame.capturedAt < 180000)
            picked = rollingFrame;
    }
    if (!picked.valid())
        return;
    const fs::path dest = thumbPath(slotId, seq);
    if (!saveJpegWic(dest, picked.rgba.data(), picked.w, picked.h)) {
        log(format("thumb save failed id={} seq={}", slotId, seq));
        return;
    }
    removeOldFilesForSlot(slotId, seq);
    const U key = makeKey(slotId, seq);
    {
        lock_guard l(stateLock);
        diskCache[key] = true;
        if (liveMap.find(key) == liveMap.end() && uploadQueue.size() < 24)
            uploadQueue.push_back(UploadJob{slotId, seq, key, picked.w, picked.h, std::move(picked.rgba)});
    }
    log(format("thumb saved id={} seq={} token={} fresh={}", slotId, seq, writeToken,
               picked.token == writeToken && writeToken != 0));
}

inline void onCheckpointSaved(int cpIdx, U seq) {
    if (cpIdx < 0 || cpIdx >= kMaxCheckpoints || !seq)
        return;
    onSlotCommitted(kCpThumbSlotBase + cpIdx, seq, 0);
}

inline void onSlotDeleted(int slotId) {
    if (!initialized.load(memory_order_acquire) || slotId < 0 || slotId >= kMaxThumbSlotId)
        return;
    removeOldFilesForSlot(slotId, 0);
    lock_guard l(stateLock);
    for (auto it = diskCache.begin(); it != diskCache.end();) {
        if (int((it->first >> 24) & 0xFFu) == slotId)
            it = diskCache.erase(it);
        else
            ++it;
    }
}

inline void onCheckpointDeleted(int cpIdx) {
    if (cpIdx >= 0 && cpIdx < kMaxCheckpoints)
        onSlotDeleted(kCpThumbSlotBase + cpIdx);
}

inline U requestSlotThumb(int slotId, U seq) {
    if (!initialized.load(memory_order_acquire) || uploadDisabled.load(memory_order_acquire) || slotId < 0 ||
        slotId >= kMaxThumbSlotId || !seq)
        return 0;
    const U key = makeKey(slotId, seq);
    lock_guard l(stateLock);
    auto liveIt = liveMap.find(key);
    if (liveIt != liveMap.end()) {
        liveIt->second.lastUsed = now();
        return key;
    }
    bool existsOnDisk = false;
    auto cacheIt = diskCache.find(key);
    if (cacheIt != diskCache.end()) {
        existsOnDisk = cacheIt->second;
    } else {
        existsOnDisk = !existingThumbPath(slotId, seq).empty();
        diskCache[key] = existsOnDisk;
    }
    if (!existsOnDisk)
        return 0;
    if (decodeScheduled.insert(key).second && decodeQueue.size() < 64)
        decodeQueue.emplace_back(slotId, seq);
    return key;
}

inline U requestCheckpointThumb(int cpIdx, U seq) {
    if (cpIdx < 0 || cpIdx >= kMaxCheckpoints || !seq)
        return 0;
    return requestSlotThumb(kCpThumbSlotBase + cpIdx, seq);
}

inline void pollBackground() {
    if (!initialized.load(memory_order_acquire) || uploadDisabled.load(memory_order_acquire))
        return;
    for (int iter = 0; iter < 2; ++iter) {
        pair<int, U> req{-1, 0};
        {
            lock_guard l(stateLock);
            if (decodeQueue.empty() || uploadQueue.size() >= 16)
                return;
            req = decodeQueue.front();
            decodeQueue.pop_front();
        }
        const U key = makeKey(req.first, req.second);
        vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        fs::path p = existingThumbPath(req.first, req.second);
        bool ok = !p.empty() && loadJpegWic(p, rgba, w, h);
        lock_guard l(stateLock);
        if (ok) {
            if (liveMap.find(key) == liveMap.end())
                uploadQueue.push_back(UploadJob{req.first, req.second, key, w, h, std::move(rgba)});
        } else {
            diskCache[key] = false;
            decodeScheduled.erase(key);
        }
    }
}

// ---- Native RAGE grcTexture + TxdStore upload & UIImage hooks ----
struct TexDesc {
    uint16_t width;   // +0x00
    uint16_t height;  // +0x02
    uint16_t depth;   // +0x04
    uint8_t dim;      // +0x06 (1 = 2D)
    uint8_t format;   // +0x07 (28 = DXGI_FORMAT_R8G8B8A8_UNORM)
    uint8_t unk8;     // +0x08 (0)
    uint8_t samples;  // +0x09 (0 -> non-MSAA SampleCount=1)
    uint8_t mips;     // +0x0a (1)
    uint8_t pad[5];   // +0x0b..0x0f (0)
};
static_assert(sizeof(TexDesc) == 16);

struct TexData {
    const void *srcCpuPixels; // +0x00: linear RGBA8 swizzled via 0x16f70f0
    U unk08;                  // +0x08: 0
    void *preallocGpu;        // +0x10: nullptr -> engine allocates GPU memory via 0x2474690
    U preallocSize;           // +0x18: 0
    uint32_t unk20;           // +0x20: 0
    uint32_t pad24;           // +0x24: 0
};
static_assert(sizeof(TexData) == 40);

inline bool uploadToTxdStoreRaw(U key, const char *name, const uint8_t *rgba, uint32_t w, uint32_t h,
                                unsigned *outSlotIdx) {
    if (!base || !rgba || !outSlotIdx)
        return false;
    *outSlotIdx = 0x3fffffu;
    __try {
        void *store = base + 0xAB42E88;
        if (*reinterpret_cast<void **>(store) != (base + 0x61CF7C0))
            return false;
        // Already present in TxdStore?
        if (entry<unsigned char (*)(void *, U)>(0x1d5a310)(store, key) != 0)
            return true;

        TexDesc desc{};
        desc.width = uint16_t(w);
        desc.height = uint16_t(h);
        desc.depth = 1;
        desc.dim = 1;
        desc.format = 28; // DXGI_FORMAT_R8G8B8A8_UNORM
        desc.unk8 = 0;
        desc.samples = 0;
        desc.mips = 1;

        TexData tdata{};
        tdata.srcCpuPixels = rgba;

        alignas(16) uint8_t zero16[16]{};
        using CreateTexFn = void *(*)(const char *, const TexDesc *, uint8_t, uint32_t, const TexData *, uint32_t,
                                      uint8_t, const void *, const void *, void *);
        void *tex = entry<CreateTexFn>(0x34beb0)(name, &desc, 1u, 2u, &tdata, 8u, 0u, zero16, nullptr, nullptr);
        if (!tex)
            return false;

        void *txdMem = entry<void *(*)(U)>(0x4f97130)(0x40);
        if (!txdMem)
            return false;
        void *txd = entry<void *(*)(void *)>(0x1d5a370)(txdMem);
        if (!txd)
            return false;
        if (!entry<unsigned char (*)(void *, unsigned, void *)>(0x5c061f0)(txd, kThumbTexHash, tex))
            return false;

        void *storePtr = store;
        unsigned slotIdx = 0x3fffffu;
        entry<void (*)(void **, unsigned *, U, void *)>(0x1d5a3e0)(&storePtr, &slotIdx, key, txd);
        if ((slotIdx & 0x3fffffu) == 0x3fffffu)
            return false;
        *outSlotIdx = slotIdx;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        uploadDisabled.store(true, memory_order_release);
        return false;
    }
}

inline bool removeTxdSlotRaw(unsigned victimSlot) {
    if (!base || victimSlot == 0x3fffffu)
        return false;
    __try {
        void *store = base + 0xAB42E88;
        if (*reinterpret_cast<void **>(store) != (base + 0x61CF7C0))
            return false;
        unsigned modId = *reinterpret_cast<unsigned *>(static_cast<char *>(store) + 8);
        int refs = entry<int (*)(unsigned, unsigned)>(0x503f4f0)(modId, victimSlot);
        if (refs > 0)
            return false;
        void *storePtr = store;
        entry<void (*)(void **, unsigned)>(0x25efaf0)(&storePtr, victimSlot);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void tryEvictOldestRaw() {
    if (!base)
        return;
    U victimKey = 0;
    unsigned victimSlot = 0x3fffffu;
    {
        lock_guard l(stateLock);
        if (liveMap.size() < kMaxGpuThumbs)
            return;
        U oldest = U(-1LL);
        for (const auto &[k, v] : liveMap) {
            if (v.txdSlot != 0x3fffffu && v.lastUsed < oldest) {
                oldest = v.lastUsed;
                victimKey = k;
                victimSlot = v.txdSlot;
            }
        }
        if (!victimKey)
            return;
    }
    if (removeTxdSlotRaw(victimSlot)) {
        lock_guard l(stateLock);
        liveMap.erase(victimKey);
        decodeScheduled.erase(victimKey);
    }
}

// Called strictly from the main UI thread (onFrame). Uploads at most 1 thumbnail per frame.
inline void pumpUiUpload() {
    if (!initialized.load(memory_order_acquire) || uploadDisabled.load(memory_order_acquire))
        return;
    UploadJob job;
    {
        lock_guard l(stateLock);
        if (uploadQueue.empty())
            return;
        job = std::move(uploadQueue.front());
        uploadQueue.pop_front();
        if (liveMap.find(job.key) != liveMap.end())
            return;
    }
    tryEvictOldestRaw();
    char name[48]{};
    snprintf(name, sizeof name, "ss_s%03d_%llu", job.slotId, static_cast<unsigned long long>(job.seq));
    unsigned slotIdx = 0x3fffffu;
    if (uploadToTxdStoreRaw(job.key, name, job.rgba.data(), job.w, job.h, &slotIdx)) {
        lock_guard l(stateLock);
        liveMap[job.key] = LiveThumb{job.key, slotIdx, job.w, job.h, now()};
        log(format("thumb uploaded id={} seq={} key={:016x} txdSlot={}", job.slotId, job.seq, job.key, slotIdx));
    } else {
        lock_guard l(stateLock);
        decodeScheduled.erase(job.key);
        log(format("thumb upload failed id={} seq={} disabled={}", job.slotId, job.seq,
                   uploadDisabled.load(memory_order_relaxed)));
    }
}

// ---- 5 Native UIImage Hooks ----
inline void *(*assetResolveFn)(void *, void *, U, void *);
inline unsigned char (*texReadyFn)(void *);
inline void (*texSizeFn)(float *, U);
inline void (*texAddRefFn)(U);
inline void (*texReleaseFn)(U);

inline void *resolveStoreRaw(void *renderer, unsigned flags, U key, void *place) {
    __try {
        return entry<void *(*)(void *, unsigned, U, unsigned, void *)>(0x1a2fed0)(renderer, flags ? flags : 1u, key,
                                                                                  kThumbTexHash, place);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

inline void *onAssetResolve(void *self, void *data, U key, void *place) {
    if (ready && isThumbKey(key) && self && place) {
        bool ok = false;
        {
            lock_guard l(stateLock);
            auto it = liveMap.find(key);
            if (it != liveMap.end()) {
                it->second.lastUsed = now();
                ok = true;
            }
        }
        if (ok) {
            void *renderer = get<void *>(self, 0x18);
            unsigned flags = data ? get<unsigned>(data, 0x10) : 1u;
            if (renderer)
                if (void *res = resolveStoreRaw(renderer, flags, key, place))
                    return res;
        }
    }
    return assetResolveFn(self, data, key, place);
}

inline unsigned char onTexReady(void *self) {
    if (ready && self) {
        U key = get<U>(self, 8);
        if (isThumbKey(key)) {
            lock_guard l(stateLock);
            auto it = liveMap.find(key);
            if (it != liveMap.end()) {
                it->second.lastUsed = now();
                return 1u;
            }
            return 0u;
        }
    }
    return texReadyFn(self);
}

inline void onTexSize(float *outSize, U key) {
    if (ready && outSize && isThumbKey(key)) {
        outSize[0] = float(kThumbW);
        outSize[1] = float(kThumbH);
        return;
    }
    texSizeFn(outSize, key);
}

inline void onTexAddRef(U key) {
    if (ready && isThumbKey(key))
        return;
    texAddRefFn(key);
}

inline void onTexRelease(U key) {
    if (ready && isThumbKey(key))
        return;
    texReleaseFn(key);
}

// ---- DX12 Backbuffer Capture Hook (non-blocking 1-frame deferred readback) ----
using PresentFn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
using SetColorSpace1Fn = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *, DXGI_COLOR_SPACE_TYPE);
using ExecCmdListsFn = void(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, UINT, ID3D12CommandList *const *);

inline PresentFn origPresent = nullptr;
inline Present1Fn origPresent1 = nullptr;
inline SetColorSpace1Fn origSetColorSpace1 = nullptr;
inline ExecCmdListsFn origExecCmdLists = nullptr;

inline atomic<int> trackedColorSpace{-1}; // DXGI_COLOR_SPACE_TYPE observed via SetColorSpace1 (-1 = unknown)

inline mutex dxLock;
inline ID3D12CommandQueue *lastDirectQueue = nullptr;
inline ID3D12Device *lastQueueDev = nullptr;

struct CaptureGpu {
    ID3D12Device *dev = nullptr;
    ID3D12CommandAllocator *alloc = nullptr;
    ID3D12GraphicsCommandList *cmd = nullptr;
    ID3D12Fence *fence = nullptr;
    ID3D12Resource *readback = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint32_t srcW = 0, srcH = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    bool isHdr10Pq = false;
    U fenceVal = 0;
    U pendingToken = 0;
    bool pending = false;

    void reset() {
        if (readback) {
            readback->Release();
            readback = nullptr;
        }
        if (fence) {
            fence->Release();
            fence = nullptr;
        }
        if (cmd) {
            cmd->Release();
            cmd = nullptr;
        }
        if (alloc) {
            alloc->Release();
            alloc = nullptr;
        }
        dev = nullptr;
        srcW = srcH = 0;
        fmt = DXGI_FORMAT_UNKNOWN;
        fenceVal = 0;
        pendingToken = 0;
        pending = false;
        readbackPending.store(false, memory_order_release);
    }

    bool ensure(ID3D12Device *d, const D3D12_RESOURCE_DESC &bbDesc) {
        if (dev == d && alloc && cmd && fence && readback && srcW == uint32_t(bbDesc.Width) && srcH == bbDesc.Height &&
            fmt == bbDesc.Format)
            return true;
        reset();
        if (FAILED(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))))
            return false;
        if (FAILED(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cmd)))) {
            reset();
            return false;
        }
        cmd->Close();
        if (FAILED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            reset();
            return false;
        }
        UINT64 totalBytes = 0;
        d->GetCopyableFootprints(&bbDesc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
        if (!totalBytes || totalBytes > 256ULL * 1024 * 1024) {
            reset();
            return false;
        }
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = totalBytes;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&readback)))) {
            reset();
            return false;
        }
        dev = d;
        srcW = uint32_t(bbDesc.Width);
        srcH = bbDesc.Height;
        fmt = bbDesc.Format;
        return true;
    }
};
inline CaptureGpu capGpu;

inline float halfToFloat(uint16_t h) {
    uint32_t sign = (uint32_t(h & 0x8000u)) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0)
            bits = sign;
        else {
            float v = float(mant) * (1.0f / float(1 << 24));
            return (h & 0x8000u) ? -v : v;
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    return bit_cast<float>(bits);
}

// Precomputed 1024-entry SMPTE ST.2084 (PQ) EOTF table normalized to ITU-R BT.2408 203-nit SDR graphics white.
inline const float *pqEotfLut() {
    static float lut[1024]{};
    static once_flag once;
    call_once(once, [] {
        constexpr double m1 = 2610.0 / 16384.0;
        constexpr double m2 = 2523.0 / 32.0;
        constexpr double c1 = 3424.0 / 4096.0;
        constexpr double c2 = 2413.0 / 128.0;
        constexpr double c3 = 2392.0 / 128.0;
        constexpr double paperWhiteNits = 203.0;
        for (int i = 0; i < 1024; ++i) {
            double v = double(i) / 1023.0;
            double p = pow(v, 1.0 / m2);
            double num = max(p - c1, 0.0);
            double den = max(c2 - c3 * p, 1e-12);
            double nits = pow(num / den, 1.0 / m1) * 10000.0;
            lut[i] = float(nits / paperWhiteNits);
        }
    });
    return lut;
}

inline uint8_t linearToSrgbByte(float lin) {
    if (!isfinite(lin) || lin <= 0.0f)
        return 0;
    float c = clamp(lin, 0.0f, 1.0f);
    float s = (c <= 0.0031308f) ? (12.92f * c) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
    return uint8_t(clamp(int(s * 255.0f + 0.5f), 0, 255));
}

// Display-referred HDR -> SDR mapper on BT.2408-normalized linear BT.709 RGB:
// preserves shadows/midtones 1:1 (avoids double-tonemapping an already filmic game backbuffer),
// clips out-of-gamut BT.2020/scRGB channels toward luminance, and smoothly rolls off HDR highlights > 0.75.
inline void toneMapHdrDisplayToSrgb(float r, float g, float b, uint8_t &outR, uint8_t &outG, uint8_t &outB) {
    const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    if (!isfinite(y) || y <= 0.0f) {
        outR = outG = outB = 0;
        return;
    }
    const float minC = min(r, min(g, b));
    if (minC < 0.0f) {
        const float t = y / (y - minC);
        r = y + t * (r - y);
        g = y + t * (g - y);
        b = y + t * (b - y);
    }
    const float m = max(r, max(g, b));
    if (m > 0.75f) {
        constexpr float k = 0.75f;
        const float d = m - k;
        const float mapped = k + (1.0f - k) * (d / (d + (1.0f - k)));
        const float scale = mapped / m;
        r *= scale;
        g *= scale;
        b *= scale;
        if (m > 1.0f) {
            const float desat = clamp((m - 1.0f) / (m + 2.0f), 0.0f, 0.35f);
            r += (mapped - r) * desat;
            g += (mapped - g) * desat;
            b += (mapped - b) * desat;
        }
    }
    outR = linearToSrgbByte(r);
    outG = linearToSrgbByte(g);
    outB = linearToSrgbByte(b);
}

inline void sampleSdrPixelRgb(const uint8_t *row, uint32_t x, DXGI_FORMAT fmt, uint32_t &r, uint32_t &g, uint32_t &b) {
    if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        const uint8_t *p = row + size_t(x) * 4;
        r += p[0];
        g += p[1];
        b += p[2];
    } else if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        const uint8_t *p = row + size_t(x) * 4;
        r += p[2];
        g += p[1];
        b += p[0];
    } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        uint32_t v = 0;
        memcpy(&v, row + size_t(x) * 4, 4);
        r += ((v & 0x3FFu) >> 2);
        g += (((v >> 10) & 0x3FFu) >> 2);
        b += (((v >> 20) & 0x3FFu) >> 2);
    }
}

inline void sampleHdrLinearRgb(const uint8_t *row, uint32_t x, DXGI_FORMAT fmt, const float *pq, float &r, float &g,
                               float &b) {
    if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        uint32_t v = 0;
        memcpy(&v, row + size_t(x) * 4, 4);
        const float r2020 = pq[v & 0x3FFu];
        const float g2020 = pq[(v >> 10) & 0x3FFu];
        const float b2020 = pq[(v >> 20) & 0x3FFu];
        // ITU-R BT.2087 linear BT.2020 -> BT.709 (sRGB) gamut matrix; negative components clipped after 2x2 average.
        r += 1.6604910f * r2020 - 0.5876411f * g2020 - 0.0728499f * b2020;
        g += -0.1245505f * r2020 + 1.1328999f * g2020 - 0.0083494f * b2020;
        b += -0.0181508f * r2020 - 0.1005789f * g2020 + 1.1187297f * b2020;
    } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        // Windows scRGB: 1.0 = 80 nits; normalize to BT.2408 203-nit graphics white.
        constexpr float kScRgbScale = 80.0f / 203.0f;
        uint16_t h4[4]{};
        memcpy(h4, row + size_t(x) * 8, 8);
        r += halfToFloat(h4[0]) * kScRgbScale;
        g += halfToFloat(h4[1]) * kScRgbScale;
        b += halfToFloat(h4[2]) * kScRgbScale;
    }
}

inline bool isSupportedFormat(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_R10G10B10A2_UNORM || fmt == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

inline bool queryOutputHdr10(IDXGIOutput *out) {
    if (!out)
        return false;
    bool hdr = false;
    IDXGIOutput6 *out6 = nullptr;
    if (SUCCEEDED(out->QueryInterface(IID_PPV_ARGS(&out6))) && out6) {
        DXGI_OUTPUT_DESC1 od{};
        if (SUCCEEDED(out6->GetDesc1(&od)) && od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            hdr = true;
        out6->Release();
    }
    return hdr;
}

inline bool detectSwapChainHdr10(IDXGISwapChain *sc, DXGI_FORMAT fmt) {
    if (fmt != DXGI_FORMAT_R10G10B10A2_UNORM)
        return false;
    const int cs = trackedColorSpace.load(memory_order_acquire);
    if (cs == int(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) ||
        cs == int(DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020))
        return true;
    if (cs == int(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) ||
        cs == int(DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709))
        return false;
    // Fallback if SetColorSpace1 ran before our DX12 hook attached: inspect containing monitor HDR state.
    if (!sc)
        return false;
    IDXGIOutput *out = nullptr;
    if (SUCCEEDED(sc->GetContainingOutput(&out)) && out) {
        bool hdr = queryOutputHdr10(out);
        out->Release();
        return hdr;
    }
    // Flip-model borderless windows may reject GetContainingOutput; match HMONITOR across DXGI outputs.
    HWND hwnd = nullptr;
    IDXGISwapChain1 *sc1 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
        sc1->GetHwnd(&hwnd);
        sc1->Release();
    }
    HMONITOR hMon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    IDXGIFactory1 *factory = nullptr;
    if (!hMon || FAILED(sc->GetParent(IID_PPV_ARGS(&factory))) || !factory)
        return false;
    bool outputHdr = false;
    for (UINT ai = 0; !outputHdr; ++ai) {
        IDXGIAdapter1 *ad = nullptr;
        if (factory->EnumAdapters1(ai, &ad) == DXGI_ERROR_NOT_FOUND || !ad)
            break;
        for (UINT oi = 0;; ++oi) {
            IDXGIOutput *o = nullptr;
            if (ad->EnumOutputs(oi, &o) == DXGI_ERROR_NOT_FOUND || !o)
                break;
            DXGI_OUTPUT_DESC desc{};
            bool match = SUCCEEDED(o->GetDesc(&desc)) && desc.Monitor == hMon;
            if (match)
                outputHdr = queryOutputHdr10(o);
            o->Release();
            if (match)
                break;
        }
        ad->Release();
    }
    factory->Release();
    return outputHdr;
}

inline void downsampleToRgba512(const uint8_t *src, uint32_t srcW, uint32_t srcH, uint32_t pitch, DXGI_FORMAT fmt,
                                bool isHdr10Pq, vector<uint8_t> &dst) {
    dst.resize(kThumbBytes);
    const bool useHdrLinear = (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) ||
                              (fmt == DXGI_FORMAT_R10G10B10A2_UNORM && isHdr10Pq);
    const float *pq = useHdrLinear ? pqEotfLut() : nullptr;

    // 2x2 stratified supersampling per output pixel: linear-light averaging + highlight shoulder for HDR, integer for SDR.
    for (uint32_t y = 0; y < kThumbH; ++y) {
        uint32_t y0 = (y * 2 * srcH) / (kThumbH * 2);
        uint32_t y1 = min(srcH - 1, ((y * 2 + 1) * srcH) / (kThumbH * 2));
        const uint8_t *row0 = src + size_t(y0) * pitch;
        const uint8_t *row1 = src + size_t(y1) * pitch;
        uint8_t *outRow = dst.data() + size_t(y) * kThumbW * 4;
        if (useHdrLinear) {
            for (uint32_t x = 0; x < kThumbW; ++x) {
                uint32_t x0 = (x * 2 * srcW) / (kThumbW * 2);
                uint32_t x1 = min(srcW - 1, ((x * 2 + 1) * srcW) / (kThumbW * 2));
                float r = 0.0f, g = 0.0f, b = 0.0f;
                sampleHdrLinearRgb(row0, x0, fmt, pq, r, g, b);
                sampleHdrLinearRgb(row0, x1, fmt, pq, r, g, b);
                sampleHdrLinearRgb(row1, x0, fmt, pq, r, g, b);
                sampleHdrLinearRgb(row1, x1, fmt, pq, r, g, b);
                toneMapHdrDisplayToSrgb(r * 0.25f, g * 0.25f, b * 0.25f, outRow[x * 4 + 0], outRow[x * 4 + 1],
                                        outRow[x * 4 + 2]);
                outRow[x * 4 + 3] = 255;
            }
        } else {
            for (uint32_t x = 0; x < kThumbW; ++x) {
                uint32_t x0 = (x * 2 * srcW) / (kThumbW * 2);
                uint32_t x1 = min(srcW - 1, ((x * 2 + 1) * srcW) / (kThumbW * 2));
                uint32_t r = 0, g = 0, b = 0;
                sampleSdrPixelRgb(row0, x0, fmt, r, g, b);
                sampleSdrPixelRgb(row0, x1, fmt, r, g, b);
                sampleSdrPixelRgb(row1, x0, fmt, r, g, b);
                sampleSdrPixelRgb(row1, x1, fmt, r, g, b);
                outRow[x * 4 + 0] = uint8_t(r >> 2);
                outRow[x * 4 + 1] = uint8_t(g >> 2);
                outRow[x * 4 + 2] = uint8_t(b >> 2);
                outRow[x * 4 + 3] = 255;
            }
        }
    }
}

inline void handlePresentCapture(IDXGISwapChain *sc) {
    if (!initialized.load(memory_order_acquire) || !sc || !origExecCmdLists)
        return;

    const U t = now();
    const bool pendingRb = readbackPending.load(memory_order_acquire);
    const U tokReq = reqWriteToken.load(memory_order_acquire);
    const bool wantRolling =
        canCaptureLive.load(memory_order_acquire) && (t - lastRollingMs.load(memory_order_relaxed) >= 2500);
    if (!pendingRb && !tokReq && !wantRolling)
        return;

    unique_lock l(dxLock, try_to_lock);
    if (!l)
        return;

    // Step 1: Finish any completed 1-frame deferred readback without blocking GPU.
    if (capGpu.pending && capGpu.fence && capGpu.readback) {
        const UINT64 doneVal = capGpu.fence->GetCompletedValue();
        if (doneVal == UINT64_MAX) {
            capGpu.reset();
            return;
        }
        if (doneVal >= capGpu.fenceVal) {
            D3D12_RANGE rdRange{0, size_t(capGpu.footprint.Footprint.RowPitch) * capGpu.srcH};
            void *mapped = nullptr;
            if (SUCCEEDED(capGpu.readback->Map(0, &rdRange, &mapped)) && mapped) {
                RgbaFrame f;
                f.w = kThumbW;
                f.h = kThumbH;
                f.capturedAt = t;
                f.token = capGpu.pendingToken;
                downsampleToRgba512(static_cast<const uint8_t *>(mapped), capGpu.srcW, capGpu.srcH,
                                    capGpu.footprint.Footprint.RowPitch, capGpu.fmt, capGpu.isHdr10Pq, f.rgba);
                D3D12_RANGE emptyWr{0, 0};
                capGpu.readback->Unmap(0, &emptyWr);
                static atomic<int> lastLoggedMode{-1};
                const int csNow = trackedColorSpace.load(memory_order_relaxed);
                const int modeKey = (int(capGpu.fmt) << 8) | ((csNow & 0x3F) << 1) | (capGpu.isHdr10Pq ? 1 : 0);
                if (lastLoggedMode.exchange(modeKey, memory_order_relaxed) != modeKey)
                    log(format("dx12 capture mode {}x{} fmt={} cs={} hdr10={} -> {}x{}", capGpu.srcW, capGpu.srcH,
                               int(capGpu.fmt), csNow, capGpu.isHdr10Pq ? 1 : 0, kThumbW, kThumbH));
                lock_guard sl(stateLock);
                if (f.token)
                    tokenFrame = f;
                if (canCaptureLive.load(memory_order_relaxed))
                    rollingFrame = std::move(f);
            }
            capGpu.pending = false;
            capGpu.pendingToken = 0;
            readbackPending.store(false, memory_order_release);
        }
    }

    if (capGpu.pending)
        return;

    // Step 2: Kick off a new non-blocking GPU backbuffer copy if requested or rolling interval elapsed.
    U useToken = reqWriteToken.exchange(0, memory_order_acq_rel);
    if (!useToken && !wantRolling)
        return;
    if (!useToken)
        lastRollingMs.store(t, memory_order_relaxed);

    IDXGISwapChain3 *sc3 = nullptr;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) || !sc3)
        return;
    ID3D12Device *dev = nullptr;
    ID3D12Resource *bb = nullptr;
    if (SUCCEEDED(sc3->GetDevice(IID_PPV_ARGS(&dev))) && dev && lastDirectQueue && lastQueueDev == dev) {
        const UINT idx = sc3->GetCurrentBackBufferIndex();
        if (SUCCEEDED(sc3->GetBuffer(idx, IID_PPV_ARGS(&bb))) && bb) {
            const D3D12_RESOURCE_DESC desc = bb->GetDesc();
            if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1 &&
                desc.Width >= 160 && desc.Width <= 8192 && desc.Height >= 90 && desc.Height <= 4608 &&
                isSupportedFormat(desc.Format) && capGpu.ensure(dev, desc)) {
                if (SUCCEEDED(capGpu.alloc->Reset()) && SUCCEEDED(capGpu.cmd->Reset(capGpu.alloc, nullptr))) {
                    D3D12_RESOURCE_BARRIER b1{};
                    b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    b1.Transition.pResource = bb;
                    b1.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    b1.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
                    b1.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    capGpu.cmd->ResourceBarrier(1, &b1);

                    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                    dstLoc.pResource = capGpu.readback;
                    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dstLoc.PlacedFootprint = capGpu.footprint;

                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource = bb;
                    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    srcLoc.SubresourceIndex = 0;

                    capGpu.cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

                    D3D12_RESOURCE_BARRIER b2 = b1;
                    b2.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    b2.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
                    capGpu.cmd->ResourceBarrier(1, &b2);

                    if (SUCCEEDED(capGpu.cmd->Close())) {
                        ID3D12CommandList *lists[1]{capGpu.cmd};
                        origExecCmdLists(lastDirectQueue, 1, lists);
                        ++capGpu.fenceVal;
                        if (SUCCEEDED(lastDirectQueue->Signal(capGpu.fence, capGpu.fenceVal))) {
                            capGpu.isHdr10Pq = detectSwapChainHdr10(sc, desc.Format);
                            capGpu.pending = true;
                            capGpu.pendingToken = useToken;
                            readbackPending.store(true, memory_order_release);
                        }
                    }
                }
            }
            bb->Release();
        }
    }
    if (dev)
        dev->Release();
    sc3->Release();
}

inline thread_local bool inPresentHook = false;

inline HRESULT STDMETHODCALLTYPE onPresent(IDXGISwapChain *sc, UINT syncInterval, UINT flags) {
    if (!inPresentHook && !(flags & DXGI_PRESENT_TEST)) {
        inPresentHook = true;
        handlePresentCapture(sc);
        inPresentHook = false;
    }
    return origPresent(sc, syncInterval, flags);
}

inline HRESULT STDMETHODCALLTYPE onPresent1(IDXGISwapChain1 *sc, UINT syncInterval, UINT flags,
                                            const DXGI_PRESENT_PARAMETERS *params) {
    if (!inPresentHook && !(flags & DXGI_PRESENT_TEST)) {
        inPresentHook = true;
        handlePresentCapture(sc);
        inPresentHook = false;
    }
    return origPresent1(sc, syncInterval, flags, params);
}

inline HRESULT STDMETHODCALLTYPE onSetColorSpace1(IDXGISwapChain3 *sc, DXGI_COLOR_SPACE_TYPE cs) {
    HRESULT hr = origSetColorSpace1(sc, cs);
    if (SUCCEEDED(hr)) {
        int prev = trackedColorSpace.exchange(int(cs), memory_order_acq_rel);
        if (prev != int(cs))
            log(format("dx12 swapchain colorSpace={}", int(cs)));
    }
    return hr;
}

inline void STDMETHODCALLTYPE onExecCmdLists(ID3D12CommandQueue *q, UINT num, ID3D12CommandList *const *lists) {
    if (q && num > 0 && q != lastDirectQueue && q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        ID3D12Device *dev = nullptr;
        if (SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
            unique_lock l(dxLock, try_to_lock);
            if (l) {
                lastDirectQueue = q;
                lastQueueDev = dev;
            }
            dev->Release();
        }
    }
    origExecCmdLists(q, num, lists);
}

inline void ensureDx12Hooked() {
    if (dx12Hooked.load(memory_order_acquire))
        return;
    HMODULE hD3d12 = GetModuleHandleW(L"d3d12.dll");
    HMODULE hDxgi = GetModuleHandleW(L"dxgi.dll");
    if (!hD3d12 || !hDxgi)
        return;

    using PfnCreateDev = HRESULT(WINAPI *)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    using PfnCreateFac = HRESULT(WINAPI *)(REFIID, void **);
    auto fnCreateDev = reinterpret_cast<PfnCreateDev>(GetProcAddress(hD3d12, "D3D12CreateDevice"));
    auto fnCreateFac = reinterpret_cast<PfnCreateFac>(GetProcAddress(hDxgi, "CreateDXGIFactory1"));
    if (!fnCreateDev || !fnCreateFac)
        return;

    HWND dummyWnd = CreateWindowExW(0, L"STATIC", L"SSDX", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr, nullptr,
                                    nullptr);
    if (!dummyWnd)
        return;

    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> dummyQueue;
    ComPtr<IDXGISwapChain1> sc1;
    bool ok = false;

    if (SUCCEEDED(fnCreateFac(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(fnCreateDev(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&dummyQueue)))) {
            DXGI_SWAP_CHAIN_DESC1 sd{};
            sd.Width = 16;
            sd.Height = 16;
            sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            if (SUCCEEDED(factory->CreateSwapChainForHwnd(dummyQueue.Get(), dummyWnd, &sd, nullptr, nullptr, &sc1))) {
                void **qVt = *reinterpret_cast<void ***>(dummyQueue.Get());
                void **scVt = *reinterpret_cast<void ***>(sc1.Get());
                void *pExec = qVt[10];
                void *pPres = scVt[8];
                void *pPres1 = scVt[22];
                void *pSetCs1 = nullptr;
                ComPtr<IDXGISwapChain3> sc3;
                if (SUCCEEDED(sc1.As(&sc3)) && sc3) {
                    void **sc3Vt = *reinterpret_cast<void ***>(sc3.Get());
                    pSetCs1 = sc3Vt[38]; // IDXGISwapChain3::SetColorSpace1
                }

                MH_STATUS s1 = MH_CreateHook(pExec, reinterpret_cast<void *>(&onExecCmdLists),
                                             reinterpret_cast<void **>(&origExecCmdLists));
                MH_STATUS s2 = MH_CreateHook(pPres, reinterpret_cast<void *>(&onPresent),
                                             reinterpret_cast<void **>(&origPresent));
                MH_STATUS s3 = MH_CreateHook(pPres1, reinterpret_cast<void *>(&onPresent1),
                                             reinterpret_cast<void **>(&origPresent1));
                MH_STATUS s4 = pSetCs1 ? MH_CreateHook(pSetCs1, reinterpret_cast<void *>(&onSetColorSpace1),
                                                       reinterpret_cast<void **>(&origSetColorSpace1))
                                       : MH_ERROR_NOT_CREATED;
                if ((s1 == MH_OK || s1 == MH_ERROR_ALREADY_CREATED) &&
                    (s2 == MH_OK || s2 == MH_ERROR_ALREADY_CREATED)) {
                    MH_EnableHook(pExec);
                    MH_EnableHook(pPres);
                    if (s3 == MH_OK || s3 == MH_ERROR_ALREADY_CREATED)
                        MH_EnableHook(pPres1);
                    if (s4 == MH_OK || s4 == MH_ERROR_ALREADY_CREATED)
                        MH_EnableHook(pSetCs1);
                    ok = true;
                }
            }
        }
    }
    DestroyWindow(dummyWnd);
    if (ok) {
        dx12Hooked.store(true, memory_order_release);
        log("dx12 live scene capture hooked (Present/Present1/ExecuteCommandLists)");
    }
}

} // namespace thumbs
