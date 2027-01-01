// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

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
        g_mfg.pacerPrevWasDeferred = false;
        g_mfg.pacerPrevAdaptD1T = -1;
        g_mfg.pacerPrevAdaptStepT = 0;
        g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
        g_mfg.deferredLastC2DurTicks.store(-1, std::memory_order_release);
        g_mfg.pacerLastBaseT = 0;
        g_mfg.pacerLastNetPhaseShiftT = 0;
        g_mfg.pacerDecayStreak = 0;
        g_mfg.pacerHitchStreak = 0;
        g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaAdaptR2gExcessMs.store(0.0f, std::memory_order_relaxed);
        *outDelay0 = 0;
        *outDelay1 = 0;
        g_mfg.amdBaseTicks.store(0, std::memory_order_release);
        g_mfg.amdStepTicks.store(0, std::memory_order_release);
        g_mfg.amdDelay1Ticks.store(0, std::memory_order_release);
        g_mfg.prevAmdDelay1Ticks.store(0, std::memory_order_release);
        g_mfg.pacerResetCount.fetch_add(1, std::memory_order_relaxed);
        return 1; // Trampoline zeroes cached esi (ringIdx) & edi (halfDelta)!
    }

    // Lock-step exact per-frame multiplier from FIFO + live FIFO depth for GPU-phase headroom check
    int mult = g_mfg.multiplier.load(std::memory_order_acquire);
    bool isAdaptEntry = false;
    int  adaptTotalK  = 2;
    size_t pacerFifoSize = 0;
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        pacerFifoSize = g_mfg.presentQueueFifo.size();
        for (const auto& e : g_mfg.presentQueueFifo) {
            if (e.isGenerated) {
                if (e.isAdaptive && e.totalFrames >= 1 && e.totalFrames <= 6) {
                    isAdaptEntry = true;
                    adaptTotalK  = (int)e.totalFrames;
                }
                if (e.mult >= 2 && e.mult <= 6) {
                    mult = e.mult;
                }
                break;
            }
        }
    }

    const double qpcMs = (g_mfg.qpcFreq.QuadPart > 0) ? ((double)g_mfg.qpcFreq.QuadPart / 1000.0) : 1.0;
    const double targetOut = isAdaptEntry
        ? g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed)
        : g_mfg.activeTargetOutFps.load(std::memory_order_relaxed);
    const bool vrrCapped = !isAdaptEntry && (targetOut >= 30.0);
    const double vrrFloorMs = vrrCapped ? std::clamp((1000.0 * (double)mult) / targetOut, 3.0, 120.0) : 0.0;
    const int64_t vrrFloorTicks = (int64_t)(vrrFloorMs * qpcMs);
    const int64_t loTicks = (int64_t)(3.0 * qpcMs);
    const int64_t hiTicks = (int64_t)(125.0 * qpcMs);

    const int pacerModeKey = isAdaptEntry ? 100 : mult;
    uint32_t didAmdReset = 0;
    if (req == 1 || g_mfg.pacerLastMult != pacerModeKey) {
        g_mfg.pacerRingIdx = 0;
        g_mfg.pacerRingCount = 0;
        g_mfg.pacerPrevQpc = 0;
        g_mfg.pacerLastBaseT = 0;
        g_mfg.pacerLastNetPhaseShiftT = 0;
        g_mfg.pacerDecayStreak = 0;
        g_mfg.pacerHitchStreak = 0;
        g_mfg.pacerLastMult = pacerModeKey;
        g_mfg.pacerPrevAdaptK = adaptTotalK;
        g_mfg.pacerPrevAdaptD1T = -1;
        g_mfg.pacerPrevAdaptStepT = 0;
        g_mfg.pacerPrevWasDeferred = false;
        g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
        g_mfg.deferredLastC2DurTicks.store(-1, std::memory_order_release);
        g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.emaAdaptR2gExcessMs.store(0.0f, std::memory_order_relaxed);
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
            const float qcPxySlpNow = g_mfg.qc.getShiftedPresentMs();
            const float effProxyNow = origProxyNow + qcPxySlpNow;
            const bool haveGpuNow = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed) && (gpuPctNow > 1.0f);
            // Unwind both genuine scene speedups (>4.5% faster) AND true self-sustaining Presenter ratchet traps
            // (where origProxyPresent blocks >= 8 ms while GPU is genuinely underutilized < 76%).
            // Never fire hard 5% slams on normal 82-95% GPU-bound frames (keeps output jitter < 0.30ms!).
            if (aboveVrr && g_mfg.pacerLastBaseT > loTicks) {
                const bool al2Active     = (g_mfg.antiLag2TagCount.load(std::memory_order_relaxed) > 0) ||
                                           g_mfg.qc.liveActive.load(std::memory_order_relaxed);
                const bool bigSpeedup    = (dtP < (g_mfg.pacerLastBaseT * 750LL) / 1000LL);
                const bool fastSpeedup   = (dtP < (g_mfg.pacerLastBaseT * 955LL) / 1000LL);
                const bool proxyBlocked  = haveGpuNow ? (effProxyNow >= 8.0f) : (!al2Active && origProxyNow >= 10.0f);
                const bool gpuUnderutil  = haveGpuNow ? (gpuPctNow < 76.0f) : !al2Active;
                const bool ratchetLocked = proxyBlocked &&
                    gpuUnderutil &&
                    (dtP <= (g_mfg.pacerLastBaseT * 1025LL) / 1000LL);
                if (g_mfg.pacerUnwindGrace > 0) {
                    // 1-frame grace after an unwind: the already-in-flight previous Presenter sleep still reports
                    // pre-unwind dtP; do not re-poison pacerRing with the stale slow sample!
                    g_mfg.pacerUnwindGrace--;
                    if (proxyBlocked && gpuUnderutil) {
                        sampleT = std::min(sampleT, g_mfg.pacerLastBaseT);
                    }
                } else if (bigSpeedup) {
                    g_mfg.pacerDecayStreak += 4; // snap back in 2 frames after a post-stall baseT inflation
                } else if (fastSpeedup || ratchetLocked) {
                    g_mfg.pacerDecayStreak += (haveGpuNow && gpuPctNow < 70.0f && proxyBlocked) ? 3 : 2;
                } else {
                    g_mfg.pacerDecayStreak = 0;
                }
            } else {
                g_mfg.pacerDecayStreak = 0;
                g_mfg.pacerUnwindGrace = 0;
            }
            if (g_mfg.pacerDecayStreak >= 8) {
                const int64_t pullPct = (effProxyNow >= 8.0f && haveGpuNow && gpuPctNow < 72.0f) ? 92LL : 96LL;
                int64_t pullT = std::clamp((g_mfg.pacerLastBaseT * pullPct) / 100LL, std::max(loTicks, vrrFloorTicks), hiTicks);
                if (effProxyNow < 8.0f && dtP > pullT) pullT = dtP; // on genuine speedup, never undershoot real dtP
                sampleT = pullT;
                for (int i = 0; i < g_mfg.pacerRingCount; ++i) {
                    if (g_mfg.pacerRing[i] > pullT) g_mfg.pacerRing[i] = pullT;
                }
                g_mfg.pacerDecayStreak = 0;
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

    if (isAdaptEntry && targetOut >= 30.0 && qpcMs > 0.0) {
        // Fractional Adaptive FG: Constant T_out = 1000/targetOut clock with smooth slew-limited pacing!
        // Smoothly slips to 6.0x uniform cadence when base FPS < targetOut / 6.0.
        const int64_t effBaseT = (baseT * 990LL) / 1000LL;
        const int64_t goalStepT = std::max<int64_t>(1, (int64_t)((1000.0 / targetOut) * qpcMs));
        int64_t rawStepT = (effBaseT > goalStepT * 6LL)
            ? std::max<int64_t>(1, effBaseT / 6LL)
            : goalStepT;

        const bool isDirectMode = g_mfg.directSwapChainMode.load(std::memory_order_relaxed);
        const float origProxyCur = g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed);
        const float qcPxySlpCur  = g_mfg.qc.getShiftedPresentMs();
        const float effProxyCur  = origProxyCur + qcPxySlpCur;
        const float emaPxyAdapt  = isDirectMode ? 0.0f
            : (g_mfg.emaOrigProxyMs.load(std::memory_order_relaxed) + g_mfg.qc.getShiftedPresentEmaMs());
        const float gpuCurAdapt  = g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed);
        const bool  haveGpuAdapt = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed) && (gpuCurAdapt > 1.0f);

        // Gentle GPU-Phase Alignment (same safety guard as fixed 3x..6x): nudge G0 out of persistent GPU lag
        // only when Presenter FIFO has room and origProxyPresent is non-blocking (<3.5ms).
        int64_t phaseAddT = 0;
        if (adaptTotalK >= 3 && !isDirectMode && pacerFifoSize <= 2u && effProxyCur < 3.5f) {
            const double g0Lag = (double)g_mfg.emaG0GpuLagMs.load(std::memory_order_relaxed);
            const double g1Lag = (double)g_mfg.emaG1GpuLagMs.load(std::memory_order_relaxed);
            const double refLag = (adaptTotalK >= 4 && g1Lag > 0.05) ? std::clamp(g1Lag, 0.30, 1.00) : 0.65;
            const double excessLag = std::max(0.0, g0Lag - refLag);
            if (excessLag > 0.35) {
                const double baseMsNow = (double)baseT / qpcMs;
                const double addMs = std::min(excessLag * 0.25, std::min(0.60, baseMsNow * 0.04));
                phaseAddT = (int64_t)(addMs * qpcMs);
                rawStepT += phaseAddT / (int64_t)adaptTotalK;
            }
        }

        // VRR-safe backlog guard:
        // Backpressure at/above targetOut/6 is drained cleanly via effR/K in mfg_dispatch.h so stepT NEVER
        // speeds past goalStepT (preserving VRR ceiling, e.g. 231.6 FPS @ 240Hz), except on emergency FIFO>=4.
        // In the <targetOut/6 slip zone (rawStepT > goalStepT), unwind rawStepT back toward goalStepT using
        // physical gpuUtil / adaptPeakBusyGpu whenever Presenter is throttling an underutilized GPU.
        const float peakGpuPct = (float)(std::clamp(g_mfg.adaptPeakBusyGpu.load(std::memory_order_relaxed), 0.85, 0.99) * 100.0);
        if (pacerFifoSize >= 4u) {
            rawStepT = std::max<int64_t>(1, (rawStepT * 960LL) / 1000LL);
        } else if (rawStepT > goalStepT && !isDirectMode && haveGpuAdapt && emaPxyAdapt > 8.0f && gpuCurAdapt < peakGpuPct * 0.96f) {
            const double utilRatio = std::clamp((double)gpuCurAdapt / std::max(1.0, (double)peakGpuPct), 0.50, 1.0);
            rawStepT = std::max(goalStepT, (int64_t)((double)rawStepT * utilRatio));
        }

        // Asymmetric per-frame slew-rate limiter (+1.5% slowdown / -4.0% speedup per frame):
        // resists single-frame upward spikes while unwinding promptly when scene load drops.
        // Skip slew-clamping during the first 2 cold-start frames (pacerRingCount < 3) so stepT snaps
        // immediately to the real base cadence instead of crawling up from goalStepT for ~10 bursts.
        int64_t stepT = rawStepT;
        if (g_mfg.pacerPrevAdaptStepT > 0 && g_mfg.pacerRingCount >= 3) {
            const int64_t maxUpDelta   = std::max<int64_t>(1, (g_mfg.pacerPrevAdaptStepT * 15LL) / 1000LL);
            const int64_t maxDownDelta = std::max<int64_t>(1, (g_mfg.pacerPrevAdaptStepT * 40LL) / 1000LL);
            stepT = std::clamp(rawStepT, g_mfg.pacerPrevAdaptStepT - maxDownDelta, g_mfg.pacerPrevAdaptStepT + maxUpDelta);
        }
        g_mfg.pacerPrevAdaptStepT = stepT;

        const int64_t d1T = (adaptTotalK >= 2) ? ((int64_t)(adaptTotalK - 1) * stepT) : 0LL;
        const int prevK   = std::clamp(g_mfg.pacerPrevAdaptK, 1, 6);
        // Anchor G0_n to frame (n-1)'s ACTUAL executed d1T + 1*stepT_n (never prevK * stepT_n, which amplified
        // every stepT change by (prevK - 1)x = up to 5x directly into the R -> G0 gap!).
        const int64_t prevD1T = (g_mfg.pacerPrevAdaptD1T >= 0)
            ? g_mfg.pacerPrevAdaptD1T
            : ((prevK >= 2) ? ((int64_t)(prevK - 1) * stepT) : 0LL);
        g_mfg.pacerPrevAdaptK   = adaptTotalK;
        g_mfg.pacerPrevAdaptD1T = d1T;
        const int64_t prevSpanT = prevD1T + stepT;
        g_mfg.pacerLastNetPhaseShiftT = std::max<int64_t>(0, (effBaseT + phaseAddT) - baseT);
        g_mfg.amdBaseTicks.store(effBaseT, std::memory_order_release);
        g_mfg.amdStepTicks.store(stepT, std::memory_order_release);
        const int64_t oldD1 = g_mfg.amdDelay1Ticks.exchange(d1T, std::memory_order_acq_rel);
        g_mfg.prevAmdDelay1Ticks.store(oldD1 > 0 ? oldD1 : d1T, std::memory_order_release);
        const bool deferBurst = !isDirectMode;
        g_mfg.pacerPrevWasDeferred = deferBurst;
        g_mfg.deferredLastC2DurTicks.store(-1, std::memory_order_release);
        if (deferBurst) {
            // Zero-lag CASE 1 pacing: AMD's pacer hook runs BEFORE CASE 2(n) finishes, so any *outDelay0
            // computed here is structurally 1 burst stale (causing T2-ECHO on late CompositionFence_R and
            // 2*step spikes / <2ms crushes whenever Adaptive K alternates). Set *outDelay0 = 0 & *outDelay1 = 0
            // so AMD immediately invokes CASE 1 (G0_{n+1}), which sleeps to exact lastRealFramePresentQpc + stepT!
            *outDelay0 = 0;
            *outDelay1 = 0;
        } else {
            g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
            *outDelay0 = stepT;
            *outDelay1 = d1T;
        }
        g_mfg.lastPacerOutDelay0Ms = (double)(*outDelay0) / qpcMs;
    } else if (mult >= 2 && mult <= 6) {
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
        const float origProxyCur = g_mfg.atomicOrigProxyMs.load(std::memory_order_relaxed);
        const float qcPxySlpCur  = g_mfg.qc.getShiftedPresentMs();
        const float effProxyCur  = origProxyCur + qcPxySlpCur;
        const float gpuCurNow    = g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed);
        const bool haveGpuCur    = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed) && (gpuCurNow > 1.0f);
        const bool smoothUnwind  = !atVrrCeiling && haveGpuCur && (gpuCurNow < 78.0f) && (effProxyCur >= 7.0f);
        const int64_t effScale   = atVrrCeiling ? 992LL : (smoothUnwind ? ((gpuCurNow < 70.0f) ? 955LL : 978LL) : 990LL);
        const int64_t effBaseT   = (baseT * effScale) / 1000LL;
        const bool al2ActiveCur  = (g_mfg.antiLag2TagCount.load(std::memory_order_relaxed) > 0) ||
                                   g_mfg.qc.liveActive.load(std::memory_order_relaxed);
        int64_t phaseAddT = 0;
        if (mult >= 3 && qpcMs > 0.0) {
            // Require BOTH low Presenter FIFO depth AND non-blocking origProxyPresent (<3.5ms)
            // so Anti-Lag 2 stalls (10-50ms origProxyMs) NEVER feed into an upward ratchet, while
            // healthy frames still pull G0 out of persistent GPU lag.
            const bool hasPhaseRoom = (pacerFifoSize <= 2u) && (effProxyCur < 3.5f);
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
            const bool hasPhaseRoom = (pacerFifoSize <= 2u) && (effProxyCur < 3.5f);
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
        if (!atVrrCeiling && mult >= 5 && !al2ActiveCur && effProxyCur < 6.0f) {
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
        const int64_t oldD1 = g_mfg.amdDelay1Ticks.exchange(d1T, std::memory_order_acq_rel);
        g_mfg.prevAmdDelay1Ticks.store(oldD1 > 0 ? oldD1 : d1T, std::memory_order_release);
        const bool deferBurst = (mult >= 3) && !g_mfg.directSwapChainMode.load(std::memory_order_acquire);
        g_mfg.pacerPrevWasDeferred = deferBurst;
        g_mfg.deferredLastC2DurTicks.store(-1, std::memory_order_release);
        if (deferBurst) {
            // Zero-lag CASE 1 pacing for 3x..6x FFX-SC: *outDelay0 = 0 & *outDelay1 = 0 eliminates 1-burst-stale
            // T2-ECHO after late CompositionFence_R stalls; CASE 1 paces G0_{n+1} directly to prevR + stepT!
            *outDelay0 = 0;
            *outDelay1 = 0;
        } else {
            g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
            *outDelay0 = stepT;
            *outDelay1 = d1T;
        }
        g_mfg.lastPacerOutDelay0Ms = (qpcMs > 0.0) ? ((double)(*outDelay0) / qpcMs) : 0.0;
    } else {
        // Fallback for non-FG / unexpected multiplier
        g_mfg.pacerPrevWasDeferred = false;
        g_mfg.amdBaseTicks.store(baseT, std::memory_order_release);
        g_mfg.amdStepTicks.store(halfDelta, std::memory_order_release);
        const int64_t oldD1 = g_mfg.amdDelay1Ticks.exchange(halfDelta, std::memory_order_acq_rel);
        g_mfg.prevAmdDelay1Ticks.store(oldD1 > 0 ? oldD1 : halfDelta, std::memory_order_release);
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

        const uint64_t multAddr  = (uint64_t)(uintptr_t)&g_mfg.multiplier;
        const uint64_t adaptAddr = (uint64_t)(uintptr_t)&g_mfg.adaptiveActive;
        const uint64_t contAddr  = (uint64_t)(uintptr_t)((uint8_t*)origDll + 0x103E2Au);
        const uint64_t skipAddr  = (uint64_t)(uintptr_t)((uint8_t*)origDll + 0x103F0Du);

        emitBytes({0xBB, 0x05, 0x40, 0x00, 0x80});             // mov ebx, 0x80004005 (E_FAIL)
        emitBytes({0x48, 0xB8}); emitU64(adaptAddr);           // mov rax, &g_mfg.adaptiveActive
        emitBytes({0x83, 0x38, 0x00});                         // cmp dword ptr [rax], 0
        uint8_t* jneAdaptOff = p + 1;
        emitBytes({0x75, 0x00});                               // jne .skip_fm (rel8 patched below)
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
        *jneAdaptOff = (uint8_t)(p - (jneAdaptOff + 1));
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

static bool isNativeAmdAntiLag2Ext(void* pExt, char* outModName = nullptr, size_t outModCap = 0);
static bool isNativeAmdAntiLag2Vtable(void* pExt, char* outVtModName = nullptr, size_t outVtModCap = 0);

static void* acquireDirectAmdAntiLag2Ext() {
    if (g_mfg.al2DirectMarkFailed) return nullptr;
    ID3D12Device* dev = g_mfg.presentDev;
    if (!dev) return nullptr;
    if (g_mfg.al2DirectProbed && g_mfg.al2DirectDev == dev) {
        return g_mfg.al2DirectExt;
    }
    if (g_mfg.al2DirectDev && g_mfg.al2DirectDev != dev) {
        g_mfg.qc.releaseGpuResources();
        g_mfg.scGameQueue = nullptr;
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
        char modName[64] = {};
        char vtModName[64] = {};
        const bool nativeFn = isNativeAmdAntiLag2Ext(ext, modName, sizeof(modName));
        const bool nativeVt = nativeFn || isNativeAmdAntiLag2Vtable(ext, vtModName, sizeof(vtModName));
        if (!nativeVt) {
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Rejecting non-native direct IAmdExtAntiLagApi (%p fnMod=%s vtMod=%s) — never caching proxy AL2 pointer\n",
                    ext, modName[0] ? modName : "unknown", vtModName[0] ? vtModName : "unknown");
            }
            ((IUnknown*)ext)->Release();
            return nullptr;
        }
        g_mfg.al2DirectExt = ext;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Acquired direct IAmdExtAntiLagApi (%p) from amdxc64.dll (fnMod=%s vtMod=%s) -> observer & fallback keepalive armed\n",
                ext, modName[0] ? modName : "amdxc64.dll", vtModName[0] ? vtModName : "amdxc64.dll");
        }
        return ext;
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi unavailable (hr=0x%08lX)\n", hrExt);
    }
    return nullptr;
}

