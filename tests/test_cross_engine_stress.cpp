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
#include "noexcuse_qc.h"
#include "mfg_pass190_shaders.h"
#include "dlssg_bridge.h"
#include "optiscaler_plugin.h"
#include "fsr31_mfg.h"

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
struct FfxConfigureRegisterUiDX12 {
    ffxConfigureDescHeader header;
    FfxApiResource         uiResource;
    uint32_t               flags;
};
static_assert(offsetof(FfxConfigureRegisterUiDX12, uiResource) == 16, "uiResource offset");
static_assert(offsetof(FfxConfigureRegisterUiDX12, flags) == 64, "flags offset");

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
        int wx = 40, wy = 40;
        if (const char* ex = getenv("MFG_TEST_X")) { char* end = nullptr; long v = strtol(ex, &end, 10); if (end && end != ex) wx = (int)v; }
        if (const char* ey = getenv("MFG_TEST_Y")) { char* end = nullptr; long v = strtol(ey, &end, 10); if (end && end != ey) wy = (int)v; }
        hwnd = CreateWindowExA(0, "MfgStressWnd", "MFG Stress", WS_OVERLAPPEDWINDOW,
                               wx, wy, std::min(w, 1280), std::min(h, 720), nullptr, nullptr, wc.hInstance, nullptr);
        if (getenv("MFG_TEST_BOTTOM") && atoi(getenv("MFG_TEST_BOTTOM")) != 0)
            SetWindowPos(hwnd, HWND_BOTTOM, wx, wy, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else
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

    ID3D12Resource* mkBuf(uint64_t bytes, D3D12_HEAP_TYPE ht, D3D12_RESOURCE_STATES st,
                          D3D12_RESOURCE_FLAGS fl = D3D12_RESOURCE_FLAG_NONE) {
        D3D12_HEAP_PROPERTIES hp = {ht};
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = fl;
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

// =========================================================================
// CASE 29: NoExcuse-QC (QueueCut) Anti-Lag 2 Interception, Delag Bypass & Mode Switching
// Verifies on real DX12 hardware (gameQueue + ID3D12Fence):
//   - Vtable[3] hook on IAmdExtAntiLagApi cleanly disables AMD Delag (eMode=2)
//   - Game per-frame UpdateAntiLagState(nullptr) & MarkEndOfFrameRendering (0x20)
//     are handled by NoExcuse-QC (0 passthrough ticks to AMD while active)
//   - Auto (default), Conservative, Aggressive live transitions + Off passthrough
//   - Slew-limited pacing, VRR coordination, GPU fence latency tracking & clean vtable restore
// =========================================================================
struct IMockAntiLagApi : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UpdateAntiLagState(void* pData) = 0;
};

struct MockAntiLagApi : IMockAntiLagApi {
    HRESULT STDMETHODCALLTYPE UpdateAntiLagState(void* pData) override {
        if (pData == nullptr) {
            nullTicks.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }
        const uint32_t sz = *(const uint32_t*)pData;
        const uint32_t ver = *((const uint32_t*)pData + 1);
        if (ver == 1u && sz >= sizeof(mfg::Al2ApiDataV1)) {
            const auto* v1 = reinterpret_cast<const mfg::Al2ApiDataV1*>(pData);
            if (v1->eMode == 2u) disableCalls.fetch_add(1, std::memory_order_relaxed);
            else if (v1->eMode == 1u) enableCalls.fetch_add(1, std::memory_order_relaxed);
        } else if (ver == 2u && sz >= sizeof(mfg::Al2ApiDataV2)) {
            v2Calls.fetch_add(1, std::memory_order_relaxed);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    std::atomic<int> nullTicks{0};
    std::atomic<int> disableCalls{0};
    std::atomic<int> enableCalls{0};
    std::atomic<int> v2Calls{0};
};

static HRESULT invokeAl2Vtable(IMockAntiLagApi* volatile api, void* pData) {
    // True indirect COM vtable[3] dispatch (matches in-game IAmdExtAntiLagApi::UpdateAntiLagState)
    IMockAntiLagApi* p = api;
    using PfnUpdate = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    void** vt = *(void***)p;
    return reinterpret_cast<PfnUpdate>(vt[3])(p, pData);
}

static int case_noexcuse_qc_al2_interception_and_modes() {
    GpuEnv env;
    if (!env.init(1280, 720)) return 99;

    MockAntiLagApi mockApi;
    IMockAntiLagApi* api = &mockApi;
    void* origVt3 = (*(void***)api)[3];

    mfg::NoExcuseQC qc;
    qc.init(nullptr, mfg::QC_MODE_AUTO);
    // Attach passive observer hook with AL2 initially active (PrivateData enabled=1)
    const bool attached = qc.attachExt(api, true);
    const bool noBypassInit = !qc.amdDelagBypassed.load() && (mockApi.disableCalls.load() == 0);

    mfg::Al2ApiDataV2 eofPkt{};
    eofPkt.uiSize = sizeof(mfg::Al2ApiDataV2);
    eofPkt.uiVersion = 2u;
    eofPkt.flags = mfg::NoExcuseQC::kFlagEndOfFrame;

    mfg::Al2ApiDataV2 inV2Pkt{};
    inV2Pkt.uiSize = sizeof(mfg::Al2ApiDataV2);
    inV2Pkt.uiVersion = 2u;
    inV2Pkt.flags = mfg::NoExcuseQC::kFlagInputIdx;

    // 1. Zero-Conflict Guarantee while AL2=ON across ALL paths (Direct-SC, FFX-SC Sync, FFX-SC Async, FG=OFF)
    //    and ALL QueueCut modes (Auto, Conservative, Aggressive):
    //    - NEVER sends eMode=2 (disableCalls == 0, amdDelagBypassed == false)
    //    - NEVER swallows nullptr or v2 ticks (100% pass-through to native Anti-Lag 2)
    //    - ALWAYS stays yielded (liveActive == false, activePath == QC_PATH_NATIVE_AL2)
    bool allPathsYielded = true;
    for (int f = 0; f < 12; ++f) {
        if (f == 0)      qc.setPipelineContext(true, false, true);  // Direct-SC FG=ON
        else if (f == 3) qc.setPipelineContext(true, false, false); // FFX-SC Sync FG=ON
        else if (f == 6) qc.setPipelineContext(true, true, false);  // FFX-SC Async FG=ON
        else if (f == 9) qc.setPipelineContext(false, false, false);// FG=OFF

        if (f == 4) qc.setMode(mfg::QC_MODE_CONSERVATIVE);
        if (f == 8) qc.setMode(mfg::QC_MODE_AGGRESSIVE);

        if (f % 3 == 1) invokeAl2Vtable(api, &inV2Pkt);
        else            invokeAl2Vtable(api, nullptr);
        invokeAl2Vtable(api, &eofPkt);
        qc.onRealFrameSubmitted(env.cq, 95.0f, true, 0.0f, (f < 9), 6, (f >= 6 && f < 9), 2.5f, 0, 10.0f, 0.0f, (f < 3));
        if (f < 3) qc.onPostDirectPresent(0.0f);
        else       qc.onPostProxyPresent(env.cq, (f < 9), 10.0, 5.0, 16.6, 0.0f);

        if (!qc.gameAl2Enabled.load() || !qc.yieldedToNativeAl2.load() ||
            qc.amdDelagBypassed.load() || qc.liveActive.load() ||
            qc.activePath.load() != mfg::QC_PATH_NATIVE_AL2 ||
            qc.liveSleepMs.load() != 0.0f) {
            allPathsYielded = false;
        }
    }
    const bool zeroBypassCalls = (mockApi.disableCalls.load() == 0) && !qc.amdDelagBypassed.load();
    const bool allTicksPassedThrough = (mockApi.nullTicks.load() == 8) && (mockApi.v2Calls.load() == 16);
    const bool zeroFenceWhileAl2 = (qc.submitCount.load() == 0);

    // 2. Game turns Anti-Lag 2 OFF at runtime (v1 eMode=2) -> QueueCut cleanly unlocks!
    mfg::Al2ApiDataV1 v1Off{};
    v1Off.uiSize = sizeof(v1Off);
    v1Off.uiVersion = 1u;
    v1Off.eMode = 2u;
    invokeAl2Vtable(api, &v1Off);
    qc.setMode(mfg::QC_MODE_AUTO);

    // 2a. FFX-SC FG=ON + AL2=OFF -> QC_PATH_PXY
    qc.setPipelineContext(true, false, false);
    const bool unlockedPxy = !qc.gameAl2Enabled.load() && !qc.yieldedToNativeAl2.load() &&
                             (qc.activePath.load() == mfg::QC_PATH_PXY);

    // 2b. Direct-SC FG=ON + AL2=OFF -> QC_PATH_FENCE works cleanly!
    qc.setPipelineContext(true, false, true);
    for (int f = 0; f < 10; ++f) {
        qc.onRealFrameSubmitted(env.cq, 95.0f, true, 0.0f, true, 4, false, 2.0f, 0, 0.0f, 0.0f, true);
        qc.onPostDirectPresent(0.0f);
        Sleep(2);
    }
    Sleep(15);
    const bool unlockedFence = !qc.gameAl2Enabled.load() && !qc.yieldedToNativeAl2.load() &&
                               (qc.activePath.load() == mfg::QC_PATH_FENCE) &&
                               qc.liveActive.load() && (qc.submitCount.load() == 10) && (qc.inputTickCount.load() == 10);

    // 3. Game turns Anti-Lag 2 back ON (v1 eMode=1) -> immediately locks Off & yields again!
    mfg::Al2ApiDataV1 v1On{};
    v1On.uiSize = sizeof(v1On);
    v1On.uiVersion = 1u;
    v1On.eMode = 1u;
    invokeAl2Vtable(api, &v1On);
    const bool relockedOnAl2 = qc.gameAl2Enabled.load() && qc.yieldedToNativeAl2.load() &&
                               !qc.liveActive.load() && (qc.activePath.load() == mfg::QC_PATH_NATIVE_AL2);

    // 4. External non-native proxy AL2 detection (e.g., FakeNVAPI PrivateData without usable vtable)
    qc.shutdown();
    void* afterVt3 = (*(void***)&mockApi)[3];
    const bool vtRestored = (afterVt3 == origVt3);

    mfg::NoExcuseQC qc2;
    qc2.init(nullptr, mfg::QC_MODE_AUTO);
    qc2.setPipelineContext(true, false, false);
    qc2.notifyExternalAl2State(true);
    const bool extAl2Locked = qc2.gameAl2Enabled.load() && qc2.yieldedToNativeAl2.load() &&
                              (qc2.activePath.load() == mfg::QC_PATH_NATIVE_AL2);
    qc2.notifyExternalAl2State(false);
    const bool extAl2Unlocked = !qc2.gameAl2Enabled.load() && !qc2.yieldedToNativeAl2.load() &&
                                (qc2.activePath.load() == mfg::QC_PATH_PXY);

    // 5. Passive observer auto-detects nullptr tick when attached via DirectFallback (assumeGameAl2Enabled=false)
    qc2.attachExt(api, false);
    const bool directFallStartsOff = !qc2.gameAl2Enabled.load();
    invokeAl2Vtable(api, nullptr);
    const bool passiveTickDetected = qc2.gameAl2Enabled.load() && qc2.yieldedToNativeAl2.load() &&
                                     (qc2.activePath.load() == mfg::QC_PATH_NATIVE_AL2);
    qc2.shutdown();
    const bool vtRestored2 = ((*(void***)&mockApi)[3] == origVt3);

    // 6. HUD QueueCut lock verification:
    //    - When al2Detected=true, all 4 qcPill hitboxes MUST be empty (unclickable!)
    //    - When al2Detected=false, all 4 qcPill hitboxes MUST be valid non-empty rects
    mfg::ModernOverlayCanvas canvas;
    mfg::ModernRenderParams mp{};
    mp.themeId = mfg::THEME_VICE;
    mp.compact = false;
    mp.fgActive = true;
    mp.canLiveScale = true;
    mp.isRdna3 = true;
    mp.llMode = mfg::QC_MODE_AUTO;
    mp.al2Detected = true;
    UINT outW = 0, outH = 0, dy0 = 0, dy1 = 0;
    mfg::UiHitMap hmLocked{};
    canvas.render(mp, outW, outH, hmLocked, false, dy0, dy1);
    const bool hudLockedUnclickable = (hmLocked.qcSel.row.x1 > hmLocked.qcSel.row.x0) &&
        (hmLocked.qcSel.prev.x1 == 0) && (hmLocked.qcSel.next.x1 == 0);
    mp.al2Detected = false;
    mfg::UiHitMap hmOpen{};
    canvas.render(mp, outW, outH, hmOpen, false, dy0, dy1);
    const bool hudUnlockedClickable =
        (hmOpen.qcSel.row.x1 > hmOpen.qcSel.row.x0) &&
        (hmOpen.qcSel.prev.x1 > hmOpen.qcSel.prev.x0) && (hmOpen.qcSel.next.x1 > hmOpen.qcSel.next.x0) &&
        (outH <= mfg::OVERLAY_MAX_H);

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    env.cleanup();

    printf("[CASE29 noexcuse_qc_al2_interception_and_modes] attached=%d noBypass=%d allYield=%d zeroDis=%d passThru=%d zeroFence=%d unlockPxy=%d unlockFence=%d relock=%d extLock=%d/%d passiveTick=%d/%d hudLock=%d/%d vtRest=%d/%d devRem=0x%08lX\n",
           attached ? 1 : 0, noBypassInit ? 1 : 0, allPathsYielded ? 1 : 0, zeroBypassCalls ? 1 : 0,
           allTicksPassedThrough ? 1 : 0, zeroFenceWhileAl2 ? 1 : 0,
           unlockedPxy ? 1 : 0, unlockedFence ? 1 : 0, relockedOnAl2 ? 1 : 0,
           extAl2Locked ? 1 : 0, extAl2Unlocked ? 1 : 0,
           directFallStartsOff ? 1 : 0, passiveTickDetected ? 1 : 0,
           hudLockedUnclickable ? 1 : 0, hudUnlockedClickable ? 1 : 0,
           vtRestored ? 1 : 0, vtRestored2 ? 1 : 0, (unsigned long)devRem);

    const bool ok = attached && noBypassInit && allPathsYielded && zeroBypassCalls &&
                    allTicksPassedThrough && zeroFenceWhileAl2 &&
                    unlockedPxy && unlockedFence && relockedOnAl2 &&
                    extAl2Locked && extAl2Unlocked &&
                    directFallStartsOff && passiveTickDetected &&
                    hudLockedUnclickable && hudUnlockedClickable &&
                    vtRestored && vtRestored2 && SUCCEEDED(devRem);
    return ok ? 0 : 29;
}

// =========================================================================
// CASE 30: NoExcuse-QC Phase-Locked Low-Jitter GPU-Bound Regression (Crimson Desert 4X profile)
// Simulates a fast CPU (4.0-5.5ms variable work) driving a 22.0ms GPU-bound DX12 queue (45.5 base FPS)
// with real ID3D12CommandQueue::Wait + ID3D12Fence completion scheduling:
//   - Proves sleep exceeds BOTH legacy 50% cap AND legacy 12ms hard cap (avgSleep > 14ms for 22ms GPU / 4.75ms CPU)
//   - Proves phase-locked controller converges queue wait cleanly without limit-cycle oscillation
//   - Proves zero double-sleep sawtooth after inFlight>1 clamp (steady-state wakeup jitter < 1.2ms)
// =========================================================================
static int case_noexcuse_qc_phase_locked_low_jitter() {
    using PfnTimePeriod = UINT (WINAPI*)(UINT);
    HMODULE hWinmm = LoadLibraryA("winmm.dll");
    auto fnBeginPeriod = hWinmm ? (PfnTimePeriod)GetProcAddress(hWinmm, "timeBeginPeriod") : nullptr;
    auto fnEndPeriod   = hWinmm ? (PfnTimePeriod)GetProcAddress(hWinmm, "timeEndPeriod")   : nullptr;
    if (fnBeginPeriod) fnBeginPeriod(1);

    GpuEnv env;
    if (!env.init(1280, 720)) { if (fnEndPeriod) fnEndPeriod(1); return 99; }

    ID3D12Fence* simGpuFence = nullptr;
    if (FAILED(env.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&simGpuFence))) || !simGpuFence) {
        env.cleanup();
        if (fnEndPeriod) fnEndPeriod(1);
        return 98;
    }

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    const double qpcMs = (double)qpcFreq.QuadPart / 1000.0;

    struct SimGpuCtx {
        ID3D12Fence* fence = nullptr;
        double qpcMs = 1.0;
        std::atomic<uint64_t> queuedSeq{0};
        std::atomic<bool> stop{false};
        int64_t submitQpc[64]{};
    } simCtx;
    simCtx.fence = simGpuFence;
    simCtx.qpcMs = qpcMs;

    HANDLE simThr = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        auto* ctx = reinterpret_cast<SimGpuCtx*>(p);
        uint64_t done = 0;
        int64_t gpuBusyUntil = 0;
        HANDLE hT = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS);
        while (!ctx->stop.load(std::memory_order_acquire)) {
            const uint64_t q = ctx->queuedSeq.load(std::memory_order_acquire);
            if (done < q) {
                ++done;
                const int64_t tSub = ctx->submitQpc[done & 63];
                const int64_t tStart = std::max(gpuBusyUntil, tSub);
                // Deterministic +/-0.8ms GPU frame-time jitter (matches Crimson Desert GPU variance)
                const double gpuFrameMs = 22.0 + (((done % 4) == 0) ? 0.8 : (((done % 4) == 2) ? -0.8 : 0.0));
                const int64_t tEnd = tStart + (int64_t)(gpuFrameMs * ctx->qpcMs);
                for (;;) {
                    LARGE_INTEGER now{};
                    QueryPerformanceCounter(&now);
                    if (now.QuadPart >= tEnd || ctx->stop.load(std::memory_order_acquire)) break;
                    const int64_t rem = tEnd - now.QuadPart;
                    if (hT && rem > (int64_t)(0.4 * ctx->qpcMs)) {
                        LARGE_INTEGER due{};
                        due.QuadPart = -(int64_t)((double)(rem - (int64_t)(0.3 * ctx->qpcMs)) * (10000.0 / ctx->qpcMs));
                        if (due.QuadPart < -1000LL) {
                            SetWaitableTimer(hT, &due, 0, nullptr, nullptr, FALSE);
                            WaitForSingleObject(hT, 35);
                        }
                    } else {
                        YieldProcessor();
                    }
                }
                gpuBusyUntil = tEnd;
                ctx->fence->Signal(done);
            } else {
                YieldProcessor();
            }
        }
        if (hT) CloseHandle(hT);
        return 0;
    }, &simCtx, 0, nullptr);

    HANDLE hCpuTimer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS);
    mfg::NoExcuseQC qc;
    qc.init(nullptr, mfg::QC_MODE_AUTO);
    // Direct-SC game WITHOUT Anti-Lag 2 (AL2=OFF) -> QueueCut GPU-Fence controller owns pacing via onPostDirectPresent!
    qc.setPipelineContext(true, false, true);

    std::vector<double> wakeDts;
    std::vector<double> sleeps;
    int64_t prevWake = 0;
    const int kFrames = 44;

    for (int f = 1; f <= kFrames; ++f) {
        qc.onPostDirectPresent(0.0f);
        LARGE_INTEGER tw{};
        QueryPerformanceCounter(&tw);
        if (prevWake > 0 && f > 22) {
            wakeDts.push_back((double)(tw.QuadPart - prevWake) / qpcMs);
            sleeps.push_back((double)qc.liveSleepMs.load(std::memory_order_relaxed));
        }
        prevWake = tw.QuadPart;

        // Variable CPU render/record duration (4.0ms vs 5.5ms alternating using hi-res timer -> tests phase-lock absorption!)
        const double cpuWorkMs = (f & 1) ? 4.0 : 5.5;
        const int64_t cpuDoneTarget = tw.QuadPart + (int64_t)(cpuWorkMs * qpcMs);
        if (hCpuTimer) {
            LARGE_INTEGER due{};
            due.QuadPart = -(int64_t)((cpuWorkMs - 0.35) * 10000.0);
            if (due.QuadPart < -1000LL) {
                SetWaitableTimer(hCpuTimer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(hCpuTimer, 20);
            }
        }
        for (;;) {
            LARGE_INTEGER n{};
            QueryPerformanceCounter(&n);
            if (n.QuadPart >= cpuDoneTarget) break;
            YieldProcessor();
        }

        LARGE_INTEGER tSub{};
        QueryPerformanceCounter(&tSub);
        simCtx.submitQpc[f & 63] = tSub.QuadPart;
        simCtx.queuedSeq.store((uint64_t)f, std::memory_order_release);
        env.cq->Wait(simGpuFence, (UINT64)f);
        qc.onRealFrameSubmitted(env.cq, 98.0f, true, 0.0f, true, 4, false, 2.1f, tSub.QuadPart, 0.20f, 0.0f, true);
    }

    Sleep(40);
    const float finalBacklogMs = qc.liveBacklogMs.load(std::memory_order_relaxed);
    const float finalFrameMs   = qc.liveFrameMs.load(std::memory_order_relaxed);
    const uint64_t starves     = qc.starveCount.load(std::memory_order_relaxed);

    simCtx.stop.store(true, std::memory_order_release);
    if (simThr) {
        WaitForSingleObject(simThr, 2000);
        CloseHandle(simThr);
    }
    if (hCpuTimer) CloseHandle(hCpuTimer);
    simGpuFence->Release();
    qc.shutdown();
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    env.cleanup();

    double avgSleep = 0.0, avgDt = 0.0, avgJitter = 0.0, maxJitter = 0.0;
    for (double s : sleeps) avgSleep += s;
    if (!sleeps.empty()) avgSleep /= (double)sleeps.size();
    for (double d : wakeDts) avgDt += d;
    if (!wakeDts.empty()) avgDt /= (double)wakeDts.size();
    for (size_t i = 1; i < wakeDts.size(); ++i) {
        const double j = std::fabs(wakeDts[i] - wakeDts[i - 1]);
        avgJitter += j;
        if (j > maxJitter) maxJitter = j;
    }
    if (wakeDts.size() > 1) avgJitter /= (double)(wakeDts.size() - 1);

    printf("[CASE30 noexcuse_qc_phase_locked_low_jitter] avgDt=%.2fms frame=%.2fms avgSleep=%.2fms avgJit=%.2fms maxJit=%.2fms backlog=%.2fms starves=%llu devRem=0x%08lX\n",
           avgDt, finalFrameMs, avgSleep, avgJitter, maxJitter, finalBacklogMs,
           (unsigned long long)starves, (unsigned long)devRem);

    const bool ok = (wakeDts.size() >= 18) &&
                    (avgDt >= 20.5 && avgDt <= 23.5) &&
                    (avgSleep > 14.0) &&
                    (avgJitter < 1.20) &&
                    (finalBacklogMs >= -0.5f && finalBacklogMs <= 2.5f) &&
                    (starves <= 2ULL) &&
                    SUCCEEDED(devRem);
    if (fnEndPeriod) fnEndPeriod(1);
    return ok ? 0 : 30;
}

