#pragma once
// NoExcuse-FG NVNGX DLSSG Bridge (OptiScaler custom/<name>/dlssg/ & RDNA 4 Flip Meter 2x-6x)
// Copyright (c) 2026 versodv. All Rights Reserved.
//
// Translates NVIDIA NGX DLSSG D3D12 API calls from OptiScaler (including RDNA 4 Hardware Flip Meter
// up to 6x via DLSSG.MultiFrameCountMax = 5) directly onto NoExcuse-FG's internal FSR 4.0.2 MLFG +
// fused 1-dispatch pass190_multi compute engine:
//   - MultiFrameIndex == 1: Runs 1 MLFG inference + pass190_multi producing all N-1 frames (t = 1/N..(N-1)/N).
//   - MultiFrameIndex == 2..5: Zero MLFG re-execution; fast GPU CopyResource (~0.08 ms) from extraRing.
//   - Zero SwapChain creation: OptiScaler / AMD Flip Meter owns SwapChain & hardware pacing.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <algorithm>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>

namespace dlssg_bridge {

// ---- Exact NVSDK_NGX ABI types (zero external SDK dependency) ----
using NVSDK_NGX_Result = uint32_t;
static constexpr NVSDK_NGX_Result NGX_SUCCESS                 = 0x00000001u;
static constexpr NVSDK_NGX_Result NGX_FAIL                    = 0xBAD00000u;
static constexpr NVSDK_NGX_Result NGX_FAIL_FEATURE_UNSUPP     = 0xBAD00001u;
static constexpr NVSDK_NGX_Result NGX_FAIL_PLATFORM_ERROR     = 0xBAD00002u;
static constexpr NVSDK_NGX_Result NGX_FAIL_INVALID_PARAM      = 0xBAD00005u;
static constexpr NVSDK_NGX_Result NGX_FAIL_NOT_INITIALIZED    = 0xBAD00007u;
static constexpr NVSDK_NGX_Result NGX_FAIL_UNABLE_TO_INIT     = 0xBAD0000Bu;

static constexpr uint32_t NGX_FEATURE_FRAME_GENERATION        = 11u;

struct NVSDK_NGX_Handle {
    unsigned int Id;
};

struct NVSDK_NGX_FeatureRequirement {
    int          FeatureSupported; // 0 = supported
    unsigned int MinHWArchitecture;
    char         MinOSVersion[255];
};

// MSVC x64 C++ vtable layout for NVSDK_NGX_Parameter:
// MSVC places overloaded virtual methods in REVERSE declaration order within each overload group!
// Using an explicit C vtable struct guarantees 100% binary compatibility when compiled with MinGW g++.
struct NgxParam;
struct NgxParamVtbl {
    void             (*SetPtr)  (NgxParam*, const char*, void*);
    void             (*SetD3D12)(NgxParam*, const char*, ID3D12Resource*);
    void             (*SetD3D11)(NgxParam*, const char*, void*);
    void             (*SetI)    (NgxParam*, const char*, int);
    void             (*SetUI)   (NgxParam*, const char*, unsigned int);
    void             (*SetD)    (NgxParam*, const char*, double);
    void             (*SetF)    (NgxParam*, const char*, float);
    void             (*SetULL)  (NgxParam*, const char*, unsigned long long);

    NVSDK_NGX_Result (*GetPtr)  (const NgxParam*, const char*, void**);
    NVSDK_NGX_Result (*GetD3D12)(const NgxParam*, const char*, ID3D12Resource**);
    NVSDK_NGX_Result (*GetD3D11)(const NgxParam*, const char*, void**);
    NVSDK_NGX_Result (*GetI)    (const NgxParam*, const char*, int*);
    NVSDK_NGX_Result (*GetUI)   (const NgxParam*, const char*, unsigned int*);
    NVSDK_NGX_Result (*GetD)    (const NgxParam*, const char*, double*);
    NVSDK_NGX_Result (*GetF)    (const NgxParam*, const char*, float*);
    NVSDK_NGX_Result (*GetULL)  (const NgxParam*, const char*, unsigned long long*);

