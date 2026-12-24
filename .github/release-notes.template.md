# NoExcuse-FG __TAG__ — `dev` Preview Build (3x–6x Disocclusion Fix, Async Depth frameID Sync & OptiScaler RDNA 2 UI)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.5`):** Fixes the 3x–6x character/boot disocclusion fragments, Async `Depth-Aware` 1-frame Z-buffer desync, and hidden RDNA 2 profile controls in OptiScaler reported in #8 (RX 6900 XT / *Ratchet & Clank: Rift Apart*), benefiting **all installation paths** (official Launcher, direct FFX, and OptiScaler) across **RDNA 4 / 3 / 2** with **0.00 ms added latency**. Includes all `preview.1–preview.5` fixes (RDNA 4 `3x–6x` Flip Meter bypass & No-HUDLess shadow/hand block fix #7, `3x` high-FPS `fifo=2` phase recovery #3, persistent `AUTO-HUDLESS-GUARD`, OptiScaler Anti-Lag 2 keepalive & auto-save). Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.5` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Fix `3x–6x` Disocclusion Fragments & Overshoot Weight Flip (`tools/gen_mfg_pass190.cpp`, #8)
- **Root Cause:** On disoccluded background pixels behind fast-moving characters/limbs where AMD's neural mask already rejected the occluded frame (e.g., `ws0Base = 0.02`, `ws1Base = 0.98`), off-midpoint `photoBias`, `agBias`, and far-side `occ` redirection checked only `w > 1e-4` and flipped 100% of weight onto the occluded side — stamping dark character/boot fragments onto clean background (especially noticeable with 1/4-res scaled neural masks on RDNA 2 `FAST` / RDNA 3 scaled modes).
- **Fix:** Added AMD mask & splat side-validity confidence (`nearConfS0/S1`, `nearConfF0/F1`) across all four `pass190_multi` shader families (`Multi`, `MultiClean`, `MultiDepth`, `MultiCleanDepth`) and `pass190_t50_antighost`:
  - `photoBias` and `agBias` can never flip weight onto a disoccluded side rejected by AMD's `t = 0.50` mask.
  - When a far-side warp (`s > 1.0`) overshoots into an occluder while the opposite side is disoccluded, UV sampling smoothly pulls back toward AMD's verified-clean `t = 0.50` (`s = 1.0`) point instead of redirecting into the occluded frame.
  - Gated slow-motion `Halo Guard` `photoBias` with `smoothstep(2.5, 5.5, v)` so stationary/slow 1–2 px silhouettes keep clean anti-aliasing.

### 2. Fix `Async=ON` `DEPTH-AWARE` 1-Frame Z-Buffer Desync (`src/mfg_swapchain.h`, #8)
- **Root Cause:** Under `allowAsync=1`, the game thread can run `PREPARE(N+1)` before AMD's async FG worker dispatches `FG(N)`. Using global `depthPrevSlot / depthCurSlot` without `frameID` matching caused `pass190_multi` to bind 1-frame-ahead `(N, N+1)` depth against `(N-1, N)` RGB, producing 1–2 px jagged silhouette cutouts when `Depth=ON` was enabled.
- **Fix:** Expanded `DEPTH_RING_SLOTS` from `4` to `8` and recorded exact `frameID` / predecessor metadata per slot from `PREPARE` (`+16`) matched against `FG DISPATCH` (`+304`), cleanly falling back to velocity-only occlusion if no exact match exists.
- Added isolated DX12 regression test **`CASE 27` (`rdna2_fast_async_depth_disocclusion_4x`)** simulating 1-frame-ahead Async `PREPARE(f+1)` on RDNA 2 `FAST` with `Depth+Guard+AntiGhost=ON` (`darkGhost=0/2900`, `minLum=210`, `devRem=0x00000000`).

### 3. Fix OptiScaler Plugin UI RDNA 2 Detection & Add Live Neural Scale (`src/wrapper.cpp`, #8)
- Fixed `optiFgDrawTab` checking only `snap.archGen == 2` instead of all RDNA 2 profile codes (`2 / 28 / 29 / 30`), which previously misreported `RDNA 3` and hid the **RDNA 2 Speed Profile** combo on `RX 6000` GPUs running `Quality / Balanced / Fast`.
- Exposed live hot-swap **RDNA 2 Profile (`Native FP16 100% / Quality / Balanced / Fast`)** + **Neural Scale (`75% / 50%`)** on RDNA 2, and **Neural Scale (`100% / 75% / 50%`)** on RDNA 3, persisted via `OptiScaler.ini` (`NeuralScale`).

### 4. Included from `preview.1–preview.5`
- **RDNA 4 `3x–5x` Hardware Flip Meter 3x+ Bypass (`RVA 0x103E18`, #7):** Keeps `2x` native HW Flip Meter untouched while routing `3x–6x` to uniform `1/N` CPU pacing.
- **No-HUDLess `8×4` Shadow & Hand/Leg Block Fix (`CASE 25` & `CASE 26`, #7):** Eliminated wave-flood shadow striping and `t = 0.50` neural mask overrides.
- **`2x` GPU-Phase Alignment (`ema2xG0LateMs`, `CASE 24`, #7), `3x` High-FPS `fifo=2` Recovery (`CASE 23`, #3), Persistent `AUTO-HUDLESS-GUARD`, and OptiScaler Anti-Lag 2 Keepalive (`0x0C + 0x04`).**

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6-preview.6` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`27/27`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
