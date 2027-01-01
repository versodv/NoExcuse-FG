# NoExcuse-FG __TAG__ - Universal SM 6.0 FSR 3.1 MFG, Intel Arc XMX Phase 1, OptiScaler/DLSSG & Luma Interop Fixes

> [!NOTE]
> **Stable Release (`__TAG__`):** Consolidates all four `v1.8.0-preview` milestones plus post-preview OptiScaler, DLSSG-bridge, QueueCut, and Luma DX12 interop fixes into a single verified release on `main`.

## What's New in __TAG__ (vs `v1.7.3`)

### 1. Universal SM 6.0 FSR 3.1 MFG Fallback (`GpuPath::FSR31_MFG`) - Closes #18
- **Broad Zero-Setup GPU Support:** I added an embedded SM 6.0 (`cs_6_0`, 18 KB) fused multi-`t` compute shader (`tools/gen_fsr31_mfg.cpp`, `src/fsr31_mfg.h`) that hooks FSR 3.1.6 Optical Flow, Motion Vectors, Disocclusion Mask, and Inpainting Pyramid outputs to run `2x-6x` and **Fractional Adaptive (`1.0x-6.0x`)** Multi-Frame Generation with **zero shader packs** and full `HUDLess`, `HUD-FIX`, `Anti-Lag 2`, `QueueCut`, `OptiScaler`, and `DLSSG Bridge` support.
- **Automatic Hardware & Safety-Net Routing:** Automatically activates on **AMD RDNA 1 (`RX 5000`)**, **Polaris (`RX 400/500`)**, **Vega / older GCN**, **NVIDIA `GTX 900/1000/1600`**, **Intel non-XMX (`UHD` / `Iris Xe`)**, `HighestShaderModel < SM 6.6` GPUs, `>4K` on non-RDNA 4 GPUs, and whenever local MLFG shader packs are missing. Can also be forced on any GPU via `ForceFsr31Mfg=1` (`MLFG_FORCE_FSR31_MFG=1`).
- **Reserved `NVIDIA_TENSOR` Backend Slot:** Cleanly separates future RTX 2000+ hardware acceleration from legacy GTX fallback.

### 2. Intel Arc XMX Phase 1 (`GpuPath::INTEL_XMX`) - #17
- **Dynamic Vulkan Cooperative Matrix Bridge:** Added dynamic `vulkan-1.dll` loading, DX12-to-Vulkan shared VRAM + timeline fence/semaphore synchronization (`src/intel_xmx_bridge.h`, `src/intel_xmx_handoff.h`), a Pure-C++ SPIR-V 1.6 generator (`tools/gen_intel_xmx.cpp` -> `intel_xmx_shaders.bin`), and a 31-pass FP8 island handoff (`pass156..186`) with `[Home]` HUD and OptiScaler status badges.

### 3. Single Consolidated Shader Tool & Build Provenance - Closes #19
- **2 Release Binaries Total:** Consolidated all 11 Windows local shader setup executables into a single multi-call binary (**`noexcuse_tools.exe`**) with clean PE metadata, plus GitHub Artifact Attestations and VirusTotal reporting in CI.
- **Linux Native Shader Pack Builder (PR #21):** Wine-free `scripts/build_tools.sh` and `scripts/setup_shaders.sh` now build `rdna3_island.bin`, `rdna2_*.bin`, and `intel_xmx_shaders.bin` directly on Linux.

### 4. OptiScaler v10+, DLSSG-Bridge, QueueCut & Luma DX12 Interop Fixes
- **3x/4x Character Silhouette Anti-Ghosting & Halo Guard Z-Depth (#20):** Automatic Z-depth capture and `t8/t9` binding whenever `FgGuard=1`, bidirectional near-side velocity occlusion, and 1x1 splat cross-check (`Case 55`).
- **OptiScaler v10+ Stability & Live AL2 Tick Verification:** Fixed `AntiLag2::deinit` UAF, spoofed FP8 WMMA probe detection, `SaveSettings` spam (`Case 54`), and false-positive `AL2 Active` QueueCut locks by verifying live `amdxc64.dll` AL2 ticks with idle timeout unlock (`Case 57`).
- **DLSSG-Bridge Alignment with OptiScaler:** Added `CameraViewToClip` frustum extraction + finite infinite-depth normalization, camera-free `PREPARE (0x00020004)` fallback, lazy `cs_5_0` `RegionConvert` (subrect offset, MV scale/size, format/sRGB HUDLess, `BidirectionalDistortionField`, 8-frame DRS deferred release), missing Depth/MV passthrough + reset, and `IDXGIOutput6` HDR luminance + FlipMeter `InterpolationTime` support.
- **Luma DX11-DX12 Interop & Radeon 780M Fixes (#24):** Isolated shared `dxgi.dll` SwapChain vtable calls (`sc != g_mfg.realSC`) so auxiliary SwapChains never race or corrupt realSC telemetry/FPS counts, gated idle `DirectFallback` AL2 `0x0C/0x04` keepalives when `amdxc64.dll` confirms `al2=0`, added lock-free `deferredBurst` reset on `onConfigureFg` transitions, and added Radeon 780M (`0x1900`) to `isRdna3PciDevice()` (`Case 58`).

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D - FSR 3.1 MFG | `MLFG_FORCE_FSR31_MFG=1`: **3x** `34.67 dB / 0.9544 / 1.67 ms`, **4x** `35.03 dB / 0.9594 / 2.17 ms`, **6x** `35.48 dB / 0.9638 / 2.19 ms` | **PASS (`devRem=0`)** |
| Procedural 1440p 3D - MLFG Regression | RX 7800 XT RDNA 3 `4x` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2x` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**58/58** cases incl. Case 55-58) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (58/58 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only - Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
