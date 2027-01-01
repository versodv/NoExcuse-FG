// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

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
    auto callOrigRaw = [&](UINT si, UINT fl) -> HRESULT {
        if (present1Params && g_mfg.origPresent1) {
            return g_mfg.origPresent1((IDXGISwapChain1*)sc, si, fl, present1Params);
        }
        return g_mfg.origPresent(sc, si, fl);
    };
    // Shared DXGI SwapChain vtable guard (e.g. Luma DX11-DX12 Interop hidden DX11 SwapChain):
    // pass non-realSC SwapChains straight through without mutating realSC telemetry or pacing state.
    if (sc != (IDXGISwapChain*)g_mfg.realSC) {
        return callOrigRaw(syncInterval, flags);
    }
    auto callOrig = [&](UINT si, UINT fl) -> HRESULT {
        g_mfg.totalRealPresents.fetch_add(1, std::memory_order_relaxed);
        HRESULT hrP = callOrigRaw(si, fl);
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

    if (tls_inRealPresent) {
        // Re-entrant Present on the same thread (e.g. external overlay / interposer): pass raw without mutating telemetry.
        return callOrigRaw(syncInterval, flags);
    }
    if ((flags & DXGI_PRESENT_TEST) ||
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
    if (g_mfg.requestDeferredBurstReset.exchange(false, std::memory_order_acq_rel)) {
        g_mfg.deferredBurst.active = false;
        g_mfg.deferredBurst.al2Ext = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;
    }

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
                g_mfg.phaseSkipIsRollback = false;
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
                const bool isRollback = g_mfg.phaseSkipIsRollback;
                g_mfg.phaseSkipNextGen = false;
                g_mfg.phaseSkipIsRollback = false;
                g_mfg.phaseFixJustApplied = !isRollback;
                g_mfg.phaseFixEmptyFollowup = false;
                g_mfg.phaseFixVerifyBursts = isRollback ? 0 : 8;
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

    // Adaptive K=1 (1.0x..2.0x) single-frame interval handling on FFX-SC:
    //   - If lastIsReal (AL2=OFF 1.0x passthrough): swallow CASE 1 (G0) and let CASE 2 present untouched R_n.
    //   - Else (synthesized G0 at t_0, or AL2=ON t_0=0.99): present bb0 (G0 with 0x0C) and swallow CASE 2!
    if (!directMode && ent.isGenerated && ent.isAdaptive && ent.totalFrames == 1 && g_mfg.presentQueue && sc4) {
        g_mfg.deferredBurst.active = false;
        g_mfg.deferredBurst.al2Ext = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;
        if (ent.lastIsReal) {
            g_mfg.adaptSwallowNextCase2 = false;
            return S_OK;
        }
        UINT idx0 = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bb0 = nullptr;
        if (SUCCEEDED(sc4->GetBuffer(idx0, IID_PPV_ARGS(&bb0))) && bb0 && ensurePresentCmd(bb0)) {
            if (needOverlay) {
                submitSubFrameBlitAsync(bb0, nullptr, D3D12_RESOURCE_STATE_COMMON, true, true);
            }
            bb0->Release();
        } else if (bb0) {
            bb0->Release();
        }
        if (g_mfg.pacingDiagEnabled) diagRecordPresent(sc, 1, ent.mult);
        Al2Source al2Src = Al2Source::None;
        bool al2Native = false;
        void* al2Ext = resolveAmdAntiLag2Ext(sc, &al2Src, true, &al2Native);
        if (al2Ext && shouldMarkAl2Keepalive(al2Native, al2Src) && (al2Src == Al2Source::ProxyScPrivData || al2Src == Al2Source::DirectFallback)) {
            markAmdAntiLag2InterpolatedG0(al2Ext, al2Src);
        }
        maybeAllowTearingRetry(true);
        const bool tearFreeCfg = g_mfg.tearFreeMailbox.load(std::memory_order_acquire);
        const bool gameVsync = g_mfg.gameRequestedVsync.load(std::memory_order_acquire);
        const bool canTearReal = g_mfg.realScCanTear.load(std::memory_order_acquire);
        const bool isFseReal = g_mfg.realScIsFullscreen.load(std::memory_order_acquire);
        const bool tearBlocked = g_mfg.tearingOverrideBlocked.load(std::memory_order_acquire);
        const bool wantTearFree = tearFreeCfg || (syncInterval > 0) || gameVsync;
        const UINT baseFl = wantTearFree ? (flags & ~DXGI_PRESENT_ALLOW_TEARING) : (flags & DXGI_PRESENT_ALLOW_TEARING);
        UINT useFl = (!wantTearFree && baseFl == 0 && canTearReal && !isFseReal && !tearBlocked) ? DXGI_PRESENT_ALLOW_TEARING : baseFl;
        if (!directMode && g_mfg.pacerHookActive && g_mfg.lastRealWasDeferred && g_mfg.qpcFreq.QuadPart > 0) {
            const int64_t prevRK1 = g_mfg.lastRealFramePresentQpc.load(std::memory_order_acquire);
            const int64_t stepK1  = g_mfg.amdStepTicks.load(std::memory_order_acquire);
            if (prevRK1 > 0 && stepK1 > 0) {
                const double stepK1Ms = 1000.0 * (double)stepK1 / (double)g_mfg.qpcFreq.QuadPart;
                hybridWaitUntil(prevRK1 + stepK1, std::clamp(stepK1Ms * 1.15, 0.5, 35.0));
            }
        }
        LARGE_INTEGER k1Qpc{};
        QueryPerformanceCounter(&k1Qpc);
        HRESULT hrK1 = callOrig(0, useFl);
        if (hrK1 == DXGI_ERROR_INVALID_CALL && (useFl & DXGI_PRESENT_ALLOW_TEARING) && baseFl == 0) {
            g_mfg.tearingOverrideBlocked.store(true, std::memory_order_release);
            hrK1 = callOrig(0, 0);
        }
        g_mfg.deferredBurst.tG0Qpc  = k1Qpc.QuadPart;
        g_mfg.adaptSwallowNextCase2 = true;
        g_mfg.haveRealTarget        = false;
        return hrK1;
    }
    if (!directMode && !ent.isGenerated && g_mfg.adaptSwallowNextCase2) {
        g_mfg.adaptSwallowNextCase2 = false;
        g_mfg.deferredBurst.active  = false;
        g_mfg.deferredBurst.al2Ext  = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;
        const int64_t rawDelta = enterQpc.QuadPart - g_mfg.deferredBurst.tG0Qpc;
        const int64_t stepNow  = g_mfg.amdStepTicks.load(std::memory_order_acquire);
        if (rawDelta >= 0 && (stepNow <= 0 || rawDelta <= stepNow * 2LL)) {
            const int64_t prevD = g_mfg.deferredAmdDeltaTicks.load(std::memory_order_relaxed);
            const int64_t nextD = (prevD <= 0) ? rawDelta : ((prevD * 6LL + rawDelta * 4LL) / 10LL);
            g_mfg.deferredAmdDeltaTicks.store(nextD, std::memory_order_release);
        }
        const int64_t k1PresQpc = (g_mfg.deferredBurst.tG0Qpc > 0) ? g_mfg.deferredBurst.tG0Qpc : enterQpc.QuadPart;
        g_mfg.lastRealFramePresentQpc.store(k1PresQpc, std::memory_order_release);
        g_mfg.lastGenLastPresentQpc = k1PresQpc;
        g_mfg.lastRealGapG2RMs      = -1.0;
        g_mfg.lastRealWasDeferred = true;
        return S_OK;
    }

    // CASE 1 (edi = 0): Generated Sub-frame G0_n in 3x..6x mode (or Fractional Adaptive K >= 2)!
    // AMD's Presenter Thread already slept *outDelay0 = 1/N * baseTicks and tagged G0_n INTERPOLATED (0x0C),
    // and will sleep *outDelay1 = (N-1)/N * baseTicks between CASE 1 exit and CASE 2 (R_n).
    // In Direct-SwapChain mode (no AMD pacer), measure true G0->G0 base period T_base and space G0..G_{N-2}
    // at 0, 1/N .. (N-2)/N * 0.975*T_base, then align R_n to (N-1)/N * 0.975*T_base in CASE 2!
    const bool isAdaptMulti = ent.isAdaptive && ent.totalFrames >= 2 && ent.totalFrames <= 6;
    const bool haveExtraTex = (ent.extraCnt == 0) ||
                              (ent.ringSlot >= 0 && ent.ringSlot < RING_SLOTS && g_mfg.extraRing[ent.ringSlot][0] != nullptr);
    if (ent.isGenerated && ((ent.extraCnt > 0 && ent.extraCnt <= MAX_EXTRA_FRAMES) || isAdaptMulti) &&
        haveExtraTex && g_mfg.presentQueue && sc4 && directCanCopyExtra)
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
        } else if (isAdaptMulti && g_mfg.pacerHookActive && amdStep > 0) {
            subTicks = amdStep;
            effD1    = (int64_t)(ent.totalFrames - 1) * subTicks;
        } else if (g_mfg.pacerHookActive && amdStep > 0 && amdD1 > 0) {
            // fsr402_core.dll Presenter always anchors R_n's waitUntil to m_lastPresentQpc(G0) + delay[1]
            // (disassembly 0x1800ff890..0x1800ff8d8), NOT prevR + amdBase! Never crush G1..G_{N-2} based on
            // late G0 arrival (which created huge secondary G_{N-2}->R_n spikes while AMD still waited tG0 + delay[1]).
            // Only guard against a 1-frame step-up where the in-flight Presenter entry still holds prevAmdD1 < amdD1!
            const int64_t prevAmdD1 = g_mfg.prevAmdDelay1Ticks.load(std::memory_order_acquire);
            if (prevAmdD1 > 0 && prevAmdD1 < effD1) {
                effD1 = prevAmdD1;
            }
            const int64_t marginTicks   = (int64_t)(0.35 * qpcMs);
            const int64_t maxTotalTicks = (effD1 > marginTicks) ? (effD1 - marginTicks) : (effD1 / 2);
            const int64_t maxSubTicks   = maxTotalTicks / (int64_t)std::max(1, ent.extraCnt);
            subTicks = std::min(amdStep, maxSubTicks);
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
            if (ent.ringSlot >= 0 && ent.extraCnt > 0) {
                fifoSyncMaybeCapture(bb0, ent.ringSlot);
                submitHudFix(bb0, ent.ringSlot, ent.extraCnt);
            }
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
            if (directMode && subTicks > 0) {
                // Place G0 cleanly at tAnchor + 1/N * T_base (eliminates 0.6ms R->G0 clump & gives GPU subDtMs head start!)
                hybridWaitUntil(directAnchorQpc + subTicks, std::clamp(subDtMs * 1.10, 0.5, 25.0));
            } else if (!directMode && g_mfg.pacerHookActive && subTicks > 0 && effD1 > 0 &&
                       g_mfg.lastRealWasDeferred && prevR > 0) {
                // Zero-lag R_n -> G0_{n+1} pacing: pace directly from actual CASE 2 R_n completion QPC!
                // Eliminates both 1-burst-stale T2-ECHO and Adaptive K-alternation (2*step / <2ms) cadence splits.
                hybridWaitUntil(prevR + subTicks, std::clamp(subDtMs * 1.15, 0.5, 35.0));
            }
            UINT64 g0PaceFv = 0;
            int64_t g0SigQpc = 0;
            if (g_mfg.paceFence && g_mfg.paceFenceG0Evt) {
                g0PaceFv = ++g_mfg.paceFenceSeq;
                g_mfg.presentQueue->Signal(g_mfg.paceFence, g0PaceFv);
                LARGE_INTEGER sq{};
                QueryPerformanceCounter(&sq);
                g0SigQpc = sq.QuadPart;
            }
            Al2Source al2Src = Al2Source::None;
            bool al2Native = false;
            void* al2Ext = resolveAmdAntiLag2Ext(sc, &al2Src, true, &al2Native);
            if (al2Ext && shouldMarkAl2Keepalive(al2Native, al2Src) && (al2Src == Al2Source::ProxyScPrivData || al2Src == Al2Source::DirectFallback)) {
                markAmdAntiLag2InterpolatedG0(al2Ext, al2Src);
            }
            LARGE_INTEGER c0{}, c1{};
            QueryPerformanceCounter(&c0);
            HRESULT hr = presentSubFrame(subFlags);
            QueryPerformanceCounter(&c1);
            double call0Ms = 1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);

            // Deferred Case-2 burst mode (FFX-SC 3x..6x with uniform 1/N pacer hook):
            // Return IMMEDIATELY after presenting G0 (~0.1ms) so AMD's Presenter Thread advances to esi=1 (R_n)
            // and signals CompositionFence CPU (0x1740) & ReplacementBufferFence (0x1738) (N-2)/N * baseT earlier!
            // CASE 2 then saves R_n, paces G1..G_{N-2} at exact 1/N intervals, and presents R_n at (N-1)/N.
            const bool useDeferredCase2 = !directMode && g_mfg.pacerHookActive && effD1 > 0 && SUCCEEDED(hr) &&
                                          !g_mfg.scShuttingDown.load(std::memory_order_acquire) &&
                                          !g_mfg.scResizing.load(std::memory_order_acquire);
            if (useDeferredCase2) {
                auto& db = g_mfg.deferredBurst;
                db.active       = true;
                db.mult         = mult;
                db.ringSlot     = ent.ringSlot;
                db.extraCnt     = ent.extraCnt;
                db.tG0Qpc       = c0.QuadPart;
                db.subTicks     = subTicks;
                db.effD1        = effD1;
                db.subDtMs      = subDtMs;
                db.amdBaseMs    = (qpcMs > 0.0) ? ((double)amdBase / qpcMs) : 0.0;
                db.amdStepMs    = (qpcMs > 0.0) ? ((double)amdStep / qpcMs) : 0.0;
                db.amdRemMs     = (qpcMs > 0.0) ? ((double)amdD1 / qpcMs) : 0.0;
                db.dtR2G0Ms     = (prevR > 0 && qpcMs > 0.0) ? (double(c0.QuadPart - prevR) / qpcMs) : dtSincePrevRealMs;
                db.call0Ms      = call0Ms;
                db.g0PaceFv     = g0PaceFv;
                db.g0SigQpc     = g0SigQpc;
                db.al2Ext         = al2Native ? al2Ext : nullptr;
                db.al2Src         = (int)al2Src;
                db.al2IsNonNative = (!al2Native && al2Ext != nullptr);
                db.subFlags     = subFlags;
                db.baseSubFlags = baseSubFlags;
                db.doDiag       = doDiag;
                db.idx0         = idx0;
                db.fifoLeft     = fifoLeft;
                db.isAdaptive   = isAdaptMulti;
                db.lastIsReal   = ent.lastIsReal;
                db.totalFrames  = ent.totalFrames;
                memcpy(db.tVals, ent.tVals, sizeof(db.tVals));
                db.ratioAtDisp  = ent.ratioAtDisp;
                db.adaptTargetStepT = subTicks;
                g_mfg.haveRealTarget = false;
                // Track sustained Adaptive Presenter r2g starvation (> step + 1.2ms, excluding >=25ms single-frame hitches)
                // so mfg_dispatch.h can feed-forward K promptly during load climbs while staying 0.00ms in steady state.
                if (isAdaptMulti && db.dtR2G0Ms > 0.0 && db.dtR2G0Ms < 25.0 && subDtMs > 0.5) {
                    const double r2gExcess = std::max(0.0, db.dtR2G0Ms - (subDtMs + 1.2));
                    if (r2gExcess < 12.0) {
                        const float prevEx = g_mfg.emaAdaptR2gExcessMs.load(std::memory_order_relaxed);
                        float nextEx = (r2gExcess > 0.0)
                            ? (prevEx * 0.70f + (float)r2gExcess * 0.30f)
                            : (prevEx * 0.50f);
                        if (nextEx < 0.05f) nextEx = 0.0f;
                        g_mfg.emaAdaptR2gExcessMs.store(nextEx, std::memory_order_relaxed);
                    }
                }
                if ((g_mfg.debugPacingLinesEnabled || g_mfg.pacingDiagEnabled) && g_mfg.log &&
                    db.dtR2G0Ms > std::max(10.0, subDtMs * 1.9) && db.dtR2G0Ms < 200.0) {
                    g_mfg.log("[RDNA-MLFG] [PACER-SPIKE] r2g=%.2fms | prevC2D=%.2fms prevC2Dur=%.2fms d0=%.2fms | step=%.2fms base=%.2fms pxy=%.2fms g0L=%.2fms fifo=%zu K=%d\n",
                        db.dtR2G0Ms, g_mfg.lastDeferredC2DeltaMs, g_mfg.lastDeferredC2DurMs, g_mfg.lastPacerOutDelay0Ms,
                        subDtMs, db.amdBaseMs, g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed),
                        g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed), fifoLeft,
                        isAdaptMulti ? (int)ent.totalFrames : mult);
                }
                return hr;
            }
            g_mfg.deferredBurst.active = false;
        g_mfg.deferredBurst.al2Ext = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;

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

                if (al2Ext) {
                    if (al2Native) {
                        markAmdAntiLag2ExtraSubFrame(al2Ext, al2Src);
                    } else if (shouldMarkAl2Keepalive(false)) {
                        Al2Source liveSrc = Al2Source::None;
                        bool liveNative = false;
                        void* liveExt = resolveAmdAntiLag2Ext(sc, &liveSrc, false, &liveNative);
                        if (liveExt && shouldMarkAl2Keepalive(liveNative)) markAmdAntiLag2ExtraSubFrame(liveExt, liveSrc);
                    }
                }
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
            if (!directMode && isAdaptMulti && !ent.lastIsReal) {
                g_mfg.adaptSwallowNextCase2 = true;
            }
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
                    char liveTag[48];
                    if (isAdaptMulti) {
                        snprintf(liveTag, sizeof(liveTag), "ADAPT %.2fx(K=%d tgt=%.0f)",
                            ent.ratioAtDisp, (int)ent.totalFrames, g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed));
                    } else {
                        snprintf(liveTag, sizeof(liveTag), "%dx", mult);
                    }
                    const int qcPathNow = g_mfg.qc.activePath.load(std::memory_order_relaxed);
                    if (g_mfg.qc.hookInstalled.load(std::memory_order_relaxed) ||
                        qcPathNow != QC_PATH_NONE ||
                        g_mfg.qc.mode.load(std::memory_order_relaxed) != QC_MODE_OFF)
                    {
                        g_mfg.log("[RDNA-MLFG] MFG LIVE %s: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB, qc=%s[path=%s act=%d yld=%d tk=%llu/%llu rflx=%llu T=%.1fms off=%.1fms bl=%.1fms slp=%.1fms pxy=%.1fms tgt=%.1fms inF=%d g0L=%.1fms cw=%llu r2g=%.1fms g2r=%.1fms c0=%.1fms cR=%.1fms])\n",
                            liveTag, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                            g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), subDtMs,
                            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                            g_mfg.liveGpuUtilPct.load(),
                            g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                            g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed),
                            queueCutModeName(g_mfg.qc.mode.load(std::memory_order_relaxed)),
                            queueCutPathName(qcPathNow),
                            g_mfg.qc.liveActive.load(std::memory_order_relaxed) ? 1 : 0,
                            (g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed) || g_mfg.qc.yieldedToRealReflex.load(std::memory_order_relaxed)) ? 1 : 0,
                            (unsigned long long)g_mfg.qc.inputTickCount.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.v2InputTickCount.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.reflexSleepCount.load(std::memory_order_relaxed),
                            g_mfg.qc.getLiveReflexSimMs(),
                            g_mfg.qc.getLiveReflexOffsetMs(),
                            g_mfg.qc.liveBacklogMs.load(std::memory_order_relaxed),
                            g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
                            g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed),
                            g_mfg.qc.livePxyTargetMs.load(std::memory_order_relaxed),
                            g_mfg.qc.liveInFlight.load(std::memory_order_relaxed),
                            g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.queueCapWaitCount.load(std::memory_order_relaxed),
                            dtR2G0Ms,
                            g_mfg.lastRealGapG2RMs,
                            call0Ms,
                            g_mfg.lastRealCallMs);
                    } else {
                        g_mfg.log("[RDNA-MLFG] MFG LIVE %s: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB)\n",
                            liveTag, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                            g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), subDtMs,
                            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                            g_mfg.liveGpuUtilPct.load(),
                            g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                            g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed));
                    }
                }
            }

            return hr;
        }
        if (bb0) bb0->Release();
    }

    // CASE 2 (edi = 1): Real Frame R_n arriving after AMD's *outDelay1 sleep (ZERO Presenter sleep here,
    // or Deferred Case-2 3x..6x burst execution right after AMD signaled CompositionFence CPU & ReplacementBufferFence!).
    g_mfg.haveRealTarget = false;
    bool didDeferredBurst = false;
    int64_t deferredC2EnterQpc = 0;
    int64_t deferredEffD1Ticks = 0;
    if (!directMode && !ent.isGenerated && g_mfg.deferredBurst.active && g_mfg.presentQueue && sc4) {
        const auto db = g_mfg.deferredBurst;
        g_mfg.deferredBurst.active = false;
        g_mfg.deferredBurst.al2Ext = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;
        const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
        {
            LARGE_INTEGER c2Enter{};
            QueryPerformanceCounter(&c2Enter);
            deferredC2EnterQpc = c2Enter.QuadPart;
            deferredEffD1Ticks = db.effD1;
            const int64_t rawDelta = c2Enter.QuadPart - db.tG0Qpc;
            g_mfg.lastDeferredC2DeltaMs = (rawDelta >= 0 && qpcMs > 0.0) ? ((double)rawDelta / qpcMs) : 0.0;
            // Only feed healthy in-phase CompositionFence_R deltas (<= 60% of d1T) into deferredAmdDeltaTicks
            // so a 1-frame phase inversion or stall never collapses *outDelay0 to stepT!
            const int64_t maxHealthyDelta = (db.effD1 * 6LL) / 10LL;
            if (rawDelta >= 0 && rawDelta <= maxHealthyDelta) {
                const int64_t prevD = g_mfg.deferredAmdDeltaTicks.load(std::memory_order_relaxed);
                const int64_t nextD = (prevD <= 0) ? rawDelta : ((prevD * 6LL + rawDelta * 4LL) / 10LL);
                g_mfg.deferredAmdDeltaTicks.store(nextD, std::memory_order_release);
            }
        }
        const int numFollowup = db.isAdaptive ? std::clamp((int)db.totalFrames - 1, 1, 5) : (db.extraCnt + 1);
        const int midCnt      = numFollowup - 1; // 0..4 middle frames presented before CASE 2's final origPresent
        const bool finalIsReal = !db.isAdaptive || db.lastIsReal;
        const bool needExtraForC2 = (midCnt > 0) || !finalIsReal;
        const bool canRun = !g_mfg.scShuttingDown.load(std::memory_order_acquire) &&
                            !g_mfg.scResizing.load(std::memory_order_acquire) &&
                            (!needExtraForC2 || (db.ringSlot >= 0 && db.ringSlot < RING_SLOTS &&
                                                 g_mfg.extraRing[db.ringSlot][0] != nullptr));
        UINT idxR = sc4->GetCurrentBackBufferIndex();
        ID3D12Resource* bbR = nullptr;
        if (canRun && SUCCEEDED(sc4->GetBuffer(idxR, IID_PPV_ARGS(&bbR))) && bbR &&
            ensurePresentCmd(bbR) && (!finalIsReal || midCnt == 0 || ensureDeferredRealSaveTex(bbR)))
        {
            didDeferredBurst = true;
            UINT useSubFl = db.subFlags;
            const bool canTearRealD = g_mfg.realScCanTear.load(std::memory_order_acquire);
            const bool isFseRealD   = g_mfg.realScIsFullscreen.load(std::memory_order_acquire);
            auto presentDeferredSub = [&](UINT& fl) -> HRESULT {
                const bool added = (fl & DXGI_PRESENT_ALLOW_TEARING) && db.baseSubFlags == 0;
                HRESULT h = callOrig(0, fl);
                if (h == DXGI_ERROR_INVALID_CALL && added) {
                    g_mfg.tearingOverrideBlocked.store(true, std::memory_order_release);
                    g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
                    fl = 0;
                    h = callOrig(0, 0);
                } else if (added && SUCCEEDED(h)) {
                    g_mfg.tearingRetryCount.store(0, std::memory_order_relaxed);
                    g_mfg.tearingRetryCooldown.store(0, std::memory_order_relaxed);
                }
                return h;
            };
            HRESULT hrSub = S_OK;
            auto canContinueSub = [&]() -> bool {
                return SUCCEEDED(hrSub) &&
                       !g_mfg.scShuttingDown.load(std::memory_order_acquire) &&
                       !g_mfg.scResizing.load(std::memory_order_acquire);
            };

            double origMidMaxMs = 0.0, origLMs = 0.0;
            UINT64 g1PaceFv = 0;
            int64_t g1SigQpc = 0;
            int64_t effAnchorQpc  = db.tG0Qpc;
            int64_t effSubTicks   = db.subTicks;
            double  effSubDtMs    = db.subDtMs;
            int64_t leadBiasTicks = 0;
            const int64_t rHardLimitQpc = db.tG0Qpc + db.effD1;
            const int64_t gExitMargin   = (int64_t)(0.45 * qpcMs);
            const int64_t gExitLimitQpc = db.tG0Qpc + std::max<int64_t>(0, db.effD1 - gExitMargin);

            // Step 1: When midCnt > 0, save R_n (if needed for final frame) & blit G1 onto bbR;
            //         when midCnt == 0 (Adaptive K=2), blit final frame (or keep R_n) directly onto bbR!
            if (midCnt > 0) {
                if (finalIsReal) {
                    submitSaveRealAndBlitFirstGAsync(bbR, g_mfg.deferredRealSaveTex, g_mfg.extraRing[db.ringSlot][0], needOverlay, true);
                } else {
                    submitSubFrameBlitAsync(bbR, g_mfg.extraRing[db.ringSlot][0], D3D12_RESOURCE_STATE_COMMON, needOverlay, true);
                }
                if (g_mfg.pacingDiagEnabled && g_mfg.diagPixPhase == 2) {
                    if (diagCaptureCenterPatch(bbR, 2)) {
                        g_mfg.diagPixHaveG1 = true;
                    }
                }
                bbR->Release();
                bbR = nullptr;
            }

            // Step 2: Pace and present middle sub-frames G1..G_{midCnt} at exact intervals anchored to G0 GPU completion!
            for (int e = 0; e < midCnt; ++e) {
                if (!canContinueSub() || !g_mfg.extraRing[db.ringSlot][e]) break;
                if (e > 0) {
                    UINT idxE = sc4->GetCurrentBackBufferIndex();
                    ID3D12Resource* bbE = nullptr;
                    if (FAILED(sc4->GetBuffer(idxE, IID_PPV_ARGS(&bbE))) || !bbE) break;
                    submitSubFrameBlitAsync(bbE, g_mfg.extraRing[db.ringSlot][e], D3D12_RESOURCE_STATE_COMMON, needOverlay, true);
                    bbE->Release();
                }

                if (e == 0 && db.g0PaceFv > 0 && g_mfg.paceFence && g_mfg.paceFenceG0Evt && gExitLimitQpc > 0) {
                    const int64_t minTailTicks = (int64_t)((0.85 * (double)midCnt + 0.55) * qpcMs);
                    const int64_t maxAnchorQpc = std::max(db.tG0Qpc + db.subTicks, gExitLimitQpc - minTailTicks);
                    const int64_t clampedAnchorLimit = std::min(maxAnchorQpc, gExitLimitQpc);
                    const bool g0AlreadyDoneOnEntry = (g_mfg.paceFence->GetCompletedValue() >= db.g0PaceFv);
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
                            if (SUCCEEDED(g_mfg.paceFence->SetEventOnCompletion(db.g0PaceFv, g_mfg.paceFenceG0Evt))) {
                                if (g_mfg.paceFence->GetCompletedValue() >= db.g0PaceFv) {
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
                                    if (g_mfg.paceFence->GetCompletedValue() >= db.g0PaceFv) {
                                        QueryPerformanceCounter(&nq);
                                        g0DoneQpc = nq.QuadPart;
                                    }
                                }
                            }
                        }
                        if (g0DoneQpc == 0 && g_mfg.paceFence->GetCompletedValue() >= db.g0PaceFv) {
                            QueryPerformanceCounter(&nq);
                            g0DoneQpc = nq.QuadPart;
                        }
                        if (g0DoneQpc == 0) g0TimedOut = true;
                    }

                    const double measMs = (g0DoneQpc > db.g0SigQpc)
                        ? (double(g0DoneQpc - db.g0SigQpc) / qpcMs)
                        : (std::max(db.subDtMs, double(clampedAnchorLimit - db.g0SigQpc) / qpcMs) + 0.5);
                    if (measMs >= 0.0 && measMs < 40.0) {
                        float prev = g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
                        float alpha = (prev <= 0.01f) ? 1.0f : ((measMs > prev) ? 0.30f : 0.20f);
                        g_mfg.emaG0GpuLagMs.store(prev * (1.0f - alpha) + (float)measMs * alpha, std::memory_order_relaxed);
                    }

                    const double g1BaseMs = (double)g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
                    const double refLagMs = (db.mult >= 4 && g1BaseMs > 0.05) ? std::clamp(g1BaseMs, 0.25, 1.20) : 0.70;
                    const double reanchorThreshMs = refLagMs + 0.50;
                    const bool lateC2Entry = (deferredC2EnterQpc > db.tG0Qpc + db.subTicks);
                    if (lateC2Entry) {
                        // T2-FIRST protection: CompositionFence_R arrived late so G1's original target is in the past.
                        // Present G1 (e=0) immediately at nowAnchor (after G0 GPU completion) and evenly redistribute
                        // the remaining midCnt intervals (G1->G2..R_n) across [nowAnchor, rHardLimitQpc] without
                        // extending R_n's hard deadline (zero pxy inflation, zero extra effSubTicks stall on G1!).
                        LARGE_INTEGER lateNowQ{};
                        QueryPerformanceCounter(&lateNowQ);
                        const int64_t nowAnchor = std::max(deferredC2EnterQpc, lateNowQ.QuadPart);
                        const int64_t remTicks  = std::max<int64_t>(0, rHardLimitQpc - nowAnchor);
                        effSubTicks   = std::min(db.subTicks, remTicks / (int64_t)std::max(1, midCnt));
                        effAnchorQpc  = nowAnchor - effSubTicks;
                        leadBiasTicks = 0;
                        effSubDtMs    = (double)effSubTicks / qpcMs;
                    } else if (!g0TimedOut && !g0AlreadyDoneOnEntry && g0DoneQpc > 0 && measMs > reanchorThreshMs && g0DoneQpc < gExitLimitQpc) {
                        const int64_t rGpuEstQpc = db.tG0Qpc + db.effD1 + (int64_t)(refLagMs * qpcMs);
                        const int64_t remGpuTicks = std::max<int64_t>(0, rGpuEstQpc - g0DoneQpc);
                        const int64_t idealStep = remGpuTicks / (int64_t)(midCnt + 1);
                        const int64_t leadBias  = (int64_t)(std::min(0.45, refLagMs * 0.45) * qpcMs);
                        const int64_t maxStep   = std::max<int64_t>(0, (gExitLimitQpc - g0DoneQpc + leadBias) / (int64_t)midCnt);
                        effAnchorQpc  = g0DoneQpc;
                        leadBiasTicks = leadBias;
                        effSubTicks   = std::min(std::min(idealStep, db.subTicks), maxStep);
                        effSubDtMs    = (double)effSubTicks / qpcMs;
                    } else if (g0TimedOut) {
                        const int64_t remAvail = std::max<int64_t>(0, gExitLimitQpc - clampedAnchorLimit);
                        effAnchorQpc  = clampedAnchorLimit;
                        leadBiasTicks = 0;
                        effSubTicks   = std::min(db.subTicks, remAvail / (int64_t)std::max(1, midCnt));
                        effSubDtMs    = (double)effSubTicks / qpcMs;
                    }
                    int64_t tgtQpc = effAnchorQpc + (int64_t)(e + 1) * effSubTicks - leadBiasTicks;
                    if (tgtQpc > gExitLimitQpc) tgtQpc = gExitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, db.subDtMs));
                } else if (e == 1 && g1PaceFv > 0 && g_mfg.paceFenceG1Evt) {
                    int64_t doneQpc = 0;
                    int64_t tgtQpc = effAnchorQpc + (int64_t)(e + 1) * effSubTicks - leadBiasTicks;
                    if (gExitLimitQpc > 0 && tgtQpc > gExitLimitQpc) tgtQpc = gExitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, db.subDtMs),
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
                    if (gExitLimitQpc > 0 && tgtQpc > gExitLimitQpc) tgtQpc = gExitLimitQpc;
                    hybridWaitUntil(tgtQpc, std::max(effSubDtMs, db.subDtMs));
                }
                if (!canContinueSub()) break;

                if (db.al2Ext) {
                    markAmdAntiLag2ExtraSubFrame(db.al2Ext, (Al2Source)db.al2Src);
                } else if (db.al2IsNonNative && shouldMarkAl2Keepalive(false)) {
                    Al2Source liveSrc = Al2Source::None;
                    bool liveNative = false;
                    void* liveExt = resolveAmdAntiLag2Ext(sc, &liveSrc, false, &liveNative);
                    if (liveExt && shouldMarkAl2Keepalive(liveNative)) markAmdAntiLag2ExtraSubFrame(liveExt, liveSrc);
                }
                if (g_mfg.pacingDiagEnabled) diagRecordPresent(sc, 2 + e, db.mult);
                if (e == 0 && midCnt >= 2 && g_mfg.paceFence && g_mfg.paceFenceG1Evt) {
                    g1PaceFv = ++g_mfg.paceFenceSeq;
                    g_mfg.presentQueue->Signal(g_mfg.paceFence, g1PaceFv);
                    LARGE_INTEGER sq{};
                    QueryPerformanceCounter(&sq);
                    g1SigQpc = sq.QuadPart;
                }
                LARGE_INTEGER sc0{}, sc1{};
                QueryPerformanceCounter(&sc0);
                hrSub = presentDeferredSub(useSubFl);
                QueryPerformanceCounter(&sc1);
                double callMs = 1000.0 * double(sc1.QuadPart - sc0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
                if (e + 1 == midCnt) {
                    g_mfg.lastGenLastPresentQpc = sc0.QuadPart;
                    origLMs = callMs;
                } else if (callMs > origMidMaxMs) {
                    origMidMaxMs = callMs;
                }
            }
            if (midCnt == 0 && db.tG0Qpc > 0) {
                // K=2 deferred burst has no middle sub-frames: G0 is the last synthetic frame before final Present!
                g_mfg.lastGenLastPresentQpc = db.tG0Qpc;
            }

            // Step 3: Blit final frame (saved R_n OR adaptive extraRing[midCnt]) onto final backbuffer, then pace cleanly to tG0 + effD1!
            if (canContinueSub()) {
                ID3D12Resource* finalSrc = finalIsReal
                    ? ((midCnt > 0) ? g_mfg.deferredRealSaveTex : nullptr)
                    : ((db.ringSlot >= 0 && midCnt < MAX_EXTRA_FRAMES) ? g_mfg.extraRing[db.ringSlot][midCnt] : nullptr);
                if (midCnt == 0 && bbR) {
                    if (finalSrc) {
                        submitSubFrameBlitAsync(bbR, finalSrc, D3D12_RESOURCE_STATE_COMMON, needOverlay, true);
                    } else if (needOverlay) {
                        submitSubFrameBlitAsync(bbR, nullptr, D3D12_RESOURCE_STATE_COMMON, true, true);
                    }
                    bbR->Release();
                    bbR = nullptr;
                } else {
                    UINT idxFin = sc4->GetCurrentBackBufferIndex();
                    ID3D12Resource* bbFin = nullptr;
                    if (SUCCEEDED(sc4->GetBuffer(idxFin, IID_PPV_ARGS(&bbFin))) && bbFin) {
                        if (finalSrc) {
                            submitSubFrameBlitAsync(bbFin, finalSrc, D3D12_RESOURCE_STATE_COMMON, needOverlay, true);
                        } else if (needOverlay) {
                            submitSubFrameBlitAsync(bbFin, nullptr, D3D12_RESOURCE_STATE_COMMON, true, true);
                        }
                        if (g_mfg.pacingDiagEnabled && fgActive) {
                            g_mfg.diagPixCounter++;
                            if (g_mfg.diagPixPhase == 2) {
                                if (diagCaptureCenterPatch(bbFin, 3)) g_mfg.diagPixPhase = 3;
                                else g_mfg.diagPixPhase = 0;
                            } else if (g_mfg.diagPixPhase == 0 && g_mfg.diagPixCounter >= g_mfg.diagPixNextBurst) {
                                g_mfg.diagPixNextBurst = g_mfg.diagPixCounter + 120ULL;
                                if (diagCaptureCenterPatch(bbFin, 0)) {
                                    g_mfg.diagPixPhase = 1;
                                    g_mfg.diagPixHaveG1 = false;
                                    g_mfg.diagPixHaveRaw = false;
                                    g_mfg.diagPixMult = db.mult;
                                }
                            }
                        }
                        bbFin->Release();
                    }
                }
                int64_t rTgtQpc = effAnchorQpc + (int64_t)numFollowup * effSubTicks - leadBiasTicks;
                if (rTgtQpc > rHardLimitQpc) rTgtQpc = rHardLimitQpc;
                hybridWaitUntil(rTgtQpc, std::max(effSubDtMs, db.subDtMs));
            }

            g_mfg.lastGenDtR2G0Ms  = db.dtR2G0Ms;
            g_mfg.lastGenRemMs     = db.amdRemMs;
            g_mfg.lastGenBaseMs    = db.amdBaseMs;
            g_mfg.lastGenSubDtMs   = db.subDtMs;
            g_mfg.lastGenAmdStepMs = db.amdStepMs;
            g_mfg.lastGenMult      = db.mult;
            if (g_mfg.phaseFixVerifyBursts > 0)      --g_mfg.phaseFixVerifyBursts;
            if (g_mfg.phaseInvertSuppressBursts > 0) --g_mfg.phaseInvertSuppressBursts;

            if (db.doDiag && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG-DIAG GEN %dx: fifo=%zu bb0=%u dtR2G0=%.2fms base=%.2fms rem=%.2fms subDt=%.2fms callMs=(%.2f,%.2f,%.2f)\n",
                    db.mult, db.fifoLeft, db.idx0, db.dtR2G0Ms, db.amdBaseMs, db.amdRemMs, db.subDtMs, db.call0Ms, origMidMaxMs, origLMs);
            }

            uint64_t burst = g_mfg.totalMfgBursts.fetch_add(1, std::memory_order_relaxed) + 1;
            if (burst == 1 || burst == 10 || (burst % 300) == 0) {
                if (g_mfg.log) {
                    char liveTag[48];
                    if (db.isAdaptive) {
                        snprintf(liveTag, sizeof(liveTag), "ADAPT %.2fx(K=%d tgt=%.0f)",
                            db.ratioAtDisp, (int)db.totalFrames, g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed));
                    } else {
                        snprintf(liveTag, sizeof(liveTag), "%dx", db.mult);
                    }
                    const int qcPathNow = g_mfg.qc.activePath.load(std::memory_order_relaxed);
                    if (g_mfg.qc.hookInstalled.load(std::memory_order_relaxed) ||
                        qcPathNow != QC_PATH_NONE ||
                        g_mfg.qc.mode.load(std::memory_order_relaxed) != QC_MODE_OFF)
                    {
                        g_mfg.log("[RDNA-MLFG] MFG LIVE %s: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB, qc=%s[path=%s act=%d yld=%d tk=%llu/%llu rflx=%llu T=%.1fms off=%.1fms bl=%.1fms slp=%.1fms pxy=%.1fms tgt=%.1fms inF=%d g0L=%.1fms cw=%llu r2g=%.1fms g2r=%.1fms c0=%.1fms cR=%.1fms])\n",
                            liveTag, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                            g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), db.subDtMs,
                            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                            g_mfg.liveGpuUtilPct.load(),
                            g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                            g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed),
                            queueCutModeName(g_mfg.qc.mode.load(std::memory_order_relaxed)),
                            queueCutPathName(qcPathNow),
                            g_mfg.qc.liveActive.load(std::memory_order_relaxed) ? 1 : 0,
                            (g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed) || g_mfg.qc.yieldedToRealReflex.load(std::memory_order_relaxed)) ? 1 : 0,
                            (unsigned long long)g_mfg.qc.inputTickCount.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.v2InputTickCount.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.reflexSleepCount.load(std::memory_order_relaxed),
                            g_mfg.qc.getLiveReflexSimMs(),
                            g_mfg.qc.getLiveReflexOffsetMs(),
                            g_mfg.qc.liveBacklogMs.load(std::memory_order_relaxed),
                            g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
                            g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed),
                            g_mfg.qc.livePxyTargetMs.load(std::memory_order_relaxed),
                            g_mfg.qc.liveInFlight.load(std::memory_order_relaxed),
                            g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed),
                            (unsigned long long)g_mfg.qc.queueCapWaitCount.load(std::memory_order_relaxed),
                            db.dtR2G0Ms,
                            g_mfg.lastRealGapG2RMs,
                            db.call0Ms,
                            g_mfg.lastRealCallMs);
                    } else {
                        g_mfg.log("[RDNA-MLFG] MFG LIVE %s: burst#%llu | realPresents=%llu | Base=%.1f FPS -> Out=%.1f FPS (subDt=%.2f ms, mlfgGpu=%.2f ms, gpu=%.0f%%, VRAM=%u/%u MB)\n",
                            liveTag, (unsigned long long)burst, (unsigned long long)g_mfg.totalRealPresents.load(),
                            g_mfg.liveBaseFps.load(), g_mfg.liveOutFps.load(), db.subDtMs,
                            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                            g_mfg.liveGpuUtilPct.load(),
                            g_mfg.tele.liveVramUsedMB.load(std::memory_order_relaxed),
                            g_mfg.tele.liveVramBudgetMB.load(std::memory_order_relaxed));
                    }
                }
            }
            (void)canTearRealD; (void)isFseRealD;
        }
        if (bbR) bbR->Release();
    } else if (g_mfg.deferredBurst.active) {
        g_mfg.deferredBurst.active = false;
        g_mfg.deferredBurst.al2Ext = nullptr;
        g_mfg.deferredBurst.al2IsNonNative = false;
    }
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
            const int curDirectMult = g_mfg.multiplier.load(std::memory_order_relaxed);
            const float dG0Lag = g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
            const float dG1Lag = g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
            const float dRefLag = (curDirectMult >= 4 && dG1Lag > 0.05f) ? std::clamp(dG1Lag, 0.25f, 1.00f) : 0.65f;
            const float dG0Excess = std::max(0.0f, dG0Lag - dRefLag);
            g_mfg.qc.onRealFrameSubmitted(
                g_mfg.directGameQueue ? g_mfg.directGameQueue : g_mfg.presentQueue,
                g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
                g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed),
                g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed),
                fgActive, curDirectMult,
                g_mfg.curAllowAsync.load(std::memory_order_relaxed),
                g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
                0, 0.0f, dG0Excess, true);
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

    // Draw overlay if open (Home menu / F8 badge / toast) — non-blocking!
    if (!didDeferredBurst && (needOverlay || g_mfg.pacingDiagEnabled) && g_mfg.presentQueue && sc4) {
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
            bool al2Native = false;
            void* al2Ext = resolveAmdAntiLag2Ext(sc, &al2Src, true, &al2Native);
            if (al2Ext && shouldMarkAl2Keepalive(al2Native, al2Src) && al2Src != Al2Source::RealScPrivData) {
                markAmdAntiLag2InterpolatedG0(al2Ext, al2Src);
            }
        } else if (sc != g_mfg.al2NegCachedSc || !g_mfg.qc.hookInstalled.load(std::memory_order_relaxed)) {
            resolveAmdAntiLag2Ext(sc, nullptr, !g_mfg.qc.hookInstalled.load(std::memory_order_relaxed));
        }
    } else if (!fgActive && !ent.isGenerated) {
        // Early/menu AL2 detection (rate-limited by al2NegCachedSc 1000ms cache when absent, 500ms when present)
        // so [Home] HUD & QueueCut immediately know whether Anti-Lag 2 is active even before FG starts!
        static uint64_t sLastIdleAl2ProbeTick = 0;
        const uint64_t tIdle = GetTickCount64();
        if (tIdle - sLastIdleAl2ProbeTick >= 500ULL) {
            sLastIdleAl2ProbeTick = tIdle;
            resolveAmdAntiLag2Ext(sc, nullptr, !g_mfg.qc.hookInstalled.load(std::memory_order_relaxed));
        }
    }

    LARGE_INTEGER r0{}, r1{};
    QueryPerformanceCounter(&r0);
    if (didDeferredBurst && deferredC2EnterQpc > 0) {
        const int64_t c2Dur = std::clamp<int64_t>(r0.QuadPart - deferredC2EnterQpc, 0LL, std::max<int64_t>(0, deferredEffD1Ticks));
        g_mfg.deferredLastC2DurTicks.store(c2Dur, std::memory_order_release);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            g_mfg.lastDeferredC2DurMs = 1000.0 * double(c2Dur) / double(g_mfg.qpcFreq.QuadPart);
        }
    }
    const int64_t prevRealQpcFor2x = g_mfg.lastRealFramePresentQpc.load(std::memory_order_acquire);
    if (!ent.isGenerated) {
        g_mfg.lastRealFramePresentQpc.store(r0.QuadPart, std::memory_order_release);
        g_mfg.lastRealWasDeferred = didDeferredBurst;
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
    if (!ent.isGenerated && g_mfg.qpcFreq.QuadPart > 0) {
        g_mfg.lastRealCallMs = 1000.0 * double(r1.QuadPart - r0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
    }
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
        // Zero-lag Deferred Case-2 (*outDelay0 = 0, *outDelay1 = 0) still shares the same
        // inverted-phase signature (c2D >= 0.68*rem, small dtR2G0, gapG2R < 0.90ms) if AMD's Presenter
        // ever skips a G0 on a reset/loading cut. However, a transient 1-4 burst GPU CompositionFence_R
        // delay (lateC2Entry) produces the exact same single-burst signature while in-phase!
        //   - Require 6 consecutive bursts on Deferred Case-2 before flipping (legacy Case-1 keeps 2).
        //   - Inside the post-flip verify window (8 bursts), require only 2 consecutive inverted bursts
        //     to detect a false-positive flip, perform a 1x parity ROLLBACK flip to restore in-phase
        //     parity immediately (instead of locking inverted for 120 bursts!), and THEN engage a
        //     150-burst cooldown to prevent oscillation.
        const bool invertedSig = didDeferredBurst
            ? ((g_mfg.lastGenMult >= 3) && (refStepMs >= 1.8) &&
               (g_mfg.lastGenRemMs >= 5.0) && (g_mfg.lastGenBaseMs >= 8.0) &&
               (g_mfg.lastDeferredC2DeltaMs >= g_mfg.lastGenRemMs * 0.68) &&
               (effDtR2G0Ms < g_mfg.lastGenRemMs * 0.45) &&
               (gapLastToRealMs < 0.90))
            : ((g_mfg.lastGenMult >= 3) && (refStepMs >= 1.8) &&
               (g_mfg.lastGenRemMs >= 5.0) && (g_mfg.lastGenBaseMs >= 8.0) &&
               (effDtR2G0Ms >= g_mfg.lastGenRemMs * 0.72) &&
               (gapLastToRealMs < 0.90));
        if (invertedSig) {
            g_mfg.phaseHealthyStreak = 0;
            if (g_mfg.phaseInvertSuppressBursts > 0) {
                g_mfg.phaseInvertStreak = 0;
            } else {
                const bool inVerify = (g_mfg.phaseFixVerifyBursts > 0 || g_mfg.phaseFixEmptyFollowup);
                const int needStreak = inVerify ? 2 : (didDeferredBurst ? 6 : 2);
                if (++g_mfg.phaseInvertStreak >= needStreak) {
                    g_mfg.phaseInvertStreak = 0;
                    if (inVerify) {
                        const bool needParityFlip = !g_mfg.phaseFixEmptyFollowup;
                        g_mfg.phaseInvertSuppressBursts = 150;
                        g_mfg.phaseFixVerifyBursts = 0;
                        g_mfg.phaseFixEmptyFollowup = false;
                        if (needParityFlip) {
                            g_mfg.phaseSkipNextGen = true;
                            g_mfg.phaseSkipIsRollback = true;
                        }
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] MFG: Rolled back false-positive inverted-phase flip + cooldown (def=%d rb=%d c2D=%.1fms dtR2G0=%.1fms vrrWait=%.1fms rem=%.1fms gapG2R=%.2fms)\n",
                                didDeferredBurst ? 1 : 0, needParityFlip ? 1 : 0, g_mfg.lastDeferredC2DeltaMs, g_mfg.lastGenDtR2G0Ms, (double)vrrWaitNow, g_mfg.lastGenRemMs, gapLastToRealMs);
                        }
                    } else {
                        g_mfg.phaseSkipNextGen = true;
                        g_mfg.phaseSkipIsRollback = false;
                        g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
                        if (!didDeferredBurst) {
                            g_mfg.requestPacerReset.store(2, std::memory_order_release);
                        }
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] MFG: Detected inverted G0/R phase (def=%d c2D=%.1fms dtR2G0=%.1fms rem=%.1fms gapG2R=%.2fms) -> self-healing in 1 frame!\n",
                                didDeferredBurst ? 1 : 0, g_mfg.lastDeferredC2DeltaMs, g_mfg.lastGenDtR2G0Ms, g_mfg.lastGenRemMs, gapLastToRealMs);
                        }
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
    if (directMode && !ent.isGenerated && SUCCEEDED(hr) && !(flags & DXGI_PRESENT_TEST)) {
        g_mfg.qc.onPostDirectPresent(g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed));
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
    const UINT targetBufs = getTargetRealSwapChainBuffers(bufCount);
    UINT adjBufCount = (allowBufBump && bufCount > 0 && bufCount < targetBufs) ? targetBufs : bufCount;
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire) && g_mfg.directAddedWaitableFlag) {
        flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    }
    g_mfg.scResizing.store(true, std::memory_order_seq_cst);
    g_mfg.swapChainResizeEpoch.fetch_add(1, std::memory_order_acq_rel);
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
               bufCount > 0 && bufCount < getTargetRealSwapChainBuffers(bufCount)) {
        const UINT targetBufs1 = getTargetRealSwapChainBuffers(bufCount);
        adjBufCount = targetBufs1;
        if (nodeMask && presentQueues) {
            for (UINT i = 0; i < targetBufs1; i++) {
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
    g_mfg.swapChainResizeEpoch.fetch_add(1, std::memory_order_acq_rel);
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
    if ((IDXGISwapChain*)sc == (IDXGISwapChain*)g_mfg.realSC && g_mfg.realBufCountCfg != 1) {
        UINT actualCnt = g_mfg.actualRealBufCount.load(std::memory_order_acquire);
        UINT targetCap = getTargetRealSwapChainBuffers(0);
        UINT targetLat = (actualCnt > 0 && actualCnt < targetCap) ? actualCnt : targetCap;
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
            if (vt[8]  != (void*)hook_ProxyPresent)  g_mfg.origProxyPresent  = (decltype(g_mfg.origProxyPresent))vt[8];
            if (vt[22] != (void*)hook_ProxyPresent1) g_mfg.origProxyPresent1 = (decltype(g_mfg.origProxyPresent1))vt[22];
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
    g_mfg.deferredBurst.active = false;
    g_mfg.deferredBurst.al2Ext = nullptr;
    g_mfg.deferredBurst.al2IsNonNative = false;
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
        if ((sd1.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) && g_mfg.realBufCountCfg != 1) {
            UINT targetCap = getTargetRealSwapChainBuffers(0);
            UINT targetLat = (sd1.BufferCount > 0 && sd1.BufferCount < targetCap)
                ? sd1.BufferCount : targetCap;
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
            if (vt[8]  != (void*)hook_RealPresent)        g_mfg.origPresent        = (decltype(g_mfg.origPresent))vt[8];
            if (vt[13] != (void*)hook_RealResizeBuffers)  g_mfg.origResizeBuffers  = (decltype(g_mfg.origResizeBuffers))vt[13];
            if (vt[22] != (void*)hook_RealPresent1)       g_mfg.origPresent1       = (decltype(g_mfg.origPresent1))vt[22];
            if (vt[31] != (void*)hook_RealSetMaxLatency)  g_mfg.origSetMaxLatency  = (decltype(g_mfg.origSetMaxLatency))vt[31];
            if (vt[39] != (void*)hook_RealResizeBuffers1) g_mfg.origResizeBuffers1 = (decltype(g_mfg.origResizeBuffers1))vt[39];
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