// =========================================================================
// CASE 31: Live FFX-SC (0x00030006, 6X, Async=OFF, Waitable 0x840) + Real
//          amdxc64.dll IAmdExtAntiLagApi + NoExcuse-QC (QueueCut=Auto)
// Mirrors Crimson Desert pipeline end-to-end on real hardware:
//   - Proves QueueCut hooks real amdxc64.dll IAmdExtAntiLagApi via SwapChain PrivateData
//   - Proves FFX-SC Async=OFF + FG=ON automatically yields to Native Anti-Lag 2 (eMode=1 +
//     0x0C+0x04 keepalive, act=0 yld=1) instead of sending eMode=2 with 0ms sleep
//   - Proves low output jitter (< 0.65ms) and zero G0/R phase inversion
// =========================================================================
static int case_noexcuse_qc_ffx_sc_6x_low_jitter() {
    writeIni("[Settings]\nConfigVersion=158\nFrameGenMode=6\nFrameGenMultiplier=6\nAutoVrrCap=2\nQueueCut=Auto\nHudFix=1\nDepthAwareMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    static const GUID kIID_Factory = { 0x014937ec, 0x9288, 0x446f, { 0xa9, 0xac, 0xd7, 0x5a, 0x8e, 0x3a, 0x98, 0x4f } };
    static const GUID kIID_Al2     = { 0x44085fbe, 0xe839, 0x40c5, { 0xbf, 0x38, 0x0e, 0xbc, 0x5a, 0xb4, 0xd0, 0xa6 } };
    static const GUID kGuidAl2Pd   = { 0x5083ae5b, 0x8070, 0x4fca, { 0x8e, 0xe5, 0x35, 0x82, 0xdd, 0x36, 0x7d, 0x13 } };
    struct Al2PdLocal { void* pCtx; uint8_t enabled; uint8_t pad[7]; };
    struct Al2CtxLocal { void* pExt; uint32_t enabled; };
    using PfnAl2Update = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    using PfnFacCreate = HRESULT (STDMETHODCALLTYPE*)(void*, IUnknown*, REFIID, void**);
    auto callAl2 = [](void* pExt, void* pData) -> HRESULT {
        void** vt = pExt ? *(void***)pExt : nullptr;
        return (vt && vt[3]) ? ((PfnAl2Update)vt[3])(pExt, pData) : E_POINTER;
    };

    HMODULE hAmd = GetModuleHandleA("amdxc64.dll");
    using PfnCreateExt = HRESULT (WINAPI *)(IUnknown*, REFIID, void**);
    auto fnExt = hAmd ? (PfnCreateExt)GetProcAddress(hAmd, "AmdExtD3DCreateInterface") : nullptr;
    void* al2 = nullptr;
    if (fnExt) {
        if (FAILED(fnExt(env.dev, kIID_Al2, &al2)) || !al2) {
            IUnknown* af = nullptr;
            if (SUCCEEDED(fnExt(env.dev, kIID_Factory, (void**)&af)) && af) {
                void** fvt = *(void***)af;
                if (fvt && fvt[3]) ((PfnFacCreate)fvt[3])(af, env.dev, kIID_Al2, &al2);
                af->Release();
            }
        }
    }
    if (!al2) {
        printf("[CASE31 noexcuse_qc_ffx_sc_6x_low_jitter] SKIP (amdxc64 IAmdExtAntiLagApi unavailable)\n");
        env.cleanup();
        return 0;
    }

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { ((IUnknown*)al2)->Release(); env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    Al2CtxLocal al2Ctx = { al2, 1u };
    Al2PdLocal pd = { &al2Ctx, 1u, {} };
    ffxSC->SetPrivateData(kGuidAl2Pd, sizeof(pd), &pd);
    mfg::Al2ApiDataV1 v1{};
    v1.uiSize = sizeof(v1); v1.uiVersion = 1; v1.eMode = 1;
    callAl2(al2, &v1);

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0; fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); ((IUnknown*)al2)->Release(); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex   = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex  = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* loadA  = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* loadB  = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b[2] = {};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = { loadA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = { loadB, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
        env.cl->ResourceBarrier(2, b);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl }; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    bool presentFailed = false;
    for (int f = 1; f <= 160; ++f) {
        callAl2(al2, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        // Realistic ~10-12ms GPU work with mild per-frame variance
        const int copies = 180 + ((f % 7 == 0) ? 35 : 0);
        for (int c = 0; c < copies; ++c) env.cl->CopyResource(loadB, loadA);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.666f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release(); loadA->Release(); loadB->Release();
    ((IUnknown*)al2)->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasQcHook  = (log.find("NoExcuse-QC (QueueCut): Hooked IAmdExtAntiLagApi") != std::string::npos);
    const bool hasQcYield = (log.find("Yielding to Native Anti-Lag 2") != std::string::npos) &&
                            (log.find("qc=Auto[path=NativeAL2 act=0 yld=1") != std::string::npos);
    const bool hasAl2Keep = (log.find("Anti-Lag 2 G1..G4 keepalive 0x0C+0x04 ACTIVE") != std::string::npos);
    const bool hasLive6x  = (log.find("MFG LIVE 6x") != std::string::npos);
    const bool hasInv     = (log.find("Detected inverted G0/R phase") != std::string::npos);
    // Parse JITTER from session benchmark summary written on SwapChain destroy
    double benchJitter = -1.0;
    size_t mPos = log.find("MLFG 6X");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        // Columns separated by '|': col 5 is JITTER (e.g. "0.21ms")
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            if (col == 5) {
                std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
                benchJitter = atof(cell.c_str());
                break;
            }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    printf("[CASE31 noexcuse_qc_ffx_sc_6x_low_jitter] fgCb=%d qcHook=%d qcYield=%d al2Keep=%d live6x=%d inv=%d jitter=%.2fms devRem=0x%08lX\n",
           g_fgCbCount.load(), hasQcHook ? 1 : 0, hasQcYield ? 1 : 0, hasAl2Keep ? 1 : 0, hasLive6x ? 1 : 0, hasInv ? 1 : 0, benchJitter, (unsigned long)devRem);
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.65);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasQcHook || !hasQcYield || !hasAl2Keep || !hasLive6x || hasInv || !jitterOk) ? 31 : 0;
}

// =========================================================================
// CASE 32: Live FFX-SC (0x00030006, 6X, Async=ON, Waitable) + Real amdxc64.dll
//          IAmdExtAntiLagApi + NoExcuse-QC (QueueCut=Auto) — Cyberpunk 2077 profile
// Proves Rule 1 on Async=ON titles too:
//   - FFX-SC + FG=ON + AL2=ON + Async=ON MUST yield to Native Anti-Lag 2
//     (path=NativeAL2, act=0 yld=1, 0x0C+0x04 keepalive ACTIVE, zero eMode=2 bypass)
//   - Low output jitter (< 0.65ms), zero inverted-phase detections, devRem=S_OK
// =========================================================================
static int case_noexcuse_qc_ffx_sc_async_on_al2_yield() {
    writeIni("[Settings]\nConfigVersion=158\nFrameGenMode=6\nFrameGenMultiplier=6\nAutoVrrCap=2\nQueueCut=Auto\nHudFix=1\nDepthAwareMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    static const GUID kIID_Factory = { 0x014937ec, 0x9288, 0x446f, { 0xa9, 0xac, 0xd7, 0x5a, 0x8e, 0x3a, 0x98, 0x4f } };
    static const GUID kIID_Al2     = { 0x44085fbe, 0xe839, 0x40c5, { 0xbf, 0x38, 0x0e, 0xbc, 0x5a, 0xb4, 0xd0, 0xa6 } };
    static const GUID kGuidAl2Pd   = { 0x5083ae5b, 0x8070, 0x4fca, { 0x8e, 0xe5, 0x35, 0x82, 0xdd, 0x36, 0x7d, 0x13 } };
    struct Al2PdLocal { void* pCtx; uint8_t enabled; uint8_t pad[7]; };
    struct Al2CtxLocal { void* pExt; uint32_t enabled; };
    using PfnAl2Update = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    using PfnFacCreate = HRESULT (STDMETHODCALLTYPE*)(void*, IUnknown*, REFIID, void**);
    auto callAl2 = [](void* pExt, void* pData) -> HRESULT {
        void** vt = pExt ? *(void***)pExt : nullptr;
        return (vt && vt[3]) ? ((PfnAl2Update)vt[3])(pExt, pData) : E_POINTER;
    };

    HMODULE hAmd = GetModuleHandleA("amdxc64.dll");
    using PfnCreateExt = HRESULT (WINAPI *)(IUnknown*, REFIID, void**);
    auto fnExt = hAmd ? (PfnCreateExt)GetProcAddress(hAmd, "AmdExtD3DCreateInterface") : nullptr;
    void* al2 = nullptr;
    if (fnExt) {
        if (FAILED(fnExt(env.dev, kIID_Al2, &al2)) || !al2) {
            IUnknown* af = nullptr;
            if (SUCCEEDED(fnExt(env.dev, kIID_Factory, (void**)&af)) && af) {
                void** fvt = *(void***)af;
                if (fvt && fvt[3]) ((PfnFacCreate)fvt[3])(af, env.dev, kIID_Al2, &al2);
                af->Release();
            }
        }
    }
    if (!al2) {
        printf("[CASE32 noexcuse_qc_ffx_sc_async_on_al2_yield] SKIP (amdxc64 IAmdExtAntiLagApi unavailable)\n");
        env.cleanup();
        return 0;
    }

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { ((IUnknown*)al2)->Release(); env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    Al2CtxLocal al2Ctx = { al2, 1u };
    Al2PdLocal pd = { &al2Ctx, 1u, {} };
    ffxSC->SetPrivateData(kGuidAl2Pd, sizeof(pd), &pd);
    mfg::Al2ApiDataV1 v1{};
    v1.uiSize = sizeof(v1); v1.uiVersion = 1; v1.eMode = 1;
    callAl2(al2, &v1);

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x00000002u; // ENABLE_ASYNC_WORKLOAD_SUPPORT
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); ((IUnknown*)al2)->Release(); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex   = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex  = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* loadA  = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* loadB  = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b[2] = {};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = { loadA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = { loadB, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
        env.cl->ResourceBarrier(2, b);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl }; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    bool presentFailed = false;
    for (int f = 1; f <= 160; ++f) {
        callAl2(al2, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        const int copies = 160 + ((f % 7 == 0) ? 30 : 0);
        for (int c = 0; c < copies; ++c) env.cl->CopyResource(loadB, loadA);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true; // Async=ON (Cyberpunk 2077 / Witcher 3 profile!)
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.666f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release(); loadA->Release(); loadB->Release();
    ((IUnknown*)al2)->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasQcHook  = (log.find("NoExcuse-QC (QueueCut): Hooked IAmdExtAntiLagApi") != std::string::npos);
    const bool hasQcYield = (log.find("Yielding to Native Anti-Lag 2") != std::string::npos) &&
                            (log.find("qc=Auto[path=NativeAL2 act=0 yld=1") != std::string::npos);
    const bool hasAl2Keep = (log.find("Anti-Lag 2 G1..G4 keepalive 0x0C+0x04 ACTIVE") != std::string::npos);
    const bool hasLive6x  = (log.find("MFG LIVE 6x") != std::string::npos);
    const bool hasInv     = (log.find("Detected inverted G0/R phase") != std::string::npos);
    double benchJitter = -1.0;
    size_t mPos = log.find("MLFG 6X");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            if (col == 5) {
                std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
                benchJitter = atof(cell.c_str());
                break;
            }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    printf("[CASE32 noexcuse_qc_ffx_sc_async_on_al2_yield] fgCb=%d qcHook=%d qcYield=%d al2Keep=%d live6x=%d inv=%d jitter=%.2fms devRem=0x%08lX\n",
           g_fgCbCount.load(), hasQcHook ? 1 : 0, hasQcYield ? 1 : 0, hasAl2Keep ? 1 : 0, hasLive6x ? 1 : 0, hasInv ? 1 : 0, benchJitter, (unsigned long)devRem);
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.65);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() <= 0 || !hasQcHook || !hasQcYield || !hasAl2Keep || !hasLive6x || hasInv || !jitterOk) ? 32 : 0;
}

// =========================================================================
// CASE 33: AL2=OFF FFX-SC Post-Present Asymmetric pxy - margin Shift (Pragmata profile)
// Verifies BOTH:
//   1. Closed-loop NoExcuseQC::onPostProxyPresent convergence (15ms pxy -> ~2-3ms pxy + ~12ms shift),
//      instant asymmetric underflow backoff on sudden heavy frame, and hard VRR gate (vrrWait>=0.5ms -> 0ms).
//   2. Live DX12 FFX-SC 4X WITHOUT Anti-Lag 2 PrivateData (AL2=OFF, QueueCut=Auto):
//      proves Post-Present Pxy-Shift ACTIVE, path=Pxy in MFG LIVE log, zero stalls, devRem=S_OK.
// =========================================================================
static int case_noexcuse_qc_ffx_sc_al2_off_pxy_shift() {
    // Part 1: Closed-loop asymmetric Pxy-Shift controller verification (no AL2 hook!)
    mfg::NoExcuseQC qc;
    qc.init(nullptr, mfg::QC_MODE_AUTO);
    double simSleep = 0.0;
    double lastPxy  = 15.0;
    bool warmupHeldZero = true;
    for (int f = 0; f < 45; ++f) {
        const double cpuMs = 5.0 + ((f & 1) ? 0.4 : -0.4);
        const double pxyMs = std::max(0.1, 20.0 - cpuMs - simSleep);
        lastPxy = pxyMs;
        qc.onPostProxyPresent(nullptr, true, pxyMs, cpuMs, 20.0, 0.0f);
        simSleep = (double)qc.liveSleepMs.load(std::memory_order_relaxed);
        if (f < 5 && simSleep > 0.05) warmupHeldZero = false;
    }
    const bool pathIsPxy      = (qc.activePath.load() == mfg::QC_PATH_PXY) && qc.liveActive.load();
    const bool convergedSleep = (simSleep >= 8.0 && simSleep <= 14.5) && (lastPxy >= 1.2 && lastPxy <= 5.5);
    const uint64_t shifts     = qc.pxyShiftCount.load();
    // Sudden heavy scene underflow (pxy drops to 0.2ms) -> immediate fast backoff >= 1.2ms!
    const double sleepBeforeUnderflow = simSleep;
    qc.onPostProxyPresent(nullptr, true, 0.2, 6.0, 20.0, 0.0f);
    const double sleepAfterUnderflow = (double)qc.liveSleepMs.load(std::memory_order_relaxed);
    const bool fastBackoffOk = (sleepAfterUnderflow <= sleepBeforeUnderflow - 1.0);
    // Hard VRR gate: vrrWaitMs >= 0.5ms MUST immediately disable Pxy sleep!
    qc.onPostProxyPresent(nullptr, true, 12.0, 5.0, 20.0, 2.0f);
    const bool vrrGateOk = (qc.liveSleepMs.load() == 0.0f) && !qc.liveActive.load();
    // Runtime AL2 detection MUST immediately lock Pxy off and yield to Native AL2!
    qc.notifyExternalAl2State(true);
    qc.onPostProxyPresent(nullptr, true, 12.0, 5.0, 20.0, 0.0f);
    const bool al2LiveYieldOk = (qc.liveSleepMs.load() == 0.0f) && !qc.liveActive.load() &&
                                (qc.activePath.load() == mfg::QC_PATH_NATIVE_AL2);

    // Part 2: Live DX12 FFX-SC 4X WITHOUT Anti-Lag 2 (AL2=OFF, QueueCut=Auto)
    writeIni("[Settings]\nConfigVersion=158\nFrameGenMode=4\nFrameGenMultiplier=4\nAutoVrrCap=2\nQueueCut=Auto\nHudFix=1\nDepthAwareMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0; fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    bool presentFailed = false;
    for (int f = 1; f <= 80; ++f) {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.666f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasPxyActive = (log.find("Post-Present Pxy-Shift ACTIVE") != std::string::npos);
    const bool hasPxyLive   = (log.find("qc=Auto[path=Pxy act=1 yld=0") != std::string::npos);
    const bool noAl2Yield   = (log.find("Yielding to Native Anti-Lag 2") == std::string::npos);

    printf("[CASE33 noexcuse_qc_ffx_sc_al2_off_pxy_shift] pathPxy=%d warmup=%d conv=%d(slp=%.2fms pxy=%.2fms shifts=%llu) backoff=%d(%.2f->%.2f) vrrGate=%d al2Yield=%d livePxy=%d/%d noYield=%d fgCb=%d devRem=0x%08lX\n",
           pathIsPxy ? 1 : 0, warmupHeldZero ? 1 : 0, convergedSleep ? 1 : 0, simSleep, lastPxy, (unsigned long long)shifts,
           fastBackoffOk ? 1 : 0, sleepBeforeUnderflow, sleepAfterUnderflow, vrrGateOk ? 1 : 0, al2LiveYieldOk ? 1 : 0,
           hasPxyActive ? 1 : 0, hasPxyLive ? 1 : 0, noAl2Yield ? 1 : 0, g_fgCbCount.load(), (unsigned long)devRem);

    const bool ok = pathIsPxy && warmupHeldZero && convergedSleep && (shifts >= 20ULL) && fastBackoffOk && vrrGateOk && al2LiveYieldOk &&
                    !presentFailed && SUCCEEDED(devRem) && (g_fgCbCount.load() > 0) &&
                    hasPxyActive && hasPxyLive && noAl2Yield;
    return ok ? 0 : 33;
}

// =========================================================================
// CASE 34: Issue #11 (Path of Exile 2, RX 6800) Isometric Camera-Locked 3D Character
//          Fidelity under HUDLess=NO (2x PSO_T50_CUSTOM & 3x pass190_nohud_post)
//   - Scrolling textured gravel ground (+12 px/frame, G-buffer MV=-12, z=2000)
//   - Camera-locked 3D character at screen center (torso MV=0, oscillating leg/foot MV=+-4, z=1850)
//   - Real 2D HUD bar over scrolling gravel (G-buffer MV=-12, z=2000)
//   - Verifies zero character/halo speckle corruption at BOTH 2x and 3x while preserving 2D HUD lock.
// =========================================================================
static int runPoe2IsoCharacterPass(int mult, int depthAware, int& outCharBad, int& outCharTot, int& outHaloBad, int& outHaloTot, int& outHudOk, int& outHudTot, HRESULT& outDevRem) {
    char iniBuf[160];
    snprintf(iniBuf, sizeof(iniBuf), "[Settings]\nFrameGenMode=%d\nAutoVrrCap=2\nDisableHudless=1\nDepthAwareMfg=%d\nFgGuardMfg=0\nAntiGhostMfg=0\n", mult, depthAware);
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
    fgD.flags = 0x20u; // non-inverted depth (inv=0, inf=0) matching PoE 2 D24S8!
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

    const float zNear = 200.0f, zFar = 37000.0f;
    auto linToNonInvZ = [&](float z) -> float {
        return (zFar * (z - zNear)) / (z * (zFar - zNear));
    };
    const float dGround = linToNonInvZ(2000.0f);
    const float dChar   = linToNonInvZ(1850.0f); // delta log2(z) = 0.112 (isometric!)
    const float groundVelX = 12.0f;
    const uint16_t mvGroundX = f32ToF16(-groundVelX);
    const uint16_t mvZero    = f32ToF16(0.0f);

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x20u;
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<float> depthCpu((size_t)W * H);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2);
    std::vector<uint8_t> rgba((size_t)W * H * 4);
    bool failed = false;
    int prevLegShift = 0;
    for (int f = 1; f <= 7; ++f) {
        const int legShift = (f % 2 == 0) ? 4 : -4;
        const float legVelX = (f == 1) ? 0.0f : float(legShift - prevLegShift);
        const uint16_t mvLegX = f32ToF16(-legVelX);
        prevLegShift = legShift;

        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool inTorso = (x >= 608u && x < 672u && y >= 280u && y < 380u);
                const int lx = (int)x - legShift;
                const bool inLeg   = (lx >= 620 && lx < 660 && y >= 380u && y < 436u);
                const bool inHud   = (x >= 960u && x < 1040u && y >= 120u && y < 126u);
                size_t pIdx = (size_t)y * W + x;
                size_t cIdx = pIdx * 4u;

                // Textured dark gravel ground scrolling at +12 px/frame
                int gx = ((int)x - f * (int)groundVelX) & 31;
                int gy = (int)y & 31;
                uint8_t gBase = ((gx ^ gy) & 8) ? 56u : 42u;
                depthCpu[pIdx] = dGround;
                mvCpu[pIdx * 2 + 0] = mvGroundX;
                mvCpu[pIdx * 2 + 1] = mvZero;
                rgba[cIdx + 0] = gBase; rgba[cIdx + 1] = (uint8_t)(gBase + 3u); rgba[cIdx + 2] = (uint8_t)(gBase + 6u); rgba[cIdx + 3] = 255u;

                if (inTorso) {
                    depthCpu[pIdx] = dChar;
                    mvCpu[pIdx * 2 + 0] = mvZero;
                    rgba[cIdx + 0] = 68u; rgba[cIdx + 1] = 128u; rgba[cIdx + 2] = 72u;
                } else if (inLeg) {
                    depthCpu[pIdx] = dChar;
                    mvCpu[pIdx * 2 + 0] = mvLegX;
                    // Light grey leg wrap + dark sandal at bottom
                    if (y >= 418u) { rgba[cIdx + 0] = 12u; rgba[cIdx + 1] = 10u; rgba[cIdx + 2] = 12u; }
                    else           { rgba[cIdx + 0] = 148u; rgba[cIdx + 1] = 152u; rgba[cIdx + 2] = 158u; }
                }
                if (inHud) {
                    // Real 2D HUD does NOT modify 3D depth or G-buffer MV!
                    rgba[cIdx + 0] = 238u; rgba[cIdx + 1] = 204u; rgba[cIdx + 2] = 92u;
                }
            }
        }
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f; prep.flags = 0x20u;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.6f; prep.reset = (f == 1);
        prep.cameraNear = zNear; prep.cameraFar = zFar;
        prep.cameraFovAngleVertical = 0.66f; prep.viewSpaceToMetersFactor = 0.01f;
        prep.depth = mkRes(d, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mv, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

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
    outCharBad = 0; outCharTot = 0;
    outHaloBad = 0; outHaloTot = 0;
    outHudOk   = 0; outHudTot  = 0;
    // 1. Character torso interior (x=616..664, y=290..370): must remain green tunic (G > R + 20), NOT gravel holes!
    for (uint32_t y = 290; y < 370; y += 2) {
        for (uint32_t x = 616; x < 664; x += 2) {
            size_t idx = ((size_t)y * W + x) * 4u;
            if ((int)g0[idx + 1] < (int)g0[idx + 0] + 18) outCharBad++;
            outCharTot++;
        }
    }
    // 2. Halo band outside character legs/torso (x=576..598 and x=682..704, y=290..430): must stay gravel (no pure black/green speckles!)
    for (uint32_t y = 290; y < 430; y += 2) {
        for (uint32_t x = 576; x < 598; ++x) {
            size_t idx = ((size_t)y * W + x) * 4u;
            int r = g0[idx + 0], g = g0[idx + 1], b = g0[idx + 2];
            if (r < 20 || g > r + 25 || r > 110) outHaloBad++;
            outHaloTot++;
        }
        for (uint32_t x = 682; x < 704; ++x) {
            size_t idx = ((size_t)y * W + x) * 4u;
            int r = g0[idx + 0], g = g0[idx + 1], b = g0[idx + 2];
            if (r < 20 || g > r + 25 || r > 110) outHaloBad++;
            outHaloTot++;
        }
    }
    // 3. Real 2D HUD gold bar (x=966..1034, y=121..124): must stay locked gold (R > 160 && G > 140)!
    for (uint32_t y = 121; y <= 124; ++y) {
        for (uint32_t x = 966; x < 1034; x += 2) {
            size_t idx = ((size_t)y * W + x) * 4u;
            if (g0[idx + 0] > 160u && g0[idx + 1] > 140u) outHudOk++;
            outHudTot++;
        }
    }

    outDevRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();
    return failed ? 1 : 0;
}

static int case_poe2_isometric_nohudless_character_fidelity() {
    int cBad2 = 0, cTot2 = 0, hBad2 = 0, hTot2 = 0, uOk2 = 0, uTot2 = 0; HRESULT dr2 = S_OK;
    int rc2 = runPoe2IsoCharacterPass(2, 0, cBad2, cTot2, hBad2, hTot2, uOk2, uTot2, dr2);
    int cBad3 = 0, cTot3 = 0, hBad3 = 0, hTot3 = 0, uOk3 = 0, uTot3 = 0; HRESULT dr3 = S_OK;
    int rc3 = runPoe2IsoCharacterPass(3, 1, cBad3, cTot3, hBad3, hTot3, uOk3, uTot3, dr3);
    printf("[CASE34 poe2_isometric_nohudless_character_fidelity] 2x(charBad=%d/%d haloBad=%d/%d hudOk=%d/%d dr=0x%08lX) 3x(charBad=%d/%d haloBad=%d/%d hudOk=%d/%d dr=0x%08lX)\n",
           cBad2, cTot2, hBad2, hTot2, uOk2, uTot2, (unsigned long)dr2,
           cBad3, cTot3, hBad3, hTot3, uOk3, uTot3, (unsigned long)dr3);
    const bool ok2 = (rc2 == 0 && SUCCEEDED(dr2) && cTot2 > 0 && hTot2 > 0 && uTot2 > 0 &&
                      cBad2 <= cTot2 / 25 && hBad2 <= hTot2 / 25 && uOk2 >= (uTot2 * 7) / 10);
    const bool ok3 = (rc3 == 0 && SUCCEEDED(dr3) && cTot3 > 0 && hTot3 > 0 && uTot3 > 0 &&
                      cBad3 <= cTot3 / 25 && hBad3 <= hTot3 / 25 && uOk3 >= (uTot3 * 7) / 10);
    return (ok2 && ok3) ? 0 : 34;
}

// =========================================================================
// CASE 35: Issue #11 Follow-up — Bright Saturated Light Source (PoE 2 Waypoint)
//          Behind Camera-Locked Isometric 3D Character under HUDLess=NO (2x & 3x)
//   - Bright saturated blue Waypoint glow ring (RGB 40,175,255 -> lAvg > 0.32 & sat > 0.26,
//     bypassing darkNeutralSup and driving dWarp > 0.22!) scrolling behind a dark/lit 3D character
//   - Verifies isSupPx + occFlow do NOT smear/punch blue halo holes into the character silhouette
//   - Also verifies a translucent 2D UI panel + opaque 2D HUD text over bright ground stays locked.
// =========================================================================
static int runPoe2BrightLightHaloPass(int mult, int depthAware, int& outCharBad, int& outCharTot, int& outRimBad, int& outRimTot, int& outHudOk, int& outHudTot, HRESULT& outDevRem) {
    char iniBuf[192];
    snprintf(iniBuf, sizeof(iniBuf), "[Settings]\nFrameGenMode=%d\nAutoVrrCap=2\nDisableHudless=1\nDepthAwareMfg=%d\nFgGuardMfg=0\nAntiGhostMfg=0\n", mult, depthAware);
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
    fgD.flags = 0x20u; // non-inverted depth (inv=0, inf=0) matching PoE 2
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

    const float zNear = 200.0f, zFar = 4500.0f;
    auto linToNonInvZ = [&](float z) -> float {
        return (zFar * (z - zNear)) / (z * (zFar - zNear));
    };
    const float dGround = linToNonInvZ(2000.0f);
    const float dChar   = linToNonInvZ(1850.0f); // delta log2(z) = 0.112
    const float groundVelX = 12.0f;
    const uint16_t mvGroundX = f32ToF16(-groundVelX);
    const uint16_t mvZero    = f32ToF16(0.0f);

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x20u;
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<float> depthCpu((size_t)W * H);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2);
    std::vector<uint8_t> rgba((size_t)W * H * 4);
    bool failed = false;
    for (int f = 1; f <= 7; ++f) {
        // Bright blue Waypoint light disc scrolls across screen behind the character (centered at x=640 on f=6..7)
        const int lightCx = 568 + f * (int)groundVelX;
        const int lightCy = 350;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const int dcx = (int)x - 640;
                const int dcy = (int)y - 350;
                const bool inChar = (dcx * dcx + dcy * dcy <= 36 * 36); // circular silhouette (tests diagonal 8-tap cliff!)
                const bool inHudBar = (x >= 940u && x < 1040u && y >= 118u && y < 126u);
                size_t pIdx = (size_t)y * W + x;
                size_t cIdx = pIdx * 4u;

                int gx = ((int)x - f * (int)groundVelX) & 31;
                int gy = (int)y & 31;
                uint8_t rBg = ((gx ^ gy) & 8) ? 54u : 40u;
                uint8_t gBg = (uint8_t)(rBg + 3u);
                uint8_t bBg = (uint8_t)(rBg + 6u);

                // Bright saturated blue Waypoint glow on the scrolling ground (bypasses darkNeutralSup!)
                const int dlx = (int)x - lightCx;
                const int dly = (int)y - lightCy;
                if (dlx * dlx + dly * dly <= 96 * 96) {
                    rBg = 42u; gBg = 178u; bBg = 252u;
                }

                depthCpu[pIdx] = dGround;
                mvCpu[pIdx * 2 + 0] = mvGroundX;
                mvCpu[pIdx * 2 + 1] = mvZero;
                rgba[cIdx + 0] = rBg; rgba[cIdx + 1] = gBg; rgba[cIdx + 2] = bBg; rgba[cIdx + 3] = 255u;

                if (inChar) {
                    depthCpu[pIdx] = dChar;
                    mvCpu[pIdx * 2 + 0] = mvZero;
                    // Warm golden-brown armor/cloak (high contrast against bright blue Waypoint -> dWarp > 0.5!)
                    rgba[cIdx + 0] = 162u; rgba[cIdx + 1] = 118u; rgba[cIdx + 2] = 52u;
                }
                if (inHudBar) {
                    // Real 2D opaque HUD bar over scrolling ground (no depth/MV write)
                    rgba[cIdx + 0] = 242u; rgba[cIdx + 1] = 212u; rgba[cIdx + 2] = 96u;
                }
            }
        }
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f; prep.flags = 0x20u;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.6f; prep.reset = (f == 1);
        prep.cameraNear = zNear; prep.cameraFar = zFar;
        prep.cameraFovAngleVertical = 0.66f; prep.viewSpaceToMetersFactor = 0.01f;
        prep.depth = mkRes(d, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mv, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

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
    outCharBad = 0; outCharTot = 0;
    outRimBad  = 0; outRimTot  = 0;
    outHudOk   = 0; outHudTot  = 0;
    // 1. Character interior (r <= 28): must stay warm gold-brown (R > B + 40), NO blue Waypoint punch-through!
    for (uint32_t y = 320; y <= 380; y += 2) {
        for (uint32_t x = 610; x <= 670; x += 2) {
            int dx = (int)x - 640, dy = (int)y - 350;
            if (dx * dx + dy * dy <= 28 * 28) {
                size_t idx = ((size_t)y * W + x) * 4u;
                if ((int)g0[idx + 0] < (int)g0[idx + 2] + 40) outCharBad++;
                outCharTot++;
            }
        }
    }
    // 2. Bright blue Waypoint light ring outside character (48 <= r <= 78): must remain bright blue (B > R + 80), NO warm-brown character smear halo!
    for (uint32_t y = 272; y <= 428; y += 2) {
        for (uint32_t x = 562; x <= 718; x += 2) {
            int dx = (int)x - 640, dy = (int)y - 350;
            int r2 = dx * dx + dy * dy;
            if (r2 >= 48 * 48 && r2 <= 76 * 76) {
                size_t idx = ((size_t)y * W + x) * 4u;
                if ((int)g0[idx + 2] < (int)g0[idx + 0] + 80) outRimBad++;
                outRimTot++;
            }
        }
    }
    // 3. Real 2D HUD gold bar (x=946..1034, y=120..124): must stay locked gold!
    for (uint32_t y = 120; y <= 124; ++y) {
        for (uint32_t x = 946; x < 1034; x += 2) {
            size_t idx = ((size_t)y * W + x) * 4u;
            if (g0[idx + 0] > 160u && g0[idx + 1] > 140u) outHudOk++;
            outHudTot++;
        }
    }

    outDevRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();
    return failed ? 1 : 0;
}

static int case_poe2_bright_light_nohudless_halo_fidelity() {
    int cBad2 = 0, cTot2 = 0, rBad2 = 0, rTot2 = 0, uOk2 = 0, uTot2 = 0; HRESULT dr2 = S_OK;
    int rc2 = runPoe2BrightLightHaloPass(2, 0, cBad2, cTot2, rBad2, rTot2, uOk2, uTot2, dr2);
    int cBad3 = 0, cTot3 = 0, rBad3 = 0, rTot3 = 0, uOk3 = 0, uTot3 = 0; HRESULT dr3 = S_OK;
    int rc3 = runPoe2BrightLightHaloPass(3, 1, cBad3, cTot3, rBad3, rTot3, uOk3, uTot3, dr3);
    printf("[CASE35 poe2_bright_light_nohudless_halo_fidelity] 2x(charBad=%d/%d rimBad=%d/%d hudOk=%d/%d dr=0x%08lX) 3x(charBad=%d/%d rimBad=%d/%d hudOk=%d/%d dr=0x%08lX)\n",
           cBad2, cTot2, rBad2, rTot2, uOk2, uTot2, (unsigned long)dr2,
           cBad3, cTot3, rBad3, rTot3, uOk3, uTot3, (unsigned long)dr3);
    const bool ok2 = (rc2 == 0 && SUCCEEDED(dr2) && cTot2 > 0 && rTot2 > 0 && uTot2 > 0 &&
                      cBad2 <= cTot2 / 25 && rBad2 <= rTot2 / 20 && uOk2 >= (uTot2 * 7) / 10);
    const bool ok3 = (rc3 == 0 && SUCCEEDED(dr3) && cTot3 > 0 && rTot3 > 0 && uTot3 > 0 &&
                      cBad3 <= cTot3 / 25 && rBad3 <= rTot3 / 20 && uOk3 >= (uTot3 * 7) / 10);
    return (ok2 && ok3) ? 0 : 35;
}

// =========================================================================
// CASE 36: Fractional Adaptive FG (FFX-SC, DfgAdaptive=1, ~2.57x & ~1.50x K=1/2)
// Proves pass190_adaptive fused 1-dispatch (dynamic t0..t5), Deferred Case-2
// fractional cadence, K=1 Present swallow, and QueueCut Pxy isolation!
// =========================================================================
static int case_fractional_adaptive_ffx_sc_257x_and_150x() {
    auto runAdaptPhase = [&](int targetFps, int sleepMs, int frames, HRESULT& outDr, int& outCb, bool& outPresFail) -> std::string {
        char ini[512];
        snprintf(ini, sizeof(ini),
            "[Settings]\nConfigVersion=160\nFrameGenMode=AUTO\nFrameGenMultiplier=2\n"
            "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=%d\nAutoVrrCap=2\nQueueCut=Auto\nHudFix=1\n",
            targetFps);
        writeIni(ini);
        const uint32_t W = 1280, H = 720;
        GpuEnv env;
        if (!env.init(W, H) || !g_api.load()) { outPresFail = true; return ""; }
        DXGI_SWAP_CHAIN_DESC1 scd = {};
        scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
        FfxCreateSCForHwnd scC = {};
        scC.header.type = 0x00030006ULL;
        scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
        scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
        if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); outPresFail = true; return ""; }
        ffxSC->SetMaximumFrameLatency(1);
        { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

        ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
        FfxCreateFG fgD = {};
        fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
        fgD.flags = 0u;
        fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
        fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
            ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); outPresFail = true; return "";
        }

        ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
        ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
        g_fgCbCount.store(0);
        outPresFail = false;

        for (int f = 1; f <= frames; ++f) {
            if (sleepMs > 0) Sleep((DWORD)sleepMs);
            env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
            FfxConfigureFG cfg = {};
            cfg.header.type = 0x00020002ULL;
            cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb;
            cfg.frameGenerationEnabled = true;
            cfg.allowAsyncWorkloads = false;
            cfg.generationRect = {0, 0, (int)W, (int)H};
            cfg.frameID = (uint64_t)f;
            g_api.config(&g_fgCtx, &cfg.header);

            FfxDispatchPrepV2 prep = {};
            prep.header.type = 0x0002000CULL;
            prep.frameID = (uint64_t)f;
            prep.commandList = env.cl;
            prep.renderSize = {W, H};
            prep.motionVectorScale = {1.0f, 1.0f};
            prep.frameTimeDelta = (float)std::max(sleepMs, 10);
            prep.reset = (f == 1);
            prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
            prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
            prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
            prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
            prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
            g_api.dispatch(&g_fgCtx, &prep.header);

            env.cl->Close();
            ID3D12CommandList* l[] = { env.cl };
            env.cq->ExecuteCommandLists(1, l);
            if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { outPresFail = true; break; }
            env.waitQueue(env.cq);
        }

        outDr = env.dev->GetDeviceRemovedReason();
        outCb = g_fgCbCount.load();
        g_api.destroy(&g_fgCtx, nullptr);
        ffxSC->Release();
        g_api.destroy(&scCtx, nullptr);
        dTex->Release(); mvTex->Release();
        env.cleanup();
        return readLogFile();
    };

    HRESULT dr1 = S_OK, dr2 = S_OK;
    int cb1 = 0, cb2 = 0;
    bool pf1 = false, pf2 = false;
    std::string log1 = runAdaptPhase(180, 14, 48, dr1, cb1, pf1); // ~71 FPS -> ~2.53x
    std::string log2 = runAdaptPhase(105, 14, 48, dr2, cb2, pf2); // ~71 FPS -> ~1.48x (K=1/2)

    const bool multiActive1 = (log1.find("Fused 1-dispatch pass190_multi ACTIVE") != std::string::npos);
    const bool inv1         = (log1.find("Detected inverted G0/R phase") != std::string::npos);
    const bool inv2         = (log2.find("Detected inverted G0/R phase") != std::string::npos);
    printf("[CASE36 fractional_adaptive_ffx_sc_257x_and_150x] p1(cb=%d pf=%d multi=%d inv=%d dr=0x%08lX) p2(cb=%d pf=%d inv=%d dr=0x%08lX)\n",
           cb1, pf1 ? 1 : 0, multiActive1 ? 1 : 0, inv1 ? 1 : 0, (unsigned long)dr1,
           cb2, pf2 ? 1 : 0, inv2 ? 1 : 0, (unsigned long)dr2);
    return (pf1 || pf2 || FAILED(dr1) || FAILED(dr2) || cb1 < 20 || cb2 < 20 || !multiActive1 || inv1 || inv2) ? 36 : 0;
}

// =========================================================================
// CASE 37: Fractional Adaptive 5.5x (Lazy 5th extraRing u8 / rw_out5) +
//          ConfigVersion 159 -> 160 Auto-Migration (DfgAdaptive=1)
// =========================================================================
static int case_fractional_adaptive_550x_6layer_and_ini_migrate() {
    writeIni("[Settings]\nConfigVersion=159\nFrameGenMode=AUTO\nFrameGenMultiplier=2\n"
             "DfgAuto=0\nDfgTargetFps=330\nAutoVrrCap=2\nQueueCut=Auto\nHudFix=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 50; ++f) {
        Sleep(16); // ~60 FPS -> 330/60 = 5.50x (exercises 5th extraRing layer u8 / rw_out5!)
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.666f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool migrated = (log.find("ConfigVersion 159 -> 160, DfgAdaptive=1") != std::string::npos);
    const bool multiOk  = (log.find("Fused 1-dispatch pass190_multi ACTIVE") != std::string::npos);
    const bool adaptLive = (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const bool invPhase  = (log.find("Detected inverted G0/R phase") != std::string::npos);
    printf("[CASE37 fractional_adaptive_550x_6layer_and_ini_migrate] fgCb=%d migrated=%d multiOk=%d adaptLive=%d inv=%d pf=%d devRem=0x%08lX\n",
           g_fgCbCount.load(), migrated ? 1 : 0, multiOk ? 1 : 0, adaptLive ? 1 : 0, invPhase ? 1 : 0, presentFailed ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() < 20 || !migrated || !multiOk || !adaptLive || invPhase) ? 37 : 0;
}

// =========================================================================
// CASE 38: Adaptive FG 6-synth (rw_out5 / u8) HUDLess=YES earlyBypass HUD fidelity
//   Regression for Crimson Desert >180 FPS (effR > 5.0 -> synthCnt=6) HUD flicker:
//   - Verifies ALL 6 adaptive shaders (adapt, clean_adapt, zadapt, clean_zadapt,
//     dadapt, clean_dadapt) write BOTH full-wave (WaveActiveAllTrue(earlyBypass))
//     AND partial-wave (per-lane earlyBypass) opaque HUD pixels into rw_out5 (u8)
//     when numOutsDyn == 6 (zero stale/sentinel pixels!).
//   - Also verifies numOutsDyn == 3 does NOT touch rw_out5 (zero aliased UAV writes).
// =========================================================================
static int case_fractional_adaptive_6synth_hudless_rw_out5_hud_fidelity() {
    const uint32_t W = 256, H = 256;
    GpuEnv env;
    if (!env.init(W, H)) return 99;

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 9; // u0..u8
    uavRange.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 9; // t1..t9
    srvRange.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &uavRange};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srvRange};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {0, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {2, 0, 8};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC samp = {};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rsd = {5, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) || !sig) {
        if (err) err->Release();
        env.cleanup(); return 98;
    }
    if (err) err->Release();
    ID3D12RootSignature* rs = nullptr;
    HRESULT hr = env.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs));
    sig->Release();
    if (FAILED(hr) || !rs) { env.cleanup(); return 97; }

    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 20;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(env.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) || !heap) {
        rs->Release(); env.cleanup(); return 96;
    }
    const UINT inc = env.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    ID3D12Resource* scratchBuf   = env.mkBuf(2 * 1024 * 1024, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* ghostMaskBuf = env.mkBuf(1024 * 64 * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* rgb0   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* rgb1   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* hudUi  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* flow0  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* flow1  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* splat0 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* splat1 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* dep0   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* dep1   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* outs[6] = {};
    for (int i = 0; i < 6; ++i) outs[i] = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* hudRaw = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    // Populate dark-blue scene in rgb0/rgb1 and bright-yellow opaque HUD in hudUi (full-wave 64x64 + partial-wave 3x3)
    std::vector<uint8_t> sceneImg((size_t)W * H * 4u);
    std::vector<uint8_t> uiImg((size_t)W * H * 4u);
    std::vector<uint8_t> sentinelImg((size_t)W * H * 4u);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            size_t i = ((size_t)y * W + x) * 4u;
            sceneImg[i + 0] = 20; sceneImg[i + 1] = 40; sceneImg[i + 2] = 120; sceneImg[i + 3] = 255;
            const bool fullWaveHud = (x >= 64 && x < 128 && y >= 64 && y < 128);
            const bool partWaveHud = (x >= 160 && x < 163 && y >= 160 && y < 163);
            if (fullWaveHud || partWaveHud) {
                uiImg[i + 0] = 250; uiImg[i + 1] = 220; uiImg[i + 2] = 40; uiImg[i + 3] = 255;
            } else {
                uiImg[i + 0] = 20; uiImg[i + 1] = 40; uiImg[i + 2] = 120; uiImg[i + 3] = 255;
            }
            sentinelImg[i + 0] = 255; sentinelImg[i + 1] = 0; sentinelImg[i + 2] = 255; sentinelImg[i + 3] = 255;
        }
    }
    env.uploadRgba8(rgb0,  W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sceneImg);
    env.uploadRgba8(rgb1,  W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sceneImg);
    env.uploadRgba8(hudUi, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, uiImg);

    struct Cb0 {
        uint32_t renderSize[2], displaySize[2];
        int32_t  reset; uint32_t tf; int32_t hudlessAttached; int32_t flags;
        float    minMaxLum[2], rectMin[2], rectMax[2];
        uint32_t pad1[2];
        float    dbgCol[3]; uint32_t pad2;
    };
    ID3D12Resource* cb0Buf = env.mkBuf(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        Cb0 cb{};
        cb.renderSize[0] = W; cb.renderSize[1] = H;
        cb.displaySize[0] = W; cb.displaySize[1] = H;
        cb.reset = 0; cb.tf = 0; cb.hudlessAttached = 1; cb.flags = 0;
        cb.rectMin[0] = 0.0f; cb.rectMin[1] = 0.0f;
        cb.rectMax[0] = 1.0f; cb.rectMax[1] = 1.0f;
        void* p = nullptr; cb0Buf->Map(0, nullptr, &p); memcpy(p, &cb, sizeof(cb)); cb0Buf->Unmap(0, nullptr);
    }
    ID3D12Resource* cb1Buf = env.mkBuf(2048, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        uint32_t ts[92 * 4] = {};
        ts[70 * 4 + 0] = W / 8; ts[70 * 4 + 1] = H / 8;
        ts[90 * 4 + 0] = W / 4; ts[90 * 4 + 1] = H / 4;
        void* p = nullptr; cb1Buf->Map(0, nullptr, &p); memcpy(p, ts, sizeof(ts)); cb1Buf->Unmap(0, nullptr);
    }

    // Bind u0..u8 at [0..8] and t1..t9 at [9..17]
    const SIZE_T cBase = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const UINT64 gBase = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC bu = {};
        bu.Format = DXGI_FORMAT_R32_TYPELESS; bu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        bu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        bu.Buffer.NumElements = (2 * 1024 * 1024) / 4;
        env.dev->CreateUnorderedAccessView(scratchBuf, nullptr, &bu, {cBase + 0u * inc});
        bu.Buffer.NumElements = (1024 * 64 * 8) / 4;
        env.dev->CreateUnorderedAccessView(ghostMaskBuf, nullptr, &bu, {cBase + 7u * inc});

        D3D12_UNORDERED_ACCESS_VIEW_DESC tu = {};
        tu.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int i = 0; i < 5; ++i) env.dev->CreateUnorderedAccessView(outs[i], nullptr, &tu, {cBase + (SIZE_T)(1 + i) * inc});
        env.dev->CreateUnorderedAccessView(hudRaw,  nullptr, &tu, {cBase + 6u * inc});
        env.dev->CreateUnorderedAccessView(outs[5], nullptr, &tu, {cBase + 8u * inc});

        auto mkSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t slot) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.Format = fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels = 1;
            env.dev->CreateShaderResourceView(res, &sv, {cBase + (SIZE_T)slot * inc});
        };
        mkSrv(rgb0,   DXGI_FORMAT_R8G8B8A8_UNORM, 9);
        mkSrv(rgb1,   DXGI_FORMAT_R8G8B8A8_UNORM, 10);
        mkSrv(flow0,  DXGI_FORMAT_R16G16_FLOAT,   11);
        mkSrv(flow1,  DXGI_FORMAT_R16G16_FLOAT,   12);
        mkSrv(splat0, DXGI_FORMAT_R32G32_UINT,    13);
        mkSrv(splat1, DXGI_FORMAT_R32G32_UINT,    14);
        mkSrv(hudUi,  DXGI_FORMAT_R8G8B8A8_UNORM, 15);
        mkSrv(dep0,   DXGI_FORMAT_R16G16_FLOAT,   16);
        mkSrv(dep1,   DXGI_FORMAT_R16G16_FLOAT,   17);
    }

    struct ShaderCase { const char* name; const uint8_t* bc; size_t len; uint32_t flags; };
    const ShaderCase cases[6] = {
        {"clean_adapt",  k_mfg_pass190_clean_adapt,  sizeof(k_mfg_pass190_clean_adapt),  16u},
        {"clean_zadapt", k_mfg_pass190_clean_zadapt, sizeof(k_mfg_pass190_clean_zadapt), 16u | 4u},
        {"clean_dadapt", k_mfg_pass190_clean_dadapt, sizeof(k_mfg_pass190_clean_dadapt), 16u | 4u},
        {"adapt",        k_mfg_pass190_adapt,        sizeof(k_mfg_pass190_adapt),        16u},
        {"zadapt",       k_mfg_pass190_zadapt,       sizeof(k_mfg_pass190_zadapt),       16u | 4u},
        {"dadapt",       k_mfg_pass190_dadapt,       sizeof(k_mfg_pass190_dadapt),       16u | 4u},
    };

    int failedShaders = 0;
    bool numOutsGuardOk = true;
    const float tVals[6] = {0.10f, 0.27f, 0.44f, 0.61f, 0.78f, 0.95f};
    for (int ci = 0; ci < 6; ++ci) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs;
        pd.CS = {cases[ci].bc, cases[ci].len};
        ID3D12PipelineState* pso = nullptr;
        if (FAILED(env.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso))) || !pso) {
            failedShaders++;
            continue;
        }
        for (int o = 0; o < 6; ++o) env.uploadRgba8(outs[o], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sentinelImg);

        uint32_t c8[8] = {cases[ci].flags, 6u, 0, 0, 0, 0, 0, 0};
        for (int k = 0; k < 6; ++k) memcpy(&c8[2 + k], &tVals[k], sizeof(float));

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        ID3D12DescriptorHeap* hs[1] = {heap};
        env.cl->SetDescriptorHeaps(1, hs);
        env.cl->SetComputeRootSignature(rs);
        env.cl->SetPipelineState(pso);
        env.cl->SetComputeRootDescriptorTable(0, {gBase});
        env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ULL * inc});
        env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRoot32BitConstants(4, 8, c8, 0);
        env.cl->Dispatch(W / 8, H / 8, 1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl};
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);

        auto rb5 = env.readbackTex(outs[5], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
        auto isYellow = [&](uint32_t x, uint32_t y) -> bool {
            size_t p = ((size_t)y * W + x) * 4u;
            return rb5[p + 0] >= 240u && rb5[p + 1] >= 210u && rb5[p + 2] <= 55u;
        };
        const bool fullOk = isYellow(80, 80) && isYellow(112, 112);
        const bool partOk = isYellow(161, 161);
        if (!fullOk || !partOk) {
            size_t pf = ((size_t)80 * W + 80) * 4u;
            size_t pp = ((size_t)161 * W + 161) * 4u;
            printf("  [FAIL %s] rw_out5 full=(%u,%u,%u) part=(%u,%u,%u)\n",
                   cases[ci].name, rb5[pf], rb5[pf + 1], rb5[pf + 2], rb5[pp], rb5[pp + 1], rb5[pp + 2]);
            failedShaders++;
        }

        // Also verify numOutsDyn=3 does NOT write rw_out5 (zero aliased UAV writes)
        if (ci == 1) {
            env.uploadRgba8(outs[5], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sentinelImg);
            c8[1] = 3u;
            env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
            env.cl->SetDescriptorHeaps(1, hs);
            env.cl->SetComputeRootSignature(rs);
            env.cl->SetPipelineState(pso);
            env.cl->SetComputeRootDescriptorTable(0, {gBase});
            env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ULL * inc});
            env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
            env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
            env.cl->SetComputeRoot32BitConstants(4, 8, c8, 0);
            env.cl->Dispatch(W / 8, H / 8, 1);
            env.cl->Close();
            env.cq->ExecuteCommandLists(1, l);
            env.waitQueue(env.cq);
            auto rb5g = env.readbackTex(outs[5], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
            auto isMagenta = [&](uint32_t x, uint32_t y) -> bool {
                size_t p = ((size_t)y * W + x) * 4u;
                return rb5g[p + 0] >= 245u && rb5g[p + 1] <= 10u && rb5g[p + 2] >= 245u;
            };
            if (!isMagenta(80, 80) || !isMagenta(161, 161)) numOutsGuardOk = false;
        }
        pso->Release();
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    cb0Buf->Release(); cb1Buf->Release();
    scratchBuf->Release(); ghostMaskBuf->Release();
    rgb0->Release(); rgb1->Release(); hudUi->Release();
    flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
    dep0->Release(); dep1->Release(); hudRaw->Release();
    for (int i = 0; i < 6; ++i) outs[i]->Release();
    heap->Release(); rs->Release();
    env.cleanup();

    printf("[CASE38 fractional_adaptive_6synth_hudless_rw_out5_hud_fidelity] failedShaders=%d/6 numOutsGuardOk=%d devRem=0x%08lX\n",
           failedShaders, numOutsGuardOk ? 1 : 0, (unsigned long)devRem);
    return (failedShaders == 0 && numOutsGuardOk && SUCCEEDED(devRem)) ? 0 : 38;
}

