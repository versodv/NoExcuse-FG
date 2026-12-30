# NoExcuse-FG __TAG__ — Intel Arc XMX Phase 1 (Vulkan CoopMat Bridge) & OptiScaler v10+ Stability Fixes

> [!NOTE]
> **Pre-Release Preview (`__TAG__`):** This preview introduces **Intel Arc XMX Phase 1** hardware acceleration via a zero-static-dependency Vulkan `VK_KHR_cooperative_matrix` bridge alongside three **OptiScaler v10+** stability fixes. If you own a physical **Intel Arc** GPU (`Alchemist`, `Battlemage`, `Lunar Lake`, or `Panther Lake`), please test and share a **`COLLECT LOG`** bundle (`NoExcuse_Diag_*.zip`) so I can validate hardware behavior and prioritize Phase 2!

## What's New in __TAG__ (vs `v1.7.3`)

### 1. Intel Arc XMX Support — Phase 1 (`GpuPath::INTEL_XMX`)
- **Zero-Static-Dependency Vulkan `VK_KHR_cooperative_matrix` Bridge (`src/intel_xmx_bridge.h`):** Dynamically loads `vulkan-1.dll` at runtime (zero static Vulkan dependency; all 12 binaries pass `objdump -p` system-DLL-only audit). Shares DX12 `ScratchBuffer` + `InitializerBuffer` (lossless `FP8→FP16` unpack) over external VRAM handles with timeline `ID3D12Fence`↔`VkSemaphore` synchronization.
- **Closed 31-Pass FP8 Island Handoff (`pass156..186`):** Executes the entire 31-pass FP8 neural island in a **single Vulkan command buffer** with automatic DX12 CL split/queue handoff (`src/intel_xmx_handoff.h`), supporting all three hardware tile shapes (`8×16×16` Alchemist/Battlemage, `8×8×16`, and `16×16×16`) generated locally via a pure-C++ SPIR-V 1.6 generator (`tools/gen_intel_xmx.cpp` + `tools/pack_intel_xmx.cpp` → `intel_xmx_shaders.bin`).
- **Live Controls & Badges:** Adds `IntelXMX=Auto` + `ForceVulkanXMX=0` (`config/rdna3_mlfg.ini`), `INTEL ARC [XMX]` / `INTEL ARC [SM6.6]` badges in both the `[Home]` menu and OptiScaler v10+ plugin tab, live Neural Scale (`100% / 75% / 50%`), and automatic `NoExcuse-QC` low-latency support.
- **Automatic Safe Fallback:** If Vulkan CoopMat is unavailable or disabled (`IntelXMX=0`), Intel GPUs seamlessly fall back to the Xe-tuned Pure-SM6.6 path.

### 2. OptiScaler v10+ Stability & Compatibility Fixes
- **Fixed `AntiLag2::deinit` Use-After-Free (`0xC0000005` @ `0xD510`):** When OptiScaler switches to LatencyFleX mid-game and frees its `dxgi.dll` Anti-Lag 2 proxy object, NoExcuse-FG no longer caches non-native AL2 pointers (`deferredBurst.al2Ext` / `al2DirectExt`) or patches their vtables in `NoExcuse-QC`. Deferred `G1..G4` sub-frames re-verify `GetPrivateData` live and clear AL2 state cleanly on `FG OFF`, `SwapChain` rebind, and `ResizeBuffers`.
- **Blocked Spoofed FP8 WMMA Probe (`Fsr4GpuSupport = 1`):** Prevents OptiScaler's `Fsr4GpuSupport = 1` hook from tricking RDNA 3 / RDNA 2 GPUs (e.g. RX 7800 XT) into selecting `RDNA4 NATIVE [FP8]` and crashing the GPU on Windows. Known RDNA 3/3.5, RDNA 2, and non-AMD PCI IDs are safely routed to their native path while preserving Linux/Proton `DXIL_SPIRV_CONFIG=wmma_rdna3_workaround` and future RDNA 5+ IDs.
- **Fixed OptiScaler Plugin Tab `SaveSettings` Spam:** Added real value-diff checks and `ItemDeactivatedAfterEdit()` handling for sliders in `drawOptiFgTab` so `rdna3_mlfg.ini` and `OptiScaler.ini` are written only once when an edit actually finishes (or when clicking **Save Settings**), eliminating per-frame `MFG: Settings saved` log spam.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (12/12 binaries) | **PASS (12/12)** |
| Procedural 1440p 3D Quality | RDNA 3 Native `4×` (`33.94 dB / 0.9475`), RDNA 2 `FAST 2×` (`33.24 dB / 0.9395`), Vulkan XMX `4×` (`33.94 dB / 0.9475`) | **PASS (`devRem=0`)** |
| MPI Sintel Ground-Truth Replay | RDNA 2 `FAST` (`alley_2`: `AvgPSNR 33.32 dB`, `AvgSSIM 0.9533`) | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**54/54** incl. Case 53 `intel_xmx_vulkan_handoff` & Case 54 `optiscaler_al2_uaf_and_savesettings_spam`) + OptiScaler Plugin v3 / DLSSG Bridge | **PASS (54/54 + ALL)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
