// NoExcuse-FG Cross-Engine DX12 Stress, Edge-Case & Conformance Test Suite
// Runs isolated engine-simulation scenarios (Cases 1-18) on real DX12 hardware
// without modifying wrapper DLL sources. Each case runs in an isolated child process
// so even Access Violations (0xC0000005) or TDRs are caught and reported cleanly.

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <atomic>
#include <algorithm>
#include <limits>

#include "ffx_api.h"
#include "ffx_api_types.h"
#include "ffx_api_dx12.h"
#include "zero_touch_proxy.h"
#include "mfg_overlay.h"
#include "mfg_telemetry.h"

struct FfxCreateSCForHwnd {
    ffxCreateContextDescHeader       header;
    IDXGISwapChain4**                swapchain;
    HWND                             hwnd;
    DXGI_SWAP_CHAIN_DESC1*           desc;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc;
    IDXGIFactory*                    dxgiFactory;
    ID3D12CommandQueue*              gameQueue;
};
struct FfxCreateFG {
    ffxCreateContextDescHeader header;
    uint32_t flags;
    FfxApiDimensions2D displaySize;
    FfxApiDimensions2D maxRenderSize;
    uint32_t backBufferFormat;
};
struct FfxConfigureFG {
    ffxConfigureDescHeader header;
    void* swapChain;
    void* presentCallback;
    void* presentCallbackUserContext;
    void* frameGenerationCallback;
    void* frameGenerationCallbackUserContext;
    bool  frameGenerationEnabled;
    bool  allowAsyncWorkloads;
    FfxApiResource HUDLessColor;
    uint32_t flags;
    bool  onlyPresentGenerated;
    FfxApiRect2D generationRect;
    uint64_t frameID;
};
struct FfxDispatchFG {
    ffxDispatchDescHeader header;
    void* commandList;
    FfxApiResource presentColor;
    FfxApiResource outputs[4];
    uint32_t numGeneratedFrames;
    bool reset;
    uint32_t backbufferTransferFunction;
    float minMaxLuminance[2];
    FfxApiRect2D generationRect;
    uint64_t frameID;
};
struct FfxDispatchPrepV2 {
    ffxDispatchDescHeader header;
    uint64_t frameID;
    uint32_t flags;
    void* commandList;
    FfxApiDimensions2D renderSize;
    FfxApiFloatCoords2D jitterOffset;
    FfxApiFloatCoords2D motionVectorScale;
    float frameTimeDelta;
    bool reset;
    float cameraNear, cameraFar, cameraFovAngleVertical, viewSpaceToMetersFactor;
    FfxApiResource depth;
    FfxApiResource motionVectors;
    float cameraPosition[3], cameraUp[3], cameraRight[3], cameraForward[3];
};
struct FfxPresentCbParams {
    ffxDispatchDescHeader header;
    void* commandList;
    void* device;
    FfxApiResource currentBackBuffer;
    FfxApiResource currentUI;
    FfxApiResource outputSwapChainBuffer;
    bool isGeneratedFrame;
    uint64_t frameID;
};

typedef ffxReturnCode_t (*PFN_ffxCreateContext)(ffxContext*, ffxCreateContextDescHeader*, const void*);
typedef ffxReturnCode_t (*PFN_ffxDestroyContext)(ffxContext*, const void*);
typedef ffxReturnCode_t (*PFN_ffxConfigure)(ffxContext*, const ffxConfigureDescHeader*);
typedef ffxReturnCode_t (*PFN_ffxDispatch)(ffxContext*, const ffxDispatchDescHeader*);
typedef ffxReturnCode_t (*PFN_ffxQuery)(ffxContext*, ffxQueryDescHeader*);

struct DllApi {
    HMODULE h = nullptr;
    PFN_ffxCreateContext  create  = nullptr;
    PFN_ffxDestroyContext destroy = nullptr;
    PFN_ffxConfigure      config  = nullptr;
    PFN_ffxDispatch       dispatch = nullptr;
    PFN_ffxQuery          query   = nullptr;
    bool load() {
        h = LoadLibraryA("amd_fidelityfx_framegeneration_dx12.dll");
        if (!h) return false;
        create   = (PFN_ffxCreateContext) GetProcAddress(h, "ffxCreateContext");
        destroy  = (PFN_ffxDestroyContext)GetProcAddress(h, "ffxDestroyContext");
        config   = (PFN_ffxConfigure)     GetProcAddress(h, "ffxConfigure");
        dispatch = (PFN_ffxDispatch)      GetProcAddress(h, "ffxDispatch");
        query    = (PFN_ffxQuery)         GetProcAddress(h, "ffxQuery");
        return create && destroy && config && dispatch && query;
    }
};

struct GpuEnv {
    HWND hwnd = nullptr;
    IDXGIFactory4* fac = nullptr;
    IDXGIAdapter1* ad = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* cq = nullptr;
    ID3D12CommandQueue* asyncCq = nullptr;
    ID3D12CommandAllocator* ca = nullptr;
    ID3D12GraphicsCommandList* cl = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE ev = nullptr;
    UINT64 fv = 0;

    bool init(int w, int h) {
        WNDCLASSA wc = {};
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.lpszClassName = "MfgStressWnd";
        RegisterClassA(&wc);
        hwnd = CreateWindowExA(0, "MfgStressWnd", "MFG Stress", WS_OVERLAPPEDWINDOW,
                               20, 20, std::min(w, 1280), std::min(h, 720), nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(hwnd, SW_SHOWNA);

        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return false;
        for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId == 0x1002) break;
            ad->Release(); ad = nullptr;
        }
        if (!ad) return false;
        if (FAILED(D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)))) return false;
        D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&cq)))) return false;
        D3D12_COMMAND_QUEUE_DESC aqd = {}; aqd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        dev->CreateCommandQueue(&aqd, IID_PPV_ARGS(&asyncCq));
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca)))) return false;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl)))) return false;
        cl->Close();
        dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        return true;
    }

    void waitQueue(ID3D12CommandQueue* q) {
        if (!q) return;
        q->Signal(fence, ++fv);
        if (fence->GetCompletedValue() < fv) {
            fence->SetEventOnCompletion(fv, ev);
            WaitForSingleObject(ev, 5000);
        }
    }

    ID3D12Resource* mkTex(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                          D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
                          D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = fmt; rd.SampleDesc.Count = 1; rd.Flags = flags;
        ID3D12Resource* r = nullptr;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
        return r;
    }

    ID3D12Resource* mkBuf(uint64_t bytes, D3D12_HEAP_TYPE ht, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {ht};
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* r = nullptr;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
        return r;
    }

    void uploadRgba8(ID3D12Resource* dst, uint32_t w, uint32_t h, D3D12_RESOURCE_STATES curSt,
                     const std::vector<uint8_t>& rgba) {
        D3D12_RESOURCE_DESC td = dst->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 sz = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &sz);
        ID3D12Resource* up = mkBuf(sz, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t* p = nullptr; up->Map(0, nullptr, (void**)&p);
        for (uint32_t y = 0; y < h; y++) {
            memcpy(p + fp.Offset + (size_t)y * fp.Footprint.RowPitch, rgba.data() + (size_t)y * w * 4, w * 4);
        }
        up->Unmap(0, nullptr);
        ca->Reset(); cl->Reset(ca, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {dst, 0, curSt, D3D12_RESOURCE_STATE_COPY_DEST};
            cl->ResourceBarrier(1, &b);
        }
        D3D12_TEXTURE_COPY_LOCATION dLoc{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION sLoc{up, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}; sLoc.PlacedFootprint = fp;
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, curSt};
            cl->ResourceBarrier(1, &b);
        }
        cl->Close();
        ID3D12CommandList* l[] = {cl}; cq->ExecuteCommandLists(1, l);
        waitQueue(cq);
        up->Release();
    }

    void uploadBytes(ID3D12Resource* dst, uint32_t w, uint32_t h, uint32_t bpp, D3D12_RESOURCE_STATES curSt,
                     const void* data) {
        D3D12_RESOURCE_DESC td = dst->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 sz = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &sz);
        ID3D12Resource* up = mkBuf(sz, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t* p = nullptr; up->Map(0, nullptr, (void**)&p);
        const uint8_t* src = (const uint8_t*)data;
        for (uint32_t y = 0; y < h; y++) {
            memcpy(p + fp.Offset + (size_t)y * fp.Footprint.RowPitch, src + (size_t)y * w * bpp, w * bpp);
        }
        up->Unmap(0, nullptr);
        ca->Reset(); cl->Reset(ca, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {dst, 0, curSt, D3D12_RESOURCE_STATE_COPY_DEST};
            cl->ResourceBarrier(1, &b);
        }
        D3D12_TEXTURE_COPY_LOCATION dLoc{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION sLoc{up, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}; sLoc.PlacedFootprint = fp;
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, curSt};
            cl->ResourceBarrier(1, &b);
        }
        cl->Close();
        ID3D12CommandList* l[] = {cl}; cq->ExecuteCommandLists(1, l);
        waitQueue(cq);
        up->Release();
    }

    std::vector<uint8_t> readbackTex(ID3D12Resource* src, D3D12_RESOURCE_STATES curSt, uint32_t bpp) {
        D3D12_RESOURCE_DESC td = src->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 sz = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &sz);
        ID3D12Resource* rb = mkBuf(sz, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        ca->Reset(); cl->Reset(ca, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {src, 0, curSt, D3D12_RESOURCE_STATE_COPY_SOURCE};
            cl->ResourceBarrier(1, &b);
        }
        D3D12_TEXTURE_COPY_LOCATION sLoc{src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION dLoc{rb, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}; dLoc.PlacedFootprint = fp;
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);
        if (curSt != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {src, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, curSt};
            cl->ResourceBarrier(1, &b);
        }
        cl->Close();
        ID3D12CommandList* l[] = {cl}; cq->ExecuteCommandLists(1, l);
        waitQueue(cq);
        std::vector<uint8_t> out((size_t)td.Width * td.Height * bpp);
        uint8_t* p = nullptr; rb->Map(0, nullptr, (void**)&p);
        for (uint32_t y = 0; y < td.Height; y++) {
            memcpy(out.data() + (size_t)y * td.Width * bpp, p + fp.Offset + (size_t)y * fp.Footprint.RowPitch, (size_t)td.Width * bpp);
        }
        rb->Unmap(0, nullptr);
        rb->Release();
        return out;
    }

    void cleanup() {
        waitQueue(cq);
        if (asyncCq) { waitQueue(asyncCq); asyncCq->Release(); }
        if (ev) CloseHandle(ev);
        if (fence) fence->Release();
        if (cl) cl->Release();
        if (ca) ca->Release();
        if (cq) cq->Release();
        if (dev) dev->Release();
        if (ad) ad->Release();
        if (fac) fac->Release();
        if (hwnd) DestroyWindow(hwnd);
    }
};

static uint16_t f32ToF16(float f) {
    uint32_t x; memcpy(&x, &f, 4);
    uint32_t s = (x >> 16) & 0x8000u;
    uint32_t exp = (x >> 23) & 0xFFu;
    uint32_t m = x & 0x7FFFFFu;
    if (exp == 0xFFu) return (uint16_t)(s | 0x7C00u | (m ? 0x0200u : 0u));
    int32_t e = (int32_t)exp - 127 + 15;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint32_t)e << 10) | (m >> 13));
}
static float f16ToF32(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1Fu;
    uint32_t m = h & 0x3FFu;
    uint32_t out = 0;
    if (e == 0) {
        if (m == 0) out = s;
        else { int k = 0; while ((m & 0x400u) == 0) { m <<= 1; k++; } out = s | ((uint32_t)(127 - 15 + 1 - k) << 23) | ((m & 0x3FFu) << 13); }
    } else if (e == 31) out = s | 0x7F800000u | (m << 13);
    else out = s | ((e - 15 + 127) << 23) | (m << 13);
    float f; memcpy(&f, &out, 4); return f;
}

static FfxApiResource mkRes(ID3D12Resource* r, uint32_t w, uint32_t h, uint32_t fmt, uint32_t usage, uint32_t state) {
    FfxApiResource a = {};
    a.resource = r;
    a.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    a.description.format = fmt;
    a.description.width = w; a.description.height = h;
    a.description.depth = 1; a.description.mipCount = 1;
    a.description.usage = usage; a.state = state;
    return a;
}

static void writeIni(const char* text) {
    FILE* f = fopen("rdna3_mlfg.ini", "wb");
    if (f) { fwrite(text, 1, strlen(text), f); fclose(f); }
}

