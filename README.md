# NoExcuse-FG

**Universal Multi-Frame Generation (`Adaptive 1.0×-6.0×` & `2×-6×`) for Almost Every DX12 GPU - AMD RDNA 4 / 3 / 2, Intel Arc (XMX), plus Zero-Setup SM 6.0 FSR 3.1 MFG for RDNA 1, Polaris, Vega, GTX 900-1600 & Intel UHD/Iris Xe**

[![Latest Release](https://img.shields.io/github/v/release/versodv/noexcuse-fg?label=Latest%20Release&color=c266fa)](https://github.com/versodv/noexcuse-fg/releases/latest)
[![CI Build & Audit](https://img.shields.io/github/actions/workflow/status/versodv/noexcuse-fg/ci.yml?label=CI%20Build%20%26%20Audit)](https://github.com/versodv/noexcuse-fg/actions/workflows/ci.yml)
[![License: Source-Available](https://img.shields.io/badge/License-Source--Available%20(All%20Rights%20Reserved)-orange.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20%26%20Linux%20(Proton)-0078D6)](README.md)
[![GitHub Sponsors](https://img.shields.io/badge/GitHub%20Sponsors-Support-EA4AAA?logo=github-sponsors&logoColor=white)](https://github.com/sponsors/versodv)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support-FFDD00?logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/umutcancil)

**NoExcuse Ecosystem:** [NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher) · **NoExcuse-FG (Auto / 2×-6× Frame Gen)** · [NoExcuse-SR (FSR4+ / FSR4-)](https://github.com/versodv/noexcuse-sr) · [NoExcuse-QC (QueueCut)](https://github.com/versodv/NoExcuse-QC) · [Troubleshooting & FAQ](https://github.com/versodv/noexcuse-launcher/blob/main/docs/TROUBLESHOOTING.md)

> [!IMPORTANT]
> **New in `v1.8.0` - Multi-Frame Generation Breaks Out of AMD-Only Hardware:**
> - **Intel Arc XMX Support (Phase 1 - Experimental):** Run FSR 4 MLFG on Intel Arc Alchemist, Battlemage, and Lunar Lake via a custom DX12-to-Vulkan `VK_KHR_cooperative_matrix` bridge and Pure-C++ SPIR-V 1.6 shader pipeline.
> - **Universal SM 6.0 FSR 3.1 MFG Fallback (Zero Setup - Experimental):** True **`2×-6×`** and **Fractional Adaptive (`1.0×-6.0×`)** Multi-Frame Generation on **RX 5000 (RDNA 1), RX 400/500 (Polaris), Vega, NVIDIA GTX 900/1000/1600, and Intel UHD/Iris Xe** with **zero shader packs** and full `HUDLess`, `HUD-FIX`, `QueueCut`, and `OptiScaler` support.
> - *Both new paths are early community previews and may not run flawlessly on every GPU/game yet - I will continue refining them with your **`Home` -> `COLLECT LOG`** reports and feedback.*

> **Solo Student Developer - Hardware Test Bench Goal:** Built and maintained solo by a university student in my spare time. With **Intel Arc XMX Phase 1** and **Universal SM 6.0 FSR 3.1 MFG** now live, I'm pushing ahead on **Intel Arc XMX Phase 2**, **NVIDIA RTX 2000/3000 Tensor FG**, **NoExcuse-RR (Neural Ray Regeneration)**, and full **RDNA 4 (RX 9000)** validation.  
> To develop and verify directly on physical silicon, I need a 4-GPU test bench (**Intel Arc · RTX 2080 · RTX 3070/3080 · RX 9070 XT**). Every contribution via **[GitHub Sponsors](https://github.com/sponsors/versodv)** or **[Buy Me a Coffee](https://buymeacoffee.com/umutcancil)** goes straight toward these test GPUs - thank you!

---

**NoExcuse-FG** unlocks **FSR 4.0.2 Machine-Learning Frame Generation** and **Universal SM 6.0 FSR 3.1 Multi-Frame Generation** with smooth **Fractional Adaptive (`1.0×-6.0×`)**, fixed **`2×-6×`** multipliers, and built-in **QueueCut** input-latency control across virtually any DirectX 12 GPU - completely standalone (**no OptiScaler required**) or as an optional OptiScaler v10+ plugin, with a clean 12-theme in-game `[Home]` menu.

### Support Tiers & Automatic Engine Routing

| Support Tier | GPU Architecture | Examples | Active FG Backend | Modes | Local Shader Pack |
| :--- | :--- | :--- | :--- | :---: | :---: |
| **Tier 1** *(Native)* | **AMD RDNA 4** | RX 9070 XT, RX 9060 XT | Native **FSR 4.0.2 MLFG** (FP8 WMMA) | `Auto / 2×-6×` | None |
| **Tier 2** *(Primary)* | **AMD RDNA 3 / 3.5** | RX 7900 XTX, RX 7800 XT, ROG Ally, Radeon 780M | **FSR 4.0.2 MLFG** (HW FP16 WMMA) | `Auto / 2×-6×` | Auto-built once (`rdna3_island.bin`) |
| **Tier 3** *(Optimized)* | **AMD RDNA 2** | RX 6900 XT, RX 6800, RX 6700 XT, RX 6600 | **FSR 4.0.2 MLFG** (5 live speed profiles) | `Auto / 2×-6×` | Auto-built once (`rdna2_*.bin`) |
| **Experimental** *(Community Preview)* | **Intel Arc (XMX)** *(Phase 1)* | Arc A-Series (Alchemist), B-Series (Battlemage), Lunar Lake | **FSR 4.0.2 MLFG** via Vulkan `VK_KHR_cooperative_matrix` | `Auto / 2×-6×` | Auto-built once (`intel_xmx_shaders.bin`) |
| **Experimental** *(Community Preview)* | **Universal DX12 (SM 6.0+)** | **RX 5000 (RDNA 1)**, **RX 400/500 (Polaris)**, **Vega**, **GTX 900/1000/1600**, **Intel UHD / Iris Xe** | **Universal SM 6.0 FSR 3.1 MFG** *(also automatic safety-net fallback)* | `Auto / 2×-6×` | **None (Zero Setup)** |
| **Planned** | **NVIDIA RTX 2000+** | RTX 20/30/40/50 Series | Dedicated `NVIDIA_TENSOR` slot reserved *(runs Experimental FSR 3.1 MFG today)* | `Auto / 2×-6×` | None today |

> [!NOTE]
> **About Experimental Support (Intel Arc XMX & Universal SM 6.0 FSR 3.1 MFG):** These backends are newly introduced in `v1.8.0` and may not work flawlessly across every GPU model, driver version, or game engine yet. Since I develop solo without physical access to every architecture, both paths will be improved directly through community testing and feedback. If you run into bugs, artifacts, or crashes (or confirm a working setup), please press **`Home` -> `COLLECT LOG`** and share the bundle on [GitHub Issues](https://github.com/versodv/NoExcuse-FG/issues).

> [!CAUTION]
> **Single-Player Games Only & License:** Do **not** use NoExcuse in online or multiplayer games with Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.), as DLL proxies and runtime hooks can trigger an account ban.  
> **Source-Available ([All Rights Reserved](LICENSE)):** Building from source for your own **personal use is allowed**; redistributing the source code, modified versions, or compiled binaries is **prohibited**.

---

## Live In-Game Preview

<p align="center">
  <img src="docs/images/cyberpunk_2x_4x_5x_6x_preview.gif" alt="Cyberpunk 2077 4-panel live 2x, 4x, 5x, and 6x Multi-Frame Generation preview on RX 7800 XT 1440p" width="820">
</p>

*4-panel live preview in **Cyberpunk 2077** (`2560×1440`, **Max Settings + Ray Tracing: Psycho**, FSR4 Balanced, `Depth-Aware ON`, RX 7800 XT) with the unified `[Home]` overlay (**NoExcuse-FG** + **NoExcuse-SR**).*

<p align="center">
  <img src="docs/images/cyberpunk_2x_4x_5x_6x_grid.jpg" alt="Cyberpunk 2077 2x, 4x, 5x, and 6x live HUD comparison grid on RX 7800 XT 1440p" width="880">
</p>

*Side-by-side live captures on RX 7800 XT (`2560×1440`, **Max Settings + Ray Tracing: Psycho**, FSR4+ Balanced, Anti-Lag 2 ON): **`2×` (`50 → 100 FPS`, `0.21 ms` jit)** · **`4×` (`48 → 190 FPS`, `0.14 ms` jit)** · **`5×` (`43 → 217 FPS`, `0.24 ms` jit)** · **`6×` (`43 → 259 FPS`, `0.11 ms` jit)**.*

<p align="center">
  <img src="docs/images/overlay_themes.png" alt="NoExcuse-FG 12-theme unified Home overlay across RDNA 3, RDNA 4, and RDNA 2" width="880">
</p>

*Zero-dependency 12-theme DX12 compute `[Home]` overlay (`Vice Sunset`, `Fluent Glass`, `Minimal Light`, and 9 more) with live Adaptive FG, QueueCut, artifact guards, RDNA 2 profiles, **NoExcuse-SR** interop, and bidirectional **NoExcuse Launcher** theme sync.*

---

## Quick Install

> Türkçe kurulum rehberi için: **[docs/INSTALL_TR.md](docs/INSTALL_TR.md)**

### Option A - Recommended: [NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher)
Download **NoExcuse Launcher**, pick any detected game, check **NoExcuse-FG** (and optionally **NoExcuse-SR**), and click **Install / Update**. Updates, backups, SHA-256 checks, settings, and OptiScaler plugin installs are all handled for you.

### Option B - Standalone ZIP (3 Steps)
1. **Download & Extract:** Grab the latest release ZIP from **[Releases](https://github.com/versodv/noexcuse-fg/releases/latest)** and extract it anywhere (e.g. `C:\NoExcuse\`).
2. **Run `install_game.bat`:** Double-click **`install_game.bat`** (or drag your game folder onto it):
   - **First-time PC setup (automatic):** On **RDNA 4** and **Universal SM 6.0 FSR 3.1 MFG** GPUs (RDNA 1 / Polaris / Vega / GTX / Intel UHD & Iris Xe), no local shader build is needed. On **RDNA 3/3.5, RDNA 2, and Intel Arc XMX**, the installer locates your official AMD FSR 4.0.2 DLL (or helps download the official AMD FidelityFX SDK) and prepares your shared local shader cache once.
   - **Game setup:** Pick your game from Steam, Epic, GOG, Xbox, or any folder. Original files are safely backed up and can be restored anytime with `uninstall_game.bat`.
3. **Play:** Launch your game, turn on **FSR 3.1 Frame Generation** in graphics settings, and press **`Home`** to control everything live.

### Option C - Linux / Proton
See **[Linux / Proton Notes](#linux--proton-notes)** below for manual modular install and native Linux shader pack generation (no Wine required).

> [!TIP]
> **In-Game Setting Tip (e.g., *Cyberpunk 2077*):** Whenever a game lists **both** *FSR 3.1 Frame Generation* and *FSR 4 Frame Generation*, **always select FSR 3.1 Frame Generation**. NoExcuse-FG automatically upgrades it to full **FSR 4.0.2 MLFG + `Auto / 2×–6×` MFG** while keeping the game's clean `HUDLess` pipeline (zero HUD ghosting and faster GPU frame time).

> [!WARNING]
> **Disable Conflicting Post-Processing in Every Game:** Always turn **Vignette**, **Film Grain**, **Motion Blur**, and **Chromatic Aberration** **OFF** across **all games** (and keep driver-level **AFMF** disabled). Static screen-space masks, random per-frame grain, and pre-blurred edges conflict with motion vectors and optical flow, causing edge flickering, swimming noise, color fringing, or extra ghosting on generated frames (especially at `3×-6×`).

---

## Key Features

- **Fractional Adaptive FG (`1.0×-6.0×`) & Fixed `2×-6×`:** In **`Auto`** mode, NoExcuse-FG smoothly scales your multiplier (e.g. `2.55×`, `3.64×`, `4.74×`) to lock onto your monitor's VRR cap or custom target FPS without jarring multiplier jumps - or switch live to classic integer `Step` or fixed **`2×-6×`**.
- **Works Across RDNA 4, RDNA 3 / 3.5, RDNA 2, Intel Arc & Legacy GPUs:** Native FP8 on RX 9000, HW FP16 WMMA on RX 7000 / handheld APUs, **5 live speed profiles** on RX 6000, **Intel Arc XMX Phase 1** (Vulkan `VK_KHR_cooperative_matrix`), and a zero-setup **Universal SM 6.0 FSR 3.1 MFG fallback** (`2×-6×` + Adaptive) for RX 5000 (RDNA 1), Polaris, Vega, GTX 900-1600, and Intel non-XMX (`Windows 10 & 11`, plus Linux/Proton).
- **Clean `[Home]` Overlay (12 Themes):** Adjust FG mode, VRR cap, target FPS, **QueueCut**, artifact guards (`Depth-Aware`, `Halo Guard`, `Anti-Ghost`), RDNA 2 profiles, **NoExcuse-SR** (`FSR4+ / FSR4- / Lite` + RCAS), and 12 synced themes live without restarting.
- **Built-In Low-Latency Control ([NoExcuse-QC / QueueCut](https://github.com/versodv/NoExcuse-QC)):** Cuts render-queue input lag automatically in DX12 games without native Anti-Lag 2, and steps aside with `0.00 ms` overhead whenever AMD Anti-Lag 2 is active.
- **VRR, HDR & Built-In Tools:** Ready for FreeSync/VRR, HDR10/scRGB, a 1-line **`PageUp`** FPS/latency counter, **`F7`** benchmark recorder, and **`COLLECT LOG`** diagnostics.
- **Standalone OR Optional OptiScaler v10+ Plugin:** Works completely standalone with zero extra tools, and also supports OptiScaler v10+ (`PLUGINS → NoExcuse-FG` tab) for DLSS-only or legacy FSR 3.0 games.

> [!TIP]
> **Using OptiScaler v10+?** Always select **DLSS Frame Generation** in-game (`FGInput = DLSSG` → `FGOutput = FSRFG`, `Provider = NoExcuse-FG`) rather than FSR Frame Generation input. This avoids OptiScaler FSR-input HUD artifacts and Anti-Lag 2 / Reflex pacing conflicts, giving clean HUDless passthrough and smooth frame pacing.

### RDNA 2 Live Speed Profiles (RX 6000)

On RDNA 2, switch between 5 profiles **live in-game** via the `[Home]` menu *(RDNA 3 & RDNA 4 run in `NATIVE` automatically)*:

| Profile | Best For | RX 6800 (`1440p` Cyberpunk 2077) |
| :--- | :--- | :--- |
| **`FAST 75%`** *(Default ≤1440p)* | Best everyday balance - big speedup with full-res final output pass | `3.30 ms` (`2×`: `207 FPS` · `4×`: `311 FPS`) |
| **`FAST 50%`** *(Default 4K)* | Maximum FPS for 4K, `240–360 Hz`, or RX 6600–6700 XT | `2.81 ms` (`2×`: `245 FPS` · `6×`: `398 FPS`) |
| **`BALANCED`** | High speed at full `100%` internal neural resolution | `4.36 ms` (`2×`: `169 FPS`) |
| **`QUALITY`** | Near-native image quality at `100%` resolution | `5.76 ms` (`2×`: `150 FPS`) |
| **`NATIVE`** | Exact FP16 reference quality | `7.14 ms` (`2×`: `143 FPS`) |

*Full PSNR quality tables and 2×–6× benchmarks are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).*

---

## Verified Real-Game Highlights (`RX 7800 XT`, `1440p @ 240 Hz`)

### Fractional Adaptive FG (`Auto`, `1.0×-6.0×` - Default)

| Game | Adaptive Range | Base FPS (1% Low) | Output FPS (1% Low) | Jitter | MLFG GPU | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **Cyberpunk 2077** *(RT ON + NoExcuse-SR)* | `1.88×–4.68×` | `60.2` (`50.2`) | **`229.8`** (`189.7`) | **`0.13–0.18 ms`** | `2.30–2.35 ms` | `0` pacer stalls, Anti-Lag 2 ON |
| **Pragmata** *(QueueCut Active)* | `2.31×–3.39×` | `89.7` (`67.0`) | **`230.1`** (`145.3`) | `0.40 ms` | `1.77 ms` | `0` stalls, QueueCut cuts `2.13 ms` |
| **Crimson Desert** *(Quality 67%)* | `4.35×–5.22×` | `49.3` (`33.4`) | **`222.3`** (`124.9`) | `0.41 ms` | `2.24 ms` | `0` ADAPT stalls, Anti-Lag 2 ON |

> **Want full `2×–6×` matrices, QueueCut latency tables, combined NoExcuse-SR + FG benchmarks, and PSNR comparisons?** See **[docs/BENCHMARKS.md](docs/BENCHMARKS.md)** and independent community GPU/Linux reports in **[docs/COMMUNITY_TESTS.md](docs/COMMUNITY_TESTS.md)**.

---

## Tested Games & Hardware

| Game | Tested GPUs | Modes | Verified Highlights |
| :--- | :--- | :---: | :--- |
| **Cyberpunk 2077** | RX 7800 XT, RX 6800, RX 6700 XT, RX 9060 XT | `Auto / 2×–6×` | Select **FSR 3.1 FG** in-game for zero HUD ghosting; up to `363.6 FPS @ 6×` (RX 7800 XT) / `398 FPS @ 6×` (RX 6800 `FAST 50%`) |
| **Pragmata** | RX 7800 XT, RX 9060 XT | `Auto / 2×–6×` | HDR10 PQ, `0` crashes, up to `576 FPS @ 6×`; **QueueCut** trims up to `7.57 ms` render-queue wait |
| **Crimson Desert** | RX 7800 XT | `Auto / 2×–6×` | `99–100%` GPU, up to `344.7 FPS @ 6×` (`0.08–0.10 ms` jitter), Anti-Lag 2 ON |
| **The Witcher 3: Wild Hunt** | RX 7800 XT, RX 7900 XTX *(Community #20)* | `Auto / 2×-6×` | Anti-Lag 2 ON, `0` stalls, `446 FPS @ 6×` (`0.24 ms` jitter); `v1.8.0` 3×/4× silhouette & Halo Guard Z-depth fixes |
| **Ghost of Tsushima** | RX 7800 XT | `Auto / 2×-6×` | Anti-Lag 2 ON, `HUDLess=YES`, `5×/6×` pacing verified |
| **Resident Evil Requiem** | RX 7800 XT (RDNA 3 & RDNA 2) | `Auto / 2×-6×` | HDR10 PQ, `381 FPS @ 6×` (RDNA 3) · `278 FPS @ 5×` (RDNA 2 `FAST 75%`) |
| **Marvel's Spider-Man Remastered** | RX 6800 XT | `Auto / 2×-6×` | Monolithic FFX (`236 FPS @ 3×`, `221 FPS @ 4×`), Zero-Touch Adrenalin FSR 4 Upscaler preserved |
| **Path of Exile 2** *(Community #11)* | **RX 6800**, RX 7800 XT | `Auto / 2×-6×` | Isometric halo fix & `2×` fused Depth/Halo Guard + `AUTO-HUDLESS-GUARD` |
| **Warhammer 40,000: Space Marine 2** *(Community #12)* | **RX 7900 XTX** *(RDNA 3)* | `Auto / 2×-6×` | `RegisterUiResourceDX12` (`0x00030002`) `HUD-FIX` eliminates 3×-6× HUD flickering |
| **Diablo IV** *(Community #16)* | RX 7800 XT | `Auto / 2×-6×` | Static-camera VFX / projectile & cursor protection (`pass190_nohud_post`) |
| **Death Stranding 2: On the Beach** *(Community #2, #16)* | **RX 9060 XT 16 GB** *(RDNA 4)*, **RX 7900 XTX** | `2×-6×` | Native FP8 on RX 9060 XT (**`47 → 283 FPS @ 6×`**, `~2.54 ms` FG) + OptiScaler DLSSG Bridge depth/camera fixes |
| **Ratchet & Clank: Rift Apart** *(Community #8)* | **RX 6900 XT** *(RDNA 2)* | `2×-6×` | OptiScaler Plugin + live RDNA 2 profile switcher (`BALANCED INT8 100%`) |
| **CONTROL Resonant** *(Community #1)* | **RX 7900 XTX** *(Linux / Proton)* | `Auto / 2×-4×` | CachyOS / Mesa RADV / Proton `11.0`, `4K` HDR10 (`101.7-103.7 FPS`), native Linux `setup_shaders.sh` (PR #21) |
| **Horizon Zero Dawn Remastered** *(Community #24)* | **Radeon 780M** *(RDNA 3 iGPU)* | `Auto / 2×-6×` | Native DX12 RDNA 3 APU verified (`0x1900` PCI ID added in `v1.8.0`) |

---

## In-Game Controls

| Key | Action |
| :--- | :--- |
| **`Home`** *(configurable via `MenuKey`)* | Open / close the in-game overlay menu |
| **`↑` / `↓` / `←` / `→` & `Enter`** | Navigate menu, adjust settings, or live-switch RDNA 2 profiles |
| **`F12` / `F9` / `F10` / `F11`** | Instant hotkeys: `F12` = **Auto**, `F9` = **2×**, `F10` = **3×**, `F11` = **4×** (`Shift+F10` = **5×**, `Shift+F11` = **6×**) |
| **`PageUp`** *(or `F8`)* | Toggle compact 1-line FPS & FG latency counter |
| **`F7`** | Start / stop benchmark recording (saves CSV + summary report) |
| **`Home` → `COLLECT LOG`** | Create a single support log bundle when reporting an issue |

---

## Known Issues & Roadmap

- **Ray-Traced Shadows (RT Shadows):** In games with Ray-Traced Shadows enabled (e.g., *Cyberpunk 2077* RT Psycho), moving or shifting RT shadows lack dedicated 3D motion vectors and can occasionally exhibit trailing or ghosting on generated frames.
- **Future Official AMD MFG (`v2.0` Roadmap):** Once AMD releases an active native Multi-Frame Generation (MFG) backend for RX 9000 (RDNA 4), I plan to evaluate and port it to **RDNA 3 / 3.5 (RX 7000)** and **RDNA 2 (RX 6000)** via my existing local shader pipeline - while keeping **Fractional Adaptive FG**, **QueueCut**, **FSR 3.1 auto-upgrade**, and **HUD-FIX** on top.

---

## Safety, Privacy & Transparency

- **Zero AMD Binaries Distributed:** Neither this repository nor any release ZIP contains AMD DLLs, neural weights, or derived shaders. Local shader packs are built on your PC from your own official AMD FSR 4.0.2 DLL.
- **100% Local - Zero Network Calls:** Logs, benchmark reports, and diagnostics never leave your PC.
- **Verifiable Builds:** Every release is built publicly on GitHub Actions from this source code with per-release `SHA256SUMS.txt` on the [Releases](https://github.com/versodv/noexcuse-fg/releases) page.
- **Supported Games:** DirectX 12 games with native AMD FSR 3.1+ Frame Generation work standalone. DLSS-only or legacy FSR 3.0 games work in DX12 via **OptiScaler v10+**.

---

## Linux / Proton Notes

NoExcuse-FG works under Linux/Proton (`vkd3d-proton` + Mesa RADV) via manual modular install in the game's binary folder:

1. Rename `amd_fidelityfx_framegeneration_dx12.dll` → `amd_fidelityfx_framegeneration_dx12.dll.old`.
2. Copy in NoExcuse-FG's `amd_fidelityfx_framegeneration_dx12.dll`, `rdna3_mlfg.ini`, and your official AMD FSR 4.0.2 DLL as `fsr402_core.dll`.
3. **RDNA 4 GPUs (RX 9000) & Universal SM 6.0 FSR 3.1 MFG Fallback (RDNA 1 / Polaris / Vega / GTX / Intel non-XMX):** No local shader pack or extra launch option required.
4. **RDNA 3 / 3.5 GPUs (RX 7000 & handheld APUs):** Add this Steam launch option to enable native FP8 WMMA via `vkd3d-proton` (no local shader pack required):
   ```bash
   DXIL_SPIRV_CONFIG=wmma_rdna3_workaround %command%
   ```
   Alternatively, if you prefer using the local FP16 island pack (or are on an older `vkd3d-proton`/Mesa stack), run `scripts/setup_shaders.sh` below and copy `rdna3_island.bin` next to `fsr402_core.dll`.
5. **RDNA 2 (RX 6000) & Intel Arc XMX GPUs:** Build the local shader packs natively on Linux without Wine (requires `g++`, `curl`, and `tar`). Since `scripts/setup_shaders.sh` is in the source repository (not the Windows release ZIP), clone the repo once and run:
   ```bash
   git clone https://github.com/versodv/NoExcuse-FG.git
   cd NoExcuse-FG
   scripts/setup_shaders.sh /path/to/official/amd_fidelityfx_framegeneration_dx12.dll ./packs
   ```
   Then copy the generated `rdna2_*.bin` (or `intel_xmx_shaders.bin` for Intel Arc XMX) files next to `fsr402_core.dll`.  
   *(The script builds `rdna3_island.bin`, all `rdna2_*.bin` packs, and `intel_xmx_shaders.bin` once using Microsoft's official Linux DXC release; the same packs can be reused across all games.)*

---

## Technical Docs & Building From Source

- **Architecture & Internals:** [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **Full Benchmarks & Latency Matrices:** [docs/BENCHMARKS.md](docs/BENCHMARKS.md)
- **Independent Community Reports:** [docs/COMMUNITY_TESTS.md](docs/COMMUNITY_TESTS.md)
- **Input Latency Measurement Method:** [docs/LATENCY_METHOD.md](docs/LATENCY_METHOD.md)

<details>
<summary><b>Building From Source & Repository Layout</b></summary>

Requires Windows 10/11 (x64), MinGW-w64 / w64devkit (`g++` C++17, `windres`), and `dxc.exe` from the Windows SDK or [DirectXShaderCompiler releases](https://github.com/microsoft/DirectXShaderCompiler/releases).

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

To also run the DX12 SwapChain verification suite:
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 `
    -OrigDll "C:\path\to\official\amd_fidelityfx_framegeneration_dx12.dll" `
    -RunTests
```

```text
├── src/                      # Wrapper DLL, MFG SwapChain engine, overlay, QueueCut, telemetry & zero-touch proxy
├── tools/                    # Source shader transpilers, HLSL generators & packers
├── tests/                    # DX12 SwapChain, cross-engine stress & OptiScaler/DLSSG suites
├── third_party/ffx_sdk/      # Official MIT-licensed AMD FidelityFX SDK API headers
├── config/                   # Documented sample rdna3_mlfg.ini
├── scripts/                  # build.ps1, build_tools.sh, setup_shaders.bat/.ps1/.sh, install_game.bat/.ps1
└── docs/                     # Architecture, benchmarks, community tests, latency method, TR install guide
```

</details>

---

## Disclaimer & License

This project is an independent **source-available** project governed by its **[All Rights Reserved License](LICENSE)** (personal local builds permitted; redistribution or commercial use prohibited without written permission from `versodv`) and has **no affiliation with or endorsement from AMD**. You must provide your own copy of the official AMD FSR DLLs.  
"AMD", "Radeon", "RDNA", and "FidelityFX" are trademarks of Advanced Micro Devices, Inc. `third_party/ffx_sdk/` redistributes official AMD FidelityFX SDK C headers under their original MIT License.
