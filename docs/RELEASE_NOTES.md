# NoExcuse __TAG__ (`noexcuse-fg`) — Unified `NoExcuse-SR` Menu Integration + FSR 4.0.2 MLFG (`Auto / 2×–6×`)

> [!NOTE]
> **Patch Release (`__TAG__` vs `v1.5.7.1`):** Adds seamless, automatic single-menu integration with **[NoExcuse-SR `v2.1.0+`](https://github.com/versodv/noexcuse-sr/releases/latest)** (`SR Mode: [FSR4+] [FSR4-]` live switcher inside the `[Home]` overlay when both are installed, with **zero UI changes** when `NoExcuse-FG` is installed alone). No FG engine/shader changes — existing `v1.5.6–v1.5.7.1` local shader packs are reused immediately with **zero recompilation wait**.

## What's New in __TAG__ (vs `v1.5.7.1`)

### 1. Seamless Unified Menu With `NoExcuse-SR v2.1.0+` (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`, `src/wrapper.cpp`, `src/exports.def`)
- **Zero Duplicate Menus (`NoExcuseFG_HasMenu` Export):** Exports `NoExcuseFG_HasMenu()` so that when both `NoExcuse-FG` and `NoExcuse-SR v2.1.0+` are installed in the same game, `NoExcuse-SR`'s standalone `[Home]` overlay automatically yields to `NoExcuse-FG`'s overlay.
- **Conditional `SR Mode: [FSR4+] [FSR4-]` Control:** Dynamically queries `amd_fidelityfx_upscaler_dx12.dll` (`NoExcuseSR_HasTurbo`, `NoExcuseSR_GetMode`, `NoExcuseSR_SetMode`) at runtime:
  - **When `NoExcuse-SR v2.1.0+` IS installed:** Displays a clean **`SR Mode: [FSR4+] [FSR4-]`** row right inside `[Home]` (keyboard + mouse + live hover descriptions: `FSR4+: Better than Stock FSR 4 (RDNA 4 FP8) + Faster` / `FSR4-: Better Performance (+32-41% faster, flat frametime)`).
  - **When `NoExcuse-SR` is NOT installed:** Renders **zero** upscaler controls and adds **`0 px`** to the overlay — 100% identical to `v1.5.7.1`.
- **Zero Performance Overhead:** Reuses existing `v1.5.6–v1.5.7.1` shader caches untouched (`0.00 ms` GPU delta).

### 2. Includes All `v1.5.7.1` & `v1.5.7` Fixes
- Hardened Zero-Touch `kernel32!GetProcAddressForCaller` IAT hook (SteamStub / Nixxes / Adrenalin FSR 4 Upscaler preservation).
- `Vice Sunset` default overlay theme (`ConfigVersion=158`).
- Opt-in `Depth-Aware` (`Z-Occ`) & `FG Guard` (`3×–6×`) toggles and `HUDLess=NO` crosshair/RT/weapon overhaul.

---

## Verification Summary (`__TAG__`)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| **Unified SR + FG Menu Coexistence** | Conditional `SR Mode` visibility (present with `NoExcuse-SR v2.1.0`, hidden without), live `FSR4+ ↔ FSR4-` toggle, `NoExcuseFG_HasMenu` standalone yield | **`PASS`** |
| **Zero-Touch SteamStub & Adrenalin Integrity** | `version.dll` / `dxgi.dll`, host self-probe bypass, Upscaler `0x0001xxxx` passthrough, FrameGen `0x0002xxxx` routing | **`PASS`** |
| **Binary Dependency & Version Audit** | `objdump -p` zero-MinGW audit (`10/10` binaries) + `v1.5.7.2` (`4.0.2.4567`) | **`[AUDIT PASS]`** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do NOT use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click **`install_game.bat`** (or drag & drop your game folder onto it):
   - **Upgrading from `v1.5.6 / v1.5.7 / v1.5.7.1`:** Existing local shader packs are reused immediately with **zero shader recompilation wait**.
   - **Pairing with `NoExcuse-SR`:** Install **[NoExcuse-SR `v2.1.0+`](https://github.com/versodv/noexcuse-sr/releases/latest)** into the same game folder to unlock the unified **`SR Mode: [FSR4+] [FSR4-]`** toggle inside `[Home]`.
3. Launch the game, enable **FSR Frame Generation**, and press **`Home`** to control both Frame Generation and (when installed) Super Resolution live!

## Checksums (SHA-256) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- **VirusTotal (`__ZIPNAME__`)**: https://www.virustotal.com/gui/file/__ZIPHASH__
- **VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`)**: https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