static bool isNativeAmdAntiLag2Vtable(void* pExt, char* outVtModName, size_t outVtModCap) {
    if (outVtModName && outVtModCap > 0) outVtModName[0] = '\0';
    if (!pExt) return false;
    void** vt = *(void***)pExt;
    if (!vt || !vt[3]) return false;
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(vt), &hMod) || !hMod) {
        return false;
    }
    char modPath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameA(hMod, modPath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    const char* base = modPath;
    for (const char* p = modPath; *p; ++p) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    if (outVtModName && outVtModCap > 0) {
        snprintf(outVtModName, outVtModCap, "%s", base);
    }
    return (_stricmp(base, "amdxc64.dll") == 0 || _stricmp(base, "amdxcstub64.dll") == 0);
}

static bool isNativeAmdAntiLag2Ext(void* pExt, char* outModName, size_t outModCap) {
    if (outModName && outModCap > 0) outModName[0] = '\0';
    if (!pExt) return false;
    void** vt = *(void***)pExt;
    if (!vt || !vt[3]) return false;
    if (g_mfg.qc.isOurHookFn(vt[3])) {
        if (outModName && outModCap > 0) snprintf(outModName, outModCap, "NoExcuse-QC");
        return true;
    }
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

// Reads OptiScaler.ini [fakenvapi] LowLatencyOutput & [Framerate] FramerateLimit (1s throttled, zero hot-path I/O)
// and synchronizes NoExcuse-QC's OptiScaler host context.
// Returns true when OptiScaler's non-native AL2 SwapChain PrivateData shim should be ignored so QueueCut unlocks:
//   - LowLatencyOutput == 7 (FPS Limiter, Anti-Lag 2 OFF), OR
//   - QueueCut is actively taking over OptiScaler fakenvapi Reflex calls (excluding real NVIDIA Reflex = 6).
static bool syncOptiScalerLowLatencyAndCheckAl2Off() {
    const bool hosted = g_mfg.optiPluginHosted.load(std::memory_order_acquire);
    if (!hosted) return false;
    static std::atomic<uint64_t> sLastReadTick{0};
    static std::atomic<int>      sLlOutCode{NoExcuseQC::kOptiLlAuto};
    static std::atomic<float>    sFpsLimit{0.0f};
    static std::atomic<bool>     sLoggedFpsLim{false};
    const uint64_t now = GetTickCount64();
    const uint64_t prev = sLastReadTick.load(std::memory_order_relaxed);
    int llCode = sLlOutCode.load(std::memory_order_acquire);
    float fpsLim = sFpsLimit.load(std::memory_order_acquire);

    if (prev == 0ULL || (now - prev) >= 1000ULL) {
        sLastReadTick.store(now, std::memory_order_relaxed);
        llCode = NoExcuseQC::kOptiLlAuto;
        fpsLim = 0.0f;

        char exePath[MAX_PATH] = {};
        DWORD len = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            char* slash = strrchr(exePath, '\\');
            if (!slash) slash = strrchr(exePath, '/');
            if (slash) {
                *(slash + 1) = '\0';
                std::string optiIni = std::string(exePath) + "OptiScaler.ini";
                if (GetFileAttributesA(optiIni.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    char val[64] = {};
                    GetPrivateProfileStringA("fakenvapi", "LowLatencyOutput", "auto", val, sizeof(val), optiIni.c_str());
                    char* p = val;
                    while (*p == ' ' || *p == '\t') ++p;
                    size_t n = strlen(p);
                    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n')) p[--n] = '\0';
                    if (n > 0 && _stricmp(p, "auto") != 0) {
                        char* endp = nullptr;
                        long code = strtol(p, &endp, 10);
                        if (endp && *endp == '\0') {
                            llCode = (int)code;
                        }
                    }

                    char limVal[64] = {};
                    GetPrivateProfileStringA("Framerate", "FramerateLimit", "0", limVal, sizeof(limVal), optiIni.c_str());
                    char* lp = limVal;
                    while (*lp == ' ' || *lp == '\t') ++lp;
                    if (*lp && _stricmp(lp, "auto") != 0) {
                        float f = (float)atof(lp);
                        if (f >= 15.0f && f <= 1000.0f) fpsLim = f;
                    }
                }
            }
        }
        const int prevCode = sLlOutCode.exchange(llCode, std::memory_order_acq_rel);
        sFpsLimit.store(fpsLim, std::memory_order_release);
        if (llCode == NoExcuseQC::kOptiLlFpsLimiter &&
            (prevCode != llCode || !sLoggedFpsLim.exchange(true, std::memory_order_relaxed)) && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] NoExcuse-QC (QueueCut): OptiScaler [fakenvapi] LowLatencyOutput=7 (FPS Limiter, AL2 OFF, limit=%.1f) -> ignoring OptiScaler AL2 PrivateData shim, QueueCut unlocked\n",
                      fpsLim);
        }
    }

    const bool isNvGpu = (g_mfg.tele.liveGpuVendorId.load(std::memory_order_relaxed) == 0x10DEu);
    g_mfg.qc.setOptiHostContext(true, llCode, fpsLim, isNvGpu);

    // Ignore OptiScaler's non-native AL2 PrivateData shim when:
    //   1) LowLatencyOutput == 7 (FPS Limiter, AL2 explicitly OFF), OR
    //   2) QueueCut is actively taking over OptiScaler fakenvapi Reflex (excluding real NVIDIA Reflex = 6).
    if (llCode == NoExcuseQC::kOptiLlFpsLimiter) return true;
    if (llCode != NoExcuseQC::kOptiLlNvidiaReflex && g_mfg.qc.isReflexTakingOverOpti()) return true;
    return false;
}