static std::string readLogFile() {
    FILE* f = fopen("rdna_mlfg.log", "rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    std::string s;
    if (sz > 0) { s.resize((size_t)sz); fread(&s[0], 1, (size_t)sz, f); }
    fclose(f);
    return s;
}

static size_t countSubstr(const std::string& s, const char* sub) {
    size_t c = 0, pos = 0, slen = strlen(sub);
    while ((pos = s.find(sub, pos)) != std::string::npos) { c++; pos += slen; }
    return c;
}

// Global callback bridge
static DllApi g_api{};
static ffxContext g_fgCtx = nullptr;
static std::atomic<int> g_fgCbCount{0};
static std::atomic<int> g_presentCbCount{0};
static uint32_t g_cbTransfer = 0;
static float g_cbMinLum = 0.0f, g_cbMaxLum = 1000.0f;
static bool g_cbForceReset = false;
static ID3D12Resource* g_capturedOut0 = nullptr;
static bool g_captureNextResetOut0 = false;
static GpuEnv* g_envPtr = nullptr;

static bool g_captureNextNonResetOut0 = false;

static ffxReturnCode_t commonFgCb(FfxDispatchFG* params, void*) {
    g_fgCbCount.fetch_add(1);
    params->backbufferTransferFunction = g_cbTransfer;
    params->minMaxLuminance[0] = g_cbMinLum;
    params->minMaxLuminance[1] = g_cbMaxLum;
    if (g_cbForceReset) params->reset = true;
    ffxReturnCode_t rc = g_api.dispatch(&g_fgCtx, &params->header);
    bool doCap = (g_captureNextResetOut0 && params->reset) || (g_captureNextNonResetOut0 && !params->reset);
    if (doCap && params->outputs[0].resource && g_capturedOut0) {
        auto* cl = (ID3D12GraphicsCommandList*)params->commandList;
        auto* src = (ID3D12Resource*)params->outputs[0].resource;
        D3D12_RESOURCE_BARRIER b[2]{};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = {src, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = {g_capturedOut0, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
        cl->ResourceBarrier(2, b);
        cl->CopyResource(g_capturedOut0, src);
        b[0].Transition = {src, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        b[1].Transition = {g_capturedOut0, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE};
        cl->ResourceBarrier(2, b);
        if (params->reset) g_captureNextResetOut0 = false;
        else g_captureNextNonResetOut0 = false;
    }
    return rc;
}

static bool setupBasicScAndFg(GpuEnv& env, uint32_t w, uint32_t h, DXGI_FORMAT bbFmt, uint32_t ffxBbFmt,
                              ffxContext& scCtx, IDXGISwapChain4*& ffxSC, uint32_t fgFlags = (1u << 1)) {
    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = w; scd.Height = h; scd.Format = bbFmt;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) return false;
    ID3D12Resource* bbInit = nullptr;
    if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bbInit))) && bbInit) bbInit->Release();

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = fgFlags; fgD.displaySize = {w, h}; fgD.maxRenderSize = {w, h};
    fgD.backBufferFormat = ffxBbFmt;
    return g_api.create(&g_fgCtx, &fgD.header, nullptr) == 0 && g_fgCtx != nullptr;
}

static void dispatchPrep(GpuEnv& env, uint64_t f, uint32_t rw, uint32_t rh, ID3D12Resource* d, ID3D12Resource* mv,
                         uint32_t tw, uint32_t th, bool reset, ffxApiHeader* prependHdr = nullptr) {
    env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
    FfxDispatchPrepV2 prep = {};
    prep.header.type = 0x0002000CULL;
    prep.frameID = f; prep.commandList = env.cl;
    prep.renderSize = {rw, rh};
    prep.motionVectorScale = {1.0f, 1.0f};
    prep.frameTimeDelta = 16.666f; prep.reset = reset;
    prep.cameraNear = 0.1f; prep.cameraFar = 1000.0f;
    prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
    prep.depth = mkRes(d, tw, th, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prep.motionVectors = mkRes(mv, tw, th, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
    if (prependHdr) {
        prependHdr->pNext = &prep.header;
        g_api.dispatch(&g_fgCtx, prependHdr);
    } else {
        g_api.dispatch(&g_fgCtx, &prep.header);
    }
    env.cl->Close();
    ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l);
    env.waitQueue(env.cq);
}

// =========================================================================
// CASE 1: 20-Frame PREPARE-Only Boot/Menu -> Bug C2 (16-try Tail Upload Abort)
// =========================================================================
static int case_prepare_exhaust() {
    writeIni("[Settings]\nFrameGenMode=3\nFrameGenMultiplier=3\nAutoVrrCap=2\n");
    GpuEnv env; if (!env.init(1280, 720) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(1280, 720, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(1280, 720, DXGI_FORMAT_R16G16_FLOAT);

    // 20 frames in menu with FG=OFF, dispatching PREPARE_V2 every frame (like UE5/Frostbite/Creation Engine 2)
    for (int f = 1; f <= 20; f++) {
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC; cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = false; cfg.generationRect = {0, 0, 1280, 720}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, 1280, 720, d, mv, 1280, 720, f == 1);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
    }
    // Now turn FG=ON and render 12 gameplay frames
    for (int f = 21; f <= 32; f++) {
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC; cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true; cfg.generationRect = {0, 0, 1280, 720}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, 1280, 720, d, mv, 1280, 720, f == 21);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(8);
    }
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    bool sawTailUpload = (log.find("Expanded CopyBufferRegion") != std::string::npos || log.find("FP16 tail") != std::string::npos || log.find("Copied FP16") != std::string::npos || log.find("tail uploaded") != std::string::npos);
    bool sawGiveUp = (log.find("after 16") != std::string::npos || log.find("Giving up") != std::string::npos || log.find("skipping tail") != std::string::npos);
    printf("[CASE1 prepare_exhaust] fgCb=%d sawTailUpload=%d sawGiveUp=%d devRem=OK\n",
           g_fgCbCount.load(), sawTailUpload ? 1 : 0, sawGiveUp ? 1 : 0);
    // Print matching tail/init lines from log
    size_t pos = 0;
    while (pos < log.size()) {
        size_t nl = log.find('\n', pos);
        std::string line = log.substr(pos, nl == std::string::npos ? log.size() - pos : nl - pos);
        if (line.find("tail") != std::string::npos || line.find("Tail") != std::string::npos ||
            line.find("CopyBufferRegion") != std::string::npos || line.find("Init") != std::string::npos) {
            printf("  LOG: %s\n", line.c_str());
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return sawTailUpload ? 0 : 10; // exit 10 = BUG C2 REPRODUCED!
}

// =========================================================================
// CASE 2: PAGE_READONLY ffxConfigure Descriptor -> Bug C4 (const_cast UB/AV)
// =========================================================================
static int case_readonly_desc() {
    writeIni("[Settings]\nFrameGenMode=3\nForceSyncPacing=1\nDisableHudless=1\n");
    GpuEnv env; if (!env.init(1280, 720) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* hud = env.mkTex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM);

    void* page = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    auto* cfg = (FfxConfigureFG*)page;
    memset(cfg, 0, sizeof(*cfg));
    cfg->header.type = 0x00020002ULL;
    cfg->swapChain = ffxSC;
    cfg->frameGenerationCallback = (void*)commonFgCb;
    cfg->frameGenerationEnabled = true;
    cfg->allowAsyncWorkloads = true; // triggers ForceSyncPacing const_cast write!
    cfg->HUDLessColor = mkRes(hud, 1280, 720, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    cfg->generationRect = {0, 0, 1280, 720};
    cfg->frameID = 1;

    DWORD oldP = 0;
    VirtualProtect(page, 4096, PAGE_READONLY, &oldP);
    printf("[CASE2 readonly_desc] Calling ffxConfigure on PAGE_READONLY descriptor...\n");
    ffxReturnCode_t rc = g_api.config(&g_fgCtx, &cfg->header);
    printf("[CASE2 readonly_desc] Survived! rc=%u\n", rc);

    VirtualFree(page, 0, MEM_RELEASE);
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hud->Release(); env.cleanup();
    return 0;
}

// =========================================================================
// CASE 3: ResizeBuffers1(0, ...) with 3-element caller array + Guard Page -> Bug 1.1
// =========================================================================
static int case_resize1_zero() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\n");
    GpuEnv env; if (!env.init(1280, 720) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;

    // Allocate 2 pages: first RW, second PAGE_NOACCESS guard! Put 3-element arrays right at the end of page 0!
    uint8_t* mem = (uint8_t*)VirtualAlloc(nullptr, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD oldP = 0;
    VirtualProtect(mem + 4096, 4096, PAGE_NOACCESS, &oldP);

    UINT* masks3 = (UINT*)(mem + 4096 - 3 * sizeof(UINT));
    IUnknown** queues3 = nullptr;
    uint8_t* mem2 = (uint8_t*)VirtualAlloc(nullptr, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    VirtualProtect(mem2 + 4096, 4096, PAGE_NOACCESS, &oldP);
    queues3 = (IUnknown**)(mem2 + 4096 - 3 * sizeof(IUnknown*));
    for (int i = 0; i < 3; i++) { masks3[i] = 0; queues3[i] = env.cq; }

    printf("[CASE3 resize1_zero] Calling ResizeBuffers1(0, 1600, 900, ...) with 3-element guarded arrays...\n");
    HRESULT hr = ffxSC->ResizeBuffers1(0, 1600, 900, DXGI_FORMAT_R8G8B8A8_UNORM,
                                       DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING, masks3, queues3);
    printf("[CASE3 resize1_zero] Survived! hr=0x%08lX devRem=0x%08lX\n", (unsigned long)hr, (unsigned long)env.dev->GetDeviceRemovedReason());
    VirtualFree(mem, 0, MEM_RELEASE); VirtualFree(mem2, 0, MEM_RELEASE);
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    env.cleanup();
    return SUCCEEDED(hr) ? 0 : 11;
}

// =========================================================================
// CASE 4: Mid-Game Format + Resolution Switch (RGBA8 -> RGB10A2 -> RGBA16F -> BGRA8)
// =========================================================================
static int case_format_switch_hdr() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\n");
    GpuEnv env; if (!env.init(1280, 720) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;

    struct Stage { uint32_t w, h; DXGI_FORMAT fmt; uint32_t ffxFmt; uint32_t tf; const char* name; };
    Stage stages[] = {
        {1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM,      FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM,      0, "RGBA8_720p"},
        {1366, 768, DXGI_FORMAT_R10G10B10A2_UNORM,   FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM,   1, "HDR10_1366x768"},
        {1600, 900, DXGI_FORMAT_R16G16B16A16_FLOAT,  FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT,  2, "scRGB_900p"},
        {1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,      FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM,      0, "BGRA8_720p"},
    };
    uint64_t fid = 1;
    bool allOk = true;
    for (int s = 0; s < 4; s++) {
        auto& st = stages[s];
        g_cbTransfer = st.tf;
        if (s > 0) {
            FfxConfigureFG off = {}; off.header.type = 0x00020002ULL; off.swapChain = ffxSC; off.frameGenerationEnabled = false;
            g_api.config(&g_fgCtx, &off.header);
            g_api.destroy(&g_fgCtx, nullptr); g_fgCtx = nullptr;
            HRESULT hrR = ffxSC->ResizeBuffers(3, st.w, st.h, st.fmt, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
            if (FAILED(hrR)) { printf("  [FAIL] ResizeBuffers(%s) hr=0x%08lX\n", st.name, (unsigned long)hrR); allOk = false; break; }
            ID3D12Resource* bbR = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bbR))) && bbR) bbR->Release();
            ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
            FfxCreateFG fgD = {}; fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
            fgD.flags = (1u << 1); fgD.displaySize = {st.w, st.h}; fgD.maxRenderSize = {st.w, st.h}; fgD.backBufferFormat = st.ffxFmt;
            if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0) { printf("  [FAIL] FG recreate(%s)\n", st.name); allOk = false; break; }
        }
        ID3D12Resource* d = env.mkTex(st.w, st.h, DXGI_FORMAT_R32_FLOAT);
        ID3D12Resource* mv = env.mkTex(st.w, st.h, DXGI_FORMAT_R16G16_FLOAT);
        for (int k = 0; k < 10; k++, fid++) {
            FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
            cfg.generationRect = {0, 0, (int)st.w, (int)st.h}; cfg.frameID = fid;
            g_api.config(&g_fgCtx, &cfg.header);
            dispatchPrep(env, fid, st.w, st.h, d, mv, st.w, st.h, k == 0);
            HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
            if (FAILED(hrP) || FAILED(env.dev->GetDeviceRemovedReason())) {
                printf("  [FAIL] %s frame %d Present=0x%08lX rem=0x%08lX\n", st.name, k, (unsigned long)hrP, (unsigned long)env.dev->GetDeviceRemovedReason());
                allOk = false; break;
            }
            Sleep(8);
        }
        d->Release(); mv->Release();
        printf("  [STAGE %s] OK (devRem=0x%08lX)\n", st.name, (unsigned long)env.dev->GetDeviceRemovedReason());
        if (!allOk) break;
    }
    if (g_fgCtx) g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup();
    printf("[CASE4 format_switch_hdr] result=%s\n", allOk ? "PASS" : "FAIL");
    return allOk ? 0 : 12;
}

// =========================================================================
// CASE 5: Camera-Cut Reset + Semi-Transparent HUD + HUDLess -> Bugs C8, H7, 1.5.1
// =========================================================================
static int case_camera_cut_reset_hud() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nDisableHudless=2\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    g_envPtr = &env;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;

    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudless = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);

    // HUDLess = solid dark blue (20, 40, 120, 255)
    std::vector<uint8_t> hlImg(W * H * 4);
    for (uint32_t i = 0; i < W * H; i++) { hlImg[i*4+0]=20; hlImg[i*4+1]=40; hlImg[i*4+2]=120; hlImg[i*4+3]=255; }
    env.uploadRgba8(hudless, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, hlImg);

    // Backbuffer (presentColor) = same blue + semi-transparent 50% red HUD box at (100..300, 100..200) -> (138, 20, 60, 255)
    // and opaque green HUD box at (400..600, 100..200) -> (0, 255, 0, 255)
    std::vector<uint8_t> bbImg = hlImg;
    for (uint32_t y = 100; y < 200; y++) {
        for (uint32_t x = 100; x < 300; x++) {
            size_t o = ((size_t)y * W + x) * 4;
            bbImg[o+0] = 138; bbImg[o+1] = 20; bbImg[o+2] = 60; bbImg[o+3] = 255;
        }
        for (uint32_t x = 400; x < 600; x++) {
            size_t o = ((size_t)y * W + x) * 4;
            bbImg[o+0] = 0; bbImg[o+1] = 255; bbImg[o+2] = 0; bbImg[o+3] = 255;
        }
    }

    for (int f = 1; f <= 20; f++) {
        ID3D12Resource* curBB = nullptr;
        UINT bbIdx = ffxSC->GetCurrentBackBufferIndex();
        ffxSC->GetBuffer(bbIdx, IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bbImg);
            curBB->Release();
        }
        bool isReset = (f == 1 || f == 10 || f == 15);
        g_cbForceReset = isReset;
        if (f == 10) g_captureNextResetOut0 = true;

        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.HUDLessColor = mkRes(hudless, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, isReset);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(10);
    }

    env.waitQueue(env.cq);
    auto out = env.readbackTex(g_capturedOut0, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
    size_t oSemi = ((size_t)150 * W + 200) * 4;
    size_t oOpaq = ((size_t)150 * W + 500) * 4;
    size_t oBg   = ((size_t)400 * W + 640) * 4;
    printf("[CASE5 camera_cut_reset_hud] captured=%d | semiHud=(%u,%u,%u,a=%u) [expect ~138,20,60] | opaqHud=(%u,%u,%u,a=%u) | bg=(%u,%u,%u,a=%u)\n",
           !g_captureNextResetOut0 ? 1 : 0,
           out[oSemi], out[oSemi+1], out[oSemi+2], out[oSemi+3],
           out[oOpaq], out[oOpaq+1], out[oOpaq+2], out[oOpaq+3],
           out[oBg], out[oBg+1], out[oBg+2], out[oBg+3]);
    bool semiErased = (out[oSemi] < 60 && out[oSemi+2] > 90);
    bool alphaZero  = (out[oBg+3] == 0);
    printf("[CASE5] semiHudErasedOnReset=%d (Bug C8) | outputAlphaZero=%d (Bug H7)\n", semiErased ? 1 : 0, alphaZero ? 1 : 0);

    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hudless->Release(); d->Release(); mv->Release(); env.cleanup();
    return (semiErased || alphaZero) ? 13 : 0;
}

