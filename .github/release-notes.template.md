# NoExcuse-FG __TAG__ — DirectProxySwapChain Pacing/Sync Overhaul, Async Prewarmer & Cross-Game Fixes

> [!NOTE]
> **Performance & Stability Release (__TAG__ vs v1.5.8):** Fixes the root causes of `DirectProxySwapChain` >2× GPU-bound frame drops & 1% low collapse (live VODKA 3× test: **Out 1% Low `38.8 → 76.8 FPS` (+98%), Out P99 `25.76 → 13.02 ms`**, texture evictions `122 → 0`), eliminates `31–35 ms` `HUD-FIX` / `PSO_T50_ANTIGHOST` compile hitches, and ships cross-game DFG/Guard/VRR/telemetry fixes. Zero shader pack generator changes — existing `v1.5.6–v1.5.8` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.8)

### 1. `DirectProxySwapChain` Synchronization, FIFO & Pacer Overhaul (`src/mfg_swapchain.h`)
- **Strict FIFO Matching (Fixes ~20.7% Steal/Drop):** `presentCommon()` now consumes the oldest paired `G` entry in FIFO order instead of scanning backward and erasing pipelined Frame `N+1` entries; double-real / skipped `G0` frames stay 1:1 locked without drift, and `presCl` redirection state is tracked per proxy slot (`directProxyBufRedirected[16]`).
- **Eliminates `proxyCount=2` Same-Frame GPU Round-Trip Stall:** Decoupled `proxyStageFence` tracking (`proxyStageWasRedirected[]`, `proxyStageFrameSeq[]`, `directProxyStageFence[16]`) stops `directGameQueue -> directStagingQueue -> directGameQueue` serialization on Frame `N`'s own `G0`; non-redirected fallback CLs wait per-slot inside `hook_DirectQueueExecCl`.
- **Safe Per-Slot Staging Ownership & WAR Barriers:** Replaced unchecked `WAIT_TIMEOUT` overwrites with explicit `g0StageInUse`/`realStageInUse` + RAII `StageSlotReleaseGuard` + GPU-side `Wait` on `g_mfg.fence` and `hudComputeFence` before staging reuse.
- **Cross-Queue `job.stageTex` & Locked Drain Safety:** Orders `hudComputeQ` strictly after `dedicatedPresentQ`'s `G0` blit (`g0PresentFv`) on `job.stageTex`, locks `presentQueueMtx` + drains `hudComputeQ` when `hudDescLayers` rebuilds, and adds `drainHudComputeQueueGpu()` to `ResizeBuffers*` / teardown.
- **GPU-Bound Variance Pacer Fix:** Counts only GPU-completed queued `G0` jobs (`readyGenInQ`) before compressing `paceScale` (`840/920/990`) and blends `baseGpuT` modestly toward `mx2` (capped at `+12%`) when GPU-bound (`>= 80%`).
- **Compact Diagnostics:** Added `holds=`, `unpR=`, `slotDrop=`, and `fifoSkip=` counters to `MFG LIVE` log lines.

### 2. Async Prewarmer & Freeze Elimination (`src/mfg_swapchain.h`)
- Added missing `PSO_T50_ANTIGHOST` to `pass190PrewarmProc` and prioritized it + `PSO_T50_CUSTOM` immediately after the active multiplier variants.
- Prewarms `HUD-FIX cs_5_0` asynchronously on the background prewarmer thread instead of blocking `asyncPacerLoop` / Presenter (`31–35 ms` stall fixed).
- Gently paces background PSO compiles (`40–45 ms` yield, `150 ms` before optional Z/D variants).

### 3. Cross-Game Pacing, DFG, Guard & Telemetry Fixes (`src/mfg_swapchain.h`, `src/mfg_telemetry.h`, `src/wrapper.cpp`, `scripts/install_game.ps1`)
- **DFG `VrrMode=OFF` High-GPU Step-Down:** Allows DFG to step down when persistently overshooting target (`>= 112%`) even when `gpuUtil >= 90%`.
- **Faster Exact-Zero `AUTO-HUDLESS-GUARD`:** Detaches persistently all-zero `HUDLess` textures after warmup (`seq >= 60 && rgb1Lit == 0`) without waiting ~4,500 frames for `maxFlow`.
- **VRR False-Positive `MFG-STALL` Guard:** Skips stall log/reset when `dtMs` is VRR-wait dominated (`gameEngineMs < 4.0`).
- **Periodic `DROP-SPIKE` Summary:** After the first 30 spikes, logs 1 per 100 suppressed spikes instead of going blind.
- **Telemetry / Logging / UTF-8 INI:** Reports direct `IAmdExtAntiLagApi` fallback as `DIRECT/FALLBACK`, adds `AntiGhost=ON/OFF` to benchmark header, removes false `(HDR10 PQ)` / duplicate `(SDR)` format labels, uses live multiplier in `PACING REPORT` + adds `mult` column to `pacing.csv` (and deletes stale `%LOCALAPPDATA%\RDNA3-MLFG\pacing.csv` when `EnablePacingStats=0`), anchors `[GPU-SUMMARY]` only after `GetFrameStatistics()` baseline exists, preserves `NeuralScale=100`, logs `far=INF` for infinite depth, fixes Zero-Touch host wording, and writes `rdna3_mlfg.ini` as UTF-8 (no BOM) in `install_game.ps1`.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Live VODKA 3× (Faz 1A) | `2560×1440 @ 240Hz`: Out 1% Low **`38.8 → 76.8 FPS` (+98%)**, P99 **`25.76 → 13.02 ms`**, Jitter **`1.43 → 1.07 ms`**, evictions **`122 → 0`** | **PASS** |
| Cross-Engine Stress (`CASE 16–19`) | `standalone_direct_sc_larp_4x`, `depth_aware_disocclusion_4x`, `hogwarts_hudfix_ring8_sync_4x`, `direct_sc_reset1_double_real_4x` (`devRem=0x00000000`) | **4/4 PASS** |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9` | **AUDIT PASS** |
| Installer Script Syntax | `scripts/install_game.ps1` PowerShell AST parse (`0` errors) | **PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
