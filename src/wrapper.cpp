// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <mutex>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <algorithm>

#include "rdna3_opt_shaders.h"
#include "rdna2_int8_layout.h"
#include "zero_touch_proxy.h"
#include "mfg_swapchain.h"
#include "optiscaler_plugin.h"
#include "dlssg_bridge.h"

static constexpr const char* kProductVersion = "1.8.1-preview.4";

// Native Windows/Wine RtlDecompressBufferEx (built into ntdll.dll) for local user-generated shader packs
// Supports RAW uncompressed (compSize == rawSize), LZNT1 (0x0002, Windows + Wine/Proton), and legacy XPRESS_HUFF (0x0004, Windows).
typedef LONG (NTAPI *PFN_RtlGetCompressionWorkSpaceSize)(USHORT, PULONG, PULONG);
typedef LONG (NTAPI *PFN_RtlDecompressBufferEx)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, PULONG, PVOID);
static constexpr uint16_t FMT_LZNT1_DECOMP       = 0x0002;
static constexpr uint16_t FMT_XPRESS_HUFF_DECOMP = 0x0004;

#pragma pack(push, 1)
struct ShaderPackEntry { uint32_t passId; uint32_t offset; uint32_t size; };
struct ShaderPackHeader { uint32_t magic; uint32_t count; uint32_t rawSize; uint32_t compSize; };
#pragma pack(pop)

struct ShaderSlice { const uint8_t* data; size_t size; };
static std::vector<uint8_t> g_r3IslandDecompBuf;
static std::unordered_map<int, ShaderSlice> g_r3IslandShaders;
static bool g_r3IslandLoaded = false;

static std::vector<uint8_t> g_r2DecompBuf;
static std::unordered_map<int, ShaderSlice> g_r2Shaders;
static bool g_r2Loaded = false;

static std::vector<uint8_t> g_r2Int8DynDecompBuf;
static std::unordered_map<int, ShaderSlice> g_r2Int8DynShaders;
static bool g_r2Int8DynLoaded = false;

static std::vector<uint8_t> g_r2Int8HybDecompBuf;
static std::unordered_map<int, ShaderSlice> g_r2Int8HybShaders;
static bool g_r2Int8HybLoaded = false;

static std::vector<uint8_t> g_intelXmxDecompBuf;
static std::unordered_map<uint32_t, intel_xmx::ShaderSlice> g_intelXmxShaders;
static bool g_intelXmxLoaded = false;
static intel_xmx::ProbeResult g_intelXmxProbe{};
static bool g_isIntelAdapter = false;
static uint32_t g_detectedVendorId = 0;
static uint32_t g_detectedDeviceId = 0;

static int  g_rdna2Int8Active  = 0; // 0=NATIVE(FP16), 1=QUALITY(INT8-DYN), 2=BALANCED(INT8-HYBRID), 3=FAST(Scaled Neural + INT8-HYBRID)
static bool g_neuralScaleActive = false;
static int  g_neuralScalePct    = 100;

static bool ensureR2PackBySet(int shaderSet);
static bool lookupR2ShaderBySet(int shaderSet, int passId, const uint8_t*& outData, size_t& outSize);
static bool quantizeR2ArenaCallback(ID3D12Resource* initUp, bool isStatic, uint8_t* dstArena, size_t dstSize, uint32_t& outBaseOff, uint32_t& outCopyBytes);

static bool g_isFsr402Core = false;

static size_t getModuleImageSize(HMODULE mod) {
    if (!mod) return 0;
    const uint8_t* base = (const uint8_t*)mod;
    const auto* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const auto* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return (size_t)nt->OptionalHeader.SizeOfImage;
}

static bool loadR3IslandPack();
static bool loadR2ShaderPack();
static bool loadR2Int8ShaderPack(int mode);
static bool loadIntelXmxShaderPack();

// Official FFX API C types
typedef uint32_t ffxReturnCode_t;
typedef void*    ffxContext;
struct ffxApiHeader { uint64_t type; ffxApiHeader* pNext; };
struct ffxCreateBackendDX12Desc { ffxApiHeader header; ID3D12Device* device; };

typedef ffxReturnCode_t (*PFN_ffxCreateContext)(ffxContext*, ffxApiHeader*, const void*);
typedef ffxReturnCode_t (*PFN_ffxDestroyContext)(ffxContext*, const void*);
typedef ffxReturnCode_t (*PFN_ffxConfigure)(ffxContext*, const ffxApiHeader*);
typedef ffxReturnCode_t (*PFN_ffxQuery)(ffxContext*, ffxApiHeader*);
typedef ffxReturnCode_t (*PFN_ffxDispatch)(ffxContext*, const ffxApiHeader*);

// AMD D3D12 Extension COM interfaces for Device8 WaveMatrix query & ShaderIntrinsics::Enable()
static const GUID IID_IAmdExtD3DFactory =
    {0x014937ec, 0x9288, 0x446f, {0xa9,0xac,0xd7,0x5a,0x8e,0x3a,0x98,0x4f}};
static const GUID IID_IAmdExtD3DDevice8 =
    {0xf714e11a, 0xb54e, 0x4e0f, {0xab,0xc5,0xdf,0x58,0xb1,0x81,0x33,0xd1}};
static const GUID IID_IAmdExtD3DShaderIntrinsics =
    {0xba019d53, 0xccab, 0x4cbd, {0xb5,0x6a,0x72,0x30,0xed,0x43,0x30,0xad}};
struct AmdWaveMatrixProps {
    uint64_t M, N, K;
    uint32_t A, B, C, D;
    uint8_t  sat;
    uint8_t  pad[7];
};
struct IAmdExtD3DFactory : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateInterface(IUnknown*, REFIID, void**) = 0;
};
struct IAmdExtD3DShaderIntrinsics : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInfo(void* pInfo) = 0;   // vt[3] (+0x18)
    virtual HRESULT STDMETHODCALLTYPE CheckSupport(uint32_t) = 0; // vt[4] (+0x20)
    virtual HRESULT STDMETHODCALLTYPE Enable() = 0;               // vt[5] (+0x28)
};
typedef HRESULT (WINAPI *PFN_AmdExtD3DCreateInterface)(IUnknown*, REFIID, void**);

// Constants matching our transpiled island_shaders_4k.h
// Max FP8 ScratchBuffer offset in pass156..186 is pass176/177/178:
//   8,555,136 + 3 * 2,097,664 = 14,848,128 B -> 2x FP16 shadow = 29,696,256 B (total 88,093,504 B at 4K).
// Allocate +32 MB (33,554,432 B) -> 91,951,680 B total (+3.68 MB safety headroom above 4K max!).
static constexpr uint64_t ORIG_SCRATCH_SIZE  = 58397248ULL;
static constexpr uint64_t EXTRA_SCRATCH_SIZE = 33554432ULL; // +32 MB FP16 shadow island (covers full 4K 88.09 MB max)
static constexpr uint64_t NEW_SCRATCH_SIZE   = ORIG_SCRATCH_SIZE + EXTRA_SCRATCH_SIZE; // 91,951,680 B

static constexpr uint64_t ORIG_INIT_SIZE     = 10657152ULL;
static constexpr uint64_t INIT_FP8_START     = 10385664ULL;
static constexpr uint64_t INIT_FP8_END       = 10647680ULL;
static constexpr uint64_t INIT_FP8_LEN       = INIT_FP8_END - INIT_FP8_START; // 262,016 B
static constexpr uint64_t EXTRA_INIT_SIZE    = 524288ULL;   // +512 KB (>= 2 * 262,016 B)
static constexpr uint64_t NEW_INIT_SIZE      = ORIG_INIT_SIZE + EXTRA_INIT_SIZE; // 11,181,440 B

enum class GpuPath : int {
    RDNA2_SWM     = 0, // Pure SM 6.6 Software-WMMA (RDNA 2 RX 6000 / NVIDIA RTX 2000+ until dedicated NVIDIA_TENSOR pass)
    RDNA3_FP16    = 1, // RDNA 3 / 3.5 Hardware FP16 WMMA + FP8->FP16 shadow island (RX 7000, 780M/890M/8060S)
    RDNA4_NATIVE  = 2, // RDNA 4 Native Hardware FP8 WMMA — ZERO emulation, MFG-only (RX 9000)
    INTEL_XMX     = 3, // Intel Arc XMX (Alchemist/Battlemage/Lunar Lake/Panther Lake) via Vulkan VK_KHR_cooperative_matrix
    NVIDIA_TENSOR = 4, // Reserved slot: NVIDIA RTX 2000+ (Turing/Ampere/Ada/Blackwell) dedicated Tensor/CoopMat pass
    FSR31_MFG     = 5, // Universal FSR 3.1.6 Optical Flow + SM 6.0 Multi-t MFG fallback (RX 5000, RX 400/500, Vega, GTX 900/1000/1600, Intel UHD/Iris Xe)
};
static GpuPath g_gpuPath = GpuPath::RDNA3_FP16;

static inline uint64_t activeInitSize() {
    if (g_gpuPath == GpuPath::RDNA2_SWM) {
        return std::max<uint64_t>(rdna2_int8::getTotalInitSize(false), rdna2_int8::getTotalInitSize(true));
    }
    return NEW_INIT_SIZE;
}

// Logging helper (dual log: DLL directory + %LOCALAPPDATA%\RDNA3-MLFG\last_run.log on C:)
static FILE* g_log = nullptr;
static FILE* g_logLocal = nullptr;
static std::mutex g_logMtx;
static void logMsg(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMtx);
    if (!g_log && !g_logLocal) return;
    if (g_log) {
        va_list ap; va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fflush(g_log);
    }
    if (g_logLocal) {
        va_list ap2; va_start(ap2, fmt);
        vfprintf(g_logLocal, fmt, ap2);
        va_end(ap2);
        fflush(g_logLocal);
    }
}

// Bit-exact OCP FP8 E4M3FN -> IEEE 754 FP16 (100% lossless!)
static uint16_t fp8_e4m3fn_to_fp16(uint8_t b) {
    uint16_t s = (uint16_t)(b & 0x80u) << 8;
    uint32_t e = (b >> 3) & 0xFu;
    uint32_t m = b & 0x7u;
    if (e == 0) {
        if (m == 0) return s; // +/-0.0
        // Subnormal FP8: value = m * 2^-9 -> always NORMAL in FP16! (min FP16 normal = 2^-14)
        // Normalize m (1..7):
        int shift = 0;
        uint32_t mm = m;
        while ((mm & 0x8u) == 0) { mm <<= 1; shift++; }
        // m * 2^-9 = (mm/8) * 2^(-9 - shift + 3)? Check:
        // m=4 (100b): shift=1, mm=8 -> 1.0 * 2^-7 (4 * 2^-9 = 2^-7!). exp16 = 15 - 7 = 8.
        // m=2 (010b): shift=2, mm=8 -> 1.0 * 2^-8. exp16 = 15 - 8 = 7.
        // m=1 (001b): shift=3, mm=8 -> 1.0 * 2^-9. exp16 = 15 - 9 = 6.
        // Formula: exp16 = 9 - shift!
        uint16_t exp16 = (uint16_t)(9 - shift);
        uint16_t mant16 = (uint16_t)((mm & 0x7u) << 7);
        return (uint16_t)(s | (exp16 << 10) | mant16);
    }
    if (e == 15 && m == 7) {
        return (uint16_t)(s | 0x7E00u); // NaN
    }
    // Normal FP8: exponent bias 7 -> FP16 bias 15 (delta = +8), 3-bit mantissa -> 10-bit mantissa (<< 7)
    uint16_t exp16 = (uint16_t)(e + 8);
    uint16_t mant16 = (uint16_t)(m << 7);
    return (uint16_t)(s | (exp16 << 10) | mant16);
}

static uint16_t g_fp8Lut[256];
static void initFp8Lut() {
    for (int i = 0; i < 256; i++) g_fp8Lut[i] = fp8_e4m3fn_to_fp16((uint8_t)i);
}

// Original DLL handles & functions
static HMODULE g_selfMod = nullptr;
static HMODULE g_origDll = nullptr;
static PFN_ffxCreateContext  g_origCreateContext  = nullptr;
static PFN_ffxDestroyContext g_origDestroyContext = nullptr;
static PFN_ffxConfigure      g_origConfigure      = nullptr;
static PFN_ffxQuery          g_origQuery          = nullptr;
static PFN_ffxDispatch       g_origDispatch       = nullptr;

// Universal Monolithic Mode (deployed as amd_fidelityfx_dx12.dll OR Zero-Touch version.dll / dxgi.dll / d3d12.dll):
// Routes Upscaler (0x0001xxxx) & other effects to game's original untouched amd_fidelityfx_dx12.dll (preserving Adrenalin FSR 4!),
// while routing FrameGen (0x0002xxxx) & SwapChain (0x0003xxxx) to our FSR 4.0.2 MLFG + MFG core!
static bool    g_monolithicMode = false;
static bool    g_zeroTouchMode  = false;
static HMODULE g_hostDll        = nullptr;
static PFN_ffxCreateContext  g_hostCreateContext  = nullptr;
static PFN_ffxDestroyContext g_hostDestroyContext = nullptr;
static PFN_ffxConfigure      g_hostConfigure      = nullptr;
static PFN_ffxQuery          g_hostQuery          = nullptr;
static PFN_ffxDispatch       g_hostDispatch       = nullptr;
static std::mutex g_routeMtx;
static std::mutex g_hostResolveMtx;
static std::unordered_set<ffxContext> g_fgManagedContexts;

static void onZeroTouchHostDiscovered(HMODULE hHost, FARPROC (WINAPI* realGpa)(HMODULE, LPCSTR)) {
    if (!hHost || !realGpa) return;
    std::lock_guard<std::mutex> lk(g_hostResolveMtx);
    g_hostDll            = hHost;
    g_hostCreateContext  = (PFN_ffxCreateContext) realGpa(hHost, "ffxCreateContext");
    g_hostDestroyContext = (PFN_ffxDestroyContext)realGpa(hHost, "ffxDestroyContext");
    g_hostConfigure      = (PFN_ffxConfigure)     realGpa(hHost, "ffxConfigure");
    g_hostQuery          = (PFN_ffxQuery)         realGpa(hHost, "ffxQuery");
    g_hostDispatch       = (PFN_ffxDispatch)      realGpa(hHost, "ffxDispatch");
}

static void onZeroTouchHostUnloaded(HMODULE hHost) {
    std::lock_guard<std::mutex> lk(g_hostResolveMtx);
    if (hHost && g_hostDll != hHost) return;
    g_hostDll            = nullptr;
    g_hostCreateContext  = nullptr;
    g_hostDestroyContext = nullptr;
    g_hostConfigure      = nullptr;
    g_hostQuery          = nullptr;
    g_hostDispatch       = nullptr;
}

static void ensureZeroTouchHost() {
    if (!g_zeroTouchMode) return;
    if (g_hostDll && g_hostCreateContext && g_hostQuery && g_hostDispatch) return;
    HMODULE hHost = zero_touch::getHostMod();
    if (!hHost) hHost = GetModuleHandleW(L"amd_fidelityfx_dx12.dll");
    if (hHost && hHost != g_selfMod) {
        onZeroTouchHostDiscovered(hHost, zero_touch::getRealGetProcAddress());
    }
}

static bool isFgOrSwapChainType(uint64_t type) {
    uint32_t eff = (uint32_t)(type & 0x00FF0000ULL);
    return (eff == 0x00020000u || eff == 0x00030000u);
}

static bool isFgOrSwapChainChain(const ffxApiHeader* head) {
    for (const auto* p = head; p != nullptr; p = p->pNext) {
        if (isFgOrSwapChainType(p->type)) return true;
    }
    return false;
}

static void registerFgContext(ffxContext ctx) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_routeMtx);
    g_fgManagedContexts.insert(ctx);
}

static bool unregisterFgContext(ffxContext ctx) {
    if (!ctx) return false;
    std::lock_guard<std::mutex> lk(g_routeMtx);
    return g_fgManagedContexts.erase(ctx) > 0;
}

static bool isFgContext(ffxContext* ctxPtr) {
    if (!ctxPtr || !*ctxPtr) return false;
    std::lock_guard<std::mutex> lk(g_routeMtx);
    return g_fgManagedContexts.find(*ctxPtr) != g_fgManagedContexts.end();
}

static std::once_flag g_initOnce;

// Official AMD FSR 4.0.2 amd_fidelityfx_framegeneration_dx12.dll SHA-256
static const char* kExpectedOrigSha256 = "E6843252F58B0341A0D80F6A20BC0D840643EE95BC48C22CAC08745344577BB6";

// Runtime configuration (loaded from rdna3_mlfg.ini next to DLL, overridable via env vars)
static bool g_cfgDisableLog       = false;
static bool g_cfgForceRdna2       = false;
static bool g_cfgForceFsr31Mfg    = false; // 1=Force universal FSR 3.1.6 Optical Flow + SM 6.0 MFG fallback (2x-6x + Adaptive, zero shader pack)
static int  g_cfgIntelXmx         = -1; // -1=Auto (default), 1=Force On (Intel), 0=Off (SM 6.6 fallback)
static bool g_cfgForceVulkanXmx   = false; // 1=Force Vulkan CoopMat bridge on any capable GPU (e.g. AMD RDNA 3 local verification)
static int  g_cfgRdna2Int8        = 3; // 0=NATIVE(FP16), 1=QUALITY(INT8-DYN), 2=BALANCED(INT8-HYBRID), 3=FAST(Scaled+INT8, default on RDNA 2)
static std::atomic<int>  g_cfgNeuralScaleAtomic{0};
static int  g_cfgNeuralScale      = 0; // 0=auto (75% @ <=1440p / 50% @ 4K for FAST), or explicit 75 / 50 override
static bool g_cfgForceSync        = false;
static int  g_cfgDisableHudless   = 0; // 0=Auto black-HUDLess guard, 1=Force disable HUDLess, 2=Force keep HUDLess
static bool g_cfgUpgradeFsr31     = true; // Auto-upgrade explicit FSR 3.1.6 -> FSR 4.0.2 MLFG + 2x-6x MFG (preserves game's FSR 3.1 HUDLess pipeline!)
static bool g_cfgAllowAbove4K     = false;
static bool g_cfgEnablePacingStats = false;
static bool g_cfgDebugPacingLines  = false;
static bool g_cfgGpuTimestamps    = true;
static bool g_cfgTelemetry        = true;
static bool g_cfgBlockInputInMenu = true;
static int  g_cfgAutoVrrCap        = mfg::VRR_AUTO; // 0=MANUAL, 1=AUTO, 2=OFF (uncapped)
static int  g_cfgTargetBaseFps     = 0;
static int  g_cfgFrameGenMultiplier = 2;

// Built-in frame pacing telemetry & hybrid Sleep+Spin base-FPS pacer
static std::string g_dllDir;
static std::string g_localDir;
static LARGE_INTEGER g_qpcFreq{};
static LARGE_INTEGER g_lastFgQpc{};
static LARGE_INTEGER g_pacerNextQpc{};
static std::vector<float> g_pacingDtMs;
static std::mutex g_pacingMtx;
static bool g_winmmTimerActive = false;
typedef UINT (WINAPI *PFN_timePeriod)(UINT);
static PFN_timePeriod g_pTimeEndPeriod = nullptr;

static void initWinmmHighResTimer() {
    if (g_winmmTimerActive) return;
    HMODULE hWinmm = LoadLibraryA("winmm.dll");
    if (!hWinmm) return;
    auto pBegin = (PFN_timePeriod)GetProcAddress(hWinmm, "timeBeginPeriod");
    auto pEnd   = (PFN_timePeriod)GetProcAddress(hWinmm, "timeEndPeriod");
    if (pBegin && pEnd && pBegin(1) == 0) {
        g_pTimeEndPeriod = pEnd;
        g_winmmTimerActive = true;
    }
}

static void shutdownWinmmHighResTimer() {
    if (g_winmmTimerActive && g_pTimeEndPeriod) {
        g_pTimeEndPeriod(1);
        g_winmmTimerActive = false;
    }
}

static void pacingWaitTargetFps() {
    if (g_cfgTargetBaseFps <= 0 || g_qpcFreq.QuadPart <= 0) return;
    // When our SwapChain hook is active, Base FPS Cap runs smoothly on the Game Thread via hybridWaitUntil
    // inside mfg_proxy_present.h / mfg_dispatch.h (never stall AMD's Presenter thread inside ffxDispatch!).
    if (mfg::hasActiveSwapChain()) return;
    initWinmmHighResTimer();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t intervalTicks = (int64_t)((double)g_qpcFreq.QuadPart / (double)g_cfgTargetBaseFps);
    if (g_pacerNextQpc.QuadPart == 0) {
        g_pacerNextQpc.QuadPart = now.QuadPart + intervalTicks;
        return;
    }
    const int64_t maxCatchupTicks = std::min<int64_t>(intervalTicks / 16, g_qpcFreq.QuadPart / 1000LL);
    if (now.QuadPart > g_pacerNextQpc.QuadPart + maxCatchupTicks) {
        g_pacerNextQpc.QuadPart = now.QuadPart + intervalTicks;
        return;
    }
    const int64_t spinMarginTicks = (g_qpcFreq.QuadPart * 15LL) / 10000LL; // 1.5 ms spin margin
    while (now.QuadPart < g_pacerNextQpc.QuadPart) {
        int64_t rem = g_pacerNextQpc.QuadPart - now.QuadPart;
        if (rem > spinMarginTicks) {
            DWORD sleepMs = (DWORD)(((rem - spinMarginTicks) * 1000LL) / g_qpcFreq.QuadPart);
            if (sleepMs >= 1) Sleep(sleepMs);
            else SwitchToThread();
        } else {
            YieldProcessor();
        }
        QueryPerformanceCounter(&now);
    }
    g_pacerNextQpc.QuadPart += intervalTicks;
}

static void flushPacingReport(const char* reason, bool writeCsv) {
    std::lock_guard<std::mutex> lk(g_pacingMtx);
    if (g_pacingDtMs.size() < 10) return;
    const size_t n = g_pacingDtMs.size();
    double sum = 0.0;
    std::vector<float> sorted = g_pacingDtMs;
    std::sort(sorted.begin(), sorted.end());
    for (float v : sorted) sum += v;
    const double avgMs = sum / (double)n;
    const double medMs = sorted[n / 2];
    const double p95Ms = sorted[(size_t)(0.95 * (n - 1))];
    const double p99Ms = sorted[(size_t)(0.99 * (n - 1))];
    const double maxMs = sorted.back();
    // 1% Low = average of worst 1% frametimes; 0.1% Low = worst 0.1%
    const size_t n1 = (n >= 100) ? (n / 100) : 1;
    const size_t n01 = (n >= 1000) ? (n / 1000) : 1;
    double sum1 = 0.0, sum01 = 0.0;
    for (size_t i = n - n1; i < n; ++i) sum1 += sorted[i];
    for (size_t i = n - n01; i < n; ++i) sum01 += sorted[i];
    const double low1Fps  = (sum1  > 0.0) ? (1000.0 * (double)n1  / sum1)  : 0.0;
    const double low01Fps = (sum01 > 0.0) ? (1000.0 * (double)n01 / sum01) : 0.0;

    // Consecutive frame-to-frame delta |dt[i] - dt[i-1]| = true pacing jitter metric
    std::vector<float> deltas;
    deltas.reserve(n - 1);
    double sumJit = 0.0;
    size_t stut15 = 0, stut20 = 0;
    for (size_t i = 0; i < n; ++i) {
        if (g_pacingDtMs[i] > medMs * 1.5) stut15++;
        if (g_pacingDtMs[i] > medMs * 2.0) stut20++;
        if (i > 0) {
            float d = fabsf(g_pacingDtMs[i] - g_pacingDtMs[i - 1]);
            deltas.push_back(d);
            sumJit += d;
        }
    }
    std::sort(deltas.begin(), deltas.end());
    const double avgJit = deltas.empty() ? 0.0 : (sumJit / (double)deltas.size());
    const double p95Jit = deltas.empty() ? 0.0 : deltas[(size_t)(0.95 * (deltas.size() - 1))];
    const double avgBaseFps = (avgMs > 0.0) ? (1000.0 / avgMs) : 0.0;

    const int curMult = std::max(1, mfg::getLiveMultiplier());
    logMsg("[RDNA-MLFG] === PACING REPORT (%s, %zu frames) ===\n", reason, n);
    logMsg("[RDNA-MLFG]   Base FPS : Avg=%.1f | 1%%Low=%.1f | 0.1%%Low=%.1f  (Output %dx FG ~%.1f FPS)\n",
        avgBaseFps, low1Fps, low01Fps, curMult, avgBaseFps * (double)curMult);
    logMsg("[RDNA-MLFG]   Frametime: Avg=%.2f ms | Med=%.2f | P95=%.2f | P99=%.2f | Max=%.2f ms\n",
        avgMs, medMs, p95Ms, p99Ms, maxMs);
    logMsg("[RDNA-MLFG]   Jitter   : Avg|dDT|=%.2f ms | P95|dDT|=%.2f ms | Stutter(>1.5x=%zu, >2.0x=%zu)\n",
        avgJit, p95Jit, stut15, stut20);

    if (writeCsv) {
        auto dumpCsv = [&](const std::string& p) {
            if (p.empty()) return;
            FILE* f = fopen(p.c_str(), "w");
            if (!f) return;
            fprintf(f, "frame,dt_ms,abs_delta_ms,mult\n");
            for (size_t i = 0; i < n; ++i) {
                float d = (i > 0) ? fabsf(g_pacingDtMs[i] - g_pacingDtMs[i - 1]) : 0.0f;
                fprintf(f, "%zu,%.4f,%.4f,%d\n", i + 1, g_pacingDtMs[i], d, curMult);
            }
            fclose(f);
        };
        if (!g_dllDir.empty())   dumpCsv(g_dllDir + "rdna3_mlfg_pacing.csv");
        if (!g_localDir.empty()) dumpCsv(g_localDir + "\\pacing.csv");
    }
}

static void recordFgPacingSample() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    bool shouldPeriodicLog = false;
    bool shouldPeriodicCsv = false;
    {
        std::lock_guard<std::mutex> lk(g_pacingMtx);
        if (g_lastFgQpc.QuadPart != 0 && g_qpcFreq.QuadPart > 0) {
            float dtMs = (float)(1000.0 * (double)(now.QuadPart - g_lastFgQpc.QuadPart) / (double)g_qpcFreq.QuadPart);
            // Ignore pause/alt-tab gaps > 500 ms so menu pauses don't skew pacing percentiles
            if (dtMs > 0.1f && dtMs < 500.0f && g_pacingDtMs.size() < 30000) {
                g_pacingDtMs.push_back(dtMs);
                if (g_pacingDtMs.size() % 300 == 0) shouldPeriodicLog = true;
                if (g_pacingDtMs.size() % 1200 == 0) shouldPeriodicCsv = true;
            }
        }
        g_lastFgQpc = now;
    }
    if (shouldPeriodicLog) {
        flushPacingReport("periodic", shouldPeriodicCsv);
    }
}

static int readIntEnvOrIni(const char* envName, const char* iniPath, const char* keyName, int defVal) {
    char envBuf[32] = {};
    if (GetEnvironmentVariableA(envName, envBuf, sizeof(envBuf)) > 0) {
        return atoi(envBuf);
    }
    return (int)GetPrivateProfileIntA("Settings", keyName, defVal, iniPath);
}

