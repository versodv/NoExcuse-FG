# NoExcuse-FG __TAG__ — Fractional Adaptive FG (`1.0×–6.0×`), Redesigned `[Home]` Overlay & Isometric `HUDLess=NO` Halo Fix

> [!IMPORTANT]
> **In-Game Setting Tip (e.g., *Cyberpunk 2077*):** Whenever a game lists **both** *FSR 3.1 Frame Generation* and *FSR 4 Frame Generation*, **always select FSR 3.1 Frame Generation**. NoExcuse-FG (`UpgradeFsr31=1`) automatically upgrades it to full **FSR 4.0.2 MLFG + `Auto` / `2×–6×` MFG** while preserving the game's working `HUDLess=YES` pipeline (zero HUD ghosting and faster GPU frame time).

> [!NOTE]
> **Upgrading from `v1.5.6–v1.6.0`:** Run `install_game.bat` from the release archive — existing local RDNA 2 / RDNA 3 shader packs are reused immediately with zero recompilation wait, and `rdna3_mlfg.ini` safely auto-migrates (`ConfigVersion 159 → 160`, `DfgAdaptive=1`).

## What's New in __TAG__ (vs v1.6.0)

### 1. Fractional Adaptive Frame Generation (`1.0×–6.0×`, Default in `Auto`) & Deferred Burst Pacer
- **Continuous Fractional Ratio (`DfgAdaptive=1`):** `Auto` mode now smoothly scales between `1.0×` and `6.0×` (e.g. `2.55×`, `3.64×`, `4.74×`) to lock directly onto your VRR ceiling or custom target FPS without discrete integer multiplier jumps, while classic integer `Step (2×–6×)` mode remains selectable live inside `[Home]`.
- **Physical Capacity Estimation & Deferred Case-2 Burst:** Eliminates sawtooth/ratchet oscillation on GPU-bound scenes and keeps sub-frame delivery tightly locked (`4.1–4.3 ms` at `232 FPS` target on `240 Hz`).
- **Live Target & Refresh Switching:** Switching `Auto (240 Hz → 232 cap)` ↔ `Manual (144 Hz → 139 cap)` updates sub-frame cadence (`4.3 ms` ↔ `7.2 ms`) live with zero stalls.

### 2. Redesigned `[Home]` Overlay UI & Classic Menu Fixes
- **Cleaner 4-Section Layout (`FRAME GENERATION`, `IMAGE & LATENCY`, `UPSCALING`, `APPEARANCE`):** Keeps all 12 themes (including `Vice`, `Sakura`, `Aurora`, `Emerald`, `Amber`, `Crimson`, `Light`) and the top Hero FPS / Telemetry deck while standardizing multi-option controls into clean right-aligned `< Value >` selectors and `[On/Off]` toggles.
- **Zero-Redundancy `Auto` Flow & Smart Keyboard Navigation:** `Target FPS` and `Auto Style` (`Adaptive` / `Step`) appear only when `MFG = Auto`, and hidden or locked rows (such as `QueueCut` under `AL2 Active`) are automatically skipped by Up/Down navigation.
- **Classic Menu (`THEME_CLASSIC`) Fixes:** Unified `OverlayMenuRowId` focus synchronization across Modern ↔ Classic themes, fixed `12/12` `[SYNC]` pill alignment, added `onQcRow` highlight, `ADAPT`/`STEP` status display, fractional `ADAPT` readout, and `FG=OFF` `NEXT: AUTO` target calculation.

### 3. `NoExcuse-QC (QueueCut)` Zero-Mean Per-`K` Compensation for Adaptive FG
- **Stable Input-Latency Reduction in `ADAPT` Mode:** Tracks recency-weighted per-`K` `pxy` baselines (`<= 24` frames) and applies zero-mean centering so alternating `K=2 ↔ K=3` bursts no longer trigger false starvation or `slp → 0` collapses.
- **Clean Telemetry (`g2r`):** Fixed the `g2r=12.4 ms` logging artifact on `K=2` deferred bursts and swallowed real frames (`0/22` false spikes).
- **Zero-Conflict Anti-Lag 2 Policy Preserved:** Automatically yields (`NativeAL2`, `0.00 ms`) whenever AMD Anti-Lag 2 is active.

### 4. Fixed Isometric / 3rd-Person `HUDLess=NO` Character Halo & Bright-Light Silhouette Artifacts ([#11](https://github.com/versodv/NoExcuse-FG/issues/11))
- **3D G-Buffer MV Endpoint Guard (`2×` & `3×–6×`):** Prevents camera-locked 3D characters, limbs, and weapons from being misclassified as static 2D HUD ghosts while keeping real 2D HUD elements locked.
- **8-Tap `flowScale`-Aware Silhouette Guard & Isometric Depth Threshold (`0.55 → 0.06` in `log2(z)`):** Eliminates bright-light halo bleed (e.g. *Path of Exile 2* Waypoint glow) across `100%` and RDNA 2 `FAST` `75%` neural scales.

---

## Verified Real-Game Results (`RX 7800 XT`, `2560×1440 @ 240 Hz`)

| Game | Pipeline Profile | Mode (`Auto` Adaptive) | Base Avg / 1%L | Out Avg / 1%L | Jitter | MLFG GPU | Notes |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| **Cyberpunk 2077** *(FSR 3.1 FG → MLFG 4.0.2)* | `Async=ON`, `HUDLess=YES`, `AL2=ACTIVE`, `RT=ON`, `NoExcuse-SR` | `AUTO MFG` (`1.88×–4.68×`) | `59.9 / 44.8` *(F7: `60.2 / 50.2`)* | **`223.5 / 138.2`** *(F7: **`229.8 / 189.7`**)* | **`0.13–0.18 ms`** | `2.30–2.35 ms` | `64,946` presents, `0` pacer stalls, live `144↔240 Hz` verified |
| **Pragmata** | `Async=OFF`, `HUDLess=YES`, `AL2=OFF`, `QueueCut=Auto/Cons` | `AUTO MFG` (`2.31×–3.39×`) | `89.7 / 67.0` | **`230.1 / 145.3`** | `0.40 ms` | `1.77 ms` | `51,948` presents, **`0` stalls**, `QueueCut slp=2.13 ms`, fixed `3×` `272.0 FPS / 0.14 ms` |
| **Crimson Desert** | `Async=OFF`, `HUDLess=YES`, `AL2=ACTIVE` | `AUTO MFG` (`4.35×–5.22×`) | `49.3 / 33.4` | **`222.3 / 124.9`** *(live `227.6–234.6`)* | `0.41 ms` | `2.24 ms` | `r2g=4.3 ms / g2r=4.3 ms`, `0` in-game ADAPT stalls, `QueueCut -> NativeAL2` |

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.7.0` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6×`, RDNA 2 `FAST`, Cross-Engine Stress (**`43/43`** incl. `CASE 34–35` PoE 2 fidelity & `CASE 36–43` Fractional Adaptive / Deferred Burst / Anti-Ratchet), OptiScaler DLSSG (HDR10 & BGRA8 `4×`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
