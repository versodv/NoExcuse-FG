#pragma once
// ============================================================================
// NoExcuse-QC (QueueCut) — AL2-Absent Low-Latency Engine (DX12)
// ============================================================================
// Reduces render-queue input latency ONLY in games where AMD Radeon Anti-Lag 2
// is NOT active, with zero conflict against native Anti-Lag 2:
//   - Passive Observer Hook: hooks IAmdExtAntiLagApi::UpdateAntiLagState ONLY to
//     observe whether the game has Anti-Lag 2 active (v1 eMode=1, nullptr/v2 ticks).
//     NEVER sends eMode=2, NEVER swallows ticks, NEVER interferes with amdxc64.dll!
//   - Whenever Anti-Lag 2 is detected (SwapChain PrivateData, passive hook, or
//     external proxy like FakeNVAPI/OptiScaler), QueueCut stays 100% disabled
//     across ALL paths (FFX-SC Sync/Async, Direct-SC, FG=OFF) and locks Off in HUD.
//   - When Anti-Lag 2 is NOT active:
//       1) FFX-SC + FG=ON  -> Post-Present Asymmetric Pxy-Shift (QC_PATH_PXY):
//          Shifts wasted origProxyPresent block time to immediately after Present
//          (right before next-frame input polling) with warmup, mode-switch decay,
//          GPU-utilization headroom guards, and hard VRR coordination gate.
//       2) Direct-SC / FG=OFF -> Hardware GPU-Completion Fence Controller (QC_PATH_FENCE):
//          0% CPU kernel-event watcher + inFlight<=1 clamp + GPU-start-anchored wakeup.
//
// Modes:
//   - QC_MODE_OFF          (0): Disabled
//   - QC_MODE_AUTO         (1): Default — adaptive headroom with warmup, deadband & GPU guard
//   - QC_MODE_CONSERVATIVE (2): Max GPU% & 1% Low (+1.40ms fence / +3.20ms pxy cushion)
//   - QC_MODE_AGGRESSIVE   (3): Lowest possible input lag (+0.25ms fence / +1.20ms pxy cushion)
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
    static constexpr uint32_t kAl2IdleTimeoutFrames = 60u;
    static constexpr uint64_t kAl2IdleTimeoutMs     = 1500ULL;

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
    std::atomic<bool>     amdDelagBypassed{false};     // Always false (zero-conflict policy: never sends eMode=2)
    std::atomic<bool>     liveActive{false};           // true when QueueCut Pxy or Fence engine is actively pacing
    std::atomic<bool>     yieldedToNativeAl2{false};   // true whenever AL2 is detected while mode != Off (ALL paths!)
    std::atomic<int>      activePath{QC_PATH_NONE};    // 0=Off, 1=NativeAL2, 2=Pxy, 3=Fence
    std::atomic<int>      autoEffectiveProfile{QC_MODE_CONSERVATIVE}; // 2=Conservative, 3=Aggressive-lean
    std::atomic<float>    liveSleepMs{0.0f};
    std::atomic<float>    livePxyTargetMs{2.8f};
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
    std::atomic<uint64_t> al2PauseFallbackCount{0};
    std::atomic<bool>     al2PauseFallbackActive{false};
    std::atomic<bool>     al2PauseFixEnabled{true};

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
        m_pxyStableFrames = 0;
        m_pxyUnderflowStreak = 0;
        clearAdaptPxyState();
        if (m == QC_MODE_CONSERVATIVE) {
            m_targetBacklogMs = 1.40;
            m_pxyAutoBaseMs = 2.10;
            autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
        } else if (m == QC_MODE_AGGRESSIVE) {
            m_targetBacklogMs = 0.25;
            m_pxyAutoBaseMs = 1.20;
            autoEffectiveProfile.store(QC_MODE_AGGRESSIVE, std::memory_order_relaxed);
        } else if (m == QC_MODE_AUTO) {
            m_targetBacklogMs = 1.20;
            m_pxyAutoBaseMs = 2.20;
            autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
        } else {
            m_pxySleepMs = 0.0;
            m_gpuOffsetMs = 0.0;
        }
        liveSafetyMarginMs.store((float)m_targetBacklogMs, std::memory_order_relaxed);
        livePxyTargetMs.store((float)m_pxyAutoBaseMs, std::memory_order_relaxed);

        // Zero-Conflict Rule: whenever Anti-Lag 2 is active in the game (ANY path: FFX-SC, Direct-SC, FG=ON/OFF),
        // QueueCut ALWAYS stays completely disabled and yields to Native Anti-Lag 2!
        const bool fgNow     = m_lastFgActive.load(std::memory_order_acquire);
        const bool directNow = m_isDirectSc.load(std::memory_order_acquire);
        const bool al2On     = gameAl2Enabled.load(std::memory_order_acquire);
        const bool wantYield = (m != QC_MODE_OFF) && al2On;
        yieldedToNativeAl2.store(wantYield, std::memory_order_release);
        amdDelagBypassed.store(false, std::memory_order_release);

        if (m == QC_MODE_OFF) {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
        } else if (wantYield) {
            m_pxySleepMs = 0.0;
            m_gpuOffsetMs = 0.0;
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
        } else if (fgNow && !directNow) {
            activePath.store(QC_PATH_PXY, std::memory_order_release);
        } else {
            activePath.store(QC_PATH_FENCE, std::memory_order_release);
        }
        if (m_log) {
            m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Mode -> %s (path=%s, al2Detected=%d, yield=%d)\n",
                  queueCutModeName(m),
                  queueCutPathName(activePath.load(std::memory_order_relaxed)),
                  al2On ? 1 : 0,
                  wantYield ? 1 : 0);
        }
    }

    // External SwapChain PrivateData Anti-Lag 2 state update (covers native, OptiScaler, and FakeNVAPI proxies).
    // When our native amdxc64.dll passive observer hook is installed, PrivateData alone NEVER locks QueueCut
    // (live AL2 runtime ticks decide); when unhooked, PrivateData acts as a zero-conflict fail-safe.
    void notifyExternalAl2State(bool privDataEnabled) {
        const bool prev = m_al2PrivDataActive.exchange(privDataEnabled, std::memory_order_acq_rel);
        if (!privDataEnabled) {
            m_idlePrivDataLogged.store(false, std::memory_order_relaxed);
        } else if (hookInstalled.load(std::memory_order_acquire) &&
                   !m_hookAl2Enabled.load(std::memory_order_acquire) &&
                   !m_idlePrivDataLogged.exchange(true, std::memory_order_relaxed) && m_log) {
            m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): SwapChain AL2 PrivateData present but no live amdxc64.dll AL2 ticks -> keeping QueueCut unlocked\n");
        }
        if (prev != privDataEnabled) {
            syncAl2StateAndContext();
        }
    }

    // Live runtime staleness check (called per real Present frame):
    // If AL2 ticks stop completely for >=60 presented real frames AND >=1500ms (e.g. live OptiScaler
    // LowLatencyOutput switch from AntiLag 2 -> FPS Limiter without explicit eMode=2), unlock QueueCut.
    // Loading screens (0 presents -> counter does not advance) and CP2077 pause menus (Update(NULL)
    // continues every frame -> m_lastAl2SeenTick stays fresh) never falsely trigger this timeout.
    bool tickAl2ActivityTimeout(uint64_t nowTickMs = 0ULL) {
        if (!hookInstalled.load(std::memory_order_acquire)) return false;
        if (!m_hookAl2Enabled.load(std::memory_order_acquire)) {
            m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            return false;
        }
        const uint64_t nowMs = (nowTickMs > 0ULL) ? nowTickMs : GetTickCount64();
        const uint64_t lastSeen = m_lastAl2SeenTick.load(std::memory_order_acquire);
        if (lastSeen == 0ULL || nowMs < lastSeen || (nowMs - lastSeen) < kAl2IdleTimeoutMs) {
            m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            return false;
        }
        const uint32_t idle = m_al2IdleFrames.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        if (idle < kAl2IdleTimeoutFrames) return false;
        m_al2IdleFrames.store(0u, std::memory_order_relaxed);
        m_hookAl2Enabled.store(false, std::memory_order_release);
        m_sawExplicitAl2V1.store(false, std::memory_order_release);
        if (m_log) {
            m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Anti-Lag 2 idle timeout (%u frames / %llums without ticks) -> QueueCut unlocked\n",
                  (unsigned)idle, (unsigned long long)(nowMs - lastSeen));
        }
        syncAl2StateAndContext();
        return true;
    }

    // Update live SwapChain/FG pipeline context:
    //   Rule 1 (Absolute Zero-Conflict): Whenever Anti-Lag 2 is active in the game (FFX-SC Sync/Async,
    //           Direct-SC, or FG=OFF), QueueCut stays 100% disabled & yields to Native Anti-Lag 2!
    //   Rule 2 (AL2 Absent):
    //           - FFX-SC + FG=ON -> Post-Present asymmetric pxy - margin shift (QC_PATH_PXY)
    //           - Direct-SC or FG=OFF -> Hardware GPU-fence controller (QC_PATH_FENCE)
    void setPipelineContext(bool fgActive, bool allowAsync, bool isDirectSc) {
        const bool prevFg = m_lastFgActive.exchange(fgActive, std::memory_order_acq_rel);
        m_lastAllowAsync.store(allowAsync, std::memory_order_release);
        m_isDirectSc.store(isDirectSc, std::memory_order_release);
        if (prevFg != fgActive) {
            m_pxyStableFrames = 0;
            m_pxyUnderflowStreak = 0;
            if (!fgActive) {
                m_pxySleepMs = 0.0;
                clearAdaptPxyState();
            }
        }

        const int curMode = mode.load(std::memory_order_acquire);
        const bool al2On  = gameAl2Enabled.load(std::memory_order_acquire);
        const bool wantYield = (curMode != QC_MODE_OFF) && al2On;
        const bool prevYield = yieldedToNativeAl2.exchange(wantYield, std::memory_order_acq_rel);

        if (curMode == QC_MODE_OFF) {
            m_pxySleepMs = 0.0;
            m_gpuOffsetMs = 0.0;
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NONE, std::memory_order_release);
            return;
        }

        if (wantYield) {
            m_pxySleepMs = 0.0;
            m_gpuOffsetMs = 0.0;
            m_pxyStableFrames = 0;
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
            if (!prevYield && !m_yieldLogged.exchange(true, std::memory_order_relaxed) && m_log) {
                m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Yielding to Native Anti-Lag 2 (AL2 detected, direct=%d fg=%d async=%d; QueueCut locked Off)\n",
                      isDirectSc ? 1 : 0, fgActive ? 1 : 0, allowAsync ? 1 : 0);
            }
        } else if (fgActive && !isDirectSc) {
            activePath.store(QC_PATH_PXY, std::memory_order_release);
        } else {
            m_pxySleepMs = 0.0;
            activePath.store(QC_PATH_FENCE, std::memory_order_release);
        }
    }

    // Check whether a given vtable[3] pointer is our own passive observer hook (so isNativeAmdAntiLag2Ext stays true!)
    bool isOurHookFn(void* fnPtr) const {
        return fnPtr != nullptr && fnPtr == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState);
    }

    // Attach passive observer vtable[3] hook onto IAmdExtAntiLagApi (discovered via SwapChain PrivateData or direct query).
    // Safe to call repeatedly; hooks only once per distinct vtable.
    // Passive-only guarantee: NEVER sends eMode=2 or swallows any call — strictly observes whether AL2 is enabled!
    bool attachExt(void* pExt, bool assumeGameAl2Enabled) {
        if (!pExt) return false;
        void** vt = *(void***)pExt;
        if (!vt || !vt[3]) return false;

        // Lock-free fast path on hot Presenter thread (G0) once already hooked
        if (hookInstalled.load(std::memory_order_acquire) &&
            vt[3] == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState) &&
            m_extAtomic.load(std::memory_order_relaxed) == pExt)
        {
            if (assumeGameAl2Enabled) {
                notifyExternalAl2State(true);
            }
            return true;
        }

        bool needSync = false;
        {
            std::lock_guard<std::mutex> lk(m_hookMtx);
            if (vt[3] == reinterpret_cast<void*>(&NoExcuseQC::hookUpdateAntiLagState)) {
                m_ext = pExt;
                m_extAtomic.store(pExt, std::memory_order_release);
                if (assumeGameAl2Enabled) {
                    m_al2PrivDataActive.store(true, std::memory_order_release);
                    needSync = true;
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
                needSync = true;

                if (assumeGameAl2Enabled) {
                    m_al2PrivDataActive.store(true, std::memory_order_release);
                }

                if (m_log) {
                    m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Hooked IAmdExtAntiLagApi::UpdateAntiLagState (ext=%p vt=%p orig=%p mode=%s privData=%d liveAl2=%d passiveObserver=1)\n",
                          pExt, vt, (void*)origFn, queueCutModeName(mode.load(std::memory_order_relaxed)),
                          assumeGameAl2Enabled ? 1 : 0,
                          m_hookAl2Enabled.load(std::memory_order_relaxed) ? 1 : 0);
                }
            }
        }
        if (assumeGameAl2Enabled && !m_hookAl2Enabled.load(std::memory_order_acquire) &&
            !m_idlePrivDataLogged.exchange(true, std::memory_order_relaxed) && m_log) {
            m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): SwapChain AL2 PrivateData present but no live amdxc64.dll AL2 ticks -> keeping QueueCut unlocked\n");
        }
        if (needSync) {
            syncAl2StateAndContext();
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
                restoreVtableLocked();
            }
            hookInstalled.store(false, std::memory_order_release);
            gameAl2Enabled.store(false, std::memory_order_release);
            m_al2PrivDataActive.store(false, std::memory_order_release);
            m_hookAl2Enabled.store(false, std::memory_order_release);
            m_sawExplicitAl2V1.store(false, std::memory_order_release);
            m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            m_idlePrivDataLogged.store(false, std::memory_order_relaxed);
            amdDelagBypassed.store(false, std::memory_order_release);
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
        tickAl2ActivityTimeout();
        setPipelineContext(fgActive, allowAsync, isDirectSc);

        if (!gameQueue) return;
        const int curMode = mode.load(std::memory_order_acquire);
        if (curMode == QC_MODE_OFF) return;
        if (gameAl2Enabled.load(std::memory_order_acquire) || yieldedToNativeAl2.load(std::memory_order_acquire)) return;
        // Signal GPU fence only for the AL2-absent GPU-fence path (Direct-SC or FG=OFF). FFX-SC + FG=ON + AL2=OFF uses
        // the post-Present asymmetric pxy - margin engine (QC_PATH_PXY) with zero extra GPU fence overhead!
        const bool wantFence = isDirectSc || !fgActive;
        if (!wantFence) return;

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
        float vrrWaitMs,
        int adaptK = 0)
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
            // Rule 1: AL2 Active -> Native AL2 owns the frame loop (zero post-Present sleep!)
            if (gameAl2Enabled.load(std::memory_order_acquire) || yieldedToNativeAl2.load(std::memory_order_acquire)) {
                m_pxySleepMs = 0.0;
                m_pxyStableFrames = 0;
                liveSleepMs.store(0.0f, std::memory_order_relaxed);
                liveActive.store(false, std::memory_order_release);
                activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
                return;
            }

            // Rule 2: FFX-SC + FG=ON + AL2=OFF -> Asymmetric pxy - margin closed-loop shift!
            activePath.store(QC_PATH_PXY, std::memory_order_release);

            // Detect live multiplier change (e.g., DFG step or manual 2x->6x): decay stale sleep & re-settle briefly
            const int multNow = m_lastMult.load(std::memory_order_relaxed);
            if (m_pxyLastMult != 0 && multNow != m_pxyLastMult) {
                m_pxySleepMs *= 0.50;
                m_pxyStableFrames = 0;
                m_pxyAutoTightenScore = 0;
                clearAdaptPxyState();
            }
            m_pxyLastMult = multNow;

            // Hard VRR coordination gate: when VRR cap is actively sleeping (>= 0.5ms), disable Pxy sleep
            if (vrrWaitMs >= 0.5f) {
                m_pxySleepMs = 0.0;
                m_pxyStableFrames = 0;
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

            if (baseDtMs >= 3.0 && baseDtMs <= 80.0) {
                if (m_pxyEmaPeriodMs <= 0.01) {
                    m_pxyEmaPeriodMs = baseDtMs;
                } else {
                    const double clampedDt = std::min(baseDtMs, m_pxyEmaPeriodMs * 1.50);
                    m_pxyEmaPeriodMs = m_pxyEmaPeriodMs * 0.88 + clampedDt * 0.12;
                }
            }

            // Compute mode-specific dynamic targetPxyMs (baseMargin + k * cpuJitter)
            double targetPxyMs = 2.20;
            const float gpuPctNow   = m_lastGpuUtilPct.load(std::memory_order_relaxed);
            const bool  gpuTrusted  = m_lastGpuProbeTrust.load(std::memory_order_relaxed) && (gpuPctNow > 1.0f);
            const bool  gpuStarving = gpuTrusted && (gpuPctNow < ((curMode == QC_MODE_AUTO) ? 82.0f : 80.0f));
            const bool  gpuHasRoom  = gpuTrusted && (gpuPctNow < ((curMode == QC_MODE_AUTO) ? 88.0f : 86.0f));
            const bool  validSample = (origProxyMs >= 0.0 && origProxyMs <= 45.0) &&
                                      (baseDtMs <= 0.0 || baseDtMs <= 80.0);

            // Fractional Adaptive MFG (K=2..6) zero-mean per-K pxy baseline compensation:
            // Alternating K (e.g. K=2 ~4.47ms vs K=3 ~2.68ms) creates a natural structural pxy step.
            // Center each K around the recency-weighted mean of recently active K values (<=24 frames;
            // linear recency decay smoothly fades out stale K values when staying on a single K) so
            // K=2<->K=3 alternation cancels without dragging average effProxyMs below targetPxyMs.
            const bool isAdaptK = (adaptK >= 2 && adaptK <= 6);
            double effProxyMs = origProxyMs;
            if (isAdaptK && validSample) {
                const uint64_t tick = ++m_pxyAdaptTick;
                if (m_pxyAdaptSeenTick[adaptK] == 0 || (tick - m_pxyAdaptSeenTick[adaptK]) > 60ULL) {
                    m_pxyAdaptEmaByK[adaptK] = origProxyMs;
                } else {
                    m_pxyAdaptEmaByK[adaptK] = m_pxyAdaptEmaByK[adaptK] * 0.85 + origProxyMs * 0.15;
                }
                m_pxyAdaptSeenTick[adaptK] = tick;

                double weightedSumK = 0.0;
                double weightTotal  = 0.0;
                int activeKCount = 0;
                for (int k = 2; k <= 6; ++k) {
                    if (m_pxyAdaptSeenTick[k] != 0) {
                        const uint64_t age = tick - m_pxyAdaptSeenTick[k];
                        if (age <= 24ULL) {
                            const double w = (double)(25ULL - age) / 25.0;
                            weightedSumK += m_pxyAdaptEmaByK[k] * w;
                            weightTotal  += w;
                            activeKCount++;
                        }
                    }
                }
                if (activeKCount >= 2 && weightTotal > 0.0) {
                    const double meanActiveK = weightedSumK / weightTotal;
                    const double kDeltaMs = std::clamp(m_pxyAdaptEmaByK[adaptK] - meanActiveK, -1.50, 1.50);
                    effProxyMs = std::clamp(origProxyMs - kDeltaMs, 0.0, 45.0);
                }
            }

            if (curMode == QC_MODE_CONSERVATIVE) {
                // Active across 2x-6x (where baseline pxy is often 2.2-4.1ms) while capping sleep fraction
                // tightly so GPU% and 1% Low stay virtually identical to Off.
                targetPxyMs = std::clamp(2.10 + 0.75 * m_pxyEmaCpuJitMs, 2.10, 4.00);
                autoEffectiveProfile.store(QC_MODE_CONSERVATIVE, std::memory_order_relaxed);
            } else if (curMode == QC_MODE_AGGRESSIVE) {
                targetPxyMs = std::clamp(1.20 + 0.60 * m_pxyEmaCpuJitMs, 1.20, 3.20);
                autoEffectiveProfile.store(QC_MODE_AGGRESSIVE, std::memory_order_relaxed);
            } else {
                // QC_MODE_AUTO: starts at 2.20ms, gently tightens toward 1.75ms after 24 healthy GPU-bound frames,
                // immediately relaxes up to 3.50ms on any underflow or GPU starvation!
                const bool autoUnderflow = isAdaptK ? (origProxyMs < 0.50 || m_pxyUnderflowStreak >= 2) : (origProxyMs < 1.00);
                if (!validSample) {
                    m_pxyAutoTightenScore = 0;
                } else if (autoUnderflow || gpuStarving) {
                    m_pxyAutoTightenScore = 0;
                    m_pxyAutoBaseMs = std::min(3.50, m_pxyAutoBaseMs + 0.35);
                } else if (!gpuHasRoom && effProxyMs >= m_pxyAutoBaseMs + 0.30 && origProxyMs <= 45.0) {
                    if (m_pxyAutoTightenScore < 60) m_pxyAutoTightenScore++;
                    if (m_pxyAutoTightenScore >= 24) {
                        m_pxyAutoBaseMs = std::max(1.75, m_pxyAutoBaseMs - 0.025);
                    }
                }
                targetPxyMs = std::clamp(m_pxyAutoBaseMs + 0.85 * m_pxyEmaCpuJitMs, 1.75, 4.50);
                autoEffectiveProfile.store((m_pxyAutoTightenScore >= 24) ? QC_MODE_AGGRESSIVE : QC_MODE_CONSERVATIVE,
                                           std::memory_order_relaxed);
            }
            livePxyTargetMs.store((float)targetPxyMs, std::memory_order_relaxed);
            liveSafetyMarginMs.store((float)targetPxyMs, std::memory_order_relaxed);

            // Asymmetric slew-rate PI update (decay cleanly on loading/PSO stall outliers > 45ms!)
            if (!validSample) {
                // Major stall / loading screen -> decay sleep so post-load frames never stall on stale sleep
                m_pxyStableFrames = 0;
                m_pxyUnderflowStreak = 0;
                m_pxySleepMs = (baseDtMs > 80.0 || origProxyMs > 80.0) ? 0.0 : (m_pxySleepMs * 0.50);
            } else {
                if (m_pxyStableFrames < 30) m_pxyStableFrames++;
                const bool warmupDone = (curMode != QC_MODE_AUTO) || (m_pxyStableFrames >= 6);
                const double deadband = (curMode == QC_MODE_AUTO) ? 0.20 : 0.15;
                const double errMs = effProxyMs - targetPxyMs;

                if (origProxyMs < 0.50) {
                    if (m_pxyUnderflowStreak < 10) m_pxyUnderflowStreak++;
                } else {
                    m_pxyUnderflowStreak = 0;
                }

                if (gpuStarving) {
                    // GPU utilization dropped below guard -> immediately release post-Present sleep!
                    if (m_pxySleepMs > 0.50) {
                        starveCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    const double dropMs = std::max(1.50, (84.0 - (double)gpuPctNow) * 0.28);
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs - dropMs);
                } else if (m_pxyUnderflowStreak >= 2) {
                    // Repeated deep underflow -> fast proportional collapse to protect base FPS & 1% Low
                    if (m_pxySleepMs > 0.50) {
                        starveCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs * 0.50 - 1.50);
                } else if ((!isAdaptK && origProxyMs < 0.85) || (isAdaptK && origProxyMs < 0.50)) {
                    // Underflow / Presenter or GPU queue nearly drained -> immediate fast backoff!
                    if (m_pxySleepMs > 0.50) {
                        starveCount.fetch_add(1, std::memory_order_relaxed);
                    }
                    const double dropMs = std::max(1.25, (targetPxyMs - origProxyMs) * 1.50);
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs - dropMs);
                } else if (curMode != QC_MODE_AGGRESSIVE && m_pxyEmaPeriodMs >= 4.0 && baseDtMs > m_pxyEmaPeriodMs * 1.35) {
                    // Single-frame hitch detected -> ease sleep slightly to protect 1% Low recovery
                    m_pxySleepMs *= 0.75;
                } else if (errMs < -deadband) {
                    // Fast downward trim to protect base FPS & 1% Low
                    m_pxySleepMs = std::max(0.0, m_pxySleepMs + std::max(errMs * 0.85, -3.00));
                } else if (warmupDone && errMs > deadband && !gpuHasRoom) {
                    // Gentle upward ramp ONLY after warmup & while GPU is genuinely saturated (or probe unavailable)
                    const double maxUp = (curMode == QC_MODE_AGGRESSIVE) ? 0.85
                                       : ((curMode == QC_MODE_AUTO) ? 0.55 : 0.45);
                    m_pxySleepMs += std::min(errMs * 0.22, maxUp);
                }
                const double rawPeriodMs = (baseDtMs >= 3.0 && baseDtMs <= 80.0)
                    ? baseDtMs : (origProxyMs + m_pxyEmaCpuMs + m_pxySleepMs);
                const double estPeriodMs = (m_pxyEmaPeriodMs >= 3.0)
                    ? std::min(rawPeriodMs, m_pxyEmaPeriodMs) : rawPeriodMs;
                const double capFrac = (curMode == QC_MODE_AGGRESSIVE) ? 0.80
                                     : ((curMode == QC_MODE_AUTO) ? 0.62 : 0.54);
                const double capAbs  = (curMode == QC_MODE_AGGRESSIVE) ? 35.0 : 28.0;
                const double maxSleepMs = std::clamp(estPeriodMs * capFrac - targetPxyMs, 0.0, capAbs);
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

        // FG=OFF path: reset Pxy state; if AL2 is NOT active, run GPU-fence controller here
        m_pxySleepMs = 0.0;
        m_pxyStableFrames = 0;
        clearAdaptPxyState();
        if (gameAl2Enabled.load(std::memory_order_acquire) || yieldedToNativeAl2.load(std::memory_order_acquire)) {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
            return;
        }
        if (gameQueue && vrrWaitMs < 0.5f) {
            activePath.store(QC_PATH_FENCE, std::memory_order_release);
            liveActive.store(true, std::memory_order_release);
            onGameInputTick();
        } else {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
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
        // Zero-Conflict Rule: whenever Anti-Lag 2 is active, NEVER run QueueCut on Direct-SC either!
        if (gameAl2Enabled.load(std::memory_order_acquire) || yieldedToNativeAl2.load(std::memory_order_acquire)) {
            liveActive.store(false, std::memory_order_release);
            liveSleepMs.store(0.0f, std::memory_order_relaxed);
            activePath.store(QC_PATH_NATIVE_AL2, std::memory_order_release);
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

    // Anti-Lag 2 Pause/ESC Menu 0x20 (kFlagEndOfFrame) dropout fallback (Issue #7):
    // Some games (e.g. Cyberpunk 2077) send v2 kFlagEndOfFrame (0x20) every gameplay frame while
    // Anti-Lag 2 is active, but stop sending 0x20 in pause/ESC menus while still calling
    // UpdateAntiLagState(NULL), causing amdxc64.dll Delag to sleep ~26 ms/frame (~35 real FPS).
    // Strict multi-signal guard prevents any false trigger on intentional FPS caps or GPU-bound scenes:
    //   - Enabled (`Al2PauseFix=1`), native AL2 active, gameAl2MaxFps == 0, FG ON, frameMs <= 100 ms
    //   - Known GPU utilization < 85% (and < 60% to arm), game previously sent 0x20 and NULL tick < 100 ms ago
    //   - Game's 0x20 absent >= 300 ms, NULL-tick driver sleep >= 8 ms & > 75% of frameMs, Present < 1 ms
    //   - 15 consecutive real frames to arm; yields immediately on first 0x20 or v1 mode change from game.
    bool evaluateAl2EndOfFrameDropout(
        double nowMs, bool al2Active, uint32_t maxFps, bool fgOn,
        double frameMs, double presentMs, float gpuPct,
        bool sawMark, double lastMarkMs, double lastTickMs, double nullSleepMs)
    {
        if (m_al2PauseResetReq.exchange(false, std::memory_order_acq_rel)) {
            m_missingRenderEndStreak = 0;
            if (al2PauseFallbackActive.exchange(false, std::memory_order_acq_rel) && m_log) {
                m_log("[RDNA-MLFG] AL2-PAUSE-FIX: Game resumed 0x20/v1 -> fallback yielded immediately (injected=%llu)\n",
                      (unsigned long long)al2PauseFallbackCount.load(std::memory_order_relaxed));
            }
            return false;
        }
        const bool usable = al2PauseFixEnabled.load(std::memory_order_acquire)
            && al2Active && (maxFps == 0u)
            && fgOn && (frameMs > 0.0 && frameMs <= 100.0)
            && (gpuPct > 1.0f && gpuPct < 85.0f)
            && sawMark && (nowMs - lastTickMs) >= 0.0 && (nowMs - lastTickMs) < 100.0;
        if (!usable) {
            m_missingRenderEndStreak = 0;
            if (al2PauseFallbackActive.exchange(false, std::memory_order_acq_rel) && m_log) {
                m_log("[RDNA-MLFG] AL2-PAUSE-FIX: 0x20 fallback deactivated (al2=%d maxFps=%u fg=%d gpu=%.0f%%)\n",
                      al2Active ? 1 : 0, maxFps, fgOn ? 1 : 0, gpuPct);
            }
            return false;
        }
        if (!al2PauseFallbackActive.load(std::memory_order_acquire)) {
            const bool stuck = (nowMs - lastMarkMs) >= 300.0
                && (nullSleepMs >= 8.0) && (nullSleepMs > 0.75 * frameMs)
                && (presentMs < 1.0) && (gpuPct < 60.0f);
            m_missingRenderEndStreak = stuck ? (m_missingRenderEndStreak + 1u) : 0u;
            if (m_missingRenderEndStreak < 15u) {
                return false;
            }
            if (!al2PauseFallbackActive.exchange(true, std::memory_order_acq_rel) && m_log) {
                m_log("[RDNA-MLFG] AL2-PAUSE-FIX: ESC/pause 0x20 dropout verified (markAge=%.0fms sleep=%.1fms frame=%.1fms pxy=%.2fms gpu=%.0f%%) -> injecting safe 0x20 fallback\n",
                      nowMs - lastMarkMs, nullSleepMs, frameMs, presentMs, gpuPct);
            }
        }
        return true;
    }

    bool maybeInjectAl2EndOfFrameFallback(bool fgOn, double frameMs, double presentMs, float gpuPct) {
        if (!al2PauseFixEnabled.load(std::memory_order_acquire)) return false;
        const bool al2On = gameAl2Enabled.load(std::memory_order_acquire) &&
                           !amdDelagBypassed.load(std::memory_order_acquire);
        const uint32_t maxFps = gameAl2MaxFps.load(std::memory_order_acquire);
        const bool sawMark = m_al2SawMark.load(std::memory_order_acquire);
        if (!sawMark && !al2PauseFallbackActive.load(std::memory_order_relaxed)) return false;
        const double qpcMs = (m_qpcFreq.QuadPart > 0) ? ((double)m_qpcFreq.QuadPart / 1000.0) : 10000.0;
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        const double nowMs      = (double)nowQpc.QuadPart / qpcMs;
        const double lastMarkMs = (double)m_al2LastMarkQpc.load(std::memory_order_acquire) / qpcMs;
        const double lastTickMs = (double)m_al2NullTickQpc.load(std::memory_order_acquire) / qpcMs;
        const double nullSlpMs  = (double)m_al2NullSleepMs.load(std::memory_order_acquire);
        if (!evaluateAl2EndOfFrameDropout(nowMs, al2On, maxFps, fgOn, frameMs, presentMs, gpuPct,
                                          sawMark, lastMarkMs, lastTickMs, nullSlpMs)) {
            return false;
        }
        void* ext = m_al2MarkExt.load(std::memory_order_acquire);
        if (!ext) ext = m_extAtomic.load(std::memory_order_acquire);
        if (!ext || !m_origUpdateFn) return false;
        alignas(16) uint8_t pkt[0xB0] = {};
        *(uint32_t*)(pkt + 0x00) = 0xB0u;
        *(uint32_t*)(pkt + 0x04) = 2u;
        *(uint32_t*)(pkt + 0x08) = kFlagEndOfFrame;
        HRESULT hr = callOriginal(ext, pkt);
        if (SUCCEEDED(hr)) {
            al2PauseFallbackCount.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

private:
    static inline std::atomic<NoExcuseQC*> s_activeInstance{nullptr};

    uint32_t              m_missingRenderEndStreak = 0;
    std::atomic<bool>     m_al2SawMark{false};
    std::atomic<bool>     m_al2PauseResetReq{false};
    std::atomic<void*>    m_al2MarkExt{nullptr};
    std::atomic<int64_t>  m_al2LastMarkQpc{0};
    std::atomic<int64_t>  m_al2NullTickQpc{0};
    std::atomic<float>    m_al2NullSleepMs{0.0f};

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
    std::atomic<bool>     m_al2PrivDataActive{false};
    std::atomic<bool>     m_hookAl2Enabled{false};
    std::atomic<bool>     m_sawExplicitAl2V1{false};
    std::atomic<uint64_t> m_lastAl2SeenTick{0};
    std::atomic<uint32_t> m_al2IdleFrames{0};
    std::atomic<bool>     m_idlePrivDataLogged{false};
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
    double                m_pxyAutoBaseMs = 2.20;
    double                m_pxyEmaCpuMs = 0.0;
    double                m_pxyEmaCpuJitMs = 0.35;
    double                m_pxyEmaPeriodMs = 0.0;
    int                   m_pxyAutoTightenScore = 0;
    int                   m_pxyStableFrames = 0;
    int                   m_pxyUnderflowStreak = 0;
    int                   m_pxyLastMult = 0;
    double                m_pxyAdaptEmaByK[7]{};
    uint64_t              m_pxyAdaptSeenTick[7]{};
    uint64_t              m_pxyAdaptTick = 0;

    void clearAdaptPxyState() {
        for (int k = 0; k < 7; ++k) {
            m_pxyAdaptEmaByK[k] = 0.0;
            m_pxyAdaptSeenTick[k] = 0;
        }
        m_pxyAdaptTick = 0;
    }

    void syncAl2StateAndContext() {
        const bool hooked = hookInstalled.load(std::memory_order_acquire);
        const bool al2On = hooked
            ? m_hookAl2Enabled.load(std::memory_order_acquire)
            : m_al2PrivDataActive.load(std::memory_order_acquire);
        const bool prevAl2 = gameAl2Enabled.exchange(al2On, std::memory_order_acq_rel);
        if (!al2On && prevAl2) {
            m_yieldLogged.store(false, std::memory_order_relaxed);
            if (m_log) {
                m_log("[RDNA-MLFG] NoExcuse-QC (QueueCut): Anti-Lag 2 no longer active -> QueueCut unlocked (mode=%s)\n",
                      queueCutModeName(mode.load(std::memory_order_relaxed)));
            }
        }
        setPipelineContext(
            m_lastFgActive.load(std::memory_order_acquire),
            m_lastAllowAsync.load(std::memory_order_acquire),
            m_isDirectSc.load(std::memory_order_acquire));
    }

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
        m_pxyEmaPeriodMs = 0.0;
        m_pxyAutoTightenScore = 0;
        m_pxyStableFrames = 0;
        m_pxyUnderflowStreak = 0;
        m_pxyLastMult = 0;
        clearAdaptPxyState();
        const int curMode = mode.load(std::memory_order_relaxed);
        m_targetBacklogMs = (curMode == QC_MODE_AGGRESSIVE) ? 0.25
                          : (curMode == QC_MODE_CONSERVATIVE ? 1.40 : 1.20);
        m_pxyAutoBaseMs = (curMode == QC_MODE_AGGRESSIVE) ? 1.20
                        : (curMode == QC_MODE_CONSERVATIVE ? 2.10 : 2.20);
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
        const float fenceGpuPct   = m_lastGpuUtilPct.load(std::memory_order_relaxed);
        const bool  fenceGpuTrust = m_lastGpuProbeTrust.load(std::memory_order_relaxed) && (fenceGpuPct > 1.0f);
        const bool  fenceCpuBound = fenceGpuTrust && (curMode == QC_MODE_AUTO) && (fenceGpuPct < 82.0f);
        const bool  fenceStarving = fenceGpuTrust && (curMode == QC_MODE_AUTO) && (fenceGpuPct < 78.0f);

        if (vrrPacingActive || fenceStarving) {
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

            if (errMs > 0.12 && !fenceCpuBound) {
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

    // 100% Passive Observer Hook on IAmdExtAntiLagApi::UpdateAntiLagState (vtable[3]):
    // NEVER sends eMode=2, NEVER swallows ticks, NEVER alters arguments — strictly observes whether
    // the game has Anti-Lag 2 active so QueueCut stays completely out of the way (zero conflict)!
    static HRESULT STDMETHODCALLTYPE hookUpdateAntiLagState(void* pThis, void* pData) {
        NoExcuseQC* self = s_activeInstance.load(std::memory_order_acquire);
        if (!self || !self->m_origUpdateFn) {
            return S_OK;
        }

        // Case 1: Per-frame input-polling tick (pData == nullptr)
        if (pData == nullptr) {
            self->m_lastAl2SeenTick.store(GetTickCount64(), std::memory_order_release);
            self->m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            if (!self->m_sawExplicitAl2V1.load(std::memory_order_acquire) &&
                !self->m_hookAl2Enabled.load(std::memory_order_acquire))
            {
                self->m_hookAl2Enabled.store(true, std::memory_order_release);
                self->syncAl2StateAndContext();
            }
            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            HRESULT hr = self->m_origUpdateFn(pThis, nullptr);
            QueryPerformanceCounter(&t1);
            const double qpcMs = (self->m_qpcFreq.QuadPart > 0) ? ((double)self->m_qpcFreq.QuadPart / 1000.0) : 10000.0;
            const double slpMs = std::max(0.0, (double)(t1.QuadPart - t0.QuadPart) / qpcMs);
            self->m_al2NullSleepMs.store((float)slpMs, std::memory_order_release);
            self->m_al2NullTickQpc.store(t1.QuadPart, std::memory_order_release);
            return hr;
        }

        // Case 2: Inspect versioned packet header (uiSize, uiVersion)
        const uint32_t uiSize = *(const uint32_t*)pData;
        const uint32_t uiVer  = *((const uint32_t*)pData + 1);

        if (uiVer == 1u && uiSize >= sizeof(Al2ApiDataV1)) {
            const auto* v1 = reinterpret_cast<const Al2ApiDataV1*>(pData);
            const bool en = (v1->eMode == 1u);
            self->m_sawExplicitAl2V1.store(true, std::memory_order_release);
            self->gameAl2MaxFps.store(v1->maxFPS, std::memory_order_release);
            {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                self->m_al2LastMarkQpc.store(now.QuadPart, std::memory_order_release);
                self->m_al2PauseResetReq.store(true, std::memory_order_release);
            }
            if (en) {
                self->m_lastAl2SeenTick.store(GetTickCount64(), std::memory_order_release);
                self->m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            } else {
                // Explicit eMode=2 from the game means the user turned Anti-Lag 2 OFF in-game!
                self->m_al2PrivDataActive.store(false, std::memory_order_release);
                self->m_al2IdleFrames.store(0u, std::memory_order_relaxed);
            }
            const bool prevHook = self->m_hookAl2Enabled.exchange(en, std::memory_order_acq_rel);
            if (prevHook != en || self->gameAl2Enabled.load(std::memory_order_acquire) != en) {
                self->syncAl2StateAndContext();
            }
            return self->m_origUpdateFn(pThis, pData);
        }

        if (uiVer == 2u && uiSize >= sizeof(Al2ApiDataV2)) {
            const auto* v2 = reinterpret_cast<const Al2ApiDataV2*>(pData);
            if ((v2->flags & kFlagEndOfFrame) != 0u) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                self->m_lastRenderEndQpc.store(now.QuadPart, std::memory_order_release);
                self->m_al2MarkExt.store(pThis, std::memory_order_release);
                self->m_al2LastMarkQpc.store(now.QuadPart, std::memory_order_release);
                self->m_al2SawMark.store(true, std::memory_order_release);
                self->m_al2PauseResetReq.store(true, std::memory_order_release);
                self->m_lastAl2SeenTick.store(GetTickCount64(), std::memory_order_release);
                self->m_al2IdleFrames.store(0u, std::memory_order_relaxed);
                self->renderEndCount.fetch_add(1, std::memory_order_relaxed);
            }
            if ((v2->flags & kFlagInputIdx) != 0u) {
                self->v2InputTickCount.fetch_add(1, std::memory_order_relaxed);
                self->m_lastAl2SeenTick.store(GetTickCount64(), std::memory_order_release);
                self->m_al2IdleFrames.store(0u, std::memory_order_relaxed);
                if (!self->m_sawExplicitAl2V1.load(std::memory_order_acquire) &&
                    !self->m_hookAl2Enabled.load(std::memory_order_acquire))
                {
                    self->m_hookAl2Enabled.store(true, std::memory_order_release);
                    self->syncAl2StateAndContext();
                }
            }
            return self->m_origUpdateFn(pThis, pData);
        }

        return self->m_origUpdateFn(pThis, pData);
    }
};

} // namespace mfg