static bool computeFileSha256Hex(const std::string& filePath, char outHex[65]) {
    outHex[0] = '\0';
    HMODULE hBcrypt = LoadLibraryA("bcrypt.dll");
    if (!hBcrypt) return false;
    typedef LONG (WINAPI *PFN_OpenAlg)(void**, LPCWSTR, LPCWSTR, ULONG);
    typedef LONG (WINAPI *PFN_CloseAlg)(void*, ULONG);
    typedef LONG (WINAPI *PFN_GetProp)(void*, LPCWSTR, PUCHAR, ULONG, PULONG, ULONG);
    typedef LONG (WINAPI *PFN_CreateHash)(void*, void**, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
    typedef LONG (WINAPI *PFN_HashData)(void*, PUCHAR, ULONG, ULONG);
    typedef LONG (WINAPI *PFN_FinishHash)(void*, PUCHAR, ULONG, ULONG);
    typedef LONG (WINAPI *PFN_DestroyHash)(void*);
    auto pOpen   = (PFN_OpenAlg)GetProcAddress(hBcrypt, "BCryptOpenAlgorithmProvider");
    auto pClose  = (PFN_CloseAlg)GetProcAddress(hBcrypt, "BCryptCloseAlgorithmProvider");
    auto pProp   = (PFN_GetProp)GetProcAddress(hBcrypt, "BCryptGetProperty");
    auto pCreate = (PFN_CreateHash)GetProcAddress(hBcrypt, "BCryptCreateHash");
    auto pData   = (PFN_HashData)GetProcAddress(hBcrypt, "BCryptHashData");
    auto pFinish = (PFN_FinishHash)GetProcAddress(hBcrypt, "BCryptFinishHash");
    auto pDestr  = (PFN_DestroyHash)GetProcAddress(hBcrypt, "BCryptDestroyHash");
    if (!pOpen || !pClose || !pProp || !pCreate || !pData || !pFinish || !pDestr) return false;

    HANDLE hFile = CreateFileA(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    void* hAlg = nullptr;
    void* hHash = nullptr;
    bool ok = false;
    if (pOpen(&hAlg, L"SHA256", nullptr, 0) == 0) {
        DWORD objLen = 0, cbRes = 0;
        if (pProp(hAlg, L"ObjectLength", (PUCHAR)&objLen, sizeof(objLen), &cbRes, 0) == 0 && objLen > 0) {
            std::vector<uint8_t> hashObj(objLen);
            if (pCreate(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                std::vector<uint8_t> buf(262144);
                DWORD rd = 0;
                bool readOk = true;
                while (ReadFile(hFile, buf.data(), (DWORD)buf.size(), &rd, nullptr) && rd > 0) {
                    if (pData(hHash, buf.data(), rd, 0) != 0) { readOk = false; break; }
                }
                uint8_t digest[32] = {};
                if (readOk && pFinish(hHash, digest, 32, 0) == 0) {
                    static const char* kHex = "0123456789ABCDEF";
                    for (int i = 0; i < 32; ++i) {
                        outHex[i * 2]     = kHex[digest[i] >> 4];
                        outHex[i * 2 + 1] = kHex[digest[i] & 0xF];
                    }
                    outHex[64] = '\0';
                    ok = true;
                }
                pDestr(hHash);
            }
        }
        pClose(hAlg, 0);
    }
    CloseHandle(hFile);
    return ok;
}

static bool readBoolEnvOrIni(const char* envName, const char* iniPath, const char* keyName, bool defVal) {
    char envBuf[16] = {};
    if (GetEnvironmentVariableA(envName, envBuf, sizeof(envBuf)) > 0) {
        return (envBuf[0] == '1' || envBuf[0] == 't' || envBuf[0] == 'T' || envBuf[0] == 'y' || envBuf[0] == 'Y');
    }
    return GetPrivateProfileIntA("Settings", keyName, defVal ? 1 : 0, iniPath) != 0;
}

static void ensureLoaded() {
    std::call_once(g_initOnce, []() {
        initFp8Lut();
        char path[MAX_PATH] = {};
        GetModuleFileNameA(g_selfMod, path, MAX_PATH);
        std::string fullSelf(path);
        std::string dir(fullSelf);
        std::string selfFileName(fullSelf);
        auto slash = dir.find_last_of("\\/");
        if (slash != std::string::npos) {
            selfFileName = fullSelf.substr(slash + 1);
            dir = fullSelf.substr(0, slash + 1);
        } else {
            dir.clear();
        }
        // Detect Monolithic FFX mode (Zero-Touch version/dxgi/d3d12 proxy OR legacy amd_fidelityfx_dx12.dll)
        if (_stricmp(selfFileName.c_str(), "amd_fidelityfx_dx12.dll") == 0) {
            g_monolithicMode = true;
        } else if (zero_touch::isActive()) {
            g_monolithicMode = true;
            g_zeroTouchMode  = true;
        }

        std::string iniPath = dir + "rdna3_mlfg.ini";
        g_dllDir = dir;
        g_cfgDisableLog        = readBoolEnvOrIni("MLFG_DISABLE_LOG",   iniPath.c_str(), "DisableLog",        false);
        g_cfgForceRdna2        = readBoolEnvOrIni("MLFG_FORCE_RDNA2",   iniPath.c_str(), "ForceRDNA2",        false);
        g_cfgForceFsr31Mfg     = readBoolEnvOrIni("MLFG_FORCE_FSR31_MFG", iniPath.c_str(), "ForceFsr31Mfg",   false);
        {
            char xbuf[32] = {};
            g_cfgIntelXmx = -1; // Auto
            if (GetEnvironmentVariableA("MLFG_INTEL_XMX", xbuf, sizeof(xbuf)) > 0 ||
                GetPrivateProfileStringA("Settings", "IntelXMX", "", xbuf, sizeof(xbuf), iniPath.c_str()) > 0) {
                if (_stricmp(xbuf, "0") == 0 || _stricmp(xbuf, "off") == 0 || _stricmp(xbuf, "false") == 0 || _stricmp(xbuf, "sm66") == 0) g_cfgIntelXmx = 0;
                else if (_stricmp(xbuf, "1") == 0 || _stricmp(xbuf, "on") == 0 || _stricmp(xbuf, "true") == 0 || _stricmp(xbuf, "xmx") == 0) g_cfgIntelXmx = 1;
                else g_cfgIntelXmx = -1;
            }
            g_cfgForceVulkanXmx = readBoolEnvOrIni("MLFG_FORCE_VULKAN_XMX", iniPath.c_str(), "ForceVulkanXMX", false);
        }
        {
            char ibuf[32] = {};
            g_cfgRdna2Int8 = 3;
            if (GetEnvironmentVariableA("MLFG_RDNA2_INT8", ibuf, sizeof(ibuf)) > 0 ||
                GetPrivateProfileStringA("Settings", "RDNA2Int8", "", ibuf, sizeof(ibuf), iniPath.c_str()) > 0) {
                if (_stricmp(ibuf, "3") == 0 || _stricmp(ibuf, "fast") == 0 || _stricmp(ibuf, "scaled") == 0) g_cfgRdna2Int8 = 3;
                else if (_stricmp(ibuf, "2") == 0 || _stricmp(ibuf, "static") == 0 || _stricmp(ibuf, "hybrid") == 0 || _stricmp(ibuf, "balanced") == 0) g_cfgRdna2Int8 = 2;
                else if (_stricmp(ibuf, "1") == 0 || _stricmp(ibuf, "true") == 0 || _stricmp(ibuf, "dyn") == 0 || _stricmp(ibuf, "dynamic") == 0 || _stricmp(ibuf, "quality") == 0) g_cfgRdna2Int8 = 1;
                else g_cfgRdna2Int8 = 0;
            }
            g_cfgNeuralScale = readIntEnvOrIni("MLFG_NEURAL_SCALE", iniPath.c_str(), "NeuralScale", 0);
            if (g_cfgNeuralScale != 50 && g_cfgNeuralScale != 75 && g_cfgNeuralScale != 100) g_cfgNeuralScale = 0;
        }
        g_cfgForceSync         = readBoolEnvOrIni("MLFG_FORCE_SYNC",    iniPath.c_str(), "ForceSyncPacing",   false);
        {
            char hbuf[32] = {};
            int hmode = 0; // 0=Auto
            if (GetEnvironmentVariableA("MLFG_DISABLE_HUDLESS", hbuf, sizeof(hbuf)) > 0 ||
                GetPrivateProfileStringA("Settings", "DisableHudless", "", hbuf, sizeof(hbuf), iniPath.c_str()) > 0) {
                if (_stricmp(hbuf, "1") == 0 || _stricmp(hbuf, "true") == 0 || _stricmp(hbuf, "on") == 0 || _stricmp(hbuf, "force") == 0) hmode = 1;
                else if (_stricmp(hbuf, "2") == 0 || _stricmp(hbuf, "off") == 0 || _stricmp(hbuf, "never") == 0 || _stricmp(hbuf, "keep") == 0) hmode = 2;
                else hmode = 0;
            }
            g_cfgDisableHudless = hmode;
            mfg::setDisableHudlessCfg(hmode);
        }
        g_cfgUpgradeFsr31      = readBoolEnvOrIni("MLFG_UPGRADE_FSR31", iniPath.c_str(), "UpgradeFsr31",      true);
        g_cfgAllowAbove4K      = readBoolEnvOrIni("MLFG_ALLOW_ABOVE_4K", iniPath.c_str(), "AllowAbove4K",     false);
        g_cfgEnablePacingStats = readBoolEnvOrIni("MLFG_PACING_STATS",  iniPath.c_str(), "EnablePacingStats", false);
        g_cfgDebugPacingLines  = readBoolEnvOrIni("MLFG_DEBUG_PACING",  iniPath.c_str(), "DebugPacingLines",  false);
        g_cfgGpuTimestamps     = readBoolEnvOrIni("MLFG_GPU_TIMESTAMPS", iniPath.c_str(), "GpuTimestamps",    true);
        g_cfgTelemetry         = readBoolEnvOrIni("MLFG_TELEMETRY",     iniPath.c_str(), "Telemetry",         true);
        g_cfgBlockInputInMenu  = readBoolEnvOrIni("MLFG_BLOCK_INPUT_IN_MENU", iniPath.c_str(), "BlockInputInMenu", true);
        {
            const bool tcEn = readBoolEnvOrIni("MLFG_TRACE_CAPTURE", iniPath.c_str(), "TraceCapture", false);
            const int tcFrames = readIntEnvOrIni("MLFG_TRACE_FRAMES", iniPath.c_str(), "TraceCaptureFrames", 30);
            char tcDir[MAX_PATH] = {};
            if (GetEnvironmentVariableA("MLFG_TRACE_DIR", tcDir, sizeof(tcDir)) == 0) {
                GetPrivateProfileStringA("Settings", "TraceCaptureDir", "", tcDir, sizeof(tcDir), iniPath.c_str());
            }
            mfg::initTraceCapture(tcEn, tcFrames, tcDir);
        }
        {
            char vbuf[32] = {};
            int vmode = mfg::VRR_AUTO;
            if (GetEnvironmentVariableA("MLFG_AUTO_VRR_CAP", vbuf, sizeof(vbuf)) > 0 ||
                GetPrivateProfileStringA("Settings", "AutoVrrCap", "", vbuf, sizeof(vbuf), iniPath.c_str()) > 0) {
                if (_stricmp(vbuf, "2") == 0 || _stricmp(vbuf, "off") == 0 || _stricmp(vbuf, "uncapped") == 0 || _stricmp(vbuf, "none") == 0) {
                    vmode = mfg::VRR_OFF;
                } else if (_stricmp(vbuf, "0") == 0 || _stricmp(vbuf, "false") == 0 || _stricmp(vbuf, "manual") == 0) {
                    vmode = mfg::VRR_MANUAL;
                } else {
                    vmode = mfg::VRR_AUTO;
                }
            }
            g_cfgAutoVrrCap = vmode;
        }
        g_cfgTargetBaseFps     = readIntEnvOrIni ("MLFG_TARGET_BASE_FPS", iniPath.c_str(), "TargetBaseFps",   0);
        g_cfgFrameGenMultiplier = readIntEnvOrIni("MLFG_MULTIPLIER",      iniPath.c_str(), "FrameGenMultiplier", 2);
        if (g_cfgFrameGenMultiplier < 2) g_cfgFrameGenMultiplier = 2;
        if (g_cfgFrameGenMultiplier > 6) g_cfgFrameGenMultiplier = 6;
        if (g_cfgTargetBaseFps < 0) g_cfgTargetBaseFps = 0;
        if (g_cfgTargetBaseFps > 360) g_cfgTargetBaseFps = 360;
        mfg::setTargetBaseFps(g_cfgTargetBaseFps);

        mfg::OverlaySettings initOverlayCfg{};
        initOverlayCfg.selectedMode = g_cfgFrameGenMultiplier;
        {
            char envMultBuf[32] = {};
            const bool hasEnvMult = (GetEnvironmentVariableA("MLFG_MULTIPLIER", envMultBuf, sizeof(envMultBuf)) > 0);
            char modeBuf[32] = {};
            if (!hasEnvMult && GetPrivateProfileStringA("Settings", "FrameGenMode", "", modeBuf, sizeof(modeBuf), iniPath.c_str()) > 0) {
                if (_stricmp(modeBuf, "DFG") == 0 || _stricmp(modeBuf, "AUTO") == 0 || _stricmp(modeBuf, "0") == 0) {
                    initOverlayCfg.selectedMode = mfg::MODE_DFG;
                } else {
                    int m = atoi(modeBuf);
                    if (m >= 2 && m <= 6) initOverlayCfg.selectedMode = m;
                }
            }
        }
        initOverlayCfg.vrrMode      = g_cfgAutoVrrCap;
        initOverlayCfg.vrrManualHz  = std::clamp(readIntEnvOrIni("MLFG_MANUAL_VRR_HZ", iniPath.c_str(), "ManualVrrHz", 144), 30, 600);
        initOverlayCfg.dfgAuto      = readBoolEnvOrIni("MLFG_DFG_AUTO", iniPath.c_str(), "DfgAuto", true);
        initOverlayCfg.dfgAdaptive  = readBoolEnvOrIni("MLFG_DFG_ADAPTIVE", iniPath.c_str(), "DfgAdaptive", true);
        initOverlayCfg.dfgTargetFps = std::clamp(readIntEnvOrIni("MLFG_DFG_TARGET_FPS", iniPath.c_str(), "DfgTargetFps", 180), 40, 600);
        initOverlayCfg.rdna2Int8    = g_cfgRdna2Int8;
        initOverlayCfg.neuralScale  = (g_cfgNeuralScale == 50 || g_cfgNeuralScale == 75 || g_cfgNeuralScale == 100) ? g_cfgNeuralScale : 0;
        {
            char thBuf[32] = {};
            int thVal = mfg::THEME_VICE;
            if (GetEnvironmentVariableA("MLFG_OVERLAY_THEME", thBuf, sizeof(thBuf)) > 0 ||
                GetPrivateProfileStringA("Settings", "OverlayTheme", "", thBuf, sizeof(thBuf), iniPath.c_str()) > 0) {
                thVal = mfg::parseOverlayTheme(thBuf, mfg::THEME_VICE);
            }
            initOverlayCfg.overlayTheme = thVal;
        }
        initOverlayCfg.depthAware = readBoolEnvOrIni("MLFG_DEPTH_AWARE", iniPath.c_str(), "DepthAwareMfg", false);
        initOverlayCfg.fgGuard    = readBoolEnvOrIni("MLFG_FG_GUARD", iniPath.c_str(), "FgGuardMfg", false);
        initOverlayCfg.antiGhost  = readBoolEnvOrIni("MLFG_ANTI_GHOST", iniPath.c_str(), "AntiGhostMfg", false);
        initOverlayCfg.intelXmxMode = (g_cfgIntelXmx == 0) ? 0 : ((g_cfgIntelXmx == 1) ? 1 : 2); // 0=Off, 1=On, 2=Auto

        QueryPerformanceFrequency(&g_qpcFreq);
        if (g_cfgEnablePacingStats) {
            g_pacingDtMs.reserve(30000);
        }
        // Enable 1 ms Windows timer resolution so live DFG/3x/4x sub-frame Hybrid Sleep+Spin pacer is sub-0.1 ms accurate!
        initWinmmHighResTimer();

        g_dllDir = dir;
        char localApp[MAX_PATH] = {};
        if (GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH) > 0) {
            g_localDir = std::string(localApp) + "\\RDNA3-MLFG";
            CreateDirectoryA(g_localDir.c_str(), nullptr);
            if (!g_cfgEnablePacingStats) {
                DeleteFileA((g_localDir + "\\pacing.csv").c_str());
            }
        }
        if (!g_cfgDisableLog) {
            std::string logPath = dir + "rdna_mlfg.log";
            g_log = fopen(logPath.c_str(), "w");
            if (!g_localDir.empty()) {
                std::string localLog = g_localDir + "\\last_run.log";
                g_logLocal = fopen(localLog.c_str(), "w");
            }
        }
        char exePath[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        const char* kBanner = "NoExcuse v1.8.1-preview.4 (noexcuse-fg | RDNA-MLFG-MFG-6X)";
        const char* modeLabel = g_zeroTouchMode
            ? "ZERO-TOUCH-MONOLITHIC"
            : (g_monolithicMode ? "MONOLITHIC(amd_fidelityfx_dx12)" : "MODULAR(framegeneration)");
        logMsg("[RDNA-MLFG] %s Initializing (mode=%s self=%s pid=%lu exe=%s dir=%s scratchTarget=%llu B)\n",
            kBanner, modeLabel,
            selfFileName.c_str(), (unsigned long)GetCurrentProcessId(), exePath, dir.c_str(), (unsigned long long)NEW_SCRATCH_SIZE);
        mfg::initEngine(logMsg, iniPath, initOverlayCfg, dir, g_localDir, exePath, kProductVersion, g_cfgTelemetry, g_cfgGpuTimestamps, g_cfgBlockInputInMenu, g_cfgEnablePacingStats, g_cfgDebugPacingLines);
        mfg::setRdna2HotSwapCallbacks(ensureR2PackBySet, lookupR2ShaderBySet, quantizeR2ArenaCallback);
        logMsg("[RDNA-MLFG] Config: FrameGenMultiplier=%dx AutoVrrCap=%d ForceSyncPacing=%d TargetBaseFps=%d EnablePacingStats=%d DebugPacingLines=%d ForceRDNA2=%d IntelXMX=%d ForceVulkanXMX=%d RDNA2Int8=%d NeuralScale=%d AllowAbove4K=%d DisableLog=%d GpuTimestamps=%d Telemetry=%d BlockInputInMenu=%d MenuKey=%s(0x%02X) FpsKey=%s(0x%02X) Theme=%s (ini=%s)\n",
            g_cfgFrameGenMultiplier, (int)g_cfgAutoVrrCap, (int)g_cfgForceSync, g_cfgTargetBaseFps, (int)g_cfgEnablePacingStats, (int)g_cfgDebugPacingLines,
            (int)g_cfgForceRdna2, g_cfgIntelXmx, (int)g_cfgForceVulkanXmx, (int)g_cfgRdna2Int8, (int)g_cfgNeuralScale, (int)g_cfgAllowAbove4K, (int)g_cfgDisableLog, (int)g_cfgGpuTimestamps, (int)g_cfgTelemetry, (int)g_cfgBlockInputInMenu,
            mfg::getMenuKeyLabel(), (unsigned)mfg::getMenuKeyVk(), mfg::getFpsKeyLabel(), (unsigned)mfg::getFpsKeyVk(), mfg::overlayThemeIniName(initOverlayCfg.overlayTheme), iniPath.c_str());

        // In Monolithic mode, bind the game's original monolithic DLL for Upscaler & non-FG effects:
        // - Zero-Touch mode (version/dxgi/d3d12.dll): original AMD-signed amd_fidelityfx_dx12.dll is 100% untouched!
        // - Legacy monolithic mode (amd_fidelityfx_dx12.dll): load backed-up amd_fidelityfx_dx12.dll.old.
        if (g_monolithicMode) {
            if (g_zeroTouchMode) {
                if (!g_hostDll) {
                    HMODULE hUntouched = zero_touch::getHostMod();
                    if (!hUntouched) hUntouched = GetModuleHandleW(L"amd_fidelityfx_dx12.dll");
                    if (hUntouched && hUntouched != g_selfMod) {
                        onZeroTouchHostDiscovered(hUntouched, zero_touch::getRealGetProcAddress());
                    }
                }
                logMsg("[RDNA-MLFG] Zero-Touch Monolithic host: Loaded 'amd_fidelityfx_dx12.dll' -> %p (proxy=%s, exports=%d, chained=%d, k32GpaHook=%d, iatMods=%u, iatSlots=%u, gpa=%u, k32Gpa=%u)\n",
                    g_hostDll,
                    zero_touch::proxyKindName(zero_touch::getActiveKind()),
                    (g_hostCreateContext && g_hostDestroyContext && g_hostConfigure && g_hostQuery && g_hostDispatch) ? 1 : 0,
                    zero_touch::isChainedModUsed() ? 1 : 0,
                    zero_touch::isK32GpaHookActive() ? 1 : 0,
                    zero_touch::g_zt.iatModulesPatched.load(std::memory_order_relaxed),
                    zero_touch::g_zt.iatSlotsPatched.load(std::memory_order_relaxed),
                    zero_touch::g_zt.gpaIntercepts.load(std::memory_order_relaxed),
                    zero_touch::g_zt.k32GpaIntercepts.load(std::memory_order_relaxed));
            } else {
                const char* kHostNames[] = {
                    "amd_fidelityfx_dx12.dll.old",
                    "amd_fidelityfx_dx12_orig.dll"
                };
                for (const char* hname : kHostNames) {
                    std::string hostPath = dir + hname;
                    HMODULE hHost = LoadLibraryA(hostPath.c_str());
                    if (hHost) {
                        g_hostDll            = hHost;
                        g_hostCreateContext  = (PFN_ffxCreateContext) GetProcAddress(hHost, "ffxCreateContext");
                        g_hostDestroyContext = (PFN_ffxDestroyContext)GetProcAddress(hHost, "ffxDestroyContext");
                        g_hostConfigure      = (PFN_ffxConfigure)     GetProcAddress(hHost, "ffxConfigure");
                        g_hostQuery          = (PFN_ffxQuery)         GetProcAddress(hHost, "ffxQuery");
                        g_hostDispatch       = (PFN_ffxDispatch)      GetProcAddress(hHost, "ffxDispatch");
                        logMsg("[RDNA-MLFG] Monolithic host DLL loaded '%s' -> %p (exports=%d)\n",
                            hname, g_hostDll,
                            (g_hostCreateContext && g_hostDestroyContext && g_hostConfigure && g_hostQuery && g_hostDispatch) ? 1 : 0);
                        break;
                    }
                }
                if (!g_hostDll) {
                    logMsg("[RDNA-MLFG] WARNING: Monolithic mode active but 'amd_fidelityfx_dx12.dll.old' not found in %s! Upscaler calls will fail unless original DLL is backed up as .dll.old.\n", dir.c_str());
                }
            }
        }

        // Locate official AMD FSR 4.0.2 Frame Generation core DLL:
        // 1) Local game dir (.dll.old / _orig.dll / fsr402_core.dll)
        // 2) Global shared cache (%LOCALAPPDATA%\RDNA3-MLFG\fsr402_core.dll) -> works even if game shipped with FSR 4.0.1 / 3.1.x or single amd_fidelityfx_dx12.dll!
        std::vector<std::string> coreCandidates;
        coreCandidates.push_back(dir + "amd_fidelityfx_framegeneration_dx12.dll.old");
        coreCandidates.push_back(dir + "amd_fidelityfx_framegeneration_dx12_orig.dll");
        coreCandidates.push_back(dir + "fsr402_core.dll");
        if (!g_localDir.empty()) {
            coreCandidates.push_back(g_localDir + "\\fsr402_core.dll");
            coreCandidates.push_back(g_localDir + "\\amd_fidelityfx_framegeneration_dx12.dll.old");
        }

        HMODULE fallbackOrig = nullptr;
        std::string fallbackName;
        for (const std::string& origPath : coreCandidates) {
            HMODULE extOrig = LoadLibraryA(origPath.c_str());
            if (!extOrig) continue;
            char shaHex[65] = {};
            if (computeFileSha256Hex(origPath, shaHex)) {
                bool hashMatch = (_stricmp(shaHex, kExpectedOrigSha256) == 0);
                logMsg("[RDNA-MLFG] Candidate '%s' SHA-256: %s (%s)\n",
                    origPath.c_str(), shaHex, hashMatch ? "VERIFIED Official AMD FSR 4.0.2" : "UNVERIFIED hash - checking gate bytes");
            }
            size_t imgSz = getModuleImageSize(extOrig);
            bool is402 = false;
            if (imgSz > 0x1060C0) {
                const uint8_t* gateChk = (const uint8_t*)extOrig + 0x1060B0;
                const uint8_t exp402[6] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55};
                const uint8_t patched402[6] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
                is402 = (memcmp(gateChk, exp402, 6) == 0 || memcmp(gateChk, patched402, 6) == 0);
            }
            if (is402) {
                g_origDll = extOrig;
                g_isFsr402Core = true;
                logMsg("[RDNA-MLFG] Using official FSR 4.0.2 core '%s' -> %p\n", origPath.c_str(), g_origDll);
                break;
            } else {
                logMsg("[RDNA-MLFG] NOTE: '%s' is NOT AMD FSR 4.0.2 (imgSz=0x%zX, likely FSR 4.0.1/3.1.x) — continuing search for FSR 4.0.2 core...\n", origPath.c_str(), imgSz);
                if (!fallbackOrig && GetProcAddress(extOrig, "ffxCreateContext")) {
                    fallbackOrig = extOrig;
                    fallbackName = origPath;
                } else {
                    FreeLibrary(extOrig);
                }
            }
        }
        if (!g_origDll && fallbackOrig) {
            g_origDll = fallbackOrig;
            g_isFsr402Core = false;
            logMsg("[RDNA-MLFG] SAFE PASSTHROUGH MODE: No FSR 4.0.2 core found; forwarding FG to '%s'. Run setup_shaders.bat once with official AMD FSR 4.0.2 (4.0.2.4555) to cache fsr402_core.dll globally!\n", fallbackName.c_str());
        } else if (fallbackOrig) {
            FreeLibrary(fallbackOrig);
        }
        if (!g_origDll && g_monolithicMode && g_hostDll) {
            g_origDll = g_hostDll;
            g_isFsr402Core = false;
            logMsg("[RDNA-MLFG] SAFE PASSTHROUGH MODE (Monolithic): No FSR 4.0.2 core found; forwarding ALL calls to '%s'. Run setup_shaders.bat once with FSR 4.0.2 to enable MLFG + MFG!\n", "amd_fidelityfx_dx12.dll.old");
        }
        if (!g_origDll) {
            logMsg("[RDNA-MLFG] ERROR: Missing official AMD FSR 4.0.2 core DLL!\n");
            logMsg("[RDNA-MLFG] Run setup_shaders.bat once with official AMD FSR 4.0.2 (4.0.2.4555) to cache it in %%LOCALAPPDATA%%\\RDNA3-MLFG\\fsr402_core.dll, or place it as 'fsr402_core.dll' / '.dll.old' in: %s\n", dir.c_str());
            return;
        }

        if (g_isFsr402Core) {
            // Verify signature and unlock 4.0.2 hardware gate (RVA 0x1060B0)
            uint8_t* gate = (uint8_t*)g_origDll + 0x1060B0;
            const uint8_t expected[6] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55};
            if (memcmp(gate, expected, 6) == 0) {
                DWORD oldP = 0;
                if (VirtualProtect(gate, 16, PAGE_EXECUTE_READWRITE, &oldP)) {
                    const uint8_t patch[6] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}; // mov eax, 1; ret
                    memcpy(gate, patch, 6);
                    VirtualProtect(gate, 16, oldP, &oldP);
                    FlushInstructionCache(GetCurrentProcess(), gate, 16);
                    logMsg("[RDNA-MLFG] Patched MLFG 4.0.2 RDNA4 gate at RVA 0x1060B0 -> OK\n");
                }
            } else {
                logMsg("[RDNA-MLFG] WARNING: Unexpected bytes at RVA 0x1060B0: %02X %02X %02X %02X %02X %02X\n",
                    gate[0], gate[1], gate[2], gate[3], gate[4], gate[5]);
            }

            // Also unlock Windows 10 build check in FSR 4.0.2 IsSupported (RVA 0xF3051: cmp build, 22000; jb +4)
            uint8_t* win11Gate = (uint8_t*)g_origDll + 0xF3051;
            const uint8_t expWin11[10] = {0x81, 0x7C, 0x24, 0x3C, 0xEC, 0x55, 0x00, 0x00, 0x72, 0x04};
            if (memcmp(win11Gate, expWin11, 10) == 0) {
                DWORD oldP = 0;
                if (VirtualProtect(win11Gate + 8, 4, PAGE_EXECUTE_READWRITE, &oldP)) {
                    win11Gate[8] = 0x90; // nop
                    win11Gate[9] = 0x90; // nop
                    VirtualProtect(win11Gate + 8, 4, oldP, &oldP);
                    FlushInstructionCache(GetCurrentProcess(), win11Gate + 8, 4);
                    logMsg("[RDNA-MLFG] Patched MLFG 4.0.2 Win11-only gate at RVA 0xF3059 -> OK (Win10 unlocked)\n");
                }
            }

            // Install uniform 1/N pacer & zero-stall instant reset hook in AMD ML Interpolation Thread (5/5 copies)
            mfg::installAmdPacerHook(g_origDll);

            // Install persistent IDXGIFactory2::CreateSwapChainForHwnd hook for standalone-dispatch hosts
            // (e.g. LarpCity GTA 6 `larp.exe`) that do not create an AMD FfxFrameGenerationSwapChain.
            if (!g_zeroTouchMode) {
                mfg::installDirectDxgiFactoryHook();
            }
        }

        g_origCreateContext  = (PFN_ffxCreateContext) GetProcAddress(g_origDll, "ffxCreateContext");
        g_origDestroyContext = (PFN_ffxDestroyContext)GetProcAddress(g_origDll, "ffxDestroyContext");
        g_origConfigure      = (PFN_ffxConfigure)     GetProcAddress(g_origDll, "ffxConfigure");
        g_origQuery          = (PFN_ffxQuery)         GetProcAddress(g_origDll, "ffxQuery");
        g_origDispatch       = (PFN_ffxDispatch)      GetProcAddress(g_origDll, "ffxDispatch");
        logMsg("[RDNA-MLFG] Loaded original DLL=%p, all 5 exports resolved=%d\n",
            g_origDll, (g_origCreateContext && g_origDestroyContext && g_origConfigure && g_origQuery && g_origDispatch) ? 1 : 0);
    });
}

// Active hook state protected by mutex during ffxCreateContext / first ffxDispatch
static std::mutex g_hookMtx;
static thread_local bool g_inCreateContext = false;

static ID3D12Resource* g_lastScratchRes = nullptr;
static ID3D12Resource* g_lastInitDefRes = nullptr;
static ID3D12Resource* g_lastInitUpRes  = nullptr;
static int g_replacedPsoCount = 0;
static int g_fsr31PsoIdx = 0;

