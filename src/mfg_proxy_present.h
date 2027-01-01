// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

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
    const double reflexSleepSincePrevMs = g_mfg.qc.consumeLastReflexSleepMs();
    const double rawGameEngineMs = (prevProxyExitQpc > 0)
        ? (double(enterProxyQpc.QuadPart - prevProxyExitQpc) / qpcMs) : 0.0;
    const double gameEngineMs = std::max(0.0, rawGameEngineMs - reflexSleepSincePrevMs);

    const uint64_t nowTick = GetTickCount64();
    syncOptiScalerLowLatencyAndCheckAl2Off();
    g_mfg.qc.probeReflexHooks();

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
    const bool al2Now = g_mfg.qc.isAnyExternalHardwareLlActive();
    bool uiChanged = optiHosted ? false : g_mfg.overlay.pollInput(g_mfg.gameHwnd, cfg, monHz, &toggleBench, teleOn, &collectLog, curArchGen, curLiveI8, curLiveSc, false, al2Now);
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
            (cfg.dfgTargetFps != prevCfg.dfgTargetFps) ||
            (cfg.dfgAdaptive != prevCfg.dfgAdaptive);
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
        if (cfg.llMode != prevCfg.llMode) {
            g_mfg.qc.setMode(cfg.llMode);
        }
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
        diag.llMode             = g_mfg.qc.mode.load(std::memory_order_relaxed);
        diag.llActive           = g_mfg.qc.liveActive.load(std::memory_order_relaxed);
        diag.llYieldedNative    = g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed);
        diag.llPath             = g_mfg.qc.activePath.load(std::memory_order_relaxed);
        diag.llRenderLatMs      = g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed);
        diag.llSleepMs          = g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed);
        diag.llSafetyMarginMs   = g_mfg.qc.liveSafetyMarginMs.load(std::memory_order_relaxed);
        diag.llInputTicks       = g_mfg.qc.inputTickCount.load(std::memory_order_relaxed);
        diag.llStarves          = g_mfg.qc.starveCount.load(std::memory_order_relaxed);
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
        const float snapAdaptR = (cfg.selectedMode == MODE_DFG && cfg.dfgAdaptive)
            ? g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed) : 0.0f;
        g_mfg.tele.triggerCollectLogSnapshot(
            cfg.selectedMode, curMult, fgOn,
            cfg.vrrMode, effHz, cfg.vrrManualHz, cfg.dfgAuto, cfg.dfgTargetFps, diag,
            snapAdaptR, cfg.dfgAdaptive);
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
    const bool adaptModeOn = fgOn && (cfg.selectedMode == MODE_DFG) && cfg.dfgAdaptive &&
                             !g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed) &&
                             (dfgGoalOutFps >= 30.0);
    g_mfg.adaptiveActive.store(adaptModeOn ? 1 : 0, std::memory_order_release);
    g_mfg.adaptiveGoalOutFps.store(adaptModeOn ? dfgGoalOutFps : 0.0, std::memory_order_relaxed);
    if (!adaptModeOn) {
        g_mfg.liveAdaptiveRatio.store(0.0f, std::memory_order_relaxed);
        g_mfg.liveAdaptivePhase.store(-1.0f, std::memory_order_relaxed);
    }

    // 4. Track BOTH CPU render time AND real hardware GPU 3D/Compute busy ratio (D3DKMT) for Dynamic MFG!
    pollGpuUtil(enterProxyQpc.QuadPart);
    if (gameEngineMs > 0.1 && gameEngineMs < 100.0) {
        const float prevEng = g_mfg.emaGameEngineMs.load(std::memory_order_relaxed);
        const float nextEng = (prevEng <= 0.05f) ? (float)gameEngineMs : (prevEng * 0.80f + (float)gameEngineMs * 0.20f);
        g_mfg.emaGameEngineMs.store(nextEng, std::memory_order_relaxed);
    }
    if (g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed)) {
        const double gpuNowP = g_mfg.emaGpuUtil.load(std::memory_order_relaxed);
        if (gpuNowP > 0.10) {
            const float qcSlpP  = g_mfg.qc.getShiftedPresentEmaMs();
            const float emaPxyP = g_mfg.emaOrigProxyMs.load(std::memory_order_relaxed) + qcSlpP;
            const float r2gExP  = g_mfg.emaAdaptR2gExcessMs.load(std::memory_order_relaxed);
            double peakG = g_mfg.adaptPeakBusyGpu.load(std::memory_order_relaxed);
            const bool twoThreadSlpActive = g_mfg.qc.isTwoThreadReflexActive() && (g_mfg.qc.getRawSleepEmaMs() >= 1.0f);
            if (gpuNowP >= peakG) {
                const double obsUp = std::clamp(gpuNowP, 0.85, 0.99);
                peakG = std::clamp(peakG * 0.75 + obsUp * 0.25, 0.85, 0.99);
                g_mfg.adaptPeakBusyGpu.store(peakG, std::memory_order_relaxed);
            } else if (gpuNowP >= 0.82 && g_mfg.emaVrrWaitMs < 0.5 &&
                       (r2gExP > 0.8f || (emaPxyP < 6.0f && !twoThreadSlpActive))) {
                // Calibrate downward ONLY when neither Presenter nor 2-thread Reflex is throttling!
                const double obsDn = std::clamp(gpuNowP, 0.85, 0.99);
                peakG = std::clamp(peakG * 0.92 + obsDn * 0.08, 0.85, 0.99);
                g_mfg.adaptPeakBusyGpu.store(peakG, std::memory_order_relaxed);
            }
        }
    }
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
    if (cfg.selectedMode == MODE_DFG && !cfg.dfgAdaptive && fgOn && dfgGoalOutFps >= 40.0 &&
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

    // 6. Phase-Locked VRR / DFG / Base-FPS Limiter:
    //    - When Pre-Input Reflex/PCL QueueCut is live, delegate capPeriodMs directly into NvAPI_D3D_Sleep /
    //      slReflexSleep / SIMULATION_START so native VRR/TargetBaseFps limiting adds ZERO Present-side input lag!
    //    - Otherwise (non-Reflex titles, Native AL2, or QueueCut=Off), fall back seamlessly to Present-side pacing.
    //    - In Fractional Adaptive mode, ONLY cap base FPS at 1.0x targetOutFps (never artificially crush base FPS down
    //      to targetOutFps / mult, so base stays uncapped and NoExcuse-QC stays 100% active!).
    const int  baseCapFps  = g_mfg.targetBaseFps.load(std::memory_order_relaxed);
    const bool haveVrrCap  = fgOn && targetOutFps >= 30.0 && (cfg.selectedMode == MODE_DFG || curMult >= 2);
    const bool haveBaseCap = (baseCapFps >= 15);
    const bool capActive   = (haveVrrCap || haveBaseCap) && g_mfg.qpcFreq.QuadPart > 0;
    double capPeriodMs = 0.0;
    double vrrWaitMs = 0.0;
    bool preInputCapOwns = false;
    if (capActive) {
        double minBaseDtMs = 0.0;
        if (haveVrrCap) {
            minBaseDtMs = adaptModeOn
                ? (1000.0 / targetOutFps)
                : ((1000.0 * (double)curMult) / targetOutFps);
        }
        if (haveBaseCap) {
            minBaseDtMs = std::max(minBaseDtMs, 1000.0 / (double)baseCapFps);
        }
        capPeriodMs = minBaseDtMs;
        g_mfg.qc.setNativeLimiterCapMs(minBaseDtMs, adaptModeOn ? 100 : curMult);
        preInputCapOwns = g_mfg.qc.isPreInputNativeCapActive();
        if (!preInputCapOwns) {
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
    } else {
        g_mfg.qc.setNativeLimiterCapMs(0.0, adaptModeOn ? 100 : curMult);
        g_mfg.vrrNextProxyQpc = 0;
    }
    const double effVrrWaitForDfg = preInputCapOwns ? (double)g_mfg.qc.getLivePreInputCapWaitMs() : vrrWaitMs;
    g_mfg.emaVrrWaitMs = g_mfg.emaVrrWaitMs * 0.80 + effVrrWaitForDfg * 0.20;
    // Keep atomicVrrWaitMs == 0 when pre-input Reflex owns the cap so NoExcuse-QC stays armed!
    g_mfg.atomicVrrWaitMs.store(
        preInputCapOwns ? 0.0f : (float)std::max(g_mfg.emaVrrWaitMs, vrrWaitMs),
        std::memory_order_relaxed);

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
            const bool seeded = g_mfg.emaGameBaseDtSeeded.load(std::memory_order_relaxed);
            if (!seeded) {
                g_mfg.emaGameBaseDtMs.store(dtMs, std::memory_order_relaxed);
                g_mfg.dispEmaBaseDtMs = dtMs;
                g_mfg.emaGameBaseDtSeeded.store(true, std::memory_order_release);
            } else {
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
        }
        // Always update overlay telemetry (even during stalls up to 1000 ms, and down to 0.25 ms matching outDtMs!) so overlay NEVER lies!
        if (dtMs > 0.25 && dtMs < 1000.0) {
            double dispAlpha = (dtMs > 45.0) ? 0.30 : 0.15;
            g_mfg.dispEmaBaseDtMs = g_mfg.dispEmaBaseDtMs * (1.0 - dispAlpha) + dtMs * dispAlpha;
            g_mfg.prevGameDtMs = dtMs;

            const bool fgCfgOn = g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire);
            const float adaptR = adaptModeOn ? std::clamp(g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed), 1.0f, 6.0f) : 0.0f;
            const float mShow  = fgCfgOn ? ((adaptR >= 1.0f) ? adaptR : (float)curMult) : 1.0f;
            float baseFps = (float)(1000.0 / g_mfg.dispEmaBaseDtMs);
            g_mfg.liveBaseMs.store((float)g_mfg.dispEmaBaseDtMs, std::memory_order_relaxed);
            g_mfg.liveBaseFps.store(baseFps, std::memory_order_relaxed);
            g_mfg.liveOutFps.store(baseFps * mShow, std::memory_order_relaxed);
            g_mfg.liveOutMs.store((float)(g_mfg.dispEmaBaseDtMs / (double)mShow), std::memory_order_relaxed);

            // Feed comprehensive per-mode session & F7 telemetry (captures BOTH FG=OFF and FG=ON!)
            g_mfg.tele.recordBaseFrame(
                fgOn, cfg.selectedMode, curMult,
                (float)dtMs, (float)rawRenderMs,
                g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
                (float)vrrWaitMs, syncInterval,
                g_mfg.qc.mode.load(std::memory_order_relaxed),
                g_mfg.qc.activePath.load(std::memory_order_relaxed),
                g_mfg.qc.liveActive.load(std::memory_order_relaxed),
                g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
                g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed),
                adaptR);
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
    // Keep QueueCut synchronized with FFX-SC Async=OFF BEFORE origProxyPresent so Native AL2 eMode=1
    // is already restored ahead of burst#1 whenever FG transitions OFF -> ON.
    g_mfg.qc.setPipelineContext(fgOn, g_mfg.curAllowAsync.load(std::memory_order_relaxed), false);
    LARGE_INTEGER p0{}, p1{};
    QueryPerformanceCounter(&p0);
    HRESULT hr = callOrigWith(proxySi, proxyFl);
    QueryPerformanceCounter(&p1);
    g_mfg.lastProxyExitQpc = p1.QuadPart;
    const double origProxyMs = double(p1.QuadPart - p0.QuadPart) / qpcMs;
    if (SUCCEEDED(hr) && !(flags & DXGI_PRESENT_TEST)) {
        g_mfg.qc.maybeInjectAl2EndOfFrameFallback(
            fgOn, dtMs, origProxyMs, g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed));
    }
    g_mfg.lastOrigProxyMs = origProxyMs;
    g_mfg.atomicOrigProxyMs.store((float)origProxyMs, std::memory_order_relaxed);
    {
        const float prevPxy = g_mfg.emaOrigProxyMs.load(std::memory_order_relaxed);
        // Ignore single-frame stall/Delag outliers (>35 ms while steady-state EMA < 20 ms)
        // so a transient 100 ms hitch never poisons Adaptive pacer / ratio for 15+ frames.
        if (origProxyMs <= 35.0 || prevPxy >= 20.0f) {
            const float clampedPxy = (float)std::clamp(origProxyMs, 0.0, 50.0);
            const float pxyAlpha = (clampedPxy > prevPxy) ? 0.18f : 0.15f;
            g_mfg.emaOrigProxyMs.store(prevPxy * (1.0f - pxyAlpha) + clampedPxy * pxyAlpha, std::memory_order_relaxed);
        }
    }
    const uint64_t curDispSeq = g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire);
    const uint64_t prevDispSeq = g_mfg.lastSeenDispatchSeq.exchange(curDispSeq, std::memory_order_acq_rel);
    const bool frameDispatched = (curDispSeq != prevDispSeq);
    // Signal NoExcuse-QC hardware fence AFTER origProxyPresent (skipped automatically when yielded to Native AL2 on FFX-SC Async=OFF).
    if (SUCCEEDED(hr) && !(flags & DXGI_PRESENT_TEST)) {
        // AL2 + K=1 (1.0x-2.0x) automatic stall circuit breaker: if Delag stalls >35ms for 3 consecutive frames
        // while in the K=1 zone, clamp AL2 adaptive floor to 2.0x for this session.
        if (adaptModeOn && g_mfg.qc.gameAl2Enabled.load(std::memory_order_relaxed) &&
            !g_mfg.al2K1CircuitBroken.load(std::memory_order_relaxed)) {
            const float lr = g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed);
            if (lr >= 1.0f && lr < 2.0f) {
                if (origProxyMs > 35.0 && gameEngineMs < 15.0) {
                    if (++g_mfg.al2K1StallStreak >= 3) {
                        g_mfg.al2K1CircuitBroken.store(true, std::memory_order_release);
                        g_mfg.al2K1StallStreak = 0;
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] ADAPTIVE-AL2: Detected Delag stall (>35ms) in 1.0x-2.0x K=1 zone (pxy=%.1fms) -> clamping AL2 adaptive floor to 2.0x for this session\n",
                                origProxyMs);
                        }
                    }
                } else if (origProxyMs < 15.0) {
                    g_mfg.al2K1StallStreak = 0;
                }
            } else {
                g_mfg.al2K1StallStreak = 0;
            }
        }
        const float g0Lag = g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
        const float g1Lag = g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
        const float refLag = (curMult >= 4 && g1Lag > 0.05f) ? std::clamp(g1Lag, 0.25f, 1.00f) : 0.65f;
        const float g0Excess = std::max(0.0f, g0Lag - refLag);
        g_mfg.qc.onRealFrameSubmitted(
            g_mfg.scGameQueue ? g_mfg.scGameQueue : g_mfg.presentQueue,
            g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
            g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed),
            g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed),
            fgOn || frameDispatched, adaptModeOn ? 100 : curMult,
            g_mfg.curAllowAsync.load(std::memory_order_relaxed),
            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
            p0.QuadPart, (float)origProxyMs, g0Excess, false);
    }

    // Stall profiler: log significant stalls (> stallLogThreshMs), and reset AMD's pacer ring only on major pauses (> stallResetThreshMs)
    const double vrrPeriodMs = capActive ? capPeriodMs : 0.0;
    const double stallLogThreshMs   = std::max(65.0,  vrrPeriodMs * 1.45);
    const double stallResetThreshMs = std::max(120.0, vrrPeriodMs * 1.80);
    const bool isVrrDominated = capActive && (vrrWaitMs > 0.0 || preInputCapOwns) && (gameEngineMs < 4.0) && (dtMs <= std::max(stallResetThreshMs, vrrPeriodMs * 1.35));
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
            if (adaptModeOn) {
                g_mfg.log("[RDNA-MLFG] MFG-STALL(ADAPT %.2fx/%.0f): dt=%.1fms | gameMs=%.1fms vrrMs=%.1fms origProxyMs=%.1fms dispMs=%.2fms | pqLag=%llu blitWait=%.1fms\n",
                    g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed), dfgGoalOutFps,
                    dtMs, gameEngineMs, vrrWaitMs, origProxyMs, dispMs, (unsigned long long)pqLag, blitWait);
            } else {
                g_mfg.log("[RDNA-MLFG] MFG-STALL(%dx): dt=%.1fms | gameMs=%.1fms vrrMs=%.1fms origProxyMs=%.1fms dispMs=%.2fms | pqLag=%llu blitWait=%.1fms\n",
                    curMult, dtMs, gameEngineMs, vrrWaitMs, origProxyMs, dispMs, (unsigned long long)pqLag, blitWait);
            }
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
        g_mfg.phaseSkipIsRollback = false;
        g_mfg.phaseInvertStreak = 0;
    }

    // 5. Post-Present QueueCut pacing (runs right before game polls next-frame input!):
    //    - FFX-SC + FG=ON + AL2=ON  -> Native AL2 yielded (0ms; eMode=1 + 0x0C+0x04 preserved)
    //    - FFX-SC + FG=ON + AL2=OFF -> Asymmetric pxy - margin closed-loop shift (inactive when vrrWait >= 0.5ms)
    //    - FG=OFF (AL2=OFF)         -> GPU-fence inFlight<=1 controller
    //    Refresh lastProxyExitQpc AFTER post-Present sleep so next frame's gameEngineMs stays pure CPU work!
    if (SUCCEEDED(hr) && !(flags & DXGI_PRESENT_TEST)) {
        const double adaptSubDtMs = (adaptModeOn && dfgGoalOutFps >= 30.0) ? (1000.0 / dfgGoalOutFps) : 0.0;
        const float  peakGpuPct   = (float)(g_mfg.adaptPeakBusyGpu.load(std::memory_order_relaxed) * 100.0);
        const float  adaptPhase   = adaptModeOn ? g_mfg.liveAdaptivePhase.load(std::memory_order_acquire) : -1.0f;
        const float  adaptRatio   = adaptModeOn ? g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed) : 0.0f;
        const float  r2gExcess    = adaptModeOn ? g_mfg.emaAdaptR2gExcessMs.load(std::memory_order_relaxed) : 0.0f;
        g_mfg.qc.onPostProxyPresent(
            g_mfg.scGameQueue ? g_mfg.scGameQueue : g_mfg.presentQueue,
            fgOn || frameDispatched,
            origProxyMs,
            gameEngineMs,
            dtMs,
            g_mfg.atomicVrrWaitMs.load(std::memory_order_relaxed),
            adaptModeOn ? g_mfg.liveAdaptiveTotalK.load(std::memory_order_acquire) : 0,
            adaptSubDtMs,
            peakGpuPct,
            adaptPhase,
            adaptRatio,
            r2gExcess);
        LARGE_INTEGER pExit{};
        QueryPerformanceCounter(&pExit);
        g_mfg.lastProxyExitQpc = pExit.QuadPart;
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
    syncOptiScalerLowLatencyAndCheckAl2Off();
    g_mfg.qc.probeReflexHooks();
    const bool al2Now = g_mfg.qc.isAnyExternalHardwareLlActive();
    bool uiChanged = optiHosted ? false : g_mfg.overlay.pollInput(
        g_mfg.gameHwnd, cfg, monHz, &toggleBench, teleOn, &collectLog,
        curArchGen, curLiveI8, curLiveSc, g_mfg.isLarpHost, al2Now);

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
            (cfg.dfgTargetFps != prevCfg.dfgTargetFps) ||
            (cfg.dfgAdaptive != prevCfg.dfgAdaptive);
        if (vrrOrTargetChanged || multChanged) {
            g_mfg.directVrrNextQpc = 0;
            g_mfg.directHaveRealTarget = false;
            g_mfg.directG0RingCount = 0;
            g_mfg.directG0RingIdx = 0;
        }
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); g_mfg.uiCfg = cfg; }
        if (cfg.llMode != prevCfg.llMode) {
            g_mfg.qc.setMode(cfg.llMode);
        }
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
        diag.llMode             = g_mfg.qc.mode.load(std::memory_order_relaxed);
        diag.llActive           = g_mfg.qc.liveActive.load(std::memory_order_relaxed);
        diag.llYieldedNative    = g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed);
        diag.llPath             = g_mfg.qc.activePath.load(std::memory_order_relaxed);
        diag.llRenderLatMs      = g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed);
        diag.llSleepMs          = g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed);
        diag.llSafetyMarginMs   = g_mfg.qc.liveSafetyMarginMs.load(std::memory_order_relaxed);
        diag.llInputTicks       = g_mfg.qc.inputTickCount.load(std::memory_order_relaxed);
        diag.llStarves          = g_mfg.qc.starveCount.load(std::memory_order_relaxed);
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
        const float snapAdaptR = (cfg.selectedMode == MODE_DFG && cfg.dfgAdaptive)
            ? g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed) : 0.0f;
        g_mfg.tele.triggerCollectLogSnapshot(
            cfg.selectedMode, curMult, fgOn,
            cfg.vrrMode, effHz, cfg.vrrManualHz, cfg.dfgAuto, cfg.dfgTargetFps, diag,
            snapAdaptR, cfg.dfgAdaptive);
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
    const bool adaptModeOn = fgOn && (cfg.selectedMode == MODE_DFG) && cfg.dfgAdaptive &&
                             !g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed) &&
                             (dfgGoalOutFps >= 30.0);
    g_mfg.adaptiveActive.store(adaptModeOn ? 1 : 0, std::memory_order_release);
    g_mfg.adaptiveGoalOutFps.store(adaptModeOn ? dfgGoalOutFps : 0.0, std::memory_order_relaxed);
    if (!adaptModeOn) {
        g_mfg.liveAdaptiveRatio.store(0.0f, std::memory_order_relaxed);
        g_mfg.liveAdaptivePhase.store(-1.0f, std::memory_order_relaxed);
    }

    // 4. Measure true base frame time (R_{n-1} -> R_n) & hardware GPU utilization (D3DKMT)
    pollGpuUtil(enterQpc);
    double dtMs = 0.0;
    if (g_mfg.directPrevRealTickQpc > 0 && qpcMs > 0.0) {
        dtMs = double(enterQpc - g_mfg.directPrevRealTickQpc) / qpcMs;
        if (dtMs >= 100.0) g_mfg.dfgLastStallTick = nowTick;
        if (dtMs > 2.0 && dtMs < 100.0) {
            if (!g_mfg.emaGameBaseDtSeeded.load(std::memory_order_relaxed)) {
                g_mfg.emaGameBaseDtMs.store(dtMs, std::memory_order_relaxed);
                g_mfg.dispEmaBaseDtMs = dtMs;
                g_mfg.emaGameBaseDtSeeded.store(true, std::memory_order_release);
            } else {
                double oldEma = g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed);
                g_mfg.emaGameBaseDtMs.store(oldEma * 0.85 + dtMs * 0.15, std::memory_order_relaxed);
            }
        }
        if (dtMs > 0.25 && dtMs < 1000.0) {
            double dispAlpha = (dtMs > 45.0) ? 0.30 : 0.15;
            g_mfg.dispEmaBaseDtMs = g_mfg.dispEmaBaseDtMs * (1.0 - dispAlpha) + dtMs * dispAlpha;
            g_mfg.prevGameDtMs = dtMs;
            const float adaptR = adaptModeOn ? std::clamp(g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed), 1.0f, 6.0f) : 0.0f;
            const float mShow  = fgOn ? ((adaptR >= 1.0f) ? adaptR : (float)curMult) : 1.0f;
            float baseFps = (float)(1000.0 / g_mfg.dispEmaBaseDtMs);
            g_mfg.liveBaseMs.store((float)g_mfg.dispEmaBaseDtMs, std::memory_order_relaxed);
            g_mfg.liveBaseFps.store(baseFps, std::memory_order_relaxed);
            g_mfg.liveOutFps.store(baseFps * mShow, std::memory_order_relaxed);
            g_mfg.liveOutMs.store((float)(g_mfg.dispEmaBaseDtMs / (double)mShow), std::memory_order_relaxed);

            const float vrrWait = g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
            g_mfg.tele.recordBaseFrame(
                fgOn, cfg.selectedMode, curMult,
                (float)dtMs, (float)std::max(1.0, dtMs - (double)vrrWait),
                g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
                vrrWait, syncInterval,
                g_mfg.qc.mode.load(std::memory_order_relaxed),
                g_mfg.qc.activePath.load(std::memory_order_relaxed),
                g_mfg.qc.liveActive.load(std::memory_order_relaxed),
                g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
                -1.0f,
                adaptR);
        }
    }
    g_mfg.directPrevRealTickQpc = enterQpc;

    // 5. Fixed-Multiplier Tier Auto-MFG (DFG 2x <-> 3x <-> 4x <-> 5x <-> 6x)
    const double vrrWaitEma = (double)g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
    if (cfg.selectedMode == MODE_DFG && !cfg.dfgAdaptive && fgOn && dfgGoalOutFps >= 40.0 &&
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

