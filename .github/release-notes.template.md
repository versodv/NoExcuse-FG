# NoExcuse-FG __TAG__ — OptiScaler Plugin SDK v3 & NVNGX DLSSG 2x–6x Bridge

> [!NOTE]
> **Feature Release (__TAG__ vs v1.5.7.10):** Adds native **OptiScaler Plugin SDK v3** integration (`PLUGINS → NoExcuse-FG` tab with automatic built-in `[Home]` overlay suppression), a **14-export NVNGX DLSSG D3D12 bridge** (`2×–6×` RDNA 4 Hardware Flip Meter ready), and an `amdxc64.dll`-only Anti-Lag 2 proxy guard. Zero shader pack generator changes; existing `v1.5.6–v1.5.7.10` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.10)

### 1. OptiScaler Plugin SDK v3 Integration (`src/optiscaler_plugin.h`, `src/wrapper.cpp`, `src/mfg_swapchain.h`)
- **Native `OptiPluginInit` Tab (`custom/NoExcuse-FG/ffx_fg/`):** Registers the **`PLUGINS → NoExcuse-FG`** tab inside OptiScaler v10+ with live telemetry readout and real-time controls for `Auto / 2×–6×`, VRR Cap, Tear-Free Mailbox, Depth-Aware Disocclusion, Halo Guard, Anti-Ghost, RDNA 2 speed profile, and `Save Settings` into `OptiScaler.ini`.
- **Automatic Built-In `[Home]` Overlay Suppression:** When hosted by OptiScaler (`OptiPluginInit` succeeds), NoExcuse-FG automatically disables its standalone `[Home]` menu and `OverlayInputBlocker` (`NoExcuseFG_HasMenu()` returns `0` under OptiScaler and `1` in standalone mode) so OptiScaler's `[Insert]` overlay stays the sole menu host with zero key/UI overlap.
- **Full Ecosystem Compatibility:** Verified 100% compatible with **NoExcuse-SR v2.2.0+** (both standalone unified `[Home]` menu ABI v1 and side-by-side OptiScaler plugin tabs) and **NoExcuse Launcher**.

### 2. 14-Export NVNGX DLSSG Bridge (`src/dlssg_bridge.h`, `src/wrapper.cpp`, `src/exports.def`)
- **Complete D3D12 NGX Surface (`custom/NoExcuse-FG/dlssg/`):** Exports all 14 `NVSDK_NGX_D3D12_*` entry points (`Init`, `Init_Ext`, `Shutdown`, `Shutdown1`, `GetScratchBufferSize`, `CreateFeature`, `ReleaseFeature`, `GetFeatureRequirements`, `EvaluateFeature`, `PopulateParameters_Impl`, `AllocateParameters`, `GetCapabilityParameters`, `GetParameters`, `DestroyParameters`) with MSVC x64 reverse-overload vtable ABI compatibility and `DLSSG.MultiFrameCountMax = 5` (`2×–6×`).
- **Zero-SwapChain Pure-Compute MFG:** Runs 1 MLFG inference + fused `pass190_multi` on `MultiFrameIndex == 1` and copies extra sub-frames from `extraRing` on `MultiFrameIndex == 2..5` while OptiScaler / Flip Meter owns presentation.
- **Bridge Hardening:**
  - **Reset-Frame Anti-Leak:** Clears `lastDlssgSlot`/`lastDlssgExtraCnt` on reset and `2×` frames and skips `presentQueueFifo` pushes in bridge mode so stale `extraRing` frames can never leak across scene cuts.
  - **Accurate Render-Res MV & Resource States:** Determines `DISPLAY_RESOLUTION_MOTION_VECTORS` from `DLSSG.MVecsSubrectWidth/Height` (fallback `mvecs->GetDesc()`) rather than inverted `MvecDilated`, and matches OptiScaler's exact D3D12 states (`UNORDERED_ACCESS` for UAV outputs, `COMMON` via scratch for non-UAV outputs).
  - **Copy & Teardown Guards:** `safeCopyTexture` clamps mismatched-dimension copies via `CopyTextureRegion` and safely skips incompatible formats without Device Removed; `DLL_PROCESS_DETACH` cleanly tears down bridge FFX state under lock.

### 3. Defensive Anti-Lag 2 Proxy Guard (`src/mfg_swapchain.h`)
- Verifies via `GetModuleHandleExA` that `IAmdExtAntiLagApi` vtable targets resolve inside native `amdxc64.dll` / `amdxcstub64.dll` before invoking `0x0C + 0x04` extra-subframe keepalive calls, preventing duplicate marker interference when third-party proxies (e.g. OptiScaler's `dxgi.dll`) wrap Anti-Lag 2.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| RDNA 3 `6×` + HotSwap (`test_mfg_swapchain.exe`) | Live DXGI SwapChain `6×` + `ResizeBuffers`, `devRem=0x00000000` | **PASS** |
| RDNA 2 `FAST` + HotSwap (`test_mfg_swapchain.exe`) | RDNA 2 INT8 `FAST` path + live hot-swap, `devRem=0x00000000` | **PASS** |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 19 isolated scenarios (*Cyberpunk 6×*, *GoT 6×*, *Hogwarts 8×2 HUD-FIX*, *Vodka Direct-SC*, *RDNA 2 FAST*, *HDR/DRS/Resize*), `devRem=0x00000000` | **19/19 PASS** |
| OptiScaler Plugin v3 & NVNGX DLSSG Suite (`test_optiscaler_dlssg.exe`) | `OptiPluginInit` + `NoExcuseFG_HasMenu` (`1→0`), 14 NGX exports, `2×`/`4×`/`6×` GPU pixel readback, reset anti-leak, `640×360` render-res MV, `960×540` & `RGBA16F` copy guards, clean detach | **36/36 PASS** |
| Live OptiScaler Game Validation (*Crimson Desert*) | `OptiScaler v10.0.0-pre1` (`FGInput=fsrfg`, `FGOutput=fsrfg`, `[FSRFG] Provider=NoExcuse-FG`): `5×` `46.3 Base → 231.6 Out FPS`, `mlfgGpu=2.00 ms`, `17,000+` presents, live `3×`/`5×`/`6×` switches | **PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `75` exports, `ProductVersion=1.5.8` (`FileVersion=4.0.2.4571`) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.10`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.2.0+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder (Modular or Monolithic) for decoupled unified `[Home]` menu control (`FSR4+` / `FSR4-` / `FSR4- Lite` + live pre-HUD `RCAS` sharpness).
   - Using with OptiScaler v10+: place `amd_fidelityfx_framegeneration_dx12.dll` into `OptiScaler\custom\NoExcuse-FG\ffx_fg\` (and optionally as `nvngx_dlssg.dll` under `OptiScaler\custom\NoExcuse-FG\dlssg\`) and control it from `[Insert]` → `PLUGINS → NoExcuse-FG`.
3. Launch the game, enable FSR Frame Generation, and press `Home` (or `Insert` under OptiScaler) to control Frame Generation live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
