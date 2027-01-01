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
#include <dxgi1_6.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <algorithm>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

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
struct FfxDispatchPrepV1Desc {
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
static_assert(offsetof(FfxDispatchPrepV1Desc, depth) == offsetof(FfxDispatchPrepV2Desc, depth),
              "FfxDispatchPrepV1Desc/V2Desc depth offset mismatch");
static_assert(offsetof(FfxDispatchPrepV1Desc, motionVectors) == offsetof(FfxDispatchPrepV2Desc, motionVectors),
              "FfxDispatchPrepV1Desc/V2Desc motionVectors offset mismatch");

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

static FfxRes makeFfxRes(ID3D12Resource* res, uint32_t ffxState, bool isDepth = false, uint32_t overrideFfxFormat = 0u) {
    FfxRes r{};
    if (!res) return r;
    D3D12_RESOURCE_DESC d = res->GetDesc();
    r.resource = res;
    r.description.type     = 2u; // FFX_API_RESOURCE_TYPE_TEXTURE2D
    r.description.format   = (overrideFfxFormat != 0u) ? overrideFfxFormat : dxgiToFfxFormat(d.Format);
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

static inline uint32_t d3d12StateToFfxState(D3D12_RESOURCE_STATES st) {
    if (st == D3D12_RESOURCE_STATE_COMMON) return (1u << 0); // FFX_API_RESOURCE_STATE_COMMON
    if ((st & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != 0) return (1u << 1);
    if ((st & D3D12_RESOURCE_STATE_COPY_DEST) != 0) return (1u << 5);
    if ((st & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0) return (1u << 4);
    if ((st & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0) return (1u << 8);
    uint32_t ffx = 0u;
    if ((st & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) ffx |= (1u << 2);
    if ((st & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) != 0)     ffx |= (1u << 3);
    if (ffx != 0u) return ffx;
    return (1u << 0);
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

struct InputRect {
    int32_t  x = 0;
    int32_t  y = 0;
    uint32_t width = 0;
    uint32_t height = 0;

    bool sameSize(const InputRect& o) const { return width == o.width && height == o.height; }
};

static inline InputRect getNgxSubrect(
    const NgxParam* p,
    const char* const* prefixes, size_t prefixCount,
    uint32_t texW, uint32_t texH)
{
    if (p && prefixes) {
        for (size_t i = 0; i < prefixCount; ++i) {
            if (!prefixes[i]) continue;
            std::string base(prefixes[i]);
            unsigned int x = 0u, y = 0u, w = 0u, h = 0u;
            ngxGetUI(p, (base + "SubrectBaseX").c_str(), x, 0u);
            ngxGetUI(p, (base + "SubrectBaseY").c_str(), y, 0u);
            ngxGetUI(p, (base + "SubrectWidth").c_str(), w, 0u);
            ngxGetUI(p, (base + "SubrectHeight").c_str(), h, 0u);
            if (w > 0u && h > 0u &&
                (uint64_t)x + (uint64_t)w <= (uint64_t)texW &&
                (uint64_t)y + (uint64_t)h <= (uint64_t)texH)
            {
                return { (int32_t)x, (int32_t)y, w, h };
            }
        }
    }
    return { 0, 0, texW, texH };
}

struct CameraFrustum {
    float nearPlane   = 0.1f;
    float farPlane    = 1000.0f;
    float verticalFov = 1.5707963f; // 90 deg in rad
    bool  inverted    = false;
    bool  infinite    = false;
    bool  fromMatrix  = false;
};

static inline bool isFrustumValueSet(float v) {
    return std::isfinite(v) && v > 0.0f && v < 1.0e30f;
}

// Extract near, far, vertical FOV, inverted-Z, and infinite-far from a 4x4 row-vector perspective matrix
// (DLSSG.CameraViewToClip). Rejects empty, identity, or non-perspective matrices (e.g. RTX Remix).
static inline bool extractFrustumFromViewToClip(const void* viewToClip, CameraFrustum& out) {
    if (!viewToClip) return false;
    float m[4][4];
    memcpy(m, viewToClip, sizeof(m));

    const double b = m[1][1];
    const double c = m[2][2];
    const double d = m[3][2];
    const double e = m[2][3];
    if (std::fabs(e) != 1.0 || m[3][3] != 0.0f ||
        !std::isfinite(b) || b == 0.0 ||
        !std::isfinite(c) || !std::isfinite(d) || d == 0.0) {
        return false;
    }

    constexpr double kInf = 1e300;
    const double atZero = (c != 0.0) ? (-d / (c * e)) : kInf;
    const double atOne  = ((1.0 - c * e) != 0.0) ? (d / (1.0 - c * e)) : kInf;

    const bool inv = std::fabs(atOne) < std::fabs(atZero);
    const double nearP = inv ? atOne : atZero;
    const double farP  = inv ? atZero : atOne;
    if (!std::isfinite(nearP) || nearP <= 0.0 || nearP >= 1.0e30) return false;

    const bool isInf = !std::isfinite(farP) || farP <= 0.0 || std::fabs(farP) > nearP * 1.0e6;
    if (!isInf && farP <= nearP) return false;

    const double vFov = 2.0 * std::atan(1.0 / std::fabs(b));
    if (!std::isfinite(vFov) || vFov <= 1e-4 || vFov >= 3.14159) return false;

    out.nearPlane   = static_cast<float>(nearP);
    out.farPlane    = isInf ? (out.nearPlane + 1.0f) : static_cast<float>(farP);
    out.verticalFov = static_cast<float>(vFov);
    out.inverted    = inv;
    out.infinite    = isInf;
    out.fromMatrix  = true;
    return true;
}

// Resolve camera frustum for AMD FFX Prepare/PrepareV2 from NGX parameters:
// 1. Prefer DLSSG.CameraViewToClip when DLSSG.OrthoProjection == 0 (UE5/Streamline separate Near/Far/FOV can be stale or horizontal FOV).
// 2. Fallback to DLSSG.CameraNear / CameraFar / CameraFOV with swap + degree->radian + infinite normalization.
// 3. Always output finite near < far (infinite uses far = near + 1.0f + DEPTH_INFINITE flag, matching AMD FFX & OptiScaler Nvngx_FFX).
static inline CameraFrustum resolveFfxFrustum(const NgxParam* p, bool depthInvHint) {
    CameraFrustum fr{};
    fr.inverted = depthInvHint;

    unsigned int ortho = 0u;
    void* viewToClip = nullptr;
    if (p) {
        ngxGetUI(p, "DLSSG.OrthoProjection", ortho, 0u);
        if (p->vtbl && p->vtbl->GetPtr) {
            p->vtbl->GetPtr(p, "DLSSG.CameraViewToClip", &viewToClip);
        }
    }
    if (ortho == 0u && viewToClip != nullptr && extractFrustumFromViewToClip(viewToClip, fr)) {
        return fr;
    }

    float rawNear = 0.0f, rawFar = 0.0f, rawFov = 0.0f;
    if (p) {
        ngxGetF(p, "DLSSG.CameraNear", rawNear, 0.0f);
        ngxGetF(p, "DLSSG.CameraFar",  rawFar,  0.0f);
        ngxGetF(p, "DLSSG.CameraFOV",  rawFov,  0.0f);
    }

    const bool nearSet = isFrustumValueSet(rawNear);
    const bool farSet  = isFrustumValueSet(rawFar);
    if (nearSet && farSet) {
        if (rawNear > rawFar) std::swap(rawNear, rawFar);
        fr.nearPlane = rawNear;
        if ((double)rawFar > (double)rawNear * 1.0e6 || rawFar <= rawNear * 1.0001f) {
            fr.infinite = true;
            fr.farPlane = rawNear + 1.0f;
        } else {
            fr.infinite = false;
            fr.farPlane = rawFar;
        }
    } else if (nearSet) {
        fr.nearPlane = rawNear;
        fr.infinite  = true;
        fr.farPlane  = rawNear + 1.0f;
    } else if (farSet && depthInvHint) {
        fr.nearPlane = rawFar;
        fr.infinite  = true;
        fr.farPlane  = rawFar + 1.0f;
    } else {
        fr.nearPlane = 0.1f;
        fr.farPlane  = 1000.0f;
        fr.infinite  = false;
    }

    if (!isFrustumValueSet(rawFov)) rawFov = 90.0f;
    if (rawFov > 10.0f) rawFov *= 0.017453292519943295f;
    fr.verticalFov = std::clamp(rawFov, 0.05f, 3.05f);
    fr.inverted    = depthInvHint;
    fr.fromMatrix  = false;
    return fr;
}

static inline DXGI_FORMAT getHudlessTargetDxgiFormat(int precisionGroup) {
    switch (precisionGroup) {
        case 0: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case 1: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case 2: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 4: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case 5: return DXGI_FORMAT_R11G11B10_FLOAT;
        case 6: return DXGI_FORMAT_R10G10B10A2_UNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

static inline bool isFloatColorDxgiFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
            return true;
        default:
            return false;
    }
}

static inline bool shouldEncodeSrgbForHudlessConvert(DXGI_FORMAT srcFmt, int dstPrecisionGroup, bool isHdr) {
    const bool srcReadsLinear = (srcFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                 srcFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                                 isFloatColorDxgiFormat(srcFmt));
    if (dstPrecisionGroup == 4) {
        // Group 4 (_SRGB target backed by TYPELESS resource + UNORM UAV): UAV does not apply linear->sRGB hardware encoding.
        return srcReadsLinear;
    }
    if (dstPrecisionGroup == 2) {
        // Group 2 (8-bit UNORM SDR target): re-encode if SRV hardware-decoded _SRGB, or if converting SDR linear float -> 8-bit UNORM.
        if (srcFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || srcFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) return true;
        return !isHdr && isFloatColorDxgiFormat(srcFmt);
    }
    return false;
}

static inline DXGI_FORMAT resolveSrvFormat(DXGI_FORMAT fmt, bool isDepth) {
    if (isDepth) {
        switch (fmt) {
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_R32_FLOAT:                return DXGI_FORMAT_R32_FLOAT;
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:    return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            case DXGI_FORMAT_D16_UNORM:
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_R16_UNORM:                return DXGI_FORMAT_R16_UNORM;
            case DXGI_FORMAT_R16_FLOAT:                return DXGI_FORMAT_R16_FLOAT;
            default:                                   return DXGI_FORMAT_UNKNOWN;
        }
    }
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS:       return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_FLOAT;
        default:                                return fmt;
    }
}

static inline bool isSrgbDxgiFormat(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

// RegionConvert cs_5_0 shader: handles non-zero subrect offsets, resolution/format conversion
// (Depth/MVecs/HUDLess), sRGB re-encoding, and lens distortion (DLSSG.BidirectionalDistortionField).
// Zero overhead when inputs are already full-frame, format-compatible, and undistorted.
static const char kRegionConvertHlsl[] = R"HLSL(
cbuffer Params : register(b0) {
    int2   sourceOffset;
    int2   sourceSize;
    int2   targetOffset;
    int2   targetSize;
    float4 scale;
    float4 bias;
    int2   fieldOffset;
    int2   fieldSize;
    float2 fieldScale;
    float2 fieldBias;
    uint   encodeSrgb;
    uint   mode;
};
Texture2D<float4>   SourceTexture      : register(t0);
Texture2D<float4>   FieldTexture       : register(t1);
RWTexture2D<float4> DestinationTexture : register(u0);

float2 sampleDistortionField(float2 uv) {
    float2 pos = clamp(uv * float2(fieldSize) - 0.5f, 0.0f, float2(max(fieldSize - 1, int2(0, 0))));
    int2 p0 = int2(pos);
    int2 p1 = min(p0 + 1, max(fieldSize - 1, int2(0, 0)));
    float2 w = pos - float2(p0);
    float2 a = FieldTexture.Load(int3(fieldOffset + p0, 0)).rg;
    float2 b = FieldTexture.Load(int3(fieldOffset + int2(p1.x, p0.y), 0)).rg;
    float2 c = FieldTexture.Load(int3(fieldOffset + int2(p0.x, p1.y), 0)).rg;
    float2 d = FieldTexture.Load(int3(fieldOffset + p1, 0)).rg;
    return lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y) * fieldScale + fieldBias;
}

float2 findDistortedUv(float2 undistorted, float2 distorted) {
    [unroll]
    for (int i = 0; i < 3; ++i) {
        float2 fld = sampleDistortionField(distorted);
        float2 err = distorted + fld - undistorted;
        float2 texel = float2(distorted.x < 0.5f ? 1.0f : -1.0f, distorted.y < 0.5f ? 1.0f : -1.0f) / float2(max(fieldSize, int2(1, 1)));
        float2 dx = (sampleDistortionField(distorted + float2(texel.x, 0.0f)) - fld) / texel.x + float2(1.0f, 0.0f);
        float2 dy = (sampleDistortionField(distorted + float2(0.0f, texel.y)) - fld) / texel.y + float2(0.0f, 1.0f);
        float det = dx.x * dy.y - dy.x * dx.y;
        float2 chg = err;
        if (det > 0.05f) {
            chg = float2(dy.y * err.x - dy.x * err.y, dx.x * err.y - dx.y * err.x) / det;
        }
        distorted -= clamp(chg, -0.25f, 0.25f);
    }
    return distorted;
}

float3 linearToSrgb(float3 c) {
    float3 x = saturate(c);
    float3 lo = x * 12.92f;
    float3 hi = 1.055f * pow(max(x, 1e-7f), 1.0f / 2.4f) - 0.055f;
    return lerp(hi, lo, step(x, 0.0031308f));
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    uint dstW, dstH;
    DestinationTexture.GetDimensions(dstW, dstH);
    if (tid.x >= dstW || tid.y >= dstH) return;

    int2 pos = int2(tid.xy) - targetOffset;
    if (pos.x < 0 || pos.y < 0 || pos.x >= targetSize.x || pos.y >= targetSize.y) {
        DestinationTexture[tid.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(pos) + 0.5f) / float2(max(targetSize, int2(1, 1)));
    float2 undistorted = uv;
    if (mode != 0u) {
        undistorted += sampleDistortionField(uv);
    }

    int2 srcCoord = clamp(int2(floor(undistorted * float2(sourceSize))), int2(0, 0), max(sourceSize - 1, int2(0, 0)));
    float4 val = SourceTexture.Load(int3(sourceOffset + srcCoord, 0)) * scale + bias;

    if (mode == 2u) {
        float2 distorted = findDistortedUv(undistorted + val.xy, uv + val.xy);
        val = float4((distorted - uv) * float2(targetSize), 0.0f, 0.0f);
    }
    if (encodeSrgb != 0u) {
        val.rgb = linearToSrgb(val.rgb);
    }
    DestinationTexture[tid.xy] = val;
}
)HLSL";

struct RegionConvertConstants {
    int32_t  sourceOffset[2];
    int32_t  sourceSize[2];
    int32_t  targetOffset[2];
    int32_t  targetSize[2];
    float    scale[4];
    float    bias[4];
    int32_t  fieldOffset[2];
    int32_t  fieldSize[2];
    float    fieldScale[2];
    float    fieldBias[2];
    uint32_t encodeSrgb;
    uint32_t mode; // 0=Copy, 1=Distort, 2=DistortVelocity
};
static_assert(sizeof(RegionConvertConstants) == 26u * 4u, "RegionConvertConstants size mismatch");

struct RetiredD3D12Resource {
    ID3D12Resource* res = nullptr;
    uint64_t        retireFrame = 0;
};

struct RegionConvertTarget {
    ID3D12Resource* tex = nullptr;
    uint32_t        w   = 0;
    uint32_t        h   = 0;
    DXGI_FORMAT     fmt = DXGI_FORMAT_UNKNOWN;

    void release() {
        if (tex) { tex->Release(); tex = nullptr; }
        w = 0; h = 0; fmt = DXGI_FORMAT_UNKNOWN;
    }
};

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
    bool            historyLost = true;
    bool            copyMismatchLogged = false;
    bool            hudlessMismatchLogged = false;
    bool            hdrLumQueried = false;
    float           hdrMinLum = 0.0001f;
    float           hdrMaxLum = 1000.0f;
    uint32_t        lastFrameId = 0xFFFFFFFFu;
    uint32_t        lastMult = 2;
    CameraBasisTracker camTracker{};

    // Lazy RegionConvert GPU resources (0 bytes / 0 ms unless subrect/format/distortion conversion is required)
    ID3D12RootSignature*  rcRs = nullptr;
    ID3D12PipelineState*  rcPso = nullptr;
    ID3D12DescriptorHeap* rcHeap = nullptr;
    UINT                  rcDescInc = 0;
    uint32_t              rcSliceSeq = 0;
    bool                  rcFailed = false;
    RegionConvertTarget   rcDepth{};
    RegionConvertTarget   rcMvecs{};
    RegionConvertTarget   rcHudless{};
    std::vector<RetiredD3D12Resource> rcRetired;
};

static BridgeState g_dlssg;

static void drainRetiredRegionTargetsLocked(bool releaseAll) {
    if (g_dlssg.rcRetired.empty()) return;
    if (releaseAll) {
        for (auto& r : g_dlssg.rcRetired) {
            if (r.res) r.res->Release();
        }
        g_dlssg.rcRetired.clear();
        return;
    }
    const uint64_t curF = g_dlssg.frameIdSeq;
    size_t writeIdx = 0;
    for (size_t i = 0; i < g_dlssg.rcRetired.size(); ++i) {
        auto& r = g_dlssg.rcRetired[i];
        if (curF >= r.retireFrame + 8ULL) {
            if (r.res) r.res->Release();
        } else {
            g_dlssg.rcRetired[writeIdx++] = r;
        }
    }
    g_dlssg.rcRetired.resize(writeIdx);
}

static void releaseRegionConvertLocked() {
    drainRetiredRegionTargetsLocked(true);
    g_dlssg.rcDepth.release();
    g_dlssg.rcMvecs.release();
    g_dlssg.rcHudless.release();
    if (g_dlssg.rcPso)  { g_dlssg.rcPso->Release();  g_dlssg.rcPso = nullptr; }
    if (g_dlssg.rcRs)   { g_dlssg.rcRs->Release();   g_dlssg.rcRs = nullptr; }
    if (g_dlssg.rcHeap) { g_dlssg.rcHeap->Release(); g_dlssg.rcHeap = nullptr; }
    g_dlssg.rcDescInc = 0;
    g_dlssg.rcSliceSeq = 0;
    g_dlssg.rcFailed = false;
}

static void releaseScratchLocked() {
    if (g_dlssg.g0Scratch) {
        g_dlssg.g0Scratch->Release();
        g_dlssg.g0Scratch = nullptr;
    }
    g_dlssg.g0ScratchW = 0;
    g_dlssg.g0ScratchH = 0;
    g_dlssg.g0ScratchFmt = DXGI_FORMAT_UNKNOWN;
}

static inline void queryHdrLuminanceRangeLocked(ID3D12Device* dev, float& outMin, float& outMax) {
    if (!g_dlssg.hdrLumQueried && dev) {
        g_dlssg.hdrLumQueried = true;
        g_dlssg.hdrMinLum = 0.0001f;
        g_dlssg.hdrMaxLum = 1000.0f;
        HMODULE hDxgi = LoadLibraryExA("dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hDxgi) hDxgi = LoadLibraryA("dxgi.dll");
        using PfnCreateFactory1 = HRESULT (WINAPI*)(REFIID, void**);
        auto pCreateFac = hDxgi ? reinterpret_cast<PfnCreateFactory1>(reinterpret_cast<void*>(GetProcAddress(hDxgi, "CreateDXGIFactory1"))) : nullptr;
        if (pCreateFac) {
            const LUID devLuid = dev->GetAdapterLuid();
            IDXGIFactory1* fac = nullptr;
            if (SUCCEEDED(pCreateFac(IID_PPV_ARGS(&fac))) && fac) {
                bool found = false;
                IDXGIAdapter1* adp = nullptr;
                for (UINT i = 0; !found && fac->EnumAdapters1(i, &adp) == S_OK; ++i) {
                    DXGI_ADAPTER_DESC1 ad{};
                    if (SUCCEEDED(adp->GetDesc1(&ad)) &&
                        ad.AdapterLuid.LowPart == devLuid.LowPart &&
                        ad.AdapterLuid.HighPart == devLuid.HighPart)
                    {
                        IDXGIOutput* outp = nullptr;
                        for (UINT j = 0; !found && adp->EnumOutputs(j, &outp) == S_OK; ++j) {
                            IDXGIOutput6* out6 = nullptr;
                            if (SUCCEEDED(outp->QueryInterface(IID_PPV_ARGS(&out6))) && out6) {
                                DXGI_OUTPUT_DESC1 od{};
                                if (SUCCEEDED(out6->GetDesc1(&od)) &&
                                    od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 &&
                                    od.MaxLuminance > 100.0f)
                                {
                                    g_dlssg.hdrMinLum = std::max(od.MinLuminance, 0.0001f);
                                    g_dlssg.hdrMaxLum = od.MaxLuminance;
                                    found = true;
                                }
                                out6->Release();
                            }
                            outp->Release();
                        }
                    }
                    adp->Release();
                }
                fac->Release();
            }
        }
    }
    outMin = g_dlssg.hdrMinLum;
    outMax = g_dlssg.hdrMaxLum;
}

static bool ensureRegionConvertPipelineLocked(ID3D12Device* dev) {
    if (!dev || g_dlssg.rcFailed) return false;
    if (g_dlssg.rcPso && g_dlssg.rcRs && g_dlssg.rcHeap) return true;

    using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    using PfnSerRS = HRESULT (WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);

    HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
    auto pCompile = hc ? reinterpret_cast<PfnD3DCompile>(reinterpret_cast<void*>(GetProcAddress(hc, "D3DCompile"))) : nullptr;

    HMODULE h12 = GetModuleHandleA("d3d12.dll");
    if (!h12) h12 = LoadLibraryExA("d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto pSerRs = h12 ? reinterpret_cast<PfnSerRS>(reinterpret_cast<void*>(GetProcAddress(h12, "D3D12SerializeRootSignature"))) : nullptr;
    if (!pCompile || !pSerRs) { g_dlssg.rcFailed = true; return false; }

    ID3DBlob* cs = nullptr; ID3DBlob* err = nullptr;
    HRESULT hr = pCompile(kRegionConvertHlsl, sizeof(kRegionConvertHlsl) - 1, "dlssg_region_convert",
                          nullptr, nullptr, "main", "cs_5_0", 0x4002u, 0, &cs, &err);
    if (err) err->Release();
    if (FAILED(hr) || !cs) { g_dlssg.rcFailed = true; return false; }

    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 2;
    srvRange.BaseShaderRegister = 0; // t0..t1
    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 1;
    uavRange.BaseShaderRegister = 0; // u0

    D3D12_ROOT_PARAMETER rp[3]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants = { 0, 0, 26u }; // b0
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[1].DescriptorTable = { 1, &srvRange };
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[2].DescriptorTable = { 1, &uavRange };
    rp[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsd = { 3, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ID3DBlob* sig = nullptr; ID3DBlob* serr = nullptr;
    hr = pSerRs(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &serr);
    if (serr) serr->Release();
    if (FAILED(hr) || !sig) { cs->Release(); g_dlssg.rcFailed = true; return false; }

    hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_dlssg.rcRs));
    sig->Release();
    if (FAILED(hr) || !g_dlssg.rcRs) { cs->Release(); g_dlssg.rcFailed = true; return false; }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_dlssg.rcRs;
    pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
    hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_dlssg.rcPso));
    cs->Release();
    if (FAILED(hr) || !g_dlssg.rcPso) { releaseRegionConvertLocked(); g_dlssg.rcFailed = true; return false; }

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 16u * 3u;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_dlssg.rcHeap));
    if (FAILED(hr) || !g_dlssg.rcHeap) { releaseRegionConvertLocked(); g_dlssg.rcFailed = true; return false; }
    g_dlssg.rcDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}

static ID3D12Resource* ensureRegionConvertTargetLocked(
    ID3D12Device* dev, RegionConvertTarget& slot, uint32_t w, uint32_t h, DXGI_FORMAT fmt)
{
    if (!dev || w == 0 || h == 0 || fmt == DXGI_FORMAT_UNKNOWN) return nullptr;
    drainRetiredRegionTargetsLocked(false);
    // D3D12 forbids ALLOW_UNORDERED_ACCESS on concrete _SRGB formats; back _SRGB targets with TYPELESS + UNORM UAV.
    const DXGI_FORMAT resFmt = (fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_TYPELESS
                             : (fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ? DXGI_FORMAT_B8G8R8A8_TYPELESS
                             : fmt;
    if (slot.tex && slot.w == w && slot.h == h && slot.fmt == resFmt) return slot.tex;
    if (slot.tex) {
        // Defer Release() by 8 frames so in-flight GPU work during DRS resolution changes never hits UAF/TDR!
        g_dlssg.rcRetired.push_back({ slot.tex, g_dlssg.frameIdSeq });
        slot.tex = nullptr;
        slot.w = 0; slot.h = 0; slot.fmt = DXGI_FORMAT_UNKNOWN;
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = resFmt;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(dev->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&slot.tex)))) {
        slot.tex = nullptr;
        return nullptr;
    }
    slot.w = w; slot.h = h; slot.fmt = resFmt;
    return slot.tex;
}

static ID3D12Resource* dispatchRegionConvertLocked(
    ID3D12Device* dev,
    ID3D12GraphicsCommandList* cl,
    RegionConvertTarget& dstSlot,
    uint32_t dstW, uint32_t dstH, DXGI_FORMAT dstFmt,
    ID3D12Resource* src, D3D12_RESOURCE_STATES srcState, bool srcIsDepth,
    ID3D12Resource* field, D3D12_RESOURCE_STATES fieldState,
    const RegionConvertConstants& rc)
{
    if (!dev || !cl || !src || !ensureRegionConvertPipelineLocked(dev)) return nullptr;
    const DXGI_FORMAT srcSrvFmt = resolveSrvFormat(src->GetDesc().Format, srcIsDepth);
    if (srcSrvFmt == DXGI_FORMAT_UNKNOWN) return nullptr;
    DXGI_FORMAT fldSrvFmt = srcSrvFmt;
    if (field) {
        fldSrvFmt = resolveSrvFormat(field->GetDesc().Format, false);
        if (fldSrvFmt == DXGI_FORMAT_UNKNOWN) return nullptr;
    }
    ID3D12Resource* dst = ensureRegionConvertTargetLocked(dev, dstSlot, dstW, dstH, dstFmt);
    if (!dst) return nullptr;

    const uint32_t slice = (g_dlssg.rcSliceSeq++) & 15u;
    const SIZE_T cpuBase = g_dlssg.rcHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(slice * 3u) * g_dlssg.rcDescInc;
    const UINT64 gpuBase = g_dlssg.rcHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(slice * 3u) * g_dlssg.rcDescInc;

    D3D12_SHADER_RESOURCE_VIEW_DESC s0{};
    s0.Format = srcSrvFmt;
    s0.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    s0.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    s0.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(src, &s0, { cpuBase + 0u * g_dlssg.rcDescInc });

    D3D12_SHADER_RESOURCE_VIEW_DESC s1{};
    s1.Format = fldSrvFmt;
    s1.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    s1.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    s1.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(field ? field : src, &s1, { cpuBase + 1u * g_dlssg.rcDescInc });

    D3D12_UNORDERED_ACCESS_VIEW_DESC u0{};
    u0.Format = (dstFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? DXGI_FORMAT_R8G8B8A8_UNORM
              : (dstFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ? DXGI_FORMAT_B8G8R8A8_UNORM
              : dstFmt;
    u0.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(dst, nullptr, &u0, { cpuBase + 2u * g_dlssg.rcDescInc });

    constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const bool transSrc = ((srcState & kRead) == 0);
    const bool transFld = (field != nullptr && field != src && ((fieldState & kRead) == 0));

    D3D12_RESOURCE_BARRIER bIn[3]{};
    UINT nIn = 0;
    if (transSrc) {
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nIn++].Transition = { src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, srcState, kRead };
    }
    if (transFld) {
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nIn++].Transition = { field, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, fieldState, kRead };
    }
    bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bIn[nIn++].Transition = { dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS };
    cl->ResourceBarrier(nIn, bIn);

    ID3D12DescriptorHeap* heaps[1] = { g_dlssg.rcHeap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(g_dlssg.rcRs);
    cl->SetPipelineState(g_dlssg.rcPso);
    cl->SetComputeRoot32BitConstants(0, 26u, &rc, 0);
    cl->SetComputeRootDescriptorTable(1, { gpuBase });
    cl->SetComputeRootDescriptorTable(2, { gpuBase + 2ULL * g_dlssg.rcDescInc });
    cl->Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER bOut[3]{};
    UINT nOut = 0;
    bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bOut[nOut++].Transition = { dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST };
    if (transFld) {
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[nOut++].Transition = { field, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kRead, fieldState };
    }
    if (transSrc) {
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[nOut++].Transition = { src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kRead, srcState };
    }
    cl->ResourceBarrier(nOut, bOut);
    return dst;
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