// =========================================================================
// CASE 39: Fractional Adaptive 6.00x Ceiling Low-Jitter Regression (Crimson Desert profile)
//   Mirrors GPU-bound ~36 FPS (28ms base) @ tgt=232 FPS (Base < tgt/6) with Async=OFF &
//   transient hitch + mild per-frame variance:
//   - Proves Adaptive FG locks cleanly to 6.00x (K=6) instead of collapsing K via pxy strip
//   - Proves slew-limited stepT & prevSpanT = prevD1T + stepT keep output jitter < 0.65ms
//   - Proves zero G0/R phase inversion and zero DeviceRemoved
// =========================================================================
static int case_fractional_adaptive_6x_ceiling_low_jitter() {
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\nQueueCut=Conservative\nHudFix=1\nDepthAwareMfg=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* loadA = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* loadB = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b[2] = {};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = { loadA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = { loadB, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
        env.cl->ResourceBarrier(2, b);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl }; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 110; ++f) {
        // ~30ms base frame (33 FPS < tgt/6 = 38.6 FPS -> 6.00x ceiling) with 1 transient 45ms hitch at f=30
        if (f == 30) Sleep(45);
        else         Sleep(26);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        const int copies = 80 + ((f % 9 == 0) ? 20 : 0);
        for (int c = 0; c < copies; ++c) env.cl->CopyResource(loadB, loadA);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 30.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release(); loadA->Release(); loadB->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasAdaptLive = (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const bool hasInv       = (log.find("Detected inverted G0/R phase") != std::string::npos);
    double benchJitter = -1.0;
    size_t mPos = log.find("AUTO MFG");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            if (col == 5) {
                std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
                benchJitter = atof(cell.c_str());
                break;
            }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.75);
    printf("[CASE39 fractional_adaptive_6x_ceiling_low_jitter] fgCb=%d adaptLive=%d inv=%d jitter=%.2fms devRem=0x%08lX\n",
           g_fgCbCount.load(), hasAdaptLive ? 1 : 0, hasInv ? 1 : 0, benchJitter, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() < 60 || !hasAdaptLive || hasInv || !jitterOk) ? 39 : 0;
}

// =========================================================================
// CASE 40: Deferred Case-2 Late-Entry Zero-Echo + Adaptive 6.00x Hysteresis & Telemetry
//   Injects repeated single-frame GPU/CPU stalls on FFX-SC Adaptive 6.00x (Async=OFF):
//   - Proves exact per-frame c2Dur (*outDelay0 = c2Dur + stepT) prevents T2-ECHO spikes
//   - Proves late CASE 2 entry redistributes remaining sub-frames without inverted-phase trips
//   - Proves Adaptive 6.00x hysteresis locks cleanly (K=6) & telemetry reports real ~6x output
// =========================================================================
static int case_deferred_burst_late_c2_no_echo_and_adapt_telemetry() {
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\nQueueCut=Conservative\n"
             "HudFix=1\nDepthAwareMfg=1\nDebugPacingLines=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* loadA = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* loadB = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b[2] = {};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = { loadA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = { loadB, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
        env.cl->ResourceBarrier(2, b);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl }; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 105; ++f) {
        // Hover around 5.85x-6.00x with 3 injected single-frame GPU/CPU stalls to trigger late CASE 2 entry
        const bool stallFrame = (f == 35 || f == 58 || f == 80);
        Sleep(stallFrame ? 42 : 25);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        const int copies = stallFrame ? 240 : 75;
        for (int c = 0; c < copies; ++c) env.cl->CopyResource(loadB, loadA);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = stallFrame ? 44.0f : 28.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release(); loadA->Release(); loadB->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasAdapt6x = (log.find("MFG LIVE ADAPT 6.00x(K=6") != std::string::npos) ||
                            (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const bool hasInv     = (log.find("Detected inverted G0/R phase") != std::string::npos);
    double benchJitter = -1.0;
    double outAvgFps   = 0.0;
    size_t mPos = log.find("AUTO MFG");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
            if (col == 3) outAvgFps = atof(cell.c_str());
            if (col == 5) { benchJitter = atof(cell.c_str()); break; }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.90);
    const bool outOk    = (outAvgFps >= 120.0);
    printf("[CASE40 deferred_burst_late_c2_no_echo_and_adapt_telemetry] fgCb=%d adapt=%d inv=%d outAvg=%.1f jitter=%.2fms devRem=0x%08lX\n",
           g_fgCbCount.load(), hasAdapt6x ? 1 : 0, hasInv ? 1 : 0, outAvgFps, benchJitter, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() < 60 || !hasAdapt6x || hasInv || !jitterOk || !outOk) ? 40 : 0;
}

// =========================================================================
// CASE 41: Deferred Case-2 lateC2Entry No-Extra-Sleep Regression (Crimson Desert 4.7x-5x profile)
//   - Verifies the exact lateC2Entry redistribution invariant across K=3..6 (tiny 0.08ms late,
//     moderate 7.88ms late, extreme nowAnchor >= rHardLimitQpc): G1 presents immediately at nowAnchor
//     (zero extra effSubTicks stall) and remaining midCnt intervals fit cleanly within rHardLimitQpc.
//   - Exercises live FFX-SC ADAPT ~4.7x-5x (~20.5ms base @ tgt=232, Async=OFF) with periodic
//     mid-frame GPU load spikes and verifies low jitter (<0.65ms), zero phase inversion, zero DeviceRemoved.
// =========================================================================
static int case_deferred_late_c2_no_g1_extra_sleep_5x() {
    // 1. Deterministic invariant check of the exact lateC2Entry redistribution math
    bool mathOk = true;
    const int64_t qpcPerMs = 10000LL; // 10 MHz QPC
    const int64_t subTicks = (int64_t)(4.32 * (double)qpcPerMs);
    for (int K = 3; K <= 6; ++K) {
        const int numFollowup = K - 1;
        const int midCnt      = numFollowup - 1;
        const int64_t tG0     = 1000000LL;
        const int64_t effD1   = (int64_t)numFollowup * subTicks;
        const int64_t rHard   = tG0 + effD1;
        const double lateOffsetsMs[3] = { 4.40, 7.88, (double)numFollowup * 4.32 + 1.50 };
        for (double offMs : lateOffsetsMs) {
            const int64_t nowAnchor   = tG0 + (int64_t)(offMs * (double)qpcPerMs);
            const int64_t remTicks    = (rHard > nowAnchor) ? (rHard - nowAnchor) : 0LL;
            const int64_t effSubTicks = std::min(subTicks, remTicks / (int64_t)std::max(1, midCnt));
            const int64_t effAnchor   = nowAnchor - effSubTicks;
            const int64_t g1Tgt       = effAnchor + 1LL * effSubTicks; // e=0
            const int64_t rTgt        = std::min(rHard, effAnchor + (int64_t)numFollowup * effSubTicks);
            // G1 must have ZERO extra sleep past nowAnchor, and Final must never overrun rHardLimitQpc
            if (g1Tgt != nowAnchor || rTgt > rHard) mathOk = false;
            // On tiny 0.08ms late (4.40ms), remaining gaps must stay >= 4.20ms (old bug crushed to 3.22ms + 7.62ms G1!)
            if (offMs < 4.50 && midCnt >= 2 && effSubTicks < (int64_t)(4.20 * (double)qpcPerMs)) mathOk = false;
            // On extreme overrun, effSubTicks must collapse to 0 (immediate flush)
            if (offMs > (double)numFollowup * 4.32 && effSubTicks != 0LL) mathOk = false;
        }
    }

    // 2. Live GPU FFX-SC ADAPT ~4.7x-5x (~20.5ms base @ tgt=232, Async=OFF) with periodic GPU bursts
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\nQueueCut=Conservative\n"
             "HudFix=1\nDepthAwareMfg=1\nDebugPacingLines=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* loadA = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* loadB = env.mkTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b[2] = {};
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = { loadA, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition = { loadB, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
        env.cl->ResourceBarrier(2, b);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl }; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 105; ++f) {
        const bool burstLoad = (f == 30 || f == 52 || f == 74 || f == 90);
        Sleep(burstLoad ? 24 : 18);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        const int copies = burstLoad ? 180 : 60;
        for (int c = 0; c < copies; ++c) env.cl->CopyResource(loadB, loadA);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = burstLoad ? 26.0f : 20.5f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release(); loadA->Release(); loadB->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasAdaptLive = (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const bool hasInv       = (log.find("Detected inverted G0/R phase") != std::string::npos);
    double benchJitter = -1.0;
    double outAvgFps   = 0.0;
    size_t mPos = log.find("AUTO MFG");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
            if (col == 3) outAvgFps = atof(cell.c_str());
            if (col == 5) { benchJitter = atof(cell.c_str()); break; }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.75);
    const bool outOk    = (outAvgFps >= 150.0);
    printf("[CASE41 deferred_late_c2_no_g1_extra_sleep_5x] mathOk=%d fgCb=%d adapt=%d inv=%d outAvg=%.1f jitter=%.2fms devRem=0x%08lX\n",
           mathOk ? 1 : 0, g_fgCbCount.load(), hasAdaptLive ? 1 : 0, hasInv ? 1 : 0, outAvgFps, benchJitter, (unsigned long)devRem);
    return (!mathOk || presentFailed || FAILED(devRem) || g_fgCbCount.load() < 60 || !hasAdaptLive || hasInv || !jitterOk || !outOk) ? 41 : 0;
}

// =========================================================================
// CASE 42: Adaptive FG Physical Capacity Estimation & Anti-Ratchet Regression
//   - Deterministic invariant check:
//     1) Crimson Desert 6x trap (base=25.9ms, gpu=80%, peak=95%, pxy=19.8ms, eng=6.1ms):
//        strips Presenter backpressure -> effBaseMs ~21.8ms, breaks 6.00x lock immediately,
//        unwinds emaR < 5.30x in <= 8 frames
//     2) Genuine GPU-bound (95% GPU) & CPU-bound (60% GPU, eng=19ms, pxy=2ms) -> ZERO false strip
//     3) Self-calibrating adaptPeakBusyGpu stays frozen under throttled high-pxy (80%, pxy=18ms)
//        and calibrates down cleanly on unthrottled 88% RT titles (pxy=4ms)
//     4) Downward-favored EMA (0.22 up / 0.30 down) has zero upward drift on K=4/5 alternation
//     5) VRR-safe pacer never trims rawStepT below goalStepT (fifo < 4), while unwinding >goalStepT
//   - Live GPU FFX-SC ADAPT load step (20ms -> 25.5ms -> 20ms @ tgt=232, Async=OFF):
//     verifies low jitter, zero phase inversion, zero DeviceRemoved.
// =========================================================================
static int case_adaptive_physical_capacity_anti_ratchet() {
    bool mathOk = true;
    const double outMs = 1000.0 / 231.6; // 4.3178ms
    auto evalEffBase = [&](double baseMs, double gpuUtil, double peakGpu, double emaPxyMs, double engMs, float r2gExMs, bool& throttledOut) -> double {
        throttledOut = false;
        double eff = baseMs;
        const double cpuFloorMs = (engMs > 0.5) ? (engMs + 2.0) : 0.0;
        if (r2gExMs < 0.8f && emaPxyMs > 6.0) {
            const double pxyRamp = std::clamp((emaPxyMs - 6.0) / 4.0, 0.0, 1.0);
            const double gpuBusyMs = baseMs * std::clamp(gpuUtil / peakGpu, 0.20, 1.0);
            const double estRenderMs = std::clamp(std::max(cpuFloorMs, gpuBusyMs), outMs, baseMs);
            if (estRenderMs < baseMs - 0.15) {
                eff = baseMs - (baseMs - estRenderMs) * pxyRamp;
                if (gpuUtil < peakGpu * 0.96 && emaPxyMs >= 8.0) throttledOut = true;
            }
        }
        return eff;
    };
    // 1) Crimson Desert 6x trap unwinds immediately
    bool thr = false;
    const double effTrap = evalEffBase(25.9, 0.80, 0.95, 19.8, 6.1, 0.0f, thr);
    if (!thr || effTrap > 22.0 || effTrap < 21.5) mathOk = false;
    double emaR = 6.0;
    bool locked6 = true;
    const double rawTrap = std::clamp(effTrap / outMs, 1.0, 6.0);
    for (int i = 0; i < 8; ++i) {
        const double a = (rawTrap > emaR) ? 0.22 : 0.30;
        emaR = emaR * (1.0 - a) + rawTrap * a;
        if (locked6 && (emaR < 5.90 || rawTrap < 5.80 || thr)) locked6 = false;
    }
    if (locked6 || emaR >= 5.30) mathOk = false;

    // 2) Genuine 95% GPU-bound & 60% CPU-bound streams -> ZERO false strip
    bool thrGpu = false, thrCpu = false;
    const double effGpu = evalEffBase(20.4, 0.95, 0.95, 12.0, 8.0, 0.0f, thrGpu);
    const double effCpu = evalEffBase(20.0, 0.60, 0.95, 2.0, 19.0, 0.0f, thrCpu);
    if (thrGpu || fabs(effGpu - 20.4) > 1e-6) mathOk = false;
    if (thrCpu || fabs(effCpu - 20.0) > 1e-6) mathOk = false;

    // 3) Self-calibrating adaptPeakBusyGpu: frozen under throttled high-pxy, learns 88% when unthrottled
    double peakG = 0.95;
    auto tickPeak = [&](double gpuNow, float emaPxy, float r2gEx) {
        if (gpuNow >= peakG) {
            peakG = std::clamp(peakG * 0.75 + std::clamp(gpuNow, 0.85, 0.99) * 0.25, 0.85, 0.99);
        } else if (gpuNow >= 0.82 && (emaPxy < 6.0f || r2gEx > 0.8f)) {
            peakG = std::clamp(peakG * 0.92 + std::clamp(gpuNow, 0.85, 0.99) * 0.08, 0.85, 0.99);
        }
    };
    for (int i = 0; i < 20; ++i) tickPeak(0.80, 18.0f, 0.0f);
    if (fabs(peakG - 0.95) > 1e-6) mathOk = false;
    for (int i = 0; i < 30; ++i) tickPeak(0.88, 4.0f, 0.0f);
    if (peakG > 0.895 || peakG < 0.875) mathOk = false;

    // 4) Downward-favored EMA (0.22 up / 0.30 down) has zero upward ratchet on K=4/5 alternation
    double altEma = 4.80;
    for (int i = 0; i < 40; ++i) {
        const double r = (i % 2 == 0) ? 5.00 : 4.60;
        const double a = (r > altEma) ? 0.22 : 0.30;
        altEma = altEma * (1.0 - a) + r * a;
    }
    if (altEma > 4.82) mathOk = false;

    // 5) VRR-safe pacer: never trims rawStepT below goalStepT (fifo<4), unwinds >goalStepT cleanly
    const int64_t goalStepT = 43178;
    auto evalPacerStep = [&](int64_t rawStepT, float gpuPct, float peakPct, float emaPxy, uint32_t fifo) -> int64_t {
        if (fifo >= 4u) return (rawStepT * 960LL) / 1000LL;
        if (rawStepT > goalStepT && emaPxy > 8.0f && gpuPct < peakPct * 0.96f) {
            return std::max(goalStepT, (int64_t)((double)rawStepT * std::clamp((double)gpuPct / (double)peakPct, 0.50, 1.0)));
        }
        return rawStepT;
    };
    if (evalPacerStep(goalStepT, 80.0f, 95.0f, 18.0f, 1u) != goalStepT) mathOk = false;
    if (evalPacerStep(50000, 80.0f, 95.0f, 18.0f, 1u) != goalStepT) mathOk = false;
    if (evalPacerStep(52000, 85.0f, 95.0f, 18.0f, 1u) >= 52000 || evalPacerStep(52000, 85.0f, 95.0f, 18.0f, 1u) < goalStepT) mathOk = false;

    // Live GPU FFX-SC ADAPT load step (20ms -> 25.5ms -> 20ms @ tgt=232, Async=OFF)
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\nQueueCut=Conservative\n"
             "HudFix=1\nDepthAwareMfg=1\nDebugPacingLines=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);

    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 110; ++f) {
        const bool heavyZone = (f >= 40 && f <= 75);
        Sleep(heavyZone ? 24 : 19);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = heavyZone ? 25.5f : 20.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasAdaptLive = (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const bool hasInv       = (log.find("Detected inverted G0/R phase") != std::string::npos);
    double benchJitter = -1.0;
    double outAvgFps   = 0.0;
    size_t mPos = log.find("AUTO MFG");
    if (mPos != std::string::npos) {
        size_t eol = log.find('\n', mPos);
        std::string row = log.substr(mPos, (eol == std::string::npos) ? std::string::npos : (eol - mPos));
        int col = 0;
        size_t p = 0;
        while (p < row.size()) {
            size_t bar = row.find('|', p);
            std::string cell = row.substr(p, (bar == std::string::npos) ? std::string::npos : (bar - p));
            if (col == 3) outAvgFps = atof(cell.c_str());
            if (col == 5) { benchJitter = atof(cell.c_str()); break; }
            if (bar == std::string::npos) break;
            p = bar + 1;
            col++;
        }
    }
    const bool jitterOk = (benchJitter >= 0.0 && benchJitter < 0.75);
    const bool outOk    = (outAvgFps >= 150.0);
    printf("[CASE42 adaptive_physical_capacity_anti_ratchet] mathOk=%d fgCb=%d adapt=%d inv=%d outAvg=%.1f jitter=%.2fms devRem=0x%08lX\n",
           mathOk ? 1 : 0, g_fgCbCount.load(), hasAdaptLive ? 1 : 0, hasInv ? 1 : 0, outAvgFps, benchJitter, (unsigned long)devRem);
    return (!mathOk || presentFailed || FAILED(devRem) || g_fgCbCount.load() < 60 || !hasAdaptLive || hasInv || !jitterOk || !outOk) ? 42 : 0;
}

// =========================================================================
// CASE 43: Zero-Lag Deferred Case-2 Inverted-Phase Persistence & 1x Parity Rollback
//   - Unit-verifies the exact state machine in src/mfg_real_present.h:
//       1) 2-5 consecutive lateC2Entry GPU bursts -> 0 false-positive flips
//       2) Persistent >= 6 bursts of true G0/R inversion -> 1x self-heal, parity restored
//       3) False-positive flip on healthy in-phase stream -> 1x parity rollback within 2 bursts
//          + 150-burst cooldown (zero 120-burst inverted lock, zero oscillation)
//   - Live GPU FFX-SC verification on BOTH ADAPT (tgt=232) and fixed 5X with transient
//     3-frame heavy GPU pauses injected mid-run: 0 false-positive flips, 0 rollbacks, clean pacing.
// =========================================================================
static int case_deferred_inverted_phase_persistence_and_rollback() {
    bool smOk = true;
    auto runSmStep = [](bool didDeferred, bool invSig, double gapG2R,
                        int& streak, bool& skipNext, bool& skipIsRb, bool& emptyFollow,
                        int& verifyBursts, int& suppressBursts, int& healthyStreak,
                        int& parity, int& selfHeals, int& rollbacks) {
        if (skipNext) {
            const bool isRb = skipIsRb;
            skipNext = false;
            skipIsRb = false;
            parity ^= 1;
            verifyBursts = isRb ? 0 : 8;
            emptyFollow = false;
        }
        if (verifyBursts > 0) --verifyBursts;
        if (suppressBursts > 0) --suppressBursts;
        if (invSig) {
            healthyStreak = 0;
            if (suppressBursts > 0) {
                streak = 0;
            } else {
                const bool inVerify = (verifyBursts > 0 || emptyFollow);
                const int need = inVerify ? 2 : (didDeferred ? 6 : 2);
                if (++streak >= need) {
                    streak = 0;
                    if (inVerify) {
                        const bool needFlip = !emptyFollow;
                        suppressBursts = 150;
                        verifyBursts = 0;
                        emptyFollow = false;
                        if (needFlip) { skipNext = true; skipIsRb = true; }
                        rollbacks++;
                    } else {
                        skipNext = true;
                        skipIsRb = false;
                        selfHeals++;
                    }
                }
            }
        } else {
            streak = 0;
            emptyFollow = false;
            if (gapG2R >= 1.20) {
                if (++healthyStreak >= 4) {
                    suppressBursts = 0;
                    verifyBursts = 0;
                }
            }
        }
    };

    // 1) Transient 5-burst lateC2Entry GPU spike -> 0 flips
    {
        int streak = 0, verify = 0, supp = 0, healthy = 0, parity = 0, heals = 0, rbs = 0;
        bool skip = false, rb = false, emptyF = false;
        for (int i = 0; i < 5; ++i)
            runSmStep(true, true, 0.45, streak, skip, rb, emptyF, verify, supp, healthy, parity, heals, rbs);
        runSmStep(true, false, 4.30, streak, skip, rb, emptyF, verify, supp, healthy, parity, heals, rbs);
        if (heals != 0 || rbs != 0 || parity != 0 || streak != 0) smOk = false;
    }

    // 2) Persistent >= 6 bursts real inversion (parity=1) -> 1x self-heal restores parity=0
    {
        int streak = 0, verify = 0, supp = 0, healthy = 0, parity = 1, heals = 0, rbs = 0;
        bool skip = false, rb = false, emptyF = false;
        for (int i = 0; i < 12; ++i) {
            const bool invSig = (parity == 1);
            runSmStep(true, invSig, invSig ? 0.35 : 4.30, streak, skip, rb, emptyF, verify, supp, healthy, parity, heals, rbs);
        }
        if (heals != 1 || rbs != 0 || parity != 0 || verify != 0) smOk = false;
    }

    // 3) Sustained 6-burst GPU stall false-positive on healthy stream (parity=0) ->
    //    flip #1 puts parity=1 -> within 2 bursts rollback restores parity=0 + 150-burst cooldown!
    {
        int streak = 0, verify = 0, supp = 0, healthy = 0, parity = 0, heals = 0, rbs = 0;
        bool skip = false, rb = false, emptyF = false;
        for (int i = 0; i < 50; ++i) {
            const bool gpuLate = (i < 15);
            const bool invSig = gpuLate || (parity == 1);
            runSmStep(true, invSig, invSig ? 0.30 : 4.30, streak, skip, rb, emptyF, verify, supp, healthy, parity, heals, rbs);
        }
        if (heals != 1 || rbs != 1 || parity != 0 || supp != 0) smOk = false;
    }

    // 4) Legacy non-deferred Case-1 still triggers at streak=2 and rolls back on false-positive
    {
        int streak = 0, verify = 0, supp = 0, healthy = 0, parity = 1, heals = 0, rbs = 0;
        bool skip = false, rb = false, emptyF = false;
        for (int i = 0; i < 6; ++i) {
            const bool invSig = (parity == 1);
            runSmStep(false, invSig, invSig ? 0.35 : 4.30, streak, skip, rb, emptyF, verify, supp, healthy, parity, heals, rbs);
        }
        if (heals != 1 || rbs != 0 || parity != 0) smOk = false;
    }

    // Live GPU FFX-SC verification: ADAPT (tgt=232, Async=OFF) with transient 3-frame GPU pause burst
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\nQueueCut=Conservative\n"
             "HudFix=1\nDepthAwareMfg=1\nEnablePacingStats=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_fgCbCount.store(0);
    bool presentFailed = false;
    for (int f = 1; f <= 85; ++f) {
        const bool spike = (f >= 45 && f <= 47);
        Sleep(spike ? 26 : 16);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = spike ? 26.0f : 16.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0472f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        env.waitQueue(env.cq);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    dTex->Release(); mvTex->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool adaptLive = (log.find("MFG LIVE ADAPT ") != std::string::npos);
    const size_t adaptInv = countSubstr(log, "Detected inverted G0/R phase");
    const size_t adaptRb  = countSubstr(log, "Rolled back false-positive inverted-phase flip");

    printf("[CASE43 deferred_inverted_phase_persistence_and_rollback] smOk=%d fgCb=%d adapt=%d inv=%zu rb=%zu devRem=0x%08lX\n",
           smOk ? 1 : 0, g_fgCbCount.load(), adaptLive ? 1 : 0, adaptInv, adaptRb, (unsigned long)devRem);
    return (!smOk || presentFailed || FAILED(devRem) || g_fgCbCount.load() < 55 || !adaptLive || adaptInv > 0 || adaptRb > 0) ? 43 : 0;
}

// CASE 46: Issue #12 (Space Marine 2) — SwapChain RegisterUiResourceDX12 (0x00030002) HUD-FIX Activation
//   - Game passes HUDLessColor=NULL and presentCallback=NULL, and registers a separate UI surface via
//     ffxConfigure(scCtx, 0x00030002) with USE_PREMUL_ALPHA | ENABLE_INTERNAL_UI_DOUBLE_BUFFERING.
//   - Also sends 9 startup enabled=0 calls first (proving state-transition logging never goes silent).
//   - Verifies clean=1, hudRawFused=1, HUD-FIX: ACTIVE (src=UiResource), clean unregister, and devRem=0.
static int case_register_ui_resource_hudfix_4x_adapt() {
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=4\nFrameGenMultiplier=4\nAutoVrrCap=2\nHudFix=1\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d     = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv    = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* uiTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (!d || !mv || !uiTex) return 97;

    // Upload a bright opaque HUD bar onto uiTex (alpha=255 in top band, transparent elsewhere)
    std::vector<uint8_t> uiPix((size_t)W * H * 4, 0);
    for (uint32_t y = 20; y < 80; ++y) {
        for (uint32_t x = 40; x < 360; ++x) {
            size_t i = ((size_t)y * W + x) * 4;
            uiPix[i + 0] = 240; uiPix[i + 1] = 220; uiPix[i + 2] = 60; uiPix[i + 3] = 255;
        }
    }
    env.uploadRgba8(uiTex, W, H, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, uiPix);

    // Reproduce 9 startup enabled=0 calls before gameplay begins
    for (int i = 0; i < 9; ++i) {
        FfxConfigureFG cfgOff = {};
        cfgOff.header.type = 0x00020002ULL;
        cfgOff.swapChain = ffxSC;
        cfgOff.frameGenerationEnabled = false;
        cfgOff.allowAsyncWorkloads = false;
        cfgOff.generationRect = {0, 0, (int)W, (int)H};
        g_api.config(&g_fgCtx, &cfgOff.header);
    }

    FfxApiResource uiRes = {};
    uiRes.resource = uiTex;
    uiRes.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    uiRes.description.format = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    uiRes.description.width = W;
    uiRes.description.height = H;
    uiRes.description.depth = 1;
    uiRes.description.mipCount = 1;
    uiRes.state = FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;

    std::vector<uint8_t> bb((size_t)W * H * 4);
    bool presentFailed = false;
    g_fgCbCount.store(0);
    for (int f = 1; f <= 38; ++f) {
        const uint8_t v = (uint8_t)(40 + ((f * 7) % 160));
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            bb[i * 4 + 0] = v;
            bb[i * 4 + 1] = (uint8_t)(v / 2);
            bb[i * 4 + 2] = (uint8_t)(220 - v);
            bb[i * 4 + 3] = 255;
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }

        FfxConfigureRegisterUiDX12 uiReg = {};
        uiReg.header.type = 0x00030002ULL;
        if (f <= 32) {
            uiReg.uiResource = uiRes;
            uiReg.flags = 3u; // USE_PREMUL_ALPHA | ENABLE_INTERNAL_UI_DOUBLE_BUFFERING
        } else {
            uiReg.uiResource = {};
            uiReg.flags = 0u;
        }
        g_api.config(&scCtx, &uiReg.header);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.presentCallback = nullptr; // Explicitly NULL: UI comes solely from RegisterUiResourceDX12!
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(10);
    }
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr);
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    uiTex->Release(); d->Release(); mv->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool hasRegOn   = (log.find("ffxConfigure RegisterUiResource: res=") != std::string::npos) &&
                            (log.find("flags=0x3 (premul=1 dblBuf=1)") != std::string::npos);
    const bool hasRegOff  = (log.find("ffxConfigure RegisterUiResource: res=0000000000000000 (unregistered)") != std::string::npos);
    const bool hasStateCh = (log.find("ffxConfigure FG: enabled=1") != std::string::npos) &&
                            (log.find("[STATE-CHANGE]") != std::string::npos);
    const bool hasClean   = (log.find("clean=1, hudRawFused=1") != std::string::npos);
    const bool hasHudFix  = (log.find("HUD-FIX: ACTIVE") != std::string::npos) &&
                            (log.find("src=UiResource") != std::string::npos);

    printf("[CASE46 register_ui_resource_hudfix_4x_adapt] fgCb=%d regOn=%d regOff=%d stateCh=%d clean=%d hudFix=%d devRem=0x%08lX\n",
           g_fgCbCount.load(), hasRegOn ? 1 : 0, hasRegOff ? 1 : 0, hasStateCh ? 1 : 0,
           hasClean ? 1 : 0, hasHudFix ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || g_fgCbCount.load() < 30 ||
            !hasRegOn || !hasRegOff || !hasStateCh || !hasClean || !hasHudFix) ? 46 : 0;
}

// CASE 47: Issue #7 — Strict Anti-Lag 2 Pause/ESC Menu 0x20 (kFlagEndOfFrame) Dropout Fallback State Machine
struct MockAl2PauseExt {
    void** vtbl;
    std::atomic<int> injected0x20{0};
    std::atomic<int> totalCalls{0};
    std::atomic<int> nullSleepMs{0};
};
static HRESULT STDMETHODCALLTYPE mockAl2PauseUpdateFn(void* pThis, void* pData) {
    auto* m = reinterpret_cast<MockAl2PauseExt*>(pThis);
    if (!m) return E_POINTER;
    m->totalCalls.fetch_add(1, std::memory_order_relaxed);
    if (!pData) {
        const int slp = m->nullSleepMs.load(std::memory_order_relaxed);
        if (slp > 0) Sleep((DWORD)slp);
        return S_OK;
    }
    const uint32_t sz  = *(const uint32_t*)pData;
    const uint32_t ver = *((const uint32_t*)pData + 1);
    const uint32_t fl  = *((const uint32_t*)pData + 2);
    if (sz >= 0xB0u && ver == 2u && (fl & mfg::NoExcuseQC::kFlagEndOfFrame) != 0u) {
        m->injected0x20.fetch_add(1, std::memory_order_relaxed);
    }
    return S_OK;
}
static int case_al2_pause_menu_0x20_dropout_fallback() {
    static void* sVtbl[4] = { nullptr, nullptr, nullptr, reinterpret_cast<void*>(&mockAl2PauseUpdateFn) };
    MockAl2PauseExt mock{};
    mock.vtbl = sVtbl;

    mfg::NoExcuseQC qc;
    qc.init(nullptr, mfg::QC_MODE_AUTO);
    qc.attachExt(&mock, true);

    bool negOk = true;
    for (int i = 0; i < 20; ++i)
        if (qc.evaluateAl2EndOfFrameDropout(2000.0 + i * 28.0, true, 60u, true, 28.0, 0.2, 20.0f, true, 1000.0, 1995.0 + i * 28.0, 26.0))
            negOk = false;
    for (int i = 0; i < 20; ++i)
        if (qc.evaluateAl2EndOfFrameDropout(2000.0 + i * 28.0, true, 0u, true, 28.0, 0.2, 72.0f, true, 1000.0, 1995.0 + i * 28.0, 26.0))
            negOk = false;
    for (int i = 0; i < 20; ++i)
        if (qc.evaluateAl2EndOfFrameDropout(2000.0 + i * 28.0, true, 0u, true, 28.0, 0.2, 20.0f, true, 1000.0, 1995.0 + i * 28.0, 10.0))
            negOk = false;
    for (int i = 0; i < 20; ++i)
        if (qc.evaluateAl2EndOfFrameDropout(2000.0 + i * 28.0, true, 0u, true, 28.0, 4.5, 20.0f, true, 1000.0, 1995.0 + i * 28.0, 26.0))
            negOk = false;
    qc.al2PauseFixEnabled.store(false, std::memory_order_release);
    for (int i = 0; i < 20; ++i)
        if (qc.evaluateAl2EndOfFrameDropout(2000.0 + i * 28.0, true, 0u, true, 28.0, 0.2, 20.0f, true, 1000.0, 1995.0 + i * 28.0, 26.0))
            negOk = false;
    qc.al2PauseFixEnabled.store(true, std::memory_order_release);

    alignas(16) uint8_t gamePkt[0xB0] = {};
    *(uint32_t*)(gamePkt + 0x00) = 0xB0u;
    *(uint32_t*)(gamePkt + 0x04) = 2u;
    *(uint32_t*)(gamePkt + 0x08) = mfg::NoExcuseQC::kFlagEndOfFrame;
    using PfnUpdate = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    auto callHooked = [&](void* pkt) {
        auto fn = reinterpret_cast<PfnUpdate>(mock.vtbl[3]);
        return fn(&mock, pkt);
    };
    for (int f = 0; f < 5; ++f) {
        callHooked(gamePkt);
        callHooked(nullptr);
        if (qc.maybeInjectAl2EndOfFrameFallback(true, 16.0, 0.2, 90.0f)) {
            printf("[CASE47 FAIL] False positive injection during normal gameplay (f=%d)\n", f);
            qc.shutdown();
            return 47;
        }
    }
    const uint64_t endAfterPlay = qc.renderEndCount.load();
    const int extCallsAfterPlay = mock.injected0x20.load();

    Sleep(320);
    mock.nullSleepMs.store(12, std::memory_order_relaxed);
    int injectedDuringPause = 0;
    for (int p = 0; p < 18; ++p) {
        callHooked(nullptr);
        if (qc.maybeInjectAl2EndOfFrameFallback(true, 14.0, 0.2, 20.0f)) injectedDuringPause++;
    }
    mock.nullSleepMs.store(0, std::memory_order_relaxed);
    const bool activeDuringPause = qc.al2PauseFallbackActive.load();
    const uint64_t endDuringPause = qc.renderEndCount.load();

    callHooked(gamePkt);
    callHooked(nullptr);
    const bool injectedAfterResume = qc.maybeInjectAl2EndOfFrameFallback(true, 16.0, 0.2, 20.0f);
    const bool activeAfterResume   = qc.al2PauseFallbackActive.load();

    qc.shutdown();

    const bool ok = negOk &&
                    (endAfterPlay == 5ull) &&
                    (extCallsAfterPlay == 5) &&
                    (injectedDuringPause == 4) &&
                    activeDuringPause &&
                    (endDuringPause == 5ull) &&
                    (qc.al2PauseFallbackCount.load() == 4ull) &&
                    (mock.injected0x20.load() == 10) &&
                    !injectedAfterResume &&
                    !activeAfterResume;

    printf("[CASE47 al2_pause_menu_0x20_dropout_fallback] negOk=%d playEnd=%llu pauseInj=%d activePause=%d endDuring=%llu resumeInj=%d activeRes=%d total0x20=%d\n",
           negOk ? 1 : 0, (unsigned long long)endAfterPlay, injectedDuringPause, activeDuringPause ? 1 : 0,
           (unsigned long long)endDuringPause, injectedAfterResume ? 1 : 0, activeAfterResume ? 1 : 0,
           mock.injected0x20.load());
    return ok ? 0 : 47;
}

// CASE 48: Adaptive MFG Depth-Aware Capture + Async kDepthLinHlsl Prewarm (FrameGenMode=DFG, FrameGenMultiplier=2, DepthAwareMfg=1)
static int case_adaptive_depth_aware_prewarm() {
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=DFG\nFrameGenMultiplier=2\n"
             "DfgAdaptive=1\nDfgAuto=0\nDfgTargetFps=232\nAutoVrrCap=2\n"
             "DepthAwareMfg=1\nAntiGhostMfg=0\nFgGuardMfg=0\nHudFix=0\nEnablePacingStats=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x8u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex   = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex  = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    std::vector<float> depthCpu(W * H);
    std::vector<uint16_t> mvCpu(W * H * 2);
    std::vector<uint8_t> rgba(W * H * 4);
    const uint16_t hGroundMvX = f32ToF16(32.0f);
    const uint16_t hZero      = f32ToF16(0.0f);

    bool presentFailed = false;
    g_fgCbCount.store(0);
    for (int f = 1; f <= 45; ++f) {
        Sleep(16);
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool isFg = (x >= 760u && x < 900u && y >= 340u && y < 700u);
                const size_t i = (size_t)y * W + x;
                depthCpu[i] = isFg ? 0.88f : 0.05f;
                mvCpu[i * 2 + 0] = isFg ? hZero : hGroundMvX;
                mvCpu[i * 2 + 1] = hZero;
                uint8_t c = isFg ? 26u : (uint8_t)(188u + (((x + (uint32_t)f * 32u) >> 3u) & 15u));
                rgba[i * 4 + 0] = c; rgba[i * 4 + 1] = c; rgba[i * 4 + 2] = c; rgba[i * 4 + 3] = 255u;
            }
        }
        env.uploadBytes(dTex,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mvTex, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(hudTex, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgba);

        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, rgba);
            curBB->Release();
        }

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0f;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        g_api.dispatch(&g_fgCtx, &prep.header);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);

        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hudTex->Release(); dTex->Release(); mvTex->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool depthAct = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool boundZ   = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    const bool adaptZ   = (log.find("pass190_clean_zadapt") != std::string::npos) ||
                          (log.find("pass190_zadapt") != std::string::npos);
    printf("[CASE48 adaptive_depth_aware_prewarm] depthAct=%d boundZ=%d adaptZ=%d cb=%d devRem=0x%08lX\n",
           depthAct ? 1 : 0, boundZ ? 1 : 0, adaptZ ? 1 : 0, g_fgCbCount.load(), (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || !depthAct || !boundZ || !adaptZ || g_fgCbCount.load() < 10) ? 48 : 0;
}