static bool loadExternalShaderPack(
    const char* fileName, uint32_t expectedMagic, const char* label,
    std::vector<uint8_t>& outBuf, std::unordered_map<int, ShaderSlice>& outMap)
{
    std::vector<std::string> candidates;
    if (!g_localDir.empty()) candidates.push_back(g_localDir + "\\" + fileName);
    if (!g_dllDir.empty())   candidates.push_back(g_dllDir + fileName);

    struct ValidCandidate {
        std::string          path;
        std::vector<uint8_t> bytes;
        uint64_t             writeTime = 0;
        bool                 isLocal = false;
    };
    ValidCandidate best{};
    std::string skippedOlderPath;
    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        const auto& p = candidates[ci];
        FILE* f = fopen(p.c_str(), "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> tmp;
        bool ok = false;
        if (sz >= (long)sizeof(ShaderPackHeader)) {
            tmp.resize((size_t)sz);
            if (fread(tmp.data(), 1, (size_t)sz, f) == (size_t)sz) {
                ShaderPackHeader th{};
                memcpy(&th, tmp.data(), sizeof(th));
                ok = (th.magic == expectedMagic && sizeof(th) + th.compSize <= tmp.size() && th.rawSize > 0);
            }
        }
        fclose(f);
        if (!ok) continue;

        uint64_t wt = 0;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &fad)) {
            wt = (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | uint64_t(fad.ftLastWriteTime.dwLowDateTime);
        }
        const bool isLocal = (!g_localDir.empty() && ci == 0);
        if (best.path.empty() || wt > best.writeTime) {
            if (!best.path.empty()) skippedOlderPath = best.path;
            best.path = p;
            best.bytes = std::move(tmp);
            best.writeTime = wt;
            best.isLocal = isLocal;
        } else {
            skippedOlderPath = p;
        }
    }
    std::vector<uint8_t> fileBytes = std::move(best.bytes);
    std::string foundPath = std::move(best.path);
    if (!skippedOlderPath.empty() && !foundPath.empty()) {
        logMsg("[RDNA-MLFG] NOTE: Skipping older %s '%s' -> using newer '%s'\n",
            label, skippedOlderPath.c_str(), foundPath.c_str());
    }
    if (foundPath.empty()) {
        logMsg("[RDNA-MLFG] ERROR: Local shader pack '%s' not found! Run setup_shaders.bat once on your PC to generate it from your official AMD FSR 4.0.2 DLL.\n", fileName);
        return false;
    }

    ShaderPackHeader hdr{};
    memcpy(&hdr, fileBytes.data(), sizeof(hdr));
    if (hdr.magic != expectedMagic || sizeof(hdr) + hdr.compSize > fileBytes.size() || hdr.rawSize == 0) {
        logMsg("[RDNA-MLFG] ERROR: Outdated or corrupt %s header in %s (magic=0x%08X, expected=0x%08X) - re-run setup_shaders.bat\n", label, foundPath.c_str(), hdr.magic, expectedMagic);
        return false;
    }

    const uint64_t hdrTableBytes = (uint64_t)hdr.count * sizeof(ShaderPackEntry);
    if (hdrTableBytes > hdr.rawSize) {
        logMsg("[RDNA-MLFG] ERROR: Corrupt %s (entry table %llu > rawSize %u)\n", label, (unsigned long long)hdrTableBytes, hdr.rawSize);
        return false;
    }
    const uint64_t payloadSize = (uint64_t)hdr.rawSize - hdrTableBytes;

    auto validateEntries = [&](const std::vector<uint8_t>& buf) -> bool {
        if (buf.size() != hdr.rawSize) return false;
        const ShaderPackEntry* ents = (const ShaderPackEntry*)buf.data();
        for (uint32_t i = 0; i < hdr.count; i++) {
            if (ents[i].size == 0 || (uint64_t)ents[i].offset + (uint64_t)ents[i].size > payloadSize) {
                return false;
            }
        }
        return true;
    };

    const char* codecName = "RAW";
    outBuf.resize(hdr.rawSize);
    if (hdr.compSize == hdr.rawSize) {
        // Uncompressed pack (works identically on Windows and Wine/Proton with zero ntdll dependency)
        memcpy(outBuf.data(), fileBytes.data() + sizeof(hdr), hdr.rawSize);
        if (!validateEntries(outBuf)) {
            logMsg("[RDNA-MLFG] ERROR: Corrupt uncompressed %s in %s\n", label, foundPath.c_str());
            outBuf.clear();
            return false;
        }
    } else {
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        if (!ntdll) { logMsg("[RDNA-MLFG] ERROR: ntdll.dll unavailable\n"); outBuf.clear(); return false; }
        auto pWork = (PFN_RtlGetCompressionWorkSpaceSize)GetProcAddress(ntdll, "RtlGetCompressionWorkSpaceSize");
        auto pDec  = (PFN_RtlDecompressBufferEx)GetProcAddress(ntdll, "RtlDecompressBufferEx");
        if (!pWork || !pDec) { logMsg("[RDNA-MLFG] ERROR: ntdll decompression unavailable\n"); outBuf.clear(); return false; }

        struct CodecCand { uint16_t fmt; const char* name; };
        const CodecCand cands[2] = {
            { FMT_LZNT1_DECOMP,       "LZNT1" },
            { FMT_XPRESS_HUFF_DECOMP, "XPRESS_HUFF" }
        };
        bool decompOk = false;
        LONG lastSt = 0;
        for (const auto& c : cands) {
            ULONG wsComp = 0, wsFrag = 0;
            LONG wsSt = pWork(c.fmt, &wsComp, &wsFrag);
            if (wsSt != 0) {
                lastSt = wsSt;
                continue;
            }
            std::vector<uint8_t> ws(wsFrag > 0 ? wsFrag : 1u);
            ULONG outSz = 0;
            LONG st = pDec(c.fmt, outBuf.data(), hdr.rawSize,
                           (PUCHAR)(fileBytes.data() + sizeof(hdr)), hdr.compSize, &outSz, ws.data());
            if (st == 0 && outSz == hdr.rawSize && validateEntries(outBuf)) {
                codecName = c.name;
                decompOk = true;
                break;
            }
            lastSt = st;
        }
        if (!decompOk) {
            logMsg("[RDNA-MLFG] ERROR: Failed to decompress %s (tried LZNT1 & XPRESS_HUFF, lastSt=0x%08lX) - re-run setup_shaders.bat\n",
                label, lastSt);
            outBuf.clear();
            return false;
        }
    }

    const ShaderPackEntry* ents = (const ShaderPackEntry*)outBuf.data();
    const uint8_t* payload = outBuf.data() + hdrTableBytes;
    for (uint32_t i = 0; i < hdr.count; i++) {
        outMap[(int)ents[i].passId] = { payload + ents[i].offset, (size_t)ents[i].size };
    }
    logMsg("[RDNA-MLFG] Loaded %s from '%s' [%s]: %u shaders (%u B -> %u B)\n",
        label, foundPath.c_str(), codecName, hdr.count, hdr.compSize, hdr.rawSize);
    return true;
}

static std::mutex g_packMtx;

static bool loadR3IslandPack() {
    std::lock_guard<std::mutex> lk(g_packMtx);
    if (g_r3IslandLoaded) return !g_r3IslandShaders.empty();
    g_r3IslandLoaded = true;
    return loadExternalShaderPack("rdna3_island.bin", 0x53493352u, "RDNA3 FP16 island pack", g_r3IslandDecompBuf, g_r3IslandShaders);
}

static bool loadR2ShaderPack() {
    std::lock_guard<std::mutex> lk(g_packMtx);
    if (g_r2Loaded) return !g_r2Shaders.empty();
    g_r2Loaded = true;
    return loadExternalShaderPack("rdna2_shaders.bin", 0x48533252u, "RDNA2 Pure-SM6.6 shader pack", g_r2DecompBuf, g_r2Shaders);
}

static bool loadIntelXmxShaderPack() {
    std::lock_guard<std::mutex> lk(g_packMtx);
    if (g_intelXmxLoaded) return !g_intelXmxShaders.empty();
    g_intelXmxLoaded = true;
    std::unordered_map<int, ShaderSlice> tmpMap;
    if (!loadExternalShaderPack("intel_xmx_shaders.bin", intel_xmx::PACK_MAGIC_IXMX, "Intel Arc XMX SPIR-V pack", g_intelXmxDecompBuf, tmpMap)) {
        return false;
    }
    g_intelXmxShaders.clear();
    for (const auto& kv : tmpMap) {
        g_intelXmxShaders[(uint32_t)kv.first] = { kv.second.data, kv.second.size };
    }
    return !g_intelXmxShaders.empty();
}

static bool loadR2Int8ShaderPack(int mode) {
    std::lock_guard<std::mutex> lk(g_packMtx);
    const int packMode = (mode >= 2) ? 2 : mode; // mode 2 (BALANCED) and mode 3 (FAST) share the Hybrid INT8 pack!
    if (packMode == 2) {
        if (g_r2Int8HybLoaded) return !g_r2Int8HybShaders.empty();
        g_r2Int8HybLoaded = true;
        return loadExternalShaderPack("rdna2_int8_static_shaders.bin", 0x33533252u, "RDNA2 INT8-HYBRID shader pack (BALANCED/FAST)", g_r2Int8HybDecompBuf, g_r2Int8HybShaders);
    }
    if (packMode == 1) {
        if (g_r2Int8DynLoaded) return !g_r2Int8DynShaders.empty();
        g_r2Int8DynLoaded = true;
        return loadExternalShaderPack("rdna2_int8_shaders.bin", 0x39493252u, "RDNA2 INT8-DYN shader pack (QUALITY)", g_r2Int8DynDecompBuf, g_r2Int8DynShaders);
    }
    return false;
}

static bool ensureR2PackBySet(int shaderSet) {
    if (shaderSet == 0) return loadR2ShaderPack();
    if (shaderSet == 1) return loadR2Int8ShaderPack(1);
    if (shaderSet == 2) return loadR2Int8ShaderPack(2);
    return false;
}

static bool lookupR2ShaderBySet(int shaderSet, int passId, const uint8_t*& outData, size_t& outSize) {
    std::lock_guard<std::mutex> lk(g_packMtx);
    const auto& m = (shaderSet == 0) ? g_r2Shaders
                  : ((shaderSet == 1) ? g_r2Int8DynShaders : g_r2Int8HybShaders);
    auto it = m.find(passId);
    if (it == m.end() || !it->second.data || it->second.size == 0) return false;
    outData = it->second.data;
    outSize = it->second.size;
    return true;
}

static bool quantizeR2ArenaCallback(
    ID3D12Resource* initUp, bool isStatic, uint8_t* dstArena, size_t dstSize,
    uint32_t& outBaseOff, uint32_t& outCopyBytes)
{
    if (!initUp || !dstArena) return false;
    LARGE_INTEGER q0{}, q1{};
    QueryPerformanceCounter(&q0);
    // Fast path: if already cached in RAM, never even Map() initUp!
    bool ok = rdna2_int8::quantizeAllWeightsToArena(nullptr, isStatic, dstArena, dstSize, outBaseOff, outCopyBytes);
    if (!ok) {
        uint8_t* ptr = nullptr;
        if (FAILED(initUp->Map(0, nullptr, (void**)&ptr)) || !ptr) return false;
        ok = rdna2_int8::quantizeAllWeightsToArena(ptr, isStatic, dstArena, dstSize, outBaseOff, outCopyBytes);
        D3D12_RANGE writtenNone{0, 0};
        initUp->Unmap(0, &writtenNone);
    }
    QueryPerformanceCounter(&q1);
    double qMs = (g_qpcFreq.QuadPart > 0) ? (1000.0 * double(q1.QuadPart - q0.QuadPart) / double(g_qpcFreq.QuadPart)) : 0.0;
    logMsg("[RDNA-MLFG] Hot-swap quantized RDNA2 INT8-%s arena (%u B) in %.2f ms (ok=%d)\n",
        isStatic ? "HYBRID" : "DYN", outCopyBytes, qMs, ok ? 1 : 0);
    return ok;
}

struct ContextState {
    ID3D12Resource* initDef = nullptr;
    ID3D12Resource* initUp  = nullptr;
    bool fp16TailUploaded   = false;
    int  dispatchTries      = 0;
};
static std::unordered_map<ffxContext, ContextState> g_contexts;
static std::atomic<int> g_pendingTailUploads{0};

// Original ID3D12Device vtable function pointers
static HRESULT (STDMETHODCALLTYPE *g_origCreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) = nullptr;
static void    (STDMETHODCALLTYPE *g_origCreateSRV)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) = nullptr;
static void    (STDMETHODCALLTYPE *g_origCreateUAV)(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) = nullptr;
static HRESULT (STDMETHODCALLTYPE *g_origCreateCommittedResource)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) = nullptr;

static int findMlfi4kPass(const void* bc, size_t len, bool* outIs8k = nullptr) {
    if (!bc || len < 32) return -1;
    const char* p = (const char*)bc;
    auto parseNum = [&](size_t off) -> int {
        if (off >= len || p[off] < '0' || p[off] > '9') return -1;
        int v = 0;
        for (size_t k = off; k < len && k < off + 6 && p[k] >= '0' && p[k] <= '9'; k++) {
            v = v * 10 + (p[k] - '0');
        }
        return v;
    };
    for (size_t i = 0; i + 13 <= len; i++) {
        if (memcmp(p + i, "mlfi_4k_pass", 12) == 0) {
            int n = parseNum(i + 12);
            if (n >= 0) return n;
        }
        if (outIs8k && memcmp(p + i, "mlfi_8k_pass", 12) == 0) {
            int n = parseNum(i + 12);
            if (n >= 0) { *outIs8k = true; return n; }
        }
    }
    return -1;
}

static HRESULT STDMETHODCALLTYPE hook_CreateComputePSO(ID3D12Device* dev, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID riid, void** pp) {
    if (g_inCreateContext && desc && desc->CS.pShaderBytecode) {
        if (g_gpuPath == GpuPath::FSR31_MFG) {
            HRESULT hr = g_origCreateComputePSO(dev, desc, riid, pp);
            if (SUCCEEDED(hr) && pp && *pp) {
                const int idx = g_fsr31PsoIdx++;
                // AMD FSR 3.1.6 fixed pass enum order: 0..6 OpticalFlow, 7..17 FrameInterpolation
                // (13 = INTERPOLATION, 14 = INPAINTING_PYRAMID, 15 = INPAINTING)
                if (idx == 13) {
                    mfg::onFsr31PsoCreated(dev, (ID3D12PipelineState*)(*pp), /*isInpainting=*/false);
                } else if (idx == 15) {
                    mfg::onFsr31PsoCreated(dev, (ID3D12PipelineState*)(*pp), /*isInpainting=*/true);
                }
            }
            return hr;
        }
        bool is8k = false;
        int pn = findMlfi4kPass(desc->CS.pShaderBytecode, desc->CS.BytecodeLength, &is8k);
        if (g_gpuPath == GpuPath::RDNA4_NATIVE) {
            // RDNA 4 Native FP8 path: run 100% unmodified AMD shaders; clone pass190 (4K & 8K) for 3x-6x/DFG MFG!
            HRESULT hr = g_origCreateComputePSO(dev, desc, riid, pp);
            if (SUCCEEDED(hr) && pn == 190 && pp && *pp) {
                mfg::onPass190Created(dev, desc, (ID3D12PipelineState*)(*pp), g_origCreateComputePSO, is8k);
            }
            return hr;
        }
        if (is8k) {
            static int s_8kWarn = 0;
            if (s_8kWarn < 3) {
                s_8kWarn++;
                logMsg("[RDNA-MLFG] WARNING: Unpatched mlfi_8k_pass%d shader encountered (>4K not supported on RDNA 3 FP16 path)\n", pn);
            }
            return g_origCreateComputePSO(dev, desc, riid, pp);
        }
        const bool useScaleAwareIO = (g_gpuPath == GpuPath::RDNA2_SWM) || (g_gpuPath == GpuPath::RDNA3_FP16) || (g_gpuPath == GpuPath::INTEL_XMX) || g_neuralScaleActive;
        if (g_gpuPath == GpuPath::INTEL_XMX) {
            // Intel Arc XMX path: non-island WMMA passes use pure lossless SM 6.6 (ZERO AmdExt);
            // closed FP8 island passes (156..186) are also registered so findMlfgPassId() routes them
            // to the Vulkan VK_KHR_cooperative_matrix bridge (and serves as zero-crash SM 6.6 fallback).
            auto it = g_r2Shaders.find(pn);
            if (it != g_r2Shaders.end()) {
                D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
                mod.CS.pShaderBytecode = it->second.data;
                mod.CS.BytecodeLength  = it->second.size;
                HRESULT hr = g_origCreateComputePSO(dev, &mod, riid, pp);
                g_replacedPsoCount++;
                if (SUCCEEDED(hr) && pp && *pp && pn >= 0 && pn <= 190) {
                    mfg::registerMlfgPassPso(pn, (ID3D12PipelineState*)(*pp));
                } else if (FAILED(hr)) {
                    logMsg("[RDNA-MLFG] ERROR: Intel-XMX SM6.6 PSO mlfi_4k_pass%d FAILED hr=0x%08lX\n", pn, hr);
                }
                return hr;
            }
        } else if (g_gpuPath == GpuPath::RDNA2_SWM) {
            const auto& r2Map = (g_rdna2Int8Active == 0) ? g_r2Shaders
                              : ((g_rdna2Int8Active == 1) ? g_r2Int8DynShaders : g_r2Int8HybShaders);
            auto it = r2Map.find(pn);
            if (it != r2Map.end()) {
                D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
                mod.CS.pShaderBytecode = it->second.data;
                mod.CS.BytecodeLength  = it->second.size;
                HRESULT hr = g_origCreateComputePSO(dev, &mod, riid, pp);
                g_replacedPsoCount++;
                if (SUCCEEDED(hr) && pp && *pp && pn >= 0 && pn <= 190) {
                    mfg::registerMlfgPassPso(pn, (ID3D12PipelineState*)(*pp));
                    mfg::registerHotSwapPassMeta(pn, desc, (ID3D12PipelineState*)(*pp));
                } else if (FAILED(hr)) {
                    logMsg("[RDNA-MLFG] ERROR: RDNA2%s PSO mlfi_4k_pass%d FAILED hr=0x%08lX\n",
                        g_rdna2Int8Active ? "-INT8" : "", pn, hr);
                }
                return hr;
            }
        } else {
            for (const auto& opt : k_r3opt_shaders) {
                if (opt.passId == pn) {
                    D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
                    mod.CS.pShaderBytecode = opt.data;
                    mod.CS.BytecodeLength  = opt.size;
                    HRESULT hr = g_origCreateComputePSO(dev, &mod, riid, pp);
                    g_replacedPsoCount++;
                    if (SUCCEEDED(hr) && pp && *pp && useScaleAwareIO && pn >= 0 && pn <= 190) {
                        mfg::registerMlfgPassPso(pn, (ID3D12PipelineState*)(*pp));
                    } else if (FAILED(hr)) {
                        logMsg("[RDNA-MLFG] ERROR: R3Opt PSO mlfi_4k_pass%d FAILED hr=0x%08lX\n", pn, hr);
                    }
                    return hr;
                }
            }
            if (pn >= 156 && pn <= 186) {
                auto it = g_r3IslandShaders.find(pn);
                if (it != g_r3IslandShaders.end()) {
                    D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
                    mod.CS.pShaderBytecode = it->second.data;
                    mod.CS.BytecodeLength  = it->second.size;
                    HRESULT hr = g_origCreateComputePSO(dev, &mod, riid, pp);
                    g_replacedPsoCount++;
                    if (SUCCEEDED(hr) && pp && *pp && useScaleAwareIO && pn >= 0 && pn <= 190) {
                        mfg::registerMlfgPassPso(pn, (ID3D12PipelineState*)(*pp));
                    } else if (FAILED(hr)) {
                        logMsg("[RDNA-MLFG] ERROR: Replacement PSO mlfi_4k_pass%d FAILED hr=0x%08lX\n", pn, hr);
                    }
                    return hr;
                }
            }
        }
        // On RDNA 3 (4K path), use our HUD-less-safe + alpha=1.0 (Bug C8/H7 fixed) pass190_t50 for 2x/4x/6x too (bit-exact SDR/HDR10 PQ);
        // keep 100% stock AMD pass0/pass152/pass190 on RDNA 2 100% profiles and pre-register scale-aware sidecars for live hot-swap!
        HRESULT hr = E_FAIL;
        if (pn == 190 && (g_gpuPath == GpuPath::RDNA3_FP16 || g_gpuPath == GpuPath::INTEL_XMX)) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC opt190 = *desc;
            opt190.CachedPSO.pCachedBlob = nullptr;
            opt190.CachedPSO.CachedBlobSizeInBytes = 0;
            opt190.CS.pShaderBytecode = k_mfg_pass190_t50_clean;
            opt190.CS.BytecodeLength  = sizeof(k_mfg_pass190_t50_clean);
            hr = g_origCreateComputePSO(dev, &opt190, riid, pp);
        }
        if (FAILED(hr)) {
            hr = g_origCreateComputePSO(dev, desc, riid, pp);
        }
        if (SUCCEEDED(hr) && pp && *pp) {
            if (pn == 190) {
                mfg::onPass190Created(dev, desc, (ID3D12PipelineState*)(*pp), g_origCreateComputePSO, false);
                if (useScaleAwareIO) mfg::registerScaledIoPso(dev, 190, desc, g_origCreateComputePSO);
            } else if (useScaleAwareIO && pn >= 0 && pn <= 190) {
                mfg::registerMlfgPassPso(pn, (ID3D12PipelineState*)(*pp));
                if (pn == 0 || pn == 152) {
                    mfg::registerScaledIoPso(dev, pn, desc, g_origCreateComputePSO);
                }
                if (g_gpuPath == GpuPath::RDNA2_SWM) {
                    mfg::registerHotSwapPassMeta(pn, desc, (ID3D12PipelineState*)(*pp));
                }
            }
        } else if (FAILED(hr)) {
            logMsg("[RDNA-MLFG] ERROR: Unreplaced PSO pass=%d (len=%zu) FAILED hr=0x%08lX\n",
                pn, desc->CS.BytecodeLength, hr);
        }
        return hr;
    }
    return g_origCreateComputePSO(dev, desc, riid, pp);
}

static HRESULT STDMETHODCALLTYPE hook_CreateCommittedResource(
    ID3D12Device* dev, const D3D12_HEAP_PROPERTIES* hp, D3D12_HEAP_FLAGS fl,
    const D3D12_RESOURCE_DESC* rd, D3D12_RESOURCE_STATES st,
    const D3D12_CLEAR_VALUE* cv, REFIID riid, void** pp)
{
    if (g_inCreateContext && rd && hp && rd->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        const bool needShared = (g_gpuPath == GpuPath::INTEL_XMX);
        if (rd->Width == ORIG_SCRATCH_SIZE && hp->Type == D3D12_HEAP_TYPE_DEFAULT) {
            D3D12_RESOURCE_DESC mod = *rd;
            mod.Width = NEW_SCRATCH_SIZE;
            D3D12_HEAP_FLAGS modFl = needShared ? (fl | D3D12_HEAP_FLAG_SHARED) : fl;
            D3D12_RESOURCE_STATES modSt = needShared ? D3D12_RESOURCE_STATE_COMMON : st;
            HRESULT hr = g_origCreateCommittedResource(dev, hp, modFl, &mod, modSt, cv, riid, pp);
            if (SUCCEEDED(hr) && pp && *pp) {
                g_lastScratchRes = (ID3D12Resource*)(*pp);
                logMsg("[RDNA-MLFG] Expanded ScratchBuffer %p: %llu -> %llu B%s\n",
                    g_lastScratchRes, (unsigned long long)ORIG_SCRATCH_SIZE, (unsigned long long)NEW_SCRATCH_SIZE,
                    needShared ? " [DX12-SHARED]" : "");
            }
            return hr;
        }
        if (rd->Width == ORIG_INIT_SIZE) {
            const uint64_t targetInitSize = activeInitSize();
            D3D12_RESOURCE_DESC mod = *rd;
            mod.Width = targetInitSize;
            const bool shareInitDef = needShared && (hp->Type == D3D12_HEAP_TYPE_DEFAULT);
            D3D12_HEAP_FLAGS modFl = shareInitDef ? (fl | D3D12_HEAP_FLAG_SHARED) : fl;
            D3D12_RESOURCE_STATES modSt = shareInitDef ? D3D12_RESOURCE_STATE_COMMON : st;
            HRESULT hr = g_origCreateCommittedResource(dev, hp, modFl, &mod, modSt, cv, riid, pp);
            if (SUCCEEDED(hr) && pp && *pp) {
                if (hp->Type == D3D12_HEAP_TYPE_DEFAULT) {
                    g_lastInitDefRes = (ID3D12Resource*)(*pp);
                    logMsg("[RDNA-MLFG] Expanded InitializerBuffer DEFAULT %p: %llu -> %llu B%s\n",
                        g_lastInitDefRes, (unsigned long long)ORIG_INIT_SIZE, (unsigned long long)targetInitSize,
                        shareInitDef ? " [DX12-SHARED]" : "");
                } else if (hp->Type == D3D12_HEAP_TYPE_UPLOAD) {
                    g_lastInitUpRes = (ID3D12Resource*)(*pp);
                    logMsg("[RDNA-MLFG] Expanded InitializerBuffer UPLOAD  %p: %llu -> %llu B\n",
                        g_lastInitUpRes, (unsigned long long)ORIG_INIT_SIZE, (unsigned long long)targetInitSize);
                }
            }
            return hr;
        }
    }
    return g_origCreateCommittedResource(dev, hp, fl, rd, st, cv, riid, pp);
}

static void STDMETHODCALLTYPE hook_CreateSRV(
    ID3D12Device* dev, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    if (g_inCreateContext && res && desc && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
        if (res == g_lastScratchRes && desc->Buffer.NumElements == (UINT)(ORIG_SCRATCH_SIZE / 4)) {
            D3D12_SHADER_RESOURCE_VIEW_DESC mod = *desc;
            mod.Buffer.NumElements = (UINT)(NEW_SCRATCH_SIZE / 4);
            g_origCreateSRV(dev, res, &mod, h);
            return;
        }
        if (res == g_lastInitDefRes && desc->Buffer.NumElements == (UINT)(ORIG_INIT_SIZE / 4)) {
            D3D12_SHADER_RESOURCE_VIEW_DESC mod = *desc;
            mod.Buffer.NumElements = (UINT)(activeInitSize() / 4);
            g_origCreateSRV(dev, res, &mod, h);
            return;
        }
    }
    g_origCreateSRV(dev, res, desc, h);
}

static void STDMETHODCALLTYPE hook_CreateUAV(
    ID3D12Device* dev, ID3D12Resource* res, ID3D12Resource* cnt, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    if (g_inCreateContext && res && desc && desc->ViewDimension == D3D12_UAV_DIMENSION_BUFFER) {
        if (res == g_lastScratchRes && desc->Buffer.NumElements == (UINT)(ORIG_SCRATCH_SIZE / 4)) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC mod = *desc;
            mod.Buffer.NumElements = (UINT)(NEW_SCRATCH_SIZE / 4);
            g_origCreateUAV(dev, res, cnt, &mod, h);
            return;
        }
    }
    g_origCreateUAV(dev, res, cnt, desc, h);
}

// CommandList CopyBufferRegion hook for first-frame InitializerBuffer FP16 tail copy
static void (STDMETHODCALLTYPE *g_origCopyBufferRegion)(ID3D12GraphicsCommandList*, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) = nullptr;
static std::atomic<ID3D12GraphicsCommandList*> g_activeCopyCl{nullptr};
static ID3D12Resource* g_activeCopyDst = nullptr;
static ID3D12Resource* g_activeCopySrc = nullptr;
static bool g_didExpandCopy = false;

static void STDMETHODCALLTYPE hook_CopyBufferRegion(
    ID3D12GraphicsCommandList* cl, ID3D12Resource* dst, UINT64 dstOff, ID3D12Resource* src, UINT64 srcOff, UINT64 numBytes)
{
    if (cl == g_activeCopyCl.load(std::memory_order_acquire) &&
        dst == g_activeCopyDst && src == g_activeCopySrc && dstOff == 0 && srcOff == 0 && numBytes == ORIG_INIT_SIZE) {
        const uint64_t targetInitSize = activeInitSize();
        logMsg("[RDNA-MLFG] Expanded CopyBufferRegion InitializerBuffer: %llu -> %llu B\n",
            (unsigned long long)numBytes, (unsigned long long)targetInitSize);
        numBytes = targetInitSize;
        g_didExpandCopy = true;
    }
    g_origCopyBufferRegion(cl, dst, dstOff, src, srcOff, numBytes);
}

static bool isRdna4PciDevice(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x1002u) return false;
    // Navi 44 / Navi 48 (RDNA 4 RX 9000 series: RX 9060 / 9070 / 9070 XT)
    return (deviceId >= 0x7550u && deviceId <= 0x759Fu);
}

static bool isRdna3PciDevice(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x1002u) return false;
    // Navi 31/32/33 (RDNA 3 discrete RX 7000)
    if (deviceId >= 0x7440u && deviceId <= 0x749Fu) return true;
    // RDNA 3 / 3.5 APUs (Phoenix, Hawk Point, Strix Point, Strix Halo, Krackan)
    if (deviceId == 0x15BFu || deviceId == 0x15C8u || deviceId == 0x150Eu ||
        deviceId == 0x1586u || deviceId == 0x1681u || deviceId == 0x1114u ||
        deviceId == 0x1900u) return true;
    return false;
}

static bool isRdna2PciDevice(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x1002u) return false;
    // Navi 21/22/23/24 (RDNA 2 discrete RX 6000 series)
    if (deviceId >= 0x73A0u && deviceId <= 0x743Fu) return true;
    // RDNA 2 APUs (Van Gogh, Raphael, Mendocino)
    if (deviceId == 0x163Fu || deviceId == 0x164Du || deviceId == 0x164Eu || deviceId == 0x1506u) return true;
    return false;
}