    void             (*Reset)   (NgxParam*);
};
struct NgxParam {
    const NgxParamVtbl* vtbl;
};

static inline bool ngxGetUI(const NgxParam* p, const char* k, unsigned int& out, unsigned int defVal = 0u) {
    out = defVal;
    if (!p || !p->vtbl || !p->vtbl->GetUI) return false;
    unsigned int v = defVal;
    if (p->vtbl->GetUI(p, k, &v) == NGX_SUCCESS) { out = v; return true; }
    if (p->vtbl->GetI) {
        int iv = 0;
        if (p->vtbl->GetI(p, k, &iv) == NGX_SUCCESS && iv >= 0) { out = (unsigned int)iv; return true; }
    }
    return false;
}

static inline bool ngxGetF(const NgxParam* p, const char* k, float& out, float defVal = 0.0f) {
    out = defVal;
    if (!p || !p->vtbl || !p->vtbl->GetF) return false;
    float v = defVal;
    if (p->vtbl->GetF(p, k, &v) == NGX_SUCCESS) { out = v; return true; }
    return false;
}

static inline ID3D12Resource* ngxGetRes(const NgxParam* p, const char* k) {
    if (!p || !p->vtbl) return nullptr;
    ID3D12Resource* r = nullptr;
    if (p->vtbl->GetD3D12 && p->vtbl->GetD3D12(p, k, &r) == NGX_SUCCESS && r) return r;
    void* vp = nullptr;
    if (p->vtbl->GetPtr && p->vtbl->GetPtr(p, k, &vp) == NGX_SUCCESS && vp) return reinterpret_cast<ID3D12Resource*>(vp);
    return nullptr;
}

static inline void ngxSetUI(NgxParam* p, const char* k, unsigned int v) {
    if (p && p->vtbl && p->vtbl->SetUI) p->vtbl->SetUI(p, k, v);
}
static inline void ngxSetI(NgxParam* p, const char* k, int v) {
    if (p && p->vtbl && p->vtbl->SetI) p->vtbl->SetI(p, k, v);
}
static inline void ngxSetPtr(NgxParam* p, const char* k, void* v) {
    if (p && p->vtbl && p->vtbl->SetPtr) p->vtbl->SetPtr(p, k, v);
}

// ---- Lightweight thread-safe NGX Parameter Bag (exact MSVC x64 reverse-overload vtable) ----
struct NgxParamValue {
    enum Kind : uint8_t { K_NONE = 0, K_PTR, K_D3D12, K_D3D11, K_I, K_UI, K_D, K_F, K_ULL } kind = K_NONE;
    union {
        void*              p;
        ID3D12Resource*    d3d12;
        int                i;
        unsigned int       ui;
        double             d;
        float              f;
        unsigned long long ull;
    };
    NgxParamValue() : kind(K_NONE), ull(0) {}
};

struct NgxParamBag : NgxParam {
    static constexpr uint32_t kMagic = 0x4E475850u; // 'NGXP'
    uint32_t magic = kMagic;
    mutable std::mutex mtx;
    std::unordered_map<std::string, NgxParamValue> map;
};

static void bagSetPtr(NgxParam* p, const char* k, void* v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_PTR; nv.p = v;
    b->map[k] = nv;
}
static void bagSetD3D12(NgxParam* p, const char* k, ID3D12Resource* v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_D3D12; nv.d3d12 = v;
    b->map[k] = nv;
}
static void bagSetD3D11(NgxParam* p, const char* k, void* v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_D3D11; nv.p = v;
    b->map[k] = nv;
}
static void bagSetI(NgxParam* p, const char* k, int v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_I; nv.i = v;
    b->map[k] = nv;
}
static void bagSetUI(NgxParam* p, const char* k, unsigned int v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_UI; nv.ui = v;
    b->map[k] = nv;
}
static void bagSetD(NgxParam* p, const char* k, double v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_D; nv.d = v;
    b->map[k] = nv;
}
static void bagSetF(NgxParam* p, const char* k, float v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_F; nv.f = v;
    b->map[k] = nv;
}
static void bagSetULL(NgxParam* p, const char* k, unsigned long long v) {
    if (!p || !k) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    NgxParamValue nv; nv.kind = NgxParamValue::K_ULL; nv.ull = v;
    b->map[k] = nv;
}

static NVSDK_NGX_Result bagGetPtr(const NgxParam* p, const char* k, void** out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_PTR || it->second.kind == NgxParamValue::K_D3D11) {
        *out = it->second.p; return NGX_SUCCESS;
    }
    if (it->second.kind == NgxParamValue::K_D3D12) {
        *out = static_cast<void*>(it->second.d3d12); return NGX_SUCCESS;
    }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetD3D12(const NgxParam* p, const char* k, ID3D12Resource** out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_D3D12) { *out = it->second.d3d12; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_PTR)   { *out = reinterpret_cast<ID3D12Resource*>(it->second.p); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetD3D11(const NgxParam* p, const char* k, void** out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_D3D11 || it->second.kind == NgxParamValue::K_PTR) {
        *out = it->second.p; return NGX_SUCCESS;
    }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetI(const NgxParam* p, const char* k, int* out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_I)   { *out = it->second.i; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_UI)  { *out = static_cast<int>(it->second.ui); return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_ULL) { *out = static_cast<int>(it->second.ull); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetUI(const NgxParam* p, const char* k, unsigned int* out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_UI)  { *out = it->second.ui; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_I && it->second.i >= 0) {
        *out = static_cast<unsigned int>(it->second.i); return NGX_SUCCESS;
    }
    if (it->second.kind == NgxParamValue::K_ULL) { *out = static_cast<unsigned int>(it->second.ull); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetD(const NgxParam* p, const char* k, double* out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_D) { *out = it->second.d; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_F) { *out = static_cast<double>(it->second.f); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetF(const NgxParam* p, const char* k, float* out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_F) { *out = it->second.f; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_D) { *out = static_cast<float>(it->second.d); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result bagGetULL(const NgxParam* p, const char* k, unsigned long long* out) {
    if (!p || !k || !out) return NGX_FAIL_INVALID_PARAM;
    const auto* b = static_cast<const NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    auto it = b->map.find(k);
    if (it == b->map.end()) return NGX_FAIL;
    if (it->second.kind == NgxParamValue::K_ULL) { *out = it->second.ull; return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_UI)  { *out = static_cast<unsigned long long>(it->second.ui); return NGX_SUCCESS; }
    if (it->second.kind == NgxParamValue::K_I && it->second.i >= 0) {
        *out = static_cast<unsigned long long>(it->second.i); return NGX_SUCCESS;
    }
    return NGX_FAIL;
}
static void bagReset(NgxParam* p) {
    if (!p) return;
    auto* b = static_cast<NgxParamBag*>(p);
    std::lock_guard<std::mutex> lk(b->mtx);
    b->map.clear();
}

static const NgxParamVtbl kNgxParamBagVtbl = {
    &bagSetPtr, &bagSetD3D12, &bagSetD3D11, &bagSetI, &bagSetUI, &bagSetD, &bagSetF, &bagSetULL,
    &bagGetPtr, &bagGetD3D12, &bagGetD3D11, &bagGetI, &bagGetUI, &bagGetD, &bagGetF, &bagGetULL,
    &bagReset
};

static inline NgxParam* createParamBag() {
    auto* b = new (std::nothrow) NgxParamBag();
    if (!b) return nullptr;
    b->vtbl = &kNgxParamBagVtbl;
    return static_cast<NgxParam*>(b);
}

static inline NVSDK_NGX_Result destroyParamBag(NgxParam* p) {
    if (!p || p->vtbl != &kNgxParamBagVtbl) return NGX_FAIL_INVALID_PARAM;
    auto* b = static_cast<NgxParamBag*>(p);
    if (b->magic != NgxParamBag::kMagic) return NGX_FAIL_INVALID_PARAM;
    b->magic = 0u;
    delete b;
    return NGX_SUCCESS;
}

// ---- FFX API v2 local descriptor structs (exact layout matching AMD FSR 4.0.2) ----
struct FfxDescHeader {
    uint64_t type;
    FfxDescHeader* pNext;
};
struct FfxBackendDx12 {
    FfxDescHeader header;
    ID3D12Device* device;
};
struct FfxDim2D   { uint32_t width; uint32_t height; };
struct FfxRect2D  { int32_t left; int32_t top; int32_t width; int32_t height; };
struct FfxFloat2D { float x; float y; };
struct FfxResDesc {
    uint32_t type;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mipCount;
    uint32_t flags;
    uint32_t usage;
};
struct FfxRes {
    void*      resource;
    FfxResDesc description;
    uint32_t   state;
};
struct FfxCreateFGDesc {
    FfxDescHeader header;
    uint32_t      flags;
    FfxDim2D      displaySize;
    FfxDim2D      maxRenderSize;
    uint32_t      backBufferFormat;
};
struct FfxCreateFGHudlessDesc {
    FfxDescHeader header;
    uint32_t      hudlessBackBufferFormat;
};
struct FfxConfigureFGDesc {
    FfxDescHeader header;
    void*         swapChain;
    void*         presentCallback;
    void*         presentCallbackUserContext;
    void*         frameGenerationCallback;
    void*         frameGenerationCallbackUserContext;
    bool          frameGenerationEnabled;
    bool          allowAsyncWorkloads;
    FfxRes        HUDLessColor;
    uint32_t      flags;
    bool          onlyPresentGenerated;
    FfxRect2D     generationRect;
    uint64_t      frameID;
};
struct FfxDispatchFGDesc {
    FfxDescHeader header;
    void*         commandList;
    FfxRes        presentColor;
    FfxRes        outputs[4];
    uint32_t      numGeneratedFrames;
    bool          reset;
    uint32_t      backbufferTransferFunction;
    float         minMaxLuminance[2];
    FfxRect2D     generationRect;
    uint64_t      frameID;
};
struct FfxDispatchPrepV2Desc {
    FfxDescHeader header;
    uint64_t      frameID;
    uint32_t      flags;
    void*         commandList;
    FfxDim2D      renderSize;
    FfxFloat2D    jitterOffset;
    FfxFloat2D    motionVectorScale;
    float         frameTimeDelta;
    bool          reset;
    float         cameraNear;
    float         cameraFar;
    float         cameraFovAngleVertical;
    float         viewSpaceToMetersFactor;
    FfxRes        depth;
    FfxRes        motionVectors;
    float         cameraPosition[3];
    float         cameraUp[3];
    float         cameraRight[3];
    float         cameraForward[3];
};

// Exact FFX API v2 FfxApiSurfaceFormat enum mapping (verified against third_party/ffx_sdk/ffx_api_types.h).
// NOTE: Wrong enum indices here cause AMD FSR 4.0.2 to fail SRV/UAV creation (black screen on 10-bit/BGRA/HDR/Depth/MV)!
static uint32_t dxgiToFfxFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:   return 1u;  // FFX_API_SURFACE_FORMAT_R32G32B32A32_TYPELESS
        case DXGI_FORMAT_R32G32B32A32_UINT:       return 2u;  // FFX_API_SURFACE_FORMAT_R32G32B32A32_UINT
        case DXGI_FORMAT_R32G32B32A32_FLOAT:      return 3u;  // FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:   return 4u;  // FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT
        case DXGI_FORMAT_R32G32B32_FLOAT:         return 5u;  // FFX_API_SURFACE_FORMAT_R32G32B32_FLOAT
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_TYPELESS:         return 6u;  // FFX_API_SURFACE_FORMAT_R32G32_FLOAT
        case DXGI_FORMAT_R8_UINT:                 return 7u;  // FFX_API_SURFACE_FORMAT_R8_UINT
        case DXGI_FORMAT_R32_UINT:                return 8u;  // FFX_API_SURFACE_FORMAT_R32_UINT
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:       return 9u;  // FFX_API_SURFACE_FORMAT_R8G8B8A8_TYPELESS
        case DXGI_FORMAT_R8G8B8A8_UNORM:          return 10u; // FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM
        case DXGI_FORMAT_R8G8B8A8_SNORM:          return 11u; // FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:     return 12u; // FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:       return 13u; // FFX_API_SURFACE_FORMAT_B8G8R8A8_TYPELESS
        case DXGI_FORMAT_B8G8R8A8_UNORM:          return 14u; // FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:     return 15u; // FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB
        case DXGI_FORMAT_R11G11B10_FLOAT:         return 16u; // FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:    return 17u; // FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_TYPELESS:         return 18u; // FFX_API_SURFACE_FORMAT_R16G16_FLOAT
        case DXGI_FORMAT_R16G16_UINT:             return 19u; // FFX_API_SURFACE_FORMAT_R16G16_UINT
        case DXGI_FORMAT_R16G16_SINT:             return 20u; // FFX_API_SURFACE_FORMAT_R16G16_SINT
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_TYPELESS:            return 21u; // FFX_API_SURFACE_FORMAT_R16_FLOAT
        case DXGI_FORMAT_R16_UINT:                return 22u; // FFX_API_SURFACE_FORMAT_R16_UINT
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_D16_UNORM:               return 23u; // FFX_API_SURFACE_FORMAT_R16_UNORM
        case DXGI_FORMAT_R16_SNORM:               return 24u; // FFX_API_SURFACE_FORMAT_R16_SNORM
        case DXGI_FORMAT_R8_UNORM:                return 25u; // FFX_API_SURFACE_FORMAT_R8_UNORM
        case DXGI_FORMAT_R8G8_UNORM:              return 26u; // FFX_API_SURFACE_FORMAT_R8G8_UNORM
        case DXGI_FORMAT_R8G8_UINT:               return 27u; // FFX_API_SURFACE_FORMAT_R8G8_UINT
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return 28u; // FFX_API_SURFACE_FORMAT_R32_FLOAT
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:    return 8u;  // FFX_API_SURFACE_FORMAT_R32_UINT (matches ffx_api_dx12.h)
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:      return 29u; // FFX_API_SURFACE_FORMAT_R9G9B9E5_SHAREDEXP
        case DXGI_FORMAT_R32G32_UINT:             return 38u; // FFX_API_SURFACE_FORMAT_R32G32_UINT
        case DXGI_FORMAT_R8_SNORM:                return 39u; // FFX_API_SURFACE_FORMAT_R8_SNORM
        default:                                  return 10u; // FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM fallback
    }
}

// AMD FSR 4.0.2 only interpolates HUDLess when its format precision group matches the backbuffer.
static inline int ffxFormatPrecisionGroup(uint32_t ffxFmt) {
    switch (ffxFmt) {
        case 1u: case 3u: case 5u:             return 0; // 32-bit float
        case 4u:                               return 1; // R16G16B16A16_FLOAT
        case 9u: case 10u: case 13u: case 14u: return 2; // 8-bit UNORM/TYPELESS (RGBA8/BGRA8)
        case 11u:                              return 3; // R8G8B8A8_SNORM
        case 12u: case 15u:                    return 4; // 8-bit SRGB
        case 16u:                              return 5; // R11G11B10_FLOAT
        case 17u:                              return 6; // R10G10B10A2_UNORM
        case 29u:                              return 7; // R9G9B9E5_SHAREDEXP
        default:                               return -1;
    }
}

static FfxRes makeFfxRes(ID3D12Resource* res, uint32_t ffxState, bool isDepth = false) {
    FfxRes r{};
    if (!res) return r;
    D3D12_RESOURCE_DESC d = res->GetDesc();
    r.resource = res;
    r.description.type     = 2u; // FFX_API_RESOURCE_TYPE_TEXTURE2D
    r.description.format   = dxgiToFfxFormat(d.Format);
    r.description.width    = (uint32_t)d.Width;
    r.description.height   = (uint32_t)d.Height;
    r.description.depth    = (uint32_t)d.DepthOrArraySize;
    r.description.mipCount = (uint32_t)d.MipLevels;
    r.description.flags    = 0u;
    r.description.usage    = 0u;
    if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)    r.description.usage |= (1u << 0);
    if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) r.description.usage |= (1u << 1);
    if (isDepth || (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) r.description.usage |= (1u << 2);
    r.state = ffxState;
    return r;
}

static void barrierTransition(ID3D12GraphicsCommandList* cl, ID3D12Resource* res,
                              D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (!cl || !res || before == after) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    cl->ResourceBarrier(1, &b);
}

static inline DXGI_FORMAT copyTypelessFamily(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_R8G8B8A8_SINT:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8X8_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UINT:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SNORM:
        case DXGI_FORMAT_R16G16B16A16_SINT:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:
            return DXGI_FORMAT_R32G32B32A32_TYPELESS;
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R16G16_SINT:
            return DXGI_FORMAT_R16G16_TYPELESS;
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:
            return DXGI_FORMAT_R32G32_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_UINT:
        case DXGI_FORMAT_R32_SINT:
            return DXGI_FORMAT_R32_TYPELESS;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SNORM:
        case DXGI_FORMAT_R16_SINT:
            return DXGI_FORMAT_R16_TYPELESS;
        default:
            return fmt;
    }
}

static inline bool formatsCopyCompatible(DXGI_FORMAT a, DXGI_FORMAT b) {
    if (a == DXGI_FORMAT_UNKNOWN || b == DXGI_FORMAT_UNKNOWN) return false;
    if (a == b) return true;
    return copyTypelessFamily(a) == copyTypelessFamily(b);
}

static inline bool safeCopyTexture(
    ID3D12GraphicsCommandList* cl,
    ID3D12Resource* dst, D3D12_RESOURCE_STATES dstBefore, D3D12_RESOURCE_STATES dstAfter,
    ID3D12Resource* src, D3D12_RESOURCE_STATES srcBefore, D3D12_RESOURCE_STATES srcAfter,
    bool* outFormatMismatch = nullptr)
{
    if (outFormatMismatch) *outFormatMismatch = false;
    if (!cl || !dst || !src) return false;
    if (dst == src) return true;
    const D3D12_RESOURCE_DESC srcDesc = src->GetDesc();
    const D3D12_RESOURCE_DESC dstDesc = dst->GetDesc();
    if (srcDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        dstDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        srcDesc.SampleDesc.Count != dstDesc.SampleDesc.Count ||
        srcDesc.Width == 0 || srcDesc.Height == 0 ||
        dstDesc.Width == 0 || dstDesc.Height == 0 ||
        !formatsCopyCompatible(srcDesc.Format, dstDesc.Format)) {
        if (outFormatMismatch) *outFormatMismatch = true;
        return false;
    }

    barrierTransition(cl, src, srcBefore, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrierTransition(cl, dst, dstBefore, D3D12_RESOURCE_STATE_COPY_DEST);

    if (srcDesc.Width == dstDesc.Width &&
        srcDesc.Height == dstDesc.Height &&
        srcDesc.MipLevels == dstDesc.MipLevels &&
        srcDesc.DepthOrArraySize == dstDesc.DepthOrArraySize) {
        cl->CopyResource(dst, src);
    } else {
        const UINT copyW = static_cast<UINT>(std::min<UINT64>(srcDesc.Width, dstDesc.Width));
        const UINT copyH = static_cast<UINT>(std::min<UINT>(srcDesc.Height, dstDesc.Height));
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = dst;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = src;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        D3D12_BOX srcBox{};
        srcBox.left = 0;
        srcBox.top = 0;
        srcBox.front = 0;
        srcBox.right = copyW;
        srcBox.bottom = copyH;
        srcBox.back = 1;

        cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &srcBox);
    }

    barrierTransition(cl, dst, D3D12_RESOURCE_STATE_COPY_DEST, dstAfter);
    barrierTransition(cl, src, D3D12_RESOURCE_STATE_COPY_SOURCE, srcAfter);
    return true;
}

// Track camera basis across frames to reject static dummy bases (such as OptiScaler FlipMeter's
// Pos=(0,0,0), Up=(0,0,1), Right=(0,1,0), Fwd=(1,0,0) fallback when a game supplies no camera vectors).
struct CameraBasisTracker {
    bool  hasPrev = false;
    bool  confirmedLive = false;
    float prevPos[3]   = {};
    float prevUp[3]    = {};
    float prevRight[3] = {};
    float prevFwd[3]   = {};

    void reset() {
        hasPrev = false;
        confirmedLive = false;
        for (int i = 0; i < 3; ++i) {
            prevPos[i] = 0.0f; prevUp[i] = 0.0f; prevRight[i] = 0.0f; prevFwd[i] = 0.0f;
        }
    }
};

struct BridgeState {
    std::mutex      mtx;
    ID3D12Device*   device = nullptr;
    void*           ffxCtx = nullptr;
    uint32_t        ctxWidth = 0;
    uint32_t        ctxHeight = 0;
    uint32_t        ctxMaxRenderW = 0;
    uint32_t        ctxMaxRenderH = 0;
    DXGI_FORMAT     ctxFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t        ctxHudlessFfxFmt = 0;
    uint32_t        ctxFlags = 0;
    ID3D12Resource* g0Scratch = nullptr;
    uint32_t        g0ScratchW = 0;
    uint32_t        g0ScratchH = 0;
    DXGI_FORMAT     g0ScratchFmt = DXGI_FORMAT_UNKNOWN;
    uint64_t        frameIdSeq = 0;
    int64_t         lastEvalQpc = 0;
    double          emaEvalDtMs = 0.0;
    LARGE_INTEGER   qpcFreq{};
    NVSDK_NGX_Handle handle{ 0x4E454647u }; // 'NEFG'
    bool            featureActive = false;
    bool            initialized = false;
    bool            copyMismatchLogged = false;
    bool            hudlessMismatchLogged = false;
    uint32_t        lastFrameId = 0xFFFFFFFFu;
    uint32_t        lastMult = 2;
    CameraBasisTracker camTracker{};
};

static BridgeState g_dlssg;

static void releaseScratchLocked() {
    if (g_dlssg.g0Scratch) {
        g_dlssg.g0Scratch->Release();
        g_dlssg.g0Scratch = nullptr;
    }
    g_dlssg.g0ScratchW = 0;
    g_dlssg.g0ScratchH = 0;
    g_dlssg.g0ScratchFmt = DXGI_FORMAT_UNKNOWN;
}

static inline DXGI_FORMAT stripSrgbForUav(DXGI_FORMAT fmt) {
    if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) return DXGI_FORMAT_B8G8R8A8_UNORM;
    return fmt;
}

static ID3D12Resource* ensureG0ScratchLocked(uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (!g_dlssg.device || w == 0 || h == 0) return nullptr;
    const DXGI_FORMAT uavFmt = stripSrgbForUav(fmt);
    if (g_dlssg.g0Scratch && g_dlssg.g0ScratchW == w && g_dlssg.g0ScratchH == h && g_dlssg.g0ScratchFmt == uavFmt) {
        return g_dlssg.g0Scratch;
    }
    releaseScratchLocked();
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = uavFmt;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (SUCCEEDED(g_dlssg.device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_dlssg.g0Scratch)))) {
        g_dlssg.g0ScratchW = w;
        g_dlssg.g0ScratchH = h;
        g_dlssg.g0ScratchFmt = uavFmt;
        return g_dlssg.g0Scratch;
    }
    return nullptr;
}

