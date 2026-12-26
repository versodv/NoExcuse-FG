# NoExcuse-FG __TAG__ — Smooth Adaptive FG (`1.0×–6.0×`), Redesigned `[Home]` Menu & Character Halo Fix

> [!IMPORTANT]
> **In-Game Setting Tip (e.g., *Cyberpunk 2077*):** Whenever a game lists **both** *FSR 3.1 Frame Generation* and *FSR 4 Frame Generation*, **always select FSR 3.1 Frame Generation**. NoExcuse-FG automatically upgrades it to full **FSR 4.0.2 MLFG + `Auto / 2×–6×` MFG** while keeping the game's clean `HUDLess` pipeline (zero HUD ghosting and faster GPU frame time).

> [!NOTE]
> **Easy Upgrade:** Install via **[NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher)** or run `install_game.bat` from the release ZIP. Existing RDNA 2 / RDNA 3 shader packs (`v1.5.6+`) are reused immediately with zero recompile wait.

## What's New in __TAG__

### 1. Smooth Fractional Adaptive Frame Generation (`1.0×–6.0×`, Default in `Auto`)
- **`Auto` now adapts seamlessly:** Instead of jumping between fixed `2×`, `3×`, and `4×` steps, `Auto` mode smoothly scales between `1.0×` and `6.0×` (e.g. `2.55×`, `3.64×`, `4.74×`) to lock onto your monitor's VRR limit or custom target FPS with rock-solid frame pacing.
- **Classic `Step` mode still included:** Switch between `Adaptive` and classic integer `Step (2×–6×)` live in the `[Home]` menu anytime.
- **Instant refresh-rate switching:** Changing between `Auto` (e.g. `240 Hz`) and `Manual` (e.g. `144 Hz`) adapts pacing live with zero stalls.

### 2. Redesigned `[Home]` Overlay Menu (12 Themes)
- **Cleaner 4-Section Layout:** Reorganized into `FRAME GENERATION`, `IMAGE & LATENCY`, `UPSCALING`, and `APPEARANCE` with uniform `< Value >` selectors and `[On/Off]` toggles across all **12 themes** (synced with NoExcuse Launcher).
- **Smarter Navigation & Classic Theme Polish:** Hidden or locked options (like `QueueCut` when native Anti-Lag 2 is active) are automatically skipped when navigating with arrow keys, and the Classic menu now matches Modern themes in focus, alignment, and live status readouts.

### 3. Smoother `QueueCut` Input-Latency Control Under Adaptive FG
- **Consistent low-latency feel in `Auto` Adaptive mode:** `NoExcuse-QC (QueueCut)` now adapts cleanly across changing fractional burst sizes without dropping out or spiking telemetry.
- **Zero conflict with Anti-Lag 2:** Automatically stays in passive standby (`NativeAL2`, `0.00 ms`) whenever native AMD Anti-Lag 2 is active.

### 4. Fixed Character Halo & Bright-Light Artifacts in Isometric / 3rd-Person Games ([#11](https://github.com/versodv/NoExcuse-FG/issues/11))
- Eliminates halo and speckle artifacts around characters, weapons, and bright light sources (e.g. *Path of Exile 2* Waypoint glow) in `HUDLess=NO` games across both `2×` and `3×–6×`, while keeping 2D HUD elements sharp.

---

## Verified Real-Game Results (`RX 7800 XT`, `1440p @ 240 Hz`)

| Game | Adaptive Range (`Auto`) | Base FPS (1% Low) | Output FPS (1% Low) | Jitter | MLFG GPU | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **Cyberpunk 2077** *(RT ON + NoExcuse-SR)* | `1.88×–4.68×` | `60.2` (`50.2`) | **`229.8`** (`189.7`) | **`0.13–0.18 ms`** | `2.30–2.35 ms` | `0` stalls, Anti-Lag 2 ON |
| **Pragmata** *(QueueCut Active)* | `2.31×–3.39×` | `89.7` (`67.0`) | **`230.1`** (`145.3`) | `0.40 ms` | `1.77 ms` | `0` stalls, QueueCut cuts `2.13 ms` |
| **Crimson Desert** *(Quality 67%)* | `4.35×–5.22×` | `49.3` (`33.4`) | **`222.3`** (`124.9`) | `0.41 ms` | `2.24 ms` | `0` ADAPT stalls, Anti-Lag 2 ON |

<details>
<summary><b>Technical Verification Summary (__TAG__)</b></summary>

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries) | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6×`, RDNA 2 `FAST`, Cross-Engine Stress (**`43/43`** incl. PoE 2 halo & Fractional Adaptive / Deferred Burst cases), OptiScaler DLSSG (HDR10 & BGRA8 `4×`) | **4/4 PASS** |

</details>

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited for zero MinGW/pthread runtime dependencies.
