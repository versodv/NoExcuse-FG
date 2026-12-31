# NoExcuse-FG __TAG__ — Universal SM 6.0 FSR 3.1 MFG Fallback (RX 5000 / RX 400-500 / Vega / GTX 900-1600 / Intel UHD)

> [!NOTE]
> **Pre-Release Preview (`__TAG__`):** Builds on `v1.8.0-preview.3` by adding a universal **SM 6.0 FSR 3.1.6 Multi-Frame Generation (`2×–6×` + Adaptive `1.0×–6.0×`)** fallback so legacy and lower-power GPUs without hardware WMMA/DP4a/XMX/Tensor support can run full Multi-Frame Generation with **zero external DLLs and zero shader packs**, while reserving a clean `NVIDIA_TENSOR` backend slot for my upcoming dedicated NVIDIA RTX 2000+ pass.

## What's New in __TAG__ (vs `v1.8.0-preview.3`)

### 1. Universal SM 6.0 FSR 3.1 MFG Fallback (`GpuPath::FSR31_MFG`)
- **Zero-Setup Broad GPU Support:** I added an embedded SM 6.0 (`cs_6_0`, 18 KB) fused multi-`t` compute shader (`tools/gen_fsr31_mfg.cpp`, `src/fsr31_mfg.h`) that hooks the embedded FSR 3.1.6 (`0xF600000000C01006`) Optical Flow, Game Motion Vector Field, Disocclusion Mask, and Inpainting Pyramid outputs to synthesize `2×–6×` and **Fractional Adaptive (`1.0×–6.0×`)** sub-frames in a single compute dispatch — with full `HUDLess`, `HUD-FIX`, `Anti-Lag 2`, `QueueCut`, `OptiScaler`, and `DLSSG Bridge` compatibility and **no `setup_shaders.bat` required**.
- **Automatic Hardware & Safety-Net Routing:** Automatically activates on **AMD RDNA 1 (`RX 5000`)**, **Polaris (`RX 400/500`)**, **Vega / older GCN**, **NVIDIA `GTX 900/1000/1600`**, **Intel non-XMX (`UHD` / `Iris Xe`)**, any `HighestShaderModel < SM 6.6` device, `>4K` resolutions on non-RDNA 4 GPUs, and when local MLFG shader packs are absent. Can also be forced on any GPU via `ForceFsr31Mfg=1` (`MLFG_FORCE_FSR31_MFG=1`).
- **Extensible Architecture for Upcoming NVIDIA RTX 2000+ Pass:** I reserved `GpuPath::NVIDIA_TENSOR` alongside `INTEL_XMX` and RDNA 4/3/2 so RTX 2000/3000/4000/5000+ GPUs stay cleanly separated from legacy GTX fallback (using SM 6.6 MLFG until the dedicated NVIDIA Tensor/CoopMat pass lands).
- **Live UI & Telemetry:** Displays **`FSR 3.1 [MFG]`** in the `[Home]` overlay, OptiScaler plugin tab, and `rdna_mlfg.log` / `COLLECT LOG`, cleanly hiding MLFG-only controls when active.

### 2. Included from `v1.8.0-preview.1` – `v1.8.0-preview.3`
- **Single Consolidated Shader Setup Binary (`noexcuse_tools.exe`, Issue #19):** All 11 Windows local shader tools consolidated into 1 PE-metadata binary (2 release binaries total) + GitHub Artifact Attestations.
- **Linux Native Shader Pack Builder + Intel Arc XMX (PR #21):** Wine-free `scripts/build_tools.sh` and `scripts/setup_shaders.sh` generating `rdna3_island.bin`, `rdna2_*.bin`, and `intel_xmx_shaders.bin`.
- **3×/4× Character Silhouette Anti-Ghosting & Halo Guard Z-Depth (Issue #20):** Automatic Z-depth capture & `t8/t9` binding whenever `FgGuard=1`, bidirectional near-side velocity occlusion, and 1×1 splat cross-check.
- **Intel Arc XMX Phase 1 (`GpuPath::INTEL_XMX`) & OptiScaler v10+ Fixes:** Dynamic Vulkan `VK_KHR_cooperative_matrix` 31-pass FP8 island handoff, `AntiLag2::deinit` UAF guard, spoofed FP8 WMMA probe guard, and `SaveSettings` spam elimination.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D — FSR 3.1 MFG | `MLFG_FORCE_FSR31_MFG=1`: **3×** `34.67 dB / 0.9544 / 1.67 ms`, **4×** `35.03 dB / 0.9594 / 2.17 ms`, **6×** `35.48 dB / 0.9638 / 2.19 ms` | **PASS (`devRem=0`)** |
| Procedural 1440p 3D — MLFG Regression | RX 7800 XT RDNA 3 `4×` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2×` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**56/56** cases incl. Case 56 `fsr31_mfg_fallback_routing_and_4x_adaptive`) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (56/56 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