// Official AMD FidelityFX SDK FfxApiCreateContextFramegenerationFlags (ffx_framegeneration.h):
//   bit 0 (0x01) = ENABLE_ASYNC_WORKLOAD_SUPPORT
//   bit 1 (0x02) = ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS
//   bit 2 (0x04) = ENABLE_MOTION_VECTORS_JITTER_CANCELLATION
//   bit 3 (0x08) = ENABLE_DEPTH_INVERTED
//   bit 4 (0x10) = ENABLE_DEPTH_INFINITE
//   bit 5 (0x20) = ENABLE_HIGH_DYNAMIC_RANGE
static constexpr uint32_t FFX_FG_CREATE_FLAG_ASYNC_WORKLOAD         = (1u << 0);
static constexpr uint32_t FFX_FG_CREATE_FLAG_DISPLAY_RES_MV         = (1u << 1);
static constexpr uint32_t FFX_FG_CREATE_FLAG_MV_JITTER_CANCELLATION = (1u << 2);
static constexpr uint32_t FFX_FG_CREATE_FLAG_DEPTH_INVERTED         = (1u << 3);
static constexpr uint32_t FFX_FG_CREATE_FLAG_DEPTH_INFINITE         = (1u << 4);
static constexpr uint32_t FFX_FG_CREATE_FLAG_HIGH_DYNAMIC_RANGE     = (1u << 5);

