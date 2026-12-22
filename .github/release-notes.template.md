# NoExcuse-FG __TAG__ — Rich Zero-Overhead `[F6] COLLECT LOG` Diagnostics & Auto-HUDLess Guard Fix

> [!NOTE]
> **Maintenance & Diagnostics Release (__TAG__ vs v1.5.9.2):** Expands `[F6] COLLECT LOG` snapshots so a single attached log file now captures everything needed to diagnose RDNA 4/3/2 issues with **0.00 ms** gameplay overhead, and fixes a black loading-screen false-positive latch in `AUTO-HUDLESS-GUARD` (`19/19` Cross-Engine Stress PASS). Fully reuses existing `v1.5.6–v1.5.9.2` local shader packs with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9.2)

### 1. Zero-Overhead `[F6] COLLECT LOG` Diagnostics (`src/mfg_telemetry.h`, `src/mfg_swapchain.h`)
- **Embedded `rdna_mlfg.log` Excerpt (Head + Tail):** Automatically appends up to 16 KB (4 KB startup GPU/RDNA4/`pass190` init + 12 KB recent warnings/errors) into `mlfg_log_YYYYMMDD_HHMMSS.txt` using shared-read `CreateFileA` on the background writer thread (user paths remain sanitized as `%USERPROFILE%`).
- **Complete Runtime & Environment Header:** Adds `amdxc64.dll` exact file version (via dynamic `version.dll` lookup with zero new static imports), SwapChain path (`FFX-SC` / `DirectProxySC`, buffer count, TearFree Mailbox, Standalone vs OptiScaler-Plugin host), live feature flags (`HUD-FIX`, `Depth`, `HaloGuard`, `AntiGhost`, `HUDLessGuard` + trips), `pass190` 4K/8K clone counts & failure masks, session counters (`Presents`, `FgDispatches`, `DeviceRemoved` `HRESULT`), and loaded module detection (`OptiScaler`, `NVNGX-DLSSG`, `NoExcuse-SR`, `ReShade`, `RTSS`, `SpecialK`, `Wine/Proton`).
- **Zero Frame-Time Impact:** None of this code runs during normal frames — all reads and probes execute exclusively on the asynchronous background thread when `[F6]` / `[Home] -> COLLECT LOG [ENTER]` is manually pressed.

### 2. `AUTO-HUDLESS-GUARD` Black Loading-Screen Fix (`src/mfg_swapchain.h`)
- Raised the low-flow all-zero HUDLess warmup threshold from `seq >= 60` to `seq >= 180` so brief black loading screens with bright overlays no longer false-positive latch `AUTO-HUDLESS-GUARD` permanently while still detaching genuinely broken HUDLess buffers within a few seconds (`CASE 6: black_loading_autohudless` restored -> `19/19` Cross-Engine Stress PASS).

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.3` | **AUDIT PASS** |
| Synthetic DX12 Suites | RDNA 3 `6×`, RDNA 2 `FAST`, Cross-Engine Stress (`19/19`), OptiScaler/DLSSG (`36/36`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