static bool isRunningUnderWine() {
    HMODULE hNtdll = GetModuleHandleA("ntdll.dll");
    return (hNtdll && GetProcAddress(hNtdll, "wine_get_version") != nullptr);
}

static GpuPath resolveAmdProbePath(bool hasFp8Wmma, bool hasFp16Wmma,
                                   uint32_t vendorId, uint32_t deviceId,
                                   bool isWine, bool* outSpoofBlocked = nullptr) {
    if (outSpoofBlocked) *outSpoofBlocked = false;
    if (hasFp8Wmma) {
        // Guard against spoofed FP8 WMMA probe (e.g. OptiScaler Fsr4GpuSupport=1 on RDNA 3/2).
        // On Windows, known RDNA 3/3.5, RDNA 2, or non-AMD PCI IDs cannot execute native RDNA 4 FP8 WMMA.
        // Linux/Proton (Wine) is excluded so DXIL_SPIRV_CONFIG=wmma_rdna3_workaround keeps working,
        // and unknown future AMD PCI IDs (e.g. RDNA 5+) remain allowed.
        if (!isWine && vendorId != 0) {
            if (isRdna3PciDevice(vendorId, deviceId)) {
                if (outSpoofBlocked) *outSpoofBlocked = true;
                return GpuPath::RDNA3_FP16;
            }
            if (isRdna2PciDevice(vendorId, deviceId) || vendorId != 0x1002u) {
                if (outSpoofBlocked) *outSpoofBlocked = true;
                return GpuPath::RDNA2_SWM;
            }
        }
        return GpuPath::RDNA4_NATIVE;
    }
    if (hasFp16Wmma) return GpuPath::RDNA3_FP16;
    return GpuPath::RDNA2_SWM;
}

static std::string g_backendFallbackReason = "none";

static GpuPath detectGpuPath(ID3D12Device* dev, D3D_SHADER_MODEL highestSm = (D3D_SHADER_MODEL)0x66) {
    g_backendFallbackReason = "none";
    g_intelXmxProbe = {};
    g_isIntelAdapter = false;
    g_detectedVendorId = 0;
    g_detectedDeviceId = 0;

    if (dev) {
        LUID luid = dev->GetAdapterLuid();
        IDXGIFactory4* dxgiFac = nullptr;
        if (SUCCEEDED(zero_touch::dynCreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&dxgiFac)) && dxgiFac) {
            IDXGIAdapter1* adp = nullptr;
            if (SUCCEEDED(dxgiFac->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter1), (void**)&adp)) && adp) {
                DXGI_ADAPTER_DESC1 ad{};
                if (SUCCEEDED(adp->GetDesc1(&ad))) {
                    g_detectedVendorId = ad.VendorId;
                    g_detectedDeviceId = ad.DeviceId;
                    g_isIntelAdapter   = intel_xmx::isIntelVendor(ad.VendorId);
                }
                adp->Release();
            }
            dxgiFac->Release();
        }
    }

    if (g_cfgForceFsr31Mfg) {
        g_backendFallbackReason = "ForceFsr31Mfg=1 in rdna3_mlfg.ini";
        logMsg("[RDNA-MLFG] ForceFsr31Mfg enabled -> forcing universal FSR 3.1.6 MFG fallback (2x-6x + Adaptive, SM 6.0)\n");
        return GpuPath::FSR31_MFG;
    }
    if (highestSm != (D3D_SHADER_MODEL)0 && (unsigned)highestSm < 0x66u) {
        g_backendFallbackReason = "Device ShaderModel < SM 6.6 -> FSR 3.1 MFG";
        logMsg("[RDNA-MLFG] Device HighestSM=0x%X (< SM 6.6 required by MLFG 4.0.2) -> automatic FSR 3.1 MFG fallback (SM 6.0)\n",
               (unsigned)highestSm);
        return GpuPath::FSR31_MFG;
    }
    if (g_cfgForceRdna2) {
        g_backendFallbackReason = "ForceRDNA2=1 in rdna3_mlfg.ini";
        logMsg("[RDNA-MLFG] ForceRDNA2 enabled -> forcing RDNA 2 Pure-SM6.6 Software-WMMA path (ZERO AmdExt)\n");
        return GpuPath::RDNA2_SWM;
    }
    if (!dev) {
        g_backendFallbackReason = "null ID3D12Device";
        return GpuPath::FSR31_MFG;
    }

    // Developer/QA override: ForceVulkanXMX=1 runs the Vulkan VK_KHR_cooperative_matrix bridge on any capable GPU (e.g. AMD RDNA 3 16x16x16)
    if (g_cfgForceVulkanXmx) {
        g_intelXmxProbe = intel_xmx::probeVulkanCoopMat(dev, /*allowNonIntelForce=*/true);
        if (g_intelXmxProbe.supported) {
            logMsg("[RDNA-MLFG] ForceVulkanXMX=1 ACTIVE: Vulkan CoopMat probe SUPPORTED (%s | tile=%s | sg=%u | api=%u.%u)\n",
                   g_intelXmxProbe.deviceName, intel_xmx::tileVariantName(g_intelXmxProbe.tileVariant),
                   g_intelXmxProbe.subgroupSize, g_intelXmxProbe.apiMajor, g_intelXmxProbe.apiMinor);
            return GpuPath::INTEL_XMX;
        }
        logMsg("[RDNA-MLFG] ForceVulkanXMX=1 requested but Vulkan CoopMat probe failed (%s) -> continuing normal GPU probe\n",
               g_intelXmxProbe.failReason);
    }

    // Intel Arc / Xe GPU detection: probe Vulkan VK_KHR_cooperative_matrix (XMX DPAS); non-XMX UHD/Iris Xe -> FSR 3.1 MFG
    if (g_isIntelAdapter) {
        if (g_cfgIntelXmx == 0 && intel_xmx::isIntelArcXmxPci(g_detectedVendorId, g_detectedDeviceId)) {
            g_backendFallbackReason = "IntelXMX=0 in rdna3_mlfg.ini";
            logMsg("[RDNA-MLFG] Intel Arc GPU (0x%04X:0x%04X) with IntelXMX=0 -> using Intel Xe-tuned Pure-SM6.6 path\n",
                   g_detectedVendorId, g_detectedDeviceId);
            return GpuPath::RDNA2_SWM;
        }
        if (g_cfgIntelXmx != 0) {
            g_intelXmxProbe = intel_xmx::probeVulkanCoopMat(dev, /*allowNonIntelForce=*/false);
            if (g_intelXmxProbe.supported) {
                logMsg("[RDNA-MLFG] Intel Arc XMX probe: SUPPORTED (%s | Device=0x%04X | tile=%s | sg=%u | api=%u.%u)\n",
                       g_intelXmxProbe.deviceName, g_detectedDeviceId,
                       intel_xmx::tileVariantName(g_intelXmxProbe.tileVariant),
                       g_intelXmxProbe.subgroupSize, g_intelXmxProbe.apiMajor, g_intelXmxProbe.apiMinor);
                return GpuPath::INTEL_XMX;
            }
        }
        g_backendFallbackReason = std::string("Intel non-XMX -> FSR 3.1 MFG (") + g_intelXmxProbe.failReason + ")";
        logMsg("[RDNA-MLFG] Intel GPU (0x%04X:0x%04X): XMX unavailable -> automatic FSR 3.1 MFG fallback (SM 6.0, zero shader pack)\n",
               g_detectedVendorId, g_detectedDeviceId);
        return GpuPath::FSR31_MFG;
    }

    // NVIDIA GPU routing:
    //   - RTX 2000+ (Turing RTX / Ampere / Ada / Blackwell): reserved for future dedicated NVIDIA_TENSOR pass;
    //     for now uses SM 6.6 MLFG (with automatic FSR 3.1 MFG fallback if rdna2_shaders.bin is absent).
    //   - Legacy GTX 900/1000/1600 (Maxwell/Pascal/Turing non-RTX): automatic FSR 3.1 MFG fallback!
    if (fsr31_mfg::isNvidiaVendor(g_detectedVendorId)) {
        if (fsr31_mfg::isNvidiaRtx2000PlusPci(g_detectedVendorId, g_detectedDeviceId)) {
            logMsg("[RDNA-MLFG] NVIDIA RTX 2000+ detected (0x10DE:0x%04X) -> SM 6.6 MLFG (NVIDIA_TENSOR slot reserved for dedicated pass)\n",
                   g_detectedDeviceId);
            return GpuPath::RDNA2_SWM;
        }
        g_backendFallbackReason = "Legacy NVIDIA GTX (no Tensor) -> FSR 3.1 MFG";
        logMsg("[RDNA-MLFG] Legacy NVIDIA GPU (0x10DE:0x%04X, no Tensor cores) -> automatic FSR 3.1 MFG fallback (2x-6x + Adaptive, SM 6.0)\n",
               g_detectedDeviceId);
        return GpuPath::FSR31_MFG;
    }

    bool probeRan = false;
    bool hasFp8Wmma = false;
    bool hasFp16Wmma = false;
    HMODULE hAmd = LoadLibraryA("amdxc64.dll");
    if (hAmd) {
        auto fn = (PFN_AmdExtD3DCreateInterface)GetProcAddress(hAmd, "AmdExtD3DCreateInterface");
        if (fn) {
            IAmdExtD3DFactory* fac = nullptr;
            HRESULT hrFac = fn(dev, IID_IAmdExtD3DFactory, (void**)&fac);
            if (SUCCEEDED(hrFac) && fac) {
                IUnknown* dev8 = nullptr;
                HRESULT hrDev8 = fac->CreateInterface(dev, IID_IAmdExtD3DDevice8, (void**)&dev8);
                if (SUCCEEDED(hrDev8) && dev8) {
                    typedef HRESULT (STDMETHODCALLTYPE *PFN_GetWM)(IUnknown*, uint64_t*, AmdWaveMatrixProps*);
                    auto vt = *reinterpret_cast<void***>(dev8);
                    auto pGetWM = reinterpret_cast<PFN_GetWM>(vt[16]);
                    uint64_t cnt = 32;
                    AmdWaveMatrixProps props[32]{};
                    HRESULT hrWM = pGetWM(dev8, &cnt, props);
                    if (SUCCEEDED(hrWM)) {
                        probeRan = true;
                        for (uint64_t i = 0; i < cnt && i < 32; ++i) {
                            // Native RDNA 4 FP8 E4M3FN WMMA (exact official AMD FSR 4.0.2 gate: 16x16x16 A=11 B=11 C=1 D=1 sat=0)
                            if (props[i].M == 16 && props[i].N == 16 && props[i].K == 16 &&
                                props[i].A == 11 && props[i].B == 11 && props[i].C == 1 && props[i].D == 1 && props[i].sat == 0) {
                                hasFp8Wmma = true;
                            }
                            // RDNA 3 / 3.5 Hardware FP16 WMMA (16x16x16 A=0 B=0)
                            if (props[i].M == 16 && props[i].N == 16 && props[i].K == 16 &&
                                props[i].A == 0 && props[i].B == 0) {
                                hasFp16Wmma = true;
                            }
                        }
                    }
                    dev8->Release();
                } else {
                    logMsg("[RDNA-MLFG] IAmdExtD3DDevice8 unavailable hr=0x%08lX\n", hrDev8);
                }
                fac->Release();
            } else {
                logMsg("[RDNA-MLFG] AmdExtD3DCreateInterface(dev) failed hr=0x%08lX (wrapped ID3D12Device or non-AMD)\n", hrFac);
            }
        }
    }

    GpuPath path = GpuPath::RDNA2_SWM;
    const bool isWine = isRunningUnderWine();
    bool spoofBlocked = false;
    if (probeRan) {
        path = resolveAmdProbePath(hasFp8Wmma, hasFp16Wmma, g_detectedVendorId, g_detectedDeviceId, isWine, &spoofBlocked);
        if (spoofBlocked) {
            g_backendFallbackReason = "Blocked spoofed FP8 WMMA probe via PCI ID guard";
            logMsg("[RDNA-MLFG] WARN: Blocked spoofed Hardware FP8 WMMA probe on PCI 0x%04X:0x%04X (e.g. OptiScaler Fsr4GpuSupport=1) -> using %s!\n",
                g_detectedVendorId, g_detectedDeviceId,
                path == GpuPath::RDNA3_FP16 ? "RDNA3/3.5 HW-WMMA FP16" : "RDNA2/Generic Pure-SM6.6");
        }
    } else {
        // Fallback for wrapped ID3D12Device* (e.g. AGS/OptiScaler/Overlay): query DXGI adapter LUID
        LUID luid = dev->GetAdapterLuid();
        IDXGIFactory4* dxgiFac = nullptr;
        if (SUCCEEDED(zero_touch::dynCreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&dxgiFac)) && dxgiFac) {
            IDXGIAdapter1* adp = nullptr;
            if (SUCCEEDED(dxgiFac->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter1), (void**)&adp)) && adp) {
                DXGI_ADAPTER_DESC1 ad{};
                if (SUCCEEDED(adp->GetDesc1(&ad))) {
                    if (isRdna4PciDevice(ad.VendorId, ad.DeviceId))      path = GpuPath::RDNA4_NATIVE;
                    else if (isRdna3PciDevice(ad.VendorId, ad.DeviceId)) path = GpuPath::RDNA3_FP16;
                    else                                                 path = GpuPath::RDNA2_SWM;
                    g_backendFallbackReason = "Wrapped ID3D12Device -> DXGI LUID fallback";
                    logMsg("[RDNA-MLFG] DXGI LUID fallback: Vendor=0x%04X Device=0x%04X -> %s\n",
                        ad.VendorId, ad.DeviceId,
                        path == GpuPath::RDNA4_NATIVE ? "RDNA4 NATIVE FP8 (MFG-only)" :
                        (path == GpuPath::RDNA3_FP16 ? "RDNA3/3.5 HW-WMMA" : "RDNA2/Generic Pure-SM6.6"));
                }
                adp->Release();
            }
            dxgiFac->Release();
        }
    }

    if (path == GpuPath::RDNA2_SWM && fsr31_mfg::isLegacyAmdGpuPci(g_detectedVendorId, g_detectedDeviceId)) {
        g_backendFallbackReason = "Legacy AMD GPU (RDNA 1 / Polaris / Vega / GCN) -> FSR 3.1 MFG";
        logMsg("[RDNA-MLFG] Legacy AMD GPU (0x1002:0x%04X, pre-RDNA2 / no DP4a) -> automatic FSR 3.1 MFG fallback (2x-6x + Adaptive, SM 6.0)\n",
               g_detectedDeviceId);
        return GpuPath::FSR31_MFG;
    }

    if (path == GpuPath::RDNA4_NATIVE) {
        logMsg("[RDNA-MLFG] Hardware FP8 WMMA probe: SUPPORTED (RDNA 4 NATIVE FP8 path — ZERO emulation, MFG-only!)\n");
    } else if (path == GpuPath::RDNA3_FP16) {
        logMsg("[RDNA-MLFG] Hardware FP16 WMMA probe: SUPPORTED (RDNA 3 / 3.5 HW-WMMA FP16 island path)\n");
    } else {
        logMsg("[RDNA-MLFG] Hardware WMMA probe: NOT SUPPORTED (RDNA 2 Pure-SM6.6 Software-WMMA path)\n");
        HMODULE hNtdll = GetModuleHandleA("ntdll.dll");
        if (hNtdll && GetProcAddress(hNtdll, "wine_get_version") != nullptr) {
            logMsg("[RDNA-MLFG] Linux/Proton detected: on RDNA 3 GPUs, set Steam launch option 'DXIL_SPIRV_CONFIG=wmma_rdna3_workaround %%command%%' to enable FP8 WMMA.\n");
        }
    }
    return path;
}

static ID3D12Device* g_lastAmdExtEnabledDev = nullptr;
static void enableAmdExtIntrinsics(ID3D12Device* dev) {
    if (!dev || dev == g_lastAmdExtEnabledDev) return;
    HMODULE hAmd = LoadLibraryA("amdxc64.dll");
    if (!hAmd) return;
    auto fn = (PFN_AmdExtD3DCreateInterface)GetProcAddress(hAmd, "AmdExtD3DCreateInterface");
    if (!fn) return;
    IAmdExtD3DFactory* fac = nullptr;
    if (SUCCEEDED(fn(dev, IID_IAmdExtD3DFactory, (void**)&fac)) && fac) {
        IAmdExtD3DShaderIntrinsics* intr = nullptr;
        if (SUCCEEDED(fac->CreateInterface(dev, IID_IAmdExtD3DShaderIntrinsics, (void**)&intr)) && intr) {
            HRESULT hr = intr->Enable();
            logMsg("[RDNA-MLFG] IAmdExtD3DShaderIntrinsics::Enable() hr=0x%08lX\n", hr);
            if (SUCCEEDED(hr)) g_lastAmdExtEnabledDev = dev;
            intr->Release();
        }
        fac->Release();
    }
}

static ID3D12Device* g_lastLoggedAdapterDev = nullptr;
static void logAdapterIdentityOnce(ID3D12Device* dev) {
    if (!dev || dev == g_lastLoggedAdapterDev) return;
    g_lastLoggedAdapterDev = dev;
    LUID luid = dev->GetAdapterLuid();
    IDXGIFactory4* dxgiFac = nullptr;
    if (SUCCEEDED(zero_touch::dynCreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&dxgiFac)) && dxgiFac) {
        IDXGIAdapter1* adp = nullptr;
        if (SUCCEEDED(dxgiFac->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter1), (void**)&adp)) && adp) {
            DXGI_ADAPTER_DESC1 ad{};
            if (SUCCEEDED(adp->GetDesc1(&ad))) {
                char nameUtf8[256] = {};
                WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, nameUtf8, sizeof(nameUtf8), nullptr, nullptr);
                logMsg("[RDNA-MLFG] Adapter: %s (Vendor=0x%04X Device=0x%04X VRAM=%llu MB)\n",
                    nameUtf8, ad.VendorId, ad.DeviceId, (unsigned long long)(ad.DedicatedVideoMemory / (1024ULL * 1024ULL)));
            }
            adp->Release();
        }
        dxgiFac->Release();
    }
}

static ID3D12Device* findDeviceInChain(ffxApiHeader* head) {
    for (auto* p = head; p != nullptr; p = p->pNext) {
        if (p->type == 0x00000002ULL) { // FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12
            return ((ffxCreateBackendDX12Desc*)p)->device;
        }
    }
    return nullptr;
}

static ID3D12GraphicsCommandList* findCmdListInDispatch(const ffxApiHeader* head) {
    for (const auto* p = head; p != nullptr; p = p->pNext) {
        if (p->type == 0x00020003ULL) { // FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION -> commandList is right after header (offset 16)
            return *(ID3D12GraphicsCommandList* const*)((const uint8_t*)p + 16);
        }
        if (p->type == 0x00020004ULL || p->type == 0x0002000CULL) { // PREPARE / PREPARE_V2 -> frameID(8)+flags(4)+pad(4) -> commandList at offset 32
            return *(ID3D12GraphicsCommandList* const*)((const uint8_t*)p + 32);
        }
    }
    return nullptr;
}

static const ffxApiHeader* findFrameGenCreateDesc(const ffxApiHeader* head) {
    for (const auto* p = head; p != nullptr; p = p->pNext) {
        if (p->type == 0x00020001ULL) return p; // FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION
    }
    return nullptr;
}

struct FfxOverrideVersionDesc { ffxApiHeader header; uint64_t versionId; };
static const FfxOverrideVersionDesc* findOverrideVersion(const ffxApiHeader* head) {
    for (const auto* p = head; p != nullptr; p = p->pNext) {
        if (p->type == 5ULL) return (const FfxOverrideVersionDesc*)p; // FFX_API_DESC_TYPE_OVERRIDE_VERSION
    }
    return nullptr;
}

static void logDescChain(const char* apiName, const ffxApiHeader* head) {
    std::string s;
    int n = 0;
    for (const auto* p = head; p != nullptr && n < 16; p = p->pNext, ++n) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%s0x%08llX", n ? "->" : "", (unsigned long long)p->type);
        s += buf;
    }
    logMsg("[RDNA-MLFG] %s desc=[%s]\n", apiName, s.c_str());
}

static ffxReturnCode_t callOrigCreateContextUpgrade(ffxContext* context, ffxApiHeader* desc, const void* memCb) {
    ffxReturnCode_t rc = g_origCreateContext(context, desc, memCb);
    if (rc != 4 || !desc) return rc; // 4 = FFX_API_RETURN_NO_PROVIDER

    // Game may have pinned an older FSR FG versionId (e.g. FSR 4.0.1 / 3.1.4 / 3.1.5) via FFX_API_DESC_TYPE_OVERRIDE_VERSION (5).
    // Temporarily unlink the override node and retry with FSR 4.0.2 default provider, then restore the caller's linked list intact!
    ffxApiHeader* prev = nullptr;
    ffxApiHeader* cur  = desc;
    while (cur && cur->type != 5ULL) {
        prev = cur;
        cur  = cur->pNext;
    }
    if (!cur) return rc;
    uint64_t oldVer = ((const FfxOverrideVersionDesc*)cur)->versionId;
    if (oldVer == 0xF600000000C01006ULL) return rc; // respect explicit 3.1.6

    ffxApiHeader* retryHead = desc;
    if (prev) prev->pNext = cur->pNext;
    else      retryHead   = cur->pNext;

    if (retryHead) {
        logMsg("[RDNA-MLFG] Legacy versionId=0x%016llX returned NO_PROVIDER -> auto-upgrading to FSR 4.0.2 MLFG!\n",
            (unsigned long long)oldVer);
        rc = g_origCreateContext(context, retryHead, memCb);
    }

    if (prev) prev->pNext = cur;
    return rc;
}

struct CachedFgConfigure {
    ffxContext ctx = nullptr;
    alignas(16) uint8_t cfg[144] = {};
    uint64_t resizeEpoch = 0;
    bool allowAsync = false;
    bool valid = false;
};
static std::mutex g_fgCfgCacheMtx;
static std::mutex g_origConfigureMtx;
static CachedFgConfigure g_fgCfgCache;

static void maybeActivelySyncHudlessState(ffxContext* context, bool isResetFrame = false, uint64_t curFrameId = 0) {
    if (!context || !*context || !g_origConfigure) return;
    mfg::maybeTickHudlessSelfHeal(isResetFrame);
    const bool wantDetach   = mfg::needsHudlessDetachReconfigure();
    const bool wantReattach = !wantDetach && mfg::needsHudlessReattachReconfigure();
    if (!wantDetach && !wantReattach) return;

    alignas(16) uint8_t cfgCopy[144] = {};
    bool asyncW = false;
    {
        std::lock_guard<std::mutex> lk(g_fgCfgCacheMtx);
        if (!g_fgCfgCache.valid || g_fgCfgCache.ctx != *context) return;
        if (wantReattach && g_fgCfgCache.resizeEpoch != mfg::getSwapChainResizeEpoch()) return;
        memcpy(cfgCopy, g_fgCfgCache.cfg, sizeof(cfgCopy));
        asyncW = g_fgCfgCache.allowAsync;
    }
    ((ffxApiHeader*)cfgCopy)->pNext = nullptr;
    if (g_cfgForceSync) { cfgCopy[57] = 0; asyncW = false; }
    else                { cfgCopy[57] = asyncW ? 1 : 0; }
    if (g_cfgDebugPacingLines) *(uint32_t*)(cfgCopy + 112) |= 0x10u;
    if (wantDetach) {
        memset(cfgCopy + 64, 0, 48); // Detach HUDLessColor -> AMD uses presentColor!
    } else if (*(void* const*)(cfgCopy + 64) == nullptr) {
        return;
    }
    if (curFrameId != 0ULL) *(uint64_t*)(cfgCopy + 136) = curFrameId;

    ffxReturnCode_t rc = 1;
    {
        std::lock_guard<std::mutex> cfgLk(g_origConfigureMtx);
        if (wantDetach && !mfg::needsHudlessDetachReconfigure()) return;
        if (wantReattach && !mfg::needsHudlessReattachReconfigure()) return;
        rc = g_origConfigure(context, (const ffxApiHeader*)cfgCopy);
    }
    if (rc == 0) {
        mfg::onTeleFgConfigure(asyncW, wantReattach, true);
        if (wantDetach) {
            logMsg("[RDNA-MLFG] AUTO-HUDLESS-GUARD: Actively detached HUDLess via ffxConfigure (rc=0) -> AMD now interpolating on presentColor!\n");
        } else {
            logMsg("[RDNA-MLFG] AUTO-HUDLESS-GUARD: Actively re-attached HUDLess via ffxConfigure (rc=0, mode=%d)!\n",
                   mfg::getDisableHudlessCfg());
        }
    } else {
        logMsg("[RDNA-MLFG] AUTO-HUDLESS-GUARD WARN: Active ffxConfigure HUDLess %s returned rc=%u\n",
               wantDetach ? "detach" : "re-attach", rc);
    }
}