// =========================================================================
// CASE 6: Black Loading Screen + Bright Logo -> Bug 4.2 / H8 (Auto-HUDLess Permanent Latch)
// =========================================================================
static int case_black_loading_autohudless() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nDisableHudless=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudless = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);

    std::vector<uint8_t> blackImg(W * H * 4, 0);
    std::vector<uint8_t> logoImg(W * H * 4, 220); // bright loading screen overlay
    std::vector<uint8_t> gameImg(W * H * 4);
    for (uint32_t i = 0; i < W * H; i++) { gameImg[i*4+0]=80; gameImg[i*4+1]=140; gameImg[i*4+2]=90; gameImg[i*4+3]=255; }

    env.uploadRgba8(hudless, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, blackImg);
    for (int f = 1; f <= 165; f++) {
        if (f == 145) {
            // Transition from loading screen to normal bright gameplay!
            env.uploadRgba8(hudless, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, gameImg);
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, (f < 145) ? logoImg : gameImg);
            curBB->Release();
        }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.HUDLessColor = mkRes(hudless, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1 || f == 145);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(4);
    }
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hudless->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    bool latched = (log.find("AUTO-HUDLESS") != std::string::npos || log.find("Broken HUDLess") != std::string::npos || log.find("autoDisableHudless") != std::string::npos);
    printf("[CASE6 black_loading_autohudless] falsePositiveLatched=%d (Bug 4.2/H8)\n", latched ? 1 : 0);
    size_t pos = 0;
    while (pos < log.size()) {
        size_t nl = log.find('\n', pos);
        std::string line = log.substr(pos, nl == std::string::npos ? log.size() - pos : nl - pos);
        if (line.find("HUDLESS") != std::string::npos || line.find("HUDLess") != std::string::npos) printf("  LOG: %s\n", line.c_str());
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return latched ? 14 : 0;
}

// =========================================================================
// CASE 7: scRGB HDR (RGBA16F) + ForceRDNA2 FAST 75% + Wide-Gamut Negative + NaN -> Bugs C1, C9, H6
// =========================================================================
static int case_scrgb_transposed_and_nan() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nForceRDNA2=1\nRDNA2Int8=3\nNeuralScale=75\n");
    const uint32_t W = 1920, H = 1080;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    g_cbTransfer = 2; g_cbMinLum = 0.0f; g_cbMaxLum = 1000.0f;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT, scCtx, ffxSC)) return 98;

    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);

    // Fill MV with small motion + a 4x4 NaN block at center (640, 360)
    std::vector<uint16_t> mvData(W * H * 2, f32ToF16(0.0f));
    uint16_t hNan = 0x7E00u;
    for (uint32_t y = 358; y < 362; y++)
        for (uint32_t x = 638; x < 642; x++) { mvData[(y*W+x)*2+0] = hNan; mvData[(y*W+x)*2+1] = hNan; }
    env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvData.data());

    // Fill scRGB backbuffer: left half pure white (1,1,1), right half wide-gamut negative (-0.25, 0.85, 1.25),
    // top-left 4000 nits (50,50,50), plus a single NaN pixel at (200, 200)
    std::vector<uint16_t> bbData(W * H * 4);
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x++) {
            float r = (x < W/2) ? 1.0f : -0.25f;
            float g = (x < W/2) ? 1.0f :  0.85f;
            float b = (x < W/2) ? 1.0f :  1.25f;
            if (x < 100 && y < 100) { r = g = b = 50.0f; }
            size_t o = ((size_t)y * W + x) * 4;
            bbData[o+0] = f32ToF16(r); bbData[o+1] = f32ToF16(g); bbData[o+2] = f32ToF16(b); bbData[o+3] = f32ToF16(1.0f);
        }
    }
    bbData[(200 * W + 200) * 4 + 0] = hNan;

    bool presentFailed = false;
    for (int f = 1; f <= 12; f++) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadBytes(curBB, W, H, 8, D3D12_RESOURCE_STATE_PRESENT, bbData.data()); curBB->Release(); }
        if (f == 10) { g_cbForceReset = false; g_captureNextNonResetOut0 = true; }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP)) { printf("  [FAIL] Present failed frame %d hr=0x%08lX\n", f, (unsigned long)hrP); presentFailed = true; break; }
        Sleep(10);
    }

    // Readback captured generated frame G0 directly to check NaN spread & scRGB output!
    env.waitQueue(env.cq);
    size_t nanCnt = 0, infCnt = 0;
    float whiteR = 0, whiteG = 0, whiteB = 0;
    const bool captured = !g_captureNextNonResetOut0;
    if (captured) {
        auto rb = env.readbackTex(g_capturedOut0, D3D12_RESOURCE_STATE_COPY_SOURCE, 8);
        const uint16_t* hp = (const uint16_t*)rb.data();
        for (size_t i = 0; i < (size_t)W * H * 4; i++) {
            float v = f16ToF32(hp[i]);
            if (std::isnan(v)) nanCnt++;
            else if (std::isinf(v)) infCnt++;
        }
        size_t oW = ((size_t)(H / 2) * W + (W / 4)) * 4;
        whiteR = f16ToF32(hp[oW+0]); whiteG = f16ToF32(hp[oW+1]); whiteB = f16ToF32(hp[oW+2]);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE7 scrgb_transposed_and_nan] captured=%d devRem=0x%08lX | G0 nan=%zu inf=%zu | white=(%.3f,%.3f,%.3f)\n",
           captured ? 1 : 0, (unsigned long)devRem, nanCnt, infCnt, whiteR, whiteG, whiteB);
    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (presentFailed || !captured || FAILED(devRem) || nanCnt > 0 || infCnt > 0) ? 15 : 0;
}

// =========================================================================
// CASE 8: DRS Every Frame -> Bug 3.3 (Telemetry [GFX-LIVE] Log Flood)
// =========================================================================
static int case_drs_every_frame() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);

    for (int f = 1; f <= 60; f++) {
        uint32_t rw = 960 + ((uint32_t)(f * 16) % 320);
        uint32_t rh = 540 + ((uint32_t)(f * 9) % 180);
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, rw, rh, d, mv, W, H, f == 1);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(4);
    }
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    size_t gfxLines = countSubstr(log, "[GFX-LIVE]");
    printf("[CASE8 drs_every_frame] 60 DRS frames -> [GFX-LIVE] log lines=%zu | logBytes=%zu (Bug 3.3 flood if >5)\n",
           gfxLines, log.size());
    return (gfxLines > 10) ? 16 : 0;
}

// =========================================================================
// CASE 9: Odd / Ultrawide / >4K Resolutions (1366x768, 1281x721, 2560x1080, 5120x1440) -> Bug H5
// =========================================================================
static int case_odd_ultrawide_above4k() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nForceRDNA2=1\nRDNA2Int8=3\nNeuralScale=75\nAllowAbove4K=0\n");
    struct Res { uint32_t w, h; const char* tag; };
    Res cases[] = {
        {1366, 768,  "1366x768_laptop"},
        {1281, 721,  "1281x721_odd_mod8_1"},
        {2560, 1080, "2560x1080_21_9"},
        {5120, 1440, "5120x1440_32_9_above4K"}
    };
    GpuEnv env; if (!env.init(1280, 720) || !g_api.load()) return 99;
    bool allOk = true;
    for (auto& c : cases) {
        ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr; g_fgCtx = nullptr;
        bool okC = setupBasicScAndFg(env, c.w, c.h, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC);
        if (!okC) {
            printf("  [RES %s] create failed (devRem=0x%08lX)\n", c.tag, (unsigned long)env.dev->GetDeviceRemovedReason());
            allOk = false; continue;
        }
        ID3D12Resource* d = env.mkTex(c.w, c.h, DXGI_FORMAT_R32_FLOAT);
        ID3D12Resource* mv = env.mkTex(c.w, c.h, DXGI_FORMAT_R16G16_FLOAT);
        HRESULT hrP = S_OK;
        for (int f = 1; f <= 8; f++) {
            FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
            cfg.generationRect = {0, 0, (int)c.w, (int)c.h}; cfg.frameID = f;
            g_api.config(&g_fgCtx, &cfg.header);
            dispatchPrep(env, f, c.w, c.h, d, mv, c.w, c.h, f == 1);
            hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
            if (FAILED(hrP)) break;
            Sleep(5);
        }
        HRESULT rem = env.dev->GetDeviceRemovedReason();
        printf("  [RES %s] Present=0x%08lX devRem=0x%08lX\n", c.tag, (unsigned long)hrP, (unsigned long)rem);
        if (FAILED(hrP) || FAILED(rem)) allOk = false;
        g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
        d->Release(); mv->Release();
        if (FAILED(rem)) break;
    }
    env.cleanup();
    std::string log = readLogFile();
    bool sawAbove4kGuard = (log.find("above 4K") != std::string::npos || log.find("3840") != std::string::npos);
    printf("[CASE9 odd_ultrawide_above4k] allOk=%d sawAbove4KGuard=%d\n", allOk ? 1 : 0, sawAbove4kGuard ? 1 : 0);
    return allOk ? 0 : 17;
}

// =========================================================================
// CASE 10: Async Compute + Chained pNext + Multi-Context -> Bugs 1.5.2, H2, C3
// =========================================================================
static int case_async_pnext_multictx() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);

    // Part A: Run 15 frames with allowAsyncWorkloads=true + ResizeBuffers mid-flight
    for (int f = 1; f <= 15; f++) {
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(8);
    }
    // Part B: Chained pNext header before FfxConfigureFG (Bug H2!)
    ffxApiHeader dummyHdr = { 0x00000005ULL, nullptr };
    FfxConfigureFG cfgChain = {}; cfgChain.header.type = 0x00020002ULL; cfgChain.swapChain = ffxSC;
    cfgChain.frameGenerationCallback = (void*)commonFgCb; cfgChain.frameGenerationEnabled = false;
    cfgChain.generationRect = {0, 0, (int)W, (int)H}; cfgChain.frameID = 16;
    dummyHdr.pNext = &cfgChain.header;
    ffxReturnCode_t rcChain = g_api.config(&g_fgCtx, &dummyHdr);

    // Part C: Create second FG context (Context B) while Context A is live -> triggers g_pendingTailUploads=1 (Bug C3!)
    ffxContext fgCtxB = nullptr;
    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {}; fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = (1u << 1); fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    ffxReturnCode_t rcB = g_api.create(&fgCtxB, &fgD.header, nullptr);

    // Now dispatch Context A for 6 frames while Context B has never dispatched (pendingTailUploads == 1)
    int cbBefore = g_fgCbCount.load();
    for (int f = 17; f <= 22; f++) {
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, false);
        ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        Sleep(8);
    }
    int cbDelta = g_fgCbCount.load() - cbBefore;
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE10 async_pnext_multictx] rcChain=%u rcCtxB=%u ctxA_cbDelta=%d devRem=0x%08lX\n",
           rcChain, rcB, cbDelta, (unsigned long)devRem);

    if (fgCtxB) g_api.destroy(&fgCtxB, nullptr);
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (FAILED(devRem) || cbDelta <= 0) ? 18 : 0;
}

