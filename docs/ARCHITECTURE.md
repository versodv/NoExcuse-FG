# Technical Architecture (Applies to v1.5.6 – v1.5.8)

> [!NOTE]
> **Applies to:** NoExcuse-FG `v1.5.6` through `v1.5.8`. The core MLFG/MFG compute pipeline has remained unchanged since `v1.5.6` (`v1.5.7` added opt-in Depth-Aware / FG Guard, `v1.5.7.1` hardened Zero-Touch IAT hooking, `v1.5.7.2–v1.5.7.5` added optional `NoExcuse-SR` unified menu interop [Modular + Monolithic `SR Mode` & live `RCAS` sharpness] and overlay UI polish, `v1.5.7.6` expanded the MFG ring to 8 slots with two-stage `FIFO-SYNC`, hitch-outlier guards, `HUD-FIX` translucent UI tuning, and `vodka.exe` direct-SwapChain host support, `v1.5.7.7` decoupled the unified `[Home]` menu via the versioned `NoExcuseSR_Menu*` ABI v1 host, `v1.5.7.8` added the `Crimson` & `Light` overlay themes plus optional bidirectional Launcher theme sync, `v1.5.7.9` stabilized `DirectProxySwapChain` pacing and added opt-in `Anti-Ghost`, translucent affine `HUD-FIX`, and `FG Guard` → `Halo Guard`, `v1.5.7.10` tightened VRR catch-up pacing and added multi-node `D3DKMT` + GPU-timestamp trustworthiness checks, and `v1.5.8` added OptiScaler Plugin SDK v3 integration with automatic `[Home]` suppression, the 14-export NVNGX DLSSG `2×–6×` bridge, and an `amdxc64.dll`-only Anti-Lag 2 proxy guard).

This document explains the core engineering mechanisms behind **NoExcuse-FG** across RDNA 4, RDNA 3 / 3.5, and RDNA 2.

