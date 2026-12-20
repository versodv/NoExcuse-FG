# NoExcuse-FG __TAG__ — Direct-SwapChain Pacing Stability, Opt-In Anti-Ghost & Translucent HUD-FIX

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.8):** Fixes recurring `17–27 ms` frame pacing drops on standalone Direct-SwapChain hosts (`DirectProxySwapChain`, with `0.00 ms` impact on standard FFX SwapChain games), adds opt-in **`Anti-Ghost`** (`2×–6×` rotor/hair protection, default `OFF` / `0.00 ms`), upgrades translucent UI **`HUD-FIX`**, renames **`FG Guard` → `Halo Guard`** in the `[Home]` overlay (`FgGuardMfg` INI key preserved), and adds automatic SDK v2.4.0 fallback download for headless `-NoGui` installs. Zero shader pack generator changes; existing `v1.5.6–v1.5.7.8` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.8)

### 1. Direct-SwapChain Pacing Stability (`DirectProxySwapChain`, `0.00 ms` Impact on Standard FFX Games)
- **Async Compute (`ACE`) `HUD-FIX` Queue & Lock-Free Buffer Tracking:** Moved `DirectProxySwapChain` `HUD-FIX` dispatch onto a dedicated `HIGH`-priority `COMPUTE` queue (`hudComputeQ`) and replaced the single-pointer `directPendingGenBb` overwrite with lock-free per-buffer `directProxyBufGenFlag[16]` tracking.
- **Staging Ring & Backpressure Hardening:** Removed redundant mid-frame queue waits, tightened staging ring allocation (`DIRECT_STAGE_SLOTS = 4`) with monotonic `g0Stage` slot selection, and added per-type queue backpressure (`< DIRECT_STAGE_SLOTS - 1`) to eliminate slot collisions between normal and `reset=1` frames.
- **`reset=1` & Unpaired-Real (`DOUBLE-REAL`) Recovery Pacing:** Preserves target multiplier cadence on `reset=1` frames, paces unpaired Real frames using `waitUntilOrNextReady()` (exits immediately when the next GPU frame finishes — zero added latency), and guards `baseGpuT` trimmed-mean period tracking against 2-frame `dtG` outliers.
- **Verified Live `vodka.exe` (`MLFG 4X`, RX 7800 XT, `1440p @ 240 Hz`):** `OUT AVG 156.8 FPS` · **`1% LOW 114.4 FPS`** *(up from `52.0 FPS`)* · `0.1% LOW 38.0 FPS` · **`P99 8.74 ms`** *(down from `19.24 ms`)* · `JITTER 0.85 ms` · `MLFG GPU 2.28 ms` · `VRAM 10172 MB`.
- **Late-Attach Queue Sync:** Added brief overlay completion wait when late-attached to a host SwapChain on a separate queue.

### 2. Opt-In `Anti-Ghost`, Translucent `HUD-FIX` & Overlay Polish
- **Opt-In `Anti-Ghost` (`AntiGhostMfg=0` Default, `0.00 ms` When OFF):** Forward-backward flow & photometric disocclusion snap for spinning rotors and fine hair across `2×–6×`, plus dark-scene ghosting fixes (`tools/gen_mfg_pass190.cpp`, `src/mfg_swapchain.h`, `src/wrapper.cpp`).
- **Translucent UI `HUD-FIX` (`kHudFixHlsl`):** Local affine alpha estimation preserves semi-transparent UI panels cleanly across generated extra frames without an extra toggle.
- **`FG Guard` → `Halo Guard` Rename:** Updated label in modern & classic `[Home]` overlays (`FgGuardMfg` INI key preserved) and raised `OVERLAY_MAX_H` / `ModernOverlayCanvas::MAX_H` to `672` for the new `Anti-Ghost` row (`src/mfg_overlay.h`, `src/mfg_overlay_ui.h`).
- **Headless Installer Fallback (`scripts/install_game.ps1`):** In `-NoGui` mode, automatically falls back to downloading the official AMD FSR 4.0.2 DLL from FidelityFX SDK v2.4.0 when not found locally.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` SwapChain Suite (`test_mfg_swapchain.exe`) | Live DX12 `Auto / 2×–6×` pacing, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| RDNA 2 `FAST` + Live Hot-Swap (`test_mfg_swapchain.exe`) | Emulated RDNA 2 `FAST` + live scale hot-swap, `devRem=0x00000000` | **ALL_TESTS_PASSED** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 19 isolated scenarios incl. **`CASE 19` (`direct_sc_reset1_double_real_4x`)**, `devRem=0x00000000` | **19/19 PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.9` (`FileVersion=4.0.2.4570`) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.8`: existing local shader packs are reused immediately with zero shader recompilation wait.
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