// =========================================================================
// CASE 11: Overlay 10-bit SDR PQ Washout (Bug 2.1) + Telemetry NaN Poisoning (Bug 3.1)
// =========================================================================
static int case_overlay_10bit_and_tele_nan() {
    // 11A: Telemetry ModeStats NaN injection check
    mfg::ModeStats ms{};
    for (int i = 0; i < 20; i++) { ms.addBase(16.6f, 4.0f, 80.0f, 1.5f, 0.0f, 4000u, 100u); ms.addOut(5.5f); }
    ms.addBase(std::numeric_limits<float>::quiet_NaN(), 4.0f, 80.0f, 1.5f, 0.0f, 4000u, 100u);
    ms.addOut(std::numeric_limits<float>::quiet_NaN());
    bool baseNanPoisoned = std::isnan(ms.sumBaseDtMs);
    bool outNanPoisoned  = std::isnan(ms.sumOutDtMs);
    printf("[CASE11A telemetry_nan] baseSumNaN=%d outSumNaN=%d (Bug 3.1)\n",
           baseNanPoisoned ? 1 : 0, outNanPoisoned ? 1 : 0);

    // 11B: Overlay 10-bit SDR R10G10B10A2_UNORM washout check
    GpuEnv env; if (!env.init(800, 460)) return 99;
    ID3D12Resource* bb10 = env.mkTex(800, 460, DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PRESENT);
    std::vector<uint32_t> dark10(800 * 460, (64u) | (64u << 10) | (64u << 20) | (3u << 30));
    env.uploadBytes(bb10, 800, 460, 4, D3D12_RESOURCE_STATE_PRESENT, dark10.data());

    env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
    mfg::OverlayRenderer ov;
    ov.m_menuOpen = true;
    mfg::OverlaySettings ovCfg{}; ovCfg.selectedMode = mfg::MODE_DFG;
    ov.drawOntoBackBuffer(env.dev, env.cl, bb10, ovCfg, 3, 240, true, 60.0f, 180.0f, 16.6f, 5.5f, 0.05f, 1.4f, 80.0f, false, 0.0, 3, false, 0, 0, 100, 0);
    env.cl->Close();
    ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l);
    env.waitQueue(env.cq);

    auto rb = env.readbackTex(bb10, D3D12_RESOURCE_STATE_PRESENT, 4);
    const uint32_t* px = (const uint32_t*)rb.data();
    // Sample dark card background at (40, 40) -> SDR dark card (~0.07 linear / ~0.26 sRGB) vs PQ (~0.45-0.55 washed out!)
    uint32_t p40 = px[40 * 800 + 40];
    float r10 = (p40 & 1023u) / 1023.0f;
    float g10 = ((p40 >> 10) & 1023u) / 1023.0f;
    float b10 = ((p40 >> 20) & 1023u) / 1023.0f;
    // Compare R8G8B8A8_UNORM (true SDR) vs R10G10B10A2_UNORM (10-bit SDR misclassified as PQ!)
    ID3D12Resource* bb8 = env.mkTex(800, 460, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PRESENT);
    std::vector<uint8_t> dark8(800 * 460 * 4, 16);
    env.uploadRgba8(bb8, 800, 460, D3D12_RESOURCE_STATE_PRESENT, dark8);
    env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
    ov.drawOntoBackBuffer(env.dev, env.cl, bb8, ovCfg, 3, 240, true, 60.0f, 180.0f, 16.6f, 5.5f, 0.05f, 1.4f, 80.0f, false, 0.0, 3);
    env.cl->Close();
    { ID3D12CommandList* l2[] = {env.cl}; env.cq->ExecuteCommandLists(1, l2); env.waitQueue(env.cq); }
    auto rb8 = env.readbackTex(bb8, D3D12_RESOURCE_STATE_PRESENT, 4);
    float r8 = rb8[(40 * 800 + 40) * 4 + 0] / 255.0f;
    float g8 = rb8[(40 * 800 + 40) * 4 + 1] / 255.0f;
    float b8 = rb8[(40 * 800 + 40) * 4 + 2] / 255.0f;
    // Also find max pixel brightness inside card (24..500, 24..200) -> white text/pill!
    float max8 = 0, max10 = 0;
    for (int y = 24; y < 200; y++) for (int x = 24; x < 500; x++) {
        max8 = std::max(max8, rb8[(y*800+x)*4+0] / 255.0f);
        uint32_t q = px[y*800+x];
        max10 = std::max(max10, (q & 1023u) / 1023.0f);
    }
    bool washedOutPq = (fabsf(b10 - b8) > 0.12f || fabsf(max10 - max8) > 0.25f);
    printf("[CASE11B overlay_10bit_sdr] 8bitSDR bg=(%.3f,%.3f,%.3f) max=%.3f | 10bitSDR bg=(%.3f,%.3f,%.3f) max=%.3f | pqMismatch=%d (Bug 2.1)\n",
           r8, g8, b8, max8, r10, g10, b10, max10, washedOutPq ? 1 : 0);
    bb8->Release();

    ov.releaseGpu();
    bb10->Release();
    env.cleanup();
    return (baseNanPoisoned || outNanPoisoned || washedOutPq) ? 19 : 0;
}

// =========================================================================
// CASE 12: RDNA 2 FAST Live Hot-Swap + Camera-Cut Reset + Async (2560x1440)
// =========================================================================
static int case_rdna2_fast_hotswap_reset_1440p() {
    SetEnvironmentVariableA("MLFG_TEST_HOTSWAP", "1");
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nForceRDNA2=1\nRDNA2Int8=3\nNeuralScale=75\n");
    const uint32_t W = 2560, H = 1440;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);

    std::vector<uint8_t> bb(W * H * 4);
    bool presentFailed = false;
    for (int f = 1; f <= 72; f++) {
        uint8_t v = (uint8_t)(80 + ((f * 7) & 127));
        for (size_t i = 0; i < (size_t)W * H; i++) { bb[i*4+0] = v; bb[i*4+1] = 160; bb[i*4+2] = 210; bb[i*4+3] = 255; }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        if (f == 66) { g_cbForceReset = false; g_captureNextNonResetOut0 = true; }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        // Trigger camera-cut reset frames AFTER hot-swap steps (f==42, f==60) to verify zero weight-layout mismatch!
        bool isRst = (f == 1 || f == 42 || f == 60);
        dispatchPrep(env, f, W, H, d, mv, W, H, isRst);
        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP)) { presentFailed = true; break; }
        Sleep(8);
    }
    env.waitQueue(env.cq);
    bool nonBlack = false;
    if (!g_captureNextNonResetOut0) {
        auto rb = env.readbackTex(g_capturedOut0, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
        size_t o = ((size_t)(H / 2) * W + (W / 2)) * 4;
        nonBlack = (rb[o+0] > 10 || rb[o+1] > 10 || rb[o+2] > 10);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE12 rdna2_fast_hotswap_reset_1440p] captured=%d nonBlack=%d devRem=0x%08lX\n",
           !g_captureNextNonResetOut0 ? 1 : 0, nonBlack ? 1 : 0, (unsigned long)devRem);
    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (presentFailed || FAILED(devRem) || !nonBlack) ? 20 : 0;
}

// =========================================================================
// CASE 13: RDNA 2 1920x1080 @ 50% Safe Fallback to 75%
// =========================================================================
static int case_rdna2_1080p_50pct_fallback() {
    writeIni("[Settings]\nFrameGenMode=2\nAutoVrrCap=2\nForceRDNA2=1\nRDNA2Int8=3\nNeuralScale=50\n");
    const uint32_t W = 1920, H = 1080;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    std::vector<uint8_t> bb(W * H * 4, 180);
    bool presentFailed = false;
    for (int f = 1; f <= 16; f++) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        if (f == 12) { g_cbForceReset = false; g_captureNextNonResetOut0 = true; }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(8);
    }
    env.waitQueue(env.cq);
    bool nonBlack = false;
    if (!g_captureNextNonResetOut0) {
        auto rb = env.readbackTex(g_capturedOut0, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
        size_t o = ((size_t)(H / 2) * W + (W / 2)) * 4;
        nonBlack = (rb[o+0] > 40 && rb[o+1] > 40 && rb[o+2] > 40);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE13 rdna2_1080p_50pct_fallback] captured=%d nonBlack=%d devRem=0x%08lX\n",
           !g_captureNextNonResetOut0 ? 1 : 0, nonBlack ? 1 : 0, (unsigned long)devRem);
    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (presentFailed || FAILED(devRem) || !nonBlack) ? 21 : 0;
}

// =========================================================================
// CASE 14: Cyberpunk 2077 Async=ON Broken Black HUDLess + 6X (No Black Flash)
// =========================================================================
static int case_cp2077_async_broken_hudless_6x() {
    writeIni("[Settings]\nFrameGenMode=6\nAutoVrrCap=2\nDisableHudless=0\n");
    const uint32_t W = 1920, H = 1080;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* blackHud = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    std::vector<uint8_t> zeros(W * H * 4, 0);
    env.uploadRgba8(blackHud, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, zeros);
    std::vector<uint16_t> mvMove(W * H * 2, f32ToF16(12.0f));
    env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvMove.data());
    std::vector<uint8_t> bb(W * H * 4);
    bool presentFailed = false;
    for (int f = 1; f <= 24; f++) {
        for (size_t i = 0; i < (size_t)W * H; i++) { bb[i*4+0] = 200; bb[i*4+1] = 170; bb[i*4+2] = 120; bb[i*4+3] = 255; }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        if (f == 20) { g_cbForceReset = false; g_captureNextNonResetOut0 = true; }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.HUDLessColor = mkRes(blackHud, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(10);
    }
    env.waitQueue(env.cq);
    bool nonBlack = false;
    if (!g_captureNextNonResetOut0) {
        auto rb = env.readbackTex(g_capturedOut0, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
        size_t o = ((size_t)(H / 2) * W + (W / 2)) * 4;
        nonBlack = (rb[o+0] > 40 || rb[o+1] > 40 || rb[o+2] > 40);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE14 cp2077_async_broken_hudless_6x] captured=%d nonBlack=%d devRem=0x%08lX\n",
           !g_captureNextNonResetOut0 ? 1 : 0, nonBlack ? 1 : 0, (unsigned long)devRem);
    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    blackHud->Release();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (presentFailed || FAILED(devRem) || !nonBlack) ? 22 : 0;
}

// =========================================================================
// CASE 15: Ghost of Tsushima Async=OFF HUDLess=YES AutoVrrCap=OFF 6X Pacing
// =========================================================================
static int case_got_hudless_6x_pacing() {
    writeIni("[Settings]\nFrameGenMode=6\nAutoVrrCap=2\n");
    const uint32_t W = 1920, H = 1080;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* validHud = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::vector<uint8_t> hudPx(W * H * 4, 140);
    env.uploadRgba8(validHud, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, hudPx);
    std::vector<uint8_t> bb(W * H * 4, 150);
    bool presentFailed = false;
    for (int f = 1; f <= 30; f++) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(validHud, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(12);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    printf("[CASE15 got_hudless_6x_pacing] fgCallbacks=%d devRem=0x%08lX\n", g_fgCbCount.load(), (unsigned long)devRem);
    validHud->Release();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0) ? 23 : 0;
}

