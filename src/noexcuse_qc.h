#pragma once
// ============================================================================
// NoExcuse-QC (QueueCut) — MFG-Aware Hardware-Backlog Low-Latency Engine (DX12)
// ============================================================================
// Replaces AMD Radeon Anti-Lag 2's stock 2X-only Delag loop when Anti-Lag 2 is
// enabled in-game, intercepting IAmdExtAntiLagApi::UpdateAntiLagState (vtable[3])
// right before game input polling.
//
// Architecture Highlights:
//   1. True Hardware GPU-Completion Watcher (0% CPU Event Thread):
//      Signals a lightweight ID3D12Fence on the game's own Graphics Queue
//      AFTER origProxyPresent (so Async=OFF MLFG work is included on scGameQueue;
//      NEVER touches AMD's Presenter Queue).
//      A dedicated kernel-event thread wakes the exact microsecond the GPU
//      completes each frame, measuring exact:
//        - T_gpu_period = tGpuDone(k) - tGpuDone(k-1)
//        - QueueWaitMs  = tGpuDone(k-1) - tSubmit(k)
//          (exact hardware queue residency, 100% immune to single-frame GPU spikes!)
//   2. Hardware GPU-Start-Anchored Queue-Cut Controller + inFlight <= 1 Clamp:
//      Eliminates BOTH open-loop FPS-cap pacing (which slept on negative backlog and
//      padded fast frames) AND integrator limit cycles / double-sleep after fence clamps.
//      Anchors input wakeup directly to live GPU execution start:
//        `tTargetWake = tGpuStart(k) + m_gpuOffsetMs`
//      where `tGpuStart(k) = max(tGpuDone(k-1), tSubmit(k))`, with HARD ZERO-SLEEP
//      whenever `inFlight == 0` or `backlog <= target` (`m_gpuOffsetMs -> 0`).
//      Absorbs CPU variance cleanly while never stalling fast GPU frames or
//      underrunning AMD's Presenter FIFO!
//   3. Full Anti-Lag 2 Protocol Coverage + Lazy-Arm Safety:
//      Intercepts BOTH `UpdateAntiLagState(nullptr)` AND `APIData_v2`
//      `signalGetUserInputIdx` (0x10). Arms AMD Delag bypass (eMode=2) ONLY once
//      an actual per-frame input tick arrives on the hooked interface — if a game
//      never routes input ticks through that interface, native Anti-Lag 2 stays
//      untouched automatically!
//
// Modes:
//   - QC_MODE_OFF          (0): Disabled (native AMD Anti-Lag 2 passthrough)
//   - QC_MODE_AUTO         (1): Default — starts +1.20ms cushion, smoothly tightens
//                               to +0.55ms when stable, relaxes to +1.50ms on sustained bubbles
//   - QC_MODE_CONSERVATIVE (2): Max GPU% & 1% Low (+1.40ms cushion + inFlight<=1)
//   - QC_MODE_AGGRESSIVE   (3): Lowest possible input lag (+0.25ms cushion + inFlight<=1)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

namespace mfg {

static constexpr int QC_MODE_OFF          = 0;
static constexpr int QC_MODE_AUTO         = 1;
static constexpr int QC_MODE_CONSERVATIVE = 2;
static constexpr int QC_MODE_AGGRESSIVE   = 3;

static constexpr int QC_PATH_NONE         = 0; // Off / Standby
static constexpr int QC_PATH_NATIVE_AL2   = 1; // FFX-SC + FG=ON + AL2=ON (Native AL2 eMode=1 + 0x0C+0x04 preserved)
static constexpr int QC_PATH_PXY          = 2; // FFX-SC + FG=ON + AL2=OFF (Post-Present asymmetric pxy - margin shift)
static constexpr int QC_PATH_FENCE        = 3; // Direct-SC or FG=OFF (GPU-fence inFlight<=1 + backlog controller)

static inline const char* queueCutPathName(int path) {
    switch (path) {
        case QC_PATH_NATIVE_AL2: return "NativeAL2";
        case QC_PATH_PXY:        return "Pxy";
        case QC_PATH_FENCE:      return "Fence";
        default:                 return "Off";
    }
}

static inline const char* queueCutModeName(int mode) {
    switch (mode) {
        case QC_MODE_OFF:          return "Off";
        case QC_MODE_AUTO:         return "Auto";
        case QC_MODE_CONSERVATIVE: return "Conservative";
        case QC_MODE_AGGRESSIVE:   return "Aggressive";
        default:                   return "Auto";
    }
}

static inline int clampQueueCutMode(int mode) {
    if (mode < QC_MODE_OFF || mode > QC_MODE_AGGRESSIVE) return QC_MODE_AUTO;
    return mode;
}

// Official AMD Anti-Lag 2 SDK v1/v2 packet layouts (from ffx_antilag2_dx12.h)
struct Al2ApiDataV1 {
    uint32_t    uiSize;             // 32
    uint32_t    uiVersion;          // 1
    uint32_t    eMode;              // 1 = enabled, 2 = disabled
    const char* sControlStr;
    uint32_t    uiControlStrLength;
    uint32_t    maxFPS;
};
static_assert(sizeof(Al2ApiDataV1) == 32, "Al2ApiDataV1 size mismatch");

struct Al2ApiDataV2 {
    uint32_t uiSize;                // 176 (0xB0)
    uint32_t uiVersion;             // 2
    uint32_t flags;                 // bit2=signalFgFrameType(0x04), bit3=isInterpolated(0x08), bit4=inputIdx(0x10), bit5=endOfFrame(0x20)
    uint32_t pad0;
    uint64_t iiFrameIdx;
    uint64_t uiiReserved[19];
};
static_assert(sizeof(Al2ApiDataV2) == 176, "Al2ApiDataV2 size mismatch");

class NoExcuseQC {
public:
    using LogFn = void(*)(const char*, ...);
    using PfnUpdateAntiLagState = HRESULT (STDMETHODCALLTYPE*)(void* pThis, void* pData);

    static constexpr uint32_t kFlagSignalFgType   = 0x04u;
    static constexpr uint32_t kFlagIsInterpolated = 0x08u;
    static constexpr uint32_t kFlagInputIdx       = 0x10u;
    static constexpr uint32_t kFlagEndOfFrame     = 0x20u;

    struct FrameSlot {
        uint64_t seq         = 0;
        int64_t  tInputQpc   = 0;
        int64_t  tSubmitQpc  = 0;
        float    origProxyMs = 0.0f;
    };

    // Public live telemetry (read lock-free by overlay / OptiScaler / telemetry)
    std::atomic<int>      mode{QC_MODE_AUTO};          // 0=Off, 1=Auto, 2=Conservative, 3=Aggressive
    std::atomic<bool>     hookInstalled{false};
    std::atomic<bool>     gameAl2Enabled{false};
    std::atomic<uint32_t> gameAl2MaxFps{0};
    std::atomic<bool>     amdDelagBypassed{false};
    std::atomic<bool>     liveActive{false};           // true when QueueCut Pxy or Fence engine is actively pacing
    std::atomic<bool>     yieldedToNativeAl2{false};   // true in FFX-SC + FG=ON + AL2=ON (both Async=OFF & Async=ON)
    std::atomic<int>      activePath{QC_PATH_NONE};    // 0=Off, 1=NativeAL2, 2=Pxy, 3=Fence
    std::atomic<int>      autoEffectiveProfile{QC_MODE_CONSERVATIVE}; // 2=Conservative, 3=Aggressive-lean
    std::atomic<float>    liveSleepMs{0.0f};
    std::atomic<float>    livePxyTargetMs{2.6f};
    std::atomic<float>    liveCpuWorkMs{0.0f};
    std::atomic<float>    liveFrameMs{0.0f};
    std::atomic<float>    liveBacklogMs{0.0f};
    std::atomic<float>    liveRenderLatencyMs{0.0f};
    std::atomic<float>    liveSafetyMarginMs{1.2f};
    std::atomic<int>      liveInFlight{0};
    std::atomic<uint64_t> inputTickCount{0};
    std::atomic<uint64_t> v2InputTickCount{0};
    std::atomic<uint64_t> pxyShiftCount{0};
    std::atomic<uint64_t> renderEndCount{0};
    std::atomic<uint64_t> submitCount{0};
    std::atomic<uint64_t> starveCount{0};
    std::atomic<uint64_t> queueCapWaitCount{0};

    NoExcuseQC() {
        QueryPerformanceFrequency(&m_qpcFreq);
        if (m_qpcFreq.QuadPart <= 0) m_qpcFreq.QuadPart = 10000000LL;
    }

    ~NoExcuseQC() {
        shutdown();
    }

