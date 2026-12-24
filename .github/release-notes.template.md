# NoExcuse-FG __TAG__ — RDNA 4/3/2 Disocclusion & Pacing Fix, Async Depth Sync & OptiScaler RDNA 2 UI

> [!NOTE]
> **Stable Release (__TAG__ vs `v1.5.9.5`):** Consolidates all `v1.5.9.6-preview.1`–`preview.6` fixes into a verified stable build across **RDNA 4 / 3 / 2** and **all installation paths** (official Launcher, direct FFX, and OptiScaler v10+ Plugin) with **0.00 ms added latency**. Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Fix `3x–6x` Disocclusion Fragments & Overshoot Weight Flip (`tools/gen_mfg_pass190.cpp`, #8)
- Added AMD neural mask & splat side-validity confidence (`nearConfS0/S1`, `nearConfF0/F1`) across all four `pass190_multi` shader families (`Multi`, `MultiClean`, `MultiDepth`, `MultiCleanDepth`) and `pass190_t50_antighost`, preventing `photoBias`, `agBias`, and far-side overshoot redirection from stamping occluded character/boot fragments onto disoccluded background.
- Smoothly pulls far-side overshoot back toward AMD's verified `t = 0.50` sample when the opposite side is disoccluded, and softens slow-edge `Halo Guard` thresholds (`smoothstep(2.5, 5.5, v)`).

### 2. Fix `Async=ON` `DEPTH-AWARE` 1-Frame Z-Buffer Desync (`src/mfg_swapchain.h`, #8)
- Upgraded `DEPTH_RING_SLOTS` from `4` to `8` with exact `frameID` / predecessor matching between `PREPARE` and async `FG DISPATCH`, eliminating 1–2 px jagged silhouette cutouts when `Depth-Aware` is enabled with Async Compute (`CASE 27`: `rdna2_fast_async_depth_disocclusion_4x`).

### 3. RDNA 4 `3x–6x` Hardware Flip Meter Bypass & No-HUDLess Shadow/Limb Block Fix (#7)
- Routed `3x–6x` on RDNA 4 past AMD's `2x`-only Hardware Flip Meter (`RVA 0x103E18`) to uniform `1/N` CPU pacing while keeping `2x` native HW Flip Meter untouched.
- Fixed No-HUDLess `8×4` wave-flood shadow striping, `t = 0.50` mask overrides, and `2x` GPU-phase alignment (`ema2xG0LateMs`, `CASE 24`–`26`).

### 4. `3x` High-FPS Pacing Recovery, Persistent `AUTO-HUDLESS-GUARD` & Async GPU Probe (#3)
- Fixed `3x` high-FPS `fifo=2` inverted-phase recovery (`CASE 23`) and hardened persistent `AUTO-HUDLESS-GUARD` fallback detection, including static/low-flow exact-zero HUDLess auto-detach past `seq >= 210` (`CASE 28`).
- Moved `D3DKMTQueryStatistics` GPU utilization polling to a dedicated low-priority background thread so kernel queries never stall the Game Thread.

### 5. OptiScaler v10+ Plugin (Experimental) & RDNA 2 Live Profile UI (`src/wrapper.cpp`, #8)
- Fixed OptiScaler tab RDNA 2 detection across all profile codes (`2 / 28 / 29 / 30`), exposing live hot-swap **RDNA 2 Profile (`Native FP16 100% / Quality / Balanced / Fast`)** + **Neural Scale (`75% / 50%`)** on RDNA 2 and **Neural Scale (`100% / 75% / 50%`)** on RDNA 3 (with live auto-save to `OptiScaler.ini`).
- Compacted the OptiScaler status banner (`%dx | Base -> Out FPS | MLFG ms | Arch @ Hz`) to eliminate line wrapping and added version display + RDNA 2 profile guidance tooltip.
- Added OptiScaler Anti-Lag 2 `2x–6x` keepalive (`0x0C + 0x04`) and standalone `optiscaler-plugin-noexcuse-fg-__TAG__.zip` packaging with `Setup_NoExcuse_FG_OptiScaler.bat`.

---

## Known Notes & Limitations

> [!WARNING]
> - **OptiScaler Plugin Integration (Experimental):** The OptiScaler v10+ plugin bridge (`optiscaler-plugin-noexcuse-fg-__TAG__.zip`) is currently **experimental** and may exhibit game-specific or UI/state issues. For the most stable experience, use the standard native FFX / NoExcuse Launcher installation.
> - **Lower GPU Utilization in Some Titles (Especially on RDNA 2):** In certain titles running `4x–6x` with Anti-Lag 2 + Async Compute active (most notably reported on **RDNA 2** GPUs), GPU utilization may sit slightly lower (~82–86%) with a modest base FPS reduction compared to `2x`, while maintaining clean low output jitter (`~0.24–0.29 ms`). We are continuing to investigate a zero-jitter solution for future releases.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`28/28`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |
| Physical RDNA 2 Live Test (#8) | RX 6900 XT (`1440p @ 180 Hz`, *Ratchet & Clank: Rift Apart*, OptiScaler) — `Balanced INT8 100%` `4x`: `43.4 -> 173.7 FPS`, `mlfgGpu 5.6 ms`, `125,191` presents, 7 live hot-swaps | **VERIFIED** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