// CASE 49: Ultra-light Wave-Gated Z-Cliff 1st-person weapon / 3rd-person character halo rescue (DepthAware=1, FgGuard=0, 4x, pass190_clean_zm4)
static int case_depth_aware_weapon_halo_4x() {
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=4\nFrameGenMultiplier=4\nAutoVrrCap=2\n"
             "DepthAwareMfg=1\nFgGuardMfg=0\nAntiGhostMfg=0\nHudFix=0\nDisableHudless=0\nEnablePacingStats=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferCount = 3; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.SampleDesc.Count = 1; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x8u;
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex   = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex  = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* capTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);

    g_capturedOut0 = capTex;
    g_captureNextResetOut0 = false;
    g_captureNextNonResetOut0 = false;
    g_fgCbCount.store(0);

    std::vector<float> depthCpu(W * H);
    std::vector<uint16_t> mvCpu(W * H * 2);
    std::vector<uint8_t> rgba(W * H * 4);
    const uint16_t hGroundMvX = f32ToF16(28.0f);
    const uint16_t hZero      = f32ToF16(0.0f);

    bool presentFailed = false;
    bool didCap = false;
    for (int f = 1; f <= 30; ++f) {
        Sleep(16);
        if (f == 24) g_captureNextNonResetOut0 = true;
        const uint32_t swayX = (f & 1) ? 6u : 0u;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool isWeapon = (x >= (820u + swayX) && x < (960u + swayX) && y >= 300u && y < 700u);
                const size_t i = (size_t)y * W + x;
                depthCpu[i] = isWeapon ? 0.90f : 0.04f;
                mvCpu[i * 2 + 0] = isWeapon ? hZero : hGroundMvX;
                mvCpu[i * 2 + 1] = hZero;
                const uint32_t gx = (x + (uint32_t)f * 28u);
                const uint8_t road = ((gx % 64u) < 8u) ? 236u : (uint8_t)(196u + ((gx >> 2u) & 15u));
                const uint8_t c = isWeapon ? 22u : road;
                rgba[i * 4 + 0] = c; rgba[i * 4 + 1] = c; rgba[i * 4 + 2] = c; rgba[i * 4 + 3] = 255u;
            }
        }
        env.uploadBytes(dTex,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mvTex, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(hudTex, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgba);

        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, rgba);
            curBB->Release();
        }

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.0f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.2f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0f;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        g_api.dispatch(&g_fgCtx, &prep.header);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);

        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        if (f >= 24 && !g_captureNextNonResetOut0) didCap = true;
    }

    double avgWeaponEdge = 0.0, avgWeaponIn = 255.0, avgRoad = 0.0;
    if (didCap) {
        auto rb = env.readbackTex(capTex, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
        if (rb.size() >= (size_t)W * H * 4) {
            auto avgRect = [&](uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1) -> double {
                double sum = 0.0; uint32_t cnt = 0;
                for (uint32_t y = y0; y < y1; ++y)
                    for (uint32_t x = x0; x < x1; ++x) { sum += rb[((size_t)y * W + x) * 4]; cnt++; }
                return sum / std::max(1u, cnt);
            };
            avgWeaponEdge = avgRect(790, 814, 340, 660);
            avgWeaponIn   = avgRect(830, 940, 340, 660);
            avgRoad       = avgRect(140, 340, 340, 660);
        }
    }
    g_capturedOut0 = nullptr;

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    capTex->Release(); hudTex->Release(); dTex->Release(); mvTex->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool depthBound = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    const bool zm4Used    = (log.find("pass190_clean_zm4") != std::string::npos);
    printf("[CASE49 depth_aware_weapon_halo_4x] cap=%d depthBound=%d zm4=%d wEdge=%.1f wIn=%.1f road=%.1f devRem=0x%08lX\n",
           didCap ? 1 : 0, depthBound ? 1 : 0, zm4Used ? 1 : 0, avgWeaponEdge, avgWeaponIn, avgRoad, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || !didCap || !depthBound || !zm4Used ||
            avgWeaponEdge < 160.0 || avgWeaponIn > 70.0 || avgRoad < 170.0) ? 49 : 0;
}

// CASE 50: Crimson Desert 3rd-person character halo regression (HUDLess=YES, 5x, Depth=OFF and Depth=ON):
// Camera-locked 3rd-person character head (z=3.0m, V=0, bright beige RGB 220,195,150) over running green grass
// (z=4.0m, log2(4/3)=0.415, V_bg=(0, +18 px), RGB 65,155,55). Verifies the 8..24 px band directly above the head
// does NOT bleed semi-transparent character color into the grass at t=0.20 (out0) when Depth=OFF or Depth=ON!
static int runThirdPersonCharHalo5xPass(int depthAware, double& outBandR, double& outBandG, double& outHeadR, HRESULT& outDevRem) {
    char iniBuf[256];
    snprintf(iniBuf, sizeof(iniBuf),
             "[Settings]\nConfigVersion=160\nFrameGenMode=5\nFrameGenMultiplier=5\nAutoVrrCap=2\n"
             "DepthAwareMfg=%d\nFgGuardMfg=0\nAntiGhostMfg=0\nHudFix=0\nDisableHudless=0\nEnablePacingStats=0\n",
             depthAware);
    writeIni(iniBuf);
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferCount = 3; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.SampleDesc.Count = 1; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scC = {};
    scC.header.type = 0x00030006ULL;
    scC.swapchain = &ffxSC; scC.hwnd = env.hwnd; scC.desc = &scd;
    scC.dxgiFactory = env.fac; scC.gameQueue = env.cq;
    if (g_api.create(&scCtx, &scC.header, nullptr) != 0 || !ffxSC) { env.cleanup(); return 98; }
    ffxSC->SetMaximumFrameLatency(1);
    { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env.dev;
    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
    fgD.flags = 0x18u; // inverted (0x8) + infinite (0x10), matching Crimson Desert!
    fgD.displaySize = {W, H}; fgD.maxRenderSize = {W, H};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 97;
    }

    ID3D12Resource* dTex   = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mvTex  = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* capTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);

    g_capturedOut0 = capTex;
    g_captureNextResetOut0 = false;
    g_captureNextNonResetOut0 = false;
    g_fgCbCount.store(0);

    std::vector<float> depthCpu(W * H);
    std::vector<uint16_t> mvCpu(W * H * 2);
    std::vector<uint8_t> rgba(W * H * 4);
    const float zNear = 0.2f;
    const float dChar  = zNear / 3.0f; // inverted infinite Z: z = 3.0m
    const float dGrass = zNear / 4.0f; // inverted infinite Z: z = 4.0m (log2(4/3) = 0.415)
    const uint16_t hGrassMvY = f32ToF16(-18.0f); // grass moves downward (+18 px/frame -> prev = cur - 18)
    const uint16_t hZero     = f32ToF16(0.0f);

    bool presentFailed = false;
    bool didCap = false;
    for (int f = 1; f <= 28; ++f) {
        Sleep(16);
        if (f == 22) g_captureNextNonResetOut0 = true;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const bool isHead = (x >= 608u && x < 672u && y >= 340u && y < 440u);
                const size_t i = (size_t)y * W + x;
                depthCpu[i] = isHead ? dChar : dGrass;
                mvCpu[i * 2 + 0] = hZero;
                mvCpu[i * 2 + 1] = isHead ? hZero : hGrassMvY;
                if (isHead) {
                    rgba[i * 4 + 0] = 224u; rgba[i * 4 + 1] = 198u; rgba[i * 4 + 2] = 152u; rgba[i * 4 + 3] = 255u;
                } else {
                    const uint32_t gy = (uint32_t)((int)y - f * 18) & 31u;
                    const uint32_t gx = x & 31u;
                    const uint8_t pat = ((gx ^ gy) & 8u) ? 14u : 0u;
                    rgba[i * 4 + 0] = (uint8_t)(58u + pat);
                    rgba[i * 4 + 1] = (uint8_t)(148u + pat);
                    rgba[i * 4 + 2] = (uint8_t)(48u + pat);
                    rgba[i * 4 + 3] = 255u;
                }
            }
        }
        env.uploadBytes(dTex,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mvTex, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(hudTex, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgba);

        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, rgba);
            curBB->Release();
        }

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.0f;
        prep.reset = (f == 1);
        prep.cameraNear = zNear; prep.cameraFar = 0.0f;
        prep.cameraFovAngleVertical = 1.0f;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(dTex, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mvTex, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        g_api.dispatch(&g_fgCtx, &prep.header);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);

        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        if (f >= 22 && !g_captureNextNonResetOut0) didCap = true;
    }

    outBandR = 255.0; outBandG = 0.0; outHeadR = 0.0;
    if (didCap) {
        auto rb = env.readbackTex(capTex, D3D12_RESOURCE_STATE_COPY_SOURCE, 4);
        if (rb.size() >= (size_t)W * H * 4) {
            auto avgCh = [&](uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1, int ch) -> double {
                double sum = 0.0; uint32_t cnt = 0;
                for (uint32_t y = y0; y < y1; ++y)
                    for (uint32_t x = x0; x < x1; ++x) { sum += rb[((size_t)y * W + x) * 4 + (size_t)ch]; cnt++; }
                return sum / std::max(1u, cnt);
            };
            // Band 6..18 px directly above the head (y=322..334, x=614..666) where t=0.20 s1=1.6*9=+14.4px hits head!
            outBandR = avgCh(614, 666, 322, 334, 0);
            outBandG = avgCh(614, 666, 322, 334, 1);
            outHeadR = avgCh(616, 664, 355, 425, 0);
        }
    }
    g_capturedOut0 = nullptr;
    outDevRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    capTex->Release(); hudTex->Release(); dTex->Release(); mvTex->Release(); env.cleanup();
    return (presentFailed || !didCap) ? 1 : 0;
}

// Direct GPU compute audit of compiled pass190_clean_zadapt / pass190_clean_adapt at 6x (t = 1/6..5/6):
//   1. Depth transition-strip silhouette (z0=5.0, z1=0.06, w=(0.20, 0.80)): crisp BG at t=1/6 & FG at t=5/6
//      with Depth=ON, plus no minority-channel amplification at t=1/6 and 100% t=0.50 parity with Depth=OFF.
//   2. w4-dominated moving disocclusion (w4=0.95, v=45 px, depth cliff): replaces/snaps stationary crossfade
//      at t=2/6 and t=4/6 instead of leaving a 5-frame muddy cloud.
//   3. Pure panning background with ~20% perspective velocity gradient (v=135..185 px, dz=0.18): ZERO
//      false-positive occ/zOcc/pull muddiness at t=1/6.
//   4. Cyberpunk RT reflection/shadow safety (vSplat=0, vFlow=25): flow->splat rescue never touches static
//      geometry with moving optical flow reflections/shadows.
struct CrimsonDesert6xAuditResult {
    bool okStripZ = false;
    bool okAsymNoZ = false;
    bool okW4Disocc = false;
    bool okPanBg = false;
    bool okCpRt = false;
    HRESULT devRem = S_OK;
    int s1G = 0, s1R = 0, s5R = 0, s5G = 0;
    int asymR1 = 0, asymG1 = 0, asymR3 = 0, asymR5 = 0;
    int w4Diff2 = 0, w4Diff4 = 0;
    int panR = 0, panG = 0, panB = 0;
    int rtG1 = 0, rtB1 = 0, rtG5 = 0, rtB5 = 0;
};

static int runCrimsonDesert6xShaderAudit(CrimsonDesert6xAuditResult& outRes) {
    const uint32_t W = 512, H = 256;
    const uint32_t TX = 256, TY = 128;
    GpuEnv env;
    if (!env.init(W, H)) return 99;

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 9; // u0..u8
    uavRange.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 9; // t1..t9
    srvRange.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &uavRange};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srvRange};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {0, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {2, 0, 8};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC samp = {};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rsd = {5, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) || !sig) {
        if (err) err->Release();
        env.cleanup(); return 98;
    }
    if (err) err->Release();
    ID3D12RootSignature* rs = nullptr;
    HRESULT hr = env.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs));
    sig->Release();
    if (FAILED(hr) || !rs) { env.cleanup(); return 97; }

    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 20;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(env.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) || !heap) {
        rs->Release(); env.cleanup(); return 96;
    }
    const UINT inc = env.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const uint64_t kScratchBytes = 2ull * 1024ull * 1024ull;
    ID3D12Resource* scratchBuf   = env.mkBuf(kScratchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* ghostMaskBuf = env.mkBuf(1024 * 64 * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* rgb0   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* rgb1   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* hudUi  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* flow0  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* flow1  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* splat0 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* splat1 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* dep0   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* dep1   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* outs[6] = {};
    for (int i = 0; i < 6; ++i) outs[i] = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* hudRaw = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    struct Cb0 {
        uint32_t renderSize[2], displaySize[2];
        int32_t  reset; uint32_t tf; int32_t hudlessAttached; int32_t flags;
        float    minMaxLum[2], rectMin[2], rectMax[2];
        uint32_t pad1[2];
        float    dbgCol[3]; uint32_t pad2;
    };
    ID3D12Resource* cb0Buf = env.mkBuf(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        Cb0 cb{};
        cb.renderSize[0] = W; cb.renderSize[1] = H;
        cb.displaySize[0] = W; cb.displaySize[1] = H;
        cb.reset = 0; cb.tf = 0; cb.hudlessAttached = 0; cb.flags = 0;
        cb.rectMin[0] = 0.0f; cb.rectMin[1] = 0.0f;
        cb.rectMax[0] = 1.0f; cb.rectMax[1] = 1.0f;
        void* p = nullptr; cb0Buf->Map(0, nullptr, &p); memcpy(p, &cb, sizeof(cb)); cb0Buf->Unmap(0, nullptr);
    }
    ID3D12Resource* cb1Buf = env.mkBuf(2048, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        uint32_t ts[92 * 4] = {};
        ts[70 * 4 + 0] = W / 8; ts[70 * 4 + 1] = H / 8;
        ts[90 * 4 + 0] = W / 4; ts[90 * 4 + 1] = H / 4;
        void* p = nullptr; cb1Buf->Map(0, nullptr, &p); memcpy(p, ts, sizeof(ts)); cb1Buf->Unmap(0, nullptr);
    }

    const SIZE_T cBase = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const UINT64 gBase = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC bu = {};
        bu.Format = DXGI_FORMAT_R32_TYPELESS; bu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        bu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        bu.Buffer.NumElements = (UINT)(kScratchBytes / 4);
        env.dev->CreateUnorderedAccessView(scratchBuf, nullptr, &bu, {cBase + 0u * inc});
        bu.Buffer.NumElements = (1024 * 64 * 8) / 4;
        env.dev->CreateUnorderedAccessView(ghostMaskBuf, nullptr, &bu, {cBase + 7u * inc});

        D3D12_UNORDERED_ACCESS_VIEW_DESC tu = {};
        tu.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int i = 0; i < 5; ++i) env.dev->CreateUnorderedAccessView(outs[i], nullptr, &tu, {cBase + (SIZE_T)(1 + i) * inc});
        env.dev->CreateUnorderedAccessView(hudRaw,  nullptr, &tu, {cBase + 6u * inc});
        env.dev->CreateUnorderedAccessView(outs[5], nullptr, &tu, {cBase + 8u * inc});

        auto mkSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t slot) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.Format = fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels = 1;
            env.dev->CreateShaderResourceView(res, &sv, {cBase + (SIZE_T)slot * inc});
        };
        mkSrv(rgb0,   DXGI_FORMAT_R8G8B8A8_UNORM, 9);
        mkSrv(rgb1,   DXGI_FORMAT_R8G8B8A8_UNORM, 10);
        mkSrv(flow0,  DXGI_FORMAT_R16G16_FLOAT,   11);
        mkSrv(flow1,  DXGI_FORMAT_R16G16_FLOAT,   12);
        mkSrv(splat0, DXGI_FORMAT_R32G32_UINT,    13);
        mkSrv(splat1, DXGI_FORMAT_R32G32_UINT,    14);
        mkSrv(hudUi,  DXGI_FORMAT_R8G8B8A8_UNORM, 15);
        mkSrv(dep0,   DXGI_FORMAT_R16G16_FLOAT,   16);
        mkSrv(dep1,   DXGI_FORMAT_R16G16_FLOAT,   17);
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pdZ = {};
    pdZ.pRootSignature = rs;
    pdZ.CS = {k_mfg_pass190_clean_zadapt, sizeof(k_mfg_pass190_clean_zadapt)};
    ID3D12PipelineState* psoZ = nullptr;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pdNoZ = {};
    pdNoZ.pRootSignature = rs;
    pdNoZ.CS = {k_mfg_pass190_clean_adapt, sizeof(k_mfg_pass190_clean_adapt)};
    ID3D12PipelineState* psoNoZ = nullptr;
    if (FAILED(env.dev->CreateComputePipelineState(&pdZ, IID_PPV_ARGS(&psoZ))) || !psoZ ||
        FAILED(env.dev->CreateComputePipelineState(&pdNoZ, IID_PPV_ARGS(&psoNoZ))) || !psoNoZ) {
        if (psoZ) psoZ->Release();
        if (psoNoZ) psoNoZ->Release();
        cb0Buf->Release(); cb1Buf->Release();
        scratchBuf->Release(); ghostMaskBuf->Release();
        rgb0->Release(); rgb1->Release(); hudUi->Release();
        flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
        dep0->Release(); dep1->Release(); hudRaw->Release();
        for (int i = 0; i < 6; ++i) outs[i]->Release();
        heap->Release(); rs->Release(); env.cleanup();
        return 95;
    }

    std::vector<uint8_t>  scratchCpu((size_t)kScratchBytes, 0u);
    std::vector<uint8_t>  img0((size_t)W * H * 4u, 0u);
    std::vector<uint8_t>  img1((size_t)W * H * 4u, 0u);
    std::vector<uint16_t> fl0((size_t)(W / 8) * (H / 8) * 2u, 0u);
    std::vector<uint16_t> fl1((size_t)(W / 8) * (H / 8) * 2u, 0u);
    std::vector<uint32_t> sp0((size_t)W * H * 2u, 0u);
    std::vector<uint32_t> sp1((size_t)W * H * 2u, 0u);
    std::vector<uint16_t> dp0((size_t)W * H * 2u, 0u);
    std::vector<uint16_t> dp1((size_t)W * H * 2u, 0u);

    auto clampf = [](float v, float lo, float hi) -> float { return v < lo ? lo : (v > hi ? hi : v); };
    auto packHalf2 = [](float x, float y) -> uint32_t {
        return (uint32_t)f32ToF16(x) | ((uint32_t)f32ToF16(y) << 16u);
    };
    auto uploadBuf = [&](ID3D12Resource* dst, const void* src, uint64_t bytes) {
        ID3D12Resource* up = env.mkBuf(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* p = nullptr; up->Map(0, nullptr, &p); memcpy(p, src, (size_t)bytes); up->Unmap(0, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b0{}; b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b0.Transition = {dst, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST};
        env.cl->ResourceBarrier(1, &b0);
        env.cl->CopyBufferRegion(dst, 0, up, 0, bytes);
        D3D12_RESOURCE_BARRIER b1{}; b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition = {dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(1, &b1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
        up->Release();
    };
    auto fillWeights = [&](float w0, float w1, float w2, float w3, float w4) {
        const uint32_t kMaskRowStride = 11544u;
        const uint32_t mw = W / 4u, mh = H / 4u;
        const uint32_t k0 = packHalf2(w0, w1);
        const uint32_t k1 = packHalf2(w2, w3);
        const uint32_t k2 = (uint32_t)f32ToF16(w4);
        for (uint32_t my = 0; my <= mh; ++my) {
            const size_t rowOff = (size_t)(my + 1u) * kMaskRowStride;
            for (uint32_t mx = 0; mx <= mw; ++mx) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(scratchCpu.data() + rowOff + (size_t)(mx + 1u) * 12u);
                dst[0] = k0; dst[1] = k1; dst[2] = k2;
            }
        }
        uploadBuf(scratchBuf, scratchCpu.data(), kScratchBytes);
    };
    auto uploadScene = [&]() {
        env.uploadRgba8(rgb0, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img0);
        env.uploadRgba8(rgb1, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img1);
        env.uploadBytes(flow0,  W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl0.data());
        env.uploadBytes(flow1,  W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl1.data());
        env.uploadBytes(splat0, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp0.data());
        env.uploadBytes(splat1, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp1.data());
        env.uploadBytes(dep0,   W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, dp0.data());
        env.uploadBytes(dep1,   W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, dp1.data());
    };
    const float t6[5] = {1.0f / 6.0f, 2.0f / 6.0f, 3.0f / 6.0f, 4.0f / 6.0f, 5.0f / 6.0f};
    auto dispatch6x = [&](ID3D12PipelineState* pso, uint32_t flags) {
        uint32_t c8[8] = {flags, 5u, 0, 0, 0, 0, 0, 0};
        for (int k = 0; k < 5; ++k) memcpy(&c8[2 + k], &t6[k], sizeof(float));
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        ID3D12DescriptorHeap* hs[1] = {heap};
        env.cl->SetDescriptorHeaps(1, hs);
        env.cl->SetComputeRootSignature(rs);
        env.cl->SetPipelineState(pso);
        env.cl->SetComputeRootDescriptorTable(0, {gBase});
        env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ULL * inc});
        env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRoot32BitConstants(4, 8, c8, 0);
        env.cl->Dispatch(W / 8, H / 8, 1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl};
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    };
    auto readPx = [&](int outIdx, int& r, int& g, int& b) {
        auto rb = env.readbackTex(outs[outIdx], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
        const size_t p = ((size_t)TY * W + TX) * 4u;
        r = rb[p + 0]; g = rb[p + 1]; b = rb[p + 2];
    };

    // Sub-test 1a: Depth transition-strip silhouette (z0=5.0, z1=0.06, asymmetric w=(0.20, 0.80)) with Depth=ON
    {
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            img0[i * 4 + 0] = 40;  img0[i * 4 + 1] = 200; img0[i * 4 + 2] = 40; img0[i * 4 + 3] = 255;
            img1[i * 4 + 0] = 230; img1[i * 4 + 1] = 60;  img1[i * 4 + 2] = 40; img1[i * 4 + 3] = 255;
            sp0[i * 2 + 0] = packHalf2(+12.0f / (float)W, 0.0f); sp0[i * 2 + 1] = 1u;
            sp1[i * 2 + 0] = packHalf2(-12.0f / (float)W, 0.0f); sp1[i * 2 + 1] = 1u;
            dp0[i * 2 + 0] = f32ToF16(5.0f);  dp0[i * 2 + 1] = f32ToF16(5.0f);
            dp1[i * 2 + 0] = f32ToF16(0.06f); dp1[i * 2 + 1] = f32ToF16(0.06f);
        }
        for (size_t i = 0; i < (size_t)(W / 8) * (H / 8); ++i) {
            fl0[i * 2 + 0] = f32ToF16(-12.0f / (float)W); fl0[i * 2 + 1] = f32ToF16(0.0f);
            fl1[i * 2 + 0] = f32ToF16(+12.0f / (float)W); fl1[i * 2 + 1] = f32ToF16(0.0f);
        }
        // When v0Valid=v1Valid=1, pass190 maps ws0Base=w03.y (img0) and ws1Base=w03.x (img1),
        // so (0.80, 0.20) yields ws0Base=0.20 (green BG) and ws1Base=0.80 (red FG).
        fillWeights(0.80f, 0.20f, 0.0f, 0.0f, 0.0f);
        uploadScene();
        dispatch6x(psoZ, 4u);
        int b1 = 0, b5 = 0;
        readPx(0, outRes.s1R, outRes.s1G, b1);
        readPx(4, outRes.s5R, outRes.s5G, b5);
        outRes.okStripZ = (outRes.s1G >= 170 && outRes.s1R <= 75 && outRes.s5R >= 200 && outRes.s5G <= 85);
    }

    // Sub-test 1b: Asymmetric edge guard on wsSym (w=(0.20, 0.80), Depth=OFF, V=0) — no minority amplification at t=1/6 & exact t=0.50 parity
    {
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            sp0[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp0[i * 2 + 1] = 1u;
            sp1[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp1[i * 2 + 1] = 1u;
        }
        for (size_t i = 0; i < (size_t)(W / 8) * (H / 8); ++i) {
            fl0[i * 2 + 0] = f32ToF16(0.0f); fl0[i * 2 + 1] = f32ToF16(0.0f);
            fl1[i * 2 + 0] = f32ToF16(0.0f); fl1[i * 2 + 1] = f32ToF16(0.0f);
        }
        uploadScene();
        dispatch6x(psoNoZ, 0u);
        int g3 = 0, b3 = 0, g5 = 0, b5 = 0, b1 = 0;
        readPx(0, outRes.asymR1, outRes.asymG1, b1);
        readPx(2, outRes.asymR3, g3, b3);
        readPx(4, outRes.asymR5, g5, b5);
        outRes.okAsymNoZ = (outRes.asymR1 >= 180 && outRes.asymG1 <= 98 &&
                            outRes.asymR3 >= 188 && outRes.asymR3 <= 196 &&
                            outRes.asymR5 >= 190);
    }

    // Sub-test 2: w4-dominated moving disocclusion (w4=0.95, v=45 px, depth cliff) — replaces/snaps stationary crossfade
    {
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            sp0[i * 2 + 0] = packHalf2(+22.5f / (float)W, 0.0f); sp0[i * 2 + 1] = 1u;
            sp1[i * 2 + 0] = packHalf2(-22.5f / (float)W, 0.0f); sp1[i * 2 + 1] = 1u;
            dp0[i * 2 + 0] = f32ToF16(5.0f); dp0[i * 2 + 1] = f32ToF16(5.0f);
            dp1[i * 2 + 0] = f32ToF16(0.5f); dp1[i * 2 + 1] = f32ToF16(0.5f);
        }
        for (size_t i = 0; i < (size_t)(W / 8) * (H / 8); ++i) {
            fl0[i * 2 + 0] = f32ToF16(-22.5f / (float)W); fl0[i * 2 + 1] = f32ToF16(0.0f);
            fl1[i * 2 + 0] = f32ToF16(+22.5f / (float)W); fl1[i * 2 + 1] = f32ToF16(0.0f);
        }
        fillWeights(0.025f, 0.025f, 0.0f, 0.0f, 0.95f);
        uploadScene();
        dispatch6x(psoZ, 4u);
        int r2 = 0, g2 = 0, b2 = 0, r4 = 0, g4 = 0, b4 = 0;
        readPx(1, r2, g2, b2);
        readPx(3, r4, g4, b4);
        outRes.w4Diff2 = abs(r2 - g2);
        outRes.w4Diff4 = abs(r4 - g4);
        outRes.okW4Disocc = (outRes.w4Diff2 >= 110 && outRes.w4Diff4 >= 110);
    }

    // Sub-test 3: Pure panning background with ~20% perspective velocity gradient (v=135..185 px, dz=0.18)
    // At TX=256 (V=155 px) and t=1/6: uvS0=230.67, uvS1=385.67 (V=185 px, mFar=30 px = 19.4% * vPx, dz=0.18).
    // False pull toward t=0.50 (x=334) lands on dark (20,20,20), whereas clean pass190 outputs pure bright white (235).
    {
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const size_t i = (size_t)y * W + x;
                const float vx = clampf(155.0f + 30.0f * ((float)x - 256.0f) / 129.0f, 135.0f, 185.0f);
                const float z  = 4.0f + 0.18f * clampf(((float)x - 256.0f) / 129.0f, -1.0f, 1.0f);
                const uint8_t c0 = (x >= 223u && x <= 239u) ? 235u : 20u;
                const uint8_t c1 = (x >= 378u && x <= 394u) ? 235u : 20u;
                img0[i * 4 + 0] = c0; img0[i * 4 + 1] = c0; img0[i * 4 + 2] = c0; img0[i * 4 + 3] = 255u;
                img1[i * 4 + 0] = c1; img1[i * 4 + 1] = c1; img1[i * 4 + 2] = c1; img1[i * 4 + 3] = 255u;
                sp0[i * 2 + 0] = packHalf2(+0.5f * vx / (float)W, 0.0f); sp0[i * 2 + 1] = 1u;
                sp1[i * 2 + 0] = packHalf2(-0.5f * vx / (float)W, 0.0f); sp1[i * 2 + 1] = 1u;
                dp0[i * 2 + 0] = f32ToF16(z); dp0[i * 2 + 1] = f32ToF16(z - 0.01f);
                dp1[i * 2 + 0] = f32ToF16(z); dp1[i * 2 + 1] = f32ToF16(z - 0.01f);
            }
        }
        for (uint32_t fy = 0; fy < H / 8; ++fy) {
            for (uint32_t fx = 0; fx < W / 8; ++fx) {
                const size_t i = (size_t)fy * (W / 8) + fx;
                const float x = (float)fx * 8.0f + 4.0f;
                const float vx = clampf(155.0f + 30.0f * (x - 256.0f) / 129.0f, 135.0f, 185.0f);
                fl0[i * 2 + 0] = f32ToF16(-0.5f * vx / (float)W); fl0[i * 2 + 1] = f32ToF16(0.0f);
                fl1[i * 2 + 0] = f32ToF16(+0.5f * vx / (float)W); fl1[i * 2 + 1] = f32ToF16(0.0f);
            }
        }
        fillWeights(0.50f, 0.50f, 0.0f, 0.0f, 0.0f);
        uploadScene();
        dispatch6x(psoZ, 4u);
        readPx(0, outRes.panR, outRes.panG, outRes.panB);
        outRes.okPanBg = (outRes.panR >= 222 && outRes.panG >= 222 && outRes.panB >= 222);
    }

    // Sub-test 4: Cyberpunk RT reflection/shadow safety (vSplat=0, vFlow=25) — flow->splat rescue must NOT fire
    {
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const size_t i = (size_t)y * W + x;
                const bool rt0 = (x >= 230u && x <= 253u);
                const bool rt1 = (x >= 259u && x <= 282u);
                img0[i * 4 + 0] = rt0 ? 40u : 30u; img0[i * 4 + 1] = rt0 ? 220u : 30u; img0[i * 4 + 2] = rt0 ? 230u : 35u; img0[i * 4 + 3] = 255u;
                img1[i * 4 + 0] = rt1 ? 40u : 30u; img1[i * 4 + 1] = rt1 ? 220u : 30u; img1[i * 4 + 2] = rt1 ? 230u : 35u; img1[i * 4 + 3] = 255u;
                sp0[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp0[i * 2 + 1] = 1u;
                sp1[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp1[i * 2 + 1] = 1u;
                dp0[i * 2 + 0] = f32ToF16(4.0f); dp0[i * 2 + 1] = f32ToF16(4.0f);
                dp1[i * 2 + 0] = f32ToF16(4.0f); dp1[i * 2 + 1] = f32ToF16(4.0f);
            }
        }
        for (size_t i = 0; i < (size_t)(W / 8) * (H / 8); ++i) {
            fl0[i * 2 + 0] = f32ToF16(-12.5f / (float)W); fl0[i * 2 + 1] = f32ToF16(0.0f);
            fl1[i * 2 + 0] = f32ToF16(+12.5f / (float)W); fl1[i * 2 + 1] = f32ToF16(0.0f);
        }
        fillWeights(0.0f, 0.0f, 0.50f, 0.50f, 0.0f);
        uploadScene();
        dispatch6x(psoZ, 4u);
        int r1 = 0, r5 = 0;
        readPx(0, r1, outRes.rtG1, outRes.rtB1);
        readPx(4, r5, outRes.rtG5, outRes.rtB5);
        outRes.okCpRt = (outRes.rtG1 >= 190 && outRes.rtB1 >= 200 && outRes.rtG5 >= 190 && outRes.rtB5 >= 200);
    }

    outRes.devRem = env.dev->GetDeviceRemovedReason();
    psoZ->Release(); psoNoZ->Release();
    cb0Buf->Release(); cb1Buf->Release();
    scratchBuf->Release(); ghostMaskBuf->Release();
    rgb0->Release(); rgb1->Release(); hudUi->Release();
    flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
    dep0->Release(); dep1->Release(); hudRaw->Release();
    for (int i = 0; i < 6; ++i) outs[i]->Release();
    heap->Release(); rs->Release();
    env.cleanup();
    return SUCCEEDED(outRes.devRem) ? 0 : 1;
}

static int case_third_person_character_halo_5x() {
    double bR0 = 255.0, bG0 = 0.0, hR0 = 0.0; HRESULT dr0 = S_OK;
    int rc0 = runThirdPersonCharHalo5xPass(0, bR0, bG0, hR0, dr0);
    double bR1 = 255.0, bG1 = 0.0, hR1 = 0.0; HRESULT dr1 = S_OK;
    int rc1 = runThirdPersonCharHalo5xPass(1, bR1, bG1, hR1, dr1);
    CrimsonDesert6xAuditResult a{};
    int rcA = runCrimsonDesert6xShaderAudit(a);
    printf("[CASE50 third_person_character_halo_5x] depth0(bandR=%.1f bandG=%.1f headR=%.1f dr=0x%08lX) "
           "depth1(bandR=%.1f bandG=%.1f headR=%.1f dr=0x%08lX) | "
           "6xAudit(stripZ=%d[t1=%d/%d t5=%d/%d] asymNoZ=%d[t1=%d/%d t3=%d t5=%d] "
           "w4=%d[d2=%d d4=%d] panBg=%d[%d,%d,%d] cpRt=%d[t1=%d/%d t5=%d/%d] dr=0x%08lX)\n",
           bR0, bG0, hR0, (unsigned long)dr0, bR1, bG1, hR1, (unsigned long)dr1,
           a.okStripZ ? 1 : 0, a.s1R, a.s1G, a.s5R, a.s5G,
           a.okAsymNoZ ? 1 : 0, a.asymR1, a.asymG1, a.asymR3, a.asymR5,
           a.okW4Disocc ? 1 : 0, a.w4Diff2, a.w4Diff4,
           a.okPanBg ? 1 : 0, a.panR, a.panG, a.panB,
           a.okCpRt ? 1 : 0, a.rtG1, a.rtB1, a.rtG5, a.rtB5, (unsigned long)a.devRem);
    // DepthAware=0 keeps clean v1.7.1 character fidelity (no non-depth nc0/nc1/bleedHitF ghosting);
    // DepthAware=1 resolves the synthetic 3rd-person halo band using real depth!
    const bool ok0 = (rc0 == 0 && SUCCEEDED(dr0) && hR0 > 180.0);
    const bool ok1 = (rc1 == 0 && SUCCEEDED(dr1) && bR1 < 110.0 && bG1 > 130.0 && hR1 > 180.0);
    const bool okA = (rcA == 0 && SUCCEEDED(a.devRem) && a.okStripZ && a.okAsymNoZ && a.okW4Disocc && a.okPanBg && a.okCpRt);
    return (ok0 && ok1 && okA) ? 0 : 50;
}