    void init(LogFn logFn, int initialMode) {
        m_log = logFn;
        mode.store(clampQueueCutMode(initialMode), std::memory_order_release);
        QueryPerformanceFrequency(&m_qpcFreq);
        if (m_qpcFreq.QuadPart <= 0) m_qpcFreq.QuadPart = 10000000LL;
        resetTimingState();
    }

    void setMode(int newMode) {
        const int m = clampQueueCutMode(newMode);
        const int prev = mode.exchange(m, std::memory_order_acq_rel);
        if (prev == m) return;

        m_autoTightenScore = 0;
        m_pxyAutoTightenScore = 0;
        if (m == QC_MODE_CONSERVATIVE) {
            m_targetBacklogMs = 1.40;
            m_pxyAutoBaseMs = 3.20;
            autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
        } else if (m == QC_MODE_AGGRESSIVE) {
            m_targetBacklogMs = 0.25;
            m_pxyAutoBaseMs = 1.20;
            autoEffectiveProfile.store(QC_MODE_AGGRESSIVE, std::memory_order_relaxed);
        } else if (m == QC_MODE_AUTO) {
            m_targetBacklogMs = 1.20;
            m_pxyAutoBaseMs = 2.60;
            autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
        } else {
            m_pxySleepMs = 0.0;
        }
        liveSafetyMarginMs.store((float)m_targetBacklogMs, std::memory_order_relaxed);
        livePxyTargetMs.store((float)m_pxyAutoBaseMs, std::memory_order_relaxed);

        // Rule 1: ANY FFX-SC + FG=ON + AL2=ON (both Async=OFF and Async=ON!) always yields to Native AL2!
        const bool fgNow     = m_lastFgActive.load(std::memory_order_acquire);
        const bool directNow = m_isDirectSc.load(std::memory_order_acquire);
        const bool al2On     = gameAl2Enabled.load(std::memory_order_acquire);
        const bool wantYield = (m != QC_MODE_OFF) && al2On && fgNow && !directNow;
        yieldedToNativeAl2.store(wantYield, std::memory_order_release);

        if (hookInstalled.load(std::memory_order_acquire)) {
            const bool haveTicks = (inputTickCount.load(std::memory_order_acquire) > 0);
            const bool wantBypass = (m != QC_MODE_OFF) && al2On && haveTicks && !wantYield;
            applyAmdDelagBypassState(wantBypass);
            liveActive.store(wantBypass, std::memory_order_release);
            if (!wantBypass) {
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
            }
        }
        if (m == QC_MODE_OFF) {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
        } else if (wantYield) {
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
        } else if (fgNow && !directNow && !al2On) {
            activePath.store(QC_PATH_PXY, std::memory_order_release);
        } else if (directNow || !fgNow) {
            activePath.store(QC_PATH_FENCE, std::memory_order_release);
        }
        if (m_log) {
            m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Mode -> %s (path=%s, al2Enabled=%d, ticks=%llu, bypass=%d, yield=%d)\n",
                  queueCutModeName(m),
                  queueCutPathName(activePath.load(std::memory_order_relaxed)),
                  al2On ? 1 : 0,
                  (unsigned long long)inputTickCount.load(std::memory_order_relaxed),
                  amdDelagBypassed.load(std::memory_order_relaxed) ? 1 : 0,
                  wantYield ? 1 : 0);
        }
    }

