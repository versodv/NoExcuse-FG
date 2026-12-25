# NoExcuse-FG __TAG__ — Automatic FSR 3.1 → FSR 4.0.2 MLFG + 6x MFG Upgrade (Real HUDLess Fix) & Modular Engine

> [!NOTE]
> **Stable Release (__TAG__ vs `v1.5.9.6`):** Automatically upgrades explicit FSR 3.1.6 Frame Generation requests to full **FSR 4.0.2 MLFG + `2x–6x` MFG** while preserving each game's native FSR 3.1 `HUDLessColor` pipeline — unlocking real `HUDLess=YES` with zero HUD ghosting in titles like *Cyberpunk 2077* where the game's FSR 4 FG toggle leaves `HUDLessColor` blank. Fully reuses existing `v1.5.6–v1.5.9.6` local shader packs with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9.6)

### 1. Automatic FSR 3.1.6 → FSR 4.0.2 MLFG + `2x–6x` MFG Upgrade (`src/wrapper.cpp`, `UpgradeFsr31=1`)
- When a game explicitly requests FSR 3.1.6 (`OVERRIDE_VERSION = 0xF600000000C01006`), NoExcuse-FG now transparently upgrades the context to **FSR 4.0.2 MLFG + RDNA 4/3/2 `2x–6x` MFG** while keeping the game's FSR 3.1 `HUDLessColor` pipeline intact (with automatic `>4K` safety fallback and stock 3.1.6 fallback if needed; opt out via `UpgradeFsr31=0` in `rdna3_mlfg.ini`).
- **Live Verified in *Cyberpunk 2077* (RX 7800 XT, `1440p @ 240 Hz`, RT ON):** Selecting in-game **FSR 3.1 Frame Generation** restores a live, full-color `HUDLessColor` (`HUDLess=YES`, razor-sharp UI, zero HUD ghosting) while running full **FSR 4.0.2 MLFG + `6x` MFG** (`mlfgGpu ~2.09–3.04 ms`, `0.32 ms` output jitter).

### 2. Modularized MFG Engine Architecture (`src/mfg_swapchain.h` → 9 `src/mfg_*.h` Modules)
- Split the 11,854-line `src/mfg_swapchain.h` into 9 cohesive, zero-overhead headers (`mfg_state.h`, `mfg_pacer_al2.h`, `mfg_engine_init.h`, `mfg_hudfix_blit.h`, `mfg_pass190_dispatch.h`, `mfg_proxy_present.h`, `mfg_real_present.h`, `mfg_direct_swapchain.h`, `mfg_dispatch.h`) behind a 46-line umbrella header with identical compiled binary output.

### 3. No-HUDLess Fallback & Experimental `QueueCut` Foundation (`QueueCut=Off` by Default)
- Added `pass190_nohud_post` refinements and the experimental `NoExcuse-QC` (`QueueCut`) adaptive low-latency engine (`src/noexcuse_qc.h`, verified by 5 new stress tests `CASE 29–33`).
- `QueueCut` is **disabled by default (`QueueCut=Off`)** in `rdna3_mlfg.ini` and hidden from the `[Home]` and OptiScaler menus in this stable release while non-Anti-Lag 2 tuning continues.

---

## Known Notes & Limitations

> [!WARNING]
> - **OptiScaler Plugin Integration (Experimental):** The OptiScaler v10+ plugin bridge (`optiscaler-plugin-noexcuse-fg-__TAG__.zip`) is currently **experimental**. For the most stable experience, use the standard native FFX / NoExcuse Launcher installation.
> - **Cyberpunk 2077 Tip:** Select **FSR 3.1 Frame Generation** in-game to get real `HUDLess=YES` (zero HUD ghosting) automatically upgraded to **FSR 4.0.2 MLFG + `2x–6x` MFG**.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.7` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`33/33`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |
| Live *Cyberpunk 2077* Test | RX 7800 XT (`1440p @ 240 Hz`, RT ON, FSR 3.1 FG → MLFG `6x`, `HUDLess=YES`): `mlfgGpu 2.09–3.04 ms`, `0.32 ms` jitter, zero HUD ghosting | **VERIFIED** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
