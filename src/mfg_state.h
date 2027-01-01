// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

static constexpr uint64_t DESC_SC_WRAP_DX12        = 0x00030001ULL;
static constexpr uint64_t DESC_SC_REGISTER_UI_DX12 = 0x00030002ULL;
static constexpr uint64_t DESC_SC_NEW_DX12         = 0x00030005ULL;
static constexpr uint64_t DESC_SC_FOR_HWND_DX12    = 0x00030006ULL;
static constexpr uint64_t DESC_SC_NEW_CREATED_DX12 = 0x0003000AULL;

static constexpr int  RING_SLOTS                 = 8;
static constexpr int  MAX_EXTRA_FRAMES           = 5;  // 3x:1, 4x:2, 5x:3, 6x:4, Adaptive 5x-6x all-interp:5 extra sub-frames per base frame
static constexpr int  CMD_RING_SLOTS             = 48; // 6x = 6 presents/frame x 8 base frames (zero allocator stall!)
static constexpr UINT MIN_REAL_SWAPCHAIN_BUFFERS = 12; // 6x = 6 presents/frame x 2 full base frames = 12 buffers (<= DXGI_MAX_SWAP_CHAIN_BUFFERS 16; avoids 4x extra backbuffer VRAM on 8GB GPUs)
static constexpr UINT RTSS_SAFE_REAL_SWAPCHAIN_BUFFERS = 8; // Safe ceiling when RTSSHooks64.dll is loaded (avoids >8-buffer D3D11On12 OSD crashes while keeping full 2x-6x headroom)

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
    bool    isGenerated = false; // true = AMD Present #1 (outputs[0]), false = AMD Present #2 (Real frame R_n)
    int     mult        = 2;     // 2..6 (or effective integer tier)
    int     ringSlot    = -1;    // 0..RING_SLOTS-1 when isGenerated && (mult >= 3 || isAdaptive), else -1
    int     extraCnt    = 0;     // 0..MAX_EXTRA_FRAMES (fixed: mult-2; adaptive: synthCnt - 1, or 0)
    bool    isAdaptive  = false; // true = fractional Adaptive FG schedule active
    bool    lastIsReal  = false; // true = final displayed frame in this interval is real R_n (t >= 0.97 snap or 1.0x)
    uint8_t totalFrames = 0;     // total displayed frames K in this base interval (1..6)
    float   tVals[6]    = {};    // exact continuous timestamps t_0..t_{K-1} in (0, 1]
    float   ratioAtDisp = 0.0f;  // target ratio r = T_base / T_out at dispatch time
    float   gapFromPrev = 0.0f;  // fractional base-frame gap from previous interval's last displayed frame to t_0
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
    std::atomic<int> adaptiveActive{0}; // 1 when fractional Adaptive FG is active (32-bit atomic for FlipMeter trampoline)
    std::atomic<double> adaptiveGoalOutFps{0.0}; // active fractional target output FPS (always >=40 in Adaptive mode)
    std::atomic<float> liveAdaptiveRatio{0.0f}; // live fractional ratio 1.00..6.00 (0 when inactive)
    std::atomic<int>   liveAdaptiveTotalK{0};   // live fractional burst K (1..6, 0 when inactive) for QueueCut K-compensation
    std::atomic<float> liveAdaptivePhase{-1.0f}; // live Bresenham phase [0.0..1.0) for QueueCut Adaptive sawtooth buffer compensation
    std::atomic<float> emaAdaptR2gExcessMs{0.0f}; // Presenter-side smoothed r2g starvation (> step+1.2ms, <25ms hitch-filtered) for zero-ratchet Adaptive feed-forward
    std::atomic<bool> al2K1CircuitBroken{false}; // session circuit breaker if AL2=ON + K=1 triggers Delag >35ms stalls
    int al2K1StallStreak = 0;
    int pacerPrevAdaptK = 2;
    int64_t pacerPrevAdaptD1T = -1;   // Exact d1T executed by frame n-1 so prevSpanT = prevD1T + stepT (zero 5x delta amplification!)
    int64_t pacerPrevAdaptStepT = 0;  // Slew-limited previous adaptive stepT for smooth continuous pacer transitions
    // Dispatch-time fractional phase accumulator state (protected by dispatchMtx)
    double adaptPhase = 0.0;
    double adaptLastT = 1.0;
    double adaptEmaRatio = 2.0;
    bool   adaptRatioSeeded = false;
    bool   adaptCeilingLocked = false;
    bool   curDispatchAdaptive = false;
    int    curDispatchAdaptSynthCnt = 0;
    float  curDispatchAdaptT[6] = {};
    bool   curDispatchAdaptLastIsReal = false;
    // Presenter-side fractional adaptive clock & K=1 swallow state
    int64_t adaptLastPresentQpc = 0;
    double  adaptPhaseErrMs = 0.0;
    bool    adaptSwallowNextCase2 = false;
    bool    adaptForceSkipG0ForReal = false;
    std::atomic<int> backendArchGen{0}; // 0=uninitialized, 2=RDNA2-NATIVE, 28=RDNA2-QUALITY(DYN), 29=RDNA2-BALANCED(HYB), 30=RDNA2-FAST(SCALED), 3=RDNA3, 4=RDNA4, 5=INTEL_XMX, 6=INTEL_SM66, 7=FSR31_MFG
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
        PSO_ADAPT,
        PSO_ADAPT_CLEAN,
        PSO_ADAPT_Z,
        PSO_ADAPT_CLEAN_Z,
        PSO_ADAPT_D,
        PSO_ADAPT_CLEAN_D,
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
    struct Fsr31State {
        bool                  active         = false;
        ID3D12PipelineState*  psoFrameInterp = nullptr; // non-owning; owned by AMD FSR 3.1.6 context
        ID3D12PipelineState*  psoInpainting  = nullptr; // non-owning; owned by AMD FSR 3.1.6 context
        ID3D12RootSignature*  multiRootSig   = nullptr; // owned; released on destroy
        ID3D12PipelineState*  multiPso       = nullptr; // owned; released on destroy
        ID3D12DescriptorHeap* multiHeap      = nullptr; // owned; 16 slices x 17 descriptors (7 UAV + 10 SRV)
        uint32_t              sliceSeq       = 0;
        bool                  fiCaptured     = false;
        SIZE_T                fiCapT[7]      = {};      // t0..t6 captured at PSO 13 (FrameInterpolation)
        D3D12_GPU_VIRTUAL_ADDRESS fiCbv0     = 0;
        bool                  loggedActive   = false;
    };
    struct ContextPsos {
        Pass190Set       set4k{};
        Pass190Set       set8k{};
        Fsr31State       fsr31{};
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
        bool hasAny() const { return set4k.psoStock190 != nullptr || set8k.psoStock190 != nullptr || fsr31.active; }
    };
    ContextPsos pendingCreatePsos{};
    std::unordered_map<void*, std::unique_ptr<ContextPsos>> ctxPsos;
    ContextPsos* activeDispatchCtx = nullptr;

    struct RetiredGpuResource {
        ID3D12Resource* res = nullptr;
        uint64_t        retireSeq = 0;
        uint64_t        retireTick = 0;
    };

    // 6-slot GPU texture ring holding subsequent generated frames in COMMON state (lazily allocated per active mode!):
    //   3x (1 layer):  [0]=t67                      (G0=t33 in outTex)
    //   4x (2 layers): [0]=t50, [1]=t75             (G0=t25 in outTex)
    //   5x (3 layers): [0]=t40, [1]=t60, [2]=t80    (G0=t20 in outTex)
    //   6x (4 layers): [0]=t33, [1]=t50, [2]=t67, [3]=t83 (G0=t17 in outTex)
    ID3D12Resource* extraRing[RING_SLOTS][MAX_EXTRA_FRAMES] = {};
    std::vector<RetiredGpuResource> extraRetired;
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
    std::atomic<bool>   emaGameBaseDtSeeded{false};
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
    std::atomic<int>  targetBaseFps{0};
    std::atomic<double> activeTargetOutFps{0.0};
    uint64_t          lastMonitorPollTick = 0;
    int64_t           vrrNextProxyQpc = 0;
    double            lastOrigProxyMs = 0.0;
    std::atomic<float> atomicOrigProxyMs{0.0f};
    std::atomic<float> emaOrigProxyMs{0.0f};
    std::atomic<float> emaGameEngineMs{0.0f};      // Pure CPU engine time excluding origProxyPresent
    std::atomic<double> adaptPeakBusyGpu{0.95};    // Self-calibrating peak GPU busy ratio for Adaptive FG [0.85..0.99]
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
    std::atomic<bool> dlssgCustomTimeActive{false};
    std::atomic<float> dlssgCustomTimeVal{0.5f};
    std::atomic<bool> optiPluginHosted{false};
    bool              pacerHookActive = false;
    std::atomic<int>  requestPacerReset{0}; // 1 = reset if slow (>11.5ms halfDelta), 2 = force reset (hitch)
    std::atomic<int64_t> amdBaseTicks{0};
    std::atomic<int64_t> amdStepTicks{0};
    std::atomic<int64_t> amdDelay1Ticks{0};
    std::atomic<int64_t> prevAmdDelay1Ticks{0};
    std::atomic<int64_t> lastRealFramePresentQpc{0};
    // Uncorrupted MLFG-to-MLFG 10-sample rolling ring (avoids AMD %rdi's -stddev*k - safetyOffset under-estimate!)
    int64_t           pacerPrevQpc = 0;
    int64_t           pacerRing[10] = {};
    int               pacerRingIdx = 0;
    int               pacerRingCount = 0;
    int               pacerLastMult = 0;
    bool              pacerPrevWasDeferred = false;
    bool              lastRealWasDeferred  = false;
    std::atomic<int64_t> deferredAmdDeltaTicks{0};
    std::atomic<int64_t> deferredLastC2DurTicks{-1}; // Exact single-frame (tR_actual - c2Enter) for zero-echo *outDelay0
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
    double            lastDeferredC2DeltaMs = 0.0;
    double            lastDeferredC2DurMs = 0.0;
    double            lastPacerOutDelay0Ms = 0.0;
    double            lastGenRemMs    = 0.0;
    double            lastGenBaseMs   = 0.0;
    double            lastGenSubDtMs  = 0.0;
    double            lastGenAmdStepMs = 0.0;
    double            lastRealGapG2RMs = -1.0;
    double            lastRealCallMs   = 0.0;
    int               lastGenMult     = 0;
    int               phaseInvertStreak = 0;
    bool              phaseSkipNextGen  = false;
    bool              phaseSkipIsRollback = false;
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
    NoExcuseQC        qc;
    uint64_t          lastAutoResetTick = 0;
    int64_t           lastGenLastPresentQpc = 0;

    // Deferred Case-2 3x-6x burst pacing:
    // Presenting G0 immediately in CASE 1 (~0.1ms) lets AMD's Presenter Thread advance to esi=1 (R_n)
    // and signal CompositionFence CPU (0x1740) & ReplacementBufferFence (0x1738) (N-2)/N * baseT
    // earlier (~10-13ms earlier at 6x!), eliminating Game Thread Present() backpressure and restoring
    // full 95-99% GPU utilization at 3x-6x!
    ID3D12Resource*   deferredRealSaveTex = nullptr;
    UINT              deferredRealSaveW = 0;
    UINT              deferredRealSaveH = 0;
    DXGI_FORMAT       deferredRealSaveFmt = DXGI_FORMAT_UNKNOWN;
    struct DeferredBurstState {
        bool      active = false;
        int       mult = 0;
        int       ringSlot = -1;
        int       extraCnt = 0;
        int64_t   tG0Qpc = 0;
        int64_t   subTicks = 0;
        int64_t   effD1 = 0;
        double    subDtMs = 0.0;
        double    amdBaseMs = 0.0;
        double    amdStepMs = 0.0;
        double    amdRemMs = 0.0;
        double    dtR2G0Ms = 0.0;
        double    call0Ms = 0.0;
        UINT64    g0PaceFv = 0;
        int64_t   g0SigQpc = 0;
        void*     al2Ext = nullptr;
        int       al2Src = 0;
        bool      al2IsNonNative = false;
        UINT      subFlags = 0;
        UINT      baseSubFlags = 0;
        bool      doDiag = false;
        UINT      idx0 = 0;
        size_t    fifoLeft = 0;
        // Fractional Adaptive FG deferred burst metadata
        bool      isAdaptive = false;
        bool      lastIsReal = false;
        uint8_t   totalFrames = 0;
        float     tVals[6] = {};
        float     ratioAtDisp = 0.0f;
        int64_t   adaptTargetStepT = 0;
    } deferredBurst;
    std::atomic<bool> requestDeferredBurstReset{false};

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
    std::atomic<bool> hasUiResource{false};
    std::atomic<uint32_t> uiResourceFlags{0};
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
    static constexpr uint32_t RECENT_COPY_CAP = 128u;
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
    bool                  hasT7MissingLogged = false;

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

    // Deep Pacing/Content/Scanout Diagnostic (active ONLY when EnablePacingStats=1 / DebugPacingLines=1; zero overhead when off!)
    bool                 pacingDiagEnabled = false;
    bool                 debugPacingLinesEnabled = false;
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
    // hudlessGuardStatus: 0=OFF, 1=OK (verified non-black), 2=FALLBACK (switched to presentColor), 3=CHECK, 4=FIX (presentCb/UiResource HUD-Fix)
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
    int                  hudlessB0ZeroStreak = 0;
    bool                 hudlessB0MismatchLogged = false;
    std::atomic<uint64_t> swapChainResizeEpoch{0};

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
    int                  realBufCountCfg = 0;  // 0=auto (12 normal, 8 when RTSSHooks64.dll loaded), 1=keep original, 2..16=explicit target
    std::atomic<bool>    rtssBufCapLogged{false};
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
    std::vector<RetiredGpuResource> depthRetired;
    uint64_t             depthFrameSeq = 0;
    std::atomic<HANDLE>  depthPrewarmThread{nullptr};
    std::atomic<bool>    depthTeardownCancel{false};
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