extern "C" {

ffxReturnCode_t ffxCreateContext(ffxContext* context, ffxApiHeader* desc, const void* memCb) {
    // Lazy Zero-Touch fast-path: forward pure Upscaler/non-FG contexts directly to untouched amd_fidelityfx_dx12.dll
    // WITHOUT initializing fsr402_core.dll or shader packs (0 MB overhead on Upscaler-only games like Split Fiction!)
    if (g_zeroTouchMode && !isFgOrSwapChainChain(desc)) {
        ensureZeroTouchHost();
        return g_hostCreateContext ? g_hostCreateContext(context, desc, memCb) : 1;
    }

    ensureLoaded();

    // Monolithic single-DLL mode (amd_fidelityfx_dx12.dll): route non-FG effects (e.g. Upscaler 0x0001xxxx) to game's original DLL!
    if (g_monolithicMode && !isFgOrSwapChainChain(desc)) {
        if (!g_hostCreateContext) return 1;
        ffxReturnCode_t rc = g_hostCreateContext(context, desc, memCb);
        logMsg("[RDNA-MLFG] ffxCreateContext (Monolithic Host passthrough) rc=%u ctx=%p\n",
            rc, context ? *context : nullptr);
        return rc;
    }

    if (!g_origCreateContext) return 1;
    if (!g_isFsr402Core) {
        ffxReturnCode_t rc = g_origCreateContext(context, desc, memCb);
        if (rc == 0 && g_monolithicMode && context && *context) registerFgContext(*context);
        return rc;
    }

    logDescChain("ffxCreateContext", desc);

    ID3D12Device* dev = findDeviceInChain(desc);
    const ffxApiHeader* fgDesc = findFrameGenCreateDesc(desc);
    if (!dev || !fgDesc) {
        uint32_t scRc = 0;
        if (mfg::tryHandleSwapChainCreate(context, desc, memCb,
                (uint32_t(*)(void*, void*, const void*))callOrigCreateContextUpgrade, scRc)) {
            if (scRc == 0 && g_monolithicMode && context && *context) registerFgContext(*context);
            logMsg("[RDNA-MLFG] ffxCreateContext (SwapChain MFG hook) rc=%u ctx=%p\n",
                scRc, context ? *context : nullptr);
            return scRc;
        }
        ffxReturnCode_t rc = callOrigCreateContextUpgrade(context, desc, memCb);
        if (rc == 0 && g_monolithicMode && context && *context) registerFgContext(*context);
        logMsg("[RDNA-MLFG] ffxCreateContext (passthrough, dev=%p) rc=%u ctx=%p\n",
            dev, rc, context ? *context : nullptr);
        return rc;
    }

    // ffxCreateContextDescFrameGeneration layout: header(16) + flags(4) + displaySize{w(4),h(4)} + maxRenderSize{w(4),h(4)}
    const uint32_t fgFlags  = *(const uint32_t*)((const uint8_t*)fgDesc + 16);
    const uint32_t dispW    = *(const uint32_t*)((const uint8_t*)fgDesc + 20);
    const uint32_t dispH    = *(const uint32_t*)((const uint8_t*)fgDesc + 24);
    const uint32_t maxRendW = *(const uint32_t*)((const uint8_t*)fgDesc + 28);
    const uint32_t maxRendH = *(const uint32_t*)((const uint8_t*)fgDesc + 32);
    const uint32_t bbFfxFmt = *(const uint32_t*)((const uint8_t*)fgDesc + 36);
    mfg::onFgCreateFlags(fgFlags);
    mfg::onTeleFgCreate(dispW, dispH, maxRendW, maxRendH);
    mfg::onTraceCreateFg(fgFlags, bbFfxFmt);
    const FfxOverrideVersionDesc* ovDesc = findOverrideVersion(desc);
    const uint64_t reqVer = ovDesc ? ovDesc->versionId : 0ULL;
    const bool isExplicit316 = (reqVer == 0xF600000000C01006ULL);

    if (isExplicit316 && !g_cfgUpgradeFsr31) {
        // Explicit FSR 3.1.6 passthrough when UpgradeFsr31=0
        ffxReturnCode_t rc = g_origCreateContext(context, desc, memCb);
        if (rc == 0 && g_monolithicMode && context && *context) registerFgContext(*context);
        logMsg("[RDNA-MLFG] ffxCreateContext (explicit FSR 3.1.6 passthrough, %ux%u) rc=%u ctx=%p\n",
            dispW, dispH, rc, context ? *context : nullptr);
        return rc;
    }

    std::lock_guard<std::mutex> lk(g_hookMtx);
    logAdapterIdentityOnce(dev);
    // Log D3D12 HighestShaderModel for diagnostics (MLFG 4.0.2 requires SM 6.6 = 0x66; FSR 3.1 MFG only needs SM 6.0 = 0x60)
    D3D_SHADER_MODEL detectedSm = (D3D_SHADER_MODEL)0;
    {
        D3D12_FEATURE_DATA_SHADER_MODEL smData = { (D3D_SHADER_MODEL)0x68 };
        HRESULT hrSm = dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &smData, sizeof(smData));
        if (FAILED(hrSm)) {
            smData.HighestShaderModel = (D3D_SHADER_MODEL)0x66;
            hrSm = dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &smData, sizeof(smData));
        }
        if (FAILED(hrSm)) {
            smData.HighestShaderModel = (D3D_SHADER_MODEL)0x60;
            hrSm = dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &smData, sizeof(smData));
        }
        if (SUCCEEDED(hrSm)) detectedSm = smData.HighestShaderModel;
        logMsg("[RDNA-MLFG] Device ShaderModel probe: hr=0x%08lX HighestSM=0x%X display=%ux%u fgFlags=0x%X\n",
            hrSm, (unsigned)detectedSm, dispW, dispH, fgFlags);
    }
    g_gpuPath = detectGpuPath(dev, detectedSm);

    // 4K+ (>3840x2160) Safe Fallback Guard: only needed on non-RDNA4 (mlfi_8k FP8 runs natively on RDNA 4!).
    // Route >4K to universal FSR 3.1 MFG so even >4K gets full 2x-6x + Adaptive MFG!
    if (g_gpuPath != GpuPath::RDNA4_NATIVE && g_gpuPath != GpuPath::FSR31_MFG && (dispW > 3840u || dispH > 2160u) && !g_cfgAllowAbove4K) {
        logMsg("[RDNA-MLFG] Resolution %ux%u exceeds 4K (3840x2160); routing to FSR 3.1 MFG fallback for full 2x-6x + Adaptive stability\n", dispW, dispH);
        g_backendFallbackReason = ">4K resolution -> FSR 3.1 MFG";
        g_gpuPath = GpuPath::FSR31_MFG;
    }

    g_rdna2Int8Active = 0;
    if (g_gpuPath == GpuPath::INTEL_XMX) {
        const bool haveXmxPack = loadIntelXmxShaderPack();
        const bool haveSm66Pack = loadR2ShaderPack();
        if (!haveSm66Pack) {
            logMsg("[RDNA-MLFG] WARNING: Intel Arc XMX requires 'rdna2_shaders.bin' (not found) -> auto-falling back to FSR 3.1 MFG (2x-6x + Adaptive)\n");
            g_backendFallbackReason = "rdna2_shaders.bin missing -> FSR 3.1 MFG";
            g_gpuPath = GpuPath::FSR31_MFG;
        } else if (!haveXmxPack) {
            logMsg("[RDNA-MLFG] WARNING: 'intel_xmx_shaders.bin' not found -> falling back to Pure-SM6.6 path. Run setup_shaders.bat to build Intel XMX shaders.\n");
            g_backendFallbackReason = "intel_xmx_shaders.bin missing";
            g_gpuPath = GpuPath::RDNA2_SWM;
        }
    }
    if (g_gpuPath == GpuPath::RDNA2_SWM) {
        // Sync live-selected profile & scale from overlay so resolution changes / context recreates preserve live hot-swaps!
        g_cfgRdna2Int8   = std::clamp(mfg::getDesiredRdna2Profile(), 0, 3);
        const int liveSc = mfg::getDesiredNeuralScale();
        if (liveSc == 0 || liveSc == 50 || liveSc == 75) g_cfgNeuralScale = liveSc;
        if (g_cfgRdna2Int8 >= 1 && g_cfgRdna2Int8 <= 3) {
            if (loadR2Int8ShaderPack(g_cfgRdna2Int8)) {
                g_rdna2Int8Active = g_cfgRdna2Int8;
                const char* modeDesc = (g_rdna2Int8Active == 3) ? "FAST (Scaled Neural + Hybrid INT8)" :
                                       (g_rdna2Int8Active == 2) ? "BALANCED (Hybrid INT8)" : "QUALITY (Dynamic INT8)";
                logMsg("[RDNA-MLFG] RDNA 2 DP4A INT8 profile %s ACTIVE (RDNA2Int8=%d)\n",
                    modeDesc, g_rdna2Int8Active);
            } else {
                logMsg("[RDNA-MLFG] WARNING: RDNA2Int8=%d requested but '%s' not found; falling back to lossless FP16 'rdna2_shaders.bin'. Re-run setup_shaders.bat to build INT8 shaders.\n",
                    g_cfgRdna2Int8, g_cfgRdna2Int8 >= 2 ? "rdna2_int8_static_shaders.bin" : "rdna2_int8_shaders.bin");
                mfg::notifyMissingRdna2Int8Pack(0);
            }
        }
        if (g_rdna2Int8Active == 0 && !loadR2ShaderPack()) {
            logMsg("[RDNA-MLFG] WARNING: Local 'rdna2_shaders.bin' not found -> auto-falling back to FSR 3.1 MFG (2x-6x + Adaptive, zero shader pack)\n");
            g_backendFallbackReason = "rdna2_shaders.bin missing -> FSR 3.1 MFG";
            g_gpuPath = GpuPath::FSR31_MFG;
        }
    } else if (g_gpuPath == GpuPath::RDNA3_FP16) {
        if (!loadR3IslandPack()) {
            logMsg("[RDNA-MLFG] WARNING: Local 'rdna3_island.bin' not found -> auto-falling back to FSR 3.1 MFG (2x-6x + Adaptive, zero shader pack)\n");
            g_backendFallbackReason = "rdna3_island.bin missing -> FSR 3.1 MFG";
            g_gpuPath = GpuPath::FSR31_MFG;
        } else {
            enableAmdExtIntrinsics(dev);
        }
    } else if (g_gpuPath == GpuPath::RDNA4_NATIVE) {
        enableAmdExtIntrinsics(dev);
        logMsg("[RDNA-MLFG] RDNA 4 NATIVE mode: zero shader emulation, zero buffer expansion -> pure MFG (DFG/2x-6x, 4K & >4K/8K) layer active!\n");
    } else if (g_gpuPath == GpuPath::FSR31_MFG) {
        logMsg("[RDNA-MLFG] FSR 3.1 MFG fallback mode: embedded FSR 3.1.6 OpticalFlow + SM 6.0 Multi-t (2x-6x & Adaptive, zero shader pack)!\n");
    }

    g_lastScratchRes = nullptr;
    g_lastInitDefRes = nullptr;
    g_lastInitUpRes  = nullptr;
    g_replacedPsoCount = 0;
    g_fsr31PsoIdx = 0;

    // Configure Neural Resolution Scaling (prebuilds 75% & 50% CB slots on RDNA 3, RDNA 2, and Intel Arc XMX for live zero-restart hot-swap!)
    g_neuralScaleActive = false;
    g_neuralScalePct    = 100;
    int wantScalePct = 100;
    if (g_gpuPath == GpuPath::RDNA3_FP16 || g_gpuPath == GpuPath::INTEL_XMX) {
        const int liveSc = mfg::getDesiredNeuralScale();
        if (liveSc == 50 || liveSc == 75 || liveSc == 100) g_cfgNeuralScale = liveSc;
    }
    if (g_gpuPath == GpuPath::RDNA2_SWM && g_rdna2Int8Active == 3) {
        wantScalePct = (g_cfgNeuralScale == 50 || g_cfgNeuralScale == 75) ? g_cfgNeuralScale : ((dispW >= 3200u) ? 50 : 75);
    } else if (g_gpuPath != GpuPath::RDNA4_NATIVE && (g_cfgNeuralScale == 50 || g_cfgNeuralScale == 75)) {
        wantScalePct = g_cfgNeuralScale;
    }

    mfg::beginCreateContextPsos();
    const bool prebuildScaleSlots = (g_gpuPath == GpuPath::RDNA2_SWM || g_gpuPath == GpuPath::RDNA3_FP16 || g_gpuPath == GpuPath::INTEL_XMX);
    if (mfg::configureNeuralScale(dev, dispW, dispH, wantScalePct, prebuildScaleSlots)) {
        g_neuralScaleActive = true;
        g_neuralScalePct    = mfg::getPendingNeuralScalePct();
    }
    if (g_gpuPath == GpuPath::RDNA2_SWM) {
        const int initSet = (g_rdna2Int8Active == 0) ? 0 : ((g_rdna2Int8Active == 1) ? 1 : 2);
        mfg::beginRdna2HotSwap(initSet);
    }

    const bool needEmulationHooks = (g_gpuPath != GpuPath::RDNA4_NATIVE && g_gpuPath != GpuPath::FSR31_MFG);

    // Temporarily hook ID3D12Device vtable slot 11 (PSO) always (for pass190 cloning on RDNA4 & replacements on RDNA3/2),
    // and slots 18 (SRV), 19 (UAV), 27 (CommittedResource) ONLY when FP8->FP16 buffer expansion is needed (RDNA3/2)!
    void** vt = *(void***)dev;
    DWORD oldP = 0;
    BOOL vpOk = VirtualProtect(vt, 32 * sizeof(void*), PAGE_READWRITE, &oldP);
    auto savedPSO = (decltype(g_origCreateComputePSO))vt[11];
    auto savedSRV = (decltype(g_origCreateSRV))vt[18];
    auto savedUAV = (decltype(g_origCreateUAV))vt[19];
    auto savedRes = (decltype(g_origCreateCommittedResource))vt[27];
    if (vpOk) {
        g_origCreateComputePSO        = savedPSO;
        g_origCreateSRV               = savedSRV;
        g_origCreateUAV               = savedUAV;
        g_origCreateCommittedResource = savedRes;
        InterlockedExchangePointer(&vt[11], (void*)hook_CreateComputePSO);
        if (needEmulationHooks) {
            InterlockedExchangePointer(&vt[18], (void*)hook_CreateSRV);
            InterlockedExchangePointer(&vt[19], (void*)hook_CreateUAV);
            InterlockedExchangePointer(&vt[27], (void*)hook_CreateCommittedResource);
        }
    } else {
        logMsg("[RDNA-MLFG] WARNING: VirtualProtect(device vtable) failed err=%lu\n", GetLastError());
    }

    g_inCreateContext = true;
    ffxReturnCode_t rc = 1;
    if (g_gpuPath == GpuPath::FSR31_MFG) {
        // Force embedded FSR 3.1.6 (0xF600000000C01006ULL) while capturing PSO 13 & PSO 15 for SM 6.0 Multi-t MFG!
        FfxOverrideVersionDesc* mutOv = nullptr;
        for (ffxApiHeader* cur = desc; cur; cur = cur->pNext) {
            if (cur->type == 5ULL) { mutOv = (FfxOverrideVersionDesc*)cur; break; }
        }
        if (mutOv) {
            const uint64_t savedVer = mutOv->versionId;
            mutOv->versionId = fsr31_mfg::FSR316_VERSION_ID;
            rc = g_origCreateContext(context, desc, memCb);
            mutOv->versionId = savedVer;
        } else {
            ffxApiHeader* tail = desc;
            while (tail->pNext) tail = tail->pNext;
            FfxOverrideVersionDesc fbOv = { { 5ULL, nullptr }, fsr31_mfg::FSR316_VERSION_ID };
            tail->pNext = &fbOv.header;
            rc = g_origCreateContext(context, desc, memCb);
            tail->pNext = nullptr;
        }
    } else if (isExplicit316 && g_cfgUpgradeFsr31) {
        // Auto-upgrade explicit FSR 3.1.6 (0xF600000000C01006) -> FSR 4.0.2 MLFG + 2x-6x MFG by temporarily
        // unlinking the OVERRIDE_VERSION node so the game's FSR 3.1 HUDLess pipeline stays intact while MLFG 4.0.2 runs!
        ffxApiHeader* prev = nullptr;
        ffxApiHeader* cur  = desc;
        while (cur && cur->type != 5ULL) { prev = cur; cur = cur->pNext; }
        ffxApiHeader* upHead = desc;
        if (cur) {
            if (prev) prev->pNext = cur->pNext;
            else      upHead      = cur->pNext;
        }
        logMsg("[RDNA-MLFG] Auto-upgrading explicit FSR 3.1.6 (0x%016llX) -> FSR 4.0.2 MLFG + MFG (preserves game FSR 3.1 HUDLess pipeline!)\n",
            (unsigned long long)reqVer);
        rc = upHead ? g_origCreateContext(context, upHead, memCb) : 1;
        if (cur && prev) prev->pNext = cur;
        if (rc != 0) {
            logMsg("[RDNA-MLFG] FSR 3.1.6 -> MLFG 4.0.2 upgrade returned rc=%u; falling back to stock FSR 3.1.6\n", rc);
            rc = g_origCreateContext(context, desc, memCb);
        }
    } else {
        rc = callOrigCreateContextUpgrade(context, desc, memCb);
    }
    g_inCreateContext = false;
    mfg::commitCreateContextPsos((rc == 0 && context) ? *context : nullptr);
    if (rc == 0 && g_monolithicMode && context && *context) registerFgContext(*context);

    // Restore THIS device's exact original vtable entries immediately!
    if (vpOk) {
        InterlockedExchangePointer(&vt[11], (void*)savedPSO);
        if (needEmulationHooks) {
            InterlockedExchangePointer(&vt[18], (void*)savedSRV);
            InterlockedExchangePointer(&vt[19], (void*)savedUAV);
            InterlockedExchangePointer(&vt[27], (void*)savedRes);
        }
        VirtualProtect(vt, 32 * sizeof(void*), oldP, &oldP);
    }

    // Initialize Vulkan VK_KHR_cooperative_matrix interop bridge when INTEL_XMX path succeeded
    bool intelXmxLive = false;
    if (rc == 0 && g_gpuPath == GpuPath::INTEL_XMX && g_lastScratchRes && g_lastInitDefRes) {
        intelXmxLive = intel_xmx::initHandoff(
            dev,
            g_lastScratchRes, NEW_SCRATCH_SIZE,
            g_lastInitDefRes, NEW_INIT_SIZE,
            dispW, dispH, g_neuralScaleActive ? g_neuralScalePct : 100,
            g_intelXmxProbe, g_intelXmxShaders, logMsg);
        if (!intelXmxLive) {
            g_backendFallbackReason = "Vulkan XMX bridge init failed -> SM6.6 fallback";
            logMsg("[RDNA-MLFG] WARNING: Intel Arc XMX bridge init failed -> seamlessly using Pure-SM6.6 DX12 PSOs!\n");
        }
    }

    char pathLabelBuf[64] = {};
    if (g_gpuPath == GpuPath::FSR31_MFG) {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "FSR 3.1 [MFG]");
    } else if (g_gpuPath == GpuPath::INTEL_XMX && intelXmxLive) {
        if (g_neuralScaleActive && g_neuralScalePct == 75)      snprintf(pathLabelBuf, sizeof(pathLabelBuf), "INTEL ARC [XMX-SCALE75]");
        else if (g_neuralScaleActive && g_neuralScalePct == 50) snprintf(pathLabelBuf, sizeof(pathLabelBuf), "INTEL ARC [XMX-SCALE50]");
        else                                                    snprintf(pathLabelBuf, sizeof(pathLabelBuf), "INTEL ARC [XMX]");
    } else if (g_isIntelAdapter || (g_gpuPath == GpuPath::INTEL_XMX && !intelXmxLive)) {
        if (g_rdna2Int8Active == 3 && g_neuralScaleActive)      snprintf(pathLabelBuf, sizeof(pathLabelBuf), "INTEL ARC [SM6.6-SCALE%d]", g_neuralScalePct);
        else                                                    snprintf(pathLabelBuf, sizeof(pathLabelBuf), "INTEL ARC [SM6.6]");
    } else if (g_gpuPath == GpuPath::RDNA4_NATIVE) {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA4 NATIVE [FP8]");
    } else if (g_gpuPath == GpuPath::RDNA3_FP16) {
        if (g_neuralScaleActive && g_neuralScalePct == 75)      snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA3 BALANCED [FP16-SCALE75]");
        else if (g_neuralScaleActive && g_neuralScalePct == 50) snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA3 FAST [FP16-SCALE50]");
        else                                                    snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA3 NATIVE [FP16]");
    } else if (g_rdna2Int8Active == 3 && g_neuralScaleActive) {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA2 FAST [INT8-SCALE%d]", g_neuralScalePct);
    } else if (g_rdna2Int8Active >= 2) {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA2 BALANCED [INT8-HYBRID]");
    } else if (g_rdna2Int8Active == 1) {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA2 QUALITY [INT8-DYN]");
    } else {
        snprintf(pathLabelBuf, sizeof(pathLabelBuf), "RDNA2 NATIVE [SW-WMMA]");
    }
    const char* pathLabel = pathLabelBuf;
    if (rc == 0) mfg::setTeleBackendPath(pathLabel, g_backendFallbackReason.c_str());
    mfg::onTeleDeviceBound(dev);
    logMsg("[RDNA-MLFG] ffxCreateContext rc=%u ctx=%p path=%s replacedPSOs=%d initDef=%p initUp=%p\n",
        rc, context ? *context : nullptr, pathLabel,
        g_replacedPsoCount, g_lastInitDefRes, g_lastInitUpRes);

    // Pre-unpack 262,016 B of FP8 E4M3FN weights -> 524,032 B of IEEE FP16 at offset 10,657,152 in upload buffer!
    // If RDNA2Int8=1 (QUALITY), 2 (BALANCED), or 3 (FAST) is active, also quantize all INT8 DP4A weight+scale tensors into [INT8_ARENA_BASE..).
    if (rc == 0 && context && *context && g_lastInitUpRes && g_lastInitDefRes) {
        uint8_t* ptr = nullptr;
        HRESULT hr = g_lastInitUpRes->Map(0, nullptr, (void**)&ptr);
        if (SUCCEEDED(hr) && ptr) {
            std::vector<uint8_t> fp8Sys(INIT_FP8_LEN);
            rdna2_int8::copyFromWriteCombined(fp8Sys.data(), ptr + INIT_FP8_START, INIT_FP8_LEN);
            uint16_t* dstFp16 = (uint16_t*)(ptr + ORIG_INIT_SIZE);
            for (uint64_t i = 0; i < INIT_FP8_LEN; i++) {
                dstFp16[i] = g_fp8Lut[fp8Sys[i]];
            }
            // Zero any trailing padding bytes in FP16 tail (and INT8 arena if starting in NATIVE on RDNA 2)
            const uint64_t zeroStart = ORIG_INIT_SIZE + INIT_FP8_LEN * 2ULL;
            const uint64_t allocInit = activeInitSize();
            if (allocInit > zeroStart) {
                memset(ptr + zeroStart, 0, (size_t)(allocInit - zeroStart));
            }
            if (g_rdna2Int8Active > 0) {
                const bool isStatic = (g_rdna2Int8Active >= 2);
                LARGE_INTEGER q0{}, q1{};
                QueryPerformanceCounter(&q0);
                rdna2_int8::quantizeAllWeights(ptr, isStatic);
                QueryPerformanceCounter(&q1);
                double qMs = (g_qpcFreq.QuadPart > 0) ? (1000.0 * double(q1.QuadPart - q0.QuadPart) / double(g_qpcFreq.QuadPart)) : 0.0;
                uint32_t totSz = rdna2_int8::getTotalInitSize(isStatic);
                logMsg("[RDNA-MLFG] Quantized RDNA2 INT8-%s weight+scale arena at +%u..%u (%u B) in %.2f ms\n",
                    isStatic ? "HYBRID" : "DYN", rdna2_int8::INT8_ARENA_BASE, totSz,
                    totSz - rdna2_int8::INT8_ARENA_BASE, qMs);
            }
            g_lastInitUpRes->Unmap(0, nullptr);
            logMsg("[RDNA-MLFG] Unpacked %llu FP8 E4M3FN weights -> %llu B FP16 at InitializerBuffer+%llu\n",
                (unsigned long long)INIT_FP8_LEN, (unsigned long long)(INIT_FP8_LEN * 2), (unsigned long long)ORIG_INIT_SIZE);
        } else {
            logMsg("[RDNA-MLFG] ERROR: Failed to Map InitializerBuffer upload staging hr=0x%08lX\n", hr);
        }
        if (g_gpuPath == GpuPath::RDNA2_SWM) {
            const int initUpSet = (g_rdna2Int8Active == 1) ? 1 : ((g_rdna2Int8Active >= 2) ? 2 : 0);
            mfg::attachRdna2HotSwapBuffers(*context, g_lastInitDefRes, g_lastInitUpRes, initUpSet);
        }
        ContextState cs;
        cs.initDef = g_lastInitDefRes;
        cs.initUp  = g_lastInitUpRes;
        cs.fp16TailUploaded = false;
        cs.dispatchTries = 0;
        g_contexts[*context] = cs;
        g_pendingTailUploads.fetch_add(1, std::memory_order_release);
    }

    return rc;
}

ffxReturnCode_t ffxDestroyContext(ffxContext* context, const void* memCb) {
    if (g_zeroTouchMode && (!context || !*context || !unregisterFgContext(*context))) {
        ensureZeroTouchHost();
        return g_hostDestroyContext ? g_hostDestroyContext(context, memCb) : 1;
    }
    ensureLoaded();
    if (g_monolithicMode && !g_zeroTouchMode && (!context || !*context || !unregisterFgContext(*context))) {
        if (!g_hostDestroyContext) return 1;
        return g_hostDestroyContext(context, memCb);
    }
    if (!g_origDestroyContext) return 1;
    if (!g_isFsr402Core) return g_origDestroyContext(context, memCb);
    if (g_cfgEnablePacingStats) {
        flushPacingReport("destroy", true);
        std::lock_guard<std::mutex> plk(g_pacingMtx);
        g_pacingDtMs.clear();
        g_lastFgQpc.QuadPart = 0;
    }
    if (g_cfgTargetBaseFps > 0) {
        g_pacerNextQpc.QuadPart = 0;
    }
    bool shutdownXmxNow = false;
    {
        std::lock_guard<std::mutex> lk(g_hookMtx);
        if (context && *context) {
            auto it = g_contexts.find(*context);
            if (it != g_contexts.end()) {
                if (!it->second.fp16TailUploaded) {
                    int prev = g_pendingTailUploads.fetch_sub(1, std::memory_order_acq_rel);
                    if (prev <= 0) g_pendingTailUploads.store(0, std::memory_order_release);
                }
                g_contexts.erase(it);
                if (g_contexts.empty() && intel_xmx::isActive()) shutdownXmxNow = true;
            }
        }
    }
    ffxContext destroyingCtx = context ? *context : nullptr;
    {
        std::lock_guard<std::mutex> clk(g_fgCfgCacheMtx);
        if (g_fgCfgCache.valid && g_fgCfgCache.ctx == destroyingCtx) {
            g_fgCfgCache.valid = false;
            g_fgCfgCache.ctx = nullptr;
        }
    }
    mfg::beginDestroyContext(destroyingCtx);
    ffxReturnCode_t rc = g_origDestroyContext(context, memCb);
    mfg::finishDestroyContext(destroyingCtx);
    if (shutdownXmxNow) intel_xmx::shutdownHandoff();
    return rc;
}

static std::atomic<int> g_queryLogCount{0};
static std::atomic<int> g_cfgLogCount{0};

ffxReturnCode_t ffxConfigure(ffxContext* context, const ffxApiHeader* desc) {
    if (g_zeroTouchMode) {
        if (desc && desc->type == 7ULL) { // FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG
            uint64_t effId = *(const uint64_t*)((const uint8_t*)desc + 16);
            if (effId == 0ULL) {
                ensureZeroTouchHost();
                ffxReturnCode_t r1 = g_hostConfigure ? g_hostConfigure(context, desc) : 0;
                if (g_origConfigure && g_origDll != g_hostDll) g_origConfigure(context, desc);
                return r1;
            }
            if (!isFgOrSwapChainType(effId)) {
                ensureZeroTouchHost();
                return g_hostConfigure ? g_hostConfigure(context, desc) : 1;
            }
        } else if (!isFgOrSwapChainChain(desc) && !isFgContext(context)) {
            ensureZeroTouchHost();
            return g_hostConfigure ? g_hostConfigure(context, desc) : 1;
        }
    }
    ensureLoaded();
    if (g_monolithicMode && !g_zeroTouchMode) {
        if (desc && desc->type == 7ULL) { // FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG
            uint64_t effId = *(const uint64_t*)((const uint8_t*)desc + 16);
            if (effId == 0ULL) {
                ffxReturnCode_t r1 = g_hostConfigure ? g_hostConfigure(context, desc) : 0;
                if (g_origConfigure && g_origDll != g_hostDll) g_origConfigure(context, desc);
                return r1;
            }
            if (!isFgOrSwapChainType(effId)) {
                return g_hostConfigure ? g_hostConfigure(context, desc) : 1;
            }
        } else if (!isFgOrSwapChainChain(desc) && !isFgContext(context)) {
            return g_hostConfigure ? g_hostConfigure(context, desc) : 1;
        }
    }
    if (!g_origConfigure) return 1;
    if (!g_isFsr402Core) return g_origConfigure(context, desc);
    const int forceSync = g_cfgForceSync ? 1 : 0;
    const ffxApiHeader* fgCfgNode = nullptr;
    const ffxApiHeader* uiRegNode = nullptr;
    for (const ffxApiHeader* c = desc; c; c = c->pNext) {
        if (!fgCfgNode && c->type == 0x00020002ULL) fgCfgNode = c;
        if (!uiRegNode && c->type == 0x00030002ULL) uiRegNode = c;
    }
    if (uiRegNode) {
        // ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 (0x00030002):
        //   +0x00 header (16B), +0x10 FfxApiResource uiResource (48B; resource ptr at +0x10), +0x40 uint32_t flags
        const uint8_t* raw = (const uint8_t*)uiRegNode;
        void* uiRes = *(void* const*)(raw + 16);
        uint32_t uiFlags = *(const uint32_t*)(raw + 64);
        const bool uiOn = (uiRes != nullptr);
        mfg::onConfigureUiResource(uiOn, uiFlags);
        static std::atomic<int> sLastUiState{-1};
        static std::atomic<uint32_t> sLastUiFlags{0xFFFFFFFFu};
        const int curUiState = uiOn ? 1 : 0;
        const int prevUiState = sLastUiState.exchange(curUiState, std::memory_order_relaxed);
        const uint32_t prevUiFlags = sLastUiFlags.exchange(uiFlags, std::memory_order_relaxed);
        if (prevUiState != curUiState || (uiOn && prevUiFlags != uiFlags)) {
            if (uiOn) {
                const uint32_t* ffx = (const uint32_t*)(raw + 24);
                logMsg("[RDNA-MLFG] ffxConfigure RegisterUiResource: res=%p ffxFmt=%u dim=%ux%u state=0x%X flags=0x%X (premul=%d dblBuf=%d)\n",
                    uiRes, ffx[1], ffx[2], ffx[3], ffx[8], uiFlags,
                    (uiFlags & 1u) ? 1 : 0, (uiFlags & 2u) ? 1 : 0);
            } else {
                logMsg("[RDNA-MLFG] ffxConfigure RegisterUiResource: res=0000000000000000 (unregistered)\n");
            }
        }
    }
    if (fgCfgNode) {
        const uint8_t* raw = (const uint8_t*)fgCfgNode;
        void* scPtr = *(void* const*)(raw + 16);
        bool fgEn = raw[56] != 0;
        bool asyncW = raw[57] != 0;
        void* pCb = *(void* const*)(raw + 24);
        void* hudRes = *(void* const*)(raw + 64);
        bool onlyGen = raw[116] != 0;
        uint32_t origFlags = *(const uint32_t*)(raw + 112);
        if (scPtr) mfg::onConfigureSwapChain(scPtr);
        mfg::maybeTickHudlessSelfHeal(false);
        bool modAsyncOff = (forceSync == 1 && asyncW);
        bool modAsyncOn  = (forceSync == 0 && fgEn && !asyncW && mfg::isOptiPluginHosted() &&
                            ((mfg::getFgCreateFlags() & 0x1u) != 0u));
        bool effAsync    = (asyncW && !modAsyncOff) || modAsyncOn;
        bool modFlags    = (g_cfgDebugPacingLines && ((origFlags & 0x10u) == 0));
        const int curDhMode = mfg::getDisableHudlessCfg();
        bool modHudless  = (hudRes != nullptr) &&
                           (curDhMode == 1 || (curDhMode == 0 && mfg::shouldAutoDisableHudless()));
        {
            std::lock_guard<std::mutex> clk(g_fgCfgCacheMtx);
            if (context && *context && fgEn && hudRes != nullptr) {
                g_fgCfgCache.ctx = *context;
                memcpy(g_fgCfgCache.cfg, raw, sizeof(g_fgCfgCache.cfg));
                ((ffxApiHeader*)g_fgCfgCache.cfg)->pNext = nullptr;
                g_fgCfgCache.resizeEpoch = mfg::getSwapChainResizeEpoch();
                g_fgCfgCache.allowAsync = effAsync;
                g_fgCfgCache.valid = true;
            } else if (context && *context && g_fgCfgCache.ctx == *context && (!fgEn || hudRes == nullptr)) {
                g_fgCfgCache.valid = false;
            }
        }
        mfg::onConfigureFg(fgEn, pCb != nullptr);
        mfg::onTeleFgConfigure(effAsync, hudRes != nullptr && !modHudless, hudRes != nullptr);
        mfg::onTraceConfigureFg((fgEn && !modHudless) ? hudRes : nullptr,
            *(const uint32_t*)(raw + 76), *(const uint32_t*)(raw + 104));
        int cIdx = g_cfgLogCount.fetch_add(1, std::memory_order_relaxed);
        static std::atomic<int> sLastHudState{-1};
        static std::atomic<int> sLastEnCbState{-1};
        const int curHudState = (fgEn && hudRes != nullptr) ? 1 : 0;
        const int prevHudState = sLastHudState.exchange(curHudState, std::memory_order_relaxed);
        const bool hudTransitioned = (prevHudState != -1 && prevHudState != curHudState);
        const int curEnCbState = (fgEn ? 1 : 0) | ((pCb != nullptr) ? 2 : 0);
        const int prevEnCbState = sLastEnCbState.exchange(curEnCbState, std::memory_order_relaxed);
        const bool enCbTransitioned = (prevEnCbState != -1 && prevEnCbState != curEnCbState);
        if (cIdx < 8 || hudTransitioned || enCbTransitioned) {
            logMsg("[RDNA-MLFG] ffxConfigure FG: enabled=%d allowAsync=%d%s flags=0x%X sc=%p presentCb=%p hudless=%p onlyGen=%d forceSync=%d disableHudless=%d%s\n",
                fgEn ? 1 : 0, effAsync ? 1 : 0, modAsyncOn ? "(auto)" : "", origFlags, scPtr, pCb, hudRes, onlyGen ? 1 : 0, forceSync, modHudless ? 1 : 0,
                hudTransitioned ? " [HUDLESS-CHANGE]" : (enCbTransitioned ? " [STATE-CHANGE]" : ""));
            if ((cIdx == 0 || hudTransitioned) && fgEn && hudRes) {
                auto* hr = (ID3D12Resource*)hudRes;
                D3D12_RESOURCE_DESC rd = hr->GetDesc();
                const uint32_t* ffx = (const uint32_t*)(raw + 72);
                logMsg("[RDNA-MLFG] HUDLess Meta: d3d=%llux%u fmt=%d flags=0x%X | ffxType=%u ffxFmt=%u ffxDim=%ux%u ffxUsage=0x%X ffxState=0x%X\n",
                    (unsigned long long)rd.Width, rd.Height, (int)rd.Format, (unsigned)rd.Flags,
                    ffx[0], ffx[1], ffx[2], ffx[3], ffx[7], ffx[8]);
            }
        }
        if (modAsyncOff || modAsyncOn || modFlags || modHudless) {
            // Never const_cast caller descriptor (may reside in PAGE_READONLY memory or be shared across threads)
            // FfxConfigureDescFrameGeneration is 144 bytes (header 16 + fields up to frameID at +136..144)
            alignas(16) uint8_t cfgCopy[144];
            memcpy(cfgCopy, raw, sizeof(cfgCopy));
            if (modAsyncOff) cfgCopy[57] = 0;
            else if (modAsyncOn) cfgCopy[57] = 1;
            if (modFlags) *(uint32_t*)(cfgCopy + 112) = (origFlags | 0x10u);
            if (modHudless) memset(cfgCopy + 64, 0, 48);
            if (fgCfgNode == desc) {
                std::lock_guard<std::mutex> cfgLk(g_origConfigureMtx);
                return g_origConfigure(context, (const ffxApiHeader*)cfgCopy);
            }
            // If fgCfgNode is chained after a prefix node, clone prefix safely using known header sizes
            alignas(16) uint8_t headCopy[128] = {};
            if (desc->pNext == fgCfgNode) {
                size_t copySz = sizeof(ffxApiHeader);
                if (desc->type == 5ULL)               copySz = 24; // FFX_API_DESC_TYPE_OVERRIDE_VERSION
                else if (desc->type == 0x00000007ULL) copySz = 32; // ffxConfigureDescGlobalDebug
                else if (desc->type == 0x0002000BULL) copySz = 32; // FfxConfigureDescFrameGenerationKeyValue
                memcpy(headCopy, desc, copySz);
                ((ffxApiHeader*)headCopy)->pNext = (ffxApiHeader*)cfgCopy;
                std::lock_guard<std::mutex> cfgLk(g_origConfigureMtx);
                return g_origConfigure(context, (const ffxApiHeader*)headCopy);
            }
            {
                std::lock_guard<std::mutex> cfgLk(g_origConfigureMtx);
                return g_origConfigure(context, (const ffxApiHeader*)cfgCopy);
            }
        }
    } else if (!uiRegNode && g_cfgLogCount.fetch_add(1, std::memory_order_relaxed) < 8) {
        logDescChain("ffxConfigure", desc);
    }
    std::lock_guard<std::mutex> cfgLk(g_origConfigureMtx);
    return g_origConfigure(context, desc);
}

