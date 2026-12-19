# NoExcuse-FG __TAG__ — Decoupled Unified `[Home]` Menu (`NoExcuseSR_Menu*` ABI v1)

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.6):** Decouples the unified `[Home]` menu from **NoExcuse-SR** by replacing hardcoded `SR Mode` / `RCAS` rows with a versioned, data-driven C ABI v1 host (`NoExcuseSR_MenuGetCount`, `NoExcuseSR_MenuGetRow`, `NoExcuseSR_MenuAction`). Future **NoExcuse-SR** updates that add, remove, rename, or modify rows/tooltips no longer require updating NoExcuse-FG. Zero shader generator changes; existing `v1.5.6–v1.5.7.6` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.6)

### 1. Data-Driven Generic Menu Host (`src/mfg_overlay_ui.h`, `src/mfg_overlay.h`)
- **Versioned `NoExcuseMenuRowV1` POD Contract (`272 B`):** Supports `SEGMENTS` (2–4 pills), `STEPPER` (`[-]` `[value]` `[+]` + optional reset pill), and `TOGGLE` controls (up to `NE_SR_MENU_MAX_ROWS = 6` dynamic rows) with dynamic hover tooltips and accent hints.
- **Dynamic Canvas & Exact Backbuffer Guard:** Raised `OVERLAY_MAX_H` / `ModernOverlayCanvas::MAX_H` from `504` to `640` and moved the exact `pw`/`ph` backbuffer bounds check after layout so small resolutions and synthetic tests remain unaffected.
- **Full Two-Way Backwards Compatibility:** Automatically prefers `NoExcuseSR_Menu*` ABI v1 (`NoExcuse-SR v2.1.3+`) across `amd_fidelityfx_upscaler_dx12.dll`, `amd_fidelityfx_dx12.dll`, and `amd_fidelityfx_loader_dx12.dll`, and seamlessly falls back to legacy `NoExcuseSR_HasTurbo`/`GetMode`/`SetMode`/`GetSharpness`/`SetSharpness`/`GetGameSharpness` exports (`NoExcuse-SR v2.1.0–v2.1.2`).
- **Generic Input, Hover, Hash & Classic Row Handling:** Routes mouse hover, clicks, keyboard navigation (`Left`/`Right`/`Enter`/digits), control hashing, and Classic theme row text generically through `invokeSrMenuAction` / `getSrMenuRow`.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` SwapChain Suite (`test_mfg_swapchain.exe`) | Live DX12 `Auto / 2×–6×` pacing, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| RDNA 2 `FAST` + Live Hot-Swap (`test_mfg_swapchain.exe`) | Emulated RDNA 2 `FAST` + live scale hot-swap, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 18 isolated engine/edge-case scenarios, `devRem=0x00000000` | **18/18 PASS** |
| SR↔FG ABI v1 Smoke Test (`test_sr_fg_menu_abi.cpp`) | `NoExcuseSR_MenuGetCount/GetRow/Action`, `structSize=272` validation, 3 synthetic future-SR rows (`506×506`, `hitSr=3`) | **PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.7` (`FileVersion=4.0.2.4570`) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.6`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.1.3+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder (Modular or Monolithic) for decoupled unified `[Home]` menu control (`NoExcuse-SR v2.1.0–v2.1.2` also remain supported).
3. Launch the game, enable FSR Frame Generation, and press `Home` to control Frame Generation and (when installed) Super Resolution live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
