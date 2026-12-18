# NoExcuse-FG __TAG__ — Unified Live Pre-HUD `RCAS` Sharpness Control (`NoExcuse-SR v2.1.2+` Interop)

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.4):** Adds a live pre-HUD **FSR RCAS Sharpness** row (`- / Auto / Off / 10–100% / +`) inside the unified `[Home]` menu whenever [NoExcuse-SR v2.1.2+](https://github.com/versodv/noexcuse-sr/releases/latest) is loaded alongside NoExcuse-FG (Modular or Monolithic). Zero changes to the FG engine, shaders, pacer, shader caches, or `ConfigVersion` — existing `v1.5.6–v1.5.7.4` local shader packs are reused immediately with zero recompilation wait and 0.00 ms GPU delta.

## What's New in __TAG__ (vs v1.5.7.4)

### 1. Live Pre-HUD `RCAS` Sharpness Row in Unified `[Home]` Menu (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`)
- **Dynamic Interop Probe:** Probes `NoExcuseSR_GetSharpness`, `NoExcuseSR_SetSharpness`, and `NoExcuseSR_GetGameSharpness` from either `amd_fidelityfx_upscaler_dx12.dll` (Modular) or `amd_fidelityfx_dx12.dll` (Monolithic).
- **Full Mouse & Keyboard Control:** Adjust pre-HUD FSR RCAS sharpening live in 10% steps (`Auto ↔ Off ↔ 10%–100%`) using `-` / `+` / `Auto` clicks or Left/Right/Enter keys, while displaying the exact sharpness value the game natively sends (`Auto (100%)` or `Auto (Off)`).
- **Zero Impact When Unused:** Adds `0 px` and `0.00 ms` overhead when `NoExcuse-SR v2.1.2+` is not loaded; canvas height expanded cleanly (`OVERLAY_MAX_H = 504`) to accommodate both `SR Mode` and `RCAS` rows without clipping.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` SwapChain Suite (`test_mfg_swapchain.exe`) | Live DX12 `Auto / 2×–6×` pacing, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| RDNA 2 `FAST` + Live Hot-Swap (`test_mfg_swapchain.exe`) | Emulated RDNA 2 `FAST` + live scale hot-swap, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 17 isolated engine/edge-case scenarios, `devRem=0x00000000` | **17/17 PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.5` (`FileVersion=4.0.2.4568`, zero stale `1.5.7.4` strings) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.4`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.1.2+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder (Modular or Monolithic) to unlock both `SR Mode: [FSR4+] [FSR4-]` and live pre-HUD `RCAS` sharpness inside `[Home]`.
3. Launch the game, enable FSR Frame Generation, and press `Home` to control Frame Generation and (when installed) Super Resolution live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
