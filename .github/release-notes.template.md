# NoExcuse-FG __TAG__ — `dev` Preview Build (FFX-SC Late-G0 Pacing, Direct-SC Pause/Spacing & 3x VRR Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.4`):** Adds **FFX-SC late-`G0` deadline tightening** (#2 *Death Stranding 2* RX 9060 XT `Async=OFF` + Anti-Lag 2 `0.25–0.42 ms` `G_{N-2}->R_n` double-flip clumping fix), on top of the `preview.2` `DirectProxySwapChain` fixes and `preview.1` `3x` VRR inverted-phase fix (#3). Fully reuses existing `v1.5.6–v1.5.9.4` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.4` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.4)

### 1. Fix FFX-SC Late-`G0` `G_{N-2} -> R_n` `0.25–0.42 ms` Double-Flip Clumping (`src/mfg_swapchain.h`, #2)
- **Root Cause Fixed:** On `FFX-SC` titles running `Async=OFF` with Anti-Lag 2 active (e.g., *Death Stranding 2* on RX 9060 XT), `G0` can arrive `2.5–5.0 ms` after the nominal `prevR + amdStep` target (`dtR2G0 = 5.4–9.9 ms` at `3x–6x`). `CASE 1` previously paced `G1..G_{N-2}` using the full `amdStep` and `tG0 + amdD1` ceiling, overrunning AMD Presenter's actual `prevR + amdBase` deadline for `R_n` and collapsing `G_{N-2} -> R_n` to `0.26–0.42 ms` (elevated P99 jitter and 2-frame `fifo` oscillation).
- **Late-`G0` Deadline Tightening (`effD1`):** When `G0` arrives late (`dtR2G0 > amdStep + 0.50 ms`) with sufficient remaining frame budget (`amdBase > dtR2G0 + max(2.0 ms, (extraCnt + 1) * 1.15 ms)`), `CASE 1` tightens `effD1 = min(amdD1, amdBase - dtR2G0)` and evenly distributes `G1..G_{N-2}` across `[tG0, prevR + amdBase]`.
- **Zero Impact Elsewhere:** Completely inactive on healthy frames (`dtR2G0 <= amdStep + 0.50 ms`), post-hitch/inverted frames, `2x`, and `DirectProxySwapChain` (`0.00 ms` GPU delta, `0 B` VRAM delta).

### 2. Fix `DirectProxySwapChain` Menu/Pause `503 ms` (`2.0 FPS`) Livelock & `R_n -> G0` Double-Flip Stutter (`src/mfg_swapchain.h`)
- **Pause/Menu Livelock Fixed:** When transitioning from `FG=ON` to `FG=OFF` (pause menu) with pending jobs in `asyncQueue`, `presentCommon()` previously called `pauseAndDrainAsyncPacer(false)`, leaving `asyncQueue` non-empty while `asyncPacerLoop()` only signaled `asyncIdleEvt` when `asyncQueue.empty()`. This caused `WaitForSingleObject(asyncIdleEvt, 500)` to time out on every present (`503 ms` / `2.0 FPS`), keeping `nowTick - lastFgDispatchTick >= 500` permanently true even after resuming gameplay. `asyncPacerLoop()` now signals `asyncIdleEvt` whenever paused or empty, and `!fgActive` cleanly calls `pauseAndDrainAsyncPacer(true)`.
- **Zero-Backlog `R_n -> G0` Minimum Sub-Frame Spacing:** Enforces a minimum `0.85 * min(subTicks, asyncLastSubTicks)` (capped at `12 ms`) spacing before `G0_{N+1}` when zero completed GPU backlog exists (`readyGenInQ == 0`), and anchors `G1..R_n` targets to the actual `G0` flip timestamp (`g0AnchorQpc`). Eliminates `0.31–2.36 ms` double-flip sawtooth during base frametime speedups with zero added latency under backlog.
- **Live Verification (*Vodka 0.9.0* PS5 Pro, RX 7800 XT `2560×1440 @ 240 Hz`):** `36 min` continuous `MLFG 5X` (`Base 30.9 / 1%L 29.9` → **`Out 154.7 FPS`**, **`1%L 133.0 FPS`**, **`0.1%L 94.0 FPS`**, **`P99 7.52 ms`**, **`Jitter 0.26 ms`**), `6X` `207.2 FPS (0.37 ms jitter)`, `4X` `146.6 FPS (0.52 ms jitter)`, `0` pause stalls, `slotDrop=0`, `fifoSkip=0`.

### 3. Fix False-Positive `3x` Inverted-Phase Loop Under VRR / Target FPS Cap (`src/mfg_swapchain.h`, #3)
- **Root Cause Fixed:** Under `3x` with a VRR or Target FPS cap (e.g., `Auto Target = 180 FPS` or `VRR Manual = 144 Hz`), normal in-phase frames sleep `vrrWaitMs` in the VRR limiter before `G0`, making raw `dtR2G0 ≈ rem` and `gapG2R < 0.90 ms`. The inverted-phase detector misclassified this as inverted `G0/R` phase and triggered `phaseSkipNextGen` + hard `pacerReset=2` every 2 base frames, causing severe temporal judder/strobing in motion.
- **VRR-Aware Phase Detection:** Subtracts active VRR wait (`max(emaVrrWaitMs, vrrWaitMs)`) from `dtR2G0` when `vrrWait >= 0.5 ms` before evaluating `invertedSig`.
- **Self-Verifying Circuit Breaker:** Detects empty-FIFO follow-ups or unhealed retries within 8 bursts after `phaseSkipNextGen` and automatically suppresses false-positive loops (resetting after 4 healthy bursts) while preserving real 1-frame self-healing on genuine loading/stall phase inversions.
- **Zero Impact Elsewhere:** `0.00 ms` GPU delta, `0 B` VRAM delta; `2x`, `Direct-SwapChain`, `OptiScaler DLSSG`, and uncapped `VRR=OFF` paths remain untouched.

### 4. New Isolated DX12 Regression Tests (`tests/test_cross_engine_stress.cpp`)
- Added **`CASE 20` (`3x_vrr_cap_no_inverted_phase_loop`)**: FFX-SwapChain `3X` + `ManualVrrHz=144` + `AntiGhost=1` + `HUDLess=YES` + `Async=OFF` verifying `MFG LIVE 3x`, `invCount <= 1`, and `devRem=0x00000000`.
- Added **`CASE 21` (`direct_sc_fgoff_pause_no_500ms_stall`)**: 3-buffer `DirectProxySwapChain` `3X` FG=ON → FG=OFF (pause) → FG=ON resume verifying zero `500 ms` livelock (`maxOff < 150 ms`, `maxResume < 150 ms`) and `devRem=0x00000000`.
- Added **`CASE 22` (`ffx_sc_async_off_6x_no_g2r_clump`)**: FFX-SwapChain `6X` + `AutoVrrCap=2` + `DisableHudless=1` + `HudFix=0` + `DepthAware/FgGuard/AntiGhost=1` + `Async=OFF` verifying `MFG LIVE 6x`, zero stalls, zero inverted-phase loops, and `devRem=0x00000000`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.5-preview.3` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`22/22`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