> [!NOTE]
> **Legacy names:** `rdna3_mlfg.ini` and `%LOCALAPPDATA%\RDNA3-MLFG\` retain their original RDNA 3 names strictly for backwards compatibility with existing installs, scripts, and NoExcuse Launcher. They apply to all supported GPU generations (RDNA 4, RDNA 3/3.5, and RDNA 2).

---

## 0. RDNA 4 Native FP8 Path (Zero Emulation, MFG-Only)

AMD RDNA 4 (`RX 9060 / 9070 / 9070 XT`) natively supports `16×16×16` OCP FP8 E4M3FN Wave Matrix Multiply-Accumulate (WMMA) instructions.
- On `ffxCreateContext`, `detectGpuPath(dev)` queries `IAmdExtD3DDevice8::GetWaveMatrixProperties` for AMD's official FSR 4.0.2 FP8 gate (`M=16, N=16, K=16, A=11 (FP8 E4M3FN), B=11, C=1 (FP32), D=1 (FP32), sat=0`), with a DXGI PCI Device ID fallback (`0x7550..0x759F`).
- When **`GpuPath::RDNA4_NATIVE`** is detected:
  - **Zero Emulation & Zero Shader Packs:** Skips all `.bin` shader pack loading, skips `ScratchBuffer` / `InitializerBuffer` expansion, skips FP8→FP16 weight conversion and `CopyBufferRegion` hooking, and runs **100% unmodified native AMD FP8 shaders** (`replacedPSOs = 0`), including native `>4K` (`mlfi_8k`).
  - **Intrinsics Preservation:** Invokes `IAmdExtD3DShaderIntrinsics::Enable()` so AMD's native FP8 WMMA PSOs compile identically to stock FSR 4.0.2.
  - **MFG-Only Hook:** Hooks `ID3D12Device::CreateComputePipelineState` (`vt[11]`) to bind the parametric `pass190` multi-frame shaders (`Auto / 2×–6×`), uniform `1/N` pacing, Anti-Lag 2 interop, and `[Home]` overlay with zero MLFG overhead.

---

## 1. Enabling FSR 4.0.2 MLFG on RDNA 3 / 3.5 (HW FP16 WMMA)

AMD FSR 4.0.2 MLFG targets RDNA 4's FP8 WMMA hardware via a 31-pass FP8 neural island (`mlfi_4k_pass156` through `mlfi_4k_pass186`). RDNA 3 (`RX 7000`, `780M`) and RDNA 3.5 (`880M / 890M / 8060S`) support hardware `16×16×16` **FP16** WMMA (`v_wmma_f32_16x16x16_f16`).

### Runtime Hooks (`src/wrapper.cpp` & `src/zero_touch_proxy.h`)
1. **Zero-Touch Monolithic Multi-Proxy (`src/zero_touch_proxy.h`):**
   - For monolithic single-DLL FSR 3.1 + FG games (`amd_fidelityfx_dx12.dll`), the wrapper can be deployed as `version.dll` → `dxgi.dll` → `d3d12.dll` (zero static `d3d12.dll` / `dxgi.dll` link imports; 54 ABI-exact x86-64 tail-call jump trampolines with `*_orig.dll` mod chaining).
   - Leaves the game's AMD-signed `amd_fidelityfx_dx12.dll` **100% untouched on disk and in memory**, preserving AMD Adrenalin's native FSR 3.1 → FSR 4 Upscaler upgrade while routing only Frame Generation (`0x0002xxxx`) and SwapChain (`0x0003xxxx`) calls to NoExcuse.
   - Intercepts `GetProcAddress`, static IAT, and delay-load IAT (with `LdrRegisterDllNotification` re-scan for packed executables).
2. **Hardware & OS Gate Unlock:**
   - Patches the RDNA 4 capability gate (`RVA 0x1060B0`) and Windows 11 build check (`RVA 0xF3051`) in-memory after verifying the user's official `amd_fidelityfx_framegeneration_dx12` (`bcrypt.dll` SHA-256 verification and global `%LOCALAPPDATA%\RDNA3-MLFG\fsr402_core.dll` auto-upgrade for FSR `3.1.x / 4.0.1` titles).
   - Enforces a safe `>4K` fallback guard when `AllowAbove4K=0`, and prioritizes newer `%LOCALAPPDATA%\RDNA3-MLFG\` shader packs over stale game-directory copies.
3. **Lossless OCP FP8 E4M3FN → IEEE 754 FP16 Shadow Buffers:**
   - Expands `InitializerBuffer` (`10.65 MB → 11.18 MB`, `+512 KB` FP16 weights) and `ScratchBuffer` (`58.39 MB → 91.95 MB`, `+32 MB` FP16 shadow island covering up to `3840×2160` 4K).
   - Unpacks the `262,016 B` FP8 weight tail (`[10,385,664 .. 10,647,680)`) into IEEE 754 FP16 (with subnormal normalization) on first upload.
4. **Optimized Shader Pipeline (`tools/`):**
   - `transpile_fp8_island.cpp`: Reconstructs structured control flow (arbitrary-size dynamic bitset dominators) from DXIL disassembly and rewrites all 31 FP8 island passes (`pass156..186`) to FP16 WMMA on the shadow region (`rdna3_island.bin`).
   - `gen_rdna3_wmma.cpp` & `gen_rdna3_fasternet.cpp`: Emit **54** hand-tuned zero-`alloca`, Multi-Wave / Split-K RDNA 3 HW-WMMA + 5-channel `pass188` and LDS-pipelined fused FasterNet kernels, lowering sustained 1440p RDNA 3 `FG_ONLY` compute to **`1.36 ms`** on RX 7800 XT.

---

## 2. RDNA 2 Backend: 4-Profile Ladder, INT8 DP4A & Live Zero-Restart Hot-Swap

RDNA 2 (`RX 6000`) lacks hardware WMMA instructions altogether. NoExcuse compiles 4 local shader tiers on the user's PC (`setup_shaders.ps1`) and supports **live zero-restart hot-swapping** between all profiles on both Direct and Async Compute queues:

- **Shader Generation Chain (`tools/`):**
  - `transpile_rdna2_swm.cpp`: Lowers all 78 WMMA passes from DXIL into standard SM 6.6 HLSL using `WaveReadLaneAt` / `dot2add`.
  - `patch_rdna2_fast_swm.cpp`: Upgrades all 78 WMMA passes (including Stage-2 even FP8-island passes `158..184` + `SwmLoadA_Scr`) from `72` to `4` `ds_bpermute`/WMMA with 4-row-interleaved `dot2add` and `[WaveSize(32)]`.
  - `gen_rdna2_conv.cpp` & `gen_rdna2_fasternet.cpp`: Emit `dot2add` FP16, Dynamic INT8 DP4A (`47/78` passes), and Hybrid Static+Dynamic INT8 DP4A (`Split-K`) kernels.
  - `pack_rdna2.cpp`: Compresses all external packs with `ntdll!RtlCompressBuffer` (`XPRESS_HUFF`) into `rdna2_shaders.bin` (`NATIVE`), `rdna2_int8_shaders.bin` (`QUALITY`), and `rdna2_int8_static_shaders.bin` (`BALANCED` / `FAST`, `'R2S2'` format).
- **4 Live Profiles (`RDNA2Int8=0/1/2/3`) & Scaled Neural Engine:**
  - `NATIVE` (`0`), `QUALITY` (`1`), `BALANCED` (`2`) execute at `100%` neural grid with unmodified stock AMD `pass0/152/190` I/O.
  - `FAST` (`3`, default) runs Hybrid INT8 on a `75%` (≤1440p) or `50%` (4K / live toggle) internal neural grid via 4-tap box-filtered sidecar `pass0_scaled` & `pass152_scaled` feeding **100% full-resolution `pass190`** + full-res game depth/motion vectors (with safe `1080p @ 50%` fallback).
  - **Lazy Multi-Profile Cache & Weight Arena (`src/rdna2_int8_layout.h`):** Only the active profile's PSOs compile at startup (`0 MB` extra startup RAM); first live switch prepares asynchronously, and subsequent switches take **`0.0 ms`**.

---

## 3. Multi-Frame Generation (`Auto / 2×–6×`) Engine (`src/mfg_swapchain.h`)

### Split `pass190_multi` + `pass190_nohud_post` & Background PSO Prewarm
FSR 4.0.2 computes dense bidirectional optical flow and 5-channel occlusion/blending masks once per base frame (`pass0..189`), then synthesizes interpolated sub-frames in `pass190`:
- `tools/gen_mfg_pass190.cpp` compiles **41** compute shaders covering:
  - Single-pass multi-subframe **`pass190_multi` (`m3..m6`)** and clean variants (`pass190_clean_m3..m6`) alongside all 11 parametric `t ∈ {1/6 .. 5/6}` kernels (`4K` & `8K`).
  - Dedicated **`pass190_nohud_post`** with `u7` per-wave `rw_ghostMask` fast-skip (`0.000 ms` on `HUDLess=YES` and `presentCallback=YES` titles; protects 1×1 px HUD, crosshairs, and swaying dialogue on `No-HUDLess` titles like *Cyberpunk 2077*).
  - **Background PSO Prewarm:** Compiles `pass190` variants off the hot present path with lock-free `ensureMultiResources` and cached `diagInspCsBlob` for zero-hitch live mode switches.
- **Hardened `AUTO-HUDLESS-GUARD` & `HUD-FIX`:** Automatically detects broken all-black HUDLess textures (e.g., *Cyberpunk 2077* FSR 4 FG) without false positives on dark scenes and without mid-gameplay re-probe flashes; composites HUD onto `3×–6×` extra frames on `presentCallback` titles (`HudFix=1`).

### Zero-Gap Fixed-Multiplier `Auto` Mode (formerly `DFG`)
- Dynamically selects a locked integer multiplier (`2×..6×`) to fill the active VRR ceiling or manual `DfgTargetFps` target using a **zero-gap fixed-multiplier tier model** (`<96%` Step-UP / `>=103%` Step-DOWN with `+7%` hysteresis) — eliminating oscillation and base-preservation jitter while leaving fixed `2×–6×` modes untouched.

### Uniform `1/N` Early-G0 + Pre-Staged RT Pacer Across All 5 SwapChain Copies
Binary analysis of FSR 4.0.2 identified **5 compiled copies** of `FrameInterpolationSwapChainDX12`'s pacer thread (`RVA 0x00D117`, `0x00F836`, `0x00FE26`, `0x0103D7`, `0x0FF3F6`).
- `installAmdPacerHook()` patches all 5/5 copies with a shared trampoline that:
  1. Splits `delay[0]` and `delay[1]` dynamically as `1/N` + `(N-1)/N` across `2×–6×` with **Early-G0 + Absolute-Deadline** pacing and pre-staged RT sub-frame blits.
  2. Uses outlier-guarded soft pacer resets (`upgradePacerReset(1)`) and raised `pushFgPair` queue depth (`>= 6`) for early-`ffxDispatch` engines (e.g., RE Engine / *Pragmata*).
  3. Upgrades SwapChain buffers to `MIN_REAL_SWAPCHAIN_BUFFERS = 12` (`CMD_RING_SLOTS = 48`) and supports automatic or forced Tear-Free Mailbox (`TearFree=1`).

### AMD Anti-Lag 2 `0x0C + 0x04` Delag Keepalive Protocol (`v1.5.6`)
Games integrating AMD Anti-Lag 2 (`amd_ags_x64.dll`) signal frame interpolation state to `amdxc64.dll`'s `Delag` engine via SwapChain PrivateData GUID `{5083AE5B-8070-4FCA-8EE5-3582DD367D13}`:
- **Root Cause Found in `v1.5.6`:** Disassembly of `amdxc64.dll` (`Delag`) + Game-Thread `RtlVirtualUnwind` stack sampling proved that emitting `5×` `INTERPOLATED (0x0C)` tags per base frame in `6×` uncapped gameplay (`450–690 FPS`) wrapped `Delag`'s 6-frame bucket ring in `1.2` base frames, triggering repeated `100 ms` `Delag::WaitForSlotFence` timeouts (`108 ms / 210 ms` stalls).
- **Solution (`markAmdAntiLag2ExtraSubFrame`):** On each extra sub-frame (`G1..G4`), NoExcuse submits `0x0C` (refreshes `g_al2FgActiveCountdown=4` so Anti-Lag 2 remains aware FG is active) immediately followed by `0x04` (clears `g_bIsInterpolated=0`). This keeps `Delag` advancing **once per base frame on `G0`** (exact stock `2×` cadence), eliminating `6×` uncapped stalls completely with **zero FPS cap and zero VRR requirement**.

---

## 4. Zero-Dependency 8-Theme TrueType DX12 Compute Overlay (`src/mfg_overlay.h` & `src/mfg_overlay_ui.h`)

- Renders a dirty-rect-cached TrueType UI (`Vice Sunset` default, `Fluent`, `Tactical`, `Minimal`, `Compact`, `Classic`, plus `Crimson` and `Light` added in `v1.5.7.8`; `OVERLAY_THEME_COUNT = 8`) onto a staging patch composited via a single CS 6.6 compute shader (`tools/gen_mfg_overlay.cpp`) with zero ImGui, zero D3D11On12, and zero external hook libraries.
- Supports SDR (`sRGB`, 8-bit & 10-bit), HDR10 (`PQ / ST.2084`), and scRGB (`FP16 linear`) swapchains with automatic BGRA swizzle and arrow-only input capture (`OverlayInputBlocker`).

---

## 5. OptiScaler Plugin SDK v3 & NVNGX DLSSG Bridge (`v1.5.8`)

- **OptiScaler Plugin Host (`src/optiscaler_plugin.h`, `src/wrapper.cpp`):** Exports `OptiPluginInit` (API v3) to register the `PLUGINS → NoExcuse-FG` tab and read/write settings in `OptiScaler.ini`. Once `RegisterTab` succeeds, `mfg::setOptiPluginHosted(true)` suppresses all built-in `[Home]` input polling, `OverlayInputBlocker`, and overlay drawing, and switches `NoExcuseFG_HasMenu()` from `1` to `0`.
- **14-Export NVNGX DLSSG Bridge (`src/dlssg_bridge.h`, `src/exports.def`):** Implements the MSVC x64 reverse-overload `NVSDK_NGX_Parameter` vtable (`NgxParamVtbl` + thread-safe `NgxParamBag`) and translates `NVSDK_NGX_D3D12_*` calls (`DLSSG.MultiFrameCountMax = 5`, `2×–6×`) onto NoExcuse-FG's pure-compute FFX MLFG + `pass190_multi` pipeline (`Index == 1` dispatches MLFG; `Index == 2..5` copies from `extraRing` via `safeCopyTexture`, with reset-frame anti-leak, `DLSSG.MVecsSubrectWidth/Height` display-res detection, `UNORDERED_ACCESS` vs `COMMON` output state handling, and locked `DLL_PROCESS_DETACH` cleanup).
- **Native `amdxc64.dll` Anti-Lag 2 Guard (`src/mfg_swapchain.h`):** `isNativeAmdAntiLag2Ext` validates via `GetModuleHandleExA` that `IAmdExtAntiLagApi` vtable entries reside in `amdxc64.dll` / `amdxcstub64.dll` before issuing `0x0C + 0x04` keepalive markers, avoiding proxy double-marking when hosted under third-party wrappers.
