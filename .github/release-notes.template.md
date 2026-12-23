# NoExcuse-FG __TAG__ — `dev` Preview Build (2x Shadow Artifact & Pacing Fix, Auto-HUDLess Guard & 3x Phase Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.5`):** Fixes **2x blocky shadow edge artifacts** (`detectNoHudlessPin` / `applyNoHudlessUiFix` single-sided splat sign inversion) and **2x late-G0 clumping stutter** (`ema2xG0LateMs` GPU-Phase Alignment) reported on RDNA 4 (`RX 9060 XT`) in *Cyberpunk 2077* (#7), keeps confirmed broken HUDLess latched across pause/RT toggles, auto-enables async compute under OptiScaler when supported, and includes all `preview.1–preview.3` fixes (`3x` high-FPS `fifo=2` phase recovery #3, OptiScaler Anti-Lag 2 keepalive & auto-save). Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.5` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Fix 2x Blocky Shadow Artifacts in No-HUDLess Mode (`tools/gen_mfg_pass190.cpp`, #7)
- Fixed the remaining single-sided splat sign inversion (`ok0 ? 2*sp0 : -2*sp1`) in `detectNoHudlessPin` and `applyNoHudlessUiFix` inside `pass190_t50` (`PSO_T50_CUSTOM`), matching the convention already fixed in `pass190_nohud_post`. Eliminates dark 8×4 wave-blocky artifacts around moving shadows over bright surfaces in *Cyberpunk 2077* (`HUDLessGuard=FALLBACK(presentColor)`).

### 2. Add 2x GPU-Phase Alignment to Eliminate 2x Clumping Stutter (`src/mfg_swapchain.h`, #7)
- Added zero-extra-fence `2x` GPU-Phase Alignment (`ema2xG0LateMs` in `handleRealPresent` + `phaseAddT` in `pacerHook` when `mult == 2`, `pacerFifoSize <= 2`, and `origProxyCur < 3.5 ms`).
- Prevents `0.990 * baseT` forward drift from pinning AMD's Presenter against `m_interpolationFence` (where `G0` arrived at `~1.0 * baseT` and `R` clumped at `~0.3 ms`), gently pulling Presenter phase back so `G0` and `R` scan out evenly at `0.5 * baseT` each.
- Added isolated DX12 regression test **`CASE 24` (`cp2077_2x_nohudless_shadow_pacing`)**.

### 3. Upgraded `AUTO-HUDLESS-GUARD` & OptiScaler Plugin Improvements (`src/mfg_swapchain.h`, `src/wrapper.cpp`)
- **Gameplay-Confirmed Latch Persistence:** Once gameplay confirms a broken HUDLess buffer (`hudlessGuardConfirmedGameplayTrip`), keeps `autoDisableHudless` latched across pause/settings/RT toggles instead of re-attaching broken HUDLess for ~270 frames, and speeds up broken-HUDLess detection under active motion (`seq >= 14 && maxFlow > 0.0050f`).
- **OptiScaler Auto-Async & Auto-Save:** Automatically enables `allowAsync` for OptiScaler-hosted contexts created with `allowAsyncWorkloads` (`ForceSyncPacing=0`), persists OptiScaler plugin tab changes & `TearFree` to `rdna3_mlfg.ini`, and ships updated `Setup_NoExcuse_FG_OptiScaler.bat`.

### 4. Included from `preview.1–preview.3`
- **OptiScaler v10+ `LowLatencyOutput = Anti-Lag 2 / Auto` `0x0C + 0x04` Keepalive (`2x–6x`):** Eliminates `70–150 ms` Delag stalls on OptiScaler-hosted Anti-Lag 2 interfaces.
- **`3x` High-FPS / `fifo=2` Inverted-Phase Recovery & `CASE 23` Regression Test (#3):** Fixes repeated `Detected inverted G0/R phase` / `Suppressed false-positive inverted-phase loop` on `fifo=1` (`size <= 2`) streams.
- **Upgraded `AUTO-HUDLESS-GUARD` (`midCnt` / `staleSameCnt` / `badValCnt`) & `pass190_nohud_post` sign fix.**

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6-preview.4` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`24/24`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
