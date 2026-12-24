// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Multi-Frame Generation (DFG / 2x-6x) SwapChain & Synthesis Engine (Lock-Step FIFO + Zero-Stall Ring)
// Key Guarantees:
//   1. Strict FIFO phase lock between ffxSC->Present() and realSC->Present(): NEVER swaps Generated vs Real frames
//      even under mid-frame 2x-6x / DFG switching or deep GPU pipelining!
//   2. 8-slot GPU texture ring (extraRing[8][4]) so Game Thread ffxDispatch(N) NEVER overwrites textures being read
//      by Present Thread for frame N-1 (and deep-FIFO titles with 3+ buffered frames stay 1:1 locked)!
//   3. 48-slot CommandAllocator ring on presentQueue: ZERO synchronous CPU<->GPU stalls during Present!
//   4. Base frame time measured strictly on Game Thread (ffxSC->Present) so 3x-6x pacing can NEVER enter a feedback spiral!

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <mutex>
#include <atomic>
#include <string>
#include <deque>
#include <vector>
#include <memory>
#include <unordered_map>
#include <algorithm>

#include "mfg_pass190_shaders.h"
#include "mfg_overlay.h"
#include "mfg_telemetry.h"

namespace mfg {

static constexpr uint64_t DESC_SC_WRAP_DX12        = 0x00030001ULL;
static constexpr uint64_t DESC_SC_NEW_DX12         = 0x00030005ULL;
static constexpr uint64_t DESC_SC_FOR_HWND_DX12    = 0x00030006ULL;
static constexpr uint64_t DESC_SC_NEW_CREATED_DX12 = 0x0003000AULL;

static constexpr int  RING_SLOTS                 = 8;
static constexpr int  MAX_EXTRA_FRAMES           = 4;  // 3x:1, 4x:2, 5x:3, 6x:4 extra sub-frames per base frame
static constexpr int  CMD_RING_SLOTS             = 48; // 6x = 6 presents/frame x 8 base frames (zero allocator stall!)
static constexpr UINT MIN_REAL_SWAPCHAIN_BUFFERS = 12; // 6x = 6 presents/frame x 2 full base frames = 12 buffers (<= DXGI_MAX_SWAP_CHAIN_BUFFERS 16; avoids 4x extra backbuffer VRAM on 8GB GPUs)

struct FfxSwapChainHeader { uint64_t type; FfxSwapChainHeader* pNext; };

struct FfxCreateSwapChainNewDX12 {
    FfxSwapChainHeader    header;
    IDXGISwapChain4**     swapchain;
    DXGI_SWAP_CHAIN_DESC* desc;
    IDXGIFactory*         dxgiFactory;
    ID3D12CommandQueue*   gameQueue;
};

struct FfxCreateSwapChainForHwndDX12 {
    FfxSwapChainHeader               header;
    IDXGISwapChain4**                swapchain;
    HWND                             hwnd;
    DXGI_SWAP_CHAIN_DESC1*           desc;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc;
    IDXGIFactory*                    dxgiFactory;
    ID3D12CommandQueue*              gameQueue;
};

struct FfxCreateSwapChainWrapDX12 {
    FfxSwapChainHeader  header;
    IDXGISwapChain4**   swapchain;
    ID3D12CommandQueue* gameQueue;
};

struct PresentQueueEntry {
    bool isGenerated; // true = AMD Present #1 (outputs[0]), false = AMD Present #2 (Real frame R_n)
    int  mult;        // 2..6
    int  ringSlot;    // 0..RING_SLOTS-1 when isGenerated && mult >= 3, else -1
    int  extraCnt;    // 0 for 2x, 1 for 3x, 2 for 4x, 3 for 5x, 4 for 6x
};

typedef void (*LogFn)(const char* fmt, ...);

struct ActiveGuard {
    std::atomic<int>& c;
    explicit ActiveGuard(std::atomic<int>& x) : c(x) { c.fetch_add(1, std::memory_order_seq_cst); }
    ~ActiveGuard() { c.fetch_sub(1, std::memory_order_seq_cst); }
    ActiveGuard(const ActiveGuard&) = delete;
    ActiveGuard& operator=(const ActiveGuard&) = delete;
};

struct ScopedBoolGuard {
    bool& flag;
    explicit ScopedBoolGuard(bool& f) : flag(f) { flag = true; }
    ~ScopedBoolGuard() { flag = false; }
    ScopedBoolGuard(const ScopedBoolGuard&) = delete;
    ScopedBoolGuard& operator=(const ScopedBoolGuard&) = delete;
};

struct EngineState {
    std::mutex mtx;
    std::mutex dispatchMtx;
    std::mutex queueMtx;
    std::mutex iniSaveMtx;
    LogFn log = nullptr;
    std::string iniPath;
    std::string themeSyncPath;
    uint64_t    themeSyncLastWrite = 0;
    uint64_t    themeSyncLastPollTick = 0;
    int         themeSyncLastSeq = 0;
    int         themeSyncLastSavedTheme = -1;
    int         themeSyncLastSavedEnabled = -1;
    std::atomic<bool> iniDirtyAtomic{false};
    std::atomic<bool> iniSaveInFlight{false};
    bool              iniDirty = false;
    uint64_t          iniDirtyAtTick = 0;
    OverlaySettings   pendingIniCfg{};
    int               pendingIniMult = 2;

    // Runtime user-configurable multiplier: 2 (passthrough), 3..6 (3x..6x MFG)
    std::atomic<int> multiplier{2};
    std::atomic<int> backendArchGen{0}; // 0=uninitialized, 2=RDNA2-NATIVE, 28=RDNA2-QUALITY(DYN), 29=RDNA2-BALANCED(HYB), 30=RDNA2-FAST(SCALED), 3=RDNA3, 4=RDNA4
    std::atomic<int> activeRdna2Int8{3}; // live loaded RDNA2 profile (0=NATIVE, 1=QUALITY, 2=BALANCED, 3=FAST)
    std::atomic<int> activeNeuralScalePct{0}; // live loaded neural scale (0=auto/100, 75=75%, 50=50%)
    std::atomic<int> desiredRdna2Profile{3};  // live hot-swap target profile (0..3)
    std::atomic<int> desiredNeuralScale{0};   // live hot-swap target FAST scale (0=auto, 75, 50)
    std::atomic<bool> hotSwapPending{false};
    std::atomic<uint32_t> int8PackMissingSeq{0};
    std::atomic<bool> hotSwapPsoOverrideActive{false};
    std::atomic<bool> hasAnyNeuralScaleCtx{false};
    std::atomic<bool> fgConfiguredEnabled{false};
    std::atomic<uint64_t> lastFgDispatchTick{0};

    // Callbacks registered by wrapper.cpp for zero-restart RDNA 2 live profile hot-swap
    using EnsureR2PackFn    = bool(*)(int shaderSet);
    using LookupR2ShaderFn  = bool(*)(int shaderSet, int passId, const uint8_t*& outData, size_t& outSize);
    using QuantizeR2ArenaFn = bool(*)(ID3D12Resource* initUp, bool isStatic, uint8_t* dstArena, size_t dstSize, uint32_t& outBaseOff, uint32_t& outCopyBytes);
    EnsureR2PackFn    cbEnsureR2Pack    = nullptr;
    LookupR2ShaderFn  cbLookupR2Shader  = nullptr;
    QuantizeR2ArenaFn cbQuantizeR2Arena = nullptr;

    // Per-context cloned pass190_t PSOs (4K & >4K/8K, covers 2x, 3x, 4x, 5x, 6x uniform time samples!)
    enum Pass190PsoId : uint32_t {
        PSO_T17 = 0,
        PSO_T20,
        PSO_T25,
        PSO_T33,
        PSO_T40,
        PSO_T50_CUSTOM,
        PSO_T60,
        PSO_T67,
        PSO_T75,
        PSO_T80,
        PSO_T83,
        PSO_MULTI3,
        PSO_MULTI4,
        PSO_MULTI5,
        PSO_MULTI6,
        PSO_MULTI_CLEAN3,
        PSO_MULTI_CLEAN4,
        PSO_MULTI_CLEAN5,
        PSO_MULTI_CLEAN6,
        PSO_MULTI_Z3,
        PSO_MULTI_Z4,
        PSO_MULTI_Z5,
        PSO_MULTI_Z6,
        PSO_MULTI_CLEAN_Z3,
        PSO_MULTI_CLEAN_Z4,
        PSO_MULTI_CLEAN_Z5,
        PSO_MULTI_CLEAN_Z6,
        PSO_MULTI_D3,
        PSO_MULTI_D4,
        PSO_MULTI_D5,
        PSO_MULTI_D6,
        PSO_MULTI_CLEAN_D3,
        PSO_MULTI_CLEAN_D4,
        PSO_MULTI_CLEAN_D5,
        PSO_MULTI_CLEAN_D6,
        PSO_NOHUD_POST,
        PSO_T50_ANTIGHOST,
        PSO_COUNT
    };
    using PfnDevCreateComputePSO = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
    struct Pass190Set {
        ID3D12PipelineState* psoStock190 = nullptr; // t = 0.50 (2x, 4x, 6x)
        D3D12_COMPUTE_PIPELINE_STATE_DESC stockDesc{}; // Template desc for lazy PSO creation (pRootSignature AddRef'd)
        bool is8k = false;
        bool hasDesc = false;
        std::atomic<ID3D12PipelineState*> psos[PSO_COUNT]{};
        std::atomic<uint64_t> failedMask{0};

        Pass190Set() = default;
        Pass190Set(Pass190Set&& o) noexcept
            : psoStock190(o.psoStock190), stockDesc(o.stockDesc), is8k(o.is8k), hasDesc(o.hasDesc),
              failedMask(o.failedMask.exchange(0, std::memory_order_relaxed)) {
            for (uint32_t i = 0; i < PSO_COUNT; ++i) {
                psos[i].store(o.psos[i].exchange(nullptr, std::memory_order_relaxed), std::memory_order_relaxed);
            }
            o.psoStock190 = nullptr;
            o.stockDesc = {};
            o.is8k = false;
            o.hasDesc = false;
        }
        Pass190Set& operator=(Pass190Set&& o) noexcept {
            if (this != &o) {
                psoStock190 = o.psoStock190;
                stockDesc   = o.stockDesc;
                is8k        = o.is8k;
                hasDesc     = o.hasDesc;
                failedMask.store(o.failedMask.exchange(0, std::memory_order_relaxed), std::memory_order_relaxed);
                for (uint32_t i = 0; i < PSO_COUNT; ++i) {
                    psos[i].store(o.psos[i].exchange(nullptr, std::memory_order_relaxed), std::memory_order_relaxed);
                }
                o.psoStock190 = nullptr;
                o.stockDesc = {};
                o.is8k = false;
                o.hasDesc = false;
            }
            return *this;
        }
        Pass190Set(const Pass190Set&) = delete;
        Pass190Set& operator=(const Pass190Set&) = delete;
    };
    struct NeuralScaleState {
        struct ScaledDisp { UINT gx, gy; uint8_t kind; }; // 0=keep, 1=2D override, 4=1D border (+4 safe)
        struct ScaleSlot {
            bool valid = false;
            D3D12_GPU_VIRTUAL_ADDRESS cbGpuAddr = 0;
            uint32_t neuralW = 0, neuralH = 0;
            uint32_t flowW = 0, flowH = 0;
            uint32_t maskW = 0, maskH = 0;
            ScaledDisp disp[190] = {};
        };
        bool     ready = false;    // true when 75% and/or 50% CB slots are prebuilt
        bool     active = false;   // true when currently dispatching scaled (75% or 50%)
        int      scalePct = 100;   // active scale: 100, 75, or 50
        uint32_t dispW = 0, dispH = 0;
        ID3D12Resource* cbBuf = nullptr; // 4096 B upload buffer: +0 = 75% CB, +2048 = 50% CB
        ScaleSlot slot75{};
        ScaleSlot slot50{};
        static constexpr uint32_t PSO_HASH_CAP = 512u; // power-of-2, <=37% load factor (~8 KB L1d-resident)
        struct PsoHashSlot { ID3D12PipelineState* key; int passId; };
        PsoHashSlot psoHash[PSO_HASH_CAP] = {};
        bool        psoHashReady = false;
        std::vector<std::pair<ID3D12PipelineState*, int>> psoPassMap;
    };
    struct HotSwapState {
        struct PassMeta {
            ID3D12RootSignature* rootSig = nullptr; // AddRef'd; released on destroy
            UINT nodeMask = 0;
            D3D12_PIPELINE_STATE_FLAGS flags = D3D12_PIPELINE_STATE_FLAG_NONE;
            bool valid = false;
        };
        bool enabled = false;        // true on RDNA 2 4K contexts
        bool weightsReady = false;   // true after Frame 1 InitializerBuffer upload completes
        int  initShaderSet   = 0;    // 0=NATIVE(FP16), 1=QUALITY(INT8-DYN), 2=BALANCED/FAST(INT8-HYB)
        int  activeShaderSet = 0;    // currently active shader set (0, 1, or 2)
        int  uploadedInt8Set = 0;    // currently resident INT8 arena in initDef (0=none, 1=DYN, 2=HYB)
        ID3D12Resource* initDef = nullptr;      // AddRef'd; released on destroy
        ID3D12Resource* initUp  = nullptr;      // AddRef'd; released on destroy
        ID3D12Resource* stageDynUp = nullptr;   // lazy 5.44 MB upload staging for INT8-DYN
        ID3D12Resource* stageHybUp = nullptr;   // lazy 5.44 MB upload staging for INT8-HYB
        uint32_t stageDynBase = 0, stageDynBytes = 0;
        uint32_t stageHybBase = 0, stageHybBytes = 0;
        PassMeta passMeta[191] = {};
        ID3D12PipelineState* setPsos[3][191] = {}; // owned ONLY when s != initShaderSet
        bool setReady[3] = {false, false, false};
        // Scale-aware I/O PSOs swapped in ONLY when neural scale is active (75%/50%), keeping 100% stock AMD I/O at 100%!
        ID3D12PipelineState* psoPass0Scaled   = nullptr;
        ID3D12PipelineState* psoPass152Scaled = nullptr;
        ID3D12PipelineState* psoPass190Scaled = nullptr;
        // Background async preparation state for zero-stall live RDNA 2 hot-swap (trivially movable for ContextPsos move!)
        HANDLE               asyncPrepThread    = nullptr;
        volatile LONG        asyncPrepState     = 0; // 0=idle, 1=running, 2=done_ok, 3=done_fail
        int                  asyncPrepTargetSet = -1;
        ID3D12PipelineState* asyncPsos[191]     = {};
        ID3D12Resource*      asyncStageBuf      = nullptr;
        uint32_t             asyncStageBase     = 0;
        uint32_t             asyncStageBytes    = 0;
        double               asyncCompileMs     = 0.0;
        bool                 asyncPackMissing   = false;
    };
    struct ContextPsos {
        Pass190Set       set4k{};
        Pass190Set       set8k{};
        ID3D12Device*    fgDevice = nullptr;
        PfnDevCreateComputePSO origCreateComputePSO = nullptr;
        std::unique_ptr<std::mutex> psoCreateMtx{};
        ID3D12RootSignature*  multiRootSig = nullptr;
        ID3D12DescriptorHeap* multiHeap    = nullptr;
        ID3D12Resource*       ghostMaskBuf = nullptr; // Per-8x4-wave ghost-candidate bitmask (u7) for pass190_nohud_post fast-skip
        UINT                  multiDescInc = 0;
        uint32_t              multiSliceSeq = 0;
        volatile LONG         multiReady     = 0;
        volatile LONG         ghostMaskReady = 0;
        NeuralScaleState scale{};
        HotSwapState     hotSwap{};
        HANDLE           prewarmThread = nullptr;
        volatile LONG    prewarmCancel = 0;
        bool hasAny() const { return set4k.psoStock190 != nullptr || set8k.psoStock190 != nullptr; }
    };
    ContextPsos pendingCreatePsos{};
    std::unordered_map<void*, std::unique_ptr<ContextPsos>> ctxPsos;
    ContextPsos* activeDispatchCtx = nullptr;

    // 6-slot GPU texture ring holding subsequent generated frames in COMMON state (lazily allocated per active mode!):
    //   3x (1 layer):  [0]=t67                      (G0=t33 in outTex)
    //   4x (2 layers): [0]=t50, [1]=t75             (G0=t25 in outTex)
    //   5x (3 layers): [0]=t40, [1]=t60, [2]=t80    (G0=t20 in outTex)
    //   6x (4 layers): [0]=t33, [1]=t50, [2]=t67, [3]=t83 (G0=t17 in outTex)
    ID3D12Resource* extraRing[RING_SLOTS][MAX_EXTRA_FRAMES] = {};
    int             extraLayersAlloc = 0;
    UINT            extraW = 0, extraH = 0;
    DXGI_FORMAT     extraFmt = DXGI_FORMAT_UNKNOWN;
    UINT            cachedBbW = 0, cachedBbH = 0;
    DXGI_FORMAT     cachedBbFmt = DXGI_FORMAT_UNKNOWN;
    bool            cachedBbValid = false;
    std::atomic<uint32_t> writeSlotSeq{0};

    // Strict FIFO phase queue linking ffxSC->Present() -> realSC->Present()
    std::deque<PresentQueueEntry> presentQueueFifo;
    std::atomic<uint64_t> dispatchedFrameSeq{0};
    std::atomic<uint64_t> lastSeenDispatchSeq{0};
    int     curFrameMult = 2;
    int     curFrameSlot = -1;
    int     curFrameExtraCnt = 0;

    // Real DXGI SwapChain + AMD proxy SwapChain + presentQueue
    void*               scContext = nullptr;
    IDXGISwapChain4*    proxySC = nullptr;
    IDXGISwapChain4*    realSC = nullptr;
    ID3D12CommandQueue* presentQueue = nullptr;
    ID3D12CommandQueue* scGameQueue = nullptr; // non-owning; diagnostic check for sameAsGameQueue
    ID3D12Device*       presentDev = nullptr;
    HWND                gameHwnd = nullptr;
    std::atomic<bool>   realScCanTear{false};
    std::atomic<bool>   realScIsFullscreen{false};
    std::atomic<bool>   tearingOverrideBlocked{false};
    std::atomic<int>    tearingRetryCount{0};
    std::atomic<uint64_t> tearingRetryCooldown{0};
    std::atomic<bool>   tearingDiagLogged{false};
    std::atomic<bool>   tearingFgPrevActive{false};
    bool                highPrioPresentQueue = true;
    std::atomic<bool>   tearFreeMailbox{false};
    std::atomic<bool>   gameRequestedVsync{false};

    // 48-slot non-stalling CommandAllocator ring on presentQueue
    ID3D12CommandAllocator*    cmdAlloc[CMD_RING_SLOTS] = {};
    ID3D12GraphicsCommandList* cmdList[CMD_RING_SLOTS] = {};
    UINT64                     cmdFenceVal[CMD_RING_SLOTS] = {};
    uint32_t                   cmdIdx = 0;
    ID3D12Fence*               fence = nullptr;
    HANDLE                     fenceEv = nullptr;
    UINT64                     fenceVal = 0;
    // Lightweight dedicated GPU completion fence for closed-loop G0/G1 phase alignment (zero extra threads!)
    ID3D12Fence*               paceFence = nullptr;
    HANDLE                     paceFenceG0Evt = nullptr;
    HANDLE                     paceFenceG1Evt = nullptr;
    UINT64                     paceFenceSeq = 0;
    std::atomic<float>         emaG0GpuLagMs{0.0f};
    std::atomic<float>         emaG1GpuLagMs{0.0f};
    std::atomic<float>         ema2xG0LateMs{0.0f};
    int64_t                    last2xG0PresentQpc = 0;
    double                     last2xDtR2G0Ms = 0.0;

    // Timing state: baseDtMs is measured STRICTLY on Game Thread (ffxSC->Present), never polluted by Present sleeps!
    LARGE_INTEGER qpcFreq{};
    int64_t       lastGamePresentQpc = 0;
    int64_t       lastProxyExitQpc = 0;
    std::atomic<double> emaGameBaseDtMs{12.0};
    double        dispEmaBaseDtMs = 12.0;
    double        prevGameDtMs = 0.0;
    int64_t       realPresentTargetQpc = 0;
    double        realPresentMaxWaitMs = 0.0;
    bool          haveRealTarget = false;
    std::atomic<double> lastDispatchMs{0.0};
    std::atomic<double> maxBlitWaitMs{0.0};

    // Lifecycle & teardown safety barriers (prevents ANY UAF on ResizeBuffers / FG disable / SwapChain destroy!)
    std::atomic<bool> scShuttingDown{false};
    std::atomic<bool> scResizing{false};
    std::atomic<int>  activeRealPresents{0};
    std::atomic<int>  activeProxyPresents{0};
    std::atomic<int>  activeMfgDispatches{0};

    // VRR Refresh-Rate Auto/Manual Cap + Dynamic MFG (DFG) + Uniform 1/N AMD Pacer Hook
    OverlaySettings   uiCfg{};
    std::mutex        cfgMtx;
    std::atomic<int>  atomicSelectedMode{2};
    int               vrrMode = VRR_AUTO;
    std::atomic<int>  cachedMonitorHz{0};
    std::atomic<double> activeTargetOutFps{0.0};
    uint64_t          lastMonitorPollTick = 0;
    int64_t           vrrNextProxyQpc = 0;
    double            lastOrigProxyMs = 0.0;
    std::atomic<float> atomicOrigProxyMs{0.0f};
    double            emaUncappedRenderMs = 10.0;
    double            emaVrrWaitMs = 0.0;
    uint64_t          dfgUpSinceTick = 0;
    uint64_t          dfgDownSinceTick = 0;
    uint64_t          dfgLastSwitchTick = 0;
    uint64_t          dfgLastDownTick = 0;
    uint64_t          dfgDownBackoffMs = 2500ULL;
    uint64_t          dfgProbeBackoffMs = 10000ULL;
    uint64_t          dfgProbeReadySinceTick = 0;
    uint64_t          dfgLightSceneSinceTick = 0;
    uint64_t          dfgSwitchGraceUntilTick = 0;
    int               dfgBlockedDownMult = 0;
    double            dfgPreProbeUtil = 0.0;
    double            dfgProbeFailUtil = 0.0;
    double            dfgPeakBusyGpuUtil = 0.94;
    uint64_t          dfgLastStallTick = 0;

    // D3DKMT real-time GPU 3D/Compute utilization probe (background thread: ZERO Game-Thread micro-stutter!)
    std::atomic<bool> gpuProbeInitDone{false};
    std::atomic<bool> gpuProbeReady{false};
    std::atomic<bool> gpuProbeTrustworthy{false};
    LUID              gpuAdapterLuid{};
    uint32_t          gpuNodeCount = 0;
    int               gpuNodeIdOffset = 0x320;
    int64_t           gpuPrevPollQpc = 0;
    int64_t           gpuPrevGlobalNodeRt[16] = {};
    int64_t           gpuPrevProcNodeRt[16] = {};
    std::atomic<double> emaGpuUtil{0.85};
    int               gpuProbeSamples = 0;
    uint32_t          gpuActiveGlobalMask = 0;
    uint32_t          gpuActiveNodeMask = 0;
    uint32_t          gpuPollCycle = 0;
    std::mutex        gpuProbeMtx;
    HANDLE            gpuProbeThread = nullptr;
    HANDLE            gpuProbeStopEvt = nullptr;
    std::atomic<float> liveGpuUtilPct{0.0f};
    std::atomic<bool> dlssgBridgeActive{false};
    std::atomic<int>  lastDlssgSlot{-1};
    std::atomic<int>  lastDlssgExtraCnt{0};
    std::atomic<bool> optiPluginHosted{false};
    bool              pacerHookActive = false;
    std::atomic<int>  requestPacerReset{0}; // 1 = reset if slow (>11.5ms halfDelta), 2 = force reset (hitch)
    std::atomic<int64_t> amdBaseTicks{0};
    std::atomic<int64_t> amdStepTicks{0};
    std::atomic<int64_t> amdDelay1Ticks{0};
    std::atomic<int64_t> lastRealFramePresentQpc{0};
    // Uncorrupted MLFG-to-MLFG 10-sample rolling ring (avoids AMD %rdi's -stddev*k - safetyOffset under-estimate!)
    int64_t           pacerPrevQpc = 0;
    int64_t           pacerRing[10] = {};
    int               pacerRingIdx = 0;
    int               pacerRingCount = 0;
    int               pacerLastMult = 0;
    int64_t           pacerLastBaseT = 0;
    int64_t           pacerLastNetPhaseShiftT = 0;
    int               pacerDecayStreak = 0;
    int               pacerUnwindGrace = 0;
    int               pacerHitchStreak = 0;
    int               emaHitchStreak   = 0;
    uint64_t          fifoEpoch        = 0;
    std::atomic<bool> curAllowAsync{false};
    std::atomic<uint64_t> ratchetUnwindCount{0};
    std::atomic<uint64_t> pacerHookHits{0};
    std::atomic<uint64_t> pacerResetCount{0};
    std::atomic<uint64_t> pacerPhaseFixCount{0};
    double            lastGenDtR2G0Ms = 0.0;
    double            lastGenRemMs    = 0.0;
    double            lastGenBaseMs   = 0.0;
    double            lastGenSubDtMs  = 0.0;
    double            lastGenAmdStepMs = 0.0;
    double            lastRealGapG2RMs = -1.0;
    int               lastGenMult     = 0;
    int               phaseInvertStreak = 0;
    bool              phaseSkipNextGen  = false;
    bool              phaseFixJustApplied = false;
    bool              phaseFixEmptyFollowup = false;
    int               phaseFixVerifyBursts = 0;
    int               phaseInvertSuppressBursts = 0;
    int               phaseHealthyStreak = 0;
    std::atomic<float> atomicVrrWaitMs{0.0f};
    std::atomic<uint64_t> antiLag2TagCount{0};
    std::atomic<uint64_t> antiLag2FallbackTagCount{0};
    IDXGISwapChain*   al2NegCachedSc = nullptr;
    uint64_t          al2NegProbeTick = 0;
    void*             al2DirectExt = nullptr;
    ID3D12Device*     al2DirectDev = nullptr;
    bool              al2DirectProbed = false;
    bool              al2DirectMarkFailed = false;
    uint64_t          lastAutoResetTick = 0;
    int64_t           lastGenLastPresentQpc = 0;

    // Live telemetry & diagnostics
    std::atomic<float> liveBaseFps{0.0f};
    std::atomic<float> liveOutFps{0.0f};
    std::atomic<float> liveBaseMs{0.0f};
    std::atomic<float> liveOutMs{0.0f};
    std::atomic<float> liveJitterMs{0.0f};
    float              prevOutPresentDtMs = 0.0f;
    std::atomic<uint64_t> totalRealPresents{0};
    std::atomic<uint64_t> totalMfgBursts{0};
    std::atomic<int> diagPresentLogsLeft{0};
    std::atomic<bool> hasPresentCb{false};
    int64_t lastRealPresentQpc = 0;

    // Overlay renderer & comprehensive DX12 telemetry/benchmark engine
    OverlayRenderer overlay;
    TelemetryEngine tele;
    std::atomic<ID3D12Device*> lastFgDevice{nullptr};
    int64_t lastOutPresentQpc = 0;

    // Saved original vtable pointers for realSC & proxySC
    HRESULT (STDMETHODCALLTYPE *origPresent)(IDXGISwapChain*, UINT, UINT) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origPresent1)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origSetMaxLatency)(IDXGISwapChain2*, UINT) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origResizeBuffers1)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*) = nullptr;
    void**  hookedRealVt = nullptr;

    HRESULT (STDMETHODCALLTYPE *origProxyPresent)(IDXGISwapChain*, UINT, UINT) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origProxyPresent1)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*) = nullptr;
    void**  hookedProxyVt = nullptr;

    // Temporary hooks for IDXGIFactory2::CreateSwapChainForHwnd and ID3D12Device::CreateCommandQueue
    HRESULT (STDMETHODCALLTYPE *origCreateScForHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) = nullptr;
    HRESULT (STDMETHODCALLTYPE *origCreateCommandQueue)(ID3D12Device*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) = nullptr;

    // Persistent thread-safe CL vtable hooks for pass190 multi-t execution (filtered STRICTLY by curDispatchCl!)
    // CRITICAL:
    //   1. Never per-frame VirtualProtect (safe for multi-threaded DX12 games like Cyberpunk 2077).
    //   2. On modern Windows 11 D3D12Core (e.g. Crimson Desert), each ID3D12GraphicsCommandList owns a
    //      per-instance heap vtable copy whose slots point to the SAME underlying Dispatch / SetPipelineState
    //      implementation. We therefore check live vtable slots directly (catching heap-address reuse and
    //      Reset vtable swaps) and ONLY consume an override entry if a genuinely DIFFERENT (origDispatch,
    //      origSetPSO) function pair appears -> zero leak & unlimited SwapChain/CL recreations!
    using PfnClSetPSO     = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
    using PfnClDispatch   = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
    using PfnClSetCBV     = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
    using PfnClSetHeaps   = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
    using PfnClSetRootSig = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
    using PfnClSetRootTbl = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
    using PfnDevCopySimple = void (STDMETHODCALLTYPE *)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
    struct ClVtOverride {
        void** vt = nullptr;
        std::atomic<PfnClSetPSO>     origSetPSO{nullptr};
        std::atomic<PfnClDispatch>   origDispatch{nullptr};
        std::atomic<PfnClSetCBV>     origSetCBV{nullptr};
        std::atomic<PfnClSetHeaps>   origSetHeaps{nullptr};
        std::atomic<PfnClSetRootSig> origSetRootSig{nullptr};
        std::atomic<PfnClSetRootTbl> origSetRootTbl{nullptr};
    };
    static constexpr int MAX_CL_VT_OVERRIDES = 32;
    ClVtOverride                 clVtOverrides[MAX_CL_VT_OVERRIDES]{};
    std::atomic<int>             clVtOverrideCount{0};
    std::atomic<uint64_t>        clHookPatchCount{0};
    std::atomic<PfnClSetPSO>     origSetPSO{nullptr};
    std::atomic<PfnClDispatch>   origDispatch{nullptr};
    std::atomic<PfnClSetCBV>     origSetCBV{nullptr};
    std::atomic<PfnClSetHeaps>   origSetHeaps{nullptr};
    std::atomic<PfnClSetRootSig> origSetRootSig{nullptr};
    std::atomic<PfnClSetRootTbl> origSetRootTbl{nullptr};

    struct DevCopyOverride {
        void** vt = nullptr;
        std::atomic<PfnDevCopySimple> orig{nullptr};
    };
    static constexpr int MAX_DEV_COPY_OVERRIDES = 8;
    DevCopyOverride               devCopyOverrides[MAX_DEV_COPY_OVERRIDES]{};
    std::atomic<int>              devCopyOverrideCount{0};
    std::atomic<PfnDevCopySimple> origDevCopySimple{nullptr};
    std::atomic<DWORD>            curDispatchTid{0};
    struct RecentDescCopy { SIZE_T dst; SIZE_T src; UINT num; };
    static constexpr uint32_t RECENT_COPY_CAP = 32u;
    RecentDescCopy       recentCopies[RECENT_COPY_CAP]{};
    uint32_t             recentCopyHead = 0;
    ID3D12DescriptorHeap* curAmdHeaps[2] = {};
    UINT                  curAmdHeapCount = 0;
    SIZE_T                curAmdHeapCpu = 0;
    UINT64                curAmdHeapGpu = 0;
    ID3D12RootSignature*  curAmdRootSig = nullptr;
    UINT64                curAmdRootTbl[4] = {};
    UINT64                curAmdCbv[4] = {};
    bool                  multiDispatchLogged = false;
    bool                  multiFallbackLogged = false;

    std::atomic<ID3D12GraphicsCommandList*> curDispatchCl{nullptr};
    ID3D12PipelineState* curClPso = nullptr;
    int                  curClPassId = -1;
    ID3D12Resource*      curDispatchOut = nullptr;
    int                  curDispatchMult = 2;
    int                  curDispatchSlot = 0;
    bool                 dispatchedExtra = false;

    // HUD-Fix: GPU UI-transfer from G0 (after game presentCallback) onto extra frames G1..G4.
    // Enabled ONLY on games with presentCallback (e.g. Mafia 4) â€” zero overhead on HUDLess=1 games!
    bool                 hudFixEnabled = true;
    bool                 hudFixFailed = false;
    bool                 hudFixLogged = false;
    bool                 extraUavCapable = false;
    bool                 hudRawUavCapable = false;
    ID3D12Resource*      g0RawRing[RING_SLOTS] = {};
    std::atomic<bool>    g0RawFilled[RING_SLOTS] = {};
    ID3D12Resource*      curHudRaw = nullptr;
    ID3D12Resource*      hudTex = nullptr;
    ID3D12Device*        hudDev = nullptr;
    ID3D12RootSignature* hudRootSig = nullptr;
    ID3D12PipelineState* hudPso = nullptr;
    ID3D12DescriptorHeap* hudHeap = nullptr;
    UINT                 hudDescInc = 0;
    int                  hudDescLayers = 0;

    // Deep Pacing/Content/Scanout Diagnostic (active ONLY when EnablePacingStats=1; zero overhead when off!)
    bool                 pacingDiagEnabled = false;
    struct DiagGpuEntry {
        uint64_t fenceVal;
        int64_t  cpuQpc;
        int      kind;     // 0=R, 1=G0, 2=G1, 3=G2, 4=G3, 5=G4
        int      mult;
        UINT     presCnt;
        UINT     syncRef;
        int64_t  syncQpc;
    };
    static constexpr uint32_t DIAG_GPU_CAP = 256;
    DiagGpuEntry         diagGpuRing[DIAG_GPU_CAP]{};
    std::atomic<uint64_t> diagGpuWrite{0};
    std::atomic<uint64_t> diagGpuRead{0};
    ID3D12Fence*         diagGpuFence = nullptr;
    uint64_t             diagGpuFenceSeq = 0;
    HANDLE               diagGpuEvt = nullptr;
    HANDLE               diagGpuThread = nullptr;
    std::atomic<bool>    diagGpuStop{false};

    ID3D12Resource*      diagPixBuf = nullptr;
    UINT64               diagPixFenceVal = 0;
    int                  diagPixPhase = 0; // 0=idle, 1=Rprev captured, 2=G0(+G1) captured, 3=Rcurr captured (awaiting fence)
    bool                 diagPixHaveG1 = false;
    bool                 diagPixHaveRaw = false;
    DXGI_FORMAT          diagPixFmt = DXGI_FORMAT_UNKNOWN;
    int                  diagPixMult = 2;
    uint64_t             diagPixCounter = 0;
    uint64_t             diagPixNextBurst = 120;

    // Two-stage zero-hazard 1:1 FIFO-Sync lock (presentCallback / HUD-Fix games):
    // Stage 1 checks ONLY bb0 vs g0RawRing[curSlot] (same slot submitHudFix reads on presentQueue).
    // Stage 2 (triggered only on mismatch) scans safe g0RawRing slots to detect & trim/insert stale pairs.
    ID3D12Resource*      fifoSyncBuf = nullptr;
    UINT64               fifoSyncFenceVal = 0;
    bool                 fifoSyncPending = false;
    bool                 fifoSyncFullScan = false;
    bool                 fifoSyncCapturedFull = false;
    DXGI_FORMAT          fifoSyncFmt = DXGI_FORMAT_UNKNOWN;
    int                  fifoSyncCurSlot = -1;
    uint32_t             fifoSyncValidMask = 0;
    uint32_t             fifoSyncCooldown = 0;
    uint64_t             fifoSyncCaptureEpoch = 0;

    // 1-thread pass190 b0 + t1/t2/t3/t7 inspector (EnablePacingStats=1 only)
    ID3D12Device*        diagInspDev = nullptr;
    ID3D12RootSignature* diagInspRs  = nullptr;
    ID3D12PipelineState* diagInspPso = nullptr;
    ID3D12Resource*      diagInspGpu = nullptr;
    ID3D12Resource*      diagInspRb  = nullptr;
    std::mutex           diagInspCsMtx;
    ID3DBlob*            diagInspCsBlob = nullptr;
    bool                 diagInspFailed = false;
    bool                 diagInspPending = false;
    uint64_t             diagInspSeq = 0;
    uint64_t             diagInspLastDispatchSeq = 0;
    std::atomic<uint64_t> lastFgConfigureTick{0};

    // Automatic broken/black HUDLess watchdog with hysteresis & exact-zero dark-scene protection
    // hudlessGuardStatus: 0=OFF, 1=OK (verified non-black), 2=FALLBACK (switched to presentColor), 3=CHECK, 4=FIX (presentCb HUD-Fix)
    std::atomic<bool>    hudlessCurrentlyAttached{false};
    std::atomic<bool>    rawHudlessAttached{false};
    std::atomic<bool>    autoDisableHudless{false};
    std::atomic<int>     disableHudlessCfg{0}; // 0=auto, 1=force disable, 2=force keep
    std::atomic<int>     hudlessGuardStatus{0};
    bool                 hudlessGuardChecked = false;
    int                  hudlessGuardBlackStreak = 0;
    int                  hudlessGuardOkStreak = 0;
    int                  hudlessGuardProbeLogCount = 0;
    bool                 hudlessGuardHavePrevFlow = false;
    float                hudlessGuardPrevMaxF = -1.0f;
    float                hudlessGuardPrevF0x = 0.0f;
    int                  hudlessGuardTrips = 0;
    uint64_t             hudlessGuardTripTick = 0;
    bool                 hudlessGuardConfirmedGameplayTrip = false;

    // Cross-engine state tracking: explicit FFX transfer function (0=SDR, 1=PQ, 2=scRGB, -1=unknown)
    // and actual DXGI SwapChain buffer count after fallback-aware creation/resize.
    std::atomic<int>     lastKnownTransferFunc{-1};
    std::atomic<UINT>    actualRealBufCount{MIN_REAL_SWAPCHAIN_BUFFERS};

    // Standalone / Dispatch-Only Direct-SwapChain MFG mode (e.g. LarpCity GTA 6 `larp.exe`):
    // Active ONLY when the host creates its own DXGI SwapChain without AMD's FfxFrameGenerationSwapChain (0x0003000x).
    // Automatically hands off cleanly if a WRAP_DX12 / FOR_HWND_DX12 SwapChain is created later.
    std::atomic<bool>    directSwapChainMode{false};
    std::atomic<bool>    lateAttachedPresentQueue{false};
    bool                 isLarpHost = false;
    bool                 larpPostHudActive = false;
    bool                 directAddedWaitableFlag = false;
    int                  directBufBumpCfg = 0; // 0=auto (safe whitelist), 1=force 12 buffers, -1=disable bump
    void**               directFactoryVt = nullptr;
    std::atomic<bool>    directFactoryHookInstalled{false};
    ID3D12CommandQueue*  directGameQueue = nullptr;    // Host's 3D queue (when SwapChain uses our dedicated HIGH-priority presentQueue)
    ID3D12CommandQueue*  directStagingQueue = nullptr; // Dedicated staging queue: runs presCl_G0/presCl_Rn + proxy->stage copies so Wait(Frame N+1) NEVER stalls dedicatedPresentQ!
    ID3D12Fence*         directSyncFence = nullptr;    // Cross-queue GPU fence: directGameQueue <-> directStagingQueue <-> asyncPacerThread
    std::atomic<UINT64>  directSyncFenceVal{0};
    IDXGISwapChain4*     directProxySC = nullptr;      // Active DirectProxySwapChain wrapper (non-owning; host holds COM ref)
    std::mutex           presentQueueMtx;              // Leaf lock serializing dedicatedPresentQ submissions & origPresent
    std::mutex           stagingQueueMtx;              // Leaf lock serializing directStagingQueue submissions
    static constexpr int STAGING_CMD_SLOTS = 16;
    ID3D12CommandAllocator*    stagingCmdAlloc[STAGING_CMD_SLOTS] = {};
    ID3D12GraphicsCommandList* stagingCmdList[STAGING_CMD_SLOTS] = {};
    UINT64                     stagingCmdFenceVal[STAGING_CMD_SLOTS] = {};
    uint32_t                   stagingCmdIdx = 0;
    ID3D12Fence*               stagingCmdFence = nullptr;
    UINT64                     stagingCmdFenceSeq = 0;
    HANDLE                     stagingCmdFenceEv = nullptr;
    std::atomic<ID3D12Resource*> directProxyBufTable[16]{};
    std::atomic<uint8_t>         directProxyBufGenFlag[16]{};
    std::atomic<uint8_t>         directProxyBufRedirected[16]{};
    std::atomic<UINT64>          directProxyStageFence[16]{};
    std::atomic<uint32_t>        directProxyBufCount{0};
    struct DirectPresClTag {
        std::atomic<ID3D12GraphicsCommandList*> cl{nullptr};
        std::atomic<int> kind{0};    // 0=none, 1=G0, 2=R_n
        std::atomic<int> dstIdx{-1}; // proxyBufs slot [0..15] or -1
    };
    static constexpr int DIRECT_PRES_CL_CAP = 32;
    DirectPresClTag      directPresClTags[DIRECT_PRES_CL_CAP]{};
    std::atomic<UINT64>  directLastGenFrameFence{0};
    std::atomic<bool>    directHaveGenFenceForReal{false};
    std::atomic<bool>    directPresClRedirected{false};
    std::atomic<bool>    directPresClBypassLogged{false};

    using PfnQueueExecCl = void (STDMETHODCALLTYPE *)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    using PfnClCopyRes   = void (STDMETHODCALLTYPE *)(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*);
    void**                        hookedDirectQueueVt = nullptr;
    std::atomic<PfnQueueExecCl>   origDirectQueueExecCl{nullptr};
    struct ClCopyOverride {
        void** vt = nullptr;
        std::atomic<PfnClCopyRes> orig{nullptr};
    };
    static constexpr int          MAX_CL_COPY_OVERRIDES = 32;
    ClCopyOverride                clCopyOverrides[MAX_CL_COPY_OVERRIDES]{};
    std::atomic<int>              clCopyOverrideCount{0};
    std::atomic<PfnClCopyRes>     origDirectCopyRes{nullptr};
    std::mutex                    directCopyMtx;
    static constexpr int          DIRECT_GEN_OUT_CAP = 8;
    std::atomic<ID3D12Resource*>  directGenOutRing[DIRECT_GEN_OUT_CAP]{};
    std::atomic<uint32_t>         directGenOutWrite{0};
    std::atomic<ID3D12Resource*>  directPendingGenBb{nullptr};
    std::atomic<bool>             directCopyTrackerActive{false};
    std::atomic<uint64_t>         directG0MatchedCount{0};

    // Direct-mode 1/N uniform frame pacing & base-frame timing (presenter & game thread)
    int64_t              directPrevG0Qpc = 0;
    int64_t              directPrevRealBaseQpc = 0;
    int64_t              directG0PeriodRing[10] = {};
    int                  directG0RingIdx = 0;
    int                  directG0RingCount = 0;
    int64_t              directRealTargetQpc = 0;
    double               directRealMaxWaitMs = 0.0;
    bool                 directHaveRealTarget = false;
    int64_t              directPrevRealTickQpc = 0;
    int64_t              directVrrNextQpc = 0;
    std::atomic<float>   directEmaVrrWaitMs{0.0f};
    bool                 directFmtWarnLogged = false;

    // Depth-Aware (Z-Occ Lite) & FG Guard (Head/Whip Protection): independent live HUD toggles.
    // Both default = OFF (pure v1.5.6 pass190 shader, 0.00ms overhead & zero regression on all games!).
    std::atomic<bool>    depthAwareLive{false};
    std::atomic<bool>    fgGuardLive{false};
    std::atomic<bool>    antiGhostLive{false};
    std::atomic<uint32_t> fgCreateFlags{0};  // FFX_API_CREATE_FRAMEGENERATION_FLAG_ENABLE_DEPTH_INVERTED=0x8, INFINITE=0x10
    std::mutex           depthMtx;
    ID3D12Device*        depthDev = nullptr;
    ID3D12RootSignature* depthRootSig = nullptr;
    ID3D12PipelineState* depthPso = nullptr;
    ID3D12DescriptorHeap* depthHeap = nullptr;
    UINT                 depthDescInc = 0;
    uint32_t             depthSliceSeq = 0;
    static constexpr int DEPTH_RING_SLOTS = 8;
    ID3D12Resource*      depthRing[DEPTH_RING_SLOTS] = {};
    uint64_t             depthSlotFrameId[DEPTH_RING_SLOTS] = {};
    uint64_t             depthSlotPrevFrameId[DEPTH_RING_SLOTS] = {};
    int                  depthSlotPrevIdx[DEPTH_RING_SLOTS] = {-1,-1,-1,-1,-1,-1,-1,-1};
    bool                 depthSlotReset[DEPTH_RING_SLOTS] = {};
    bool                 depthSlotValid[DEPTH_RING_SLOTS] = {};
    uint64_t             depthLastPrepFrameId = 0;
    uint64_t             curDispatchFrameId = 0;
    uint32_t             depthW = 0;
    uint32_t             depthH = 0;
    uint32_t             depthWriteSeq = 0;
    std::atomic<int>     depthCurSlot{-1};
    std::atomic<int>     depthPrevSlot{-1};
    std::atomic<int>     depthValidFrames{0};
    std::atomic<bool>    depthCaptureFailed{false};
    bool                 depthCaptureLogged = false;
    bool                 depthMultiLogged = false;
};

static EngineState g_mfg;

static void upgradePacerReset(int level) {
    int cur = g_mfg.requestPacerReset.load(std::memory_order_acquire);
    while (cur < level && !g_mfg.requestPacerReset.compare_exchange_weak(cur, level, std::memory_order_acq_rel, std::memory_order_acquire)) {}
}

static int queryMonitorRefreshHz(HWND hwnd) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    HWND targetWnd = hwnd ? hwnd : GetForegroundWindow();
    if (targetWnd) {
        HMONITOR hMon = MonitorFromWindow(targetWnd, MONITOR_DEFAULTTONEAREST);
        if (hMon) {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(hMon, &mi)) {
                if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) &&
                    dm.dmDisplayFrequency >= 30 && dm.dmDisplayFrequency <= 1000) {
                    return (int)dm.dmDisplayFrequency;
                }
            }
        }
    }
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) &&
        dm.dmDisplayFrequency >= 30 && dm.dmDisplayFrequency <= 1000) {
        return (int)dm.dmDisplayFrequency;
    }
    return 0;
}

static void resetTearingRetryState() {
    g_mfg.tearingOverrideBlocked.store(false, std::memory_order_release);
    g_mfg.tearingRetryCount.store(0, std::memory_order_relaxed);
    g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
    g_mfg.tearingDiagLogged.store(false, std::memory_order_release);
}

static void maybeAllowTearingRetry(bool fgActive) {
    const bool prevFg = g_mfg.tearingFgPrevActive.exchange(fgActive, std::memory_order_acq_rel);
    if (!g_mfg.tearingOverrideBlocked.load(std::memory_order_acquire)) return;
    if (!fgActive) return;
    const int retries = g_mfg.tearingRetryCount.load(std::memory_order_relaxed);
    if (retries >= 4) return;
    const bool fgEdge = !prevFg;
    const bool cooldownHit = (g_mfg.tearingRetryCooldown.fetch_add(1, std::memory_order_relaxed) + 1ULL) >= 120ULL;
    if (fgEdge || cooldownHit) {
        g_mfg.tearingRetryCount.fetch_add(1, std::memory_order_relaxed);
        g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
        g_mfg.tearingOverrideBlocked.store(false, std::memory_order_release);
    }
}

static void refreshMonitorHz(HWND hwnd, bool forceLog = false) {
    int hz = queryMonitorRefreshHz(hwnd);
    if (hz <= 0) return;
    int prev = g_mfg.cachedMonitorHz.exchange(hz, std::memory_order_acq_rel);
    if ((forceLog || hz != prev) && g_mfg.log) {
        OverlaySettings snap{};
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); snap = g_mfg.uiCfg; }
        if (snap.vrrMode == VRR_OFF) {
            g_mfg.log("[RDNA-MLFG] MFG: Active display refresh=%d Hz (mode=OFF / UNCAPPED MAX FPS)\n", hz);
        } else {
            int effHz = (snap.vrrMode == VRR_AUTO) ? hz : snap.vrrManualHz;
            double vrrCeil = (double)effHz * 0.965;
            g_mfg.log("[RDNA-MLFG] MFG: Active display refresh=%d Hz (mode=%s, effHz=%d Hz -> VRR ceiling=%.1f FPS, maxBase: 3x=%.1f 4x=%.1f 5x=%.1f 6x=%.1f)\n",
                hz, (snap.vrrMode == VRR_AUTO) ? "AUTO" : "MANUAL", effHz, vrrCeil, vrrCeil / 3.0, vrrCeil / 4.0, vrrCeil / 5.0, vrrCeil / 6.0);
        }
    }
}

// Zero-dependency real-time GPU 3D/Compute utilization probe via gdi32!D3DKMTQueryStatistics.
// Runs on a dedicated low-priority background thread (200 ms cadence) so kernel D3DKMT calls
// (which can take 3-4 ms on Win11 26300) NEVER stall the Game Thread or hurt 1% Low!
static void pollGpuUtilSampleOnce(LONG (WINAPI *sQueryStats)(void*)) {
    if (!sQueryStats || g_mfg.qpcFreq.QuadPart <= 0) return;
    LARGE_INTEGER qNow{};
    QueryPerformanceCounter(&qNow);
    const int64_t nowQpc = qNow.QuadPart;
    const double dtSec = double(nowQpc - g_mfg.gpuPrevPollQpc) / double(g_mfg.qpcFreq.QuadPart);
    if (dtSec < 0.05) return;
    g_mfg.gpuPrevPollQpc = nowQpc;
    if (dtSec > 5.0) {
        alignas(16) uint8_t reBuf[2048] = {};
        for (uint32_t n = 0; n < g_mfg.gpuNodeCount; ++n) {
            memset(reBuf, 0, sizeof(reBuf));
            *(uint32_t*)(reBuf + 0x00) = 5u;
            memcpy(reBuf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
            *(uint32_t*)(reBuf + g_mfg.gpuNodeIdOffset) = n;
            if (sQueryStats(reBuf) == 0) {
                g_mfg.gpuPrevGlobalNodeRt[n] = *(int64_t*)(reBuf + 0x18);
            }
        }
        HANDLE hCurProcRe = GetCurrentProcess();
        for (uint32_t n = 0; n < g_mfg.gpuNodeCount; ++n) {
            memset(reBuf, 0, sizeof(reBuf));
            *(uint32_t*)(reBuf + 0x00) = 6u;
            memcpy(reBuf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
            memcpy(reBuf + 0x10, &hCurProcRe, sizeof(HANDLE));
            *(uint32_t*)(reBuf + g_mfg.gpuNodeIdOffset) = n;
            if (sQueryStats(reBuf) == 0) {
                g_mfg.gpuPrevProcNodeRt[n] = *(int64_t*)(reBuf + 0x18);
            }
        }
        return;
    }

    const double dt100ns = dtSec * 1e7; // RunningTime is in 100-ns units
    alignas(16) uint8_t buf[2048] = {};
    double maxUtil = 0.0;

    const uint32_t cycle = g_mfg.gpuPollCycle++;
    const bool inWarmup = (cycle < 5u);
    const bool rescanAll = inWarmup || ((cycle % 25u) == 0u);
    const uint32_t allNodesMask = (g_mfg.gpuNodeCount >= 32u) ? 0xFFFFFFFFu : ((1u << g_mfg.gpuNodeCount) - 1u);

    const uint32_t prevGlobalMask = g_mfg.gpuActiveGlobalMask;
    const uint32_t queryGlobalMask = rescanAll ? allNodesMask : (prevGlobalMask | 1u);
    for (uint32_t n = 0; n < g_mfg.gpuNodeCount; ++n) {
        const uint32_t bit = 1u << n;
        if ((queryGlobalMask & bit) == 0u) continue;
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 5u;
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        *(uint32_t*)(buf + g_mfg.gpuNodeIdOffset) = n;
        if (sQueryStats(buf) == 0) {
            int64_t rt = *(int64_t*)(buf + 0x18);
            int64_t dRt = rt - g_mfg.gpuPrevGlobalNodeRt[n];
            g_mfg.gpuPrevGlobalNodeRt[n] = rt;
            if (dRt > 0) {
                g_mfg.gpuActiveGlobalMask |= bit;
                if (inWarmup || (prevGlobalMask & bit) != 0u || n == 0u) {
                    double u = (double)dRt / dt100ns;
                    if (u > maxUtil) maxUtil = u;
                }
            }
        }
    }

    HANDLE hCurProc = GetCurrentProcess();
    const uint32_t prevMask = g_mfg.gpuActiveNodeMask;
    const uint32_t queryMask = rescanAll
        ? allNodesMask
        : (prevMask ? prevMask : 1u);
    for (uint32_t n = 0; n < g_mfg.gpuNodeCount; ++n) {
        const uint32_t bit = 1u << n;
        if ((queryMask & bit) == 0u) continue;
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 6u;
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        memcpy(buf + 0x10, &hCurProc, sizeof(HANDLE));
        *(uint32_t*)(buf + g_mfg.gpuNodeIdOffset) = n;
        if (sQueryStats(buf) == 0) {
            int64_t rt = *(int64_t*)(buf + 0x18);
            int64_t dRt = rt - g_mfg.gpuPrevProcNodeRt[n];
            g_mfg.gpuPrevProcNodeRt[n] = rt;
            if (dRt > 0) {
                g_mfg.gpuActiveNodeMask |= bit;
                if (inWarmup || (prevMask & bit) != 0u) {
                    double u = (double)dRt / dt100ns;
                    if (u > maxUtil) maxUtil = u;
                }
            }
        }
    }

    const double clampedUtil = std::clamp(maxUtil, 0.02, 1.0);
    double curEma = g_mfg.emaGpuUtil.load(std::memory_order_relaxed);
    if (g_mfg.gpuProbeSamples == 0) {
        curEma = clampedUtil;
    } else {
        const double alpha = (clampedUtil > curEma) ? 0.35 : 0.20;
        curEma = curEma * (1.0 - alpha) + clampedUtil * alpha;
    }
    g_mfg.emaGpuUtil.store(curEma, std::memory_order_relaxed);
    g_mfg.gpuProbeSamples++;
    g_mfg.liveGpuUtilPct.store((float)(curEma * 100.0), std::memory_order_relaxed);
    const double mlfgGpuMsNow = (double)g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed);
    const double baseDtNow    = g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed);
    const bool mlfgProvesBusy = (mlfgGpuMsNow >= 0.5 && baseDtNow >= 3.0 && baseDtNow <= 100.0);
    const double minPlausibleUtil = mlfgProvesBusy ? std::min(0.50, (mlfgGpuMsNow / baseDtNow) * 0.75) : 0.0;
    const bool probeTrustworthy = (g_mfg.gpuProbeSamples >= 2) &&
        (!mlfgProvesBusy || curEma >= minPlausibleUtil);
    g_mfg.gpuProbeTrustworthy.store(probeTrustworthy, std::memory_order_relaxed);
}

static DWORD WINAPI gpuProbeThreadProc(LPVOID param) {
    using PfnD3dkmtQueryStats = LONG (WINAPI *)(void*);
    auto sQueryStats = (PfnD3dkmtQueryStats)param;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    HANDLE stopEvt = g_mfg.gpuProbeStopEvt;
    while (stopEvt && WaitForSingleObject(stopEvt, 200) == WAIT_TIMEOUT) {
        if (g_mfg.scShuttingDown.load(std::memory_order_acquire) || !g_mfg.gpuProbeReady.load(std::memory_order_acquire)) {
            break;
        }
        pollGpuUtilSampleOnce(sQueryStats);
    }
    return 0;
}

static void stopGpuProbeThread(bool waitThread = true) {
    HANDLE hThread = nullptr;
    HANDLE hEvt = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mfg.gpuProbeMtx);
        g_mfg.gpuProbeReady.store(false, std::memory_order_release);
        g_mfg.gpuProbeInitDone.store(false, std::memory_order_release);
        hThread = g_mfg.gpuProbeThread;
        hEvt    = g_mfg.gpuProbeStopEvt;
        g_mfg.gpuProbeThread  = nullptr;
        g_mfg.gpuProbeStopEvt = nullptr;
    }
    if (hEvt) SetEvent(hEvt);
    if (hThread) {
        if (waitThread) WaitForSingleObject(hThread, 1000);
        CloseHandle(hThread);
    }
    if (hEvt) CloseHandle(hEvt);
}

static void pollGpuUtil(int64_t nowQpc) {
    // Fast lock-free exit once background probe thread is running (0.00 ms on Game Thread!)
    if (g_mfg.gpuProbeInitDone.load(std::memory_order_acquire)) return;
    if (g_mfg.qpcFreq.QuadPart <= 0) return;

    using PfnD3dkmtQueryStats = LONG (WINAPI *)(void*);
    static PfnD3dkmtQueryStats sQueryStats = nullptr;
    static bool sLoadedFn = false;
    if (!sLoadedFn) {
        sLoadedFn = true;
        HMODULE gdi = GetModuleHandleA("gdi32.dll");
        if (!gdi) gdi = LoadLibraryA("gdi32.dll");
        if (gdi) sQueryStats = (PfnD3dkmtQueryStats)GetProcAddress(gdi, "D3DKMTQueryStatistics");
    }
    if (!sQueryStats) return;

    std::lock_guard<std::mutex> lk(g_mfg.gpuProbeMtx);
    if (g_mfg.gpuProbeInitDone.load(std::memory_order_relaxed)) return;

    ID3D12Device* dev = g_mfg.presentDev;
    ID3D12Device* tmpDev = nullptr;
    if (!dev && g_mfg.presentQueue) {
        if (SUCCEEDED(g_mfg.presentQueue->GetDevice(IID_PPV_ARGS(&tmpDev)))) dev = tmpDev;
    }
    if (!dev) return; // Wait until presentQueue/presentDev is ready

    g_mfg.gpuAdapterLuid = dev->GetAdapterLuid();
    if (tmpDev) tmpDev->Release();
    g_mfg.gpuProbeInitDone.store(true, std::memory_order_release);

    alignas(16) uint8_t buf[2048] = {};
    *(uint32_t*)(buf + 0x00) = 0u; // D3DKMT_QUERYSTATISTICS_ADAPTER
    memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
    if (sQueryStats(buf) != 0) return;
    uint32_t nodeCnt = *(uint32_t*)(buf + 0x1C);
    if (nodeCnt == 0) return;
    if (nodeCnt > 16) nodeCnt = 16;

    // Self-verify exact QueryNode.NodeId offset (0x320 on Win10/Win11 x64; auto-probes if ever shifted)
    int foundOff = -1;
    auto testNodeOff = [&](int off) -> bool {
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 5u; // D3DKMT_QUERYSTATISTICS_NODE
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        *(uint32_t*)(buf + off) = 999u; // Invalid node must fail
        if (sQueryStats(buf) == 0) return false;
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 5u;
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        *(uint32_t*)(buf + off) = 0u; // Node 0 must succeed
        return (sQueryStats(buf) == 0);
    };
    if (testNodeOff(0x320)) {
        foundOff = 0x320;
    } else {
        for (int off = 0x2F0; off <= 0x360; off += 4) {
            if (testNodeOff(off)) { foundOff = off; break; }
        }
    }
    if (foundOff < 0) return;

    g_mfg.gpuNodeCount = nodeCnt;
    g_mfg.gpuNodeIdOffset = foundOff;
    g_mfg.gpuPrevPollQpc = nowQpc;

    for (uint32_t n = 0; n < nodeCnt; ++n) {
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 5u;
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        *(uint32_t*)(buf + foundOff) = n;
        g_mfg.gpuPrevGlobalNodeRt[n] = (sQueryStats(buf) == 0) ? *(int64_t*)(buf + 0x18) : 0;
    }

    HANDLE hCurProc = GetCurrentProcess();
    for (uint32_t n = 0; n < nodeCnt; ++n) {
        memset(buf, 0, sizeof(buf));
        *(uint32_t*)(buf + 0x00) = 6u; // D3DKMT_QUERYSTATISTICS_PROCESS_NODE
        memcpy(buf + 0x04, &g_mfg.gpuAdapterLuid, sizeof(LUID));
        memcpy(buf + 0x10, &hCurProc, sizeof(HANDLE));
        *(uint32_t*)(buf + foundOff) = n;
        g_mfg.gpuPrevProcNodeRt[n] = (sQueryStats(buf) == 0) ? *(int64_t*)(buf + 0x18) : 0;
    }

    g_mfg.gpuProbeTrustworthy.store(false, std::memory_order_relaxed);
    g_mfg.gpuProbeSamples = 0;
    g_mfg.gpuActiveGlobalMask = 1u;
    g_mfg.gpuActiveNodeMask = 0;
    g_mfg.gpuPollCycle = 0;
    g_mfg.gpuProbeStopEvt = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    g_mfg.gpuProbeReady.store(true, std::memory_order_release);
    if (g_mfg.gpuProbeStopEvt) {
        g_mfg.gpuProbeThread = CreateThread(nullptr, 0, gpuProbeThreadProc, (LPVOID)sQueryStats, 0, nullptr);
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] DFG: GPU utilization probe ACTIVE (async D3DKMT nodes=%u, nodeOff=0x%X)\n",
            nodeCnt, foundOff);
    }
}

// Called directly from ANY of the 5 AMD Interpolation Thread pacer copies once per base frame!
// Guarantees:
//   1. True uniform 1/N frame spacing:
//        2x:   delay[0]=1/2, delay[1]=1/2 (100% stock AMD)
//        3x:   delay[0]=1/3, delay[1]=2/3 -> R->G0->G1->R spaced 1/3 each
//        4x-6x: delay[0]=1/N, delay[1]=(N-1)/N -> equal 1/N spacing across R->G0..G_{N-2}->R
//   2. Zero-stall, zero-FIFO-wipe instant reset of AMD's 10-frame rolling-average ring when recovering from a lock/hitch!
static uint32_t handleAmdPacerHookImpl(
    int64_t   halfDelta,
    uint32_t* pRingAndCnt,
    int64_t*  outDelay0,
    int64_t*  outDelay1)
{
    uint64_t hits = g_mfg.pacerHookHits.fetch_add(1, std::memory_order_relaxed) + 1;
    if (hits == 1 && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Uniform 1/N AMD pacer hook ACTIVE (first hit, halfDelta=%lld)\n", (long long)halfDelta);
    }

    const int req = g_mfg.requestPacerReset.exchange(0, std::memory_order_acq_rel);
    const int64_t slowHalfThresh = (g_mfg.qpcFreq.QuadPart * 115LL) / 10000LL; // 11.5 ms (< 43.5 Base FPS)
    if (req == 2) {
        if (pRingAndCnt) {
            pRingAndCnt[0] = 0; // ringIdx = 0
            pRingAndCnt[1] = 0; // sampleCount = 0
        }
        g_mfg.pacerPrevQpc = 0;
        g_mfg.pacerRingIdx = 0;
        g_mfg.pacerRingCount = 0;
        g_mfg.pacerLastBaseT = 0;
        g_mfg.pacerLastNetPhaseShiftT = 0;
        g_mfg.pacerDecayStreak = 0;
        g_mfg.pacerHitchStreak = 0;
        g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
        *outDelay0 = 0;
        *outDelay1 = 0;
        g_mfg.amdBaseTicks.store(0, std::memory_order_release);
        g_mfg.amdStepTicks.store(0, std::memory_order_release);
        g_mfg.amdDelay1Ticks.store(0, std::memory_order_release);
        g_mfg.pacerResetCount.fetch_add(1, std::memory_order_relaxed);
        return 1; // Trampoline zeroes cached esi (ringIdx) & edi (halfDelta)!
    }

    // Lock-step exact per-frame multiplier from FIFO + live FIFO depth for GPU-phase headroom check
    int mult = g_mfg.multiplier.load(std::memory_order_acquire);
    size_t pacerFifoSize = 0;
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        pacerFifoSize = g_mfg.presentQueueFifo.size();
        for (const auto& e : g_mfg.presentQueueFifo) {
            if (e.isGenerated && e.mult >= 2 && e.mult <= 6) {
                mult = e.mult;
                break;
            }
        }
    }

    const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
    const double targetOut = g_mfg.activeTargetOutFps.load(std::memory_order_relaxed);
    const bool vrrCapped = (targetOut >= 30.0);
    const double vrrFloorMs = vrrCapped ? std::clamp((1000.0 * (double)mult) / targetOut, 3.0, 120.0) : 0.0;
    const int64_t vrrFloorTicks = (int64_t)(vrrFloorMs * qpcMs);
    const int64_t loTicks = (int64_t)(3.0 * qpcMs);
    const int64_t hiTicks = (int64_t)(125.0 * qpcMs);

    uint32_t didAmdReset = 0;
    if (req == 1 || g_mfg.pacerLastMult != mult) {
        g_mfg.pacerRingIdx = 0;
        g_mfg.pacerRingCount = 0;
        g_mfg.pacerPrevQpc = 0;
        g_mfg.pacerLastBaseT = 0;
        g_mfg.pacerLastNetPhaseShiftT = 0;
        g_mfg.pacerDecayStreak = 0;
        g_mfg.pacerHitchStreak = 0;
        g_mfg.pacerLastMult = mult;
        g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
        if (req == 1 && halfDelta > slowHalfThresh) {
            if (pRingAndCnt) {
                pRingAndCnt[0] = 0;
                pRingAndCnt[1] = 0;
            }
            g_mfg.pacerResetCount.fetch_add(1, std::memory_order_relaxed);
            didAmdReset = 1;
        }
    }

    // Measure TRUE uncorrupted MLFG-to-MLFG base frame period directly on AMD's Pacer Thread!
    // (Disassembly at 0xD0F1..0xD113 proves AMD's %rdi = avg*0.5 - stddev*kVar - safetyOffset,
    //  which shrinks by 40-65% on RDNA 2 under frametime variance and crushed subDt to 0.00-0.15 ms!)
    int64_t trueBaseT = 0;
    const int64_t prevNetPhaseShiftT = g_mfg.pacerLastNetPhaseShiftT;
    g_mfg.pacerLastNetPhaseShiftT = 0;
    if (g_mfg.qpcFreq.QuadPart > 0) {
        LARGE_INTEGER pNow{};
        QueryPerformanceCounter(&pNow);
        const int64_t rawDtP = (g_mfg.pacerPrevQpc > 0) ? (pNow.QuadPart - g_mfg.pacerPrevQpc) : 0;
        g_mfg.pacerPrevQpc = pNow.QuadPart;
        // Strip our own intentional GPU-phase shift overshoot so baseT NEVER ratchets upward!
        const int64_t dtP = (prevNetPhaseShiftT > 0 && rawDtP > loTicks + prevNetPhaseShiftT)
            ? (rawDtP - prevNetPhaseShiftT) : rawDtP;
        if (dtP >= loTicks && dtP <= hiTicks) {
            const int64_t hitchFloorTicks = (int64_t)(45.0 * qpcMs);
            const bool rawHitch = (g_mfg.pacerLastBaseT > loTicks) &&
                                  (dtP > g_mfg.pacerLastBaseT * 2LL) &&
                                  ((dtP > hitchFloorTicks) || (g_mfg.lastDispatchMs.load(std::memory_order_relaxed) > 30.0));
            bool hitchOutlier = false;
            if (rawHitch) {
                if (++g_mfg.pacerHitchStreak <= 2) {
                    hitchOutlier = true;
                }
            } else {
                g_mfg.pacerHitchStreak = 0;
            }
            int64_t sampleT = hitchOutlier ? g_mfg.pacerLastBaseT : dtP;
            // Cap single-frame upward spikes to +15% so transient 1-frame hitches / mode-switch spikes
            // (e.g. 27-32 ms) cannot inflate baseT into a 4X-6X Presenter ratchet; sustained slowdowns
            // still adapt cleanly within 2-3 frames.
            if (g_mfg.pacerLastBaseT > loTicks && g_mfg.pacerRingCount >= 2 && !hitchOutlier) {
                const int64_t maxStepUpT = (g_mfg.pacerLastBaseT * 1150LL) / 1000LL;
                if (sampleT > maxStepUpT) sampleT = maxStepUpT;
            }
            const bool aboveVrr = (!vrrCapped) || (g_mfg.pacerLastBaseT > vrrFloorTicks + (int64_t)(0.5 * qpcMs));
            const float gpuPctNow = g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed);
            const float origProxyNow = g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed);
            const bool haveGpuNow = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed) && (gpuPctNow > 1.0f);
            // Unwind both genuine scene speedups (>4.5% faster) AND true self-sustaining Presenter ratchet traps
            // (where origProxyPresent actually blocks >= 6 ms waiting on Presenter while GPU has headroom).
            // Never fire on steady CPU/GPU-limited frames where origProxyNow < 6 ms (effBaseT = 99.0% would
            // otherwise cause false -6..-10% sawtooth unwinds every few frames, e.g. 282x in Cyberpunk 2077!).
            if (aboveVrr && g_mfg.pacerLastBaseT > loTicks) {
                const bool al2Active     = (g_mfg.antiLag2TagCount.load(std::memory_order_relaxed) > 0);
                const bool bigSpeedup    = (dtP < (g_mfg.pacerLastBaseT * 750LL) / 1000LL);
                const bool fastSpeedup   = (dtP < (g_mfg.pacerLastBaseT * 955LL) / 1000LL);
                const float al2ProxyThresh = (haveGpuNow && gpuPctNow < 70.0f) ? 10.0f : 14.0f;
                const bool proxyBlocked  = (origProxyNow >= 6.0f) && (!al2Active || origProxyNow >= al2ProxyThresh);
                // When Anti-Lag 2 is active, origProxyPresent intentionally waits for GPU pacing; only unwind
                // ratchetLocked when a trustworthy GPU probe confirms genuine GPU headroom (< 89%, catching
                // 4X-6X 80-88% Presenter ratchet traps without false-firing at 92-98% GPU saturation).
                const bool gpuHasHeadroom = haveGpuNow ? (gpuPctNow < 89.0f) : !al2Active;
                const bool ratchetLocked = proxyBlocked &&
                    gpuHasHeadroom &&
                    (dtP <= (g_mfg.pacerLastBaseT * 1008LL) / 1000LL);
                if (g_mfg.pacerUnwindGrace > 0) {
                    // 1-frame grace after an unwind: the already-in-flight previous Presenter sleep still reports
                    // pre-unwind dtP; do not wipe pacerDecayStreak or re-poison pacerRing with the stale slow sample!
                    g_mfg.pacerUnwindGrace--;
                    if (proxyBlocked && gpuHasHeadroom) {
                        sampleT = std::min(sampleT, g_mfg.pacerLastBaseT);
                    }
                } else if (bigSpeedup) {
                    g_mfg.pacerDecayStreak += 4; // snap back in 2 frames after a post-stall baseT inflation
                } else if (fastSpeedup || ratchetLocked) {
                    g_mfg.pacerDecayStreak += 2; // unwinds in 4 consecutive frames (~150ms)
                } else {
                    g_mfg.pacerDecayStreak = 0;
                }
            } else {
                g_mfg.pacerDecayStreak = 0;
                g_mfg.pacerUnwindGrace = 0;
            }
            if (g_mfg.pacerDecayStreak >= 8) {
                const int64_t pullPct = (origProxyNow >= 6.0f && haveGpuNow && gpuPctNow < 78.0f) ? 90LL : 95LL;
                int64_t pullT = std::clamp((g_mfg.pacerLastBaseT * pullPct) / 100LL, std::max(loTicks, vrrFloorTicks), hiTicks);
                if (origProxyNow < 6.0f && dtP > pullT) pullT = dtP; // on genuine speedup, never undershoot real dtP
                sampleT = pullT;
                for (int i = 0; i < g_mfg.pacerRingCount; ++i) {
                    if (g_mfg.pacerRing[i] > pullT) g_mfg.pacerRing[i] = pullT;
                }
                g_mfg.pacerDecayStreak = 4;
                g_mfg.pacerUnwindGrace = 1;
                g_mfg.ratchetUnwindCount.fetch_add(1, std::memory_order_relaxed);
            }
            g_mfg.pacerRing[g_mfg.pacerRingIdx] = sampleT;
            g_mfg.pacerRingIdx = (g_mfg.pacerRingIdx + 1) % 10;
            if (g_mfg.pacerRingCount < 10) g_mfg.pacerRingCount++;
        } else if (dtP > hiTicks) {
            // Long pause/loading screen: reset ring cleanly like AMD's 0.10f gate
            g_mfg.pacerRingIdx = 0;
            g_mfg.pacerRingCount = 0;
            g_mfg.pacerLastBaseT = 0;
            g_mfg.pacerDecayStreak = 0;
            g_mfg.pacerHitchStreak = 0;
        }
        const int rCnt = std::clamp(g_mfg.pacerRingCount, 0, 10);
        if (rCnt >= 2) {
            int64_t sum = 0, mn = g_mfg.pacerRing[0], mx = g_mfg.pacerRing[0];
            for (int i = 0; i < rCnt; ++i) {
                int64_t v = g_mfg.pacerRing[i];
                sum += v;
                if (v < mn) mn = v;
                if (v > mx) mx = v;
            }
            if (rCnt >= 6) {
                trueBaseT = (sum - mn - mx) / (int64_t)(rCnt - 2); // outlier-immune trimmed mean
            } else {
                // Blend early post-switch samples with game EMA, trimming the single highest outlier
                // once rCnt >= 3 so a mode-switch transition spike never inflates 5X/6X baseT!
                const double earlySeedMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 3.0, 120.0);
                const int64_t earlySeedT = std::max(vrrFloorTicks, (int64_t)(earlySeedMs * qpcMs));
                const int64_t ringMeanT  = (rCnt >= 3) ? ((sum - mx) / (int64_t)(rCnt - 1)) : (sum / (int64_t)rCnt);
                const int64_t effCnt     = (rCnt >= 3) ? (int64_t)(rCnt - 1) : (int64_t)rCnt;
                trueBaseT = (ringMeanT * effCnt + earlySeedT * 2LL) / (effCnt + 2LL);
            }
        }
    }

    const double seedMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 3.0, 120.0);
    int64_t baseT = (trueBaseT > 0) ? trueBaseT : std::max(vrrFloorTicks, (int64_t)(seedMs * qpcMs));
    baseT = std::clamp(baseT, std::max(loTicks, vrrFloorTicks), hiTicks);
    g_mfg.pacerLastBaseT = baseT;

    if (mult >= 2 && mult <= 6) {
        // Drive AMD's native delay[0] & delay[1] sleeps OUTSIDE the R_n lock for ALL FG modes (2x..6x):
        //   - At VRR ceiling: 99.2% leaves ~0.14 ms margin so R_n always frees proxy buffer before next VRR tick.
        //   - Above VRR ceiling / VRR OFF / 360Hz GPU-bound: 99.0% minimizes systematic dtR2G0 undershoot on 5x/6x
        //     while keeping pipeline full (fifo=2) and preventing upward ratchet.
        //   - GPU-Phase Alignment (3x..6x): On Async=OFF titles (e.g. Ghost of Tsushima), 99.2%/99.0% forward drift
        //     can pin Presenter right against proxySC->Present() wake-up while GPU is still 2-4 ms behind finishing
        //     Render+MLFG, causing G0 to stall on m_interpolationFence (gpuDt=6.8ms) and G1 to clump onto G0 (1.1ms)!
        //     When G0 GPU lag exceeds baseline G1 lag AND origProxyPresent is non-blocking (<2.5ms), gently nudge
        //     Presenter phase later (uniformly across all N sub-frames) so G0 lands right on GPU completion (~0.7ms)
        //     and every sub-frame scans out evenly!
        const bool atVrrCeiling = vrrCapped && (baseT <= vrrFloorTicks + (int64_t)(0.5 * qpcMs));
        const int64_t effBaseT  = atVrrCeiling ? ((baseT * 992LL) / 1000LL) : ((baseT * 990LL) / 1000LL);
        const float origProxyCur = g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed);
        const bool al2ActiveCur  = (g_mfg.antiLag2TagCount.load(std::memory_order_relaxed) > 0);
        int64_t phaseAddT = 0;
        if (mult >= 3 && qpcMs > 0.0) {
            // Require BOTH low Presenter FIFO depth AND non-blocking origProxyPresent (<3.5ms)
            // so Anti-Lag 2 stalls (10-50ms origProxyMs) NEVER feed into an upward ratchet, while
            // healthy frames still pull G0 out of persistent GPU lag.
            const bool hasPhaseRoom = (pacerFifoSize <= 2u) && (origProxyCur < 3.5f);
            if (hasPhaseRoom) {
                const double g0Lag = (double)g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
                const double g1Lag = (double)g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
                const double refLag = (mult >= 4 && g1Lag > 0.05) ? std::clamp(g1Lag, 0.30, 1.00) : 0.65;
                const double excessLag = std::max(0.0, g0Lag - refLag);
                if (excessLag > 0.35) {
                    const double baseMsNow = (double)baseT / qpcMs;
                    const double addMs = std::min(excessLag * 0.25, std::min(0.60, baseMsNow * 0.04));
                    phaseAddT = (int64_t)(addMs * qpcMs);
                }
            }
        } else if (mult == 2 && qpcMs > 0.0) {
            // 2X GPU-Phase Alignment: 99.0% forward drift can pin AMD's Presenter against m_interpolationFence,
            // making G0 land at ~1.0*baseT and R clump onto G0 at ~0.3ms (zero *outDelay1 margin left).
            // When R->G0 consistently exceeds G0->R while Presenter FIFO has headroom (fifo <= 2, origProxy < 3.5ms),
            // gently nudge Presenter phase later so G0 lands right on GPU completion and R scans out at 0.5*baseT!
            const bool hasPhaseRoom = (pacerFifoSize <= 2u) && (origProxyCur < 3.5f);
            if (hasPhaseRoom) {
                const double late2x = (double)g_mfg.ema2xG0LateMs.load(std::memory_order_relaxed);
                if (late2x > 0.65) {
                    const double baseMsNow = (double)baseT / qpcMs;
                    const double addMs = std::min(late2x * 0.25, std::min(0.85, baseMsNow * 0.05));
                    phaseAddT = (int64_t)(addMs * qpcMs);
                }
            }
        }
        const int64_t pacedBaseT = effBaseT + phaseAddT;
        const int64_t stepT      = std::max<int64_t>(1, pacedBaseT / (int64_t)mult);
        int64_t compT = 0;
        if (!atVrrCeiling && mult >= 5 && !al2ActiveCur && origProxyCur < 6.0f) {
            const double mlfgMs = (double)g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed);
            if (mlfgMs > 4.0) {
                const int64_t g0FloorT = (int64_t)(mlfgMs * 0.65 * qpcMs);
                if (g0FloorT > stepT) {
                    compT = std::min<int64_t>(g0FloorT - stepT, (int64_t)(1.4 * qpcMs));
                }
            }
        }
        const int64_t minD1T   = (int64_t)(mult - 1) * std::max<int64_t>(1, (int64_t)(1.0 * qpcMs));
        const int64_t d1T      = std::max<int64_t>(minD1T, pacedBaseT - stepT - compT);
        // Track net intentional phase shift independently of compT so compT can never hide phaseAddT from dtP stripping!
        g_mfg.pacerLastNetPhaseShiftT = std::max<int64_t>(0, pacedBaseT - baseT);
        const int64_t subStepT = std::max<int64_t>(1, d1T / (int64_t)(mult - 1));
        g_mfg.amdBaseTicks.store(pacedBaseT, std::memory_order_release);
        g_mfg.amdStepTicks.store(subStepT, std::memory_order_release);
        g_mfg.amdDelay1Ticks.store(d1T, std::memory_order_release);
        *outDelay0 = stepT;
        *outDelay1 = d1T;
    } else {
        // Fallback for non-FG / unexpected multiplier
        g_mfg.amdBaseTicks.store(baseT, std::memory_order_release);
        g_mfg.amdStepTicks.store(halfDelta, std::memory_order_release);
        g_mfg.amdDelay1Ticks.store(halfDelta, std::memory_order_release);
        *outDelay0 = halfDelta;
        *outDelay1 = halfDelta;
    }
    return didAmdReset;
}

static bool installAmdPacerHook(HMODULE origDll) {
    if (!origDll || g_mfg.pacerHookActive) return g_mfg.pacerHookActive;

    struct PacerSiteSpec {
        uint32_t patchRva;
        uint32_t retRva;
        int32_t  ringOff;     // [rbp + ringOff] = ringIdx, [rbp + ringOff + 4] = sampleCount
        int32_t  d0Off;       // [rbp + d0Off]   = delay[0]
        int32_t  d1Off;       // [rbp + d1Off]   = delay[1]
        bool     callEnterCS; // true if 14-byte patch overwrites call [IAT EnterCriticalSection @ +0x116128]
        uint8_t  sig[14];
    };

    // All 5 compiled FrameInterpolationSwapChainDX12 pacer thread copies inside official AMD FSR 4.0.2 DLL:
    static const PacerSiteSpec kSites[5] = {
        { 0x00D117u, 0x00D125u,  0x0B0, -0x18,  0x038, true,
          {0x48,0x89,0x7D,0xE8, 0x48,0x89,0x7D,0x38, 0xFF,0x15,0x03,0x90,0x10,0x00} },
        { 0x00F836u, 0x00F844u,  0x230,  0x0E8, 0x1B8, false,
          {0x48,0x89,0xBD,0xE8,0x00,0x00,0x00, 0x48,0x89,0xBD,0xB8,0x01,0x00,0x00} },
        { 0x00FE26u, 0x00FE34u,  0x230,  0x0E8, 0x1B8, false,
          {0x48,0x89,0xBD,0xE8,0x00,0x00,0x00, 0x48,0x89,0xBD,0xB8,0x01,0x00,0x00} },
        { 0x0103D7u, 0x0103E5u,  0x0B0, -0x18,  0x038, true,
          {0x48,0x89,0x7D,0xE8, 0x48,0x89,0x7D,0x38, 0xFF,0x15,0x43,0x5D,0x10,0x00} },
        { 0x0FF3F6u, 0x0FF404u,  0x0D0, -0x18,  0x040, true,
          {0x48,0x89,0x7D,0xE8, 0x48,0x89,0x7D,0x40, 0xFF,0x15,0x24,0x6D,0x01,0x00} },
    };

    uint8_t* trampPage = (uint8_t*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!trampPage) return false;

    const uint64_t fnAddr  = (uint64_t)(uintptr_t)&handleAmdPacerHookImpl;
    const uint64_t iatAddr = (uint64_t)(uintptr_t)((uint8_t*)origDll + 0x116128);
    int patchedCount = 0;

    for (int i = 0; i < 5; ++i) {
        const auto& sp = kSites[i];
        uint8_t* site = (uint8_t*)origDll + sp.patchRva;
        if (memcmp(site, sp.sig, 14) != 0) continue;

        uint8_t* tramp = trampPage + (size_t)i * 128u;
        uint8_t* p = tramp;
        auto emitBytes = [&](const std::initializer_list<uint8_t>& bs) {
            for (uint8_t b : bs) *p++ = b;
        };
        auto emitI32 = [&](int32_t v) { memcpy(p, &v, 4); p += 4; };
        auto emitU64 = [&](uint64_t v) { memcpy(p, &v, 8); p += 8; };

        const uint64_t retAddr = (uint64_t)(uintptr_t)((uint8_t*)origDll + sp.retRva);

        // All 5 sites have 16-byte aligned RSP (sub rsp, 0xXX8 after 2 pushes) and live rbx/rbp/rsi/rdi/r12-r15!
        emitBytes({0x48, 0x83, 0xEC, 0x30});             // sub rsp, 0x30 (keep 16B align + 32B shadow)
        emitBytes({0x48, 0x89, 0xF9});                   // mov rcx, rdi (arg1 = halfDelta)
        emitBytes({0x48, 0x8D, 0x95}); emitI32(sp.ringOff); // lea rdx, [rbp + ringOff] (arg2 = &ringIdx)
        emitBytes({0x4C, 0x8D, 0x85}); emitI32(sp.d0Off);   // lea r8,  [rbp + d0Off]   (arg3 = &delay[0])
        emitBytes({0x4C, 0x8D, 0x8D}); emitI32(sp.d1Off);   // lea r9,  [rbp + d1Off]   (arg4 = &delay[1])
        emitBytes({0x48, 0xB8}); emitU64(fnAddr);        // mov rax, &handleAmdPacerHookImpl
        emitBytes({0xFF, 0xD0});                         // call rax
        emitBytes({0x85, 0xC0});                         // test eax, eax
        emitBytes({0x74, 0x04});                         // jz +4 (.no_reset)
        emitBytes({0x31, 0xF6});                         // xor esi, esi (reset cached ringIdx = 0)
        emitBytes({0x31, 0xFF});                         // xor edi, edi (reset cached halfDelta = 0)
        // .no_reset:
        emitBytes({0x48, 0x83, 0xC4, 0x30});             // add rsp, 0x30
        emitBytes({0x48, 0x89, 0xD9});                   // mov rcx, rbx (arg1 = CriticalSection*)
        if (sp.callEnterCS) {
            emitBytes({0x48, 0xB8}); emitU64(iatAddr);   // mov rax, &IAT[EnterCriticalSection]
            emitBytes({0xFF, 0x10});                     // call qword ptr [rax]
        }
        emitBytes({0x48, 0xB8}); emitU64(retAddr);       // mov rax, origDll + retRva
        emitBytes({0xFF, 0xE0});                         // jmp rax

        DWORD oldP = 0;
        if (VirtualProtect(site, 16, PAGE_EXECUTE_READWRITE, &oldP)) {
            uint8_t jmp[14] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
            uint64_t trampAddr = (uint64_t)(uintptr_t)tramp;
            memcpy(jmp + 6, &trampAddr, 8);
            memcpy(site, jmp, 14);
            VirtualProtect(site, 16, oldP, &oldP);
            FlushInstructionCache(GetCurrentProcess(), site, 16);
            patchedCount++;
        }
    }

    // RDNA 4 Hardware Flip Meter 3x-6x bypass (Issue #7 RX 9060 XT):
    // Inside official AMD FSR 4.0.2 DLL (Site 4 SwapChain v2, RVA 0x103E18), AMD invokes its RDNA 4 driver
    // Flip Meter (pFlipMeter->SetPresentPace at [r14+0x1798] vtable+0x30) and skips CPU WaitForFence/waitUntil.
    // That hardware pacer is hardcoded for 2x (holding G0 in KMD for T/2 = 14-19ms), which gives 0.26-0.45ms
    // pacing at 2x but traps 3x-5x extra sub-frames G1..G3 behind G0 (dropping G1 as NA and clumping G2/G3 at
    // 0.18ms after G0). Bypassing SetPresentPace (returning E_FAIL -> RVA 0x103F0D) whenever live mult >= 3
    // cleanly falls through to AMD's built-in CPU WaitForFence + waitUntil using our exact uniform 1/N delays!
    static_assert(sizeof(g_mfg.multiplier) == sizeof(int32_t) && alignof(decltype(g_mfg.multiplier)) >= 4,
                  "g_mfg.multiplier must be a 32-bit aligned atomic<int> for inline FlipMeter trampoline");
    static const uint8_t kFlipMeterSig[18] = {
        0xBB,0x05,0x40,0x00,0x80,
        0x4D,0x39,0xBE,0x98,0x17,0x00,0x00,
        0x0F,0x84,0xE3,0x00,0x00,0x00
    };
    bool flipMeterPatched = false;
    uint8_t* fmSite = (uint8_t*)origDll + 0x103E18u;
    if (memcmp(fmSite, kFlipMeterSig, sizeof(kFlipMeterSig)) == 0) {
        uint8_t* fmTramp = trampPage + 5u * 128u;
        uint8_t* p = fmTramp;
        auto emitBytes = [&](const std::initializer_list<uint8_t>& bs) {
            for (uint8_t b : bs) *p++ = b;
        };
        auto emitU64 = [&](uint64_t v) { memcpy(p, &v, 8); p += 8; };

        const uint64_t multAddr = (uint64_t)(uintptr_t)&g_mfg.multiplier;
        const uint64_t contAddr = (uint64_t)(uintptr_t)((uint8_t*)origDll + 0x103E2Au);
        const uint64_t skipAddr = (uint64_t)(uintptr_t)((uint8_t*)origDll + 0x103F0Du);

        emitBytes({0xBB, 0x05, 0x40, 0x00, 0x80});             // mov ebx, 0x80004005 (E_FAIL)
        emitBytes({0x48, 0xB8}); emitU64(multAddr);            // mov rax, &g_mfg.multiplier
        emitBytes({0x83, 0x38, 0x03});                         // cmp dword ptr [rax], 3
        uint8_t* jgeOff = p + 1;
        emitBytes({0x7D, 0x00});                               // jge .skip_fm (rel8 patched below)
        emitBytes({0x4D, 0x39, 0xBE, 0x98, 0x17, 0x00, 0x00}); // cmp qword ptr [r14+0x1798], r15
        uint8_t* jeOff = p + 1;
        emitBytes({0x74, 0x00});                               // je  .skip_fm (rel8 patched below)
        emitBytes({0x48, 0xB8}); emitU64(contAddr);            // mov rax, origDll + 0x103E2A
        emitBytes({0xFF, 0xE0});                               // jmp rax
        // .skip_fm:
        *jgeOff = (uint8_t)(p - (jgeOff + 1));
        *jeOff  = (uint8_t)(p - (jeOff + 1));
        emitBytes({0x48, 0xB8}); emitU64(skipAddr);            // mov rax, origDll + 0x103F0D
        emitBytes({0xFF, 0xE0});                               // jmp rax

        DWORD oldP = 0;
        if (VirtualProtect(fmSite, 18, PAGE_EXECUTE_READWRITE, &oldP)) {
            uint8_t jmp[18] = {
                0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,
                0, 0, 0, 0, 0, 0, 0, 0,
                0x90, 0x90, 0x90, 0x90
            };
            uint64_t trampAddr = (uint64_t)(uintptr_t)fmTramp;
            memcpy(jmp + 6, &trampAddr, 8);
            memcpy(fmSite, jmp, 18);
            VirtualProtect(fmSite, 18, oldP, &oldP);
            FlushInstructionCache(GetCurrentProcess(), fmSite, 18);
            flipMeterPatched = true;
        }
    }

    DWORD oldTp = 0;
    VirtualProtect(trampPage, 4096, PAGE_EXECUTE_READ, &oldTp);
    FlushInstructionCache(GetCurrentProcess(), trampPage, 4096);

    g_mfg.pacerHookActive = (patchedCount > 0);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] Patched MLFG 4.0.2 uniform 1/N pacer & zero-stall reset hook (%d/5 SwapChain copies, FlipMeter3x+Bypass=%s) -> %s\n",
            patchedCount, flipMeterPatched ? "OK" : "SKIP", g_mfg.pacerHookActive ? "OK" : "FALLBACK");
    }
    return g_mfg.pacerHookActive;
}

// Official AMD Anti-Lag 2 SwapChain PrivateData GUID ({5083AE5B-8070-4FCA-8EE5-3582DD367D13}):
// AMD's Presenter Thread tags G0 as INTERPOLATED (0x0C) via IAmdExtD3DAntiLag before realSC->Present().
// In 3x/4x MFG, we emit 1 or 2 additional interpolated sub-frames (G1, G2) inside that hook; tagging each
// extra sub-frame with the exact same 0x0C INTERPOLATED packet prevents Radeon Anti-Lag 2 from miscounting
// G1/G2 as REAL frames and sleeping the game thread for 158..198 ms!
static const GUID kAmdAntiLag2PrivateDataGuid = {
    0x5083AE5B, 0x8070, 0x4FCA, { 0x8E, 0xE5, 0x35, 0x82, 0xDD, 0x36, 0x7D, 0x13 }
};

struct AmdAntiLag2PrivateData {
    void*   pCtx;
    uint8_t enabled;
    uint8_t pad[7];
};

static const GUID kIID_MfgAmdExtD3DFactory = {
    0x014937ec, 0x9288, 0x446f, { 0xa9, 0xac, 0xd7, 0x5a, 0x8e, 0x3a, 0x98, 0x4f }
};
static const GUID kIID_MfgAmdExtAntiLagApi = {
    0x44085fbe, 0xe839, 0x40c5, { 0xbf, 0x38, 0x0e, 0xbc, 0x5a, 0xb4, 0xd0, 0xa6 }
};

struct MfgAmdExtD3DFactory : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateInterface(IUnknown* pOuter, REFIID riid, void** ppvObj) = 0;
};

enum class Al2Source : int {
    None            = 0,
    RealScPrivData  = 1,
    ProxyScPrivData = 2,
    DirectFallback  = 3
};

static void* acquireDirectAmdAntiLag2Ext() {
    if (g_mfg.al2DirectMarkFailed) return nullptr;
    ID3D12Device* dev = g_mfg.presentDev;
    if (!dev) return nullptr;
    if (g_mfg.al2DirectProbed && g_mfg.al2DirectDev == dev) {
        return g_mfg.al2DirectExt;
    }
    if (g_mfg.al2DirectExt) {
        ((IUnknown*)g_mfg.al2DirectExt)->Release();
        g_mfg.al2DirectExt = nullptr;
    }
    g_mfg.al2DirectDev = dev;
    g_mfg.al2DirectProbed = true;
    g_mfg.al2DirectMarkFailed = false;
    HMODULE hAmd = GetModuleHandleA("amdxc64.dll");
    if (!hAmd) return nullptr;
    using PfnCreateExt = HRESULT (WINAPI *)(IUnknown*, REFIID, void**);
    auto fn = (PfnCreateExt)GetProcAddress(hAmd, "AmdExtD3DCreateInterface");
    if (!fn) return nullptr;
    void* ext = nullptr;
    HRESULT hrExt = fn(dev, kIID_MfgAmdExtAntiLagApi, &ext);
    if (FAILED(hrExt) || !ext) {
        // Fallback through IAmdExtD3DFactory for driver versions requiring factory indirection
        MfgAmdExtD3DFactory* fac = nullptr;
        HRESULT hrFac = fn(dev, kIID_MfgAmdExtD3DFactory, (void**)&fac);
        if (SUCCEEDED(hrFac) && fac) {
            hrExt = fac->CreateInterface(dev, kIID_MfgAmdExtAntiLagApi, &ext);
            fac->Release();
        }
    }
    if (SUCCEEDED(hrExt) && ext) {
        g_mfg.al2DirectExt = ext;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Acquired direct IAmdExtAntiLagApi (%p) from amdxc64.dll -> fallback Delag keepalive armed (al2Tags unchanged until PrivateData active)\n", ext);
        }
        return ext;
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi unavailable (hr=0x%08lX)\n", hrExt);
    }
    return nullptr;
}

static bool isNativeAmdAntiLag2Ext(void* pExt, char* outModName = nullptr, size_t outModCap = 0) {
    if (outModName && outModCap > 0) outModName[0] = '\0';
    if (!pExt) return false;
    void** vt = *(void***)pExt;
    if (!vt || !vt[3]) return false;
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(vt[3]), &hMod) || !hMod) {
        return false;
    }
    char modPath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameA(hMod, modPath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    const char* base = modPath;
    for (const char* p = modPath; *p; ++p) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    if (outModName && outModCap > 0) {
        snprintf(outModName, outModCap, "%s", base);
    }
    return (_stricmp(base, "amdxc64.dll") == 0 || _stricmp(base, "amdxcstub64.dll") == 0);
}

static bool isUsableAmdAntiLag2Ext(void* pExt, bool* outIsNative = nullptr, char* outModName = nullptr, size_t outModCap = 0) {
    const bool native = isNativeAmdAntiLag2Ext(pExt, outModName, outModCap);
    if (outIsNative) *outIsNative = native;
    if (native) return true;
    return g_mfg.optiPluginHosted.load(std::memory_order_acquire) &&
           pExt != nullptr &&
           (*(void***)pExt != nullptr) &&
           ((*(void***)pExt)[3] != nullptr);
}

static void* resolveAmdAntiLag2Ext(IDXGISwapChain* sc, Al2Source* outSource = nullptr, bool allowDirectFallback = true) {
    if (outSource) *outSource = Al2Source::None;
    if (!sc) return nullptr;
    const uint64_t nowTick = GetTickCount64();
    const bool negCached = (sc == g_mfg.al2NegCachedSc && (nowTick - g_mfg.al2NegProbeTick) < 1000ULL);
    if (!negCached) {
        AmdAntiLag2PrivateData data{};
        UINT sz = sizeof(data);
        HRESULT hrPd = sc->GetPrivateData(kAmdAntiLag2PrivateDataGuid, &sz, &data);
        if (SUCCEEDED(hrPd) && sz >= 9 && data.enabled && data.pCtx) {
            void* pExt = *(void* const*)data.pCtx;
            bool isNative = false;
            char modName[64] = {};
            if (isUsableAmdAntiLag2Ext(pExt, &isNative, modName, sizeof(modName))) {
                g_mfg.al2NegCachedSc = nullptr;
                g_mfg.al2NegProbeTick = 0;
                static std::atomic<bool> sTeleNotified{false};
                if (!sTeleNotified.exchange(true, std::memory_order_relaxed)) {
                    g_mfg.tele.onAntiLag2Detected();
                    if (!isNative && g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Using OptiScaler-hooked Anti-Lag 2 interface on realSC (ext=%p mod=%s)\n",
                            pExt, modName[0] ? modName : "unknown");
                    }
                }
                if (outSource) *outSource = Al2Source::RealScPrivData;
                return pExt;
            }
            g_mfg.al2NegCachedSc = sc;
            g_mfg.al2NegProbeTick = nowTick;
            static std::atomic<bool> sLoggedNonNativeReal{false};
            if (!sLoggedNonNativeReal.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Skipping non-native Anti-Lag 2 proxy on realSC (ext=%p mod=%s, expected amdxc64.dll)\n",
                    pExt, modName[0] ? modName : "unknown");
            }
            return nullptr;
        }
        // Fallback 1: check proxySC (games integrating Anti-Lag 2 against the FFX proxy swapchain)
        if (g_mfg.proxySC && g_mfg.proxySC != sc) {
            AmdAntiLag2PrivateData pdata{};
            UINT psz = sizeof(pdata);
            HRESULT hrPxy = g_mfg.proxySC->GetPrivateData(kAmdAntiLag2PrivateDataGuid, &psz, &pdata);
            if (SUCCEEDED(hrPxy) && psz >= 9 && pdata.enabled && pdata.pCtx) {
                void* pExt = *(void* const*)pdata.pCtx;
                bool isNative = false;
                char modName[64] = {};
                if (isUsableAmdAntiLag2Ext(pExt, &isNative, modName, sizeof(modName))) {
                    g_mfg.al2NegCachedSc = nullptr;
                    g_mfg.al2NegProbeTick = 0;
                    static std::atomic<bool> sLoggedPxy{false};
                    if (!sLoggedPxy.exchange(true, std::memory_order_relaxed)) {
                        g_mfg.tele.onAntiLag2Detected();
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] MFG: Detected AMD Anti-Lag 2 PrivateData on proxySC (ctx=%p mod=%s)!\n",
                                pdata.pCtx, modName[0] ? modName : "amdxc64.dll");
                        }
                    }
                    if (outSource) *outSource = Al2Source::ProxyScPrivData;
                    return pExt;
                }
                g_mfg.al2NegCachedSc = sc;
                g_mfg.al2NegProbeTick = nowTick;
                static std::atomic<bool> sLoggedNonNativePxy{false};
                if (!sLoggedNonNativePxy.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: Skipping non-native Anti-Lag 2 proxy on proxySC (ext=%p mod=%s, expected amdxc64.dll)\n",
                        pExt, modName[0] ? modName : "unknown");
                }
                return nullptr;
            }
        }
        g_mfg.al2NegCachedSc = sc;
        g_mfg.al2NegProbeTick = nowTick;
        static std::atomic<bool> sLoggedMiss{false};
        if (!sLoggedMiss.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Anti-Lag 2 PrivateData not active on SwapChain (hr=0x%08lX sz=%u en=%u ctx=%p)\n",
                hrPd, sz, (unsigned)data.enabled, data.pCtx);
        }
    }
    // Fallback 2: direct IAmdExtAntiLagApi from amdxc64.dll (protects games with SDK/driver Delag active without SwapChain PrivateData)
    if (allowDirectFallback) {
        if (void* directExt = acquireDirectAmdAntiLag2Ext()) {
            bool isNative = false;
            char modName[64] = {};
            if (isUsableAmdAntiLag2Ext(directExt, &isNative, modName, sizeof(modName))) {
                if (!isNative) {
                    static std::atomic<bool> sLoggedOptiDir{false};
                    if (!sLoggedOptiDir.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Using OptiScaler-hooked direct Anti-Lag 2 interface (ext=%p mod=%s) for G0/extra-frame keepalive\n",
                            directExt, modName[0] ? modName : "unknown");
                    }
                }
                if (outSource) *outSource = Al2Source::DirectFallback;
                return directExt;
            }
            static std::atomic<bool> sLoggedNonNativeDir{false};
            if (!sLoggedNonNativeDir.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Skipping non-native direct Anti-Lag 2 proxy (ext=%p mod=%s, expected amdxc64.dll)\n",
                    directExt, modName[0] ? modName : "unknown");
            }
        }
    }
    return nullptr;
}

static void markAmdAntiLag2InterpolatedG0(void* pExt, Al2Source src) {
    if (!pExt) return;
    if (src == Al2Source::DirectFallback && g_mfg.al2DirectMarkFailed) return;
    alignas(16) uint8_t pkt[0xB0] = {};
    *(uint32_t*)(pkt + 0x00) = 0xB0u;
    *(uint32_t*)(pkt + 0x04) = 2u;
    *(uint32_t*)(pkt + 0x08) = 0x0Cu; // g_bIsInterpolated = 1, g_al2FgActiveCountdown = 4
    using PfnMark = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    void** vt = *(void***)pExt;
    if (vt && vt[3]) {
        HRESULT hr = ((PfnMark)vt[3])(pExt, pkt);
        if (src == Al2Source::DirectFallback && FAILED(hr)) {
            g_mfg.al2DirectMarkFailed = true;
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi G0 mark failed (hr=0x%08lX) -> disabling direct fallback\n", hr);
            }
        }
    }
}

static void markAmdAntiLag2ExtraSubFrame(void* pExt, Al2Source src = Al2Source::RealScPrivData) {
    // Inside amdxc64.dll Delag (Anti-Lag 2):
    //   - 0x0C sets g_bIsInterpolated = 1 AND refreshes g_al2FgActiveCountdown = 4 (decremented on every Present()).
    //   - 0x04 sets g_bIsInterpolated = 0 while leaving g_al2FgActiveCountdown UNCHANGED!
    //   - Delag's 6-frame bucket ring advances ONLY on Present() when g_bIsInterpolated == 1 (1x per base frame in stock 2X).
    // Calling 0x0C then 0x04 before G1..G4 keeps g_al2FgActiveCountdown = 4 (FG mode never expires in 5X/6X)
    // while clearing g_bIsInterpolated = 0 so Delag skips G1..G4 and ticks ONCE per base frame on G0 —
    // completely preventing 6-frame ring wraparound & 100ms/200ms Delag::WaitForSlotFence stalls at 400+ FPS!
    if (!pExt) return;
    if (src == Al2Source::DirectFallback && g_mfg.al2DirectMarkFailed) return;
    alignas(16) uint8_t pkt[0xB0] = {};
    *(uint32_t*)(pkt + 0x00) = 0xB0u;
    *(uint32_t*)(pkt + 0x04) = 2u;
    using PfnMark = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    void** vt = *(void***)pExt;
    if (vt && vt[3]) {
        *(uint32_t*)(pkt + 0x08) = 0x0Cu; // refresh FG countdown = 4
        HRESULT hr = ((PfnMark)vt[3])(pExt, pkt);
        if (src == Al2Source::DirectFallback && FAILED(hr)) {
            g_mfg.al2DirectMarkFailed = true;
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi keepalive failed (hr=0x%08lX) -> disabling direct fallback\n", hr);
            }
            return;
        }
        *(uint32_t*)(pkt + 0x08) = 0x04u; // clear g_bIsInterpolated = 0 so Delag skips extra sub-frame
        ((PfnMark)vt[3])(pExt, pkt);
        if (src == Al2Source::DirectFallback) {
            uint64_t fcnt = g_mfg.antiLag2FallbackTagCount.fetch_add(1, std::memory_order_relaxed) + 1;
            if (fcnt == 1) {
                g_mfg.tele.onAntiLag2DirectFallbackDetected();
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi fallback keepalive ACTIVE (ext=%p hr=0x%08lX; al2Tags untouched)\n", pExt, hr);
                }
            }
        } else {
            uint64_t cnt = g_mfg.antiLag2TagCount.fetch_add(1, std::memory_order_relaxed) + 1;
            if (cnt == 1) {
                g_mfg.tele.onAntiLag2Detected();
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: AMD Anti-Lag 2 G1..G4 keepalive 0x0C+0x04 ACTIVE (ext=%p hr=0x%08lX src=%d)\n", pExt, hr, (int)src);
                }
            }
        }
    }
}

static void initEngine(
    LogFn logFn, const std::string& iniPath, const OverlaySettings& initialCfg,
    const std::string& dllDir = "", const std::string& localDir = "", const std::string& exePath = "",
    const char* version = "1.5.9.6", bool enableTelemetry = true, bool enableGpuTimestamps = true,
    bool blockInputInMenu = true, bool enablePacingDiag = false)
{
    g_mfg.log = logFn;
    g_mfg.iniPath = iniPath;
    g_mfg.pacingDiagEnabled = enablePacingDiag;
    g_mfg.hudFixEnabled = (GetPrivateProfileIntA("Settings", "HudFix", 1, iniPath.c_str()) != 0);
    g_mfg.highPrioPresentQueue = (GetPrivateProfileIntA("Settings", "HighPriorityPresentQueue", 1, iniPath.c_str()) != 0);
    bool migratedThemeToVice = false;
    g_mfg.tearFreeMailbox.store(GetPrivateProfileIntA("Settings", "TearFree", 0, iniPath.c_str()) != 0, std::memory_order_release);
    {
        g_mfg.isLarpHost = false;
        g_mfg.larpPostHudActive = false;
        if (!exePath.empty()) {
            const char* base = exePath.c_str();
            for (const char* p = base; *p; ++p) {
                if (*p == '\\' || *p == '/') base = p + 1;
            }
            if (_stricmp(base, "larp.exe") == 0 ||
                _stricmp(base, "vodka.exe") == 0 ||
                _strnicmp(base, "vodka-", 6) == 0 ||
                _strnicmp(base, "vodka_", 6) == 0 ||
                _strnicmp(base, "larp-", 5) == 0 ||
                _strnicmp(base, "larp_", 5) == 0) {
                g_mfg.isLarpHost = true;
            }
        }
        if (g_mfg.isLarpHost) {
            char hbuf[16] = {};
            bool larpHudOff = false;
            DWORD envLen = GetEnvironmentVariableA("LARP_FG_HUDLESS", hbuf, sizeof(hbuf));
            if (envLen == 0) {
                envLen = GetEnvironmentVariableA("VODKA_FG_HUDLESS", hbuf, sizeof(hbuf));
            }
            if (envLen > 0) {
                larpHudOff = (strcmp(hbuf, "0") == 0 || _stricmp(hbuf, "false") == 0 || _stricmp(hbuf, "off") == 0);
            }
            g_mfg.larpPostHudActive = !larpHudOff;
        }
        char dbuf[16] = {};
        if (GetEnvironmentVariableA("MLFG_DIRECT_SC_BUFFERS", dbuf, sizeof(dbuf)) > 0) {
            g_mfg.directBufBumpCfg = atoi(dbuf);
        } else {
            g_mfg.directBufBumpCfg = GetPrivateProfileIntA("Settings", "DirectSwapChainBuffers", 0, iniPath.c_str());
        }
        // Auto-migrate legacy pre-1.5.7.1 rdna3_mlfg.ini files when users drag-and-drop the new DLL without install_game.bat!
        if (!iniPath.empty() && GetFileAttributesA(iniPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const int iniVer = GetPrivateProfileIntA("Settings", "ConfigVersion", 0, iniPath.c_str());
            if (iniVer < 158) {
                const DWORD attrs = GetFileAttributesA(iniPath.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                }
                std::string bakPath = iniPath + ".bak";
                if (GetFileAttributesA(bakPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    CopyFileA(iniPath.c_str(), bakPath.c_str(), TRUE);
                }
                WritePrivateProfileStringA("Settings", "ConfigVersion", "158", iniPath.c_str());
                char tmpCheck[32] = {};
                if (GetPrivateProfileStringA("Settings", "DepthAwareMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "DepthAwareMfg", "0", iniPath.c_str());
                }
                if (GetPrivateProfileStringA("Settings", "FgGuardMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "FgGuardMfg", "0", iniPath.c_str());
                }
                if (GetPrivateProfileStringA("Settings", "AntiGhostMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "AntiGhostMfg", "0", iniPath.c_str());
                }
                // Upgrade old default OverlayTheme=fluent (or missing) -> new default Vice Sunset!
                char envTh[16] = {};
                if (GetEnvironmentVariableA("MLFG_OVERLAY_THEME", envTh, sizeof(envTh)) == 0) {
                    DWORD thLen = GetPrivateProfileStringA("Settings", "OverlayTheme", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str());
                    if (thLen == 0 || _stricmp(tmpCheck, "fluent") == 0 || _stricmp(tmpCheck, "1") == 0) {
                        WritePrivateProfileStringA("Settings", "OverlayTheme", "vice", iniPath.c_str());
                        migratedThemeToVice = true;
                    }
                }
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] Legacy rdna3_mlfg.ini auto-migrated (ConfigVersion %d -> 158, defaultTheme=vice, backup: rdna3_mlfg.ini.bak)\n", iniVer);
                }
            }
        }
        char zbuf[16] = {};
        bool depthInit = initialCfg.depthAware;
        if (GetEnvironmentVariableA("MLFG_DEPTH_AWARE", zbuf, sizeof(zbuf)) > 0) {
            depthInit = (atoi(zbuf) != 0 || _stricmp(zbuf, "true") == 0 || _stricmp(zbuf, "on") == 0);
        } else {
            depthInit = (GetPrivateProfileIntA("Settings", "DepthAwareMfg", initialCfg.depthAware ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.depthAwareLive.store(depthInit, std::memory_order_release);

        char fbuf[16] = {};
        bool fgGuardInit = initialCfg.fgGuard;
        if (GetEnvironmentVariableA("MLFG_FG_GUARD", fbuf, sizeof(fbuf)) > 0) {
            fgGuardInit = (atoi(fbuf) != 0 || _stricmp(fbuf, "true") == 0 || _stricmp(fbuf, "on") == 0);
        } else {
            fgGuardInit = (GetPrivateProfileIntA("Settings", "FgGuardMfg", initialCfg.fgGuard ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.fgGuardLive.store(fgGuardInit, std::memory_order_release);
        char agbuf[16] = {};
        bool antiGhostInit = initialCfg.antiGhost;
        if (GetEnvironmentVariableA("MLFG_ANTI_GHOST", agbuf, sizeof(agbuf)) > 0) {
            antiGhostInit = (atoi(agbuf) != 0 || _stricmp(agbuf, "true") == 0 || _stricmp(agbuf, "on") == 0);
        } else {
            antiGhostInit = (GetPrivateProfileIntA("Settings", "AntiGhostMfg", initialCfg.antiGhost ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.antiGhostLive.store(antiGhostInit, std::memory_order_release);
        g_mfg.tele.onMfgQualityFlags(depthInit, fgGuardInit);
    }
    if (g_mfg.log) {
        const int depthEff     = g_mfg.depthAwareLive.load(std::memory_order_relaxed) ? 1 : 0;
        const int fgGuardEff   = g_mfg.fgGuardLive.load(std::memory_order_relaxed) ? 1 : 0;
        const int antiGhostEff = g_mfg.antiGhostLive.load(std::memory_order_relaxed) ? 1 : 0;
        g_mfg.log("[RDNA-MLFG] MFG Options: HighPriorityPresentQueue=%d TearFree=%d DirectBufBump=%d IsLarp=%d LarpPostHud=%d DepthAware=%d FgGuard=%d AntiGhost=%d\n",
            g_mfg.highPrioPresentQueue ? 1 : 0,
            g_mfg.tearFreeMailbox.load(std::memory_order_relaxed) ? 1 : 0,
            g_mfg.directBufBumpCfg, g_mfg.isLarpHost ? 1 : 0, g_mfg.larpPostHudActive ? 1 : 0, depthEff, fgGuardEff, antiGhostEff);
    }
    g_mfg.overlay.setInputBlockEnabled(blockInputInMenu && !g_mfg.optiPluginHosted.load(std::memory_order_acquire));
    {
        char kbuf[32] = {};
        if (GetEnvironmentVariableA("MLFG_MENU_KEY", kbuf, sizeof(kbuf)) == 0) {
            GetPrivateProfileStringA("Settings", "MenuKey", "Home", kbuf, sizeof(kbuf), iniPath.c_str());
        }
        g_mfg.overlay.setMenuHotkey(kbuf);
        char fbuf[32] = {};
        if (GetEnvironmentVariableA("MLFG_FPS_KEY", fbuf, sizeof(fbuf)) == 0) {
            GetPrivateProfileStringA("Settings", "FpsCounterKey", "PageUp", fbuf, sizeof(fbuf), iniPath.c_str());
        }
        char ebuf[16] = {};
        bool startFps = false;
        if (GetEnvironmentVariableA("MLFG_FPS_COUNTER", ebuf, sizeof(ebuf)) > 0) {
            startFps = (atoi(ebuf) != 0 || _stricmp(ebuf, "true") == 0 || _stricmp(ebuf, "on") == 0);
        } else {
            startFps = (GetPrivateProfileIntA("Settings", "FpsCounter", 0, iniPath.c_str()) != 0);
        }
        g_mfg.overlay.setFpsCounterHotkey(fbuf, startFps);
    }
    OverlaySettings cfg = initialCfg;
    if (migratedThemeToVice) cfg.overlayTheme = THEME_VICE;
    if (cfg.selectedMode != MODE_DFG && (cfg.selectedMode < 2 || cfg.selectedMode > 6)) cfg.selectedMode = 2;
    if (cfg.vrrMode < VRR_MANUAL || cfg.vrrMode > VRR_OFF) cfg.vrrMode = VRR_AUTO;
    cfg.vrrManualHz  = std::clamp(cfg.vrrManualHz, 30, 600);
    cfg.dfgTargetFps = std::clamp(cfg.dfgTargetFps, 40, 600);
    cfg.rdna2Int8    = std::clamp(cfg.rdna2Int8, 0, 3);
    if (cfg.neuralScale != 50 && cfg.neuralScale != 75 && cfg.neuralScale != 100) cfg.neuralScale = 0;
    cfg.overlayTheme = std::clamp(cfg.overlayTheme, 0, OVERLAY_THEME_COUNT - 1);
    {
        char localApp[MAX_PATH] = {};
        if (GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH) > 0) {
            std::string launcherDir = std::string(localApp) + "\\NoExcuseLauncher";
            g_mfg.themeSyncPath = launcherDir + "\\theme_sync.ini";
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExA(g_mfg.themeSyncPath.c_str(), GetFileExInfoStandard, &fad)) {
                g_mfg.themeSyncLastWrite = (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | uint64_t(fad.ftLastWriteTime.dwLowDateTime);
                g_mfg.themeSyncLastSeq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, g_mfg.themeSyncPath.c_str());
                cfg.themeSync = (GetPrivateProfileIntA("ThemeSync", "SyncEnabled", 1, g_mfg.themeSyncPath.c_str()) != 0);
                char envTh[16] = {};
                if (cfg.themeSync && GetEnvironmentVariableA("MLFG_OVERLAY_THEME", envTh, sizeof(envTh)) == 0) {
                    char syncTh[32] = {};
                    if (GetPrivateProfileStringA("ThemeSync", "Theme", "", syncTh, sizeof(syncTh), g_mfg.themeSyncPath.c_str()) > 0) {
                        cfg.overlayTheme = std::clamp(parseOverlayTheme(syncTh, cfg.overlayTheme), 0, OVERLAY_THEME_COUNT - 1);
                    }
                }
            } else {
                cfg.themeSync = true;
            }
        }
        g_mfg.themeSyncLastSavedTheme = cfg.overlayTheme;
        g_mfg.themeSyncLastSavedEnabled = cfg.themeSync ? 1 : 0;
    }
    cfg.depthAware   = g_mfg.depthAwareLive.load(std::memory_order_relaxed);
    cfg.fgGuard      = g_mfg.fgGuardLive.load(std::memory_order_relaxed);
    cfg.antiGhost    = g_mfg.antiGhostLive.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        g_mfg.uiCfg = cfg;
    }
    g_mfg.activeRdna2Int8.store(cfg.rdna2Int8, std::memory_order_release);
    g_mfg.activeNeuralScalePct.store(cfg.neuralScale, std::memory_order_release);
    g_mfg.desiredRdna2Profile.store(cfg.rdna2Int8, std::memory_order_release);
    g_mfg.desiredNeuralScale.store(cfg.neuralScale, std::memory_order_release);
    g_mfg.hotSwapPending.store(false, std::memory_order_release);
    g_mfg.hotSwapPsoOverrideActive.store(false, std::memory_order_release);
    g_mfg.atomicSelectedMode.store(cfg.selectedMode, std::memory_order_release);
    g_mfg.vrrMode = cfg.vrrMode;
    int startMult = (cfg.selectedMode == MODE_DFG) ? 2 : cfg.selectedMode;
    g_mfg.multiplier.store(startMult, std::memory_order_release);
    QueryPerformanceFrequency(&g_mfg.qpcFreq);
    refreshMonitorHz(nullptr, true);
    if (!exePath.empty()) {
        g_mfg.tele.init(logFn, dllDir, localDir, exePath, version, enableTelemetry, enableGpuTimestamps, iniPath);
        g_mfg.tele.setAntiGhost(cfg.antiGhost);
    }
}

static void setRdna2HotSwapCallbacks(
    EngineState::EnsureR2PackFn ensureFn,
    EngineState::LookupR2ShaderFn lookupFn,
    EngineState::QuantizeR2ArenaFn quantFn)
{
    g_mfg.cbEnsureR2Pack    = ensureFn;
    g_mfg.cbLookupR2Shader  = lookupFn;
    g_mfg.cbQuantizeR2Arena = quantFn;
}

static int getLiveMultiplier() { return g_mfg.multiplier.load(std::memory_order_acquire); }
static int getDesiredRdna2Profile() { return g_mfg.desiredRdna2Profile.load(std::memory_order_acquire); }
static int getDesiredNeuralScale()  { return g_mfg.desiredNeuralScale.load(std::memory_order_acquire); }
static void notifyMissingRdna2Int8Pack(int liveProfile = 0) {
    int clamped = std::clamp(liveProfile, 0, 3);
    g_mfg.activeRdna2Int8.store(clamped, std::memory_order_release);
    g_mfg.desiredRdna2Profile.store(clamped, std::memory_order_release);
    if (clamped < 3) {
        g_mfg.desiredNeuralScale.store(0, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> clk(g_mfg.cfgMtx);
        g_mfg.uiCfg.rdna2Int8 = clamped;
        if (clamped < 3) g_mfg.uiCfg.neuralScale = 0;
    }
    g_mfg.int8PackMissingSeq.fetch_add(1, std::memory_order_release);
}
static const char* getMenuKeyLabel() { return g_mfg.overlay.getMenuKeyLabel(); }
static uint8_t     getMenuKeyVk()    { return g_mfg.overlay.getMenuVk(); }
static const char* getFpsKeyLabel()  { return g_mfg.overlay.getFpsKeyLabel(); }
static uint8_t     getFpsKeyVk()     { return g_mfg.overlay.getFpsCounterVk(); }

static void setTeleBackendPath(const char* p, const char* fbReason = nullptr) {
    g_mfg.tele.setBackendPath(p, fbReason);
    int gen = 0;
    if (p) {
        if (strstr(p, "RDNA4"))           gen = 4;
        else if (strstr(p, "RDNA3"))      gen = 3;
        else if (strstr(p, "INT8-SCALE")) gen = 30;
        else if (strstr(p, "INT8-HYBRID") || strstr(p, "INT8-STATIC")) gen = 29;
        else if (strstr(p, "INT8"))       gen = 28;
        else if (strstr(p, "RDNA2"))      gen = 2;
    }
    g_mfg.backendArchGen.store(gen, std::memory_order_release);
    if (gen == 2 || gen == 28 || gen == 29 || gen == 30) {
        int liveI8 = (gen == 30) ? 3 : ((gen == 29) ? 2 : ((gen == 28) ? 1 : 0));
        g_mfg.activeRdna2Int8.store(liveI8, std::memory_order_release);
    }
    if (p) {
        int liveSc = strstr(p, "SCALE50") ? 50 : (strstr(p, "SCALE75") ? 75 : 100);
        g_mfg.activeNeuralScalePct.store(liveSc, std::memory_order_release);
    }
}
static void onTeleDeviceBound(ID3D12Device* dev) { g_mfg.tele.bindAdapterFromDevice(dev); }
static void onTeleFgCreate(uint32_t dW, uint32_t dH, uint32_t rW, uint32_t rH) { g_mfg.tele.onFgCreate(dW, dH, rW, rH); }
static void setDisableHudlessCfg(int mode) {
    g_mfg.disableHudlessCfg.store(mode, std::memory_order_release);
    if (mode == 2) {
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = true;
    }
}
static void onTeleFgConfigure(bool asyncW, bool hudless, bool rawHudless = false) {
    g_mfg.curAllowAsync.store(asyncW, std::memory_order_release);
    g_mfg.lastFgConfigureTick.store(GetTickCount64(), std::memory_order_release);
    bool prevRaw = g_mfg.rawHudlessAttached.exchange(rawHudless || hudless, std::memory_order_acq_rel);
    if ((rawHudless || hudless) && !prevRaw && g_mfg.disableHudlessCfg.load(std::memory_order_relaxed) == 0 &&
        !g_mfg.hudlessGuardConfirmedGameplayTrip) {
        // Clean reset on HUDLESS-CHANGE (hudless=NULL -> non-NULL) only if gameplay has NOT already confirmed a broken HUDLess.
        // Once gameplay confirms broken HUDLess (hudlessGuardConfirmedGameplayTrip), keep autoDisableHudless latched across
        // pause/settings menus so toggling RT/settings never re-attaches broken HUDLess for ~270 frames!
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = false;
        g_mfg.hudlessGuardBlackStreak = 0;
        g_mfg.hudlessGuardOkStreak = 0;
        g_mfg.hudlessGuardProbeLogCount = 0;
        g_mfg.diagInspSeq = 0;
        g_mfg.diagInspLastDispatchSeq = 0;
        g_mfg.diagInspPending = false;
    }
    g_mfg.hudlessCurrentlyAttached.store(hudless, std::memory_order_release);
    int st = 0;
    if (g_mfg.autoDisableHudless.load(std::memory_order_acquire) && !hudless) st = 2; // FALLBACK
    else if (hudless) st = g_mfg.hudlessGuardChecked ? 1 : 3;             // OK or CHECK
    else if (g_mfg.hasPresentCb.load(std::memory_order_relaxed) && g_mfg.hudFixEnabled) st = 4; // HUD-FIX
    g_mfg.hudlessGuardStatus.store(st, std::memory_order_release);
    if (g_mfg.fgConfiguredEnabled.load(std::memory_order_relaxed) || hudless) {
        g_mfg.tele.onFgConfigure(asyncW, hudless);
    }
}
static bool shouldAutoDisableHudless() { return g_mfg.autoDisableHudless.load(std::memory_order_acquire); }
static bool needsHudlessDetachReconfigure() {
    return g_mfg.autoDisableHudless.load(std::memory_order_acquire) &&
           g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire);
}
static void maybeTickHudlessSelfHeal(bool isResetFrame = false) {
    if (!g_mfg.autoDisableHudless.load(std::memory_order_acquire) ||
        !g_mfg.rawHudlessAttached.load(std::memory_order_acquire) ||
        g_mfg.disableHudlessCfg.load(std::memory_order_relaxed) != 0 ||
        g_mfg.hudlessGuardTrips <= 0 || g_mfg.hudlessGuardTrips >= 3 ||
        g_mfg.hudlessGuardTripTick == 0) {
        return;
    }
    const uint64_t nowTick = GetTickCount64();
    const uint64_t elapsed = (nowTick >= g_mfg.hudlessGuardTripTick) ? (nowTick - g_mfg.hudlessGuardTripTick) : 0ULL;
    // After 1st trip on an ambiguous startup/loading screen, allow 1 timed re-probe at 12s OR on scene reset (>=1.5s).
    // When tripped during confirmed active 3D gameplay (high presentColor illumination + real optical flow, e.g. Cyberpunk 2077),
    // NEVER run the blind 12s timer â€” only re-probe on an explicit scene reset (>=10s) or rawHudless false->true transition!
    const bool allowTimed = (g_mfg.hudlessGuardTrips == 1) && !g_mfg.hudlessGuardConfirmedGameplayTrip && (elapsed >= 12000ULL);
    const bool allowReset = isResetFrame && (elapsed >= ((g_mfg.hudlessGuardTrips == 1 && !g_mfg.hudlessGuardConfirmedGameplayTrip) ? 1500ULL : 10000ULL));
    if (allowTimed || allowReset) {
        g_mfg.hudlessGuardTripTick = nowTick;
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = false;
        g_mfg.hudlessGuardBlackStreak = 0;
        g_mfg.hudlessGuardOkStreak = 0;
        g_mfg.hudlessGuardProbeLogCount = 0;
        g_mfg.diagInspSeq = 0;
        g_mfg.diagInspLastDispatchSeq = 0;
        g_mfg.hudlessGuardStatus.store(3, std::memory_order_release); // CHECK
    }
}
static void onTelePrepDispatch(uint32_t rW, uint32_t rH, float fovRad) { g_mfg.tele.onPrepDispatch(rW, rH, fovRad); }
static void flushSessionBenchmark(const char* reason) { g_mfg.tele.flushSessionReport(reason); }

static void onConfigureFg(bool enabled, bool hasPresentCb) {
    bool prev = g_mfg.fgConfiguredEnabled.exchange(enabled, std::memory_order_acq_rel);
    g_mfg.hasPresentCb.store(hasPresentCb, std::memory_order_release);
    if (g_mfg.larpPostHudActive && enabled && !g_mfg.rawHudlessAttached.load(std::memory_order_acquire)) {
        g_mfg.hudlessGuardStatus.store(4, std::memory_order_release); // HUD-FIX active
    }
    if (enabled && !prev) {
        // Clean phase resync whenever FG transitions OFF -> ON (e.g. leaving pause menu / loading screen)
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseInvertStreak = 0;
        g_mfg.lastRealGapG2RMs = -1.0;
        g_mfg.fifoSyncCooldown = 0;
        g_mfg.fifoSyncFullScan = false;
        g_mfg.emaHitchStreak = 0;
        g_mfg.haveRealTarget = false;
        g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
        g_mfg.requestPacerReset.store(2, std::memory_order_release);
        g_mfg.vrrNextProxyQpc = 0;
        g_mfg.lastGamePresentQpc = 0;
        g_mfg.dfgUpSinceTick = 0;
        g_mfg.dfgDownSinceTick = 0;
        g_mfg.dfgLastDownTick = 0;
        g_mfg.dfgDownBackoffMs = 2500ULL;
        g_mfg.dfgProbeBackoffMs = 10000ULL;
        g_mfg.dfgProbeReadySinceTick = 0;
        g_mfg.dfgLightSceneSinceTick = 0;
        g_mfg.dfgSwitchGraceUntilTick = 0;
        g_mfg.dfgBlockedDownMult = 0;
        g_mfg.dfgProbeFailUtil = 0.0;
        g_mfg.lastSeenDispatchSeq.store(g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire), std::memory_order_release);
    }
}

static void onSlowPathFgDispatched() {
    const uint64_t nowTick = GetTickCount64();
    const uint64_t prevTick = g_mfg.lastFgDispatchTick.exchange(nowTick, std::memory_order_acq_rel);
    g_mfg.dispatchedFrameSeq.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
    if (prevTick == 0 || (nowTick - prevTick) > 500ULL) {
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseInvertStreak = 0;
    }
    while (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated && g_mfg.presentQueueFifo.front().mult <= 1) {
        g_mfg.presentQueueFifo.pop_front();
        g_mfg.fifoEpoch++;
    }
    while (g_mfg.presentQueueFifo.size() >= (size_t)((RING_SLOTS - 1) * 2)) {
        if (g_mfg.presentQueueFifo.front().isGenerated) {
            g_mfg.presentQueueFifo.pop_front();
            if (!g_mfg.presentQueueFifo.empty()) g_mfg.presentQueueFifo.pop_front();
        } else {
            g_mfg.presentQueueFifo.erase(g_mfg.presentQueueFifo.begin() + 1, g_mfg.presentQueueFifo.begin() + 3);
        }
        g_mfg.fifoEpoch++;
    }
    g_mfg.presentQueueFifo.push_back({true,  2, -1, 0});
    g_mfg.presentQueueFifo.push_back({false, 2, -1, 0});
}

static uint64_t getThemeSyncWriteTime64(const std::string& path) {
    if (path.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | uint64_t(fad.ftLastWriteTime.dwLowDateTime);
}

static void writeSharedThemeSyncIni(const std::string& syncPath, bool syncEnabled, int themeId, bool writeThemeVal) {
    if (syncPath.empty()) return;
    const size_t slash = syncPath.find_last_of("\\/");
    if (slash != std::string::npos) {
        CreateDirectoryA(syncPath.substr(0, slash).c_str(), nullptr);
    }
    int curSeq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, syncPath.c_str());
    int nextSeq = std::max(curSeq, g_mfg.themeSyncLastSeq) + 1;
    WritePrivateProfileStringA("ThemeSync", "SyncEnabled", syncEnabled ? "1" : "0", syncPath.c_str());
    if (writeThemeVal) {
        WritePrivateProfileStringA("ThemeSync", "Theme", overlayThemeIniName(themeId), syncPath.c_str());
        WritePrivateProfileStringA("ThemeSync", "UpdatedBy", "overlay", syncPath.c_str());
    }
    char seqBuf[24];
    snprintf(seqBuf, sizeof(seqBuf), "%d", nextSeq);
    WritePrivateProfileStringA("ThemeSync", "Seq", seqBuf, syncPath.c_str());
    g_mfg.themeSyncLastSeq = nextSeq;
    g_mfg.themeSyncLastWrite = getThemeSyncWriteTime64(syncPath);
}

static void pollSharedThemeSyncLive(uint64_t nowTick, OverlaySettings& cfg) {
    if (g_mfg.themeSyncPath.empty()) return;
    if ((nowTick - g_mfg.themeSyncLastPollTick) < 500ULL) return;
    g_mfg.themeSyncLastPollTick = nowTick;

    uint64_t wt = getThemeSyncWriteTime64(g_mfg.themeSyncPath);
    if (wt == 0 || wt == g_mfg.themeSyncLastWrite) return;
    g_mfg.themeSyncLastWrite = wt;

    int seq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, g_mfg.themeSyncPath.c_str());
    if (seq <= g_mfg.themeSyncLastSeq) return;
    g_mfg.themeSyncLastSeq = seq;

    bool syncEnabled = (GetPrivateProfileIntA("ThemeSync", "SyncEnabled", 1, g_mfg.themeSyncPath.c_str()) != 0);
    char thBuf[32] = {}, byBuf[32] = {};
    GetPrivateProfileStringA("ThemeSync", "Theme", "", thBuf, sizeof(thBuf), g_mfg.themeSyncPath.c_str());
    GetPrivateProfileStringA("ThemeSync", "UpdatedBy", "", byBuf, sizeof(byBuf), g_mfg.themeSyncPath.c_str());

    bool cfgUpdated = false;
    if (cfg.themeSync != syncEnabled) {
        cfg.themeSync = syncEnabled;
        g_mfg.themeSyncLastSavedEnabled = syncEnabled ? 1 : 0;
        cfgUpdated = true;
    }
    if (syncEnabled && thBuf[0] && _stricmp(byBuf, "launcher") == 0) {
        int parsed = std::clamp(parseOverlayTheme(thBuf, cfg.overlayTheme), 0, OVERLAY_THEME_COUNT - 1);
        if (parsed != cfg.overlayTheme) {
            cfg.overlayTheme = parsed;
            g_mfg.themeSyncLastSavedTheme = parsed;
            cfgUpdated = true;
        }
    }
    if (cfgUpdated) {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        g_mfg.uiCfg.themeSync = cfg.themeSync;
        g_mfg.uiCfg.overlayTheme = cfg.overlayTheme;
    }
}

static void writeIniFileSync(const std::string& iniPath, const OverlaySettings& cfg, int activeMult, int archGen) {
    if (iniPath.empty()) return;
    const DWORD attrs = GetFileAttributesA(iniPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    WritePrivateProfileStringA("Settings", "ConfigVersion", "158", iniPath.c_str());
    char buf[32];
    if (cfg.selectedMode == MODE_DFG) {
        WritePrivateProfileStringA("Settings", "FrameGenMode", "DFG", iniPath.c_str());
    } else {
        snprintf(buf, sizeof(buf), "%d", cfg.selectedMode);
        WritePrivateProfileStringA("Settings", "FrameGenMode", buf, iniPath.c_str());
    }
    snprintf(buf, sizeof(buf), "%d", activeMult);
    WritePrivateProfileStringA("Settings", "FrameGenMultiplier", buf, iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.vrrMode);
    WritePrivateProfileStringA("Settings", "AutoVrrCap", buf, iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.vrrManualHz);
    WritePrivateProfileStringA("Settings", "ManualVrrHz", buf, iniPath.c_str());
    WritePrivateProfileStringA("Settings", "DfgAuto", cfg.dfgAuto ? "1" : "0", iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.dfgTargetFps);
    WritePrivateProfileStringA("Settings", "DfgTargetFps", buf, iniPath.c_str());
    WritePrivateProfileStringA("Settings", "OverlayTheme", overlayThemeIniName(cfg.overlayTheme), iniPath.c_str());
    WritePrivateProfileStringA("Settings", "DepthAwareMfg", cfg.depthAware ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "FgGuardMfg", cfg.fgGuard ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "AntiGhostMfg", cfg.antiGhost ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "TearFree", g_mfg.tearFreeMailbox.load(std::memory_order_relaxed) ? "1" : "0", iniPath.c_str());
    if (archGen == 2 || archGen == 28 || archGen == 29 || archGen == 30) {
        int clampedI8 = std::clamp(cfg.rdna2Int8, 0, 3);
        snprintf(buf, sizeof(buf), "%d", clampedI8);
        WritePrivateProfileStringA("Settings", "RDNA2Int8", buf, iniPath.c_str());
        int saveSc = (clampedI8 == 3 && (cfg.neuralScale == 50 || cfg.neuralScale == 75)) ? cfg.neuralScale : 0;
        snprintf(buf, sizeof(buf), "%d", saveSc);
        WritePrivateProfileStringA("Settings", "NeuralScale", buf, iniPath.c_str());
    } else if (archGen == 3) {
        int saveSc = (cfg.neuralScale == 50 || cfg.neuralScale == 75) ? cfg.neuralScale : 100;
        snprintf(buf, sizeof(buf), "%d", saveSc);
        WritePrivateProfileStringA("Settings", "NeuralScale", buf, iniPath.c_str());
    }
    if (!g_mfg.themeSyncPath.empty()) {
        const bool themeChanged = (cfg.overlayTheme != g_mfg.themeSyncLastSavedTheme);
        const bool syncChanged  = ((cfg.themeSync ? 1 : 0) != g_mfg.themeSyncLastSavedEnabled);
        if (cfg.themeSync && (themeChanged || syncChanged)) {
            writeSharedThemeSyncIni(g_mfg.themeSyncPath, true, cfg.overlayTheme, true);
        } else if (syncChanged && !cfg.themeSync) {
            writeSharedThemeSyncIni(g_mfg.themeSyncPath, false, cfg.overlayTheme, false);
        }
        g_mfg.themeSyncLastSavedTheme = cfg.overlayTheme;
        g_mfg.themeSyncLastSavedEnabled = cfg.themeSync ? 1 : 0;
    }
}

static void flushPendingIniSave(bool force = false) {
    if (g_mfg.iniPath.empty()) return;
    if (!force) {
        if (!g_mfg.iniDirtyAtomic.load(std::memory_order_relaxed)) return;
        if (g_mfg.iniSaveInFlight.load(std::memory_order_acquire)) return;
    } else {
        for (int w = 0; w < 300 && g_mfg.iniSaveInFlight.load(std::memory_order_acquire); ++w) {
            Sleep(1);
        }
    }
    OverlaySettings cfg{};
    int activeMult = 2;
    std::string pathCopy;
    {
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        if (!g_mfg.iniDirty) {
            g_mfg.iniDirtyAtomic.store(false, std::memory_order_relaxed);
            return;
        }
        if (!force && (GetTickCount64() - g_mfg.iniDirtyAtTick) < 350ULL) return;
        cfg = g_mfg.pendingIniCfg;
        activeMult = g_mfg.pendingIniMult;
        pathCopy = g_mfg.iniPath;
        g_mfg.iniDirty = false;
        g_mfg.iniDirtyAtomic.store(false, std::memory_order_release);
    }
    const int archGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    if (force) {
        writeIniFileSync(pathCopy, cfg, activeMult, archGen);
        return;
    }
    bool expected = false;
    if (!g_mfg.iniSaveInFlight.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        // Another writer just started; re-mark dirty so it retries on next tick
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        if (!g_mfg.iniDirty) {
            g_mfg.pendingIniCfg = cfg;
            g_mfg.pendingIniMult = activeMult;
            g_mfg.iniDirty = true;
            g_mfg.iniDirtyAtomic.store(true, std::memory_order_release);
        }
        return;
    }
    struct IniSavePayload {
        std::string     iniPath;
        OverlaySettings cfg;
        int             activeMult;
        int             archGen;
    };
    IniSavePayload* pl = new IniSavePayload{std::move(pathCopy), cfg, activeMult, archGen};
    auto worker = [](LPVOID raw) -> DWORD {
        IniSavePayload* p = (IniSavePayload*)raw;
        writeIniFileSync(p->iniPath, p->cfg, p->activeMult, p->archGen);
        delete p;
        g_mfg.iniSaveInFlight.store(false, std::memory_order_release);
        return 0;
    };
    HANDLE h = CreateThread(nullptr, 0, worker, pl, 0, nullptr);
    if (h) {
        CloseHandle(h);
    } else {
        writeIniFileSync(pl->iniPath, pl->cfg, pl->activeMult, pl->archGen);
        delete pl;
        g_mfg.iniSaveInFlight.store(false, std::memory_order_release);
    }
}

static void saveSettingsToIni(const OverlaySettings& cfg, int activeMult, bool multChanged) {
    g_mfg.vrrNextProxyQpc = 0;
    g_mfg.haveRealTarget = false;
    g_mfg.vrrMode = cfg.vrrMode;
    g_mfg.atomicSelectedMode.store(cfg.selectedMode, std::memory_order_release);
    const bool prevDepth = g_mfg.depthAwareLive.exchange(cfg.depthAware, std::memory_order_acq_rel);
    if (prevDepth && !cfg.depthAware) {
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
    }
    g_mfg.fgGuardLive.store(cfg.fgGuard, std::memory_order_release);
    g_mfg.antiGhostLive.store(cfg.antiGhost, std::memory_order_release);
    g_mfg.tele.onMfgQualityFlags(cfg.depthAware, cfg.fgGuard);
    if (multChanged) {
        g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
        upgradePacerReset(1);
        g_mfg.diagPresentLogsLeft.store(16, std::memory_order_release);
    }
    const int archGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    if (archGen == 2 || archGen == 28 || archGen == 29 || archGen == 30) {
        int clampedI8 = std::clamp(cfg.rdna2Int8, 0, 3);
        int saveSc = (clampedI8 == 3 && (cfg.neuralScale == 50 || cfg.neuralScale == 75)) ? cfg.neuralScale : 0;
        g_mfg.desiredRdna2Profile.store(clampedI8, std::memory_order_release);
        g_mfg.desiredNeuralScale.store(saveSc, std::memory_order_release);
        g_mfg.hotSwapPending.store(true, std::memory_order_release);
    } else if (archGen == 3) {
        int saveSc = (cfg.neuralScale == 50 || cfg.neuralScale == 75) ? cfg.neuralScale : 100;
        g_mfg.desiredNeuralScale.store(saveSc, std::memory_order_release);
        g_mfg.hotSwapPending.store(true, std::memory_order_release);
    }
    if (!g_mfg.iniPath.empty()) {
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        g_mfg.pendingIniCfg = cfg;
        g_mfg.pendingIniMult = activeMult;
        g_mfg.iniDirty = true;
        g_mfg.iniDirtyAtTick = GetTickCount64();
        g_mfg.iniDirtyAtomic.store(true, std::memory_order_release);
    }

    if (g_mfg.log) {
        const char* vrrStr = (cfg.vrrMode == VRR_AUTO) ? "AUTO" : (cfg.vrrMode == VRR_OFF ? "OFF" : "MANUAL");
        char modeStr[16];
        if (cfg.selectedMode == MODE_DFG) snprintf(modeStr, sizeof(modeStr), "DFG");
        else snprintf(modeStr, sizeof(modeStr), "%dX", cfg.selectedMode);
        g_mfg.tele.setAntiGhost(cfg.antiGhost);
        g_mfg.log("[RDNA-MLFG] MFG: Settings saved -> Mode=%s (active=%dx) VrrMode=%s(%d) ManualHz=%d DfgAuto=%d DfgTarget=%d RDNA2Int8=%d NeuralScale=%d DepthAware=%d FgGuard=%d AntiGhost=%d Theme=%s\n",
            modeStr, activeMult, vrrStr, cfg.vrrMode, cfg.vrrManualHz, cfg.dfgAuto ? 1 : 0, cfg.dfgTargetFps, cfg.rdna2Int8, cfg.neuralScale, cfg.depthAware ? 1 : 0, cfg.fgGuard ? 1 : 0, cfg.antiGhost ? 1 : 0, overlayThemeIniName(cfg.overlayTheme));
    }
}

static void releaseExtraTextures() {
    for (int s = 0; s < RING_SLOTS; s++) {
        for (int i = 0; i < MAX_EXTRA_FRAMES; i++) {
            if (g_mfg.extraRing[s][i]) { g_mfg.extraRing[s][i]->Release(); g_mfg.extraRing[s][i] = nullptr; }
        }
        if (g_mfg.g0RawRing[s]) { g_mfg.g0RawRing[s]->Release(); g_mfg.g0RawRing[s] = nullptr; }
        g_mfg.g0RawFilled[s].store(false, std::memory_order_release);
    }
    if (g_mfg.hudTex) { g_mfg.hudTex->Release(); g_mfg.hudTex = nullptr; }
    g_mfg.hudDescLayers = 0;
    g_mfg.extraUavCapable = false;
    g_mfg.hudRawUavCapable = false;
    g_mfg.extraLayersAlloc = 0;
    g_mfg.extraW = g_mfg.extraH = 0;
    g_mfg.extraFmt = DXGI_FORMAT_UNKNOWN;
    g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
    g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
}

static void drainPresentQueueGpu() {
    if (g_mfg.fence && g_mfg.presentQueue && g_mfg.fenceEv) {
        g_mfg.presentQueue->Signal(g_mfg.fence, ++g_mfg.fenceVal);
        if (g_mfg.fence->GetCompletedValue() < g_mfg.fenceVal) {
            g_mfg.fence->SetEventOnCompletion(g_mfg.fenceVal, g_mfg.fenceEv);
            WaitForSingleObject(g_mfg.fenceEv, 1000);
        }
    }
}

static void stopDiagProbes() {
    if (g_mfg.diagGpuThread) {
        g_mfg.diagGpuStop.store(true, std::memory_order_seq_cst);
        if (g_mfg.diagGpuEvt) SetEvent(g_mfg.diagGpuEvt);
        WaitForSingleObject(g_mfg.diagGpuThread, 1000);
        CloseHandle(g_mfg.diagGpuThread);
        g_mfg.diagGpuThread = nullptr;
    }
    if (g_mfg.diagGpuEvt)   { CloseHandle(g_mfg.diagGpuEvt); g_mfg.diagGpuEvt = nullptr; }
    if (g_mfg.diagGpuFence) { g_mfg.diagGpuFence->Release(); g_mfg.diagGpuFence = nullptr; }
    g_mfg.diagGpuFenceSeq = 0;
    g_mfg.diagGpuWrite.store(0, std::memory_order_release);
    g_mfg.diagGpuRead.store(0, std::memory_order_release);
    g_mfg.diagGpuStop.store(false, std::memory_order_release);
    if (g_mfg.diagPixBuf)   { g_mfg.diagPixBuf->Release(); g_mfg.diagPixBuf = nullptr; }
    g_mfg.diagPixFenceVal = 0;
    g_mfg.diagPixPhase = 0;
    g_mfg.diagPixHaveG1 = false;
    g_mfg.diagPixHaveRaw = false;
    // Note: Keep diagInsp* alive across ResizeBuffers because an in-flight Async Compute CL may
    // still reference them; safely released in finishDestroyContext() after GPU drain.
}

static void releaseDiagInspectorLocked() {
    if (g_mfg.diagInspPso) { g_mfg.diagInspPso->Release(); g_mfg.diagInspPso = nullptr; }
    if (g_mfg.diagInspRs)  { g_mfg.diagInspRs->Release();  g_mfg.diagInspRs = nullptr; }
    if (g_mfg.diagInspGpu) { g_mfg.diagInspGpu->Release(); g_mfg.diagInspGpu = nullptr; }
    if (g_mfg.diagInspRb)  { g_mfg.diagInspRb->Release();  g_mfg.diagInspRb = nullptr; }
    g_mfg.diagInspDev = nullptr;
    g_mfg.diagInspPending = false;
    g_mfg.diagInspSeq = 0;
    g_mfg.diagInspLastDispatchSeq = 0;
}

static void releasePresentGpuResources() {
    drainPresentQueueGpu();
    stopDiagProbes();
    if (g_mfg.fifoSyncBuf) { g_mfg.fifoSyncBuf->Release(); g_mfg.fifoSyncBuf = nullptr; }
    g_mfg.fifoSyncFenceVal = 0;
    g_mfg.fifoSyncPending = false;
    g_mfg.fifoSyncFullScan = false;
    g_mfg.fifoSyncCapturedFull = false;
    g_mfg.fifoSyncFmt = DXGI_FORMAT_UNKNOWN;
    g_mfg.fifoSyncCurSlot = -1;
    g_mfg.fifoSyncValidMask = 0;
    g_mfg.fifoSyncCooldown = 0;
    g_mfg.fifoSyncCaptureEpoch = 0;
    g_mfg.overlay.releaseGpu();
    // NOTE: Do NOT release g_mfg.tele.gpuTs here during ResizeBuffers — the 256 B device-level
    // timestamp heap/readback is SwapChain/resolution-independent and may still be referenced by
    // an in-flight Async Compute MLFG command list! It is safely released in finishDestroyContext().
    releaseExtraTextures();
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseInvertStreak = 0;
    }
    g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
    g_mfg.pacerPrevQpc = 0;
    g_mfg.pacerRingIdx = 0;
    g_mfg.pacerRingCount = 0;
    g_mfg.pacerLastMult = 0;
    g_mfg.pacerLastBaseT = 0;
    g_mfg.pacerLastNetPhaseShiftT = 0;
    g_mfg.pacerDecayStreak = 0;
    g_mfg.pacerHitchStreak = 0;
    g_mfg.emaHitchStreak = 0;
    g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.last2xG0PresentQpc = 0;
    g_mfg.last2xDtR2G0Ms = 0.0;
    g_mfg.haveRealTarget = false;
    g_mfg.realPresentTargetQpc = 0;
    g_mfg.realPresentMaxWaitMs = 0.0;
    g_mfg.lastOutPresentQpc = 0;
    g_mfg.prevOutPresentDtMs = 0.0f;
    g_mfg.cachedBbValid = false;
    g_mfg.lastSeenDispatchSeq.store(g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire), std::memory_order_release);
    g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
    g_mfg.directCopyTrackerActive.store(false, std::memory_order_release);
    g_mfg.directPrevG0Qpc = 0;
    g_mfg.directPrevRealBaseQpc = 0;
    g_mfg.directG0RingIdx = 0;
    g_mfg.directG0RingCount = 0;
    g_mfg.directHaveRealTarget = false;
    g_mfg.directRealTargetQpc = 0;
    g_mfg.directRealMaxWaitMs = 0.0;
    g_mfg.directPrevRealTickQpc = 0;
    g_mfg.directVrrNextQpc = 0;
    g_mfg.directFmtWarnLogged = false;
}

static void unhookDirectQueueLocked() {
    if (g_mfg.hookedDirectQueueVt) {
        auto origFn = g_mfg.origDirectQueueExecCl.load(std::memory_order_acquire);
        DWORD oldP = 0;
        if (origFn && VirtualProtect(&g_mfg.hookedDirectQueueVt[10], sizeof(void*), PAGE_READWRITE, &oldP)) {
            InterlockedExchangePointer(&g_mfg.hookedDirectQueueVt[10], (void*)origFn);
            VirtualProtect(&g_mfg.hookedDirectQueueVt[10], sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedDirectQueueVt = nullptr;
    }
}

static void unhookSwapChainsLocked() {
    unhookDirectQueueLocked();
    g_mfg.lateAttachedPresentQueue.store(false, std::memory_order_release);
    if (g_mfg.hookedProxyVt) {
        DWORD oldP = 0;
        if (VirtualProtect(g_mfg.hookedProxyVt, 24 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            if (g_mfg.origProxyPresent)  InterlockedExchangePointer(&g_mfg.hookedProxyVt[8],  (void*)g_mfg.origProxyPresent);
            if (g_mfg.origProxyPresent1) InterlockedExchangePointer(&g_mfg.hookedProxyVt[22], (void*)g_mfg.origProxyPresent1);
            VirtualProtect(g_mfg.hookedProxyVt, 24 * sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedProxyVt = nullptr;
    }
    if (g_mfg.hookedRealVt) {
        DWORD oldP = 0;
        if (VirtualProtect(g_mfg.hookedRealVt, 42 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            if (g_mfg.origPresent)        InterlockedExchangePointer(&g_mfg.hookedRealVt[8],  (void*)g_mfg.origPresent);
            if (g_mfg.origResizeBuffers)  InterlockedExchangePointer(&g_mfg.hookedRealVt[13], (void*)g_mfg.origResizeBuffers);
            if (g_mfg.origPresent1)       InterlockedExchangePointer(&g_mfg.hookedRealVt[22], (void*)g_mfg.origPresent1);
            if (g_mfg.origSetMaxLatency)  InterlockedExchangePointer(&g_mfg.hookedRealVt[31], (void*)g_mfg.origSetMaxLatency);
            if (g_mfg.origResizeBuffers1) InterlockedExchangePointer(&g_mfg.hookedRealVt[39], (void*)g_mfg.origResizeBuffers1);
            VirtualProtect(g_mfg.hookedRealVt, 42 * sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedRealVt = nullptr;
    }
}

static void waitForActiveRealPresentsZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while (g_mfg.activeRealPresents.load(std::memory_order_seq_cst) > 0 &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static void waitForActivePresentsZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while ((g_mfg.activeRealPresents.load(std::memory_order_seq_cst) > 0 ||
            g_mfg.activeProxyPresents.load(std::memory_order_seq_cst) > 0 ||
            g_mfg.activeMfgDispatches.load(std::memory_order_seq_cst) > 0) &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static void waitForActiveDispatchesZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while (g_mfg.activeMfgDispatches.load(std::memory_order_seq_cst) > 0 &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static inline bool isDepthAwareWanted() {
    return g_mfg.depthAwareLive.load(std::memory_order_acquire);
}

static inline bool isFgGuardWanted() {
    return g_mfg.fgGuardLive.load(std::memory_order_acquire);
}
static inline bool isAntiGhostWanted() {
    return g_mfg.antiGhostLive.load(std::memory_order_acquire);
}

static void onFgCreateFlags(uint32_t fgFlags) {
    g_mfg.fgCreateFlags.store(fgFlags, std::memory_order_release);
}
static inline uint32_t getFgCreateFlags() {
    return g_mfg.fgCreateFlags.load(std::memory_order_acquire);
}

static void clearDepthRingMetaLocked() {
    g_mfg.depthValidFrames.store(0, std::memory_order_release);
    g_mfg.depthCurSlot.store(-1, std::memory_order_release);
    g_mfg.depthPrevSlot.store(-1, std::memory_order_release);
    g_mfg.depthLastPrepFrameId = 0;
    for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
        g_mfg.depthSlotFrameId[i] = 0;
        g_mfg.depthSlotPrevFrameId[i] = 0;
        g_mfg.depthSlotPrevIdx[i] = -1;
        g_mfg.depthSlotReset[i] = false;
        g_mfg.depthSlotValid[i] = false;
    }
}

static void releaseDepthCaptureResources() {
    std::lock_guard<std::mutex> lk(g_mfg.depthMtx);
    clearDepthRingMetaLocked();
    for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
        if (g_mfg.depthRing[i]) { g_mfg.depthRing[i]->Release(); g_mfg.depthRing[i] = nullptr; }
    }
    if (g_mfg.depthPso)     { g_mfg.depthPso->Release();     g_mfg.depthPso = nullptr; }
    if (g_mfg.depthRootSig) { g_mfg.depthRootSig->Release(); g_mfg.depthRootSig = nullptr; }
    if (g_mfg.depthHeap)    { g_mfg.depthHeap->Release();    g_mfg.depthHeap = nullptr; }
    g_mfg.depthDev = nullptr;
    g_mfg.depthDescInc = 0;
    g_mfg.depthW = 0;
    g_mfg.depthH = 0;
    g_mfg.depthSliceSeq = 0;
    g_mfg.depthWriteSeq = 0;
    g_mfg.depthCaptureFailed.store(false, std::memory_order_release);
    g_mfg.depthCaptureLogged = false;
    g_mfg.depthMultiLogged = false;
}

static DXGI_FORMAT depthResourceToSrvFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_TYPELESS:
            return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R16_FLOAT:
            return DXGI_FORMAT_R16_FLOAT;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

static D3D12_RESOURCE_STATES ffxStateToD3d12State(uint32_t s) {
    switch (s) {
        case 0x001u: return D3D12_RESOURCE_STATE_COMMON;
        case 0x002u: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        case 0x004u: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        case 0x008u: return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        case 0x00Cu: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        case 0x010u: return D3D12_RESOURCE_STATE_COPY_SOURCE;
        case 0x020u: return D3D12_RESOURCE_STATE_COPY_DEST;
        case 0x014u: return D3D12_RESOURCE_STATE_GENERIC_READ;
        case 0x040u: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        case 0x080u: return D3D12_RESOURCE_STATE_PRESENT;
        case 0x100u: return D3D12_RESOURCE_STATE_RENDER_TARGET;
        case 0x200u: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
        default:     return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
}

static const char kDepthLinHlsl[] = R"(
cbuffer DepthLinCB : register(b0) {
    uint  capW;
    uint  capH;
    float zNear;
    float zFar;
    uint  flags; // bit0=inverted, bit1=infinite
    uint  _pad;
};
Texture2D<float>     g_rawDepth : register(t0);
RWTexture2D<float2>  g_outLogZ  : register(u0);
float toLogZ(int2 c, int2 maxC) {
    float zRaw = saturate(g_rawDepth.Load(int3(clamp(c, int2(0, 0), maxC), 0)));
    float dInv = ((flags & 1u) != 0u) ? zRaw : (1.0f - zRaw);
    float zLin;
    if ((flags & 2u) != 0u) {
        zLin = zNear / max(dInv, 1e-6f);
    } else {
        zLin = (zNear * zFar) / max(zNear + dInv * (zFar - zNear), 1e-6f);
    }
    return log2(clamp(zLin, 1e-3f, 60000.0f));
}
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= capW || dtid.y >= capH) return;
    int2 maxC = int2((int)capW - 1, (int)capH - 1);
    int2 p = int2(dtid.xy);
    float zC = toLogZ(p, maxC);
    float zN = min(zC, min(
        min(min(toLogZ(p + int2(1, 0), maxC), toLogZ(p + int2(-1, 0), maxC)),
            min(toLogZ(p + int2(0, 1), maxC), toLogZ(p + int2(0, -1), maxC))),
        min(min(toLogZ(p + int2(1, 1), maxC), toLogZ(p + int2(-1, 1), maxC)),
            min(toLogZ(p + int2(1, -1), maxC), toLogZ(p + int2(-1, -1), maxC)))));
    g_outLogZ[dtid.xy] = float2(zC, zN);
}
)";

static bool ensureDepthCapturePipelineLocked(ID3D12Device* dev, uint32_t w, uint32_t h) {
    if (!dev || g_mfg.depthCaptureFailed.load(std::memory_order_acquire)) return false;
    if (g_mfg.depthDev != dev) {
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (g_mfg.depthRing[i]) { g_mfg.depthRing[i]->Release(); g_mfg.depthRing[i] = nullptr; }
        }
        if (g_mfg.depthPso)     { g_mfg.depthPso->Release();     g_mfg.depthPso = nullptr; }
        if (g_mfg.depthRootSig) { g_mfg.depthRootSig->Release(); g_mfg.depthRootSig = nullptr; }
        if (g_mfg.depthHeap)    { g_mfg.depthHeap->Release();    g_mfg.depthHeap = nullptr; }
        g_mfg.depthW = 0; g_mfg.depthH = 0;
        clearDepthRingMetaLocked();
        g_mfg.depthDev = dev;
    }
    if (!g_mfg.depthPso || !g_mfg.depthRootSig || !g_mfg.depthHeap) {
        using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                                LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
        auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
        if (!pCompile) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        ID3DBlob* cs = nullptr; ID3DBlob* err = nullptr;
        HRESULT hr = pCompile(kDepthLinHlsl, sizeof(kDepthLinHlsl) - 1, "noexcuse_depthlin", nullptr, nullptr,
                              "main", "cs_5_0", (1u << 15), 0, &cs, &err);
        if (err) {
            if (FAILED(hr) && g_mfg.log) g_mfg.log("[RDNA-MLFG] DEPTH-AWARE compile err: %s\n", (const char*)err->GetBufferPointer());
            err->Release();
        }
        if (FAILED(hr) || !cs) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 1;
        ranges[0].BaseShaderRegister = 0;
        ranges[0].OffsetInDescriptorsFromTableStart = 0;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = 1;
        ranges[1].BaseShaderRegister = 0;
        ranges[1].OffsetInDescriptorsFromTableStart = 1;

        D3D12_ROOT_PARAMETER rp[2] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp[0].Constants = {0, 0, 6};
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[1].DescriptorTable = {2, ranges};
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob* sig = nullptr; ID3DBlob* serr = nullptr;
        hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &serr);
        if (serr) serr->Release();
        if (FAILED(hr) || !sig) { cs->Release(); g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }
        hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.depthRootSig));
        sig->Release();
        if (FAILED(hr) || !g_mfg.depthRootSig) { cs->Release(); g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_mfg.depthRootSig;
        pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.depthPso));
        cs->Release();
        if (FAILED(hr) || !g_mfg.depthPso) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 16 * 2; // 16 rotating slices x (t0 rawDepth, u0 outLogZ)
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_mfg.depthHeap));
        if (FAILED(hr) || !g_mfg.depthHeap) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }
        g_mfg.depthDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (g_mfg.depthW != w || g_mfg.depthH != h || !g_mfg.depthRing[0]) {
        clearDepthRingMetaLocked();
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (g_mfg.depthRing[i]) { g_mfg.depthRing[i]->Release(); g_mfg.depthRing[i] = nullptr; }
        }
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC td = {};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16G16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.depthRing[i])))) {
                for (int j = 0; j < i; ++j) { g_mfg.depthRing[j]->Release(); g_mfg.depthRing[j] = nullptr; }
                g_mfg.depthCaptureFailed.store(true, std::memory_order_release);
                return false;
            }
        }
        g_mfg.depthW = w;
        g_mfg.depthH = h;
    }
    return true;
}

static void onPrepareDispatchDepth(const void* prepDesc) {
    if (!prepDesc || !isDepthAwareWanted() || g_mfg.depthCaptureFailed.load(std::memory_order_acquire)) return;
    if (g_mfg.multiplier.load(std::memory_order_relaxed) <= 2) return;

    const uint8_t* pr = (const uint8_t*)prepDesc;
    const uint64_t prepFrameId = *(const uint64_t*)(pr + 16);
    auto* cl = *(ID3D12GraphicsCommandList* const*)(pr + 32);
    const uint32_t renderW = *(const uint32_t*)(pr + 40);
    const uint32_t renderH = *(const uint32_t*)(pr + 44);
    const bool reset = (pr[68] != 0);
    const float rawNear = *(const float*)(pr + 72);
    const float rawFar  = *(const float*)(pr + 76);
    auto* depthRes = *(ID3D12Resource* const*)(pr + 88);
    const uint32_t depthFfxState = *(const uint32_t*)(pr + 128);
    if (!cl || !depthRes || renderW < 64u || renderH < 64u) return;

    D3D12_RESOURCE_DESC rd = depthRes->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.SampleDesc.Count != 1 ||
        (rd.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
        return;
    }
    const DXGI_FORMAT srvFmt = depthResourceToSrvFormat(rd.Format);
    if (srvFmt == DXGI_FORMAT_UNKNOWN) {
        if (!g_mfg.depthCaptureLogged && g_mfg.log) {
            g_mfg.depthCaptureLogged = true;
            g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: unsupported depth format=%d -> silent fallback to calcPerspOcc\n", (int)rd.Format);
        }
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
        return;
    }
    const uint32_t capW = std::min<uint32_t>(renderW, (uint32_t)rd.Width);
    const uint32_t capH = std::min<uint32_t>(renderH, rd.Height);
    if (capW < 64u || capH < 64u) return;

    ID3D12Device* dev = nullptr;
    if (FAILED(depthRes->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return;

    std::lock_guard<std::mutex> lk(g_mfg.depthMtx);
    if (!ensureDepthCapturePipelineLocked(dev, capW, capH)) {
        dev->Release();
        return;
    }

    const uint32_t fgFlags = g_mfg.fgCreateFlags.load(std::memory_order_acquire);
    const bool inverted = ((fgFlags & 0x8u) != 0u);
    float zNear = (std::isfinite(rawNear) && rawNear > 1e-5f) ? rawNear : 0.1f;
    float zFar  = (std::isfinite(rawFar)  && rawFar  > 1e-5f) ? rawFar  : 10000.0f;
    if (zNear > zFar) std::swap(zNear, zFar);
    const bool infinite = ((fgFlags & 0x10u) != 0u) || (zFar <= zNear * 1.01f) || (zFar > 1e8f);

    const int writeSlot = (int)((g_mfg.depthWriteSeq++) % (uint32_t)EngineState::DEPTH_RING_SLOTS);
    ID3D12Resource* outTex = g_mfg.depthRing[writeSlot];
    const uint32_t slice = (g_mfg.depthSliceSeq++) & 15u;
    const SIZE_T sliceCpu = g_mfg.depthHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(slice * 2u) * g_mfg.depthDescInc;
    const UINT64 sliceGpu = g_mfg.depthHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(slice * 2u) * g_mfg.depthDescInc;

    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = srvFmt;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(depthRes, &sv, {sliceCpu});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
    uv.Format = DXGI_FORMAT_R16G16_FLOAT;
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(outTex, nullptr, &uv, {sliceCpu + g_mfg.depthDescInc});

    const D3D12_RESOURCE_STATES origState = ffxStateToD3d12State(depthFfxState);
    const bool needDepthTrans = ((origState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0);

    D3D12_RESOURCE_BARRIER bIn[2] = {};
    UINT nIn = 0;
    if (needDepthTrans) {
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nIn++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, origState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    }
    bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bIn[nIn++].Transition = {outTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    cl->ResourceBarrier(nIn, bIn);

    ID3D12DescriptorHeap* heaps[1] = { g_mfg.depthHeap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(g_mfg.depthRootSig);
    cl->SetPipelineState(g_mfg.depthPso);
    uint32_t nearBits = 0, farBits = 0;
    memcpy(&nearBits, &zNear, sizeof(nearBits));
    memcpy(&farBits,  &zFar,  sizeof(farBits));
    const uint32_t linFlags = (inverted ? 1u : 0u) | (infinite ? 2u : 0u);
    const uint32_t consts[6] = {capW, capH, nearBits, farBits, linFlags, 0u};
    cl->SetComputeRoot32BitConstants(0, 6, consts, 0);
    cl->SetComputeRootDescriptorTable(1, {sliceGpu});
    cl->Dispatch((capW + 7u) / 8u, (capH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER bOut[2] = {};
    UINT nOut = 0;
    bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bOut[nOut++].Transition = {outTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
    if (needDepthTrans) {
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[nOut++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, origState};
    }
    cl->ResourceBarrier(nOut, bOut);

    const int prevCur = g_mfg.depthCurSlot.load(std::memory_order_relaxed);
    const uint64_t prevFid = (prevCur >= 0 && prevCur < EngineState::DEPTH_RING_SLOTS && g_mfg.depthSlotValid[prevCur])
        ? g_mfg.depthSlotFrameId[prevCur] : 0ULL;
    g_mfg.depthSlotFrameId[writeSlot]     = prepFrameId;
    g_mfg.depthSlotPrevFrameId[writeSlot] = prevFid;
    g_mfg.depthSlotPrevIdx[writeSlot]     = reset ? -1 : prevCur;
    g_mfg.depthSlotReset[writeSlot]       = reset;
    g_mfg.depthSlotValid[writeSlot]       = true;
    g_mfg.depthLastPrepFrameId            = prepFrameId;
    g_mfg.depthPrevSlot.store(prevCur, std::memory_order_release);
    g_mfg.depthCurSlot.store(writeSlot, std::memory_order_release);
    const int prevValid = g_mfg.depthValidFrames.load(std::memory_order_relaxed);
    g_mfg.depthValidFrames.store(reset ? 1 : std::min(prevValid + 1, 2), std::memory_order_release);

    if (!g_mfg.depthCaptureLogged && g_mfg.log) {
        g_mfg.depthCaptureLogged = true;
        char farBuf[32];
        if (infinite || !std::isfinite(zFar) || zFar > 1e12f) snprintf(farBuf, sizeof(farBuf), "INF");
        else snprintf(farBuf, sizeof(farBuf), "%.1f", zFar);
        g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: ACTIVE (Z-buffer capture %ux%u fmt=%d->srv=%d ffxState=0x%X inv=%d inf=%d near=%.3f far=%s)\n",
            capW, capH, (int)rd.Format, (int)srvFmt, depthFfxState, inverted ? 1 : 0, infinite ? 1 : 0, zNear, farBuf);
    }
    dev->Release();
}

static void releaseAllPresentObjects() {
    releaseDepthCaptureResources();
    g_mfg.overlay.detachInputBlocker();
    releasePresentGpuResources();
    g_mfg.tele.releaseGpu(/*releaseTs=*/g_mfg.ctxPsos.empty());
    g_mfg.lastFgDevice.store(nullptr, std::memory_order_release);
    if (g_mfg.hudPso)     { g_mfg.hudPso->Release();     g_mfg.hudPso = nullptr; }
    if (g_mfg.hudRootSig) { g_mfg.hudRootSig->Release(); g_mfg.hudRootSig = nullptr; }
    if (g_mfg.hudHeap)    { g_mfg.hudHeap->Release();    g_mfg.hudHeap = nullptr; }
    g_mfg.hudDev = nullptr;
    g_mfg.hudDescLayers = 0;
    for (int i = 0; i < CMD_RING_SLOTS; i++) {
        if (g_mfg.cmdList[i])  { g_mfg.cmdList[i]->Release();  g_mfg.cmdList[i] = nullptr; }
        if (g_mfg.cmdAlloc[i]) { g_mfg.cmdAlloc[i]->Release(); g_mfg.cmdAlloc[i] = nullptr; }
        g_mfg.cmdFenceVal[i] = 0;
    }
    if (g_mfg.fence)        { g_mfg.fence->Release();        g_mfg.fence = nullptr; }
    if (g_mfg.fenceEv)      { CloseHandle(g_mfg.fenceEv);    g_mfg.fenceEv = nullptr; }
    g_mfg.fenceVal = 0;
    if (g_mfg.paceFence)      { g_mfg.paceFence->Release();      g_mfg.paceFence = nullptr; }
    if (g_mfg.paceFenceG0Evt) { CloseHandle(g_mfg.paceFenceG0Evt); g_mfg.paceFenceG0Evt = nullptr; }
    if (g_mfg.paceFenceG1Evt) { CloseHandle(g_mfg.paceFenceG1Evt); g_mfg.paceFenceG1Evt = nullptr; }
    g_mfg.paceFenceSeq = 0;
    if (g_mfg.al2DirectExt) {
        ((IUnknown*)g_mfg.al2DirectExt)->Release();
        g_mfg.al2DirectExt = nullptr;
    }
    g_mfg.al2DirectDev = nullptr;
    g_mfg.al2DirectProbed = false;
    g_mfg.al2DirectMarkFailed = false;
    if (g_mfg.presentDev)   { g_mfg.presentDev->Release();   g_mfg.presentDev = nullptr; }
    if (g_mfg.presentQueue) { g_mfg.presentQueue->Release(); g_mfg.presentQueue = nullptr; }
    for (int i = 0; i < EngineState::STAGING_CMD_SLOTS; ++i) {
        if (g_mfg.stagingCmdList[i])  { g_mfg.stagingCmdList[i]->Release();  g_mfg.stagingCmdList[i] = nullptr; }
        if (g_mfg.stagingCmdAlloc[i]) { g_mfg.stagingCmdAlloc[i]->Release(); g_mfg.stagingCmdAlloc[i] = nullptr; }
        g_mfg.stagingCmdFenceVal[i] = 0;
    }
    if (g_mfg.stagingCmdFence)   { g_mfg.stagingCmdFence->Release();   g_mfg.stagingCmdFence = nullptr; }
    if (g_mfg.stagingCmdFenceEv) { CloseHandle(g_mfg.stagingCmdFenceEv); g_mfg.stagingCmdFenceEv = nullptr; }
    g_mfg.stagingCmdFenceSeq = 0;
    g_mfg.stagingCmdIdx = 0;
    if (g_mfg.directStagingQueue) { g_mfg.directStagingQueue->Release(); g_mfg.directStagingQueue = nullptr; }
    if (g_mfg.directSyncFence) { g_mfg.directSyncFence->Release(); g_mfg.directSyncFence = nullptr; }
    g_mfg.directSyncFenceVal.store(0, std::memory_order_release);
    g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
    g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
    g_mfg.directPresClRedirected.store(false, std::memory_order_release);
    for (int i = 0; i < 16; ++i) {
        g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
        g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
    }
    if (g_mfg.directGameQueue) { g_mfg.directGameQueue->Release(); g_mfg.directGameQueue = nullptr; }
    g_mfg.directAddedWaitableFlag = false;
    g_mfg.realSC = nullptr;
    g_mfg.proxySC = nullptr;
    g_mfg.scContext = nullptr;
    stopGpuProbeThread();
    g_mfg.gpuProbeTrustworthy.store(false, std::memory_order_relaxed);
    g_mfg.gpuProbeSamples = 0;
    g_mfg.gpuActiveGlobalMask = 0;
    g_mfg.gpuActiveNodeMask = 0;
    g_mfg.gpuPollCycle = 0;
    g_mfg.al2NegCachedSc = nullptr;
    g_mfg.al2NegProbeTick = 0;
}

static void releasePass190SetLocked(EngineState::Pass190Set& s) {
    for (uint32_t i = 0; i < EngineState::PSO_COUNT; ++i) {
        if (auto* p = s.psos[i].exchange(nullptr, std::memory_order_acq_rel)) {
            p->Release();
        }
    }
    s.failedMask.store(0, std::memory_order_relaxed);
    if (s.stockDesc.pRootSignature) {
        s.stockDesc.pRootSignature->Release();
        s.stockDesc.pRootSignature = nullptr;
    }
    s.stockDesc = {};
    s.hasDesc = false;
    s.is8k = false;
    s.psoStock190 = nullptr;
}

static void releasePass190Set(EngineState::Pass190Set& s, std::mutex* mtx = nullptr) {
    if (mtx) {
        std::lock_guard<std::mutex> lk(*mtx);
        releasePass190SetLocked(s);
    } else {
        releasePass190SetLocked(s);
    }
}

static void releaseContextPsos(EngineState::ContextPsos& cp) {
    if (cp.prewarmThread) {
        InterlockedExchange(&cp.prewarmCancel, 1);
        WaitForSingleObject(cp.prewarmThread, INFINITE);
        CloseHandle(cp.prewarmThread);
        cp.prewarmThread = nullptr;
    }
    if (cp.psoCreateMtx) {
        std::lock_guard<std::mutex> lk(*cp.psoCreateMtx);
        releasePass190SetLocked(cp.set4k);
        releasePass190SetLocked(cp.set8k);
        if (cp.multiRootSig) { cp.multiRootSig->Release(); cp.multiRootSig = nullptr; }
        if (cp.multiHeap)    { cp.multiHeap->Release();    cp.multiHeap = nullptr; }
        if (cp.ghostMaskBuf) { cp.ghostMaskBuf->Release(); cp.ghostMaskBuf = nullptr; }
        InterlockedExchange(&cp.multiReady, 0);
        InterlockedExchange(&cp.ghostMaskReady, 0);
    } else {
        releasePass190SetLocked(cp.set4k);
        releasePass190SetLocked(cp.set8k);
        if (cp.multiRootSig) { cp.multiRootSig->Release(); cp.multiRootSig = nullptr; }
        if (cp.multiHeap)    { cp.multiHeap->Release();    cp.multiHeap = nullptr; }
        if (cp.ghostMaskBuf) { cp.ghostMaskBuf->Release(); cp.ghostMaskBuf = nullptr; }
        InterlockedExchange(&cp.multiReady, 0);
        InterlockedExchange(&cp.ghostMaskReady, 0);
    }
    cp.origCreateComputePSO = nullptr;
    cp.multiDescInc = 0;
    cp.multiSliceSeq = 0;
    if (cp.scale.cbBuf) { cp.scale.cbBuf->Release(); cp.scale.cbBuf = nullptr; }
    cp.scale.slot75 = {};
    cp.scale.slot50 = {};
    cp.scale.ready = false;
    cp.scale.active = false;
    cp.scale.scalePct = 100;
    memset(cp.scale.psoHash, 0, sizeof(cp.scale.psoHash));
    cp.scale.psoHashReady = false;
    cp.scale.psoPassMap.clear();

    auto& hs = cp.hotSwap;
    if (hs.asyncPrepThread) {
        WaitForSingleObject(hs.asyncPrepThread, INFINITE);
        CloseHandle(hs.asyncPrepThread);
        hs.asyncPrepThread = nullptr;
    }
    for (int i = 0; i < 191; ++i) {
        if (hs.asyncPsos[i]) { hs.asyncPsos[i]->Release(); hs.asyncPsos[i] = nullptr; }
    }
    if (hs.asyncStageBuf) { hs.asyncStageBuf->Release(); hs.asyncStageBuf = nullptr; }
    InterlockedExchange(&hs.asyncPrepState, 0);
    hs.asyncPrepTargetSet = -1;
    for (int s = 0; s < 3; ++s) {
        for (int i = 0; i < 191; ++i) {
            if (hs.setPsos[s][i]) {
                if (s != hs.initShaderSet) hs.setPsos[s][i]->Release();
                hs.setPsos[s][i] = nullptr;
            }
        }
        hs.setReady[s] = false;
    }
    for (int i = 0; i < 191; ++i) {
        if (hs.passMeta[i].rootSig) { hs.passMeta[i].rootSig->Release(); hs.passMeta[i].rootSig = nullptr; }
        hs.passMeta[i].valid = false;
    }
    if (hs.stageDynUp) { hs.stageDynUp->Release(); hs.stageDynUp = nullptr; }
    if (hs.stageHybUp) { hs.stageHybUp->Release(); hs.stageHybUp = nullptr; }
    if (hs.initDef)    { hs.initDef->Release();    hs.initDef = nullptr; }
    if (hs.initUp)     { hs.initUp->Release();     hs.initUp = nullptr; }
    if (hs.psoPass0Scaled)   { hs.psoPass0Scaled->Release();   hs.psoPass0Scaled = nullptr; }
    if (hs.psoPass152Scaled) { hs.psoPass152Scaled->Release(); hs.psoPass152Scaled = nullptr; }
    if (hs.psoPass190Scaled) { hs.psoPass190Scaled->Release(); hs.psoPass190Scaled = nullptr; }
    hs.enabled = false;
    hs.weightsReady = false;
    cp.fgDevice = nullptr;
}

static const EngineState::NeuralScaleState::ScaleSlot* activeScaleSlot(const EngineState::NeuralScaleState& sc) {
    if (!sc.active) return nullptr;
    if (sc.scalePct == 50 && sc.slot50.valid) return &sc.slot50;
    if (sc.scalePct == 75 && sc.slot75.valid) return &sc.slot75;
    return nullptr;
}

static bool buildNeuralScaleSlot(
    uint32_t dispW, uint32_t dispH, int scalePct,
    uint8_t* cbDst, D3D12_GPU_VIRTUAL_ADDRESS cbGpuAddr,
    EngineState::NeuralScaleState::ScaleSlot& slot)
{
    slot = {};
    uint32_t neuralW = (scalePct == 50) ? ((dispW / 2u) & ~7u) : (((dispW * 3u) / 4u) & ~7u);
    uint32_t neuralH = (scalePct == 50) ? ((dispH / 2u) & ~7u) : (((dispH * 3u) / 4u) & ~7u);
    // 1920x1080 @ 50% rounds 540 down to 536 (8-aligned: 540 & ~7u == 536), so allow >= 536.
    if (neuralW < 960u || neuralH < 536u) return false;

    const uint32_t flowW = neuralW / 8u;
    const uint32_t flowH = neuralH / 8u;
    const uint32_t W1 = (flowW + 31u) & ~31u;
    const uint32_t H1 = (flowH + 31u) & ~31u;
    const uint32_t W2 = ((neuralW / 4u) + 3u) & ~3u;
    const uint32_t H2 = ((neuralH / 4u) + 3u) & ~3u;

    static const uint8_t kStage1Shifts[70] = {
        0,0,1,1,1,0,1,1,1,0,2,3,3,4,4,4,4,4,4,4,4,4,3,2,1,0,2,2,3,3,3,3,3,3,3,3,3,2,1,0,
        0,1,1,2,2,2,2,2,2,2,2,2,1,0,0,0,1,1,2,2,2,2,2,2,2,2,2,1,0,0
    };
    uint32_t ts[92 * 4] = {};
    for (int i = 0; i < 70; ++i) {
        ts[i * 4 + 0] = W1 >> kStage1Shifts[i];
        ts[i * 4 + 1] = H1 >> kStage1Shifts[i];
    }
    ts[70 * 4 + 0] = flowW; ts[70 * 4 + 1] = flowH;
    ts[71 * 4 + 0] = flowW; ts[71 * 4 + 1] = flowH;
    for (int i = 72; i <= 90; ++i) {
        uint32_t div = (i >= 79 && i <= 83) ? 4u : ((i >= 74 && i <= 88) ? 2u : 1u);
        ts[i * 4 + 0] = W2 / div;
        ts[i * 4 + 1] = H2 / div;
    }
    ts[91 * 4 + 0] = dispW;
    ts[91 * 4 + 1] = dispH;
    memcpy(cbDst, ts, sizeof(ts));

    // Verified 190-pass dispatch rule table (0=keep, 1=S1(W1,H1), 2=FL(flowW,flowH), 3=S2(W2,H2), 4=1D border with dx=cbIdx)
    struct Rule { uint8_t src; uint16_t dx; uint8_t dy; };
    static const Rule kDispRules[190] = {
        {1,8,8},{4,1,0},{1,64,2},{4,2,0},{1,64,2},{4,3,0},{1,64,2},{4,4,0},{1,32,2},{4,1,0},
        {1,64,2},{4,6,0},{1,64,2},{4,7,0},{1,64,2},{4,8,0},{1,32,2},{4,1,0},{1,32,32},{4,10,0},
        {1,128,8},{4,11,0},{1,128,8},{4,12,0},{1,256,16},{4,13,0},{1,256,16},{4,14,0},{0,0,0},{1,256,16},
        {4,15,0},{0,0,0},{1,256,16},{4,16,0},{0,0,0},{1,256,16},{4,17,0},{0,0,0},{1,256,16},{4,18,0},
        {0,0,0},{1,256,16},{4,19,0},{0,0,0},{1,256,16},{4,20,0},{0,0,0},{1,256,16},{4,21,0},{0,0,0},
        {1,256,16},{4,22,0},{1,128,8},{4,23,0},{1,64,2},{4,24,0},{4,25,0},{1,128,4},{4,26,0},{1,128,4},
        {4,27,0},{1,128,8},{4,28,0},{1,256,8},{4,29,0},{1,256,8},{4,30,0},{1,256,8},{4,31,0},{1,256,8},
        {4,32,0},{1,256,8},{4,33,0},{1,256,8},{4,34,0},{1,256,8},{4,35,0},{1,256,8},{4,36,0},{1,128,8},
        {4,37,0},{1,64,4},{4,38,0},{1,32,1},{4,39,0},{4,40,0},{1,64,2},{4,41,0},{1,64,2},{4,42,0},
        {1,64,4},{4,43,0},{1,128,4},{4,44,0},{1,128,4},{4,45,0},{1,128,4},{4,46,0},{1,128,4},{4,47,0},
        {1,128,4},{4,48,0},{1,128,4},{4,49,0},{1,128,4},{4,50,0},{1,128,4},{4,51,0},{1,64,4},{4,52,0},
        {1,32,2},{4,53,0},{1,32,1},{4,54,0},{4,55,0},{1,64,2},{4,56,0},{1,64,2},{4,57,0},{1,128,4},
        {4,58,0},{1,128,4},{4,59,0},{0,0,0},{1,128,4},{4,60,0},{0,0,0},{1,128,4},{4,61,0},{0,0,0},
        {1,128,4},{4,62,0},{0,0,0},{1,128,4},{4,63,0},{0,0,0},{1,128,4},{4,64,0},{0,0,0},{1,128,4},
        {4,65,0},{0,0,0},{1,128,4},{4,66,0},{0,0,0},{1,64,4},{4,67,0},{1,32,2},{4,68,0},{1,32,1},
        {4,69,0},{2,8,8},{3,8,8},{4,72,0},{3,32,1},{4,73,0},{3,64,2},{4,74,0},{3,32,2},{4,75,0},
        {3,32,2},{4,76,0},{3,32,2},{4,77,0},{3,32,2},{4,78,0},{3,128,4},{4,79,0},{3,64,4},{4,80,0},
        {3,64,4},{4,81,0},{3,64,4},{4,82,0},{3,64,4},{4,83,0},{3,64,4},{4,84,0},{3,32,2},{4,85,0},
        {3,32,2},{4,86,0},{3,32,2},{4,87,0},{3,32,2},{4,88,0},{3,32,2},{4,89,0},{3,32,1},{4,90,0}
    };
    for (int i = 0; i < 190; ++i) {
        const auto& r = kDispRules[i];
        if (r.src == 0) {
            slot.disp[i] = {0u, 0u, 0};
        } else if (r.src == 4) {
            const uint32_t cbIdx = (r.dx < 91u) ? (uint32_t)r.dx : 90u;
            const uint32_t sw = ts[cbIdx * 4u + 0u];
            const uint32_t sh = ts[cbIdx * 4u + 1u];
            // All 88 1D border-zeroer passes use padR = min(subW - W, 33), padB = min(subH - H, 1),
            // totalThreads = (W + 1 + padR)*(1 + padB) + H*(1 + padR) with NumThreads=(32,1,1).
            const uint32_t totalThreads = (sw + 34u) * 2u + sh * 34u;
            const UINT gx = (totalThreads + 31u) / 32u;
            slot.disp[i] = {gx, 1u, 4};
        } else {
            uint32_t sw = (r.src == 1) ? W1 : ((r.src == 2) ? flowW : W2);
            uint32_t sh = (r.src == 1) ? H1 : ((r.src == 2) ? flowH : H2);
            UINT gx = (sw + r.dx - 1u) / r.dx;
            UINT gy = (sh + r.dy - 1u) / r.dy;
            slot.disp[i] = {gx, gy, 1};
        }
    }
    slot.valid = true;
    slot.cbGpuAddr = cbGpuAddr;
    slot.neuralW = neuralW; slot.neuralH = neuralH;
    slot.flowW = flowW;     slot.flowH = flowH;
    slot.maskW = W2;        slot.maskH = H2;
    return true;
}

static bool configureNeuralScale(ID3D12Device* dev, uint32_t dispW, uint32_t dispH, int initialScalePct, bool prebuildAll = false) {
    auto& sc = g_mfg.pendingCreatePsos.scale;
    if (sc.cbBuf) { sc.cbBuf->Release(); sc.cbBuf = nullptr; }
    sc = {};
    sc.dispW = dispW;
    sc.dispH = dispH;
    if (!dev || dispW < 1280u || dispH < 720u || dispW > 3840u || dispH > 2160u) {
        return false;
    }
    const bool wantInit = (initialScalePct == 75 || initialScalePct == 50);
    if (!wantInit && !prebuildAll) return false;

    D3D12_HEAP_PROPERTIES uhp{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 4096; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&sc.cbBuf))) || !sc.cbBuf) {
        return false;
    }
    uint8_t* ptr = nullptr;
    if (FAILED(sc.cbBuf->Map(0, nullptr, (void**)&ptr)) || !ptr) {
        sc.cbBuf->Release(); sc.cbBuf = nullptr;
        return false;
    }
    memset(ptr, 0, 4096);
    const D3D12_GPU_VIRTUAL_ADDRESS baseAddr = sc.cbBuf->GetGPUVirtualAddress();
    buildNeuralScaleSlot(dispW, dispH, 75, ptr + 0,    baseAddr + 0ULL,    sc.slot75);
    buildNeuralScaleSlot(dispW, dispH, 50, ptr + 2048, baseAddr + 2048ULL, sc.slot50);
    sc.cbBuf->Unmap(0, nullptr);

    sc.ready = (sc.slot75.valid || sc.slot50.valid);
    if (!sc.ready) {
        sc.cbBuf->Release(); sc.cbBuf = nullptr;
        return false;
    }
    if (initialScalePct == 50 && sc.slot50.valid) {
        sc.active = true;
        sc.scalePct = 50;
    } else if ((initialScalePct == 75 || initialScalePct == 50) && sc.slot75.valid) {
        sc.active = true;
        sc.scalePct = 75;
    } else {
        sc.active = false;
        sc.scalePct = 100;
    }
    if (sc.active && g_mfg.log) {
        const auto* sl = activeScaleSlot(sc);
        if (sl) {
            g_mfg.log("[RDNA-MLFG] Neural Scale %d%% ACTIVE: display=%ux%u -> neural=%ux%u (flow=%ux%u, mask=%ux%u, pass190=100%% full-res)\n",
                sc.scalePct, dispW, dispH, sl->neuralW, sl->neuralH, sl->flowW, sl->flowH, sl->maskW, sl->maskH);
        }
    }
    return sc.active;
}

static void beginRdna2HotSwap(int initShaderSet) {
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    hs.enabled = true;
    hs.weightsReady = false;
    hs.initShaderSet = std::clamp(initShaderSet, 0, 2);
    hs.activeShaderSet = hs.initShaderSet;
    hs.setReady[hs.initShaderSet] = true;
}

static void registerHotSwapPassMeta(int passId, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) {
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    if (!hs.enabled || !desc || !pso || passId < 0 || passId > 190) return;
    if (desc->pRootSignature) {
        if (hs.passMeta[passId].rootSig) hs.passMeta[passId].rootSig->Release();
        hs.passMeta[passId].rootSig = desc->pRootSignature;
        hs.passMeta[passId].rootSig->AddRef();
        hs.passMeta[passId].nodeMask = desc->NodeMask;
        hs.passMeta[passId].flags    = desc->Flags;
        hs.passMeta[passId].valid    = true;
    }
    hs.setPsos[hs.initShaderSet][passId] = pso; // non-owning; owned by AMD context
}

static void attachRdna2HotSwapBuffers(void* ctx, ID3D12Resource* initDef, ID3D12Resource* initUp, int uploadedInt8Set) {
    if (!ctx || !initDef || !initUp) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    auto it = g_mfg.ctxPsos.find(ctx);
    if (it == g_mfg.ctxPsos.end() || !it->second || !it->second->hotSwap.enabled) return;
    auto& hs = it->second->hotSwap;
    if (hs.initDef) hs.initDef->Release();
    if (hs.initUp)  hs.initUp->Release();
    hs.initDef = initDef; hs.initDef->AddRef();
    hs.initUp  = initUp;  hs.initUp->AddRef();
    hs.uploadedInt8Set = uploadedInt8Set;
}

static void markHotSwapWeightsReady(void* ctx) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    auto it = g_mfg.ctxPsos.find(ctx);
    if (it != g_mfg.ctxPsos.end() && it->second && it->second->hotSwap.enabled) {
        it->second->hotSwap.weightsReady = true;
    }
}

static void registerScaledIoPso(
    ID3D12Device* dev, int passId, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc,
    HRESULT (STDMETHODCALLTYPE *origCreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**))
{
    if (!dev || !desc || !origCreateComputePSO) return;
    if (!g_mfg.pendingCreatePsos.scale.ready && !g_mfg.pendingCreatePsos.hotSwap.enabled) return;
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
    mod.CachedPSO.pCachedBlob = nullptr;
    mod.CachedPSO.CachedBlobSizeInBytes = 0;
    ID3D12PipelineState** dstSlot = nullptr;
    const char* tag = "";
    if (passId == 0) {
        mod.CS.pShaderBytecode = k_mfg_pass0_scaled;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass0_scaled);
        dstSlot = &hs.psoPass0Scaled;
        tag = "pass0_scaled";
    } else if (passId == 152) {
        mod.CS.pShaderBytecode = k_mfg_pass152_scaled;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass152_scaled);
        dstSlot = &hs.psoPass152Scaled;
        tag = "pass152_scaled";
    } else if (passId == 190) {
        mod.CS.pShaderBytecode = k_mfg_pass190_t50_clean;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass190_t50_clean);
        dstSlot = &hs.psoPass190Scaled;
        tag = "pass190_t50_clean";
    } else {
        return;
    }
    if (*dstSlot) { (*dstSlot)->Release(); *dstSlot = nullptr; }
    HRESULT hr = origCreateComputePSO(dev, &mod, IID_PPV_ARGS(dstSlot));
    if (FAILED(hr) && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] ERROR: registerScaledIoPso(%s) FAILED hr=0x%08lX\n", tag, hr);
    }
}

static void registerMlfgPassPso(int passId, ID3D12PipelineState* pso) {
    if (!pso || passId < 0 || passId > 190) return;
    if (!g_mfg.pendingCreatePsos.scale.ready && !g_mfg.pendingCreatePsos.hotSwap.enabled) return;
    g_mfg.pendingCreatePsos.scale.psoPassMap.push_back({pso, passId});
}

static inline uint32_t hashPsoPtr(ID3D12PipelineState* pso) {
    uint64_t v = (uint64_t)(uintptr_t)pso;
    v ^= (v >> 16);
    v *= 0x9E3779B97F4A7C15ULL;
    return (uint32_t)(v >> 55) & (EngineState::NeuralScaleState::PSO_HASH_CAP - 1u);
}

static inline int findMlfgPassId(const EngineState::NeuralScaleState& sc, ID3D12PipelineState* pso) {
    if (!pso || !sc.psoHashReady) return -1;
    uint32_t idx = hashPsoPtr(pso);
    constexpr uint32_t kMask = EngineState::NeuralScaleState::PSO_HASH_CAP - 1u;
    for (uint32_t step = 0; step < EngineState::NeuralScaleState::PSO_HASH_CAP; ++step) {
        const auto& sl = sc.psoHash[(idx + step) & kMask];
        if (!sl.key) return -1;
        if (sl.key == pso) return sl.passId;
    }
    return -1;
}

static DWORD WINAPI pass190PrewarmProc(LPVOID param);

static void beginCreateContextPsos() {
    releaseContextPsos(g_mfg.pendingCreatePsos);
}

static void commitCreateContextPsos(void* ctx) {
    std::unique_ptr<EngineState::ContextPsos> oldToRelease;
    if (ctx && g_mfg.pendingCreatePsos.hasAny()) {
        auto& sc = g_mfg.pendingCreatePsos.scale;
        memset(sc.psoHash, 0, sizeof(sc.psoHash));
        sc.psoHashReady = false;
        if (!sc.psoPassMap.empty()) {
            constexpr uint32_t kMask = EngineState::NeuralScaleState::PSO_HASH_CAP - 1u;
            for (const auto& kv : sc.psoPassMap) {
                if (!kv.first) continue;
                uint32_t idx = hashPsoPtr(kv.first);
                for (uint32_t step = 0; step < EngineState::NeuralScaleState::PSO_HASH_CAP; ++step) {
                    auto& sl = sc.psoHash[(idx + step) & kMask];
                    if (!sl.key || sl.key == kv.first) {
                        sl.key = kv.first;
                        sl.passId = kv.second;
                        break;
                    }
                }
            }
            sc.psoHashReady = true;
            sc.psoPassMap.clear();
            sc.psoPassMap.shrink_to_fit();
        }
        auto up = std::make_unique<EngineState::ContextPsos>(std::move(g_mfg.pendingCreatePsos));
        g_mfg.pendingCreatePsos = {};
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end()) {
            oldToRelease = std::move(it->second);
        }
        g_mfg.lastFgDevice.store(up->fgDevice, std::memory_order_release);
        EngineState::ContextPsos* cpRaw = up.get();
        g_mfg.ctxPsos[ctx] = std::move(up);
        bool anySc = false, anyOv = false;
        for (const auto& kv : g_mfg.ctxPsos) {
            if (!kv.second) continue;
            if (kv.second->scale.active) anySc = true;
            if (kv.second->hotSwap.enabled && kv.second->hotSwap.activeShaderSet != kv.second->hotSwap.initShaderSet) anyOv = true;
        }
        g_mfg.hasAnyNeuralScaleCtx.store(anySc, std::memory_order_release);
        g_mfg.hotSwapPsoOverrideActive.store(anyOv, std::memory_order_release);
        if (cpRaw && cpRaw->fgDevice && cpRaw->origCreateComputePSO && cpRaw->psoCreateMtx) {
            cpRaw->prewarmCancel = 0;
            cpRaw->prewarmThread = CreateThread(nullptr, 0, pass190PrewarmProc, cpRaw, 0, nullptr);
        }
    } else {
        releaseContextPsos(g_mfg.pendingCreatePsos);
    }
    if (oldToRelease) {
        waitForActiveDispatchesZero(500);
        releaseContextPsos(*oldToRelease);
    }
}

static void beginDestroyContext(void* ctx) {
    if (!ctx) return;
    bool isSc = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        isSc = (ctx == g_mfg.scContext);
        if (isSc) {
            g_mfg.scShuttingDown.store(true, std::memory_order_seq_cst);
            // Restore original SwapChain vtables immediately so AMD's teardown and post-FG game presents run pure native DXGI!
            unhookSwapChainsLocked();
        }
    }
    if (isSc) {
        // Wait until any in-flight handleRealPresent / handleProxyPresent has cleanly exited!
        waitForActivePresentsZero(500);
        flushPendingIniSave(true);
        g_mfg.tele.flushSessionReport("swapchain-destroy");
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Destroying SwapChain ctx=%p (totalRealPresents=%llu, totalMfgBursts=%llu, pacerHits=%llu, pacerResets=%llu, ratchetUnwinds=%llu, al2Tags=%llu)\n",
                ctx, (unsigned long long)g_mfg.totalRealPresents.load(), (unsigned long long)g_mfg.totalMfgBursts.load(),
                (unsigned long long)g_mfg.pacerHookHits.load(), (unsigned long long)g_mfg.pacerResetCount.load(),
                (unsigned long long)g_mfg.ratchetUnwindCount.load(),
                (unsigned long long)g_mfg.antiLag2TagCount.load());
        }
        releaseAllPresentObjects();
    }
}

static void finishDestroyContext(void* ctx) {
    if (!ctx) return;
    std::unique_ptr<EngineState::ContextPsos> toRelease;
    bool allContextsGone = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end()) {
            toRelease = std::move(it->second);
            g_mfg.ctxPsos.erase(it);
        }
        bool anySc = false, anyOv = false;
        for (const auto& kv : g_mfg.ctxPsos) {
            if (!kv.second) continue;
            if (kv.second->scale.active) anySc = true;
            if (kv.second->hotSwap.enabled && kv.second->hotSwap.activeShaderSet != kv.second->hotSwap.initShaderSet) anyOv = true;
        }
        g_mfg.hasAnyNeuralScaleCtx.store(anySc, std::memory_order_release);
        g_mfg.hotSwapPsoOverrideActive.store(anyOv, std::memory_order_release);
        if (g_mfg.ctxPsos.empty()) {
            allContextsGone = true;
            g_mfg.lastFgDevice.store(nullptr, std::memory_order_release);
            g_mfg.lastKnownTransferFunc.store(-1, std::memory_order_release);
            g_mfg.hudlessGuardChecked = false;
            g_mfg.hudlessGuardBlackStreak = 0;
            g_mfg.hudlessGuardOkStreak = 0;
            g_mfg.hudlessGuardProbeLogCount = 0;
            g_mfg.autoDisableHudless.store(false, std::memory_order_release);
            g_mfg.hudlessGuardStatus.store(0, std::memory_order_release);
            if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
                    g_mfg.presentQueueFifo.clear();
                    g_mfg.fifoEpoch++;
                    g_mfg.phaseSkipNextGen = false;
                    g_mfg.phaseInvertStreak = 0;
                }
                for (int i = 0; i < EngineState::DIRECT_GEN_OUT_CAP; ++i) {
                    g_mfg.directGenOutRing[i].store(nullptr, std::memory_order_relaxed);
                }
                g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
                g_mfg.directCopyTrackerActive.store(false, std::memory_order_release);
                g_mfg.directHaveRealTarget = false;
                g_mfg.directPrevG0Qpc = 0;
                g_mfg.directG0RingCount = 0;
                g_mfg.directVrrNextQpc = 0;
            }
        }
    }
    if (toRelease || allContextsGone) {
        waitForActiveDispatchesZero(500);
        if (toRelease) releaseContextPsos(*toRelease);
        // Safe to release device-level resources now: AMD's origDestroyContext() has already
        // finished draining both Direct and Async Compute queues before finishDestroyContext() runs!
        if (allContextsGone) {
            releaseDiagInspectorLocked();
            releaseDepthCaptureResources();
            g_mfg.tele.gpuTs.release();
        }
    }
}

struct Pass190PsoSpec {
    const uint8_t* bc;
    size_t len;
    bool usesMultiRootSig;
    const char* tag;
};

static const Pass190PsoSpec& getPass190PsoSpec(bool is8k, EngineState::Pass190PsoId id) {
    static const Pass190PsoSpec kSpecs4k[EngineState::PSO_COUNT] = {
        { k_mfg_pass190_t17,         sizeof(k_mfg_pass190_t17),         false, "t17"        },
        { k_mfg_pass190_t20,         sizeof(k_mfg_pass190_t20),         false, "t20"        },
        { k_mfg_pass190_t25,         sizeof(k_mfg_pass190_t25),         false, "t25"        },
        { k_mfg_pass190_t33,         sizeof(k_mfg_pass190_t33),         false, "t33"        },
        { k_mfg_pass190_t40,         sizeof(k_mfg_pass190_t40),         false, "t40"        },
        { k_mfg_pass190_t50,         sizeof(k_mfg_pass190_t50),         false, "t50"        },
        { k_mfg_pass190_t60,         sizeof(k_mfg_pass190_t60),         false, "t60"        },
        { k_mfg_pass190_t67,         sizeof(k_mfg_pass190_t67),         false, "t67"        },
        { k_mfg_pass190_t75,         sizeof(k_mfg_pass190_t75),         false, "t75"        },
        { k_mfg_pass190_t80,         sizeof(k_mfg_pass190_t80),         false, "t80"        },
        { k_mfg_pass190_t83,         sizeof(k_mfg_pass190_t83),         false, "t83"        },
        { k_mfg_pass190_m3,          sizeof(k_mfg_pass190_m3),          true,  "m3"         },
        { k_mfg_pass190_m4,          sizeof(k_mfg_pass190_m4),          true,  "m4"         },
        { k_mfg_pass190_m5,          sizeof(k_mfg_pass190_m5),          true,  "m5"         },
        { k_mfg_pass190_m6,          sizeof(k_mfg_pass190_m6),          true,  "m6"         },
        { k_mfg_pass190_clean_m3,    sizeof(k_mfg_pass190_clean_m3),    true,  "clean_m3"   },
        { k_mfg_pass190_clean_m4,    sizeof(k_mfg_pass190_clean_m4),    true,  "clean_m4"   },
        { k_mfg_pass190_clean_m5,    sizeof(k_mfg_pass190_clean_m5),    true,  "clean_m5"   },
        { k_mfg_pass190_clean_m6,    sizeof(k_mfg_pass190_clean_m6),    true,  "clean_m6"   },
        { k_mfg_pass190_zm3,         sizeof(k_mfg_pass190_zm3),         true,  "zm3"        },
        { k_mfg_pass190_zm4,         sizeof(k_mfg_pass190_zm4),         true,  "zm4"        },
        { k_mfg_pass190_zm5,         sizeof(k_mfg_pass190_zm5),         true,  "zm5"        },
        { k_mfg_pass190_zm6,         sizeof(k_mfg_pass190_zm6),         true,  "zm6"        },
        { k_mfg_pass190_clean_zm3,   sizeof(k_mfg_pass190_clean_zm3),   true,  "clean_zm3"  },
        { k_mfg_pass190_clean_zm4,   sizeof(k_mfg_pass190_clean_zm4),   true,  "clean_zm4"  },
        { k_mfg_pass190_clean_zm5,   sizeof(k_mfg_pass190_clean_zm5),   true,  "clean_zm5"  },
        { k_mfg_pass190_clean_zm6,   sizeof(k_mfg_pass190_clean_zm6),   true,  "clean_zm6"  },
        { k_mfg_pass190_dm3,         sizeof(k_mfg_pass190_dm3),         true,  "dm3"        },
        { k_mfg_pass190_dm4,         sizeof(k_mfg_pass190_dm4),         true,  "dm4"        },
        { k_mfg_pass190_dm5,         sizeof(k_mfg_pass190_dm5),         true,  "dm5"        },
        { k_mfg_pass190_dm6,         sizeof(k_mfg_pass190_dm6),         true,  "dm6"        },
        { k_mfg_pass190_clean_dm3,   sizeof(k_mfg_pass190_clean_dm3),   true,  "clean_dm3"  },
        { k_mfg_pass190_clean_dm4,   sizeof(k_mfg_pass190_clean_dm4),   true,  "clean_dm4"  },
        { k_mfg_pass190_clean_dm5,   sizeof(k_mfg_pass190_clean_dm5),   true,  "clean_dm5"  },
        { k_mfg_pass190_clean_dm6,   sizeof(k_mfg_pass190_clean_dm6),   true,  "clean_dm6"  },
        { k_mfg_pass190_nohud_post,     sizeof(k_mfg_pass190_nohud_post),     true,  "nohud_post"    },
        { k_mfg_pass190_t50_antighost,  sizeof(k_mfg_pass190_t50_antighost),  false, "t50_antighost" },
    };
    static const Pass190PsoSpec kSpecs8k[EngineState::PSO_COUNT] = {
        { k_mfg_pass190_8k_t17,      sizeof(k_mfg_pass190_8k_t17),      false, "t17"        },
        { k_mfg_pass190_8k_t20,      sizeof(k_mfg_pass190_8k_t20),      false, "t20"        },
        { k_mfg_pass190_8k_t25,      sizeof(k_mfg_pass190_8k_t25),      false, "t25"        },
        { k_mfg_pass190_8k_t33,      sizeof(k_mfg_pass190_8k_t33),      false, "t33"        },
        { k_mfg_pass190_8k_t40,      sizeof(k_mfg_pass190_8k_t40),      false, "t40"        },
        { k_mfg_pass190_8k_t50,      sizeof(k_mfg_pass190_8k_t50),      false, "t50"        },
        { k_mfg_pass190_8k_t60,      sizeof(k_mfg_pass190_8k_t60),      false, "t60"        },
        { k_mfg_pass190_8k_t67,      sizeof(k_mfg_pass190_8k_t67),      false, "t67"        },
        { k_mfg_pass190_8k_t75,      sizeof(k_mfg_pass190_8k_t75),      false, "t75"        },
        { k_mfg_pass190_8k_t80,      sizeof(k_mfg_pass190_8k_t80),      false, "t80"        },
        { k_mfg_pass190_8k_t83,      sizeof(k_mfg_pass190_8k_t83),      false, "t83"        },
        { k_mfg_pass190_8k_m3,       sizeof(k_mfg_pass190_8k_m3),       true,  "m3"         },
        { k_mfg_pass190_8k_m4,       sizeof(k_mfg_pass190_8k_m4),       true,  "m4"         },
        { k_mfg_pass190_8k_m5,       sizeof(k_mfg_pass190_8k_m5),       true,  "m5"         },
        { k_mfg_pass190_8k_m6,       sizeof(k_mfg_pass190_8k_m6),       true,  "m6"         },
        { k_mfg_pass190_8k_clean_m3,  sizeof(k_mfg_pass190_8k_clean_m3),  true,  "clean_m3"   },
        { k_mfg_pass190_8k_clean_m4,  sizeof(k_mfg_pass190_8k_clean_m4),  true,  "clean_m4"   },
        { k_mfg_pass190_8k_clean_m5,  sizeof(k_mfg_pass190_8k_clean_m5),  true,  "clean_m5"   },
        { k_mfg_pass190_8k_clean_m6,  sizeof(k_mfg_pass190_8k_clean_m6),  true,  "clean_m6"   },
        { k_mfg_pass190_8k_zm3,       sizeof(k_mfg_pass190_8k_zm3),       true,  "zm3"        },
        { k_mfg_pass190_8k_zm4,       sizeof(k_mfg_pass190_8k_zm4),       true,  "zm4"        },
        { k_mfg_pass190_8k_zm5,       sizeof(k_mfg_pass190_8k_zm5),       true,  "zm5"        },
        { k_mfg_pass190_8k_zm6,       sizeof(k_mfg_pass190_8k_zm6),       true,  "zm6"        },
        { k_mfg_pass190_8k_clean_zm3, sizeof(k_mfg_pass190_8k_clean_zm3), true,  "clean_zm3"  },
        { k_mfg_pass190_8k_clean_zm4, sizeof(k_mfg_pass190_8k_clean_zm4), true,  "clean_zm4"  },
        { k_mfg_pass190_8k_clean_zm5, sizeof(k_mfg_pass190_8k_clean_zm5), true,  "clean_zm5"  },
        { k_mfg_pass190_8k_clean_zm6, sizeof(k_mfg_pass190_8k_clean_zm6), true,  "clean_zm6"  },
        { k_mfg_pass190_8k_dm3,       sizeof(k_mfg_pass190_8k_dm3),       true,  "dm3"        },
        { k_mfg_pass190_8k_dm4,       sizeof(k_mfg_pass190_8k_dm4),       true,  "dm4"        },
        { k_mfg_pass190_8k_dm5,       sizeof(k_mfg_pass190_8k_dm5),       true,  "dm5"        },
        { k_mfg_pass190_8k_dm6,       sizeof(k_mfg_pass190_8k_dm6),       true,  "dm6"        },
        { k_mfg_pass190_8k_clean_dm3, sizeof(k_mfg_pass190_8k_clean_dm3), true,  "clean_dm3"  },
        { k_mfg_pass190_8k_clean_dm4, sizeof(k_mfg_pass190_8k_clean_dm4), true,  "clean_dm4"  },
        { k_mfg_pass190_8k_clean_dm5, sizeof(k_mfg_pass190_8k_clean_dm5), true,  "clean_dm5"  },
        { k_mfg_pass190_8k_clean_dm6, sizeof(k_mfg_pass190_8k_clean_dm6), true,  "clean_dm6"  },
        { k_mfg_pass190_nohud_post,     sizeof(k_mfg_pass190_nohud_post),     true,  "nohud_post"    },
        { k_mfg_pass190_t50_antighost,  sizeof(k_mfg_pass190_t50_antighost),  false, "t50_antighost" },
    };
    return is8k ? kSpecs8k[id] : kSpecs4k[id];
}

static bool ensureMultiResourcesLocked(EngineState::ContextPsos* cp, bool needGhostMask) {
    if (!cp || !cp->fgDevice) return false;
    ID3D12Device* dev = cp->fgDevice;
    if (!cp->multiRootSig) {
        D3D12_DESCRIPTOR_RANGE uavRange = {};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 8; // u0..u7 (u7 = per-wave ghost-candidate bitmask for nohud_post)
        uavRange.BaseShaderRegister = 0;
        uavRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_DESCRIPTOR_RANGE srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 9; // t1..t7 + t8(depth0) + t9(depth1)
        srvRange.BaseShaderRegister = 1;
        srvRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[5] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable = {1, &uavRange};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &srvRange};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor = {0, 0}; // b0
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[3].Descriptor = {1, 0}; // b1
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[4].Constants = {2, 0, 1}; // b2: bit0=writeHudRaw, bit1=forceNoHudless, bits8..15=mult
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC samp = {};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderRegister = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 5;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &samp;

        ID3DBlob* sig = nullptr;
        ID3DBlob* sigErr = nullptr;
        if (SUCCEEDED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &sigErr)) && sig) {
            dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&cp->multiRootSig));
            sig->Release();
        }
        if (sigErr) sigErr->Release();
    }
    if (cp->multiRootSig && !cp->multiHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 16 * 20; // 16 rotating slices x 20 descriptors (u0..u7 + t1..t9)
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&cp->multiHeap)))) {
            cp->multiDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    if (needGhostMask && cp->multiRootSig && cp->multiHeap && !cp->ghostMaskBuf) {
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 1024ULL * 544ULL * 8ULL; // Up to 8K (960x540 8x8 groups x 2 uints = 4.45 MB)
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.Format = DXGI_FORMAT_UNKNOWN;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&cp->ghostMaskBuf));
    }
    const bool baseOk = (cp->multiRootSig != nullptr && cp->multiHeap != nullptr && cp->multiDescInc > 0);
    if (baseOk) InterlockedExchange(&cp->multiReady, 1);
    if (baseOk && cp->ghostMaskBuf) InterlockedExchange(&cp->ghostMaskReady, 1);
    return baseOk;
}

static bool ensureMultiResources(EngineState::ContextPsos* cp, bool needGhostMask) {
    if (!cp || !cp->fgDevice || !cp->psoCreateMtx) return false;
    // Lock-free fast path so background PSO prewarm NEVER stalls live tryFusedMultiDispatch frames!
    if (InterlockedCompareExchange(&cp->multiReady, 0, 0) != 0 &&
        (!needGhostMask || InterlockedCompareExchange(&cp->ghostMaskReady, 0, 0) != 0)) {
        return true;
    }
    std::lock_guard<std::mutex> lk(*cp->psoCreateMtx);
    return ensureMultiResourcesLocked(cp, needGhostMask);
}

static ID3D12PipelineState* getOrCreatePso(
    EngineState::ContextPsos* cp,
    EngineState::Pass190Set* ps,
    EngineState::Pass190PsoId id)
{
    if (!cp || !ps || id >= EngineState::PSO_COUNT) return nullptr;
    // Lock-free fast path (steady state: zero mutex overhead)
    if (auto* cached = ps->psos[id].load(std::memory_order_acquire)) return cached;
    const uint64_t bit = 1ULL << static_cast<uint32_t>(id);
    if ((ps->failedMask.load(std::memory_order_acquire) & bit) != 0ULL) return nullptr;
    if (!cp->fgDevice || !cp->origCreateComputePSO || !cp->psoCreateMtx || !ps->hasDesc) return nullptr;

    std::lock_guard<std::mutex> lk(*cp->psoCreateMtx);
    if (auto* cached = ps->psos[id].load(std::memory_order_relaxed)) return cached;
    if ((ps->failedMask.load(std::memory_order_relaxed) & bit) != 0ULL) return nullptr;

    const auto& spec = getPass190PsoSpec(ps->is8k, id);
    if (!spec.bc || spec.len == 0) {
        ps->failedMask.fetch_or(bit, std::memory_order_release);
        return nullptr;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC d = ps->stockDesc;
    if (spec.usesMultiRootSig) {
        if (!ensureMultiResourcesLocked(cp, false) || !cp->multiRootSig) {
            ps->failedMask.fetch_or(bit, std::memory_order_release);
            return nullptr;
        }
        d.pRootSignature = cp->multiRootSig;
    }
    d.CS.pShaderBytecode = spec.bc;
    d.CS.BytecodeLength  = spec.len;
    d.CachedPSO.pCachedBlob = nullptr;
    d.CachedPSO.CachedBlobSizeInBytes = 0;

    ID3D12PipelineState* p = nullptr;
    HRESULT hr = cp->origCreateComputePSO(cp->fgDevice, &d, IID_PPV_ARGS(&p));
    if (FAILED(hr) || !p) {
        ps->failedMask.fetch_or(bit, std::memory_order_release);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG ERROR: lazy clone %s pass190_%s failed hr=0x%08lX\n",
                ps->is8k ? "8K" : "4K", spec.tag, hr);
        }
        return nullptr;
    }
    ps->psos[id].store(p, std::memory_order_release);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Lazy-compiled %s pass190_%s (%p)\n",
            ps->is8k ? "8K" : "4K", spec.tag, p);
    }
    return p;
}

static void onPass190Created(
    ID3D12Device* dev,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc,
    ID3D12PipelineState* stockPso,
    HRESULT (STDMETHODCALLTYPE *origCreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**),
    bool is8k = false)
{
    if (!dev || !desc || !stockPso || !origCreateComputePSO) return;
    auto& pending = g_mfg.pendingCreatePsos;
    if (!pending.psoCreateMtx) pending.psoCreateMtx = std::make_unique<std::mutex>();
    auto& dst = is8k ? pending.set8k : pending.set4k;
    releasePass190Set(dst, pending.psoCreateMtx.get());

    dst.psoStock190 = stockPso;
    dst.stockDesc = *desc;
    dst.stockDesc.CS.pShaderBytecode = nullptr;
    dst.stockDesc.CS.BytecodeLength = 0;
    dst.stockDesc.CachedPSO.pCachedBlob = nullptr;
    dst.stockDesc.CachedPSO.CachedBlobSizeInBytes = 0;
    if (dst.stockDesc.pRootSignature) dst.stockDesc.pRootSignature->AddRef();
    dst.is8k = is8k;
    dst.hasDesc = true;

    pending.fgDevice = dev;
    pending.origCreateComputePSO = origCreateComputePSO;
    if (pending.multiDescInc == 0) {
        pending.multiDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (!is8k && (pending.scale.ready || pending.hotSwap.enabled)) {
        registerMlfgPassPso(190, stockPso);
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Registered %s pass190 template (stock=%p, lazy PSO mode: 0 compiled at startup)\n",
            is8k ? "8K" : "4K", stockPso);
    }
}

static DXGI_FORMAT hudFixStripSrgb(DXGI_FORMAT f) {
    if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_TYPELESS) return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_TYPELESS) return DXGI_FORMAT_B8G8R8A8_UNORM;
    if (f == DXGI_FORMAT_R10G10B10A2_TYPELESS)  return DXGI_FORMAT_R10G10B10A2_UNORM;
    if (f == DXGI_FORMAT_R16G16B16A16_TYPELESS) return DXGI_FORMAT_R16G16B16A16_FLOAT;
    return f;
}

static bool hudFixFormatOk(DXGI_FORMAT f) {
    f = hudFixStripSrgb(f);
    return f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R16G16B16A16_FLOAT ||
           f == DXGI_FORMAT_R8G8B8A8_UNORM    || f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_R11G11B10_FLOAT;
}

static bool ensureExtraTextures(ID3D12Device* dev, ID3D12Resource* refOut, int neededLayers) {
    if (!dev || !refOut) return false;
    neededLayers = std::clamp(neededLayers, 1, MAX_EXTRA_FRAMES);
    D3D12_RESOURCE_DESC rd = refOut->GetDesc();
    // Enable UAV on ALL games whose output format supports UAV -> powers fused 1-dispatch pass190_multi (zero CopyResource!)
    const bool needUav = hudFixFormatOk(rd.Format);
    const DXGI_FORMAT wantFmt = needUav ? hudFixStripSrgb(rd.Format) : rd.Format;
    if (g_mfg.extraW != (UINT)rd.Width || g_mfg.extraH != rd.Height ||
        (g_mfg.extraFmt != wantFmt && g_mfg.extraFmt != rd.Format) ||
        (needUav && g_mfg.extraLayersAlloc > 0 && !g_mfg.extraUavCapable)) {
        const bool wasResizing = g_mfg.scResizing.exchange(true, std::memory_order_seq_cst);
        waitForActiveRealPresentsZero(500);
        drainPresentQueueGpu();
        releaseExtraTextures();
        if (!wasResizing) g_mfg.scResizing.store(false, std::memory_order_seq_cst);
    }
    if (g_mfg.extraLayersAlloc >= neededLayers && g_mfg.extraRing[0][neededLayers - 1]) {
        return true;
    }
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC nd = {};
    nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    nd.Width = rd.Width; nd.Height = rd.Height;
    nd.DepthOrArraySize = 1; nd.MipLevels = 1;
    nd.SampleDesc.Count = 1;
    if (g_mfg.extraLayersAlloc == 0) {
        g_mfg.extraUavCapable = needUav;
    }
    nd.Format = g_mfg.extraUavCapable ? hudFixStripSrgb(rd.Format) : rd.Format;
    nd.Flags = g_mfg.extraUavCapable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    g_mfg.extraW = (UINT)rd.Width;
    g_mfg.extraH = rd.Height;
    g_mfg.extraFmt = nd.Format;
    for (int i = g_mfg.extraLayersAlloc; i < neededLayers; i++) {
        for (int s = 0; s < RING_SLOTS; s++) {
            HRESULT hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.extraRing[s][i]));
            if (FAILED(hrc) && nd.Flags != D3D12_RESOURCE_FLAG_NONE) {
                g_mfg.extraUavCapable = false;
                nd.Format = rd.Format;
                nd.Flags = D3D12_RESOURCE_FLAG_NONE;
                g_mfg.extraFmt = nd.Format;
                hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.extraRing[s][i]));
            }
            if (FAILED(hrc)) {
                // Clean up partially allocated layer i without breaking previously allocated layers!
                for (int k = 0; k < s; k++) {
                    if (g_mfg.extraRing[k][i]) { g_mfg.extraRing[k][i]->Release(); g_mfg.extraRing[k][i] = nullptr; }
                }
                return false;
            }
        }
        std::atomic_thread_fence(std::memory_order_release);
        g_mfg.extraLayersAlloc = i + 1;
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Allocated %dx%d ring buffers lazily (%ux%u fmt=%d)\n",
            RING_SLOTS, g_mfg.extraLayersAlloc, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt);
    }
    return true;
}

static bool ensurePresentCmd(ID3D12Resource* bb) {
    if (!g_mfg.presentQueue || !bb) return false;
    if (!g_mfg.presentDev) {
        if (FAILED(g_mfg.presentQueue->GetDevice(IID_PPV_ARGS(&g_mfg.presentDev)))) return false;
    }
    if (!g_mfg.fence) {
        if (FAILED(g_mfg.presentDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.fence)))) return false;
        g_mfg.fenceEv = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    if (!g_mfg.paceFence) {
        if (SUCCEEDED(g_mfg.presentDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.paceFence)))) {
            g_mfg.paceFenceG0Evt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            g_mfg.paceFenceG1Evt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        }
    }
    for (int i = 0; i < CMD_RING_SLOTS; i++) {
        if (!g_mfg.cmdAlloc[i]) {
            if (FAILED(g_mfg.presentDev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_mfg.cmdAlloc[i])))) return false;
        }
        if (!g_mfg.cmdList[i]) {
            if (FAILED(g_mfg.presentDev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_mfg.cmdAlloc[i], nullptr, IID_PPV_ARGS(&g_mfg.cmdList[i])))) return false;
            g_mfg.cmdList[i]->Close();
        }
    }
    return true;
}

// Acquire a non-stalling CommandList from the 32-slot ring (only waits if that 32-subframes-old slot is still busy)
static ID3D12GraphicsCommandList* beginPresentCmd(uint32_t& outSlot) {
    outSlot = (g_mfg.cmdIdx++) % CMD_RING_SLOTS;
    UINT64 needed = g_mfg.cmdFenceVal[outSlot];
    if (needed > 0 && g_mfg.fence->GetCompletedValue() < needed) {
        LARGE_INTEGER w0{}, w1{};
        QueryPerformanceCounter(&w0);
        g_mfg.fence->SetEventOnCompletion(needed, g_mfg.fenceEv);
        WaitForSingleObject(g_mfg.fenceEv, 500);
        QueryPerformanceCounter(&w1);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            double wMs = 1000.0 * double(w1.QuadPart - w0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
            double prev = g_mfg.maxBlitWaitMs.load(std::memory_order_relaxed);
            if (wMs > prev) g_mfg.maxBlitWaitMs.store(wMs, std::memory_order_relaxed);
        }
    }
    g_mfg.cmdAlloc[outSlot]->Reset();
    g_mfg.cmdList[outSlot]->Reset(g_mfg.cmdAlloc[outSlot], nullptr);
    return g_mfg.cmdList[outSlot];
}

// Non-blocking submit on presentQueue (ZERO CPU wait! GPU executes Copy -> Present strictly in-order!)
static void submitPresentCmdAsync(uint32_t slot) {
    g_mfg.cmdList[slot]->Close();
    ID3D12CommandList* lists[] = {g_mfg.cmdList[slot]};
    g_mfg.presentQueue->ExecuteCommandLists(1, lists);
    UINT64 fv = ++g_mfg.fenceVal;
    g_mfg.presentQueue->Signal(g_mfg.fence, fv);
    g_mfg.cmdFenceVal[slot] = fv;
}

// ============================================================================
// HUD-Fix: fused 1-dispatch GPU UI transfer onto G1..G4 (no game callback re-entry!)
// ============================================================================
static const char kHudFixHlsl[] =
    "Texture2D<float4> HudSrc : register(t0);\n"
    "Texture2D<float4> RawSrc : register(t1);\n"
    "RWTexture2D<float4> Dst0 : register(u0);\n"
    "RWTexture2D<float4> Dst1 : register(u1);\n"
    "RWTexture2D<float4> Dst2 : register(u2);\n"
    "RWTexture2D<float4> Dst3 : register(u3);\n"
    "cbuffer C : register(b0) { uint W; uint H; float Thr; uint Cnt; };\n"
    "float3 LoadHud(int2 p) { return HudSrc[clamp(p, int2(0, 0), int2((int)W - 1, (int)H - 1))].rgb; }\n"
    "float3 LoadRaw(int2 p) { return RawSrc[clamp(p, int2(0, 0), int2((int)W - 1, (int)H - 1))].rgb; }\n"
    "float MaxAbs3(float3 v) { float3 a = abs(v); return max(a.r, max(a.g, a.b)); }\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= W || id.y >= H) return;\n"
    "  int2 p = int2(id.xy);\n"
    "  float3 hC = LoadHud(p);\n"
    "  float3 rC = LoadRaw(p);\n"
    "  float dC = MaxAbs3(hC - rC);\n"
    "  float3 h0 = LoadHud(p + int2( 1,  0)), r0 = LoadRaw(p + int2( 1,  0));\n"
    "  float3 h1 = LoadHud(p + int2(-1,  0)), r1 = LoadRaw(p + int2(-1,  0));\n"
    "  float3 h2 = LoadHud(p + int2( 0,  1)), r2 = LoadRaw(p + int2( 0,  1));\n"
    "  float3 h3 = LoadHud(p + int2( 0, -1)), r3 = LoadRaw(p + int2( 0, -1));\n"
    "  uint nStrong = 0u;\n"
    "  if (MaxAbs3(h0 - r0) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h1 - r1) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h2 - r2) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h3 - r3) >= 0.06f) nStrong++;\n"
    "  if (dC > Thr || nStrong >= 3u) {\n"
    "    float3 dH0 = h0 - hC, dR0 = r0 - rC;\n"
    "    float3 dH1 = h1 - hC, dR1 = r1 - rC;\n"
    "    float3 dH2 = h2 - hC, dR2 = r2 - rC;\n"
    "    float3 dH3 = h3 - hC, dR3 = r3 - rC;\n"
    "    float num = dot(dH0, dR0) + dot(dH1, dR1) + dot(dH2, dR2) + dot(dH3, dR3);\n"
    "    float den = dot(dR0, dR0) + dot(dR1, dR1) + dot(dR2, dR2) + dot(dR3, dR3);\n"
    "    float oneMinusA = 0.0f;\n"
    "    if (den > 0.0020f) {\n"
    "      float k = clamp(num / den, 0.0f, 1.0f);\n"
    "      float3 e0 = dH0 - k * dR0, e1 = dH1 - k * dR1, e2 = dH2 - k * dR2, e3 = dH3 - k * dR3;\n"
    "      float res = dot(e0, e0) + dot(e1, e1) + dot(e2, e2) + dot(e3, e3);\n"
    "      float trust = 1.0f - smoothstep(0.0035f, 0.020f, res);\n"
    "      oneMinusA = k * trust;\n"
    "    } else if (dC < 0.18f) {\n"
    "      float3 ratio = saturate((hC + 0.02f) / (rC + 0.02f));\n"
    "      float3 invR  = saturate((1.02f - hC) / (1.02f - rC));\n"
    "      float kEst = (hC.r <= rC.r && hC.g <= rC.g && hC.b <= rC.b)\n"
    "                 ? min(ratio.r, min(ratio.g, ratio.b))\n"
    "                 : ((hC.r >= rC.r && hC.g >= rC.g && hC.b >= rC.b)\n"
    "                    ? min(invR.r, min(invR.g, invR.b)) : 0.0f);\n"
    "      oneMinusA = kEst * (1.0f - smoothstep(0.08f, 0.18f, dC));\n"
    "    }\n"
    "    if (oneMinusA < 0.02f) {\n"
    "      float4 c = float4(hC, 1.0f);\n"
    "      Dst0[id.xy] = c;\n"
    "      if (Cnt > 1u) Dst1[id.xy] = c;\n"
    "      if (Cnt > 2u) Dst2[id.xy] = c;\n"
    "      if (Cnt > 3u) Dst3[id.xy] = c;\n"
    "    } else {\n"
    "      Dst0[id.xy] = float4(saturate(hC + oneMinusA * (Dst0[id.xy].rgb - rC)), 1.0f);\n"
    "      if (Cnt > 1u) Dst1[id.xy] = float4(saturate(hC + oneMinusA * (Dst1[id.xy].rgb - rC)), 1.0f);\n"
    "      if (Cnt > 2u) Dst2[id.xy] = float4(saturate(hC + oneMinusA * (Dst2[id.xy].rgb - rC)), 1.0f);\n"
    "      if (Cnt > 3u) Dst3[id.xy] = float4(saturate(hC + oneMinusA * (Dst3[id.xy].rgb - rC)), 1.0f);\n"
    "    }\n"
    "  }\n"
    "}\n";

static void hudFixDisable(const char* why) {
    g_mfg.hudFixFailed = true;
    if (g_mfg.log) g_mfg.log("[RDNA-MLFG] HUD-FIX: disabled (%s)\n", why);
}

static bool ensureHudFixPipeline(ID3D12Device* dev) {
    if (g_mfg.hudFixFailed || !dev) return false;
    if (g_mfg.hudPso && g_mfg.hudRootSig && g_mfg.hudHeap && g_mfg.hudDev == dev) return true;
    if (g_mfg.hudPso)     { g_mfg.hudPso->Release();     g_mfg.hudPso = nullptr; }
    if (g_mfg.hudRootSig) { g_mfg.hudRootSig->Release(); g_mfg.hudRootSig = nullptr; }
    if (g_mfg.hudHeap)    { g_mfg.hudHeap->Release();    g_mfg.hudHeap = nullptr; }
    g_mfg.hudDescLayers = 0;

    using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
    auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
    if (!pCompile) { hudFixDisable("d3dcompiler_47.dll not found"); return false; }

    LARGE_INTEGER c0{}, c1{};
    QueryPerformanceCounter(&c0);
    ID3DBlob* cs = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = pCompile(kHudFixHlsl, sizeof(kHudFixHlsl) - 1, "noexcuse_hudfix", nullptr, nullptr,
                          "main", "cs_5_0", (1u << 15), 0, &cs, &err);
    QueryPerformanceCounter(&c1);
    if (FAILED(hr) || !cs) {
        if (g_mfg.log && err) g_mfg.log("[RDNA-MLFG] HUD-FIX: shader compile error: %s\n", (const char*)err->GetBufferPointer());
        if (err) err->Release();
        if (cs) cs->Release();
        hudFixDisable("shader compile failed");
        return false;
    }
    if (err) err->Release();

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = MAX_EXTRA_FRAMES;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = 2;
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 4};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2, ranges};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd = {};
    rsd.NumParameters = 2;
    rsd.pParameters = params;
    ID3DBlob* sig = nullptr;
    ID3DBlob* sigErr = nullptr;
    hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &sigErr);
    if (sigErr) sigErr->Release();
    if (FAILED(hr) || !sig) { cs->Release(); hudFixDisable("root signature serialize failed"); return false; }
    hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.hudRootSig));
    sig->Release();
    if (FAILED(hr)) { cs->Release(); hudFixDisable("CreateRootSignature failed"); return false; }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = g_mfg.hudRootSig;
    pd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.hudPso));
    cs->Release();
    if (FAILED(hr)) { hudFixDisable("CreateComputePipelineState failed"); return false; }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = RING_SLOTS * (2 + MAX_EXTRA_FRAMES);
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_mfg.hudHeap)))) { hudFixDisable("CreateDescriptorHeap failed"); return false; }
    g_mfg.hudDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_mfg.hudDev = dev;
    if (g_mfg.log && g_mfg.qpcFreq.QuadPart > 0) {
        g_mfg.log("[RDNA-MLFG] HUD-FIX: fused 1-dispatch pipeline ready (cs_5_0 compiled in %.1f ms)\n",
            1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart));
    }
    return true;
}

static bool ensureHudRawTextures(ID3D12Device* dev) {
    if (!dev || !g_mfg.extraUavCapable || g_mfg.extraW == 0) return false;
    if (g_mfg.g0RawRing[RING_SLOTS - 1]) return true;
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC nd = {};
    nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    nd.Width = g_mfg.extraW; nd.Height = g_mfg.extraH;
    nd.DepthOrArraySize = 1; nd.MipLevels = 1;
    nd.Format = hudFixStripSrgb(g_mfg.extraFmt); nd.SampleDesc.Count = 1;
    nd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    bool uavOk = true;
    for (int s = 0; s < RING_SLOTS; s++) {
        if (g_mfg.g0RawRing[s]) continue;
        HRESULT hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.g0RawRing[s]));
        if (FAILED(hrc) && nd.Flags != D3D12_RESOURCE_FLAG_NONE) {
            uavOk = false;
            nd.Format = g_mfg.extraFmt;
            nd.Flags = D3D12_RESOURCE_FLAG_NONE;
            hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.g0RawRing[s]));
        }
        if (FAILED(hrc)) {
            return false;
        }
        g_mfg.g0RawFilled[s].store(false, std::memory_order_release);
    }
    g_mfg.hudRawUavCapable = uavOk;
    return true;
}

static bool hudFixWanted() {
    return g_mfg.hudFixEnabled && !g_mfg.hudFixFailed && g_mfg.extraUavCapable &&
           (g_mfg.hasPresentCb.load(std::memory_order_acquire) || g_mfg.larpPostHudActive);
}

static bool submitHudFix(
    ID3D12Resource* bb0,
    int slot,
    int cnt,
    ID3D12GraphicsCommandList* extCl = nullptr,
    bool callerHoldsPresentMtx = false,
    void (*drainExtQueueFn)(void*) = nullptr,
    void* drainExtQueueCtx = nullptr)
{
    if (!bb0 || slot < 0 || slot >= RING_SLOTS || cnt <= 0 || cnt > MAX_EXTRA_FRAMES) return false;
    if (!hudFixWanted() || !g_mfg.g0RawRing[slot] || !g_mfg.g0RawFilled[slot].load(std::memory_order_acquire)) return false;
    for (int e = 0; e < cnt; ++e) if (!g_mfg.extraRing[slot][e]) return false;
    ID3D12Device* dev = g_mfg.presentDev;
    if (!ensureHudFixPipeline(dev)) return false;

    D3D12_RESOURCE_DESC bd = bb0->GetDesc();
    if ((UINT)bd.Width != g_mfg.extraW || bd.Height != g_mfg.extraH || hudFixStripSrgb(bd.Format) != hudFixStripSrgb(g_mfg.extraFmt)) {
        if (!g_mfg.hudFixLogged && g_mfg.log) {
            g_mfg.hudFixLogged = true;
            g_mfg.log("[RDNA-MLFG] HUD-FIX: skipped (backbuffer %llux%u fmt=%d != FG output %ux%u fmt=%d)\n",
                (unsigned long long)bd.Width, bd.Height, (int)bd.Format, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt);
        }
        return false;
    }
    const DXGI_FORMAT uavFmt = hudFixStripSrgb(g_mfg.extraFmt);
    if (!g_mfg.hudTex) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC nd = {};
        nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        nd.Width = g_mfg.extraW; nd.Height = g_mfg.extraH;
        nd.DepthOrArraySize = 1; nd.MipLevels = 1;
        nd.Format = uavFmt; nd.SampleDesc.Count = 1;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.hudTex)))) {
            hudFixDisable("hudTex allocation failed");
            return false;
        }
        g_mfg.hudDescLayers = 0;
    }
    constexpr int STRIDE = 2 + MAX_EXTRA_FRAMES;
    const int curLayers = g_mfg.extraLayersAlloc;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_mfg.hudDescLayers != curLayers) {
        if (drainExtQueueFn) {
            drainExtQueueFn(drainExtQueueCtx);
        }
        if (callerHoldsPresentMtx) {
            drainPresentQueueGpu();
        } else {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            drainPresentQueueGpu();
        }
        D3D12_CPU_DESCRIPTOR_HANDLE base = g_mfg.hudHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = uavFmt;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
        uv.Format = uavFmt;
        uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int s = 0; s < RING_SLOTS; s++) {
            if (!g_mfg.g0RawRing[s] || !g_mfg.extraRing[s][0]) continue;
            SIZE_T idx = (SIZE_T)(s * STRIDE);
            D3D12_CPU_DESCRIPTOR_HANDLE h0 = {base.ptr + idx * g_mfg.hudDescInc};
            dev->CreateShaderResourceView(g_mfg.hudTex, &sv, h0);
            dev->CreateShaderResourceView(g_mfg.g0RawRing[s], &sv, {h0.ptr + g_mfg.hudDescInc});
            for (int e = 0; e < MAX_EXTRA_FRAMES; e++) {
                ID3D12Resource* target = (e < curLayers && g_mfg.extraRing[s][e])
                    ? g_mfg.extraRing[s][e] : g_mfg.extraRing[s][0];
                dev->CreateUnorderedAccessView(target, nullptr, &uv, {h0.ptr + (SIZE_T)(2 + e) * g_mfg.hudDescInc});
            }
        }
        g_mfg.hudDescLayers = curLayers;
    }

    uint32_t cmdSlot = 0;
    ID3D12GraphicsCommandList* cl = extCl ? extCl : beginPresentCmd(cmdSlot);
    ID3D12Resource* raw = g_mfg.g0RawRing[slot];
    const D3D12_RESOURCE_STATES bbRest = extCl ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_PRESENT;

    D3D12_RESOURCE_BARRIER b1[2] = {};
    b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[0].Transition = {bb0, 0, bbRest, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[1].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b1);
    cl->CopyResource(g_mfg.hudTex, bb0);

    D3D12_RESOURCE_BARRIER b2[3 + MAX_EXTRA_FRAMES] = {};
    UINT n2 = 0;
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {bb0, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, bbRest};
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {raw, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    for (int e = 0; e < cnt; ++e) {
        b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[n2++].Transition = {g_mfg.extraRing[slot][e], 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    cl->ResourceBarrier(n2, b2);

    ID3D12DescriptorHeap* heaps[] = {g_mfg.hudHeap};
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(g_mfg.hudRootSig);
    cl->SetPipelineState(g_mfg.hudPso);
    const float thr = (uavFmt == DXGI_FORMAT_R10G10B10A2_UNORM) ? (2.5f / 1023.0f)
                    : (uavFmt == DXGI_FORMAT_R8G8B8A8_UNORM || uavFmt == DXGI_FORMAT_B8G8R8A8_UNORM) ? (1.5f / 255.0f)
                    : 0.004f;
    uint32_t thrBits = 0;
    memcpy(&thrBits, &thr, sizeof(thrBits));
    const uint32_t consts[4] = {g_mfg.extraW, g_mfg.extraH, thrBits, (uint32_t)cnt};
    cl->SetComputeRoot32BitConstants(0, 4, consts, 0);
    const D3D12_GPU_DESCRIPTOR_HANDLE gbase = g_mfg.hudHeap->GetGPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gh = {gbase.ptr + (UINT64)(slot * STRIDE) * g_mfg.hudDescInc};
    cl->SetComputeRootDescriptorTable(1, gh);
    cl->Dispatch((g_mfg.extraW + 7u) / 8u, (g_mfg.extraH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER b3[2 + MAX_EXTRA_FRAMES] = {};
    UINT n3 = 0;
    b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b3[n3++].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
    b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b3[n3++].Transition = {raw, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
    for (int e = 0; e < cnt; ++e) {
        b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b3[n3++].Transition = {g_mfg.extraRing[slot][e], 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
    }
    cl->ResourceBarrier(n3, b3);
    if (!extCl) submitPresentCmdAsync(cmdSlot);

    if (!g_mfg.hudFixLogged && g_mfg.log) {
        g_mfg.hudFixLogged = true;
        g_mfg.log("[RDNA-MLFG] HUD-FIX: ACTIVE (1-dispatch G0 UI -> %d extra frame(s), %ux%u fmt=%d thr=%.4f%s)\n",
            cnt, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt, thr, extCl ? ", AsyncCompute" : "");
    }
    return true;
}


static HANDLE getThreadHiResTimer() {
    using PfnCreateWaitableTimerExW = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
    static std::atomic<bool> sLoaded{false};
    static PfnCreateWaitableTimerExW sCreateTimerEx = nullptr;
    if (!sLoaded.load(std::memory_order_acquire)) {
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if (k32) {
            sCreateTimerEx = (PfnCreateWaitableTimerExW)GetProcAddress(k32, "CreateWaitableTimerExW");
        }
        sLoaded.store(true, std::memory_order_release);
    }
    struct TlsTimer {
        HANDLE h = nullptr;
        bool   tried = false;
        ~TlsTimer() { if (h) { CloseHandle(h); h = nullptr; } }
    };
    static thread_local TlsTimer tls;
    if (!tls.tried) {
        tls.tried = true;
        if (sCreateTimerEx) {
            // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002 (Win10 1803+ / Win11)
            tls.h = sCreateTimerEx(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS);
        }
    }
    return tls.h;
}

static void hybridWaitUntil(
    int64_t targetQpc,
    double maxWaitMs,
    ID3D12Fence* watchFence = nullptr,
    UINT64 watchVal = 0,
    HANDLE watchEvt = nullptr,
    int64_t* outFenceDoneQpc = nullptr)
{
    if (outFenceDoneQpc) *outFenceDoneQpc = 0;
    if (g_mfg.qpcFreq.QuadPart <= 0 || maxWaitMs <= 0.1) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    int64_t maxTicks = (int64_t)(maxWaitMs * (double)g_mfg.qpcFreq.QuadPart / 1000.0);
    if (targetQpc > now.QuadPart + maxTicks) targetQpc = now.QuadPart + maxTicks;

    bool watchArmed = false;
    auto checkWatch = [&]() {
        if (!watchFence || !outFenceDoneQpc || *outFenceDoneQpc != 0) return;
        if (watchFence->GetCompletedValue() >= watchVal) {
            LARGE_INTEGER fq{};
            QueryPerformanceCounter(&fq);
            *outFenceDoneQpc = fq.QuadPart;
            watchFence = nullptr;
            watchArmed = false;
        }
    };
    checkWatch();
    if (watchFence && watchEvt && outFenceDoneQpc && *outFenceDoneQpc == 0) {
        ResetEvent(watchEvt);
        if (SUCCEEDED(watchFence->SetEventOnCompletion(watchVal, watchEvt))) {
            watchArmed = true;
        }
    }

    HANDLE hTimer = getThreadHiResTimer();
    const int64_t spinMargin = hTimer
        ? ((g_mfg.qpcFreq.QuadPart * 65LL) / 100000LL)  // 0.65 ms spin margin with hi-res kernel timer
        : ((g_mfg.qpcFreq.QuadPart * 16LL) / 10000LL);  // 1.60 ms fallback spin margin for Sleep()

    while (now.QuadPart < targetQpc) {
        if (g_mfg.scShuttingDown.load(std::memory_order_relaxed) ||
            g_mfg.scResizing.load(std::memory_order_relaxed)) {
            return;
        }
        checkWatch();
        int64_t rem = targetQpc - now.QuadPart;
        if (rem > spinMargin) {
            if (hTimer) {
                int64_t wait100ns = (int64_t)((double)(rem - spinMargin) * (10000000.0 / (double)g_mfg.qpcFreq.QuadPart));
                if (wait100ns >= 2500LL) {
                    if (wait100ns > 200000LL) wait100ns = 200000LL; // 20 ms chunk cap for responsive resize/shutdown
                    LARGE_INTEGER due{};
                    due.QuadPart = -wait100ns;
                    if (SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)) {
                        if (watchArmed && watchEvt) {
                            HANDLE hs[2] = { hTimer, watchEvt };
                            DWORD wr = WaitForMultipleObjects(2, hs, FALSE, 30);
                            if (wr == WAIT_OBJECT_0 + 1) {
                                checkWatch();
                            }
                        } else {
                            WaitForSingleObject(hTimer, 30);
                        }
                    } else {
                        SwitchToThread();
                    }
                } else {
                    SwitchToThread();
                }
            } else {
                DWORD ms = (DWORD)(((rem - spinMargin) * 1000LL) / g_mfg.qpcFreq.QuadPart);
                if (ms >= 1) Sleep(std::min<DWORD>(ms, 20u));
                else SwitchToThread();
            }
        } else {
            YieldProcessor();
        }
        QueryPerformanceCounter(&now);
    }
    checkWatch();
}

static void recordCopy(ID3D12GraphicsCommandList* cl, ID3D12Resource* dst, ID3D12Resource* src) {
    if (!g_mfg.cachedBbValid) {
        D3D12_RESOURCE_DESC dd = dst->GetDesc();
        g_mfg.cachedBbW = (UINT)dd.Width;
        g_mfg.cachedBbH = dd.Height;
        g_mfg.cachedBbFmt = dd.Format;
        g_mfg.cachedBbValid = true;
    }
    UINT sw = g_mfg.extraW;
    UINT sh = g_mfg.extraH;
    DXGI_FORMAT sfmt = g_mfg.extraFmt;
    if (sw == 0 || sh == 0 || sfmt == DXGI_FORMAT_UNKNOWN) {
        D3D12_RESOURCE_DESC sd = src->GetDesc();
        sw = (UINT)sd.Width;
        sh = sd.Height;
        sfmt = sd.Format;
    }
    if (sw == g_mfg.cachedBbW && sh == g_mfg.cachedBbH && hudFixStripSrgb(sfmt) == hudFixStripSrgb(g_mfg.cachedBbFmt)) {
        cl->CopyResource(dst, src);
    } else if (hudFixStripSrgb(sfmt) == hudFixStripSrgb(g_mfg.cachedBbFmt)) {
        UINT cw = std::min(sw, g_mfg.cachedBbW);
        UINT ch = std::min(sh, g_mfg.cachedBbH);
        D3D12_TEXTURE_COPY_LOCATION dLoc = {dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}; dLoc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION sLoc = {src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}; sLoc.SubresourceIndex = 0;
        D3D12_BOX box = {0, 0, 0, cw, ch, 1};
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, &box);
    }
}

// Fused non-blocking GPU submission: optionally copies srcTex->bb and/or draws overlay!
static void submitSubFrameBlitAsync(
    ID3D12Resource* bb,
    ID3D12Resource* srcTex,
    D3D12_RESOURCE_STATES srcRestState,
    bool drawOverlay,
    bool fgActive)
{
    uint32_t slot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(slot);

    const bool willDrawOverlay = drawOverlay && !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();
    if (srcTex) {
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[0].Transition = {srcTex, 0, srcRestState, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        cl->ResourceBarrier(2, b1);

        recordCopy(cl, bb, srcTex);

        if (willDrawOverlay) {
            // Keep bb in COPY_DEST and let drawOntoBackBuffer transition directly COPY_DEST -> COPY_SOURCE
            // (eliminates a redundant PRESENT barrier + flush on every extra sub-frame G1..G4!).
            D3D12_RESOURCE_BARRIER bSrc{};
            bSrc.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bSrc.Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, srcRestState};
            cl->ResourceBarrier(1, &bSrc);
        } else {
            D3D12_RESOURCE_BARRIER b2[2] = {};
            b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b2[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, srcRestState};
            b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b2[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
            cl->ResourceBarrier(2, b2);
        }
    }

    if (willDrawOverlay) {
        OverlaySettings snap{};
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); snap = g_mfg.uiCfg; }
        g_mfg.overlay.drawOntoBackBuffer(
            g_mfg.presentDev, cl, bb,
            snap,
            g_mfg.multiplier.load(std::memory_order_acquire),
            g_mfg.cachedMonitorHz.load(std::memory_order_relaxed),
            fgActive,
            g_mfg.liveBaseFps.load(std::memory_order_relaxed),
            g_mfg.liveOutFps.load(std::memory_order_relaxed),
            g_mfg.liveBaseMs.load(std::memory_order_relaxed),
            g_mfg.liveOutMs.load(std::memory_order_relaxed),
            g_mfg.liveJitterMs.load(std::memory_order_relaxed),
            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
            g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
            g_mfg.tele.benchRecording.load(std::memory_order_relaxed),
            g_mfg.tele.getBenchElapsedSec(),
            g_mfg.backendArchGen.load(std::memory_order_relaxed),
            g_mfg.tele.telemetryEnabled.load(std::memory_order_relaxed),
            g_mfg.tele.collectLogState.load(std::memory_order_relaxed),
            g_mfg.activeRdna2Int8.load(std::memory_order_relaxed),
            g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed),
            g_mfg.lastKnownTransferFunc.load(std::memory_order_relaxed),
            g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed),
            srcTex ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_PRESENT);
    }

    submitPresentCmdAsync(slot);
}

// ============================================================================
// CommandList hooks active ONLY during ffxDispatch(0x00020003) when Mult >= 3!
// ============================================================================
static void copyOutToExtra(ID3D12GraphicsCommandList* cl, ID3D12Resource* dst) {
    // UNORDERED_ACCESS -> COPY_SOURCE transition already flushes prior UAV writes; separate UAV barrier is redundant
    D3D12_RESOURCE_BARRIER b[2] = {};
    b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[0].Transition = {g_mfg.curDispatchOut, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b);
    cl->CopyResource(dst, g_mfg.curDispatchOut);
    D3D12_RESOURCE_BARRIER b2[2] = {};
    b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[0].Transition = {g_mfg.curDispatchOut, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
    cl->ResourceBarrier(2, b2);
}

static void STDMETHODCALLTYPE hook_MfgSetPSO(ID3D12GraphicsCommandList* cl, ID3D12PipelineState* pso) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        g_mfg.curClPso = pso;
        const auto* cp = g_mfg.activeDispatchCtx;
        if (cp) {
            const int pid = findMlfgPassId(cp->scale, pso);
            g_mfg.curClPassId = pid;
            if (pid >= 0 && pid <= 190) {
                if (cp->hotSwap.enabled && cp->hotSwap.activeShaderSet != cp->hotSwap.initShaderSet) {
                    ID3D12PipelineState* alt = cp->hotSwap.setPsos[cp->hotSwap.activeShaderSet][pid];
                    if (alt) pso = alt;
                }
                if (activeScaleSlot(cp->scale) != nullptr) {
                    if (pid == 0   && cp->hotSwap.psoPass0Scaled)   pso = cp->hotSwap.psoPass0Scaled;
                    else if (pid == 152 && cp->hotSwap.psoPass152Scaled) pso = cp->hotSwap.psoPass152Scaled;
                    else if (pid == 190 && cp->hotSwap.psoPass190Scaled) pso = cp->hotSwap.psoPass190Scaled;
                }
            }
        } else {
            g_mfg.curClPassId = -1;
        }
    }
    auto psoFn = g_mfg.origSetPSO.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                psoFn = g_mfg.clVtOverrides[i].origSetPSO.load(std::memory_order_acquire);
                break;
            }
        }
    }
    psoFn(cl, pso);
}

static EngineState::PfnDevCopySimple resolveDevCopySimple(ID3D12Device* dev) {
    auto fn = g_mfg.origDevCopySimple.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.devCopyOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0 && dev) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)dev;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.devCopyOverrides[i].vt == vt) {
                return g_mfg.devCopyOverrides[i].orig.load(std::memory_order_acquire);
            }
        }
    }
    return fn;
}

static void STDMETHODCALLTYPE hook_MfgCopyDescSimple(
    ID3D12Device* dev, UINT num,
    D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src,
    D3D12_DESCRIPTOR_HEAP_TYPE heapType)
{
    if (heapType == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
        g_mfg.curDispatchCl.load(std::memory_order_acquire) != nullptr &&
        GetCurrentThreadId() == g_mfg.curDispatchTid.load(std::memory_order_relaxed))
    {
        uint32_t w = (g_mfg.recentCopyHead++) & (EngineState::RECENT_COPY_CAP - 1u);
        g_mfg.recentCopies[w] = { dst.ptr, src.ptr, num };
    }
    auto origFn = resolveDevCopySimple(dev);
    origFn(dev, num, dst, src, heapType);
}

static bool ensureDevCopyHookedLocked(ID3D12Device* dev) {
    if (!dev) return false;
    void** dvt = *(void***)dev;
    if (!dvt) return false;
    auto curFn = (EngineState::PfnDevCopySimple)dvt[24];
    if (curFn == &hook_MfgCopyDescSimple) return true;
    if (!curFn) return false;

    auto primFn = g_mfg.origDevCopySimple.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.devCopyOverrideCount.load(std::memory_order_relaxed);
    if (!primFn) {
        g_mfg.origDevCopySimple.store(curFn, std::memory_order_release);
    } else if (curFn != primFn) {
        int found = -1;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.devCopyOverrides[i].vt == dvt) {
                g_mfg.devCopyOverrides[i].orig.store(curFn, std::memory_order_release);
                found = i;
                break;
            }
        }
        if (found < 0) {
            if (ovCnt >= EngineState::MAX_DEV_COPY_OVERRIDES) return false;
            g_mfg.devCopyOverrides[ovCnt].vt = dvt;
            g_mfg.devCopyOverrides[ovCnt].orig.store(curFn, std::memory_order_release);
            g_mfg.devCopyOverrideCount.store(ovCnt + 1, std::memory_order_release);
        }
    }
    DWORD oldP = 0;
    if (!VirtualProtect(&dvt[24], sizeof(void*), PAGE_READWRITE, &oldP)) return false;
    InterlockedExchangePointer(&dvt[24], (void*)&hook_MfgCopyDescSimple);
    if (oldP != PAGE_READWRITE) VirtualProtect(&dvt[24], sizeof(void*), oldP, &oldP);
    return true;
}

static void STDMETHODCALLTYPE hook_MfgSetHeaps(ID3D12GraphicsCommandList* cl, UINT numHeaps, ID3D12DescriptorHeap* const* heaps) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire) && heaps && numHeaps > 0) {
        const UINT cnt = std::min<UINT>(numHeaps, 2u);
        g_mfg.curAmdHeapCount = cnt;
        for (UINT i = 0; i < cnt; ++i) {
            g_mfg.curAmdHeaps[i] = heaps[i];
            if (heaps[i] && heaps[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
                g_mfg.curAmdHeapCpu = heaps[i]->GetCPUDescriptorHandleForHeapStart().ptr;
                g_mfg.curAmdHeapGpu = heaps[i]->GetGPUDescriptorHandleForHeapStart().ptr;
            }
        }
    }
    auto fn = g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetHeaps.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(cl, numHeaps, heaps);
}

static void STDMETHODCALLTYPE hook_MfgSetRootSig(ID3D12GraphicsCommandList* cl, ID3D12RootSignature* rs) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        g_mfg.curAmdRootSig = rs;
    }
    auto fn = g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetRootSig.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(cl, rs);
}

static void STDMETHODCALLTYPE hook_MfgSetRootTbl(ID3D12GraphicsCommandList* cl, UINT slot, D3D12_GPU_DESCRIPTOR_HANDLE gh) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire) && slot < 4u) {
        g_mfg.curAmdRootTbl[slot] = gh.ptr;
    }
    auto fn = g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetRootTbl.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(cl, slot, gh);
}

static void STDMETHODCALLTYPE hook_MfgSetCBV(ID3D12GraphicsCommandList* cl, UINT slot, D3D12_GPU_VIRTUAL_ADDRESS addr) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        const auto* cp = g_mfg.activeDispatchCtx;
        const auto* sl = cp ? activeScaleSlot(cp->scale) : nullptr;
        const int pid = g_mfg.curClPassId;
        if (sl && sl->cbGpuAddr != 0 && pid >= 0) {
            // pass0, pass152, pass190 bind b0 at slot=2 and b1 (CsTensorSizes) at slot=3;
            // all other 188 passes bind ONLY b1 (CsTensorSizes) at slot=1 or slot=2.
            const bool isTensorSizes = (pid == 0 || pid == 152 || pid == 190) ? (slot == 3u) : (slot == 1u || slot == 2u);
            if (isTensorSizes) {
                addr = sl->cbGpuAddr;
            }
        }
        if (slot < 4u) {
            g_mfg.curAmdCbv[slot] = addr;
        }
    }
    auto cbvFn = g_mfg.origSetCBV.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                cbvFn = g_mfg.clVtOverrides[i].origSetCBV.load(std::memory_order_acquire);
                break;
            }
        }
    }
    cbvFn(cl, slot, addr);
}

static const char kDiagInspHlsl[] =
    "cbuffer B0 : register(b0) {\n"
    "  uint2 renderSize; uint2 displaySize;\n"
    "  int reset; uint tf; int hudAtt; int flags;\n"
    "  float2 minMaxLum; float2 rectMin; float2 rectMax; uint2 pad1;\n"
    "};\n"
    "Texture2D<float4> t1_rgb0 : register(t1);\n"
    "Texture2D<float4> t2_rgb1 : register(t2);\n"
    "Texture2D<float2> t3_f0   : register(t3);\n"
    "Texture2D<float2> t4_f1   : register(t4);\n"
    "Texture2D<uint2>  t5_s0   : register(t5);\n"
    "Texture2D<uint2>  t6_s1   : register(t6);\n"
    "Texture2D<float4> t7_ui   : register(t7);\n"
    "RWByteAddressBuffer Out   : register(u0);\n"
    "float3 s2l(float3 c) { float3 x = max(c, 0.0f); return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f); }\n"
    "float hudA(float3 a, float3 b) {\n"
    "  float3 d = abs(a - b); if (max(d.r, max(d.g, d.b)) <= 0.002f) return 0.0f;\n"
    "  float3 la = (tf == 0u) ? s2l(a) : a; float3 lb = (tf == 0u) ? s2l(b) : b;\n"
    "  float3 mx = max(la, lb); float3 mn = min(la, lb);\n"
    "  float3 rt = float3(mx.r!=0?mn.r/mx.r:0, mx.g!=0?mn.g/mx.g:0, mx.b!=0?mn.b/mx.b:0);\n"
    "  float3 rel = saturate((1.0f - rt) * 10.0f);\n"
    "  return max(rel.r, max(rel.g, rel.b));\n"
    "}\n"
    "[numthreads(1,1,1)]\n"
    "void main() {\n"
    "  uint W, H, fW, fH;\n"
    "  t1_rgb0.GetDimensions(W, H);\n"
    "  t3_f0.GetDimensions(fW, fH);\n"
    "  int2 c = int2(W / 2u, H / 2u);\n"
    "  float3 c0 = t1_rgb0.Load(int3(c, 0)).rgb;\n"
    "  float3 c1 = t2_rgb1.Load(int3(c, 0)).rgb;\n"
    "  float3 ui = t7_ui.Load(int3(c, 0)).rgb;\n"
    "  float2 f0 = t3_f0.Load(int3(int2(fW / 2u, fH / 2u), 0)).xy;\n"
    "  float2 f1 = t4_f1.Load(int3(int2(fW / 2u, fH / 2u), 0)).xy;\n"
    "  float aC = hudA(c1, ui);\n"
    "  uint hiCnt = 0u;\n"
    "  uint midCnt = 0u;\n"
    "  uint staleSameCnt = 0u;\n"
    "  uint badValCnt = 0u;\n"
    "  uint rgb1Lit = 0u;\n"
    "  uint rgb1Any = 0u;\n"
    "  uint uiLit = 0u;\n"
    "  float sumDiff = 0.0f;\n"
    "  float maxF = 0.0f;\n"
    "  [loop] for (uint gy = 1u; gy <= 5u; ++gy) {\n"
    "    [loop] for (uint gx = 1u; gx <= 5u; ++gx) {\n"
    "      int2 p = int2((W * gx) / 6u, (H * gy) / 6u);\n"
    "      float3 p0 = t1_rgb0.Load(int3(p, 0)).rgb;\n"
    "      float3 p1 = t2_rgb1.Load(int3(p, 0)).rgb;\n"
    "      float3 pu = t7_ui.Load(int3(p, 0)).rgb;\n"
    "      if (!isfinite(p1.r) || !isfinite(p1.g) || !isfinite(p1.b)) badValCnt++;\n"
    "      float3 d01 = abs(p1 - p0);\n"
    "      if (max(d01.r, max(d01.g, d01.b)) < 0.002f) staleSameCnt++;\n"
    "      float3 d1u = abs(p1 - pu);\n"
    "      sumDiff += max(d1u.r, max(d1u.g, d1u.b));\n"
    "      float m1 = max(p1.r, max(p1.g, p1.b));\n"
    "      if (m1 > 0.004f)  rgb1Lit++;\n"
    "      if (m1 > 0.0002f) rgb1Any++;\n"
    "      if (max(pu.r, max(pu.g, pu.b)) > 0.015f) uiLit++;\n"
    "      float a = hudA(p1, pu);\n"
    "      if (a >= 0.999f) hiCnt++;\n"
    "      if (a >= 0.350f) midCnt++;\n"
    "      int2 fp = int2((fW * gx) / 6u, (fH * gy) / 6u);\n"
    "      float2 fv = t3_f0.Load(int3(fp, 0)).xy;\n"
    "      uint sW, sH; t5_s0.GetDimensions(sW, sH);\n"
    "      int2 sp = int2((sW * gx) / 6u, (sH * gy) / 6u);\n"
    "      uint2 rs = t5_s0.Load(int3(sp, 0));\n"
    "      float2 sv = (rs.x != 2080340991u && rs.y >= 1u) ? float2(f16tof32(rs.x & 0xFFFFu), f16tof32(rs.x >> 16u)) : float2(0.0f, 0.0f);\n"
    "      if (!isfinite(sv.x) || !isfinite(sv.y) || abs(sv.x) > 4.0f || abs(sv.y) > 4.0f) sv = float2(0.0f, 0.0f);\n"
    "      maxF = max(maxF, max(length(fv), length(sv)));\n"
    "    }\n"
    "  }\n"
    "  Out.Store4(0,  uint4(renderSize.x, renderSize.y, displaySize.x, displaySize.y));\n"
    "  Out.Store4(16, uint4((uint)reset, tf, (uint)hudAtt, (uint)flags));\n"
    "  Out.Store4(32, asuint(float4(rectMin.x, rectMin.y, rectMax.x, rectMax.y)));\n"
    "  Out.Store4(48, uint4(W, H, hiCnt | (uiLit << 8u) | (rgb1Lit << 16u) | (rgb1Any << 24u), asuint(aC)));\n"
    "  Out.Store4(64, asuint(float4(c0.r, c0.g, c0.b, maxF)));\n"
    "  Out.Store4(80, asuint(float4(c1.r, c1.g, c1.b, f0.x)));\n"
    "  Out.Store4(96, asuint(float4(ui.r, ui.g, ui.b, f0.y)));\n"
    "  Out.Store4(112, asuint(float4(f1.x, f1.y, minMaxLum.x, minMaxLum.y)));\n"
    "  Out.Store4(128, uint4(midCnt | (staleSameCnt << 8u) | (badValCnt << 16u), asuint(sumDiff * 0.04f), 0u, 0u));\n"
    "}\n";

static ID3DBlob* ensureDiagInspCsBlob() {
    std::lock_guard<std::mutex> lk(g_mfg.diagInspCsMtx);
    if (g_mfg.diagInspCsBlob) {
        g_mfg.diagInspCsBlob->AddRef();
        return g_mfg.diagInspCsBlob;
    }
    using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
    auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
    if (!pCompile) return nullptr;
    ID3DBlob* cs = nullptr; ID3DBlob* err = nullptr;
    // D3DCOMPILE_OPTIMIZATION_LEVEL0 (1<<14) | D3DCOMPILE_SKIP_VALIDATION (1<<1) = 0x4002u:
    // compiles single-thread diagnostic shader in ~5-10ms instead of 114-360ms with identical output.
    HRESULT hr = pCompile(kDiagInspHlsl, sizeof(kDiagInspHlsl) - 1, "noexcuse_insp", nullptr, nullptr,
                          "main", "cs_5_0", 0x4002u, 0, &cs, &err);
    if (err) {
        if (FAILED(hr) && g_mfg.log) g_mfg.log("[RDNA-MLFG] [PASS190-INSPECT] compile err: %s\n", (const char*)err->GetBufferPointer());
        err->Release();
    }
    if (FAILED(hr) || !cs) return nullptr;
    g_mfg.diagInspCsBlob = cs;
    g_mfg.diagInspCsBlob->AddRef();
    return g_mfg.diagInspCsBlob;
}

static DWORD WINAPI pass190PrewarmProc(LPVOID param) {
    auto* cp = (EngineState::ContextPsos*)param;
    if (!cp) return 0;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    auto sleepCancelable = [&](int ms) -> bool {
        for (int rem = ms; rem > 0; rem -= 15) {
            if (InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) != 0) return false;
            Sleep(rem > 15 ? 15 : rem);
        }
        return InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) == 0;
    };
    // Defer 150ms so short-lived probe / stress contexts exit with zero wasted work.
    if (!sleepCancelable(150)) return 0;

    // Precompile diagnostic/HUDLess inspector HLSL blob once on CPU (0 GPU/device lock!).
    if (ID3DBlob* b = ensureDiagInspCsBlob()) {
        b->Release();
    }
    // Wait another 250ms so initial gameplay frames / active multiplier + diagInspPso compile with zero UMD lock contention.
    if (!sleepCancelable(250)) return 0;

    EngineState::Pass190Set* ps = cp->set4k.hasDesc ? &cp->set4k : (cp->set8k.hasDesc ? &cp->set8k : nullptr);
    if (!ps) return 0;

    // Prewarm HUD-FIX cs_5_0 asynchronously on the background thread (eliminates 31-35ms first-3X stall!)
    if (g_mfg.hudFixEnabled && !g_mfg.hudFixFailed && cp->fgDevice &&
        (g_mfg.hasPresentCb.load(std::memory_order_acquire) || g_mfg.larpPostHudActive)) {
        if (!g_mfg.hudPso && !g_mfg.hudDev) {
            ensureHudFixPipeline(cp->fgDevice);
        }
    }

    const int curM = g_mfg.multiplier.load(std::memory_order_acquire);
    const bool curDepth = isDepthAwareWanted();
    const bool curGuard = isFgGuardWanted();
    EngineState::Pass190PsoId order[11] = {
        EngineState::PSO_MULTI_CLEAN6, EngineState::PSO_MULTI_CLEAN5,
        EngineState::PSO_MULTI_CLEAN4, EngineState::PSO_MULTI_CLEAN3,
        EngineState::PSO_MULTI6,       EngineState::PSO_MULTI5,
        EngineState::PSO_MULTI4,       EngineState::PSO_MULTI3,
        EngineState::PSO_NOHUD_POST,   EngineState::PSO_T50_CUSTOM,
        EngineState::PSO_T50_ANTIGHOST
    };
    auto prioClean = curGuard
        ? ((curM == 3) ? EngineState::PSO_MULTI_CLEAN_D3
         : (curM == 4) ? EngineState::PSO_MULTI_CLEAN_D4
         : (curM == 5) ? EngineState::PSO_MULTI_CLEAN_D5 : EngineState::PSO_MULTI_CLEAN_D6)
        : (curDepth
            ? ((curM == 3) ? EngineState::PSO_MULTI_CLEAN_Z3
             : (curM == 4) ? EngineState::PSO_MULTI_CLEAN_Z4
             : (curM == 5) ? EngineState::PSO_MULTI_CLEAN_Z5 : EngineState::PSO_MULTI_CLEAN_Z6)
            : ((curM == 3) ? EngineState::PSO_MULTI_CLEAN3
             : (curM == 4) ? EngineState::PSO_MULTI_CLEAN4
             : (curM == 5) ? EngineState::PSO_MULTI_CLEAN5 : EngineState::PSO_MULTI_CLEAN6));
    auto prioFull  = curGuard
        ? ((curM == 3) ? EngineState::PSO_MULTI_D3
         : (curM == 4) ? EngineState::PSO_MULTI_D4
         : (curM == 5) ? EngineState::PSO_MULTI_D5 : EngineState::PSO_MULTI_D6)
        : (curDepth
            ? ((curM == 3) ? EngineState::PSO_MULTI_Z3
             : (curM == 4) ? EngineState::PSO_MULTI_Z4
             : (curM == 5) ? EngineState::PSO_MULTI_Z5 : EngineState::PSO_MULTI_Z6)
            : ((curM == 3) ? EngineState::PSO_MULTI3
             : (curM == 4) ? EngineState::PSO_MULTI4
             : (curM == 5) ? EngineState::PSO_MULTI5 : EngineState::PSO_MULTI6));

    auto warmOne = [&](EngineState::Pass190PsoId id, int pauseMs) -> bool {
        if (InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) != 0) return false;
        if (ps->psos[id].load(std::memory_order_acquire)) return true;
        getOrCreatePso(cp, ps, id);
        return sleepCancelable(pauseMs); // yield between PSOs so UMD shader compiler never starves active frames
    };
    if (!warmOne(prioClean, 40)) return 0;
    if (!warmOne(prioFull,  40)) return 0;
    if (!warmOne(EngineState::PSO_T50_ANTIGHOST, 40)) return 0;
    if (!warmOne(EngineState::PSO_T50_CUSTOM, 40)) return 0;
    for (auto id : order) {
        if (id == prioClean || id == prioFull || id == EngineState::PSO_T50_ANTIGHOST || id == EngineState::PSO_T50_CUSTOM) continue;
        if (!warmOne(id, 45)) return 0;
    }
    // Gently precompile Depth-Aware (Z) and FG Guard (D) variants in the background so toggling them live
    // in the HUD menu never triggers a 100-190 ms synchronous UMD compile hitch on the render thread.
    if (!sleepCancelable(150)) return 0;
    EngineState::Pass190PsoId optOrder[16] = {
        EngineState::PSO_MULTI_CLEAN_Z3, EngineState::PSO_MULTI_CLEAN_Z4,
        EngineState::PSO_MULTI_CLEAN_Z5, EngineState::PSO_MULTI_CLEAN_Z6,
        EngineState::PSO_MULTI_Z3,       EngineState::PSO_MULTI_Z4,
        EngineState::PSO_MULTI_Z5,       EngineState::PSO_MULTI_Z6,
        EngineState::PSO_MULTI_CLEAN_D3, EngineState::PSO_MULTI_CLEAN_D4,
        EngineState::PSO_MULTI_CLEAN_D5, EngineState::PSO_MULTI_CLEAN_D6,
        EngineState::PSO_MULTI_D3,       EngineState::PSO_MULTI_D4,
        EngineState::PSO_MULTI_D5,       EngineState::PSO_MULTI_D6
    };
    for (auto id : optOrder) {
        if (id == prioClean || id == prioFull) continue;
        if (!warmOne(id, 35)) return 0;
    }
    return 0;
}

static bool runDiagPass190Inspector(
    ID3D12Device* dev,
    ID3D12GraphicsCommandList* cl,
    D3D12_GPU_DESCRIPTOR_HANDLE srvTableGpu,
    D3D12_GPU_VIRTUAL_ADDRESS cbvB0,
    EngineState::PfnClSetRootSig setRootSigFn,
    EngineState::PfnClSetPSO psoFn,
    EngineState::PfnClSetRootTbl setRootTblFn,
    EngineState::PfnClSetCBV cbvFn,
    EngineState::PfnClDispatch dispFn)
{
    const bool wantGuard = !g_mfg.hudlessGuardChecked &&
                           (g_mfg.disableHudlessCfg.load(std::memory_order_relaxed) == 0) &&
                           g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                           !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
    if ((!g_mfg.pacingDiagEnabled && !wantGuard) || g_mfg.diagInspFailed || !dev || !cl) return false;
    const uint64_t seq = ++g_mfg.diagInspSeq;
    const bool hitDiag  = g_mfg.pacingDiagEnabled && (seq == 15ULL || (seq % 120ULL) == 0ULL);
    const bool hitGuard = wantGuard && ((seq >= 6ULL && seq <= 38ULL && ((seq - 6ULL) % 8ULL) == 0ULL) ||
                                        (seq > 38ULL && (seq % 30ULL) == 0ULL && seq <= 18000ULL));
    if (!hitDiag && !hitGuard) return false;

    if (g_mfg.diagInspPending && g_mfg.diagInspRb && (seq >= g_mfg.diagInspLastDispatchSeq + 4ULL)) {
        const uint32_t* u = nullptr;
        D3D12_RANGE rr = { 0, 144 };
        if (SUCCEEDED(g_mfg.diagInspRb->Map(0, &rr, (void**)&u)) && u) {
            const float* f = (const float*)u;
            const uint32_t hiCnt        = (u[14] & 0xFFu);
            const uint32_t uiLit        = ((u[14] >> 8u) & 0xFFu);
            const uint32_t rgb1Lit      = ((u[14] >> 16u) & 0xFFu);
            const uint32_t rgb1Any      = ((u[14] >> 24u) & 0xFFu);
            const uint32_t midCnt       = (u[32] & 0xFFu);
            const uint32_t staleSameCnt = ((u[32] >> 8u) & 0xFFu);
            const uint32_t badValCnt    = ((u[32] >> 16u) & 0xFFu);
            const float    meanAbsDiff  = std::isfinite(f[33]) ? f[33] : 0.0f;
            const int hudAtt = (int)u[6];
            if (wantGuard && hudAtt != 0) {
                const bool isReset = ((int)u[4] != 0);
                const float maxFlow = f[19];
                const bool hasRealGameplayMotion = (seq >= 180ULL && std::isfinite(maxFlow) && maxFlow > 0.0032f);
                const bool hasActiveMotionNow    = (seq >= 14ULL  && std::isfinite(maxFlow) && maxFlow > 0.0050f);
                const bool corruptVal        = (badValCnt >= 1u);
                const bool exactZeroBroken   = (rgb1Any == 0u && uiLit >= 4u);
                const bool mismatchBroken    = (uiLit >= 6u && (hiCnt >= 14u || midCnt >= 18u || (midCnt >= 14u && meanAbsDiff > 0.06f)));
                const bool staleFrozenBroken = (std::isfinite(maxFlow) && maxFlow > 0.008f && uiLit >= 8u && staleSameCnt >= 23u);
                const bool brokenHudless     = corruptVal || exactZeroBroken || mismatchBroken || staleFrozenBroken;
                // Static/low-flow persistent exact-zero HUDLess (e.g. Cyberpunk 2077 native FSR4 where black HUDLess
                // yields maxFlow=0.0020 while standing still or after startup): allow detaching once past the initial
                // loading-screen grace window (seq >= 210) when presentColor is clearly illuminated (uiLit >= 10 and
                // meanAbsDiff >= 0.025 or hiCnt >= 14). Keep hudlessGuardConfirmedGameplayTrip = false on the 1st static
                // trip so a very long loading screen still self-heals on reset=1 / 12s timer once real gameplay starts!
                const bool staticExactZeroBroken = (seq >= 210ULL && exactZeroBroken && uiLit >= 10u && (meanAbsDiff >= 0.025f || hiCnt >= 14u));
                if (g_mfg.log && g_mfg.hudlessGuardProbeLogCount < 4 &&
                    (g_mfg.hudlessGuardProbeLogCount == 0 || (hasRealGameplayMotion && g_mfg.hudlessGuardProbeLogCount == 1) || brokenHudless)) {
                    g_mfg.hudlessGuardProbeLogCount++;
                    g_mfg.log("[RDNA-MLFG] [HUDLESS-PROBE] seq=%llu rgb1Any=%u/25 rgb1Lit=%u/25 uiLit=%u/25 hiCnt=%u/25 midCnt=%u/25 staleSame=%u/25 badVal=%u meanDiff=%.3f maxFlow=%.4f reset=%d\n",
                        (unsigned long long)seq, rgb1Any, rgb1Lit, uiLit, hiCnt, midCnt, staleSameCnt, badValCnt, meanAbsDiff, maxFlow, isReset ? 1 : 0);
                }
                const bool cleanHealthyHudless = hasRealGameplayMotion && !isReset &&
                                                 (rgb1Any >= 1u && uiLit >= 8u && hiCnt <= 8u && midCnt <= 12u && badValCnt == 0u && staleSameCnt < 23u);
                const bool motionConfirmed = (hasRealGameplayMotion || hasActiveMotionNow);
                if (cleanHealthyHudless) {
                    // Require 3 consecutive clean samples DURING active gameplay motion (seq>=180 && maxFlow>0.0032f)
                    // before locking OK so static menus/warmup frames never disable the guard prematurely.
                    g_mfg.hudlessGuardBlackStreak = std::max(0, g_mfg.hudlessGuardBlackStreak - 2);
                    g_mfg.hudlessGuardOkStreak++;
                    if (g_mfg.hudlessGuardOkStreak >= 3) {
                        g_mfg.hudlessGuardChecked = true;
                        g_mfg.hudlessGuardBlackStreak = 0;
                        g_mfg.hudlessGuardStatus.store(1, std::memory_order_release); // OK
                    }
                } else if (!isReset && ((brokenHudless && motionConfirmed) || staticExactZeroBroken)) {
                    // Broken HUDLess detected during confirmed gameplay motion (exact-zero, NaN/Inf, stale/frozen buffer,
                    // or high/mid-level tonemap/content mismatch) OR persistent static exact-zero past seq >= 210.
                    g_mfg.hudlessGuardOkStreak = 0;
                    g_mfg.hudlessGuardBlackStreak++;
                    if (g_mfg.hudlessGuardBlackStreak >= 4) {
                        g_mfg.autoDisableHudless.store(true, std::memory_order_release);
                        g_mfg.hudlessGuardChecked = true;
                        g_mfg.hudlessGuardTrips++;
                        g_mfg.hudlessGuardTripTick = GetTickCount64();
                        if (motionConfirmed || g_mfg.hudlessGuardTrips >= 2) {
                            g_mfg.hudlessGuardConfirmedGameplayTrip = true;
                        }
                        const char* reasonStr = exactZeroBroken ? (motionConfirmed ? "exact-zero" : "static exact-zero")
                            : (corruptVal ? "corrupt-NaN"
                            : (staleFrozenBroken ? "stale-frozen" : "non-zero mismatch"));
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] AUTO-HUDLESS-GUARD: Detached broken %s HUDLess texture (rgb1Any=%u/25 uiLit=%u/25 hiCnt=%u/25 midCnt=%u/25 staleSame=%u/25 badVal=%u meanDiff=%.3f maxFlow=%.4f seq=%llu) -> switching to presentColor fallback for true MLFG interpolation!\n",
                                reasonStr, rgb1Any, uiLit, hiCnt, midCnt, staleSameCnt, badValCnt, meanAbsDiff, maxFlow, (unsigned long long)seq);
                        }
                    }
                } else {
                    // Ambiguous frame (loading/warmup/static menu/reset): hysteresis decay rather than instant wipe or runaway
                    g_mfg.hudlessGuardOkStreak = 0;
                    if (g_mfg.hudlessGuardBlackStreak > 0) g_mfg.hudlessGuardBlackStreak--;
                }
            }
            if (g_mfg.pacingDiagEnabled && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] [PASS190-INSPECT] reset=%d tf=%u hudAtt=%d flags=0x%X rect=(%.2f,%.2f)-(%.2f,%.2f) ren=%ux%u disp=%ux%u tex=%ux%u | rgb0=(%.3f,%.3f,%.3f) rgb1=(%.3f,%.3f,%.3f) hudUi=(%.3f,%.3f,%.3f) | f0=(%.4f,%.4f) f1=(%.4f,%.4f) maxF=%.4f | hudAlphaC=%.3f grid>=0.99=%u/25 lit(rgb1=%u,ui=%u) lum=(%.1f,%.1f)\n",
                    (int)u[4], u[5], hudAtt, u[7],
                    f[8], f[9], f[10], f[11],
                    u[0], u[1], u[2], u[3], u[12], u[13],
                    f[16], f[17], f[18], f[20], f[21], f[22], f[24], f[25], f[26],
                    f[23], f[27], f[28], f[29], f[19], f[15], hiCnt, rgb1Lit, uiLit, f[30], f[31]);
            }
            D3D12_RANGE wr = { 0, 0 };
            g_mfg.diagInspRb->Unmap(0, &wr);
        }
        g_mfg.diagInspPending = false;
        if (!g_mfg.pacingDiagEnabled && g_mfg.hudlessGuardChecked) return false;
    }
    if (!g_mfg.pacingDiagEnabled && seq >= 18000ULL) {
        g_mfg.hudlessGuardChecked = true;
        if (g_mfg.hudlessCurrentlyAttached.load(std::memory_order_relaxed) &&
            !g_mfg.autoDisableHudless.load(std::memory_order_relaxed)) {
            g_mfg.hudlessGuardStatus.store(1, std::memory_order_release);
        }
        return false;
    }

    if (!g_mfg.diagInspPso || g_mfg.diagInspDev != dev) {
        if (g_mfg.diagInspPso) { g_mfg.diagInspPso->Release(); g_mfg.diagInspPso = nullptr; }
        if (g_mfg.diagInspRs)  { g_mfg.diagInspRs->Release();  g_mfg.diagInspRs = nullptr; }
        if (g_mfg.diagInspGpu) { g_mfg.diagInspGpu->Release(); g_mfg.diagInspGpu = nullptr; }
        if (g_mfg.diagInspRb)  { g_mfg.diagInspRb->Release();  g_mfg.diagInspRb = nullptr; }
        g_mfg.diagInspDev = nullptr;
        g_mfg.diagInspPending = false;
        ID3DBlob* cs = ensureDiagInspCsBlob();
        if (!cs) { g_mfg.diagInspFailed = true; return false; }

        D3D12_DESCRIPTOR_RANGE srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 7;
        srvRange.BaseShaderRegister = 1; // t1..t7
        D3D12_ROOT_PARAMETER rp[3] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[0].DescriptorTable = { 1, &srvRange };
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rp[1].Descriptor = { 0, 0 }; // b0
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        rp[2].Descriptor = { 0, 0 }; // u0
        rp[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rsd = { 3, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        ID3DBlob* sig = nullptr; ID3DBlob* serr = nullptr;
        HRESULT hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &serr);
        if (serr) serr->Release();
        if (FAILED(hr) || !sig) { cs->Release(); g_mfg.diagInspFailed = true; return false; }
        hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.diagInspRs));
        sig->Release();
        if (FAILED(hr) || !g_mfg.diagInspRs) { cs->Release(); g_mfg.diagInspFailed = true; return false; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_mfg.diagInspRs;
        pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.diagInspPso));
        cs->Release();
        if (FAILED(hr) || !g_mfg.diagInspPso) { g_mfg.diagInspFailed = true; return false; }

        D3D12_HEAP_PROPERTIES dhp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_HEAP_PROPERTIES rhp = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 256; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&dhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.diagInspGpu)))) {
            g_mfg.diagInspFailed = true; return false;
        }
        bd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_mfg.diagInspRb)))) {
            g_mfg.diagInspFailed = true; return false;
        }
        g_mfg.diagInspDev = dev;
    }

    D3D12_RESOURCE_BARRIER b0 = {};
    b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b0.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS };
    cl->ResourceBarrier(1, &b0);

    setRootSigFn(cl, g_mfg.diagInspRs);
    psoFn(cl, g_mfg.diagInspPso);
    setRootTblFn(cl, 0, srvTableGpu);
    cbvFn(cl, 1, cbvB0);
    cl->SetComputeRootUnorderedAccessView(2, g_mfg.diagInspGpu->GetGPUVirtualAddress());
    dispFn(cl, 1, 1, 1);

    D3D12_RESOURCE_BARRIER b1 = {};
    b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE };
    cl->ResourceBarrier(1, &b1);
    cl->CopyBufferRegion(g_mfg.diagInspRb, 0, g_mfg.diagInspGpu, 0, 144);
    D3D12_RESOURCE_BARRIER b2 = {};
    b2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON };
    cl->ResourceBarrier(1, &b2);

    g_mfg.diagInspPending = true;
    g_mfg.diagInspLastDispatchSeq = seq;
    return true;
}

static bool tryFusedMultiDispatch(
    ID3D12GraphicsCommandList* cl,
    EngineState::ContextPsos* cp,
    EngineState::Pass190Set* ps,
    ID3D12PipelineState* psoT50,
    UINT gx, UINT gy, UINT gz,
    int matchedOv,
    EngineState::PfnClDispatch dispFn,
    EngineState::PfnClSetPSO psoFn)
{
    if (!cp || !ps || !cp->fgDevice || cp->multiDescInc == 0) return false;
    if (!g_mfg.extraUavCapable || !g_mfg.curDispatchOut) return false;
    if (g_mfg.curAmdHeapCount == 0 || g_mfg.curAmdHeapCpu == 0 || g_mfg.curAmdHeapGpu == 0 || !g_mfg.curAmdRootSig) return false;
    if (g_mfg.curAmdRootTbl[0] < g_mfg.curAmdHeapGpu || g_mfg.curAmdRootTbl[1] < g_mfg.curAmdHeapGpu) return false;
    if (g_mfg.curAmdCbv[2] == 0 || g_mfg.curAmdCbv[3] == 0) return false;

    const int mult = g_mfg.curDispatchMult;
    const int s    = g_mfg.curDispatchSlot;
    const int extraCnt = mult - 2;
    if (extraCnt < 1 || extraCnt > MAX_EXTRA_FRAMES || s < 0 || s >= RING_SLOTS) return false;
    for (int e = 0; e < extraCnt; ++e) {
        if (!g_mfg.extraRing[s][e]) return false;
    }

    auto copyFn = resolveDevCopySimple(cp->fgDevice);
    if (!copyFn) return false;

    const UINT inc = cp->multiDescInc;
    const SIZE_T uavBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[0] - g_mfg.curAmdHeapGpu);
    const SIZE_T srvBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[1] - g_mfg.curAmdHeapGpu);

    auto findCapturedSrc = [&](SIZE_T targetDst) -> SIZE_T {
        const uint32_t head = g_mfg.recentCopyHead;
        const uint32_t avail = std::min<uint32_t>(head, EngineState::RECENT_COPY_CAP);
        for (uint32_t k = 1; k <= avail; ++k) {
            const auto& r = g_mfg.recentCopies[(head - k) & (EngineState::RECENT_COPY_CAP - 1u)];
            if (r.num == 0) continue;
            if (targetDst >= r.dst && targetDst < r.dst + (SIZE_T)r.num * inc) {
                return r.src + (targetDst - r.dst);
            }
        }
        return 0;
    };

    const SIZE_T capU0 = findCapturedSrc(uavBaseCpu + 0u * inc);
    SIZE_T capT[7] = {};
    for (int k = 0; k < 7; ++k) {
        capT[k] = findCapturedSrc(srvBaseCpu + (SIZE_T)(k + 1) * inc);
    }
    if (capU0 == 0 || capT[0] == 0 || capT[1] == 0 || capT[2] == 0 || capT[3] == 0 || capT[4] == 0 || capT[5] == 0) {
        if (!g_mfg.multiFallbackLogged && g_mfg.log) {
            g_mfg.multiFallbackLogged = true;
            g_mfg.log("[RDNA-MLFG] MFG: pass190_multi descriptor capture incomplete (u0=%d t1..t6=%d%d%d%d%d%d) -> fallback to multi-dispatch\n",
                capU0 ? 1 : 0, capT[0]?1:0, capT[1]?1:0, capT[2]?1:0, capT[3]?1:0, capT[4]?1:0, capT[5]?1:0);
        }
        return false;
    }
    const bool hasT7 = (capT[6] != 0);
    if (!hasT7) capT[6] = capT[1]; // safe valid dummy SRV when HUDLess=NO

    const bool postHudComposited = g_mfg.hasPresentCb.load(std::memory_order_acquire) || g_mfg.larpPostHudActive;
    // Decide HUDLess=YES vs HUDLess=NO BEFORE lazy resource & PSO creation!
    const bool noHudlessNow = (!hasT7 || !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire)) &&
                              !postHudComposited;

    if (!ensureMultiResources(cp, noHudlessNow)) return false;
    if (noHudlessNow && !cp->ghostMaskBuf) return false;

    const bool wantDepth   = isDepthAwareWanted();
    const bool wantFgGuard = isFgGuardWanted();
    const EngineState::Pass190PsoId multiId = wantFgGuard
        ? ((mult == 3) ? EngineState::PSO_MULTI_D3
         : (mult == 4) ? EngineState::PSO_MULTI_D4
         : (mult == 5) ? EngineState::PSO_MULTI_D5 : EngineState::PSO_MULTI_D6)
        : (wantDepth
            ? ((mult == 3) ? EngineState::PSO_MULTI_Z3
             : (mult == 4) ? EngineState::PSO_MULTI_Z4
             : (mult == 5) ? EngineState::PSO_MULTI_Z5 : EngineState::PSO_MULTI_Z6)
            : ((mult == 3) ? EngineState::PSO_MULTI3
             : (mult == 4) ? EngineState::PSO_MULTI4
             : (mult == 5) ? EngineState::PSO_MULTI5 : EngineState::PSO_MULTI6));
    const EngineState::Pass190PsoId cleanId = wantFgGuard
        ? ((mult == 3) ? EngineState::PSO_MULTI_CLEAN_D3
         : (mult == 4) ? EngineState::PSO_MULTI_CLEAN_D4
         : (mult == 5) ? EngineState::PSO_MULTI_CLEAN_D5 : EngineState::PSO_MULTI_CLEAN_D6)
        : (wantDepth
            ? ((mult == 3) ? EngineState::PSO_MULTI_CLEAN_Z3
             : (mult == 4) ? EngineState::PSO_MULTI_CLEAN_Z4
             : (mult == 5) ? EngineState::PSO_MULTI_CLEAN_Z5 : EngineState::PSO_MULTI_CLEAN_Z6)
            : ((mult == 3) ? EngineState::PSO_MULTI_CLEAN3
             : (mult == 4) ? EngineState::PSO_MULTI_CLEAN4
             : (mult == 5) ? EngineState::PSO_MULTI_CLEAN5 : EngineState::PSO_MULTI_CLEAN6));
    ID3D12PipelineState* activeMultiPso = nullptr;
    bool useCleanPso = false;
    if (!noHudlessNow) {
        activeMultiPso = getOrCreatePso(cp, ps, cleanId);
        useCleanPso = (activeMultiPso != nullptr);
    }
    if (!activeMultiPso) {
        activeMultiPso = getOrCreatePso(cp, ps, multiId);
        useCleanPso = false;
    }
    if (!activeMultiPso) return false;

    const uint32_t sliceIdx = (cp->multiSliceSeq++) & 15u;
    const SIZE_T sliceCpu = cp->multiHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(sliceIdx * 20u) * inc;
    const UINT64 sliceGpu = cp->multiHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(sliceIdx * 20u) * inc;

    // 1. Copy u0 (ScratchBuffer) & t1..t7 directly from AMD's non-shader-visible CPU heap into our shader-visible slice!
    copyFn(cp->fgDevice, 1, {sliceCpu + 0u * inc}, {capU0}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int k = 0; k < 7; ++k) {
        copyFn(cp->fgDevice, 1, {sliceCpu + (SIZE_T)(8 + k) * inc}, {capT[k]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // 1b. Bind t8 (depth0 = Frame 0 log2(z)) & t9 (depth1 = Frame 1 log2(z)) when Depth-Aware Z-buffer is ready!
    //     Match exact frameID when populated so Async=ON NEVER binds a 1-frame-ahead Z-buffer!
    bool depthReady = false;
    if (isDepthAwareWanted() && g_mfg.depthValidFrames.load(std::memory_order_acquire) >= 2) {
        std::lock_guard<std::mutex> dlk(g_mfg.depthMtx);
        int s0 = -1;
        int s1 = -1;
        const uint64_t wantFid = g_mfg.curDispatchFrameId;
        if (wantFid != 0ULL && g_mfg.depthLastPrepFrameId != 0ULL) {
            for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
                if (g_mfg.depthSlotValid[i] && g_mfg.depthSlotFrameId[i] == wantFid) {
                    s1 = i;
                    break;
                }
            }
            if (s1 >= 0 && !g_mfg.depthSlotReset[s1]) {
                const int pIdx = g_mfg.depthSlotPrevIdx[s1];
                if (pIdx >= 0 && pIdx < EngineState::DEPTH_RING_SLOTS && pIdx != s1 &&
                    g_mfg.depthSlotValid[pIdx] && g_mfg.depthSlotFrameId[pIdx] == g_mfg.depthSlotPrevFrameId[s1]) {
                    s0 = pIdx;
                }
            }
        } else {
            s0 = g_mfg.depthPrevSlot.load(std::memory_order_acquire);
            s1 = g_mfg.depthCurSlot.load(std::memory_order_acquire);
        }
        if (g_mfg.depthDev == cp->fgDevice &&
            s0 >= 0 && s0 < EngineState::DEPTH_RING_SLOTS &&
            s1 >= 0 && s1 < EngineState::DEPTH_RING_SLOTS &&
            s0 != s1 &&
            g_mfg.depthRing[s0] && g_mfg.depthRing[s1])
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC dsv = {};
            dsv.Format = DXGI_FORMAT_R16G16_FLOAT;
            dsv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            dsv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            dsv.Texture2D.MipLevels = 1;
            cp->fgDevice->CreateShaderResourceView(g_mfg.depthRing[s0], &dsv, {sliceCpu + 15u * inc});
            cp->fgDevice->CreateShaderResourceView(g_mfg.depthRing[s1], &dsv, {sliceCpu + 16u * inc});
            depthReady = true;
            if (!g_mfg.depthMultiLogged && g_mfg.log) {
                g_mfg.depthMultiLogged = true;
                g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: Bound t8/t9 logZ (%ux%u) into pass190_multi!\n", g_mfg.depthW, g_mfg.depthH);
            }
        }
    }
    if (!depthReady) {
        copyFn(cp->fgDevice, 1, {sliceCpu + 15u * inc}, {capT[1]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        copyFn(cp->fgDevice, 1, {sliceCpu + 16u * inc}, {capT[1]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // 2. Create UAVs u1 (out0), u2..u5 (extraRing[s][0..3]), u6 (curHudRaw or dummy out0), u7 (ghostMaskBuf)
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavOut = {};
    uavOut.Format = hudFixStripSrgb(g_mfg.curDispatchOut->GetDesc().Format);
    uavOut.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    cp->fgDevice->CreateUnorderedAccessView(g_mfg.curDispatchOut, nullptr, &uavOut, {sliceCpu + 1u * inc});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavEx = {};
    uavEx.Format = hudFixStripSrgb(g_mfg.extraFmt);
    uavEx.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    for (int e = 0; e < MAX_EXTRA_FRAMES; ++e) {
        ID3D12Resource* res = (e < extraCnt) ? g_mfg.extraRing[s][e] : g_mfg.curDispatchOut;
        const D3D12_UNORDERED_ACCESS_VIEW_DESC* vd = (e < extraCnt) ? &uavEx : &uavOut;
        cp->fgDevice->CreateUnorderedAccessView(res, nullptr, vd, {sliceCpu + (SIZE_T)(2 + e) * inc});
    }
    const bool fuseHudRaw = (g_mfg.curHudRaw != nullptr && g_mfg.hudRawUavCapable);
    cp->fgDevice->CreateUnorderedAccessView(
        fuseHudRaw ? g_mfg.curHudRaw : g_mfg.curDispatchOut,
        nullptr, fuseHudRaw ? &uavEx : &uavOut, {sliceCpu + 6u * inc});
    if (noHudlessNow && cp->ghostMaskBuf) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uavGm = {};
        uavGm.Format = DXGI_FORMAT_R32_TYPELESS;
        uavGm.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uavGm.Buffer.FirstElement = 0;
        uavGm.Buffer.NumElements = 1024u * 544u * 2u;
        uavGm.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        cp->fgDevice->CreateUnorderedAccessView(cp->ghostMaskBuf, nullptr, &uavGm, {sliceCpu + 7u * inc});
    } else {
        copyFn(cp->fgDevice, 1, {sliceCpu + 7u * inc}, {capU0}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    auto setHeapsFn   = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetHeaps.load(std::memory_order_acquire)   : g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    auto setRootTblFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootTbl.load(std::memory_order_acquire) : g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    auto cbvFn        = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetCBV.load(std::memory_order_acquire)     : g_mfg.origSetCBV.load(std::memory_order_relaxed);

    // 3. Batch transition extraRing (+ curHudRaw if fused): COMMON -> UNORDERED_ACCESS
    D3D12_RESOURCE_BARRIER bIn[MAX_EXTRA_FRAMES + 1] = {};
    UINT nB = 0;
    for (int e = 0; e < extraCnt; ++e) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.extraRing[s][e], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    if (fuseHudRaw) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.curHudRaw, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    cl->ResourceBarrier(nB, bIn);

    // 4. Bind fused pass190_multi pipeline & execute ONE SINGLE DISPATCH for all N-1 frames!
    //    b2 bit 0 = writeHudRaw, bit 1 = forceNoHudless, bit 2 = depthValid (t8/t9 linear log2(z)), bit 3 = antiGhost
    const uint32_t multiFlags = (fuseHudRaw ? 1u : 0u) | (noHudlessNow ? 2u : 0u) | (depthReady ? 4u : 0u) | (isAntiGhostWanted() ? 8u : 0u);
    ID3D12DescriptorHeap* myHeaps[1] = { cp->multiHeap };
    setHeapsFn(cl, 1, myHeaps);
    setRootSigFn(cl, cp->multiRootSig);
    psoFn(cl, activeMultiPso);
    setRootTblFn(cl, 0, {sliceGpu});
    setRootTblFn(cl, 1, {sliceGpu + 8ULL * inc});
    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);
    cbvFn(cl, 3, g_mfg.curAmdCbv[3]);
    cl->SetComputeRoot32BitConstant(4, multiFlags, 0);
    dispFn(cl, gx, gy, gz);

    // 4b. Dedicated No-HUDLess UI/Ghost/Dialogue/Wipe post-pass: runs ONLY when HUDLess=NO AND presentCallback=NO
    //     (0.000 ms on both HUDLess=YES games and presentCallback/HUD-FIX games like Mafia 4!)
    if (noHudlessNow && cp->ghostMaskBuf) {
        if (ID3D12PipelineState* noHudPostPso = getOrCreatePso(cp, ps, EngineState::PSO_NOHUD_POST)) {
            D3D12_RESOURCE_BARRIER uavBar = {};
            uavBar.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavBar.UAV.pResource = nullptr;
            cl->ResourceBarrier(1, &uavBar);
            psoFn(cl, noHudPostPso);
            cl->SetComputeRoot32BitConstant(4, multiFlags | (uint32_t(mult) << 8u), 0);
            dispFn(cl, gx, gy, gz);
        }
    }

    if (g_mfg.pacingDiagEnabled || (!g_mfg.hudlessGuardChecked && hasT7 && !g_mfg.autoDisableHudless.load(std::memory_order_relaxed))) {
        runDiagPass190Inspector(cp->fgDevice, cl, {sliceGpu + 8ULL * inc}, g_mfg.curAmdCbv[2],
            setRootSigFn, psoFn, setRootTblFn, cbvFn, dispFn);
    }

    // 5. Batch transition extraRing (+ curHudRaw if fused): UNORDERED_ACCESS -> COMMON
    D3D12_RESOURCE_BARRIER bOut[MAX_EXTRA_FRAMES + 1] = {};
    for (UINT i = 0; i < nB; ++i) {
        bOut[i] = bIn[i];
        bOut[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        bOut[i].Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
    }
    cl->ResourceBarrier(nB, bOut);

    if (g_mfg.curHudRaw && !fuseHudRaw) {
        copyOutToExtra(cl, g_mfg.curHudRaw);
    }

    // 6. Restore AMD's exact descriptor heap, root signature, PSO, and root bindings!
    setHeapsFn(cl, g_mfg.curAmdHeapCount, g_mfg.curAmdHeaps);
    setRootSigFn(cl, g_mfg.curAmdRootSig);
    psoFn(cl, psoT50);
    setRootTblFn(cl, 0, {g_mfg.curAmdRootTbl[0]});
    setRootTblFn(cl, 1, {g_mfg.curAmdRootTbl[1]});
    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);
    cbvFn(cl, 3, g_mfg.curAmdCbv[3]);

    if (!g_mfg.multiDispatchLogged && g_mfg.log) {
        g_mfg.multiDispatchLogged = true;
        g_mfg.log("[RDNA-MLFG] MFG: Fused 1-dispatch pass190_multi ACTIVE (%dX -> %d frames, ZERO CopyResource, clean=%d, hudRawFused=%d, t7=%d)\n",
            mult, mult - 1, useCleanPso ? 1 : 0, fuseHudRaw ? 1 : 0, hasT7 ? 1 : 0);
    }
    g_mfg.dispatchedExtra = true;
    return true;
}

static void STDMETHODCALLTYPE hook_MfgDispatch(ID3D12GraphicsCommandList* cl, UINT gx, UINT gy, UINT gz) {
    auto dispFn = g_mfg.origDispatch.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    int matchedOv = -1;
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                dispFn = g_mfg.clVtOverrides[i].origDispatch.load(std::memory_order_acquire);
                matchedOv = i;
                break;
            }
        }
    }
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        auto* cp = g_mfg.activeDispatchCtx;
        const int s = g_mfg.curDispatchSlot;
        EngineState::Pass190Set* ps = nullptr;
        if (cp && cp->set4k.psoStock190 && g_mfg.curClPso == cp->set4k.psoStock190)      ps = &cp->set4k;
        else if (cp && cp->set8k.psoStock190 && g_mfg.curClPso == cp->set8k.psoStock190) ps = &cp->set8k;
        if (ps && g_mfg.curDispatchOut && g_mfg.curDispatchMult <= 2) {
            const bool noHudlessNow = !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                      !g_mfg.hasPresentCb.load(std::memory_order_acquire) &&
                                      !g_mfg.larpPostHudActive;
            auto psoFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetPSO.load(std::memory_order_acquire)
                                          : g_mfg.origSetPSO.load(std::memory_order_relaxed);
            ID3D12PipelineState* psoT50 = nullptr;
            if (noHudlessNow) {
                psoT50 = getOrCreatePso(cp, ps, EngineState::PSO_T50_CUSTOM);
                if (!psoT50) psoT50 = (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled)
                    ? cp->hotSwap.psoPass190Scaled : ps->psoStock190;
            } else if (isAntiGhostWanted()) {
                psoT50 = getOrCreatePso(cp, ps, EngineState::PSO_T50_ANTIGHOST);
                if (!psoT50) psoT50 = (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled)
                    ? cp->hotSwap.psoPass190Scaled : ps->psoStock190;
            } else if (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled) {
                psoT50 = cp->hotSwap.psoPass190Scaled;
            } else {
                psoT50 = ps->psoStock190;
            }
            if (psoT50 && psoT50 != g_mfg.curClPso) {
                psoFn(cl, psoT50);
            }
            if ((g_mfg.pacingDiagEnabled || (!g_mfg.hudlessGuardChecked && g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                             !g_mfg.autoDisableHudless.load(std::memory_order_relaxed))) &&
                cp && cp->fgDevice && cp->multiDescInc > 0 &&
                g_mfg.curAmdRootSig && g_mfg.curAmdRootTbl[1] >= g_mfg.curAmdHeapGpu && g_mfg.curAmdCbv[2] != 0)
            {
                dispFn(cl, gx, gy, gz);
                auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
                auto setRootTblFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootTbl.load(std::memory_order_acquire) : g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
                auto cbvFn        = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetCBV.load(std::memory_order_acquire)     : g_mfg.origSetCBV.load(std::memory_order_relaxed);
                if (runDiagPass190Inspector(cp->fgDevice, cl, {g_mfg.curAmdRootTbl[1] + 1ULL * cp->multiDescInc}, g_mfg.curAmdCbv[2],
                                            setRootSigFn, psoFn, setRootTblFn, cbvFn, dispFn)) {
                    setRootSigFn(cl, g_mfg.curAmdRootSig);
                    psoFn(cl, psoT50);
                    setRootTblFn(cl, 0, {g_mfg.curAmdRootTbl[0]});
                    setRootTblFn(cl, 1, {g_mfg.curAmdRootTbl[1]});
                    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);
                    cbvFn(cl, 3, g_mfg.curAmdCbv[3]);
                }
                return;
            }
            dispFn(cl, gx, gy, gz);
            return;
        }
        if (ps && g_mfg.curDispatchOut && g_mfg.curDispatchMult >= 3) {
            auto psoFn = (matchedOv >= 0)
                ? g_mfg.clVtOverrides[matchedOv].origSetPSO.load(std::memory_order_acquire)
                : g_mfg.origSetPSO.load(std::memory_order_relaxed);
            // Reverse chronological dispatch: write LATER sub-frames into extraRing, and leave the FIRST sub-frame
            // (3x: t33, 4x: t25, 5x: t20, 6x: t17) directly in AMD's outTex so AMD blits it straight into bb0!
            // Eliminates savedLastTex + 2 full-frame 3D-queue CopyResource passes + 4 barriers EVERY frame!
            ID3D12PipelineState* psoT50 = (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled)
                ? cp->hotSwap.psoPass190Scaled : ps->psoStock190;
            // Fast path: FUSED 1-dispatch pass190_multi (writes u1..u5 + optional u6=g0Raw directly -> ZERO CopyResource!)
            if (tryFusedMultiDispatch(cl, cp, ps, psoT50, gx, gy, gz, matchedOv, dispFn, psoFn)) {
                return;
            }
            auto finishExtraDispatch = [&]() {
                if (g_mfg.curHudRaw) copyOutToExtra(cl, g_mfg.curHudRaw);
                psoFn(cl, psoT50);
                g_mfg.dispatchedExtra = true;
            };
            if (g_mfg.curDispatchMult == 3 && g_mfg.extraRing[s][0]) {
                auto* p33 = getOrCreatePso(cp, ps, EngineState::PSO_T33);
                auto* p67 = getOrCreatePso(cp, ps, EngineState::PSO_T67);
                if (p33 && p67) {
                    psoFn(cl, p67); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][0]);
                    psoFn(cl, p33); dispFn(cl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 4 && g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1]) {
                auto* p25 = getOrCreatePso(cp, ps, EngineState::PSO_T25);
                auto* p75 = getOrCreatePso(cp, ps, EngineState::PSO_T75);
                if (p25 && p75) {
                    psoFn(cl, p75);    dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][1]);
                    psoFn(cl, psoT50); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][0]);
                    psoFn(cl, p25);    dispFn(cl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 5 &&
                       g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1] && g_mfg.extraRing[s][2]) {
                auto* p20 = getOrCreatePso(cp, ps, EngineState::PSO_T20);
                auto* p40 = getOrCreatePso(cp, ps, EngineState::PSO_T40);
                auto* p60 = getOrCreatePso(cp, ps, EngineState::PSO_T60);
                auto* p80 = getOrCreatePso(cp, ps, EngineState::PSO_T80);
                if (p20 && p40 && p60 && p80) {
                    psoFn(cl, p80); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][2]);
                    psoFn(cl, p60); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][1]);
                    psoFn(cl, p40); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][0]);
                    psoFn(cl, p20); dispFn(cl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 6 &&
                       g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1] && g_mfg.extraRing[s][2] && g_mfg.extraRing[s][3]) {
                auto* p17 = getOrCreatePso(cp, ps, EngineState::PSO_T17);
                auto* p33 = getOrCreatePso(cp, ps, EngineState::PSO_T33);
                auto* p67 = getOrCreatePso(cp, ps, EngineState::PSO_T67);
                auto* p83 = getOrCreatePso(cp, ps, EngineState::PSO_T83);
                if (p17 && p33 && p67 && p83) {
                    psoFn(cl, p83);    dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][3]);
                    psoFn(cl, p67);    dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][2]);
                    psoFn(cl, psoT50); dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][1]);
                    psoFn(cl, p33);    dispFn(cl, gx, gy, gz); copyOutToExtra(cl, g_mfg.extraRing[s][0]);
                    psoFn(cl, p17);    dispFn(cl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            }
        }
        // Skip 3 guaranteed no-op odd passes (179, 181, 183) on RDNA 2 BALANCED/FAST (activeShaderSet == 2)
        if (cp && cp->hotSwap.activeShaderSet == 2 &&
            (g_mfg.curClPassId == 179 || g_mfg.curClPassId == 181 || g_mfg.curClPassId == 183)) {
            return;
        }
        // Scaled neural pyramid (FAST): shrink pass0..pass189 dispatch grid; leave pass190 at 100% full display res!
        const auto* sl = cp ? activeScaleSlot(cp->scale) : nullptr;
        if (sl && g_mfg.curClPassId >= 0 && g_mfg.curClPassId < 190) {
            const auto& sd = sl->disp[g_mfg.curClPassId];
            if (sd.kind == 1) {
                gx = sd.gx;
                gy = sd.gy;
            } else if (sd.kind == 4) {
                gx = std::max(gx, sd.gx);
            }
        }
        g_mfg.curClPassId = -1;
    }
    dispFn(cl, gx, gy, gz);
}

static bool ensureClVtableHookedLocked(ID3D12GraphicsCommandList* cl) {
    if (!cl) return false;
    void** clvt = *(void***)cl;
    if (!clvt) return false;

    // 1. Live slot check (zero VirtualProtect, zero table scan; automatically catches heap-address reuse & Reset swaps!)
    auto curDisp    = (EngineState::PfnClDispatch)clvt[14];
    auto curPso     = (EngineState::PfnClSetPSO)clvt[25];
    auto curHeaps   = (EngineState::PfnClSetHeaps)clvt[28];
    auto curRootSig = (EngineState::PfnClSetRootSig)clvt[29];
    auto curRootTbl = (EngineState::PfnClSetRootTbl)clvt[31];
    auto curCbv     = (EngineState::PfnClSetCBV)clvt[37];
    if (curDisp == &hook_MfgDispatch && curPso == &hook_MfgSetPSO &&
        curHeaps == &hook_MfgSetHeaps && curRootSig == &hook_MfgSetRootSig &&
        curRootTbl == &hook_MfgSetRootTbl && curCbv == &hook_MfgSetCBV) {
        return true;
    }
    if (!curDisp || !curPso || !curHeaps || !curRootSig || !curRootTbl || !curCbv) {
        return false;
    }
    // If an external overlay/profiler (RTSS, Steam, Discord, PIX) wrapped one or more slots AFTER our hook,
    // our hook chain is STILL live underneath -> return true so MFG/Scale stay active without recursion!
    if (curDisp == &hook_MfgDispatch || curPso == &hook_MfgSetPSO ||
        curHeaps == &hook_MfgSetHeaps || curRootSig == &hook_MfgSetRootSig ||
        curRootTbl == &hook_MfgSetRootTbl || curCbv == &hook_MfgSetCBV) {
        return true;
    }

    // 2. Deduplicate by actual implementation function tuple:
    auto primDisp    = g_mfg.origDispatch.load(std::memory_order_relaxed);
    auto primPso     = g_mfg.origSetPSO.load(std::memory_order_relaxed);
    auto primHeaps   = g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    auto primRootSig = g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    auto primRootTbl = g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    auto primCbv     = g_mfg.origSetCBV.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    bool isSharedFn = false;

    if (!primDisp || !primPso || !primCbv || !primHeaps || !primRootSig || !primRootTbl) {
        g_mfg.origDispatch.store(curDisp, std::memory_order_release);
        g_mfg.origSetPSO.store(curPso, std::memory_order_release);
        g_mfg.origSetHeaps.store(curHeaps, std::memory_order_release);
        g_mfg.origSetRootSig.store(curRootSig, std::memory_order_release);
        g_mfg.origSetRootTbl.store(curRootTbl, std::memory_order_release);
        g_mfg.origSetCBV.store(curCbv, std::memory_order_release);
        isSharedFn = true;
    } else if (curDisp == primDisp && curPso == primPso && curCbv == primCbv &&
               curHeaps == primHeaps && curRootSig == primRootSig && curRootTbl == primRootTbl) {
        isSharedFn = true;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == clvt) {
                g_mfg.clVtOverrides[i].origDispatch.store(curDisp, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetPSO.store(curPso, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetHeaps.store(curHeaps, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootSig.store(curRootSig, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootTbl.store(curRootTbl, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetCBV.store(curCbv, std::memory_order_release);
                break;
            }
        }
    } else {
        int found = -1;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == clvt) {
                g_mfg.clVtOverrides[i].origDispatch.store(curDisp, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetPSO.store(curPso, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetHeaps.store(curHeaps, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootSig.store(curRootSig, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootTbl.store(curRootTbl, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetCBV.store(curCbv, std::memory_order_release);
                found = i;
                break;
            }
        }
        if (found < 0) {
            if (ovCnt >= EngineState::MAX_CL_VT_OVERRIDES) {
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: CL hook override table full (vt=%p disp=%p pso=%p cbv=%p)\n",
                        clvt, (void*)curDisp, (void*)curPso, (void*)curCbv);
                }
                return false;
            }
            g_mfg.clVtOverrides[ovCnt].vt = clvt;
            g_mfg.clVtOverrides[ovCnt].origDispatch.store(curDisp, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetPSO.store(curPso, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetHeaps.store(curHeaps, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetRootSig.store(curRootSig, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetRootTbl.store(curRootTbl, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetCBV.store(curCbv, std::memory_order_release);
            g_mfg.clVtOverrideCount.store(ovCnt + 1, std::memory_order_release);
        }
    }

    DWORD oldP = 0;
    if (!VirtualProtect(&clvt[14], 26 * sizeof(void*), PAGE_READWRITE, &oldP)) return false;
    InterlockedExchangePointer(&clvt[14], (void*)&hook_MfgDispatch);
    InterlockedExchangePointer(&clvt[25], (void*)&hook_MfgSetPSO);
    InterlockedExchangePointer(&clvt[28], (void*)&hook_MfgSetHeaps);
    InterlockedExchangePointer(&clvt[29], (void*)&hook_MfgSetRootSig);
    InterlockedExchangePointer(&clvt[31], (void*)&hook_MfgSetRootTbl);
    InterlockedExchangePointer(&clvt[37], (void*)&hook_MfgSetCBV);
    if (oldP != PAGE_READWRITE) {
        VirtualProtect(&clvt[14], 26 * sizeof(void*), oldP, &oldP);
    }

    const uint64_t patchNum = g_mfg.clHookPatchCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (g_mfg.log && (patchNum <= 8 || !isSharedFn || (patchNum % 50) == 0)) {
        g_mfg.log("[RDNA-MLFG] MFG: Installed thread-safe CL hook #%llu (vt=%p disp=%p pso=%p cbv=%p sharedFn=%d overrides=%d)\n",
            (unsigned long long)patchNum, clvt, (void*)curDisp, (void*)curPso, (void*)curCbv,
            isSharedFn ? 1 : 0, g_mfg.clVtOverrideCount.load(std::memory_order_relaxed));
    }
    return true;
}

// ============================================================================
// AMD Proxy SwapChain (ffxSC) Present hook -> Game Thread strict FIFO producer!
// ============================================================================
static HRESULT handleProxyPresent(
    IDXGISwapChain* sc,
    UINT syncInterval,
    UINT flags,
    const DXGI_PRESENT_PARAMETERS* params)
{
    static thread_local bool tls_inProxyPresent = false;
    auto callOrigWith = [&](UINT si, UINT fl) -> HRESULT {
        if (params && g_mfg.origProxyPresent1) {
            return g_mfg.origProxyPresent1((IDXGISwapChain1*)sc, si, fl, params);
        }
        return g_mfg.origProxyPresent(sc, si, fl);
    };
    auto callOrig = [&]() -> HRESULT { return callOrigWith(syncInterval, flags); };

    if (sc != (IDXGISwapChain*)g_mfg.proxySC || tls_inProxyPresent || (flags & DXGI_PRESENT_TEST) ||
        g_mfg.scShuttingDown.load(std::memory_order_seq_cst)) {
        return callOrig();
    }
    ActiveGuard activeGuard(g_mfg.activeProxyPresents);
    if (g_mfg.scShuttingDown.load(std::memory_order_seq_cst)) {
        return callOrig();
    }
    ScopedBoolGuard proxyReentryGuard(tls_inProxyPresent);

    LARGE_INTEGER enterProxyQpc{};
    QueryPerformanceCounter(&enterProxyQpc);
    const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
    const int64_t prevProxyExitQpc = g_mfg.lastProxyExitQpc;
    const double gameEngineMs = (prevProxyExitQpc > 0)
        ? (double(enterProxyQpc.QuadPart - prevProxyExitQpc) / qpcMs) : 0.0;

    const uint64_t nowTick = GetTickCount64();

    // 1. Refresh active desktop/game monitor Hz every 1s so VRR Auto-Cap stays synced across monitor/mode changes!
    if (nowTick - g_mfg.lastMonitorPollTick >= 1000ULL) {
        g_mfg.lastMonitorPollTick = nowTick;
        refreshMonitorHz(g_mfg.gameHwnd, false);
        if (g_mfg.realSC) {
            BOOL isFs = FALSE;
            if (SUCCEEDED(g_mfg.realSC->GetFullscreenState(&isFs, nullptr))) {
                bool wasFs = g_mfg.realScIsFullscreen.exchange(isFs != FALSE, std::memory_order_acq_rel);
                if (wasFs && !isFs) {
                    resetTearingRetryState();
                }
            }
        }
    }
    const int monHz = g_mfg.cachedMonitorHz.load(std::memory_order_relaxed);

    // 2. Poll Home / Arrows / Space / Digits / F7-F12 hotkeys FIRST so changes apply immediately!
    const bool teleOn = g_mfg.tele.telemetryEnabled.load(std::memory_order_relaxed);
    const uint32_t lSeq = g_mfg.tele.collectLogSeq.load(std::memory_order_acquire);
    const int      lSt  = g_mfg.tele.collectLogState.load(std::memory_order_acquire);
    if (lSt == 2 || lSt == 3) {
        g_mfg.overlay.notifyLogResult(lSeq, lSt, g_mfg.tele.collectFolderName);
    }
    const uint32_t pmSeq = g_mfg.int8PackMissingSeq.load(std::memory_order_acquire);
    if (pmSeq != 0u) {
        g_mfg.overlay.notifyPackMissing(pmSeq);
    }

    int curMult = g_mfg.multiplier.load(std::memory_order_acquire);
    OverlaySettings cfg{};
    { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); cfg = g_mfg.uiCfg; }
    pollSharedThemeSyncLive(nowTick, cfg);
    const OverlaySettings prevCfg = cfg;
    bool toggleBench = false;
    bool collectLog  = false;
    const int curArchGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    const int curLiveI8  = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
    const int curLiveSc  = g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed);
    const bool optiHosted = g_mfg.optiPluginHosted.load(std::memory_order_acquire);
    if (optiHosted) g_mfg.overlay.m_menuOpen = false;
    bool uiChanged = optiHosted ? false : g_mfg.overlay.pollInput(g_mfg.gameHwnd, cfg, monHz, &toggleBench, teleOn, &collectLog, curArchGen, curLiveI8, curLiveSc);
    static const bool s_testHotSwap = (GetEnvironmentVariableA("MLFG_TEST_HOTSWAP", nullptr, 0) > 0);
    if (s_testHotSwap) {
        static int s_hsFrame = 0;
        s_hsFrame++;
        // Automated live zero-restart hot-swap verification sequence (only when MLFG_TEST_HOTSWAP is set)
        struct Step { int frame; int prof; int sc; };
        static const Step kStepsR2[] = {
            { 8, 1, 0}, {16, 2, 0}, {24, 3, 75}, {32, 3, 50}, {40, 3, 75}, {48, 0, 0}, {56, 3, 50}
        };
        static const Step kStepsR3[] = {
            { 6, 0, 75}, {12, 0, 50}, {18, 0, 100}, {22, 0, 75}
        };
        const Step* steps = (curArchGen == 3) ? kStepsR3 : kStepsR2;
        const size_t nSteps = (curArchGen == 3) ? (sizeof(kStepsR3) / sizeof(kStepsR3[0])) : (sizeof(kStepsR2) / sizeof(kStepsR2[0]));
        for (size_t si = 0; si < nSteps; ++si) {
            if (s_hsFrame == steps[si].frame) {
                if (curArchGen != 3) cfg.rdna2Int8 = steps[si].prof;
                cfg.neuralScale = steps[si].sc;
                uiChanged = true;
                break;
            }
        }
    }
    if (uiChanged) {
        bool multChanged = false;
        if (cfg.selectedMode != MODE_DFG && curMult != cfg.selectedMode) {
            curMult = cfg.selectedMode;
            g_mfg.multiplier.store(curMult, std::memory_order_release);
            multChanged = true;
        }
        const bool vrrOrTargetChanged =
            (cfg.vrrMode != prevCfg.vrrMode) ||
            (cfg.vrrManualHz != prevCfg.vrrManualHz) ||
            (cfg.dfgAuto != prevCfg.dfgAuto) ||
            (cfg.dfgTargetFps != prevCfg.dfgTargetFps);
        if (vrrOrTargetChanged || multChanged) {
            // Only release stale low-Hz VRR pacer history when the limiter was actually throttling frames
            // (emaVrrWaitMs >= 1.0 ms). When running below the VRR ceiling (GPU/CPU-bound), emaGameBaseDtMs
            // is the TRUE game frame time — never clobber it downward on mode switch (which caused 2X sawtooth)!
            if (g_mfg.emaVrrWaitMs >= 1.0) {
                const int newEffHz = (cfg.vrrMode == VRR_AUTO) ? (monHz >= 30 ? monHz : 144) : cfg.vrrManualHz;
                const double newTargetOut = (cfg.selectedMode == MODE_DFG && !cfg.dfgAuto)
                    ? (double)cfg.dfgTargetFps
                    : ((cfg.vrrMode == VRR_OFF) ? 0.0 : ((double)newEffHz * 0.965));
                const double newFloorMs = (newTargetOut >= 30.0)
                    ? std::clamp((1000.0 * (double)curMult) / newTargetOut, 3.0, 120.0)
                    : 0.0;
                const double oldEma = g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed);
                // Under VRR cap, emaUncappedRenderMs clamps origProxyMs to 2.5ms (CPU submit only on Async=OFF);
                // anchor against GPU-scaled frame time so switching 6X VRR -> 2X never collapses emaGameBaseDtMs to 8.6ms!
                const double gpuFloorMs = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed)
                    ? std::clamp(oldEma * std::clamp(g_mfg.emaGpuUtil.load(std::memory_order_relaxed), 0.25, 1.0), 4.0, 40.0)
                    : 0.0;
                const double safeFastMs = std::max(newFloorMs, std::max(std::clamp(g_mfg.emaUncappedRenderMs, 5.0, 22.0), gpuFloorMs));
                if (oldEma > safeFastMs + 0.5) {
                    g_mfg.emaGameBaseDtMs.store(safeFastMs, std::memory_order_relaxed);
                }
            }
            g_mfg.vrrNextProxyQpc = 0;
            upgradePacerReset(1);
        }
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); g_mfg.uiCfg = cfg; }
        g_mfg.dfgUpSinceTick = 0;
        g_mfg.dfgDownSinceTick = 0;
        g_mfg.dfgLastDownTick = 0;
        g_mfg.dfgDownBackoffMs = 2500ULL;
        g_mfg.dfgProbeBackoffMs = 10000ULL;
        g_mfg.dfgProbeReadySinceTick = 0;
        g_mfg.dfgLightSceneSinceTick = 0;
        g_mfg.dfgSwitchGraceUntilTick = nowTick + 2000ULL;
        g_mfg.dfgBlockedDownMult = 0;
        g_mfg.dfgProbeFailUtil = 0.0;
        saveSettingsToIni(cfg, curMult, multChanged);
    } else if (g_mfg.iniDirtyAtomic.load(std::memory_order_relaxed)) {
        flushPendingIniSave(false);
    }
    if (toggleBench) {
        bool nowRec = g_mfg.tele.toggleManualBenchmark();
        g_mfg.overlay.m_benchRecVisual = nowRec;
        g_mfg.overlay.notifyBenchState(nowRec);
    }

    const bool fgOn = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire) &&
                      (nowTick - g_mfg.lastFgDispatchTick.load(std::memory_order_acquire) < 500ULL);

    // 3. Compute effective VRR ceiling & target output FPS (0.0 = UNCAPPED when VRR_OFF!)
    const int effHz = (cfg.vrrMode == VRR_AUTO) ? (monHz >= 30 ? monHz : 144) : cfg.vrrManualHz;
    if (collectLog) {
        TelemetryEngine::CollectDiagSnapshot diag{};
        diag.isDirectSc         = false;
        diag.optiPluginHosted   = g_mfg.optiPluginHosted.load(std::memory_order_relaxed);
        diag.tearFreeMailbox    = g_mfg.tearFreeMailbox.load(std::memory_order_relaxed);
        diag.swapBufCount       = g_mfg.actualRealBufCount.load(std::memory_order_relaxed);
        diag.hudFixActive       = (g_mfg.hudFixEnabled && !g_mfg.hudFixFailed);
        diag.depthAwareLive     = g_mfg.depthAwareLive.load(std::memory_order_relaxed);
        diag.haloGuardLive      = g_mfg.fgGuardLive.load(std::memory_order_relaxed);
        diag.antiGhostLive      = g_mfg.antiGhostLive.load(std::memory_order_relaxed);
        diag.hudlessGuardStatus = g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed);
        diag.hudlessGuardTrips  = g_mfg.hudlessGuardTrips;
        diag.rdna2Int8Live      = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
        diag.neuralScalePct     = g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed);
        diag.totalPresents      = g_mfg.totalRealPresents.load(std::memory_order_relaxed);
        diag.totalFgDispatches  = g_mfg.dispatchedFrameSeq.load(std::memory_order_relaxed);
        diag.deviceRemovedHr    = g_mfg.presentDev ? g_mfg.presentDev->GetDeviceRemovedReason() : S_OK;
        {
            std::lock_guard<std::mutex> lk(g_mfg.mtx);
            for (const auto& kv : g_mfg.ctxPsos) {
                if (!kv.second) continue;
                for (uint32_t pi = 0; pi < EngineState::PSO_COUNT; ++pi) {
                    if (kv.second->set4k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned4k++;
                    if (kv.second->set8k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned8k++;
                }
                diag.pass190FailedMask4k |= kv.second->set4k.failedMask.load(std::memory_order_relaxed);
                diag.pass190FailedMask8k |= kv.second->set8k.failedMask.load(std::memory_order_relaxed);
            }
        }
        g_mfg.tele.triggerCollectLogSnapshot(
            cfg.selectedMode, curMult, fgOn,
            cfg.vrrMode, effHz, cfg.vrrManualHz, cfg.dfgAuto, cfg.dfgTargetFps, diag);
    }
    const double vrrMaxOutFps = (cfg.vrrMode == VRR_OFF)
        ? ((syncInterval > 0 || g_mfg.gameRequestedVsync.load(std::memory_order_acquire)) && monHz >= 30 ? ((double)monHz * 0.990) : 0.0)
        : ((double)effHz * 0.965); // e.g. 231.6 FPS @ 240Hz, 139.0 FPS @ 144Hz
    const double monFallbackOutFps = (monHz >= 30) ? ((double)monHz * 0.965) : (double)cfg.dfgTargetFps;
    // DFG scaling goal NEVER collapses to 0 when VRR=OFF:
    //   - DfgAuto=1 + VRR!=OFF -> fills VRR ceiling (e.g. 231.6 FPS @ 240Hz)
    //   - DfgAuto=1 + VRR==OFF -> scales toward active monitor refresh (without engaging VRR limiter unless VSync=1)
    //   - DfgAuto=0 (Fixed TGT) -> always targets & locks cfg.dfgTargetFps (even if VRR=OFF!)
    const double dfgGoalOutFps = (cfg.selectedMode == MODE_DFG)
        ? (cfg.dfgAuto ? ((vrrMaxOutFps >= 40.0) ? vrrMaxOutFps : monFallbackOutFps) : (double)cfg.dfgTargetFps)
        : vrrMaxOutFps;
    const double targetOutFps = (cfg.selectedMode == MODE_DFG)
        ? (cfg.dfgAuto ? vrrMaxOutFps : (double)cfg.dfgTargetFps)
        : vrrMaxOutFps;
    g_mfg.activeTargetOutFps.store(targetOutFps, std::memory_order_relaxed);

    // 4. Track BOTH CPU render time AND real hardware GPU 3D/Compute busy ratio (D3DKMT) for Dynamic MFG!
    pollGpuUtil(enterProxyQpc.QuadPart);
    // Only clamp origProxyPresent wait when VRR limiter is ACTUALLY sleeping (emaVrrWaitMs >= 0.5 ms);
    // when below VRR ceiling (GPU/CPU-bound), origProxyMs is real GPU/Anti-Lag-2 render wait!
    const double effProxyMs = (g_mfg.emaVrrWaitMs >= 0.5)
        ? std::min(g_mfg.lastOrigProxyMs, 2.5)
        : g_mfg.lastOrigProxyMs;
    const double rawRenderMs = gameEngineMs + effProxyMs;
    if (rawRenderMs > 1.0 && rawRenderMs < 80.0) {
        double alpha = (rawRenderMs > g_mfg.emaUncappedRenderMs) ? 0.25 : 0.10;
        g_mfg.emaUncappedRenderMs = g_mfg.emaUncappedRenderMs * (1.0 - alpha) + rawRenderMs * alpha;
    }

    // 5. Fixed-Multiplier Tier Auto-MFG (Auto 2x <-> 3x <-> 4x <-> 5x <-> 6x, MODE_DFG only):
    //    - Zero 10% base-preservation gap: steps UP cleanly whenever current tier N cannot sustain >=96% of target
    //      (locking flat at targetOutFps / N for 0.00ms jitter), and only steps DOWN when tier N-1 has >=103% headroom
    //      (+7% clean hysteresis -> zero ping-pong, zero mid-tier gap)!
    if (cfg.selectedMode == MODE_DFG && fgOn && dfgGoalOutFps >= 40.0 &&
        (nowTick >= g_mfg.dfgSwitchGraceUntilTick))
    {
        const double curBaseFps     = 1000.0 / std::max(2.0, g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed));
        const double cpuUncappedFps = 1000.0 / std::max(1.5, g_mfg.emaUncappedRenderMs);
        double rawBaseFps           = cpuUncappedFps;
        const bool haveGpu          = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed);
        const double gpuUtilNow     = g_mfg.emaGpuUtil.load(std::memory_order_relaxed);
        if (haveGpu) {
            // Track actual peak GPU utilization when uncapped (Async Compute / RT titles often saturate at 88-92%, not 100%).
            if (g_mfg.emaVrrWaitMs < 0.5 && gpuUtilNow >= 0.78) {
                double obsPeak = std::clamp(gpuUtilNow, 0.86, 1.0);
                g_mfg.dfgPeakBusyGpuUtil = g_mfg.dfgPeakBusyGpuUtil * 0.90 + obsPeak * 0.10;
            }
            const double normUtil       = (g_mfg.emaVrrWaitMs >= 0.5)
                ? (gpuUtilNow / std::clamp(g_mfg.dfgPeakBusyGpuUtil, 0.86, 1.0))
                : gpuUtilNow;
            const double effGpuUtil     = std::clamp(normUtil, 0.12, 1.0);
            const double gpuUncappedFps = curBaseFps / effGpuUtil;
            rawBaseFps = std::min(cpuUncappedFps, gpuUncappedFps);
        }
        // Only clamp rawBaseFps to curBaseFps when genuinely GPU-bound (>=78% GPU), preventing false 5x->6x spikes after VRR switches.
        if (g_mfg.emaVrrWaitMs < 0.5 && (!haveGpu || gpuUtilNow >= 0.78)) {
            rawBaseFps = std::min(rawBaseFps, curBaseFps * 1.03);
        }
        const double maxOutCur = rawBaseFps * (double)curMult;

        // Reset anti-ping-pong backoff after 1.5s lighter scene OR 20s cooldown so Auto never stays permanently frozen.
        if (g_mfg.dfgDownBackoffMs > 2500ULL || g_mfg.dfgProbeBackoffMs > 10000ULL || g_mfg.dfgBlockedDownMult != 0) {
            const bool cooldownExpired    = (g_mfg.dfgLastDownTick > 0) && ((nowTick - g_mfg.dfgLastDownTick) >= 20000ULL);
            const bool utilCollapsed      = haveGpu && (gpuUtilNow < 0.62);
            const bool utilClearBelowFail = haveGpu && (g_mfg.dfgProbeFailUtil > 0.10) &&
                (gpuUtilNow <= g_mfg.dfgProbeFailUtil - 0.10) && (gpuUtilNow < 0.80);
            const bool hugeHeadroom       = (curMult > 2) &&
                (rawBaseFps * (double)(curMult - 1) >= dfgGoalOutFps * 1.15);
            if (cooldownExpired || utilCollapsed || utilClearBelowFail || hugeHeadroom) {
                if (g_mfg.dfgLightSceneSinceTick == 0) g_mfg.dfgLightSceneSinceTick = nowTick;
                if (cooldownExpired || (nowTick - g_mfg.dfgLightSceneSinceTick >= 1500ULL)) {
                    g_mfg.dfgDownBackoffMs       = 2500ULL;
                    g_mfg.dfgProbeBackoffMs      = 10000ULL;
                    g_mfg.dfgBlockedDownMult     = 0;
                    g_mfg.dfgProbeFailUtil       = 0.0;
                    g_mfg.dfgLightSceneSinceTick = 0;
                }
            } else {
                g_mfg.dfgLightSceneSinceTick = 0;
            }
        } else {
            g_mfg.dfgLightSceneSinceTick = 0;
        }

        const double prevMultGoalRatio  = (rawBaseFps * (double)(curMult - 1)) / dfgGoalOutFps;
        // Speculative DVFS probe works BOTH under VRR cap (vrrWait >= 1.5ms) AND VRR=OFF when output overshoots goal by >=10%.
        const bool blockedAtCurMult = haveGpu && (g_mfg.dfgBlockedDownMult == curMult) &&
            (g_mfg.dfgProbeFailUtil > 0.10) && (gpuUtilNow >= g_mfg.dfgProbeFailUtil - 0.06);
        // Fixed-tier Step-Down: ONLY step down when (N-1) fully covers target with headroom (>=103%),
        // never dropping into a sub-target gap! Guard VRR-extrapolated step-down with !blockedAtCurMult.
        const bool vrrDirectBlocked     = (g_mfg.emaVrrWaitMs >= 1.0) && blockedAtCurMult;
        const bool directDownReady      = (curMult > 2) && !vrrDirectBlocked && (prevMultGoalRatio >= 1.03);
        const bool canProbeOut = (g_mfg.emaVrrWaitMs >= 1.5) ||
            (cfg.vrrMode == VRR_OFF && (curBaseFps * (double)curMult >= dfgGoalOutFps * 1.10));
        const bool vrrOffOverTarget = (cfg.vrrMode == VRR_OFF) &&
            (curBaseFps * (double)curMult >= dfgGoalOutFps * 1.12);
        const bool probeEligible = (curMult > 2) && canProbeOut &&
            (!haveGpu || gpuUtilNow < 0.90 || vrrOffOverTarget) &&
            (prevMultGoalRatio >= 0.98) &&
            !blockedAtCurMult;
        if (probeEligible) {
            if (g_mfg.dfgProbeReadySinceTick == 0) g_mfg.dfgProbeReadySinceTick = nowTick;
        } else {
            g_mfg.dfgProbeReadySinceTick = 0;
        }
        const uint64_t probeDelayMs = std::max<uint64_t>(g_mfg.dfgProbeBackoffMs, g_mfg.dfgDownBackoffMs);
        const bool probeDownReady = probeEligible &&
            (nowTick - g_mfg.dfgProbeReadySinceTick >= probeDelayMs) &&
            (nowTick - g_mfg.dfgLastSwitchTick >= probeDelayMs);

        // Fixed-tier Step-UP (no 10% base-preservation gap -> locks flat at targetOutFps with 0.00ms jitter):
        //   1) Ignore Step-UP for 2000 ms after any >100 ms game loading/shader hitch.
        //   2) Step up whenever current tier cannot hold >=96% of target AND next tier base stays >=25 FPS.
        const bool recentStall         = (g_mfg.dfgLastStallTick > 0) && ((nowTick - g_mfg.dfgLastStallTick) < 2000ULL);
        const int nextMult             = curMult + 1;
        const double cappedBaseAtNext  = dfgGoalOutFps / (double)nextMult;
        const bool baseFloorOk         = (cappedBaseAtNext >= 25.0);
        const bool vrrOffAlreadyFull   = (cfg.vrrMode == VRR_OFF) && (curBaseFps * (double)curMult >= dfgGoalOutFps * 0.96);
        if (curMult < 6 && !recentStall && maxOutCur < dfgGoalOutFps * 0.96 && baseFloorOk && !vrrOffAlreadyFull) {
            if (g_mfg.dfgUpSinceTick == 0) g_mfg.dfgUpSinceTick = nowTick;
            g_mfg.dfgDownSinceTick = 0;
            if ((nowTick - g_mfg.dfgUpSinceTick >= 850ULL) && (nowTick - g_mfg.dfgLastSwitchTick >= 1200ULL)) {
                int idealMult = std::clamp((int)std::ceil((dfgGoalOutFps * 0.98) / std::max(20.0, rawBaseFps)), curMult + 1, 6);
                while (idealMult > curMult + 1 && ((dfgGoalOutFps / (double)idealMult) < 25.0)) {
                    idealMult--;
                }
                int newMult = (maxOutCur < dfgGoalOutFps * 0.75) ? idealMult : std::min(curMult + 1, 6);
                if (g_mfg.dfgLastDownTick > 0 && (nowTick - g_mfg.dfgLastDownTick) < 20000ULL) {
                    g_mfg.dfgDownBackoffMs  = std::min<uint64_t>(12000ULL, g_mfg.dfgDownBackoffMs * 2ULL);
                    g_mfg.dfgProbeBackoffMs = std::min<uint64_t>(24000ULL, (g_mfg.dfgProbeBackoffMs * 3ULL) / 2ULL);
                    if (g_mfg.dfgPreProbeUtil > 0.10) {
                        if (g_mfg.dfgBlockedDownMult == newMult && g_mfg.dfgProbeFailUtil > 0.10)
                            g_mfg.dfgProbeFailUtil = std::min(g_mfg.dfgProbeFailUtil, g_mfg.dfgPreProbeUtil);
                        else
                            g_mfg.dfgProbeFailUtil = g_mfg.dfgPreProbeUtil;
                    }
                    g_mfg.dfgBlockedDownMult = newMult;
                }
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] DFG: Step UP %dx -> %dx (estBase=%.1f FPS, curBase=%.1f, capBase=%.1f, gpu=%.0f%%, cpu=%.1f, goalOut=%.1f FPS, backoff=%llums, probe=%llums)\n",
                        curMult, newMult, rawBaseFps, curBaseFps, dfgGoalOutFps / (double)newMult, haveGpu ? (gpuUtilNow * 100.0) : -1.0,
                        cpuUncappedFps, dfgGoalOutFps, (unsigned long long)g_mfg.dfgDownBackoffMs,
                        (unsigned long long)g_mfg.dfgProbeBackoffMs);
                }
                curMult = newMult;
                g_mfg.multiplier.store(curMult, std::memory_order_release);
                g_mfg.haveRealTarget = false;
                upgradePacerReset(1);
                g_mfg.dfgLastSwitchTick = nowTick;
                g_mfg.dfgUpSinceTick = 0;
                g_mfg.dfgProbeReadySinceTick = 0;
                g_mfg.dfgLightSceneSinceTick = 0;
            }
        } else if (directDownReady || probeDownReady) {
            if (g_mfg.dfgDownSinceTick == 0) g_mfg.dfgDownSinceTick = nowTick;
            g_mfg.dfgUpSinceTick = 0;
            const bool fireDirect = directDownReady &&
                (nowTick - g_mfg.dfgDownSinceTick >= g_mfg.dfgDownBackoffMs) &&
                (nowTick - g_mfg.dfgLastSwitchTick >= g_mfg.dfgDownBackoffMs);
            if (fireDirect || probeDownReady) {
                int newMult = curMult - 1;
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] DFG: Step DOWN (%s) %dx -> %dx (estBase=%.1f FPS, curBase=%.1f, vrrWait=%.1fms, gpu=%.0f%%, cpu=%.1f, goalOut=%.1f FPS)\n",
                        fireDirect ? "direct" : "dvfs-probe", curMult, newMult, rawBaseFps, curBaseFps,
                        g_mfg.emaVrrWaitMs, haveGpu ? (gpuUtilNow * 100.0) : -1.0, cpuUncappedFps, dfgGoalOutFps);
                }
                curMult = newMult;
                g_mfg.multiplier.store(curMult, std::memory_order_release);
                g_mfg.haveRealTarget = false;
                upgradePacerReset(1);
                g_mfg.dfgLastSwitchTick = nowTick;
                g_mfg.dfgLastDownTick = nowTick;
                g_mfg.dfgPreProbeUtil = haveGpu ? gpuUtilNow : 0.0;
                g_mfg.dfgDownSinceTick = 0;
                g_mfg.dfgProbeReadySinceTick = 0;
                g_mfg.dfgLightSceneSinceTick = 0;
            }
        } else {
            g_mfg.dfgUpSinceTick = 0;
            g_mfg.dfgDownSinceTick = 0;
        }
    }

    // 6. Phase-Locked VRR / DFG Base-FPS Limiter (keeps output locked to targetOutFps with 0.00 ms jitter!)
    const bool capActive = fgOn && targetOutFps >= 30.0 && g_mfg.qpcFreq.QuadPart > 0 &&
                           (cfg.selectedMode == MODE_DFG || curMult >= 2);
    double vrrWaitMs = 0.0;
    if (capActive) {
        const double minBaseDtMs  = (1000.0 * (double)curMult) / targetOutFps;
        const int64_t minTicks    = (int64_t)(minBaseDtMs * qpcMs);
        const double maxVrrWaitMs = std::clamp(minBaseDtMs * 1.25, 40.0, 125.0);
        LARGE_INTEGER curQ{};
        QueryPerformanceCounter(&curQ);
        if (g_mfg.vrrNextProxyQpc > 0) {
            int64_t targetQ = g_mfg.vrrNextProxyQpc + minTicks;
            if (curQ.QuadPart < targetQ) {
                double wMs = double(targetQ - curQ.QuadPart) / qpcMs;
                if (wMs > 0.05 && wMs < maxVrrWaitMs) {
                    LARGE_INTEGER vw0 = curQ;
                    hybridWaitUntil(targetQ, wMs);
                    QueryPerformanceCounter(&curQ);
                    vrrWaitMs = double(curQ.QuadPart - vw0.QuadPart) / qpcMs;
                } else {
                    targetQ = curQ.QuadPart;
                }
            }
            const int64_t maxCatchupTicks = std::min<int64_t>(minTicks / 16, (int64_t)(1.0 * qpcMs));
            if (targetQ < curQ.QuadPart - maxCatchupTicks) {
                targetQ = curQ.QuadPart;
            }
            g_mfg.vrrNextProxyQpc = targetQ;
        } else {
            g_mfg.vrrNextProxyQpc = curQ.QuadPart;
        }
    } else {
        g_mfg.vrrNextProxyQpc = 0;
    }
    g_mfg.emaVrrWaitMs = g_mfg.emaVrrWaitMs * 0.80 + vrrWaitMs * 0.20;
    g_mfg.atomicVrrWaitMs.store((float)std::max(g_mfg.emaVrrWaitMs, vrrWaitMs), std::memory_order_relaxed);

    // 3. Measure TRUE game base frame time on Game Thread (zero feedback loop from Present Thread sleeps!)
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dtMs = 0.0;
    if (g_mfg.lastGamePresentQpc > 0 && g_mfg.qpcFreq.QuadPart > 0) {
        dtMs = double(now.QuadPart - g_mfg.lastGamePresentQpc) / qpcMs;
        if (dtMs >= 100.0 || gameEngineMs >= 100.0) {
            g_mfg.dfgLastStallTick = nowTick;
        }
        // Update pacing EMA symmetrically for normal frames (< 100 ms; ignores 1-2 frame loading/shader/traversal hitches!)
        // Symmetric alpha prevents downward bias under +-3ms GPU variance (which previously inflated DFG curBaseFps +11%!).
        if (dtMs > 2.0 && dtMs < 100.0) {
            double oldEma = g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed);
            const bool rawSpike = (oldEma >= 4.0 && dtMs > oldEma * 2.2 && dtMs > 45.0);
            bool isHitchSpike = false;
            if (rawSpike) {
                if (++g_mfg.emaHitchStreak <= 2) {
                    isHitchSpike = true;
                }
            } else {
                g_mfg.emaHitchStreak = 0;
            }
            if (!isHitchSpike) {
                double ema = oldEma * 0.85 + dtMs * 0.15;
                g_mfg.emaGameBaseDtMs.store(ema, std::memory_order_relaxed);
            }
        }
        // Always update overlay telemetry (even during stalls up to 1000 ms, and down to 0.25 ms matching outDtMs!) so overlay NEVER lies!
        if (dtMs > 0.25 && dtMs < 1000.0) {
            double dispAlpha = (dtMs > 45.0) ? 0.30 : 0.15;
            g_mfg.dispEmaBaseDtMs = g_mfg.dispEmaBaseDtMs * (1.0 - dispAlpha) + dtMs * dispAlpha;
            g_mfg.prevGameDtMs = dtMs;

            const bool fgCfgOn = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire);
            const int mShow = fgCfgOn ? curMult : 1;
            float baseFps = (float)(1000.0 / g_mfg.dispEmaBaseDtMs);
            g_mfg.liveBaseMs.store((float)g_mfg.dispEmaBaseDtMs, std::memory_order_relaxed);
            g_mfg.liveBaseFps.store(baseFps, std::memory_order_relaxed);
            g_mfg.liveOutFps.store(baseFps * (float)mShow, std::memory_order_relaxed);
            g_mfg.liveOutMs.store((float)(g_mfg.dispEmaBaseDtMs / (double)mShow), std::memory_order_relaxed);

            // Feed comprehensive per-mode session & F7 telemetry (captures BOTH FG=OFF and FG=ON!)
            g_mfg.tele.recordBaseFrame(
                fgOn, cfg.selectedMode, curMult,
                (float)dtMs, (float)rawRenderMs,
                g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
                (float)vrrWaitMs, syncInterval);
        }
    }
    g_mfg.lastGamePresentQpc = now.QuadPart;

    // 4. Invoke AMD's origProxyPresent (which may invoke fgCallback -> dispatchFrameGenMfg);
    //    we track dispatches via monotonic atomic sequence so manual pre-Present or async dispatches are never lost!
    //    Auto-bypass in-game VSync (syncInterval > 0) on proxySC while FG is active so AMD's internal SwapChain
    //    never deadlocks/caps high-multiplier MFG (5x/6x) at 240Hz/N; handleRealPresent preserves Tear-Free Mailbox!
    g_mfg.gameRequestedVsync.store(syncInterval > 0, std::memory_order_release);
    const bool fseBlocked = g_mfg.realScIsFullscreen.load(std::memory_order_acquire) &&
                            !g_mfg.realScCanTear.load(std::memory_order_acquire);
    const bool bypassProxyVsync = fgOn && (curMult >= 2) && (syncInterval > 0) && !fseBlocked;
    const UINT proxySi = bypassProxyVsync ? 0u : syncInterval;
    const UINT proxyFl = bypassProxyVsync ? (flags & ~DXGI_PRESENT_ALLOW_TEARING) : flags;
    LARGE_INTEGER p0{}, p1{};
    QueryPerformanceCounter(&p0);
    HRESULT hr = callOrigWith(proxySi, proxyFl);
    QueryPerformanceCounter(&p1);
    g_mfg.lastProxyExitQpc = p1.QuadPart;
    const double origProxyMs = double(p1.QuadPart - p0.QuadPart) / qpcMs;
    g_mfg.lastOrigProxyMs = origProxyMs;
    g_mfg.atomicOrigProxyMs.store((float)origProxyMs, std::memory_order_relaxed);
    const uint64_t curDispSeq = g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire);
    const uint64_t prevDispSeq = g_mfg.lastSeenDispatchSeq.exchange(curDispSeq, std::memory_order_acq_rel);
    const bool frameDispatched = (curDispSeq != prevDispSeq);

    // Stall profiler: log significant stalls (> stallLogThreshMs), and reset AMD's pacer ring only on major pauses (> stallResetThreshMs)
    const double vrrPeriodMs = (capActive && targetOutFps >= 30.0) ? ((1000.0 * (double)curMult) / targetOutFps) : 0.0;
    const double stallLogThreshMs   = std::max(65.0,  vrrPeriodMs * 1.45);
    const double stallResetThreshMs = std::max(120.0, vrrPeriodMs * 1.80);
    const bool isVrrDominated = capActive && (vrrWaitMs > 0.0) && (gameEngineMs < 4.0) && (dtMs <= std::max(stallResetThreshMs, vrrPeriodMs * 1.35));
    if (fgOn && !isVrrDominated && (dtMs > stallLogThreshMs || origProxyMs > 40.0) && (nowTick - g_mfg.lastAutoResetTick > 2500ULL)) {
        g_mfg.lastAutoResetTick = nowTick;
        const float gpuNow = g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed);
        const double dispMs = g_mfg.lastDispatchMs.load(std::memory_order_relaxed);
        const bool isPsoCompileStall = (dispMs > 30.0);
        const bool lockedProxyStall = (origProxyMs > 35.0 && gameEngineMs < 4.0 && gpuNow > 1.0f && gpuNow < 75.0f);
        if (origProxyMs > 250.0 || lockedProxyStall) {
            g_mfg.requestPacerReset.store(2, std::memory_order_release);
        } else if (origProxyMs > 60.0 || isPsoCompileStall || dtMs > stallResetThreshMs) {
            // Game-side hitch, transient AL2 stall, or lazy PSO compile: NEVER hard-zero
            // amdBaseTicks/amdDelay1Ticks (req=2), which collapses the next frame's subDt to 1.5-2.6ms
            // and triggers secondary G0 spikes / DXGI backpressure stalls!
            upgradePacerReset(1);
        }
        UINT64 pqLag = 0;
        if (g_mfg.fence) {
            UINT64 done = g_mfg.fence->GetCompletedValue();
            pqLag = (g_mfg.fenceVal > done) ? (g_mfg.fenceVal - done) : 0;
        }
        double blitWait = g_mfg.maxBlitWaitMs.exchange(0.0, std::memory_order_relaxed);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG-STALL(%dx): dt=%.1fms | gameMs=%.1fms vrrMs=%.1fms origProxyMs=%.1fms dispMs=%.2fms | pqLag=%llu blitWait=%.1fms\n",
                curMult, dtMs, gameEngineMs, vrrWaitMs, origProxyMs, dispMs, (unsigned long long)pqLag, blitWait);
        }
    }

    // 4. If FG was OFF / menu (dispatchFrameGenMfg was NOT called), keep FIFO clean!
    //    NEVER push unpaired {false, 1} entries while fgOn == true: under Async=ON or during a worker stall/PSO compile,
    //    proxySC->Present() returns before the worker increments dispatchedFrameSeq; pushing {false, 1} here would shift
    //    presentQueueFifo off-by-one and permanently invert G0/R phase (double-sleeping amdD1 -> 8 FPS death spiral!).
    if (hr == S_OK && !(flags & DXGI_PRESENT_TEST) && !frameDispatched && !fgOn) {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseInvertStreak = 0;
    }

    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_ProxyPresent(IDXGISwapChain* sc, UINT si, UINT fl) {
    return handleProxyPresent(sc, si, fl, nullptr);
}
static HRESULT STDMETHODCALLTYPE hook_ProxyPresent1(IDXGISwapChain1* sc, UINT si, UINT fl, const DXGI_PRESENT_PARAMETERS* p) {
    return handleProxyPresent(sc, si, fl, p);
}

// ============================================================================
// Deep GPU-Complete + Pixel-Diff + DXGI Scanout Diagnostic (EnablePacingStats=1)
// ============================================================================
static DWORD WINAPI diagGpuWatcherThread(LPVOID) {
    const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
    int64_t prevCpuQpc = 0;
    int64_t prevGpuQpc = 0;
    UINT    prevPres   = 0;
    UINT    prevRef    = 0;
    int64_t winStartQpc = 0;
    UINT    winStartPres = 0;
    UINT    winStartRef  = 0;
    uint64_t winFrames   = 0;
    double   winSumGpuLag = 0.0;
    double   winMinGpuDtGen = 999.0;
    double   winMaxGpuDtGen = 0.0;
    int      winClumpedGen = 0;
    int      winTotalGen   = 0;
    uint64_t sampleNum = 0;

    while (!g_mfg.diagGpuStop.load(std::memory_order_acquire)) {
        uint64_t ri = g_mfg.diagGpuRead.load(std::memory_order_relaxed);
        uint64_t wi = g_mfg.diagGpuWrite.load(std::memory_order_acquire);
        if (ri >= wi) {
            Sleep(1);
            continue;
        }
        if (wi - ri > EngineState::DIAG_GPU_CAP - 4u) {
            ri = wi - (EngineState::DIAG_GPU_CAP - 4u);
            g_mfg.diagGpuRead.store(ri, std::memory_order_release);
        }
        const auto e = g_mfg.diagGpuRing[ri & (EngineState::DIAG_GPU_CAP - 1u)];
        g_mfg.diagGpuRead.store(ri + 1, std::memory_order_release);

        if (!g_mfg.diagGpuFence || !g_mfg.diagGpuEvt) break;
        if (g_mfg.diagGpuFence->GetCompletedValue() < e.fenceVal) {
            if (FAILED(g_mfg.diagGpuFence->SetEventOnCompletion(e.fenceVal, g_mfg.diagGpuEvt))) continue;
            DWORD w = WaitForSingleObject(g_mfg.diagGpuEvt, 100);
            if (w != WAIT_OBJECT_0 || g_mfg.diagGpuStop.load(std::memory_order_acquire)) continue;
        }
        LARGE_INTEGER gq{};
        QueryPerformanceCounter(&gq);
        const double cpuDt  = (prevCpuQpc > 0) ? (double(e.cpuQpc - prevCpuQpc) / qpcMs) : 0.0;
        const double gpuDt  = (prevGpuQpc > 0) ? (double(gq.QuadPart - prevGpuQpc) / qpcMs) : 0.0;
        const double gpuLag = double(gq.QuadPart - e.cpuQpc) / qpcMs;
        const int dPres = (prevPres > 0 && e.presCnt >= prevPres) ? (int)(e.presCnt - prevPres) : 0;
        const int dRef  = (prevRef  > 0 && e.syncRef >= prevRef)  ? (int)(e.syncRef - prevRef)  : 0;
        prevCpuQpc = e.cpuQpc;
        prevGpuQpc = gq.QuadPart;
        prevPres   = e.presCnt;
        prevRef    = e.syncRef;
        sampleNum++;

        if (winStartQpc == 0 && prevPres > 0 && prevRef > 0) {
            winStartQpc  = gq.QuadPart;
            winStartPres = e.presCnt;
            winStartRef  = e.syncRef;
            winFrames    = 0;
            winSumGpuLag = 0.0;
            winMinGpuDtGen = 999.0;
            winMaxGpuDtGen = 0.0;
            winClumpedGen = 0;
            winTotalGen   = 0;
        }
        if (winStartQpc == 0) continue;
        winFrames++;
        winSumGpuLag += gpuLag;
        if (e.kind > 0 && gpuDt > 0.0) {
            winTotalGen++;
            if (gpuDt < winMinGpuDtGen) winMinGpuDtGen = gpuDt;
            if (gpuDt > winMaxGpuDtGen) winMaxGpuDtGen = gpuDt;
            if (gpuDt < 0.75) winClumpedGen++;
        }

        // Print 12 consecutive frames every 400 samples + first 30 drop spikes (>=14ms or gpuLag>=8ms), then summarize every 100!
        static int sSpikeLogs = 0;
        static int sSpikeSuppressed = 0;
        const bool isPeriodic = ((sampleNum % 400ULL) >= 1ULL && (sampleNum % 400ULL) <= 12ULL);
        const bool rawSpike = (sampleNum > 30ULL && (gpuDt >= 14.0 || cpuDt >= 14.0 || gpuLag >= 8.0));
        bool isSpike = false;
        if (rawSpike) {
            if (sSpikeLogs < 30 || (sSpikeSuppressed >= 99)) {
                isSpike = true;
                sSpikeSuppressed = 0;
            } else {
                sSpikeSuppressed++;
            }
        }
        if (g_mfg.log && (isPeriodic || isSpike)) {
            if (isSpike && !isPeriodic) sSpikeLogs++;
            static const char* kNames[6] = { "R ", "G0", "G1", "G2", "G3", "G4" };
            const char* nm = (e.kind >= 0 && e.kind < 6) ? kNames[e.kind] : "??";
            g_mfg.log("[RDNA-MLFG] [%s] #%llu (%dx) %s | cpuDt=%5.2fms gpuDt=%5.2fms gpuLag=%6.2fms | dxgiPres=%u(+%d) dxgiRef=%u(+%d)\n",
                isSpike ? "DROP-SPIKE" : "GPU-PACING",
                (unsigned long long)sampleNum, e.mult, nm, cpuDt, gpuDt, gpuLag, e.presCnt, dPres, e.syncRef, dRef);
        }

        const double winSec = double(gq.QuadPart - winStartQpc) / (qpcMs * 1000.0);
        if (winSec >= 2.0 && winFrames >= 30 && g_mfg.log) {
            const double dxgiPresFps = (e.presCnt >= winStartPres) ? (double(e.presCnt - winStartPres) / winSec) : 0.0;
            const double dxgiRefHz   = (e.syncRef >= winStartRef)  ? (double(e.syncRef - winStartRef)  / winSec) : 0.0;
            g_mfg.log("[RDNA-MLFG] [GPU-SUMMARY] %.1fs (%llu f, %dx): avgGpuLag=%.2fms | genGpuDt min=%.2fms max=%.2fms clumped(<0.75ms)=%d/%d | DXGI scanout=%.1f pres/s, monitor=%.1f ref/s\n",
                winSec, (unsigned long long)winFrames, e.mult, winSumGpuLag / (double)winFrames,
                (winTotalGen > 0) ? winMinGpuDtGen : 0.0, winMaxGpuDtGen, winClumpedGen, winTotalGen,
                dxgiPresFps, dxgiRefHz);
            winStartQpc = gq.QuadPart;
            winStartPres = e.presCnt;
            winStartRef = e.syncRef;
            winFrames = 0;
            winSumGpuLag = 0.0;
            winMinGpuDtGen = 999.0;
            winMaxGpuDtGen = 0.0;
            winClumpedGen = 0;
            winTotalGen = 0;
        }
    }
    return 0;
}

static void diagRecordPresent(IDXGISwapChain* sc, int kind, int mult) {
    if (!g_mfg.pacingDiagEnabled || !g_mfg.presentDev || !g_mfg.presentQueue) return;
    if (!g_mfg.diagGpuFence) {
        if (FAILED(g_mfg.presentDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.diagGpuFence)))) return;
        g_mfg.diagGpuEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_mfg.diagGpuStop.store(false, std::memory_order_release);
        g_mfg.diagGpuThread = CreateThread(nullptr, 0, diagGpuWatcherThread, nullptr, 0, nullptr);
    }
    const uint64_t fv = ++g_mfg.diagGpuFenceSeq;
    g_mfg.presentQueue->Signal(g_mfg.diagGpuFence, fv);
    LARGE_INTEGER cq{};
    QueryPerformanceCounter(&cq);
    DXGI_FRAME_STATISTICS fs{};
    UINT pCnt = 0, sRef = 0;
    int64_t sQpc = 0;
    if (sc && SUCCEEDED(sc->GetFrameStatistics(&fs))) {
        pCnt = fs.PresentCount;
        sRef = fs.SyncRefreshCount;
        sQpc = fs.SyncQPCTime.QuadPart;
    }
    const uint64_t wi = g_mfg.diagGpuWrite.load(std::memory_order_relaxed);
    g_mfg.diagGpuRing[wi & (EngineState::DIAG_GPU_CAP - 1u)] = { fv, cq.QuadPart, kind, mult, pCnt, sRef, sQpc };
    g_mfg.diagGpuWrite.store(wi + 1, std::memory_order_release);
}

static bool diagCaptureCenterPatch(ID3D12Resource* bb, int slot, D3D12_RESOURCE_STATES curState = D3D12_RESOURCE_STATE_PRESENT) {
    if (!g_mfg.pacingDiagEnabled || !bb || slot < 0 || slot > 4 || !g_mfg.presentDev || !g_mfg.presentQueue) return false;
    D3D12_RESOURCE_DESC bd = bb->GetDesc();
    DXGI_FORMAT fmt = hudFixStripSrgb(bd.Format);
    if ((fmt != DXGI_FORMAT_R8G8B8A8_UNORM && fmt != DXGI_FORMAT_B8G8R8A8_UNORM && fmt != DXGI_FORMAT_R10G10B10A2_UNORM) || bd.Width < 128 || bd.Height < 128) return false;
    g_mfg.diagPixFmt = fmt;
    if (!g_mfg.diagPixBuf) {
        D3D12_HEAP_PROPERTIES rhp = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 5ULL * 64ULL * 256ULL;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_mfg.presentDev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_mfg.diagPixBuf)))) {
            return false;
        }
    }
    uint32_t cmdSlot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(cmdSlot);
    D3D12_RESOURCE_BARRIER b1{};
    b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1.Transition = { bb, 0, curState, D3D12_RESOURCE_STATE_COPY_SOURCE };
    cl->ResourceBarrier(1, &b1);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = bb;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = g_mfg.diagPixBuf;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint.Offset = (UINT64)slot * 64ULL * 256ULL;
    dstLoc.PlacedFootprint.Footprint.Format = fmt;
    dstLoc.PlacedFootprint.Footprint.Width = 64;
    dstLoc.PlacedFootprint.Footprint.Height = 64;
    dstLoc.PlacedFootprint.Footprint.Depth = 1;
    dstLoc.PlacedFootprint.Footprint.RowPitch = 256;

    UINT cx = (UINT)(bd.Width / 2ULL) - 32u;
    UINT cy = (bd.Height / 2u) - 32u;
    D3D12_BOX box = { cx, cy, 0, cx + 64u, cy + 64u, 1 };
    cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &box);

    D3D12_RESOURCE_BARRIER b2{};
    b2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2.Transition = { bb, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, curState };
    cl->ResourceBarrier(1, &b2);

    submitPresentCmdAsync(cmdSlot);
    g_mfg.diagPixFenceVal = g_mfg.fenceVal;
    return true;
}

static void diagMaybeFlushPixDiff() {
    if (!g_mfg.pacingDiagEnabled || g_mfg.diagPixPhase != 3 || !g_mfg.diagPixBuf || !g_mfg.fence) return;
    if (g_mfg.fence->GetCompletedValue() < g_mfg.diagPixFenceVal) return;
    const uint8_t* ptr = nullptr;
    D3D12_RANGE rr = { 0, 5ULL * 64ULL * 256ULL };
    if (SUCCEEDED(g_mfg.diagPixBuf->Map(0, &rr, (void**)&ptr)) && ptr) {
        auto calcDiff = [&](int sA, int sB, double& outMad, double& outChgPct) {
            const uint8_t* a = ptr + (size_t)sA * 64u * 256u;
            const uint8_t* b = ptr + (size_t)sB * 64u * 256u;
            const bool is10Bit = (g_mfg.diagPixFmt == DXGI_FORMAT_R10G10B10A2_UNORM);
            double sum = 0.0;
            int chg = 0;
            for (int i = 0; i < 64 * 64; ++i) {
                int dr, dg, db;
                if (is10Bit) {
                    uint32_t pa = ((const uint32_t*)a)[i];
                    uint32_t pb = ((const uint32_t*)b)[i];
                    dr = abs((int)((pa & 0x3FFu) >> 2) - (int)((pb & 0x3FFu) >> 2));
                    dg = abs((int)(((pa >> 10) & 0x3FFu) >> 2) - (int)(((pb >> 10) & 0x3FFu) >> 2));
                    db = abs((int)(((pa >> 20) & 0x3FFu) >> 2) - (int)(((pb >> 20) & 0x3FFu) >> 2));
                } else {
                    dr = abs((int)a[i * 4 + 0] - (int)b[i * 4 + 0]);
                    dg = abs((int)a[i * 4 + 1] - (int)b[i * 4 + 1]);
                    db = abs((int)a[i * 4 + 2] - (int)b[i * 4 + 2]);
                }
                sum += (double)(dr + dg + db) / 3.0;
                if (dr > 2 || dg > 2 || db > 2) chg++;
            }
            outMad    = sum / (64.0 * 64.0);
            outChgPct = (100.0 * (double)chg) / (64.0 * 64.0);
        };
        double madRR = 0, chgRR = 0;
        double madRG0 = 0, chgRG0 = 0;
        double madG0R = 0, chgG0R = 0;
        double madG0G1 = 0, chgG0G1 = 0;
        double madG0Raw = 0, chgG0Raw = 0;
        calcDiff(0, 3, madRR, chgRR);
        calcDiff(0, 1, madRG0, chgRG0);
        calcDiff(1, 3, madG0R, chgG0R);
        if (g_mfg.diagPixHaveG1) calcDiff(1, 2, madG0G1, chgG0G1);
        if (g_mfg.diagPixHaveRaw) calcDiff(1, 4, madG0Raw, chgG0Raw);
        D3D12_RANGE wr = { 0, 0 };
        g_mfg.diagPixBuf->Unmap(0, &wr);
        if (g_mfg.log) {
            if (g_mfg.diagPixHaveG1 && g_mfg.diagPixHaveRaw) {
                g_mfg.log("[RDNA-MLFG] [PIX-DIFF] center 64x64 (%dx): Rprev->Rn=%.2f(%.0f%%) | Rprev->G0=%.2f(%.0f%%) | G0->Rn=%.2f(%.0f%%) | G0->G1=%.2f(%.0f%%) | G0->Raw=%.2f(%.0f%%)\n",
                    g_mfg.diagPixMult, madRR, chgRR, madRG0, chgRG0, madG0R, chgG0R, madG0G1, chgG0G1, madG0Raw, chgG0Raw);
            } else if (g_mfg.diagPixHaveG1) {
                g_mfg.log("[RDNA-MLFG] [PIX-DIFF] center 64x64 (%dx): Rprev->Rn=%.2f(%.0f%%) | Rprev->G0=%.2f(%.0f%%) | G0->Rn=%.2f(%.0f%%) | G0->G1=%.2f(%.0f%%)\n",
                    g_mfg.diagPixMult, madRR, chgRR, madRG0, chgRG0, madG0R, chgG0R, madG0G1, chgG0G1);
            } else {
                g_mfg.log("[RDNA-MLFG] [PIX-DIFF] center 64x64 (%dx): Rprev->Rn=%.2f(%.0f%%) | Rprev->G0=%.2f(%.0f%%) | G0->Rn=%.2f(%.0f%%)\n",
                    g_mfg.diagPixMult, madRR, chgRR, madRG0, chgRG0, madG0R, chgG0R);
            }
        }
    }
    g_mfg.diagPixPhase = 0;
    g_mfg.diagPixHaveG1 = false;
    g_mfg.diagPixHaveRaw = false;
}

static void fifoSyncMaybeCapture(ID3D12Resource* bb0, int curSlot) {
    if (g_mfg.fifoSyncPending || !bb0 || curSlot < 0 || curSlot >= RING_SLOTS) return;
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire) || !hudFixWanted()) return;
    if (!g_mfg.presentDev || !g_mfg.presentQueue) return;
    if (g_mfg.fifoSyncCooldown > 0) { g_mfg.fifoSyncCooldown--; return; }

    D3D12_RESOURCE_DESC bd = bb0->GetDesc();
    DXGI_FORMAT fmt = hudFixStripSrgb(bd.Format);
    if ((fmt != DXGI_FORMAT_R8G8B8A8_UNORM && fmt != DXGI_FORMAT_B8G8R8A8_UNORM && fmt != DXGI_FORMAT_R10G10B10A2_UNORM) ||
        bd.Width < 128 || bd.Height < 128) return;
    if ((UINT)bd.Width != g_mfg.extraW || bd.Height != g_mfg.extraH || fmt != hudFixStripSrgb(g_mfg.extraFmt)) return;

    const bool doFullScan = g_mfg.fifoSyncFullScan;
    g_mfg.fifoSyncFullScan = false;

    uint32_t validMask = 0;
    int validCount = 0;
    if (!doFullScan) {
        // Stage 1 (normal path): capture ONLY bb0 and g0RawRing[curSlot] (same slot submitHudFix reads on presentQueue).
        if (!g_mfg.g0RawRing[curSlot] || !g_mfg.g0RawFilled[curSlot].load(std::memory_order_acquire)) return;
        validMask = (1u << curSlot);
        validCount = 1;
    } else {
        // Stage 2 (mismatch recovery): scan safe g0RawRing slots, skipping any slot potentially active on Async Compute.
        const int activeDispSlot = g_mfg.curDispatchSlot;
        const bool isAsync = g_mfg.curAllowAsync.load(std::memory_order_acquire);
        const int newestWriteSlot = (int)((g_mfg.writeSlotSeq.load(std::memory_order_acquire) + (uint64_t)RING_SLOTS - 1ULL) % (uint64_t)RING_SLOTS);
        for (int s = 0; s < RING_SLOTS; ++s) {
            if (!g_mfg.g0RawRing[s] || !g_mfg.g0RawFilled[s].load(std::memory_order_acquire)) continue;
            if (s != curSlot) {
                if (s == activeDispSlot) continue;
                if (isAsync && s == newestWriteSlot) continue;
            }
            validMask |= (1u << s);
            validCount++;
        }
        if (validCount < 2 || ((validMask & (1u << curSlot)) == 0u)) return;
    }

    uint64_t snapEpoch = 0;
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        snapEpoch = g_mfg.fifoEpoch;
    }

    constexpr UINT64 PATCH_BYTES = 32ULL * 256ULL;
    if (!g_mfg.fifoSyncBuf) {
        D3D12_HEAP_PROPERTIES rhp = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = (UINT64)(1 + RING_SLOTS) * PATCH_BYTES;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_mfg.presentDev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_mfg.fifoSyncBuf)))) {
            g_mfg.fifoSyncCooldown = 120;
            return;
        }
    }

    uint32_t cmdSlot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(cmdSlot);
    D3D12_RESOURCE_BARRIER bIn[1 + RING_SLOTS] = {};
    UINT nB = 0;
    bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bIn[nB++].Transition = { bb0, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
    for (int s = 0; s < RING_SLOTS; ++s) {
        if ((validMask & (1u << s)) == 0u) continue;
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = { g_mfg.g0RawRing[s], 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE };
    }
    cl->ResourceBarrier(nB, bIn);

    UINT cx = (UINT)(bd.Width / 2ULL) - 16u;
    UINT cy = (UINT)(bd.Height / 2ULL) - 16u;
    D3D12_BOX box = { cx, cy, 0, cx + 32u, cy + 32u, 1 };
    auto copyOne = [&](ID3D12Resource* src, int bufIdx) {
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = src;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = g_mfg.fifoSyncBuf;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dstLoc.PlacedFootprint.Offset = (UINT64)bufIdx * PATCH_BYTES;
        dstLoc.PlacedFootprint.Footprint.Format = fmt;
        dstLoc.PlacedFootprint.Footprint.Width = 32;
        dstLoc.PlacedFootprint.Footprint.Height = 32;
        dstLoc.PlacedFootprint.Footprint.Depth = 1;
        dstLoc.PlacedFootprint.Footprint.RowPitch = 256;
        cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &box);
    };
    copyOne(bb0, 0);
    for (int s = 0; s < RING_SLOTS; ++s) {
        if ((validMask & (1u << s)) == 0u) continue;
        copyOne(g_mfg.g0RawRing[s], 1 + s);
    }

    D3D12_RESOURCE_BARRIER bOut[1 + RING_SLOTS] = {};
    for (UINT i = 0; i < nB; ++i) {
        bOut[i] = bIn[i];
        bOut[i].Transition.StateBefore = bIn[i].Transition.StateAfter;
        bOut[i].Transition.StateAfter  = bIn[i].Transition.StateBefore;
    }
    cl->ResourceBarrier(nB, bOut);

    submitPresentCmdAsync(cmdSlot);
    g_mfg.fifoSyncFenceVal = g_mfg.fenceVal;
    g_mfg.fifoSyncFmt = fmt;
    g_mfg.fifoSyncCurSlot = curSlot;
    g_mfg.fifoSyncValidMask = validMask;
    g_mfg.fifoSyncCapturedFull = doFullScan;
    g_mfg.fifoSyncCaptureEpoch = snapEpoch;
    g_mfg.fifoSyncPending = true;
}

static void fifoSyncMaybeResolve() {
    if (!g_mfg.fifoSyncPending || !g_mfg.fifoSyncBuf || !g_mfg.fence) return;
    if (g_mfg.fence->GetCompletedValue() < g_mfg.fifoSyncFenceVal) return;
    g_mfg.fifoSyncPending = false;

    const uint64_t capEpoch = g_mfg.fifoSyncCaptureEpoch;
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        if (g_mfg.fifoEpoch != capEpoch) {
            g_mfg.fifoSyncCooldown = 8;
            return;
        }
    }

    constexpr size_t PATCH_BYTES = 32u * 256u;
    const uint8_t* ptr = nullptr;
    D3D12_RANGE rr = { 0, (SIZE_T)(1 + RING_SLOTS) * PATCH_BYTES };
    if (FAILED(g_mfg.fifoSyncBuf->Map(0, &rr, (void**)&ptr)) || !ptr) {
        g_mfg.fifoSyncCooldown = 30;
        return;
    }
    const bool is10Bit = (g_mfg.fifoSyncFmt == DXGI_FORMAT_R10G10B10A2_UNORM);
    const uint32_t mask = g_mfg.fifoSyncValidMask;
    const int curSlot = g_mfg.fifoSyncCurSlot;
    const bool wasFull = g_mfg.fifoSyncCapturedFull;
    const uint8_t* bbPtr = ptr;

    auto readPix = [&](const uint8_t* row, int x, int& r, int& g, int& b) {
        if (is10Bit) {
            uint32_t p = ((const uint32_t*)row)[x];
            r = (int)((p & 0x3FFu) >> 2);
            g = (int)(((p >> 10) & 0x3FFu) >> 2);
            b = (int)(((p >> 20) & 0x3FFu) >> 2);
        } else {
            r = (int)row[x * 4 + 0];
            g = (int)row[x * 4 + 1];
            b = (int)row[x * 4 + 2];
        }
    };

    if (!wasFull) {
        // Stage 1: fast single-slot self-check (bb0 vs g0RawRing[curSlot])
        if (curSlot < 0 || curSlot >= RING_SLOTS || ((mask & (1u << curSlot)) == 0u)) {
            D3D12_RANGE wr = { 0, 0 };
            g_mfg.fifoSyncBuf->Unmap(0, &wr);
            g_mfg.fifoSyncCooldown = 15;
            return;
        }
        int exactMatches = 0;
        for (int y = 0; y < 32; ++y) {
            const uint8_t* bbRow = bbPtr + (size_t)y * 256u;
            const uint8_t* rRow  = ptr + (size_t)(1 + curSlot) * PATCH_BYTES + (size_t)y * 256u;
            for (int x = 0; x < 32; ++x) {
                int br, bg, bb, rr0, rg0, rb0;
                readPix(bbRow, x, br, bg, bb);
                readPix(rRow,  x, rr0, rg0, rb0);
                double d = (double)(abs(br - rr0) + abs(bg - rg0) + abs(bb - rb0)) / 3.0;
                if (d <= 2.0) exactMatches++;
            }
        }
        D3D12_RANGE wr = { 0, 0 };
        g_mfg.fifoSyncBuf->Unmap(0, &wr);
        const double exactPct = (double)exactMatches / 1024.0;
        if (exactPct >= 0.55) {
            g_mfg.fifoSyncCooldown = 60;
        } else {
            g_mfg.fifoSyncFullScan = true;
            g_mfg.fifoSyncCooldown = 0;
        }
        return;
    }

    // Stage 2: multi-slot recovery scan
    double sum[RING_SLOTS] = {};
    int validPix = 0;
    for (int y = 0; y < 32; ++y) {
        const uint8_t* bbRow = bbPtr + (size_t)y * 256u;
        for (int x = 0; x < 32; ++x) {
            int br, bg, bb;
            readPix(bbRow, x, br, bg, bb);
            double dSlot[RING_SLOTS];
            double minD = 999.0;
            for (int s = 0; s < RING_SLOTS; ++s) {
                if ((mask & (1u << s)) == 0u) { dSlot[s] = 999.0; continue; }
                const uint8_t* rRow = ptr + (size_t)(1 + s) * PATCH_BYTES + (size_t)y * 256u;
                int rr0, rg0, rb0;
                readPix(rRow, x, rr0, rg0, rb0);
                double d = (double)(abs(br - rr0) + abs(bg - rg0) + abs(bb - rb0)) / 3.0;
                dSlot[s] = d;
                if (d < minD) minD = d;
            }
            // Ignore pixels that differ strongly from ALL captured raw slots (opaque HUD drawn by presentCallback)
            if (minD > 6.0) continue;
            validPix++;
            for (int s = 0; s < RING_SLOTS; ++s) {
                if ((mask & (1u << s)) != 0u) sum[s] += dSlot[s];
            }
        }
    }
    D3D12_RANGE wr = { 0, 0 };
    g_mfg.fifoSyncBuf->Unmap(0, &wr);

    if (validPix < 256 || curSlot < 0 || curSlot >= RING_SLOTS || ((mask & (1u << curSlot)) == 0u)) {
        g_mfg.fifoSyncCooldown = 15;
        return;
    }
    int bestSlot = curSlot;
    double bestMad = 999.0, secondMad = 999.0;
    double curMad = sum[curSlot] / (double)validPix;
    for (int s = 0; s < RING_SLOTS; ++s) {
        if ((mask & (1u << s)) == 0u) continue;
        double m = sum[s] / (double)validPix;
        if (m < bestMad) { secondMad = bestMad; bestMad = m; bestSlot = s; }
        else if (m < secondMad) { secondMad = m; }
    }

    if (bestSlot != curSlot && curMad >= 1.5 && bestMad <= 0.75 && bestMad <= curMad * 0.35 && secondMad >= bestMad * 1.8 + 0.4) {
        int delta = (bestSlot - curSlot + RING_SLOTS) % RING_SLOTS;
        if (delta > RING_SLOTS / 2) delta -= RING_SLOTS;
        size_t beforeSz = 0, afterSz = 0;
        int applied = 0;
        bool epochStale = false;
        {
            std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
            if (g_mfg.fifoEpoch != capEpoch) {
                epochStale = true;
            } else {
                beforeSz = g_mfg.presentQueueFifo.size();
                if (delta > 0 && beforeSz >= 4) {
                    size_t startIdx = g_mfg.presentQueueFifo.front().isGenerated ? 0u : 1u;
                    while (applied < delta && g_mfg.presentQueueFifo.size() >= startIdx + 4u &&
                           g_mfg.presentQueueFifo[startIdx].isGenerated && !g_mfg.presentQueueFifo[startIdx + 1u].isGenerated) {
                        g_mfg.presentQueueFifo.erase(
                            g_mfg.presentQueueFifo.begin() + (ptrdiff_t)startIdx,
                            g_mfg.presentQueueFifo.begin() + (ptrdiff_t)(startIdx + 2u));
                        applied++;
                    }
                } else if (delta < 0 && beforeSz >= 2) {
                    size_t startIdx = (!g_mfg.presentQueueFifo.front().isGenerated) ? 1u : 0u;
                    if (startIdx < g_mfg.presentQueueFifo.size() && g_mfg.presentQueueFifo[startIdx].isGenerated) {
                        PresentQueueEntry tmpl = g_mfg.presentQueueFifo[startIdx];
                        int baseSl = (tmpl.ringSlot >= 0) ? tmpl.ringSlot : ((curSlot + 1) % RING_SLOTS);
                        int wantAdd = -delta;
                        const size_t maxFifoSz = (size_t)((RING_SLOTS - 1) * 2);
                        for (int k = 1; k <= wantAdd; ++k) {
                            int prevSl = (baseSl - k + RING_SLOTS) % RING_SLOTS;
                            if (prevSl < 0 || prevSl >= RING_SLOTS || !g_mfg.extraRing[prevSl][0]) break;
                            if (g_mfg.presentQueueFifo.size() + 2u > maxFifoSz) break;
                            g_mfg.presentQueueFifo.insert(g_mfg.presentQueueFifo.begin() + (ptrdiff_t)startIdx, {false, tmpl.mult, -1, 0});
                            g_mfg.presentQueueFifo.insert(g_mfg.presentQueueFifo.begin() + (ptrdiff_t)startIdx, {true, tmpl.mult, prevSl, tmpl.extraCnt});
                            applied++;
                        }
                    }
                }
                if (applied > 0) g_mfg.fifoEpoch++;
                afterSz = g_mfg.presentQueueFifo.size();
            }
        }
        if (epochStale) {
            g_mfg.fifoSyncCooldown = 8;
        } else if (applied > 0) {
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: FIFO-SYNC locked! %s %d pair(s) (delta=%+d slot %d->%d, G0->Raw %.2f -> %.2f, 2nd=%.2f, fifo %zu -> %zu)\n",
                    (delta > 0) ? "Trimmed" : "Inserted", applied, delta, curSlot, bestSlot, curMad, bestMad, secondMad, beforeSz, afterSz);
            }
            g_mfg.fifoSyncCooldown = 4;
        } else {
            g_mfg.fifoSyncCooldown = 8;
        }
    } else if (curMad <= 0.75) {
        g_mfg.fifoSyncCooldown = 60;
    } else {
        g_mfg.fifoSyncCooldown = 8;
    }
}

// ============================================================================
// Standalone / Dispatch-Only Direct-SwapChain Helpers (e.g. larp.exe)
// ============================================================================
static inline bool isSafeDirectBufBumpHost() {
    if (g_mfg.directBufBumpCfg > 0) return true;
    if (g_mfg.directBufBumpCfg < 0) return false;
    return g_mfg.isLarpHost;
}

static inline void recordDirectGenOut(ID3D12Resource* out0) {
    if (!out0) return;
    for (int i = 0; i < EngineState::DIRECT_GEN_OUT_CAP; ++i) {
        if (g_mfg.directGenOutRing[i].load(std::memory_order_relaxed) == out0) return;
    }
    uint32_t w = g_mfg.directGenOutWrite.fetch_add(1, std::memory_order_relaxed) % EngineState::DIRECT_GEN_OUT_CAP;
    g_mfg.directGenOutRing[w].store(out0, std::memory_order_release);
}

static inline int findDirectProxyBufIdx(ID3D12Resource* r) {
    if (!r) return -1;
    const uint32_t cnt = std::min<uint32_t>(g_mfg.directProxyBufCount.load(std::memory_order_acquire), 16u);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (g_mfg.directProxyBufTable[i].load(std::memory_order_relaxed) == r) return (int)i;
    }
    return -1;
}

static inline bool isDirectProxyBuf(ID3D12Resource* r) {
    return findDirectProxyBufIdx(r) >= 0;
}

static inline void tagDirectPresCl(ID3D12GraphicsCommandList* cl, int kind, int dstIdx) {
    if (!cl || kind == 0) return;
    for (int i = 0; i < EngineState::DIRECT_PRES_CL_CAP; ++i) {
        if (g_mfg.directPresClTags[i].cl.load(std::memory_order_relaxed) == cl) {
            g_mfg.directPresClTags[i].dstIdx.store(dstIdx, std::memory_order_relaxed);
            g_mfg.directPresClTags[i].kind.store(kind, std::memory_order_release);
            return;
        }
    }
    for (int i = 0; i < EngineState::DIRECT_PRES_CL_CAP; ++i) {
        ID3D12GraphicsCommandList* expected = nullptr;
        if (g_mfg.directPresClTags[i].cl.compare_exchange_strong(expected, cl, std::memory_order_acq_rel)) {
            g_mfg.directPresClTags[i].dstIdx.store(dstIdx, std::memory_order_relaxed);
            g_mfg.directPresClTags[i].kind.store(kind, std::memory_order_release);
            return;
        }
    }
}

static inline int consumeDirectPresClTag(ID3D12GraphicsCommandList* cl, int* outDstIdx = nullptr) {
    if (outDstIdx) *outDstIdx = -1;
    if (!cl) return 0;
    for (int i = 0; i < EngineState::DIRECT_PRES_CL_CAP; ++i) {
        if (g_mfg.directPresClTags[i].cl.load(std::memory_order_acquire) == cl) {
            int k = g_mfg.directPresClTags[i].kind.exchange(0, std::memory_order_acq_rel);
            int d = g_mfg.directPresClTags[i].dstIdx.exchange(-1, std::memory_order_acq_rel);
            g_mfg.directPresClTags[i].cl.store(nullptr, std::memory_order_release);
            if (outDstIdx) *outDstIdx = d;
            return k;
        }
    }
    return 0;
}

static void STDMETHODCALLTYPE hook_DirectCopyResource(
    ID3D12GraphicsCommandList* cl, ID3D12Resource* dst, ID3D12Resource* src)
{
    if (g_mfg.directSwapChainMode.load(std::memory_order_relaxed) && dst && src) {
        bool srcIsGen = false;
        for (int i = 0; i < EngineState::DIRECT_GEN_OUT_CAP; ++i) {
            if (g_mfg.directGenOutRing[i].load(std::memory_order_relaxed) == src) {
                g_mfg.directPendingGenBb.store(dst, std::memory_order_release);
                g_mfg.directCopyTrackerActive.store(true, std::memory_order_release);
                srcIsGen = true;
                break;
            }
        }
        const int dstIdx = findDirectProxyBufIdx(dst);
        if (dstIdx >= 0) {
            g_mfg.directProxyBufGenFlag[dstIdx].store(srcIsGen ? 1u : 0u, std::memory_order_release);
            if (cl) {
                tagDirectPresCl(cl, srcIsGen ? 1 : 2, dstIdx);
            }
        }
    }
    auto fn = g_mfg.origDirectCopyRes.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clCopyOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0 && cl) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clCopyOverrides[i].vt == vt) {
                fn = g_mfg.clCopyOverrides[i].orig.load(std::memory_order_acquire);
                break;
            }
        }
    }
    if (fn) fn(cl, dst, src);
}

static void ensureDirectCopyHooked(ID3D12GraphicsCommandList* cl) {
    if (!cl) return;
    void** clvt = *(void***)cl;
    if (!clvt) return;
    if ((EngineState::PfnClCopyRes)clvt[17] == &hook_DirectCopyResource) return;

    std::lock_guard<std::mutex> lk(g_mfg.directCopyMtx);
    auto curFn = (EngineState::PfnClCopyRes)clvt[17];
    if (!curFn || curFn == &hook_DirectCopyResource) return;

    auto primFn = g_mfg.origDirectCopyRes.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clCopyOverrideCount.load(std::memory_order_relaxed);
    if (!primFn) {
        g_mfg.origDirectCopyRes.store(curFn, std::memory_order_release);
    } else if (curFn != primFn) {
        int found = -1;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clCopyOverrides[i].vt == clvt) {
                g_mfg.clCopyOverrides[i].orig.store(curFn, std::memory_order_release);
                found = i;
                break;
            }
        }
        if (found < 0) {
            if (ovCnt >= EngineState::MAX_CL_COPY_OVERRIDES) return;
            g_mfg.clCopyOverrides[ovCnt].vt = clvt;
            g_mfg.clCopyOverrides[ovCnt].orig.store(curFn, std::memory_order_release);
            g_mfg.clCopyOverrideCount.store(ovCnt + 1, std::memory_order_release);
        }
    }
    DWORD oldP = 0;
    if (VirtualProtect(&clvt[17], sizeof(void*), PAGE_READWRITE, &oldP)) {
        InterlockedExchangePointer(&clvt[17], (void*)&hook_DirectCopyResource);
        if (oldP != PAGE_READWRITE) VirtualProtect(&clvt[17], sizeof(void*), oldP, &oldP);
    }
}

static void STDMETHODCALLTYPE hook_DirectQueueExecCl(
    ID3D12CommandQueue* q, UINT num, ID3D12CommandList* const* lists)
{
    auto fn = g_mfg.origDirectQueueExecCl.load(std::memory_order_acquire);
    ID3D12CommandQueue* watchedQ = g_mfg.directGameQueue ? g_mfg.directGameQueue : g_mfg.presentQueue;
    if (q == watchedQ && g_mfg.directSwapChainMode.load(std::memory_order_relaxed) && lists && num > 0) {
        const UINT nCheck = std::min<UINT>(num, 16u);
        for (UINT i = 0; i < nCheck; ++i) {
            if (lists[i] && lists[i]->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                ensureDirectCopyHooked((ID3D12GraphicsCommandList*)lists[i]);
            }
        }
        // When DirectProxySwapChain is active, redirect single-CL presenter copies (presCl_G0 / presCl_Rn)
        // onto our isolated directStagingQueue! That keeps dedicatedPresentQ 100% free of Wait(Frame N+1)
        // AND isolates presCl_Rn from Frame N+1's 28ms 3D workload on directGameQueue!
        ID3D12CommandQueue* stgQ = g_mfg.directStagingQueue ? g_mfg.directStagingQueue : g_mfg.presentQueue;
        auto waitProxySlotOnGameQueue = [&](int dIdx) {
            if (dIdx < 0 || dIdx >= 16) return;
            g_mfg.directProxyBufRedirected[dIdx].store(0u, std::memory_order_release);
            const UINT64 pf = g_mfg.directProxyStageFence[dIdx].load(std::memory_order_acquire);
            if (pf > 0 && g_mfg.directSyncFence && g_mfg.directSyncFence->GetCompletedValue() < pf) {
                q->Wait(g_mfg.directSyncFence, pf);
            }
        };
        if (num == 1 && lists[0] && q == g_mfg.directGameQueue && g_mfg.directProxySC != nullptr &&
            stgQ != nullptr && g_mfg.directSyncFence != nullptr &&
            !g_mfg.scShuttingDown.load(std::memory_order_acquire) &&
            !g_mfg.scResizing.load(std::memory_order_acquire))
        {
            int dstIdx = -1;
            const int tagKind = consumeDirectPresClTag((ID3D12GraphicsCommandList*)lists[0], &dstIdx);
            if (tagKind == 1) {
                // presCl_G0: sync Frame N (3D + ffxDispatch + PASS 7) -> directStagingQueue, record Frame N fence!
                UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
                q->Signal(g_mfg.directSyncFence, sv);
                g_mfg.directLastGenFrameFence.store(sv, std::memory_order_release);
                g_mfg.directHaveGenFenceForReal.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
                    stgQ->Wait(g_mfg.directSyncFence, sv);
                    if (fn) fn(stgQ, 1, lists);
                }
                // No mid-frame q->Wait(): redirected presCl_G0 and presentCommon's staging copy both run
                // in FIFO order on stgQ, so directGameQueue never touches proxyBufs[dstIdx] directly!
                if (dstIdx >= 0 && dstIdx < 16) {
                    g_mfg.directProxyBufRedirected[dstIdx].store(1u, std::memory_order_release);
                } else {
                    g_mfg.directPresClRedirected.store(true, std::memory_order_release);
                }
                return;
            } else if (tagKind == 2) {
                const bool fgOn = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire);
                const UINT64 depFence = fgOn ? g_mfg.directLastGenFrameFence.exchange(0, std::memory_order_acq_rel) : 0;
                if (fgOn && depFence > 0) {
                    g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
                    // presCl_Rn: bypass Frame N+1 on directGameQueue! Wait ONLY on Frame N's fence (already done!)
                    {
                        std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
                        stgQ->Wait(g_mfg.directSyncFence, depFence);
                        if (fn) fn(stgQ, 1, lists);
                    }
                    if (dstIdx >= 0 && dstIdx < 16) {
                        g_mfg.directProxyBufRedirected[dstIdx].store(1u, std::memory_order_release);
                    } else {
                        g_mfg.directPresClRedirected.store(true, std::memory_order_release);
                    }
                    if (!g_mfg.directPresClBypassLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Direct presCl HIGH-priority queue bypass ACTIVE (R_n isolated from Frame N+1 3D queue!)\n");
                    }
                    return;
                }
                g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
                // Non-redirected fallback (e.g. skipped G0 / double-real or FG=OFF): directGameQueue is about
                // to write proxyBufs[dstIdx] directly, so wait ONLY on that slot's prior staging read fence!
                waitProxySlotOnGameQueue(dstIdx);
            }
        } else if (q == g_mfg.directGameQueue && g_mfg.directProxySC != nullptr) {
            // Multi-CL or non-redirected batch: ensure any proxy buffer written directly on directGameQueue
            // waits for its previous staging read on directStagingQueue to finish first.
            for (UINT i = 0; i < nCheck; ++i) {
                if (lists[i] && lists[i]->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    int dstIdx = -1;
                    if (consumeDirectPresClTag((ID3D12GraphicsCommandList*)lists[i], &dstIdx) != 0) {
                        waitProxySlotOnGameQueue(dstIdx);
                    }
                }
            }
        }
    }
    if (fn) fn(q, num, lists);
}

static void hookDirectQueueLocked(ID3D12CommandQueue* pq) {
    if (!pq || !g_mfg.directSwapChainMode.load(std::memory_order_acquire)) return;
    void** qvt = *(void***)pq;
    if (!qvt || qvt == g_mfg.hookedDirectQueueVt) return;
    unhookDirectQueueLocked();
    auto curExec = (EngineState::PfnQueueExecCl)qvt[10];
    if (!curExec || curExec == &hook_DirectQueueExecCl) return;
    DWORD oldP = 0;
    if (VirtualProtect(&qvt[10], sizeof(void*), PAGE_READWRITE, &oldP)) {
        g_mfg.origDirectQueueExecCl.store(curExec, std::memory_order_release);
        InterlockedExchangePointer(&qvt[10], (void*)&hook_DirectQueueExecCl);
        if (oldP != PAGE_READWRITE) VirtualProtect(&qvt[10], sizeof(void*), oldP, &oldP);
        g_mfg.hookedDirectQueueVt = qvt;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Hooked direct SwapChain queue=%p ExecuteCommandLists for hardware G0 tracking\n", pq);
        }
    }
}

static inline void syncDirectGameToPresentQueue() {
    if (g_mfg.directGameQueue && g_mfg.presentQueue && g_mfg.directSyncFence &&
        g_mfg.directGameQueue != g_mfg.presentQueue) {
        UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
        g_mfg.directGameQueue->Signal(g_mfg.directSyncFence, sv);
        g_mfg.presentQueue->Wait(g_mfg.directSyncFence, sv);
    }
}

static inline void syncPresentToDirectGameQueue() {
    if (g_mfg.directGameQueue && g_mfg.presentQueue && g_mfg.directSyncFence &&
        g_mfg.directGameQueue != g_mfg.presentQueue) {
        UINT64 pv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
        g_mfg.presentQueue->Signal(g_mfg.directSyncFence, pv);
        g_mfg.directGameQueue->Wait(g_mfg.directSyncFence, pv);
    }
}

static void drainDirectGameQueueGpu() {
    if (!g_mfg.directGameQueue || !g_mfg.directSyncFence || !g_mfg.fenceEv) return;
    UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (SUCCEEDED(g_mfg.directGameQueue->Signal(g_mfg.directSyncFence, sv)) &&
        g_mfg.directSyncFence->GetCompletedValue() < sv) {
        ResetEvent(g_mfg.fenceEv);
        if (SUCCEEDED(g_mfg.directSyncFence->SetEventOnCompletion(sv, g_mfg.fenceEv))) {
            WaitForSingleObject(g_mfg.fenceEv, 500);
        }
    }
}

static void drainDirectStagingQueueGpu() {
    if (!g_mfg.directStagingQueue || !g_mfg.directSyncFence || !g_mfg.fenceEv) return;
    UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (SUCCEEDED(g_mfg.directStagingQueue->Signal(g_mfg.directSyncFence, sv)) &&
        g_mfg.directSyncFence->GetCompletedValue() < sv) {
        ResetEvent(g_mfg.fenceEv);
        if (SUCCEEDED(g_mfg.directSyncFence->SetEventOnCompletion(sv, g_mfg.fenceEv))) {
            WaitForSingleObject(g_mfg.fenceEv, 500);
        }
    }
}

static bool ensureStagingCmd(ID3D12Resource* anyRes) {
    if (!g_mfg.directStagingQueue || !anyRes) return false;
    ID3D12Device* dev = g_mfg.presentDev;
    ID3D12Device* tmpDev = nullptr;
    if (!dev) {
        if (FAILED(g_mfg.directStagingQueue->GetDevice(IID_PPV_ARGS(&tmpDev))) || !tmpDev) return false;
        dev = tmpDev;
    }
    bool ok = true;
    if (!g_mfg.stagingCmdFence) {
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.stagingCmdFence)))) ok = false;
        else g_mfg.stagingCmdFenceEv = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    for (int i = 0; ok && i < EngineState::STAGING_CMD_SLOTS; ++i) {
        if (!g_mfg.stagingCmdAlloc[i]) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_mfg.stagingCmdAlloc[i])))) ok = false;
        }
        if (ok && !g_mfg.stagingCmdList[i]) {
            if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_mfg.stagingCmdAlloc[i], nullptr, IID_PPV_ARGS(&g_mfg.stagingCmdList[i])))) ok = false;
            else g_mfg.stagingCmdList[i]->Close();
        }
    }
    if (tmpDev) tmpDev->Release();
    return ok;
}

static void copyTexOnStagingQueueAsync(ID3D12Resource* dst, ID3D12Resource* src) {
    if (!dst || !src || !g_mfg.directStagingQueue || !ensureStagingCmd(dst)) return;
    uint32_t slot = (g_mfg.stagingCmdIdx++) % EngineState::STAGING_CMD_SLOTS;
    UINT64 needed = g_mfg.stagingCmdFenceVal[slot];
    if (needed > 0 && g_mfg.stagingCmdFence->GetCompletedValue() < needed && g_mfg.stagingCmdFenceEv) {
        ResetEvent(g_mfg.stagingCmdFenceEv);
        if (SUCCEEDED(g_mfg.stagingCmdFence->SetEventOnCompletion(needed, g_mfg.stagingCmdFenceEv))) {
            WaitForSingleObject(g_mfg.stagingCmdFenceEv, 500);
        }
    }
    g_mfg.stagingCmdAlloc[slot]->Reset();
    g_mfg.stagingCmdList[slot]->Reset(g_mfg.stagingCmdAlloc[slot], nullptr);
    ID3D12GraphicsCommandList* cl = g_mfg.stagingCmdList[slot];
    D3D12_RESOURCE_BARRIER b1[2] = {};
    b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[0].Transition = {src, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[1].Transition = {dst, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b1);
    recordCopy(cl, dst, src);
    D3D12_RESOURCE_BARRIER b2[2] = {};
    b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[0].Transition = {src, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
    b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[1].Transition = {dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
    cl->ResourceBarrier(2, b2);
    cl->Close();
    ID3D12CommandList* lists[] = { cl };
    g_mfg.directStagingQueue->ExecuteCommandLists(1, lists);
    UINT64 fv = ++g_mfg.stagingCmdFenceSeq;
    g_mfg.directStagingQueue->Signal(g_mfg.stagingCmdFence, fv);
    g_mfg.stagingCmdFenceVal[slot] = fv;
}

static void copyTexToTexAsync(ID3D12Resource* dst, ID3D12Resource* src) {
    if (!dst || !src || !ensurePresentCmd(dst)) return;
    uint32_t slot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(slot);
    D3D12_RESOURCE_BARRIER b1[2] = {};
    b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[0].Transition = {src, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[1].Transition = {dst, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b1);
    recordCopy(cl, dst, src);
    D3D12_RESOURCE_BARRIER b2[2] = {};
    b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[0].Transition = {src, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
    b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[1].Transition = {dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
    cl->ResourceBarrier(2, b2);
    submitPresentCmdAsync(slot);
}

// Per-base-frame control tick for Standalone / Direct-SwapChain mode (replaces handleProxyPresent's
// UI hotkey polling, DFG Auto-MFG, VRR target computation, monitor Hz tracking, and telemetry!).
// Called on every Present when FG=OFF, and on every real frame R_n when FG=ON.
static void tickDirectModeBaseFrame(UINT syncInterval, bool fgOn, int64_t enterQpc) {
    const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
    const uint64_t nowTick = GetTickCount64();

    // 1. Refresh active display Hz & fullscreen state every 1s
    if (nowTick - g_mfg.lastMonitorPollTick >= 1000ULL) {
        g_mfg.lastMonitorPollTick = nowTick;
        refreshMonitorHz(g_mfg.gameHwnd, false);
        if (g_mfg.realSC) {
            BOOL isFs = FALSE;
            if (SUCCEEDED(g_mfg.realSC->GetFullscreenState(&isFs, nullptr))) {
                bool wasFs = g_mfg.realScIsFullscreen.exchange(isFs != FALSE, std::memory_order_acq_rel);
                if (wasFs && !isFs) {
                    resetTearingRetryState();
                }
            }
        }
    }
    const int monHz = g_mfg.cachedMonitorHz.load(std::memory_order_relaxed);

    // 2. Poll Home / PageUp / Arrows / Digits / Mouse hotkeys (keep F9/F10 free on larp.exe!)
    const bool teleOn = g_mfg.tele.telemetryEnabled.load(std::memory_order_relaxed);
    const uint32_t lSeq = g_mfg.tele.collectLogSeq.load(std::memory_order_acquire);
    const int      lSt  = g_mfg.tele.collectLogState.load(std::memory_order_acquire);
    if (lSt == 2 || lSt == 3) {
        g_mfg.overlay.notifyLogResult(lSeq, lSt, g_mfg.tele.collectFolderName);
    }
    const uint32_t pmSeq = g_mfg.int8PackMissingSeq.load(std::memory_order_acquire);
    if (pmSeq != 0u) {
        g_mfg.overlay.notifyPackMissing(pmSeq);
    }

    int curMult = g_mfg.multiplier.load(std::memory_order_acquire);
    OverlaySettings cfg{};
    { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); cfg = g_mfg.uiCfg; }
    const OverlaySettings prevCfg = cfg;
    bool toggleBench = false;
    pollSharedThemeSyncLive(nowTick, cfg);
    bool collectLog  = false;
    const int curArchGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    const int curLiveI8  = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
    const int curLiveSc  = g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed);
    const bool optiHosted = g_mfg.optiPluginHosted.load(std::memory_order_acquire);
    if (optiHosted) g_mfg.overlay.m_menuOpen = false;
    bool uiChanged = optiHosted ? false : g_mfg.overlay.pollInput(
        g_mfg.gameHwnd, cfg, monHz, &toggleBench, teleOn, &collectLog,
        curArchGen, curLiveI8, curLiveSc, g_mfg.isLarpHost);

    if (uiChanged) {
        bool multChanged = false;
        if (cfg.selectedMode != MODE_DFG && curMult != cfg.selectedMode) {
            curMult = cfg.selectedMode;
            g_mfg.multiplier.store(curMult, std::memory_order_release);
            multChanged = true;
        }
        const bool vrrOrTargetChanged =
            (cfg.vrrMode != prevCfg.vrrMode) ||
            (cfg.vrrManualHz != prevCfg.vrrManualHz) ||
            (cfg.dfgAuto != prevCfg.dfgAuto) ||
            (cfg.dfgTargetFps != prevCfg.dfgTargetFps);
        if (vrrOrTargetChanged || multChanged) {
            g_mfg.directVrrNextQpc = 0;
            g_mfg.directHaveRealTarget = false;
            g_mfg.directG0RingCount = 0;
            g_mfg.directG0RingIdx = 0;
        }
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); g_mfg.uiCfg = cfg; }
        g_mfg.dfgUpSinceTick = 0;
        g_mfg.dfgDownSinceTick = 0;
        g_mfg.dfgLastDownTick = 0;
        g_mfg.dfgDownBackoffMs = 2500ULL;
        g_mfg.dfgProbeBackoffMs = 10000ULL;
        g_mfg.dfgProbeReadySinceTick = 0;
        g_mfg.dfgLightSceneSinceTick = 0;
        g_mfg.dfgSwitchGraceUntilTick = nowTick + 2000ULL;
        g_mfg.dfgBlockedDownMult = 0;
        g_mfg.dfgProbeFailUtil = 0.0;
        saveSettingsToIni(cfg, curMult, multChanged);
    } else if (g_mfg.iniDirtyAtomic.load(std::memory_order_relaxed)) {
        flushPendingIniSave(false);
    }
    if (toggleBench) {
        bool nowRec = g_mfg.tele.toggleManualBenchmark();
        g_mfg.overlay.m_benchRecVisual = nowRec;
        g_mfg.overlay.notifyBenchState(nowRec);
    }

    // 3. Compute VRR ceiling & target output FPS (consumed by game-thread VRR limiter in dispatchFrameGenMfg)
    const int effHz = (cfg.vrrMode == VRR_AUTO) ? (monHz >= 30 ? monHz : 144) : cfg.vrrManualHz;
    if (collectLog) {
        TelemetryEngine::CollectDiagSnapshot diag{};
        diag.isDirectSc         = true;
        diag.optiPluginHosted   = g_mfg.optiPluginHosted.load(std::memory_order_relaxed);
        diag.tearFreeMailbox    = g_mfg.tearFreeMailbox.load(std::memory_order_relaxed);
        diag.swapBufCount       = g_mfg.directProxyBufCount.load(std::memory_order_relaxed);
        diag.hudFixActive       = (g_mfg.hudFixEnabled && !g_mfg.hudFixFailed);
        diag.depthAwareLive     = g_mfg.depthAwareLive.load(std::memory_order_relaxed);
        diag.haloGuardLive      = g_mfg.fgGuardLive.load(std::memory_order_relaxed);
        diag.antiGhostLive      = g_mfg.antiGhostLive.load(std::memory_order_relaxed);
        diag.hudlessGuardStatus = g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed);
        diag.hudlessGuardTrips  = g_mfg.hudlessGuardTrips;
        diag.rdna2Int8Live      = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
        diag.neuralScalePct     = g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed);
        diag.totalPresents      = g_mfg.totalRealPresents.load(std::memory_order_relaxed);
        diag.totalFgDispatches  = g_mfg.dispatchedFrameSeq.load(std::memory_order_relaxed);
        diag.deviceRemovedHr    = g_mfg.presentDev ? g_mfg.presentDev->GetDeviceRemovedReason() : S_OK;
        {
            std::lock_guard<std::mutex> lk(g_mfg.mtx);
            for (const auto& kv : g_mfg.ctxPsos) {
                if (!kv.second) continue;
                for (uint32_t pi = 0; pi < EngineState::PSO_COUNT; ++pi) {
                    if (kv.second->set4k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned4k++;
                    if (kv.second->set8k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned8k++;
                }
                diag.pass190FailedMask4k |= kv.second->set4k.failedMask.load(std::memory_order_relaxed);
                diag.pass190FailedMask8k |= kv.second->set8k.failedMask.load(std::memory_order_relaxed);
            }
        }
        g_mfg.tele.triggerCollectLogSnapshot(
            cfg.selectedMode, curMult, fgOn,
            cfg.vrrMode, effHz, cfg.vrrManualHz, cfg.dfgAuto, cfg.dfgTargetFps, diag);
    }
    const double vrrMaxOutFps = (cfg.vrrMode == VRR_OFF)
        ? ((syncInterval > 0) && monHz >= 30 ? ((double)monHz * 0.990) : 0.0)
        : ((double)effHz * 0.965);
    const double monFallbackOutFps = (monHz >= 30) ? ((double)monHz * 0.965) : (double)cfg.dfgTargetFps;
    const double dfgGoalOutFps = (cfg.selectedMode == MODE_DFG)
        ? (cfg.dfgAuto ? ((vrrMaxOutFps >= 40.0) ? vrrMaxOutFps : monFallbackOutFps) : (double)cfg.dfgTargetFps)
        : vrrMaxOutFps;
    const double targetOutFps = (cfg.selectedMode == MODE_DFG)
        ? (cfg.dfgAuto ? vrrMaxOutFps : (double)cfg.dfgTargetFps)
        : vrrMaxOutFps;
    g_mfg.activeTargetOutFps.store(targetOutFps, std::memory_order_relaxed);

    // 4. Measure true base frame time (R_{n-1} -> R_n) & hardware GPU utilization (D3DKMT)
    pollGpuUtil(enterQpc);
    double dtMs = 0.0;
    if (g_mfg.directPrevRealTickQpc > 0 && qpcMs > 0.0) {
        dtMs = double(enterQpc - g_mfg.directPrevRealTickQpc) / qpcMs;
        if (dtMs >= 100.0) g_mfg.dfgLastStallTick = nowTick;
        if (dtMs > 2.0 && dtMs < 100.0) {
            double oldEma = g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed);
            g_mfg.emaGameBaseDtMs.store(oldEma * 0.85 + dtMs * 0.15, std::memory_order_relaxed);
        }
        if (dtMs > 0.25 && dtMs < 1000.0) {
            double dispAlpha = (dtMs > 45.0) ? 0.30 : 0.15;
            g_mfg.dispEmaBaseDtMs = g_mfg.dispEmaBaseDtMs * (1.0 - dispAlpha) + dtMs * dispAlpha;
            g_mfg.prevGameDtMs = dtMs;
            const int mShow = fgOn ? curMult : 1;
            float baseFps = (float)(1000.0 / g_mfg.dispEmaBaseDtMs);
            g_mfg.liveBaseMs.store((float)g_mfg.dispEmaBaseDtMs, std::memory_order_relaxed);
            g_mfg.liveBaseFps.store(baseFps, std::memory_order_relaxed);
            g_mfg.liveOutFps.store(baseFps * (float)mShow, std::memory_order_relaxed);
            g_mfg.liveOutMs.store((float)(g_mfg.dispEmaBaseDtMs / (double)mShow), std::memory_order_relaxed);

            const float vrrWait = g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
            g_mfg.tele.recordBaseFrame(
                fgOn, cfg.selectedMode, curMult,
                (float)dtMs, (float)std::max(1.0, dtMs - (double)vrrWait),
                g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
                vrrWait, syncInterval);
        }
    }
    g_mfg.directPrevRealTickQpc = enterQpc;

    // 5. Fixed-Multiplier Tier Auto-MFG (DFG 2x <-> 3x <-> 4x <-> 5x <-> 6x)
    const double vrrWaitEma = (double)g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
    if (cfg.selectedMode == MODE_DFG && fgOn && dfgGoalOutFps >= 40.0 &&
        (nowTick >= g_mfg.dfgSwitchGraceUntilTick))
    {
        const double curBaseFps = 1000.0 / std::max(2.0, g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed));
        double rawBaseFps = curBaseFps;
        const bool haveGpu = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed);
        const double gpuUtilNow = g_mfg.emaGpuUtil.load(std::memory_order_relaxed);
        if (haveGpu) {
            if (vrrWaitEma < 0.5 && gpuUtilNow >= 0.78) {
                double obsPeak = std::clamp(gpuUtilNow, 0.86, 1.0);
                g_mfg.dfgPeakBusyGpuUtil = g_mfg.dfgPeakBusyGpuUtil * 0.90 + obsPeak * 0.10;
            }
            const double normUtil = (vrrWaitEma >= 0.5)
                ? (gpuUtilNow / std::clamp(g_mfg.dfgPeakBusyGpuUtil, 0.86, 1.0))
                : gpuUtilNow;
            const double effGpuUtil = std::clamp(normUtil, 0.12, 1.0);
            rawBaseFps = curBaseFps / effGpuUtil;
        }
        if (vrrWaitEma < 0.5 && (!haveGpu || gpuUtilNow >= 0.78)) {
            rawBaseFps = std::min(rawBaseFps, curBaseFps * 1.03);
        }
        // In direct mode (e.g. larp.exe with frame_rate=60 cap), never overestimate beyond actual sustained base when not VRR-capped!
        if (vrrWaitEma < 0.5) {
            rawBaseFps = std::min(rawBaseFps, curBaseFps * 1.03);
        }
        const double maxOutCur = rawBaseFps * (double)curMult;
        const double prevMultGoalRatio = (rawBaseFps * (double)(curMult - 1)) / dfgGoalOutFps;
        const bool recentStall = (g_mfg.dfgLastStallTick > 0) && ((nowTick - g_mfg.dfgLastStallTick) < 2000ULL);
        const bool baseFloorOk = ((dfgGoalOutFps / (double)(curMult + 1)) >= 25.0);
        const bool vrrOffAlreadyFull = (cfg.vrrMode == VRR_OFF) && (curBaseFps * (double)curMult >= dfgGoalOutFps * 0.96);

        if (curMult < 6 && !recentStall && maxOutCur < dfgGoalOutFps * 0.96 && baseFloorOk && !vrrOffAlreadyFull) {
            if (g_mfg.dfgUpSinceTick == 0) g_mfg.dfgUpSinceTick = nowTick;
            g_mfg.dfgDownSinceTick = 0;
            if ((nowTick - g_mfg.dfgUpSinceTick >= 850ULL) && (nowTick - g_mfg.dfgLastSwitchTick >= 1200ULL)) {
                int idealMult = std::clamp((int)std::ceil((dfgGoalOutFps * 0.98) / std::max(20.0, rawBaseFps)), curMult + 1, 6);
                while (idealMult > curMult + 1 && ((dfgGoalOutFps / (double)idealMult) < 25.0)) idealMult--;
                int newMult = (maxOutCur < dfgGoalOutFps * 0.75) ? idealMult : std::min(curMult + 1, 6);
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] DFG(Direct): Step UP %dx -> %dx (estBase=%.1f FPS, curBase=%.1f, gpu=%.0f%%, goalOut=%.1f FPS)\n",
                        curMult, newMult, rawBaseFps, curBaseFps, haveGpu ? (gpuUtilNow * 100.0) : -1.0, dfgGoalOutFps);
                }
                curMult = newMult;
                g_mfg.multiplier.store(curMult, std::memory_order_release);
                g_mfg.directHaveRealTarget = false;
                g_mfg.dfgLastSwitchTick = nowTick;
                g_mfg.dfgUpSinceTick = 0;
            }
        } else if (curMult > 2 && prevMultGoalRatio >= 1.03) {
            if (g_mfg.dfgDownSinceTick == 0) g_mfg.dfgDownSinceTick = nowTick;
            g_mfg.dfgUpSinceTick = 0;
            if ((nowTick - g_mfg.dfgDownSinceTick >= g_mfg.dfgDownBackoffMs) &&
                (nowTick - g_mfg.dfgLastSwitchTick >= g_mfg.dfgDownBackoffMs)) {
                int newMult = curMult - 1;
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] DFG(Direct): Step DOWN %dx -> %dx (estBase=%.1f FPS, curBase=%.1f, gpu=%.0f%%, goalOut=%.1f FPS)\n",
                        curMult, newMult, rawBaseFps, curBaseFps, haveGpu ? (gpuUtilNow * 100.0) : -1.0, dfgGoalOutFps);
                }
                curMult = newMult;
                g_mfg.multiplier.store(curMult, std::memory_order_release);
                g_mfg.directHaveRealTarget = false;
                g_mfg.dfgLastSwitchTick = nowTick;
                g_mfg.dfgLastDownTick = nowTick;
                g_mfg.dfgDownSinceTick = 0;
            }
        } else {
            g_mfg.dfgUpSinceTick = 0;
            g_mfg.dfgDownSinceTick = 0;
        }
    }
}

// ============================================================================
// Real DXGI SwapChain Present / Present1 / ResizeBuffers hooks (Present Thread)
// ============================================================================
static HRESULT handleRealPresent(
    IDXGISwapChain* sc,
    UINT syncInterval,
    UINT flags,
    const DXGI_PRESENT_PARAMETERS* present1Params)
{
    static thread_local bool tls_inRealPresent = false;
    auto callOrig = [&](UINT si, UINT fl) -> HRESULT {
        g_mfg.totalRealPresents.fetch_add(1, std::memory_order_relaxed);
        HRESULT hrP;
        if (present1Params && g_mfg.origPresent1) {
            hrP = g_mfg.origPresent1((IDXGISwapChain1*)sc, si, fl, present1Params);
        } else {
            hrP = g_mfg.origPresent(sc, si, fl);
        }
        // Record true PresentMon-grade present-to-present output frametime across ALL presents (FG=OFF & FG=ON!)
        if (SUCCEEDED(hrP) && !(fl & DXGI_PRESENT_TEST) && g_mfg.qpcFreq.QuadPart > 0) {
            LARGE_INTEGER pq{};
            QueryPerformanceCounter(&pq);
            if (g_mfg.lastOutPresentQpc > 0) {
                float outDtMs = (float)(1000.0 * double(pq.QuadPart - g_mfg.lastOutPresentQpc) / double(g_mfg.qpcFreq.QuadPart));
                const bool fgNow = g_mfg.fgConfiguredEnabled.load(std::memory_order_relaxed) &&
                                   (GetTickCount64() - g_mfg.lastFgDispatchTick.load(std::memory_order_relaxed) < 500ULL);
                int selM = g_mfg.atomicSelectedMode.load(std::memory_order_relaxed);
                g_mfg.tele.recordOutputPresent(fgNow, selM, g_mfg.multiplier.load(std::memory_order_relaxed), outDtMs);
                if (outDtMs > 0.25f && outDtMs < 250.0f) {
                    if (g_mfg.prevOutPresentDtMs > 0.25f) {
                        const float jit = std::min(fabsf(outDtMs - g_mfg.prevOutPresentDtMs), 50.0f);
                        const float oldJ = g_mfg.liveJitterMs.load(std::memory_order_relaxed);
                        const float alpha = fgNow ? 0.05f : 0.10f;
                        g_mfg.liveJitterMs.store(oldJ * (1.0f - alpha) + jit * alpha, std::memory_order_relaxed);
                    }
                    g_mfg.prevOutPresentDtMs = outDtMs;
                }
            }
            g_mfg.lastOutPresentQpc = pq.QuadPart;
        }
        return hrP;
    };

    if (sc != (IDXGISwapChain*)g_mfg.realSC || tls_inRealPresent || (flags & DXGI_PRESENT_TEST) ||
        g_mfg.scShuttingDown.load(std::memory_order_seq_cst) ||
        g_mfg.scResizing.load(std::memory_order_seq_cst)) {
        return callOrig(syncInterval, flags);
    }
    ActiveGuard activeGuard(g_mfg.activeRealPresents);
    // Double-check after incrementing activeRealPresents so teardown/resize never races!
    if (g_mfg.scShuttingDown.load(std::memory_order_seq_cst) ||
        g_mfg.scResizing.load(std::memory_order_seq_cst)) {
        return callOrig(syncInterval, flags);
    }
    ScopedBoolGuard realReentryGuard(tls_inRealPresent);

    const uint64_t nowTick = GetTickCount64();
    const bool fgActive = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire) &&
                          (nowTick - g_mfg.lastFgDispatchTick.load(std::memory_order_acquire) < 500ULL);
    const bool directMode = g_mfg.directSwapChainMode.load(std::memory_order_acquire);
    IDXGISwapChain4* sc4 = g_mfg.realSC ? g_mfg.realSC : (IDXGISwapChain4*)sc;
    if (directMode && !g_mfg.directProxySC) {
        syncDirectGameToPresentQueue();
    }

    PresentQueueEntry ent = {false, 2, -1, 0};
    size_t fifoLeft = 0;
    if (directMode) {
        if (!fgActive) {
            {
                std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
                g_mfg.presentQueueFifo.clear();
                g_mfg.fifoEpoch++;
                g_mfg.phaseSkipNextGen = false;
                g_mfg.phaseInvertStreak = 0;
                g_mfg.phaseFixJustApplied = false;
                g_mfg.phaseFixEmptyFollowup = false;
                g_mfg.phaseFixVerifyBursts = 0;
                g_mfg.phaseInvertSuppressBursts = 0;
                g_mfg.phaseHealthyStreak = 0;
            }
            g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
            g_mfg.directHaveRealTarget = false;
            ent = {false, 1, -1, 0};
        } else if (g_mfg.directCopyTrackerActive.load(std::memory_order_acquire) && sc4) {
            // 100% hardware-locked G0 vs R_n classification (immune to larp.exe dropping late G0s on hitches!)
            UINT chkIdx = sc4->GetCurrentBackBufferIndex();
            ID3D12Resource* chkBb = nullptr;
            bool isHwGen = false;
            if (SUCCEEDED(sc4->GetBuffer(chkIdx, IID_PPV_ARGS(&chkBb))) && chkBb) {
                ID3D12Resource* pendBb = g_mfg.directPendingGenBb.load(std::memory_order_acquire);
                if (pendBb != nullptr && chkBb == pendBb) {
                    g_mfg.directPendingGenBb.compare_exchange_strong(pendBb, nullptr, std::memory_order_acq_rel);
                    isHwGen = true;
                }
                chkBb->Release();
            }
            std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
            if (isHwGen) {
                g_mfg.directG0MatchedCount.fetch_add(1, std::memory_order_relaxed);
                // Pop the NEWEST generated entry (discarding any stale older pairs skipped by host)
                int newestGenIdx = -1;
                for (int i = (int)g_mfg.presentQueueFifo.size() - 1; i >= 0; --i) {
                    if (g_mfg.presentQueueFifo[i].isGenerated) { newestGenIdx = i; break; }
                }
                if (newestGenIdx >= 0) {
                    ent = g_mfg.presentQueueFifo[newestGenIdx];
                    g_mfg.presentQueueFifo.erase(g_mfg.presentQueueFifo.begin(), g_mfg.presentQueueFifo.begin() + newestGenIdx + 1);
                    g_mfg.fifoEpoch++;
                } else {
                    ent = {true, 2, -1, 0};
                }
            } else {
                // Hardware-verified real frame R_n: consume matching {false} if at front, never consume a pending {true}!
                if (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                    ent = g_mfg.presentQueueFifo.front();
                    g_mfg.presentQueueFifo.pop_front();
                } else {
                    ent = {false, g_mfg.multiplier.load(std::memory_order_relaxed), -1, 0};
                }
            }
            fifoLeft = g_mfg.presentQueueFifo.size();
        } else {
            // Fallback when host uses shader-blit instead of CopyResource (or frame 1 before presenter CL observed)
            std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
            if (!g_mfg.presentQueueFifo.empty()) {
                ent = g_mfg.presentQueueFifo.front();
                g_mfg.presentQueueFifo.pop_front();
            }
            fifoLeft = g_mfg.presentQueueFifo.size();
        }
    } else {
        fifoSyncMaybeResolve();
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        if (!g_mfg.presentQueueFifo.empty()) {
            if (g_mfg.phaseFixJustApplied) {
                g_mfg.phaseFixJustApplied = false;
            }
            if (g_mfg.phaseSkipNextGen && g_mfg.presentQueueFifo.front().isGenerated) {
                // Self-heal inverted G0/R FIFO phase in 1 frame WITHOUT shifting extraRing 1 base frame behind G0:
                // Prev call was AMD's G0(k) (popped {false, k-1}); THIS call is AMD's R(k), while front() is {true, k}, {false, k}.
                // Only discard a stale {true, false} pair when >= 2 pairs (>= 4 entries) are buffered!
                // When size <= 2 (typical 1-pair FIFO on Async=OFF titles like Pragmata), popping both entries
                // empties the FIFO to 0 so the immediately-following G0(k+1) hits an empty queue, runs CASE 2,
                // and immediately re-inverts the stream (and trips phaseFixEmptyFollowup!). Leaving the single
                // {true, false} pair intact lets R(k) run CASE 2 and G0(k+1) immediately pop {true} in-phase!
                g_mfg.phaseSkipNextGen = false;
                g_mfg.phaseFixJustApplied = true;
                g_mfg.phaseFixEmptyFollowup = false;
                g_mfg.phaseFixVerifyBursts = 8;
                g_mfg.lastRealGapG2RMs = -1.0;
                if (g_mfg.presentQueueFifo.size() >= 4) {
                    g_mfg.presentQueueFifo.pop_front();
                    if (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                        g_mfg.presentQueueFifo.pop_front();
                    }
                    if (!hudFixWanted()) {
                        while (g_mfg.presentQueueFifo.size() > 2 && g_mfg.presentQueueFifo.front().isGenerated) {
                            g_mfg.presentQueueFifo.pop_front();
                            if (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                                g_mfg.presentQueueFifo.pop_front();
                            }
                        }
                    }
                }
                g_mfg.fifoEpoch++;
                g_mfg.pacerPhaseFixCount.fetch_add(1, std::memory_order_relaxed);
            } else {
                ent = g_mfg.presentQueueFifo.front();
                g_mfg.presentQueueFifo.pop_front();
            }
        } else if (g_mfg.phaseFixJustApplied) {
            // Immediate empty FIFO right after phaseSkipNextGen proves we discarded an in-phase G0(k) pair
            // and the follow-up call is AMD's R(k) hitting an empty queue -> mark false positive!
            g_mfg.phaseFixJustApplied = false;
            g_mfg.phaseFixEmptyFollowup = true;
        }
        fifoLeft = g_mfg.presentQueueFifo.size();
    }

    LARGE_INTEGER enterQpc{};
    QueryPerformanceCounter(&enterQpc);
    const int64_t prevRealQpc = g_mfg.lastRealPresentQpc;
    const int64_t dtSincePrevTicks = (prevRealQpc > 0) ? (enterQpc.QuadPart - prevRealQpc) : 0;
    double dtSincePrevRealMs = (dtSincePrevTicks > 0 && g_mfg.qpcFreq.QuadPart > 0)
        ? (1000.0 * double(dtSincePrevTicks) / double(g_mfg.qpcFreq.QuadPart)) : 0.0;
    g_mfg.lastRealPresentQpc = enterQpc.QuadPart;

    const bool doDiag = (g_mfg.diagPresentLogsLeft.load(std::memory_order_relaxed) > 0) &&
                        (g_mfg.diagPresentLogsLeft.fetch_sub(1, std::memory_order_relaxed) > 0);

    bool needOverlay = !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();

    // Format compatibility guard for direct-mode CopyResource extra-frame blits (avoids blank backbuffers on format mismatch)
    bool directCanCopyExtra = true;
    if (directMode && ent.isGenerated && ent.extraCnt > 0 && sc4 && g_mfg.extraFmt != DXGI_FORMAT_UNKNOWN) {
        if (!g_mfg.cachedBbValid) {
            UINT bIdx = sc4->GetCurrentBackBufferIndex();
            ID3D12Resource* tmpBb = nullptr;
            if (SUCCEEDED(sc4->GetBuffer(bIdx, IID_PPV_ARGS(&tmpBb))) && tmpBb) {
                D3D12_RESOURCE_DESC bd = tmpBb->GetDesc();
                g_mfg.cachedBbW = (UINT)bd.Width;
                g_mfg.cachedBbH = bd.Height;
                g_mfg.cachedBbFmt = bd.Format;
                g_mfg.cachedBbValid = true;
                tmpBb->Release();
            }
        }
        if (g_mfg.cachedBbValid && hudFixStripSrgb(g_mfg.extraFmt) != hudFixStripSrgb(g_mfg.cachedBbFmt)) {
            directCanCopyExtra = false;
            if (!g_mfg.directFmtWarnLogged && g_mfg.log) {
                g_mfg.directFmtWarnLogged = true;
                g_mfg.log("[RDNA-MLFG] MFG WARN: Direct-mode format mismatch (extraFmt=%d != bbFmt=%d) -> skipping extra sub-frame copies\n",
                    (int)g_mfg.extraFmt, (int)g_mfg.cachedBbFmt);
            }
        }
    }

    // CASE 1 (edi = 0): Generated Sub-frame G0_n in 3x..6x mode!
    // AMD's Presenter Thread already slept *outDelay0 = 1/N * baseTicks and tagged G0_n INTERPOLATED (0x0C),
    // and will sleep *outDelay1 = (N-1)/N * baseTicks between CASE 1 exit and CASE 2 (R_n).
    // In Direct-SwapChain mode (no AMD pacer), measure true G0->G0 base period T_base and space G0..G_{N-2}
    // at 0, 1/N .. (N-2)/N * 0.975*T_base, then align R_n to (N-1)/N * 0.975*T_base in CASE 2!
    if (ent.isGenerated && ent.extraCnt > 0 && ent.extraCnt <= MAX_EXTRA_FRAMES &&
        ent.ringSlot >= 0 && ent.ringSlot < RING_SLOTS &&
        g_mfg.presentQueue && sc4 && g_mfg.extraRing[ent.ringSlot][0] && directCanCopyExtra)
    {
        const int mult = ent.mult; // 3, 4, 5, or 6
        const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
        const int64_t amdBase = g_mfg.amdBaseTicks.load(std::memory_order_acquire);
        const int64_t amdStep = g_mfg.amdStepTicks.load(std::memory_order_acquire);
        const int64_t amdD1   = g_mfg.amdDelay1Ticks.load(std::memory_order_acquire);
        const int64_t prevR   = g_mfg.lastRealFramePresentQpc.load(std::memory_order_acquire);

        int64_t subTicks = 0;
        int64_t effD1    = amdD1;
        int64_t directAnchorQpc = enterQpc.QuadPart;
        if (directMode) {
            const int64_t loTicks = (int64_t)(3.0 * qpcMs);
            const int64_t hiTicks = (int64_t)(125.0 * qpcMs);
            int64_t baseT = 0;
            const int rCnt = std::clamp(g_mfg.directG0RingCount, 0, 10);
            if (rCnt >= 6) {
                int64_t sum = 0, mn = g_mfg.directG0PeriodRing[0], mx = g_mfg.directG0PeriodRing[0];
                for (int i = 0; i < rCnt; ++i) {
                    int64_t v = g_mfg.directG0PeriodRing[i];
                    sum += v; if (v < mn) mn = v; if (v > mx) mx = v;
                }
                baseT = (sum - mn - mx) / (int64_t)(rCnt - 2);
            } else if (rCnt >= 2) {
                int64_t sum = 0;
                for (int i = 0; i < rCnt; ++i) sum += g_mfg.directG0PeriodRing[i];
                baseT = sum / (int64_t)rCnt;
            } else {
                const double seedMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 4.0, 60.0);
                baseT = (int64_t)(seedMs * qpcMs);
            }
            baseT = std::clamp(baseT, loTicks, hiTicks);
            // 0.960x safety factor leaves ~0.8-1.0 ms margin before larp.exe's next R_n so we NEVER overrun!
            subTicks = std::max<int64_t>(1, ((baseT * 960LL) / 1000LL) / (int64_t)mult);
            // larp.exe delivers G0 immediately (~0.6ms) after R_{n-1} and sleeps until T_base before R_n!
            // Anchor G0..G_{N-2} directly to R_{n-1} so G0 lands at 1/N, G1 at 2/N .. G_{N-2} at (N-1)/N, R_n at N/N!
            if (prevR > 0 && enterQpc.QuadPart >= prevR && (enterQpc.QuadPart - prevR) < subTicks * 2) {
                directAnchorQpc = prevR;
            } else {
                directAnchorQpc = enterQpc.QuadPart - subTicks;
            }
        } else if (g_mfg.pacerHookActive && amdStep > 0 && amdD1 > 0) {
            // Late-G0 deadline tightening (FFX-SC Async=OFF + Anti-Lag 2 titles such as DS2.exe):
            // When G0 arrives significantly later than prevR + amdStep (e.g. dtR2G0 = 5.6-9.0ms at 6x/4x while
            // amdStep = 2.8-4.3ms), AMD's presenter R_n deadline still sits near prevR + amdBase. Fitting G1..G_{N-2}
            // into the true remaining [tG0, prevR + amdBase] window prevents CASE 1 from overrunning into R_n
            // (eliminating 0.25-0.42ms G_{N-2}->R_n double-flip clumping and 2-frame fifo oscillation).
            // Zero effect on healthy games (dtR2G0 <= amdStep + 0.50ms) or post-hitch/inverted frames.
            if (prevR > 0 && amdBase > 0 && enterQpc.QuadPart > prevR && qpcMs > 0.0) {
                const int64_t dtR2G0Ticks     = enterQpc.QuadPart - prevR;
                const int64_t lateMarginTicks = (int64_t)(0.50 * qpcMs);
                const int64_t minRemTicks     = std::max<int64_t>(
                    (int64_t)(2.0 * qpcMs),
                    (int64_t)(ent.extraCnt + 1) * (int64_t)(1.15 * qpcMs));
                const bool likelyInverted = (g_mfg.phaseInvertStreak > 0) ||
                                            (g_mfg.lastRealGapG2RMs >= 0.0 && g_mfg.lastRealGapG2RMs < 0.90 &&
                                             dtR2G0Ticks >= (amdD1 * 72LL) / 100LL);
                if (!likelyInverted && dtR2G0Ticks > amdStep + lateMarginTicks && amdBase > dtR2G0Ticks + minRemTicks) {
                    const int64_t remToRealTicks = amdBase - dtR2G0Ticks;
                    if (remToRealTicks < effD1) {
                        effD1 = remToRealTicks;
                    }
                }
            }
            const int64_t marginTicks   = (int64_t)(0.35 * qpcMs);
            const int64_t maxTotalTicks = (effD1 > marginTicks) ? (effD1 - marginTicks) : (effD1 / 2);
            const int64_t maxSubTicks   = maxTotalTicks / (int64_t)std::max(1, ent.extraCnt);
            int64_t targetStep          = amdStep;
            if (effD1 < amdD1) {
                const int64_t fitStep = effD1 / (int64_t)(ent.extraCnt + 1);
                targetStep = std::min(targetStep, std::max<int64_t>((int64_t)(0.80 * qpcMs), fitStep));
            }
            subTicks = std::min(targetStep, maxSubTicks);
        } else {
            const double baseDtMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 5.0, 22.0);
            const double totalBudgetMs = std::clamp(baseDtMs * 0.30, 1.5, 5.2);
            subTicks = (int64_t)((totalBudgetMs / (double)std::max(1, ent.extraCnt)) * qpcMs);
        }
        const double subDtMs = (qpcMs > 0.0) ? ((double)subTicks / qpcMs) : 0.0;
        const LARGE_INTEGER tG0 = enterQpc;

        maybeAllowTearingRetry(true);
        const bool tearFreeCfg = g_mfg.tearFreeMailbox.load(std::memory_order_acquire);
        const bool gameVsync = g_mfg.gameRequestedVsync.load(std::memory_order_acquire);
        const bool canTearReal = g_mfg.realScCanTear.load(std::memory_order_acquire);
        const bool isFseReal = g_mfg.realScIsFullscreen.load(std::memory_order_acquire);
        const bool tearBlocked = g_mfg.tearingOverrideBlocked.load(std::memory_order_acquire);
        const bool wantTearFree = tearFreeCfg || (syncInterval > 0) || gameVsync;
        const bool canInjectTearing = !wantTearFree && canTearReal && !isFseReal && !tearBlocked;
        const UINT baseSubFlags = wantTearFree ? (flags & ~DXGI_PRESENT_ALLOW_TEARING) : (flags & DXGI_PRESENT_ALLOW_TEARING);
        UINT subFlags = (!wantTearFree && baseSubFlags == 0 && canInjectTearing) ? DXGI_PRESENT_ALLOW_TEARING : baseSubFlags;
        if (!(subFlags & DXGI_PRESENT_ALLOW_TEARING) && !g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) skipped (tearFree=%d si=%u gameVsync=%d canTear=%d fse=%d blocked=%d fgBypass=1 origFl=0x%X)\n",
                tearFreeCfg ? 1 : 0, syncInterval, gameVsync ? 1 : 0, canTearReal ? 1 : 0, isFseReal ? 1 : 0, tearBlocked ? 1 : 0, flags);
        }
        auto presentSubFrame = [&](UINT& useFl) -> HRESULT {
            const bool added = (useFl & DXGI_PRESENT_ALLOW_TEARING) && baseSubFlags == 0;
            HRESULT h = callOrig(0, useFl);
            if (h == DXGI_ERROR_INVALID_CALL && added) {
                g_mfg.tearingOverrideBlocked.store(true, std::memory_order_release);
                g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
                if (!g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) rejected by Present (hr=0x%08lX, retry=%d/4, si=%u, origFl=0x%X, canTear=%d, fse=%d)\n",
                        h, g_mfg.tearingRetryCount.load(std::memory_order_relaxed), syncInterval, flags, canTearReal ? 1 : 0, isFseReal ? 1 : 0);
                }
                useFl = 0;
                h = callOrig(0, 0);
            } else if (added && SUCCEEDED(h)) {
                g_mfg.tearingRetryCount.store(0, std::memory_order_relaxed);
                g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
            }
            return h;
        };
        UINT idx0 = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb0 = nullptr;
        if (SUCCEEDED(sc4->GetBuffer(idx0, IID_PPV_ARGS(&bb0))) && bb0 && ensurePresentCmd(bb0)) {
            fifoSyncMaybeCapture(bb0, ent.ringSlot);
            submitHudFix(bb0, ent.ringSlot, ent.extraCnt);
            if (needOverlay) {
                submitSubFrameBlitAsync(bb0, nullptr, D3D12_RESOURCE_STATE_COMMON, true, true);
            }
            if (g_mfg.pacingDiagEnabled && g_mfg.diagPixPhase == 1) {
                if (diagCaptureCenterPatch(bb0, 1)) {
                    g_mfg.diagPixPhase = 2;
                    g_mfg.diagPixHaveG1 = false;
                    g_mfg.diagPixHaveRaw = (ent.ringSlot >= 0 && ent.ringSlot < RING_SLOTS && g_mfg.g0RawRing[ent.ringSlot] && g_mfg.g0RawFilled[ent.ringSlot].load(std::memory_order_acquire))
                        ? diagCaptureCenterPatch(g_mfg.g0RawRing[ent.ringSlot], 4, D3D12_RESOURCE_STATE_COMMON) : false;
                    g_mfg.diagPixMult = mult;
                }
            }
            bb0->Release();
            bb0 = nullptr;

            if (g_mfg.pacingDiagEnabled) diagRecordPresent(sc, 1, mult);
            UINT64 g0PaceFv = 0;
            int64_t g0SigQpc = 0;
            if (g_mfg.paceFence && g_mfg.paceFenceG0Evt) {
                g0PaceFv = ++g_mfg.paceFenceSeq;
                g_mfg.presentQueue->Signal(g_mfg.paceFence, g0PaceFv);
                LARGE_INTEGER sq{};
                QueryPerformanceCounter(&sq);
                g0SigQpc = sq.QuadPart;
            }
            if (directMode && subTicks > 0) {
                // Place G0 cleanly at tAnchor + 1/N * T_base (eliminates 0.6ms R->G0 clump & gives GPU subDtMs head start!)
                hybridWaitUntil(directAnchorQpc + subTicks, std::clamp(subDtMs * 1.10, 0.5, 25.0));
            }
            Al2Source al2Src = Al2Source::None;
            void* al2Ext = resolveAmdAntiLag2Ext(sc, &al2Src, true);
            if (al2Ext && (al2Src == Al2Source::ProxyScPrivData || al2Src == Al2Source::DirectFallback)) {
                markAmdAntiLag2InterpolatedG0(al2Ext, al2Src);
            }
            LARGE_INTEGER c0{}, c1{};
            QueryPerformanceCounter(&c0);
            HRESULT hr = presentSubFrame(subFlags);
            QueryPerformanceCounter(&c1);
            double call0Ms = 1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);

            auto canContinue = [&]() -> bool {
                return SUCCEEDED(hr) &&
                       !g_mfg.scShuttingDown.load(std::memory_order_acquire) &&
                       !g_mfg.scResizing.load(std::memory_order_acquire);
            };

            double origMidMaxMs = 0.0, origLMs = 0.0;
            UINT64 g1PaceFv = 0;
            int64_t g1SigQpc = 0;
            int64_t effAnchorQpc = directMode ? (directAnchorQpc + subTicks) : tG0.QuadPart;
            int64_t effSubTicks  = subTicks;
            double  effSubDtMs   = subDtMs;
            int64_t leadBiasTicks = 0;
            for (int e = 0; e < ent.extraCnt; ++e) {
                if (!canContinue() || !g_mfg.extraRing[ent.ringSlot][e]) break;
                // Pre-stage GPU sub-frame blit IMMEDIATELY after previous Present() rotates FLIP_DISCARD backbuffer,
                // BEFORE CPU pacing sleep! Gives G1..G4 a full subDtMs (4-6 ms) GPU head start ahead of RT DispatchRays!
                UINT idxE = sc4->GetCurrentBackBufferIndex();
                ID3D12Resource* bbE = nullptr;
                if (FAILED(sc4->GetBuffer(idxE, IID_PPV_ARGS(&bbE))) || !bbE) break;
                submitSubFrameBlitAsync(bbE, g_mfg.extraRing[ent.ringSlot][e], D3D12_RESOURCE_STATE_COMMON, needOverlay, true);
                if (g_mfg.pacingDiagEnabled && e == 0 && g_mfg.diagPixPhase == 2) {
                    if (diagCaptureCenterPatch(bbE, 2)) {
                        g_mfg.diagPixHaveG1 = true;
                    }
                }
                bbE->Release();

                const int64_t exitMarginTicks = (int64_t)(0.45 * qpcMs);
                const int64_t exitLimitQpc    = (!directMode && g_mfg.pacerHookActive && effD1 > 0 && qpcMs > 0.0)
                    ? (tG0.QuadPart + std::max<int64_t>(0, effD1 - exitMarginTicks))
                    : ((directMode && qpcMs > 0.0) ? (directAnchorQpc + (int64_t)mult * subTicks - exitMarginTicks) : 0);
                if (e == 0 && g0PaceFv > 0 && g_mfg.paceFence && g_mfg.paceFenceG0Evt && exitLimitQpc > 0) {
                    // GPU-Anchored Sub-Frame Pacing:
                    // Wait (0% CPU spin, strictly bounded before exitLimitQpc!) for G0 to finish on GPU before scheduling G1..G_{N-2}.
                    const int64_t g0BaseAnchor = directMode ? (directAnchorQpc + subTicks) : tG0.QuadPart;
                    const int64_t minTailTicks    = (int64_t)((0.85 * (double)ent.extraCnt + 0.55) * qpcMs);
                    const int64_t maxAnchorQpc    = std::max(g0BaseAnchor + subTicks, exitLimitQpc - minTailTicks);
                    const int64_t clampedAnchorLimit = std::min(maxAnchorQpc, exitLimitQpc);
                    const bool g0AlreadyDoneOnEntry = (g_mfg.paceFence->GetCompletedValue() >= g0PaceFv);
                    int64_t g0DoneQpc = 0;
                    bool g0TimedOut = false;
                    if (g0AlreadyDoneOnEntry) {
                        LARGE_INTEGER nq{};
                        QueryPerformanceCounter(&nq);
                        g0DoneQpc = nq.QuadPart;
                    } else {
                        LARGE_INTEGER nq{};
                        QueryPerformanceCounter(&nq);
                        if (nq.QuadPart < clampedAnchorLimit) {
                            ResetEvent(g_mfg.paceFenceG0Evt);
                            if (SUCCEEDED(g_mfg.paceFence->SetEventOnCompletion(g0PaceFv, g_mfg.paceFenceG0Evt))) {
                                if (g_mfg.paceFence->GetCompletedValue() >= g0PaceFv) {
                                    QueryPerformanceCounter(&nq);
                                    g0DoneQpc = nq.QuadPart;
                                } else {
                                    HANDLE hTimer = getThreadHiResTimer();
                                    int64_t remTicks = clampedAnchorLimit - nq.QuadPart;
                                    DWORD wMs = (DWORD)std::clamp((int)std::ceil(double(remTicks) / qpcMs), 1, 16);
                                    if (hTimer && remTicks > 0) {
                                        int64_t wait100ns = (int64_t)((double)remTicks * (10000000.0 / (double)g_mfg.qpcFreq.QuadPart));
                                        if (wait100ns > 1000LL) {
                                            LARGE_INTEGER due{};
                                            due.QuadPart = -wait100ns;
                                            SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE);
                                            HANDLE hs[2] = { g_mfg.paceFenceG0Evt, hTimer };
                                            WaitForMultipleObjects(2, hs, FALSE, wMs);
                                        } else {
                                            WaitForSingleObject(g_mfg.paceFenceG0Evt, wMs);
                                        }
                                    } else {
                                        WaitForSingleObject(g_mfg.paceFenceG0Evt, wMs);
                                    }
                                    if (g_mfg.paceFence->GetCompletedValue() >= g0PaceFv) {
                                        QueryPerformanceCounter(&nq);
                                        g0DoneQpc = nq.QuadPart;
                                    }
                                }
                            }
                        }
                        if (g0DoneQpc == 0 && g_mfg.paceFence->GetCompletedValue() >= g0PaceFv) {
                            QueryPerformanceCounter(&nq);
                            g0DoneQpc = nq.QuadPart;
                        }
                        if (g0DoneQpc == 0) g0TimedOut = true;
                    }

                    const double measMs = (g0DoneQpc > g0SigQpc)
                        ? (double(g0DoneQpc - g0SigQpc) / qpcMs)
                        : (std::max(subDtMs, double(clampedAnchorLimit - g0SigQpc) / qpcMs) + 0.5);
                    if (measMs >= 0.0 && measMs < 40.0) {
                        float prev = g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
                        float alpha = (prev <= 0.01f) ? 1.0f : ((measMs > prev) ? 0.30f : 0.20f);
                        g_mfg.emaG0GpuLagMs.store(prev * (1.0f - alpha) + (float)measMs * alpha, std::memory_order_relaxed);
                    }

                    const double g1BaseMs = (double)g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
                    const double refLagMs = (mult >= 4 && g1BaseMs > 0.05) ? std::clamp(g1BaseMs, 0.25, 1.20) : 0.70;
                    // Re-anchor G1..G_{N-2} whenever G0 finishes late on GPU (> refLagMs + 0.50ms) so G0->G1
                    // never clumps on monitor scanout (e.g. 5.1ms -> 1.4ms judder under Async=OFF).
                    const double reanchorThreshMs = refLagMs + 0.50;
                    if (!g0TimedOut && !g0AlreadyDoneOnEntry && g0DoneQpc > 0 && measMs > reanchorThreshMs && g0DoneQpc < exitLimitQpc) {
                        // G0 finished late on GPU: anchor G1..G_{N-2} evenly across [G0_gpu_done, R_n_gpu_est]
                        // while strictly staying <= exitLimitQpc so R_n is NEVER delayed!
                        const int64_t rGpuEstQpc = directMode
                            ? (directAnchorQpc + (int64_t)mult * subTicks + (int64_t)(refLagMs * qpcMs))
                            : (tG0.QuadPart + effD1 + (int64_t)(refLagMs * qpcMs));
                        const int64_t remGpuTicks = std::max<int64_t>(0, rGpuEstQpc - g0DoneQpc);
                        const int64_t idealStep = remGpuTicks / (int64_t)(ent.extraCnt + 1);
                        const int64_t leadBias  = (int64_t)(std::min(0.45, refLagMs * 0.45) * qpcMs);
                        const int64_t maxStep   = std::max<int64_t>(0, (exitLimitQpc - g0DoneQpc + leadBias) / (int64_t)ent.extraCnt);
                        effAnchorQpc  = g0DoneQpc;
                        leadBiasTicks = leadBias;
                        effSubTicks   = std::min(std::min(idealStep, subTicks), maxStep);
                        effSubDtMs    = (double)effSubTicks / qpcMs;
                    } else if (g0TimedOut) {
                        // Equal remaining spacing fallback across [clampedAnchorLimit, exitLimitQpc] on timeout
                        const int64_t remAvail = std::max<int64_t>(0, exitLimitQpc - clampedAnchorLimit);
                        effAnchorQpc  = clampedAnchorLimit;
                        leadBiasTicks = 0;
                        effSubTicks   = std::min(subTicks, remAvail / (int64_t)std::max(1, ent.extraCnt));
                        effSubDtMs    = (double)effSubTicks / qpcMs;
                    }
                    int64_t tgtQpc = effAnchorQpc + (int64_t)(e + 1) * effSubTicks - leadBiasTicks;
                    if (tgtQpc > exitLimitQpc) tgtQpc = exitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, subDtMs));
                } else if (e == 1 && g1PaceFv > 0 && g_mfg.paceFenceG1Evt) {
                    int64_t doneQpc = 0;
                    int64_t tgtQpc = effAnchorQpc + (int64_t)(e + 1) * effSubTicks - leadBiasTicks;
                    if (exitLimitQpc > 0 && tgtQpc > exitLimitQpc) tgtQpc = exitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, subDtMs),
                        g_mfg.paceFence, g1PaceFv, g_mfg.paceFenceG1Evt, &doneQpc);
                    if (doneQpc > g1SigQpc && qpcMs > 0.0) {
                        double measMs = double(doneQpc - g1SigQpc) / qpcMs;
                        if (measMs >= 0.0 && measMs < 20.0) {
                            float prev = g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
                            float alpha = (prev <= 0.01f) ? 1.0f : 0.20f;
                            g_mfg.emaG1GpuLagMs.store(prev * (1.0f - alpha) + (float)measMs * alpha, std::memory_order_relaxed);
                        }
                    }
                } else {
                    int64_t tgtQpc = effAnchorQpc + (int64_t)(e + 1) * effSubTicks - leadBiasTicks;
                    if (exitLimitQpc > 0 && tgtQpc > exitLimitQpc) tgtQpc = exitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, subDtMs));
                }
                if (!canContinue()) break;

                if (al2Ext) markAmdAntiLag2ExtraSubFrame(al2Ext, al2Src);
                if (g_mfg.pacingDiagEnabled) diagRecordPresent(sc, 2 + e, mult);
                if (e == 0 && ent.extraCnt >= 2 && g_mfg.paceFence && g_mfg.paceFenceG1Evt) {
                    g1PaceFv = ++g_mfg.paceFenceSeq;
                    g_mfg.presentQueue->Signal(g_mfg.paceFence, g1PaceFv);
                    LARGE_INTEGER sq{};
                    QueryPerformanceCounter(&sq);
                    g1SigQpc = sq.QuadPart;
                }
                QueryPerformanceCounter(&c0);
                hr = presentSubFrame(subFlags);
                QueryPerformanceCounter(&c1);
                double callMs = 1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
                if (e + 1 == ent.extraCnt) {
                    g_mfg.lastGenLastPresentQpc = c0.QuadPart;
                    origLMs = callMs;
                } else if (callMs > origMidMaxMs) {
                    origMidMaxMs = callMs;
                }
            }

            // ZERO sleep in CASE 2 for AMD FFX-SwapChain (AMD sleeps remaining 1*subTicks outside R_n lock);
            // in Direct-SwapChain mode, align R_n cleanly to directAnchorQpc + mult * subTicks (= N/N * T_base)!
            g_mfg.haveRealTarget = false;
            if (directMode) {
                g_mfg.directRealTargetQpc  = directAnchorQpc + (int64_t)mult * subTicks;
                g_mfg.directRealMaxWaitMs  = std::clamp(subDtMs * 1.05, 0.5, 20.0);
                g_mfg.directHaveRealTarget = true;
            }

            const double remMs     = (qpcMs > 0.0) ? ((double)amdD1 / qpcMs) : 0.0;
            const double baseMs    = (qpcMs > 0.0) ? ((double)amdBase / qpcMs) : 0.0;
            const double amdStepMs = (qpcMs > 0.0) ? ((double)amdStep / qpcMs) : 0.0;
            const double dtR2G0Ms  = (prevR > 0 && qpcMs > 0.0) ? (double(enterQpc.QuadPart - prevR) / qpcMs) : dtSincePrevRealMs;
            g_mfg.lastGenDtR2G0Ms  = dtR2G0Ms;
            g_mfg.lastGenRemMs     = remMs;
            g_mfg.lastGenBaseMs    = baseMs;
            g_mfg.lastGenSubDtMs   = subDtMs;
            g_mfg.lastGenAmdStepMs = amdStepMs;
            g_mfg.lastGenMult      = mult;
            if (g_mfg.phaseFixVerifyBursts > 0)      --g_mfg.phaseFixVerifyBursts;
            if (g_mfg.phaseInvertSuppressBursts > 0) --g_mfg.phaseInvertSuppressBursts;

            if (doDiag && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG-DIAG GEN %dx: fifo=%zu bb0=%u dtR2G0=%.2fms base=%.2fms rem=%.2fms subDt=%.2fms callMs=(%.2f,%.2f,%.2f)\n",
                    mult, fifoLeft, idx0, dtR2G0Ms, baseMs, remMs, subDtMs, call0Ms, origMidMaxMs, origLMs);
            }

            uint64_t burst = g_mfg.totalMfgBursts.fetch_add(1, std::memory_order_relaxed) + 1;
            if (burst == 1 || burst == 10 || (burst % 300) == 0) {
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG LIVE %dx: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB)\n",
                        mult, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                        g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), subDtMs,
                        g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                        g_mfg.liveGpuUtilPct.load(),
                        g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                        g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed));
                }
            }

            return hr;
        }
        if (bb0) bb0->Release();
    }

    // CASE 2 (edi = 1): Real Frame R_n arriving after AMD's *outDelay1 sleep (ZERO Presenter sleep here!).
    g_mfg.haveRealTarget = false;
    if (directMode) {
        if (!ent.isGenerated) {
            // Measure true base frame period R_{n-1} -> R_n for uniform 1/N direct pacing
            if (fgActive && g_mfg.qpcFreq.QuadPart > 0) {
                const double qpcMs = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
                const int64_t loTicks = (int64_t)(3.0 * qpcMs);
                const int64_t hiTicks = (int64_t)(125.0 * qpcMs);
                if (g_mfg.directPrevRealBaseQpc > 0) {
                    int64_t dtR = enterQpc.QuadPart - g_mfg.directPrevRealBaseQpc;
                    if (dtR >= loTicks && dtR <= hiTicks) {
                        g_mfg.directG0PeriodRing[g_mfg.directG0RingIdx] = dtR;
                        g_mfg.directG0RingIdx = (g_mfg.directG0RingIdx + 1) % 10;
                        if (g_mfg.directG0RingCount < 10) g_mfg.directG0RingCount++;
                    } else if (dtR > hiTicks) {
                        g_mfg.directG0RingCount = 0;
                        g_mfg.directG0RingIdx = 0;
                    }
                }
                g_mfg.directPrevRealBaseQpc = enterQpc.QuadPart;
            } else {
                g_mfg.directPrevRealBaseQpc = 0;
            }
            tickDirectModeBaseFrame(syncInterval, fgActive, enterQpc.QuadPart);
            needOverlay = !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();
            if (g_mfg.directHaveRealTarget) {
                g_mfg.directHaveRealTarget = false;
                hybridWaitUntil(g_mfg.directRealTargetQpc, g_mfg.directRealMaxWaitMs);
            }
        } else if (fgActive && ent.mult == 2 && g_mfg.qpcFreq.QuadPart > 0) {
            // Direct-mode 2X pacing: place G0 cleanly at R_{n-1} + 0.5 * T_base (eliminates 0.6ms R->G0 clump at 2X too!)
            const double qpcMs = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
            const int64_t prevR = g_mfg.lastRealFramePresentQpc.load(std::memory_order_acquire);
            const double baseMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 4.0, 60.0);
            const int64_t halfTicks = (int64_t)(baseMs * 0.48 * qpcMs);
            if (prevR > 0 && enterQpc.QuadPart >= prevR && (enterQpc.QuadPart - prevR) < halfTicks) {
                hybridWaitUntil(prevR + halfTicks, std::clamp(baseMs * 0.52, 0.5, 32.0));
            }
        }
    }

    // Draw overlay if open (Home menu / F8 badge / toast) â€” non-blocking!
    if ((needOverlay || g_mfg.pacingDiagEnabled) && g_mfg.presentQueue && sc4) {
        if (g_mfg.pacingDiagEnabled) diagMaybeFlushPixDiff();
        UINT idx = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        if (SUCCEEDED(sc4->GetBuffer(idx, IID_PPV_ARGS(&bb))) && bb && ensurePresentCmd(bb)) {
            if (needOverlay) {
                submitSubFrameBlitAsync(bb, nullptr, D3D12_RESOURCE_STATE_COMMON, true, fgActive);
                // When late-attached onto a host SwapChain using a separate queue, wait briefly so
                // the overlay pass completes on `bb` before realSC->Present() scans it out.
                if (g_mfg.lateAttachedPresentQueue.load(std::memory_order_acquire) && g_mfg.fence && g_mfg.fenceEv) {
                    const UINT64 fv = g_mfg.fenceVal;
                    if (fv > 0 && g_mfg.fence->GetCompletedValue() < fv) {
                        if (SUCCEEDED(g_mfg.fence->SetEventOnCompletion(fv, g_mfg.fenceEv))) {
                            WaitForSingleObject(g_mfg.fenceEv, 20);
                        }
                    }
                }
            }
            if (g_mfg.pacingDiagEnabled && fgActive) {
                if (!ent.isGenerated) {
                    g_mfg.diagPixCounter++;
                    if (g_mfg.diagPixPhase == 2) {
                        if (diagCaptureCenterPatch(bb, 3)) {
                            g_mfg.diagPixPhase = 3;
                        } else {
                            g_mfg.diagPixPhase = 0;
                        }
                    } else if (g_mfg.diagPixPhase == 0 && g_mfg.diagPixCounter >= g_mfg.diagPixNextBurst) {
                        g_mfg.diagPixNextBurst = g_mfg.diagPixCounter + 120ULL;
                        if (diagCaptureCenterPatch(bb, 0)) {
                            g_mfg.diagPixPhase = 1;
                            g_mfg.diagPixHaveG1 = false;
                            g_mfg.diagPixHaveRaw = false;
                            g_mfg.diagPixMult = ent.mult;
                        }
                    }
                } else if (g_mfg.diagPixPhase == 1) {
                    // 2X generated frame arrives in CASE 2
                    if (diagCaptureCenterPatch(bb, 1)) {
                        g_mfg.diagPixPhase = 2;
                        g_mfg.diagPixHaveG1 = false;
                        g_mfg.diagPixHaveRaw = false;
                        g_mfg.diagPixMult = ent.mult;
                    }
                }
            }
            bb->Release();
        } else if (bb) {
            bb->Release();
        }
    }

    if (g_mfg.pacingDiagEnabled && fgActive) {
        diagRecordPresent(sc, ent.isGenerated ? 1 : 0, ent.mult);
    }
    if (fgActive && ent.mult <= 2) {
        if (ent.isGenerated && ent.mult == 2 && g_mfg.optiPluginHosted.load(std::memory_order_acquire)) {
            Al2Source al2Src = Al2Source::None;
            void* al2Ext = resolveAmdAntiLag2Ext(sc, &al2Src, true);
            if (al2Ext && al2Src != Al2Source::RealScPrivData) {
                markAmdAntiLag2InterpolatedG0(al2Ext, al2Src);
            }
        } else if (sc != g_mfg.al2NegCachedSc) {
            resolveAmdAntiLag2Ext(sc, nullptr, false);
        }
    }

    LARGE_INTEGER r0{}, r1{};
    QueryPerformanceCounter(&r0);
    const int64_t prevRealQpcFor2x = g_mfg.lastRealFramePresentQpc.load(std::memory_order_acquire);
    if (!ent.isGenerated) {
        g_mfg.lastRealFramePresentQpc.store(r0.QuadPart, std::memory_order_release);
    }
    maybeAllowTearingRetry(fgActive);
    const bool tearFreeCfg = g_mfg.tearFreeMailbox.load(std::memory_order_acquire);
    const bool gameVsync = g_mfg.gameRequestedVsync.load(std::memory_order_acquire);
    const bool isFseReal = g_mfg.realScIsFullscreen.load(std::memory_order_acquire);
    const bool canTearReal = g_mfg.realScCanTear.load(std::memory_order_acquire);
    const bool tearBlocked = g_mfg.tearingOverrideBlocked.load(std::memory_order_acquire);
    const bool fgVsyncBypass = fgActive && (g_mfg.multiplier.load(std::memory_order_relaxed) >= 2) && (!isFseReal || canTearReal);
    const bool wantTearFree = tearFreeCfg || (syncInterval > 0) || gameVsync;
    const UINT useSi = (fgVsyncBypass && syncInterval > 0) ? 0 : syncInterval;
    UINT useFlags = wantTearFree ? (flags & ~DXGI_PRESENT_ALLOW_TEARING) : flags;
    bool addedTearing = false;
    if (!wantTearFree && fgVsyncBypass && useSi == 0 && !(useFlags & DXGI_PRESENT_ALLOW_TEARING) &&
        canTearReal && !isFseReal && !tearBlocked)
    {
        useFlags |= DXGI_PRESENT_ALLOW_TEARING;
        addedTearing = true;
    }
    if (fgActive && useSi == 0 && !(useFlags & DXGI_PRESENT_ALLOW_TEARING) &&
        !g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) skipped (tearFree=%d si=%u gameVsync=%d canTear=%d fse=%d blocked=%d fgBypass=%d origFl=0x%X)\n",
            tearFreeCfg ? 1 : 0, syncInterval, gameVsync ? 1 : 0, canTearReal ? 1 : 0, isFseReal ? 1 : 0, tearBlocked ? 1 : 0, fgVsyncBypass ? 1 : 0, flags);
    }
    HRESULT hr = callOrig(useSi, useFlags);
    if (hr == DXGI_ERROR_INVALID_CALL && addedTearing) {
        g_mfg.tearingOverrideBlocked.store(true, std::memory_order_release);
        g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
        if (!g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) rejected by Present (hr=0x%08lX, retry=%d/4, si=%u, origFl=0x%X, canTear=%d, fse=%d)\n",
                hr, g_mfg.tearingRetryCount.load(std::memory_order_relaxed), useSi, flags, canTearReal ? 1 : 0, isFseReal ? 1 : 0);
        }
        useFlags = flags;
        hr = callOrig(useSi, useFlags);
    } else if (addedTearing && SUCCEEDED(hr)) {
        g_mfg.tearingRetryCount.store(0, std::memory_order_relaxed);
        g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
    }
    QueryPerformanceCounter(&r1);
    if (!directMode && fgActive && ent.mult == 2 && g_mfg.pacerHookActive && g_mfg.qpcFreq.QuadPart > 0) {
        const double qpcMs2x = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
        if (ent.isGenerated) {
            g_mfg.last2xG0PresentQpc = r0.QuadPart;
            if (prevRealQpcFor2x > 0 && r0.QuadPart > prevRealQpcFor2x) {
                const double dtR2G0 = double(r0.QuadPart - prevRealQpcFor2x) / qpcMs2x;
                const float vrrW = g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed);
                const double effR2G0 = (vrrW >= 0.5f) ? std::max(0.0, dtR2G0 - (double)vrrW) : dtR2G0;
                g_mfg.last2xDtR2G0Ms = (effR2G0 >= 0.5 && effR2G0 <= 65.0) ? effR2G0 : 0.0;
            } else {
                g_mfg.last2xDtR2G0Ms = 0.0;
            }
        } else if (g_mfg.last2xG0PresentQpc > 0 && r0.QuadPart > g_mfg.last2xG0PresentQpc && g_mfg.last2xDtR2G0Ms > 0.0) {
            const double dtG02R = double(r0.QuadPart - g_mfg.last2xG0PresentQpc) / qpcMs2x;
            const double baseMs2x = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 4.0, 65.0);
            if (dtG02R >= 0.05 && dtG02R <= 65.0 && (g_mfg.last2xDtR2G0Ms + dtG02R) <= baseMs2x * 1.45) {
                const double asymMs = std::max(0.0, (g_mfg.last2xDtR2G0Ms - dtG02R) * 0.5);
                const float prev = g_mfg.ema2xG0LateMs.load(std::memory_order_relaxed);
                const float alpha = (asymMs < (double)prev) ? 0.35f : 0.20f;
                g_mfg.ema2xG0LateMs.store(prev * (1.0f - alpha) + (float)asymMs * alpha, std::memory_order_relaxed);
            }
            g_mfg.last2xG0PresentQpc = 0;
            g_mfg.last2xDtR2G0Ms = 0.0;
        }
    }
    const double gapLastToRealMs = (!ent.isGenerated && ent.mult >= 3 && g_mfg.lastGenLastPresentQpc > 0 && g_mfg.qpcFreq.QuadPart > 0)
        ? (1000.0 * double(r0.QuadPart - g_mfg.lastGenLastPresentQpc) / double(g_mfg.qpcFreq.QuadPart)) : -1.0;
    if (!directMode && !ent.isGenerated && ent.mult >= 3 && gapLastToRealMs >= 0.0 && g_mfg.pacerHookActive) {
        g_mfg.lastRealGapG2RMs = gapLastToRealMs;
        // Presenter-thread-local inverted-phase detector:
        // If G0/R ever invert (e.g. after a loading stall or reset frame), CASE 1 mistakenly runs on R after AMD's
        // full *outDelay1 sleep (dtR2G0 >= 0.72 * rem) and AMD's next G0 arrives immediately (< 0.90ms -> gapG2R < 0.90ms).
        // Under VRR / Target FPS cap in 3x (e.g. 180 FPS target or 144Hz manual cap), normal in-phase frames also sleep
        // vrrWaitMs before G0, making raw dtR2G0 ~ rem and gapG2R < 0.90ms. Subtract active VRR wait and verify that any
        // phaseSkipNextGen actually heals the phase (circuit-breaker prevents infinite 2-frame skip + pacerReset=2 loops!).
        // Use un-tightened amdStepMs and 3x-aware rem floor (>= 5.0ms, base >= 8.0ms) so high-FPS 3x (85-100 Base FPS,
        // where rem = 6.7-7.9ms < 8.0ms) still detects and self-heals true G0/R inversion in 1 frame!
        const float vrrWaitNow = g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed);
        const double effDtR2G0Ms = (vrrWaitNow >= 0.5f)
            ? std::max(0.0, g_mfg.lastGenDtR2G0Ms - (double)vrrWaitNow)
            : g_mfg.lastGenDtR2G0Ms;
        const double refStepMs = (g_mfg.lastGenAmdStepMs > 0.0) ? g_mfg.lastGenAmdStepMs : g_mfg.lastGenSubDtMs;
        const bool invertedSig = (g_mfg.lastGenMult >= 3) && (refStepMs >= 1.8) &&
                                 (g_mfg.lastGenRemMs >= 5.0) && (g_mfg.lastGenBaseMs >= 8.0) &&
                                 (effDtR2G0Ms >= g_mfg.lastGenRemMs * 0.72) &&
                                 (gapLastToRealMs < 0.90);
        if (invertedSig) {
            g_mfg.phaseHealthyStreak = 0;
            if (g_mfg.phaseInvertSuppressBursts > 0) {
                g_mfg.phaseInvertStreak = 0;
            } else if (++g_mfg.phaseInvertStreak >= 2) {
                if (g_mfg.phaseFixVerifyBursts > 0 || g_mfg.phaseFixEmptyFollowup) {
                    g_mfg.phaseInvertSuppressBursts = 120;
                    g_mfg.phaseFixVerifyBursts = 0;
                    g_mfg.phaseFixEmptyFollowup = false;
                    g_mfg.phaseInvertStreak = 0;
                    if (g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Suppressed false-positive inverted-phase loop (dtR2G0=%.1fms vrrWait=%.1fms rem=%.1fms gapG2R=%.2fms)\n",
                            g_mfg.lastGenDtR2G0Ms, (double)vrrWaitNow, g_mfg.lastGenRemMs, gapLastToRealMs);
                    }
                } else {
                    g_mfg.phaseSkipNextGen = true;
                    g_mfg.phaseInvertStreak = 0;
                    g_mfg.requestPacerReset.store(2, std::memory_order_release);
                    if (g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Detected inverted G0/R phase (dtR2G0=%.1fms rem=%.1fms gapG2R=%.2fms) -> self-healing in 1 frame!\n",
                            g_mfg.lastGenDtR2G0Ms, g_mfg.lastGenRemMs, gapLastToRealMs);
                    }
                }
            }
        } else {
            g_mfg.phaseInvertStreak = 0;
            g_mfg.phaseFixEmptyFollowup = false;
            if (gapLastToRealMs >= 1.20) {
                if (++g_mfg.phaseHealthyStreak >= 4) {
                    g_mfg.phaseInvertSuppressBursts = 0;
                    g_mfg.phaseFixVerifyBursts = 0;
                }
            }
        }
    }
    if (doDiag && g_mfg.log) {
        double rMs = 1000.0 * double(r1.QuadPart - r0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
        g_mfg.log("[RDNA-MLFG] MFG-DIAG REAL: isGen=%d mult=%d fifo=%zu si=%u fl=0x%X dtPrev=%.2fms gapG2R=%.2fms callMs=%.2fms\n",
            ent.isGenerated ? 1 : 0, ent.mult, fifoLeft, useSi, useFlags, dtSincePrevRealMs, std::max(0.0, gapLastToRealMs), rMs);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_RealPresent(IDXGISwapChain* sc, UINT syncInterval, UINT flags) {
    return handleRealPresent(sc, syncInterval, flags, nullptr);
}

static HRESULT STDMETHODCALLTYPE hook_RealPresent1(IDXGISwapChain1* sc, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    return handleRealPresent(sc, syncInterval, flags, params);
}

static HRESULT STDMETHODCALLTYPE hook_RealResizeBuffers(
    IDXGISwapChain* sc, UINT bufCount, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags)
{
    if (sc != (IDXGISwapChain*)g_mfg.realSC) {
        return g_mfg.origResizeBuffers(sc, bufCount, w, h, fmt, flags);
    }
    const bool allowBufBump = !g_mfg.directSwapChainMode.load(std::memory_order_acquire) || isSafeDirectBufBumpHost();
    UINT adjBufCount = (allowBufBump && bufCount > 0 && bufCount < MIN_REAL_SWAPCHAIN_BUFFERS) ? MIN_REAL_SWAPCHAIN_BUFFERS : bufCount;
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directAddedWaitableFlag) {
        flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    }
    g_mfg.scResizing.store(true, std::memory_order_seq_cst);
    waitForActivePresentsZero(500);
    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        drainDirectGameQueueGpu();
        releasePresentGpuResources();
        if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers(%u->%u, %ux%u, fmt=%d)\n", bufCount, adjBufCount, w, h, (int)fmt);
        hr = g_mfg.origResizeBuffers(sc, adjBufCount, w, h, fmt, flags);
        if (FAILED(hr) && adjBufCount > 12u && bufCount < 12u) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers(%u) failed hr=0x%08lX -> retrying with 12 buffers\n", adjBufCount, hr);
            hr = g_mfg.origResizeBuffers(sc, 12u, w, h, fmt, flags);
        }
        if (FAILED(hr) && adjBufCount > 8u && bufCount < 8u) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers(%u) failed hr=0x%08lX -> retrying with 8 buffers\n", adjBufCount, hr);
            hr = g_mfg.origResizeBuffers(sc, 8u, w, h, fmt, flags);
        }
        if (FAILED(hr) && adjBufCount != bufCount) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers fallback -> retrying original bufCount=%u\n", bufCount);
            hr = g_mfg.origResizeBuffers(sc, bufCount, w, h, fmt, flags);
        }
        if (SUCCEEDED(hr) && g_mfg.realSC) {
            DXGI_SWAP_CHAIN_DESC1 sd1{};
            BOOL isFs = FALSE;
            g_mfg.realSC->GetFullscreenState(&isFs, nullptr);
            g_mfg.realScIsFullscreen.store(isFs != FALSE, std::memory_order_release);
            if (SUCCEEDED(g_mfg.realSC->GetDesc1(&sd1))) {
                g_mfg.realScCanTear.store((sd1.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0, std::memory_order_release);
                g_mfg.actualRealBufCount.store(sd1.BufferCount > 0 ? sd1.BufferCount : MIN_REAL_SWAPCHAIN_BUFFERS, std::memory_order_release);
                g_mfg.tele.onSwapChainInfo(sd1.Width, sd1.Height, sd1.Format, sd1.BufferCount, sd1.Flags,
                    g_mfg.cachedMonitorHz.load(std::memory_order_relaxed), isFs != FALSE);
            }
            resetTearingRetryState();
        }
    }
    g_mfg.scResizing.store(false, std::memory_order_seq_cst);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_RealResizeBuffers1(
    IDXGISwapChain3* sc, UINT bufCount, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags,
    const UINT* nodeMask, IUnknown* const* presentQueues)
{
    if ((IDXGISwapChain*)sc != (IDXGISwapChain*)g_mfg.realSC) {
        return g_mfg.origResizeBuffers1(sc, bufCount, w, h, fmt, flags, nodeMask, presentQueues);
    }
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directAddedWaitableFlag) {
        flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    }
    UINT adjBufCount = bufCount;
    UINT extMasks[16] = {};
    IUnknown* extQueues[16] = {};
    const UINT* passMasks = nodeMask;
    IUnknown* const* passQueues = presentQueues;
    if (bufCount == 0 && nodeMask && presentQueues) {
        // DXGI preserves existing BufferCount when bufCount == 0 and reads that many entries from
        // nodeMask/presentQueues. Because we inflated the real SwapChain to MIN_REAL_SWAPCHAIN_BUFFERS,
        // callers expecting 2-3 buffers may pass a smaller array -> safely broadcast entry [0] to actual count!
        DXGI_SWAP_CHAIN_DESC1 curSd{};
        UINT curCnt = g_mfg.actualRealBufCount.load(std::memory_order_acquire);
        if (SUCCEEDED(sc->GetDesc1(&curSd)) && curSd.BufferCount > 0) curCnt = curSd.BufferCount;
        if (curCnt > 16u) curCnt = 16u;
        for (UINT i = 0; i < curCnt; i++) {
            extMasks[i]  = nodeMask[0];
            extQueues[i] = (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directGameQueue && g_mfg.presentQueue)
                ? (IUnknown*)g_mfg.presentQueue : presentQueues[0];
        }
        passMasks  = extMasks;
        passQueues = extQueues;
    } else if ((!g_mfg.directSwapChainMode.load(std::memory_order_acquire) || isSafeDirectBufBumpHost()) &&
               bufCount > 0 && bufCount < MIN_REAL_SWAPCHAIN_BUFFERS) {
        adjBufCount = MIN_REAL_SWAPCHAIN_BUFFERS;
        if (nodeMask && presentQueues) {
            for (UINT i = 0; i < MIN_REAL_SWAPCHAIN_BUFFERS; i++) {
                extMasks[i]  = nodeMask[i < bufCount ? i : 0];
                extQueues[i] = (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directGameQueue && g_mfg.presentQueue)
                    ? (IUnknown*)g_mfg.presentQueue : presentQueues[i < bufCount ? i : 0];
            }
            passMasks  = extMasks;
            passQueues = extQueues;
        }
    } else if (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directGameQueue && g_mfg.presentQueue &&
               bufCount > 0 && bufCount <= 16u && nodeMask && presentQueues) {
        for (UINT i = 0; i < bufCount; i++) {
            extMasks[i]  = nodeMask[i];
            extQueues[i] = (IUnknown*)g_mfg.presentQueue;
        }
        passMasks  = extMasks;
        passQueues = extQueues;
    }
    g_mfg.scResizing.store(true, std::memory_order_seq_cst);
    waitForActivePresentsZero(500);
    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        drainDirectGameQueueGpu();
        releasePresentGpuResources();
        if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers1(%u->%u, %ux%u, fmt=%d)\n", bufCount, adjBufCount, w, h, (int)fmt);
        hr = g_mfg.origResizeBuffers1(sc, adjBufCount, w, h, fmt, flags, passMasks, passQueues);
        if (FAILED(hr) && adjBufCount > 12u && bufCount > 0 && bufCount < 12u) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers1(%u) failed hr=0x%08lX -> retrying with 12 buffers\n", adjBufCount, hr);
            hr = g_mfg.origResizeBuffers1(sc, 12u, w, h, fmt, flags, passMasks, passQueues);
        }
        if (FAILED(hr) && adjBufCount > 8u && bufCount > 0 && bufCount < 8u) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers1(%u) failed hr=0x%08lX -> retrying with 8 buffers\n", adjBufCount, hr);
            hr = g_mfg.origResizeBuffers1(sc, 8u, w, h, fmt, flags, passMasks, passQueues);
        }
        if (FAILED(hr) && adjBufCount != bufCount) {
            if (g_mfg.log) g_mfg.log("[RDNA-MLFG] MFG: ResizeBuffers1 fallback -> retrying original bufCount=%u\n", bufCount);
            hr = g_mfg.origResizeBuffers1(sc, bufCount, w, h, fmt, flags, nodeMask, presentQueues);
        }
        if (SUCCEEDED(hr) && g_mfg.realSC) {
            DXGI_SWAP_CHAIN_DESC1 sd1{};
            BOOL isFs = FALSE;
            g_mfg.realSC->GetFullscreenState(&isFs, nullptr);
            g_mfg.realScIsFullscreen.store(isFs != FALSE, std::memory_order_release);
            if (SUCCEEDED(g_mfg.realSC->GetDesc1(&sd1))) {
                g_mfg.realScCanTear.store((sd1.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0, std::memory_order_release);
                g_mfg.actualRealBufCount.store(sd1.BufferCount > 0 ? sd1.BufferCount : MIN_REAL_SWAPCHAIN_BUFFERS, std::memory_order_release);
                g_mfg.tele.onSwapChainInfo(sd1.Width, sd1.Height, sd1.Format, sd1.BufferCount, sd1.Flags,
                    g_mfg.cachedMonitorHz.load(std::memory_order_relaxed), isFs != FALSE);
            }
            resetTearingRetryState();
        }
    }
    g_mfg.scResizing.store(false, std::memory_order_seq_cst);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_RealSetMaxLatency(IDXGISwapChain2* sc, UINT maxLatency) {
    if ((IDXGISwapChain*)sc == (IDXGISwapChain*)g_mfg.realSC) {
        UINT actualCnt = g_mfg.actualRealBufCount.load(std::memory_order_acquire);
        UINT targetLat = (actualCnt > 0 && actualCnt < MIN_REAL_SWAPCHAIN_BUFFERS) ? actualCnt : MIN_REAL_SWAPCHAIN_BUFFERS;
        if (maxLatency < targetLat) maxLatency = targetLat;
    }
    return g_mfg.origSetMaxLatency(sc, maxLatency);
}

static void hookProxySwapChain(IDXGISwapChain4* proxySC) {
    if (!proxySC) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    g_mfg.proxySC = proxySC;
    g_mfg.lastSeenDispatchSeq.store(g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire), std::memory_order_release);
    void** vt = *(void***)proxySC;
    if (vt && vt != g_mfg.hookedProxyVt && vt != g_mfg.hookedRealVt) {
        DWORD oldP = 0;
        if (VirtualProtect(vt, 24 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            g_mfg.origProxyPresent  = (decltype(g_mfg.origProxyPresent))vt[8];
            g_mfg.origProxyPresent1 = (decltype(g_mfg.origProxyPresent1))vt[22];
            InterlockedExchangePointer(&vt[8],  (void*)hook_ProxyPresent);
            InterlockedExchangePointer(&vt[22], (void*)hook_ProxyPresent1);
            VirtualProtect(vt, 24 * sizeof(void*), oldP, &oldP);
            g_mfg.hookedProxyVt = vt;
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Hooked FFX proxy SwapChain=%p (lock-step FIFO phase active!)\n", proxySC);
            }
        } else if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG WARN: VirtualProtect failed on proxy SwapChain vtable=%p (err=%lu)\n", vt, GetLastError());
        }
    }
}

static void hookRealSwapChain(IDXGISwapChain4* realSC, ID3D12CommandQueue* presentQueue, HWND hwnd) {
    if (!realSC) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    if (g_mfg.realSC == realSC && g_mfg.hookedRealVt != nullptr) {
        if (presentQueue && !g_mfg.presentQueue) {
            g_mfg.presentQueue = presentQueue;
            g_mfg.presentQueue->AddRef();
            if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
                hookDirectQueueLocked(presentQueue);
            }
        }
        return;
    }
    if (g_mfg.realSC && g_mfg.realSC != realSC) {
        releasePresentGpuResources();
    }

    g_mfg.scShuttingDown.store(false, std::memory_order_release);
    g_mfg.scResizing.store(false, std::memory_order_release);
    g_mfg.vrrNextProxyQpc = 0;
    g_mfg.lastGenLastPresentQpc = 0;
    g_mfg.cachedBbValid = false;
    g_mfg.al2NegCachedSc = nullptr;
    g_mfg.al2NegProbeTick = 0;
    g_mfg.realSC = realSC;
    if (g_mfg.presentQueue != presentQueue) {
        unhookDirectQueueLocked();
        if (g_mfg.presentQueue) g_mfg.presentQueue->Release();
        g_mfg.presentQueue = presentQueue;
        if (g_mfg.presentQueue) g_mfg.presentQueue->AddRef();
    }
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
        ID3D12CommandQueue* watchQ = g_mfg.directGameQueue ? g_mfg.directGameQueue : g_mfg.presentQueue;
        if (watchQ) hookDirectQueueLocked(watchQ);
    }
    if (hwnd) {
        g_mfg.gameHwnd = hwnd;
        if (!g_mfg.optiPluginHosted.load(std::memory_order_acquire)) {
            OverlayInputBlocker::instance().ensureAttached(hwnd);
        }
    }
    g_mfg.lastMonitorPollTick = GetTickCount64();
    refreshMonitorHz(g_mfg.gameHwnd, true);

    // Ensure DXGI kernel flip queue allows all 4x sub-frame flips without throttling CompositionFence!
    DXGI_SWAP_CHAIN_DESC1 sd1{};
    UINT prevLat = 0, newLat = 0;
    HRESULT hrLat = S_FALSE;
    if (SUCCEEDED(realSC->GetDesc1(&sd1))) {
        BOOL isFs = FALSE;
        realSC->GetFullscreenState(&isFs, nullptr);
        g_mfg.realScCanTear.store((sd1.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0, std::memory_order_release);
        g_mfg.realScIsFullscreen.store(isFs != FALSE, std::memory_order_release);
        g_mfg.actualRealBufCount.store(sd1.BufferCount > 0 ? sd1.BufferCount : MIN_REAL_SWAPCHAIN_BUFFERS, std::memory_order_release);
        resetTearingRetryState();
        g_mfg.tele.onSwapChainInfo(sd1.Width, sd1.Height, sd1.Format, sd1.BufferCount, sd1.Flags,
            g_mfg.cachedMonitorHz.load(std::memory_order_relaxed), isFs != FALSE);
        if (sd1.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
            UINT targetLat = (sd1.BufferCount > 0 && sd1.BufferCount < MIN_REAL_SWAPCHAIN_BUFFERS)
                ? sd1.BufferCount : MIN_REAL_SWAPCHAIN_BUFFERS;
            realSC->GetMaximumFrameLatency(&prevLat);
            hrLat = realSC->SetMaximumFrameLatency(targetLat);
            realSC->GetMaximumFrameLatency(&newLat);
        }
    }
    if (presentQueue) {
        ID3D12Device* qDev = nullptr;
        if (SUCCEEDED(presentQueue->GetDevice(IID_PPV_ARGS(&qDev))) && qDev) {
            g_mfg.tele.bindAdapterFromDevice(qDev);
            qDev->Release();
        }
    }

    void** vt = *(void***)realSC;
    if (vt && vt != g_mfg.hookedRealVt) {
        DWORD oldP = 0;
        if (VirtualProtect(vt, 42 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            g_mfg.origPresent        = (decltype(g_mfg.origPresent))vt[8];
            g_mfg.origResizeBuffers  = (decltype(g_mfg.origResizeBuffers))vt[13];
            g_mfg.origPresent1       = (decltype(g_mfg.origPresent1))vt[22];
            g_mfg.origSetMaxLatency  = (decltype(g_mfg.origSetMaxLatency))vt[31];
            g_mfg.origResizeBuffers1 = (decltype(g_mfg.origResizeBuffers1))vt[39];
            InterlockedExchangePointer(&vt[8],  (void*)hook_RealPresent);
            InterlockedExchangePointer(&vt[13], (void*)hook_RealResizeBuffers);
            InterlockedExchangePointer(&vt[22], (void*)hook_RealPresent1);
            InterlockedExchangePointer(&vt[31], (void*)hook_RealSetMaxLatency);
            InterlockedExchangePointer(&vt[39], (void*)hook_RealResizeBuffers1);
            VirtualProtect(vt, 42 * sizeof(void*), oldP, &oldP);
            g_mfg.hookedRealVt = vt;
            if (g_mfg.log) {
                int qType = -1, qPrio = 0;
                if (presentQueue) {
                    D3D12_COMMAND_QUEUE_DESC qd = presentQueue->GetDesc();
                    qType = (int)qd.Type;
                    qPrio = qd.Priority;
                }
                const int sameGame = (presentQueue && presentQueue == g_mfg.scGameQueue) ? 1 : 0;
                g_mfg.log("[RDNA-MLFG] MFG: Hooked real DXGI SwapChain=%p queue=%p (type=%d prio=%d sameAsGame=%d) hwnd=%p realBufs=%u maxLat=%u->%u (hr=0x%08lX)\n",
                    realSC, presentQueue, qType, qPrio, sameGame, hwnd, sd1.BufferCount, prevLat, newLat, hrLat);
            }
        } else if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG WARN: VirtualProtect failed on real SwapChain vtable=%p (err=%lu)\n", vt, GetLastError());
        }
    }
}

static thread_local bool tls_inScCreate = false;

// Lightweight COM IDXGISwapChain4 proxy for standalone / direct-SwapChain hosts (e.g. larp.exe).
// 1. Exposes ordinary D3D12 Texture2D proxy backbuffers to the host (100% legal cross-queue access, ZERO 0x887A002B!).
// 2. Runs the real 12-buffer DXGI SwapChain exclusively on our dedicated HIGH-priority presentQueue.
// 3. Uses a dedicated HIGHEST-priority Async GPU-Anchored Pacer Thread so larp.exe's thread returns in ~0.1 ms
//    (ZERO Base FPS loss, 98% GPU busy!) while EVERY output frame (G0, G1..G4, R_n) flips on GPU completion
//    at exact 1/N * T_gpu spacing with ~0.2 ms gpuLag across ALL multipliers (2x..6x)!
struct DirectProxySwapChain final : public IDXGISwapChain4 {
    static constexpr UINT MAX_PROXY_BUFS = 16;
    static constexpr int  DIRECT_STAGE_SLOTS = 4; // 4 slots (> max 3 in-flight base frames) saves ~118 MB VRAM at 1440p!

    struct AsyncPresentJob {
        bool            isGen = false;
        int             mult = 2;
        int             ringSlot = -1;
        int             extraCnt = 0;
        int             stageSlot = -1;
        ID3D12Resource* stageTex = nullptr;
        UINT64          readyFenceVal = 0;
        UINT            syncInterval = 0;
        UINT            flags = 0;
        bool            hasPresent1 = false;
        DXGI_PRESENT_PARAMETERS present1{};
    };

    std::atomic<ULONG> refCnt{1};
    IDXGISwapChain4*   realSC = nullptr;
    ID3D12Device*      dev = nullptr;
    ID3D12Resource*    proxyBufs[MAX_PROXY_BUFS] = {};
    UINT64             proxyStageFence[MAX_PROXY_BUFS] = {};
    bool               proxyStageWasRedirected[MAX_PROXY_BUFS] = {};
    uint64_t           proxyStageFrameSeq[MAX_PROXY_BUFS] = {};
    uint64_t           directPresentFrameSeq = 1;
    ID3D12Resource*    g0Stage[DIRECT_STAGE_SLOTS] = {};
    ID3D12Resource*    realStage[DIRECT_STAGE_SLOTS] = {};
    bool               g0StageInUse[DIRECT_STAGE_SLOTS] = {};
    bool               realStageInUse[DIRECT_STAGE_SLOTS] = {};
    UINT64             g0StagePresentFence[DIRECT_STAGE_SLOTS] = {};
    UINT64             g0StageHudFence[DIRECT_STAGE_SLOTS] = {};
    UINT64             realStagePresentFence[DIRECT_STAGE_SLOTS] = {};
    UINT               proxyCount = 0;
    UINT               proxyIdx = 0;
    uint32_t           g0StageFallbackIdx = 0;
    uint32_t           realStageIdx = 0;
    DXGI_USAGE         origUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    bool               injectedWaitable = false;
    bool               proxyReady = false;

    // Dedicated Async GPU-Anchored Pacer Thread state
    std::mutex                  asyncMtx;
    std::deque<AsyncPresentJob> asyncQueue;
    HANDLE                      asyncWakeEvt = nullptr;
    HANDLE                      asyncSpaceEvt = nullptr;
    HANDLE                      asyncIdleEvt = nullptr;
    HANDLE                      asyncFenceEvt = nullptr;
    HANDLE                      gameFrameLimitEvt = nullptr;
    HANDLE                      asyncThread = nullptr;
    std::atomic<bool>           asyncStop{false};
    std::atomic<bool>           asyncPaused{false};
    std::atomic<bool>           asyncBusy{false};
    int64_t                     asyncPrevG0GpuQpc = 0;
    int64_t                     asyncGpuPeriodRing[10] = {};
    int                         asyncGpuRingIdx = 0;
    int                         asyncGpuRingCount = 0;
    int64_t                     asyncNextRealTargetQpc = 0;
    double                      asyncNextRealMaxWaitMs = 0.0;
    bool                        asyncHaveRealTarget = false;
    UINT64                      prevBaseStageFence = 0;
    std::atomic<UINT64>         asyncFrontFenceVal{0};
    int64_t                     asyncLastSubTicks = 0;
    int64_t                     asyncLastPresentQpc = 0;
    std::atomic<bool>           asyncHadUnpairedReal{false};
    std::atomic<uint64_t>       diagHoldExpandCount{0};
    std::atomic<uint64_t>       diagUnpairedRealCount{0};
    std::atomic<uint64_t>       diagSlotDropCount{0};
    std::atomic<uint64_t>       diagFifoSkipCount{0};

    // Dedicated Async Compute (ACE) queue for HUD-FIX so dedicatedPresentQ stays 100% pure blit (0 compute context switches!)
    static constexpr int        HUD_COMP_SLOTS = 4;
    ID3D12CommandQueue*         hudComputeQ = nullptr;
    ID3D12CommandAllocator*     hudComputeAlloc[HUD_COMP_SLOTS] = {};
    ID3D12GraphicsCommandList*  hudComputeCl[HUD_COMP_SLOTS] = {};
    ID3D12Fence*                hudComputeFence = nullptr;
    HANDLE                      hudComputeEvt = nullptr;
    UINT64                      hudComputeFenceVal[HUD_COMP_SLOTS] = {};
    UINT64                      hudComputeFenceSeq = 0;
    uint32_t                    hudComputeIdx = 0;

    void initHudComputeQueue() {
        if (!dev) return;
        D3D12_COMMAND_QUEUE_DESC cqd{};
        cqd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        cqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
        if (FAILED(dev->CreateCommandQueue(&cqd, IID_PPV_ARGS(&hudComputeQ))) || !hudComputeQ) {
            cqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            if (FAILED(dev->CreateCommandQueue(&cqd, IID_PPV_ARGS(&hudComputeQ))) || !hudComputeQ) return;
        }
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&hudComputeFence))) || !hudComputeFence) {
            releaseHudComputeQueue();
            return;
        }
        hudComputeEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!hudComputeEvt) { releaseHudComputeQueue(); return; }
        for (int i = 0; i < HUD_COMP_SLOTS; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&hudComputeAlloc[i]))) || !hudComputeAlloc[i] ||
                FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, hudComputeAlloc[i], nullptr, IID_PPV_ARGS(&hudComputeCl[i]))) || !hudComputeCl[i]) {
                releaseHudComputeQueue();
                return;
            }
            hudComputeCl[i]->Close();
            hudComputeFenceVal[i] = 0;
        }
    }

    void drainHudComputeQueueGpu() {
        if (hudComputeQ && hudComputeFence && hudComputeEvt) {
            UINT64 fv = ++hudComputeFenceSeq;
            if (SUCCEEDED(hudComputeQ->Signal(hudComputeFence, fv)) && hudComputeFence->GetCompletedValue() < fv) {
                ResetEvent(hudComputeEvt);
                if (SUCCEEDED(hudComputeFence->SetEventOnCompletion(fv, hudComputeEvt))) {
                    WaitForSingleObject(hudComputeEvt, 500);
                }
            }
        }
    }

    static void drainHudComputeQueueStatic(void* ctx) {
        if (ctx) static_cast<DirectProxySwapChain*>(ctx)->drainHudComputeQueueGpu();
    }

    void releaseHudComputeQueue() {
        drainHudComputeQueueGpu();
        for (int i = 0; i < HUD_COMP_SLOTS; ++i) {
            if (hudComputeCl[i])    { hudComputeCl[i]->Release();    hudComputeCl[i] = nullptr; }
            if (hudComputeAlloc[i]) { hudComputeAlloc[i]->Release(); hudComputeAlloc[i] = nullptr; }
            hudComputeFenceVal[i] = 0;
        }
        if (hudComputeEvt)   { CloseHandle(hudComputeEvt);  hudComputeEvt = nullptr; }
        if (hudComputeFence) { hudComputeFence->Release();  hudComputeFence = nullptr; }
        if (hudComputeQ)     { hudComputeQ->Release();      hudComputeQ = nullptr; }
        hudComputeFenceSeq = 0;
    }

    UINT64 submitHudFixAsyncCompute(ID3D12Resource* bb0, int slot, int cnt, UINT64 waitPresentFenceVal = 0) {
        if (!hudComputeQ || !hudComputeFence || !hudComputeEvt) return 0;
        const uint32_t cs = (hudComputeIdx++) % HUD_COMP_SLOTS;
        const UINT64 needed = hudComputeFenceVal[cs];
        if (needed > 0 && hudComputeFence->GetCompletedValue() < needed) {
            ResetEvent(hudComputeEvt);
            if (SUCCEEDED(hudComputeFence->SetEventOnCompletion(needed, hudComputeEvt))) {
                WaitForSingleObject(hudComputeEvt, 250);
            }
        }
        hudComputeAlloc[cs]->Reset();
        hudComputeCl[cs]->Reset(hudComputeAlloc[cs], nullptr);
        const bool ok = submitHudFix(bb0, slot, cnt, hudComputeCl[cs], false, &drainHudComputeQueueStatic, this);
        hudComputeCl[cs]->Close();
        if (!ok) return 0;
        // Order hudComputeQ AFTER dedicatedPresentQ's G0 blit on bb0 (job.stageTex) so DIRECT and COMPUTE
        // queues never perform concurrent COMMON <-> COPY_SOURCE transitions on the same staging resource!
        if (waitPresentFenceVal > 0 && g_mfg.fence && g_mfg.fence->GetCompletedValue() < waitPresentFenceVal) {
            hudComputeQ->Wait(g_mfg.fence, waitPresentFenceVal);
        }
        ID3D12CommandList* lists[] = { hudComputeCl[cs] };
        hudComputeQ->ExecuteCommandLists(1, lists);
        const UINT64 fv = ++hudComputeFenceSeq;
        hudComputeQ->Signal(hudComputeFence, fv);
        hudComputeFenceVal[cs] = fv;
        return fv;
    }

    DirectProxySwapChain(IDXGISwapChain4* sc, ID3D12Device* d, UINT wantCount, DXGI_USAGE usage, bool addedWaitable)
        : realSC(sc), dev(d), origUsage(usage), injectedWaitable(addedWaitable)
    {
        if (realSC) realSC->AddRef();
        if (dev) dev->AddRef();
        asyncWakeEvt      = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        asyncSpaceEvt     = CreateEventA(nullptr, TRUE,  TRUE,  nullptr);
        asyncIdleEvt      = CreateEventA(nullptr, TRUE,  TRUE,  nullptr);
        asyncFenceEvt     = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        gameFrameLimitEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        initHudComputeQueue();
        DXGI_SWAP_CHAIN_DESC1 sd{};
        if (realSC && SUCCEEDED(realSC->GetDesc1(&sd)) && sd.Width > 0 && sd.Height > 0) {
            proxyReady = createProxyBuffers(wantCount, sd.Width, sd.Height, sd.Format, usage);
        }
        if (proxyReady && asyncWakeEvt && asyncSpaceEvt && asyncIdleEvt && asyncFenceEvt) {
            asyncThread = CreateThread(nullptr, 0, &asyncPacerEntry, this, 0, nullptr);
            if (asyncThread) {
                SetThreadPriority(asyncThread, THREAD_PRIORITY_HIGHEST);
            } else {
                proxyReady = false;
            }
        } else {
            proxyReady = false;
        }
    }

    ~DirectProxySwapChain() {
        stopAsyncThread();
        drainDirectGameQueueGpu();
        {
            std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
            drainDirectStagingQueueGpu();
        }
        {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            drainPresentQueueGpu();
        }
        releaseHudComputeQueue();
        {
            std::lock_guard<std::mutex> lk(g_mfg.mtx);
            if (g_mfg.directProxySC == static_cast<IDXGISwapChain4*>(this)) {
                g_mfg.directProxySC = nullptr;
            }
        }
        clearProxyBufTable();
        releaseProxyBuffers();
        if (asyncWakeEvt)      { CloseHandle(asyncWakeEvt);      asyncWakeEvt = nullptr; }
        if (asyncSpaceEvt)     { CloseHandle(asyncSpaceEvt);     asyncSpaceEvt = nullptr; }
        if (asyncIdleEvt)      { CloseHandle(asyncIdleEvt);      asyncIdleEvt = nullptr; }
        if (asyncFenceEvt)     { CloseHandle(asyncFenceEvt);     asyncFenceEvt = nullptr; }
        if (gameFrameLimitEvt) { CloseHandle(gameFrameLimitEvt); gameFrameLimitEvt = nullptr; }
        if (realSC) { realSC->Release(); realSC = nullptr; }
        if (dev) { dev->Release(); dev = nullptr; }
    }

    void publishProxyBufTable() {
        for (UINT i = 0; i < MAX_PROXY_BUFS; ++i) {
            g_mfg.directProxyBufTable[i].store(i < proxyCount ? proxyBufs[i] : nullptr, std::memory_order_release);
            g_mfg.directProxyBufGenFlag[i].store(0u, std::memory_order_release);
            g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
            g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
        }
        g_mfg.directProxyBufCount.store(proxyCount, std::memory_order_release);
    }

    void clearProxyBufTable() {
        g_mfg.directProxyBufCount.store(0, std::memory_order_release);
        for (UINT i = 0; i < MAX_PROXY_BUFS; ++i) {
            g_mfg.directProxyBufTable[i].store(nullptr, std::memory_order_release);
            g_mfg.directProxyBufGenFlag[i].store(0u, std::memory_order_release);
            g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
            g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
        }
    }

    void releaseQueuedStageSlotsLocked() {
        for (const auto& qj : asyncQueue) {
            if (qj.stageSlot >= 0 && qj.stageSlot < DIRECT_STAGE_SLOTS) {
                if (qj.isGen) g0StageInUse[qj.stageSlot] = false;
                else realStageInUse[qj.stageSlot] = false;
            }
        }
    }

    void stopAsyncThread() {
        asyncStop.store(true, std::memory_order_release);
        asyncPaused.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(asyncMtx);
            releaseQueuedStageSlotsLocked();
            asyncQueue.clear();
            asyncFrontFenceVal.store(0ULL, std::memory_order_release);
            if (asyncSpaceEvt) SetEvent(asyncSpaceEvt);
        }
        if (asyncWakeEvt) SetEvent(asyncWakeEvt);
        if (asyncFenceEvt) SetEvent(asyncFenceEvt);
        if (asyncThread) {
            WaitForSingleObject(asyncThread, 1500);
            CloseHandle(asyncThread);
            asyncThread = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(asyncMtx);
            for (int i = 0; i < DIRECT_STAGE_SLOTS; ++i) {
                g0StageInUse[i] = false;
                realStageInUse[i] = false;
            }
        }
    }

    void pauseAndDrainAsyncPacer(bool dropPending) {
        asyncPaused.store(true, std::memory_order_release);
        if (dropPending) {
            std::lock_guard<std::mutex> lk(asyncMtx);
            releaseQueuedStageSlotsLocked();
            asyncQueue.clear();
            asyncFrontFenceVal.store(0ULL, std::memory_order_release);
            if (asyncSpaceEvt) SetEvent(asyncSpaceEvt);
        }
        if (asyncWakeEvt) SetEvent(asyncWakeEvt);
        if (dropPending && asyncFenceEvt) SetEvent(asyncFenceEvt);
        if (asyncIdleEvt) WaitForSingleObject(asyncIdleEvt, 500);
        if (dropPending) {
            std::lock_guard<std::mutex> lk(asyncMtx);
            for (int i = 0; i < DIRECT_STAGE_SLOTS; ++i) {
                g0StageInUse[i] = false;
                realStageInUse[i] = false;
            }
            if (asyncSpaceEvt) SetEvent(asyncSpaceEvt);
        }
        asyncPrevG0GpuQpc = 0;
        asyncGpuRingCount = 0;
        asyncGpuRingIdx = 0;
        asyncHaveRealTarget = false;
        asyncLastSubTicks = 0;
        asyncLastPresentQpc = 0;
        asyncHadUnpairedReal = false;
    }

    void resumeAsyncPacer() {
        asyncPaused.store(false, std::memory_order_release);
        if (asyncWakeEvt) SetEvent(asyncWakeEvt);
    }

    void releaseProxyBuffers() {
        clearProxyBufTable();
        for (UINT i = 0; i < MAX_PROXY_BUFS; ++i) {
            if (proxyBufs[i]) { proxyBufs[i]->Release(); proxyBufs[i] = nullptr; }
            proxyStageFence[i] = 0;
            proxyStageWasRedirected[i] = false;
            proxyStageFrameSeq[i] = 0;
        }
        for (int i = 0; i < DIRECT_STAGE_SLOTS; ++i) {
            if (g0Stage[i])   { g0Stage[i]->Release();   g0Stage[i] = nullptr; }
            if (realStage[i]) { realStage[i]->Release(); realStage[i] = nullptr; }
            g0StageInUse[i] = false;
            realStageInUse[i] = false;
            g0StagePresentFence[i] = 0;
            g0StageHudFence[i] = 0;
            realStagePresentFence[i] = 0;
        }
        proxyCount = 0;
        proxyIdx = 0;
        g0StageFallbackIdx = 0;
        realStageIdx = 0;
        prevBaseStageFence = 0;
    }

    bool createProxyBuffers(UINT cnt, UINT w, UINT h, DXGI_FORMAT fmt, DXGI_USAGE usage) {
        releaseProxyBuffers();
        if (!dev || w == 0 || h == 0) return false;
        cnt = std::clamp<UINT>(cnt, 2u, MAX_PROXY_BUFS);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = fmt;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (usage & DXGI_USAGE_UNORDERED_ACCESS) {
            rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        for (UINT i = 0; i < cnt; ++i) {
            HRESULT hr = dev->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
                nullptr, IID_PPV_ARGS(&proxyBufs[i]));
            if (FAILED(hr) && (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
                rd.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                hr = dev->CreateCommittedResource(
                    &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
                    nullptr, IID_PPV_ARGS(&proxyBufs[i]));
            }
            if (FAILED(hr) || !proxyBufs[i]) {
                releaseProxyBuffers();
                return false;
            }
        }
        // Staging rings for Async GPU-Anchored Pacer Thread (copy-only DEFAULT Texture2Ds, minimal footprint)
        D3D12_RESOURCE_DESC sd = rd;
        sd.Flags = D3D12_RESOURCE_FLAG_NONE;
        for (int i = 0; i < DIRECT_STAGE_SLOTS; ++i) {
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g0Stage[i]))) || !g0Stage[i] ||
                FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&realStage[i]))) || !realStage[i])
            {
                releaseProxyBuffers();
                return false;
            }
        }
        proxyCount = cnt;
        proxyIdx = 0;
        publishProxyBufTable();
        return true;
    }

    HRESULT callRawOrigPresentLocked(UINT si, UINT flags, const DXGI_PRESENT_PARAMETERS* p1, bool fgNow) {
        g_mfg.totalRealPresents.fetch_add(1, std::memory_order_relaxed);
        HRESULT hrP = (p1 && g_mfg.origPresent1)
            ? g_mfg.origPresent1((IDXGISwapChain1*)realSC, si, flags, p1)
            : (g_mfg.origPresent ? g_mfg.origPresent(realSC, si, flags) : realSC->Present(si, flags));
        if (SUCCEEDED(hrP) && !(flags & DXGI_PRESENT_TEST) && g_mfg.qpcFreq.QuadPart > 0) {
            LARGE_INTEGER pq{};
            QueryPerformanceCounter(&pq);
            if (g_mfg.lastOutPresentQpc > 0) {
                float outDtMs = (float)(1000.0 * double(pq.QuadPart - g_mfg.lastOutPresentQpc) / double(g_mfg.qpcFreq.QuadPart));
                int selM = g_mfg.atomicSelectedMode.load(std::memory_order_relaxed);
                g_mfg.tele.recordOutputPresent(fgNow, selM, g_mfg.multiplier.load(std::memory_order_relaxed), outDtMs);
                if (outDtMs > 0.25f && outDtMs < 250.0f) {
                    if (g_mfg.prevOutPresentDtMs > 0.25f) {
                        const float jit = std::min(fabsf(outDtMs - g_mfg.prevOutPresentDtMs), 50.0f);
                        const float oldJ = g_mfg.liveJitterMs.load(std::memory_order_relaxed);
                        const float alpha = fgNow ? 0.05f : 0.10f;
                        g_mfg.liveJitterMs.store(oldJ * (1.0f - alpha) + jit * alpha, std::memory_order_relaxed);
                    }
                    g_mfg.prevOutPresentDtMs = outDtMs;
                }
            }
            g_mfg.lastOutPresentQpc = pq.QuadPart;
        }
        return hrP;
    }

    HRESULT presentStagedFrame(
        ID3D12Resource* srcTex, int diagKind, int mult, UINT syncInterval, UINT flags,
        const DXGI_PRESENT_PARAMETERS* p1, bool fgNow, UINT64* outPresentFenceVal = nullptr)
    {
        if (outPresentFenceVal) *outPresentFenceVal = 0;
        if (!realSC || !srcTex || !g_mfg.presentQueue) return S_OK;
        maybeAllowTearingRetry(fgNow);
        const bool tearFreeCfg = g_mfg.tearFreeMailbox.load(std::memory_order_acquire);
        const bool gameVsync = g_mfg.gameRequestedVsync.load(std::memory_order_acquire);
        const bool canTearReal = g_mfg.realScCanTear.load(std::memory_order_acquire);
        const bool isFseReal = g_mfg.realScIsFullscreen.load(std::memory_order_acquire);
        const bool tearBlocked = g_mfg.tearingOverrideBlocked.load(std::memory_order_acquire);
        const bool wantTearFree = tearFreeCfg || (syncInterval > 0) || gameVsync;
        const bool canInjectTearing = !wantTearFree && canTearReal && !isFseReal && !tearBlocked;
        const UINT baseFlags = wantTearFree ? (flags & ~DXGI_PRESENT_ALLOW_TEARING) : (flags & DXGI_PRESENT_ALLOW_TEARING);
        UINT useFlags = (!wantTearFree && baseFlags == 0 && canInjectTearing) ? DXGI_PRESENT_ALLOW_TEARING : baseFlags;
        const UINT useSi = fgNow ? 0u : syncInterval;
        if (fgNow && useSi == 0 && !(useFlags & DXGI_PRESENT_ALLOW_TEARING) &&
            !g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) skipped (tearFree=%d si=%u gameVsync=%d canTear=%d fse=%d blocked=%d fgBypass=1 origFl=0x%X)\n",
                tearFreeCfg ? 1 : 0, syncInterval, gameVsync ? 1 : 0, canTearReal ? 1 : 0, isFseReal ? 1 : 0, tearBlocked ? 1 : 0, flags);
        }
        const bool needOverlay = !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();

        std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
        if (g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
            g_mfg.scResizing.load(std::memory_order_acquire)) {
            return S_OK;
        }
        if (g_mfg.pacingDiagEnabled) diagMaybeFlushPixDiff();
        UINT idx = realSC->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        if (SUCCEEDED(realSC->GetBuffer(idx, IID_PPV_ARGS(&bb))) && bb) {
            if (ensurePresentCmd(bb)) {
                submitSubFrameBlitAsync(bb, srcTex, D3D12_RESOURCE_STATE_COMMON, needOverlay, fgNow);
                if (outPresentFenceVal) *outPresentFenceVal = g_mfg.fenceVal;
                if (g_mfg.pacingDiagEnabled && fgNow) {
                    if (diagKind == 0) {
                        g_mfg.diagPixCounter++;
                        if (g_mfg.diagPixPhase == 2) {
                            g_mfg.diagPixPhase = diagCaptureCenterPatch(bb, 3) ? 3 : 0;
                        } else if (g_mfg.diagPixPhase == 0 && g_mfg.diagPixCounter >= g_mfg.diagPixNextBurst) {
                            g_mfg.diagPixNextBurst = g_mfg.diagPixCounter + 120ULL;
                            if (diagCaptureCenterPatch(bb, 0)) {
                                g_mfg.diagPixPhase = 1;
                                g_mfg.diagPixHaveG1 = false;
                                g_mfg.diagPixMult = mult;
                            }
                        }
                    } else if (diagKind == 1 && g_mfg.diagPixPhase == 1) {
                        if (diagCaptureCenterPatch(bb, 1)) {
                            g_mfg.diagPixPhase = 2;
                            g_mfg.diagPixHaveG1 = false;
                            g_mfg.diagPixMult = mult;
                        }
                    } else if (diagKind == 2 && g_mfg.diagPixPhase == 2) {
                        if (diagCaptureCenterPatch(bb, 2)) {
                            g_mfg.diagPixHaveG1 = true;
                        }
                    }
                }
            }
            bb->Release();
        }
        if (g_mfg.pacingDiagEnabled && fgNow) {
            diagRecordPresent(realSC, diagKind, mult);
        }
        const bool addedTearing = (useFlags & DXGI_PRESENT_ALLOW_TEARING) && baseFlags == 0;
        HRESULT hr = callRawOrigPresentLocked(useSi, useFlags, p1, fgNow);
        if (hr == DXGI_ERROR_INVALID_CALL && addedTearing) {
            g_mfg.tearingOverrideBlocked.store(true, std::memory_order_release);
            g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
            if (!g_mfg.tearingDiagLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: ALLOW_TEARING (0x200) rejected by Present (hr=0x%08lX, retry=%d/4, si=%u, origFl=0x%X, canTear=%d, fse=%d)\n",
                    hr, g_mfg.tearingRetryCount.load(std::memory_order_relaxed), useSi, flags, canTearReal ? 1 : 0, isFseReal ? 1 : 0);
            }
            hr = callRawOrigPresentLocked(useSi, 0, p1, fgNow);
        } else if (addedTearing && SUCCEEDED(hr)) {
            g_mfg.tearingRetryCount.store(0, std::memory_order_relaxed);
            g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
        }
        return hr;
    }

    static DWORD WINAPI asyncPacerEntry(LPVOID param) {
        static_cast<DirectProxySwapChain*>(param)->asyncPacerLoop();
        return 0;
    }

    void waitFenceGpuDone(UINT64 fv) {
        if (fv == 0 || !g_mfg.directSyncFence || !asyncFenceEvt) return;
        if (g_mfg.directSyncFence->GetCompletedValue() >= fv) return;
        ResetEvent(asyncFenceEvt);
        if (SUCCEEDED(g_mfg.directSyncFence->SetEventOnCompletion(fv, asyncFenceEvt))) {
            WaitForSingleObject(asyncFenceEvt, 250);
        }
    }

    bool waitUntilOrNextReady(int64_t targetQpc, double maxWaitMs) {
        auto isInterrupted = [&]() -> bool {
            if (asyncStop.load(std::memory_order_acquire) ||
                asyncPaused.load(std::memory_order_acquire) ||
                g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                g_mfg.scResizing.load(std::memory_order_acquire)) {
                return true;
            }
            const UINT64 nf = asyncFrontFenceVal.load(std::memory_order_acquire);
            return (nf > 0 && g_mfg.directSyncFence && g_mfg.directSyncFence->GetCompletedValue() >= nf);
        };
        if (isInterrupted()) return true;
        if (g_mfg.qpcFreq.QuadPart <= 0) return false;
        const double qpcMs = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const int64_t maxTicks = (int64_t)(std::max(0.0, maxWaitMs) * qpcMs);
        const int64_t deadline = (maxWaitMs > 0.0) ? std::min<int64_t>(targetQpc, now.QuadPart + maxTicks) : targetQpc;
        while (now.QuadPart < deadline) {
            if (isInterrupted()) return true;
            const double remMs = double(deadline - now.QuadPart) / qpcMs;
            if (remMs > 2.0) {
                Sleep(1);
                QueryPerformanceCounter(&now);
            } else {
                for (int i = 0; i < 64; ++i) {
                    YieldProcessor();
                }
                QueryPerformanceCounter(&now);
            }
        }
        return isInterrupted();
    }

    void asyncPacerLoop() {
        while (!asyncStop.load(std::memory_order_acquire)) {
            AsyncPresentJob job{};
            bool haveJob = false;
            size_t qDepthAfterPop = 0;
            UINT64 nextGenFenceVal = 0;
            {
                std::lock_guard<std::mutex> lk(asyncMtx);
                if (!asyncPaused.load(std::memory_order_acquire) && !asyncQueue.empty()) {
                    job = asyncQueue.front();
                    asyncQueue.pop_front();
                    qDepthAfterPop = asyncQueue.size();
                    asyncFrontFenceVal.store(asyncQueue.empty() ? 0ULL : asyncQueue.front().readyFenceVal, std::memory_order_release);
                    for (const auto& qj : asyncQueue) {
                        if (qj.isGen && nextGenFenceVal == 0 && qj.readyFenceVal > 0) {
                            nextGenFenceVal = qj.readyFenceVal;
                        }
                    }
                    haveJob = true;
                    asyncBusy.store(true, std::memory_order_release);
                    if (asyncIdleEvt) ResetEvent(asyncIdleEvt);
                    if (asyncSpaceEvt && qDepthAfterPop < 6) {
                        SetEvent(asyncSpaceEvt);
                    }
                } else {
                    asyncBusy.store(false, std::memory_order_release);
                    if (asyncIdleEvt && (asyncQueue.empty() || asyncPaused.load(std::memory_order_acquire))) {
                        SetEvent(asyncIdleEvt);
                    }
                }
            }
            if (!haveJob) {
                WaitForSingleObject(asyncWakeEvt, 50);
                continue;
            }

            // Always release this job's staging slot (with latest GPU-read fences) on EVERY exit path!
            UINT64 lastStagePresentFv = 0;
            UINT64 lastStageHudFv = 0;
            struct StageSlotReleaseGuard {
                DirectProxySwapChain* self;
                bool isGen;
                int slot;
                UINT64& presentFv;
                UINT64& hudFv;
                ~StageSlotReleaseGuard() {
                    if (slot < 0 || slot >= DIRECT_STAGE_SLOTS) return;
                    std::lock_guard<std::mutex> lk(self->asyncMtx);
                    if (isGen) {
                        if (presentFv > self->g0StagePresentFence[slot]) self->g0StagePresentFence[slot] = presentFv;
                        if (hudFv > self->g0StageHudFence[slot]) self->g0StageHudFence[slot] = hudFv;
                        self->g0StageInUse[slot] = false;
                    } else {
                        if (presentFv > self->realStagePresentFence[slot]) self->realStagePresentFence[slot] = presentFv;
                        self->realStageInUse[slot] = false;
                    }
                    if (self->asyncSpaceEvt && self->asyncQueue.size() < 6) {
                        SetEvent(self->asyncSpaceEvt);
                    }
                }
            } stageSlotGuard{ this, job.isGen, job.stageSlot, lastStagePresentFv, lastStageHudFv };

            if (asyncStop.load(std::memory_order_acquire) ||
                asyncPaused.load(std::memory_order_acquire) ||
                g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                g_mfg.scResizing.load(std::memory_order_acquire))
            {
                continue;
            }

            const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
            const DXGI_PRESENT_PARAMETERS* p1 = job.hasPresent1 ? &job.present1 : nullptr;

            if (job.isGen) {
                // 1. Wait (0% CPU) for exact hardware GPU completion of Frame N (3D + MLFG + HUD-FIX)!
                waitFenceGpuDone(job.readyFenceVal);
                if (asyncStop.load(std::memory_order_acquire) ||
                    asyncPaused.load(std::memory_order_acquire) ||
                    g_mfg.scResizing.load(std::memory_order_acquire)) {
                    continue;
                }
                LARGE_INTEGER t0{};
                QueryPerformanceCounter(&t0);

                // Refresh live GPU-completed backlog AFTER waitFenceGpuDone(Frame N) returns!
                // Count ONLY queued G0 jobs whose GPU fence has ALREADY completed — CPU-pipelined frames
                // still rendering on GPU are NOT backlog and must NEVER trigger pace compression!
                int readyGenInQ = 0;
                {
                    const UINT64 doneFv = g_mfg.directSyncFence ? g_mfg.directSyncFence->GetCompletedValue() : 0ULL;
                    std::lock_guard<std::mutex> lk(asyncMtx);
                    nextGenFenceVal = 0;
                    for (const auto& qj : asyncQueue) {
                        if (qj.isGen) {
                            if (nextGenFenceVal == 0 && qj.readyFenceVal > 0) {
                                nextGenFenceVal = qj.readyFenceVal;
                            }
                            if (qj.readyFenceVal > 0 && doneFv >= qj.readyFenceVal) {
                                readyGenInQ++;
                            }
                        }
                    }
                }

                // 2. Measure true hardware GPU base period T_gpu (6-sample trimmed mean + GPU-bound upper variance spread)
                const int64_t loTicks = (int64_t)(3.0 * qpcMs);
                const int64_t hiTicks = (int64_t)(125.0 * qpcMs);
                if (asyncHadUnpairedReal) {
                    asyncHadUnpairedReal = false;
                } else if (asyncPrevG0GpuQpc > 0) {
                    int64_t dtG = t0.QuadPart - asyncPrevG0GpuQpc;
                    if (dtG >= loTicks && dtG <= hiTicks) {
                        asyncGpuPeriodRing[asyncGpuRingIdx] = dtG;
                        asyncGpuRingIdx = (asyncGpuRingIdx + 1) % 6;
                        if (asyncGpuRingCount < 6) asyncGpuRingCount++;
                    } else if (dtG > hiTicks) {
                        asyncGpuRingCount = 0;
                        asyncGpuRingIdx = 0;
                    }
                }
                asyncPrevG0GpuQpc = t0.QuadPart;

                int64_t baseGpuT = 0;
                const int rCnt = std::clamp(asyncGpuRingCount, 0, 6);
                if (rCnt >= 4) {
                    int64_t sum = 0, mn = asyncGpuPeriodRing[0], mx = asyncGpuPeriodRing[0], mx2 = 0;
                    int mxIdx = 0;
                    for (int i = 0; i < rCnt; ++i) {
                        int64_t v = asyncGpuPeriodRing[i];
                        sum += v;
                        if (v < mn) mn = v;
                        if (v > mx) { mx = v; mxIdx = i; }
                    }
                    for (int i = 0; i < rCnt; ++i) {
                        if (i != mxIdx && asyncGpuPeriodRing[i] > mx2) mx2 = asyncGpuPeriodRing[i];
                    }
                    const int64_t trimMean = (sum - mn - mx) / (int64_t)(rCnt - 2);
                    baseGpuT = trimMean;
                    // Under high GPU load with zero completed GPU backlog, blend modestly toward the 2nd-largest
                    // recent GPU period (mx2, still rejecting isolated single-frame hitches) capped at +12% so
                    // G0..G_{N-2}..R_n distribute across actual GPU-bound variance instead of front-loading into
                    // an R_n -> G0_{N+1} stall!
                    if (readyGenInQ == 0 && mx2 > trimMean && g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed) >= 80.0f) {
                        const int64_t extraSpread = std::min<int64_t>((mx2 - trimMean) / 3, (trimMean * 120LL) / 1000LL);
                        baseGpuT = trimMean + extraSpread;
                    }
                } else if (rCnt >= 2) {
                    int64_t sum = 0;
                    for (int i = 0; i < rCnt; ++i) sum += asyncGpuPeriodRing[i];
                    baseGpuT = sum / (int64_t)rCnt;
                } else {
                    const double seedMs = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 4.0, 60.0);
                    baseGpuT = (int64_t)(seedMs * qpcMs);
                }
                baseGpuT = std::clamp(baseGpuT, loTicks, hiTicks);
                const int wantMult = std::clamp(g_mfg.multiplier.load(std::memory_order_relaxed), 2, 6);
                const bool resetHoldExpand = (job.extraCnt <= 0 && wantMult >= 3 && job.stageTex != nullptr);
                const int effMult = resetHoldExpand ? wantMult : std::clamp(job.mult, 2, 6);
                // GPU-fence-verified backlog pacing: only compress subTicks when completed GPU frames are
                // actually waiting in asyncQueue (never on raw CPU qDepthAfterPop while GPU is busy!).
                const int64_t paceScale = (readyGenInQ >= 2) ? 840LL : ((readyGenInQ == 1) ? 920LL : 990LL);
                const int64_t subTicks = std::max<int64_t>(1, ((baseGpuT * paceScale) / 1000LL) / (int64_t)effMult);
                asyncLastSubTicks = subTicks;
                const double subDtMs = (qpcMs > 0.0) ? ((double)subTicks / qpcMs) : 0.0;

                // 3. Enforce minimum R_n -> G0_{N+1} spacing when zero completed GPU backlog exists
                // (prevents 0.3-2.3 ms double-flip stutter during base frametime speedups, zero latency under backlog),
                // then flip G0 on EMPTY HIGH-priority dedicatedPresentQ!
                if (readyGenInQ == 0 && asyncLastPresentQpc > 0 && asyncLastSubTicks > 0 && qpcMs > 0.0) {
                    const int64_t minGapTicks = (std::min<int64_t>(subTicks, asyncLastSubTicks) * 850LL) / 1000LL;
                    const int64_t g0FloorQpc = asyncLastPresentQpc + minGapTicks;
                    if (t0.QuadPart < g0FloorQpc) {
                        hybridWaitUntil(g0FloorQpc, std::clamp((double)minGapTicks / qpcMs, 0.5, 12.0));
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            continue;
                        }
                    }
                }
                UINT64 g0PresentFv = 0;
                presentStagedFrame(job.stageTex, 1, effMult, job.syncInterval, job.flags, p1, true, &g0PresentFv);
                if (g0PresentFv > lastStagePresentFv) lastStagePresentFv = g0PresentFv;
                int64_t g0AnchorQpc = t0.QuadPart;
                {
                    LARGE_INTEGER pq{};
                    QueryPerformanceCounter(&pq);
                    asyncLastPresentQpc = pq.QuadPart;
                    g0AnchorQpc = pq.QuadPart;
                }

                // 3b. Run 1-dispatch HUD-FIX (0.18ms) on dedicated Async Compute (ACE) queue so dedicatedPresentQ
                // stays 100% pure blit with zero 3D<->Compute context switches!
                const int extraCnt = std::clamp(job.extraCnt, 0, MAX_EXTRA_FRAMES);
                int heldCount = 0;
                if (extraCnt > 0) {
                    UINT64 hudDoneFv = 0;
                    if (job.ringSlot >= 0 && job.ringSlot < RING_SLOTS && job.stageTex) {
                        if (hudComputeQ && hudComputeFence) {
                            bool cmdOk = false;
                            {
                                std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
                                cmdOk = ensurePresentCmd(job.stageTex);
                            }
                            if (cmdOk) {
                                hudDoneFv = submitHudFixAsyncCompute(job.stageTex, job.ringSlot, extraCnt, g0PresentFv);
                                if (hudDoneFv > lastStageHudFv) lastStageHudFv = hudDoneFv;
                            }
                        } else {
                            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
                            if (ensurePresentCmd(job.stageTex)) {
                                submitHudFix(job.stageTex, job.ringSlot, extraCnt, nullptr, true);
                                if (g_mfg.fenceVal > lastStagePresentFv) lastStagePresentFv = g_mfg.fenceVal;
                            }
                        }
                    }

                    // 4. Flip extra generated sub-frames G1..G_{N-2} at t0 + 1/N .. (N-2)/N * T_gpu
                    for (int e = 0; e < extraCnt; ++e) {
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            break;
                        }
                        if (job.ringSlot < 0 || job.ringSlot >= RING_SLOTS || !g_mfg.extraRing[job.ringSlot][e]) break;
                        hybridWaitUntil(g0AnchorQpc + (int64_t)(e + 1) * subTicks, std::clamp(subDtMs * 1.15, 0.5, 40.0));
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            break;
                        }
                        if (e == 0 && hudDoneFv > 0 && hudComputeFence && g_mfg.presentQueue &&
                            hudComputeFence->GetCompletedValue() < hudDoneFv) {
                            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
                            g_mfg.presentQueue->Wait(hudComputeFence, hudDoneFv);
                        }
                        presentStagedFrame(g_mfg.extraRing[job.ringSlot][e], 2 + e, effMult, job.syncInterval, job.flags, p1, true);
                        {
                            LARGE_INTEGER pq{};
                            QueryPerformanceCounter(&pq);
                            asyncLastPresentQpc = pq.QuadPart;
                        }
                    }
                } else if (resetHoldExpand) {
                    const int holdSlots = effMult - 2;
                    for (int e = 0; e < holdSlots; ++e) {
                        if (nextGenFenceVal > 0 && g_mfg.directSyncFence &&
                            g_mfg.directSyncFence->GetCompletedValue() >= nextGenFenceVal) {
                            break;
                        }
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            break;
                        }
                        hybridWaitUntil(g0AnchorQpc + (int64_t)(e + 1) * subTicks, std::clamp(subDtMs * 1.15, 0.5, 40.0));
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            break;
                        }
                        UINT64 holdFv = 0;
                        presentStagedFrame(job.stageTex, 2 + e, effMult, job.syncInterval, job.flags, p1, true, &holdFv);
                        if (holdFv > lastStagePresentFv) lastStagePresentFv = holdFv;
                        {
                            LARGE_INTEGER pq{};
                            QueryPerformanceCounter(&pq);
                            asyncLastPresentQpc = pq.QuadPart;
                        }
                        heldCount++;
                    }
                }

                // 5. Schedule R_n at g0AnchorQpc + (N-1)/N * T_gpu (works identically for 2x, 3x, 4x, 5x, 6x!)
                const int realStep = resetHoldExpand ? (heldCount + 1) : (effMult - 1);
                asyncNextRealTargetQpc = g0AnchorQpc + (int64_t)realStep * subTicks;
                asyncNextRealMaxWaitMs = std::clamp(subDtMs * 1.15, 0.5, 45.0);
                asyncHaveRealTarget = true;

                if (extraCnt > 0) {
                    uint64_t burst = g_mfg.totalMfgBursts.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (burst == 1 || burst == 10 || (burst % 300) == 0) {
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] MFG LIVE %dx: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB, holds=%llu, unpR=%llu, slotDrop=%llu, fifoSkip=%llu)\n",
                                effMult, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                                g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), subDtMs,
                                g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                                g_mfg.liveGpuUtilPct.load(),
                                g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                                g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed),
                                (unsigned long long)diagHoldExpandCount.load(std::memory_order_relaxed),
                                (unsigned long long)diagUnpairedRealCount.load(std::memory_order_relaxed),
                                (unsigned long long)diagSlotDropCount.load(std::memory_order_relaxed),
                                (unsigned long long)diagFifoSkipCount.load(std::memory_order_relaxed));
                        }
                    }
                } else if (resetHoldExpand) {
                    diagHoldExpandCount.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                // Real frame R_n: already completed on GPU (bypassed Frame N+1!), wait until (N-1)/N * T_gpu and flip!
                const bool hadPairedG0 = asyncHaveRealTarget;
                asyncHaveRealTarget = false;
                waitFenceGpuDone(job.readyFenceVal);
                if (asyncStop.load(std::memory_order_acquire) ||
                    asyncPaused.load(std::memory_order_acquire) ||
                    g_mfg.scResizing.load(std::memory_order_acquire)) {
                    continue;
                }
                if (hadPairedG0) {
                    hybridWaitUntil(asyncNextRealTargetQpc, asyncNextRealMaxWaitMs);
                } else {
                    asyncHadUnpairedReal = true;
                    diagUnpairedRealCount.fetch_add(1, std::memory_order_relaxed);
                    if (asyncLastPresentQpc > 0 && asyncLastSubTicks > 0 && qpcMs > 0.0) {
                        hybridWaitUntil(asyncLastPresentQpc + asyncLastSubTicks,
                                        std::clamp((double)asyncLastSubTicks / qpcMs * 1.15, 0.5, 25.0));
                    }
                }
                if (asyncStop.load(std::memory_order_acquire) ||
                    asyncPaused.load(std::memory_order_acquire) ||
                    g_mfg.scResizing.load(std::memory_order_acquire)) {
                    continue;
                }
                LARGE_INTEGER r0{};
                QueryPerformanceCounter(&r0);
                g_mfg.lastRealFramePresentQpc.store(r0.QuadPart, std::memory_order_release);
                asyncLastPresentQpc = r0.QuadPart;
                UINT64 rnPresentFv = 0;
                presentStagedFrame(job.stageTex, 0, job.mult, job.syncInterval, job.flags, p1, true, &rnPresentFv);
                if (rnPresentFv > lastStagePresentFv) lastStagePresentFv = rnPresentFv;
                if (!hadPairedG0 && job.stageTex && asyncLastSubTicks > 0 && qpcMs > 0.0) {
                    const int wantMult = std::clamp(g_mfg.multiplier.load(std::memory_order_relaxed), 2, 6);
                    const int maxHolds = wantMult - 1;
                    const double subMs = std::clamp((double)asyncLastSubTicks / qpcMs * 1.15, 0.5, 25.0);
                    for (int h = 1; h <= maxHolds; ++h) {
                        if (waitUntilOrNextReady(r0.QuadPart + (int64_t)h * asyncLastSubTicks, subMs)) {
                            break;
                        }
                        if (asyncStop.load(std::memory_order_acquire) ||
                            asyncPaused.load(std::memory_order_acquire) ||
                            g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                            g_mfg.scResizing.load(std::memory_order_acquire)) {
                            break;
                        }
                        UINT64 holdFv = 0;
                        presentStagedFrame(job.stageTex, 0, wantMult, job.syncInterval, job.flags, p1, true, &holdFv);
                        if (holdFv > lastStagePresentFv) lastStagePresentFv = holdFv;
                        {
                            LARGE_INTEGER pq{};
                            QueryPerformanceCounter(&pq);
                            asyncLastPresentQpc = pq.QuadPart;
                        }
                    }
                }
            }
        }
        asyncBusy.store(false, std::memory_order_release);
        if (asyncIdleEvt) SetEvent(asyncIdleEvt);
    }

    HRESULT presentCommon(UINT si, UINT flags, const DXGI_PRESENT_PARAMETERS* p1) {
        if (!realSC) return DXGI_ERROR_INVALID_CALL;
        if (flags & DXGI_PRESENT_TEST) {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            return callRawOrigPresentLocked(si, flags, p1, false);
        }
        if (g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
            g_mfg.scResizing.load(std::memory_order_acquire))
        {
            return S_OK;
        }
        const UINT curProxyIdx = (proxyCount > 0) ? (proxyIdx % proxyCount) : 0u;
        ID3D12Resource* srcProxy = (proxyCount > 0) ? proxyBufs[curProxyIdx] : nullptr;
        const uint64_t nowTick = GetTickCount64();
        const bool fgActive = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire) &&
                              (nowTick - g_mfg.lastFgDispatchTick.load(std::memory_order_acquire) < 500ULL);
        LARGE_INTEGER enterQpc{};
        QueryPerformanceCounter(&enterQpc);

        // FG=OFF (menus / loading): zero async delay, drop stale FG=ON jobs and present directly on dedicatedPresentQ!
        if (!fgActive) {
            pauseAndDrainAsyncPacer(true);
            {
                std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
                g_mfg.presentQueueFifo.clear();
                g_mfg.fifoEpoch++;
            }
            bool anyStgPending = false;
            if (g_mfg.directSyncFence) {
                const UINT64 doneFv = g_mfg.directSyncFence->GetCompletedValue();
                for (UINT i = 0; i < proxyCount; ++i) {
                    if (proxyStageFence[i] > doneFv) { anyStgPending = true; break; }
                }
            }
            if (anyStgPending) {
                std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
                drainDirectStagingQueueGpu();
            }
            prevBaseStageFence = 0;
            g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
            g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
            g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
            const bool curSlotRedir = (proxyCount > 0 && curProxyIdx < MAX_PROXY_BUFS) &&
                (g_mfg.directProxyBufRedirected[curProxyIdx].exchange(0u, std::memory_order_acq_rel) != 0u);
            for (UINT i = 0; i < MAX_PROXY_BUFS; ++i) {
                g_mfg.directProxyBufGenFlag[i].store(0u, std::memory_order_release);
                g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
                g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
                proxyStageFence[i] = 0;
                proxyStageWasRedirected[i] = false;
                proxyStageFrameSeq[i] = 0;
            }
            tickDirectModeBaseFrame(si, false, enterQpc.QuadPart);
            HRESULT hr = S_OK;
            if (srcProxy && g_mfg.presentQueue) {
                const bool needOverlay = !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();
                std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
                if (g_mfg.directPresClRedirected.exchange(false, std::memory_order_acq_rel) || curSlotRedir) {
                    if (g_mfg.directStagingQueue && g_mfg.directSyncFence) {
                        UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
                        g_mfg.directStagingQueue->Signal(g_mfg.directSyncFence, sv);
                        g_mfg.presentQueue->Wait(g_mfg.directSyncFence, sv);
                    }
                } else {
                    syncDirectGameToPresentQueue();
                }
                UINT rIdx = realSC->GetCurrentBackBufferIndex();
                ID3D12Resource* realBb = nullptr;
                if (SUCCEEDED(realSC->GetBuffer(rIdx, IID_PPV_ARGS(&realBb))) && realBb) {
                    if (ensurePresentCmd(realBb)) {
                        submitSubFrameBlitAsync(realBb, srcProxy, D3D12_RESOURCE_STATE_COMMON, needOverlay, false);
                        syncPresentToDirectGameQueue();
                    }
                    realBb->Release();
                }
                hr = callRawOrigPresentLocked(si, flags, p1, false);
            }
            if (proxyCount > 0) proxyIdx = (proxyIdx + 1u) % proxyCount;
            return hr;
        }

        // FG=ON: Hardware-locked G0 vs R_n classification, zero-CPU-wait staging on HIGH-priority queue,
        // and non-blocking enqueue onto DirectAsyncPacerThread (returns in ~0.1 ms -> ZERO Base FPS loss!)
        if (asyncPaused.load(std::memory_order_acquire)) resumeAsyncPacer();

        PresentQueueEntry ent = {false, g_mfg.multiplier.load(std::memory_order_relaxed), -1, 0};
        if (g_mfg.directCopyTrackerActive.load(std::memory_order_acquire) && srcProxy) {
            bool isHwGen = false;
            if (curProxyIdx < MAX_PROXY_BUFS && g_mfg.directProxyBufGenFlag[curProxyIdx].exchange(0u, std::memory_order_acq_rel) != 0u) {
                isHwGen = true;
                ID3D12Resource* expected = srcProxy;
                g_mfg.directPendingGenBb.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
            } else {
                ID3D12Resource* pendBb = g_mfg.directPendingGenBb.load(std::memory_order_acquire);
                if (pendBb != nullptr && srcProxy == pendBb) {
                    g_mfg.directPendingGenBb.compare_exchange_strong(pendBb, nullptr, std::memory_order_acq_rel);
                    isHwGen = true;
                }
            }
            std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
            if (isHwGen) {
                g_mfg.directG0MatchedCount.fetch_add(1, std::memory_order_relaxed);
                // Match in strict FIFO order (oldest G entry) — NEVER scan backward or steal Frame N+1!
                // First discard any leading orphaned R entries (if host ever skipped an R present).
                while (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                    g_mfg.presentQueueFifo.pop_front();
                    g_mfg.fifoEpoch++;
                }
                // Trim only excessive stale backlog beyond normal pipelining without stealing the active N+1 pair.
                while (g_mfg.presentQueueFifo.size() > (size_t)((RING_SLOTS - 2) * 2)) {
                    if (g_mfg.presentQueueFifo.front().isGenerated) {
                        g_mfg.presentQueueFifo.pop_front();
                        if (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                            g_mfg.presentQueueFifo.pop_front();
                        }
                    } else {
                        g_mfg.presentQueueFifo.pop_front();
                    }
                    g_mfg.fifoEpoch++;
                }
                if (!g_mfg.presentQueueFifo.empty() && g_mfg.presentQueueFifo.front().isGenerated) {
                    ent = g_mfg.presentQueueFifo.front();
                    g_mfg.presentQueueFifo.pop_front();
                    g_mfg.fifoEpoch++;
                } else {
                    diagFifoSkipCount.fetch_add(1, std::memory_order_relaxed);
                    ent = {true, 2, -1, 0};
                }
            } else {
                if (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated) {
                    ent = g_mfg.presentQueueFifo.front();
                    g_mfg.presentQueueFifo.pop_front();
                    g_mfg.fifoEpoch++;
                } else if (g_mfg.presentQueueFifo.size() >= 2 &&
                           g_mfg.presentQueueFifo[0].isGenerated &&
                           !g_mfg.presentQueueFifo[1].isGenerated) {
                    // Host dropped/skipped Present(G0) for this frame (double-real / late G0 drop):
                    // discard the skipped G entry and consume its paired R so Frame N+1 stays 1:1 locked!
                    g_mfg.presentQueueFifo.pop_front();
                    ent = g_mfg.presentQueueFifo.front();
                    g_mfg.presentQueueFifo.pop_front();
                    g_mfg.fifoEpoch++;
                }
            }
        } else {
            std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
            if (!g_mfg.presentQueueFifo.empty()) {
                ent = g_mfg.presentQueueFifo.front();
                g_mfg.presentQueueFifo.pop_front();
                g_mfg.fifoEpoch++;
            }
        }

        if (!ent.isGenerated) {
            tickDirectModeBaseFrame(si, true, enterQpc.QuadPart);
        }

        // Consume per-proxy-slot redirection state (falls back to global flag only if per-slot was unset).
        bool wasRedirected = false;
        if (proxyCount > 0 && curProxyIdx < MAX_PROXY_BUFS) {
            wasRedirected = (g_mfg.directProxyBufRedirected[curProxyIdx].exchange(0u, std::memory_order_acq_rel) != 0u);
        }
        if (g_mfg.directPresClRedirected.exchange(false, std::memory_order_acq_rel)) {
            wasRedirected = true;
        }

        // Per-slot backpressure & ownership acquisition: NEVER overwrite a staging slot while still queued
        // or actively being read by asyncPacerLoop / GPU (eliminates WAIT_TIMEOUT staging overwrite hazard!).
        int stageSlot = -1;
        UINT64 prevSlotPresentFv = 0;
        UINT64 prevSlotHudFv = 0;
        {
            const int maxWaitIters = ent.isGenerated ? 8 : 20; // up to ~200ms (G0) / ~500ms (R_n)
            for (int iter = 0; iter < maxWaitIters; ++iter) {
                if (asyncStop.load(std::memory_order_acquire) ||
                    asyncPaused.load(std::memory_order_acquire) ||
                    g_mfg.scShuttingDown.load(std::memory_order_acquire) ||
                    g_mfg.scResizing.load(std::memory_order_acquire)) {
                    return S_OK;
                }
                {
                    std::lock_guard<std::mutex> lk(asyncMtx);
                    if (asyncQueue.size() < 6) {
                        bool* inUseArr = ent.isGenerated ? g0StageInUse : realStageInUse;
                        uint32_t& rrIdx = ent.isGenerated ? g0StageFallbackIdx : realStageIdx;
                        for (int k = 0; k < DIRECT_STAGE_SLOTS; ++k) {
                            const int cand = (int)((rrIdx + (uint32_t)k) % (uint32_t)DIRECT_STAGE_SLOTS);
                            if (!inUseArr[cand]) {
                                inUseArr[cand] = true;
                                rrIdx = (uint32_t)(cand + 1);
                                stageSlot = cand;
                                prevSlotPresentFv = ent.isGenerated ? g0StagePresentFence[cand] : realStagePresentFence[cand];
                                prevSlotHudFv     = ent.isGenerated ? g0StageHudFence[cand] : 0ULL;
                                break;
                            }
                        }
                    }
                    if (stageSlot >= 0) break;
                    if (asyncSpaceEvt) ResetEvent(asyncSpaceEvt);
                }
                if (asyncSpaceEvt) {
                    WaitForSingleObject(asyncSpaceEvt, 25);
                } else {
                    Sleep(1);
                }
            }
        }
        if (stageSlot < 0) {
            // Extreme GPU stall/TDR: all staging slots remain in use — drop cleanly without corrupting them!
            diagSlotDropCount.fetch_add(1, std::memory_order_relaxed);
            if (proxyCount > 0) proxyIdx = (proxyIdx + 1u) % proxyCount;
            if (!ent.isGenerated) directPresentFrameSeq++;
            return S_OK;
        }

        ID3D12Resource* dstStage = ent.isGenerated ? g0Stage[stageSlot] : realStage[stageSlot];

        // Stage srcProxy into g0Stage[stageSlot] or realStage[stageSlot] on ISOLATED directStagingQueue!
        // dedicatedPresentQ NEVER calls Wait() on directGameQueue or directStagingQueue -> ZERO 28ms FIFO stalls!
        UINT64 readyFv = 0;
        if (srcProxy && dstStage && g_mfg.directSyncFence) {
            if (g_mfg.directStagingQueue) {
                std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
                if (!wasRedirected && g_mfg.directGameQueue) {
                    UINT64 sv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
                    g_mfg.directGameQueue->Signal(g_mfg.directSyncFence, sv);
                    g_mfg.directStagingQueue->Wait(g_mfg.directSyncFence, sv);
                }
                // GPU-side WAR barrier: ensure prior dedicatedPresentQ / hudComputeQ reads of dstStage completed
                // before directStagingQueue overwrites dstStage (0ms CPU wait!).
                if (prevSlotPresentFv > 0 && g_mfg.fence && g_mfg.fence->GetCompletedValue() < prevSlotPresentFv) {
                    g_mfg.directStagingQueue->Wait(g_mfg.fence, prevSlotPresentFv);
                }
                if (prevSlotHudFv > 0 && hudComputeFence && hudComputeFence->GetCompletedValue() < prevSlotHudFv) {
                    g_mfg.directStagingQueue->Wait(hudComputeFence, prevSlotHudFv);
                }
                copyTexOnStagingQueueAsync(dstStage, srcProxy);
                readyFv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
                g_mfg.directStagingQueue->Signal(g_mfg.directSyncFence, readyFv);
                if (proxyCount > 0) {
                    proxyStageFence[curProxyIdx] = readyFv;
                    proxyStageWasRedirected[curProxyIdx] = wasRedirected;
                    proxyStageFrameSeq[curProxyIdx] = directPresentFrameSeq;
                    g_mfg.directProxyStageFence[curProxyIdx].store(readyFv, std::memory_order_release);
                }
            } else if (g_mfg.presentQueue) {
                std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
                if (!wasRedirected) {
                    syncDirectGameToPresentQueue();
                }
                if (prevSlotHudFv > 0 && hudComputeFence && hudComputeFence->GetCompletedValue() < prevSlotHudFv) {
                    g_mfg.presentQueue->Wait(hudComputeFence, prevSlotHudFv);
                }
                copyTexToTexAsync(dstStage, srcProxy);
                syncPresentToDirectGameQueue();
                readyFv = g_mfg.directSyncFenceVal.fetch_add(1, std::memory_order_acq_rel) + 1;
                g_mfg.presentQueue->Signal(g_mfg.directSyncFence, readyFv);
            }
        }

        if (proxyCount > 0) {
            proxyIdx = (proxyIdx + 1u) % proxyCount;
            // NEVER serialize directGameQueue -> directStagingQueue -> directGameQueue on the same frame's G0
            // staging fence (proxyCount==2) or on redirected presCl slots (which are already FIFO-ordered on
            // directStagingQueue; non-redirected CopyResource fallback writes on directGameQueue wait per-slot
            // in hook_DirectQueueExecCl!). Direct-RTV (non-CopyResource) hosts still wait on nextPrevFv.
            const UINT64 nextPrevFv = proxyStageFence[proxyIdx];
            const bool nextWasRedir = proxyStageWasRedirected[proxyIdx];
            const bool copyTracked  = g_mfg.directCopyTrackerActive.load(std::memory_order_acquire);
            const bool isSameFrame  = (proxyStageFrameSeq[proxyIdx] == directPresentFrameSeq);
            if (!nextWasRedir && (!copyTracked || !isSameFrame) && nextPrevFv > 0 &&
                g_mfg.directGameQueue && g_mfg.directSyncFence &&
                g_mfg.directSyncFence->GetCompletedValue() < nextPrevFv) {
                g_mfg.directGameQueue->Wait(g_mfg.directSyncFence, nextPrevFv);
            }
        }
        if (!ent.isGenerated) {
            directPresentFrameSeq++;
        }

        AsyncPresentJob job{};
        job.isGen = ent.isGenerated;
        job.mult = std::clamp(ent.mult, 2, 6);
        job.ringSlot = ent.ringSlot;
        job.extraCnt = (ent.isGenerated && ent.ringSlot >= 0 && ent.ringSlot < RING_SLOTS && g_mfg.extraRing[ent.ringSlot][0])
            ? std::clamp(ent.extraCnt, 0, MAX_EXTRA_FRAMES) : 0;
        job.stageSlot = stageSlot;
        job.stageTex = dstStage;
        job.readyFenceVal = readyFv;
        job.syncInterval = si;
        job.flags = flags;
        if (p1) { job.hasPresent1 = true; job.present1 = *p1; }

        {
            std::lock_guard<std::mutex> lk(asyncMtx);
            if (asyncIdleEvt) ResetEvent(asyncIdleEvt);
            asyncQueue.push_back(job);
            if (asyncQueue.size() == 1) {
                asyncFrontFenceVal.store(job.readyFenceVal, std::memory_order_release);
            }
            bool hasFreeGen = false, hasFreeReal = false;
            for (int i = 0; i < DIRECT_STAGE_SLOTS; ++i) {
                if (!g0StageInUse[i]) hasFreeGen = true;
                if (!realStageInUse[i]) hasFreeReal = true;
            }
            if ((asyncQueue.size() >= 6 || !hasFreeGen || !hasFreeReal) && asyncSpaceEvt) {
                ResetEvent(asyncSpaceEvt);
            }
        }
        if (asyncWakeEvt) SetEvent(asyncWakeEvt);
        return S_OK;
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) ||
            riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIDeviceSubObject) ||
            riid == __uuidof(IDXGISwapChain) ||
            riid == __uuidof(IDXGISwapChain1) ||
            riid == __uuidof(IDXGISwapChain2) ||
            riid == __uuidof(IDXGISwapChain3) ||
            riid == __uuidof(IDXGISwapChain4))
        {
            AddRef();
            *ppv = static_cast<IDXGISwapChain4*>(this);
            return S_OK;
        }
        return realSC ? realSC->QueryInterface(riid, ppv) : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refCnt.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = refCnt.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) delete this;
        return n;
    }

    // IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, UINT sz, const void* d) override { return realSC->SetPrivateData(g, sz, d); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID g, const IUnknown* o) override { return realSC->SetPrivateDataInterface(g, o); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, UINT* sz, void* d) override { return realSC->GetPrivateData(g, sz, d); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** p) override { return realSC->GetParent(riid, p); }

    // IDXGIDeviceSubObject
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** d) override { return realSC->GetDevice(riid, d); }

    // IDXGISwapChain
    HRESULT STDMETHODCALLTYPE Present(UINT si, UINT flags) override { return presentCommon(si, flags, nullptr); }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT idx, REFIID riid, void** surf) override {
        if (!surf) return E_POINTER;
        *surf = nullptr;
        if (idx >= proxyCount || !proxyBufs[idx]) return DXGI_ERROR_INVALID_CALL;
        return proxyBufs[idx]->QueryInterface(riid, surf);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(WINBOOL fs, IDXGIOutput* tgt) override { return realSC->SetFullscreenState(fs, tgt); }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(WINBOOL* fs, IDXGIOutput** tgt) override { return realSC->GetFullscreenState(fs, tgt); }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* d) override {
        HRESULT hr = realSC->GetDesc(d);
        if (SUCCEEDED(hr) && d) {
            d->BufferCount = proxyCount;
            if (injectedWaitable) d->Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT bufCount, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) override {
        const UINT keepProxyCnt = (bufCount > 0) ? bufCount : proxyCount;
        g_mfg.scResizing.store(true, std::memory_order_seq_cst);
        pauseAndDrainAsyncPacer(true);
        drainDirectGameQueueGpu();
        {
            std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
            drainDirectStagingQueueGpu();
        }
        drainHudComputeQueueGpu();
        {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            drainPresentQueueGpu();
        }
        releaseProxyBuffers();
        g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
        g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
        g_mfg.directPresClRedirected.store(false, std::memory_order_release);
        HRESULT hr = realSC->ResizeBuffers(bufCount, w, h, fmt, flags);
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC1 sd{};
            if (SUCCEEDED(realSC->GetDesc1(&sd)) && sd.Width > 0 && sd.Height > 0) {
                createProxyBuffers(keepProxyCnt, sd.Width, sd.Height, sd.Format, origUsage);
            }
        }
        g_mfg.scResizing.store(false, std::memory_order_seq_cst);
        resumeAsyncPacer();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* m) override { return realSC->ResizeTarget(m); }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** o) override { return realSC->GetContainingOutput(o); }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* s) override { return realSC->GetFrameStatistics(s); }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* c) override { return realSC->GetLastPresentCount(c); }

    // IDXGISwapChain1
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* d) override {
        HRESULT hr = realSC->GetDesc1(d);
        if (SUCCEEDED(hr) && d) {
            d->BufferCount = proxyCount;
            if (injectedWaitable) d->Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* d) override { return realSC->GetFullscreenDesc(d); }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* h) override { return realSC->GetHwnd(h); }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID r, void** u) override { return realSC->GetCoreWindow(r, u); }
    HRESULT STDMETHODCALLTYPE Present1(UINT si, UINT flags, const DXGI_PRESENT_PARAMETERS* p) override { return presentCommon(si, flags, p); }
    WINBOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return realSC->IsTemporaryMonoSupported(); }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** o) override { return realSC->GetRestrictToOutput(o); }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* c) override { return realSC->SetBackgroundColor(c); }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* c) override { return realSC->GetBackgroundColor(c); }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION r) override { return realSC->SetRotation(r); }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* r) override { return realSC->GetRotation(r); }

    // IDXGISwapChain2
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT w, UINT h) override { return realSC->SetSourceSize(w, h); }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* w, UINT* h) override { return realSC->GetSourceSize(w, h); }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT l) override { return realSC->SetMaximumFrameLatency(l); }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* l) override { return realSC->GetMaximumFrameLatency(l); }
    HANDLE  STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return realSC->GetFrameLatencyWaitableObject(); }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* m) override { return realSC->SetMatrixTransform(m); }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* m) override { return realSC->GetMatrixTransform(m); }

    // IDXGISwapChain3
    UINT    STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return proxyIdx; }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE cs, UINT* s) override { return realSC->CheckColorSpaceSupport(cs, s); }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE cs) override { return realSC->SetColorSpace1(cs); }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT bufCount, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags, const UINT* nm, IUnknown* const* pq) override {
        const UINT keepProxyCnt = (bufCount > 0) ? bufCount : proxyCount;
        g_mfg.scResizing.store(true, std::memory_order_seq_cst);
        pauseAndDrainAsyncPacer(true);
        drainDirectGameQueueGpu();
        {
            std::lock_guard<std::mutex> slk(g_mfg.stagingQueueMtx);
            drainDirectStagingQueueGpu();
        }
        drainHudComputeQueueGpu();
        {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            drainPresentQueueGpu();
        }
        releaseProxyBuffers();
        g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
        g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
        g_mfg.directPresClRedirected.store(false, std::memory_order_release);
        HRESULT hr = realSC->ResizeBuffers1(bufCount, w, h, fmt, flags, nm, pq);
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC1 sd{};
            if (SUCCEEDED(realSC->GetDesc1(&sd)) && sd.Width > 0 && sd.Height > 0) {
                createProxyBuffers(keepProxyCnt, sd.Width, sd.Height, sd.Format, origUsage);
            }
        }
        g_mfg.scResizing.store(false, std::memory_order_seq_cst);
        resumeAsyncPacer();
        return hr;
    }

    // IDXGISwapChain4
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE t, UINT sz, void* m) override { return realSC->SetHDRMetaData(t, sz, m); }
};

static HRESULT STDMETHODCALLTYPE hook_CreateSwapChainForHwnd(
    IDXGIFactory2* fac, IUnknown* pDevice, HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFsDesc,
    IDXGIOutput* pRestrict, IDXGISwapChain1** ppSc)
{
    const bool inFfxScCreate = tls_inScCreate;
    // If an AMD FFX SwapChain already owns this process and this call is outside tryHandleSwapChainCreate, pass straight through.
    if (!inFfxScCreate && g_mfg.scContext != nullptr) {
        return g_mfg.origCreateScForHwnd(fac, pDevice, hWnd, pDesc, pFsDesc, pRestrict, ppSc);
    }

    ID3D12CommandQueue* probeQ = nullptr;
    if (pDevice) pDevice->QueryInterface(IID_PPV_ARGS(&probeQ));
    const bool isD3d12Flip = (probeQ != nullptr) && pDesc &&
        (pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD ||
         pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL);
    const bool isTinyDummy = pDesc && ((pDesc->Width > 0 && pDesc->Width < 64u) || (pDesc->Height > 0 && pDesc->Height < 64u));
    const bool shouldAttachDirect = !inFfxScCreate && isD3d12Flip && hWnd != nullptr && !isTinyDummy && isSafeDirectBufBumpHost();
    const bool shouldBumpBufs = isD3d12Flip && pDesc->BufferCount < MIN_REAL_SWAPCHAIN_BUFFERS &&
        (inFfxScCreate || shouldAttachDirect);

    // CRITICAL FOR 3x..6x MFG:
    // For AMD FFX SwapChain (inFfxScCreate) or whitelisted direct hosts (e.g. larp.exe, which creates BufferCount=2 without waitable latency),
    // inflate BufferCount to MIN_REAL_SWAPCHAIN_BUFFERS (12, fallback 8 -> orig) AND enable FRAME_LATENCY_WAITABLE_OBJECT
    // on direct hosts so SetMaximumFrameLatency(12) lifts DXGI's default 3-frame flip-queue stall ceiling!
    DXGI_SWAP_CHAIN_DESC1 modDesc{};
    const DXGI_SWAP_CHAIN_DESC1* passDesc = pDesc;
    UINT origBufs = pDesc ? pDesc->BufferCount : 0;
    bool triedWaitable = false;
    if (shouldBumpBufs) {
        modDesc = *pDesc;
        modDesc.BufferCount = MIN_REAL_SWAPCHAIN_BUFFERS;
        if (shouldAttachDirect && (modDesc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) {
            modDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            triedWaitable = true;
        }
        passDesc = &modDesc;
    }
    // On whitelisted direct hosts (e.g. larp.exe), create a dedicated HIGH-priority DIRECT command queue
    // exclusively for DXGI SwapChain presentation + G1..G4 blits! This isolates G1..G4 from the host's
    // 100%-busy 3D game queue (eliminating 28ms GPU FIFO clumping / sawtooth scanout!).
    IUnknown* passDevice = pDevice;
    ID3D12CommandQueue* dedicatedPresentQ = nullptr;
    ID3D12CommandQueue* dedicatedStagingQ = nullptr;
    ID3D12Fence* dedicatedSyncFence = nullptr;
    if (shouldAttachDirect && isSafeDirectBufBumpHost() && g_mfg.highPrioPresentQueue && probeQ) {
        ID3D12Device* qDev = nullptr;
        if (SUCCEEDED(probeQ->GetDevice(IID_PPV_ARGS(&qDev))) && qDev) {
            D3D12_COMMAND_QUEUE_DESC pqd = {};
            pqd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            pqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
            HRESULT hrQ = qDev->CreateCommandQueue(&pqd, IID_PPV_ARGS(&dedicatedPresentQ));
            if (FAILED(hrQ)) {
                pqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
                hrQ = qDev->CreateCommandQueue(&pqd, IID_PPV_ARGS(&dedicatedPresentQ));
            }
            if (SUCCEEDED(hrQ) && dedicatedPresentQ) {
                D3D12_COMMAND_QUEUE_DESC sqd = pqd;
                qDev->CreateCommandQueue(&sqd, IID_PPV_ARGS(&dedicatedStagingQ));
                if (SUCCEEDED(qDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&dedicatedSyncFence))) && dedicatedSyncFence) {
                    passDevice = dedicatedPresentQ;
                    if (g_mfg.log) {
                        g_mfg.log("[RDNA-MLFG] MFG: Created dedicated HIGH-priority direct present queue=%p (prio=%d, stagingQueue=%p, gameQueue=%p) for GPU preemption!\n",
                            dedicatedPresentQ, (int)pqd.Priority, dedicatedStagingQ, probeQ);
                    }
                } else {
                    if (dedicatedStagingQ) { dedicatedStagingQ->Release(); dedicatedStagingQ = nullptr; }
                    dedicatedPresentQ->Release();
                    dedicatedPresentQ = nullptr;
                }
            }
            qDev->Release();
        }
    }

    if ((inFfxScCreate || shouldAttachDirect) && passDesc && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd (%s) %ux%u fmt=%d bufCount=%u->%u swapEffect=%u flags=0x%X->0x%X\n",
            inFfxScCreate ? "FFX-SC" : "DIRECT-SC",
            passDesc->Width, passDesc->Height, (int)passDesc->Format, origBufs, passDesc->BufferCount,
            (unsigned)passDesc->SwapEffect, pDesc ? pDesc->Flags : 0u, passDesc->Flags);
    }
    HRESULT hr = g_mfg.origCreateScForHwnd(fac, passDevice, hWnd, passDesc, pFsDesc, pRestrict, ppSc);
    if (FAILED(hr) && triedWaitable && pDesc) {
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd with WAITABLE_OBJECT failed (hr=0x%08lX), retrying without waitable flag\n", hr);
        }
        modDesc.Flags = pDesc->Flags;
        triedWaitable = false;
        hr = g_mfg.origCreateScForHwnd(fac, passDevice, hWnd, &modDesc, pFsDesc, pRestrict, ppSc);
    }
    if (FAILED(hr) && passDesc != pDesc && pDesc && modDesc.BufferCount > 12) {
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd with bufCount=%u failed (hr=0x%08lX), retrying with bufCount=12\n",
                modDesc.BufferCount, hr);
        }
        modDesc.BufferCount = 12;
        hr = g_mfg.origCreateScForHwnd(fac, passDevice, hWnd, &modDesc, pFsDesc, pRestrict, ppSc);
    }
    if (FAILED(hr) && passDesc != pDesc && pDesc && modDesc.BufferCount > 8) {
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd with bufCount=%u failed (hr=0x%08lX), retrying with bufCount=8\n",
                modDesc.BufferCount, hr);
        }
        modDesc.BufferCount = 8;
        hr = g_mfg.origCreateScForHwnd(fac, passDevice, hWnd, &modDesc, pFsDesc, pRestrict, ppSc);
    }
    if (FAILED(hr) && passDevice != pDevice) {
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd with dedicated present queue failed (hr=0x%08lX), falling back to host queue\n", hr);
        }
        passDevice = pDevice;
        hr = g_mfg.origCreateScForHwnd(fac, passDevice, hWnd, passDesc, pFsDesc, pRestrict, ppSc);
    }
    if (FAILED(hr) && passDesc != pDesc && pDesc) {
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: CreateSwapChainForHwnd with bufCount=%u failed (hr=0x%08lX), retrying with original bufCount=%u\n",
                modDesc.BufferCount, hr, pDesc->BufferCount);
        }
        triedWaitable = false;
        hr = g_mfg.origCreateScForHwnd(fac, pDevice, hWnd, pDesc, pFsDesc, pRestrict, ppSc);
    }
    if (SUCCEEDED(hr) && ppSc && *ppSc && (inFfxScCreate || shouldAttachDirect)) {
        IDXGISwapChain4* sc4 = nullptr;
        if (SUCCEEDED((*ppSc)->QueryInterface(IID_PPV_ARGS(&sc4))) && sc4) {
            if (inFfxScCreate) {
                g_mfg.directSwapChainMode.store(false, std::memory_order_release);
                g_mfg.directAddedWaitableFlag = false;
                hookRealSwapChain(sc4, probeQ, hWnd);
            } else {
                bool useDedicated = (passDevice == dedicatedPresentQ && dedicatedPresentQ && dedicatedSyncFence);
                DirectProxySwapChain* proxy = nullptr;
                if (useDedicated) {
                    ID3D12Device* pDev = nullptr;
                    if (SUCCEEDED(probeQ->GetDevice(IID_PPV_ARGS(&pDev))) && pDev) {
                        proxy = new DirectProxySwapChain(sc4, pDev, origBufs,
                            pDesc ? pDesc->BufferUsage : DXGI_USAGE_RENDER_TARGET_OUTPUT, triedWaitable);
                        pDev->Release();
                        if (!proxy->proxyReady) {
                            proxy->Release();
                            proxy = nullptr;
                            useDedicated = false;
                        }
                    } else {
                        useDedicated = false;
                    }
                }
                if (passDevice == dedicatedPresentQ && !useDedicated) {
                    // Proxy buffer allocation failed -> cleanly fall back to host's own queue
                    sc4->Release();
                    sc4 = nullptr;
                    (*ppSc)->Release();
                    *ppSc = nullptr;
                    hr = g_mfg.origCreateScForHwnd(fac, pDevice, hWnd, passDesc, pFsDesc, pRestrict, ppSc);
                    if (SUCCEEDED(hr) && *ppSc) {
                        (*ppSc)->QueryInterface(IID_PPV_ARGS(&sc4));
                    }
                }
                if (SUCCEEDED(hr) && sc4) {
                    {
                        std::lock_guard<std::mutex> lk(g_mfg.mtx);
                        if (g_mfg.directGameQueue) { g_mfg.directGameQueue->Release(); g_mfg.directGameQueue = nullptr; }
                        if (g_mfg.directStagingQueue) { g_mfg.directStagingQueue->Release(); g_mfg.directStagingQueue = nullptr; }
                        if (g_mfg.directSyncFence) { g_mfg.directSyncFence->Release(); g_mfg.directSyncFence = nullptr; }
                        g_mfg.directSyncFenceVal.store(0, std::memory_order_release);
                        g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
                        g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
                        g_mfg.directPresClRedirected.store(false, std::memory_order_release);
                        g_mfg.directPresClBypassLogged.store(false, std::memory_order_release);
                        for (int i = 0; i < 16; ++i) {
                            g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
                            g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
                        }
                        g_mfg.directProxySC = proxy;
                        if (useDedicated && dedicatedPresentQ && dedicatedSyncFence) {
                            g_mfg.directGameQueue = probeQ;
                            if (g_mfg.directGameQueue) g_mfg.directGameQueue->AddRef();
                            g_mfg.directStagingQueue = dedicatedStagingQ;
                            dedicatedStagingQ = nullptr; // ownership transferred
                            g_mfg.directSyncFence = dedicatedSyncFence;
                            dedicatedSyncFence = nullptr; // ownership transferred
                        }
                    }
                    g_mfg.directSwapChainMode.store(true, std::memory_order_release);
                    g_mfg.directAddedWaitableFlag = triedWaitable;
                    hookRealSwapChain(sc4, useDedicated ? dedicatedPresentQ : probeQ, hWnd);
                    if (proxy) {
                        (*ppSc)->Release();
                        *ppSc = static_cast<IDXGISwapChain1*>(proxy);
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] MFG: Attached DirectProxySwapChain=%p (proxyBufs=%u -> realBufs=%u on HIGH-priority queue=%p)\n",
                                proxy, proxy->proxyCount, g_mfg.actualRealBufCount.load(std::memory_order_relaxed), dedicatedPresentQ);
                        }
                    }
                }
            }
            if (sc4) sc4->Release();
        }
    }
    if (dedicatedSyncFence) dedicatedSyncFence->Release();
    if (dedicatedStagingQ)  dedicatedStagingQ->Release();
    if (dedicatedPresentQ)  dedicatedPresentQ->Release();
    if (probeQ) probeQ->Release();
    return hr;
}

static void installDirectDxgiFactoryHook() {
    // Strictly isolated to whitelisted standalone-dispatch hosts (e.g. larp.exe) or explicit DirectSwapChainBuffers=1 opt-in.
    // Standard AMD FFX SwapChain games (v1.5.6 stable path) MUST NOT receive a persistent dxgi.dll vtable hook!
    if (!isSafeDirectBufBumpHost()) return;
    if (g_mfg.directFactoryHookInstalled.load(std::memory_order_acquire)) return;
    HMODULE hDxgi = GetModuleHandleA("dxgi.dll");
    if (!hDxgi) hDxgi = LoadLibraryA("dxgi.dll");
    if (!hDxgi) return;

    IDXGIFactory2* fac2 = nullptr;
    using PfnCreateFac2 = HRESULT (WINAPI *)(UINT, REFIID, void**);
    using PfnCreateFac1 = HRESULT (WINAPI *)(REFIID, void**);
    auto pfn2 = (PfnCreateFac2)GetProcAddress(hDxgi, "CreateDXGIFactory2");
    if (pfn2) {
        pfn2(0, IID_PPV_ARGS(&fac2));
    }
    if (!fac2) {
        auto pfn1 = (PfnCreateFac1)GetProcAddress(hDxgi, "CreateDXGIFactory1");
        if (pfn1) pfn1(IID_PPV_ARGS(&fac2));
    }
    if (!fac2) return;

    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    if (!g_mfg.directFactoryHookInstalled.load(std::memory_order_acquire)) {
        void** vt = *(void***)fac2;
        if (vt && vt[15] && vt[15] != (void*)hook_CreateSwapChainForHwnd) {
            DWORD oldP = 0;
            if (VirtualProtect(&vt[15], sizeof(void*), PAGE_READWRITE, &oldP)) {
                g_mfg.origCreateScForHwnd = (decltype(g_mfg.origCreateScForHwnd))vt[15];
                InterlockedExchangePointer(&vt[15], (void*)hook_CreateSwapChainForHwnd);
                VirtualProtect(&vt[15], sizeof(void*), oldP, &oldP);
                g_mfg.directFactoryVt = vt;
                g_mfg.directFactoryHookInstalled.store(true, std::memory_order_release);
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: Installed persistent IDXGIFactory2::CreateSwapChainForHwnd hook (vt=%p) for standalone/direct hosts\n", vt);
                }
            }
        }
    }
    fac2->Release();
}

static void uninstallDirectDxgiFactoryHook() {
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    if (g_mfg.directFactoryVt && g_mfg.origCreateScForHwnd) {
        DWORD oldP = 0;
        if (VirtualProtect(&g_mfg.directFactoryVt[15], sizeof(void*), PAGE_READWRITE, &oldP)) {
            if (g_mfg.directFactoryVt[15] == (void*)hook_CreateSwapChainForHwnd) {
                InterlockedExchangePointer(&g_mfg.directFactoryVt[15], (void*)g_mfg.origCreateScForHwnd);
            }
            VirtualProtect(&g_mfg.directFactoryVt[15], sizeof(void*), oldP, &oldP);
        }
        g_mfg.directFactoryVt = nullptr;
    }
    g_mfg.directFactoryHookInstalled.store(false, std::memory_order_release);
}

// Late-attach fallback if a standalone-dispatch host created its IDXGISwapChain before our DLL loaded
// and passes it in FfxConfigureDescFrameGeneration::swapChain (offset +16).
static void onConfigureSwapChain(void* scPtr) {
    if (!isSafeDirectBufBumpHost()) return;
    if (!scPtr || g_mfg.scContext != nullptr || g_mfg.realSC != nullptr || scPtr == (void*)g_mfg.directProxySC) return;
    IUnknown* unk = (IUnknown*)scPtr;
    IDXGISwapChain4* sc4 = nullptr;
    if (FAILED(unk->QueryInterface(IID_PPV_ARGS(&sc4))) || !sc4) return;
    HWND hwnd = nullptr;
    sc4->GetHwnd(&hwnd);
    ID3D12Device* dev = nullptr;
    if (FAILED(sc4->GetDevice(IID_PPV_ARGS(&dev))) || !dev) {
        ID3D12Resource* bb0 = nullptr;
        if (SUCCEEDED(sc4->GetBuffer(0, IID_PPV_ARGS(&bb0))) && bb0) {
            bb0->GetDevice(IID_PPV_ARGS(&dev));
            bb0->Release();
        }
    }
    ID3D12CommandQueue* lateQueue = nullptr;
    if (dev) {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qd.Priority = g_mfg.highPrioPresentQueue ? D3D12_COMMAND_QUEUE_PRIORITY_HIGH : D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&lateQueue))) && qd.Priority != D3D12_COMMAND_QUEUE_PRIORITY_NORMAL) {
            qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&lateQueue));
        }
        dev->Release();
    }
    g_mfg.directSwapChainMode.store(true, std::memory_order_release);
    g_mfg.lateAttachedPresentQueue.store(lateQueue != nullptr, std::memory_order_release);
    hookRealSwapChain(sc4, lateQueue, hwnd);
    if (lateQueue) lateQueue->Release();
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Late-attached direct SwapChain=%p hwnd=%p from ffxConfigure (presentQueue=%p)\n",
            sc4, hwnd, g_mfg.presentQueue);
    }
    sc4->Release();
}

static HRESULT STDMETHODCALLTYPE hook_ScCreateCommandQueue(
    ID3D12Device* dev, const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppQueue)
{
    if (tls_inScCreate && g_mfg.highPrioPresentQueue && pDesc &&
        (pDesc->Type == D3D12_COMMAND_LIST_TYPE_DIRECT || pDesc->Type == D3D12_COMMAND_LIST_TYPE_COMPUTE) &&
        pDesc->Priority == D3D12_COMMAND_QUEUE_PRIORITY_NORMAL)
    {
        D3D12_COMMAND_QUEUE_DESC mod = *pDesc;
        mod.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
        HRESULT hr = g_mfg.origCreateCommandQueue(dev, &mod, riid, ppQueue);
        if (SUCCEEDED(hr)) {
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Upgraded AMD SwapChain queue (type=%d) priority NORMAL(0) -> HIGH(100) for GPU preemption!\n",
                    (int)pDesc->Type);
            }
            return hr;
        }
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: HIGH priority queue (type=%d) failed (hr=0x%08lX), falling back to NORMAL\n",
                (int)pDesc->Type, hr);
        }
    }
    return g_mfg.origCreateCommandQueue(dev, pDesc, riid, ppQueue);
}

static bool tryHandleSwapChainCreate(
    void* context, void* desc, const void* memCb,
    uint32_t (*origCreateContext)(void*, void*, const void*),
    uint32_t& outRc)
{
    auto* hdr = (FfxSwapChainHeader*)desc;
    for (auto* p = hdr; p != nullptr; p = p->pNext) {
        IDXGIFactory2* fac2 = nullptr;
        IDXGISwapChain4** ppSwapchain = nullptr;
        ID3D12CommandQueue* gameQueue = nullptr;
        bool matched = false;

        if (p->type == DESC_SC_FOR_HWND_DX12) {
            matched = true;
            auto* scd = (FfxCreateSwapChainForHwndDX12*)p;
            ppSwapchain = scd->swapchain;
            gameQueue = scd->gameQueue;
            if (scd->dxgiFactory) scd->dxgiFactory->QueryInterface(IID_PPV_ARGS(&fac2));
        } else if (p->type == DESC_SC_NEW_DX12) {
            matched = true;
            auto* ncd = (FfxCreateSwapChainNewDX12*)p;
            ppSwapchain = ncd->swapchain;
            gameQueue = ncd->gameQueue;
            if (ncd->dxgiFactory) ncd->dxgiFactory->QueryInterface(IID_PPV_ARGS(&fac2));
        } else if (p->type == DESC_SC_WRAP_DX12) {
            // CRITICAL: FSR 4.0.2 WRAP_DX12 (0x00030001, e.g. Cyberpunk 2077) calls oldSc->GetParent(IDXGIFactory2),
            // IMMEDIATELY calls oldSc->Release() (destroying oldSc!), and creates a brand-new real DXGI SwapChain
            // via factory->CreateSwapChainForHwnd()! NEVER dereference oldSc after origCreateContext()!
            matched = true;
            auto* wcd = (FfxCreateSwapChainWrapDX12*)p;
            ppSwapchain = wcd->swapchain;
            gameQueue = wcd->gameQueue;
            IDXGISwapChain4* oldSc = (wcd->swapchain && *wcd->swapchain) ? *wcd->swapchain : nullptr;
            if (oldSc) {
                if (FAILED(oldSc->GetParent(IID_PPV_ARGS(&fac2))) || !fac2) {
                    IDXGIFactory* fac1 = nullptr;
                    if (SUCCEEDED(oldSc->GetParent(IID_PPV_ARGS(&fac1))) && fac1) {
                        fac1->QueryInterface(IID_PPV_ARGS(&fac2));
                        fac1->Release();
                    }
                }
            }
        }

        if (!matched) continue;

        // Clean handoff if a direct SwapChain was previously hooked (e.g. Cyberpunk 2077 WRAP_DX12 creates a raw
        // SwapChain first, then wraps it in AMD FfxFrameGenerationSwapChain!). Restore unhooked vtable BEFORE AMD wraps/releases it!
        if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
            g_mfg.scShuttingDown.store(true, std::memory_order_seq_cst);
            waitForActivePresentsZero(500);
            {
                std::lock_guard<std::mutex> lk(g_mfg.mtx);
                unhookSwapChainsLocked();
                releaseAllPresentObjects();
                g_mfg.directSwapChainMode.store(false, std::memory_order_release);
                g_mfg.scShuttingDown.store(false, std::memory_order_release);
            }
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Handing off from Direct-SwapChain mode -> AMD FFX SwapChain mode\n");
            }
        }

        g_mfg.scGameQueue = gameQueue;
        ID3D12Device* scDev = nullptr;
        void** devVt = nullptr;
        DWORD devOldP = 0;
        decltype(g_mfg.origCreateCommandQueue) savedCreateQ = nullptr;
        if (g_mfg.highPrioPresentQueue && gameQueue &&
            SUCCEEDED(gameQueue->GetDevice(IID_PPV_ARGS(&scDev))) && scDev)
        {
            devVt = *(void***)scDev;
            if (devVt && VirtualProtect(&devVt[8], sizeof(void*), PAGE_READWRITE, &devOldP)) {
                savedCreateQ = (decltype(g_mfg.origCreateCommandQueue))devVt[8];
                g_mfg.origCreateCommandQueue = savedCreateQ;
                InterlockedExchangePointer(&devVt[8], (void*)hook_ScCreateCommandQueue);
            } else {
                devVt = nullptr;
            }
        }

        {
            ScopedBoolGuard scCreateGuard(tls_inScCreate);
            if (fac2) {
                // Normalize via QI to match the exact IDXGIFactory2 vtable AMD's createFrameinterpolationSwapchainForHwndDX12 calls
                IDXGIFactory2* fac2qi = nullptr;
                if (SUCCEEDED(fac2->QueryInterface(IID_PPV_ARGS(&fac2qi))) && fac2qi) {
                    fac2->Release();
                    fac2 = fac2qi;
                }
                void** vt = *(void***)fac2;
                if (vt && vt[15] == (void*)hook_CreateSwapChainForHwnd) {
                    // Persistent factory hook already active on this exact vtable -> invoke directly without double-hooking!
                    outRc = origCreateContext(context, desc, memCb);
                } else {
                    DWORD oldP = 0;
                    if (vt && VirtualProtect(&vt[15], sizeof(void*), PAGE_READWRITE, &oldP)) {
                        auto prevOrig = g_mfg.origCreateScForHwnd;
                        auto saved = (decltype(g_mfg.origCreateScForHwnd))vt[15];
                        g_mfg.origCreateScForHwnd = saved;
                        InterlockedExchangePointer(&vt[15], (void*)hook_CreateSwapChainForHwnd);

                        outRc = origCreateContext(context, desc, memCb);

                        InterlockedExchangePointer(&vt[15], (void*)saved);
                        VirtualProtect(&vt[15], sizeof(void*), oldP, &oldP);
                        g_mfg.origCreateScForHwnd = prevOrig;
                    } else {
                        outRc = origCreateContext(context, desc, memCb);
                    }
                }
                fac2->Release();
            } else {
                outRc = origCreateContext(context, desc, memCb);
            }
        }

        if (devVt && savedCreateQ) {
            InterlockedExchangePointer(&devVt[8], (void*)savedCreateQ);
            VirtualProtect(&devVt[8], sizeof(void*), devOldP, &devOldP);
        }
        if (scDev) scDev->Release();

        if (outRc == 0) {
            if (context) g_mfg.scContext = *(void**)context;
            if (ppSwapchain && *ppSwapchain) hookProxySwapChain(*ppSwapchain);
        }
        return true;
    }
    return false;
}

struct Rdna2AsyncPrepJob {
    EngineState::HotSwapState* hs = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12Resource* initUp = nullptr;
    int targetSet = 0;
    bool needPsos = false;
    bool needStage = false;
    EngineState::HotSwapState::PassMeta passMeta[191] = {};
};

static DWORD WINAPI rdna2HotSwapPrepProc(LPVOID param) {
    std::unique_ptr<Rdna2AsyncPrepJob> job((Rdna2AsyncPrepJob*)param);
    auto& hs = *job->hs;
    bool ok = true;
    hs.asyncCompileMs = 0.0;
    hs.asyncPackMissing = false;

    if (job->needPsos) {
        if (!g_mfg.cbEnsureR2Pack || !g_mfg.cbLookupR2Shader || !g_mfg.cbEnsureR2Pack(job->targetSet)) {
            hs.asyncPackMissing = true;
            ok = false;
        } else {
            LARGE_INTEGER c0{}, c1{};
            QueryPerformanceCounter(&c0);
            int created = 0;
            for (int pid = 0; pid <= 190; ++pid) {
                if (!job->passMeta[pid].valid || !job->passMeta[pid].rootSig) continue;
                const uint8_t* bc = nullptr;
                size_t sz = 0;
                if (!g_mfg.cbLookupR2Shader(job->targetSet, pid, bc, sz) || !bc || sz == 0) continue;
                D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
                d.pRootSignature = job->passMeta[pid].rootSig;
                d.CS.pShaderBytecode = bc;
                d.CS.BytecodeLength  = sz;
                d.NodeMask = job->passMeta[pid].nodeMask;
                d.Flags    = job->passMeta[pid].flags;
                ID3D12PipelineState* p = nullptr;
                HRESULT hr = job->dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&p));
                if (SUCCEEDED(hr) && p) {
                    hs.asyncPsos[pid] = p;
                    created++;
                } else if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] HOT-SWAP ERROR: Async PSO pass%d (set=%d) failed hr=0x%08lX\n", pid, job->targetSet, hr);
                }
            }
            QueryPerformanceCounter(&c1);
            if (g_mfg.qpcFreq.QuadPart > 0) {
                hs.asyncCompileMs = 1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
            }
            if (created < 90) {
                if (g_mfg.log) g_mfg.log("[RDNA-MLFG] HOT-SWAP ERROR: Async compiled only %d PSOs for set=%d; aborting.\n", created, job->targetSet);
                for (int pid = 0; pid <= 190; ++pid) {
                    if (hs.asyncPsos[pid]) { hs.asyncPsos[pid]->Release(); hs.asyncPsos[pid] = nullptr; }
                }
                ok = false;
            }
        }
    }

    if (ok && job->needStage && job->initUp && g_mfg.cbQuantizeR2Arena) {
        const bool isStatic = (job->targetSet == 2);
        constexpr uint64_t kMaxArenaBytes = 6ULL * 1024ULL * 1024ULL;
        D3D12_HEAP_PROPERTIES uhp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = kMaxArenaBytes; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* stg = nullptr;
        uint32_t baseOff = 0, copyBytes = 0;
        if (SUCCEEDED(job->dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&stg))) && stg) {
            uint8_t* dstPtr = nullptr;
            if (SUCCEEDED(stg->Map(0, nullptr, (void**)&dstPtr)) && dstPtr) {
                bool qOk = g_mfg.cbQuantizeR2Arena(job->initUp, isStatic, dstPtr, (size_t)kMaxArenaBytes, baseOff, copyBytes);
                stg->Unmap(0, nullptr);
                if (qOk && copyBytes > 0 && copyBytes <= kMaxArenaBytes) {
                    hs.asyncStageBuf   = stg;
                    hs.asyncStageBase  = baseOff;
                    hs.asyncStageBytes = copyBytes;
                } else {
                    stg->Release();
                }
            } else {
                stg->Release();
            }
        }
    }

    for (int pid = 0; pid <= 190; ++pid) {
        if (job->passMeta[pid].rootSig) job->passMeta[pid].rootSig->Release();
    }
    if (job->initUp) job->initUp->Release();
    if (job->dev)    job->dev->Release();
    InterlockedExchange(&hs.asyncPrepState, ok ? 2 : 3);
    return 0;
}

static void drainQueueForHotSwap(ID3D12Device* dev, ID3D12CommandQueue* q) {
    if (!dev || !q) return;
    ID3D12Fence* f = nullptr;
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f))) || !f) return;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (ev) {
        if (SUCCEEDED(q->Signal(f, 1)) && f->GetCompletedValue() < 1) {
            if (SUCCEEDED(f->SetEventOnCompletion(1, ev))) {
                WaitForSingleObject(ev, 250);
            }
        }
        CloseHandle(ev);
    }
    f->Release();
}

// Apply pending zero-restart RDNA 2 profile OR RDNA 3 neural scale hot-swap right before origDispatch on `cl`!
static void applyPendingHotSwapLocked(EngineState::ContextPsos& cp, ID3D12GraphicsCommandList* cl) {
    auto& hs = cp.hotSwap;
    // Fast 0.0ms scale-only live hot-swap path for RDNA 3 (no PSO recompile or weight staging needed!)
    if (!hs.enabled) {
        if (!cp.scale.ready) {
            g_mfg.hotSwapPending.store(false, std::memory_order_release);
            return;
        }
        const int wantScaleCfg = g_mfg.desiredNeuralScale.load(std::memory_order_acquire);
        int wantScalePct = 100;
        if (wantScaleCfg == 50 && cp.scale.slot50.valid) wantScalePct = 50;
        else if ((wantScaleCfg == 75 || wantScaleCfg == 50) && cp.scale.slot75.valid) wantScalePct = 75;
        if (wantScalePct == cp.scale.scalePct) {
            g_mfg.hotSwapPending.store(false, std::memory_order_release);
            return;
        }
        cp.scale.scalePct = wantScalePct;
        cp.scale.active   = (wantScalePct == 75 || wantScalePct == 50);
        g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
        g_mfg.hasAnyNeuralScaleCtx.store(cp.scale.active, std::memory_order_release);
        g_mfg.hotSwapPending.store(false, std::memory_order_release);
        char label[64] = {};
        if (wantScalePct == 75)      snprintf(label, sizeof(label), "RDNA3 BALANCED [FP16-SCALE75]");
        else if (wantScalePct == 50) snprintf(label, sizeof(label), "RDNA3 FAST [FP16-SCALE50]");
        else                         snprintf(label, sizeof(label), "RDNA3 NATIVE [FP16]");
        setTeleBackendPath(label);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP -> %s (scale=%d%%, instant 0.0ms)\n", label, wantScalePct);
        }
        return;
    }
    if (!hs.weightsReady || !cp.fgDevice || !cl) return;

    const int wantProfile  = std::clamp(g_mfg.desiredRdna2Profile.load(std::memory_order_acquire), 0, 3);
    const int wantScaleCfg = g_mfg.desiredNeuralScale.load(std::memory_order_acquire);
    const int wantSet      = (wantProfile == 0) ? 0 : ((wantProfile == 1) ? 1 : 2);
    int wantScalePct = 100;
    if (wantProfile == 3) {
        const int autoPct = (cp.scale.dispW >= 3200u) ? 50 : 75;
        const int effPct  = (wantScaleCfg == 50 || wantScaleCfg == 75) ? wantScaleCfg : autoPct;
        if (effPct == 50 && cp.scale.slot50.valid) wantScalePct = 50;
        else if ((effPct == 75 || effPct == 50) && cp.scale.slot75.valid) wantScalePct = 75;
    }

    if (wantSet == hs.activeShaderSet && wantScalePct == cp.scale.scalePct) {
        g_mfg.activeRdna2Int8.store(wantProfile, std::memory_order_release);
        g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
        g_mfg.hotSwapPending.store(false, std::memory_order_release);
        return;
    }

    const int prevSet = hs.activeShaderSet;
    double compileMs = 0.0;
    bool didWeightCopy = false;

    if (wantSet != hs.activeShaderSet) {
        const bool isStatic = (wantSet == 2);
        ID3D12Resource*& stageBuf = isStatic ? hs.stageHybUp : hs.stageDynUp;
        uint32_t& baseOff   = isStatic ? hs.stageHybBase  : hs.stageDynBase;
        uint32_t& copyBytes = isStatic ? hs.stageHybBytes : hs.stageDynBytes;

        // Harvest any completed async background PSO compile + quantization job
        const LONG prepSt = InterlockedCompareExchange(&hs.asyncPrepState, 0, 0);
        if (prepSt == 1) {
            // Still compiling/quantizing off-thread -> keep rendering current profile at full FPS (0 hitch / 0 TDR)!
            return;
        }
        if (prepSt == 2 || prepSt == 3) {
            if (hs.asyncPrepThread) {
                WaitForSingleObject(hs.asyncPrepThread, INFINITE);
                CloseHandle(hs.asyncPrepThread);
                hs.asyncPrepThread = nullptr;
            }
            const int doneSet = hs.asyncPrepTargetSet;
            const bool doneOk = (prepSt == 2);
            const bool packMissing = hs.asyncPackMissing;
            compileMs = hs.asyncCompileMs;
            hs.asyncPrepTargetSet = -1;
            InterlockedExchange(&hs.asyncPrepState, 0);
            if (doneOk && doneSet >= 0 && doneSet <= 2) {
                if (!hs.setReady[doneSet]) {
                    int moved = 0;
                    for (int pid = 0; pid <= 190; ++pid) {
                        if (hs.asyncPsos[pid]) {
                            hs.setPsos[doneSet][pid] = hs.asyncPsos[pid];
                            hs.asyncPsos[pid] = nullptr;
                            moved++;
                        }
                    }
                    if (moved >= 90) hs.setReady[doneSet] = true;
                }
                if (hs.asyncStageBuf) {
                    ID3D12Resource*& dstStg = (doneSet == 2) ? hs.stageHybUp : hs.stageDynUp;
                    uint32_t& dstBase = (doneSet == 2) ? hs.stageHybBase : hs.stageDynBase;
                    uint32_t& dstBytes = (doneSet == 2) ? hs.stageHybBytes : hs.stageDynBytes;
                    if (dstStg) dstStg->Release();
                    dstStg   = hs.asyncStageBuf;   hs.asyncStageBuf = nullptr;
                    dstBase  = hs.asyncStageBase;  hs.asyncStageBase = 0;
                    dstBytes = hs.asyncStageBytes; hs.asyncStageBytes = 0;
                }
            } else {
                for (int pid = 0; pid <= 190; ++pid) {
                    if (hs.asyncPsos[pid]) { hs.asyncPsos[pid]->Release(); hs.asyncPsos[pid] = nullptr; }
                }
                if (hs.asyncStageBuf) { hs.asyncStageBuf->Release(); hs.asyncStageBuf = nullptr; }
                if (doneSet == wantSet) {
                    int curLive = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
                    if (packMissing) {
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] HOT-SWAP WARN: Shader pack for profile=%d (set=%d) not found; keeping current profile.\n",
                                wantProfile, wantSet);
                        }
                        notifyMissingRdna2Int8Pack(curLive);
                    } else {
                        g_mfg.desiredRdna2Profile.store(curLive, std::memory_order_release);
                    }
                    g_mfg.hotSwapPending.store(false, std::memory_order_release);
                    return;
                }
            }
        }

        const bool needPsos  = !hs.setReady[wantSet];
        const bool needStage = (wantSet == 1 || wantSet == 2) && (hs.uploadedInt8Set != wantSet) && !stageBuf && hs.initDef && hs.initUp && g_mfg.cbQuantizeR2Arena;
        if (needPsos || needStage) {
            auto* job = new Rdna2AsyncPrepJob();
            job->hs = &hs;
            job->dev = cp.fgDevice; job->dev->AddRef();
            if (hs.initUp) { job->initUp = hs.initUp; job->initUp->AddRef(); }
            job->targetSet = wantSet;
            job->needPsos  = needPsos;
            job->needStage = needStage;
            if (needPsos) {
                for (int pid = 0; pid <= 190; ++pid) {
                    job->passMeta[pid] = hs.passMeta[pid];
                    if (job->passMeta[pid].rootSig) job->passMeta[pid].rootSig->AddRef();
                }
            }
            hs.asyncPrepTargetSet = wantSet;
            InterlockedExchange(&hs.asyncPrepState, 1);
            HANDLE th = CreateThread(nullptr, 0, rdna2HotSwapPrepProc, job, 0, nullptr);
            if (th) {
                hs.asyncPrepThread = th;
                return; // Continues rendering smoothly until background prep finishes!
            }
            // Fallback to inline only if CreateThread itself failed
            rdna2HotSwapPrepProc(job);
            return; // Next dispatch harvests prepSt == 2/3 cleanly
        }

        // If switching into an INT8 set (1=DYN or 2=HYB) whose weights aren't currently resident in initDef,
        // drain in-flight GPU work across queues first so Frame N-1 never reads initDef while CopyBufferRegion overwrites it!
        if ((wantSet == 1 || wantSet == 2) && hs.uploadedInt8Set != wantSet && hs.initDef && stageBuf && copyBytes > 0) {
            ID3D12CommandQueue* pq = nullptr;
            ID3D12CommandQueue* gq = nullptr;
            {
                std::lock_guard<std::mutex> qlk(g_mfg.mtx);
                pq = g_mfg.presentQueue;
                gq = g_mfg.scGameQueue;
            }
            if (gq) drainQueueForHotSwap(cp.fgDevice, gq);
            if (pq && pq != gq) drainQueueForHotSwap(cp.fgDevice, pq);

            // Buffer decays to COMMON after prior ExecuteCommandLists -> transition COMMON -> COPY_DEST -> NON_PIXEL_SHADER_RESOURCE!
            D3D12_RESOURCE_BARRIER b0{};
            b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b0.Transition = {hs.initDef, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_COMMON,
                             D3D12_RESOURCE_STATE_COPY_DEST};
            cl->ResourceBarrier(1, &b0);
            cl->CopyBufferRegion(hs.initDef, (UINT64)baseOff, stageBuf, 0ULL, (UINT64)copyBytes);
            D3D12_RESOURCE_BARRIER b1{};
            b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b1.Transition = {hs.initDef, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_COPY_DEST,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
            cl->ResourceBarrier(1, &b1);
            hs.uploadedInt8Set = wantSet;
            didWeightCopy = true;
        }
        if (wantSet == 0 || didWeightCopy || hs.uploadedInt8Set == wantSet) {
            hs.activeShaderSet = wantSet;
        } else if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP WARN: INT8 weight staging failed for set=%d -> keeping psoSet=%d to avoid weight mismatch!\n",
                wantSet, prevSet);
        }
    }

    cp.scale.scalePct = wantScalePct;
    cp.scale.active   = (wantScalePct == 75 || wantScalePct == 50);

    const int effProfile = (hs.activeShaderSet == 0) ? 0 : ((hs.activeShaderSet == 1) ? 1 : (cp.scale.active ? 3 : 2));
    g_mfg.activeRdna2Int8.store(effProfile, std::memory_order_release);
    g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
    g_mfg.hotSwapPsoOverrideActive.store(hs.activeShaderSet != hs.initShaderSet, std::memory_order_release);
    g_mfg.hasAnyNeuralScaleCtx.store(cp.scale.active, std::memory_order_release);
    g_mfg.hotSwapPending.store(false, std::memory_order_release);

    char label[64] = {};
    if (effProfile == 3 && cp.scale.active) {
        snprintf(label, sizeof(label), "RDNA2 FAST [INT8-SCALE%d]", wantScalePct);
    } else if (hs.activeShaderSet == 2) {
        snprintf(label, sizeof(label), "RDNA2 BALANCED [INT8-HYBRID]");
    } else if (hs.activeShaderSet == 1) {
        snprintf(label, sizeof(label), "RDNA2 QUALITY [INT8-DYN]");
    } else {
        snprintf(label, sizeof(label), "RDNA2 NATIVE [SW-WMMA]");
    }
    setTeleBackendPath(label);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP -> %s (psoSet=%d->%d, weightCopy=%d, scale=%d%%, asyncCompileMs=%.1f)\n",
            label, prevSet, hs.activeShaderSet, didWeightCopy ? 1 : 0, wantScalePct, compileMs);
    }
}

// Called from ffxDispatch(0x00020003) on Game Thread (sync) or Worker Thread (async)
static uint32_t dispatchFrameGenMfg(
    void* contextPtr, const void* desc,
    uint32_t (*origDispatch)(void*, const void*))
{
    const uint64_t nowDispTick = GetTickCount64();
    const uint64_t prevDispTick = g_mfg.lastFgDispatchTick.exchange(nowDispTick, std::memory_order_acq_rel);
    const bool fgJustResumed = (prevDispTick == 0 || (nowDispTick - prevDispTick) > 500ULL);
    const uint8_t* raw = (const uint8_t*)desc;
    const bool isResetFrame = (raw[268] != 0);
    // Self-heal only when game actively calls ffxConfigure (within 500ms) so AMD can cleanly re-attach a live HUDLess RT
    {
        const uint64_t lastCfg = g_mfg.lastFgConfigureTick.load(std::memory_order_acquire);
        if (lastCfg != 0ULL && nowDispTick >= lastCfg && (nowDispTick - lastCfg) <= 500ULL) {
            maybeTickHudlessSelfHeal(isResetFrame);
        }
    }
    g_mfg.dispatchedFrameSeq.fetch_add(1, std::memory_order_acq_rel);
    ActiveGuard activeDispatchGuard(g_mfg.activeMfgDispatches);

    const int mult = g_mfg.multiplier.load(std::memory_order_acquire);
    auto pushFgPair = [&](int m, int sl, int ex) {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        if (fgJustResumed) {
            g_mfg.presentQueueFifo.clear();
            g_mfg.fifoEpoch++;
            g_mfg.phaseSkipNextGen = false;
            g_mfg.phaseInvertStreak = 0;
        }
        // Strip any stale FG=OFF/warmup {false, 1} entries at the front so extraRing[slot] stays 1:1 locked to realSC->Present()!
        while (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated && g_mfg.presentQueueFifo.front().mult <= 1) {
            g_mfg.presentQueueFifo.pop_front();
            g_mfg.fifoEpoch++;
        }
        // Cap at <= (RING_SLOTS - 1) base frames so games with 3+ buffered frames in FfxSwapChain (e.g. Hogwarts Legacy)
        // never trim a live unpresented pair from the front and desync extraRing[slot] / g0RawRing[slot] from bb0!
        while (g_mfg.presentQueueFifo.size() >= (size_t)((RING_SLOTS - 1) * 2)) {
            if (g_mfg.presentQueueFifo.front().isGenerated) {
                g_mfg.presentQueueFifo.pop_front();
                if (!g_mfg.presentQueueFifo.empty()) g_mfg.presentQueueFifo.pop_front();
            } else {
                g_mfg.presentQueueFifo.erase(g_mfg.presentQueueFifo.begin() + 1, g_mfg.presentQueueFifo.begin() + 3);
            }
            g_mfg.fifoEpoch++;
        }
        g_mfg.presentQueueFifo.push_back({true,  m, sl, ex});
        g_mfg.presentQueueFifo.push_back({false, m, -1, 0});
    };

    // Capture HDR transfer function & luminance metadata cleanly once/when changed
    {
        static uint32_t sLastTf = 0xFFFFFFFFu;
        static float sLastMaxL = -1.0f;
        uint32_t tf = *(const uint32_t*)(raw + 272);
        float minL  = *(const float*)(raw + 276);
        float maxL  = *(const float*)(raw + 280);
        g_mfg.lastKnownTransferFunc.store((int)tf, std::memory_order_relaxed);
        if (tf != sLastTf || fabsf(maxL - sLastMaxL) > 1.0f) {
            sLastTf = tf; sLastMaxL = maxL;
            g_mfg.tele.onFgDispatchMeta(tf, minL, maxL);
        }
    }

    auto* cl = *(ID3D12GraphicsCommandList* const*)(raw + 16);
    auto* out0 = *(ID3D12Resource* const*)(raw + 72);

    // Direct-SwapChain mode (e.g. larp.exe): register out0 for hardware CopyResource G0 tracking,
    // and run phase-locked VRR base-FPS pacing here on the Game Thread (NEVER stall the host's async Presenter Thread!).
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
        if (out0) recordDirectGenOut(out0);
        const double targetOutFps = g_mfg.activeTargetOutFps.load(std::memory_order_relaxed);
        double vrrWaitMs = 0.0;
        if (!isResetFrame && targetOutFps >= 30.0 && mult >= 2 && g_mfg.qpcFreq.QuadPart > 0) {
            const double qpcMs = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
            const double minBaseDtMs  = (1000.0 * (double)mult) / targetOutFps;
            const int64_t minTicks    = (int64_t)(minBaseDtMs * qpcMs);
            const double maxVrrWaitMs = std::clamp(minBaseDtMs * 1.25, 40.0, 125.0);
            LARGE_INTEGER curQ{};
            QueryPerformanceCounter(&curQ);
            if (g_mfg.directVrrNextQpc > 0) {
                int64_t targetQ = g_mfg.directVrrNextQpc + minTicks;
                if (curQ.QuadPart < targetQ) {
                    double wMs = double(targetQ - curQ.QuadPart) / qpcMs;
                    if (wMs > 0.05 && wMs < maxVrrWaitMs) {
                        LARGE_INTEGER vw0 = curQ;
                        hybridWaitUntil(targetQ, wMs);
                        QueryPerformanceCounter(&curQ);
                        vrrWaitMs = double(curQ.QuadPart - vw0.QuadPart) / qpcMs;
                    } else {
                        targetQ = curQ.QuadPart;
                    }
                }
                const int64_t maxCatchupTicks = std::min<int64_t>(minTicks / 16, (int64_t)(1.0 * qpcMs));
                if (targetQ < curQ.QuadPart - maxCatchupTicks) {
                    targetQ = curQ.QuadPart;
                }
                g_mfg.directVrrNextQpc = targetQ;
            } else {
                g_mfg.directVrrNextQpc = curQ.QuadPart;
            }
        } else {
            g_mfg.directVrrNextQpc = 0;
        }
        const float oldW = g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
        g_mfg.directEmaVrrWaitMs.store(oldW * 0.80f + (float)vrrWaitMs * 0.20f, std::memory_order_relaxed);
    }

    const bool needNeuralScale  = g_mfg.hasAnyNeuralScaleCtx.load(std::memory_order_acquire);
    const bool needPsoSwap      = g_mfg.hotSwapPsoOverrideActive.load(std::memory_order_acquire);
    const bool hotSwapRequested = g_mfg.hotSwapPending.load(std::memory_order_acquire);
    const bool needHudGuard     = !g_mfg.hudlessGuardChecked &&
                                  g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                  !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
    const bool needNoHudless2x  = (mult <= 2) &&
                                  !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                  !g_mfg.hasPresentCb.load(std::memory_order_acquire) &&
                                  !g_mfg.larpPostHudActive;
    const bool needAntiGhost2x  = (mult <= 2) && isAntiGhostWanted();
    const bool needDiag         = g_mfg.pacingDiagEnabled;

    if ((mult <= 2 && !needNeuralScale && !needPsoSwap && !hotSwapRequested && !needHudGuard && !needNoHudless2x && !needAntiGhost2x && !needDiag) ||
        (isResetFrame && !needPsoSwap && !needNeuralScale) || !contextPtr || !cl || !out0 ||
        g_mfg.scShuttingDown.load(std::memory_order_seq_cst) ||
        g_mfg.scResizing.load(std::memory_order_seq_cst)) {
        ID3D12Device* tsDev = g_mfg.lastFgDevice.load(std::memory_order_acquire);
        int tsSlot = (!isResetFrame && tsDev && cl && !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
                      !g_mfg.scResizing.load(std::memory_order_seq_cst))
            ? g_mfg.tele.gpuTs.beginMlfg(tsDev, g_mfg.presentQueue, cl) : -1;
        LARGE_INTEGER d0{}, d1{};
        QueryPerformanceCounter(&d0);
        uint32_t rc = origDispatch(contextPtr, desc);
        QueryPerformanceCounter(&d1);
        g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
        }
        if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        } else if (rc == 0) {
            pushFgPair(2, -1, 0);
        }
        return rc;
    }

    void* ctx = *(void**)contextPtr;
    std::lock_guard<std::mutex> dlk(g_mfg.dispatchMtx);

    EngineState::ContextPsos* cp = nullptr;
    ID3D12Device* fgDev = nullptr;
    ID3D12CommandQueue* pqSnap = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end() && it->second && it->second->hasAny() && it->second->fgDevice &&
            !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
            !g_mfg.scResizing.load(std::memory_order_seq_cst))
        {
            cp = it->second.get();
            fgDev = cp->fgDevice;
            pqSnap = g_mfg.presentQueue;
        }
    }

    // Apply any pending live zero-restart RDNA 2 profile/scale switch BEFORE hooking/recording origDispatch!
    if (cp && hotSwapRequested) {
        applyPendingHotSwapLocked(*cp, cl);
    }

    bool readyHook = false;
    bool clHooked = false;
    int slot = -1;
    int effMult = mult;
    ID3D12Resource* hudRawTarget = nullptr;
    if (cp && fgDev &&
        !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
        !g_mfg.scResizing.load(std::memory_order_seq_cst))
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        const bool wantMfg = !isResetFrame && (mult >= 3) && ensureExtraTextures(fgDev, out0, mult - 2);
        const bool wantScale = cp->scale.active;
        const bool wantPsoOv = cp->hotSwap.enabled && (cp->hotSwap.activeShaderSet != cp->hotSwap.initShaderSet);
        const bool wantGuard = !g_mfg.hudlessGuardChecked &&
                               g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                               !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
        const bool wantNoHudless2x = (mult <= 2) &&
                                     !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                     !g_mfg.hasPresentCb.load(std::memory_order_acquire) &&
                                     !g_mfg.larpPostHudActive;
        const bool wantAntiGhost2x = (mult <= 2) && isAntiGhostWanted();
        if (wantMfg || wantScale || wantPsoOv || wantGuard || wantNoHudless2x || wantAntiGhost2x || g_mfg.pacingDiagEnabled) {
            effMult = wantMfg ? mult : 2;
            slot = wantMfg ? (int)(g_mfg.writeSlotSeq.fetch_add(1, std::memory_order_relaxed) % RING_SLOTS) : -1;
            if (wantMfg && slot >= 0 && hudFixWanted() && ensureHudRawTextures(fgDev)) {
                hudRawTarget = g_mfg.g0RawRing[slot];
            }
            g_mfg.activeDispatchCtx = cp;
            clHooked = ensureClVtableHookedLocked(cl);
            if (wantMfg) ensureDevCopyHookedLocked(fgDev);
            readyHook = true;
        }
    }
    // g_mfg.mtx is released BEFORE origDispatch()!

    if (!readyHook) {
        int tsSlot = (fgDev && cl) ? g_mfg.tele.gpuTs.beginMlfg(fgDev, pqSnap, cl) : -1;
        LARGE_INTEGER d0{}, d1{};
        QueryPerformanceCounter(&d0);
        uint32_t rc = origDispatch(contextPtr, desc);
        QueryPerformanceCounter(&d1);
        g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
        }
        if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        } else if (rc == 0) {
            pushFgPair(2, -1, 0);
        }
        return rc;
    }

    if (slot >= 0 && slot < RING_SLOTS) {
        g_mfg.g0RawFilled[slot].store(false, std::memory_order_release);
    }
    g_mfg.curClPso = nullptr;
    g_mfg.curClPassId = -1;
    g_mfg.curDispatchOut = out0;
    g_mfg.curDispatchMult = effMult;
    g_mfg.curDispatchSlot = slot;
    g_mfg.curDispatchFrameId = *(const uint64_t*)(raw + 304);
    g_mfg.curHudRaw = hudRawTarget;
    g_mfg.dispatchedExtra = false;
    g_mfg.recentCopyHead = 0;
    memset(g_mfg.recentCopies, 0, sizeof(g_mfg.recentCopies));
    g_mfg.curAmdHeapCount = 0;
    g_mfg.curAmdHeapCpu = 0;
    g_mfg.curAmdHeapGpu = 0;
    g_mfg.curAmdRootSig = nullptr;
    memset(g_mfg.curAmdRootTbl, 0, sizeof(g_mfg.curAmdRootTbl));
    memset(g_mfg.curAmdCbv, 0, sizeof(g_mfg.curAmdCbv));
    if (clHooked) {
        g_mfg.curDispatchTid.store(GetCurrentThreadId(), std::memory_order_release);
        g_mfg.curDispatchCl.store(cl, std::memory_order_release);
    }

    int tsSlot = g_mfg.tele.gpuTs.beginMlfg(fgDev, pqSnap, cl);
    LARGE_INTEGER d0{}, d1{};
    QueryPerformanceCounter(&d0);
    uint32_t rc = origDispatch(contextPtr, desc);
    QueryPerformanceCounter(&d1);
    g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);

    g_mfg.curDispatchCl.store(nullptr, std::memory_order_release);
    g_mfg.curDispatchTid.store(0, std::memory_order_release);
    g_mfg.activeDispatchCtx = nullptr;
    const bool didHudRaw = (rc == 0 && g_mfg.dispatchedExtra && g_mfg.curHudRaw != nullptr && slot >= 0 && slot < RING_SLOTS);
    g_mfg.curHudRaw = nullptr;
    if (didHudRaw) {
        g_mfg.g0RawFilled[slot].store(true, std::memory_order_release);
    }

    if (g_mfg.qpcFreq.QuadPart > 0) {
        g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
    }

    if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
        if (rc == 0 && g_mfg.dispatchedExtra && slot >= 0 && slot < RING_SLOTS) {
            g_mfg.lastDlssgExtraCnt.store(std::max(0, effMult - 2), std::memory_order_relaxed);
            g_mfg.lastDlssgSlot.store(slot, std::memory_order_release);
        } else {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        }
    } else if (rc == 0) {
        if (g_mfg.dispatchedExtra) {
            pushFgPair(effMult, slot, effMult - 2);
        } else {
            pushFgPair(2, -1, 0);
        }
    }
    return rc;
}

static void setDlssgBridgeMode(bool active, int mult) {
    g_mfg.dlssgBridgeActive.store(active, std::memory_order_release);
    if (!active || mult <= 2) {
        g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
        g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
    }
    if (active && mult >= 2 && mult <= 6) {
        g_mfg.multiplier.store(mult, std::memory_order_release);
    }
}

static ID3D12Resource* getLastDlssgExtraFrame(int extraIdx) {
    if (extraIdx < 0 || extraIdx >= 4) return nullptr;
    int slot = g_mfg.lastDlssgSlot.load(std::memory_order_acquire);
    int cnt  = g_mfg.lastDlssgExtraCnt.load(std::memory_order_relaxed);
    if (slot < 0 || slot >= RING_SLOTS || extraIdx >= cnt) return nullptr;
    return g_mfg.extraRing[slot][extraIdx];
}

static void setOptiPluginHosted(bool hosted) {
    g_mfg.optiPluginHosted.store(hosted, std::memory_order_release);
    if (hosted) {
        g_mfg.overlay.m_menuOpen = false;
        g_mfg.overlay.m_compactBadge = false;
        g_mfg.overlay.m_toastUntilTick = 0;
        g_mfg.overlay.setInputBlockEnabled(false);
        OverlayInputBlocker::instance().detachAll();
    }
}

static bool isOptiPluginHosted() {
    return g_mfg.optiPluginHosted.load(std::memory_order_acquire);
}

// Thread-safe OptiScaler Plugin SDK bridge (called from OptiScaler's render thread while menu is open)
struct OptiFgSnapshot {
    OverlaySettings cfg{};
    int   activeMult = 2;
    bool  tearFree = false;
    int   archGen = 3;
    int   monHz = 0;
    float baseFps = 0.0f;
    float outFps = 0.0f;
    float mlfgGpuMs = 0.0f;
};

static void getOptiUiSnapshot(OptiFgSnapshot& out) {
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        out.cfg = g_mfg.uiCfg;
    }
    out.activeMult = g_mfg.multiplier.load(std::memory_order_relaxed);
    out.tearFree   = g_mfg.tearFreeMailbox.load(std::memory_order_relaxed);
    out.archGen    = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    out.monHz      = g_mfg.cachedMonitorHz.load(std::memory_order_relaxed);
    out.baseFps    = g_mfg.liveBaseFps.load(std::memory_order_relaxed);
    out.outFps     = g_mfg.liveOutFps.load(std::memory_order_relaxed);
    out.mlfgGpuMs  = g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed);
}

static void applyOptiUiSettings(const OverlaySettings& newCfg, bool tearFree) {
    OverlaySettings prevCfg{};
    int curMult = g_mfg.multiplier.load(std::memory_order_acquire);
    bool multChanged = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        prevCfg = g_mfg.uiCfg;
        if (newCfg.selectedMode != MODE_DFG && curMult != newCfg.selectedMode) {
            curMult = std::clamp(newCfg.selectedMode, 2, 6);
            g_mfg.multiplier.store(curMult, std::memory_order_release);
            multChanged = true;
        }
        g_mfg.uiCfg = newCfg;
    }
    const bool prevTearFree = g_mfg.tearFreeMailbox.exchange(tearFree, std::memory_order_acq_rel);
    if (prevTearFree && !tearFree) {
        resetTearingRetryState();
    }
    const bool vrrOrTargetChanged =
        (newCfg.vrrMode != prevCfg.vrrMode) ||
        (newCfg.vrrManualHz != prevCfg.vrrManualHz) ||
        (newCfg.dfgAuto != prevCfg.dfgAuto) ||
        (newCfg.dfgTargetFps != prevCfg.dfgTargetFps);
    if (vrrOrTargetChanged || multChanged) {
        g_mfg.vrrNextProxyQpc = 0;
        g_mfg.directVrrNextQpc = 0;
        upgradePacerReset(1);
    }
    const uint64_t nowTick = GetTickCount64();
    g_mfg.dfgUpSinceTick = 0;
    g_mfg.dfgDownSinceTick = 0;
    g_mfg.dfgLastDownTick = 0;
    g_mfg.dfgDownBackoffMs = 2500ULL;
    g_mfg.dfgProbeBackoffMs = 10000ULL;
    g_mfg.dfgProbeReadySinceTick = 0;
    g_mfg.dfgLightSceneSinceTick = 0;
    g_mfg.dfgSwitchGraceUntilTick = nowTick + 2000ULL;
    g_mfg.dfgBlockedDownMult = 0;
    g_mfg.dfgProbeFailUtil = 0.0;
    saveSettingsToIni(newCfg, curMult, multChanged);
}

} // namespace mfg
