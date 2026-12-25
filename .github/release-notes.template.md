# NoExcuse-FG __TAG__ — Fix `AUTO-HUDLESS-GUARD` False Fallback on Healthy FSR 3.1 → MLFG 4.0.2 HUDLess

> [!NOTE]
> **Stable Hotfix Release (__TAG__ vs `v1.5.9.7`):** Fixes a false-positive `AUTO-HUDLESS-GUARD` fallback that could detach a healthy, live-updating `HUDLessColor` texture (e.g., *Cyberpunk 2077* in-game **FSR 3.1 FG** → automatic **FSR 4.0.2 MLFG + 2×–6× MFG**) when full-screen 2D menus, pause screens, or vignettes differ from the 3D scene during subtle motion. Fully reuses existing `v1.5.6–v1.5.9.7` local shader packs with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9.7)

### 1. Fix `AUTO-HUDLESS-GUARD` False-Positive Detach on Live 3D `HUDLessColor` (`src/mfg_pass190_dispatch.h`)
- Tightened `mismatchBroken` to trigger **only** when `HUDLessColor` itself is dim/empty (`rgb1Lit < 6/25`), preventing full-screen 2D overlays (main menu, pause, map, inventory, vignette) over an illuminated, frame-updating 3D `HUDLessColor` (`rgb1Lit >= 6/25`, `staleSame < 23/25`, zero NaN/Inf) from falsely latching `HUDLess=NO (FALLBACK)`.
- Allowed `cleanHealthyHudless` to lock `OK` cleanly during confirmed gameplay motion when `HUDLessColor` is verified bright and actively updating (`rgb1Lit >= 12/25`, `staleSame < 16/25`, `badVal == 0`).
- Preserves 100% of broken-HUDLess protection (`exact-zero`, `static exact-zero`, `stale-frozen`, and `corrupt-NaN` guards remain intact).

### 2. Includes All `v1.5.9.7` Highlights
- Automatic **FSR 3.1.6 → FSR 4.0.2 MLFG + `2×–6×` MFG** upgrade (`UpgradeFsr31=1` default) preserving each game's native FSR 3.1 `HUDLessColor` pipeline.
- Modularized `src/mfg_swapchain.h` → 9 cohesive `src/mfg_*.h` modules and `QueueCut=Off` default.

---

## Known Notes & Limitations

> [!WARNING]
> - **OptiScaler Plugin Integration (Experimental):** The OptiScaler v10+ plugin bridge (`optiscaler-plugin-noexcuse-fg-__TAG__.zip`) is currently **experimental**. For the most stable experience, use the standard native FFX / NoExcuse Launcher installation.
> - **Cyberpunk 2077 Tip:** Select **FSR 3.1 Frame Generation** in-game to get real `HUDLess=YES` (zero HUD ghosting) automatically upgraded to **FSR 4.0.2 MLFG + `2×–6×` MFG**.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.8` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`33/33`), OptiScaler DLSSG (`36/36`) | **4/4 PASS** |
| Live *Cyberpunk 2077* Test | RX 7800 XT (`1440p @ 240 Hz`, RT ON, FSR 3.1 FG → MLFG `6x`, `HUDLess=YES`): `mlfgGpu 2.09–3.04 ms`, `0.29 ms` jitter, zero HUD ghosting | **VERIFIED** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
