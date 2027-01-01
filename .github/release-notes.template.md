# NoExcuse-FG __TAG__ - Pre-Input Reflex/PCL QueueCut & 2-Thread Bresenham Pacing (Preview)

> [!NOTE]
> **Preview Build (`__TAG__`):** Published from `dev` on top of `v1.8.0` to validate the new pre-input Reflex/PCL QueueCut hook and 2-thread Bresenham phase controller across a wider set of games before promoting to `v1.8.1` stable.

## What's New in __TAG__ (vs `v1.8.0`)

### 1. Pre-Input Reflex / Streamline PCL Binding for NoExcuse-QC (`QueueCut`)
- **Pre-Input Latency Pacing (`src/noexcuse_reflex_hook.h`):** I added an x64 inline detour layer for `NvAPI_D3D_Sleep`, `NvAPI_D3D_SetSleepMode`, `NvAPI_D3D_SetLatencyMarker`, and `sl.reflex` / `sl.pcl` so QueueCut can pace frames at the game's simulation/input boundary instead of sleeping post-Present.
- **OptiScaler Fakenvapi Takeover & Handback:** When hosted inside OptiScaler with `fakenvapi`, QueueCut cleanly takes over fakenvapi Reflex pacing (excluding native NVIDIA Reflex `LowLatencyOutput=6`, where it yields to real Reflex), supports `LowLatencyOutput=7` (FPS Limiter, AL2 OFF) host-sleep deduction, and restores full handback when QueueCut is disabled or timed out.
- **Streamline PCL Fallback:** Automatically falls back to PCL marker pacing when `NvAPI_D3D_Sleep` is not invoked.

### 2. Smooth 2-Thread Reflex Pace Clock (`src/noexcuse_qc.h`)
- **Bresenham Phase Cushion:** I reworked the 2-thread Game/Render QueueCut phase controller to smooth fractional pacing intervals with a Bresenham phase cushion, reducing `Present` queue drift and frame-time spikes while preserving base FPS and GPU utilization.
- **Full `v1.8.0` Interop Preserved:** Keeps Luma DX11-DX12 dual-SwapChain vtable isolation and idle `DirectFallback` Anti-Lag 2 guards (`Case 58`) alongside the new Reflex/PCL QueueCut regression suite (`Case 59`).

---

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Toolchain & Binary Audit | DXC `1.8.2502.8` shader compilation + `objdump -p` zero-MinGW audit (2/2 binaries: wrapper DLL + `noexcuse_tools.exe`) | **PASS (2/2)** |
| Procedural 1440p 3D - MLFG Regression | RX 7800 XT RDNA 3 `4x` (`33.93 dB / 0.9480`) + RDNA 2 `FAST 2x` (`33.24 dB / 0.9395`) | **PASS (`devRem=0`)** |
| MPI Sintel Real Ground-Truth | RDNA 2 `FAST` (`alley_2`): `AvgPSNR=33.32 dB / AvgSSIM=0.9533` | **PASS (`devRem=0`)** |
| Cross-Engine & OptiScaler Suites | Cross-Engine Stress (**59/59** cases incl. Case 58 Luma + Case 59 Reflex-QC) + OptiScaler Plugin v3 / DLSSG Bridge (`OPTISCALER_DLSSG_ALL_PASSED`) | **PASS (59/59 + DLSSG)** |

</details>

---

> [!CAUTION]
> **Single-Player Only - Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL and `noexcuse_tools.exe` are compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