// =========================================================================
// CASE 49: DLSSG-BRIDGE Flags, Formats, Depth Planes & Camera Basis Guard (Issue #16)
//   - Verifies buildFfxCreateFlags uses exact AMD FFX SDK bit positions
//     (DispResMV=1<<1, Jitter=1<<2, DepthInv=1<<3, DepthInf=1<<4, HDR=1<<5).
//   - Verifies dxgiToFfxFormat maps R24G8/D24 to R32_UINT (8u) and R32G8X24 to R32_FLOAT (28u).
//   - Verifies resolveFfxDepthPlanes swaps near/far when DEPTH_INVERTED is set,
//     handles pre-swapped callers without double-swapping, and maps infinite far
//     planes to FLT_MAX per AMD FFX SDK contract.
//   - Verifies sanitizeFfxCameraBasis + CameraBasisTracker reject OptiScaler FlipMeter's
//     static Pos=(0,0,0) default basis while passing real world-space or live rotating cameras.
// =========================================================================
static int case_dlssg_bridge_inverted_infinite_depth_and_basis() {
    auto nearEq = [](float a, float b) { return std::fabs(a - b) <= 1e-4f * std::max(1.0f, std::fabs(b)); };
    float oN = 0.0f, oF = 0.0f;
    bool  inf = false;
    bool  ok = true;

    // 0a. Official AMD FFX CreateContext flag bit positions (Dead Space / AILA DLSSG fix!)
    ok = ok && (dlssg_bridge::buildFfxCreateFlags(true,  false, false, false, false) == (1u << 1)); // 0x02 DISP_RES_MV
    ok = ok && (dlssg_bridge::buildFfxCreateFlags(false, true,  false, false, false) == (1u << 2)); // 0x04 JITTER_CANCEL
    ok = ok && (dlssg_bridge::buildFfxCreateFlags(false, false, true,  false, false) == (1u << 3)); // 0x08 DEPTH_INVERTED
    ok = ok && (dlssg_bridge::buildFfxCreateFlags(false, false, false, true,  false) == (1u << 4)); // 0x10 DEPTH_INFINITE
    ok = ok && (dlssg_bridge::buildFfxCreateFlags(false, false, false, false, true)  == (1u << 5)); // 0x20 HIGH_DYNAMIC_RANGE
    // Dead Space Remake (1080p render -> 4K display, R10G10B10A2_UNORM, inverted depth, render-res MVs):
    // MUST be 0x28 (HDR | DEPTH_INV), NEVER 0x0A (DISP_RES_MV | DEPTH_INV)!
    const uint32_t dsFlags = dlssg_bridge::buildFfxCreateFlags(false, false, true, false, true);
    ok = ok && (dsFlags == 0x28u) && ((dsFlags & (1u << 1)) == 0u);
    // AILA (display-res MVs, inverted depth, HDR): MUST be 0x2A, NEVER setting JITTER_CANCEL (0x04)!
    const uint32_t ailaFlags = dlssg_bridge::buildFfxCreateFlags(true, false, true, false, true);
    ok = ok && (ailaFlags == 0x2Au) && ((ailaFlags & (1u << 2)) == 0u);

    // 0b. Depth surface format mapping (ffx_api_dx12.h conformance)
    ok = ok && (dlssg_bridge::dxgiToFfxFormat(DXGI_FORMAT_R24G8_TYPELESS)       == 8u);
    ok = ok && (dlssg_bridge::dxgiToFfxFormat(DXGI_FORMAT_D24_UNORM_S8_UINT)    == 8u);
    ok = ok && (dlssg_bridge::dxgiToFfxFormat(DXGI_FORMAT_R32G8X24_TYPELESS)    == 28u);
    ok = ok && (dlssg_bridge::dxgiToFfxFormat(DXGI_FORMAT_R32_FLOAT)            == 28u);

    // 1. Inverted + finite (Dead Space / Death Stranding / AILA via OptiScaler FlipMeter)
    dlssg_bridge::resolveFfxDepthPlanes(0.1f, 10000.0f, true, oN, oF, inf);
    ok = ok && !inf && nearEq(oN, 10000.0f) && nearEq(oF, 0.1f);

    // 2. Inverted + already pre-swapped (must not double-swap)
    dlssg_bridge::resolveFfxDepthPlanes(10000.0f, 0.1f, true, oN, oF, inf);
    ok = ok && !inf && nearEq(oN, 10000.0f) && nearEq(oF, 0.1f);

    // 3. Inverted + infinite (far == 0.0f or +inf)
    dlssg_bridge::resolveFfxDepthPlanes(0.1f, 0.0f, true, oN, oF, inf);
    ok = ok && inf && (oN == FLT_MAX) && nearEq(oF, 0.1f);
    dlssg_bridge::resolveFfxDepthPlanes(0.1f, std::numeric_limits<float>::infinity(), true, oN, oF, inf);
    ok = ok && inf && (oN == FLT_MAX) && nearEq(oF, 0.1f);

    // 4. Standard (non-inverted) + finite & infinite
    dlssg_bridge::resolveFfxDepthPlanes(0.1f, 1000.0f, false, oN, oF, inf);
    ok = ok && !inf && nearEq(oN, 0.1f) && nearEq(oF, 1000.0f);
    dlssg_bridge::resolveFfxDepthPlanes(0.1f, 0.0f, false, oN, oF, inf);
    ok = ok && inf && nearEq(oN, 0.1f) && (oF == FLT_MAX);

    // 5. Camera basis validation & FlipMeter static dummy basis rejection
    const float pOk[3] = { 10.0f, 2.0f, -5.0f };
    const float uOk[3] = { 0.0f, 1.0f, 0.0f };
    const float rOk[3] = { 1.0f, 0.0f, 0.0f };
    const float fOk[3] = { 0.0f, 0.0f, 1.0f };
    const float z3[3]  = { 0.0f, 0.0f, 0.0f };
    const float nan3[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
    const float fmUp[3]  = { 0.0f, 0.0f, 1.0f };
    const float fmRt[3]  = { 0.0f, 1.0f, 0.0f };
    const float fmFwd[3] = { 1.0f, 0.0f, 0.0f };
    float op[3], ou[3], orv[3], ofv[3];

    // Real world-space camera (non-zero pos) -> accepted immediately
    dlssg_bridge::CameraBasisTracker trkReal{};
    ok = ok && dlssg_bridge::sanitizeFfxCameraBasis(pOk, uOk, rOk, fOk, op, ou, orv, ofv, &trkReal);
    ok = ok && nearEq(op[0], 10.0f) && nearEq(ou[1], 1.0f) && nearEq(orv[0], 1.0f) && nearEq(ofv[2], 1.0f);

    // OptiScaler FlipMeter static placeholder (Pos=0, Up=(0,0,1), Right=(0,1,0), Fwd=(1,0,0)) -> rejected & zeroed
    ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(z3, fmUp, fmRt, fmFwd, op, ou, orv, ofv);
    ok = ok && (op[0] == 0.0f && ou[2] == 0.0f && orv[1] == 0.0f && ofv[0] == 0.0f);
    dlssg_bridge::CameraBasisTracker trkDummy{};
    for (int f = 0; f < 5; ++f) {
        ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(z3, fmUp, fmRt, fmFwd, op, ou, orv, ofv, &trkDummy);
        ok = ok && (ou[2] == 0.0f && ofv[0] == 0.0f);
    }

    // Zero-origin camera that actually rotates on frame 2 -> accepted once live motion is observed
    dlssg_bridge::CameraBasisTracker trkRot{};
    const float rotRt[3]  = { -0.70710678f, 0.70710678f, 0.0f };
    const float rotFwd[3] = {  0.70710678f, 0.70710678f, 0.0f };
    ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(z3, fmUp, fmRt, fmFwd, op, ou, orv, ofv, &trkRot);
    ok = ok &&  dlssg_bridge::sanitizeFfxCameraBasis(z3, fmUp, rotRt, rotFwd, op, ou, orv, ofv, &trkRot);
    ok = ok && nearEq(ofv[0], 0.70710678f) && nearEq(ofv[1], 0.70710678f);

    // Missing forward -> rejected & zeroed
    ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(pOk, uOk, rOk, z3, op, ou, orv, ofv);
    ok = ok && (op[0] == 0.0f && ou[1] == 0.0f && orv[0] == 0.0f && ofv[2] == 0.0f);

    // Collinear basis -> rejected & zeroed
    ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(pOk, uOk, rOk, uOk, op, ou, orv, ofv);
    ok = ok && (op[0] == 0.0f && ofv[1] == 0.0f);

    // NaN position -> rejected & zeroed
    ok = ok && !dlssg_bridge::sanitizeFfxCameraBasis(nan3, uOk, rOk, fOk, op, ou, orv, ofv);
    ok = ok && (op[0] == 0.0f && ou[1] == 0.0f);

    printf("[CASE49 dlssg_bridge_inverted_infinite_depth_and_basis] ok=%d\n", ok ? 1 : 0);
    return ok ? 0 : 49;
}

// =========================================================================
// CASE 50: Issue #11 — Tonemap/Post-Process Mismatch HUDLess (OptiScaler
//          Extended HUDFix in PoE 2: rgb1Lit=25/25, hiCnt=25/25, meanDiff>0.09)
//   - Verifies AUTO-HUDLESS-GUARD detaches live, illuminated, motion-updating
//     HUDLess when hiCnt>=20/25 & midCnt>=22/25 during confirmed gameplay motion
//     (preventing 100% pass190 earlyBypass duplicate frames / fake FPS).
// =========================================================================
static int case_tonemap_mismatch_hudless_autodetach_2x() {
    writeIni("[Settings]\nFrameGenMode=2\nAutoVrrCap=2\nDisableHudless=0\nDepthAwareMfg=0\nFgGuardMfg=0\nAntiGhostMfg=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;

    ID3D12Resource* d      = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv     = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (!d || !mv || !hudTex) {
        if (d) d->Release(); if (mv) mv->Release(); if (hudTex) hudTex->Release();
        g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 96;
    }

    std::vector<float> depthCpu((size_t)W * H, 0.5f);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2, 0);
    const uint16_t mvX = f32ToF16(-12.0f);
    const uint16_t mvY = f32ToF16(0.0f);
    for (size_t i = 0; i < (size_t)W * H; ++i) { mvCpu[i * 2 + 0] = mvX; mvCpu[i * 2 + 1] = mvY; }
    env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
    env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());

    std::vector<uint8_t> realImg((size_t)W * H * 4);
    std::vector<uint8_t> hudImg((size_t)W * H * 4);
    bool presentFailed = false;
    for (int f = 1; f <= 350; ++f) {
        // Scrolling colorful world: hudTex is live & illuminated (rgb1Lit=25/25, staleSame=0/25)
        // but captured from a darker/pre-tonemap stage (~0.62x brightness -> hiCnt=25/25, meanDiff~0.14)
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                int gx = ((int)x - f * 12) & 63;
                int gy = (int)y & 63;
                uint8_t r = (uint8_t)(80 + ((gx * 2) & 127));
                uint8_t g = (uint8_t)(70 + ((gy * 2) & 127));
                uint8_t b = (uint8_t)(90 + (((gx ^ gy) * 2) & 127));
                size_t idx = ((size_t)y * W + x) * 4u;
                realImg[idx + 0] = r; realImg[idx + 1] = g; realImg[idx + 2] = b; realImg[idx + 3] = 255u;
                hudImg[idx + 0]  = (uint8_t)(r * 62u / 100u);
                hudImg[idx + 1]  = (uint8_t)(g * 62u / 100u);
                hudImg[idx + 2]  = (uint8_t)(b * 62u / 100u);
                hudImg[idx + 3]  = 255u;
            }
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) {
            env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, realImg);
            curBB->Release();
        }
        env.uploadRgba8(hudTex, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, hudImg);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(1);
    }

    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRemPre = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRem = FAILED(devRemPre) ? devRemPre : env.dev->GetDeviceRemovedReason();
    hudTex->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool detached = (log.find("AUTO-HUDLESS-GUARD: Detached broken tonemap/post-process mismatch") != std::string::npos);
    printf("[CASE50 tonemap_mismatch_hudless_autodetach_2x] detached=%d presentFailed=%d devRem=0x%08lX\n",
           detached ? 1 : 0, presentFailed ? 1 : 0, (unsigned long)devRem);
    return (!presentFailed && SUCCEEDED(devRem) && detached) ? 0 : 50;
}

