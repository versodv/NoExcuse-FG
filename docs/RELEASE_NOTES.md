# NoExcuse-FG __TAG__ — Monolithic `NoExcuse-SR v2.1.1+` Unified Menu & Installer Interop

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.3):** Adds seamless interoperability with **Monolithic single-DLL** [NoExcuse-SR v2.1.1+](https://github.com/versodv/noexcuse-sr/releases/latest) (`amd_fidelityfx_dx12.dll`) in both the `[Home]` overlay (`src/mfg_overlay.h`) and installer (`scripts/install_game.ps1`). Zero changes to the FG engine, shaders, pacer, shader caches, or `ConfigVersion` — existing `v1.5.6–v1.5.7.3` local shader packs are reused immediately with zero recompilation wait and 0.00 ms GPU delta.

## What's New in __TAG__ (vs v1.5.7.3)

### 1. Monolithic `NoExcuse-SR v2.1.1+` Unified `[Home]` Menu Detection (`src/mfg_overlay.h`)
- Updated `probeSrAvailable()` to check both **`amd_fidelityfx_upscaler_dx12.dll`** (Modular) and **`amd_fidelityfx_dx12.dll`** (Monolithic single-DLL) for the `NoExcuseSR_HasTurbo` / `NoExcuseSR_GetMode` / `NoExcuseSR_SetMode` C ABI.
- Legacy single-DLL FSR 3.1 games upgraded via `NoExcuse-SR v2.1.1+` now automatically display the unified `SR Mode: [FSR4+] [FSR4-]` toggle inside NoExcuse-FG's `[Home]` menu (`0 px` added when `NoExcuse-SR` is not installed).

### 2. Safe Installer Coexistence with Monolithic `NoExcuse-SR` (`scripts/install_game.ps1`)
- Updated `Test-IsOurWrapper` to explicitly exclude `NoExcuse-SR` (`ProductName` / `FileDescription` matching `*NoExcuse-SR*`), ensuring `install_game.bat` never misidentifies a Monolithic `NoExcuse-SR` `amd_fidelityfx_dx12.dll` as an older NoExcuse-FG wrapper or reverts it during Zero-Touch FG installation.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` SwapChain Suite (`test_mfg_swapchain.exe`) | Live DX12 `Auto / 2×–6×` pacing, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| RDNA 2 `FAST` + Live Hot-Swap (`test_mfg_swapchain.exe`) | Emulated RDNA 2 `FAST` + live scale hot-swap, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 17 isolated engine/edge-case scenarios, `devRem=0x00000000` | **17/17 PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.4` (`FileVersion=4.0.2.4568`, zero stale `1.5.7.3` strings) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.3`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.1.1+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder (Modular or Monolithic) to unlock the unified `SR Mode: [FSR4+] [FSR4-]` toggle inside `[Home]`.
3. Launch the game, enable FSR Frame Generation, and press `Home` to control Frame Generation and (when installed) Super Resolution live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