// =========================================================================
// CASE 16: Standalone Dispatch-Only Direct-SwapChain MFG (larp.exe profile)
//   - No AMD FfxFrameGenerationSwapChain (0x0003000x)
//   - Direct CreateSwapChainForHwnd(BufferCount=2) -> bumped to 12
//   - Hardware CopyResource G0 tracking + simulated dropped G0 hitch + ResizeBuffers + Overlay
// =========================================================================
static int case_standalone_direct_sc_larp_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nDirectSwapChainBuffers=1\nFpsCounter=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    // 1. Trigger ensureLoaded() via ffxQuery(GetVersions), matching larp.exe startup order
    struct FfxQueryGetVersionsLocal {
        ffxQueryDescHeader header;
        uint64_t createDescType;
        void* device;
        uint64_t* outputCount;
        uint64_t* versionIds;
        const char** versionNames;
    };
    uint64_t verCnt = 0;
    FfxQueryGetVersionsLocal qv = {};
    qv.header.type = 0x00000004ULL;
    qv.createDescType = 0x00020001ULL;
    qv.device = env.dev;
    qv.outputCount = &verCnt;
    g_api.query(nullptr, &qv.header);

    // 2. Host creates its own raw DXGI SwapChain with BufferCount=2 (NO AMD FfxFrameGenerationSwapChain!)
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    IDXGISwapChain1* sc1 = nullptr;
    HRESULT hrSc = env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1);
    if (FAILED(hrSc) || !sc1) {
        printf("[CASE16 standalone_direct_sc_larp_4x] CreateSwapChainForHwnd FAILED hr=0x%08lX\n", (unsigned long)hrSc);
        env.cleanup();
        return 24;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    sc1->Release();
    if (!sc4) { env.cleanup(); return 24; }

    DXGI_SWAP_CHAIN_DESC1 actualSd = {};
    sc4->GetDesc1(&actualSd);
    const UINT proxyCreateBufs = actualSd.BufferCount;
    UINT actualMaxLat = 0;
    sc4->GetMaximumFrameLatency(&actualMaxLat);

    // 3. Create FG context (0x00020001) directly without any SwapChain context
    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL;
    fgD.header.pNext = &be.header;
    fgD.flags = (1u << 1);
    fgD.displaySize = {W, H};
    fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    ffxReturnCode_t fgRc = g_api.create(&g_fgCtx, &fgD.header, nullptr);
    if (fgRc != 0 || !g_fgCtx) {
        printf("[CASE16 standalone_direct_sc_larp_4x] FG create FAILED rc=%u\n", fgRc);
        sc4->Release(); env.cleanup();
        return 24;
    }

    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    // Separate presenter command allocator + list (mirrors larp.exe's dedicated presenter CL!)
    ID3D12CommandAllocator* presCa = nullptr;
    ID3D12GraphicsCommandList* presCl = nullptr;
    env.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&presCa));
    env.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, presCa, nullptr, IID_PPV_ARGS(&presCl));
    presCl->Close();

    std::vector<uint8_t> realImg(W * H * 4);
    for (uint32_t i = 0; i < W * H; i++) { realImg[i*4+0]=90; realImg[i*4+1]=130; realImg[i*4+2]=170; realImg[i*4+3]=255; }
    env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, realImg);

    auto copyAndPresent = [&](ID3D12Resource* srcTex) -> HRESULT {
        UINT idx = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        HRESULT hrB = sc4->GetBuffer(idx, IID_PPV_ARGS(&bb));
        if (FAILED(hrB) || !bb) return hrB;
        presCa->Reset();
        presCl->Reset(presCa, nullptr);
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        presCl->ResourceBarrier(2, b1);
        presCl->CopyResource(bb, srcTex);
        D3D12_RESOURCE_BARRIER b2[2] = {};
        b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
        b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        presCl->ResourceBarrier(2, b2);
        presCl->Close();
        ID3D12CommandList* lists[1] = { presCl };
        env.cq->ExecuteCommandLists(1, lists);
        env.waitQueue(env.cq);
        bb->Release();
        return sc4->Present(0, DXGI_PRESENT_ALLOW_TEARING);
    };

    bool failed = false;
    UINT resizeBufs = 0;
    for (int f = 1; f <= 24; f++) {
        if (f == 18) {
            env.waitQueue(env.cq);
            HRESULT hrR = sc4->ResizeBuffers(2, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
            if (FAILED(hrR)) { printf("  [FAIL] ResizeBuffers hr=0x%08lX\n", (unsigned long)hrR); failed = true; break; }
            DXGI_SWAP_CHAIN_DESC1 rsd = {};
            sc4->GetDesc1(&rsd);
            resizeBufs = rsd.BufferCount;
        }
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = sc4;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.flags = 0x8u;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1 || f == 18);

        // Standalone ffxDispatch(0x00020003) directly on game CL (larp.exe fsrfg::generate)
        env.ca->Reset();
        env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[2] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(2, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = (f == 1 || f == 18);
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        ffxReturnCode_t dRc = g_api.dispatch(&g_fgCtx, &fd.header);

        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(2, bOut);
        env.cl->Close();
        ID3D12CommandList* dLists[1] = { env.cl };
        env.cq->ExecuteCommandLists(1, dLists);
        env.waitQueue(env.cq);
        if (dRc != 0) { printf("  [FAIL] ffxDispatch FG frame %d rc=%u\n", f, dRc); failed = true; break; }

        // Frame 12: simulate larp.exe dropping a late G0 frame (presents ONLY R_n!)
        if (f != 12) {
            if (FAILED(copyAndPresent(genTex))) { printf("  [FAIL] G0 Present frame %d\n", f); failed = true; break; }
        }
        if (FAILED(copyAndPresent(realTex))) { printf("  [FAIL] R_n Present frame %d\n", f); failed = true; break; }
        Sleep(8);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    presCl->Release(); presCa->Release();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasDirectSc  = (log.find("DIRECT-SC") != std::string::npos);
    const bool hasDedQ      = (log.find("Created dedicated HIGH-priority direct present queue") != std::string::npos);
    const bool hasProxySc   = (log.find("Attached DirectProxySwapChain=") != std::string::npos);
    const bool hasBypass    = (log.find("Direct presCl HIGH-priority queue bypass ACTIVE") != std::string::npos);
    const bool hasReal12    = (log.find("realBufs=12 maxLat=1->12 (hr=0x00000000)") != std::string::npos);
    const bool hasResize12  = (log.find("ResizeBuffers(2->12,") != std::string::npos);
    const bool hasQueueHook = (log.find("Hooked direct SwapChain queue") != std::string::npos);
    const bool hasLive4x    = (log.find("MFG LIVE 4x") != std::string::npos);
    printf("[CASE16 standalone_direct_sc_larp_4x] proxyBufs=%u->%u maxLat=%u directSc=%d dedQ=%d proxySc=%d bypass=%d real12=%d resize12=%d qHook=%d live4x=%d devRem=0x%08lX\n",
           proxyCreateBufs, resizeBufs, actualMaxLat, hasDirectSc ? 1 : 0, hasDedQ ? 1 : 0, hasProxySc ? 1 : 0,
           hasBypass ? 1 : 0, hasReal12 ? 1 : 0, hasResize12 ? 1 : 0, hasQueueHook ? 1 : 0, hasLive4x ? 1 : 0, (unsigned long)devRem);
    return (failed || FAILED(devRem) || proxyCreateBufs != 2u || resizeBufs != 2u || actualMaxLat < 8u ||
            !hasDirectSc || !hasDedQ || !hasProxySc || !hasBypass || !hasReal12 || !hasResize12 || !hasQueueHook || !hasLive4x) ? 24 : 0;
}

// =========================================================================
// CASE 17: Depth-Aware pass190 Z-buffer disocclusion & foreground guard (4x)
// Renders a fast-scrolling blue/green background (far Z, +48 px/frame) behind
// a stationary bright RED foreground box (near Z, 8x closer, 0 px/frame) with
// real inverted depth (fgFlags=0x8, R32_TYPELESS/R32_FLOAT) and verifies:
//   - DEPTH-AWARE capture + t8/t9 logZ binding activate cleanly
//   - Foreground red box stays 100% solid (ZERO background overwrite/head-erasure)
//   - Newly disoccluded background band right beside the foreground box has low/zero red bleed
//   - Zero device removal / zero barrier hazard
// =========================================================================
static int case_depth_aware_disocclusion_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nDirectSwapChainBuffers=1\nDepthAwareMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    struct FfxQueryGetVersionsLocal {
        ffxApiHeader header; uint64_t createDescType; void* device; uint64_t* outputCount; uint64_t* versionIds; const char** versionNames;
    } qv = {};
    qv.header.type = 0x00000004ULL;
    qv.createDescType = 0x00020001ULL;
    qv.device = env.dev;
    uint64_t qCnt = 0; qv.outputCount = &qCnt;
    g_api.query(nullptr, &qv.header);

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SampleDesc.Count = 1;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* sc1 = nullptr;
    if (FAILED(env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1)) || !sc1) {
        env.cleanup(); return 25;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    sc1->Release();

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {}; fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x8u; // ENABLE_DEPTH_INVERTED
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        sc4->Release(); env.cleanup(); return 25;
    }

    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_TYPELESS);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!d || !mv || !realTex || !genTex) {
        if (d) d->Release(); if (mv) mv->Release(); if (realTex) realTex->Release(); if (genTex) genTex->Release();
        g_api.destroy(&g_fgCtx, nullptr); sc4->Release(); env.cleanup(); return 25;
    }

    // Fast camera-pan parallax: near FG box (z=4.5m, vx=+96 px/frame) over moving BG (z=20m, vx=+58 px/frame).
    // At 4x G0 (t=0.25), the trailing disocclusion strip left of fgX0 has u0 hitting FG(t=0) while u1 hits BG(t=1);
    // velocity-only v1.5.6 (OFF+OFF) bleeds 100% solid red FG ghost here, whereas Depth-Aware eliminates it!
    const float fgVelX = 96.0f;
    const float bgVelX = 58.0f;
    const uint32_t fgW = 200, fgY0 = 200, fgY1 = 520;
    std::vector<float> depthCpu((size_t)W * H);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2);
    const uint16_t mvFgX = f32ToF16(-fgVelX); // FFX MV points prev - cur
    const uint16_t mvBgX = f32ToF16(-bgVelX);
    const uint16_t mvZero = f32ToF16(0.0f);

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x8u;
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<uint8_t> rgba((size_t)W * H * 4);
    bool failed = false;
    for (int f = 1; f <= 7; ++f) {
        const double fgX0 = 160.0 + double(f - 1) * (double)fgVelX;
        const double fgX1 = fgX0 + (double)fgW;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool isFg = ((double)x >= fgX0 && (double)x < fgX1 && y >= fgY0 && y < fgY1);
                depthCpu[(size_t)y * W + x] = isFg ? (0.1f / 4.5f) : (0.1f / 20.0f);
                mvCpu[((size_t)y * W + x) * 2 + 0] = isFg ? mvFgX : mvBgX;
                mvCpu[((size_t)y * W + x) * 2 + 1] = mvZero;
                size_t idx = ((size_t)y * W + x) * 4;
                if (isFg) {
                    rgba[idx + 0] = 235; rgba[idx + 1] = 20; rgba[idx + 2] = 20; rgba[idx + 3] = 255;
                } else {
                    int sx = ((int)floor((double)x - double(f) * (double)bgVelX) / 24) & 1;
                    int sy = (int)(y / 24) & 1;
                    bool stripe = (sx ^ sy) != 0;
                    rgba[idx + 0] = 20;
                    rgba[idx + 1] = stripe ? 180 : 60;
                    rgba[idx + 2] = stripe ? 220 : 140;
                    rgba[idx + 3] = 255;
                }
            }
        }
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);

        env.ca->Reset();
        env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[2] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(2, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = (f == 1);
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        if (g_api.dispatch(&g_fgCtx, &fd.header) != 0) { failed = true; break; }

        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(2, bOut);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    auto g0 = env.readbackTex(genTex, D3D12_RESOURCE_STATE_COMMON, 4);
    // At frame 7 G0 (t=0.25 -> tf=6.25), fgX0 = 160 + 5.25 * 96 = 664, fgX1 = 864.
    const uint32_t gtFgX0 = 664;
    // Check foreground interior (x=764, y=360) stays solid red (ZERO head-erasure!)
    size_t fgIdx = ((size_t)360 * W + (gtFgX0 + 100)) * 4;
    int fgR = g0[fgIdx + 0], fgG = g0[fgIdx + 1], fgB = g0[fgIdx + 2];
    bool fgSolid = (fgR > 190 && fgG < 70 && fgB < 70);
    // Measure red ghost bleed in the trailing disoccluded band left of gtFgX0 (x=654..662, y=240..480)
    int bleedPx = 0, totalBand = 0, maxBandR = 0;
    for (uint32_t y = 240; y < 480; y += 4) {
        for (uint32_t x = gtFgX0 - 10; x < gtFgX0 - 2; ++x) {
            size_t idx = ((size_t)y * W + x) * 4;
            int r = g0[idx + 0], b = g0[idx + 2];
            if (r > maxBandR) maxBandR = r;
            if (r > 120 && r > b + 40) bleedPx++;
            totalBand++;
        }
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool depthAct = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool boundZ   = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    printf("[CASE17 depth_aware_disocclusion_4x] depthAct=%d boundZ=%d fg=(%d,%d,%d) fgSolid=%d bleed=%d/%d maxBandR=%d devRem=0x%08lX\n",
           depthAct ? 1 : 0, boundZ ? 1 : 0, fgR, fgG, fgB, fgSolid ? 1 : 0, bleedPx, totalBand, maxBandR, (unsigned long)devRem);
    return (failed || FAILED(devRem) || !depthAct || !boundZ || !fgSolid || bleedPx > totalBand / 10) ? 25 : 0;
}

// =========================================================================
// CASE 18: Hogwarts Legacy deep-FIFO HUD-Fix + 8-slot ring + hitch stability (4x)
// Verifies:
//   - RING_SLOTS=8 allocates 8x2 extra ring buffers lazily
//   - presentCallback activates fused 1-dispatch HUD-FIX cleanly
//   - 55 ms game-side traversal hitch does not trigger device removal or stall
//   - Direct IAmdExtAntiLagApi fallback does NOT poison al2Tags (al2Tags=0)
// =========================================================================
static uint32_t noopPresentCb(const void*, void*) { return 0; }

static int case_hogwarts_hudfix_ring8_sync_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nHudFix=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    std::vector<uint8_t> bb((size_t)W * H * 4);
    bool presentFailed = false;
    for (int f = 1; f <= 35; ++f) {
        const uint8_t v = (uint8_t)(40 + ((f * 7) % 180));
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            bb[i * 4 + 0] = v;
            bb[i * 4 + 1] = (uint8_t)(v / 2);
            bb[i * 4 + 2] = (uint8_t)(255 - v);
            bb[i * 4 + 3] = 255;
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.presentCallback = (void*)noopPresentCb;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(f == 15 ? 55 : 10);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasRing8   = (log.find("Allocated 8x2 ring buffers lazily") != std::string::npos);
    const bool hasHudFix  = (log.find("HUD-FIX: ACTIVE") != std::string::npos);
    const bool hasLive4x  = (log.find("MFG LIVE 4x") != std::string::npos);
    const bool hasAl2Zero = (log.find("al2Tags=0)") != std::string::npos);
    printf("[CASE18 hogwarts_hudfix_ring8_sync_4x] fgCb=%d ring8=%d hudFix=%d live4x=%d al2Zero=%d devRem=0x%08lX\n",
           g_fgCbCount.load(), hasRing8 ? 1 : 0, hasHudFix ? 1 : 0, hasLive4x ? 1 : 0, hasAl2Zero ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasRing8 || !hasHudFix || !hasLive4x || !hasAl2Zero) ? 26 : 0;
}

// =========================================================================
// CASE 19: DirectProxySwapChain consecutive DOUBLE-REAL + reset=1 + Anti-Ghost/Guard/Depth 4x
// Mirrors vodka.exe Pass #8 stress pattern:
//   - DirectProxySwapChain (BufferCount=2 -> realBufs=12) with DepthAware + Halo Guard + Anti-Ghost ON
//   - Frames 10..13: 4 consecutive DOUBLE-REAL frames (drop G0 present, present only R_n)
//   - Frame 14: reset=1 with G0 + R presented (stresses resetHoldExpand + monotonic g0Stage)
//   - Frame 20: single DOUBLE-REAL immediately followed by Frame 21: reset=1
//   - Verifies zero MFG-STALL, zero device removal, bypass ACTIVE, DEPTH-AWARE ACTIVE, and MFG LIVE 4x
// =========================================================================
static int case_direct_sc_reset1_double_real_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nDirectSwapChainBuffers=1\nDepthAwareMfg=1\nFgGuardMfg=1\nAntiGhostMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    struct FfxQueryGetVersionsLocal {
        ffxApiHeader header;
        uint64_t createDescType;
        void* device;
        uint64_t* outputCount;
        uint64_t* versionIds;
        const char** versionNames;
    };
    uint64_t verCnt = 0;
    FfxQueryGetVersionsLocal qv = {};
    qv.header.type = 0x00000004ULL;
    qv.createDescType = 0x00020001ULL;
    qv.device = env.dev;
    qv.outputCount = &verCnt;
    g_api.query(nullptr, &qv.header);

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    IDXGISwapChain1* sc1 = nullptr;
    HRESULT hrSc = env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1);
    if (FAILED(hrSc) || !sc1) {
        printf("[CASE19 direct_sc_reset1_double_real_4x] CreateSwapChainForHwnd FAILED hr=0x%08lX\n", (unsigned long)hrSc);
        env.cleanup();
        return 27;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    sc1->Release();
    if (!sc4) { env.cleanup(); return 27; }

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL;
    fgD.header.pNext = &be.header;
    fgD.flags = 0x8u; // ENABLE_DEPTH_INVERTED
    fgD.displaySize = {W, H};
    fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    ffxReturnCode_t fgRc = g_api.create(&g_fgCtx, &fgD.header, nullptr);
    if (fgRc != 0 || !g_fgCtx) {
        printf("[CASE19 direct_sc_reset1_double_real_4x] FG create FAILED rc=%u\n", fgRc);
        sc4->Release(); env.cleanup();
        return 27;
    }

    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    ID3D12CommandAllocator* presCa = nullptr;
    ID3D12GraphicsCommandList* presCl = nullptr;
    env.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&presCa));
    env.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, presCa, nullptr, IID_PPV_ARGS(&presCl));
    presCl->Close();

    std::vector<uint8_t> realImg(W * H * 4);
    for (uint32_t i = 0; i < W * H; i++) { realImg[i*4+0]=96; realImg[i*4+1]=128; realImg[i*4+2]=168; realImg[i*4+3]=255; }
    env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, realImg);

    auto copyAndPresent = [&](ID3D12Resource* srcTex) -> HRESULT {
        UINT idx = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        HRESULT hrB = sc4->GetBuffer(idx, IID_PPV_ARGS(&bb));
        if (FAILED(hrB) || !bb) return hrB;
        presCa->Reset();
        presCl->Reset(presCa, nullptr);
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        presCl->ResourceBarrier(2, b1);
        presCl->CopyResource(bb, srcTex);
        D3D12_RESOURCE_BARRIER b2[2] = {};
        b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
        b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        presCl->ResourceBarrier(2, b2);
        presCl->Close();
        ID3D12CommandList* lists[1] = { presCl };
        env.cq->ExecuteCommandLists(1, lists);
        env.waitQueue(env.cq);
        bb->Release();
        return sc4->Present(0, DXGI_PRESENT_ALLOW_TEARING);
    };

    bool failed = false;
    for (int f = 1; f <= 30; ++f) {
        const bool isReset = (f == 1 || f == 14 || f == 21);
        const bool dropG0  = (f >= 10 && f <= 13) || (f == 20);
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = sc4;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.flags = 0x8u;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, isReset);

        env.ca->Reset();
        env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[2] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(2, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = isReset;
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        ffxReturnCode_t dRc = g_api.dispatch(&g_fgCtx, &fd.header);

        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(2, bOut);
        env.cl->Close();
        ID3D12CommandList* dLists[1] = { env.cl };
        env.cq->ExecuteCommandLists(1, dLists);
        env.waitQueue(env.cq);
        if (dRc != 0) { printf("  [FAIL] ffxDispatch FG frame %d rc=%u\n", f, dRc); failed = true; break; }

        if (!dropG0) {
            if (FAILED(copyAndPresent(genTex))) { printf("  [FAIL] G0 Present frame %d\n", f); failed = true; break; }
        }
        if (FAILED(copyAndPresent(realTex))) { printf("  [FAIL] R_n Present frame %d\n", f); failed = true; break; }
        Sleep(10);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    presCl->Release(); presCa->Release();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasProxySc  = (log.find("Attached DirectProxySwapChain=") != std::string::npos);
    const bool hasBypass   = (log.find("Direct presCl HIGH-priority queue bypass ACTIVE") != std::string::npos);
    const bool hasDepthAct = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool hasLive4x   = (log.find("MFG LIVE 4x") != std::string::npos);
    const bool hasStall    = (log.find("MFG-STALL") != std::string::npos);
    printf("[CASE19 direct_sc_reset1_double_real_4x] proxySc=%d bypass=%d depthAct=%d live4x=%d stall=%d devRem=0x%08lX\n",
           hasProxySc ? 1 : 0, hasBypass ? 1 : 0, hasDepthAct ? 1 : 0, hasLive4x ? 1 : 0, hasStall ? 1 : 0, (unsigned long)devRem);
    return (failed || FAILED(devRem) || !hasProxySc || !hasBypass || !hasDepthAct || !hasLive4x || hasStall) ? 27 : 0;
}

