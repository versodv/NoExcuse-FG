# NoExcuse __TAG__ (`noexcuse-fg`) — SteamStub Zero-Touch & Adrenalin FSR 4 Fix, Vice Sunset Default HUD

> [!NOTE]
> **Patch Release (`__TAG__` vs `v1.5.7`):** Fixes Zero-Touch DLL injection and AMD Adrenalin FSR 4 Upscaler compatibility on SteamStub / Nixxes monolithic FSR 3.1 titles (such as *Marvel's Spider-Man*), makes **`Vice Sunset`** the default overlay theme (`ConfigVersion=158`), and updates README & documentation with verified real-game benchmarks.

## What's New in __TAG__ (vs `v1.5.7`)

### 1. Hardened Zero-Touch Injection & Adrenalin FSR 4 Upscaler Preservation (`src/zero_touch_proxy.h`, `src/wrapper.cpp`, `scripts/install_game.ps1`)
- **Process-Wide `kernel32!GetProcAddressForCaller` IAT Hook:** Adds a single atomic 8-byte pointer swap in `kernel32.dll`'s PE IAT (zero inline code patching, 100% CFG-safe, cleanly restored on unload) to catch SteamStub / Denuvo EAT-walked `GetProcAddress` lookups and delay-load helpers that previously bypassed per-module IAT hooks.
- **Zero Interference with AMD Adrenalin & `amd_fidelityfx_dx12.dll`:** Explicitly bypasses internal `GetProcAddress` calls from `amd_fidelityfx_dx12.dll` itself and AMD driver modules (`amdxc64.dll`, `amdxcffx64.dll`, `amdihk64.dll`, `atidxx64.dll`, `atiadlxx.dll`, `amd_ags_x64.dll`), leaving the game's AMD-signed `amd_fidelityfx_dx12.dll` **100% untouched on disk and in memory**.
- **Never Overwrites Genuine `amd_fidelityfx_dx12.dll` in `install_game.ps1`:** Now scans both the main `.EXE` and sibling game DLL PE imports; on packed/SteamStub DX12 games whose on-disk PE header hides imports, it automatically installs Zero-Touch `dxgi.dll` (or `d3d12.dll` / chain-load) instead of falling back to overwriting `amd_fidelityfx_dx12.dll`. *(Users whose previous install overwrote `amd_fidelityfx_dx12.dll` without a `.dll.old` backup get a clear prompt to Verify Game Files in Steam/Epic/GOG first.)*
- **Resilient Unload/Reload Host Rebinding:** Added `onZeroTouchHostUnloaded` + `ensureZeroTouchHost()` so early-init or probe-unload-reload cycles of `amd_fidelityfx_dx12.dll` rebind cleanly with zero dangling pointers.

### 2. `Vice Sunset` Default Overlay Theme (`ConfigVersion=158`)
- Every fresh installation now starts with **`Vice Sunset`** (`OverlayTheme=vice`) out of the box.
- Upgrading from `v1.5.7` or earlier (`ConfigVersion < 158`) automatically migrates the old `fluent` default to **`vice`**, while preserving any custom theme you manually selected (`tactical`, `compact`, `minimal`, `classic`).

### 3. Updated Benchmarks & Documentation
- Added verified `v1.5.7 / v1.5.7.1` real-game benchmark tables (*Pragmata*, *Cyberpunk 2077* `RT=ON` Depth/Guard A/B, and `v1.5.6` vs `v1.5.7.1` dynamic-scene latency) directly to [README.md](https://github.com/versodv/noexcuse-fg/blob/main/README.md) and synced [docs/BENCHMARKS.md](https://github.com/versodv/noexcuse-fg/blob/main/docs/BENCHMARKS.md) and [docs/INSTALL_TR.md](https://github.com/versodv/noexcuse-fg/blob/main/docs/INSTALL_TR.md).

---

## Verification Summary (`__TAG__`)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| **Zero-Touch SteamStub & Adrenalin Integrity** (`version.dll` & `dxgi.dll`) | EAT-walked `kernel32!GetProcAddress`, host self-probe bypass, Upscaler `0x0001xxxx` passthrough, unload/reload rebind, FrameGen `0x0002xxxx` routing | **`PASS`** (`k32GpaHook=1`, `k32Gpa=5`, `0` host byte edits, `0` FG leaks) |
| **Installer & INI Theme Migration** (`install_game.ps1`) | Packed SteamStub `.exe`, sibling DLL import scan, legacy `.dll.old` auto-migration, `fresh` / `fluent→vice` / `tactical→tactical` INI cases | **`6/6 PASS`** (`amd_fidelityfx_dx12.dll` SHA-256 unchanged) |
| **DX12 SwapChain & Cross-Engine Stress Suite** | `test_mfg_swapchain` (`6×` + `ResizeBuffers`) & `test_cross_engine_stress` (`17` isolated edge cases) | **`ALL PASS`** (`17/17 PASS`, `devRem=0x00000000`) |
| **Binary Dependency & Version Audit** | `objdump -p` zero-MinGW audit + ASCII/UTF-16LE `1.5.7.1` (`4.0.2.4566`) | **`[AUDIT PASS]`** (`0.00 ms` latency delta vs `v1.5.7`) |

*Full real-game (`RX 7800 XT` & `RX 6800`) and PSNR benchmark tables are maintained in [docs/BENCHMARKS.md](https://github.com/versodv/noexcuse-fg/blob/main/docs/BENCHMARKS.md).*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do NOT use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies. On **RDNA 4** *(RX 9000)*, no local shader packs are used. On **RDNA 3/3.5 & RDNA 2**, local shader packs are compiled locally on your PC from your own official AMD FSR 4.0.2 (`4.0.2.4555`, `~28.3 MB`) DLL.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click **`install_game.bat`** (or drag & drop your game folder onto it):
   - **Upgrading from `v1.5.6 / v1.5.7`:** Existing `v1.5.6` local shader packs are reused immediately with **zero shader recompilation wait** (`v1.5.5.x` and earlier trigger a one-time ~20 s refresh; RDNA 4 skips shader compilation).
   - **Monolithic FSR 3.1 Games (e.g. *Marvel's Spider-Man*):** Installs via Zero-Touch without modifying `amd_fidelityfx_dx12.dll` so AMD Adrenalin's FSR 4 Upscaler upgrade stays active.
3. Launch the game, enable **FSR Frame Generation**, and press **`Home`** *(configurable via `MenuKey`)* to control `Auto / 2×–6×`, `VRR CAP`, opt-in `Depth-Aware` / `FG Guard`, themes (default **`Vice Sunset`**), or RDNA 2 profiles live — and press **`PageUp`** anytime for the compact 1-line FPS + `MLFG MS` counter.

## Checksums (SHA-256) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- **VirusTotal (`__ZIPNAME__`)**: https://www.virustotal.com/gui/file/__ZIPHASH__
- **VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`)**: https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