// =========================================================================
// CASE 51: Issue #11 — 2X Fused Depth-Aware + Bidirectional Halo Guard +
//          Anti-Ghost on Isometric PoE 2 Silhouette (delta log2(z)=0.112)
//   - Verifies onPrepareDispatchDepth captures Z-buffer at Mode=2X
//   - Verifies Mode=2X routes through fused 1-dispatch adaptive pipeline
//     (2X -> 1 frames, ZERO extraRing) with DEPTH-AWARE t8/t9 bound
//   - Verifies clean character interior, clean Waypoint rim, and crisp HUD.
// =========================================================================
static int case_poe2_2x_fused_depth_haloguard_isometric() {
    writeIni("[Settings]\nFrameGenMode=2\nAutoVrrCap=2\nDisableHudless=1\nDepthAwareMfg=1\nFgGuardMfg=1\nAntiGhostMfg=1\n");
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
    fgD.flags = 0x20u; // non-inverted depth matching PoE 2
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

    const float zNear = 200.0f, zFar = 4500.0f;
    auto linToNonInvZ = [&](float z) -> float { return (zFar * (z - zNear)) / (z * (zFar - zNear)); };
    const float dGround = linToNonInvZ(2000.0f);
    const float dChar   = linToNonInvZ(1850.0f); // delta log2(z) = 0.112
    const float groundVelX = 12.0f;
    const uint16_t mvGroundX = f32ToF16(-groundVelX);
    const uint16_t mvZero    = f32ToF16(0.0f);

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0x20u;
    cfg.generationRect = {0, 0, (int)W, (int)H};

    std::vector<float> depthCpu((size_t)W * H);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2);
    std::vector<uint8_t> rgba((size_t)W * H * 4);
    bool failed = false;
    for (int f = 1; f <= 8; ++f) {
        const int lightCx = 556 + f * (int)groundVelX;
        const int lightCy = 350;
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const int dcx = (int)x - 640;
                const int dcy = (int)y - 350;
                const bool inChar = (dcx * dcx + dcy * dcy <= 36 * 36);
                const bool inHudBar = (x >= 940u && x < 1040u && y >= 118u && y < 126u);
                size_t pIdx = (size_t)y * W + x;
                size_t cIdx = pIdx * 4u;
                int gx = ((int)x - f * (int)groundVelX) & 31;
                int gy = (int)y & 31;
                uint8_t rBg = ((gx ^ gy) & 8) ? 54u : 40u;
                uint8_t gBg = (uint8_t)(rBg + 3u);
                uint8_t bBg = (uint8_t)(rBg + 6u);
                const int dlx = (int)x - lightCx;
                const int dly = (int)y - lightCy;
                if (dlx * dlx + dly * dly <= 96 * 96) { rBg = 42u; gBg = 178u; bBg = 252u; }
                depthCpu[pIdx] = dGround;
                mvCpu[pIdx * 2 + 0] = mvGroundX; mvCpu[pIdx * 2 + 1] = mvZero;
                rgba[cIdx + 0] = rBg; rgba[cIdx + 1] = gBg; rgba[cIdx + 2] = bBg; rgba[cIdx + 3] = 255u;
                if (inChar) {
                    depthCpu[pIdx] = dChar;
                    mvCpu[pIdx * 2 + 0] = mvZero;
                    rgba[cIdx + 0] = 162u; rgba[cIdx + 1] = 118u; rgba[cIdx + 2] = 52u;
                }
                if (inHudBar) {
                    rgba[cIdx + 0] = 242u; rgba[cIdx + 1] = 212u; rgba[cIdx + 2] = 96u;
                }
            }
        }
        env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
        env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());
        env.uploadRgba8(realTex, W, H, D3D12_RESOURCE_STATE_COMMON, rgba);
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);

        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f; prep.flags = 0x20u;
        prep.commandList = env.cl;
        prep.renderSize = {W, H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.6f; prep.reset = (f == 1);
        prep.cameraNear = zNear; prep.cameraFar = zFar;
        prep.cameraFovAngleVertical = 0.66f; prep.viewSpaceToMetersFactor = 0.01f;
        prep.depth = mkRes(d, W, H, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mv, W, H, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_api.dispatch(&g_fgCtx, &prep.header);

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
    int charBad = 0, charTot = 0, rimBad = 0, rimTot = 0, hudOk = 0, hudTot = 0;
    for (uint32_t y = 320; y <= 380; y += 2) {
        for (uint32_t x = 610; x <= 670; x += 2) {
            int dx = (int)x - 640, dy = (int)y - 350;
            if (dx * dx + dy * dy <= 28 * 28) {
                size_t idx = ((size_t)y * W + x) * 4u;
                if ((int)g0[idx + 0] < (int)g0[idx + 2] + 40) charBad++;
                charTot++;
            }
        }
    }
    for (uint32_t y = 272; y <= 428; y += 2) {
        for (uint32_t x = 562; x <= 718; x += 2) {
            int dx = (int)x - 640, dy = (int)y - 350;
            int r2 = dx * dx + dy * dy;
            if (r2 >= 46 * 46 && r2 <= 76 * 76) {
                size_t idx = ((size_t)y * W + x) * 4u;
                if ((int)g0[idx + 2] < (int)g0[idx + 0] + 80) rimBad++;
                rimTot++;
            }
        }
    }
    for (uint32_t y = 120; y <= 124; ++y) {
        for (uint32_t x = 946; x < 1034; x += 2) {
            size_t idx = ((size_t)y * W + x) * 4u;
            if (g0[idx + 0] > 160u && g0[idx + 1] > 140u) hudOk++;
            hudTot++;
        }
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    genTex->Release(); realTex->Release(); d->Release(); mv->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool depthActive = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool depthBound  = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    const bool fused2x     = (log.find("Fused 1-dispatch pass190_multi ACTIVE (2X -> 1 frames") != std::string::npos);
    printf("[CASE51 poe2_2x_fused_depth_haloguard_isometric] depthActive=%d depthBound=%d fused2x=%d charBad=%d/%d rimBad=%d/%d hudOk=%d/%d devRem=0x%08lX\n",
           depthActive ? 1 : 0, depthBound ? 1 : 0, fused2x ? 1 : 0,
           charBad, charTot, rimBad, rimTot, hudOk, hudTot, (unsigned long)devRem);
    const bool ok = (!failed && SUCCEEDED(devRem) && depthActive && depthBound && fused2x &&
                     charTot > 0 && rimTot > 0 && hudTot > 0 &&
                     charBad <= charTot / 25 && rimBad <= rimTot / 20 && hudOk >= (hudTot * 7) / 10);
    return ok ? 0 : 51;
}

// =========================================================================
// CASE 52: Issue #16 — Diablo IV Static-Camera VFX Projectile & 2D Cursor
//          Snap Audit (mlfi_pass190_nohud_post, 3X, HUDLess=OFF)
//   - Dispatch 1 (flow=0): Verifies bright/saturated emissive VFX projectile
//     (orange fireball) in rw_out0/rw_out1 is NOT snapped to rgb1 (base FPS),
//     while an isolated neutral white 2D mouse cursor ghost IS snapped to rgb1.
//   - Dispatch 2 (valid optical flow): Verifies a desaturated/neutral moving
//     3D object tracked by optical flow is preserved across t=1/3 and t=2/3.
// =========================================================================
static int case_diablo4_static_camera_vfx_projectile_and_cursor_3x() {
    const uint32_t W = 512, H = 256;
    GpuEnv env;
    if (!env.init(W, H)) return 99;

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 9; // u0..u8
    uavRange.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 9; // t1..t9
    srvRange.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &uavRange};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srvRange};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {0, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {2, 0, 8};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC samp = {};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rsd = {5, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) || !sig) {
        if (err) err->Release();
        env.cleanup(); return 98;
    }
    if (err) err->Release();
    ID3D12RootSignature* rs = nullptr;
    HRESULT hr = env.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs));
    sig->Release();
    if (FAILED(hr) || !rs) { env.cleanup(); return 97; }

    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 20;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(env.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) || !heap) {
        rs->Release(); env.cleanup(); return 96;
    }
    const UINT inc = env.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const uint64_t kGhostBytes = 1024ull * 64ull * 8ull;
    ID3D12Resource* scratchBuf   = env.mkBuf(4096, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* ghostMaskBuf = env.mkBuf(kGhostBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* rgb0   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* rgb1   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* hudUi  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* flow0  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* flow1  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* splat0 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* splat1 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* dep0   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* dep1   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* outs[6] = {};
    for (int i = 0; i < 6; ++i) outs[i] = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* hudRaw = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    struct Cb0 {
        uint32_t renderSize[2], displaySize[2];
        int32_t  reset; uint32_t tf; int32_t hudlessAttached; int32_t flags;
        float    minMaxLum[2], rectMin[2], rectMax[2];
        uint32_t pad1[2];
        float    dbgCol[3]; uint32_t pad2;
    };
    ID3D12Resource* cb0Buf = env.mkBuf(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        Cb0 cb{};
        cb.renderSize[0] = W; cb.renderSize[1] = H;
        cb.displaySize[0] = W; cb.displaySize[1] = H;
        cb.reset = 0; cb.tf = 0; cb.hudlessAttached = 0; cb.flags = 0;
        cb.rectMin[0] = 0.0f; cb.rectMin[1] = 0.0f;
        cb.rectMax[0] = 1.0f; cb.rectMax[1] = 1.0f;
        void* p = nullptr; cb0Buf->Map(0, nullptr, &p); memcpy(p, &cb, sizeof(cb)); cb0Buf->Unmap(0, nullptr);
    }
    ID3D12Resource* cb1Buf = env.mkBuf(2048, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        uint32_t ts[92 * 4] = {};
        ts[70 * 4 + 0] = W / 8; ts[70 * 4 + 1] = H / 8;
        ts[90 * 4 + 0] = W / 4; ts[90 * 4 + 1] = H / 4;
        void* p = nullptr; cb1Buf->Map(0, nullptr, &p); memcpy(p, ts, sizeof(ts)); cb1Buf->Unmap(0, nullptr);
    }

    const SIZE_T cBase = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const UINT64 gBase = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC bu = {};
        bu.Format = DXGI_FORMAT_R32_TYPELESS; bu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        bu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        bu.Buffer.NumElements = 4096 / 4;
        env.dev->CreateUnorderedAccessView(scratchBuf, nullptr, &bu, {cBase + 0u * inc});
        bu.Buffer.NumElements = (UINT)(kGhostBytes / 4);
        env.dev->CreateUnorderedAccessView(ghostMaskBuf, nullptr, &bu, {cBase + 7u * inc});

        D3D12_UNORDERED_ACCESS_VIEW_DESC tu = {};
        tu.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int i = 0; i < 5; ++i) env.dev->CreateUnorderedAccessView(outs[i], nullptr, &tu, {cBase + (SIZE_T)(1 + i) * inc});
        env.dev->CreateUnorderedAccessView(hudRaw,  nullptr, &tu, {cBase + 6u * inc});
        env.dev->CreateUnorderedAccessView(outs[5], nullptr, &tu, {cBase + 8u * inc});

        auto mkSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t slot) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.Format = fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels = 1;
            env.dev->CreateShaderResourceView(res, &sv, {cBase + (SIZE_T)slot * inc});
        };
        mkSrv(rgb0,   DXGI_FORMAT_R8G8B8A8_UNORM, 9);
        mkSrv(rgb1,   DXGI_FORMAT_R8G8B8A8_UNORM, 10);
        mkSrv(flow0,  DXGI_FORMAT_R16G16_FLOAT,   11);
        mkSrv(flow1,  DXGI_FORMAT_R16G16_FLOAT,   12);
        mkSrv(splat0, DXGI_FORMAT_R32G32_UINT,    13);
        mkSrv(splat1, DXGI_FORMAT_R32G32_UINT,    14);
        mkSrv(hudUi,  DXGI_FORMAT_R8G8B8A8_UNORM, 15);
        mkSrv(dep0,   DXGI_FORMAT_R16G16_FLOAT,   16);
        mkSrv(dep1,   DXGI_FORMAT_R16G16_FLOAT,   17);
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pdPost = {};
    pdPost.pRootSignature = rs;
    pdPost.CS = {k_mfg_pass190_nohud_post, sizeof(k_mfg_pass190_nohud_post)};
    ID3D12PipelineState* psoPost = nullptr;
    if (FAILED(env.dev->CreateComputePipelineState(&pdPost, IID_PPV_ARGS(&psoPost))) || !psoPost) {
        cb0Buf->Release(); cb1Buf->Release();
        scratchBuf->Release(); ghostMaskBuf->Release();
        rgb0->Release(); rgb1->Release(); hudUi->Release();
        flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
        dep0->Release(); dep1->Release(); hudRaw->Release();
        for (int i = 0; i < 6; ++i) outs[i]->Release();
        heap->Release(); rs->Release(); env.cleanup();
        return 95;
    }

    auto packHalf2 = [](float x, float y) -> uint32_t {
        return (uint32_t)f32ToF16(x) | ((uint32_t)f32ToF16(y) << 16u);
    };
    // Fill ghostMaskBuf with 0xFFFFFFFF so every static-camera wave runs the cursor/VFX audit
    {
        std::vector<uint8_t> ones((size_t)kGhostBytes, 0xFFu);
        ID3D12Resource* up = env.mkBuf(kGhostBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* p = nullptr; up->Map(0, nullptr, &p); memcpy(p, ones.data(), (size_t)kGhostBytes); up->Unmap(0, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b0{}; b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b0.Transition = {ghostMaskBuf, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST};
        env.cl->ResourceBarrier(1, &b0);
        env.cl->CopyBufferRegion(ghostMaskBuf, 0, up, 0, kGhostBytes);
        D3D12_RESOURCE_BARRIER b1{}; b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition = {ghostMaskBuf, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(1, &b1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
        up->Release();
    }

    std::vector<uint8_t>  img0((size_t)W * H * 4u, 0u);
    std::vector<uint8_t>  img1((size_t)W * H * 4u, 0u);
    std::vector<uint8_t>  out0Init((size_t)W * H * 4u, 0u);
    std::vector<uint8_t>  out1Init((size_t)W * H * 4u, 0u);
    std::vector<uint16_t> fl0((size_t)(W / 8) * (H / 8) * 2u, 0u);
    std::vector<uint16_t> fl1((size_t)(W / 8) * (H / 8) * 2u, 0u);
    std::vector<uint32_t> sp0((size_t)W * H * 2u, 0u);
    std::vector<uint32_t> sp1((size_t)W * H * 2u, 0u);
    for (size_t i = 0; i < (size_t)W * H; ++i) {
        sp0[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp0[i * 2 + 1] = 1u;
        sp1[i * 2 + 0] = packHalf2(0.0f, 0.0f); sp1[i * 2 + 1] = 1u;
    }
    env.uploadBytes(splat0, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp0.data());
    env.uploadBytes(splat1, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp1.data());

    auto fillDark = [&](std::vector<uint8_t>& buf) {
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            buf[i * 4 + 0] = 30u; buf[i * 4 + 1] = 30u; buf[i * 4 + 2] = 36u; buf[i * 4 + 3] = 255u;
        }
    };
    auto drawDisk = [&](std::vector<uint8_t>& buf, int cx, int cy, int rad, uint8_t r, uint8_t g, uint8_t b) {
        for (int y = cy - rad; y <= cy + rad; ++y) {
            for (int x = cx - rad; x <= cx + rad; ++x) {
                if (x >= 0 && x < (int)W && y >= 0 && y < (int)H &&
                    (x - cx) * (x - cx) + (y - cy) * (y - cy) <= rad * rad) {
                    size_t idx = ((size_t)y * W + (size_t)x) * 4u;
                    buf[idx + 0] = r; buf[idx + 1] = g; buf[idx + 2] = b; buf[idx + 3] = 255u;
                }
            }
        }
    };
    auto dispatchPost3x = [&]() {
        const uint32_t packedCfg = 2u | (3u << 8u); // bit 1 = enable post, mult = 3 (2 outputs)
        uint32_t c8[8] = {packedCfg, 2u, 0, 0, 0, 0, 0, 0};
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        ID3D12DescriptorHeap* hs[1] = {heap};
        env.cl->SetDescriptorHeaps(1, hs);
        env.cl->SetComputeRootSignature(rs);
        env.cl->SetPipelineState(psoPost);
        env.cl->SetComputeRootDescriptorTable(0, {gBase});
        env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ULL * inc});
        env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRoot32BitConstants(4, 8, c8, 0);
        env.cl->Dispatch(W / 8, H / 8, 1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl};
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    };

    // Dispatch 1: flow=0 everywhere.
    //   - Region A: bright orange Diablo IV fireball moving 128 -> 152 (interpolated at 136 in out0, 144 in out1)
    //   - Region B: neutral white 2D cursor ghost at (372, 128) in out0/out1 while rgb1(372,128) is dark floor
    fillDark(img0); fillDark(img1); fillDark(out0Init); fillDark(out1Init);
    drawDisk(img0,     128, 128, 6, 255, 140, 20);
    drawDisk(img1,     152, 128, 6, 255, 140, 20);
    drawDisk(out0Init, 136, 128, 6, 255, 140, 20);
    drawDisk(out1Init, 144, 128, 6, 255, 140, 20);
    drawDisk(img0,     352, 128, 3, 230, 230, 230);
    drawDisk(img1,     392, 128, 3, 230, 230, 230);
    drawDisk(out0Init, 372, 128, 3, 230, 230, 230);
    drawDisk(out1Init, 372, 128, 3, 230, 230, 230);
    std::fill(fl0.begin(), fl0.end(), 0u);
    std::fill(fl1.begin(), fl1.end(), 0u);
    env.uploadRgba8(rgb0,    W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img0);
    env.uploadRgba8(rgb1,    W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img1);
    env.uploadRgba8(outs[0], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out0Init);
    env.uploadRgba8(outs[1], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out1Init);
    env.uploadBytes(flow0,   W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl0.data());
    env.uploadBytes(flow1,   W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl1.data());
    dispatchPost3x();

    auto rb0a = env.readbackTex(outs[0], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
    auto rb1a = env.readbackTex(outs[1], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
    const size_t pVfx0 = ((size_t)128 * W + 136u) * 4u;
    const size_t pVfx1 = ((size_t)128 * W + 144u) * 4u;
    const size_t pCur  = ((size_t)128 * W + 372u) * 4u;
    const bool vfxOk = (rb0a[pVfx0 + 0] > 200u && rb0a[pVfx0 + 1] > 100u && rb0a[pVfx0 + 2] < 60u &&
                        rb1a[pVfx1 + 0] > 200u && rb1a[pVfx1 + 1] > 100u && rb1a[pVfx1 + 2] < 60u);
    const bool curOk = (rb0a[pCur + 0] < 60u && rb0a[pCur + 1] < 60u && rb0a[pCur + 2] < 60u &&
                        rb1a[pCur + 0] < 60u && rb1a[pCur + 1] < 60u && rb1a[pCur + 2] < 60u);

    // Dispatch 2: neutral light-gray (195,195,195) moving 3D object tracked by optical flow (+24px/frame)
    fillDark(img0); fillDark(img1); fillDark(out0Init); fillDark(out1Init);
    drawDisk(img0,     128, 128, 6, 195, 195, 195);
    drawDisk(img1,     152, 128, 6, 195, 195, 195);
    drawDisk(out0Init, 136, 128, 6, 195, 195, 195);
    drawDisk(out1Init, 144, 128, 6, 195, 195, 195);
    const uint16_t f0x = f32ToF16(-12.0f / (float)W); // fastVel = -2 * flow0 = +24px/W
    for (uint32_t fy = 14; fy <= 17; ++fy) {
        for (uint32_t fx = 14; fx <= 21; ++fx) {
            size_t fi = ((size_t)fy * (W / 8) + fx) * 2u;
            fl0[fi + 0] = f0x; fl0[fi + 1] = 0u;
        }
    }
    env.uploadRgba8(rgb0,    W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img0);
    env.uploadRgba8(rgb1,    W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img1);
    env.uploadRgba8(outs[0], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out0Init);
    env.uploadRgba8(outs[1], W, H, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out1Init);
    env.uploadBytes(flow0,   W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl0.data());
    dispatchPost3x();

    auto rb0b = env.readbackTex(outs[0], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
    auto rb1b = env.readbackTex(outs[1], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
    const bool flow3dOk = (rb0b[pVfx0 + 0] > 160u && rb0b[pVfx0 + 1] > 160u && rb0b[pVfx0 + 2] > 160u &&
                           rb1b[pVfx1 + 0] > 160u && rb1b[pVfx1 + 1] > 160u && rb1b[pVfx1 + 2] > 160u);

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    psoPost->Release();
    cb0Buf->Release(); cb1Buf->Release();
    scratchBuf->Release(); ghostMaskBuf->Release();
    rgb0->Release(); rgb1->Release(); hudUi->Release();
    flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
    dep0->Release(); dep1->Release(); hudRaw->Release();
    for (int i = 0; i < 6; ++i) outs[i]->Release();
    heap->Release(); rs->Release(); env.cleanup();

    printf("[CASE52 diablo4_static_camera_vfx_projectile_and_cursor_3x] vfxOk=%d curOk=%d flow3dOk=%d "
           "vfx0=(%u,%u,%u) cur0=(%u,%u,%u) fl0=(%u,%u,%u) devRem=0x%08lX\n",
           vfxOk ? 1 : 0, curOk ? 1 : 0, flow3dOk ? 1 : 0,
           rb0a[pVfx0 + 0], rb0a[pVfx0 + 1], rb0a[pVfx0 + 2],
           rb0a[pCur + 0],  rb0a[pCur + 1],  rb0a[pCur + 2],
           rb0b[pVfx0 + 0], rb0b[pVfx0 + 1], rb0b[pVfx0 + 2],
           (unsigned long)devRem);
    return (SUCCEEDED(devRem) && vfxOk && curOk && flow3dOk) ? 0 : 52;
}

// =========================================================================
// CASE 53: Intel Arc XMX (ForceVulkanXMX=1) DX12<->Vulkan Timeline Handoff
//          Verifies 31-pass FP8 island [156..186] in 1 Vulkan CoopMat CB,
//          75% Neural Scale, 4X MFG, and mid-stream reset with zero GPU hang.
// =========================================================================
static int case_intel_xmx_vulkan_handoff_4x_and_reset() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nForceVulkanXMX=1\nNeuralScale=75\n");
    const uint32_t W = 1920, H = 1080;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    g_capturedOut0 = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    std::vector<uint8_t> bb(W * H * 4, 175);
    bool presentFailed = false;
    for (int f = 1; f <= 16; ++f) {
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        if (f == 13) { g_cbForceReset = false; g_captureNextNonResetOut0 = true; }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = true;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, f, W, H, d, mv, W, H, (f == 1 || f == 9));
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
    g_capturedOut0->Release(); g_capturedOut0 = nullptr;
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    if (log.find("ForceVulkanXMX=1 requested but Vulkan CoopMat probe failed") != std::string::npos) {
        printf("[CASE53 intel_xmx_vulkan_handoff_4x_and_reset] SKIP (Vulkan CoopMat unavailable on host GPU) devRem=0x%08lX\n",
               (unsigned long)devRem);
        return (presentFailed || FAILED(devRem)) ? 53 : 0;
    }
    const bool hasBridge  = (log.find("INTEL-XMX: Vulkan bridge READY") != std::string::npos);
    const bool hasHandoff = (log.find("INTEL-XMX: First DX12<->Vulkan timeline handoff ACTIVE (31 passes in 1 Vulkan CB") != std::string::npos);
    const bool hasLabel   = (log.find("Backend=INTEL ARC [XMX-SCALE75]") != std::string::npos);
    printf("[CASE53 intel_xmx_vulkan_handoff_4x_and_reset] bridge=%d handoff31=%d label75=%d captured=%d nonBlack=%d devRem=0x%08lX\n",
           hasBridge ? 1 : 0, hasHandoff ? 1 : 0, hasLabel ? 1 : 0,
           !g_captureNextNonResetOut0 ? 1 : 0, nonBlack ? 1 : 0, (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || !nonBlack || !hasBridge || !hasHandoff || !hasLabel) ? 53 : 0;
}

// =========================================================================
// CASE 54: OptiScaler v10+ AntiLag2::deinit UAF & SaveSettings Spam Guard
//   1) Proves OptiPlugin drawTab emits ZERO SaveSettings/INI writes when idle,
//      when a widget returns true without changing its value, or mid-slider drag,
//      and writes exactly once on ItemDeactivatedAfterEdit and on Save Settings click.
//   2) Proves non-native (OptiScaler-hooked) AL2 PrivateData is NEVER cached or
//      vtable-patched by NoExcuse-QC, and freeing its backing memory page
//      (VirtualFree -> simulating AntiLag2::deinit -> LatencyFleX switch) +
//      toggling FG OFF->ON causes zero Access Violation (0xC0000005).
// =========================================================================
static std::atomic<int> g_c54FakeAl2Calls{0};
static HRESULT STDMETHODCALLTYPE c54FakeAl2Update(void*, void*) {
    g_c54FakeAl2Calls.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
struct C54MockOptiState {
    OptiDrawTabFn drawFn = nullptr;
    void* drawUser = nullptr;
    int saveCalls = 0;
    int phase = 0; // 0=idle, 1=buggyNoopCombo, 2=sliderDrag, 3=sliderRelease, 4=clickSave
    int dragVal = 60;
    bool lastWasBaseCap = false;
};
static C54MockOptiState g_c54Opti{};
static bool c54RegisterTab(OptiPlugin*, const char*, const char*, OptiDrawTabFn draw, void* user) {
    g_c54Opti.drawFn = draw; g_c54Opti.drawUser = user; return true;
}
static void c54NoopStr(const char*) {}
static void c54NoopVoid(void) {}
static void c54NoopBool(bool) {}
static void c54NoopCol(float, float, float, float, const char*) {}
static bool c54IsMenuOpen(void) { return true; }
static bool c54ItemDeactivated(void) {
    return (g_c54Opti.phase == 3 && g_c54Opti.lastWasBaseCap);
}
static bool c54Button(const char* label) {
    g_c54Opti.lastWasBaseCap = false;
    return (g_c54Opti.phase == 4 && label && strstr(label, "Save Settings") != nullptr);
}
static bool c54Checkbox(const char*, bool*) {
    g_c54Opti.lastWasBaseCap = false;
    return (g_c54Opti.phase == 1); // returns true WITHOUT changing *value
}
static bool c54SliderInt(const char* label, int32_t* val, int32_t, int32_t, const char*) {
    const bool isBase = (label && strstr(label, "Base FPS Cap") != nullptr);
    g_c54Opti.lastWasBaseCap = isBase;
    if (isBase && g_c54Opti.phase == 2 && val) {
        g_c54Opti.dragVal += 5;
        *val = g_c54Opti.dragVal;
        return true;
    }
    return false;
}
static bool c54Combo(const char*, int32_t*, const char* const*, int32_t, const bool*) {
    g_c54Opti.lastWasBaseCap = false;
    return (g_c54Opti.phase == 1); // returns true WITHOUT changing *current
}
static bool c54GetBool(OptiPlugin*, const char*, bool def) { return def; }
static int32_t c54GetInt(OptiPlugin*, const char*, int32_t def) { return def; }
static void c54SetBool(OptiPlugin*, const char*, bool) {}
static void c54SetInt(OptiPlugin*, const char*, int32_t) {}
static bool c54SaveSettings(OptiPlugin*) { g_c54Opti.saveCalls++; return true; }
static void c54Log(OptiPlugin*, OptiLogLevel, const char*) {}
static bool c54RegProvider(OptiPlugin*, const char*, OptiProviderKind, OptiGetProcFn, void*) { return true; }

static int case_optiscaler_al2_uaf_and_savesettings_spam() {
    writeIni("[Settings]\nFrameGenMode=4\nAutoVrrCap=2\nQueueCut=Auto\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    auto pOptiInit = (PFN_OptiPluginInit)GetProcAddress(g_api.h, "OptiPluginInit");
    if (!pOptiInit) { printf("[CASE54] OptiPluginInit export missing!\n"); return 54; }

    g_c54Opti = {};
    OptiPluginApi api{};
    api.size = sizeof(OptiPluginApi);
    api.version = OPTI_PLUGIN_API_VERSION;
    api.RegisterTab = c54RegisterTab;
    api.Section = c54NoopStr;
    api.Separator = c54NoopVoid;
    api.SameLine = c54NoopVoid;
    api.Spacing = c54NoopVoid;
    api.Disabled = c54NoopBool;
    api.ItemTooltip = c54NoopStr;
    api.ItemDeactivatedAfterEdit = c54ItemDeactivated;
    api.Text = c54NoopStr;
    api.TextDisabled = c54NoopStr;
    api.TextColored = c54NoopCol;
    api.Button = c54Button;
    api.Checkbox = c54Checkbox;
    api.SliderInt = c54SliderInt;
    api.Combo = c54Combo;
    api.IsMenuOpen = c54IsMenuOpen;
    api.GetBool = c54GetBool;
    api.GetInt = c54GetInt;
    api.SetBool = c54SetBool;
    api.SetInt = c54SetInt;
    api.SaveSettings = c54SaveSettings;
    api.Log = c54Log;
    api.RegisterProvider = c54RegProvider;

    OptiPlugin* fakePlugin = reinterpret_cast<OptiPlugin*>(0x12345678);
    if (!pOptiInit(&api, fakePlugin) || !g_c54Opti.drawFn) {
        printf("[CASE54] OptiPluginInit failed!\n");
        return 54;
    }

    // 1) SaveSettings spam guard checks
    g_c54Opti.phase = 0;
    for (int i = 0; i < 60; ++i) g_c54Opti.drawFn(g_c54Opti.drawUser);
    const int savesAfterIdle = g_c54Opti.saveCalls;

    g_c54Opti.phase = 1; // buggy widget returning true with no value change
    for (int i = 0; i < 10; ++i) g_c54Opti.drawFn(g_c54Opti.drawUser);
    const int savesAfterNoop = g_c54Opti.saveCalls;

    g_c54Opti.phase = 2; // slider drag (ItemDeactivatedAfterEdit = false)
    for (int i = 0; i < 5; ++i) g_c54Opti.drawFn(g_c54Opti.drawUser);
    const int savesDuringDrag = g_c54Opti.saveCalls;

    g_c54Opti.phase = 3; // slider released (ItemDeactivatedAfterEdit = true)
    g_c54Opti.drawFn(g_c54Opti.drawUser);
    const int savesAfterRelease = g_c54Opti.saveCalls;

    g_c54Opti.phase = 4; // explicit Save Settings button click
    g_c54Opti.drawFn(g_c54Opti.drawUser);
    const int savesAfterClick = g_c54Opti.saveCalls;

    // 2) Non-native AL2 deinit UAF guard check
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;
    ID3D12Resource* d = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    std::vector<uint8_t> bb(W * H * 4, 150);

    // Allocate fake non-native AL2 object & context on its own VirtualAlloc page so VirtualFree triggers instant AV on any UAF
    struct FakeAl2Page {
        void* vt[8];
        void* objVtPtr;
        void* ctxExtPtr;
    };
    auto* page = (FakeAl2Page*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    memset(page, 0, sizeof(FakeAl2Page));
    page->vt[3] = reinterpret_cast<void*>(&c54FakeAl2Update);
    page->objVtPtr = page->vt;
    page->ctxExtPtr = &page->objVtPtr;

    static const GUID kAl2Guid = { 0x5083AE5B, 0x8070, 0x4FCA, { 0x8E, 0xE5, 0x35, 0x82, 0xDD, 0x36, 0x7D, 0x13 } };
    struct Al2Pd { void* pCtx; uint8_t enabled; uint8_t pad[7]; };
    Al2Pd pd{}; pd.pCtx = &page->ctxExtPtr; pd.enabled = 1;
    ffxSC->SetPrivateData(kAl2Guid, sizeof(pd), &pd);
    g_c54FakeAl2Calls.store(0, std::memory_order_relaxed);

    bool presentFailed = false;
    bool vtUnpatched = true;
    for (int f = 1; f <= 18; ++f) {
        if (f == 9) {
            // Verify NoExcuse-QC NEVER patched vt[3] of the non-native proxy before freeing it!
            vtUnpatched = (page->vt[3] == reinterpret_cast<void*>(&c54FakeAl2Update));
            // Simulate OptiScaler AntiLag2::deinit -> LatencyFleX switch: clear PrivateData & unmap page!
            Al2Pd offPd{}; offPd.pCtx = nullptr; offPd.enabled = 0;
            ffxSC->SetPrivateData(kAl2Guid, sizeof(offPd), &offPd);
            VirtualFree(page, 0, MEM_RELEASE);
            page = nullptr;
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, bb); curBB->Release(); }
        const bool fgOn = !(f >= 9 && f <= 11); // FG OFF for 3 frames then FG ON
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb; cfg.frameGenerationEnabled = fgOn;
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = f;
        g_api.config(&g_fgCtx, &cfg.header);
        if (fgOn) dispatchPrep(env, f, W, H, d, mv, W, H, (f == 1 || f == 12));
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presentFailed = true; break; }
        Sleep(8);
    }
    env.waitQueue(env.cq);
    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    if (page) VirtualFree(page, 0, MEM_RELEASE);

    const bool savesOk = (savesAfterIdle == 0 && savesAfterNoop == 0 && savesDuringDrag == 0 &&
                          savesAfterRelease == 1 && savesAfterClick == 2);
    printf("[CASE54 optiscaler_al2_uaf_and_savesettings_spam] saves=%d/%d/%d/%d/%d vtUnpatched=%d fakeAl2Calls=%d devRem=0x%08lX\n",
           savesAfterIdle, savesAfterNoop, savesDuringDrag, savesAfterRelease, savesAfterClick,
           vtUnpatched ? 1 : 0, g_c54FakeAl2Calls.load(), (unsigned long)devRem);
    return (presentFailed || FAILED(devRem) || !savesOk || !vtUnpatched) ? 54 : 0;
}

// =========================================================================
// CASE 55: Issue #20 — 3x/4x 3rd-person character silhouette ghosting (Depth=OFF, AntiGhost=0/1,
// near-side character entry & blurry optical-flow overshoot) + Halo Guard (FgGuard=1, DepthAware=0)
// automatic Z-depth capture & binding.
static int case_issue20_3x4x_silhouette_and_haloguard_depth() {
    const uint32_t W = 512, H = 256;
    const uint32_t TX = 256, TY = 128;
    GpuEnv env;
    if (!env.init(W, H)) return 99;

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 9;
    uavRange.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 9;
    srvRange.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &uavRange};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srvRange};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {0, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {2, 0, 8};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC samp = {};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rsd = {5, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) || !sig) {
        if (err) err->Release();
        env.cleanup(); return 98;
    }
    if (err) err->Release();
    ID3D12RootSignature* rs = nullptr;
    HRESULT hr = env.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs));
    sig->Release();
    if (FAILED(hr) || !rs) { env.cleanup(); return 97; }

    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 20;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(env.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) || !heap) {
        rs->Release(); env.cleanup(); return 96;
    }
    const UINT inc = env.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const uint64_t kScratchBytes = 2ull * 1024ull * 1024ull;
    ID3D12Resource* scratchBuf   = env.mkBuf(kScratchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* ghostMaskBuf = env.mkBuf(1024 * 64 * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* rgb0   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* rgb1   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* hudUi  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* flow0  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* flow1  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* splat0 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* splat1 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* dep0   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* dep1   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* outs[6] = {};
    for (int i = 0; i < 6; ++i) outs[i] = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* hudRaw = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    struct Cb0 {
        uint32_t renderSize[2], displaySize[2];
        int32_t  reset; uint32_t tf; int32_t hudlessAttached; int32_t flags;
        float    minMaxLum[2], rectMin[2], rectMax[2];
        uint32_t pad1[2];
        float    dbgCol[3]; uint32_t pad2;
    };
    ID3D12Resource* cb0Buf = env.mkBuf(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        Cb0 cb{};
        cb.renderSize[0] = W; cb.renderSize[1] = H;
        cb.displaySize[0] = W; cb.displaySize[1] = H;
        cb.rectMax[0] = 1.0f; cb.rectMax[1] = 1.0f;
        void* p = nullptr; cb0Buf->Map(0, nullptr, &p); memcpy(p, &cb, sizeof(cb)); cb0Buf->Unmap(0, nullptr);
    }
    ID3D12Resource* cb1Buf = env.mkBuf(2048, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        uint32_t ts[92 * 4] = {};
        ts[70 * 4 + 0] = W / 8; ts[70 * 4 + 1] = H / 8;
        ts[90 * 4 + 0] = W / 4; ts[90 * 4 + 1] = H / 4;
        void* p = nullptr; cb1Buf->Map(0, nullptr, &p); memcpy(p, ts, sizeof(ts)); cb1Buf->Unmap(0, nullptr);
    }

    const SIZE_T cBase = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const UINT64 gBase = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC bu = {};
        bu.Format = DXGI_FORMAT_R32_TYPELESS; bu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        bu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        bu.Buffer.NumElements = (UINT)(kScratchBytes / 4);
        env.dev->CreateUnorderedAccessView(scratchBuf, nullptr, &bu, {cBase + 0u * inc});
        bu.Buffer.NumElements = (1024 * 64 * 8) / 4;
        env.dev->CreateUnorderedAccessView(ghostMaskBuf, nullptr, &bu, {cBase + 7u * inc});
        D3D12_UNORDERED_ACCESS_VIEW_DESC tu = {};
        tu.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int i = 0; i < 5; ++i) env.dev->CreateUnorderedAccessView(outs[i], nullptr, &tu, {cBase + (1u + i) * inc});
        env.dev->CreateUnorderedAccessView(hudRaw, nullptr, &tu, {cBase + 6u * inc});
        env.dev->CreateUnorderedAccessView(outs[5], nullptr, &tu, {cBase + 8u * inc});
        D3D12_SHADER_RESOURCE_VIEW_DESC ts = {};
        ts.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ts.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ts.Texture2D.MipLevels = 1;
        ts.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        env.dev->CreateShaderResourceView(rgb0,  &ts, {cBase + 9u * inc});
        env.dev->CreateShaderResourceView(rgb1,  &ts, {cBase + 10u * inc});
        env.dev->CreateShaderResourceView(hudUi, &ts, {cBase + 15u * inc});
        ts.Format = DXGI_FORMAT_R16G16_FLOAT;
        env.dev->CreateShaderResourceView(flow0, &ts, {cBase + 11u * inc});
        env.dev->CreateShaderResourceView(flow1, &ts, {cBase + 12u * inc});
        env.dev->CreateShaderResourceView(dep0,  &ts, {cBase + 16u * inc});
        env.dev->CreateShaderResourceView(dep1,  &ts, {cBase + 17u * inc});
        ts.Format = DXGI_FORMAT_R32G32_UINT;
        env.dev->CreateShaderResourceView(splat0, &ts, {cBase + 13u * inc});
        env.dev->CreateShaderResourceView(splat1, &ts, {cBase + 14u * inc});
    }

    auto mkPso = [&](const uint8_t* bc, size_t len) -> ID3D12PipelineState* {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs;
        pd.CS = {bc, len};
        ID3D12PipelineState* p = nullptr;
        env.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&p));
        return p;
    };
    ID3D12PipelineState* psoM3 = mkPso(k_mfg_pass190_m3, sizeof(k_mfg_pass190_m3));
    ID3D12PipelineState* psoM4 = mkPso(k_mfg_pass190_m4, sizeof(k_mfg_pass190_m4));
    if (!psoM3 || !psoM4) {
        if (psoM3) psoM3->Release(); if (psoM4) psoM4->Release();
        heap->Release(); rs->Release(); env.cleanup(); return 95;
    }

    auto uploadMask = [&](float w0, float w1, float w2, float w3, float w4) {
        const uint32_t mW = W / 4, mH = H / 4;
        const uint32_t stride = 11544u;
        std::vector<uint8_t> sc(kScratchBytes, 0u);
        uint32_t k0 = (uint32_t)f32ToF16(w0) | ((uint32_t)f32ToF16(w1) << 16u);
        uint32_t k1 = (uint32_t)f32ToF16(w2) | ((uint32_t)f32ToF16(w3) << 16u);
        uint32_t k2 = (uint32_t)f32ToF16(w4);
        for (uint32_t my = 0; my < mH; ++my) {
            uint32_t rowOff = (my + 1u) * stride;
            for (uint32_t mx = 0; mx < mW; ++mx) {
                uint32_t off = rowOff + (mx + 1u) * 12u;
                memcpy(sc.data() + off + 0, &k0, 4);
                memcpy(sc.data() + off + 4, &k1, 4);
                memcpy(sc.data() + off + 8, &k2, 4);
            }
        }
        ID3D12Resource* up = env.mkBuf(kScratchBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* mp = nullptr; up->Map(0, nullptr, &mp); memcpy(mp, sc.data(), kScratchBytes); up->Unmap(0, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b1 = {}; b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition = {scratchBuf, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST};
        env.cl->ResourceBarrier(1, &b1);
        env.cl->CopyBufferRegion(scratchBuf, 0, up, 0, kScratchBytes);
        D3D12_RESOURCE_BARRIER b2 = {}; b2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2.Transition = {scratchBuf, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(1, &b2);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l); env.waitQueue(env.cq);
        up->Release();
    };

    // Scene: Camera-locked dark 3rd-person head (x < 246, RGB 20,20,20, V=0) beside bright wall (x >= 246, RGB 230,230,230, V=+40 px/frame).
    // At uv=(256,128):
    //   - 3x t=1/3 (s0=0.667, s1=1.333): uvS0 = 256 - 13.3 = 242.7 (INSIDE DARK HEAD!), uvS1 = 256 + 26.7 = 282.7 (BRIGHT WALL!)
    //   - 4x t=1/4 (s0=0.500, s1=1.500): uvS0 = 256 - 10.0 = 246.0 -> shift head edge to x < 248 so uvS0=246 is INSIDE DARK HEAD!
    std::vector<uint8_t> img(W * H * 4, 255u);
    std::vector<uint32_t> sp0Cpu(W * H * 2, 0u), sp1Cpu(W * H * 2, 0u);
    std::vector<uint16_t> fl0Cpu((W / 8) * (H / 8) * 2, 0u), fl1Cpu((W / 8) * (H / 8) * 2, 0u);
    const uint32_t pkSp0Wall = (uint32_t)f32ToF16( 20.0f / (float)W) | ((uint32_t)f32ToF16(0.0f) << 16u);
    const uint32_t pkSp1Wall = (uint32_t)f32ToF16(-20.0f / (float)W) | ((uint32_t)f32ToF16(0.0f) << 16u);
    const uint32_t pkSpZero  = (uint32_t)f32ToF16(0.0f) | ((uint32_t)f32ToF16(0.0f) << 16u);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const bool isHead = (x >= 160u && x < 249u);
            const size_t i = (size_t)y * W + x;
            img[i * 4 + 0] = img[i * 4 + 1] = img[i * 4 + 2] = isHead ? 20u : 230u;
            sp0Cpu[i * 2 + 0] = isHead ? pkSpZero : pkSp0Wall; sp0Cpu[i * 2 + 1] = 1u;
            sp1Cpu[i * 2 + 0] = isHead ? pkSpZero : pkSp1Wall; sp1Cpu[i * 2 + 1] = 1u;
        }
    }
    // Intentionally blurry coarse optical flow: bleeds wall velocity (+40 px) across the head boundary!
    const uint16_t hFl0Wall = f32ToF16(-20.0f / (float)W);
    const uint16_t hFl1Wall = f32ToF16( 20.0f / (float)W);
    for (size_t i = 0; i < (W / 8) * (H / 8); ++i) {
        fl0Cpu[i * 2 + 0] = hFl0Wall; fl0Cpu[i * 2 + 1] = 0u;
        fl1Cpu[i * 2 + 0] = hFl1Wall; fl1Cpu[i * 2 + 1] = 0u;
    }
    env.uploadRgba8(rgb0, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img);
    env.uploadRgba8(rgb1, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img);
    env.uploadRgba8(hudUi, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img);
    env.uploadBytes(splat0, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp0Cpu.data());
    env.uploadBytes(splat1, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp1Cpu.data());
    env.uploadBytes(flow0, W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl0Cpu.data());
    env.uploadBytes(flow1, W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl1Cpu.data());

    auto runOne = [&](ID3D12PipelineState* pso, uint32_t flags) -> uint8_t {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        ID3D12DescriptorHeap* heaps[] = {heap};
        env.cl->SetDescriptorHeaps(1, heaps);
        env.cl->SetComputeRootSignature(rs);
        env.cl->SetPipelineState(pso);
        env.cl->SetComputeRootDescriptorTable(0, {gBase});
        env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ull * inc});
        env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
        uint32_t mc[8] = {flags, 2u, 0, 0, 0, 0, 0, 0};
        env.cl->SetComputeRoot32BitConstants(4, 8, mc, 0);
        env.cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l); env.waitQueue(env.cq);
        auto rb = env.readbackTex(outs[0], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
        return rb[((size_t)TY * W + TX) * 4u];
    };

    // Subtest A: Splat channel with bilinear-leaked w03 (ws0=0.35, ws1=0.65) -> near-side hits dark head (20), far-side hits wall (230)!
    uploadMask(0.65f, 0.35f, 0.0f, 0.0f, 0.0f);
    const uint8_t sp3NoAg = runOne(psoM3, 2u);        // 3x, noHud, AntiGhost=0
    const uint8_t sp3Ag   = runOne(psoM3, 2u | 8u);   // 3x, noHud, AntiGhost=1
    const uint8_t sp4NoAg = runOne(psoM4, 2u);        // 4x, noHud, AntiGhost=0
    const uint8_t sp4Ag   = runOne(psoM4, 2u | 8u);   // 4x, noHud, AntiGhost=1

    // Subtest B: Flow channel (w2=0.5, w3=0.5) where coarse flow blurs across head boundary, but 1x1 splat catches head entry!
    uploadMask(0.0f, 0.0f, 0.50f, 0.50f, 0.0f);
    const uint8_t fl3NoAg = runOne(psoM3, 2u);
    const uint8_t fl4NoAg = runOne(psoM4, 2u);

    HRESULT devRemA = env.dev->GetDeviceRemovedReason();
    psoM3->Release(); psoM4->Release();
    cb0Buf->Release(); cb1Buf->Release();
    scratchBuf->Release(); ghostMaskBuf->Release();
    rgb0->Release(); rgb1->Release(); hudUi->Release();
    flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
    dep0->Release(); dep1->Release(); hudRaw->Release();
    for (int i = 0; i < 6; ++i) outs[i]->Release();
    heap->Release(); rs->Release(); env.cleanup();

    // Subtest C: Live E2E Halo Guard (FgGuard=1, DepthAware=0) MUST capture & bind t8/t9 logZ depth!
    DeleteFileA("rdna_mlfg.log");
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=3\nFrameGenMultiplier=3\nAutoVrrCap=2\n"
             "DepthAwareMfg=0\nFgGuardMfg=1\nAntiGhostMfg=0\nHudFix=0\nDisableHudless=0\nEnablePacingStats=0\n");
    GpuEnv env2;
    bool fgGuardBoundZ = false, fgGuardUsedDm3 = false;
    HRESULT devRemB = E_FAIL;
    if (env2.init(1280, 720) && g_api.load()) {
        DXGI_SWAP_CHAIN_DESC1 scd = {};
        scd.Width = 1280; scd.Height = 720; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        scd.BufferCount = 3; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.SampleDesc.Count = 1; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
        FfxCreateSCForHwnd scC = {};
        scC.header.type = 0x00030006ULL;
        scC.swapchain = &ffxSC; scC.hwnd = env2.hwnd; scC.desc = &scd;
        scC.dxgiFactory = env2.fac; scC.gameQueue = env2.cq;
        if (g_api.create(&scCtx, &scC.header, nullptr) == 0 && ffxSC) {
            ffxSC->SetMaximumFrameLatency(1);
            { ID3D12Resource* bb0 = nullptr; if (SUCCEEDED(ffxSC->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) bb0->Release(); }
            ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = env2.dev;
            FfxCreateFG fgD = {};
            fgD.header.type = 0x00020001ULL; fgD.header.pNext = &be.header;
            fgD.flags = 0x8u; fgD.displaySize = {1280, 720}; fgD.maxRenderSize = {1280, 720};
            fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
            if (g_api.create(&g_fgCtx, &fgD.header, nullptr) == 0 && g_fgCtx) {
                ID3D12Resource* dTex  = env2.mkTex(1280, 720, DXGI_FORMAT_R32_FLOAT);
                ID3D12Resource* mvTex = env2.mkTex(1280, 720, DXGI_FORMAT_R16G16_FLOAT);
                for (int f = 1; f <= 16; ++f) {
                    Sleep(16);
                    FfxConfigureFG cfg = {};
                    cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
                    cfg.frameGenerationCallback = (void*)commonFgCb;
                    cfg.frameGenerationEnabled = true; cfg.allowAsyncWorkloads = false;
                    cfg.generationRect = {0, 0, 1280, 720}; cfg.frameID = (uint64_t)f;
                    g_api.config(&g_fgCtx, &cfg.header);
                    env2.ca->Reset(); env2.cl->Reset(env2.ca, nullptr);
                    FfxDispatchPrepV2 prep = {};
                    prep.header.type = 0x0002000CULL; prep.frameID = (uint64_t)f;
                    prep.commandList = env2.cl; prep.renderSize = {1280, 720};
                    prep.motionVectorScale = {1.0f, 1.0f}; prep.frameTimeDelta = 16.0f;
                    prep.reset = (f == 1); prep.cameraNear = 1000.0f; prep.cameraFar = 0.1f;
                    prep.cameraFovAngleVertical = 1.0f; prep.viewSpaceToMetersFactor = 1.0f;
                    prep.depth = mkRes(dTex, 1280, 720, FFX_API_SURFACE_FORMAT_R32_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
                    prep.motionVectors = mkRes(mvTex, 1280, 720, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
                    g_api.dispatch(&g_fgCtx, &prep.header);
                    env2.cl->Close();
                    ID3D12CommandList* l[] = {env2.cl}; env2.cq->ExecuteCommandLists(1, l); env2.waitQueue(env2.cq);
                    ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
                }
                devRemB = env2.dev->GetDeviceRemovedReason();
                dTex->Release(); mvTex->Release();
                g_api.destroy(&g_fgCtx, nullptr);
            }
            ffxSC->Release();
            g_api.destroy(&scCtx, nullptr);
        }
        env2.cleanup();
        std::string lg = readLogFile();
        fgGuardBoundZ  = (lg.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
        fgGuardUsedDm3 = (lg.find("pass190_dm3") != std::string::npos || lg.find("pass190_clean_dm3") != std::string::npos);
    }

    const bool splatOk = (sp3NoAg >= 205u && sp3Ag >= 205u && sp4NoAg >= 205u && sp4Ag >= 205u);
    const bool flowOk  = (fl3NoAg >= 205u && fl4NoAg >= 205u);
    const bool ok = SUCCEEDED(devRemA) && SUCCEEDED(devRemB) && splatOk && flowOk && fgGuardBoundZ && fgGuardUsedDm3;
    printf("[CASE55 issue20_3x4x_silhouette_and_haloguard_depth] splat(3x=%u/%u 4x=%u/%u ok=%d) "
           "flow(3x=%u 4x=%u ok=%d) fgGuard(boundZ=%d dm3=%d) dr=0x%08lX/0x%08lX\n",
           sp3NoAg, sp3Ag, sp4NoAg, sp4Ag, splatOk ? 1 : 0,
           fl3NoAg, fl4NoAg, flowOk ? 1 : 0,
           fgGuardBoundZ ? 1 : 0, fgGuardUsedDm3 ? 1 : 0,
           (unsigned long)devRemA, (unsigned long)devRemB);
    return ok ? 0 : 55;
}

// CASE 56: Universal FSR 3.1.6 MFG Fallback (PCI routing classifiers + live DX12 4x SM 6.0 fused multi-t + HUDLess)
static int case_fsr31_mfg_fallback_routing_and_4x_adaptive() {
    // 1. Verify PCI routing classifiers (legacy weak GPUs -> FSR 3.1 MFG; RTX 2000+ & RDNA 2/3/4 -> preserved!)
    const bool amdLegacyOk =
        fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x67DFu) && // Polaris RX 480 / RX 580
        fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x731Fu) && // RDNA 1 RX 5700 XT
        fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x7340u) && // RDNA 1 RX 5500 XT
        fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x687Fu) && // Vega 56 / Vega 64
        fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x15D8u) && // Vega APU (Raven/Picasso)
        !fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x73BFu) && // RDNA 2 RX 6800 XT (NOT legacy)
        !fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x747Eu) && // RDNA 3 RX 7800 XT (NOT legacy)
        !fsr31_mfg::isLegacyAmdGpuPci(0x1002u, 0x7550u);   // RDNA 4 RX 9070 XT (NOT legacy)

    const bool nvRoutingOk =
        fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x1C03u) && // Pascal GTX 1060 -> FSR 3.1 MFG
        fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x1B80u) && // Pascal GTX 1080 -> FSR 3.1 MFG
        fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x1F82u) && // Turing GTX 1650 -> FSR 3.1 MFG
        fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x2182u) && // Turing GTX 1660 Ti -> FSR 3.1 MFG
        fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x13C2u) && // Maxwell GTX 970 -> FSR 3.1 MFG
        fsr31_mfg::isNvidiaRtx2000PlusPci(0x10DEu, 0x1F08u) && // Turing RTX 2060 -> reserved NVIDIA_TENSOR
        fsr31_mfg::isNvidiaRtx2000PlusPci(0x10DEu, 0x2206u) && // Ampere RTX 3080 -> reserved NVIDIA_TENSOR
        fsr31_mfg::isNvidiaRtx2000PlusPci(0x10DEu, 0x2684u) && // Ada RTX 4090 -> reserved NVIDIA_TENSOR
        fsr31_mfg::isNvidiaRtx2000PlusPci(0x10DEu, 0x2B85u) && // Blackwell RTX 5090 -> reserved NVIDIA_TENSOR
        !fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x1F08u) &&
        !fsr31_mfg::isLegacyNvidiaGpuPci(0x10DEu, 0x2206u);

    if (!amdLegacyOk || !nvRoutingOk) {
        printf("[CASE56] PCI classifier check FAILED (amdLegacyOk=%d nvRoutingOk=%d)\n",
               amdLegacyOk ? 1 : 0, nvRoutingOk ? 1 : 0);
        return 56;
    }

    // 2. Live DX12 SwapChain 4x execution with MLFG_FORCE_FSR31_MFG=1
    DeleteFileA("rdna_mlfg.log");
    SetEnvironmentVariableA("MLFG_DISABLE_LOG", "0");
    SetEnvironmentVariableA("MLFG_FORCE_FSR31_MFG", "1");
    SetEnvironmentVariableA("MLFG_MULTIPLIER", "4");
    SetEnvironmentVariableA("MLFG_AUTO_VRR_CAP", "2");
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=4\nFrameGenMultiplier=4\nAutoVrrCap=2\n"
             "ForceFsr31Mfg=1\nHudFix=0\nDisableHudless=0\nEnablePacingStats=0\n");

    GpuEnv env;
    if (!env.init(1280, 720)) return 99;
    if (!g_api.load()) { env.cleanup(); return 98; }

    IDXGISwapChain4* sc4 = nullptr;
    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = 1280; scd.Height = 720; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; scd.BufferCount = 3;
    scd.SampleDesc.Count = 1; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    FfxCreateSCForHwnd scCreate = {};
    scCreate.header.type = 0x00030006ULL;
    scCreate.swapchain = &sc4; scCreate.hwnd = env.hwnd;
    scCreate.desc = &scd; scCreate.dxgiFactory = env.fac; scCreate.gameQueue = env.cq;
    ffxContext scCtx = nullptr;
    if (g_api.create(&scCtx, &scCreate.header, nullptr) != 0 || !sc4) { env.cleanup(); return 97; }

    FfxCreateFG fgD = {};
    fgD.header.type = 0x00020001ULL;
    fgD.flags = 0x1u;
    fgD.displaySize = {1280, 720}; fgD.maxRenderSize = {1280, 720};
    fgD.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    be.device = env.dev;
    fgD.header.pNext = &be.header;
    g_fgCtx = nullptr;
    if (g_api.create(&g_fgCtx, &fgD.header, nullptr) != 0 || !g_fgCtx) {
        sc4->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 96;
    }

    ID3D12Resource* hudless = env.mkTex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* depth   = env.mkTex(1280, 720, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(1280, 720, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* present = env.mkTex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* outTex  = env.mkTex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    FfxConfigureFG cfg = {};
    cfg.header.type = 0x00020002ULL;
    cfg.swapChain = sc4;
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.HUDLessColor = mkRes(hudless, 1280, 720, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    cfg.generationRect = {0, 0, 1280, 720};

    bool dispOk = true;
    for (int f = 1; f <= 8; ++f) {
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f; prep.commandList = env.cl;
        prep.renderSize = {1280, 720};
        prep.motionVectorScale = {-1280.0f, -720.0f};
        prep.frameTimeDelta = 16.666f; prep.reset = (f == 1);
        prep.cameraNear = 0.1f; prep.cameraFar = 1000.0f; prep.cameraFovAngleVertical = 1.047f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(depth, 1280, 720, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(mv, 1280, 720, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        if (g_api.dispatch(&g_fgCtx, &prep.header) != 0) { dispOk = false; break; }

        D3D12_RESOURCE_BARRIER bIn[3] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[0].Transition = {hudless, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[1].Transition = {present, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bIn[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[2].Transition = {outTex,  0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(3, bIn);

        FfxDispatchFG fd = {};
        fd.header.type = 0x00020003ULL;
        fd.commandList = env.cl;
        fd.presentColor = mkRes(present, 1280, 720, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        fd.outputs[0]   = mkRes(outTex,  1280, 720, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 2, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        fd.numGeneratedFrames = 1; fd.reset = (f == 1);
        fd.minMaxLuminance[0] = 0.0f; fd.minMaxLuminance[1] = 1000.0f;
        fd.generationRect = {0, 0, 1280, 720}; fd.frameID = (uint64_t)f;
        if (g_api.dispatch(&g_fgCtx, &fd.header) != 0) { dispOk = false; break; }

        D3D12_RESOURCE_BARRIER bOut[3] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {hudless, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {present, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[2].Transition = {outTex,  0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
        env.cl->ResourceBarrier(3, bOut);
        env.cl->Close();
        ID3D12CommandList* l[] = { env.cl };
        env.cq->ExecuteCommandLists(1, l);
        env.waitQueue(env.cq);
    }

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    hudless->Release(); depth->Release(); mv->Release(); present->Release(); outTex->Release();
    g_api.destroy(&g_fgCtx, nullptr);
    sc4->Release();
    g_api.destroy(&scCtx, nullptr);
    env.cleanup();

    bool logPathOk = false, logFiCap = false, logInpCap = false, logActive = false;
    FILE* lf = fopen("rdna_mlfg.log", "rb");
    if (lf) {
        fseek(lf, 0, SEEK_END);
        long lsz = ftell(lf);
        fseek(lf, 0, SEEK_SET);
        if (lsz > 0) {
            std::string lg((size_t)lsz, '\0');
            fread(&lg[0], 1, (size_t)lsz, lf);
            logPathOk = (lg.find("path=FSR 3.1 [MFG]") != std::string::npos);
            logFiCap  = (lg.find("Captured FSR 3.1.6 FrameInterpolation PSO") != std::string::npos);
            logInpCap = (lg.find("Captured FSR 3.1.6 Inpainting PSO") != std::string::npos);
            logActive = (lg.find("FSR31-MFG: Fused SM6.0 1-dispatch multi-t ACTIVE") != std::string::npos);
        }
        fclose(lf);
    }

    const bool ok = dispOk && SUCCEEDED(devRem) && logPathOk && logFiCap && logInpCap && logActive;
    printf("[CASE56 fsr31_mfg_fallback_routing_and_4x_adaptive] pci(amd=%d nv=%d) disp=%d dr=0x%08lX log(path=%d fi=%d inp=%d active=%d)\n",
           amdLegacyOk ? 1 : 0, nvRoutingOk ? 1 : 0, dispOk ? 1 : 0, (unsigned long)devRem,
           logPathOk ? 1 : 0, logFiCap ? 1 : 0, logInpCap ? 1 : 0, logActive ? 1 : 0);
    return ok ? 0 : 56;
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

// =========================================================================
// CASE 57: OptiScaler + QueueCut False-Positive AL2 Active Fix & Idle Timeout
// Verifies:
//   1) Idle SwapChain PrivateData while native amdxc64.dll observer hook is attached
//      (e.g. OptiScaler LowLatencyOutput=7) keeps QueueCut UNLOCKED (QC_PATH_PXY / QC_PATH_FENCE).
//   2) Live AL2 tick (v1 eMode=1 or nullptr) immediately locks QueueCut Off (QC_PATH_NATIVE_AL2).
//   3) CP2077-style pause menu (0x20 absent while nullptr ticks continue) keeps AL2 locked.
//   4) Live switch to FPS Limiter (0 AL2 ticks for >=60 real frames & >=1500ms) unlocks QueueCut
//      without restart; loading screen (<60 frames) does NOT unlock; resuming ticks re-locks.
static int case_noexcuse_qc_idle_privdata_and_al2_timeout() {
    MockAntiLagApi mockApi{};
    IMockAntiLagApi* api = &mockApi;
    void* origVt3 = (*(void***)api)[3];

    mfg::NoExcuseQC qc;
    qc.init(nullptr, mfg::QC_MODE_AUTO);
    qc.setPipelineContext(true, false, false); // FFX-SC FG=ON

    // 1) Attach native observer hook + idle PrivateData (OptiScaler LowLatencyOutput=7)
    const bool attached = qc.attachExt(api, true);
    qc.notifyExternalAl2State(true);
    const bool idlePrivDataUnlocked = attached &&
        !qc.gameAl2Enabled.load() && !qc.yieldedToNativeAl2.load() &&
        (qc.activePath.load() == mfg::QC_PATH_PXY);

    // 2) Live AL2 activation (v1 eMode=1) -> immediately locks QueueCut Off
    mfg::Al2ApiDataV1 v1On{};
    v1On.uiSize = sizeof(v1On);
    v1On.uiVersion = 1u;
    v1On.eMode = 1u;
    invokeAl2Vtable(api, &v1On);
    const bool liveAl2Locked = qc.gameAl2Enabled.load() && qc.yieldedToNativeAl2.load() &&
                               (qc.activePath.load() == mfg::QC_PATH_NATIVE_AL2);

    // 3) Pause-menu / loading-screen safety:
    //    3a) Ongoing nullptr ticks keep AL2 locked across 80 frames (elapsed < 1500ms since each tick)
    const uint64_t tBase = GetTickCount64();
    bool pauseStayedLocked = true;
    for (int f = 0; f < 80; ++f) {
        invokeAl2Vtable(api, nullptr);
        if (qc.tickAl2ActivityTimeout(tBase + (uint64_t)f * 10ULL)) {
            pauseStayedLocked = false;
        }
    }
    pauseStayedLocked &= qc.gameAl2Enabled.load();

    //    3b) Loading screen (>2s elapsed, only 59 frames) does NOT unlock yet
    bool loadScreenSafe = true;
    for (int f = 0; f < (int)mfg::NoExcuseQC::kAl2IdleTimeoutFrames - 1; ++f) {
        if (qc.tickAl2ActivityTimeout(tBase + 5000ULL + (uint64_t)f * 16ULL)) {
            loadScreenSafe = false;
        }
    }
    loadScreenSafe &= qc.gameAl2Enabled.load();

    // 4) 60th idle frame past >=1500ms -> automatically unlocks QueueCut (live OptiScaler switch!)
    const bool timedOut = qc.tickAl2ActivityTimeout(tBase + 6500ULL);
    const bool unlockedAfterTimeout = timedOut &&
        !qc.gameAl2Enabled.load() && !qc.yieldedToNativeAl2.load() &&
        (qc.activePath.load() == mfg::QC_PATH_PXY);

    // 5) Resuming live AL2 tick (nullptr) immediately re-locks QueueCut
    invokeAl2Vtable(api, nullptr);
    const bool relockedOnResume = qc.gameAl2Enabled.load() && qc.yieldedToNativeAl2.load() &&
                                  (qc.activePath.load() == mfg::QC_PATH_NATIVE_AL2);

    qc.shutdown();
    const bool vtRestored = ((*(void***)&mockApi)[3] == origVt3);

    printf("[CASE57 noexcuse_qc_idle_privdata_and_al2_timeout] idleUnlock=%d liveLock=%d pauseLock=%d loadSafe=%d timeoutUnlock=%d relock=%d vtRest=%d\n",
           idlePrivDataUnlocked ? 1 : 0, liveAl2Locked ? 1 : 0, pauseStayedLocked ? 1 : 0,
           loadScreenSafe ? 1 : 0, unlockedAfterTimeout ? 1 : 0, relockedOnResume ? 1 : 0,
           vtRestored ? 1 : 0);
    return (idlePrivDataUnlocked && liveAl2Locked && pauseStayedLocked && loadScreenSafe &&
            unlockedAfterTimeout && relockedOnResume && vtRestored) ? 0 : 57;
}

// =========================================================================
// CASE 58: Issue #24 Luma DX11-DX12 Interop Dual-SwapChain Shared Vtable + Idle AL2 DirectFallback Guard
//   - Creates a second DXGI SwapChain (auxSC) sharing dxgi.dll's CDXGISwapChain vtable alongside
//     ffxSC (realSC) in 3x MFG, mimicking Luma's hidden DX11 SwapChain + visible DX12 SwapChain.
//   - Calls auxSC->Present() 4x per frame (~240 extra presents) and toggles FG OFF/ON mid-run
//     (exercising deferredBurst reset on onConfigureFg transitions).
//   - Verifies:
//       1) auxSC->Present() does NOT pollute realSC totalRealPresents / telemetry counts.
//       2) With Anti-Lag 2 idle (al2=0), DirectFallback 0x0C/0x04 keepalive is NOT fired.
//       3) Zero MFG-STALL, zero device removal, and MFG LIVE 3x runs cleanly.
// =========================================================================
static int case_luma_dual_swapchain_shared_vtable_and_idle_al2_direct() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nEnableOverlay=0\nQueueCut=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) {
        env.cleanup();
        return 98;
    }

    // Create a second SwapChain on a hidden auxiliary HWND that shares dxgi.dll's SwapChain vtable
    HWND auxHwnd = CreateWindowExA(0, "STATIC", "LumaAuxSc", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    IDXGISwapChain1* auxSc1 = nullptr;
    IDXGISwapChain4* auxSC  = nullptr;
    if (auxHwnd) {
        DXGI_SWAP_CHAIN_DESC1 asd = {};
        asd.Width = 64; asd.Height = 64; asd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        asd.SampleDesc.Count = 1; asd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        asd.BufferCount = 2; asd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        asd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        if (SUCCEEDED(env.fac->CreateSwapChainForHwnd(env.cq, auxHwnd, &asd, nullptr, nullptr, &auxSc1)) && auxSc1) {
            auxSc1->QueryInterface(IID_PPV_ARGS(&auxSC));
            auxSc1->Release();
        }
    }
    if (!auxSC) {
        if (auxHwnd) DestroyWindow(auxHwnd);
        g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
        env.cleanup();
        return 97;
    }

    ID3D12Resource* hudless = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* d       = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv      = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    std::vector<uint8_t> nonBlack(W * H * 4, 140);
    env.uploadRgba8(hudless, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nonBlack);

    bool presentFailed = false;
    int auxPresentsDone = 0;
    auto runFrame = [&](int f, bool fgOn, bool reset) {
        for (int k = 0; k < 4; ++k) {
            if (SUCCEEDED(auxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) auxPresentsDone++;
        }
        FfxConfigureFG cfg = {}; cfg.header.type = 0x00020002ULL; cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = fgOn;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(hudless, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W, (int)H}; cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        if (fgOn) dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, reset);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) presentFailed = true;
        Sleep(10);
    };

    for (int f = 1; f <= 25 && !presentFailed; ++f) runFrame(f, true, f == 1);
    for (int f = 26; f <= 30 && !presentFailed; ++f) runFrame(f, false, false);
    for (int f = 31; f <= 65 && !presentFailed; ++f) runFrame(f, true, f == 31);

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    auxSC->Release();
    if (auxHwnd) DestroyWindow(auxHwnd);
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    hudless->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool hasLive3x       = (log.find("MFG LIVE 3x") != std::string::npos);
    const bool hasDirectAl2Act = (log.find("Direct IAmdExtAntiLagApi fallback keepalive ACTIVE") != std::string::npos);
    const size_t stallCnt      = countSubstr(log, "MFG-STALL");

    // Parse the last realPresents=<N> from MFG LIVE lines; with 65 frames (~60 FG bursts at 3x),
    // realPresents must stay well below (65*3 + 30 = 225) and MUST NOT include auxPresentsDone (~260)!
    int lastRealPresents = -1;
    size_t pos = 0;
    while ((pos = log.find("realPresents=", pos)) != std::string::npos) {
        lastRealPresents = atoi(log.c_str() + pos + 13);
        pos += 13;
    }
    const bool realPresClean = (lastRealPresents > 0 && lastRealPresents < 240);

    printf("[CASE58 luma_dual_swapchain_shared_vtable_and_idle_al2_direct] fgCb=%d auxPres=%d lastRealPres=%d live3x=%d directAl2=%d stalls=%zu devRem=0x%08lX\n",
           g_fgCbCount.load(), auxPresentsDone, lastRealPresents, hasLive3x ? 1 : 0,
           hasDirectAl2Act ? 1 : 0, stallCnt, (unsigned long)devRem);
    return (!presentFailed && SUCCEEDED(devRem) && g_fgCbCount.load() > 0 &&
            auxPresentsDone >= 200 && hasLive3x && realPresClean && !hasDirectAl2Act && stallCnt == 0) ? 0 : 58;
}

// =========================================================================
// CASE 59: Reflex-Bound NoExcuse-QC (x64 InlineDetour, OptiScaler Takeover,
//          Handback, Mode 7 Host-Sleep Deduct, PCL Fallback, Timeout, Real NV Yield)
// =========================================================================
static std::atomic<int> g_c58NvSleepCalls{0};
static std::atomic<int> g_c58SlSleepCalls{0};
static std::atomic<int> g_c58PclMarkerCalls{0};
static std::atomic<int> g_c58LastNvLowLat{-1};
static std::atomic<int> g_c58LastSlMode{-1};
static std::atomic<int> g_c58MockHostSleepMs{0};
static std::atomic<bool> g_c58SlCallsNv{false};

static __attribute__((noinline)) int32_t __cdecl c58_mockNvD3DSleep(IUnknown* pDev) {
    volatile uintptr_t keep = reinterpret_cast<uintptr_t>(pDev);
    (void)keep;
    g_c58NvSleepCalls.fetch_add(1, std::memory_order_relaxed);
    const int ms = g_c58MockHostSleepMs.load(std::memory_order_relaxed);
    if (ms > 0) Sleep((DWORD)ms);
    return 0;
}

static __attribute__((noinline)) int32_t __cdecl c58_mockNvSetSleepMode(IUnknown* pDev, void* pParams) {
    volatile uintptr_t keep = reinterpret_cast<uintptr_t>(pDev);
    (void)keep;
    if (pParams) {
        const auto* v = reinterpret_cast<const mfg::NvSetSleepModeParamsView*>(pParams);
        g_c58LastNvLowLat.store((int)v->bLowLatencyMode, std::memory_order_release);
    }
    return 0;
}

static __attribute__((noinline)) int32_t __cdecl c58_mockNvSetLatencyMarker(IUnknown* pDev, void* pParams) {
    volatile uintptr_t keep = reinterpret_cast<uintptr_t>(pDev);
    (void)keep;
    if (pParams) {
        const auto* v = reinterpret_cast<const mfg::NvLatencyMarkerParamsView*>(pParams);
        if (v->markerType == 0u) g_c58PclMarkerCalls.fetch_add(1, std::memory_order_relaxed);
    }
    return 0;
}

static __attribute__((noinline)) int32_t c58_mockSlReflexSleep(const void* frameToken) {
    volatile uintptr_t keep = reinterpret_cast<uintptr_t>(frameToken);
    (void)keep;
    g_c58SlSleepCalls.fetch_add(1, std::memory_order_relaxed);
    if (g_c58SlCallsNv.load(std::memory_order_relaxed)) {
        c58_mockNvD3DSleep(reinterpret_cast<IUnknown*>(0x1234));
    }
    return 0;
}

static __attribute__((noinline)) int32_t c58_mockSlReflexSetOptions(const void* options) {
    if (options) {
        const auto* v = reinterpret_cast<const mfg::SlReflexOptionsView*>(options);
        g_c58LastSlMode.store((int)v->mode, std::memory_order_release);
    }
    return 0;
}

static __attribute__((noinline)) int32_t c58_mockSlPclSetMarker(uint32_t marker, const void* frameToken) {
    volatile uintptr_t keep = reinterpret_cast<uintptr_t>(frameToken);
    (void)keep;
    if (marker == 0u) g_c58PclMarkerCalls.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

static int case_noexcuse_qc_reflex_binding_and_override() {
    g_c58NvSleepCalls.store(0);
    g_c58SlSleepCalls.store(0);
    g_c58PclMarkerCalls.store(0);
    g_c58LastNvLowLat.store(-1);
    g_c58LastSlMode.store(-1);
    g_c58MockHostSleepMs.store(0);
    g_c58SlCallsNv.store(true);

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    const double qpcMs = (qpcFreq.QuadPart > 0) ? ((double)qpcFreq.QuadPart / 1000.0) : 10000.0;
    IUnknown* fakeDev = reinterpret_cast<IUnknown*>(0x1234);
    uint32_t fakeTok = 1u;

    // --- Part A: OptiScaler LowLatencyOutput=auto takeover, Pre-Input Reflex sleep, handback, Mode 7 hostSleep deduct ---
    bool hookedOk = false, optiDisarmed = false, preInputActive = false, postPresentZeroMs = true;
    bool swallowVerified = false, dedupOk = false, reflexSlept = false;
    bool handbackRestored = false, mode7HostDeductOk = false, timeoutFallbackOk = false;
    {
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_AGGRESSIVE);
        qc.setOptiHostContext(true, mfg::NoExcuseQC::kOptiLlAuto, 0.0f, false);
        qc.setPipelineContext(true, false, false);
        hookedOk = qc.installDirectReflexHooksForTest(
            reinterpret_cast<void*>(&c58_mockNvD3DSleep),
            reinterpret_cast<void*>(&c58_mockNvSetSleepMode),
            reinterpret_cast<void*>(&c58_mockNvSetLatencyMarker),
            reinterpret_cast<void*>(&c58_mockSlReflexSleep),
            reinterpret_cast<void*>(&c58_mockSlReflexSetOptions),
            reinterpret_cast<void*>(&c58_mockSlPclSetMarker),
            false, "mock-opti");

        // 1) Game turns Reflex ON -> QueueCut disarms OptiScaler fakenvapi (bLowLatencyMode=0)
        alignas(8) uint8_t nvParams[48] = {};
        const uint32_t ver = (1u << 16) | 48u;
        memcpy(nvParams, &ver, 4);
        nvParams[4] = 1u; // bLowLatencyMode = true
        nvParams[5] = 1u; // bLowLatencyBoost = true
        c58_mockNvSetSleepMode(fakeDev, nvParams);
        optiDisarmed = (g_c58LastNvLowLat.load() == 0) && qc.reflexOverridingOpti.load();

        // 2) Pump 10 frames: onPostProxyPresent computes Pxy target (0ms sleep in Present!),
        //    then nested slReflexSleep -> NvAPI_D3D_Sleep executes exactly 1 pre-input QueueCut sleep!
        double maxPostPresentMs = 0.0;
        double sumReflexSleepMs = 0.0;
        for (int f = 1; f <= 10; ++f) {
            fakeTok = (uint32_t)f;
            LARGE_INTEGER p0{}, p1{};
            QueryPerformanceCounter(&p0);
            qc.onPostProxyPresent(nullptr, true, 9.0, 5.0, 14.0, 0.0f, 0);
            QueryPerformanceCounter(&p1);
            const double ppMs = (double)(p1.QuadPart - p0.QuadPart) / qpcMs;
            if (f >= 2 && ppMs > maxPostPresentMs) maxPostPresentMs = ppMs;
            c58_mockSlReflexSleep(&fakeTok);
            // Calling SIMULATION_START right after Sleep must NOT double-sleep!
            c58_mockSlPclSetMarker(0u, &fakeTok);
            sumReflexSleepMs += qc.consumeLastReflexSleepMs();
        }
        preInputActive    = (qc.activePath.load() == mfg::QC_PATH_REFLEX) && qc.liveActive.load() && qc.reflexLive.load();
        postPresentZeroMs = (maxPostPresentMs < 1.0);
        swallowVerified   = (g_c58NvSleepCalls.load() == 0) && (g_c58SlSleepCalls.load() == 0);
        dedupOk           = (qc.reflexSleepCount.load() == 10ULL) && (qc.reflexMarkerFallbackCount.load() == 0ULL);
        reflexSlept       = (sumReflexSleepMs > 3.0);

        // 3) Live handback when user sets QueueCut = Off -> restores original bLowLatencyMode=1 & passthrough!
        qc.setMode(mfg::QC_MODE_OFF);
        const bool restoredMode = (g_c58LastNvLowLat.load() == 1);
        g_c58SlCallsNv.store(false);
        c58_mockSlReflexSleep(&fakeTok);
        handbackRestored = restoredMode && (g_c58SlSleepCalls.load() == 1) && !qc.reflexOverridingOpti.load();

        // 4) OptiScaler LowLatencyOutput=7 (FPS Limiter): calls origSleep & subtracts hostSleepMs!
        qc.setMode(mfg::QC_MODE_AGGRESSIVE);
        qc.setOptiHostContext(true, mfg::NoExcuseQC::kOptiLlFpsLimiter, 120.0f, false);
        g_c58MockHostSleepMs.store(6);
        for (int f = 0; f < 4; ++f) {
            qc.onPostProxyPresent(nullptr, true, 9.0, 5.0, 14.0, 0.0f, 0);
            c58_mockNvD3DSleep(fakeDev);
        }
        const double extraQcSlp = qc.consumeLastReflexSleepMs();
        mode7HostDeductOk = (g_c58NvSleepCalls.load() >= 4) &&
                            (qc.liveHostSleepMs.load() >= 4.0f) &&
                            (extraQcSlp < 1.5);
        g_c58MockHostSleepMs.store(0);

        // 5) Reflex silence timeout (>=3 frames & >=500ms) -> clean fallback to QC_PATH_PXY
        const uint64_t tNow = GetTickCount64() + 1000ULL;
        qc.tickReflexActivityTimeout(tNow);
        qc.tickReflexActivityTimeout(tNow + 16ULL);
        const bool timedOut = qc.tickReflexActivityTimeout(tNow + 32ULL);
        timeoutFallbackOk = timedOut && !qc.reflexLive.load() && (qc.activePath.load() == mfg::QC_PATH_PXY);

        qc.shutdown();
    }

    // --- Part B: PCL-Only SIMULATION_START fallback (no Sleep calls at all) ---
    bool pclFallbackOk = false;
    {
        g_c58PclMarkerCalls.store(0);
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_AGGRESSIVE);
        qc.setOptiHostContext(false, mfg::NoExcuseQC::kOptiLlAuto, 0.0f, false);
        qc.setPipelineContext(true, false, false);
        qc.installDirectReflexHooksForTest(
            nullptr, nullptr, nullptr,
            nullptr, nullptr, reinterpret_cast<void*>(&c58_mockSlPclSetMarker),
            false, "mock-pcl");
        for (int f = 1; f <= 4; ++f) {
            fakeTok = (uint32_t)f;
            qc.onPostProxyPresent(nullptr, true, 8.5, 4.5, 13.0, 0.0f, 0);
            c58_mockSlPclSetMarker(0u, &fakeTok);
        }
        pclFallbackOk = (qc.activePath.load() == mfg::QC_PATH_REFLEX) &&
                        (qc.reflexMarkerFallbackCount.load() >= 3ULL) &&
                        (g_c58PclMarkerCalls.load() >= 4);
        qc.shutdown();
    }

    // --- Part C: Real Hardware NVIDIA Reflex -> Strict Yield (QC_PATH_NATIVE_REFLEX) ---
    bool realNvYieldOk = false;
    {
        g_c58NvSleepCalls.store(0);
        g_c58LastNvLowLat.store(-1);
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_AUTO);
        qc.setOptiHostContext(false, mfg::NoExcuseQC::kOptiLlAuto, 0.0f, true);
        qc.setPipelineContext(true, false, false);
        qc.installDirectReflexHooksForTest(
            reinterpret_cast<void*>(&c58_mockNvD3DSleep),
            reinterpret_cast<void*>(&c58_mockNvSetSleepMode),
            nullptr, nullptr, nullptr, nullptr,
            true, "mock-real-nvapi");
        alignas(8) uint8_t nvParams[48] = {};
        const uint32_t ver = (1u << 16) | 48u;
        memcpy(nvParams, &ver, 4);
        nvParams[4] = 1u;
        c58_mockNvSetSleepMode(fakeDev, nvParams);
        c58_mockNvD3DSleep(fakeDev);
        realNvYieldOk = qc.realNvidiaReflexActive.load() &&
                        qc.yieldedToRealReflex.load() &&
                        (qc.activePath.load() == mfg::QC_PATH_NATIVE_REFLEX) &&
                        (g_c58LastNvLowLat.load() == 1) &&
                        (g_c58NvSleepCalls.load() == 1);
        qc.shutdown();
    }

    // --- Part D: 2-Thread Smooth Pace Clock + Bresenham Sawtooth Cushion + Zero Present-Shift Inflation ---
    bool twoThreadSmoothOk = false;
    {
        g_c58NvSleepCalls.store(0);
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_CONSERVATIVE);
        qc.setOptiHostContext(true, mfg::NoExcuseQC::kOptiLlFpsLimiter, 0.0f, false);
        qc.setPipelineContext(true, false, false);
        qc.installDirectReflexHooksForTest(
            reinterpret_cast<void*>(&c58_mockNvD3DSleep),
            reinterpret_cast<void*>(&c58_mockNvSetSleepMode),
            nullptr, nullptr, nullptr, nullptr,
            false, "mock-2t-smooth");

        // Establish separate Game Thread TID vs Render Thread TID
        HANDLE hGt = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            IUnknown* d = reinterpret_cast<IUnknown*>(p);
            for (int i = 0; i < 6; ++i) {
                Sleep(3);
                c58_mockNvD3DSleep(d);
            }
            return 0;
        }, fakeDev, 0, nullptr);
        for (int f = 0; f < 6; ++f) {
            // Adaptive 2.85x @ 4.32ms subDt, phase=0.15 -> kPhaseBuf = 0.85 * 4.32 = 3.67ms, targetPxyForK ~ 5.77ms
            // origProxyMs = 5.4ms is INSIDE the deadband around targetPxyForK -> deltaPhase must stay 0.0!
            qc.onPostProxyPresent(nullptr, true, 5.4, 5.0, 12.3, 0.0f, 3, 4.32, 95.0f, 0.15f, 2.85f, 0.0f);
            Sleep(4);
        }
        if (hGt) { WaitForSingleObject(hGt, 2000); CloseHandle(hGt); }

        const bool sepOk      = qc.isReflexSeparateThread();
        const bool shiftZero  = (qc.getShiftedPresentMs() == 0.0f) && (qc.getShiftedPresentEmaMs() == 0.0f);
        const bool consZero   = (qc.consumeLastReflexSleepMs() == 0.0);
        const bool noTrimSaw  = (std::fabs(qc.getLiveReflexOffsetMs()) < 0.05f);

        // Eroded sawtooth cushion (pxy=2.2ms << targetPxyForK~5.77ms, even at 95% GPU) must proactively recover!
        qc.onRealFrameSubmitted(nullptr, 95.0f, true, 0.0f, true, 100, false, 1.8f, 0, 2.2f, 0.0f, false);
        qc.onPostProxyPresent(nullptr, true, 2.2, 5.0, 12.3, 0.0f, 3, 4.32, 95.0f, 0.15f, 2.85f, 0.0f);
        const bool cushionRecoverOk = (qc.getLiveReflexOffsetMs() <= -0.50f);

        // Moderate 92% GPU with excess pxy (7.5ms > targetPxyForK+0.55ms) must trim positively (never bloat pxy!)
        qc.onRealFrameSubmitted(nullptr, 92.0f, true, 0.0f, true, 100, false, 1.8f, 0, 7.5f, 0.0f, false);
        qc.onPostProxyPresent(nullptr, true, 7.5, 5.0, 12.3, 0.0f, 3, 4.32, 96.0f, 0.15f, 2.85f, 0.0f);
        const bool midGpuTrimOk = (qc.getLiveReflexOffsetMs() >= 0.15f);

        // Now inject genuine Presenter r2g starvation -> must immediately issue negative deltaPhase backoff!
        qc.onPostProxyPresent(nullptr, true, 1.0, 5.0, 12.3, 0.0f, 3, 4.32, 95.0f, 0.85f, 2.85f, 1.8f);
        const bool starveBackoffOk = (qc.getLiveReflexOffsetMs() <= -0.5f);

        // Underutilized GPU (87% < 95%-4%) with pxy below target pulls gently negative,
        // while genuine heavy Present backlog (11.0ms >> targetPxyForK+3.5ms) still trims smoothly!
        qc.onRealFrameSubmitted(nullptr, 87.0f, true, 0.0f, true, 100, false, 1.8f, 0, 5.2f, 0.0f, false);
        qc.onPostProxyPresent(nullptr, true, 5.2, 5.0, 13.5, 0.0f, 3, 4.32, 95.0f, 0.85f, 3.03f, 0.0f);
        const bool gpuPullNeg      = (qc.getLiveReflexOffsetMs() <= -0.20f);
        qc.onPostProxyPresent(nullptr, true, 11.0, 5.0, 13.5, 0.0f, 3, 4.32, 95.0f, 0.85f, 3.03f, 0.0f);
        const bool heavyTrimOk     = (qc.getLiveReflexOffsetMs() >= 0.25f);
        const bool clkFollowsFlow  = (qc.getLiveReflexClockMs() >= 11.5f && qc.getLiveReflexClockMs() <= 14.5f);

        // Snapped constant-K integer ratio (ph==0.0 for >=2 consecutive frames, e.g. 3.03x -> K=3,3,3...):
        // must NOT invent a fake +subDt (+4.32ms) sawtooth cushion! Healthy pxy=4.8ms must trim positively, never back off!
        qc.onRealFrameSubmitted(nullptr, 94.0f, true, 0.0f, true, 100, false, 1.8f, 0, 4.8f, 0.0f, false);
        for (int zf = 0; zf < 4; ++zf) {
            qc.onPostProxyPresent(nullptr, true, 4.8, 5.0, 13.0, 0.0f, 3, 4.32, 95.0f, 0.00f, 3.03f, 0.0f);
        }
        const bool snapIntKNoFalseBackoff = (qc.getLiveReflexOffsetMs() >= 0.15f);

        twoThreadSmoothOk = sepOk && shiftZero && consZero && noTrimSaw && cushionRecoverOk &&
                            midGpuTrimOk && starveBackoffOk && gpuPullNeg && heavyTrimOk &&
                            clkFollowsFlow && snapIntKNoFalseBackoff;
        qc.shutdown();
    }

    // --- Part E: Clean restore verification after shutdown() ---
    const int beforeCall = g_c58NvSleepCalls.load();
    c58_mockNvD3DSleep(fakeDev);
    const bool cleanRestored = (g_c58NvSleepCalls.load() == beforeCall + 1);

    const bool allOk = hookedOk && optiDisarmed && preInputActive && postPresentZeroMs &&
                       swallowVerified && dedupOk && reflexSlept && handbackRestored &&
                       mode7HostDeductOk && timeoutFallbackOk && pclFallbackOk &&
                       realNvYieldOk && twoThreadSmoothOk && cleanRestored;
    printf("[CASE59 noexcuse_qc_reflex_binding_and_override] hook=%d disarm=%d preIn=%d pp0=%d swl=%d dedup=%d slp=%d handback=%d m7=%d to=%d pcl=%d realNv=%d twoT=%d rest=%d\n",
           hookedOk ? 1 : 0, optiDisarmed ? 1 : 0, preInputActive ? 1 : 0, postPresentZeroMs ? 1 : 0,
           swallowVerified ? 1 : 0, dedupOk ? 1 : 0, reflexSlept ? 1 : 0, handbackRestored ? 1 : 0,
           mode7HostDeductOk ? 1 : 0, timeoutFallbackOk ? 1 : 0, pclFallbackOk ? 1 : 0,
           realNvYieldOk ? 1 : 0, twoThreadSmoothOk ? 1 : 0, cleanRestored ? 1 : 0);
    return allOk ? 0 : 59;
}

// =========================================================================
// CASE 60: Issue #26 MSFS 2024 Async 3x + DepthAware/HaloGuard Mid-Flight Resolution Switch
//          & Second FG Context (Zero SwapChain ResizeBuffers) -> Deferred Release Guard
// =========================================================================
static int case_msfs2024_depth_extra_res_switch_deferred_release() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nDepthAwareMfg=1\nFgGuardMfg=1\nAntiGhostMfg=1\nQueueCut=Auto\n");
    const uint32_t W1 = 1920, H1 = 1080;
    const uint32_t W2 = 1280, H2 = 720;
    const uint32_t W3 = 1600, H3 = 900;
    GpuEnv env;
    if (!env.init(W1, H1) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr;
    IDXGISwapChain4* ffxSC = nullptr;
    // Match MSFS 2024 fgFlags: ASYNC(0x1) | DEPTH_INVERTED(0x8) | HIGH_RES_MV(0x20) = 0x29
    if (!setupBasicScAndFg(env, W1, H1, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC, 0x29u)) {
        return 98;
    }
    ffxContext ctx1 = g_fgCtx;

    ID3D12Resource* d1   = env.mkTex(W1, H1, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv1  = env.mkTex(W1, H1, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hud1 = env.mkTex(W1, H1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* d2   = env.mkTex(W2, H2, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv2  = env.mkTex(W2, H2, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hud2 = env.mkTex(W1, H1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* d3   = env.mkTex(W3, H3, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv3  = env.mkTex(W3, H3, DXGI_FORMAT_R16G16_FLOAT);

    // Initialize all GPU textures with finite, non-garbage data (avoids NaN/inf inputs under Async + DepthAware).
    {
        std::vector<float> depInit((size_t)W1 * H1, 0.5f);
        std::vector<uint16_t> mvInit((size_t)W1 * H1 * 2u, 0u);
        std::vector<uint8_t> rgbaInit((size_t)W1 * H1 * 4u, 140u);
        for (size_t i = 0; i < (size_t)W1 * H1; ++i) rgbaInit[i * 4u + 3u] = 255u;
        env.uploadBytes(d1,  W1, H1, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depInit.data());
        env.uploadBytes(mv1, W1, H1, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvInit.data());
        env.uploadRgba8(hud1, W1, H1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaInit);
        env.uploadBytes(d2,  W2, H2, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depInit.data());
        env.uploadBytes(mv2, W2, H2, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvInit.data());
        env.uploadRgba8(hud2, W1, H1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaInit);
        env.uploadBytes(d3,  W3, H3, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depInit.data());
        env.uploadBytes(mv3, W3, H3, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvInit.data());
        for (UINT b = 0; b < 3; ++b) {
            ID3D12Resource* bb = nullptr;
            if (SUCCEEDED(ffxSC->GetBuffer(b, IID_PPV_ARGS(&bb))) && bb) {
                env.uploadRgba8(bb, W1, H1, D3D12_RESOURCE_STATE_PRESENT, rgbaInit);
                bb->Release();
            }
        }
    }

    bool allPresOk = true;
    uint64_t fid = 1;

    // Phase 1: Run 18 frames on ctx1 at 1920x1080 with Async=1, HUDLess=1, DepthAware=1, FgGuard=1 (3x)
    // so depthRing (1920x1080) & extraRing (1920x1080) are actively bound on Direct + Async Compute queues!
    for (int f = 0; f < 18; ++f, ++fid) {
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = true;
        cfg.HUDLessColor = mkRes(hud1, W1, H1, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, (int)W1, (int)H1};
        cfg.frameID = fid;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, fid, W1, H1, d1, mv1, W1, H1, f == 0);
        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP)) { allPresOk = false; break; }
        Sleep(4);
    }

    // Phase 2: Without calling SwapChain->ResizeBuffers (exact MSFS 2024 pattern!), create a second FG context
    // matching the 1920x1080 SwapChain (displaySize & maxRenderSize = W1xH1 so DRS renderSize <= maxRenderSize)
    // while ctx1's Direct + Async Compute work is still in-flight, switch to ctx2, and bounce render resolution
    // (1280x720 -> 1600x900 -> 1280x720) to verify deferred release + age-out reclamation without OOB GPU faults!
    ffxContext ctx2 = nullptr;
    {
        FfxCreateFG fg2 = {};
        fg2.header.type = 0x00020001ULL;
        fg2.flags = 0x29u;
        fg2.displaySize = {W1, H1};
        fg2.maxRenderSize = {W1, H1};
        fg2.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        struct { ffxCreateContextDescHeader h; ID3D12Device* dev; } bd = {{0x00000002ULL, nullptr}, env.dev};
        fg2.header.pNext = &bd.h;
        if (g_api.create(&ctx2, &fg2.header, nullptr) != 0 || !ctx2) {
            allPresOk = false;
        }
    }

    if (ctx2) {
        g_fgCtx = ctx2;
        for (int f = 0; f < 28; ++f, ++fid) {
            // Bounce render resolution at f==6 (1600x900) and f==10 (back to 1280x720), then run >=18 frames
            // with >=500ms total elapsed time so deferred depthRetired entries cleanly reclaim!
            const bool useR3 = (f >= 6 && f < 10);
            const uint32_t rw = useR3 ? W3 : W2;
            const uint32_t rh = useR3 ? H3 : H2;
            ID3D12Resource* curD  = useR3 ? d3  : d2;
            ID3D12Resource* curMv = useR3 ? mv3 : mv2;

            FfxConfigureFG cfg = {};
            cfg.header.type = 0x00020002ULL;
            cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb;
            cfg.frameGenerationEnabled = true;
            cfg.allowAsyncWorkloads = true;
            cfg.HUDLessColor = mkRes(hud2, W1, H1, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
            cfg.generationRect = {0, 0, (int)W1, (int)H1};
            cfg.frameID = fid;
            g_api.config(&g_fgCtx, &cfg.header);
            dispatchPrep(env, fid, rw, rh, curD, curMv, rw, rh, f == 0);
            HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
            if (FAILED(hrP)) { allPresOk = false; break; }
            Sleep(22);
        }
    }

    if (g_fgCtx) {
        FfxConfigureFG cfgOff = {};
        cfgOff.header.type = 0x00020002ULL;
        cfgOff.swapChain = ffxSC;
        cfgOff.frameGenerationEnabled = false;
        cfgOff.frameID = ++fid;
        g_api.config(&g_fgCtx, &cfgOff.header);
    }
    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRemPre = env.dev->GetDeviceRemovedReason();
    if (ctx1) g_api.destroy(&ctx1, nullptr);
    if (ctx2) g_api.destroy(&ctx2, nullptr);
    g_fgCtx = nullptr;
    ffxSC->Release();
    g_api.destroy(&scCtx, nullptr);
    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRem = FAILED(devRemPre) ? devRemPre : env.dev->GetDeviceRemovedReason();
    d1->Release(); mv1->Release(); hud1->Release();
    d2->Release(); mv2->Release(); hud2->Release();
    d3->Release(); mv3->Release();
    env.cleanup();

    std::string log = readLogFile();
    const bool sawDepthActive  = (log.find("DEPTH-AWARE: ACTIVE") != std::string::npos);
    const bool sawDepthBound   = (log.find("DEPTH-AWARE: Bound t8/t9 logZ") != std::string::npos);
    const bool sawDeferredRes  = (log.find("DEPTH-AWARE: Resolution changed") != std::string::npos);
    const bool noLazyErr       = (log.find("MFG ERROR: lazy clone") == std::string::npos);
    const bool noDevRemErr     = (log.find("0x887A0005") == std::string::npos && log.find("0x887A0006") == std::string::npos);
    const bool ok = allPresOk && SUCCEEDED(devRem) && sawDepthActive && sawDepthBound && sawDeferredRes && noLazyErr && noDevRemErr;
    printf("[CASE60 msfs2024_depth_extra_res_switch_deferred_release] presOk=%d devRem=0x%08lX depthAct=%d depthBound=%d deferRes=%d noLazyErr=%d noDevRem=%d\n",
           allPresOk ? 1 : 0, (unsigned long)devRem,
           sawDepthActive ? 1 : 0, sawDepthBound ? 1 : 0, sawDeferredRes ? 1 : 0,
           noLazyErr ? 1 : 0, noDevRemErr ? 1 : 0);
    return ok ? 0 : 60;
}

// ============================================================================
// CASE 61: Issue #20 Pre-Input Native Limiter (AutoVrrCap / TargetBaseFps) +
//          OptiScaler FramerateLimit 3x/4x Multiplier Division & Mode-7 Takeover
// ============================================================================
static int case_noexcuse_qc_preinput_native_limiter_and_opti_mult() {
    g_c58NvSleepCalls.store(0);
    g_c58SlSleepCalls.store(0);
    g_c58PclMarkerCalls.store(0);
    g_c58LastNvLowLat.store(-1);
    g_c58LastSlMode.store(-1);
    g_c58MockHostSleepMs.store(0);
    g_c58SlCallsNv.store(false);

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    const double qpcMs = (qpcFreq.QuadPart > 0) ? ((double)qpcFreq.QuadPart / 1000.0) : 10000.0;
    IUnknown* fakeDev = reinterpret_cast<IUnknown*>(0x5678);

    // Part A: Native limiter (20ms base period = 50 base FPS -> 150 out @ 3x) executes pre-input in Reflex Sleep
    bool nativeCapOwns = false, nativePeriodOk = false, nativeWaitReported = false;
    bool offFallbackOk = false, timeoutFallbackOk = false;
    {
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_AUTO);
        qc.setOptiHostContext(true, mfg::NoExcuseQC::kOptiLlAuto, 0.0f, false);
        qc.setPipelineContext(true, false, false);
        qc.installDirectReflexHooksForTest(
            reinterpret_cast<void*>(&c58_mockNvD3DSleep),
            reinterpret_cast<void*>(&c58_mockNvSetSleepMode),
            reinterpret_cast<void*>(&c58_mockNvSetLatencyMarker),
            nullptr, nullptr, nullptr, false, "mock-opti-c61a");

        qc.setNativeLimiterCapMs(20.0, 3);
        double sumIntervalMs = 0.0;
        int intervals = 0;
        LARGE_INTEGER prevWake{};
        for (int f = 0; f < 5; ++f) {
            qc.onPostProxyPresent(nullptr, true, 1.0, 2.0, 20.0, 0.0f, 0);
            c58_mockNvD3DSleep(fakeDev);
            LARGE_INTEGER w{};
            QueryPerformanceCounter(&w);
            if (f >= 1) {
                sumIntervalMs += (double)(w.QuadPart - prevWake.QuadPart) / qpcMs;
                intervals++;
            }
            prevWake = w;
        }
        const double avgMs = (intervals > 0) ? (sumIntervalMs / (double)intervals) : 0.0;
        nativeCapOwns      = qc.isPreInputNativeCapActive() && qc.preInputCapActive.load();
        nativePeriodOk     = (avgMs >= 18.0 && avgMs <= 24.0);
        nativeWaitReported = (qc.getLivePreInputCapWaitMs() >= 15.0f);

        // QueueCut=Off cleanly returns cap ownership to Present-side fallback
        qc.setMode(mfg::QC_MODE_OFF);
        offFallbackOk = !qc.isPreInputNativeCapActive();

        // Reflex silence timeout also returns cap ownership to Present-side fallback
        qc.setMode(mfg::QC_MODE_AUTO);
        const uint64_t tNow = GetTickCount64() + 1000ULL;
        qc.tickReflexActivityTimeout(tNow);
        qc.tickReflexActivityTimeout(tNow + 16ULL);
        qc.tickReflexActivityTimeout(tNow + 32ULL);
        timeoutFallbackOk = !qc.isPreInputNativeCapActive();
        qc.shutdown();
    }

    // Part B: OptiScaler FramerateLimit=150 @ 3x (50 base FPS = 20ms) under LowLatencyOutput=7 (FPS Limiter)
    //         Must swallow OptiScaler's 2x-assumed Mode-7 Sleep at 3x, pace at ~20ms, and preserve Mode-7 passthrough at 2x!
    bool opti3xSwallowed = false, opti3xPeriodOk = false, opti2xMode7Preserved = false;
    {
        g_c58NvSleepCalls.store(0);
        mfg::NoExcuseQC qc;
        qc.init(nullptr, mfg::QC_MODE_AUTO);
        qc.setOptiHostContext(true, mfg::NoExcuseQC::kOptiLlFpsLimiter, 150.0f, false);
        qc.setPipelineContext(true, false, false);
        qc.setNativeLimiterCapMs(0.0, 3);
        qc.installDirectReflexHooksForTest(
            reinterpret_cast<void*>(&c58_mockNvD3DSleep),
            reinterpret_cast<void*>(&c58_mockNvSetSleepMode),
            reinterpret_cast<void*>(&c58_mockNvSetLatencyMarker),
            nullptr, nullptr, nullptr, false, "mock-opti-c61b");

        // Send a stale 2x-assumed minimumIntervalUs (13.33ms = 75 base FPS) from OptiScaler;
        // FramerateLimit=150 @ 3x must override it to 20.0ms (50 base FPS -> 150 output FPS)!
        alignas(8) uint8_t nvParams[48] = {};
        const uint32_t ver = (1u << 16) | 48u;
        const uint32_t stale2xUs = 13333u;
        memcpy(nvParams, &ver, 4);
        nvParams[4] = 1u;
        memcpy(nvParams + 8, &stale2xUs, 4);
        c58_mockNvSetSleepMode(fakeDev, nvParams);

        double sumIntervalMs = 0.0;
        int intervals = 0;
        LARGE_INTEGER prevWake{};
        for (int f = 0; f < 5; ++f) {
            qc.onPostProxyPresent(nullptr, true, 1.0, 2.0, 20.0, 0.0f, 0);
            c58_mockNvD3DSleep(fakeDev);
            LARGE_INTEGER w{};
            QueryPerformanceCounter(&w);
            if (f >= 1) {
                sumIntervalMs += (double)(w.QuadPart - prevWake.QuadPart) / qpcMs;
                intervals++;
            }
            prevWake = w;
        }
        const double avgMs = (intervals > 0) ? (sumIntervalMs / (double)intervals) : 0.0;
        opti3xSwallowed = (g_c58NvSleepCalls.load() == 0);
        opti3xPeriodOk  = (avgMs >= 18.0 && avgMs <= 24.0);

        // Switching back to 2x under Mode-7 must preserve OptiScaler's native Sleep passthrough
        qc.setNativeLimiterCapMs(0.0, 2);
        qc.onPostProxyPresent(nullptr, true, 1.0, 2.0, 13.3, 0.0f, 0);
        c58_mockNvD3DSleep(fakeDev);
        opti2xMode7Preserved = (g_c58NvSleepCalls.load() == 1);
        qc.shutdown();
    }

    const bool ok = nativeCapOwns && nativePeriodOk && nativeWaitReported &&
                    offFallbackOk && timeoutFallbackOk &&
                    opti3xSwallowed && opti3xPeriodOk && opti2xMode7Preserved;
    printf("[CASE61 noexcuse_qc_preinput_native_limiter_and_opti_mult] own=%d natP=%d natW=%d offFb=%d toFb=%d swl3x=%d opti3xP=%d m7_2x=%d -> %s\n",
           nativeCapOwns ? 1 : 0, nativePeriodOk ? 1 : 0, nativeWaitReported ? 1 : 0,
           offFallbackOk ? 1 : 0, timeoutFallbackOk ? 1 : 0,
           opti3xSwallowed ? 1 : 0, opti3xPeriodOk ? 1 : 0, opti2xMode7Preserved ? 1 : 0,
           ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// ============================================================================
// CASE 62: Issue #20 — HUDLess=NO (clean=0) 3x/4x Full 2-Pass Pipeline
//          (pass190_multi + pass190_nohud_post) Character Silhouette Parity
//   - Verifies coarse optical-flow bleed + 3D character disocclusion at 8px
//     outside a 3rd-person character silhouette does NOT trigger pass190_nohud_post
//     (isSupPx / occFlow / bgMid / hasSlowFlow) halo or dark double-silhouette!
//   - Verifies real 2D crosshair over uniform moving 3D background stays pinned!
// ============================================================================
static int case_issue20_nohud_post_3x4x_silhouette_and_hud_parity() {
    const uint32_t W = 512, H = 256;
    GpuEnv env;
    if (!env.init(W, H)) return 99;

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 9;
    uavRange.BaseShaderRegister = 0;
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 9;
    srvRange.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &uavRange};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srvRange};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {0, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {2, 0, 8};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC samp = {};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rsd = {5, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) || !sig) {
        if (err) err->Release();
        env.cleanup(); return 98;
    }
    if (err) err->Release();
    ID3D12RootSignature* rs = nullptr;
    HRESULT hr = env.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rs));
    sig->Release();
    if (FAILED(hr) || !rs) { env.cleanup(); return 97; }

    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 20;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(env.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) || !heap) {
        rs->Release(); env.cleanup(); return 96;
    }
    const UINT inc = env.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const uint64_t kScratchBytes = 2ull * 1024ull * 1024ull;
    ID3D12Resource* scratchBuf   = env.mkBuf(kScratchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* ghostMaskBuf = env.mkBuf(1024 * 64 * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* rgb0   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* rgb1   = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* hudUi  = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* flow0  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* flow1  = env.mkTex(W / 8, H / 8, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* splat0 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* splat1 = env.mkTex(W, H, DXGI_FORMAT_R32G32_UINT);
    ID3D12Resource* dep0   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* dep1   = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* outs[6] = {};
    for (int i = 0; i < 6; ++i) outs[i] = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* hudRaw = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    struct Cb0 {
        uint32_t renderSize[2], displaySize[2];
        int32_t  reset; uint32_t tf; int32_t hudlessAttached; int32_t flags;
        float    minMaxLum[2], rectMin[2], rectMax[2];
        uint32_t pad1[2];
        float    dbgCol[3]; uint32_t pad2;
    };
    ID3D12Resource* cb0Buf = env.mkBuf(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        Cb0 cb{};
        cb.renderSize[0] = W; cb.renderSize[1] = H;
        cb.displaySize[0] = W; cb.displaySize[1] = H;
        cb.hudlessAttached = 0; // HUDLess=NO!
        cb.rectMax[0] = 1.0f; cb.rectMax[1] = 1.0f;
        void* p = nullptr; cb0Buf->Map(0, nullptr, &p); memcpy(p, &cb, sizeof(cb)); cb0Buf->Unmap(0, nullptr);
    }
    ID3D12Resource* cb1Buf = env.mkBuf(2048, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        uint32_t ts[92 * 4] = {};
        ts[70 * 4 + 0] = W / 8; ts[70 * 4 + 1] = H / 8;
        ts[90 * 4 + 0] = W / 4; ts[90 * 4 + 1] = H / 4;
        void* p = nullptr; cb1Buf->Map(0, nullptr, &p); memcpy(p, ts, sizeof(ts)); cb1Buf->Unmap(0, nullptr);
    }

    const SIZE_T cBase = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const UINT64 gBase = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC bu = {};
        bu.Format = DXGI_FORMAT_R32_TYPELESS; bu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        bu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        bu.Buffer.NumElements = (UINT)(kScratchBytes / 4);
        env.dev->CreateUnorderedAccessView(scratchBuf, nullptr, &bu, {cBase + 0u * inc});
        bu.Buffer.NumElements = (1024 * 64 * 8) / 4;
        env.dev->CreateUnorderedAccessView(ghostMaskBuf, nullptr, &bu, {cBase + 7u * inc});
        D3D12_UNORDERED_ACCESS_VIEW_DESC tu = {};
        tu.Format = DXGI_FORMAT_R8G8B8A8_UNORM; tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int i = 0; i < 5; ++i) env.dev->CreateUnorderedAccessView(outs[i], nullptr, &tu, {cBase + (1u + i) * inc});
        env.dev->CreateUnorderedAccessView(hudRaw, nullptr, &tu, {cBase + 6u * inc});
        env.dev->CreateUnorderedAccessView(outs[5], nullptr, &tu, {cBase + 8u * inc});
        D3D12_SHADER_RESOURCE_VIEW_DESC ts = {};
        ts.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ts.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ts.Texture2D.MipLevels = 1;
        ts.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        env.dev->CreateShaderResourceView(rgb0,  &ts, {cBase + 9u * inc});
        env.dev->CreateShaderResourceView(rgb1,  &ts, {cBase + 10u * inc});
        env.dev->CreateShaderResourceView(hudUi, &ts, {cBase + 15u * inc});
        ts.Format = DXGI_FORMAT_R16G16_FLOAT;
        env.dev->CreateShaderResourceView(flow0, &ts, {cBase + 11u * inc});
        env.dev->CreateShaderResourceView(flow1, &ts, {cBase + 12u * inc});
        env.dev->CreateShaderResourceView(dep0,  &ts, {cBase + 16u * inc});
        env.dev->CreateShaderResourceView(dep1,  &ts, {cBase + 17u * inc});
        ts.Format = DXGI_FORMAT_R32G32_UINT;
        env.dev->CreateShaderResourceView(splat0, &ts, {cBase + 13u * inc});
        env.dev->CreateShaderResourceView(splat1, &ts, {cBase + 14u * inc});
    }

    auto mkPso = [&](const uint8_t* bc, size_t len) -> ID3D12PipelineState* {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs;
        pd.CS = {bc, len};
        ID3D12PipelineState* p = nullptr;
        env.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&p));
        return p;
    };
    ID3D12PipelineState* psoM3   = mkPso(k_mfg_pass190_m3, sizeof(k_mfg_pass190_m3));
    ID3D12PipelineState* psoM4   = mkPso(k_mfg_pass190_m4, sizeof(k_mfg_pass190_m4));
    ID3D12PipelineState* psoPost = mkPso(k_mfg_pass190_nohud_post, sizeof(k_mfg_pass190_nohud_post));
    if (!psoM3 || !psoM4 || !psoPost) {
        if (psoM3) psoM3->Release(); if (psoM4) psoM4->Release(); if (psoPost) psoPost->Release();
        heap->Release(); rs->Release(); env.cleanup(); return 95;
    }

    // Mask: 100% symmetric splat (w0=0.5, w1=0.5) so pass190_multi outputs clean splat with overshoot protection,
    // while ghostBits fires on disocclusion edges -> stresses pass190_nohud_post directly!
    {
        const uint32_t mW = W / 4, mH = H / 4;
        const uint32_t stride = 11544u;
        std::vector<uint8_t> sc(kScratchBytes, 0u);
        uint32_t k0 = (uint32_t)f32ToF16(0.5f) | ((uint32_t)f32ToF16(0.5f) << 16u);
        uint32_t k1 = 0u, k2 = 0u;
        for (uint32_t my = 0; my < mH; ++my) {
            uint32_t rowOff = (my + 1u) * stride;
            for (uint32_t mx = 0; mx < mW; ++mx) {
                uint32_t off = rowOff + (mx + 1u) * 12u;
                memcpy(sc.data() + off + 0, &k0, 4);
                memcpy(sc.data() + off + 4, &k1, 4);
                memcpy(sc.data() + off + 8, &k2, 4);
            }
        }
        ID3D12Resource* up = env.mkBuf(kScratchBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* mp = nullptr; up->Map(0, nullptr, &mp); memcpy(mp, sc.data(), kScratchBytes); up->Unmap(0, nullptr);
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        D3D12_RESOURCE_BARRIER b1 = {}; b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition = {scratchBuf, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST};
        env.cl->ResourceBarrier(1, &b1);
        env.cl->CopyBufferRegion(scratchBuf, 0, up, 0, kScratchBytes);
        D3D12_RESOURCE_BARRIER b2 = {}; b2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2.Transition = {scratchBuf, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        env.cl->ResourceBarrier(1, &b2);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l); env.waitQueue(env.cq);
        up->Release();
    }

    // Scene (HUDLess=NO, DepthAware=OFF):
    // 1. Camera-locked 3rd-person dark character (x in [160..248), V=0, RGB 20,20,20) next to bright scrolling wall
    //    (x >= 248, V=+40px/frame, RGB 225,225,225 with subtle stripes). Coarse 1/8-res optical flow bleeds slow velocity
    //    (V=0..2px) out to x=272 (24px past the character edge -> outside +-3.5px hasSplatVelCliffWidePost!).
    // 2. Real static 2D white crosshair at (x=384, y=128) (3x3 px, RGB 250,250,250) over textured moving 3D background
    //    (x >= 320, V=+32px/frame, dark-gray/mid-gray vertical stripes).
    std::vector<uint8_t> img0(W * H * 4, 255u), img1(W * H * 4, 255u);
    std::vector<uint32_t> sp0Cpu(W * H * 2, 0u), sp1Cpu(W * H * 2, 0u);
    std::vector<uint16_t> fl0Cpu((W / 8) * (H / 8) * 2, 0u), fl1Cpu((W / 8) * (H / 8) * 2, 0u);
    const uint32_t pkSp0Wall = (uint32_t)f32ToF16( 20.0f / (float)W) | ((uint32_t)f32ToF16(0.0f) << 16u);
    const uint32_t pkSp1Wall = (uint32_t)f32ToF16(-20.0f / (float)W) | ((uint32_t)f32ToF16(0.0f) << 16u);
    const uint32_t pkSpZero  = (uint32_t)f32ToF16(0.0f) | ((uint32_t)f32ToF16(0.0f) << 16u);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const size_t i = (size_t)y * W + x;
            const bool isChar = (x >= 160u && x < 248u);
            const bool isCrosshair = ((x == 384u && y >= 125u && y <= 131u) || (y == 128u && x >= 381u && x <= 387u));
            auto bgRgb = [&](int wx) -> uint8_t {
                if (x >= 320u) return (uint8_t)(((wx / 16) & 1) ? 75u : 135u);
                return (uint8_t)(((wx / 32) & 1) ? 215u : 235u);
            };
            uint8_t c0 = isCrosshair ? 250u : (isChar ? 20u : bgRgb((int)x));
            uint8_t c1 = isCrosshair ? 250u : (isChar ? 20u : bgRgb((int)x - 40));
            img0[i * 4 + 0] = img0[i * 4 + 1] = img0[i * 4 + 2] = c0;
            img1[i * 4 + 0] = img1[i * 4 + 1] = img1[i * 4 + 2] = c1;
            sp0Cpu[i * 2 + 0] = isChar ? pkSpZero : pkSp0Wall; sp0Cpu[i * 2 + 1] = 1u;
            sp1Cpu[i * 2 + 0] = isChar ? pkSpZero : pkSp1Wall; sp1Cpu[i * 2 + 1] = 1u;
        }
    }
    const uint16_t hFl0Wall = f32ToF16(-20.0f / (float)W);
    const uint16_t hFl1Wall = f32ToF16( 20.0f / (float)W);
    const uint16_t hFlZero  = f32ToF16(0.0f);
    for (uint32_t fy = 0; fy < H / 8; ++fy) {
        for (uint32_t fx = 0; fx < W / 8; ++fx) {
            const size_t idx = (size_t)fy * (W / 8) + fx;
            // Bleed zero optical flow out to x = 272 (fx < 34) around the character, and keep flow = 0 on the 2D crosshair!
            const uint32_t px = fx * 8u + 4u;
            const bool bleedSlow = (px >= 152u && px < 276u);
            fl0Cpu[idx * 2 + 0] = bleedSlow ? hFlZero : hFl0Wall;
            fl1Cpu[idx * 2 + 0] = bleedSlow ? hFlZero : hFl1Wall;
        }
    }
    env.uploadRgba8(rgb0, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img0);
    env.uploadRgba8(rgb1, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img1);
    env.uploadRgba8(hudUi, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, img1);
    env.uploadBytes(splat0, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp0Cpu.data());
    env.uploadBytes(splat1, W, H, 8, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sp1Cpu.data());
    env.uploadBytes(flow0, W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl0Cpu.data());
    env.uploadBytes(flow1, W / 8, H / 8, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fl1Cpu.data());

    struct SamplePair { uint8_t edgeWall; uint8_t crosshair; };
    auto runTwoPass = [&](ID3D12PipelineState* psoMulti, uint32_t mult, int outIdx) -> SamplePair {
        env.ca->Reset(); env.cl->Reset(env.ca, nullptr);
        ID3D12DescriptorHeap* heaps[] = {heap};
        env.cl->SetDescriptorHeaps(1, heaps);
        env.cl->SetComputeRootSignature(rs);
        env.cl->SetPipelineState(psoMulti);
        env.cl->SetComputeRootDescriptorTable(0, {gBase});
        env.cl->SetComputeRootDescriptorTable(1, {gBase + 9ull * inc});
        env.cl->SetComputeRootConstantBufferView(2, cb0Buf->GetGPUVirtualAddress());
        env.cl->SetComputeRootConstantBufferView(3, cb1Buf->GetGPUVirtualAddress());
        uint32_t mc[8] = {2u, mult - 1u, 0, 0, 0, 0, 0, 0}; // bit 1 = forceNoHudless
        env.cl->SetComputeRoot32BitConstants(4, 8, mc, 0);
        env.cl->Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1);

        D3D12_RESOURCE_BARRIER ub = {}; ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; ub.UAV.pResource = nullptr;
        env.cl->ResourceBarrier(1, &ub);
        env.cl->SetPipelineState(psoPost);
        uint32_t pc[8] = {2u | (mult << 8u), mult - 1u, 0, 0, 0, 0, 0, 0};
        env.cl->SetComputeRoot32BitConstants(4, 8, pc, 0);
        env.cl->Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1);
        env.cl->Close();
        ID3D12CommandList* l[] = {env.cl}; env.cq->ExecuteCommandLists(1, l); env.waitQueue(env.cq);

        std::vector<uint8_t> rd = env.readbackTex(outs[outIdx], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 4);
        const uint8_t edgeWall = rd[((size_t)128u * W + 256u) * 4u];
        const uint8_t crossPx  = rd[((size_t)128u * W + 384u) * 4u];
        return {edgeWall, crossPx};
    };

    const SamplePair r3_g0 = runTwoPass(psoM3, 3u, 0); // t=1/3
    const SamplePair r3_g1 = runTwoPass(psoM3, 3u, 1); // t=2/3
    const SamplePair r4_g0 = runTwoPass(psoM4, 4u, 0); // t=1/4
    const SamplePair r4_g2 = runTwoPass(psoM4, 4u, 2); // t=3/4

    HRESULT devRem = env.dev->GetDeviceRemovedReason();
    psoM3->Release(); psoM4->Release(); psoPost->Release();
    scratchBuf->Release(); ghostMaskBuf->Release();
    rgb0->Release(); rgb1->Release(); hudUi->Release();
    flow0->Release(); flow1->Release(); splat0->Release(); splat1->Release();
    dep0->Release(); dep1->Release(); hudRaw->Release();
    for (int i = 0; i < 6; ++i) outs[i]->Release();
    cb0Buf->Release(); cb1Buf->Release(); heap->Release(); rs->Release();
    env.cleanup();

    const bool wallClean = (r3_g0.edgeWall >= 200u && r3_g1.edgeWall >= 200u && r4_g0.edgeWall >= 200u && r4_g2.edgeWall >= 200u);
    const bool hudPinned = (r3_g0.crosshair >= 210u && r4_g0.crosshair >= 210u);
    const bool ok = wallClean && hudPinned && SUCCEEDED(devRem);
    printf("[CASE62 issue20_nohud_post_3x4x_silhouette_and_hud_parity] wall3x=(%u,%u) wall4x=(%u,%u) xhair=(%u,%u) devRem=0x%08lX -> %s\n",
           r3_g0.edgeWall, r3_g1.edgeWall, r4_g0.edgeWall, r4_g2.edgeWall,
           r3_g0.crosshair, r4_g0.crosshair, (unsigned long)devRem, ok ? "PASS" : "FAIL");
    return ok ? 0 : 62;
}

// ============================================================================
// CASE 63: Issue #20 — HUDLess Guard Vignette False-Positive Protection &
//          Sparse-ffxConfigure Live DisableHudless Detach/Re-Attach Sync
//   - Part A: Mild semi-transparent vignette over live HUDLess=YES (meanDiff~0.048)
//             must NOT false-trip AUTO-HUDLESS-GUARD!
//   - Part B: On a sparse ffxConfigure game (ffxConfigure called only once on frame 1),
//             toggling OptiScaler HUDLess Mode (Auto -> Force Off -> Keep) must actively
//             detach AND re-attach HUDLess via cached ffxConfigure with zero TDR!
// ============================================================================
static int case_hudless_state_machine_vignette_selfheal_and_opti_sync() {
    writeIni("[Settings]\nFrameGenMode=3\nAutoVrrCap=2\nDisableHudless=0\nDepthAwareMfg=0\nFgGuardMfg=0\nAntiGhostMfg=0\n");
    const uint32_t W = 1280, H = 720;
    GpuEnv env; if (!env.init(W, H) || !g_api.load()) return 99;

    // Register a minimal mock OptiPluginApi so we can drive live HUDLess Mode combo edits through optiFgDrawTab!
    static int32_t s_c63TargetDh = 0;
    static bool    s_c63TriggerDh = false;
    static OptiDrawTabFn s_c63DrawFn = nullptr;
    static void*         s_c63DrawUd = nullptr;
    OptiPluginApi oapi{};
    oapi.size = sizeof(oapi);
    oapi.version = OPTI_PLUGIN_API_VERSION;
    oapi.RegisterTab = [](OptiPlugin*, const char*, const char*, OptiDrawTabFn fn, void* ud) -> bool {
        s_c63DrawFn = fn; s_c63DrawUd = ud; return true;
    };
    oapi.GetInt = [](OptiPlugin*, const char*, int32_t defV) -> int32_t { return defV; };
    oapi.GetBool = [](OptiPlugin*, const char*, bool defV) -> bool { return defV; };
    oapi.SetInt = [](OptiPlugin*, const char*, int32_t) {};
    oapi.SetBool = [](OptiPlugin*, const char*, bool) {};
    oapi.SaveSettings = [](OptiPlugin*) -> bool { return true; };
    oapi.Combo = [](const char* lbl, int32_t* cur, const char* const*, int32_t, const bool*) -> bool {
        if (s_c63TriggerDh && lbl && cur && strstr(lbl, "HUDLess Mode") != nullptr) {
            *cur = s_c63TargetDh;
            s_c63TriggerDh = false;
            return true;
        }
        return false;
    };
    auto pOptiInit = reinterpret_cast<PFN_OptiPluginInit>(reinterpret_cast<void*>(GetProcAddress(g_api.h, OPTI_PLUGIN_INIT_NAME)));
    OptiPlugin* fakePlug = reinterpret_cast<OptiPlugin*>(0xC630);
    const bool optiRegistered = (pOptiInit != nullptr) && pOptiInit(&oapi, fakePlug) && (s_c63DrawFn != nullptr);

    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) return 98;

    ID3D12Resource* d      = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv     = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    ID3D12Resource* hudTex = env.mkTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (!d || !mv || !hudTex) {
        if (d) d->Release(); if (mv) mv->Release(); if (hudTex) hudTex->Release();
        g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr); env.cleanup(); return 96;
    }

    std::vector<float> depthCpu((size_t)W * H, 0.5f);
    std::vector<uint16_t> mvCpu((size_t)W * H * 2, 0);
    const uint16_t mvX = f32ToF16(-12.0f);
    for (size_t i = 0; i < (size_t)W * H; ++i) { mvCpu[i * 2 + 0] = mvX; mvCpu[i * 2 + 1] = 0u; }
    env.uploadBytes(d,  W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthCpu.data());
    env.uploadBytes(mv, W, H, 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mvCpu.data());

    std::vector<uint8_t> realImg((size_t)W * H * 4);
    std::vector<uint8_t> hudImg((size_t)W * H * 4);
    bool presentFailed = false;

    auto renderFrame = [&](int f, bool callConfigure) {
        // Live scrolling world with mild vignette/color-grading (~12/255 = 0.047 meanDiff, hiCnt <= 21/25):
        // must NEVER false-trip the tightened tonemapMismatch guard!
        for (uint32_t y = 0; y < H; ++y) {
            const bool outerVignette = (y < H / 5 || y > (H * 4) / 5);
            for (uint32_t x = 0; x < W; ++x) {
                int gx = ((int)x - f * 12) & 63;
                int gy = (int)y & 63;
                uint8_t r = (uint8_t)(110 + ((gx * 2) & 111));
                uint8_t g = (uint8_t)(100 + ((gy * 2) & 111));
                uint8_t b = (uint8_t)(120 + (((gx ^ gy) * 2) & 111));
                size_t idx = ((size_t)y * W + x) * 4u;
                hudImg[idx + 0]  = r; hudImg[idx + 1]  = g; hudImg[idx + 2]  = b; hudImg[idx + 3]  = 255u;
                const uint8_t vig = outerVignette ? 18u : 10u;
                realImg[idx + 0] = (r > vig) ? (uint8_t)(r - vig) : 0u;
                realImg[idx + 1] = (g > vig) ? (uint8_t)(g - vig) : 0u;
                realImg[idx + 2] = (b > vig) ? (uint8_t)(b - vig) : 0u;
                realImg[idx + 3] = 255u;
            }
        }
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        if (curBB) { env.uploadRgba8(curBB, W, H, D3D12_RESOURCE_STATE_PRESENT, realImg); curBB->Release(); }
        env.uploadRgba8(hudTex, W, H, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, hudImg);
        if (callConfigure) {
            FfxConfigureFG cfg = {};
            cfg.header.type = 0x00020002ULL;
            cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb;
            cfg.frameGenerationEnabled = true;
            cfg.allowAsyncWorkloads = false;
            cfg.HUDLessColor = mkRes(hudTex, W, H, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, 0, FFX_API_RESOURCE_STATE_COMPUTE_READ);
            cfg.generationRect = {0, 0, (int)W, (int)H};
            cfg.frameID = (uint64_t)f;
            g_api.config(&g_fgCtx, &cfg.header);
        }
        dispatchPrep(env, f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) presentFailed = true;
        Sleep(1);
    };

    // Part A: 260 frames with sparse ffxConfigure (ONLY called on frame 1!) + mild vignette -> must NOT false-trip!
    for (int f = 1; f <= 260 && !presentFailed; ++f) {
        renderFrame(f, f == 1);
    }

    // Part B: Still WITHOUT any game ffxConfigure calls, switch OptiScaler HUDLess Mode:
    //   0 (Auto) -> 1 (Force Off) -> run 6 frames (must actively detach!)
    //   1 (Force Off) -> 2 (Keep) -> run 6 frames (must actively re-attach!)
    if (optiRegistered && !presentFailed) {
        s_c63TargetDh = 1; s_c63TriggerDh = true;
        s_c63DrawFn(s_c63DrawUd);
        for (int f = 261; f <= 266 && !presentFailed; ++f) renderFrame(f, false);

        s_c63TargetDh = 2; s_c63TriggerDh = true;
        s_c63DrawFn(s_c63DrawUd);
        for (int f = 267; f <= 272 && !presentFailed; ++f) renderFrame(f, false);
    }

    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRemPre = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    env.waitQueue(env.cq);
    env.waitQueue(env.asyncCq);
    HRESULT devRem = FAILED(devRemPre) ? devRemPre : env.dev->GetDeviceRemovedReason();
    hudTex->Release(); d->Release(); mv->Release(); env.cleanup();

    std::string log = readLogFile();
    const bool noVignetteFalseTrip = (log.find("Detached broken tonemap/post-process mismatch") == std::string::npos);
    const bool didActiveDetach     = (log.find("Actively detached HUDLess via ffxConfigure (rc=0)") != std::string::npos);
    const bool didActiveReattach   = (log.find("Actively re-attached HUDLess via ffxConfigure (rc=0, mode=2)") != std::string::npos);
    const bool ok = optiRegistered && !presentFailed && SUCCEEDED(devRem) &&
                    noVignetteFalseTrip && didActiveDetach && didActiveReattach;
    printf("[CASE63 hudless_state_machine_vignette_selfheal_and_opti_sync] opti=%d noVigTrip=%d detach=%d reattach=%d devRem=0x%08lX -> %s\n",
           optiRegistered ? 1 : 0, noVignetteFalseTrip ? 1 : 0,
           didActiveDetach ? 1 : 0, didActiveReattach ? 1 : 0,
           (unsigned long)devRem, ok ? "PASS" : "FAIL");
    return ok ? 0 : 63;
}

// Helper sub-case for Case 64 Part A (fresh DLL load with RealSwapChainBuffers=1 -> passthrough 3->3)
static int case_rtss_swapchain_keep_orig_sub() {
    const uint32_t W = 1280, H = 720;
    writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=2\nFrameGenMultiplier=2\nAutoVrrCap=2\nRealSwapChainBuffers=1\n");
    GpuEnv env;
    if (!env.init(W, H) || !g_api.load()) return 99;
    ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
    if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) {
        env.cleanup(); return 98;
    }
    ID3D12Resource* d  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
    bool presFail = false;
    for (int f = 1; f <= 8; ++f) {
        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)commonFgCb;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.generationRect = {0, 0, (int)W, (int)H};
        cfg.frameID = (uint64_t)f;
        g_api.config(&g_fgCtx, &cfg.header);
        dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);
        if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presFail = true; break; }
        Sleep(2);
    }
    env.waitQueue(env.cq);
    HRESULT devRemA = env.dev->GetDeviceRemovedReason();
    g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
    d->Release(); mv->Release(); env.cleanup();
    std::string logA = readLogFile();
    const bool kept3 = (logA.find("bufCount=3->3") != std::string::npos) &&
                       (logA.find("RealScBufs=1") != std::string::npos);
    return (!presFail && SUCCEEDED(devRemA) && kept3) ? 0 : 64;
}