// =========================================================================
// CASE 20: 3X + Manual 144Hz VRR Cap (Issue #3 Pragmata RX 9060 XT repro)
//   - FFX-SwapChain 3X + AutoVrrCap=0 ManualVrrHz=144 + HUDLess=YES + Async=OFF
//   - Fast game frames (~4ms) throttled by VRR cap (vrrWait ~17ms, rem ~14.3ms)
//   - Verifies ZERO false-positive inverted G0/R phase self-heal spam loop!
// =========================================================================
static int case_3x_vrr_cap_no_inverted_phase_loop() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=0\nManualVrrHz=144\nAntiGhostMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* validHud = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::vector<uint8_t> hudPx(W * H * 4, 140);
    env.uploadRgba8(validHud, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, hudPx);
    std::vector<uint8_t> bb(W * H * 4, 150);
    bool presentFailed = false;
    for (int f = 1; f <= 45; f++) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(validHud, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(4);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    validHud->Release();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool hasLive3x = (log.find("MFG LIVE 3x") != std::string::npos);
    int invCount = 0;
    size_t pos = 0;
    while ((pos = log.find("Detected inverted G0/R phase", pos)) != std::string::npos) {
        ++invCount;
        pos += 28;
    }
    printf("[CASE20 3x_vrr_cap_no_inverted_phase_loop] fgCallbacks=%d live3x=%d invCount=%d devRem=0x%08lX\n",
           g_fgCbCount.load(), hasLive3x ? 1 : 0, invCount, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasLive3x || invCount > 1) ? 28 : 0;
}

// =========================================================================
// CASE 21: Direct-SC FG=ON -> FG=OFF (menu pause) -> FG=ON Resume (Vodka 0.9.0 repro)
//   - DirectProxySwapChain with 3 back buffers, 3X MFG active
//   - Transition to FG=OFF while asyncQueue has pending jobs (>500ms no dispatch)
//   - Verifies ZERO 500ms pauseAndDrainAsyncPacer livelock on FG=OFF presents and clean FG=ON resume!
// =========================================================================
static int case_direct_sc_fgoff_pause_no_500ms_stall() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nDirectSwapChainBuffers=1\nHudFix=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    struct FfxQueryGetVersionsLocal {
        ffxQueryDescHeader header;
        uint64_t createDescType;
        void* device;
        uint64_t* outputCount;
        uint64_t* versionIds;
        const char** versionNames;
    };
    uint64_t verCnt = 0;
    FfxQueryGetVersionsLocal qv = {};
    qv.header.type = 0x00000004ULL;
    qv.createDescType = 0x00020001ULL;
    qv.device = env.dev;
    qv.outputCount = &verCnt;
    g_api.query(nullptr, &qv.header);

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    IDXGISwapChain1* sc1 = nullptr;
    if (FAILED(env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1)) || !sc1) {
        env.cleanup(); return 29;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    sc1->Release();
    if (!sc4) { env.cleanup(); return 29; }

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL;
    fgD.header.pNext = &be.header;
    fgD.flags = (1u << 3);
    fgD.displaySize = {W, H};
    fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        sc4->Release(); env.cleanup(); return 29;
    }

    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    ID3D12CommandAllocator* presCa = nullptr;
    ID3D12GraphicsCommandList* presCl = nullptr;
    env.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&presCa));
    env.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, presCa, nullptr, IID_PPV_ARGS(&presCl));
    presCl->Close();

    std::vector<uint8_t> realImg(W * H * 4, 140);
    env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, realImg);

    LARGE_INTEGER qf{}; QueryPerformanceFrequency(&qf);
    auto copyAndPresentTimed = [&](ID3D12Resource* srcTex, double& outPresMs) -> HRESULT {
        UINT idx = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        HRESULT hrB = sc4->GetBuffer(idx, IID_PPV_ARGS(&bb));
        if (FAILED(hrB) || !bb) return hrB;
        presCa->Reset();
        presCl->Reset(presCa, nullptr);
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        presCl->ResourceBarrier(2, b1);
        presCl->CopyResource(bb, srcTex);
        D3D12_RESOURCE_BARRIER b2[2] = {};
        b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
        b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        presCl->ResourceBarrier(2, b2);
        presCl->Close();
        ID3D12CommandList* lists[1] = { presCl };
        env.cq->ExecuteCommandLists(1, lists);
        env.waitQueue(env.cq);
        bb->Release();
        LARGE_INTEGER t0{}, t1{};
        QueryPerformanceCounter(&t0);
        HRESULT hrP = sc4->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        QueryPerformanceCounter(&t1);
        outPresMs = (qf.QuadPart > 0) ? (1000.0 * double(t1.QuadPart - t0.QuadPart) / double(qf.QuadPart)) : 0.0;
        return hrP;
    };

    auto runFgFrame = [&](int f, bool isReset, int sleepMs, double& maxPMs) -> bool {
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = sc4;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.flags = (1u << 3);
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);

        dispatchPrep(env, f, W, H, d, mv, W, H, isReset);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[2] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(2, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = isReset;
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        ffxReturnCode_t dRc = g_api.dispatch(&g_fgCtx, &fd.header);

        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(2, bOut);
        env.cl->Close();
        ID3D12CommandList* l[1] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
        if (dRc != 0) return false;
        double pm0 = 0.0, pm1 = 0.0;
        if (FAILED(copyAndPresentTimed(genTex, pm0))) return false;
        if (FAILED(copyAndPresentTimed(realTex, pm1))) return false;
        if (pm0 > maxPMs) maxPMs = pm0;
        if (pm1 > maxPMs) maxPMs = pm1;
        if (sleepMs > 0) Sleep(sleepMs);
        return true;
    };

    bool failed = false;
    double maxOnMs = 0.0, maxOffMs = 0.0, maxResumeMs = 0.0;
    // Phase 1: 14 frames FG=ON (3X) with sudden speedup (22ms -> 12ms)
    for (int f = 1; f <= 14; ++f) {
        if (!runFgFrame(f, f == 1, (f <= 8) ? 22 : 12, maxOnMs)) { failed = true; break; }
    }
    // Phase 2: Simulate entering pause menu (disable FG + >550ms without dispatch so fgActive flips false with pending jobs)
    if (!failed) {
        FfxConfigureFG cfgOff = {};
        cfgOff.header.type = 0x00020002ULL;
        cfgOff.swapChain = sc4;
        cfgOff.frameGenerationEnabled = false;
        cfgOff.flags = (1u << 3);
        cfgOff.frameID = 15;
        g_api.config(&g_fgCtx, &cfgOff.header);
        for (int p = 0; p < 8; ++p) {
            double pm = 0.0;
            if (FAILED(copyAndPresentTimed(realTex, pm))) { failed = true; break; }
            if (pm > maxOffMs) maxOffMs = pm;
            Sleep(10);
        }
    }
    // Phase 3: Resume FG=ON (3X) for 10 frames
    if (!failed) {
        for (int f = 16; f <= 25; ++f) {
            if (!runFgFrame(f, f == 16, 16, maxResumeMs)) { failed = true; break; }
        }
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    presCl->Release(); presCa->Release();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasProxySc = (log.find("Attached DirectProxySwapChain=") != std::string::npos);
    const bool hasLive3x  = (log.find("MFG LIVE 3x") != std::string::npos);
    printf("[CASE21 direct_sc_fgoff_pause_no_500ms_stall] proxySc=%d live3x=%d maxOn=%.1fms maxOff=%.1fms maxResume=%.1fms devRem=0x%08lX\n",
           hasProxySc ? 1 : 0, hasLive3x ? 1 : 0, maxOnMs, maxOffMs, maxResumeMs, (unsigned long)devRem);
    return (failed || FAILED(devRem) || !hasProxySc || !hasLive3x || maxOffMs >= 150.0 || maxResumeMs >= 150.0) ? 29 : 0;
}

// =========================================================================
// CASE 22: FFX-SC Async=OFF + No-HUDLess + All Guards + 6X Pacing (Issue #2 DS2.exe RX 9060 XT repro)
//   - FFX-SwapChain 6X + AutoVrrCap=2 (UNCAPPED) + DisableHudless=1 + HudFix=0
//   - DepthAwareMfg=1 + FgGuardMfg=1 + AntiGhostMfg=1 + Async=OFF (~17ms base frame)
//   - Verifies clean 6X pacing with late-G0 deadline tightening, ZERO stalls & ZERO inverted-phase loops!
// =========================================================================
static int case_ffx_sc_async_off_6x_no_g2r_clump() {
    writeIni("[Settings]\nFrameGenMode=6\nAutoVrrCap=2\nDisableHudless=1\nHudFix=0\nDepthAwareMfg=1\nFgGuardMfg=1\nAntiGhostMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    std::vector<uint8_t> bb(W * H * 4, 145);
    bool presentFailed = false;
    for (int f = 1; f <= 35; f++) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(14);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool hasLive6x = (log.find("MFG LIVE 6x") != std::string::npos);
    const bool hasStall  = (log.find("MFG-STALL") != std::string::npos);
    const bool hasInv    = (log.find("Detected inverted G0/R phase") != std::string::npos);
    printf("[CASE22 ffx_sc_async_off_6x_no_g2r_clump] fgCallbacks=%d live6x=%d stall=%d inv=%d devRem=0x%08lX\n",
           g_fgCbCount.load(), hasLive6x ? 1 : 0, hasStall ? 1 : 0, hasInv ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasLive6x || hasStall || hasInv) ? 30 : 0;
}

// =========================================================================
// CASE 23: FFX-SC Async=OFF + High-FPS 3X (~90 Base FPS, rem < 8ms) + FG OFF->ON Toggle (Issue #3 Pragmata RX 9060 XT)
//   - Verifies that 3X at ~90 Base FPS (rem = 7.0-7.9ms < 8.0ms) with Async=OFF + HUDLess=YES + FIFO depth=2
//     never gets stuck in an inverted-phase loop or false-positive suppression after mode/menu transitions.
// =========================================================================
static int case_3x_high_fps_async_off_fifo2_phase() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nAntiGhostMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R10G10B10A2_UNORM, FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudless = env.mkTex(W, H, DXGI_FORMAT_R10G10B10A2_UNORM);
    std::vector<uint32_t> fill10(W * H, (512u) | (512u << 10) | (512u << 20) | (3u << 30));
    env.uploadBytes(hudless, W, H, 4, D3D12_RESOURCE_STATE_COMMON, fill10.data());

    bool presentFailed = false;
    auto runFrame = [&](int f, bool fgOn, bool reset) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadBytes(curBB, W, H, 4, D3D12_RESOURCE_STATE_PRESENT, fill10.data()); curBB->Release(); }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = fgOn ? (void*)commonFgCb : nullptr;
        cfg.frameGenerationEnabled = fgOn;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudless, W, H, FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM, 0, FFX_API_RESOURCE_STATE_COMMON);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        if (fgOn) dispatchPrep(env, f, W, H, d, mv, W, H, reset);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) presentFailed = true;
        Sleep(9); // ~90-100 Base FPS (rem ~ 6.7-7.4 ms < 8.0 ms in 3X!)
    };

    for (int f = 1; f <= 25 && !presentFailed; f++) runFrame(f, true, f == 1);
    for (int f = 26; f <= 30 && !presentFailed; f++) runFrame(f, false, false);
    for (int f = 31; f <= 60 && !presentFailed; f++) runFrame(f, true, f == 31);

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hudless->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool hasLive3x   = (log.find("MFG LIVE 3x") != std::string::npos);
    const size_t invCnt    = countSubstr(log, "Detected inverted G0/R phase");
    const size_t suppCnt   = countSubstr(log, "Suppressed false-positive inverted-phase loop");
    const size_t stallCnt  = countSubstr(log, "MFG-STALL");
    printf("[CASE23 3x_high_fps_async_off_fifo2_phase] fgCallbacks=%d live3x=%d inv=%zu supp=%zu stalls=%zu devRem=0x%08lX\n",
           g_fgCbCount.load(), hasLive3x ? 1 : 0, invCnt, suppCnt, stallCnt, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasLive3x || invCnt > 1 || suppCnt > 0 || stallCnt > 0) ? 31 : 0;
}