static inline bool shouldMarkAl2Keepalive(bool isNative, Al2Source src = Al2Source::RealScPrivData) {
    // When our native amdxc64.dll passive observer is installed and confirms Anti-Lag 2 is
    // idle/off (no live game AL2 ticks), do not send unsolicited DirectFallback 0x0C/0x04 pokes.
    if (src == Al2Source::DirectFallback &&
        g_mfg.qc.hookInstalled.load(std::memory_order_acquire) &&
        !g_mfg.qc.gameAl2Enabled.load(std::memory_order_acquire)) {
        return false;
    }
    if (isNative) return true;
    // Never poke a non-native OptiScaler/fakenvapi proxy vtable when Anti-Lag 2 is confirmed OFF
    // or QueueCut has cleanly taken over OptiScaler's fakenvapi Reflex layer.
    if (syncOptiScalerLowLatencyAndCheckAl2Off()) return false;
    return !g_mfg.qc.hookInstalled.load(std::memory_order_acquire) ||
           g_mfg.qc.gameAl2Enabled.load(std::memory_order_acquire);
}

static void ensureNativeAl2ObserverAttached() {
    if (g_mfg.qc.hookInstalled.load(std::memory_order_acquire)) return;
    if (void* directExt = acquireDirectAmdAntiLag2Ext()) {
        g_mfg.qc.attachExt(directExt, false);
    }
}