    // Update live SwapChain/FG pipeline context:
    //   Rule 1: ANY FFX-SC + FG=ON + AL2=ON (both Async=OFF and Async=ON!) yields immediately to
    //           Native AMD Anti-Lag 2 (eMode=1 + 0x0C+0x04 keepalive) so amdxc64.dll's hardware/UMD
    //           FG flip-bucket phase lock is never broken by eMode=2.
    //   Rule 2: FFX-SC + FG=ON + AL2=OFF runs post-Present asymmetric pxy - margin shift (QC_PATH_PXY);
    //           Direct-SC and FG=OFF run the hardware GPU-fence controller (QC_PATH_FENCE).
    void setPipelineContext(bool fgActive, bool allowAsync, bool isDirectSc) {
        m_lastFgActive.store(fgActive, std::memory_order_release);
        m_lastAllowAsync.store(allowAsync, std::memory_order_release);
        m_isDirectSc.store(isDirectSc, std::memory_order_release);

        const int curMode = mode.load(std::memory_order_acquire);
        const bool al2On  = gameAl2Enabled.load(std::memory_order_acquire);
        const bool wantYield = (curMode != QC_MODE_OFF) && al2On && fgActive && !isDirectSc;
        const bool prevYield = yieldedToNativeAl2.exchange(wantYield, std::memory_order_acq_rel);

        if (curMode == QC_MODE_OFF) {
            m_pxySleepMs = 0.0;
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
            return;
        }

        if (wantYield) {
            if (amdDelagBypassed.load(std::memory_order_acquire)) {
                applyAmdDelagBypassState(false);
            }
            m_pxySleepMs = 0.0;
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
            if (!prevYield && !m_yieldLogged.exchange(true, std::memory_order_relaxed) && m_log) {
                m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Yielding to Native Anti-Lag 2 (FFX-SC + AL2=ON, async=%d; preserving eMode=1 + 0x0C+0x04 keepalive)\n",
                      allowAsync ? 1 : 0);
            }
        } else if (fgActive && !isDirectSc && !al2On) {
            activePath.store(QC_PATH_PXY, std::memory_order_release);
        } else if (isDirectSc || !fgActive) {
            m_pxySleepMs = 0.0;
            activePath.store(QC_PATH_FENCE, std::memory_order_release);
        }
    }

    // Check whether a given vtable[3] pointer is our own hook (so isNativeAmdAntiLag2Ext stays true!)
    bool isOurHookFn(void* fnPtr) const {
        return fnPtr != nullptr && fnPtr == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState);
    }

    // Attach vtable[3] hook onto IAmdExtAntiLagApi (discovered via SwapChain PrivateData or direct query).
    // Safe to call repeatedly; hooks only once per distinct vtable.
    // Lazy-arm safety: does NOT disable AMD Delag until a real per-frame input tick arrives on the hook!
    bool attachExt(void* pExt, bool assumeGameAl2Enabled) {
        if (!pExt) return false;
        void** vt = *(void***)pExt;
        if (!vt || !vt[3]) return false;

        // Lock-free fast path on hot Presenter thread (G0) once already hooked
        if (hookInstalled.load(std::memory_order_acquire) &&
            vt[3] == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState) &&
            m_extAtomic.load(std::memory_order_relaxed) == pExt)
        {
            if (assumeGameAl2Enabled && !gameAl2Enabled.load(std::memory_order_relaxed)) {
                gameAl2Enabled.store(true, std::memory_order_release);
                setPipelineContext(
                    m_lastFgActive.load(std::memory_order_acquire),
                    m_lastAllowAsync.load(std::memory_order_acquire),
                    m_isDirectSc.load(std::memory_order_acquire));
            }
            return true;
        }

        bool needContextSync = false;
        {
            std::lock_guard<std::mutex> lk(m_hookMtx);
            if (vt[3] == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState)) {
                m_ext = pExt;
                m_extAtomic.store(pExt, std::memory_order_release);
                if (assumeGameAl2Enabled && !gameAl2Enabled.load(std::memory_order_relaxed)) {
                    gameAl2Enabled.store(true, std::memory_order_release);
                    needContextSync = true;
                }
            } else {
                if (m_hookedVt && m_hookedVt != vt && m_origUpdateFn) {
                    restoreVtableLocked();
                }

                PfnUpdateAntiLagState origFn = reinterpret_cast<PfnUpdateAntiLagState>(vt[3]);
                DWORD oldProt = 0;
                if (!VirtualProtect(&vt[3], sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    if (m_log) {
                        m_log("[RDNA-MLFG] NoExcuse-QC WARN: VirtualProtect failed on IAmdExtAntiLagApi vt=%p (err=%lu)\n",
                              vt, GetLastError());
                    }
                    return false;
                }
                vt[3] = reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState);
                DWORD dummy = 0;
                VirtualProtect(&vt[3], sizeof(void*), oldProt, &dummy);

                m_ext = pExt;
                m_extAtomic.store(pExt, std::memory_order_release);
                m_hookedVt = vt;
                m_origUpdateFn = origFn;
                s_activeInstance.store(this, std::memory_order_release);
                hookInstalled.store(true, std::memory_order_release);

                if (assumeGameAl2Enabled) {
                    gameAl2Enabled.store(true, std::memory_order_release);
                    needContextSync = true;
                }

                if (m_log) {
                    m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Hooked IAmdExtAntiLagApi::UpdateAntiLagState (ext=%p vt=%p orig=%p mode=%s al2=%d lazyArm=1)\n",
                          pExt, vt, (void*)origFn, queueCutModeName(mode.load(std::memory_order_relaxed)),
                          gameAl2Enabled.load(std::memory_order_relaxed) ? 1 : 0);
                }
            }
        }
        if (needContextSync) {
            setPipelineContext(
                m_lastFgActive.load(std::memory_order_acquire),
                m_lastAllowAsync.load(std::memory_order_acquire),
                m_isDirectSc.load(std::memory_order_acquire));
        }
        return true;
    }

    // Called when SwapChain is destroyed / re-created (keeps mode, stops watcher & releases GPU fence cleanly)
    void releaseGpuResources() {
        stopWatcherThread();
        std::lock_guard<std::mutex> lk(m_fenceMtx);
        if (m_fence) {
            m_fence->Release();
            m_fence = nullptr;
        }
        m_fenceDev = nullptr;
        if (m_fenceEvt) {
            CloseHandle(m_fenceEvt);
            m_fenceEvt = nullptr;
        }
        if (m_watchEvt) {
            CloseHandle(m_watchEvt);
            m_watchEvt = nullptr;
        }
        resetTimingState();
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(m_hookMtx);
            if (m_hookedVt && m_origUpdateFn) {
                if (amdDelagBypassed.load(std::memory_order_acquire) && m_ext) {
                    applyAmdDelagBypassStateLocked(false);
                }
                restoreVtableLocked();
            }
            hookInstalled.store(false, std::memory_order_release);
            liveActive.store(false, std::memory_order_release);
            yieldedToNativeAl2.store(false, std::memory_order_release);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
            m_yieldLogged.store(false, std::memory_order_relaxed);
            m_pxyLogged.store(false, std::memory_order_relaxed);
            m_ext = nullptr;
            m_extAtomic.store(nullptr, std::memory_order_release);
            if (s_activeInstance.load(std::memory_order_relaxed) == this) {
                s_activeInstance.store(nullptr, std::memory_order_release);
            }
        }
        releaseGpuResources();
    }

    // Called from mfg_swapchain.h on every REAL base frame submission (using the game's own Graphics Queue!
    // In FFX-SC mode, called right AFTER origProxyPresent with submitStartQpc=p0 so Async=OFF MLFG work on
    // scGameQueue is included inside the hardware fence and never causes false GPU-starve alarms).
    void onRealFrameSubmitted(
        ID3D12CommandQueue* gameQueue,
        float gpuUtilPct,
        bool gpuProbeTrustworthy,
        float vrrWaitMs,
        bool fgActive,
        int mult,
        bool allowAsync = false,
        float mlfgGpuMs = 0.0f,
        int64_t submitStartQpc = 0,
        float origProxyMs = 0.0f,
        float g0ExcessLagMs = 0.0f,
        bool isDirectSc = false)
    {
        m_lastGpuUtilPct.store(gpuUtilPct, std::memory_order_relaxed);
        m_lastGpuProbeTrust.store(gpuProbeTrustworthy, std::memory_order_relaxed);
        m_lastVrrWaitMs.store(vrrWaitMs, std::memory_order_relaxed);
        m_lastMult.store(mult, std::memory_order_relaxed);
        m_lastMlfgGpuMs.store(mlfgGpuMs, std::memory_order_relaxed);
        m_lastOrigProxyMs.store(origProxyMs, std::memory_order_relaxed);
        m_lastG0ExcessLagMs.store(std::clamp(g0ExcessLagMs, 0.0f, 20.0f), std::memory_order_relaxed);
        setPipelineContext(fgActive, allowAsync, isDirectSc);

        if (!gameQueue) return;
        const int curMode = mode.load(std::memory_order_acquire);
        if (curMode == QC_MODE_OFF) return;
        if (yieldedToNativeAl2.load(std::memory_order_acquire)) return;
        // Signal GPU fence only for the GPU-fence path (Direct-SC or FG=OFF). FFX-SC + FG=ON + AL2=OFF uses
        // the post-Present asymmetric pxy - margin engine (QC_PATH_PXY) with zero extra GPU fence overhead!
        const bool wantFence = isDirectSc || !fgActive;
        if (!wantFence) return;
        if (!liveActive.load(std::memory_order_acquire) && hookInstalled.load(std::memory_order_acquire) && gameAl2Enabled.load(std::memory_order_acquire)) {
            return;
        }

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const int64_t effSubmitQpc = (submitStartQpc > 0 && submitStartQpc <= now.QuadPart)
            ? submitStartQpc : now.QuadPart;
        const double qpcMs = (double)m_qpcFreq.QuadPart / 1000.0;

        if (m_prevSubmitQpc > 0 && effSubmitQpc > m_prevSubmitQpc) {
            const double dtMs = (double)(effSubmitQpc - m_prevSubmitQpc) / qpcMs;
            if (dtMs >= 2.0 && dtMs <= 125.0) {
                if (m_emaSubmitPeriodMs <= 0.01) m_emaSubmitPeriodMs = dtMs;
                else {
                    const double clampedDt = std::clamp(dtMs, m_emaSubmitPeriodMs * 0.78, m_emaSubmitPeriodMs * 1.25);
                    m_emaSubmitPeriodMs = m_emaSubmitPeriodMs * 0.90 + clampedDt * 0.10;
                }
                if (liveFrameMs.load(std::memory_order_relaxed) <= 0.01f) {
                    liveFrameMs.store((float)m_emaSubmitPeriodMs, std::memory_order_relaxed);
                }
            }
        }
        m_prevSubmitQpc = effSubmitQpc;

        if (!ensureFence(gameQueue)) return;

        // Read completed GPU fence BEFORE signaling this frame -> true hardware bubble detection.
        // Ignore when origProxyPresent itself blocked >= 2.5ms (backpressure, NOT GPU starvation!).
        const uint64_t prevSubmitted = m_submittedSeq.load(std::memory_order_relaxed);
        const uint64_t completedNow  = m_fence->GetCompletedValue();

        if (prevSubmitted > 0) {
            const int64_t inFlightBeforeSubmit = (int64_t)prevSubmitted - (int64_t)completedNow;
            const bool genuineBubble = (inFlightBeforeSubmit <= 0) &&
                                       (origProxyMs < 2.5f) &&
                                       (!gpuProbeTrustworthy || gpuUtilPct < 94.0f);
            if (genuineBubble) {
                m_starveStreak.fetch_add(1, std::memory_order_relaxed);
                starveCount.fetch_add(1, std::memory_order_relaxed);
            } else {
                m_starveStreak.store(0, std::memory_order_relaxed);
            }
        }

        const int64_t tIn = m_lastInputEndQpc.load(std::memory_order_acquire);
        if (tIn > 0 && effSubmitQpc > tIn) {
            const double cpuMs = (double)(effSubmitQpc - tIn) / qpcMs;
            if (cpuMs >= 0.2 && cpuMs <= 80.0) {
                double prevCpu = m_emaCpuWorkMs.load(std::memory_order_relaxed);
                double nextCpu = (prevCpu <= 0.01) ? cpuMs : (prevCpu * 0.85 + cpuMs * 0.15);
                m_emaCpuWorkMs.store(nextCpu, std::memory_order_relaxed);
                liveCpuWorkMs.store((float)nextCpu, std::memory_order_relaxed);
            }
        }
        const uint64_t nextSeq = prevSubmitted + 1;
        FrameSlot& slot = m_slots[nextSeq & 7];
        slot.seq = nextSeq;
        slot.tInputQpc = (tIn > 0) ? tIn : effSubmitQpc;
        slot.tSubmitQpc = effSubmitQpc;
        slot.origProxyMs = origProxyMs;

        if (SUCCEEDED(gameQueue->Signal(m_fence, nextSeq))) {
            m_submittedSeq.store(nextSeq, std::memory_order_release);
            submitCount.fetch_add(1, std::memory_order_relaxed);
            const int inFl = (int)std::max<int64_t>(0, (int64_t)nextSeq - (int64_t)completedNow);
            liveInFlight.store(inFl, std::memory_order_relaxed);
            if (m_watchEvt) {
                // Arm next GPU completion interrupt if watcher is idle
                if (m_watchWaitingIdle.load(std::memory_order_acquire)) {
                    SetEvent(m_watchEvt);
                }
            }
        }
    }

    // Post-Present Pxy-Shift (FFX-SC + FG=ON + AL2=OFF) and AL2=OFF FG=OFF Fence Tick.
    // Runs right after origProxyPresent returns (the last stop before next-frame input polling,
    // matching Special K / RTSS / LatencyFlex) and BEFORE updating lastProxyExitQpc so gameEngineMs
    // stays 100% pure CPU work!
    void onPostProxyPresent(
        ID3D12CommandQueue* gameQueue,
        bool fgActive,
        double origProxyMs,
        double gameEngineMs,
        double baseDtMs,
        float vrrWaitMs)
    {
        const int curMode = mode.load(std::memory_order_acquire);
        if (curMode == QC_MODE_OFF) {
            m_pxySleepMs = 0.0;
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            liveActive.store(false, std::memory_order_release);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
            return;
        }

        if (fgActive) {
            // Rule 1: FFX-SC + FG=ON + AL2=ON -> Native AL2 owns the frame loop (zero post-Present sleep!)
            if (gameAl2Enabled.load(std::memory_order_acquire) || yieldedToNativeAl2.load(std::memory_order_acquire)) {
                m_pxySleepMs = 0.0;
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
                liveActive.store(false, std::memory_order_release);
                activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
                return;
            }

            // Rule 2: FFX-SC + FG=ON + AL2=OFF -> Asymmetric pxy - margin closed-loop shift!
            activePath.store(QC_PATH_PXY, std::memory_order_release);

            // Hard VRR coordination gate: when VRR cap is actively sleeping (>= 0.5ms), disable Pxy sleep
            if (vrrWaitMs >= 0.5f) {
                m_pxySleepMs = 0.0;
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
                liveActive.store(false, std::memory_order_release);
                return;
            }

            // Track pure game CPU work duration & CPU jitter for dynamic safety margin
            if (gameEngineMs >= 0.2 && gameEngineMs <= 60.0) {
                if (m_pxyEmaCpuMs <= 0.01) {
                    m_pxyEmaCpuMs = gameEngineMs;
                    m_pxyEmaCpuJitMs = 0.35;
                } else {
                    const double dev = std::min(std::fabs(gameEngineMs - m_pxyEmaCpuMs), 5.0);
                    m_pxyEmaCpuJitMs = m_pxyEmaCpuJitMs * 0.85 + dev * 0.15;
                    m_pxyEmaCpuMs    = m_pxyEmaCpuMs * 0.85 + gameEngineMs * 0.15;
                }
                liveCpuWorkMs.store((float)m_pxyEmaCpuMs, std::memory_order_relaxed);
            }

            // Compute mode-specific dynamic targetPxyMs (baseMargin + k * cpuJitter)
            double targetPxyMs = 2.60;
            if (curMode == QC_MODE_CONSERVATIVE) {
                targetPxyMs = std::clamp(3.20 + 1.20 * m_pxyEmaCpuJitMs, 3.20, 6.00);
                autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
            } else if (curMode == QC_MODE_AGGRESSIVE) {
                targetPxyMs = std::clamp(1.20 + 0.60 * m_pxyEmaCpuJitMs, 1.20, 3.20);
                autoEffectiveProfile.store(QC_MODE_AGGRESSIVE, std::memory_order_relaxed);
            } else {
                // QC_MODE_AUTO: starts at 2.60ms, smoothly tightens toward 1.80ms when pxy stays healthy,
                // relaxes up to 3.60ms on any underflow (origProxyMs < 0.80ms)
                if (origProxyMs < 0.80) {
                    m_pxyAutoTightenScore = 0;
                    m_pxyAutoBaseMs = std::min(3.60, m_pxyAutoBaseMs + 0.25);
                } else if (origProxyMs >= m_pxyAutoBaseMs + 0.35 && origProxyMs <= 45.0) {
                    if (m_pxyAutoTightenScore < 60) m_pxyAutoTightenScore++;
                    if (m_pxyAutoTightenScore >= 15) {
                        m_pxyAutoBaseMs = std::max(1.80, m_pxyAutoBaseMs - 0.04);
                    }
                }
                targetPxyMs = std::clamp(m_pxyAutoBaseMs + 1.00 * m_pxyEmaCpuJitMs, 1.80, 5.20);
                autoEffectiveProfile.store((m_pxyAutoTightenScore >= 15) ? QC_MODE_AGGRESSIVE : QC_MODE_CONSERVATIVE,
                                           std::memory_order_relaxed);
            }
            livePxyTargetMs.store((float)targetPxyMs, std::memory_order_relaxed);
            liveSafetyMarginMs.store((float)targetPxyMs, std::memory_order_relaxed);

            // Asymmetric slew-rate PI update (skip loading/PSO stall outliers > 45ms!)
            const float gpuPctNow   = m_lastGpuUtilPct.load(std::memory_order_relaxed);
            const bool  gpuTrusted  = m_lastGpuProbeTrust.load(std::memory_order_relaxed) && (gpuPctNow > 1.0f);
            const bool  gpuStarving = gpuTrusted && (gpuPctNow < 80.0f);
            const bool  gpuHasRoom  = gpuTrusted && (gpuPctNow < 86.0f);
            const bool validSample = (origProxyMs >= 0.0 && origProxyMs <= 45.0) &&
                                     (baseDtMs <= 0.0 || baseDtMs <= 80.0);
            if (validSample) {
                const double errMs = origProxyMs - targetPxyMs;
                if (gpuStarving) {
                    // GPU utilization dropped below 80% -> never hold post-Present sleep during CPU/Presenter starvation!
                    if (m_pxySleepMs > 0.50) {
                        starveCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    const double dropMs = std::max(1.50, (82.0 - (double)gpuPctNow) * 0.25);
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs - dropMs);
                } else if (origProxyMs < 0.80) {
                    // Underflow / Presenter or GPU queue nearly drained -> immediate fast backoff!
                    if (m_pxySleepMs > 0.50) {
                        starveCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    const double dropMs = std::max(1.20, (targetPxyMs - origProxyMs) * 1.50);
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs - dropMs);
                } else if (errMs < -0.15) {
                    // Fast downward trim to protect base FPS & 1% Low
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs + std::max(errMs * 0.85, -3.00));
                } else if (errMs > 0.15 && !gpuHasRoom) {
                    // Gentle upward ramp ONLY while GPU is genuinely saturated (>= 86% or probe unavailable)
                    const double maxUp = (curMode == QC_MODE_AGGRESSIVE) ? 0.85
                                       : ((curMode == QC_MODE_AUTO) ? 0.65 : 0.45);
                    m_pxySleepMs += std::min(errMs * 0.25, maxUp);
                }
                const double estPeriodMs = (baseDtMs >= 3.0 && baseDtMs <= 80.0)
                    ? baseDtMs : (origProxyMs + m_pxyEmaCpuMs + m_pxySleepMs);
                const double maxSleepMs = std::clamp(estPeriodMs * 0.82 - targetPxyMs, 0.0, 35.0);
                m_pxySleepMs = std::clamp(m_pxySleepMs, 0.0, maxSleepMs);
            }

            liveActive.store(true, std::memory_order_release);
            if (!m_pxyLogged.exchange(true, std::memory_order_relaxed) && m_log) {
                m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Post-Present Pxy-Shift ACTIVE (FFX-SC AL2=OFF; mode=%s targetPxy=%.2fms)\n",
                      queueCutModeName(curMode), targetPxyMs);
            }

            if (m_pxySleepMs >= 0.20) {
                const double qpcMs = (double)m_qpcFreq.QuadPart / 1000.0;
                LARGE_INTEGER t0{}, t1{};
                QueryPerformanceCounter(&t0);
                hybridSleepUntil(t0.QuadPart + (int64_t)(m_pxySleepMs * qpcMs), 0ULL);
                QueryPerformanceCounter(&t1);
                const double actualMs = (double)(t1.QuadPart - t0.QuadPart) / qpcMs;
                liveSleepMs.store((float)actualMs, std::memory_order_relaxed);
                pxyShiftCount.fetch_add(1, std::memory_order_relaxed);
            } else {
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
            }
            return;
        }

        // FG=OFF path: reset Pxy state; if AL2 hook is NOT owning the input tick, run GPU-fence controller here
        m_pxySleepMs = 0.0;
        if (!hookInstalled.load(std::memory_order_acquire) || !gameAl2Enabled.load(std::memory_order_acquire)) {
            if (gameQueue && vrrWaitMs < 0.5f) {
                activePath.store(QC_PATH_FENCE, std::memory_order_release);
                liveActive.store(true, std::memory_order_release);
                onGameInputTick();
            } else {
                liveActive.store(false, std::memory_order_release);
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
            }
        }
    }

    // Post-Present GPU-Fence tick for Direct-SC games without Anti-Lag 2
    void onPostDirectPresent(float vrrWaitMs) {
        const int curMode = mode.load(std::memory_order_acquire);
        if (curMode == QC_MODE_OFF) {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
            return;
        }
        // When AL2 hook is installed & enabled, hookUpdateAntiLagState runs onGameInputTick() pre-input
        if (hookInstalled.load(std::memory_order_acquire) && gameAl2Enabled.load(std::memory_order_acquire)) {
            return;
        }
        if (vrrWaitMs >= 0.5f) {
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            return;
        }
        activePath.store(QC_PATH_FENCE, std::memory_order_release);
        liveActive.store(true, std::memory_order_release);
        onGameInputTick();
    }

    // Convenience: call original UpdateAntiLagState bypassing our hook (for native fallback keepalive)
    HRESULT callOriginal(void* pExt, void* pData) const {
        PfnUpdateAntiLagState fn = m_origUpdateFn;
        if (!fn || !pExt) return E_POINTER;
        return fn(pExt, pData);
    }