static inline uint32_t buildFfxCreateFlags(
    bool dispResMVs, bool mvJitter, bool depthInv, bool infDepth, bool hdrFlag)
{
    uint32_t flags = 0u;
    if (dispResMVs) flags |= FFX_FG_CREATE_FLAG_DISPLAY_RES_MV;
    if (mvJitter)   flags |= FFX_FG_CREATE_FLAG_MV_JITTER_CANCELLATION;
    if (depthInv)   flags |= FFX_FG_CREATE_FLAG_DEPTH_INVERTED;
    if (infDepth)   flags |= FFX_FG_CREATE_FLAG_DEPTH_INFINITE;
    if (hdrFlag)    flags |= FFX_FG_CREATE_FLAG_HIGH_DYNAMIC_RANGE;
    return flags;
}

// Normalize DLSSG cameraNear/cameraFar into AMD FFX FrameGeneration PrepareV2 convention:
// - DLSSG callers (OptiScaler FlipMeter / Streamline) pass un-swapped physical planes (near < far),
//   even when DLSSG.DepthInverted == 1, and may pass far == 0 or +inf for infinite far planes.
// - AMD FFX SDK expects cameraNear/cameraFar SWAPPED when FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED is set:
//     * inverted + finite:   cameraNear = far,     cameraFar = near
//     * inverted + infinite: cameraNear = FLT_MAX, cameraFar = near
//     * standard + infinite: cameraNear = near,    cameraFar = FLT_MAX
//     * standard + finite:   cameraNear = near,    cameraFar = far
// - Also handles callers that already pre-swapped inverted planes without double-swapping.
static inline void resolveFfxDepthPlanes(
    float rawNear, float rawFar, bool depthInv,
    float& outNear, float& outFar, bool& outInfDepth)
{
    const bool nearFin = std::isfinite(rawNear) && rawNear > 0.0f && rawNear <= 1e10f;
    const bool farFin  = std::isfinite(rawFar)  && rawFar  > 0.0f && rawFar  <= 1e10f;
    const bool nearInf = !std::isfinite(rawNear) || rawNear > 1e10f || (depthInv && rawNear == 0.0f && farFin);
    const bool farInf  = !std::isfinite(rawFar)  || rawFar  > 1e10f || (rawFar == 0.0f && nearFin);

    float physNear = 0.1f;
    float physFar  = 1000.0f;
    outInfDepth    = false;

    if (depthInv && nearInf && farFin) {
        physNear    = rawFar;
        outInfDepth = true;
    } else if (farInf && nearFin) {
        physNear    = rawNear;
        outInfDepth = true;
    } else if (nearFin && farFin) {
        physNear = std::min(rawNear, rawFar);
        physFar  = std::max(rawNear, rawFar);
        if (physFar <= physNear * 1.001f) {
            physFar = physNear + 1000.0f;
        }
    } else if (nearFin) {
        physNear    = rawNear;
        outInfDepth = true;
    } else if (farFin && depthInv) {
        physNear    = rawFar;
        outInfDepth = true;
    }

    if (outInfDepth) {
        outNear = depthInv ? FLT_MAX : physNear;
        outFar  = depthInv ? physNear : FLT_MAX;
    } else {
        outNear = depthInv ? physFar : physNear;
        outFar  = depthInv ? physNear : physFar;
    }
}

