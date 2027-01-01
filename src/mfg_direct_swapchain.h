// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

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
        bool            isAdaptive = false;
        bool            lastIsReal = false;
        uint8_t         totalFrames = 0;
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
    bool                        asyncSkipNextReal = false;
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
        asyncSkipNextReal = false;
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
                const bool isAdaptJob = job.isAdaptive && job.totalFrames >= 1 && job.totalFrames <= 6;
                const int adaptK = isAdaptJob ? (int)job.totalFrames : 0;
                const bool resetHoldExpand = !isAdaptJob && (job.extraCnt <= 0 && wantMult >= 3 && job.stageTex != nullptr);
                const int effMult = resetHoldExpand ? wantMult : std::clamp(job.mult, 2, 6);
                // GPU-fence-verified backlog pacing: only compress subTicks when completed GPU frames are
                // actually waiting in asyncQueue (never on raw CPU qDepthAfterPop while GPU is busy!).
                const int64_t paceScale = (readyGenInQ >= 2) ? 840LL : ((readyGenInQ == 1) ? 920LL : 990LL);
                int64_t subTicks = std::max<int64_t>(1, ((baseGpuT * paceScale) / 1000LL) / (int64_t)effMult);
                if (isAdaptJob && qpcMs > 0.0) {
                    const double goalOut = std::clamp(g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed), 30.0, 600.0);
                    int64_t targetStepT = std::max<int64_t>(1, (int64_t)((1000.0 / goalOut) * qpcMs));
                    if (baseGpuT > targetStepT * 6LL) {
                        subTicks = std::max<int64_t>(1, ((baseGpuT * paceScale) / 1000LL) / 6LL);
                    } else {
                        const int64_t aScale = (readyGenInQ >= 2) ? 880LL : ((readyGenInQ == 1) ? 940LL : 1000LL);
                        subTicks = std::max<int64_t>(1, (targetStepT * aScale) / 1000LL);
                    }
                }
                asyncLastSubTicks = subTicks;
                const double subDtMs = (qpcMs > 0.0) ? ((double)subTicks / qpcMs) : 0.0;

                // Adaptive K=1 with lastIsReal (1.0x passthrough): skip G0 and let paired R_n present untouched!
                if (isAdaptJob && adaptK == 1 && job.lastIsReal) {
                    asyncSkipNextReal = false;
                    asyncNextRealTargetQpc = (asyncLastPresentQpc > 0) ? (asyncLastPresentQpc + subTicks) : t0.QuadPart;
                    asyncNextRealMaxWaitMs = std::clamp(subDtMs * 1.15, 0.5, 45.0);
                    asyncHaveRealTarget = true;
                    continue;
                }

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

                // 5. Schedule R_n at g0AnchorQpc + (N-1)/N * T_gpu (or skip R_n in Adaptive mode when all K frames were synthesized!)
                if (isAdaptJob && !job.lastIsReal) {
                    asyncSkipNextReal = true;
                    asyncHaveRealTarget = false;
                } else {
                    asyncSkipNextReal = false;
                    const int realStep = isAdaptJob ? std::max(1, adaptK - 1) : (resetHoldExpand ? (heldCount + 1) : (effMult - 1));
                    asyncNextRealTargetQpc = g0AnchorQpc + (int64_t)realStep * subTicks;
                    asyncNextRealMaxWaitMs = std::clamp(subDtMs * 1.15, 0.5, 45.0);
                    asyncHaveRealTarget = true;
                }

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
                // Real frame R_n: skip cleanly if Adaptive mode already synthesized & presented all K frames in this interval!
                if (asyncSkipNextReal) {
                    asyncSkipNextReal = false;
                    asyncHaveRealTarget = false;
                    continue;
                }
                // Already completed on GPU (bypassed Frame N+1!), wait until (N-1)/N * T_gpu and flip!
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
        job.isAdaptive = ent.isAdaptive;
        job.lastIsReal = ent.lastIsReal;
        job.totalFrames = ent.totalFrames;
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
        g_mfg.swapChainResizeEpoch.fetch_add(1, std::memory_order_acq_rel);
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
        g_mfg.swapChainResizeEpoch.fetch_add(1, std::memory_order_acq_rel);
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
    bool rtssCapped = false;
    const UINT targetBufs = getTargetRealSwapChainBuffers(pDesc ? pDesc->BufferCount : 0u, &rtssCapped);
    const bool shouldBumpBufs = isD3d12Flip && pDesc->BufferCount < targetBufs &&
        (inFfxScCreate || shouldAttachDirect);

    // CRITICAL FOR 3x..6x MFG:
    // For AMD FFX SwapChain (inFfxScCreate) or whitelisted direct hosts (e.g. larp.exe, which creates BufferCount=2 without waitable latency),
    // inflate BufferCount to targetBufs (12 default, 8 when RTSSHooks64.dll is loaded, or RealSwapChainBuffers INI override)
    // AND enable FRAME_LATENCY_WAITABLE_OBJECT on direct hosts so SetMaximumFrameLatency lifts DXGI's 3-frame flip-queue stall ceiling!
    DXGI_SWAP_CHAIN_DESC1 modDesc{};
    const DXGI_SWAP_CHAIN_DESC1* passDesc = pDesc;
    UINT origBufs = pDesc ? pDesc->BufferCount : 0;
    bool triedWaitable = false;
    if (rtssCapped && (inFfxScCreate || shouldAttachDirect) &&
        !g_mfg.rtssBufCapLogged.exchange(true, std::memory_order_acq_rel) && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: RTSS detected (RTSSHooks64.dll) -> capping SwapChain BufferCount inflation to %u (override via RealSwapChainBuffers)\n",
            targetBufs);
    }
    if (shouldBumpBufs) {
        modDesc = *pDesc;
        modDesc.BufferCount = targetBufs;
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