static void* resolveAmdAntiLag2Ext(IDXGISwapChain* sc, Al2Source* outSource = nullptr, bool allowDirectFallback = true, bool* outIsNative = nullptr) {
    if (outSource) *outSource = Al2Source::None;
    if (outIsNative) *outIsNative = false;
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
                        g_mfg.log("[RDNA-MLFG] MFG: Using OptiScaler-hooked Anti-Lag 2 interface on realSC (ext=%p mod=%s, uncached & no QC vtable hook)\n",
                            pExt, modName[0] ? modName : "unknown");
                    }
                }
                if (outSource) *outSource = Al2Source::RealScPrivData;
                if (outIsNative) *outIsNative = isNative;
                if (isNative) {
                    g_mfg.qc.attachExt(pExt, true);
                } else {
                    ensureNativeAl2ObserverAttached();
                    g_mfg.qc.notifyExternalAl2State(!syncOptiScalerLowLatencyAndCheckAl2Off());
                }
                return pExt;
            }
            ensureNativeAl2ObserverAttached();
            g_mfg.qc.notifyExternalAl2State(!syncOptiScalerLowLatencyAndCheckAl2Off());
            g_mfg.al2NegCachedSc = sc;
            g_mfg.al2NegProbeTick = nowTick;
            static std::atomic<bool> sLoggedNonNativeReal{false};
            if (!sLoggedNonNativeReal.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Skipping non-native Anti-Lag 2 proxy on realSC (ext=%p mod=%s, expected amdxc64.dll; QueueCut still locked Off)\n",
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
                            g_mfg.log("[RDNA-MLFG] MFG: Detected AMD Anti-Lag 2 PrivateData on proxySC (ctx=%p mod=%s%s)!\n",
                                pdata.pCtx, modName[0] ? modName : "amdxc64.dll",
                                isNative ? "" : ", uncached & no QC vtable hook");
                        }
                    }
                    if (outSource) *outSource = Al2Source::ProxyScPrivData;
                    if (outIsNative) *outIsNative = isNative;
                    if (isNative) {
                        g_mfg.qc.attachExt(pExt, true);
                    } else {
                        ensureNativeAl2ObserverAttached();
                        g_mfg.qc.notifyExternalAl2State(!syncOptiScalerLowLatencyAndCheckAl2Off());
                    }
                    return pExt;
                }
                ensureNativeAl2ObserverAttached();
                g_mfg.qc.notifyExternalAl2State(!syncOptiScalerLowLatencyAndCheckAl2Off());
                g_mfg.al2NegCachedSc = sc;
                g_mfg.al2NegProbeTick = nowTick;
                static std::atomic<bool> sLoggedNonNativePxy{false};
                if (!sLoggedNonNativePxy.exchange(true, std::memory_order_relaxed) && g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: Skipping non-native Anti-Lag 2 proxy on proxySC (ext=%p mod=%s, expected amdxc64.dll; QueueCut still locked Off)\n",
                        pExt, modName[0] ? modName : "unknown");
                }
                return nullptr;
            }
        }
        g_mfg.qc.notifyExternalAl2State(false);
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
                if (outIsNative) *outIsNative = isNative;
                if (isNative) g_mfg.qc.attachExt(directExt, false);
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
    if (g_mfg.qc.amdDelagBypassed.load(std::memory_order_acquire)) return;
    if (src == Al2Source::DirectFallback && g_mfg.al2DirectMarkFailed) return;
    if (src == Al2Source::DirectFallback &&
        g_mfg.qc.hookInstalled.load(std::memory_order_acquire) &&
        !g_mfg.qc.gameAl2Enabled.load(std::memory_order_acquire)) return;
    alignas(16) uint8_t pkt[0xB0] = {};
    *(uint32_t*)(pkt + 0x00) = 0xB0u;
    *(uint32_t*)(pkt + 0x04) = 2u;
    *(uint32_t*)(pkt + 0x08) = 0x0Cu; // g_bIsInterpolated = 1, g_al2FgActiveCountdown = 4
    using PfnMark = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    void** vt = *(void***)pExt;
    if (vt && vt[3]) {
        HRESULT hr = g_mfg.qc.isOurHookFn(vt[3]) ? g_mfg.qc.callOriginal(pExt, pkt) : ((PfnMark)vt[3])(pExt, pkt);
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
    if (g_mfg.qc.amdDelagBypassed.load(std::memory_order_acquire)) return;
    if (src == Al2Source::DirectFallback && g_mfg.al2DirectMarkFailed) return;
    if (src == Al2Source::DirectFallback &&
        g_mfg.qc.hookInstalled.load(std::memory_order_acquire) &&
        !g_mfg.qc.gameAl2Enabled.load(std::memory_order_acquire)) return;
    alignas(16) uint8_t pkt[0xB0] = {};
    *(uint32_t*)(pkt + 0x00) = 0xB0u;
    *(uint32_t*)(pkt + 0x04) = 2u;
    using PfnMark = HRESULT (STDMETHODCALLTYPE*)(void*, void*);
    void** vt = *(void***)pExt;
    if (vt && vt[3]) {
        const bool isHooked = g_mfg.qc.isOurHookFn(vt[3]);
        *(uint32_t*)(pkt + 0x08) = 0x0Cu; // refresh FG countdown = 4
        HRESULT hr = isHooked ? g_mfg.qc.callOriginal(pExt, pkt) : ((PfnMark)vt[3])(pExt, pkt);
        if (src == Al2Source::DirectFallback && FAILED(hr)) {
            g_mfg.al2DirectMarkFailed = true;
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] MFG: Direct IAmdExtAntiLagApi keepalive failed (hr=0x%08lX) -> disabling direct fallback\n", hr);
            }
            return;
        }
        *(uint32_t*)(pkt + 0x08) = 0x04u; // clear g_bIsInterpolated = 0 so Delag skips extra sub-frame
        if (isHooked) g_mfg.qc.callOriginal(pExt, pkt);
        else ((PfnMark)vt[3])(pExt, pkt);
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