// =========================================================================
// CASE 24: Cyberpunk 2077 2X No-HUDLess + Async=ON Pacing & Shadow Edge (Issue #7 RX 9060 XT)
//   - Exercises 2X PSO_T50_CUSTOM (fixed v3d sign in detectNoHudlessPin / applyNoHudlessUiFix)
//     and 2X GPU-phase alignment (ema2xG0LateMs) under moving high-contrast shadow/ground frames.
// =========================================================================
static int case_cp2077_2x_nohudless_shadow_pacing() {
    writeIni("[Settings]\nFrameGenMode=2\nAutoVrrCap=2\nDisableHudless=1\nAntiGhostMfg=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);

    std::vector<uint8_t> frameImg(W * H * 4);
    bool presentFailed = false;
    for (int f = 1; f <= 60 && !presentFailed; f++) {
        // Bright concrete background + moving dark shadow rectangle (high-contrast shadow edge)
        const uint32_t sx0 = 320u + (uint32_t)((f * 6) % 240);
        const uint32_t sx1 = sx0 + 180u;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool inShadow = (y >= 220u && y <= 500u && x >= sx0 && x <= sx1);
                const uint8_t v = inShadow ? 28u : 220u;
                const size_t idx = ((size_t)y * W + x) * 4u;
                frameImg[idx + 0] = v; frameImg[idx + 1] = v; frameImg[idx + 2] = v; frameImg[idx + 3] = 255u;
            }
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, frameImg); curBB->Release(); }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) presentFailed = true;
        Sleep(11); // ~80-90 Base FPS
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool hasPacer  = (log.find("Uniform 1/N AMD pacer hook ACTIVE") != std::string::npos);
    const bool hasFmByp  = (log.find("FlipMeter3x+Bypass=OK") != std::string::npos);
    const size_t stallCnt = countSubstr(log, "MFG-STALL");
    printf("[CASE24 cp2077_2x_nohudless_shadow_pacing] fgCallbacks=%d pacer=%d fmBypass=%d stalls=%zu devRem=0x%08lX\n",
           g_fgCbCount.load(), hasPacer ? 1 : 0, hasFmByp ? 1 : 0, stallCnt, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasPacer || !hasFmByp || stallCnt > 0) ? 32 : 0;
}

// =========================================================================
// CASE 25: Issue #7 (RX 9060 XT) Cast-Shadow Pixel Fidelity (2x PSO_T50_CUSTOM & 3x PSO_NOHUD_POST)
//   - Bright sunlit concrete (RGB 223,210,191) moving fast at +20 px/frame (ground G-buffer MV=-20)
//     with a screen-anchored slowly-swaying dark cast shadow (RGB 51,70,85, +2 px/frame).
//   - Verifies zero 8x4 blocky dark shadow stamps on bright concrete and zero bright concrete holes
//     punched inside the dark shadow interior in BOTH 2x (PSO_T50_CUSTOM) and 3x (pass190_nohud_post).
// =========================================================================
static int runShadowReadbackPass(int mult, int& outConcreteDarkPx, int& outConcreteTot, int& outShadowBrightPx, int& outShadowTot, HRESULT& outDevRem) {
    char iniBuf[128];
    snprintf(iniBuf, sizeof(iniBuf), "[Settings]\nFrameGenMode=%d\nAutoVrrCap=2\nDisableHudless=1\nDepthAwareMfg=0\nFgGuardMfg=0\nAntiGhostMfg=0\n", mult);
    writeIni(iniBuf);
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    IDXGISwapChain1* sc1 = nullptr; IDXGISwapChain4* sc4 = nullptr;
    if (FAILED(env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1)) || !sc1) {
        env.cleanup(); return 98;
    }
    sc1->QueryInterface(IID_PPV_ARGS(&sc4)); sc1->Release();

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x8u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    g_fgCtx = nullptr;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) { sc4->Release(); env.cleanup(); return 97; }

    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!d || !mv || !realTex || !genTex) {
        if (d) d->Release(); if (mv) mv->Release(); if (realTex) realTex->Release(); if (genTex) genTex->Release();
        g_api.destroy(&g_fgCtx, nullptr); sc4->Release(); env.cleanup(); return 96;
    }

    const float groundVelX = 20.0f;
    const uint16_t mvGroundX = f32ToF16(-groundVelX);
    const uint16_t mvZero    = f32ToF16(0.0f);
    std::vector<float> depthCpu((size_t)W * H, 0.1f / 12.0f);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2);
    for (size_t i = 0; i < (size_t)W * H; ++i) {
        mvCpu[i * 2 + 0] = mvGroundX;
        mvCpu[i * 2 + 1] = mvZero;
    }

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x8u;
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<uint8_t> rgba((size_t)W * H * 4);
    bool failed = false;
    const uint32_t shW = 220u, shY0 = 200u, shY1 = 520u;
    for (int f = 1; f <= 7; ++f) {
        const uint32_t shX0 = 520u + (uint32_t)((f - 1) * 2);
        const uint32_t shX1 = shX0 + shW;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool inSh = (y >= shY0 && y < shY1 && x >= shX0 && x < shX1);
                const int tileX = ((int)x - (int)(f * (int)groundVelX)) % 96;
                const bool seam = (tileX == 0 || tileX == 1 || (y % 96u) == 0u);
                size_t idx = ((size_t)y * W + x) * 4u;
                if (inSh) {
                    rgba[idx + 0] = 51u; rgba[idx + 1] = 70u; rgba[idx + 2] = 85u; rgba[idx + 3] = 255u;
                } else if (seam) {
                    rgba[idx + 0] = 185u; rgba[idx + 1] = 175u; rgba[idx + 2] = 160u; rgba[idx + 3] = 255u;
                } else {
                    rgba[idx + 0] = 223u; rgba[idx + 1] = 210u; rgba[idx + 2] = 191u; rgba[idx + 3] = 255u;
                }
            }
        }
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);

        env.ca->Reset();
        env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[2] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(2, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = (f == 1);
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        if (g_api.dispatch(&g_fgCtx, &fd.header) != 0) { failed = true; break; }

        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(2, bOut);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    auto g0 = env.readbackTex(genTex, D3D12_RESOURCE_STATE_COMMON, 4);
    // At frame 7 (shX0 moves 530 -> 532, shX1 moves 750 -> 752):
    // Measure dark blocky artifacts in bright concrete outside both edges (x=500..524 and x=758..782)
    // and bright concrete holes inside shadow interior (x=545..735).
    outConcreteDarkPx = 0; outConcreteTot = 0;
    outShadowBrightPx = 0; outShadowTot   = 0;
    for (uint32_t y = 240; y < 480; y += 2) {
        for (uint32_t x = 500; x <= 524; ++x) {
            size_t idx = ((size_t)y * W + x) * 4u;
            int lum = (g0[idx + 0] * 3 + g0[idx + 1] * 6 + g0[idx + 2]) / 10;
            if (lum < 140) outConcreteDarkPx++;
            outConcreteTot++;
        }
        for (uint32_t x = 758; x <= 782; ++x) {
            size_t idx = ((size_t)y * W + x) * 4u;
            int lum = (g0[idx + 0] * 3 + g0[idx + 1] * 6 + g0[idx + 2]) / 10;
            if (lum < 140) outConcreteDarkPx++;
            outConcreteTot++;
        }
        for (uint32_t x = 545; x <= 735; x += 2) {
            size_t idx = ((size_t)y * W + x) * 4u;
            int lum = (g0[idx + 0] * 3 + g0[idx + 1] * 6 + g0[idx + 2]) / 10;
            if (lum > 140) outShadowBrightPx++;
            outShadowTot++;
        }
    }

    outDevRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();
    return failed ? 1 : 0;
}

static int case_cp2077_nohudless_shadow_2x_fidelity() {
    int cDark2 = 0, cTot2 = 0, sBright2 = 0, sTot2 = 0; HRESULT dr2 = S_OK;
    int rc2 = runShadowReadbackPass(2, cDark2, cTot2, sBright2, sTot2, dr2);
    printf("[CASE25 cp2077_nohudless_shadow_2x_fidelity] 2x(darkOnConcrete=%d/%d brightInShadow=%d/%d dr=0x%08lX)\n",
           cDark2, cTot2, sBright2, sTot2, (unsigned long)dr2);
    const bool ok2 = (rc2 == 0 && SUCCEEDED(dr2) && cTot2 > 0 && sTot2 > 0 && cDark2 <= cTot2 / 25 && sBright2 <= sTot2 / 25);
    return ok2 ? 0 : 33;
}

// =========================================================================
// CASE 26: Issue #7 (RX 9060 XT) Cast-Shadow Pixel Fidelity (3x pass190_multi + pass190_nohud_post)
// =========================================================================
static int case_cp2077_nohudless_shadow_3x_fidelity() {
    int cDark3 = 0, cTot3 = 0, sBright3 = 0, sTot3 = 0; HRESULT dr3 = S_OK;
    int rc3 = runShadowReadbackPass(3, cDark3, cTot3, sBright3, sTot3, dr3);
    printf("[CASE26 cp2077_nohudless_shadow_3x_fidelity] 3x(darkOnConcrete=%d/%d brightInShadow=%d/%d dr=0x%08lX)\n",
           cDark3, cTot3, sBright3, sTot3, (unsigned long)dr3);
    const bool ok3 = (rc3 == 0 && SUCCEEDED(dr3) && cTot3 > 0 && sTot3 > 0 && cDark3 <= cTot3 / 25 && sBright3 <= sTot3 / 25);
    return ok3 ? 0 : 34;
}