ffxReturnCode_t ffxQuery(ffxContext* context, ffxApiHeader* desc) {
    if (g_zeroTouchMode) {
        bool routeToFg = false;
        if (desc && desc->type == 0x00000004ULL) { // ffxQueryDescGetVersions
            uint64_t createType = *(const uint64_t*)((const uint8_t*)desc + 16);
            routeToFg = isFgOrSwapChainType(createType) || (desc->pNext && isFgOrSwapChainChain(desc->pNext));
        } else if (desc && desc->type == 0x00000006ULL) { // ffxQueryGetProviderVersion
            routeToFg = isFgContext(context) || (desc->pNext && isFgOrSwapChainChain(desc->pNext));
        } else {
            routeToFg = isFgOrSwapChainChain(desc) || isFgContext(context);
        }
        if (!routeToFg) {
            ensureZeroTouchHost();
            return g_hostQuery ? g_hostQuery(context, desc) : 1;
        }
    }
    ensureLoaded();
    if (g_monolithicMode && !g_zeroTouchMode) {
        bool routeToFg = false;
        if (desc && desc->type == 0x00000004ULL) { // ffxQueryDescGetVersions
            uint64_t createType = *(const uint64_t*)((const uint8_t*)desc + 16);
            routeToFg = isFgOrSwapChainType(createType) || (desc->pNext && isFgOrSwapChainChain(desc->pNext));
        } else if (desc && desc->type == 0x00000006ULL) { // ffxQueryGetProviderVersion
            routeToFg = isFgContext(context) || (desc->pNext && isFgOrSwapChainChain(desc->pNext));
        } else {
            routeToFg = isFgOrSwapChainChain(desc) || isFgContext(context);
        }
        if (!routeToFg) {
            ensureZeroTouchHost();
            return g_hostQuery ? g_hostQuery(context, desc) : 1;
        }
    }
    if (!g_origQuery) return 1;
    ffxReturnCode_t rc = g_origQuery(context, desc);
    if (g_queryLogCount.fetch_add(1, std::memory_order_relaxed) < 12) {
        logDescChain("ffxQuery", desc);
        if (desc && desc->type == 0x00000004ULL && rc == 0) {
            // ffxQueryDescGetVersions: +16 createDescType, +24 device, +32 outputCount*, +40 versionIds*, +48 versionNames*
            uint64_t createType = *(const uint64_t*)((const uint8_t*)desc + 16);
            void* qDev = *(void* const*)((const uint8_t*)desc + 24);
            uint64_t* pCount = *(uint64_t* const*)((const uint8_t*)desc + 32);
            const uint64_t* pIds = *(const uint64_t* const*)((const uint8_t*)desc + 40);
            uint64_t cnt = pCount ? *pCount : 0;
            logMsg("[RDNA-MLFG] ffxQuery GetVersions: createType=0x%llX dev=%p rc=%u count=%llu\n",
                (unsigned long long)createType, qDev, rc, (unsigned long long)cnt);
            if (pIds && cnt > 0 && cnt <= 8) {
                for (uint64_t i = 0; i < cnt; ++i) {
                    logMsg("[RDNA-MLFG]   version[%llu] = 0x%016llX\n", (unsigned long long)i, (unsigned long long)pIds[i]);
                }
            }
        } else {
            logMsg("[RDNA-MLFG] ffxQuery rc=%u\n", rc);
        }
    }
    return rc;
}

ffxReturnCode_t ffxDispatch(ffxContext* context, const ffxApiHeader* desc) {
    // Fast lock-free routing for Monolithic mode non-FG dispatches (e.g. Upscaler 0x0001xxxx)
    if (g_monolithicMode && desc && !isFgOrSwapChainChain(desc) && !isFgContext(context)) {
        if (g_hostDispatch) return g_hostDispatch(context, desc);
        if (g_zeroTouchMode) {
            ensureZeroTouchHost();
            return g_hostDispatch ? g_hostDispatch(context, desc) : 1;
        }
        ensureLoaded();
        return g_hostDispatch ? g_hostDispatch(context, desc) : 1;
    }
    if (g_origDispatch && !g_isFsr402Core) return g_origDispatch(context, desc);
    // Capture live renderSize, FOV & linearized Z-buffer from PREPARE / PREPARE_V2 (0x00020004 / 0x0002000C)
    if (desc && (desc->type == 0x00020004ULL || desc->type == 0x0002000CULL)) {
        const uint8_t* pr = (const uint8_t*)desc;
        uint32_t rW = *(const uint32_t*)(pr + 40);
        uint32_t rH = *(const uint32_t*)(pr + 44);
        float fovRad = *(const float*)(pr + 80);
        mfg::onTelePrepDispatch(rW, rH, fovRad);
        mfg::onPrepareDispatchDepth(desc);
        mfg::onTracePrepare(desc);
    }
    if (desc && desc->type == 0x00020003ULL) {
        mfg::onTraceFgDispatch(desc);
    }
    // Lock-free hot path once InitializerBuffer FP16 tail is uploaded (zero mutex at 2x!)
    if (g_origDispatch && g_pendingTailUploads.load(std::memory_order_acquire) == 0) {
        if (desc && desc->type == 0x00020003ULL) {
            const uint8_t* dr = (const uint8_t*)desc;
            maybeActivelySyncHudlessState(context, dr[268] != 0, *(const uint64_t*)(dr + 304));
            if (g_cfgTargetBaseFps > 0) pacingWaitTargetFps();
            if (g_cfgEnablePacingStats) recordFgPacingSample();
            return mfg::dispatchFrameGenMfg(context, desc, (uint32_t(*)(void*, const void*))g_origDispatch);
        }
        return g_origDispatch(context, desc);
    }
    ensureLoaded();
    if (g_monolithicMode && !isFgOrSwapChainChain(desc) && !isFgContext(context)) {
        return g_hostDispatch ? g_hostDispatch(context, desc) : 1;
    }
    if (!g_origDispatch) return 1;
    if (!g_isFsr402Core) return g_origDispatch(context, desc);

    // Slow path (first frame only): check if this context still needs InitializerBuffer CopyBufferRegion expanded
    ID3D12GraphicsCommandList* cl = nullptr;
    ID3D12Resource* initDef = nullptr;
    ID3D12Resource* initUp  = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_hookMtx);
        if (context && *context) {
            auto it = g_contexts.find(*context);
            if (it != g_contexts.end() && !it->second.fp16TailUploaded) {
                cl = findCmdListInDispatch(desc);
                if (cl) {
                    initDef = it->second.initDef;
                    initUp  = it->second.initUp;
                }
            }
        }
    }

    if (cl && initDef && initUp) {
        std::lock_guard<std::mutex> lk(g_hookMtx);
        void** clvt = *(void***)cl;
        if (clvt) {
            DWORD oldP = 0;
            BOOL vpOk = VirtualProtect(clvt, 32 * sizeof(void*), PAGE_READWRITE, &oldP);
            auto savedCopy = (decltype(g_origCopyBufferRegion))clvt[15];
            if (vpOk) {
                g_origCopyBufferRegion = savedCopy;
                g_activeCopyDst = initDef;
                g_activeCopySrc = initUp;
                g_didExpandCopy = false;
                g_activeCopyCl.store(cl, std::memory_order_release);
                InterlockedExchangePointer(&clvt[15], (void*)hook_CopyBufferRegion);
            }

            ffxReturnCode_t rc = (desc && desc->type == 0x00020003ULL && (g_neuralScaleActive || intel_xmx::isActive()))
                ? mfg::dispatchFrameGenMfg(context, desc, (uint32_t(*)(void*, const void*))g_origDispatch)
                : g_origDispatch(context, desc);
            if (rc == 0 && desc && desc->type == 0x00020003ULL && !g_neuralScaleActive && !intel_xmx::isActive()) {
                mfg::onSlowPathFgDispatched();
            }

            if (vpOk) {
                g_activeCopyCl.store(nullptr, std::memory_order_release);
                // Only restore clvt[15] if still pointing to our temporary hook (never clobber Intel XMX CL redirect thunk!)
                if (clvt[15] == (void*)hook_CopyBufferRegion) {
                    InterlockedExchangePointer(&clvt[15], (void*)savedCopy);
                }
                VirtualProtect(clvt, 32 * sizeof(void*), oldP, &oldP);
            }

            if (context && *context) {
                auto it = g_contexts.find(*context);
                if (it != g_contexts.end() && !it->second.fp16TailUploaded) {
                    const bool isFgDisp = (desc && desc->type == 0x00020003ULL);
                    if (g_didExpandCopy || isFgDisp) it->second.dispatchTries++;
                    if (g_didExpandCopy || it->second.dispatchTries >= 16) {
                        it->second.fp16TailUploaded = true;
                        mfg::markHotSwapWeightsReady(*context);
                        int prev = g_pendingTailUploads.fetch_sub(1, std::memory_order_acq_rel);
                        if (prev <= 0) g_pendingTailUploads.store(0, std::memory_order_release);
                        if (!g_didExpandCopy) {
                            logMsg("[RDNA-MLFG] WARNING: CopyBufferRegion not observed after 16 FG dispatches; disabling hook for zero-overhead pacing\n");
                        }
                    }
                }
            }
            return rc;
        }
    }

    if (desc && desc->type == 0x00020003ULL) {
        const uint8_t* dr = (const uint8_t*)desc;
        maybeActivelySyncHudlessState(context, dr[268] != 0, *(const uint64_t*)(dr + 304));
        if (g_cfgTargetBaseFps > 0) pacingWaitTargetFps();
        if (g_cfgEnablePacingStats) recordFgPacingSample();
        return mfg::dispatchFrameGenMfg(context, desc, (uint32_t(*)(void*, const void*))g_origDispatch);
    }
    return g_origDispatch(context, desc);
}

int NoExcuseFG_HasMenu() {
    return mfg::isOptiPluginHosted() ? 0 : 1;
}

// ============================================================================
// OptiScaler Plugin SDK Integration (custom/<name>/ffx_fg/amd_fidelityfx_framegeneration_dx12.dll)
// Exposes live Auto/2x-6x MFG, VRR Cap, Quality Guards & RDNA 2 Profiles in OptiScaler's PLUGINS sidebar.
// ============================================================================
static const OptiPluginApi* g_optiFgApi = nullptr;
static OptiPlugin*          g_optiFgPlugin = nullptr;

static void optiFgDrawTab(void*) {
    const OptiPluginApi* api = g_optiFgApi;
    OptiPlugin* plugin = g_optiFgPlugin;
    if (!api || !plugin) return;

    ensureLoaded();
    mfg::OptiFgSnapshot snap{};
    mfg::getOptiUiSnapshot(snap);
    mfg::OverlaySettings cfg = snap.cfg;
    bool tearFree = snap.tearFree;
    bool hudFix = snap.hudFixEnabled;
    int32_t dhMode = std::clamp(snap.disableHudlessCfg, 0, 2);
    const mfg::OverlaySettings origCfg = cfg;
    const bool origTearFree = tearFree;
    const bool origHudFix = hudFix;
    const int32_t origDhMode = dhMode;
    const int32_t origBaseCap = g_cfgTargetBaseFps;
    bool commitDisk = false;

    if (OPTI_API_HAS(api, Section)) {
        char secBuf[96];
        snprintf(secBuf, sizeof(secBuf), "NoExcuse-FG v%s — Multi-Frame Generation", kProductVersion);
        api->Section(secBuf);
    }

    const bool isRdna2     = (snap.archGen == 2 || snap.archGen == 28 || snap.archGen == 29 || snap.archGen == 30);
    const bool isRdna3     = (snap.archGen == 3);
    const bool isRdna4     = (snap.archGen == 4);
    const bool isIntelXmx  = (snap.archGen == 5);
    const bool isIntelSm66 = (snap.archGen == 6);
    const bool isFsr31Mfg  = (snap.archGen == 7);

    if (OPTI_API_HAS(api, TextDisabled)) {
        char stBuf[192];
        const char* archStr = isFsr31Mfg ? "FSR 3.1 [MFG]"
                            : (isIntelXmx ? "Intel Arc [XMX]"
                            : (isIntelSm66 ? "Intel Arc [SM6.6]"
                            : (isRdna4 ? "RDNA 4" : (isRdna2 ? "RDNA 2" : (isRdna3 ? "RDNA 3" : "Detecting")))));
        const char* qcTag = snap.al2Detected ? "Off (AL2 Active)"
            : (snap.realReflexDetected ? "Off (Reflex Active)"
            : (snap.dlssgBridge ? "Host / FlipMeter"
            : ((cfg.llMode == 0) ? "Off"
            : ((snap.llPath == 4 && snap.llActive) ? "Reflex"
            : ((snap.llPath == 2 && snap.llActive) ? "Pxy"
            : ((snap.llPath == 3 && snap.llActive) ? "Fence" : mfg::queueCutModeName(cfg.llMode)))))));
        if (cfg.selectedMode == mfg::MODE_DFG && cfg.dfgAdaptive && snap.adaptiveRatio >= 1.0f && !snap.dlssgBridge) {
            snprintf(stBuf, sizeof(stBuf), "Live: %.2fx (Adapt) | %.1f->%.1f FPS | MLFG %.2fms | QC: %s | %s @ %dHz",
                     snap.adaptiveRatio, snap.baseFps, snap.outFps, snap.mlfgGpuMs, qcTag, archStr, snap.monHz);
        } else {
            snprintf(stBuf, sizeof(stBuf), "Live: %dx | %.1f->%.1f FPS | MLFG %.2fms | QC: %s | %s @ %dHz",
                     snap.activeMult, snap.baseFps, snap.outFps, snap.mlfgGpuMs, qcTag, archStr, snap.monHz);
        }
        api->TextDisabled(stBuf);
    }

    // Live HUDLess diagnostic badge & OptiScaler FGInput/HUDFix guidance (Issue #11 / #20)
    if (snap.hudlessStatus == 2 || snap.hudlessStatus == 5) {
        const char* warnTxt = (snap.hudlessStatus == 2)
            ? "HUDLess: NO (Fallback) - Use OptiScaler FGInput=dlssg or enable HUDFix / Extended HudFix"
            : "HUDLess: NO (Not Provided) - Use OptiScaler FGInput=dlssg or enable HUDFix / Extended HudFix";
        if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.98f, 0.74f, 0.24f, 1.0f, warnTxt);
        else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled(warnTxt);
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip("For cleanest 3x-6x character edges and HUD: set OptiScaler FGInput=dlssg if the game supports DLSSG/Streamline, otherwise enable OptiScaler HUDFix=true (or Extended HudFix).");
        }
    } else if (snap.hudlessStatus == 1) {
        if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.36f, 0.90f, 0.56f, 1.0f, "HUDLess: YES (Clean Native Pipeline)");
        else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled("HUDLess: YES (Clean Native Pipeline)");
    } else if (snap.hudlessStatus == 4) {
        const char* fixTxt = snap.hasUiResource
            ? "HUDLess: HUD-FIX Active (RegisterUiResourceDX12)"
            : "HUDLess: HUD-FIX Active (PresentCallback)";
        if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.45f, 0.84f, 0.98f, 1.0f, fixTxt);
        else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled(fixTxt);
    }

    const char* fgModes[6] = { "Auto (Adaptive / Dynamic)", "2x", "3x", "4x", "5x", "6x" };
    int32_t fgIdx = (cfg.selectedMode == mfg::MODE_DFG) ? 0 : std::clamp(cfg.selectedMode - 1, 1, 5);
    if (snap.dlssgBridge) {
        int32_t liveIdx = std::clamp(snap.activeMult - 1, 1, 5);
        if (OPTI_API_HAS(api, Disabled)) api->Disabled(true);
        if (OPTI_API_HAS(api, Combo)) api->Combo("FG Mode##ne_fg_mode", &liveIdx, fgModes, 6, nullptr);
        if (OPTI_API_HAS(api, Disabled)) api->Disabled(false);
        if (OPTI_API_HAS(api, SameLine)) api->SameLine();
        if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.58f, 0.78f, 0.98f, 1.0f, "Controlled by OptiScaler DLSSG");
        else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled("Controlled by OptiScaler DLSSG");
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip("In DLSSG / FlipMeter mode, set the multiplier in OptiScaler's Frame Generation -> DLSSG Settings.");
        }
    } else if (OPTI_API_HAS(api, Combo) && api->Combo("FG Mode##ne_fg_mode", &fgIdx, fgModes, 6, nullptr)) {
        const int newMode = (fgIdx == 0) ? mfg::MODE_DFG : (fgIdx + 1);
        if (newMode != cfg.selectedMode) {
            cfg.selectedMode = newMode;
            if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "FgMode", cfg.selectedMode);
            commitDisk = true;
        }
    }

    if (!snap.dlssgBridge && cfg.selectedMode == mfg::MODE_DFG) {
        const char* autoModes[2] = { "Adaptive (Fractional 1.0x-6.0x)", "Tier (Integer 2x-6x)" };
        int32_t amIdx = cfg.dfgAdaptive ? 0 : 1;
        if (OPTI_API_HAS(api, Combo) && api->Combo("Auto Mode##ne_fg_dfg_adapt", &amIdx, autoModes, 2, nullptr)) {
            const bool newAdapt = (amIdx == 0);
            if (newAdapt != cfg.dfgAdaptive) {
                cfg.dfgAdaptive = newAdapt;
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "DfgAdaptive", cfg.dfgAdaptive);
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("Auto Target Monitor Hz##ne_fg_dfg_auto", &cfg.dfgAuto)) {
            if (cfg.dfgAuto != origCfg.dfgAuto) {
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "DfgAuto", cfg.dfgAuto);
                commitDisk = true;
            }
        }
        if (!cfg.dfgAuto) {
            int32_t tgt = cfg.dfgTargetFps;
            if (OPTI_API_HAS(api, SliderInt) && api->SliderInt("Target Output FPS##ne_fg_dfg_tgt", &tgt, 60, 360, "%d FPS")) {
                if (tgt != cfg.dfgTargetFps) {
                    cfg.dfgTargetFps = tgt;
                    if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "DfgTargetFps", tgt);
                    if (!OPTI_API_HAS(api, ItemDeactivatedAfterEdit)) commitDisk = true;
                }
            }
            if (OPTI_API_HAS(api, ItemDeactivatedAfterEdit) && api->ItemDeactivatedAfterEdit()) {
                commitDisk = true;
            }
        }
    }

    if (OPTI_API_HAS(api, Section)) api->Section("VRR Cap & Presentation");

    if (snap.dlssgBridge) {
        if (OPTI_API_HAS(api, TextDisabled)) {
            api->TextDisabled("SwapChain pacing & frame limit are managed by OptiScaler / FlipMeter in DLSSG mode.");
        }
    } else {
        const char* vrrItems[3] = { "Manual Hz", "Auto (Monitor Hz)", "Off (Uncapped)" };
        int32_t vrrIdx = std::clamp(cfg.vrrMode, 0, 2);
        if (OPTI_API_HAS(api, Combo) && api->Combo("VRR Cap##ne_fg_vrr", &vrrIdx, vrrItems, 3, nullptr)) {
            if (vrrIdx != cfg.vrrMode) {
                cfg.vrrMode = vrrIdx;
                if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "VrrMode", vrrIdx);
                commitDisk = true;
            }
        }
        if (cfg.vrrMode == mfg::VRR_MANUAL) {
            int32_t mhz = cfg.vrrManualHz;
            if (OPTI_API_HAS(api, SliderInt) && api->SliderInt("Manual VRR Hz##ne_fg_vrr_hz", &mhz, 30, 360, "%d Hz")) {
                if (mhz != cfg.vrrManualHz) {
                    cfg.vrrManualHz = mhz;
                    if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "ManualVrrHz", mhz);
                    if (!OPTI_API_HAS(api, ItemDeactivatedAfterEdit)) commitDisk = true;
                }
            }
            if (OPTI_API_HAS(api, ItemDeactivatedAfterEdit) && api->ItemDeactivatedAfterEdit()) {
                commitDisk = true;
            }
        }
        {
            int32_t baseCap = g_cfgTargetBaseFps;
            if (OPTI_API_HAS(api, SliderInt) && api->SliderInt("Base FPS Cap (0=Off)##ne_fg_basecap", &baseCap, 0, 240, baseCap > 0 ? "%d Base FPS" : "Off")) {
                const int32_t clampedCap = std::clamp(baseCap, 0, 360);
                if (clampedCap != g_cfgTargetBaseFps) {
                    g_cfgTargetBaseFps = clampedCap;
                    g_pacerNextQpc.QuadPart = 0;
                    mfg::setTargetBaseFps(g_cfgTargetBaseFps);
                    if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "TargetBaseFps", g_cfgTargetBaseFps);
                    if (!OPTI_API_HAS(api, ItemDeactivatedAfterEdit)) commitDisk = true;
                }
            }
            if (OPTI_API_HAS(api, ItemDeactivatedAfterEdit) && api->ItemDeactivatedAfterEdit()) {
                commitDisk = true;
            }
            if (OPTI_API_HAS(api, ItemTooltip)) {
                api->ItemTooltip("Game-thread pacer-synced frame limiter (0 = Off). Prefer NoExcuse-FG VRR Cap or Base FPS Cap over OptiScaler's Frame Rate Limit for lowest latency & smooth 1/N pacing.");
            }
        }
        if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("Tear-Free Mailbox##ne_fg_tearfree", &tearFree)) {
            if (tearFree != origTearFree) {
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "TearFree", tearFree);
                commitDisk = true;
            }
        }
    }

    if (!isFsr31Mfg) {
        if (OPTI_API_HAS(api, Section)) api->Section("Image Quality Guards (Opt-In)");

        if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("Depth-Aware Disocclusion##ne_fg_depth", &cfg.depthAware)) {
            if (cfg.depthAware != origCfg.depthAware) {
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "DepthAware", cfg.depthAware);
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("Halo Guard (2x-6x)##ne_fg_halo", &cfg.fgGuard)) {
            if (cfg.fgGuard != origCfg.fgGuard) {
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "HaloGuard", cfg.fgGuard);
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("Anti-Ghost (2x-6x)##ne_fg_antighost", &cfg.antiGhost)) {
            if (cfg.antiGhost != origCfg.antiGhost) {
                if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "AntiGhost", cfg.antiGhost);
                commitDisk = true;
            }
        }
    }

    if (OPTI_API_HAS(api, Section)) api->Section("Low Latency (QueueCut)");
    if (snap.al2Detected || snap.realReflexDetected || snap.dlssgBridge) {
        const char* qcItemsLocked[4] = { "Off", "Auto (Recommended)", "Conservative", "Aggressive" };
        int32_t lockedIdx = 0;
        if (OPTI_API_HAS(api, Disabled)) api->Disabled(true);
        if (OPTI_API_HAS(api, Combo)) api->Combo("QueueCut##ne_fg_qc", &lockedIdx, qcItemsLocked, 4, nullptr);
        if (OPTI_API_HAS(api, Disabled)) api->Disabled(false);
        if (OPTI_API_HAS(api, SameLine)) api->SameLine();
        const char* lockBadge = snap.al2Detected ? "AL2 Active"
            : (snap.realReflexDetected ? "Reflex Active" : "Host / FlipMeter");
        if (OPTI_API_HAS(api, TextColored)) {
            if (snap.al2Detected || snap.realReflexDetected) api->TextColored(0.98f, 0.72f, 0.22f, 1.0f, lockBadge);
            else                                             api->TextColored(0.58f, 0.78f, 0.98f, 1.0f, lockBadge);
        } else if (OPTI_API_HAS(api, TextDisabled)) {
            api->TextDisabled(lockBadge);
        }
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip(snap.al2Detected
                ? "QueueCut is locked Off while native AMD Anti-Lag 2 is active in-game (zero conflict)."
                : (snap.realReflexDetected
                    ? "QueueCut is locked Off while native hardware NVIDIA Reflex is active (zero conflict)."
                    : "QueueCut is managed by the host SwapChain in DLSSG / FlipMeter mode (no SwapChain hook)."));
        }
    } else {
        const char* qcItems[4] = { "Off", "Auto (Recommended)", "Conservative", "Aggressive" };
        int32_t qcIdx = std::clamp(cfg.llMode, 0, 3);
        if (OPTI_API_HAS(api, Combo) && api->Combo("QueueCut##ne_fg_qc", &qcIdx, qcItems, 4, nullptr)) {
            if (qcIdx != cfg.llMode) {
                cfg.llMode = qcIdx;
                if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "QueueCut", qcIdx);
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip("Cuts render-queue input latency (binds directly to Reflex/PCL Sleep when available, cleanly taking over OptiScaler fakenvapi; automatically yields to native AL2 & real NVIDIA Reflex).");
        }
    }

    if (isRdna2) {
        if (OPTI_API_HAS(api, Section)) api->Section("RDNA 2 Speed Profile");
        const char* r2Items[4] = { "Native (FP16 100%)", "Quality (INT8 100%)", "Balanced (INT8 100%)", "Fast (INT8 Scaled)" };
        int32_t r2Idx = std::clamp(cfg.rdna2Int8, 0, 3);
        if (OPTI_API_HAS(api, Combo) && api->Combo("RDNA 2 Profile##ne_fg_r2", &r2Idx, r2Items, 4, nullptr)) {
            if (r2Idx != cfg.rdna2Int8) {
                cfg.rdna2Int8 = r2Idx;
                if (r2Idx < 3) cfg.neuralScale = 0;
                if (OPTI_API_HAS(api, SetInt)) {
                    api->SetInt(plugin, "Rdna2Profile", r2Idx);
                    api->SetInt(plugin, "NeuralScale", cfg.neuralScale);
                }
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip("Balanced (INT8 100%) recommended on RX 6800/6900 XT (1440p); Fast (75%) on RX 6600/6700 XT or 4K. Native FP16 is slowest (~2.5x heavier).");
        }
        if (cfg.rdna2Int8 == 3) {
            const char* scItems[2] = { "75% (Auto / Balanced)", "50% (Performance)" };
            int32_t scIdx = (cfg.neuralScale == 50) ? 1 : 0;
            if (OPTI_API_HAS(api, Combo) && api->Combo("Neural Scale (Fast)##ne_fg_r2_sc", &scIdx, scItems, 2, nullptr)) {
                const int newScale = (scIdx == 1) ? 50 : 75;
                if (newScale != cfg.neuralScale) {
                    cfg.neuralScale = newScale;
                    if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "NeuralScale", cfg.neuralScale);
                    commitDisk = true;
                }
            }
        }
    } else if (isRdna3 || isIntelXmx) {
        if (OPTI_API_HAS(api, Section)) api->Section(isIntelXmx ? "Intel Arc XMX Neural Scale" : "RDNA 3 Neural Resolution Scale");
        const char* scItems[3] = { "100% (Native)", "75% (Quality)", "50% (Performance)" };
        int32_t scIdx = (cfg.neuralScale == 50) ? 2 : ((cfg.neuralScale == 75) ? 1 : 0);
        if (OPTI_API_HAS(api, Combo) && api->Combo("Neural Scale##ne_fg_r3_sc", &scIdx, scItems, 3, nullptr)) {
            const int newScale = (scIdx == 2) ? 50 : ((scIdx == 1) ? 75 : 100);
            if (newScale != cfg.neuralScale) {
                cfg.neuralScale = newScale;
                if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "NeuralScale", cfg.neuralScale);
                commitDisk = true;
            }
        }
    }

    if (OPTI_API_HAS(api, Section)) api->Section("HUD & Diagnostics");
    if (OPTI_API_HAS(api, Checkbox) && api->Checkbox("HUD-FIX (3x-6x UI Transfer)##ne_fg_hudfix", &hudFix)) {
        if (hudFix != origHudFix) {
            if (OPTI_API_HAS(api, SetBool)) api->SetBool(plugin, "HudFix", hudFix);
            commitDisk = true;
        }
    }
    if (OPTI_API_HAS(api, ItemTooltip)) {
        api->ItemTooltip("Transfers UI onto 3x-6x extra frames for games using PresentCallback or RegisterUiResourceDX12.");
    }
    {
        const char* dhItems[3] = { "Auto (Guard)", "Force Off (Use Present)", "Keep Game HUDLess" };
        if (OPTI_API_HAS(api, Combo) && api->Combo("HUDLess Mode##ne_fg_dh", &dhMode, dhItems, 3, nullptr)) {
            if (dhMode != origDhMode) {
                if (OPTI_API_HAS(api, SetInt)) api->SetInt(plugin, "DisableHudless", dhMode);
                commitDisk = true;
            }
        }
        if (OPTI_API_HAS(api, ItemTooltip)) {
            api->ItemTooltip("Auto detects all-black/broken HUDLess buffers automatically. Keep forces game HUDLess untouched.");
        }
    }
    if (OPTI_API_HAS(api, Button) && api->Button("Collect Log##ne_fg_collectlog")) {
        mfg::triggerOptiCollectLog();
    }
    if (OPTI_API_HAS(api, ItemTooltip)) {
        api->ItemTooltip("Creates a single NoExcuse_Diag_*.zip support bundle in the game folder (async, zero stutter).");
    }
    if (snap.collectLogState > 0) {
        if (OPTI_API_HAS(api, SameLine)) api->SameLine();
        if (snap.collectLogState == 1) {
            if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled("Saving...");
        } else if (snap.collectLogState == 2) {
            if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.36f, 0.90f, 0.56f, 1.0f, "Saved!");
            else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled("Saved!");
        } else if (snap.collectLogState == 3) {
            if (OPTI_API_HAS(api, TextColored)) api->TextColored(0.96f, 0.36f, 0.36f, 1.0f, "Failed");
            else if (OPTI_API_HAS(api, TextDisabled)) api->TextDisabled("Failed");
        }
    }

    const bool anyDiff =
        (cfg.selectedMode != origCfg.selectedMode) ||
        (cfg.dfgAdaptive  != origCfg.dfgAdaptive)  ||
        (cfg.dfgAuto      != origCfg.dfgAuto)      ||
        (cfg.dfgTargetFps != origCfg.dfgTargetFps) ||
        (cfg.vrrMode      != origCfg.vrrMode)      ||
        (cfg.vrrManualHz  != origCfg.vrrManualHz)  ||
        (cfg.depthAware   != origCfg.depthAware)   ||
        (cfg.fgGuard      != origCfg.fgGuard)      ||
        (cfg.antiGhost    != origCfg.antiGhost)    ||
        (cfg.llMode       != origCfg.llMode)       ||
        (cfg.rdna2Int8    != origCfg.rdna2Int8)    ||
        (cfg.neuralScale  != origCfg.neuralScale)  ||
        (tearFree         != origTearFree)         ||
        (hudFix           != origHudFix)           ||
        (dhMode           != origDhMode)           ||
        (g_cfgTargetBaseFps != origBaseCap);

    if (OPTI_API_HAS(api, Spacing)) api->Spacing();
    const bool clickedSave = OPTI_API_HAS(api, Button) && api->Button("Save Settings##ne_fg_save");
    if (anyDiff || commitDisk || clickedSave) {
        const bool persistDisk = commitDisk || clickedSave;
        mfg::applyOptiUiSettings(cfg, tearFree, hudFix ? 1 : 0, dhMode, persistDisk);
        if (persistDisk && OPTI_API_HAS(api, SaveSettings)) {
            api->SaveSettings(plugin);
        }
    }
}

