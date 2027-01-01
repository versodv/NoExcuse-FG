# NoExcuse-FG __TAG__ - Pre-Input Native Limiter & OptiScaler 3x-6x FramerateLimit Fix (Preview)

> [!NOTE]
> **Preview Build (`__TAG__`):** Published from `dev` on top of `v1.8.1-preview.2` to move NoExcuse-FG's native VRR / base-FPS limiter into the pre-input Reflex/PCL sleep hook and fix OptiScaler `FramerateLimit` multiplier math on `ffx_fg` 3x-6x (#20) alongside the MSFS 2024 resolution-switch TDR fix (#26) and Pre-Input Reflex/PCL QueueCut before promoting to `v1.8.1` stable.

## What's New in __TAG__ (vs `v1.8.1-preview.2` & `v1.8.0`)

### 1. Pre-Input Native Limiter (`AutoVrrCap` / `TargetBaseFps`) & OptiScaler 3x-6x `FramerateLimit` Fix (#20)
- **Zero-Extra-Latency Native Limiter:** When Pre-Input Reflex / Streamline PCL QueueCut is active, NoExcuse-FG's `AutoVrrCap` and `TargetBaseFps` pacing now executes directly inside the pre-input Reflex/PCL sleep hook (`executeReflexQueueCutSleep` / `onGameInputTick`) instead of blocking on the Present/Render thread, keeping frame delivery smooth without adding Present-side input latency. If Reflex stops or `QueueCut=Off` is selected, ownership returns automatically to Present-side fallback.
- **OptiScaler `ffx_fg` 3x-6x `FramerateLimit` Multiplier Math:** OptiScaler assumes `ffx_fg` is always 2x, which could mis-cap 3x/4x targets (such as `30 -> 90` capping at `60 FPS`). My pre-input Reflex QueueCut now divides `OptiScaler.ini [Framerate] FramerateLimit` by the live fixed MFG multiplier (`1000 * mult / optiLim`), overrides OptiScaler's 2x-assumed `minimumIntervalUs` when `FramerateLimit` is set, and cleanly takes over `LowLatencyOutput=7` (FPS Limiter) for fixed `3x-6x` while preserving native Mode-7 passthrough on `2x`, Adaptive, and `FG=OFF`.
- **Regression Coverage (`Case 61`):** Added `noexcuse_qc_preinput_native_limiter_and_opti_mult` verifying pre-input native cap pacing, `QueueCut=Off` / Reflex-timeout Present fallback, Mode-7 3x takeover (`150 FPS @ 3x -> 50 base FPS`), and Mode-7 2x backward compatibility.

### 2. Included from `v1.8.1-preview.1` & `v1.8.1-preview.2`
- **MSFS 2024 Resolution & Context-Switch TDR Fix (#26, `Case 60`):** Deferred-release queues (`depthRetired` / `extraRetired`) for `depthRing` / `extraRing` / `g0RawRing` / `hudTex` across DRS and overlapping FG context transitions, plus `finishDestroyContext` GPU drain and dead-device PSO prewarm cancellation.
- **Pre-Input Reflex / Streamline PCL QueueCut (`Case 59`):** x64 inline detour layer for `NvAPI_D3D_Sleep`, `NvAPI_D3D_SetSleepMode`, `NvAPI_D3D_SetLatencyMarker`, `sl.reflex`, and `sl.pcl` with OptiScaler `fakenvapi` takeover/handback and 2-thread Bresenham phase pacing.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D - MLFG Regression | RX 7800 XT RDNA 3 `4x` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2x` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**61/61** cases incl. Case 59 Reflex-QC + Case 60 MSFS 2024 TDR + Case 61 Pre-Input Limiter & OptiScaler 3x-6x Cap) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (61/61 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only - Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