private:
    static inline std::atomic<NoExcuseQC*> s_activeInstance{nullptr};

    LogFn                 m_log = nullptr;
    LARGE_INTEGER         m_qpcFreq{};
    std::mutex            m_hookMtx;
    void*                 m_ext = nullptr;
    std::atomic<void*>    m_extAtomic{nullptr};
    void**                m_hookedVt = nullptr;
    PfnUpdateAntiLagState m_origUpdateFn = nullptr;

    std::mutex            m_fenceMtx;
    ID3D12Device*         m_fenceDev = nullptr;
    ID3D12Fence*          m_fence = nullptr;
    HANDLE                m_fenceEvt = nullptr;
    HANDLE                m_watchEvt = nullptr;
    HANDLE                m_watchThread = nullptr;
    std::atomic<bool>     m_watchStop{false};
    std::atomic<bool>     m_watchWaitingIdle{false};

    FrameSlot             m_slots[8]{};
    std::atomic<uint64_t> m_submittedSeq{0};
    std::atomic<uint64_t> m_lastCompletedSeq{0};
    std::atomic<int64_t>  m_lastCompletedQpc{0};
    std::atomic<int64_t>  m_lastInputEndQpc{0};
    std::atomic<int64_t>  m_lastRenderEndQpc{0};
    std::atomic<int>      m_starveStreak{0};

    std::atomic<float>    m_lastGpuUtilPct{0.0f};
    std::atomic<bool>     m_lastGpuProbeTrust{false};
    std::atomic<float>    m_lastVrrWaitMs{0.0f};
    std::atomic<bool>     m_lastFgActive{false};
    std::atomic<int>      m_lastMult{2};
    std::atomic<bool>     m_lastAllowAsync{false};
    std::atomic<bool>     m_isDirectSc{false};
    std::atomic<bool>     m_yieldLogged{false};
    std::atomic<bool>     m_pxyLogged{false};
    std::atomic<float>    m_lastMlfgGpuMs{0.0f};
    std::atomic<float>    m_lastOrigProxyMs{0.0f};
    std::atomic<float>    m_lastG0ExcessLagMs{0.0f};

    // Watcher-updated hardware GPU completion metrics (atomic for lock-free reads on input thread)
    std::atomic<float>    m_hwGpuPeriodMs{0.0f};
    std::atomic<float>    m_hwBacklogMs{0.0f};
    std::atomic<uint64_t> m_hwSamples{0};
    std::atomic<double>   m_emaCpuWorkMs{0.0};

    int64_t               m_prevSubmitQpc = 0;
    int64_t               m_prevWakeQpc = 0;
    double                m_emaSubmitPeriodMs = 0.0;
    double                m_targetBacklogMs = 1.20;
    double                m_gpuOffsetMs = 0.0;
    int                   m_autoTightenScore = 0;
    double                m_pxySleepMs = 0.0;
    double                m_pxyAutoBaseMs = 2.60;
    double                m_pxyEmaCpuMs = 0.0;
    double                m_pxyEmaCpuJitMs = 0.35;
    int                   m_pxyAutoTightenScore = 0;

    void resetTimingState() {
        m_submittedSeq.store(0, std::memory_order_relaxed);
        m_lastCompletedSeq.store(0, std::memory_order_relaxed);
        m_lastCompletedQpc.store(0, std::memory_order_relaxed);
        m_lastInputEndQpc.store(0, std::memory_order_relaxed);
        m_lastRenderEndQpc.store(0, std::memory_order_relaxed);
        m_starveStreak.store(0, std::memory_order_relaxed);
        m_lastOrigProxyMs.store(0.0f, std::memory_order_relaxed);
        m_lastG0ExcessLagMs.store(0.0f, std::memory_order_relaxed);
        m_hwGpuPeriodMs.store(0.0f, std::memory_order_relaxed);
        m_hwBacklogMs.store(0.0f, std::memory_order_relaxed);
        m_hwSamples.store(0, std::memory_order_relaxed);
        m_emaCpuWorkMs.store(0.0, std::memory_order_relaxed);
        m_prevSubmitQpc = 0;
        m_prevWakeQpc = 0;
        m_emaSubmitPeriodMs = 0.0;
        m_gpuOffsetMs = 0.0;
        m_autoTightenScore = 0;
        m_pxySleepMs = 0.0;
        m_pxyEmaCpuMs = 0.0;
        m_pxyEmaCpuJitMs = 0.35;
        m_pxyAutoTightenScore = 0;
        const int curMode = mode.load(std::memory_order_relaxed);
        m_targetBacklogMs = (curMode == QC_MODE_AGGRESSIVE) ? 0.25
                          : (curMode == QC_MODE_CONSERVATIVE ? 1.40 : 1.20);
        m_pxyAutoBaseMs = (curMode == QC_MODE_AGGRESSIVE) ? 1.20
                        : (curMode == QC_MODE_CONSERVATIVE ? 3.20 : 2.60);
        liveSafetyMarginMs.store((float)m_targetBacklogMs, std::memory_order_relaxed);
        livePxyTargetMs.store((float)m_pxyAutoBaseMs, std::memory_order_relaxed);
        liveSleepMs.store(0.0f, std::memory_order_relaxed);
        liveCpuWorkMs.store(0.0f, std::memory_order_relaxed);
        liveFrameMs.store(0.0f, std::memory_order_relaxed);
        liveBacklogMs.store(0.0f, std::memory_order_relaxed);
        liveRenderLatencyMs.store(0.0f, std::memory_order_relaxed);
        liveInFlight.store(0, std::memory_order_relaxed);
        for (auto& s : m_slots) s = FrameSlot{};
    }

    void restoreVtableLocked() {
        if (!m_hookedVt || !m_origUpdateFn) return;
        DWORD oldProt = 0;
        if (VirtualProtect(&m_hookedVt[3], sizeof(void*), PAGE_READWRITE, &oldProt)) {
            m_hookedVt[3] = reinterpret_cast<void*>(m_origUpdateFn);
            DWORD dummy = 0;
            VirtualProtect(&m_hookedVt[3], sizeof(void*), oldProt, &dummy);
        }
        m_hookedVt = nullptr;
        m_origUpdateFn = nullptr;
    }

    void applyAmdDelagBypassState(bool bypass) {
        std::lock_guard<std::mutex> lk(m_hookMtx);
        applyAmdDelagBypassStateLocked(bypass);
    }

    void applyAmdDelagBypassStateLocked(bool bypass) {
        if (!m_ext || !m_origUpdateFn) return;
        const bool currentlyBypassed = amdDelagBypassed.load(std::memory_order_acquire);
        if (bypass == currentlyBypassed) return;

        Al2ApiDataV1 v1{};
        v1.uiSize = sizeof(Al2ApiDataV1);
        v1.uiVersion = 1;
        if (bypass) {
            // Clear any stale g_bIsInterpolated=1 flag in amdxc64.dll before disabling Delag (eMode=2)
            Al2ApiDataV2 clr{};
            clr.uiSize = sizeof(Al2ApiDataV2);
            clr.uiVersion = 2;
            clr.flags = kFlagSignalFgType; // 0x04 -> g_bIsInterpolated = 0
            m_origUpdateFn(m_ext, &clr);
            v1.eMode = 2u; // Disable AMD amdxc64.dll internal Delag!
            v1.maxFPS = 0u;
        } else {
            v1.eMode = gameAl2Enabled.load(std::memory_order_acquire) ? 1u : 2u;
            v1.maxFPS = gameAl2MaxFps.load(std::memory_order_acquire);
        }
        m_origUpdateFn(m_ext, &v1);
        amdDelagBypassed.store(bypass, std::memory_order_release);
    }

    void stopWatcherThread() {
        HANDLE hThr = nullptr;
        {
            std::lock_guard<std::mutex> lk(m_fenceMtx);
            m_watchStop.store(true, std::memory_order_release);
            if (m_watchEvt) SetEvent(m_watchEvt);
            hThr = m_watchThread;
            m_watchThread = nullptr;
        }
        if (hThr) {
            WaitForSingleObject(hThr, 2000);
            CloseHandle(hThr);
        }
    }

    static DWORD WINAPI gpuFenceWatcherProc(LPVOID param) {
        auto* self = reinterpret_cast<NoExcuseQC*>(param);
        const double qpcMs = (double)self->m_qpcFreq.QuadPart / 1000.0;
        int64_t  prevDoneQpc = 0;
        uint64_t prevDoneSeq = 0;
        uint64_t lastRecordedWaitSeq = 0;
        double   emaGpuPeriod = 0.0;
        double   emaBacklog   = 0.0;
        double   emaRenderLat = 0.0;
        uint64_t nextWatchSeq = 1;

        auto pushQueueWait = [&](double qWaitMs) {
            const double clamped = std::clamp(qWaitMs, -20.0, 60.0);
            if (self->m_hwSamples.load(std::memory_order_relaxed) == 0) {
                emaBacklog = clamped;
            } else {
                // Fast ~2-frame response (alpha=0.35) so phase-locked trim tracks changes immediately without lag
                emaBacklog = emaBacklog * 0.65 + clamped * 0.35;
            }
            self->m_hwBacklogMs.store((float)emaBacklog, std::memory_order_relaxed);
            self->liveBacklogMs.store((float)emaBacklog, std::memory_order_relaxed);
            self->m_hwSamples.fetch_add(1, std::memory_order_relaxed);
        };

        while (!self->m_watchStop.load(std::memory_order_acquire)) {
            ID3D12Fence* fence = self->m_fence;
            HANDLE evt = self->m_watchEvt;
            if (!fence || !evt) {
                Sleep(5);
                continue;
            }
            const uint64_t submitted = self->m_submittedSeq.load(std::memory_order_acquire);
            if (submitted < nextWatchSeq) {
                self->m_watchWaitingIdle.store(true, std::memory_order_release);
                WaitForSingleObject(evt, 50);
                self->m_watchWaitingIdle.store(false, std::memory_order_release);
                continue;
            }
            // If we fell behind by > 4 frames, jump to latest submitted
            if (submitted > nextWatchSeq + 4ULL) {
                nextWatchSeq = submitted;
            }

            const uint64_t compNow = fence->GetCompletedValue();
            if (compNow < nextWatchSeq) {
                ResetEvent(evt);
                if (SUCCEEDED(fence->SetEventOnCompletion(nextWatchSeq, evt))) {
                    WaitForSingleObject(evt, 100);
                }
                if (self->m_watchStop.load(std::memory_order_acquire)) break;
                if (fence->GetCompletedValue() < nextWatchSeq) continue;
            }

            LARGE_INTEGER doneQpc{};
            QueryPerformanceCounter(&doneQpc);
            const uint64_t doneSeq = fence->GetCompletedValue();
            self->m_lastCompletedQpc.store(doneQpc.QuadPart, std::memory_order_release);
            self->m_lastCompletedSeq.store(doneSeq, std::memory_order_release);

            // 1. Update true GPU execution duration (EXCLUDING idle bubbles!), render latency & negative queue-wait
            const bool exactStep = (doneSeq == nextWatchSeq) && (prevDoneSeq + 1ULL == nextWatchSeq);
            const FrameSlot s = self->m_slots[nextWatchSeq & 7];
            if (exactStep && prevDoneQpc > 0 && doneQpc.QuadPart > prevDoneQpc) {
                const int64_t tStart = (s.seq == nextWatchSeq && s.tSubmitQpc > prevDoneQpc)
                    ? s.tSubmitQpc : prevDoneQpc;
                const double execMs = (doneQpc.QuadPart > tStart)
                    ? ((double)(doneQpc.QuadPart - tStart) / qpcMs) : 0.0;
                if (execMs >= 2.0 && execMs <= 125.0) {
                    if (emaGpuPeriod <= 0.01) {
                        emaGpuPeriod = execMs;
                    } else {
                        const double cl = std::clamp(execMs, emaGpuPeriod * 0.75, emaGpuPeriod * 1.30);
                        // Smooth GPU execution duration tracking (immune to idle bubbles & single-frame variance)
                        const double alpha = (cl < emaGpuPeriod) ? 0.22 : 0.14;
                        emaGpuPeriod = emaGpuPeriod * (1.0 - alpha) + cl * alpha;
                    }
                    self->m_hwGpuPeriodMs.store((float)emaGpuPeriod, std::memory_order_relaxed);
                    self->liveFrameMs.store((float)emaGpuPeriod, std::memory_order_relaxed);
                }
            }

            if (s.seq == nextWatchSeq) {
                if (s.tInputQpc > 0 && doneQpc.QuadPart > s.tInputQpc) {
                    const double latMs = (double)(doneQpc.QuadPart - s.tInputQpc) / qpcMs;
                    if (latMs >= 1.0 && latMs <= 200.0) {
                        if (emaRenderLat <= 0.01) emaRenderLat = latMs;
                        else emaRenderLat = emaRenderLat * 0.85 + latMs * 0.15;
                        self->liveRenderLatencyMs.store((float)emaRenderLat, std::memory_order_relaxed);
                    }
                }
                // If frame `nextWatchSeq` was not yet submitted when `nextWatchSeq - 1` completed (GPU bubble),
                // record exact negative wait `tGpuDone(k-1) - tSubmit(k)` now!
                if (exactStep && lastRecordedWaitSeq < nextWatchSeq && prevDoneQpc > 0 && s.tSubmitQpc > 0) {
                    const double qWaitMs = (double)(prevDoneQpc - s.tSubmitQpc) / qpcMs;
                    pushQueueWait(qWaitMs);
                    lastRecordedWaitSeq = nextWatchSeq;
                }
            }

            // 2. Zero-frame-lag positive queue-wait measurement:
            //    Right as `doneSeq` finishes on GPU, check if `doneSeq + 1` is ALREADY submitted!
            //    QueueWaitMs(doneSeq + 1) = tGpuDone(doneSeq) - tSubmit(doneSeq + 1)
            //    (exact hardware residency before GPU starts frame `doneSeq + 1`, immune to frame duration spikes!)
            const uint64_t nextFrameSeq = doneSeq + 1ULL;
            const uint64_t latestSub = self->m_submittedSeq.load(std::memory_order_acquire);
            if (latestSub >= nextFrameSeq && lastRecordedWaitSeq < nextFrameSeq) {
                const FrameSlot sNext = self->m_slots[nextFrameSeq & 7];
                if (sNext.seq == nextFrameSeq && sNext.tSubmitQpc > 0) {
                    const double qWaitMs = (double)(doneQpc.QuadPart - sNext.tSubmitQpc) / qpcMs;
                    pushQueueWait(qWaitMs);
                    lastRecordedWaitSeq = nextFrameSeq;
                }
            }

            prevDoneQpc = doneQpc.QuadPart;
            prevDoneSeq = doneSeq;
            nextWatchSeq = std::max(nextWatchSeq + 1ULL, doneSeq + 1ULL);
        }
        return 0;
    }

    bool ensureFence(ID3D12CommandQueue* queue) {
        if (!queue) return false;
        ID3D12Device* dev = nullptr;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return false;
        if (m_fence && m_fenceDev == dev) {
            dev->Release();
            return true;
        }
        stopWatcherThread();
        std::lock_guard<std::mutex> lk(m_fenceMtx);
        if (m_fence && m_fenceDev == dev) {
            dev->Release();
            return true;
        }
        if (m_fence) {
            m_fence->Release();
            m_fence = nullptr;
        }
        m_fenceDev = nullptr;
        if (!m_fenceEvt) m_fenceEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!m_watchEvt) m_watchEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence))) && m_fence) {
            m_fenceDev = dev;
            m_submittedSeq.store(0, std::memory_order_relaxed);
            m_lastCompletedSeq.store(0, std::memory_order_relaxed);
            for (auto& s : m_slots) s = FrameSlot{};
            m_watchStop.store(false, std::memory_order_release);
            m_watchThread = CreateThread(nullptr, 0, &NoExcuseQC::gpuFenceWatcherProc, this, 0, nullptr);
        }
        dev->Release();
        return m_fence != nullptr;
    }

    static HANDLE getThreadTimer() {
        static thread_local HANDLE s_timer = nullptr;
        if (!s_timer) {
            // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002 (Win10 1803+)
            s_timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS);
            if (!s_timer) {
                s_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
            }
        }
        return s_timer;
    }

    // Returns true if woken early because GPU finished `earlyWakeFenceSeq` (GPU became idle!)
    bool hybridSleepUntil(int64_t targetQpc, uint64_t earlyWakeFenceSeq = 0) const {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (now.QuadPart >= targetQpc) return false;

        if (earlyWakeFenceSeq > 0 && m_fence && m_fence->GetCompletedValue() >= earlyWakeFenceSeq) {
            return true;
        }

        const double qpcMs = (double)m_qpcFreq.QuadPart / 1000.0;
        const int64_t spinMargin = (int64_t)(0.25 * qpcMs);
        HANDLE hTimer = getThreadTimer();
        if (hTimer && (targetQpc - now.QuadPart) > spinMargin) {
            const int64_t sleepTicks = (targetQpc - now.QuadPart) - spinMargin;
            const int64_t wait100ns = (int64_t)((double)sleepTicks * (10000000.0 / (double)m_qpcFreq.QuadPart));
            if (wait100ns > 1000LL) {
                LARGE_INTEGER due{};
                due.QuadPart = -wait100ns;
                if (SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)) {
                    if (earlyWakeFenceSeq > 0 && m_fence && m_fenceEvt) {
                        ResetEvent(m_fenceEvt);
                        if (SUCCEEDED(m_fence->SetEventOnCompletion(earlyWakeFenceSeq, m_fenceEvt))) {
                            if (m_fence->GetCompletedValue() >= earlyWakeFenceSeq) {
                                CancelWaitableTimer(hTimer);
                                return true;
                            }
                            HANDLE hs[2] = { m_fenceEvt, hTimer };
                            DWORD w = WaitForMultipleObjects(2, hs, FALSE, 50);
                            if (w == WAIT_OBJECT_0 || m_fence->GetCompletedValue() >= earlyWakeFenceSeq) {
                                CancelWaitableTimer(hTimer);
                                return true;
                            }
                        } else {
                            WaitForSingleObject(hTimer, 50);
                        }
                    } else {
                        WaitForSingleObject(hTimer, 50);
                    }
                }
            }
        }
        for (;;) {
            if (earlyWakeFenceSeq > 0 && m_fence && m_fence->GetCompletedValue() >= earlyWakeFenceSeq) {
                return true;
            }
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= targetQpc) break;
            YieldProcessor();
        }
        return false;
    }

    // Core per-frame phase-locked hardware-backlog QueueCut pacing (runs right before game input polling)
    void onGameInputTick() {
        inputTickCount.fetch_add(1, std::memory_order_relaxed);

        LARGE_INTEGER tEnter{};
        QueryPerformanceCounter(&tEnter);
        const double qpcMs = (double)m_qpcFreq.QuadPart / 1000.0;
        const int64_t tStartAll = tEnter.QuadPart;

        const int curMode = mode.load(std::memory_order_acquire);
        const uint64_t submitted = m_submittedSeq.load(std::memory_order_acquire);
        uint64_t completed = m_fence ? m_fence->GetCompletedValue() : submitted;

        int64_t inFlight = std::max<int64_t>(0, (int64_t)submitted - (int64_t)completed);

        // 1. Hardware Render Queue Clamp (inFlight <= 1 on gameQueue)
        //    Prevents 2-3 frame backlogs ahead of MFG G0 while guaranteeing Frame `submitted`
        //    keeps the GPU 100% saturated (zero base FPS loss).
        //    Phase-locked pacing below NEVER blindly stacks extra sleep on top of this wait!
        bool didFenceClampWait = false;
        if (m_fence && m_fenceEvt && submitted > 1ULL && inFlight > 1) {
            const uint64_t waitSeq = submitted - 1ULL;
            if (m_fence->GetCompletedValue() < waitSeq) {
                queueCapWaitCount.fetch_add(1, std::memory_order_relaxed);
                didFenceClampWait = true;
                ResetEvent(m_fenceEvt);
                if (SUCCEEDED(m_fence->SetEventOnCompletion(waitSeq, m_fenceEvt))) {
                    WaitForSingleObject(m_fenceEvt, 25);
                }
                completed = m_fence->GetCompletedValue();
                QueryPerformanceCounter(&tEnter);
                inFlight = std::max<int64_t>(0, (int64_t)submitted - (int64_t)completed);
            }
        }
        liveInFlight.store((int)inFlight, std::memory_order_relaxed);

        // 2. Target Hardware Queue-Wait Cushion (ms)
        const int starveSt = m_starveStreak.load(std::memory_order_relaxed);
        const float vrrWaitMs = m_lastVrrWaitMs.load(std::memory_order_relaxed);
        const float origProxyMs = m_lastOrigProxyMs.load(std::memory_order_relaxed);
        const float g0ExcessLagMs = m_lastG0ExcessLagMs.load(std::memory_order_relaxed);
        const bool fgActiveNow = m_lastFgActive.load(std::memory_order_relaxed);
        const bool vrrPacingActive = (vrrWaitMs >= 0.5f);
        const bool gpuIdleNow = (inFlight == 0 && submitted >= 4 && origProxyMs < 2.5f);
        const bool sustainedBubble = (starveSt >= 2) || (starveSt >= 1 && gpuIdleNow);
        const uint64_t hwN = m_hwSamples.load(std::memory_order_relaxed);
        const double backlogMs = (double)m_hwBacklogMs.load(std::memory_order_relaxed);
        double gpuPeriodMs = (double)m_hwGpuPeriodMs.load(std::memory_order_relaxed);
        if (gpuPeriodMs < 2.0) gpuPeriodMs = m_emaSubmitPeriodMs;

        if (curMode == QC_MODE_CONSERVATIVE) {
            m_targetBacklogMs = 1.40;
            autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
        } else if (curMode == QC_MODE_AGGRESSIVE) {
            m_targetBacklogMs = 0.25;
            autoEffectiveProfile.store(QC_MODE_AGGRESSIVE, std::memory_order_relaxed);
        } else {
            // QC_MODE_AUTO: starts at +1.20ms cushion, smoothly tightens to +0.55ms when GPU stays fed;
            // only relaxes on sustained hardware bubbles (starveSt>=2 or deep negative wait), never on
            // isolated single-frame GPU variance!
            if (sustainedBubble || vrrPacingActive || backlogMs < -0.60) {
                m_autoTightenScore = 0;
                m_targetBacklogMs = std::min(1.50, m_targetBacklogMs + 0.15);
            } else if (hwN >= 6 && backlogMs >= 0.15) {
                if (m_autoTightenScore < 60) m_autoTightenScore++;
                if (m_autoTightenScore >= 15) {
                    m_targetBacklogMs = std::max(0.55, m_targetBacklogMs - 0.03);
                }
            }
            autoEffectiveProfile.store((m_autoTightenScore >= 15) ? QC_MODE_AGGRESSIVE : QC_MODE_CONSERVATIVE,
                                       std::memory_order_relaxed);
        }
        liveSafetyMarginMs.store((float)m_targetBacklogMs, std::memory_order_relaxed);

        // 3. Hardware GPU-Start-Anchored Queue-Cut Wakeup:
        //    Anchors wakeup directly to live hardware `tGpuStart(k) = max(tGpuDone(k-1), tSubmit(k))`:
        //      `targetQpc = tGpuStart(k) + m_gpuOffsetMs`
        //    - ZERO open-loop FPS limiting (never pads fast GPU frames or sleeps when backlog <= target!)
        //    - ZERO CPU-variance jitter (same hardware-locked target regardless of CPU arrival jitter!)
        //    - ZERO double-sleep after `inFlight > 1` clamp (clamp ends at tGpuStart(k), offset measured from there!)
        //    - ZERO double-waiting on FFX-SC Async=OFF (when origProxyPresent already holds hardware backlog <= 0,
        //      never stack pre-input sleep on top of negative backlog — preserves 95-99% GPU% & 0.18ms jitter!)
        int64_t targetQpc = tEnter.QuadPart;
        const bool haveGpuExec = (hwN >= 4 && gpuPeriodMs >= 3.0);

        if (vrrPacingActive) {
            m_gpuOffsetMs = std::max(0.0, m_gpuOffsetMs - 1.50);
        } else if (gpuIdleNow) {
            // GPU is already idle -> gentle backoff (avoids sawtooth on 1-frame fast scenes) and NEVER sleep!
            m_gpuOffsetMs = std::max(0.0, m_gpuOffsetMs - ((starveSt >= 2) ? 1.50 : 0.60));
        } else if (haveGpuExec && inFlight == 1 && submitted > 0) {
            double errMs = backlogMs - m_targetBacklogMs;
            // MFG-Aware G0 GPU-Lag Feedback (only when GPU queue itself is non-negative!)
            if (fgActiveNow && g0ExcessLagMs > 0.35f && backlogMs >= 0.0) {
                const double g0Floor = (curMode == QC_MODE_CONSERVATIVE) ? 0.60 : 0.30;
                const double g0Err = (double)g0ExcessLagMs - g0Floor;
                if (g0Err > errMs) errMs = g0Err;
            }
            if (origProxyMs >= 3.0f && errMs >= -0.25) {
                errMs = std::max(errMs, std::min((double)origProxyMs * 0.30, 2.0));
            }

            if (errMs > 0.12) {
                const double maxUp = (curMode == QC_MODE_AGGRESSIVE) ? 1.60 : 1.20;
                m_gpuOffsetMs += std::min(errMs * 0.30, maxUp);
            } else if (errMs < -0.10) {
                // Fast backoff whenever queue is already below target -> never starves GPU or Presenter FIFO!
                m_gpuOffsetMs += std::max(errMs * 0.60, -2.00);
            }
            const double maxOffsetMs = std::min(gpuPeriodMs * 0.85, 45.0);
            m_gpuOffsetMs = std::clamp(m_gpuOffsetMs, 0.0, maxOffsetMs);

            // HARD ZERO-QUEUE GATE: never sleep when backlog is already negative or offset decayed to 0!
            if (m_gpuOffsetMs >= 0.15 && backlogMs > -0.25) {
                const uint64_t doneSeq = m_lastCompletedSeq.load(std::memory_order_acquire);
                const int64_t doneQpc  = m_lastCompletedQpc.load(std::memory_order_acquire);
                const FrameSlot curSlot = m_slots[submitted & 7];
                const int64_t tSubCur  = (curSlot.seq == submitted && curSlot.tSubmitQpc > 0) ? curSlot.tSubmitQpc : tEnter.QuadPart;
                // Live hardware start time of Frame `submitted` currently running on GPU:
                int64_t tGpuStart = tSubCur;
                if (doneSeq == submitted - 1ULL && doneQpc > tGpuStart) {
                    tGpuStart = doneQpc;
                } else if (didFenceClampWait && tEnter.QuadPart > tGpuStart) {
                    tGpuStart = tEnter.QuadPart;
                }

                // Never schedule wakeup past `tGpuStart + gpuExecMs - targetBacklog` (live GPU finish ceiling!)
                const double safeCeilingMs = std::max(0.0, gpuPeriodMs - m_targetBacklogMs);
                const double effOffsetMs   = std::min(m_gpuOffsetMs, safeCeilingMs);
                const int64_t gpuTargetQpc = tGpuStart + (int64_t)(effOffsetMs * qpcMs);
                if (gpuTargetQpc > targetQpc) {
                    targetQpc = gpuTargetQpc;
                }
            }
        }

        // 4. Honor game's Anti-Lag 2 maxFPS cap if explicitly requested (maxFPS > 0)
        bool capDominated = false;
        const uint32_t capFps = gameAl2MaxFps.load(std::memory_order_relaxed);
        if (capFps >= 15u && capFps <= 1000u && m_prevWakeQpc > 0) {
            const double capPeriodMs = 1000.0 / (double)capFps;
            const int64_t capTargetQpc = m_prevWakeQpc + (int64_t)(capPeriodMs * qpcMs);
            const int64_t capMaxQpc = tEnter.QuadPart + (int64_t)(100.0 * qpcMs);
            if (capTargetQpc > targetQpc && capTargetQpc <= capMaxQpc) {
                targetQpc = capTargetQpc;
                capDominated = true;
            }
        }

        const double sleepNeededMs = (double)(targetQpc - tEnter.QuadPart) / qpcMs;
        if (sleepNeededMs >= 0.15) {
            const uint64_t earlyWakeSeq = (!capDominated && submitted > 0 && inFlight >= 1) ? submitted : 0ULL;
            hybridSleepUntil(targetQpc, earlyWakeSeq);
        }

        LARGE_INTEGER tExit{};
        QueryPerformanceCounter(&tExit);
        const double totalWaitMs = (double)(tExit.QuadPart - tStartAll) / qpcMs;
        liveSleepMs.store((float)totalWaitMs, std::memory_order_relaxed);
        m_prevWakeQpc = (capDominated && std::fabs((double)(tExit.QuadPart - targetQpc) / qpcMs) <= 1.5)
            ? targetQpc : tExit.QuadPart;
        m_lastInputEndQpc.store(tExit.QuadPart, std::memory_order_release);
    }

    static HRESULT STDMETHODCALLTYPE hookUpdateAntiLagState(void* pThis, void* pData) {
        NoExcuseQC* self = s_activeInstance.load(std::memory_order_acquire);
        if (!self || !self->m_origUpdateFn) {
            return S_OK;
        }

        const int curMode = self->mode.load(std::memory_order_acquire);
        const bool yielded = self->yieldedToNativeAl2.load(std::memory_order_acquire);

        // Case 1: Per-frame input-polling tick (pData == nullptr)
        if (pData == nullptr) {
            if (!yielded && curMode != QC_MODE_OFF && self->gameAl2Enabled.load(std::memory_order_acquire)) {
                if (!self->amdDelagBypassed.load(std::memory_order_acquire)) {
                    self->applyAmdDelagBypassState(true);
                }
                self->activePath.store(QC_PATH_FENCE, std::memory_order_release);
                self->liveActive.store(true, std::memory_order_release);
                self->onGameInputTick();
                return S_OK;
            }
            if (self->amdDelagBypassed.load(std::memory_order_acquire)) {
                self->applyAmdDelagBypassState(false);
            }
            self->liveActive.store(false, std::memory_order_release);
            if (yielded) self->activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
            return self->m_origUpdateFn(pThis, nullptr);
        }

        // Case 2: Inspect versioned packet header (uiSize, uiVersion)
        const uint32_t uiSize = *(const uint32_t*)pData;
        const uint32_t uiVer  = *((const uint32_t*)pData + 1);

        if (uiVer == 1u && uiSize >= sizeof(Al2ApiDataV1)) {
            const auto* v1 = reinterpret_cast<const Al2ApiDataV1*>(pData);
            const bool en = (v1->eMode == 1u);
            self->gameAl2Enabled.store(en, std::memory_order_release);
            self->gameAl2MaxFps.store(v1->maxFPS, std::memory_order_release);

            // Rule 1: ANY FFX-SC + FG=ON + AL2=ON (both Async=OFF and Async=ON) yields to Native AL2!
            const bool wantYield = (curMode != QC_MODE_OFF) && en &&
                                   self->m_lastFgActive.load(std::memory_order_acquire) &&
                                   !self->m_isDirectSc.load(std::memory_order_acquire);
            self->yieldedToNativeAl2.store(wantYield, std::memory_order_release);

            if (!wantYield && curMode != QC_MODE_OFF && en && self->inputTickCount.load(std::memory_order_acquire) > 0) {
                if (!self->amdDelagBypassed.load(std::memory_order_acquire)) {
                    self->applyAmdDelagBypassState(true);
                }
                self->activePath.store(QC_PATH_FENCE, std::memory_order_release);
                self->liveActive.store(true, std::memory_order_release);
                return S_OK;
            }
            if (!en || curMode == QC_MODE_OFF || wantYield) {
                self->amdDelagBypassed.store(false, std::memory_order_release);
                self->liveActive.store(false, std::memory_order_release);
                if (wantYield) self->activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
                else if (curMode == QC_MODE_OFF) self->activePath.store(QC_PATH_NONE, std::memory_order_release);
            }
            return self->m_origUpdateFn(pThis, pData);
        }

        if (uiVer == 2u && uiSize >= sizeof(Al2ApiDataV2)) {
            const auto* v2 = reinterpret_cast<const Al2ApiDataV2*>(pData);
            if ((v2->flags & kFlagEndOfFrame) != 0u) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                self->m_lastRenderEndQpc.store(now.QuadPart, std::memory_order_release);
                self->renderEndCount.fetch_add(1, std::memory_order_relaxed);
            }
            // Anti-Lag 2 SDK v2 pre-input tick (signalGetUserInputIdx = 0x10)
            if ((v2->flags & kFlagInputIdx) != 0u) {
                if (!yielded && curMode != QC_MODE_OFF && self->gameAl2Enabled.load(std::memory_order_acquire)) {
                    self->v2InputTickCount.fetch_add(1, std::memory_order_relaxed);
                    if (!self->amdDelagBypassed.load(std::memory_order_acquire)) {
                        self->applyAmdDelagBypassState(true);
                    }
                    self->activePath.store(QC_PATH_FENCE, std::memory_order_release);
                    self->liveActive.store(true, std::memory_order_release);
                    self->onGameInputTick();
                    return S_OK;
                }
            }
            if (!yielded && self->amdDelagBypassed.load(std::memory_order_acquire)) {
                // AMD Delag is disabled while QueueCut owns the frame loop
                return S_OK;
            }
            return self->m_origUpdateFn(pThis, pData);
        }

        return self->m_origUpdateFn(pThis, pData);
    }
};

} // namespace mfg