bool OptiPluginInit(const OptiPluginApi* api, OptiPlugin* plugin) {
    if (!api || !plugin || !OPTI_API_HAS(api, RegisterTab)) return false;
    g_optiFgApi = api;
    g_optiFgPlugin = plugin;
    ensureLoaded();

    mfg::OptiFgSnapshot snap{};
    mfg::getOptiUiSnapshot(snap);
    mfg::OverlaySettings cfg = snap.cfg;
    bool tearFree = snap.tearFree;
    bool hudFix = snap.hudFixEnabled;
    int32_t dhMode = std::clamp(snap.disableHudlessCfg, 0, 2);
    bool loadedAny = false;

    if (OPTI_API_HAS(api, GetInt)) {
        int32_t v = api->GetInt(plugin, "FgMode", -999);
        if (v == mfg::MODE_DFG || (v >= 2 && v <= 6)) { cfg.selectedMode = v; loadedAny = true; }
        v = api->GetInt(plugin, "VrrMode", -999);
        if (v >= 0 && v <= 2) { cfg.vrrMode = v; loadedAny = true; }
        v = api->GetInt(plugin, "ManualVrrHz", -999);
        if (v >= 30 && v <= 600) { cfg.vrrManualHz = v; loadedAny = true; }
        v = api->GetInt(plugin, "DfgTargetFps", -999);
        if (v >= 40 && v <= 600) { cfg.dfgTargetFps = v; loadedAny = true; }
        v = api->GetInt(plugin, "Rdna2Profile", -999);
        if (v >= 0 && v <= 3) { cfg.rdna2Int8 = v; loadedAny = true; }
        v = api->GetInt(plugin, "NeuralScale", -999);
        if (v == 0 || v == 50 || v == 75 || v == 100) { cfg.neuralScale = v; loadedAny = true; }
        v = api->GetInt(plugin, "QueueCut", -999);
        if (v < 0 || v > 3) v = api->GetInt(plugin, "NoExcuseLL", -999);
        if (v >= 0 && v <= 3) { cfg.llMode = v; loadedAny = true; }
        v = api->GetInt(plugin, "TargetBaseFps", -999);
        if (v >= 0 && v <= 360) { g_cfgTargetBaseFps = v; g_pacerNextQpc.QuadPart = 0; mfg::setTargetBaseFps(v); }
        v = api->GetInt(plugin, "DisableHudless", -999);
        if (v >= 0 && v <= 2) { dhMode = v; loadedAny = true; }
    }
    if (OPTI_API_HAS(api, GetBool)) {
        bool b = api->GetBool(plugin, "DfgAuto", cfg.dfgAuto);
        if (b != cfg.dfgAuto) { cfg.dfgAuto = b; loadedAny = true; }
        bool ba = api->GetBool(plugin, "DfgAdaptive", cfg.dfgAdaptive);
        if (ba != cfg.dfgAdaptive) { cfg.dfgAdaptive = ba; loadedAny = true; }
        b = api->GetBool(plugin, "TearFree", tearFree);
        if (b != tearFree) { tearFree = b; loadedAny = true; }
        b = api->GetBool(plugin, "DepthAware", cfg.depthAware);
        if (b != cfg.depthAware) { cfg.depthAware = b; loadedAny = true; }
        b = api->GetBool(plugin, "HaloGuard", cfg.fgGuard);
        if (b != cfg.fgGuard) { cfg.fgGuard = b; loadedAny = true; }
        b = api->GetBool(plugin, "AntiGhost", cfg.antiGhost);
        if (b != cfg.antiGhost) { cfg.antiGhost = b; loadedAny = true; }
        b = api->GetBool(plugin, "HudFix", hudFix);
        if (b != hudFix) { hudFix = b; loadedAny = true; }
    }
    if (loadedAny) {
        mfg::applyOptiUiSettings(cfg, tearFree, hudFix ? 1 : 0, dhMode);
    }

    bool ok = api->RegisterTab(plugin, "NoExcuse-FG", "FSR 4 ML Frame Generation (Auto / 2x-6x)", &optiFgDrawTab, nullptr);
    if (ok) {
        HMODULE hOptiMod = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(api->RegisterTab), &hOptiMod);
        mfg::setOptiPluginHosted(true, hOptiMod);
        logMsg("[RDNA-MLFG] OptiScaler plugin tab registered -> built-in [Home] overlay menu suppressed\n");
        if (OPTI_API_HAS(api, Log)) {
            char regMsg[128];
            snprintf(regMsg, sizeof(regMsg), "NoExcuse-FG v%s OptiScaler plugin tab registered.", kProductVersion);
            api->Log(plugin, OptiLog_Info, regMsg);
        }
    }
    return ok;
}

// ============================================================================
// NVNGX DLSSG Bridge Exports (OptiScaler custom/<name>/dlssg/ & RDNA 4 Flip Meter 2x-6x)
// ============================================================================
static void dlssgDestroyFfxCtxLocked() {
    if (dlssg_bridge::g_dlssg.ffxCtx) {
        ffxDestroyContext(&dlssg_bridge::g_dlssg.ffxCtx, nullptr);
        dlssg_bridge::g_dlssg.ffxCtx = nullptr;
    }
    dlssg_bridge::g_dlssg.ctxWidth = 0;
    dlssg_bridge::g_dlssg.ctxHeight = 0;
    dlssg_bridge::g_dlssg.ctxMaxRenderW = 0;
    dlssg_bridge::g_dlssg.ctxMaxRenderH = 0;
    dlssg_bridge::g_dlssg.ctxFormat = DXGI_FORMAT_UNKNOWN;
    dlssg_bridge::g_dlssg.ctxHudlessFfxFmt = 0;
    dlssg_bridge::g_dlssg.ctxFlags = 0;
    dlssg_bridge::g_dlssg.copyMismatchLogged = false;
    dlssg_bridge::g_dlssg.hudlessMismatchLogged = false;
    dlssg_bridge::g_dlssg.historyLost = true;
    dlssg_bridge::g_dlssg.emaEvalDtMs = 0.0;
    dlssg_bridge::releaseScratchLocked();
    mfg::setDlssgBridgeMode(false, 2);
}

static dlssg_bridge::NVSDK_NGX_Result dlssgGetCurrentSettingsCb(
    dlssg_bridge::NVSDK_NGX_Handle* InHandle,
    dlssg_bridge::NgxParam* InParameters)
{
    if (!InHandle || !InParameters) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    dlssg_bridge::ngxSetI(InParameters, "DLSSG.MustCallEval", 1);
    dlssg_bridge::ngxSetI(InParameters, "DLSSG.BurstCaptureRunning", 0);
    return dlssg_bridge::NGX_SUCCESS;
}

