# NoExcuse-FG __TAG__ (Pre-Release) — PoE 2 Isometric Halo & 2× Fused Depth Fix (#11), DLSSG Inverted-Depth Fix (#16) & RDNA 2/3 INT8 Precision

> [!IMPORTANT]
> **One-Time RDNA 2 Shader Pack Refresh:** Because this preview upgrades the RDNA 2 INT8 shader pack format (`R2I9` / `R2S3`) with higher quantization precision and GPU optimizations, `install_game.bat` / `setup_shaders.bat` will automatically refresh your local `%LOCALAPPDATA%\RDNA3-MLFG\` shader packs once (~15 seconds).

## What's New in __TAG__ (vs `v1.7.2`)

### 1. Path of Exile 2 Isometric Character Halo, 2× Fused Depth-Aware & Tonemap HUDLess Guard (#11)
- **2× Fused Depth-Aware & Halo Guard (`wantFused2x`, Zero Extra VRAM):** Routes `2×` mode through the fused 1-dispatch adaptive pipeline (`synthCnt=1, extraCnt=0`) and enables `onPrepareDispatchDepth` at `2×` whenever `DepthAwareMfg=1`, `FgGuardMfg=1`, or `HUDLess=NO + AntiGhostMfg=1` is enabled (zero overhead when opt-in guards are OFF; `+0.47 dB` PSNR in 1440p 3D 2× benchmark).
- **Isometric / 3rd-Person Depth-Aware Thresholds:** Tunes `applyDepthOcc` (`dzMax: 0.08–0.10`) and bidirectional `canFgRescue` (`fgLead`/`bgLead > 0.08`, `3.5 px` motion gate) so distant isometric camera-locked characters (*Path of Exile 2*, `Δlog2(z) ≈ 0.08–0.15`) are protected cleanly without 1st-person regressions.
- **Tonemap / Post-Process Mismatch `AUTO-HUDLESS-GUARD`:** Automatically detaches incompatible `HUDLess` textures (such as OptiScaler Extended HUDFix capturing a pre-tonemap stage with `hiCnt >= 20/25`, `midCnt >= 22/25`, `meanDiff >= 0.045` during active motion) so `pass190` never silently falls back to 100% duplicate-frame bypass.

### 2. OptiScaler DLSSG Bridge Inverted & Infinite Depth Fix (#16)
- **Restored `DEPTH_INVERTED` `cameraNear`/`cameraFar` Swap:** Fixes the `v1.7.2` regression in `NVSDK_NGX_D3D12_EvaluateFeature` where inverted-depth games on the OptiScaler `dlssg` bridge (*Dead Space Remake*, *Death Stranding Director's Cut*, *AILA*, etc.) received reversed depth planes — causing corruption and severe character/arm ghosting.
- **Exact `DEPTH_INFINITE` (`FLT_MAX`) Handling:** Maps infinite far planes (`0.0` / `+inf`) to `FLT_MAX` per the AMD FFX SDK contract instead of clamping `camFar = camNear + 1.0`, while preventing double-swaps if a caller pre-swaps inverted planes.
- **Validated Optional Camera Basis:** Validates finiteness, unit length, and orthogonality of `DLSSG.CameraPos/Up/Right/Fwd` before forwarding to `FfxDispatchPrepV2Desc` (falling back cleanly to depth + MV when incomplete or degenerate).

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
| Toolchain & Binary Audit | DXC `1.8.2502.8` pin + `objdump -p` zero-MinGW audit (10/10 binaries) | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | Procedural 3D, MPI Sintel, OptiScaler DLSSG, Cross-Engine Stress (51/51 cases) | **13/13 PASS (`devRem=0x00000000`)** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
