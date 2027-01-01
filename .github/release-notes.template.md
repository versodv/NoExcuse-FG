# NoExcuse-FG __TAG__ - 3x/4x HUDLess=NO Silhouette Fix & HUDLess Detection Hardening (Preview)

> [!NOTE]
> **Preview Build (`__TAG__`):** Published from `dev` on top of `v1.8.1-preview.3` to fix 3x/4x character silhouette ghosting and halos in `HUDLess=NO` mode and harden HUDLess detection, DLSSG `_SRGB` conversion, and live state syncing (#20), alongside the Pre-Input Native Limiter, OptiScaler 3x-6x `FramerateLimit` fix, MSFS 2024 resolution-switch TDR fix (#26), and Pre-Input Reflex/PCL QueueCut before promoting to `v1.8.1` stable.

## What's New in __TAG__ (vs `v1.8.1-preview.3` & `v1.8.0`)

### 1. Fix 3x/4x `HUDLess=NO` Character Silhouette Ghosting & Halos (#20)
- **Root Cause Fixed in `pass190_nohud_post` (`tools/gen_mfg_pass190.cpp`):** At off-midpoint timestamps (`t = 0.25 / 0.33 / 0.67 / 0.75`), 3rd-person character disocclusion edges and coarse optical-flow bleed could be misclassified as 2D HUD/ghost pixels and overwritten with raw splat/flow samples. I removed non-HUD coarse-flow overwrites in `rejectGhostPost`, added 5-tap `is3dFgSplatEndpointNearPost` filtering across `t != 0.5` silhouette borders, and filtered 3D foreground G-buffer motion endpoints out of the `hudPack`, `isSupPx`, `bgMid`, and `hasSlowFlow` (`+/-32px` probe) detectors while preserving crisp 2D crosshair and HUD locking.
- **Regression Coverage (`Case 62`):** Added `issue20_nohud_post_3x4x_silhouette_and_hud_parity` testing the full 2-pass `pass190_multi` + `pass190_nohud_post` pipeline at 3x and 4x with coarse optical-flow bleed around a 3rd-person character silhouette and a live 2D crosshair.

### 2. HUDLess Detection, DLSSG `_SRGB` Bridge & Live State Machine Hardening (#20)
- **DLSSG Bridge `_SRGB` (Group 4) & Resource State Support:** Added Group 4 (`DXGI_FORMAT_R8G8B8A8_UNORM_SRGB`) target support in `getHudlessTargetDxgiFormat` backed by `TYPELESS` texture + `UNORM` UAV, fixed sRGB conversion direction (`shouldEncodeSrgbForHudlessConvert`, preventing double-gamma on FP16 targets and missing encode on FP16->SRGB), and honored optional `DLSSG.HUDLessState` (`Faz B7g`).
- **Descriptor Capture, Guard & Live OptiScaler Sync:** Expanded `RECENT_COPY_CAP` (`32 -> 128`) and eliminated silent `hasT7=false` corruption when `HUDLess=YES` is active; tightened `tonemapMismatch` against mild vignette/color-grading false trips; synced GPU `B0.hudAtt` observations and `FSR31_MFG` `HUDLess=YES` status; enabled bidirectional detach/re-attach self-heal on sparse `ffxConfigure` games with `resizeEpoch` safety; eliminated the `seq==6` synchronous `kDiagInspHlsl` compile stall; and added `FGInput=dlssg` / `HUDFix` guidance to the OptiScaler plugin tab (`Case 63`).

### 3. Included from `v1.8.1-preview.1` - `v1.8.1-preview.3`
- **Pre-Input Native Limiter & OptiScaler 3x-6x `FramerateLimit` Fix (#20, `Case 61`):** Executes `AutoVrrCap` / `TargetBaseFps` inside the pre-input Reflex/PCL sleep hook and divides OptiScaler `FramerateLimit` by the live fixed 3x-6x multiplier.
- **MSFS 2024 Resolution & Context-Switch TDR Fix (#26, `Case 60`):** Deferred-release queues (`depthRetired` / `extraRetired`) across DRS and overlapping FG context transitions.
- **Pre-Input Reflex / Streamline PCL QueueCut (`Case 59`):** x64 inline detour layer for `NvAPI_D3D_Sleep`, `NvAPI_D3D_SetSleepMode`, `NvAPI_D3D_SetLatencyMarker`, `sl.reflex`, and `sl.pcl` with 2-thread Bresenham phase pacing.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D - MLFG Regression | RX 7800 XT RDNA 3 `4x` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2x` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**63/63** cases incl. Case 61 Limiter + Case 62 3x/4x NoHUD Silhouette + Case 63 HUDLess State/Vignette) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED` incl. `B7g` `_SRGB`) | **PASS (63/63 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only - Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