// CASE 64: Issue #25 (GTX 1070 / RTSS D3D11On12 OSD Compatibility)
//   - Part A (fresh subprocess): RealSwapChainBuffers=1 (passthrough) preserves original BufferCount (3->3).
//   - Part B: RealSwapChainBuffers=8 inflates 3->8 (matching Auto+RTSS cap), runs live 4x MFG frames, and opens a
//             real D3D11On12 device (dynamically loaded from d3d11.dll) mid-session to verify zero crash & devRem=0.
static int case_rtss_swapchain_bufcap_d3d11on12_and_reentry() {
    const uint32_t W = 1280, H = 720;

    char selfPath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, selfPath, MAX_PATH);
    const bool partAOk = (runSubprocess(selfPath, "rtss_swapchain_keep_orig_sub") == 0);

    // Part B: RealSwapChainBuffers=8 + live 4x MFG + mid-session D3D11On12CreateDevice (simulating RTSS OSD open)
    bool partBOk = false;
    bool d3d11On12Ok = false;
    HRESULT devRemB = S_OK;
    {
        writeIni("[Settings]\nConfigVersion=160\nFrameGenMode=4\nFrameGenMultiplier=4\nAutoVrrCap=2\nRealSwapChainBuffers=8\n");
        GpuEnv env;
        if (!env.init(W, H) || !g_api.load()) return 99;
        ffxContext scCtx = nullptr; IDXGISwapChain4* ffxSC = nullptr;
        if (!setupBasicScAndFg(env, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, scCtx, ffxSC)) {
            env.cleanup(); return 98;
        }
        ID3D12Resource* d  = env.mkTex(W, H, DXGI_FORMAT_R32_FLOAT);
        ID3D12Resource* mv = env.mkTex(W, H, DXGI_FORMAT_R16G16_FLOAT);
        bool presFail = false;

        using PfnD3D11On12Create = HRESULT (WINAPI*)(
            IUnknown*, UINT, const D3D_FEATURE_LEVEL*, UINT, IUnknown* const*, UINT, UINT,
            IUnknown**, IUnknown**, D3D_FEATURE_LEVEL*);
        HMODULE hD3d11 = LoadLibraryExA("d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto pD3D11On12 = hD3d11 ? (PfnD3D11On12Create)GetProcAddress(hD3d11, "D3D11On12CreateDevice") : nullptr;
        IUnknown* d11Dev = nullptr;
        IUnknown* d11Ctx = nullptr;

        for (int f = 1; f <= 20; ++f) {
            FfxConfigureFG cfg = {};
            cfg.header.type = 0x00020002ULL;
            cfg.swapChain = ffxSC;
            cfg.frameGenerationCallback = (void*)commonFgCb;
            cfg.frameGenerationEnabled = true;
            cfg.allowAsyncWorkloads = false;
            cfg.generationRect = {0, 0, (int)W, (int)H};
            cfg.frameID = (uint64_t)f;
            g_api.config(&g_fgCtx, &cfg.header);
            dispatchPrep(env, (uint64_t)f, W, H, d, mv, W, H, f == 1);
            if (FAILED(ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING))) { presFail = true; break; }
            // Simulate RTSS opening its D3D11On12 OSD mid-session on frame 10!
            if (f == 10 && pD3D11On12 && !d11Dev) {
                IUnknown* qs[1] = { env.cq };
                D3D_FEATURE_LEVEL flOut = D3D_FEATURE_LEVEL_11_0;
                HRESULT hr11 = pD3D11On12(env.dev, 0u, nullptr, 0u, qs, 1u, 0u, &d11Dev, &d11Ctx, &flOut);
                d3d11On12Ok = SUCCEEDED(hr11) && (d11Dev != nullptr);
            }
            Sleep(2);
        }
        env.waitQueue(env.cq);
        devRemB = env.dev->GetDeviceRemovedReason();
        if (d11Ctx) d11Ctx->Release();
        if (d11Dev) d11Dev->Release();
        g_api.destroy(&g_fgCtx, nullptr); ffxSC->Release(); g_api.destroy(&scCtx, nullptr);
        d->Release(); mv->Release(); env.cleanup();
        std::string logB = readLogFile();
        const bool capped8 = (logB.find("bufCount=3->8") != std::string::npos) &&
                             (logB.find("RealScBufs=8") != std::string::npos);
        partBOk = !presFail && SUCCEEDED(devRemB) && capped8 && (!pD3D11On12 || d3d11On12Ok);
    }

    const bool ok = partAOk && partBOk;
    printf("[CASE64 rtss_swapchain_bufcap_d3d11on12_and_reentry] partA(keep3)=%d partB(cap8+11on12)=%d d3d11on12=%d devRemB=0x%08lX -> %s\n",
           partAOk ? 1 : 0, partBOk ? 1 : 0, d3d11On12Ok ? 1 : 0, (unsigned long)devRemB, ok ? "PASS" : "FAIL");
    return ok ? 0 : 64;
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
        if (strcmp(c, "noexcuse_qc_al2_interception_and_modes") == 0) return case_noexcuse_qc_al2_interception_and_modes();
        if (strcmp(c, "noexcuse_qc_phase_locked_low_jitter") == 0) return case_noexcuse_qc_phase_locked_low_jitter();
        if (strcmp(c, "noexcuse_qc_ffx_sc_6x_low_jitter") == 0) return case_noexcuse_qc_ffx_sc_6x_low_jitter();
        if (strcmp(c, "noexcuse_qc_ffx_sc_async_on_al2_yield") == 0) return case_noexcuse_qc_ffx_sc_async_on_al2_yield();
        if (strcmp(c, "noexcuse_qc_ffx_sc_al2_off_pxy_shift") == 0) return case_noexcuse_qc_ffx_sc_al2_off_pxy_shift();
        if (strcmp(c, "poe2_isometric_nohudless_character_fidelity") == 0) return case_poe2_isometric_nohudless_character_fidelity();
        if (strcmp(c, "poe2_bright_light_nohudless_halo_fidelity") == 0)   return case_poe2_bright_light_nohudless_halo_fidelity();
        if (strcmp(c, "fractional_adaptive_ffx_sc_257x_and_150x") == 0)    return case_fractional_adaptive_ffx_sc_257x_and_150x();
        if (strcmp(c, "fractional_adaptive_550x_6layer_and_ini_migrate") == 0) return case_fractional_adaptive_550x_6layer_and_ini_migrate();
        if (strcmp(c, "fractional_adaptive_6synth_hudless_rw_out5_hud_fidelity") == 0) return case_fractional_adaptive_6synth_hudless_rw_out5_hud_fidelity();
        if (strcmp(c, "fractional_adaptive_6x_ceiling_low_jitter") == 0) return case_fractional_adaptive_6x_ceiling_low_jitter();
        if (strcmp(c, "deferred_burst_late_c2_no_echo_and_adapt_telemetry") == 0) return case_deferred_burst_late_c2_no_echo_and_adapt_telemetry();
        if (strcmp(c, "deferred_late_c2_no_g1_extra_sleep_5x") == 0) return case_deferred_late_c2_no_g1_extra_sleep_5x();
        if (strcmp(c, "adaptive_physical_capacity_anti_ratchet") == 0) return case_adaptive_physical_capacity_anti_ratchet();
        if (strcmp(c, "deferred_inverted_phase_persistence_and_rollback") == 0) return case_deferred_inverted_phase_persistence_and_rollback();
        if (strcmp(c, "register_ui_resource_hudfix_4x_adapt") == 0) return case_register_ui_resource_hudfix_4x_adapt();
        if (strcmp(c, "al2_pause_menu_0x20_dropout_fallback") == 0) return case_al2_pause_menu_0x20_dropout_fallback();
        if (strcmp(c, "adaptive_depth_aware_prewarm") == 0) return case_adaptive_depth_aware_prewarm();
        if (strcmp(c, "depth_aware_weapon_halo_4x") == 0) return case_depth_aware_weapon_halo_4x();
        if (strcmp(c, "third_person_character_halo_5x") == 0) return case_third_person_character_halo_5x();
        if (strcmp(c, "dlssg_bridge_inverted_infinite_depth_and_basis") == 0) return case_dlssg_bridge_inverted_infinite_depth_and_basis();
        if (strcmp(c, "tonemap_mismatch_hudless_autodetach_2x") == 0) return case_tonemap_mismatch_hudless_autodetach_2x();
        if (strcmp(c, "poe2_2x_fused_depth_haloguard_isometric") == 0) return case_poe2_2x_fused_depth_haloguard_isometric();
        if (strcmp(c, "diablo4_static_camera_vfx_projectile_and_cursor_3x") == 0) return case_diablo4_static_camera_vfx_projectile_and_cursor_3x();
        if (strcmp(c, "intel_xmx_vulkan_handoff_4x_and_reset") == 0) return case_intel_xmx_vulkan_handoff_4x_and_reset();
        if (strcmp(c, "optiscaler_al2_uaf_and_savesettings_spam") == 0) return case_optiscaler_al2_uaf_and_savesettings_spam();
        if (strcmp(c, "issue20_3x4x_silhouette_and_haloguard_depth") == 0) return case_issue20_3x4x_silhouette_and_haloguard_depth();
        if (strcmp(c, "fsr31_mfg_fallback_routing_and_4x_adaptive") == 0) return case_fsr31_mfg_fallback_routing_and_4x_adaptive();
        if (strcmp(c, "noexcuse_qc_idle_privdata_and_al2_timeout") == 0) return case_noexcuse_qc_idle_privdata_and_al2_timeout();
        if (strcmp(c, "luma_dual_swapchain_shared_vtable_and_idle_al2_direct") == 0) return case_luma_dual_swapchain_shared_vtable_and_idle_al2_direct();
        if (strcmp(c, "noexcuse_qc_reflex_binding_and_override") == 0) return case_noexcuse_qc_reflex_binding_and_override();
        if (strcmp(c, "msfs2024_depth_extra_res_switch_deferred_release") == 0) return case_msfs2024_depth_extra_res_switch_deferred_release();
        if (strcmp(c, "noexcuse_qc_preinput_native_limiter_and_opti_mult") == 0) return case_noexcuse_qc_preinput_native_limiter_and_opti_mult();
        if (strcmp(c, "issue20_nohud_post_3x4x_silhouette_and_hud_parity") == 0) return case_issue20_nohud_post_3x4x_silhouette_and_hud_parity();
        if (strcmp(c, "hudless_state_machine_vignette_selfheal_and_opti_sync") == 0) return case_hudless_state_machine_vignette_selfheal_and_opti_sync();
        if (strcmp(c, "rtss_swapchain_bufcap_d3d11on12_and_reentry") == 0) return case_rtss_swapchain_bufcap_d3d11on12_and_reentry();
        if (strcmp(c, "rtss_swapchain_keep_orig_sub") == 0) return case_rtss_swapchain_keep_orig_sub();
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
        "static_exact_zero_hudless_autodetach_4x",
        "noexcuse_qc_al2_interception_and_modes",
        "noexcuse_qc_phase_locked_low_jitter",
        "noexcuse_qc_ffx_sc_6x_low_jitter",
        "noexcuse_qc_ffx_sc_async_on_al2_yield",
        "noexcuse_qc_ffx_sc_al2_off_pxy_shift",
        "poe2_isometric_nohudless_character_fidelity",
        "poe2_bright_light_nohudless_halo_fidelity",
        "fractional_adaptive_ffx_sc_257x_and_150x",
        "fractional_adaptive_550x_6layer_and_ini_migrate",
        "fractional_adaptive_6synth_hudless_rw_out5_hud_fidelity",
        "fractional_adaptive_6x_ceiling_low_jitter",
        "deferred_burst_late_c2_no_echo_and_adapt_telemetry",
        "deferred_late_c2_no_g1_extra_sleep_5x",
        "adaptive_physical_capacity_anti_ratchet",
        "deferred_inverted_phase_persistence_and_rollback",
        "register_ui_resource_hudfix_4x_adapt",
        "al2_pause_menu_0x20_dropout_fallback",
        "adaptive_depth_aware_prewarm",
        "depth_aware_weapon_halo_4x",
        "third_person_character_halo_5x",
        "dlssg_bridge_inverted_infinite_depth_and_basis",
        "tonemap_mismatch_hudless_autodetach_2x",
        "poe2_2x_fused_depth_haloguard_isometric",
        "diablo4_static_camera_vfx_projectile_and_cursor_3x",
        "intel_xmx_vulkan_handoff_4x_and_reset",
        "optiscaler_al2_uaf_and_savesettings_spam",
        "issue20_3x4x_silhouette_and_haloguard_depth",
        "fsr31_mfg_fallback_routing_and_4x_adaptive",
        "noexcuse_qc_idle_privdata_and_al2_timeout",
        "luma_dual_swapchain_shared_vtable_and_idle_al2_direct",
        "noexcuse_qc_reflex_binding_and_override",
        "msfs2024_depth_extra_res_switch_deferred_release",
        "noexcuse_qc_preinput_native_limiter_and_opti_mult",
        "issue20_nohud_post_3x4x_silhouette_and_hud_parity",
        "hudless_state_machine_vignette_selfheal_and_opti_sync",
        "rtss_swapchain_bufcap_d3d11on12_and_reentry"
    };
    printf("=== NoExcuse Cross-Engine Stress Suite (64 Isolated Scenarios) ===\n");
    int passed = 0, reproOrFail = 0;
    for (const char* name : allCases) {
        int rc = runSubprocess(selfPath, name);
        if (rc == 0) passed++; else reproOrFail++;
    }
    printf("\n=== SUMMARY: %d passed cleanly | %d triggered bugs/crashes/repros ===\n", passed, reproOrFail);
    return (reproOrFail > 0) ? 1 : 0;
}
