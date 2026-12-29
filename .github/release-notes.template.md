# NoExcuse-FG __TAG__ — OptiScaler DLSSG Fixes & Ghosting Revert (#16), PoE 2 2× Depth/Halo Guard (#11), RDNA 2/3 INT8 & Speedups

> [!IMPORTANT]
> **One-Time RDNA 2 Shader Pack Refresh:** Because `v1.7.3` upgrades the RDNA 2 INT8 shader pack format (`R2I9` / `R2S3`) with higher quantization precision and GPU optimizations, `install_game.bat` / `setup_shaders.bat` will automatically refresh your local `%LOCALAPPDATA%\RDNA3-MLFG\` shader packs once (~15 seconds) when upgrading from `v1.7.2` or earlier (users already on `v1.7.3-preview.1–3` reuse their existing packs automatically).

## What's New in __TAG__ (vs `v1.7.2`)

### 1. OptiScaler DLSSG Bridge, `pass190_multi` Ghosting Revert & Diablo IV VFX Fix (#16)
- **Fixed Scrambled AMD FFX `CreateContext` Flag Bits (`fgFlags`):** Corrected `NVSDK_NGX_D3D12_EvaluateFeature` to use official AMD `ffx_framegeneration.h` bit positions (`1<<1` `DISPLAY_RESOLUTION_MOTION_VECTORS`, `1<<2` `MOTION_VECTORS_JITTER_CANCELLATION`, `1<<3` `DEPTH_INVERTED`, `1<<4` `DEPTH_INFINITE`, `1<<5` `HIGH_DYNAMIC_RANGE`). Previously `HIGH_DYNAMIC_RANGE` was mapped to `1<<1` (`DISPLAY_RESOLUTION_MOTION_VECTORS`), causing upscaled HDR games like *Dead Space Remake* (`1080p → 4K`) to sample motion vectors at the wrong resolution and *AILA* to accidentally enable `JITTER_CANCELLATION`.
- **Smart FlipMeter Static Dummy Camera Filter (`CameraBasisTracker`):** Rejects OptiScaler FlipMeter's static `Pos=(0,0,0)` placeholder camera basis (`Up=(0,0,1), Right=(0,1,0), Fwd=(1,0,0)`) while passing real world-space (`Pos != 0`) or live-rotating cameras, plus exact `DEPTH_INVERTED` / `DEPTH_INFINITE` (`FLT_MAX`) plane resolution and `DXGI_FORMAT_R24G8_TYPELESS` → `FFX_API_SURFACE_FORMAT_R32_UINT` mapping.
- **Reverted `v1.7.2` Non-Depth `pass190_multi` Heuristics (`DepthAware=0`):** Restored clean `v1.7.1`-level character/arm motion quality on `DepthAware=0` (*Death Stranding Director's Cut*, *AILA*, etc.) by removing aggressive non-depth splat/flow overrides, `bleedHitF`, and `w4Eff` attenuation while keeping `wsSym`/`wfSym` symmetry and locking `DepthAware=1` / `FgGuard=1` rescues strictly to real depth cliffs.
- **Diablo IV Low-FPS Skill Projectile / VFX Fix (`pass190_nohud_post`):** Protects flow-tracked 3D animations and bright/saturated VFX particles (`sat > 0.28, lum > 0.18`) from being snapped to base FPS (`rgb1`) by the static-camera 2D cursor filter, and adds emissive VFX protection to moving-camera ghost erasure while keeping sharp neutral 2D mouse cursor snap intact.

### 2. Path of Exile 2 Isometric Character Halo, 2× Fused Depth-Aware & Tonemap HUDLess Guard (#11)
- **2× Fused Depth-Aware & Halo Guard (`wantFused2x`, Zero Extra VRAM):** Routes `2×` mode through the fused 1-dispatch adaptive pipeline (`synthCnt=1, extraCnt=0`) and enables `onPrepareDispatchDepth` at `2×` whenever `DepthAwareMfg=1`, `FgGuardMfg=1`, or `HUDLess=NO + AntiGhostMfg=1` is enabled (zero overhead when opt-in guards are OFF; `+0.47 dB` PSNR in 1440p 3D 2× benchmark).
- **Isometric / 3rd-Person Depth-Aware Thresholds:** Tunes `applyDepthOcc` (`dzMax: 0.08–0.10`) and bidirectional `canFgRescue` (`fgLead`/`bgLead > 0.08`, `3.5 px` motion gate) so distant isometric camera-locked characters (*Path of Exile 2*, `Δlog2(z) ≈ 0.08–0.15`) are protected cleanly without 1st-person regressions.
- **Tonemap / Post-Process Mismatch `AUTO-HUDLESS-GUARD`:** Automatically detaches incompatible `HUDLess` textures (such as OptiScaler Extended HUDFix capturing a pre-tonemap stage with `hiCnt >= 20/25`, `midCnt >= 22/25`, `meanDiff >= 0.045` during active motion) so `pass190` never silently falls back to 100% duplicate-frame bypass.

### 3. RDNA 2 / RDNA 3 INT8 Quantization Precision & NaN Safety
- **Dead-Channel Masking (`pass115` / `pass117` / `pass145`):** Masks unused channels `24..31` on RDNA 2 to match RDNA 3 and prevent garbage values from corrupting downstream quantization scales.
- **Per-Plane Dynamic INT8 `pass186` & FP16 `pass145`:** Upgrades `pass186` to 16-channel per-plane dynamic INT8 with single-barrier LDS scales, and keeps `pass145` in FP16 on RDNA 2 `BALANCED` / `FAST` to avoid `±5.0` clipping before the optical-flow head.
- **255-Level Offset-ReLU (`FN48-up` Stage 3, `pass178..184`):** Pre-folds biases on CPU and uses full 255-level unsigned Offset-ReLU quantization for sharper reconstruction.
- **Zero-NaN Hardening:** Fixes all-negative Softmax `0/0` NaN in `pass188`, adds `pack_clamp_s8` + `isfinite` guards across RDNA 2 INT8 passes (including `gen176_int8`), and sanitizes RGB inputs in `pass0_scaled` / `pass152_scaled`.

### 4. RDNA 2 `BALANCED` & `FAST` GPU Optimizations (Zero Quality Loss)
- **Faster 4× Synthesis (`pass190_clean_m4` / `Depth`):** Eliminates live `splat0`/`splat1` VGPRs via `effS0`/`effS1` identity (`-4 VGPR`), packs `raw0`/`raw1` in `half3` with `curRgbH` reuse, raises the Softmax channel gate from `1e-4f` to `0.001f`, and branches uniformly on `antiGhost` (`-0.14` to `-0.17 ms` at 1440p 4× on RX 7800 XT; larger expected savings on physical RDNA 2).
- **Faster `FAST 2×` Synthesis (`pass190_t50_clean`):** Adds a `WaveActiveAllTrue` fast path to skip redundant `Gather4` splat-validity taps plus `w03.y/x > 0.004f` guard (`~10%` faster `pass190`).
- **RDNA 2 L1 I-Cache & LDS Improvements:** Converts `pass154` `dx=0..2` loops to `[loop]`, shrinking DXIL by **53.7%** (`32,056 B → 14,852 B`) to fit comfortably inside RDNA 2's 32 KB L1 I-cache, and converts `FN64` (`pass168..176`) LDS tiles to 0-bank-conflict `stride=33` `uint2` (`ds_read_b64`).
- **Verified Visual Parity (1440p A/B):** `BALANCED 2×` is **bit-exact** (`0 / 3,686,400` pixel diff, `∞ dB`); `BALANCED 4×`, `FAST 2×`, and `FAST 4×` measure **`72.1–74.2 dB` PSNR** with `MaxDiff = 1/255` (±1 LSB).

### 5. Adaptive FG Cold-Start EMA & Pacer Warmup Fix
- Seeds the base frametime EMA on cold start and skips adaptive slew-clamping during the initial warmup frames, cutting Adaptive FG cold-start jitter by **48–62%** in synthetic stress verification (Case 39: `0.73 ms → 0.32 ms`).

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (10/10 binaries) | **PASS (10/10)** |
| Procedural 1440p 3D Quality | RDNA 3 Native `4×` (`PSNR 33.94 dB`, `SSIM 0.9475`) & RDNA 2 `FAST 2×` (`PSNR 33.24 dB`, `SSIM 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Ground-Truth Replay | RDNA 2 `FAST` (`alley_2`: `AvgPSNR 33.32 dB`, `AvgSSIM 0.9533`) | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**52/52** scenarios incl. #11/#16/#7) + OptiScaler Plugin v3 / DLSSG Bridge | **PASS (52/52 + ALL)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
