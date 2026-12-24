# NoExcuse-FG __TAG__ — `dev` Preview Build (RDNA 4 3x–6x Flip Meter Bypass & No-HUDLess Shadow/Hand Artifact Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.5`):** Fixes both remaining RDNA 4 (`RX 9060 XT`) issues reported in *Cyberpunk 2077* (#7): **(1)** bypasses AMD's 2x-hardcoded RDNA 4 Hardware Flip Meter (`SetPresentPace`) whenever live multiplier `>= 3` so `3x–5x` extra frames stop dropping/clumping behind `G0` (while keeping `2x` native HW Flip Meter pacing untouched), and **(2)** eliminates `8×4` blocky dark shadow & hand/leg edge artifacts in `HUDLess=NO` (`PSO_T50_CUSTOM` & `pass190_nohud_post`). Includes all `preview.1–preview.4` fixes (`2x` GPU-phase alignment, `3x` high-FPS `fifo=2` phase recovery #3, persistent `AUTO-HUDLESS-GUARD`, OptiScaler Anti-Lag 2 keepalive & auto-save). Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.5` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Fix RDNA 4 `3x–5x` Dropped & Clumped Frames via Hardware Flip Meter 3x+ Bypass (`src/mfg_swapchain.h`, #7)
- **Root Cause:** In AMD's official FSR 4.0.2 SwapChain v2 (`RVA 0x103E18`), RDNA 4's driver Hardware Flip Meter (`pFlipMeter->SetPresentPace`) returns `S_OK`, causing AMD's Presenter Thread (`RVA 0x0FF86E`) to skip its CPU `WaitForFence + waitUntil` loop and hold `G0` inside KMD for a 2x-hardcoded `T/2` (`14–19 ms`). While ideal for `2x` (`0.26–0.45 ms` frame-time jump), in `3x–5x` this trapped our `G1..G3` sub-frames behind `G0` (dropping `G1` as `NA` in `4x/5x` and clumping `G1/G2` at `0.18 ms` after `G0`).
- **Fix:** Added a live-multiplier-aware inline trampoline at `RVA 0x103E18` (`FlipMeter3x+Bypass=OK`):
  - **`mult == 2`:** Keeps RDNA 4 Hardware Flip Meter 100% active.
  - **`mult >= 3` (`3x–6x` / `Auto 3x+`):** Returns `E_FAIL` (`0x80004005`) to cleanly fall through to AMD's built-in CPU `WaitForFence + waitUntil` using our uniform `1/N` `*outDelay0` / `*outDelay1` pacing (matching RDNA 3's uniform `3x–6x` scanout).

### 2. Fix `8×4` Blocky Shadow & Hand/Leg Artifacts in No-HUDLess Mode (`tools/gen_mfg_pass190.cpp`, #7)
- **Per-Pixel 3D Mismatch & Thin-Stroke Guards (`applyNoHudlessUiFix` / `applyUiFixPost`):** Eliminated the `8×4` wave-flood bug where `WaveActiveAnyTrue(max(d0_3d, d1_3d) > 0.085)` let clean concrete pixels outside a shadow enter the `k = 1..6` (`±2/±4/±6 px`) swaying-UI search and stamp horizontal shadow stripes onto concrete. Restricted `k > 0` probes to genuine two-sided thin strokes (`twoSidedStroke`), blocked broad dark cast shadows (`broadDarkShadow`), and guarded the inter-letter gap cleaner against punching bright concrete holes inside cast shadows.
- **Stock-Parity `t = 0.50` Neural Mask (`PSO_T50_CUSTOM`):** Removed the coarse 1/4-res `k0/k1` occlusion override at `t == 0.50` (`abs(DELTA_T) > 0.02f` only) so `2x` trusts AMD's native neural mask weights during dashes and RT-on running, and fixed single-sided `vSpVec` when `ok0 != ok1`.
- **Tighter Static-Panel Pinning & Ghost Contamination Check (`detectNoHudlessPin` / `pass190_nohud_post`):** Restricted `sBox` to genuinely static 2D HUD panels (`vFlowPx < 1.35*resScale`, `dStatic < 0.032`), prevented `sEdge` false pins on fast-moving 3D concrete adjacent to shadows, and gated `rejectGhostPost` writes on actual ghost contamination so moving first-person hands/legs are never overwritten.
- Added isolated DX12 pixel-readback regression tests **`CASE 25` (`cp2077_nohudless_shadow_2x_fidelity`)** and **`CASE 26` (`cp2077_nohudless_shadow_3x_fidelity`)** (`0/6000` dark blocks on concrete, `0/11520` bright holes in shadow).

### 3. Included from `preview.1–preview.4`
- **`2x` GPU-Phase Alignment (`ema2xG0LateMs`) & `CASE 24` (#7):** Eliminates `2x` RT-off late-G0 clumping stutter.
- **Persistent `AUTO-HUDLESS-GUARD` & OptiScaler Auto-Async / Auto-Save / Anti-Lag 2 Keepalive (`0x0C + 0x04`).**
- **`3x` High-FPS / `fifo=2` Inverted-Phase Recovery & `CASE 23` (#3):** Eliminates repeated `Suppressed false-positive inverted-phase loop` spam.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6-preview.5` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`26/26`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
