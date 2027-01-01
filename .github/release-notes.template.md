# NoExcuse-FG __TAG__ - MSFS 2024 Resolution-Switch TDR Fix & Pre-Input Reflex/PCL QueueCut (Preview)

> [!NOTE]
> **Preview Build (`__TAG__`):** Published from `dev` on top of `v1.8.1-preview.1` to fix the *Microsoft Flight Simulator 2024* resolution/context-switch `DXGI_ERROR_DEVICE_HUNG` driver crash (#26) alongside the pre-input Reflex/PCL QueueCut hook and 2-thread Bresenham phase controller before promoting to `v1.8.1` stable.

## What's New in __TAG__ (vs `v1.8.1-preview.1` & `v1.8.0`)

### 1. Fix *Microsoft Flight Simulator 2024* Driver Crash / TDR on Resolution & Context Switch (#26)
- **GPU-Safe Deferred Release for Depth & Extra-Frame Rings:** When a game switches render resolution or spawns a second Frame Generation context without a SwapChain `ResizeBuffers` (such as MSFS 2024 transitioning from `3840x2160` loading to `2560x1440` before the main menu with `DepthAware` / `Halo Guard` enabled), my depth capture ring (`depthRing[0..7]`) and MFG extra-frame ring (`extraRing` / `g0RawRing` / `hudTex`) now retire old DX12 textures into deferred-release queues (`depthRetired` / `extraRetired`, reclaimed after `>= 16` frames and `>= 500 ms`) instead of calling `Release()` while Direct and Async Compute queues are still referencing them.
- **Safe Teardown & Dead-Device Prewarm Guard:** `finishDestroyContext` now drains the Present queue and cancels/joins any in-flight depth prewarm thread before releasing device-level depth/telemetry/extra resources, `ensureDeferredRealSaveTex` drains before resize release, and `getOrCreatePso` logs `GetDeviceRemovedReason()` and cancels background PSO prewarm immediately on device removal.
- **Regression Coverage (`Case 60`):** Added an isolated DX12 stress scenario covering Async `3x` + `DepthAware=1` + `FgGuard=1` + `AntiGhost=1` with an overlapping second FG context and DRS resolution switches (`devRem=0x00000000`).

### 2. Included from `v1.8.1-preview.1`: Pre-Input Reflex / Streamline PCL QueueCut & 2-Thread Bresenham Pacing
- **Pre-Input Latency Pacing (`src/noexcuse_reflex_hook.h`):** x64 inline detour layer for `NvAPI_D3D_Sleep`, `NvAPI_D3D_SetSleepMode`, `NvAPI_D3D_SetLatencyMarker`, and `sl.reflex` / `sl.pcl` with OptiScaler `fakenvapi` takeover/handback, `LowLatencyOutput=7` host-sleep deduction, native NVIDIA Reflex yield, and PCL marker fallback.
- **Smooth 2-Thread Reflex Pace Clock (`src/noexcuse_qc.h`):** Bresenham phase cushion for fractional pacing intervals, plus preserved Luma DX11-DX12 dual-SwapChain vtable isolation (`Case 58`) and Reflex/PCL QueueCut regression suite (`Case 59`).

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D - MLFG Regression | RX 7800 XT RDNA 3 `4x` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2x` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**60/60** cases incl. Case 58 Luma + Case 59 Reflex-QC + Case 60 MSFS 2024 TDR fix) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (60/60 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only - Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
