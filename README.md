# NoExcuse-FG

> **NoExcuse Ecosystem:** [NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher) · **NoExcuse-FG (2×–6× Frame Gen)** · [NoExcuse-SR (FSR4+ / FSR4-)](https://github.com/versodv/noexcuse-sr) · [Troubleshooting & FAQ](https://github.com/versodv/noexcuse-launcher/blob/main/docs/TROUBLESHOOTING.md)

**FSR 4 ML Frame Generation (`Auto` & `2×–6×`) for AMD RDNA 4, RDNA 3, and RDNA 2 — No OptiScaler Required**

[![Latest Release](https://img.shields.io/github/v/release/versodv/noexcuse-fg?label=Release&color=c266fa)](https://github.com/versodv/noexcuse-fg/releases/latest)
[![CI Build & Audit](https://github.com/versodv/noexcuse-fg/actions/workflows/ci.yml/badge.svg)](https://github.com/versodv/noexcuse-fg/actions/workflows/ci.yml)
[![License: Source-Available](https://img.shields.io/badge/License-Source--Available%20(All%20Rights%20Reserved)-orange.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20DX12-0078D6)](README.md)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support-FFDD00?logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/umutcancil)

> [!IMPORTANT]
> **License (Source-Available — All Rights Reserved):** Building from source for your own **personal use is allowed**. Redistributing the source code, modified versions, or compiled binaries is **prohibited**. See [LICENSE](LICENSE) for full terms.

**NoExcuse** (`noexcuse-fg`) brings AMD FSR 4.0.2 Machine-Learning Frame Generation and smooth **`Auto` / `2×–6×` Multi-Frame Generation** to DirectX 12 single-player games on **RDNA 4 (RX 9000)**, **RDNA 3 / 3.5 (RX 7000 & handheld APUs like ROG Ally)**, and **RDNA 2 (RX 6000)** GPUs — with a clean in-game `[Home]` menu and one-click installer.

> [!NOTE]
> **What's New in [`v1.5.9.3`](https://github.com/versodv/noexcuse-fg/releases/tag/v1.5.9.3):**
> - **Rich Zero-Overhead `[F6] COLLECT LOG` Diagnostics:** Single-file `mlfg_log_*.txt` snapshots now automatically include the `rdna_mlfg.log` startup/tail excerpt, exact `amdxc64.dll` file version, SwapChain path & buffer/TearFree/host info, live feature flags (`HUD-FIX`, `Depth`, `HaloGuard`, `AntiGhost`, `HUDLessGuard`), `pass190` 4K/8K clone & failure status, session `Present`/`FgDispatch`/`DeviceRemoved` counters, and loaded bridge/overlay modules (`OptiScaler`, `NoExcuse-SR`, `ReShade`, `RTSS`, `SpecialK`, `Wine/Proton`) — all gathered asynchronously on `[F6]` with **0.00 ms** gameplay impact.
> - **`AUTO-HUDLESS-GUARD` Loading-Screen Fix:** Raised the low-flow all-zero HUDLess warmup threshold (`seq >= 180`) to prevent false-positive permanent latches during brief black loading screens (`19/19` Cross-Engine Stress PASS).
> - **Includes everything from `v1.5.9.2` & `v1.5.9.1`:** Linux/Proton `LZNT1`/`RAW` shader packs (#1), Classic overlay theme parity, OptiScaler Plugin SDK v3 (`NoExcuse-FG` native tab), 14-export NVNGX DLSSG bridge (`2×–6×`), and Anti-Lag 2 proxy guard.
> - **Upgrading:** Just run `install_game.bat` from the [`v1.5.9.3` release](https://github.com/versodv/noexcuse-fg/releases/tag/v1.5.9.3) *(reuses existing `v1.5.6–v1.5.9.2` local shader packs immediately with zero re-compilation wait!)*.

> [!CAUTION]
> **Single-Player Games Only:** Do **not** use NoExcuse in online or multiplayer games with Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.), as DLL proxies and runtime hooks can trigger an account ban.

---

## Live In-Game Preview

<p align="center">
  <img src="docs/images/cyberpunk_2x_4x_5x_6x_preview.gif" alt="Cyberpunk 2077 4-panel live 2x, 4x, 5x, and 6x Multi-Frame Generation preview on RX 7800 XT 1440p" width="820">
</p>

*4-panel live preview in **Cyberpunk 2077** (`2K / 2560×1440`, **Max Settings + Ray Tracing: Psycho**, FSR4 Balanced, `Depth-Aware ON`, RX 7800 XT) with the unified `[Home]` Compact Pro overlay (**NoExcuse-FG v1.5.9.2** + **NoExcuse-SR v2.2.2**).*

<p align="center">
  <img src="docs/images/cyberpunk_2x_4x_5x_6x_grid.jpg" alt="Cyberpunk 2077 2x, 4x, 5x, and 6x live HUD comparison grid on RX 7800 XT 1440p" width="880">
</p>

*Side-by-side live captures on RX 7800 XT (`2K / 2560×1440`, **Max Settings + Ray Tracing: Psycho**, FSR4+ Balanced, Anti-Lag 2 ON): **`2×` (`50 → 100 FPS`, `0.21 ms` jit)** · **`4×` (`48 → 190 FPS`, `0.14 ms` jit)** · **`5×` (`43 → 217 FPS`, `0.24 ms` jit)** · **`6×` (`43 → 259 FPS`, `0.11 ms` jit)**. Recorded via AMD Radeon ReLive (1440p @ 120 FPS AV1).*

---

## Supported Games & Requirements

- **DirectX 12 + Native FSR 3.1+ Frame Generation (FidelityFX API):** Standalone mode requires a **DX12** game with native AMD FSR 3.1+ Frame Generation (`amd_fidelityfx_framegeneration_dx12.dll`, `amd_fidelityfx_dx12.dll`, or `amd_fidelityfx_loader_dx12.dll`).
- **Enable Frame Generation In-Game (Prefer FSR 3.1 FG when both FSR 3.1 & FSR 4 are listed):** The in-game `[Home]` menu and `PageUp` HUD only activate after **FSR Frame Generation** is turned on in the game's graphics settings. In games that offer both **FSR 3.1 FG** and **FSR 4 FG** (e.g., *Cyberpunk 2077*), select **FSR 3.1 Frame Generation** — NoExcuse-FG automatically upgrades it to full **FSR 4.0.2 MLFG + `2×–6×` MFG** (`UpgradeFsr31=1`) while preserving the game's native `HUDLess` pipeline for razor-sharp UI with zero HUD ghosting!
- **DLSS-Only / Legacy FSR 3.0 Games:** Games without native FSR 3.1+ FG (or games that default to DX11) require **DX12** (e.g., `-dx12`) and **OptiScaler** to bridge DLSS/FSR inputs to NoExcuse-FG.

## Quick Install (3 Steps — No Technical Setup)

> Türkçe kurulum rehberi için: **[docs/INSTALL_TR.md](docs/INSTALL_TR.md)**

1. **Download & Extract:** Grab **`noexcuse-fg-v1.5.9.7-release.zip`** from [Releases](https://github.com/versodv/noexcuse-fg/releases/latest) and extract it anywhere (e.g. `C:\NoExcuse\`).
2. **Run `install_game.bat`:** Double-click **`install_game.bat`** (or drag your game folder onto it):
   - **First-time PC setup (automatic):** On **RDNA 4**, no shader build is needed. On **RDNA 3/3.5 & RDNA 2**, the installer automatically locates your official AMD FSR 4.0.2 DLL (or guides you to download the official AMD FidelityFX SDK) and prepares your local shader cache once.
   - **Game setup:** Pick your game from the detected list (Steam, Epic, GOG, Xbox, or any folder). Original files are safely backed up and can be restored anytime with `uninstall_game.bat`.
   - **Adrenalin FSR 4 Upscaler Preserved:** Single-DLL FSR 3.1 games use Zero-Touch mode so AMD Adrenalin's native FSR 4 Upscaler upgrade keeps working alongside NoExcuse Frame Generation.
3. **Play:** Launch your game, turn on **FSR 3.1 Frame Generation** in the game's graphics settings (even in games that also list FSR 4 FG such as *Cyberpunk 2077* — NoExcuse-FG automatically upgrades FSR 3.1 FG to **FSR 4.0.2 MLFG + `2×–6×` MFG** with full native `HUDLess` UI protection), and press **`Home`** to control everything live!

---

## Key Features

- **Supports RDNA 4, RDNA 3 / 3.5 & RDNA 2:** Works across RX 9000, RX 7000, ROG Ally / handheld RDNA 3/3.5 APUs, and RX 6000 GPUs on Windows 10 & Windows 11.
- **`Auto` & Fixed `2×–6×` Multi-Frame Generation:** Let **`Auto`** dynamically pick the right multiplier to fill your monitor's refresh rate, or lock **`2×`, `3×`, `4×`, `5×`, or `6×`** manually.
- **In-Game `[Home]` Menu (8 Themes, `Vice Sunset` Default):** Switch multipliers, VRR cap (`AUTO / OFF / MANUAL`), tear-free mode, opt-in **Depth-Aware**, **Halo Guard** (`3×–6×`) & **Anti-Ghost** (`2×–6×`), UI themes (**`Vice Sunset`**, `Fluent`, `Tactical`, `Minimal`, `Compact`, `Classic`, `Crimson`, `Light`), and RDNA 2 speed profiles **live without restarting the game**.
- **Anti-Lag 2, VRR & HDR Ready:** Works smoothly with AMD Anti-Lag 2 (even uncapped at `6×`), FreeSync / VRR displays, HDR10 / scRGB, and games with or without a HUDLess buffer.
- **Built-In FPS Counter & Benchmark Tool:** Press **`PageUp`** for a clean 1-line FPS + FG frame-time HUD, or **`F7`** to record a full multi-mode benchmark report.
- **Standalone OR Optional OptiScaler v10+ Plugin:** Works completely standalone with zero external tools, and also works seamlessly as an OptiScaler v10+ custom `ffx_fg` / `dlssg` provider with its own `PLUGINS → NoExcuse-FG` tab and automatic `[Home]` overlay suppression.

### RDNA 2 Live Speed Profiles (RX 6000)

On RDNA 2, press `Home` → `↑` to switch between 4 profiles **live in-game with zero restart** *(RDNA 3 and RDNA 4 run in `NATIVE` mode automatically)*:

| Profile | Best For | RX 6800 (`1440p` Cyberpunk 2077) | Image fidelity (PSNR vs RDNA3 HW-WMMA ref.) |
| :--- | :--- | :--- | :--- |
| **`FAST 75%`** *(Default ≤1440p)* | Best everyday balance — huge speedup; final pass (`pass190`) runs at 100% full resolution | `3.30 ms` (`2×`: `207 FPS` · `4×`: `311 FPS`) | SDR `26.05 dB` · Night `27.32 dB` · HDR `19.98 dB` · FastMotion `8.29 dB` |
| **`FAST 50%`** *(Default 4K / Live Toggle)* | Maximum FPS for 4K, `240–360 Hz` `4×–6×`, or RX 6600–6700 XT | `2.81 ms` (`2×`: `245 FPS` · `6×`: `398 FPS`) | SDR `26.96 dB` · Night `24.83 dB` · HDR `19.00 dB` · FastMotion `9.46 dB` |
| **`BALANCED`** | High speed at full `100%` internal neural resolution | `4.36 ms` (`2×`: `169 FPS`) | SDR `35.28 dB` · Night `35.57 dB` · HDR `36.12 dB` · FastMotion `16.79 dB` |
| **`QUALITY`** | Near-native image fidelity at `100%` resolution | `5.76 ms` (`2×`: `150 FPS`) | SDR `41.23 dB` · Night `39.85 dB` · HDR `39.60 dB` · FastMotion `19.80 dB` |
| **`NATIVE`** | Exact FP16 reference quality | `7.14 ms` (`2×`: `143 FPS`) | SDR `49.32 dB` · Night `49.74 dB` · HDR `48.77 dB` · FastMotion `24.49 dB` |

*Note: Image-fidelity values were measured on 4 synthetic scenes using PSNR (`ood_psnr.exe`, `2560×1440`; full table in [docs/BENCHMARKS.md](docs/BENCHMARKS.md#3-image-quality-psnr--sustained-1440p-gpu-timing-rx-7800-xt)). Perceptual metrics (SSIM/FLIP) and temporal stability have not yet been measured; the speedup in `FAST` profiles comes at the expense of image quality.*

<!-- TODO: stock vs FAST 75% side-by-side frame -->
*TODO: stock vs `FAST 75%` side-by-side frame comparison planned in [docs/images/comparisons/](docs/images/comparisons/).*

---

## Verified Real-Game & Latency Benchmarks (Applies to v1.5.7.1 – v1.5.9.3)

All figures below come from verified real-game `F7` benchmark sessions and interleaved synthetic GPU timestamp runs at 2560×1440 @ 240 Hz (`v1.5.7.2–v1.5.9.3` preserve standalone MLFG GPU timings with 0.00 ms delta; full historical & PSNR tables in [docs/BENCHMARKS.md](docs/BENCHMARKS.md)).

### Combined NoExcuse-FG v1.5.9.2 (`4×`, `Depth=ON`) + NoExcuse-SR v2.2.2 — *Cyberpunk 2077* Built-In Benchmark

*RX 7800 XT + 7800X3D · `2K (2560×1440 @ 240 Hz)` · **Max Settings + Ray Tracing: Psycho** (Reflections + Shadows + Psycho Lighting, VolFog Ultra) · FSR4 Balanced (`1506×847 / 59%`) · `Async=ON`, `Anti-Lag 2=ON`, `VRR=OFF` · 68.3 s `F7` runs:*

| NoExcuse-SR Mode | Base Avg / 1% Low | Out Avg / 1% Low / 0.1% | Out P99 | Jitter | MLFG GPU | GPU% (Est ms) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`FSR4+`** *(Exact Hybrid)* | `49.7` / `39.6` | **`198.8`** / `157.8` / `86.2` | `6.34 ms` | `0.25 ms` | `2.77 ms` | `92%` (`18.5 ms`) |
| **`FSR4-`** *(Half-Width 12P)* | `50.8` / `39.9` | **`203.2`** / `158.5` / `85.6` | `6.31 ms` | **`0.24 ms`** | `2.72 ms` | `91%` (`18.0 ms`) |
| **`FSR4- Lite`** *(Quarter 12P)* | `51.5` / `39.8` | **`206.0`** / **`161.5`** / **`89.1`** | **`6.19 ms`** | **`0.24 ms`** | **`2.70 ms`** | `91%` (`17.7 ms`) |

*Every run achieved exact `4.00×` scaling (`0` missed bursts) with `0.24–0.25 ms` jitter. `FSR4-` saves `−0.50 ms` and `FSR4- Lite` saves `−0.80 ms` total GPU frame time even in a heavy ~18 ms RT-bound scene.*

### Combined NoExcuse-SR v2.1.0 + NoExcuse-FG v1.5.7.2 (RX 7800 XT, 2× MLFG 100%, `HUDLess=YES`)

| Resolution & Preset | Configuration | SR Time | MLFG Time | Total (SR + FG) | Combined Delta |
| :--- | :--- | :---: | :---: | :---: | :---: |
| 1440p Quality + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 1.618 ms | 1.315 ms | 2.936 ms | Baseline |
| 1440p Quality + 2× MLFG | `FSR4+` + NoExcuse-FG | 1.374 ms | 1.323 ms | 2.694 ms | **−0.242 ms (−8.2%)** |
| 1440p Quality + 2× MLFG | `FSR4-` + NoExcuse-FG | 0.995 ms | 1.311 ms | 2.309 ms | **−0.627 ms (−21.3%)** |
| 4K Performance + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 3.435 ms | 2.539 ms | 5.987 ms | Baseline |
| 4K Performance + 2× MLFG | `FSR4+` + NoExcuse-FG | 2.843 ms | 2.539 ms | 5.397 ms | **−0.590 ms (−9.9%)** |
| 4K Performance + 2× MLFG | `FSR4-` + NoExcuse-FG | 2.079 ms | 2.540 ms | 4.621 ms | **−1.366 ms (−22.8%)** |

### RDNA 3 (`RX 7800 XT`) — *Pragmata* (`HDR10 PQ`, `HUDLess=YES`, `74,949` presents, `0` crashes)

| Neural Scale (`Depth=OFF`, `Guard=OFF`) | `2×` Out FPS (`MLFG`) | `3×` Out FPS (`MLFG`) | `4×` Out FPS (`MLFG`) | `5×` Out FPS (`MLFG`) | `6×` Out FPS (`MLFG`) | `6×` Jitter |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`100%` (Default / NATIVE)** | `194.3` (`1.44 ms`) | `285.8` (`1.49 ms`) | `373.8` (`1.55 ms`) | `460.1` (`1.58 ms`) | **`531.8`** (`1.64 ms`) | **`0.08 ms`** |
| **`NeuralScale=75` (RDNA 3, opt-in)** | `200.9` (`1.06 ms`) | `294.0` (`1.12 ms`) | `388.3` (`1.14 ms`) | `478.3` (`1.17 ms`) | **`564.3`** (`1.23 ms`) | **`0.10 ms`** |
| **`NeuralScale=50` (RDNA 3, opt-in)** | `207.7` (`0.82 ms`) | `305.9` (`0.88 ms`) | `400.9` (`0.92 ms`) | `492.6` (`0.94 ms`) | **`576.1`** (`0.97 ms`) | **`0.10 ms`** |

*On RDNA 3, `100%` (`NATIVE`) is the automatic default; `NeuralScale=75` and `NeuralScale=50` are opt-in `rdna3_mlfg.ini` overrides and are unrelated to RDNA 2's INT8 `BALANCED`/`FAST` profiles (`RDNA2Int8`).*
*Moving `6×` `100%` opt-in overhead: `Depth=ON` = **`+0.18 ms`** (`506.6 FPS`), `Guard=ON` = `+0.57 ms` (`490.7 FPS`).*

### RDNA 3 (`RX 7800 XT`) — *Cyberpunk 2077* (`RT=ON`, `Async=ON`, `HUDLess=NO`, `Anti-Lag 2=ON`, `81,427` presents, `0` crashes)

*Both `Depth-Aware` and `FG Guard` are **opt-in** and default to **`OFF`** (`0.00 ms` overhead). Enable `Depth-Aware` (`+0.07 ms`) for weapon clarity; enable `FG Guard` only for extreme 3rd-person camera whip pans:*

| Moving Night City `6×` (`RDNA 3, opt-in NeuralScale=50`) | Base FPS (`1% Low`) | Out FPS (`1% Low`) | Avg Jitter | **MLFG GPU** | Opt-In Cost |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`Depth=OFF, Guard=OFF`** *(Default)* | `47.4–50.4` (`40.3–45.3`) | `284.3–302.0` (`215.9`) | `0.19 ms` | **`1.95–2.31 ms`** | Baseline (`0.00 ms`) |
| **`Depth=ON, Guard=OFF`** *(Recommended for weapon clarity)* | `48.1` (`41.2`) | `288.7` (`214.5`) | **`0.17 ms`** | **`2.38 ms`** | **`+0.07 ms`** |
| **`Depth=OFF, Guard=ON`** *(Optional 3rd-person whip pan)* | `47.8` (`43.8`) | `286.5` (`212.7`) | `0.19 ms` | `3.00 ms` | `+0.69 ms` |
| **`Depth=ON, Guard=ON`** *(Optional max protection)* | `46.0` (`41.2`) | `275.9` (`190.6`) | `0.22 ms` | `3.21 ms` | `+0.90 ms` |

*213.6 s sustained Night City `6×` (`Depth=ON`): `55.1 Base → 330.4 Out FPS` (`200.2` 1% Low, **`0.19 ms`** jitter, **`2.30 ms`** avg MLFG GPU). `100%` scale: `2× = 100.0 FPS (2.25 ms)` · `4× = 195.3 FPS (2.40 ms)` · `6× = 283.5 FPS (2.20 ms)`.*

### `v1.5.6` vs `v1.5.7.1` Dynamic-Scene `HUDLess=NO` Latency (`1440p`, `Depth=OFF`, `Guard=OFF`, 3-round interleaved median)

| Mode (`HUDLess=NO`) | `v1.5.6` Stable | **`v1.5.7.1`** | Delta | Notes |
| :--- | :---: | :---: | :---: | :--- |
| **2× RDNA 3 `100%`** | `1.905 ms` | **`1.839 ms`** | **`-0.066 ms`** | **Faster than `v1.5.6`** + crosshair/RT fixes |
| **4× RDNA 3 `100%`** | `2.756 ms` | **`2.810 ms`** | `+0.054 ms` | `+2.5–3.4 dB` RT/weapon clarity & crosshair fix |
| **6× RDNA 3 `100%`** | `3.477 ms` | **`3.543 ms`** | `+0.066 ms` | `+2.5–3.4 dB` RT/weapon clarity & crosshair fix |
| **4× RDNA 2 `75%`** | `2.816 ms` | **`2.772 ms`** | **`-0.044 ms`** | **Faster than `v1.5.6`** + crosshair/RT fixes |
| **4× RDNA 2 `50%`** | `2.576 ms` | **`2.729 ms`** | `+0.153 ms` | Adds 2-fetch coarse-flow ghost & crosshair cleanup |

*Applies **only** to `HUDLess=NO` dynamic scenes (e.g. Cyberpunk 2077); on `HUDLess=YES` games (*Pragmata*, *The Witcher 3*, *Ghost of Tsushima*, *Resident Evil Requiem*) the latency delta vs `v1.5.6` is **`0.00 ms`**.*

---

## Tested Games & Hardware

Only games and GPUs backed by real test logs are listed as **Tested**:

| Game | Tested GPUs | Working Modes | Verified Highlights (`1440p` @ 240 Hz) |
| :--- | :--- | :---: | :--- |
| **Cyberpunk 2077** | RX 7800 XT, RX 6800, RX 6700 XT | `Auto / 2×–6×` | Select **FSR 3.1 FG** in-game (`v1.5.9.7+` auto-upgrades to FSR 4.0.2 MLFG + real `HUDLess=YES`, zero HUD ghosting); Anti-Lag 2 ON, RT ON, `0` crashes across `81,427` presents, `283–330 FPS @ 6×` (`1.44–2.30 ms`, `0.15–0.19 ms` jitter) on RX 7800 XT; `398 FPS @ 6×` (`FAST 50%`) on RX 6800 |
| **The Witcher 3: Wild Hunt** | RX 7800 XT | `Auto / 2×–6×` | Anti-Lag 2 ON, `VRR=OFF`, `0` stalls across `34,629` presents, `446 FPS @ 6×` (`0.24 ms` jitter) |
| **Pragmata** | RX 7800 XT | `Auto / 2×–6×` | HDR10 PQ, `0` crashes across `74,949` presents, **`532–576 FPS @ 6×`** (`0.82–1.64 ms`, `0.08–0.10 ms` jitter) |
| **Ghost of Tsushima** | RX 7800 XT | `Auto / 2×–6×` | Anti-Lag 2 ON, `HUDLess=YES`, `5×/6×` pacing verified |
| **Crimson Desert** | RX 7800 XT | `Auto / 2×–6×` | FSR Quality, Anti-Lag 2 ON, smooth `2×–6×` standalone & OptiScaler v10 (`5× @ 231.6 FPS`, `2.00 ms` MLFG GPU) |
| **Resident Evil Requiem** | RX 7800 XT (RDNA 3 & RDNA 2 mode) | `Auto / 2×–6×` | HDR10 PQ, `381 FPS @ 6×` (`0.10 ms` jitter) on RDNA 3; `278 FPS @ 5×` in RDNA 2 `FAST 75%` |
| **Marvel's Spider-Man Remastered** | RX 6800 XT | `Auto / 2×–6×` | Monolithic FFX (`236 FPS @ 3×`, `221 FPS @ 4×` on RX 6800 XT); Zero-Touch SteamStub & Adrenalin FSR 4 Upscaler path hardened in `v1.5.7.1` |

- **RDNA 4 (`RX 9070 XT`):** Confirmed working by community testing; formal telemetry logs welcome via [RDNA 4 Test Report](.github/ISSUE_TEMPLATE/rdna4_test_report.yml).
- **Other RX 7000 / RX 6000 / Handheld APUs:** Supported — community reports welcome!

---

## In-Game Controls

| Key | Action |
| :--- | :--- |
| **`Home`** *(configurable via `MenuKey`)* | Open / close the in-game overlay menu |
| **`↑` / `↓` / `←` / `→` & `Enter`** | Navigate menu, switch `Auto / 2×–6×`, cycle `VRR CAP`, or live-switch RDNA 2 profiles |
| **`F12` / `F9` / `F10` / `F11`** | Instant hotkeys: `F12` = **Auto**, `F9` = **2×**, `F10` = **3×**, `F11` = **4×** (`Shift+F10` = **5×**, `Shift+F11` = **6×**) |
| **`PageUp`** *(or `F8`)* | Toggle compact 1-line FPS & FG latency counter |
| **`F7`** | Start / stop benchmark recording (saves CSV + summary report) |
| **`Home` → `COLLECT LOG`** | Create a single support log file (`mlfg_log_*.txt`) when reporting an issue |

---

## Safety, Privacy & Transparency

- **Zero AMD Binaries Distributed:** Neither this repository nor any release ZIP contains AMD DLLs, neural weights, or derived shaders. Local shader packs are built on your own PC from your own official AMD FSR 4.0.2 DLL.
- **100% Local — Zero Network Calls:** Logs, benchmark reports, and `COLLECT LOG` snapshots never leave your PC. You can also disable telemetry (`Telemetry=0`) or logging (`DisableLog=1`) in `rdna3_mlfg.ini`.
- **Verifiable Builds & VirusTotal:** Every release is compiled publicly on GitHub Actions from this source code with per-release `SHA256SUMS.txt` and VirusTotal links on the [Releases](https://github.com/versodv/noexcuse-fg/releases) page.
- **Legacy names:** `rdna3_mlfg.ini` and `%LOCALAPPDATA%\RDNA3-MLFG\` retain their original RDNA 3 names strictly for backwards compatibility with existing installs, scripts, and NoExcuse Launcher. They apply to all supported GPU generations (RDNA 4, RDNA 3/3.5, and RDNA 2).

---

## For Developers & Technical Deep-Dive

Want to inspect the architecture, detailed benchmarks, or compile from source?

- **Architecture & Hook Internals:** [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **Detailed Benchmarks & Latency Reports:** [docs/BENCHMARKS.md](docs/BENCHMARKS.md)
- **Input Latency Measurement Method:** [docs/LATENCY_METHOD.md](docs/LATENCY_METHOD.md)
- **Full Technical Release Notes:** [GitHub Releases](https://github.com/versodv/noexcuse-fg/releases) *(populated per tag by CI with verified SHA-256 hashes)*

<details>
<summary><b>Architecture Diagram, Building From Source & Repository Layout</b></summary>

### Architecture Overview

```mermaid
flowchart TB
    Game["Game Engine (DX12)"]

    Game -- "FFX API" --> Wrap["src/wrapper.cpp\nFFX Proxy & GPU Detect (only 1 active):\nRDNA 4 Native · RDNA 3 FP16 WMMA · RDNA 2 FP16/INT8"]
    Wrap -- "Patch / hook PSOs" --> Orig["Official AMD FSR 4.0.2 (.dll.old / _orig.dll)\n+ Parametric pass190(t) (11 unique k/N for N=2..6)"]

    Game -- "DXGI Present()" --> MFG["src/mfg_swapchain.h\nAuto / 2x-6x · All 5 AMD Pacer Copies Patched · Anti-Lag 2 0x0C+0x04"]
    Orig -- "MLFG + extra sub-frames" --> MFG

    MFG -- "Uniform 1/N Present()" --> DXGI["Real DXGI SwapChain4\n12 Backbuffers · VRR-Safe"]
    MFG --> Tele["src/mfg_telemetry.h\nGPU Timestamps · F7 Bench CSV · Logs"]
    MFG --> UI["src/mfg_overlay.h\nDX12 Compute [Home] UI"]
```

### Building From Source

Requires Windows 10/11 (x64), MinGW-w64 / w64devkit (`g++` C++17, `windres`), and `dxc.exe` from the Windows SDK or [DirectXShaderCompiler releases](https://github.com/microsoft/DirectXShaderCompiler/releases).

Build `amd_fidelityfx_framegeneration_dx12.dll` and `tools_bin\` without any AMD DLL:
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

To also run the 720p DX12 SwapChain verification suite (`Auto / 2×–6×` + `ResizeBuffers`):
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 `
    -OrigDll "C:\path\to\official\amd_fidelityfx_framegeneration_dx12.dll" `
    -RunTests
```

Optional flags: `-DxcPath <path>`, `-MingwBin <dir>`, `-SkipShaders`, `-Jobs <N>` (default `8`).

### Repository Layout

```text
├── src/                      # Wrapper DLL, MFG SwapChain engine, overlay, telemetry & zero-touch proxy
├── tools/                    # Source shader transpilers, HLSL generators & packers
├── tests/                    # DX12 SwapChain (2x-6x), 19-case cross-engine stress & 36-check OptiScaler/DLSSG suites
├── third_party/ffx_sdk/      # Official MIT-licensed AMD FidelityFX SDK API headers
├── config/                   # Documented sample rdna3_mlfg.ini
├── scripts/                  # build.ps1, setup_shaders.bat/.ps1, install_game.bat/.ps1
└── docs/                     # Architecture, RX 7800 XT benchmarks, latency method, TR install guide
```

### Known Limitations

- **RDNA 4 Formal Telemetry Pending:** Confirmed working on RX 9070 XT; formal `COLLECT LOG` reports welcome.
- **Above 4K (`>3840×2160`):** RDNA 3/2 shadow islands target up to 4K; when `AllowAbove4K=0` (default), higher resolutions fall back cleanly.
- **Hardware Input-Latency Measurements:** Click-to-photon Anti-Lag 2 numbers (`ON` vs `OFF`) are `TODO` in [docs/BENCHMARKS.md](docs/BENCHMARKS.md#7-input-latency-hardware-measurement-template--anti-lag-2-on-vs-off) (procedure: [docs/LATENCY_METHOD.md](docs/LATENCY_METHOD.md)).

</details>

---

## Linux / Proton Notes

NoExcuse-FG works under Linux/Proton (`vkd3d-proton` + Mesa RADV). Since the Windows `.bat`/`.ps1` installer does not run natively on Linux, perform a manual modular install in the game's binary directory:

1. Rename the game's `amd_fidelityfx_framegeneration_dx12.dll` to `amd_fidelityfx_framegeneration_dx12.dll.old`.
2. Copy in NoExcuse-FG's `amd_fidelityfx_framegeneration_dx12.dll`, `rdna3_mlfg.ini`, and your official AMD FSR 4.0.2 DLL as `fsr402_core.dll`.
3. **RDNA 3 GPUs (RX 7000):** Set the following Steam launch option so `vkd3d-proton` exposes FP8 WMMA (native FP8 path — no local shader pack required):
   ```bash
   DXIL_SPIRV_CONFIG=wmma_rdna3_workaround %command%
   ```
4. **Shader Packs under Wine/Proton:** `pack_island.exe`, `pack_rdna2.exe`, and the runtime loader use **LZNT1** (with uncompressed fallback and backwards-compatible Windows `XPRESS_HUFF` reading), so packs built on either Windows or Wine load cleanly in Proton.

---

## Disclaimer & License

This project is an independent **source-available** project governed by its **[All Rights Reserved License](LICENSE)** (view, audit, and personal local builds permitted; redistribution, derivative distribution, and commercial use prohibited without written permission from `versodv`) and has **no affiliation with or endorsement from AMD**. You must provide your own copy of the official AMD FSR DLLs, and using them remains subject to their applicable AMD EULAs.  
"AMD", "Radeon", "RDNA", and "FidelityFX" are trademarks of Advanced Micro Devices, Inc. `third_party/ffx_sdk/` redistributes official AMD FidelityFX SDK C headers under their original MIT License.
