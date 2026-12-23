# NoExcuse-FG __TAG__ — `dev` Preview Build (OptiScaler Anti-Lag 2 Keepalive & 3x High-FPS Phase Fix)

> [!NOTE]
> **Pre-Release Preview (__TAG__ from `dev` vs stable `v1.5.9.5`):** Fixes **OptiScaler v10+ default `LowLatencyOutput = Auto / Anti-Lag 2`** `70–150 ms` Delag stalls across `2x–6x`, on top of `preview.1`'s `3x` high-FPS / `fifo=2` inverted-phase recovery fix (#3). Fully reuses existing `v1.5.6–v1.5.9.5` local shader packs with zero recompilation wait. Stable users remain on `v1.5.9.5` (`Latest`) until preview testing completes.

## What's New in __TAG__ (vs v1.5.9.5)

### 1. Fix OptiScaler v10+ `LowLatencyOutput = Anti-Lag 2 / Auto` `70–150 ms` Stall (`src/mfg_swapchain.h`)
- **Root Cause Fixed:** When hosted as an OptiScaler v10+ plugin (`OptiPluginInit`), OptiScaler hooks `IAmdExtAntiLagApi` through `dxgi.dll`. Previously, `isNativeAmdAntiLag2Ext` skipped any non-`amdxc64.dll` vtable, leaving `2x–6x` generated sub-frames unmarked under OptiScaler's default `LowLatencyOutput = Auto` (Anti-Lag 2) and causing `Delag::WaitForSlotFence` `70–150 ms` stalls.
- **OptiScaler-Hosted Keepalive (`0x0C + 0x04`):** When `optiPluginHosted == true`, allows `isUsableAmdAntiLag2Ext` on OptiScaler-hooked `IAmdExtAntiLagApi` interfaces (`realSC`, `proxySC`, and direct fallback) and issues `0x0C + 0x04` keepalive on `2x` `G0` and `3x–6x` extra sub-frames.
- **Zero Impact on Standalone Games:** Strictly gated behind `optiPluginHosted == true` (`0.00 ms` delta, identical standalone path).
- **Live Verification (*Crimson Desert* + OptiScaler v10 `LowLatencyOutput = Anti-Lag 2`, RX 7800 XT `2560×1440`):** `2x` `59.5 -> 119.1 FPS`, `3x` `52.7 -> 158.2 FPS`, `4x` `54.0 -> 216.0 FPS`, `5x` `48.0 -> 239.9 FPS`, `6x` `49.9 -> 299.3 FPS` (`dtR2G0=3.18 ms`, `subDt=3.18 ms`, `gapG2R=3.17 ms`, `0` in-game stalls).

### 2. Fix `3x` High-FPS / `fifo=2` Inverted-Phase Recovery & `subDt` Collapse (`src/mfg_swapchain.h`, #3)
- **Root Cause Fixed (`phaseSkipNextGen` self-re-inversion):** When `presentQueueFifo.size() <= 2` (normal depth on `Async=OFF` games like *Pragmata*), `phaseSkipNextGen` previously popped both `{true, false}` entries, emptying the FIFO to `0`. The immediately-following `G0(k+1)` (`0.2–0.5 ms` later) hit an empty queue, ran `CASE 2`, re-inverted the stream on the next frame, and tripped `phaseFixEmptyFollowup` to lock the inverted state for 120 bursts. `phaseSkipNextGen` now preserves the single `{true, false}` pair when `size <= 2` (only discarding stale pairs when `size >= 4`) so `G0(k+1)` immediately heals in-phase with zero empty-FIFO re-inversion.
- **High-FPS `3x` `invertedSig` Threshold:** Lowered `lastGenRemMs` floor from `8.0 ms` to `5.0 ms` (with `lastGenBaseMs >= 8.0 ms`) and switched from post-tightening `lastGenSubDtMs` to un-tightened `lastGenAmdStepMs >= 1.8 ms`, so `3x` above 83 Base FPS (`rem = 6.7–7.9 ms`) detects and heals true `G0/R` inversion cleanly.
- **Late-`G0` Tightening Guard:** Prevents late-`G0` deadline tightening from collapsing `subDt` (`4.06 -> 1.16 ms`) when the stream is already showing inverted-phase signatures (`gapG2R < 0.90 ms` and `dtR2G0 >= 0.72 * amdD1`).

### 3. New Isolated DX12 Regression Test (`tests/test_cross_engine_stress.cpp`)
- Added **`CASE 23` (`3x_high_fps_async_off_fifo2_phase`)**: FFX-SwapChain `3X` + `RGB10A2_UNORM` + `HUDLess=YES` + `Async=OFF` at ~90–100 Base FPS (`rem < 8.0 ms`) with `FG OFF->ON` transitions, verifying `MFG LIVE 3x`, `inv <= 1`, `suppressed == 0`, `stalls == 0`, and `devRem=0x00000000`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.6-preview.2` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`23/23`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
