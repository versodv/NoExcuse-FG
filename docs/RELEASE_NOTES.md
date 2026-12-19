# NoExcuse-FG __TAG__ — Hogwarts Legacy Deep-FIFO HUD-Fix & Pacing Stability + Vodka GTA 6 Host Support

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.5):** Hardens deep-buffered `presentCallback` / `HUD-FIX` games (e.g., *Hogwarts Legacy*) with an 8-slot MFG ring, two-stage zero-hazard `FIFO-SYNC` lock, translucent HUD dilation tuning, hitch-outlier guards in the pacer/EMA, and safe `proxySC` + direct `IAmdExtAntiLagApi` fallback keepalive — plus adds `vodka.exe` / `vodka-*` / `vodka_*` direct-SwapChain host support and `F8`/`F9`/`F10` hotkey preservation. No shader generator changes; existing `v1.5.6–v1.5.7.5` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.5)

### 1. Hogwarts Legacy Deep-FIFO `HUD-FIX`, Ring & Pacing Stability (`src/mfg_swapchain.h`)
- **8-Slot MFG Ring & Deep FIFO Protection:** Raised `RING_SLOTS` from `6` to `8`, expanded the FIFO trim cap to `(RING_SLOTS - 1) * 2` pairs so games with 3+ buffered frames in `FfxSwapChain` never drop live unpresented pairs, and preserved buffered pairs during `phaseSkipNextGen` recovery on `HUD-FIX` titles.
- **Two-Stage Zero-Hazard `FIFO-SYNC` Lock:** Stage 1 checks only `bb0` vs `g0RawRing[curSlot]` (same resource read by `submitHudFix`). Only on mismatch does Stage 2 scan safe `g0RawRing` slots (skipping active Async Compute dispatch/write slots) with `fifoEpoch` validation and bounds checks before trimming/inserting pairs.
- **Translucent `HUD-FIX` Dilation Fix:** Changed `kHudFixHlsl` neighbor dilation from `nHit` (`> Thr`) to `nStrong` (`>= 0.06f`) so semi-transparent UI/gradients take the additive delta path instead of being overwritten by opaque G0 pixels.
- **Bounded Hitch-Outlier Guards (Pacer & EMA):** Filters 1–2 frame traversal/shader hitches (`pacerHitchStreak <= 2`, `emaHitchStreak <= 2`) without locking on genuine sustained FPS drops, snaps back faster after post-stall inflation (`bigSpeedup`), and downgrades non-blocking game-side hitches to `upgradePacerReset(1)` instead of hard-zeroing `amdBaseTicks`/`amdDelay1Ticks`.
- **Safe Anti-Lag 2 `proxySC` + Direct `IAmdExtAntiLagApi` Fallback:** Added `Al2Source` tracking, `IAmdExtD3DFactory` fallback, a failure circuit breaker (`al2DirectMarkFailed`), proper release ordering before `presentDev`, and isolated `antiLag2FallbackTagCount` so non-AL2 titles keep their exact pacing thresholds (`al2Tags=0`).
- **Diagnostics:** Added 10-bit `R10G10B10A2_UNORM` and `G0->Raw` slot-4 support to `diagCaptureCenterPatch` / `diagMaybeFlushPixDiff` with full state resets.

### 2. `Vodka` GTA 6 Host Support (`src/mfg_swapchain.h`, `src/mfg_overlay.h`)
- **Expanded Direct-SwapChain Detection:** Matches `vodka.exe`, `vodka-*`, `vodka_*`, `larp.exe`, `larp-*`, and `larp_*`, and checks `VODKA_FG_HUDLESS` when `LARP_FG_HUDLESS` is unset.
- **Host Hotkey Preservation:** Guards `VK_F8` alongside `F9`/`F10` via `!disableF9F10QuickSwitch` on `larp.exe` / `vodka.exe` hosts so host camera/HUD/menu hotkeys remain untouched.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` SwapChain Suite (`test_mfg_swapchain.exe`) | Live DX12 `Auto / 2×–6×` pacing, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| RDNA 2 `FAST` + Live Hot-Swap (`test_mfg_swapchain.exe`) | Emulated RDNA 2 `FAST` + live scale hot-swap, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 18 isolated engine/edge-case scenarios (incl. Case 18 deep-FIFO `HUD-FIX` + 8-slot ring + hitch + `al2Tags=0`), `devRem=0x00000000` | **18/18 PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.6` (`FileVersion=4.0.2.4569`) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.5`: existing local shader packs are reused immediately with zero shader recompilation wait.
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
