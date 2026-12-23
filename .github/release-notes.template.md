# NoExcuse-FG __TAG__ — `dev` Preview Build (Auto-HUDLess Guard, OptiScaler Save/TearFree & `nohud_post` Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.5`):** Upgrades **`AUTO-HUDLESS-GUARD`** to automatically catch non-zero mismatched, stale/frozen, and corrupt HUDLess buffers (e.g., OptiScaler/AMDNR in *Cyberpunk 2077*), fixes a single-sided splat sign inversion in `pass190_nohud_post`, adds auto-save & `TearFree` persistence in the OptiScaler plugin tab, and includes all `preview.1–preview.2` Anti-Lag 2 & `3x` phase fixes. Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.5` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Upgraded `AUTO-HUDLESS-GUARD` for Non-Zero Mismatch / Stale / Corrupt HUDLess (`src/mfg_swapchain.h`)
- **Eliminated Early Static-Menu `OK` Latch:** `cleanHealthyHudless` now requires confirmed gameplay motion (`seq >= 180 && maxFlow > 0.0032f`, 3 consecutive clean samples) before locking `OK`, so static menus/warmup frames can no longer permanently disable the guard before gameplay begins.
- **Expanded Broken-Buffer Metrics (`kDiagInspHlsl`):** Measures `midCnt` (`hudA >= 0.35`), `staleSameCnt` (`|rgb1 - rgb0| < 0.002` under active motion), `badValCnt` (`NaN`/`Inf`), and `meanAbsDiff` across the 5×5 grid, with dark-scene support (`uiLit >= 6`).
- **Live Verification (*Cyberpunk 2077* + OptiScaler/AMDNR, RX 7800 XT `2560×1440` `6X`):** Automatically detected and detached broken non-zero mismatch HUDLess (`rgb1Any=25/25`, `hudAlpha>=0.99=23/25`, `maxFlow=0.0082`) → clean `presentColor` fallback (`Base 83.1 -> Out 488.6 FPS`, `0.48 ms` jitter, `2.30 ms` MLFG GPU).

### 2. Fixed `pass190_nohud_post` Single-Sided Splat Sign Inversion (`tools/gen_mfg_pass190.cpp`)
- Fixed inverted sign on single-sided splat fallback (`ok0 ? 2*sp0 : -2*sp1`) and target-pixel velocity continuity check (`tv3d = 2*sp0`) in `mlfi_pass190_nohud_post`, matching the `+2*splat0 = -2*splat1` convention used across `pass190_multi` and `exactVel`.

### 3. OptiScaler Plugin Auto-Save & `TearFree` Persistence (`src/wrapper.cpp`, `src/mfg_swapchain.h`)
- Automatically persists OptiScaler plugin tab changes via `api->SaveSettings(plugin)` once per frame on any setting change, writes `TearFree` to `rdna3_mlfg.ini`, and resets tearing retry state on `TearFree` `true -> false` transitions.

### 4. Included from `preview.1–preview.2`
- **OptiScaler v10+ `LowLatencyOutput = Anti-Lag 2 / Auto` `0x0C + 0x04` Keepalive (`2x–6x`):** Eliminates `70–150 ms` Delag stalls on OptiScaler-hosted Anti-Lag 2 interfaces.
- **`3x` High-FPS / `fifo=2` Inverted-Phase Recovery & `CASE 23` Regression Test (#3).**

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6-preview.3` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`23/23`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
