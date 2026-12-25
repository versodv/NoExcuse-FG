# NoExcuse-FG __TAG__ — `NoExcuse-QC (QueueCut)` Low-Latency Engine, Improved HUDLess Detection, OptiScaler DLSSG Fix & Expanded Benchmarks

> [!NOTE]
> **Major Stable Release (__TAG__ vs `v1.5.9.8`):** Introduces the tuned **`NoExcuse-QC (QueueCut)`** AL2-absent render-queue latency reduction engine (`Auto` default, zero conflict with Anti-Lag 2), `[F7]` report & CSV `QueueCut` telemetry, improved `HUDLess` detection, OptiScaler DLSSG bridge HDR10/BGRA/Depth/MV black-screen fix (#10) + pacer-synced `Base FPS Cap`, and full real-game + community benchmark documentation. Reuses existing `v1.5.6–v1.5.9.8` local shader packs immediately with zero recompilation wait.

> [!IMPORTANT]
> **Cyberpunk 2077 & Dual-Option Games — Select *FSR 3.1 Frame Generation* In-Game:**
> Whenever a game offers **both** *FSR 3.1 FG* and *FSR 4 FG* (e.g., *Cyberpunk 2077*), **always select FSR 3.1 Frame Generation**. NoExcuse-FG (`UpgradeFsr31=1`) automatically upgrades it to full **FSR 4.0.2 MLFG + `2×–6×` MFG** while preserving the game's working `HUDLess=YES` pipeline (zero HUD ghosting and lower GPU frame time).

## What's New in __TAG__ (vs v1.5.9.8)

### 1. `NoExcuse-QC (QueueCut)` — AL2-Absent Low-Latency Engine (`Auto` Default)
- **3-Tier Render-Queue Latency Reduction (`Conservative` / `Auto` / `Aggressive`):** Shifts wasted `Present()` render-queue wait ahead of next-frame input polling in DX12 games that lack AMD Anti-Lag 2, while preserving **`95–98%` GPU utilization** and **`~98–100%` FPS**.
- **Verified in *Pragmata* (`RX 7800 XT`, `1440p`, `VRR Cap=OFF`, `2×–6×`, `Scale=100%`):**
  - `Off`: `0.00 ms` shift · `Present-Queue (pxy) = 2.98–5.44 ms` · `6×: 492.2 FPS (0.13 ms jitter)`
  - `Conservative`: **`1.39–3.33 ms`** shift · `pxy = 2.73–4.31 ms` · `6×: 489.1 FPS (351.7 Out 1% Low)`
  - `Auto` *(Default)*: **`3.65–4.88 ms`** shift · `pxy = 2.48–3.51 ms` · `6×: 519.6 FPS (348.4 Out 1% Low, 0.15 ms jitter)`
  - `Aggressive`: **`6.25–7.57 ms`** shift · `pxy = 1.77–1.94 ms` · `CPU→Present` cut from `12.1 ms → 4.7 ms`
- **Strict Zero-Conflict Policy:** Whenever Native AMD Anti-Lag 2 or an Anti-Lag 2 proxy is active (*Cyberpunk 2077*, *Crimson Desert*), `QueueCut` automatically locks **`Off / NativeAL2`** (`0%` active, `0.00 ms` sleep).
- **`[F7]` Benchmark Report & CSV Integration:** Every `[F7]` and session report now prints a per-mode `QueueCut` summary row (`Mode`, `Path`, `Active%`, `Input-Shift(slp)`, `Present-Queue(pxy)`), and `.csv` exports include `qc_mode,qc_active,qc_sleep_ms,qc_pxy_ms`.
- **Automatic `ConfigVersion 158 → 159` Migration:** Existing `v1.5.9.7`/`v1.5.9.8` installs with `QueueCut=Off` automatically migrate once to `QueueCut=Auto` (subsequent manual `Off` choices are respected permanently).

### 2. Improved `HUDLess` Detection (`AUTO-HUDLESS-GUARD`)
- Live 3D `HUDLessColor` detection is hardened against false-positive fallbacks during menus, pause screens, and overlays while retaining full broken/static-zero/stale/NaN `HUDLess` protection.

### 3. OptiScaler v10+ Plugin Fixes *(Still Experimental)* ([#10](https://github.com/versodv/noexcuse-fg/issues/10))
- **Fixed DLSSG Bridge Black Screen on HDR10 / BGRA8 / Depth / MV Formats (`src/dlssg_bridge.h`):** Corrected `dxgiToFfxFormat()` to match official `FfxApiSurfaceFormat` enum values (`R32_FLOAT/D32_FLOAT=28`, `R16G16_FLOAT=18`, `R10G10B10A2_UNORM=17`, `B8G8R8A8_UNORM=14`, `R8G8B8A8_SRGB=12`, `R11G11B10_FLOAT=16`) + added `HDR10` & `BGRA8` `4×` GPU regression tests.
- **Pacer-Synced `Base FPS Cap` (`0–240 FPS`) & `Manual VRR Hz` (`30–360 Hz`) in `PLUGINS → NoExcuse-FG`:** Use NoExcuse-FG's built-in VRR Cap or Base FPS Cap instead of OptiScaler's Frame Rate Limit to avoid double-limiter latency & pacing jitter.
- **Clear `Host / FlipMeter` QueueCut Lock:** When running in `DLSSG / FlipMeter` mode (where OptiScaler owns the SwapChain), the `QueueCut` selector cleanly displays `Host / FlipMeter`.

### 4. Expanded Benchmarks & Independent Community Field Reports
- Updated [docs/BENCHMARKS.md](https://github.com/versodv/noexcuse-fg/blob/main/docs/BENCHMARKS.md) with full `2×–6×` × `100%/75%/50%` matrices for *Pragmata*, *Cyberpunk 2077* (`346.7–363.6 FPS @ 6×`, `HUDLess=YES`), and *Crimson Desert* (`331.4–344.7 FPS @ 6×`, `0.08–0.10 ms` jitter, `99–100%` GPU).
- Added [docs/COMMUNITY_TESTS.md](https://github.com/versodv/noexcuse-fg/blob/main/docs/COMMUNITY_TESTS.md) documenting independent community tests on **RDNA 4 (`RX 9060 XT 16 GB`)**, **RDNA 2 (`RX 6900 XT`)**, and **Linux/Proton (`RX 7900 XTX`, Mesa RADV)**.

---

## Known Notes & Limitations

> [!WARNING]
> - **OptiScaler Plugin Integration (Still Experimental):** Although `__TAG__` fixes the DLSSG format black-screen bug and adds pacer-synced FPS limiting, OptiScaler v10+ plugin support (`optiscaler-plugin-noexcuse-fg-__TAG__.zip`) is **still experimental and not yet stabilized across all games/interfaces**. For the most reliable experience, use the standard standalone / **NoExcuse Launcher** installation.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.6.0` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (`33/33`), OptiScaler DLSSG (incl. HDR10 & BGRA8 `4x`) | **4/4 PASS** |
| Live Real-Game Matrix (`RX 7800 XT`, `1440p`) | *Pragmata* (`QueueCut` `1.39–7.57 ms` shift), *Cyberpunk 2077* (`346.7–363.6 FPS @ 6x`, `HUDLess=YES`), *Crimson Desert* (`331.4–344.7 FPS @ 6x`, `0.08–0.10 ms` jitter) | **VERIFIED** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