static dlssg_bridge::NVSDK_NGX_Result dlssgEstimateVramCb(
    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    size_t* EstimatedSize)
{
    if (EstimatedSize) *EstimatedSize = 300ULL * 1024ULL * 1024ULL;
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_Init_Ext(
    unsigned long long /*InApplicationId*/,
    const wchar_t* /*InApplicationDataPath*/,
    ID3D12Device* InDevice,
    uint32_t /*InSDKVersion*/,
    const void* /*InParameters*/)
{
    ensureLoaded();
    if (!InDevice) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
    if (dlssg_bridge::g_dlssg.device && dlssg_bridge::g_dlssg.device != InDevice) {
        dlssgDestroyFfxCtxLocked();
        dlssg_bridge::releaseRegionConvertLocked();
        dlssg_bridge::g_dlssg.device->Release();
        dlssg_bridge::g_dlssg.device = nullptr;
    }
    if (!dlssg_bridge::g_dlssg.device) {
        InDevice->AddRef();
        dlssg_bridge::g_dlssg.device = InDevice;
    }
    QueryPerformanceFrequency(&dlssg_bridge::g_dlssg.qpcFreq);
    dlssg_bridge::g_dlssg.initialized = true;
    logMsg("[RDNA-MLFG] DLSSG-BRIDGE: NVSDK_NGX_D3D12_Init_Ext OK (device=%p, maxMultiFrame=5 -> 6x FlipMeter ready)\n", InDevice);
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_Init(
    unsigned long long InApplicationId,
    const wchar_t* InApplicationDataPath,
    ID3D12Device* InDevice,
    uint32_t InSDKVersion)
{
    return NVSDK_NGX_D3D12_Init_Ext(InApplicationId, InApplicationDataPath, InDevice, InSDKVersion, nullptr);
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_Shutdown1(ID3D12Device* /*InDevice*/) {
    std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
    dlssgDestroyFfxCtxLocked();
    dlssg_bridge::releaseRegionConvertLocked();
    if (dlssg_bridge::g_dlssg.device) {
        dlssg_bridge::g_dlssg.device->Release();
        dlssg_bridge::g_dlssg.device = nullptr;
    }
    dlssg_bridge::g_dlssg.featureActive = false;
    dlssg_bridge::g_dlssg.initialized = false;
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_Shutdown() {
    return NVSDK_NGX_D3D12_Shutdown1(nullptr);
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_GetScratchBufferSize(
    uint32_t /*InFeatureId*/,
    const dlssg_bridge::NgxParam* /*InParameters*/,
    size_t* OutSizeInBytes)
{
    if (OutSizeInBytes) *OutSizeInBytes = 0;
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_GetFeatureRequirements(
    IDXGIAdapter* /*Adapter*/,
    const void* /*FeatureDiscoveryInfo*/,
    dlssg_bridge::NVSDK_NGX_FeatureRequirement* OutSupported)
{
    if (!OutSupported) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    memset(OutSupported, 0, sizeof(*OutSupported));
    OutSupported->FeatureSupported = 0; // Supported
    OutSupported->MinHWArchitecture = 0;
    snprintf(OutSupported->MinOSVersion, sizeof(OutSupported->MinOSVersion), "10.0.19041");
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_PopulateParameters_Impl(dlssg_bridge::NgxParam* InParameters) {
    ensureLoaded();
    if (!InParameters) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    dlssg_bridge::ngxSetI(InParameters, "FrameGeneration.Available", 1);
    dlssg_bridge::ngxSetI(InParameters, "FrameGeneration.NeedsUpdatedDriver", 0);
    dlssg_bridge::ngxSetI(InParameters, "FrameGeneration.FeatureInitResult", 1);
    dlssg_bridge::ngxSetUI(InParameters, "DLSSG.MultiFrameCountMax", 5u); // 2x..6x FlipMeter support
    dlssg_bridge::ngxSetPtr(InParameters, "DLSSG.GetCurrentSettingsCallback", reinterpret_cast<void*>(&dlssgGetCurrentSettingsCb));
    dlssg_bridge::ngxSetPtr(InParameters, "DLSSG.EstimateVRAMCallback", reinterpret_cast<void*>(&dlssgEstimateVramCb));
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_AllocateParameters(dlssg_bridge::NgxParam** OutParameters) {
    ensureLoaded();
    if (!OutParameters) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    dlssg_bridge::NgxParam* p = dlssg_bridge::createParamBag();
    if (!p) {
        *OutParameters = nullptr;
        return dlssg_bridge::NGX_FAIL_PLATFORM_ERROR;
    }
    *OutParameters = p;
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_GetCapabilityParameters(dlssg_bridge::NgxParam** OutParameters) {
    ensureLoaded();
    if (!OutParameters) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    dlssg_bridge::NgxParam* p = dlssg_bridge::createParamBag();
    if (!p) {
        *OutParameters = nullptr;
        return dlssg_bridge::NGX_FAIL_PLATFORM_ERROR;
    }
    NVSDK_NGX_D3D12_PopulateParameters_Impl(p);
    *OutParameters = p;
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_GetParameters(dlssg_bridge::NgxParam** OutParameters) {
    return NVSDK_NGX_D3D12_GetCapabilityParameters(OutParameters);
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_DestroyParameters(dlssg_bridge::NgxParam* InParameters) {
    return dlssg_bridge::destroyParamBag(InParameters);
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_CreateFeature(
    ID3D12GraphicsCommandList* InCmdList,
    uint32_t InFeatureID,
    dlssg_bridge::NgxParam* InParameters,
    dlssg_bridge::NVSDK_NGX_Handle** OutHandle)
{
    ensureLoaded();
    if (InFeatureID != dlssg_bridge::NGX_FEATURE_FRAME_GENERATION || !OutHandle) {
        return dlssg_bridge::NGX_FAIL_FEATURE_UNSUPP;
    }
    std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
    if ((!dlssg_bridge::g_dlssg.initialized || !dlssg_bridge::g_dlssg.device) && InCmdList) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(InCmdList->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
            dlssg_bridge::g_dlssg.device = dev; // owns ref from GetDevice
            QueryPerformanceFrequency(&dlssg_bridge::g_dlssg.qpcFreq);
            dlssg_bridge::g_dlssg.initialized = true;
        }
    }
    if (!dlssg_bridge::g_dlssg.initialized || !dlssg_bridge::g_dlssg.device) {
        return dlssg_bridge::NGX_FAIL_NOT_INITIALIZED;
    }
    unsigned int bbFmt = 0;
    if (InParameters) dlssg_bridge::ngxGetUI(InParameters, "DLSSG.BackbufferFormat", bbFmt, 0u);
    dlssg_bridge::g_dlssg.featureActive = true;
    dlssg_bridge::g_dlssg.historyLost = true;
    dlssg_bridge::g_dlssg.hdrLumQueried = false;
    dlssg_bridge::g_dlssg.copyMismatchLogged = false;
    dlssg_bridge::g_dlssg.hudlessMismatchLogged = false;
    dlssg_bridge::g_dlssg.lastFrameId = 0xFFFFFFFFu;
    dlssg_bridge::g_dlssg.lastEvalQpc = 0;
    dlssg_bridge::g_dlssg.emaEvalDtMs = 0.0;
    dlssg_bridge::g_dlssg.camTracker.reset();
    *OutHandle = &dlssg_bridge::g_dlssg.handle;
    logMsg("[RDNA-MLFG] DLSSG-BRIDGE: NVSDK_NGX_D3D12_CreateFeature OK (fmt=%u, handle=0x%X)\n",
           bbFmt, dlssg_bridge::g_dlssg.handle.Id);
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_ReleaseFeature(dlssg_bridge::NVSDK_NGX_Handle* InHandle) {
    if (!InHandle) return dlssg_bridge::NGX_SUCCESS;
    std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
    dlssgDestroyFfxCtxLocked();
    dlssg_bridge::g_dlssg.featureActive = false;
    logMsg("[RDNA-MLFG] DLSSG-BRIDGE: NVSDK_NGX_D3D12_ReleaseFeature OK\n");
    return dlssg_bridge::NGX_SUCCESS;
}

dlssg_bridge::NVSDK_NGX_Result NVSDK_NGX_D3D12_EvaluateFeature(
    ID3D12GraphicsCommandList* InCmdList,
    const dlssg_bridge::NVSDK_NGX_Handle* InFeatureHandle,
    dlssg_bridge::NgxParam* InParameters,
    void* /*InCallback*/)
{
    if (!InCmdList || !InFeatureHandle || !InParameters) {
        return dlssg_bridge::NGX_FAIL_INVALID_PARAM;
    }
    std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
    if (!dlssg_bridge::g_dlssg.initialized || !dlssg_bridge::g_dlssg.device || !dlssg_bridge::g_dlssg.featureActive) {
        return dlssg_bridge::NGX_FAIL_NOT_INITIALIZED;
    }

    ID3D12Resource* backbuffer = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.Backbuffer");
    ID3D12Resource* output     = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.OutputInterpolated");
    ID3D12Resource* outputReal = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.OutputReal");
    ID3D12Resource* depth      = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.Depth");
    ID3D12Resource* mvecs      = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.MVecs");
    ID3D12Resource* hudless    = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.HUDLess");
    if (!backbuffer || !output) return dlssg_bridge::NGX_FAIL_INVALID_PARAM;

    unsigned int multiCount = 1u, multiIndex = 1u, frameIdUI = 0u;
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.MultiFrameCount", multiCount, 1u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.MultiFrameIndex", multiIndex, 1u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.BackbufferFrameID", frameIdUI, 0u);
    if (multiCount < 1u) multiCount = 1u;
    if (multiCount > 5u) multiCount = 5u;
    if (multiIndex < 1u) multiIndex = 1u;

    const D3D12_RESOURCE_DESC bbDesc  = backbuffer->GetDesc();
    const D3D12_RESOURCE_DESC outDesc = output->GetDesc();
    // OptiScaler FlipMeterSwapChain & Streamline pass UAV-capable OutputInterpolated in UNORDERED_ACCESS;
    // non-UAV targets cannot enter UNORDERED_ACCESS in DX12 and remain in COMMON.
    const bool outHasUav = (outDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;
    const D3D12_RESOURCE_STATES outState = outHasUav
        ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
        : D3D12_RESOURCE_STATE_COMMON;

    auto copyRealOutputIfNeeded = [&]() {
        if (outputReal && outputReal != backbuffer) {
            const D3D12_RESOURCE_DESC realDesc = outputReal->GetDesc();
            const D3D12_RESOURCE_STATES realState = (realDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
                ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                : D3D12_RESOURCE_STATE_COMMON;
            dlssg_bridge::safeCopyTexture(
                InCmdList,
                outputReal, realState, realState,
                backbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    };
    auto finishFallbackPassthrough = [&]() {
        bool fmtMismatch = false;
        dlssg_bridge::safeCopyTexture(
            InCmdList,
            output,     outState, outState,
            backbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            &fmtMismatch);
        copyRealOutputIfNeeded();
        mfg::clearLastDlssgExtraFrames();
        mfg::setDlssgCustomTime(false, 0.5f);
        dlssg_bridge::g_dlssg.historyLost = true;
    };

    // Extra frames (MultiFrameIndex 2..5): zero MLFG re-execution, fast safe GPU copy from pass190_multi extraRing!
    if (multiIndex >= 2u) {
        ID3D12Resource* extra = mfg::getLastDlssgExtraFrame((int)(multiIndex - 2u));
        bool fmtMismatch = false;
        if (extra) {
            dlssg_bridge::safeCopyTexture(
                InCmdList,
                output, outState, outState,
                extra,  D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON,
                &fmtMismatch);
        } else {
            // Reset/fallback frame: cleanly copy backbuffer so FlipMeter never displays an uninitialized texture
            dlssg_bridge::safeCopyTexture(
                InCmdList,
                output,     outState, outState,
                backbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                &fmtMismatch);
        }
        if (fmtMismatch && !dlssg_bridge::g_dlssg.copyMismatchLogged) {
            dlssg_bridge::g_dlssg.copyMismatchLogged = true;
            const D3D12_RESOURCE_DESC srcD = (extra ? extra : backbuffer)->GetDesc();
            logMsg("[RDNA-MLFG] DLSSG-BRIDGE: Skipping incompatible GPU copy (src=%llux%u fmt=%u -> dst=%llux%u fmt=%u)\n",
                   (unsigned long long)srcD.Width, srcD.Height, (unsigned)srcD.Format,
                   (unsigned long long)outDesc.Width, outDesc.Height, (unsigned)outDesc.Format);
        }
        copyRealOutputIfNeeded();
        return dlssg_bridge::NGX_SUCCESS;
    }

    // Streamline / OptiScaler disable interpolation or omit depth/MVs in menus, loading screens, and cutscenes:
    // repeat the real backbuffer, invalidate extraRing history, and return NGX_SUCCESS so Streamline never stops!
    unsigned int enableInterp = 1u;
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.EnableInterp", enableInterp, 1u);
    if (enableInterp == 0u || !depth || !mvecs) {
        finishFallbackPassthrough();
        return dlssg_bridge::NGX_SUCCESS;
    }

    // MultiFrameIndex == 1: run 1 MLFG inference + fused pass190_multi for mult = multiCount + 1 (2x..6x)
    const uint32_t dispW = (uint32_t)bbDesc.Width;
    const uint32_t dispH = (uint32_t)bbDesc.Height;
    const DXGI_FORMAT dispFmt = bbDesc.Format;
    const dlssg_bridge::InputRect displayRect{ 0, 0, dispW, dispH };

    unsigned int depthInv = 0u, hdrFlag = 0u, resetFlag = 0u, mvJitter = 0u, mvDilated = 0u;
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.DepthInverted", depthInv, 0u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.ColorBuffersHDR", hdrFlag, 0u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.Reset", resetFlag, 0u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.MvecJittered", mvJitter, 0u);
    dlssg_bridge::ngxGetUI(InParameters, "DLSSG.MvecDilated", mvDilated, 0u);

    float jitX = 0.0f, jitY = 0.0f, mvScaleX = 1.0f, mvScaleY = 1.0f;
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.JitterOffsetX", jitX, 0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.JitterOffsetY", jitY, 0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.MvecScaleX", mvScaleX, 1.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.MvecScaleY", mvScaleY, 1.0f);

    // Resolve camera frustum (preferring DLSSG.CameraViewToClip over separate Near/Far/FOV for UE5/Streamline accuracy)
    const dlssg_bridge::CameraFrustum frustum = dlssg_bridge::resolveFfxFrustum(InParameters, depthInv != 0u);
    const bool effDepthInv = frustum.fromMatrix ? frustum.inverted : (depthInv != 0u);
    const bool effInfDepth = frustum.infinite;

    // Resolve exact subrects for Backbuffer, Depth, MVecs, and optional BidirectionalDistortionField
    const char* bbPrefixes[2] = { "DLSSG.InputBackbuffer", "DLSSG.Backbuffer" };
    const dlssg_bridge::InputRect backbufferRect = dlssg_bridge::getNgxSubrect(InParameters, bbPrefixes, 2, dispW, dispH);

    const D3D12_RESOURCE_DESC depthDesc = depth->GetDesc();
    const char* depthPrefixes[1] = { "DLSSG.Depth" };
    const dlssg_bridge::InputRect depthRect = dlssg_bridge::getNgxSubrect(
        InParameters, depthPrefixes, 1, (uint32_t)depthDesc.Width, (uint32_t)depthDesc.Height);
    const dlssg_bridge::InputRect renderRect{ 0, 0, depthRect.width, depthRect.height };

    const D3D12_RESOURCE_DESC mvDesc = mvecs->GetDesc();
    const char* mvPrefixes[2] = { "DLSSG.MVecs", "DLSSG.Mvec" };
    const dlssg_bridge::InputRect mvRect = dlssg_bridge::getNgxSubrect(
        InParameters, mvPrefixes, 2, (uint32_t)mvDesc.Width, (uint32_t)mvDesc.Height);

    ID3D12Resource* distField = dlssg_bridge::ngxGetRes(InParameters, "DLSSG.BidirectionalDistortionField");
    dlssg_bridge::InputRect fieldRect{};
    float distScale = 1.0f, distBias = 0.0f;
    if (distField) {
        const D3D12_RESOURCE_DESC fd = distField->GetDesc();
        const char* fPrefixes[1] = { "DLSSG.BidirectionalDistortionField" };
        fieldRect = dlssg_bridge::getNgxSubrect(InParameters, fPrefixes, 1, (uint32_t)fd.Width, (uint32_t)fd.Height);
        unsigned int lowPrec = 0u;
        dlssg_bridge::ngxGetUI(InParameters, "DLSSG.BidirectionalDistortionFieldLowPrecision.IsLowPrecision", lowPrec, 0u);
        if (lowPrec != 0u) {
            dlssg_bridge::ngxGetF(InParameters, "DLSSG.BidirectionalDistortionFieldLowPrecision.Scale", distScale, 1.0f);
            dlssg_bridge::ngxGetF(InParameters, "DLSSG.BidirectionalDistortionFieldLowPrecision.Bias",  distBias,  0.0f);
        }
    }

    // Match OptiScaler Nvngx_FFX: only set DISPLAY_RESOLUTION_MOTION_VECTORS when MVs are undistorted,
    // display-sized, and distinct from render size (prevents redundant context rebuilds across DRS transitions).
    const bool dispResMVs = (!distField) && mvRect.sameSize(displayRect) && !mvRect.sameSize(renderRect);
    const dlssg_bridge::InputRect targetMvRect = dispResMVs ? displayRect : renderRect;

    const float velToUvX = (mvRect.width  > 0u) ? (mvScaleX / (float)mvRect.width)  : 0.0f;
    const float velToUvY = (mvRect.height > 0u) ? (mvScaleY / (float)mvRect.height) : 0.0f;
    float effMvScaleX = mvScaleX;
    float effMvScaleY = mvScaleY;

    bool convertedAnyInput = false;
    ID3D12Resource* effDepth = depth;
    ID3D12Resource* effMvecs = mvecs;
    if (distField != nullptr || depthRect.x != 0 || depthRect.y != 0) {
        dlssg_bridge::RegionConvertConstants rc{};
        rc.sourceOffset[0] = depthRect.x; rc.sourceOffset[1] = depthRect.y;
        rc.sourceSize[0]   = (int32_t)depthRect.width; rc.sourceSize[1] = (int32_t)depthRect.height;
        rc.targetOffset[0] = 0; rc.targetOffset[1] = 0;
        rc.targetSize[0]   = (int32_t)renderRect.width; rc.targetSize[1] = (int32_t)renderRect.height;
        rc.scale[0] = rc.scale[1] = rc.scale[2] = rc.scale[3] = 1.0f;
        if (distField) {
            rc.fieldOffset[0] = fieldRect.x; rc.fieldOffset[1] = fieldRect.y;
            rc.fieldSize[0]   = (int32_t)fieldRect.width; rc.fieldSize[1] = (int32_t)fieldRect.height;
            rc.fieldScale[0]  = distScale * velToUvX; rc.fieldScale[1] = distScale * velToUvY;
            rc.fieldBias[0]   = distBias  * velToUvX; rc.fieldBias[1]  = distBias  * velToUvY;
            rc.mode           = 1u; // Distort
        }
        if (ID3D12Resource* convD = dlssg_bridge::dispatchRegionConvertLocked(
                dlssg_bridge::g_dlssg.device, InCmdList, dlssg_bridge::g_dlssg.rcDepth,
                renderRect.width, renderRect.height, DXGI_FORMAT_R32_FLOAT,
                depth, D3D12_RESOURCE_STATE_COPY_DEST, true,
                distField, D3D12_RESOURCE_STATE_COPY_DEST, rc)) {
            effDepth = convD;
            convertedAnyInput = true;
        }
    }

    if (distField != nullptr || mvRect.x != 0 || mvRect.y != 0 || !mvRect.sameSize(targetMvRect)) {
        dlssg_bridge::RegionConvertConstants rc{};
        rc.sourceOffset[0] = mvRect.x; rc.sourceOffset[1] = mvRect.y;
        rc.sourceSize[0]   = (int32_t)mvRect.width; rc.sourceSize[1] = (int32_t)mvRect.height;
        rc.targetOffset[0] = 0; rc.targetOffset[1] = 0;
        rc.targetSize[0]   = (int32_t)targetMvRect.width; rc.targetSize[1] = (int32_t)targetMvRect.height;
        if (distField) {
            rc.scale[0] = velToUvX; rc.scale[1] = velToUvY; rc.scale[2] = 1.0f; rc.scale[3] = 1.0f;
            rc.fieldOffset[0] = fieldRect.x; rc.fieldOffset[1] = fieldRect.y;
            rc.fieldSize[0]   = (int32_t)fieldRect.width; rc.fieldSize[1] = (int32_t)fieldRect.height;
            rc.fieldScale[0]  = distScale * velToUvX; rc.fieldScale[1] = distScale * velToUvY;
            rc.fieldBias[0]   = distBias  * velToUvX; rc.fieldBias[1]  = distBias  * velToUvY;
            rc.mode           = 2u; // DistortVelocity (writes target-pixel units directly)
        } else {
            rc.scale[0] = rc.scale[1] = rc.scale[2] = rc.scale[3] = 1.0f;
            rc.mode = 0u; // Copy
        }
        if (ID3D12Resource* convMv = dlssg_bridge::dispatchRegionConvertLocked(
                dlssg_bridge::g_dlssg.device, InCmdList, dlssg_bridge::g_dlssg.rcMvecs,
                targetMvRect.width, targetMvRect.height, DXGI_FORMAT_R16G16_FLOAT,
                mvecs, D3D12_RESOURCE_STATE_COPY_DEST, false,
                distField, D3D12_RESOURCE_STATE_COPY_DEST, rc)) {
            effMvecs = convMv;
            convertedAnyInput = true;
            if (distField) {
                effMvScaleX = 1.0f;
                effMvScaleY = 1.0f;
            } else {
                effMvScaleX = velToUvX * (float)targetMvRect.width;
                effMvScaleY = velToUvY * (float)targetMvRect.height;
            }
        }
    }

    // Validate & optionally RegionConvert HUDLess when precision group or subrect alignment differs from backbuffer
    const uint32_t bbFfxFmt = dlssg_bridge::dxgiToFfxFormat(dispFmt);
    const int      bbGrp    = dlssg_bridge::ffxFormatPrecisionGroup(bbFfxFmt);
    uint32_t hudlessFfxFmt = 0u;
    uint32_t hudlessOverrideFfxFmt = 0u;
    unsigned int rawHudlessStateUI = (unsigned int)D3D12_RESOURCE_STATE_COPY_DEST;
    if (!dlssg_bridge::ngxGetUI(InParameters, "DLSSG.HUDLessState", rawHudlessStateUI, (unsigned int)D3D12_RESOURCE_STATE_COPY_DEST)) {
        dlssg_bridge::ngxGetUI(InParameters, "DLSSG.HUDLess.State", rawHudlessStateUI, (unsigned int)D3D12_RESOURCE_STATE_COPY_DEST);
    }
    D3D12_RESOURCE_STATES effHudlessD3dState = (D3D12_RESOURCE_STATES)rawHudlessStateUI;
    ID3D12Resource* effHudless = hudless;
    if (effHudless) {
        const D3D12_RESOURCE_DESC hDesc = effHudless->GetDesc();
        const char* hPrefixes[1] = { "DLSSG.HUDLess" };
        const dlssg_bridge::InputRect hudlessRect = dlssg_bridge::getNgxSubrect(
            InParameters, hPrefixes, 1, (uint32_t)hDesc.Width, (uint32_t)hDesc.Height);
        const uint32_t hFmt = dlssg_bridge::dxgiToFfxFormat(hDesc.Format);
        const int      hGrp = dlssg_bridge::ffxFormatPrecisionGroup(hFmt);
        const bool wholeSize = ((uint32_t)hDesc.Width == dispW && (uint32_t)hDesc.Height == dispH);
        const bool sameArea  = hudlessRect.sameSize(backbufferRect);
        const bool aligned   = wholeSize && (!sameArea || (hudlessRect.x == backbufferRect.x && hudlessRect.y == backbufferRect.y));

        if (aligned && bbGrp != -1 && hGrp == bbGrp) {
            hudlessFfxFmt = (hFmt != bbFfxFmt) ? hFmt : 0u;
        } else {
            const DXGI_FORMAT targetHudDxgi = dlssg_bridge::getHudlessTargetDxgiFormat(bbGrp);
            bool convertedHud = false;
            if ((aligned || sameArea) && targetHudDxgi != DXGI_FORMAT_UNKNOWN) {
                dlssg_bridge::RegionConvertConstants rc{};
                const dlssg_bridge::InputRect srcR = aligned ? displayRect : hudlessRect;
                const dlssg_bridge::InputRect dstR = aligned ? displayRect : backbufferRect;
                rc.sourceOffset[0] = srcR.x; rc.sourceOffset[1] = srcR.y;
                rc.sourceSize[0]   = (int32_t)srcR.width; rc.sourceSize[1] = (int32_t)srcR.height;
                rc.targetOffset[0] = dstR.x; rc.targetOffset[1] = dstR.y;
                rc.targetSize[0]   = (int32_t)dstR.width; rc.targetSize[1] = (int32_t)dstR.height;
                rc.scale[0] = rc.scale[1] = rc.scale[2] = rc.scale[3] = 1.0f;
                rc.encodeSrgb = dlssg_bridge::shouldEncodeSrgbForHudlessConvert(hDesc.Format, bbGrp, hdrFlag != 0u) ? 1u : 0u;
                rc.mode = 0u;
                if (ID3D12Resource* convH = dlssg_bridge::dispatchRegionConvertLocked(
                        dlssg_bridge::g_dlssg.device, InCmdList, dlssg_bridge::g_dlssg.rcHudless,
                        dispW, dispH, targetHudDxgi,
                        effHudless, effHudlessD3dState, false,
                        nullptr, D3D12_RESOURCE_STATE_COPY_DEST, rc)) {
                    effHudless = convH;
                    effHudlessD3dState = D3D12_RESOURCE_STATE_COPY_DEST;
                    const uint32_t convFfxFmt = dlssg_bridge::dxgiToFfxFormat(targetHudDxgi);
                    hudlessOverrideFfxFmt = convFfxFmt;
                    hudlessFfxFmt = (convFfxFmt != bbFfxFmt) ? convFfxFmt : 0u;
                    convertedHud = true;
                    convertedAnyInput = true;
                }
            }
            if (!convertedHud) {
                if (!dlssg_bridge::g_dlssg.hudlessMismatchLogged) {
                    dlssg_bridge::g_dlssg.hudlessMismatchLogged = true;
                    logMsg("[RDNA-MLFG] DLSSG-BRIDGE: Ignoring incompatible HUDLess %llux%u ffx=%u (backbuffer %ux%u ffx=%u)\n",
                           (unsigned long long)hDesc.Width, hDesc.Height, hFmt, dispW, dispH, bbFfxFmt);
                }
                effHudless = nullptr;
                hudlessFfxFmt = 0u;
                hudlessOverrideFfxFmt = 0u;
            }
        }
    }

    const uint32_t fgFlags = dlssg_bridge::buildFfxCreateFlags(
        dispResMVs, mvJitter != 0u, effDepthInv, effInfDepth, hdrFlag != 0u);

    const bool sameDisplay = (dlssg_bridge::g_dlssg.ctxWidth == dispW && dlssg_bridge::g_dlssg.ctxHeight == dispH);
    const uint32_t wantMaxRenderW = std::max({ dispW, renderRect.width,  sameDisplay ? dlssg_bridge::g_dlssg.ctxMaxRenderW : 0u });
    const uint32_t wantMaxRenderH = std::max({ dispH, renderRect.height, sameDisplay ? dlssg_bridge::g_dlssg.ctxMaxRenderH : 0u });

    // Preserve previous hudlessFfxFmt while it still fits the backbuffer's precision group
    if (!effHudless && dlssg_bridge::g_dlssg.ctxHudlessFfxFmt != 0u &&
        dlssg_bridge::g_dlssg.ctxHudlessFfxFmt != bbFfxFmt &&
        dlssg_bridge::ffxFormatPrecisionGroup(dlssg_bridge::g_dlssg.ctxHudlessFfxFmt) == bbGrp) {
        hudlessFfxFmt = dlssg_bridge::g_dlssg.ctxHudlessFfxFmt;
    }

    // Lazily create/recreate pure-compute FFX FG context (no SwapChain!)
    if (!dlssg_bridge::g_dlssg.ffxCtx ||
        !sameDisplay ||
        dlssg_bridge::g_dlssg.ctxMaxRenderW < wantMaxRenderW ||
        dlssg_bridge::g_dlssg.ctxMaxRenderH < wantMaxRenderH ||
        dlssg_bridge::g_dlssg.ctxFormat != dispFmt ||
        dlssg_bridge::g_dlssg.ctxHudlessFfxFmt != hudlessFfxFmt ||
        dlssg_bridge::g_dlssg.ctxFlags  != fgFlags)
    {
        dlssgDestroyFfxCtxLocked();
        dlssg_bridge::FfxBackendDx12 be{};
        be.header.type = 0x00000002ULL; // FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12
        be.device = dlssg_bridge::g_dlssg.device;

        dlssg_bridge::FfxCreateFGHudlessDesc hdesc{};
        dlssg_bridge::FfxCreateFGDesc cdesc{};
        cdesc.header.type = 0x00020001ULL; // FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION
        cdesc.header.pNext = &be.header;
        if (hudlessFfxFmt != 0u) {
            hdesc.header.type = 0x00020009ULL; // FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS
            hdesc.header.pNext = cdesc.header.pNext;
            hdesc.hudlessBackBufferFormat = hudlessFfxFmt;
            cdesc.header.pNext = &hdesc.header;
        }
        cdesc.flags = fgFlags;
        cdesc.displaySize = { dispW, dispH };
        cdesc.maxRenderSize = { wantMaxRenderW, wantMaxRenderH };
        cdesc.backBufferFormat = bbFfxFmt;

        ffxReturnCode_t crc = ffxCreateContext(
            &dlssg_bridge::g_dlssg.ffxCtx,
            reinterpret_cast<ffxApiHeader*>(&cdesc),
            nullptr);
        if (crc != 0 || !dlssg_bridge::g_dlssg.ffxCtx) {
            logMsg("[RDNA-MLFG] DLSSG-BRIDGE: ffxCreateContext failed rc=%u (%ux%u fmt=%u)\n",
                   (unsigned)crc, dispW, dispH, (unsigned)dispFmt);
            finishFallbackPassthrough();
            return dlssg_bridge::NGX_FAIL_UNABLE_TO_INIT;
        }
        dlssg_bridge::g_dlssg.ctxWidth         = dispW;
        dlssg_bridge::g_dlssg.ctxHeight        = dispH;
        dlssg_bridge::g_dlssg.ctxMaxRenderW    = wantMaxRenderW;
        dlssg_bridge::g_dlssg.ctxMaxRenderH    = wantMaxRenderH;
        dlssg_bridge::g_dlssg.ctxFormat        = dispFmt;
        dlssg_bridge::g_dlssg.ctxHudlessFfxFmt = hudlessFfxFmt;
        dlssg_bridge::g_dlssg.ctxFlags         = fgFlags;
        logMsg("[RDNA-MLFG] DLSSG-BRIDGE: Created pure-compute MLFG context %ux%u (maxRender=%ux%u) fmt=%u hudlessFfx=%u flags=0x%X\n",
               dispW, dispH, wantMaxRenderW, wantMaxRenderH, (unsigned)dispFmt, hudlessFfxFmt, fgFlags);
    }

    const int targetMult = (int)std::clamp(multiCount + 1u, 2u, 6u);
    mfg::setDlssgBridgeMode(true, targetMult);

    // Optional FlipMeter constant-rate fractional time point (FrameInterpolation.InterpolationTime)
    float customInterpT = 0.0f;
    if (multiCount == 1u &&
        dlssg_bridge::ngxGetF(InParameters, "FrameInterpolation.InterpolationTime", customInterpT, 0.0f) &&
        std::isfinite(customInterpT) && customInterpT > 0.01f && customInterpT < 0.99f &&
        std::fabs(customInterpT - 0.5f) > 0.005f) {
        mfg::setDlssgCustomTime(true, customInterpT);
    } else {
        mfg::setDlssgCustomTime(false, 0.5f);
    }

    const uint64_t fId = ++dlssg_bridge::g_dlssg.frameIdSeq;
    LARGE_INTEGER nowQ{};
    QueryPerformanceCounter(&nowQ);
    double rawDtMs = 0.0;
    float dtMs = 16.6667f;
    if (dlssg_bridge::g_dlssg.lastEvalQpc > 0 && dlssg_bridge::g_dlssg.qpcFreq.QuadPart > 0) {
        rawDtMs = 1000.0 * double(nowQ.QuadPart - dlssg_bridge::g_dlssg.lastEvalQpc) / double(dlssg_bridge::g_dlssg.qpcFreq.QuadPart);
        if (rawDtMs > 0.5 && rawDtMs <= 500.0) {
            dtMs = (float)rawDtMs;
            if (rawDtMs > 1.0 && rawDtMs < 250.0) {
                dlssg_bridge::g_dlssg.emaEvalDtMs = (dlssg_bridge::g_dlssg.emaEvalDtMs <= 0.1)
                    ? rawDtMs
                    : (dlssg_bridge::g_dlssg.emaEvalDtMs * 0.85 + rawDtMs * 0.15);
                const float baseFps = (float)(1000.0 / dlssg_bridge::g_dlssg.emaEvalDtMs);
                mfg::updateDlssgLiveFps(baseFps, baseFps * (float)targetMult);
            }
        }
    }
    dlssg_bridge::g_dlssg.lastEvalQpc = nowQ.QuadPart;
    if (dlssg_bridge::g_dlssg.historyLost || rawDtMs > 500.0) {
        resetFlag = 1u;
    }

    // 1. Configure FG (no SwapChain; NO_SWAPCHAIN_CONTEXT_NOTIFY = 1<<3; HUDLess in COPY_DEST state)
    dlssg_bridge::FfxConfigureFGDesc cfg{};
    cfg.header.type = 0x00020002ULL; // FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION
    cfg.frameGenerationEnabled = true;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = (1u << 3); // FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY
    if (effHudless) {
        cfg.HUDLessColor = dlssg_bridge::makeFfxRes(
            effHudless,
            dlssg_bridge::d3d12StateToFfxState(effHudlessD3dState),
            false,
            hudlessOverrideFfxFmt);
    }
    cfg.generationRect = { backbufferRect.x, backbufferRect.y, (int32_t)backbufferRect.width, (int32_t)backbufferRect.height };
    cfg.frameID = fId;
    ffxConfigure(&dlssg_bridge::g_dlssg.ffxCtx, reinterpret_cast<const ffxApiHeader*>(&cfg));

    // 2. Dispatch Prepare: use PREPARE_V2 (0x0002000C) only when live camera vectors are verified;
    //    otherwise dispatch PREPARE (0x00020004) without zeroed camera vectors so AMD MLFG never
    //    misinterprets zero basis vectors or degrades camera reprojection!
    float cPos[3] = {}, cUp[3] = {}, cRight[3] = {}, cFwd[3] = {};
    float sPos[3] = {}, sUp[3] = {}, sRight[3] = {}, sFwd[3] = {};
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraPosX",   cPos[0],   0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraPosY",   cPos[1],   0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraPosZ",   cPos[2],   0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraUpX",    cUp[0],    0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraUpY",    cUp[1],    0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraUpZ",    cUp[2],    0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraRightX", cRight[0], 0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraRightY", cRight[1], 0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraRightZ", cRight[2], 0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraFwdX",   cFwd[0],   0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraFwdY",   cFwd[1],   0.0f);
    dlssg_bridge::ngxGetF(InParameters, "DLSSG.CameraFwdZ",   cFwd[2],   0.0f);
    const bool camBasisOk = dlssg_bridge::sanitizeFfxCameraBasis(
        cPos, cUp, cRight, cFwd,
        sPos, sUp, sRight, sFwd,
        &dlssg_bridge::g_dlssg.camTracker);

    if (camBasisOk) {
        dlssg_bridge::FfxDispatchPrepV2Desc prep{};
        prep.header.type = 0x0002000CULL; // FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2
        prep.frameID = fId;
        prep.commandList = InCmdList;
        prep.renderSize = { renderRect.width, renderRect.height };
        prep.jitterOffset = { jitX, jitY };
        prep.motionVectorScale = { effMvScaleX, effMvScaleY };
        prep.frameTimeDelta = dtMs;
        prep.reset = (resetFlag != 0u);
        prep.cameraNear = frustum.nearPlane;
        prep.cameraFar  = frustum.farPlane;
        prep.cameraFovAngleVertical = frustum.verticalFov;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth         = dlssg_bridge::makeFfxRes(effDepth, (1u << 5), true);  // COPY_DEST
        prep.motionVectors = dlssg_bridge::makeFfxRes(effMvecs, (1u << 5), false); // COPY_DEST
        for (int i = 0; i < 3; ++i) {
            prep.cameraPosition[i] = sPos[i];
            prep.cameraUp[i]       = sUp[i];
            prep.cameraRight[i]    = sRight[i];
            prep.cameraForward[i]  = sFwd[i];
        }
        ffxDispatch(&dlssg_bridge::g_dlssg.ffxCtx, reinterpret_cast<const ffxApiHeader*>(&prep));
    } else {
        dlssg_bridge::FfxDispatchPrepV1Desc prep{};
        prep.header.type = 0x00020004ULL; // FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE
        prep.frameID = fId;
        prep.commandList = InCmdList;
        prep.renderSize = { renderRect.width, renderRect.height };
        prep.jitterOffset = { jitX, jitY };
        prep.motionVectorScale = { effMvScaleX, effMvScaleY };
        prep.frameTimeDelta = dtMs;
        prep.reset = (resetFlag != 0u);
        prep.cameraNear = frustum.nearPlane;
        prep.cameraFar  = frustum.farPlane;
        prep.cameraFovAngleVertical = frustum.verticalFov;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth         = dlssg_bridge::makeFfxRes(effDepth, (1u << 5), true);  // COPY_DEST
        prep.motionVectors = dlssg_bridge::makeFfxRes(effMvecs, (1u << 5), false); // COPY_DEST
        ffxDispatch(&dlssg_bridge::g_dlssg.ffxCtx, reinterpret_cast<const ffxApiHeader*>(&prep));
    }

    // 3. Dispatch MLFG + fused pass190_multi (use UAV scratch if output lacks ALLOW_UNORDERED_ACCESS)
    ID3D12Resource* fgOutTarget = outHasUav
        ? output
        : dlssg_bridge::ensureG0ScratchLocked((uint32_t)outDesc.Width, (uint32_t)outDesc.Height, outDesc.Format);
    if (!fgOutTarget) {
        finishFallbackPassthrough();
        return dlssg_bridge::NGX_FAIL_PLATFORM_ERROR;
    }

    dlssg_bridge::FfxDispatchFGDesc ddesc{};
    ddesc.header.type = 0x00020003ULL; // FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION
    ddesc.commandList = InCmdList;
    ddesc.presentColor = dlssg_bridge::makeFfxRes(backbuffer, (1u << 2), false); // COMPUTE_READ (NON_PIXEL_SHADER_RESOURCE)
    ddesc.outputs[0]   = dlssg_bridge::makeFfxRes(fgOutTarget, outHasUav ? (1u << 1) : (1u << 0), false); // UNORDERED_ACCESS if UAV output, else COMMON scratch
    ddesc.numGeneratedFrames = 1u;
    ddesc.reset = (resetFlag != 0u);
    // Match OptiScaler Nvngx_FFX: !hdr -> SRGB (0), hdr && FP16 -> scRGB (2), hdr && other -> PQ (1)
    if (hdrFlag == 0u) {
        ddesc.backbufferTransferFunction = 0u;
        ddesc.minMaxLuminance[0] = 0.0001f;
        ddesc.minMaxLuminance[1] = 1000.0f;
    } else {
        ddesc.backbufferTransferFunction = (bbGrp == 1) ? 2u : 1u;
        dlssg_bridge::queryHdrLuminanceRangeLocked(dlssg_bridge::g_dlssg.device, ddesc.minMaxLuminance[0], ddesc.minMaxLuminance[1]);
    }
    ddesc.generationRect = { backbufferRect.x, backbufferRect.y, (int32_t)backbufferRect.width, (int32_t)backbufferRect.height };
    ddesc.frameID = fId;

    ffxReturnCode_t drc = ffxDispatch(&dlssg_bridge::g_dlssg.ffxCtx, reinterpret_cast<const ffxApiHeader*>(&ddesc));
    if (drc != 0) {
        static uint32_t s_dlssgFailLogCount = 0;
        if (s_dlssgFailLogCount < 8) {
            ++s_dlssgFailLogCount;
            logMsg("[RDNA-MLFG] DLSSG-BRIDGE: ffxDispatch failed rc=%u (disp=%ux%u fmt=%u->ffx=%u outFmt=%u uav=%d depth=%p mv=%p hudless=%p mult=%dx)\n",
                   (unsigned)drc, dispW, dispH, (unsigned)dispFmt, bbFfxFmt,
                   (unsigned)outDesc.Format, outHasUav ? 1 : 0, effDepth, effMvecs, effHudless, targetMult);
        }
        finishFallbackPassthrough();
        return dlssg_bridge::NGX_FAIL_PLATFORM_ERROR;
    }
    dlssg_bridge::g_dlssg.historyLost = false;
    if (fId == 1ULL) {
        logMsg("[RDNA-MLFG] DLSSG-BRIDGE: First EvaluateFeature OK (disp=%ux%u fmt=%u->ffx=%u outFmt=%u uav=%d depthFmt=%u mvFmt=%u hudless=%d mult=%dx near=%.4g far=%.4g fov=%.3f inv=%u inf=%u mat=%d cam=%d conv=%d dist=%d tf=%u)\n",
               dispW, dispH, (unsigned)dispFmt, bbFfxFmt,
               (unsigned)outDesc.Format, outHasUav ? 1 : 0,
               effDepth ? (unsigned)effDepth->GetDesc().Format : 0u,
               effMvecs ? (unsigned)effMvecs->GetDesc().Format : 0u,
               effHudless ? 1 : 0, targetMult,
               frustum.nearPlane, frustum.farPlane, frustum.verticalFov,
               effDepthInv ? 1u : 0u, effInfDepth ? 1u : 0u,
               frustum.fromMatrix ? 1 : 0, camBasisOk ? 1 : 0,
               convertedAnyInput ? 1 : 0, distField ? 1 : 0,
               ddesc.backbufferTransferFunction);
    }

    if (!outHasUav) {
        bool fmtMismatch = false;
        dlssg_bridge::safeCopyTexture(
            InCmdList,
            output,      outState, outState,
            fgOutTarget, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON,
            &fmtMismatch);
        if (fmtMismatch && !dlssg_bridge::g_dlssg.copyMismatchLogged) {
            dlssg_bridge::g_dlssg.copyMismatchLogged = true;
            const D3D12_RESOURCE_DESC srcD = fgOutTarget->GetDesc();
            logMsg("[RDNA-MLFG] DLSSG-BRIDGE: Skipping incompatible scratch->output copy (src=%llux%u fmt=%u -> dst=%llux%u fmt=%u)\n",
                   (unsigned long long)srcD.Width, srcD.Height, (unsigned)srcD.Format,
                   (unsigned long long)outDesc.Width, outDesc.Height, (unsigned)outDesc.Format);
        }
    }

    // Streamline & DLSSG-via-Nvngx supply DLSSG.OutputReal and expect the real backbuffer copied into it!
    copyRealOutputIfNeeded();

    dlssg_bridge::g_dlssg.lastFrameId = frameIdUI;
    dlssg_bridge::g_dlssg.lastMult = (uint32_t)targetMult;
    return dlssg_bridge::NGX_SUCCESS;
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfMod = hinst;
        DisableThreadLibraryCalls(hinst);
        if (zero_touch::detectSelfProxyKind(hinst) != zero_touch::PROXY_NONE) {
            g_monolithicMode = true;
            g_zeroTouchMode  = true;
            zero_touch::FfxHookTable hooks{};
            hooks.fnCreateContext  = (void*)&ffxCreateContext;
            hooks.fnDestroyContext = (void*)&ffxDestroyContext;
            hooks.fnConfigure      = (void*)&ffxConfigure;
            hooks.fnQuery          = (void*)&ffxQuery;
            hooks.fnDispatch       = (void*)&ffxDispatch;
            hooks.onHostDiscovered = &onZeroTouchHostDiscovered;
            hooks.onHostUnloaded   = &onZeroTouchHostUnloaded;
            zero_touch::install(hinst, hooks);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        // When lpReserved != nullptr, the process is terminating: worker threads are already killed
        // by the OS and CRT/winmm/mutexes may be locked or torn down — never acquire locks or call winmm!
        if (lpReserved == nullptr) {
            {
                std::lock_guard<std::mutex> lk(dlssg_bridge::g_dlssg.mtx);
                dlssgDestroyFfxCtxLocked();
                dlssg_bridge::releaseRegionConvertLocked();
                if (dlssg_bridge::g_dlssg.device) {
                    dlssg_bridge::g_dlssg.device->Release();
                    dlssg_bridge::g_dlssg.device = nullptr;
                }
                dlssg_bridge::g_dlssg.featureActive = false;
                dlssg_bridge::g_dlssg.initialized = false;
            }
            if (g_zeroTouchMode) zero_touch::uninstall();
            intel_xmx::shutdownHandoff();
            mfg::shutdownNoExcuseQC();
            mfg::uninstallDirectDxgiFactoryHook();
            mfg::OverlayInputBlocker::instance().detachAll();
            mfg::stopGpuProbeThread(false);
            mfg::flushPendingIniSave(true);
            mfg::flushSessionBenchmark("dll-detach");
            if (g_cfgEnablePacingStats) flushPacingReport("detach", true);
            shutdownWinmmHighResTimer();
            if (g_log) { fclose(g_log); g_log = nullptr; }
            if (g_logLocal) { fclose(g_logLocal); g_logLocal = nullptr; }
        }
    }
    return TRUE;
}
