# NoExcuse-FG __TAG__ — Unified NoExcuse-SR Menu Integration + FSR 4.0.2 MLFG (Auto / 2×–6×)

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.1):** Adds automatic single-menu integration with [NoExcuse-SR v2.1.0+](https://github.com/versodv/noexcuse-sr/releases/latest) (`SR Mode: [FSR4+] [FSR4-]` live toggle inside `[Home]` when both are installed, with zero UI changes when NoExcuse-FG is installed alone). Core MLFG shaders and pacing are unchanged — existing `v1.5.6–v1.5.7.1` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.1)

### 1. Unified Menu with NoExcuse-SR v2.1.0+ (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`, `src/wrapper.cpp`, `src/exports.def`)
- **Zero Duplicate Menus (`NoExcuseFG_HasMenu`):** Exports `NoExcuseFG_HasMenu()` so NoExcuse-SR v2.1.0+ automatically hides its standalone overlay when running alongside NoExcuse-FG.
- **Conditional `SR Mode: [FSR4+] [FSR4-]` Control:** Queries `amd_fidelityfx_upscaler_dx12.dll` (`NoExcuseSR_HasTurbo`, `NoExcuseSR_GetMode`, `NoExcuseSR_SetMode`) at runtime:
  - When NoExcuse-SR v2.1.0+ is loaded: displays a single `SR Mode: [FSR4+] [FSR4-]` row inside `[Home]` (keyboard + mouse + hover descriptions: `FSR4+`: better than Stock FSR 4 + lower GPU time at 1080p–4K; `FSR4-`: −32% to −41% GPU time, flat frametime).
  - When NoExcuse-SR is not installed: renders zero upscaler controls and adds 0 px to the menu.
- **Version Clarifications:**
  - `NoExcuse-FG` `v1.5.7.2` DLL `FileVersion` (`4.0.2.4567`) identifies the **FSR 4.0.2 Frame Generation** wrapper (`amd_fidelityfx_framegeneration_dx12.dll`).
  - `NoExcuse-SR` `v2.1.0` targets AMD's separate **FSR 4.1.2.4555 Super Resolution** DLL (`amd_fidelityfx_upscaler_dx12.dll`).

### 2. Combined NoExcuse-SR v2.1.0 + NoExcuse-FG __TAG__ GPU Timings (RX 7800 XT)
Measured on the same DX12 command list (20 warm + 50 meas median, 2× MLFG 100%, `HUDLess=YES`):

| Resolution & Preset | Configuration | SR Time | MLFG Time | Total (SR + FG) | Combined Delta |
| :--- | :--- | :---: | :---: | :---: | :---: |
| 1440p Quality + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 1.618 ms | 1.315 ms | 2.936 ms | Baseline |
| 1440p Quality + 2× MLFG | `FSR4+` + NoExcuse-FG | 1.374 ms | 1.323 ms | 2.694 ms | **−0.242 ms (−8.2%)** |
| 1440p Quality + 2× MLFG | `FSR4-` + NoExcuse-FG | 0.995 ms | 1.311 ms | 2.309 ms | **−0.627 ms (−21.3%)** |
| 4K Perf + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 3.435 ms | 2.539 ms | 5.987 ms | Baseline |
| 4K Perf + 2× MLFG | `FSR4+` + NoExcuse-FG | 2.843 ms | 2.539 ms | 5.397 ms | **−0.590 ms (−9.9%)** |
| 4K Perf + 2× MLFG | `FSR4-` + NoExcuse-FG | 2.079 ms | 2.540 ms | 4.621 ms | **−1.366 ms (−22.8%)** |

### 3. Includes All v1.5.7.1 & v1.5.7 Enhancements
- Hardened Zero-Touch `kernel32!GetProcAddressForCaller` IAT hook (SteamStub / Nixxes / Adrenalin FSR 4 Upscaler preservation).
- `Vice Sunset` default overlay theme (`ConfigVersion=158`).
- Opt-in `Depth-Aware` (`Z-Occ`) and `FG Guard` (3×–6×) toggles and `HUDLess=NO` crosshair/RT/weapon overhaul.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Unified SR + FG Menu Coexistence | Conditional `SR Mode` visibility, live `FSR4+ ↔ FSR4-` toggle, `NoExcuseFG_HasMenu` yield, 0.00 ms MLFG delta | **PASS** |
| Zero-Touch SteamStub & Adrenalin Integrity | `version.dll` / `dxgi.dll`, host self-probe bypass, Upscaler passthrough, FrameGen routing | **PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.2` (`FileVersion=4.0.2.4567`, FSR 4.0.2 FG) | **AUDIT PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 / v1.5.7 / v1.5.7.1`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.1.0+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder to unlock the unified `SR Mode: [FSR4+] [FSR4-]` toggle inside `[Home]`.
3. Launch the game, enable FSR Frame Generation, and press `Home` to control Frame Generation and (when installed) Super Resolution live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
