# NoExcuse-FG __TAG__ — `dev` Preview Build (3x VRR/Target Cap Inverted-Phase Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.4`):** Fixes the false-positive `Detected inverted G0/R phase` self-heal loop affecting **`3x` / `Auto -> 3x`** under VRR or Target FPS caps (Issue #3, confirmed on RDNA 4 RX 9060 XT in *Pragmata*). Fully reuses existing `v1.5.6–v1.5.9.4` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.4` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.4)

### 1. Fix False-Positive `3x` Inverted-Phase Loop Under VRR / Target FPS Cap (`src/mfg_swapchain.h`, #3)
- **Root Cause Fixed:** Under `3x` with a VRR or Target FPS cap (e.g., `Auto Target = 180 FPS` or `VRR Manual = 144 Hz`), normal in-phase frames sleep `vrrWaitMs` in the VRR limiter before `G0`, making raw `dtR2G0 ≈ rem` and `gapG2R < 0.90 ms`. The inverted-phase detector misclassified this as inverted `G0/R` phase and triggered `phaseSkipNextGen` + hard `pacerReset=2` every 2 base frames, causing severe temporal judder/strobing in motion.
- **VRR-Aware Phase Detection:** Subtracts active VRR wait (`max(emaVrrWaitMs, vrrWaitMs)`) from `dtR2G0` when `vrrWait >= 0.5 ms` before evaluating `invertedSig`.
- **Self-Verifying Circuit Breaker:** Detects empty-FIFO follow-ups or unhealed retries within 8 bursts after `phaseSkipNextGen` and automatically suppresses false-positive loops (resetting after 4 healthy bursts) while preserving real 1-frame self-healing on genuine loading/stall phase inversions.
- **Zero Impact Elsewhere:** `0.00 ms` GPU delta, `0 B` VRAM delta; `2x`, `Direct-SwapChain`, `OptiScaler DLSSG`, and uncapped `VRR=OFF` paths remain untouched.

### 2. New Isolated DX12 Regression Test (`tests/test_cross_engine_stress.cpp`)
- Added **`CASE 20` (`3x_vrr_cap_no_inverted_phase_loop`)**: FFX-SwapChain `3X` + `ManualVrrHz=144` + `AntiGhost=1` + `HUDLess=YES` + `Async=OFF` verifying `MFG LIVE 3x`, `invCount <= 1`, and `devRem=0x00000000`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.5-preview.1` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`20/20`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
