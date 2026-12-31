# NoExcuse-FG __TAG__ — Consolidated Single-Binary Toolset (#19), Linux Native Shader Builder & Intel Arc XMX

> [!NOTE]
> **Pre-Release Preview (`__TAG__`):** Builds on `v1.8.0-preview.2` (**Intel Arc XMX Phase 1**, **OptiScaler v10+** stability fixes, and **Issue #20** 3×/4× silhouette anti-ghosting & Halo Guard Z-depth fixes) by consolidating all 11 Windows local shader tools into a single PE-metadata binary (`noexcuse_tools.exe`) for Microsoft Defender false-positive submission (**Issue #19**), adding **native Linux shader pack generation** (PR #21) including **Intel Arc XMX** (`intel_xmx_shaders.bin`), and updating the `[Home]` 3-theme HUD showcase.

## What's New in __TAG__ (vs `v1.8.0-preview.2`)

### 1. Single Consolidated Shader Setup Binary (`noexcuse_tools.exe`, Issue #19)
- **11-in-1 Multi-Call Binary:** Consolidated all 11 individual Windows `.exe` tools (`extract_4k_shaders`, `transpile_fp8_island`, `gen_rdna3_fasternet`, `pack_island`, `transpile_rdna2_swm`, `patch_rdna2_fast_swm`, `gen_rdna2_conv`, `gen_rdna2_fasternet`, `pack_rdna2`, `gen_intel_xmx`, `pack_intel_xmx`) into a single `tools_bin\noexcuse_tools.exe` with proper Windows `VS_VERSION_INFO` PE metadata (`tools/tools_version.rc`), reducing release executable count from 12 binaries down to **2 binaries** (`amd_fidelityfx_framegeneration_dx12.dll` + `noexcuse_tools.exe`) for clean Microsoft Defender review.
- **Backward-Compatible Setup Scripts:** `setup_shaders.ps1` automatically routes subcommands through `noexcuse_tools.exe` while retaining fallback support for individual binaries.

### 2. Linux Native Shader Pack Builder + Intel Arc XMX Support (PR #21)
- **Wine-Free Linux Builds:** Added `scripts/build_tools.sh` and `scripts/setup_shaders.sh` to compile the local setup tools natively on Linux and generate `rdna3_island.bin`, all 3 `rdna2_*` packs, and `intel_xmx_shaders.bin` using Microsoft's Linux DXC `1.8.2502` release without Wine.
- **Portable Intel Arc XMX Packer:** Updated `tools/gen_intel_xmx.cpp` and `tools/pack_intel_xmx.cpp` with POSIX `dirent.h` directory scanning and cross-platform uncompressed (`RAW`) fallback on Linux (keeping `LZNT1` compression on Windows).

### 3. Included from `v1.8.0-preview.1` & `v1.8.0-preview.2`
- **3×/4× Character Silhouette Anti-Ghosting & Halo Guard Z-Depth (Issue #20):** Automatic Z-depth capture & `t8/t9` binding whenever `FgGuard=1` (`isAnyDepthConsumerWanted()`), bidirectional near-side velocity occlusion, cast-shadow-safe 1×1 3D splat cross-check, combined `max(agBias, photoBias)`, tighter 3× off-midpoint ramp, and deferred optional Z/D prewarm under the DLSSG bridge.
- **Intel Arc XMX Phase 1 (`GpuPath::INTEL_XMX`):** Zero-static-dependency Vulkan `VK_KHR_cooperative_matrix` bridge (`src/intel_xmx_bridge.h`), closed 31-pass FP8 island handoff (`src/intel_xmx_handoff.h`) supporting `8×16×16`, `8×8×16`, and `16×16×16` hardware tile shapes (`intel_xmx_shaders.bin`), live `IntelXMX=Auto` / `ForceVulkanXMX=0` controls, and automatic Xe-tuned SM6.6 fallback.
- **OptiScaler v10+ Stability Fixes:** Guarded `AntiLag2::deinit` use-after-free on mid-game LatencyFleX switch, blocked spoofed `Fsr4GpuSupport = 1` FP8 WMMA probes on RDNA 3/2 & non-AMD GPUs, and eliminated per-frame `SaveSettings` log spam in `drawOptiFgTab`.
- **GitHub Artifact Attestations:** Release binaries and archives include GitHub build-provenance attestations.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D Quality | RX 7800 XT RDNA 3 `4×` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2×` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**55/55** cases incl. Case 53 `intel_xmx_vulkan_handoff`, Case 54 `optiscaler_al2_uaf_and_savesettings_spam`, Case 55 `issue20_3x4x_silhouette_and_haloguard_depth`) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (55/55 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