// Validate & normalize optional DLSSG camera basis vectors before passing to FfxDispatchPrepV2Desc.
// Rejects missing, non-finite, zero-length, non-orthogonal, AND OptiScaler FlipMeter's static
// placeholder basis (Pos=(0,0,0) with fixed axis-aligned Up=(0,0,1), Right=(0,1,0), Fwd=(1,0,0)
// or any zero-origin basis that has not demonstrated live camera motion across frames).
// When rejected, zeros all 4 vectors so AMD MLFG falls back cleanly to depth + motion vectors.
static inline bool sanitizeFfxCameraBasis(
    const float inPos[3], const float inUp[3], const float inRight[3], const float inFwd[3],
    float outPos[3], float outUp[3], float outRight[3], float outFwd[3],
    CameraBasisTracker* tracker = nullptr)
{
    auto zeroAll = [&]() {
        for (int i = 0; i < 3; ++i) {
            outPos[i] = 0.0f; outUp[i] = 0.0f; outRight[i] = 0.0f; outFwd[i] = 0.0f;
        }
    };
    auto finite3 = [](const float v[3]) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    };
    auto len3 = [](const float v[3]) {
        return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    };
    auto isAxisUnit = [](const float v[3]) {
        const float ax = std::fabs(v[0]), ay = std::fabs(v[1]), az = std::fabs(v[2]);
        const float mx = std::max(ax, std::max(ay, az));
        const float sm = ax + ay + az;
        return (mx > 0.9999f) && ((sm - mx) < 1e-4f);
    };
    if (!finite3(inPos) || !finite3(inUp) || !finite3(inRight) || !finite3(inFwd)) {
        zeroAll();
        return false;
    }
    const float lu = len3(inUp), lr = len3(inRight), lf = len3(inFwd);
    if (lu < 0.5f || lu > 2.0f || lr < 0.5f || lr > 2.0f || lf < 0.5f || lf > 2.0f) {
        zeroAll();
        return false;
    }
    float u[3] = { inUp[0] / lu,    inUp[1] / lu,    inUp[2] / lu };
    float r[3] = { inRight[0] / lr, inRight[1] / lr, inRight[2] / lr };
    float f[3] = { inFwd[0] / lf,   inFwd[1] / lf,   inFwd[2] / lf };
    auto dot3 = [](const float a[3], const float b[3]) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    if (std::fabs(dot3(u, r)) > 0.1f || std::fabs(dot3(u, f)) > 0.1f || std::fabs(dot3(r, f)) > 0.1f) {
        zeroAll();
        return false;
    }

    const bool posIsZero = (std::fabs(inPos[0]) < 1e-6f && std::fabs(inPos[1]) < 1e-6f && std::fabs(inPos[2]) < 1e-6f);
    const bool isDefaultAxisPlaceholder = posIsZero && isAxisUnit(u) && isAxisUnit(r) && isAxisUnit(f);

    if (tracker) {
        auto diff3 = [](const float a[3], const float b[3]) {
            return std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]);
        };
        if (tracker->hasPrev) {
            const float dPos = diff3(inPos, tracker->prevPos);
            const float dRot = diff3(u, tracker->prevUp) + diff3(r, tracker->prevRight) + diff3(f, tracker->prevFwd);
            if (dPos > 1e-5f || dRot > 1e-4f) {
                tracker->confirmedLive = true;
            }
        }
        for (int i = 0; i < 3; ++i) {
            tracker->prevPos[i]   = inPos[i];
            tracker->prevUp[i]    = u[i];
            tracker->prevRight[i] = r[i];
            tracker->prevFwd[i]   = f[i];
        }
        tracker->hasPrev = true;

        // If Pos is non-zero, the host is providing real world-space camera coordinates.
        // If Pos is (0,0,0), require live motion before trusting the basis (blocks FlipMeter & static placeholders).
        if (posIsZero && !tracker->confirmedLive) {
            zeroAll();
            return false;
        }
    } else if (isDefaultAxisPlaceholder) {
        zeroAll();
        return false;
    }

    for (int i = 0; i < 3; ++i) {
        outPos[i]   = inPos[i];
        outUp[i]    = u[i];
        outRight[i] = r[i];
        outFwd[i]   = f[i];
    }
    return true;
}

} // namespace dlssg_bridge
