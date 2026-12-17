# NoExcuse-FG __TAG__ — `[Home]` Overlay UI Polish, Bottom-Clip Fix & Unified NoExcuse-SR Menu

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.2):** UI/label-only polish for the `[Home]` overlay (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`) plus a fix for the bottom clipping strip and fast dirty-rect cache when `SR Mode` is shown. Zero changes to the FG engine, shaders, pacer, shader caches, or `ConfigVersion` — existing `v1.5.6–v1.5.7.2` local shader packs are reused immediately with zero recompilation wait and 0.00 ms GPU delta.

## What's New in __TAG__ (vs v1.5.7.2)

### 1. `[Home]` Overlay UI Polish (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`)
- **Fixed Bottom Thin-Strip Clipping & Restored Dirty-Rect Cache:** Raised `ModernOverlayCanvas::MAX_H` (`432 → 472`) to match `OVERLAY_MAX_H` (`472`, enforced via `static_assert`) and clamped dirty-rect uploads to canvas height — eliminating the clipped bottom strip on `Vice Sunset` (442 px) and `Fluent / Tactical` (460 px) when `NoExcuse-SR` is installed and restoring the fast stats-only dirty-rect path (`diffBytes = 0` across all 5 modern themes).
- **Clear `EFF / SET` Multiplier Label & Hover Description:** Added a centered `EFF / SET` micro-caption beneath the `4.00× / 4×` pill on `Vice Sunset` and `Compact Pro`, `OUTPUT (EFF/SET)` labels on `Fluent / Tactical / Minimal`, and a live hover tooltip (`EFF / SET: Effective live output multiplier vs set target`).
- **Obvious `Auto` vs Manual State Coupling:** When `MFG = Auto` is enabled, manual `2×–6×` buttons dim and the `Auto` target row highlights with an accented `Auto` badge. When a fixed multiplier (`2×–6×`) is selected, the `Auto` target row dims with a muted `Off` badge. Keyboard and mouse navigation remain unchanged.
- **Disambiguated Header Backend Badge:** Renamed the top-right hardware backend badge to `RDNA3 • HW WMMA`, `RDNA4 • FP8 WMMA`, or `RDNA2 • DP4A / INT8 Hyb / INT8 Dyn / FP16` (and Classic equivalents) with a hover tooltip, so it is distinct from the `Mode` row's `Native` (100% scale) option.
- **Cleaner `SR Mode` Row:** Removed the redundant right-side `> Stock FP8` / `Better Perf` text while preserving hover/focus descriptions (`FSR4+` / `FSR4-`) and keeping the row strictly conditional (`0 px` added when `NoExcuse-SR` is not installed).
- **Higher-Contrast, +1 px Footer Typography:** Added theme-scoped `txtFooter` / `txtFooterSub` palette tones and bumped footer text to 12 px (`m_segoeFooter` / `m_bahnFooter`) for crisp readability across all themes (`Vice Sunset`, `Fluent`, `Tactical`, `Minimal`, `Compact`, `Classic`) in SDR, HDR10 PQ, and scRGB.

### 2. Combined NoExcuse-SR v2.1.0 + NoExcuse-FG GPU Timings (RX 7800 XT)
Measured on the same DX12 command list (20 warm + 50 meas median, 2× MLFG 100%, `HUDLess=YES`, 0.00 ms delta vs v1.5.7.2):

| Resolution & Preset | Configuration | SR Time | MLFG Time | Total (SR + FG) | Combined Delta |
| :--- | :--- | :---: | :---: | :---: | :---: |
| 1440p Quality + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 1.618 ms | 1.315 ms | 2.936 ms | Baseline |
| 1440p Quality + 2× MLFG | `FSR4+` + NoExcuse-FG | 1.374 ms | 1.323 ms | 2.694 ms | **−0.242 ms (−8.2%)** |
| 1440p Quality + 2× MLFG | `FSR4-` + NoExcuse-FG | 0.995 ms | 1.311 ms | 2.309 ms | **−0.627 ms (−21.3%)** |
| 4K Perf + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 3.435 ms | 2.539 ms | 5.987 ms | Baseline |
| 4K Perf + 2× MLFG | `FSR4+` + NoExcuse-FG | 2.843 ms | 2.539 ms | 5.397 ms | **−0.590 ms (−9.9%)** |
| 4K Perf + 2× MLFG | `FSR4-` + NoExcuse-FG | 2.079 ms | 2.540 ms | 4.621 ms | **−1.366 ms (−22.8%)** |

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Overlay Theme & Dirty-Rect Suite | All 5 modern themes (`Vice`, `Fluent`, `Tactical`, `Minimal`, `Compact`), `SR ON/OFF` (`0 px` delta when absent), `Auto ON/OFF`, width invariance, dirty-rect `diffBytes = 0` | **PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.3` (`FileVersion=4.0.2.4568`, FSR 4.0.2 FG wrapper; separate from NoExcuse-SR's FSR `4.1.2.4555` DLL) | **AUDIT PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.2`: existing local shader packs are reused immediately with zero shader recompilation wait.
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
