# NoExcuse-FG __TAG__ — 3x/4x Character Silhouette Ghosting & Halo Guard Fixes + Intel Arc XMX Phase 1

> [!NOTE]
> **Pre-Release Preview (`__TAG__`):** Builds on `v1.8.0-preview.1` (**Intel Arc XMX Phase 1** + **OptiScaler v10+** stability fixes) and adds major **3x/4x third-person character silhouette anti-ghosting**, **Halo Guard (`FgGuard`) automatic Z-depth binding**, and **DLSSG bridge shader-prewarm optimization** (Issue #20). If you test this preview — especially on an **Intel Arc** GPU or in third-person games at 3x/4x — please share a **`COLLECT LOG`** bundle (`NoExcuse_Diag_*.zip`) with your feedback!

## What's New in __TAG__ (vs `v1.8.0-preview.1`)

### 1. 3x/4x Character Silhouette Ghosting & Halo Guard Fixes (Issue #20 — Native, OptiScaler FSRFG & DLSSG)
- **Fixed Halo Guard (`FgGuard=1`) Missing Z-Depth Capture & Binding:** Enabling Halo Guard while `DepthAware=0` previously skipped Z-depth capture and `t8/t9` binding (`hasDepth=false`), leaving Halo Guard's depth-assisted disocclusion guards inactive. Added `isAnyDepthConsumerWanted()` (`DepthAware || FgGuard`) across depth capture, prewarm, `t8/t9` descriptor binding, and INI toggle resets.
- **Bidirectional Near-Side Velocity Occlusion & Safe `photoBias` Gating (`DepthAware=0` & `Depth-Lite`):** Default 3x/4x `pass190_multi` shaders previously checked only far-side velocity, allowing near-side samples inside a stationary third-person character to be amplified by `photoBias` / `AntiGhost` onto the fast-panning background. Added bidirectional (`occ0` + `occ1`) 1×1 velocity occlusion with `nearClean` fallback and gated `photoBias` / `AntiGhost` strictly on `occNear < 0.15`.
- **Cast-Shadow-Safe 1×1 3D Splat Cross-Check in Coarse Optical-Flow Zones:** Around silhouette disocclusions where coarse optical flow (`w03.z/w`) blurs across character edges, added a cast-shadow-safe 1×1 full-resolution 3D splat check (`splatMatchF0` / `splatMatchF1`) and ensured `splat0` / `splat1` load whenever `needSplat || waveFastFlow`.
- **Combined `AntiGhost` + `photoBias`, Tighter 3x Ramp & Default `w4` Off-Midpoint Snap:** Replaced the `else if` bypass with `max(agBias, photoBias)`, tightened the off-midpoint ramp (`smoothstep(0.08, 0.30, offMidMag)` so 3x reaches full suppression while 2x remains untouched), removed `flatCoherent` halving on high-contrast silhouettes, and added `w4` off-midpoint snap to default `pass190_multi` shaders.
- **Deferred Optional Z/D Prewarm Under DLSSG Bridge:** Avoids re-queuing 20 unused Depth-Aware / Halo Guard PSO compilations when OptiScaler recreates DLSSG features unless a depth consumer is already enabled.

### 2. Included from `v1.8.0-preview.1` (Intel Arc XMX Phase 1 & OptiScaler v10+ Stability)
- **Intel Arc XMX Support — Phase 1 (`GpuPath::INTEL_XMX`):** Zero-static-dependency Vulkan `VK_KHR_cooperative_matrix` bridge (`src/intel_xmx_bridge.h`), closed 31-pass FP8 island handoff (`src/intel_xmx_handoff.h`) supporting `8×16×16`, `8×8×16`, and `16×16×16` hardware tile shapes (`intel_xmx_shaders.bin`), live `IntelXMX=Auto` / `ForceVulkanXMX=0` controls, and automatic Xe-tuned SM6.6 fallback.
- **OptiScaler v10+ Stability Fixes:** Fixed `AntiLag2::deinit` use-after-free (`0xC0000005` @ `0xD510`) on mid-game LatencyFleX switch, blocked spoofed `Fsr4GpuSupport = 1` FP8 WMMA probes on RDNA 3/2 & non-AMD GPUs, and eliminated per-frame `SaveSettings` log spam in `drawOptiFgTab`.
- **GitHub Artifact Attestations:** Release binaries and archives include GitHub build-provenance attestations.

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (12/12 binaries) | **PASS (12/12)** |
| Procedural 1440p 3D Quality | RX 7800 XT `2×` (`32.78 dB / 0.9308`), `3×` (`33.64 dB / 0.9452`), `4×` (`34.02 dB / 0.9497`, `WeaponROI 33.74 dB`) | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**12/12** targeted cases incl. Case 53 `intel_xmx_vulkan_handoff`, Case 54 `optiscaler_al2_uaf_and_savesettings_spam`, Case 55 `issue20_3x4x_silhouette_and_haloguard_depth`) + OptiScaler Plugin v3 / DLSSG Bridge (**40/40**) | **PASS (12/12 + 40/40)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
