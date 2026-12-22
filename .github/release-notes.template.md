# NoExcuse-FG __TAG__ — 1080p Live `Fast 50%` Hot-Swap Fix & Safe Exact-Directory Installer

> [!NOTE]
> **Hotfix Release (__TAG__ vs v1.5.9.3):** Fixes live overlay switching to **`Fast 50%`** on **1920×1080** displays (RDNA 2 & RDNA 3) and hardens `install_game.ps1` so automated/Launcher installs can never spill into `_disabled*`, backup, or sibling library folders. Fully reuses existing `v1.5.6–v1.5.9.3` local shader packs with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9.3)

### 1. 1080p Live `Fast 50%` Overlay Hot-Swap Fix (`src/mfg_swapchain.h`)
- **Root Cause Fixed:** At `1920×1080`, `50%` neural height (`1080 / 2 = 540`) rounds down to an 8-aligned **`536`** (`540 & ~7u`), which previously tripped the `neuralH < 540u` guard and left `slot50.valid = false` — causing overlay switches to `Fast 50%` to save to INI while silently staying on `Fast 75%`.
- Lowered the minimum neural height guard to `536u` so **`Fast 50%` (`960×536`)** works live at `1920×1080` on both **RDNA 2** (e.g. RX 6700 XT) and **RDNA 3** with instant `0.0 ms` hot-swap.

### 2. Safe `Find-TargetDir` & `-ExactDir` Installer Guard (`scripts/install_game.ps1`)
- Added `-ExactDir` switch (passed automatically by NoExcuse Launcher v1.2.4+) to lock installs strictly to the selected DLL directory.
- Added `$script:LibStopPattern` boundary check (`common`, `steamapps`, `Games`, `Epic Games`, etc.) so parent-directory probing never crosses into a shared library root or sibling folders.
- Added `_disabled*`, `disabled_*`, and `*_disabled_*` to excluded/pruned scan paths, and prevented jumping out of a directory that already contains `amd_fidelityfx_upscaler_dx12.dll`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.4` | **AUDIT PASS** |
| Installer Script Check | PowerShell AST parser syntax check (`scripts/install_game.ps1`) | **SYNTAX OK** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