// =========================================================================
// CASE 27: Issue #8 (RX 6900 XT RDNA 2 FAST + Async Depth frameID sync + 4x disocclusion)
// Mirrors Ratchet & Clank: Rift Apart (HUDLess=YES, RDNA2 FAST 75%, Depth=ON, HaloGuard=ON, AntiGhost=ON):
//   - Dark foreground character/boot (z=3.0m, vx=+72 px/frame) moving over bright floor (z=18m, vx=-18 px/frame)
//   - Simulates Async=ON 1-frame-ahead PREPARE(f+1) BEFORE FG(f) runs: verifies 8-slot depth ring matches exact
//     frameID (f-1, f) instead of binding 1-frame-ahead (f, f+1) depth!
//   - Verifies trailing disoccluded bright floor behind the dark boot at 4x G0 (t=0.25) has zero dark
//     disocclusion fragments (nearConfS0/F0 prevents photoBias/agBias/occ from flipping disoccluded floor to FG!)
// =========================================================================
static int case_rdna2_fast_async_depth_disocclusion_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nDirectSwapChainBuffers=1\nForceRDNA2=1\nRDNA2Int8=3\nDepthAwareMfg=1\nFgGuardMfg=1\nAntiGhostMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    struct FfxQueryGetVersionsLocal {
        ffxApiHeader header; uint64_t createDescType; void* device; uint64_t* outputCount; uint64_t* versionIds; const char** versionNames;
    } qv = {};
    qv.header.type = 0x00000004ULL;
    qv.createDescType = 0x00020001ULL;
    qv.device = env.dev;
    uint64_t qCnt = 0; qv.outputCount = &qCnt;
    g_api.query(nullptr, &qv.header);

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SampleDesc.Count = 1;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* sc1 = nullptr;
    if (FAILED(env.fac->CreateSwapChainForHwnd(env.cq, env.hwnd, &sd, nullptr, nullptr, &sc1)) || !sc1) {
        env.cleanup(); return 35;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    sc1->Release();

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    FfxCreateFG fgD = {}; fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x8u; // ENABLE_DEPTH_INVERTED
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        sc4->Release(); env.cleanup(); return 35;
    }

    ID3D12Resource* d          = env.mkTex(W, H, DXGI_FORMAT_R32_TYPELESS);
    ID3D12Resource* mv         = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* realTex    = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* hudlessTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* genTex     = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!d || !mv || !realTex || !hudlessTex || !genTex) {
        if (d) d->Release(); if (mv) mv->Release(); if (realTex) realTex->Release();
        if (hudlessTex) hudlessTex->Release(); if (genTex) genTex->Release();
        g_api.destroy(&g_fgCtx, nullptr); sc4->Release(); env.cleanup(); return 35;
    }

    const float fgVelX = 72.0f;
    const float bgVelX = -18.0f;
    const uint32_t fgW = 140, fgY0 = 220, fgY1 = 500;
    const uint16_t mvFgX = f32ToF16(-fgVelX);
    const uint16_t mvBgX = f32ToF16(-bgVelX);
    const uint16_t mvZero = f32ToF16(0.0f);

    auto fillFrame = [&](int f, std::vector<float>& depthCpu, std::vector<uint16_t>& mvCpu, std::vector<uint8_t>& rgba) {
        depthCpu.resize((size_t)W * H);
        mvCpu.resize((size_t)W * H * 2);
        rgba.resize((size_t)W * H * 4);
        const double fgX0 = 220.0 + double(f - 1) * (double)fgVelX;
        const double fgX1 = fgX0 + (double)fgW;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool isFg = ((double)x >= fgX0 && (double)x < fgX1 && y >= fgY0 && y < fgY1);
                depthCpu[(size_t)y * W + x] = isFg ? (0.1f / 3.0f) : (0.1f / 18.0f);
                mvCpu[((size_t)y * W + x) * 2 + 0] = isFg ? mvFgX : mvBgX;
                mvCpu[((size_t)y * W + x) * 2 + 1] = mvZero;
                size_t idx = ((size_t)y * W + x) * 4;
                if (isFg) {
                    rgba[idx + 0] = 35; rgba[idx + 1] = 28; rgba[idx + 2] = 24; rgba[idx + 3] = 255; // dark brown boot
                } else {
                    int gx = ((int)floor((double)x - double(f) * (double)bgVelX) / 32) & 1;
                    int gy = (int)(y / 32) & 1;
                    uint8_t base = ((gx ^ gy) != 0) ? 236 : 214; // bright floor tiles
                    rgba[idx + 0] = base; rgba[idx + 1] = (uint8_t)(base - 4); rgba[idx + 2] = (uint8_t)(base - 12); rgba[idx + 3] = 255;
                }
            }
        }
    };

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x8u;
    cfg.HUDLessColor = mkRes(hudlessTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<float> depthCpu, depthAhead;
    std::vector<uint16_t> mvCpu, mvAhead;
    std::vector<uint8_t> rgba, rgbaAhead;
    bool failed = false;

    // Pre-prepare frame 1 first, then for each f = 1..7 simulate Async=ON by calling PREPARE(f+1)
    // BEFORE dispatching FG(f) (testing that depthRing matches exact frameID f instead of f+1!).
    fillFrame(1, depthCpu, mvCpu, rgba);
    env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
    env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
    dispatchPrep(env, 1ULL, W, H, d, mv, W, H, true);

    for (int f = 1; f <= 7; ++f) {
        fillFrame(f, depthCpu, mvCpu, rgba);
        env.uploadRgba8(realTex,    W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        env.uploadRgba8(hudlessTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        // Simulate Async=ON game thread preparing frame f+1 ahead of async FG(f) dispatch!
        fillFrame(f + 1, depthAhead, mvAhead, rgbaAhead);
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthAhead.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvAhead.data());
        dispatchPrep(env, (uint64_t)(f + 1), W, H, d, mv, W, H, false);

        env.ca->Reset();
        env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER bIn[3] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {hudlessTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[2].Transition = {genTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(3, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(realTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(genTex,  W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1;
        fd.reset = (f == 1);
        fd.backbufferTransferFunction = 0;
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, (int)W, (int)H};
        fd.frameID = (uint64_t)f;
        if (g_api.dispatch(&g_fgCtx, &fd.header) != 0) { failed = true; break; }

        D3D12_RESOURCE_BARRIER bOut[3] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {realTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {hudlessTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[2].Transition = {genTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(3, bOut);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    auto g0 = env.readbackTex(genTex, D3D12_RESOURCE_STATE_COMMON, 4);
    // At frame 7 G0 (t=0.25 -> tf=6.25), fgX0 = 220 + 5.25 * 72 = 598, fgX1 = 738.
    // Frame 6 boot was [580, 720]; Frame 7 boot is [652, 792].
    // Check foreground interior stays dark brown AND trailing disoccluded bright floor left of x=594
    // (x=564..592, y=260..460 — exactly where Frame 6's boot edge was!) stays clean bright floor!
    const uint32_t gtFgX0 = 598;
    size_t fgIdx = ((size_t)360 * W + (gtFgX0 + 70)) * 4;
    int fgLum = (g0[fgIdx + 0] * 3 + g0[fgIdx + 1] * 6 + g0[fgIdx + 2]) / 10;
    bool fgSolid = (fgLum < 80);
    int darkGhostPx = 0, totalBand = 0, minBandLum = 255;
    for (uint32_t y = 260; y < 460; y += 2) {
        for (uint32_t x = gtFgX0 - 34; x <= gtFgX0 - 6; ++x) {
            size_t idx = ((size_t)y * W + x) * 4;
            int lum = (g0[idx + 0] * 3 + g0[idx + 1] * 6 + g0[idx + 2]) / 10;
            if (lum < minBandLum) minBandLum = lum;
            if (lum < 150) darkGhostPx++;
            totalBand++;
        }
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); hudlessTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool r2Fast   = (log.find("RDNA2 FAST") != std::string::npos);
    const bool depthAct = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool boundZ   = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    const bool cleanDm4 = (log.find("pass190_clean_dm4") != std::string::npos);
    printf("[CASE27 rdna2_fast_async_depth_disocclusion_4x] r2Fast=%d depthAct=%d boundZ=%d cleanDm4=%d fgLum=%d fgSolid=%d darkGhost=%d/%d minLum=%d devRem=0x%08lX\n",
           r2Fast ? 1 : 0, depthAct ? 1 : 0, boundZ ? 1 : 0, cleanDm4 ? 1 : 0,
           fgLum, fgSolid ? 1 : 0, darkGhostPx, totalBand, minBandLum, (unsigned long)devRem);
    return (failed || FAILED(devRem) || !r2Fast || !depthAct || !boundZ || !cleanDm4 || !fgSolid || darkGhostPx > totalBand / 20) ? 35 : 0;
}

// =========================================================================
// CASE 28: Persistent Static Exact-Zero HUDLess (maxFlow=0.0020, Cyberpunk 2077 native FSR4)
// Verifies AUTO-HUDLESS-GUARD detaches broken all-black HUDLess after seq>=210 even when the camera
// is completely stationary (mv=0, maxFlow<=0.0032), while CASE 6 still protects <=165-frame loading screens!
// =========================================================================
static int case_static_exact_zero_hudless_autodetach_4x() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nDisableHudless=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* blackHud = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    std::vector<uint8_t> zeros(W * H * 4, 0);
    std::vector<uint8_t> sceneImg(W * H * 4);
    for (uint32_t i = 0; i < W * H; ++i) {
        sceneImg[i*4+0] = 120; sceneImg[i*4+1] = 150; sceneImg[i*4+2] = 110; sceneImg[i*4+3] = 255;
    }
    env.uploadRgba8(blackHud, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, zeros);

    bool presentFailed = false;
    for (int f = 1; f <= 350; ++f) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, sceneImg);
            curBB->Release();
        }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.HUDLessColor = mkRes(blackHud, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(2);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    blackHud->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool detached  = (log.find("AUTO-HUDLESS-GUARD: Detached broken static exact-zero HUDLess") != std::string::npos);
    const bool hudlessNo = (log.find("HUDLess=NO") != std::string::npos);
    printf("[CASE28 static_exact_zero_hudless_autodetach_4x] detached=%d hudlessNo=%d devRem=0x%08lX\n",
           detached ? 1 : 0, hudlessNo ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || !detached || !hudlessNo) ? 36 : 0;
}

static int runSubprocess(const char* exePath, const char* caseName) {
    std::string cmd = std::string("\"") + exePath + "\" --case " + caseName;
    STARTUPINFOA si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back('\0');
    printf("\n==================== RUNNING: %s ====================\n", caseName);
    if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        printf("  [SPAWN FAIL] err=%lu\n", GetLastError());
        return -1;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 45000);
    DWORD code = 0xDEAD;
    if (w == WAIT_TIMEOUT) {
        printf("  [TIMEOUT 45s -> HANG/DEADLOCK!]\n");
        TerminateProcess(pi.hProcess, 0xDEAD);
    } else {
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    printf("-------------------- FINISHED: %s | exit=%ld (0x%08lX) --------------------\n",
           caseName, (long)(int32_t)code, (unsigned long)code);
    return (int)code;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc >= 3 && strcmp(argv[1], "--case") == 0) {
        const char* c = argv[2];
        if (strcmp(c, "prepare_exhaust") == 0)         return case_prepare_exhaust();
        if (strcmp(c, "readonly_desc") == 0)           return case_readonly_desc();
        if (strcmp(c, "resize1_zero") == 0)            return case_resize1_zero();
        if (strcmp(c, "format_switch_hdr") == 0)       return case_format_switch_hdr();
        if (strcmp(c, "camera_cut_reset_hud") == 0)    return case_camera_cut_reset_hud();
        if (strcmp(c, "black_loading_autohudless") == 0) return case_black_loading_autohudless();
        if (strcmp(c, "scrgb_transposed_and_nan") == 0) return case_scrgb_transposed_and_nan();
        if (strcmp(c, "drs_every_frame") == 0)         return case_drs_every_frame();
        if (strcmp(c, "odd_ultrawide_above4k") == 0)   return case_odd_ultrawide_above4k();
        if (strcmp(c, "async_pnext_multictx") == 0)    return case_async_pnext_multictx();
        if (strcmp(c, "overlay_10bit_and_tele_nan") == 0) return case_overlay_10bit_and_tele_nan();
        if (strcmp(c, "rdna2_fast_hotswap_reset_1440p") == 0) return case_rdna2_fast_hotswap_reset_1440p();
        if (strcmp(c, "rdna2_1080p_50pct_fallback") == 0)     return case_rdna2_1080p_50pct_fallback();
        if (strcmp(c, "cp2077_async_broken_hudless_6x") == 0) return case_cp2077_async_broken_hudless_6x();
        if (strcmp(c, "got_hudless_6x_pacing") == 0)          return case_got_hudless_6x_pacing();
        if (strcmp(c, "standalone_direct_sc_larp_4x") == 0)   return case_standalone_direct_sc_larp_4x();
        if (strcmp(c, "depth_aware_disocclusion_4x") == 0)    return case_depth_aware_disocclusion_4x();
        if (strcmp(c, "hogwarts_hudfix_ring8_sync_4x") == 0)  return case_hogwarts_hudfix_ring8_sync_4x();
        if (strcmp(c, "direct_sc_reset1_double_real_4x") == 0) return case_direct_sc_reset1_double_real_4x();
        if (strcmp(c, "3x_vrr_cap_no_inverted_phase_loop") == 0) return case_3x_vrr_cap_no_inverted_phase_loop();
        if (strcmp(c, "direct_sc_fgoff_pause_no_500ms_stall") == 0) return case_direct_sc_fgoff_pause_no_500ms_stall();
        if (strcmp(c, "ffx_sc_async_off_6x_no_g2r_clump") == 0) return case_ffx_sc_async_off_6x_no_g2r_clump();
        if (strcmp(c, "3x_high_fps_async_off_fifo2_phase") == 0) return case_3x_high_fps_async_off_fifo2_phase();
        if (strcmp(c, "cp2077_2x_nohudless_shadow_pacing") == 0) return case_cp2077_2x_nohudless_shadow_pacing();
        if (strcmp(c, "cp2077_nohudless_shadow_2x_fidelity") == 0) return case_cp2077_nohudless_shadow_2x_fidelity();
        if (strcmp(c, "cp2077_nohudless_shadow_3x_fidelity") == 0) return case_cp2077_nohudless_shadow_3x_fidelity();
        if (strcmp(c, "rdna2_fast_async_depth_disocclusion_4x") == 0) return case_rdna2_fast_async_depth_disocclusion_4x();
        if (strcmp(c, "static_exact_zero_hudless_autodetach_4x") == 0) return case_static_exact_zero_hudless_autodetach_4x();
        fprintf(stderr, "Unknown case: %s\n", c);
        return 97;
    }

    char selfPath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, selfPath, MAX_PATH);
    const char* allCases[] = {
        "prepare_exhaust",
        "readonly_desc",
        "resize1_zero",
        "format_switch_hdr",
        "camera_cut_reset_hud",
        "black_loading_autohudless",
        "scrgb_transposed_and_nan",
        "drs_every_frame",
        "odd_ultrawide_above4k",
        "async_pnext_multictx",
        "overlay_10bit_and_tele_nan",
        "rdna2_fast_hotswap_reset_1440p",
        "rdna2_1080p_50pct_fallback",
        "cp2077_async_broken_hudless_6x",
        "got_hudless_6x_pacing",
        "standalone_direct_sc_larp_4x",
        "depth_aware_disocclusion_4x",
        "hogwarts_hudfix_ring8_sync_4x",
        "direct_sc_reset1_double_real_4x",
        "3x_vrr_cap_no_inverted_phase_loop",
        "direct_sc_fgoff_pause_no_500ms_stall",
        "ffx_sc_async_off_6x_no_g2r_clump",
        "3x_high_fps_async_off_fifo2_phase",
        "cp2077_2x_nohudless_shadow_pacing",
        "cp2077_nohudless_shadow_2x_fidelity",
        "cp2077_nohudless_shadow_3x_fidelity",
        "rdna2_fast_async_depth_disocclusion_4x",
        "static_exact_zero_hudless_autodetach_4x"
    };
    printf("=== NoExcuse Cross-Engine Stress Suite (28 Isolated Scenarios) ===\n");
    int passed = 0, reproOrFail = 0;
    for (const char* name : allCases) {
        int rc = runSubprocess(selfPath, name);
        if (rc == 0) passed++; else reproOrFail++;
    }
    printf("\n=== SUMMARY: %d passed cleanly | %d triggered bugs/crashes/repros ===\n", passed, reproOrFail);
    return (reproOrFail > 0) ? 1 : 0;
}