static inline bool isRtssOverlayLoaded() {
    return GetModuleHandleA("RTSSHooks64.dll") != nullptr;
}

static inline UINT getTargetRealSwapChainBuffers(UINT requestedBufs, bool* outRtssCapped = nullptr) {
    if (outRtssCapped) *outRtssCapped = false;
    const int cfg = g_mfg.realBufCountCfg;
    if (cfg == 1) {
        return requestedBufs;
    }
    UINT target = MIN_REAL_SWAPCHAIN_BUFFERS;
    if (cfg >= 2) {
        target = (UINT)std::clamp(cfg, 2, 16);
    } else if (isRtssOverlayLoaded()) {
        target = RTSS_SAFE_REAL_SWAPCHAIN_BUFFERS;
        if (outRtssCapped) *outRtssCapped = true;
    }
    if (requestedBufs > 0 && requestedBufs > target) return requestedBufs;
    return target;
}

static inline bool hasPostHudComposite() {
    return g_mfg.hasPresentCb.load(std::memory_order_acquire) ||
           g_mfg.hasUiResource.load(std::memory_order_acquire) ||
           g_mfg.larpPostHudActive;
}

static inline const char* postHudCompositeSource() {
    if (g_mfg.hasPresentCb.load(std::memory_order_acquire))  return "PresentCb";
    if (g_mfg.hasUiResource.load(std::memory_order_acquire)) return "UiResource";
    if (g_mfg.larpPostHudActive)                             return "Larp";
    return "None";
}

