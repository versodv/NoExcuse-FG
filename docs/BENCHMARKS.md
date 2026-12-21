# NoExcuse-FG — Benchmarks, Pacing & Latency Report (Current Core: v1.5.7.1 – v1.5.8; Includes v1.0.0 – v1.5.6 Baselines)

> [!NOTE]
> **Applies to:** NoExcuse-FG `v1.5.7.1` through `v1.5.8`. Because `v1.5.7.2–v1.5.8` do not modify the core MLFG compute pipeline or shader packs, standalone MLFG GPU timings are identical to `v1.5.7.1` (0.00 ms delta). Each table below explicitly states the version it was measured with.

This report aggregates verified real-game and synthetic measurements across AMD RDNA 3 (RX 7800 XT) and AMD RDNA 2 (RX 6800), alongside combined NoExcuse-SR + NoExcuse-FG measurements and historical baselines.

---

## 0. `v1.5.7 / v1.5.7.1` Verified Real-Game Benchmarks (`RX 7800 XT`, `2560×1440 @ 240 Hz`)

### A. *Pragmata* (`RE Engine`, `HDR10 PQ`, `Async=OFF`, `HUDLess=YES`, `74,949` presents, `0` crashes)
*Measured with: NoExcuse-FG `v1.5.7 / v1.5.7.1`.*

| Scale (`Depth=OFF`, `Guard=OFF`) | `2×` Out FPS (`MLFG`) | `3×` Out FPS (`MLFG`) | `4×` Out FPS (`MLFG`) | `5×` Out FPS (`MLFG`) | `6×` Out FPS (`MLFG`) | `6×` Jitter |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`100%` (Default / NATIVE)** | `194.3` (`1.44 ms`) | `285.8` (`1.49 ms`) | `373.8` (`1.55 ms`) | `460.1` (`1.58 ms`) | **`531.8`** (`1.64 ms`) | **`0.08 ms`** |
| **`NeuralScale=75` (RDNA 3, opt-in)** | `200.9` (`1.06 ms`) | `294.0` (`1.12 ms`) | `388.3` (`1.14 ms`) | `478.3` (`1.17 ms`) | **`564.3`** (`1.23 ms`) | **`0.10 ms`** |
| **`NeuralScale=50` (RDNA 3, opt-in)** | `207.7` (`0.82 ms`) | `305.9` (`0.88 ms`) | `400.9` (`0.92 ms`) | `492.6` (`0.94 ms`) | **`576.1`** (`0.97 ms`) | **`0.10 ms`** |

*On RDNA 3, `100%` (`NATIVE`) is the automatic default; `NeuralScale=75` and `NeuralScale=50` are opt-in `rdna3_mlfg.ini` overrides and are unrelated to RDNA 2's INT8 `BALANCED`/`FAST` profiles (`RDNA2Int8`).*
*Moving `6×` `100%` Depth/Guard A/B:* `OFF/OFF = 1.92 ms` (`517.1 FPS`) · `Depth=ON = 2.10 ms` (`+0.18 ms`, `506.6 FPS`) · `Guard=ON = 2.49 ms` (`+0.57 ms`, `490.7 FPS`) · `ON/ON = 2.78 ms` (`+0.86 ms`, `478.3 FPS`).
*Neural scale: `100%` (default), `75%` (`NeuralScale=75`, opt-in), `50%` (`NeuralScale=50`, opt-in) per row; moving `6×` Depth/Guard A/B footnote: `100%`.*

### B. *Cyberpunk 2077* (`REDengine 4`, `RT=ON`, `Async=ON`, `HUDLess=NO`, `Anti-Lag 2=0x0C`, `81,427` presents, `0` crashes)
*Measured with: NoExcuse-FG `v1.5.7 / v1.5.7.1`.*

*Both `Depth-Aware` and `FG Guard` are **opt-in** and default to **`OFF`** (`0.00 ms` overhead); `FG Guard` is an optional toggle reserved for extreme 3rd-person camera whip pans:*

| Moving `6×` (`RDNA 3, opt-in NeuralScale=50`) | Base FPS (1% Low) | Out FPS (1% Low) | Avg Jitter | **MLFG GPU** | Opt-In Cost |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`Depth=OFF, Guard=OFF`** *(Default)* | `47.4–50.4` (`40.3–45.3`) | `284.3–302.0` (`215.9`) | `0.19 ms` | **`1.95–2.31 ms`** | Baseline (`0.00 ms`) |
| **`Depth=ON, Guard=OFF`** *(Weapon clarity)* | `48.1` (`41.2`) | `288.7` (`214.5`) | **`0.17 ms`** | **`2.38 ms`** | **`+0.07 ms`** |
| **`Depth=OFF, Guard=ON`** *(Optional 3rd-person whip pan)* | `47.8` (`43.8`) | `286.5` (`212.7`) | `0.19 ms` | `3.00 ms` | `+0.69 ms` |
| **`Depth=ON, Guard=ON`** *(Optional max protection)* | `46.0` (`41.2`) | `275.9` (`190.6`) | `0.22 ms` | `3.21 ms` | `+0.90 ms` |

*213.6 s continuous Night City `6×` session (`Depth=ON`): `55.1 Base → 330.4 Out FPS` (`200.2` 1% Low, **`0.19 ms`** jitter, **`2.30 ms`** avg MLFG GPU).*
*Neural scale: table rows `50%` (`NeuralScale=50`, opt-in); `213.6 s` continuous session footnote: `unspecified` in source log.*

### C. `v1.5.6` vs `v1.5.7.1` Dynamic-Scene Synthetic Latency (`2560×1440`, `Depth=OFF`, `Guard=OFF`, 3-round interleaved median)
*Measured with: NoExcuse-FG `v1.5.6` vs `v1.5.7.1`.*

| Mode (`HUDLess=NO`) | `v1.5.6` Stable | **`v1.5.7.1`** | Delta | Notes |
| :--- | :---: | :---: | :---: | :--- |
| **2× RDNA 3 `100%`** | `1.905 ms` | **`1.839 ms`** | **`-0.066 ms`** | **Faster than `v1.5.6`** + crosshair/RT fixes |
| **4× RDNA 3 `100%`** | `2.756 ms` | **`2.810 ms`** | `+0.054 ms` | `+2.5–3.4 dB` RT/weapon clarity & crosshair fix |
| **6× RDNA 3 `100%`** | `3.477 ms` | **`3.543 ms`** | `+0.066 ms` | `+2.5–3.4 dB` RT/weapon clarity & crosshair fix |
| **4× RDNA 2 `75%`** | `2.816 ms` | **`2.772 ms`** | **`-0.044 ms`** | **Faster than `v1.5.6`** + crosshair/RT fixes |
| **4× RDNA 2 `50%`** | `2.576 ms` | **`2.729 ms`** | `+0.153 ms` | Adds 2-fetch coarse-flow ghost & crosshair cleanup |

*Applies **only** to `HUDLess=NO` dynamic scenes; on `HUDLess=YES` games (*Pragmata*, *The Witcher 3*, *Ghost of Tsushima*, *Resident Evil Requiem*) the latency delta vs `v1.5.6` is `0.00 ms`.*

### D. Combined NoExcuse-SR v2.1.0 + NoExcuse-FG v1.5.7.2 GPU Time (`RX 7800 XT`, 2× MLFG 100%, `HUDLess=YES`, 20 warm + 50 meas median)
*Measured with: NoExcuse-SR `v2.1.0` + NoExcuse-FG `v1.5.7.2` (does not include `NoExcuse-SR v2.1.2+` speedups).*

| Resolution & Preset | Configuration | SR Time | MLFG Time | Total (SR + FG) | Combined Delta |
| :--- | :--- | :---: | :---: | :---: | :---: |
| 1440p Quality + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 1.618 ms | 1.315 ms | 2.936 ms | Baseline |
| 1440p Quality + 2× MLFG | `FSR4+` + NoExcuse-FG | 1.374 ms | 1.323 ms | 2.694 ms | **−0.242 ms (−8.2%)** |
| 1440p Quality + 2× MLFG | `FSR4-` + NoExcuse-FG | 0.995 ms | 1.311 ms | 2.309 ms | **−0.627 ms (−21.3%)** |
| 4K Performance + 2× MLFG | Stock AMD SR 4.1.2 + NoExcuse-FG | 3.435 ms | 2.539 ms | 5.987 ms | Baseline |
| 4K Performance + 2× MLFG | `FSR4+` + NoExcuse-FG | 2.843 ms | 2.539 ms | 5.397 ms | **−0.590 ms (−9.9%)** |
| 4K Performance + 2× MLFG | `FSR4-` + NoExcuse-FG | 2.079 ms | 2.540 ms | 4.621 ms | **−1.366 ms (−22.8%)** |

*MLFG compute time stays unchanged across all three SR modes (0.000–0.008 ms delta), confirming zero runtime interference between NoExcuse-SR and NoExcuse-FG.*

---

## 1. Live Real-Game Verification — RDNA 3 (`RX 7800 XT`, `v1.5.6` Baseline, `1440p @ 240 Hz`)

Measured on **AMD Radeon RX 7800 XT** (`2560×1440 @ 240 Hz`, RDNA 3 `NATIVE` FP16 WMMA, `54`-pass optimized kernels + Anti-Lag 2 `0x0C + 0x04` keepalive):

### A. `v1.5.6` Multi-Game Uncapped & Auto Verification (`0` Stalls Across `117,520` Presents)
*Measured with: NoExcuse-FG `v1.5.6`.*

| Game | Configuration (`Async` / `HUDLess` / `Anti-Lag 2`) | Presents | `MFG-STALL` | `2×` Out FPS | `4×` Out FPS | `6×` Out FPS (Uncapped) | Avg Jitter (`2×–6×`) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **The Witcher 3: Wild Hunt** | `Async=ON` · `HUDLess=YES` · `AL2=ACTIVE` · `Fullscreen` · `VRR=OFF` | `34,629` | **`0`** *(was 12)* | `184.6 FPS` (`94%` GPU) | `334.9 FPS` (`234.8` 1%L) | **`446.4 FPS`** (`223.4` 1%L, `104.5` 0.1%L) | **`0.24–0.26 ms`** |
| **Cyberpunk 2077** | `Async=ON` · `HUDLess=NO` · `AL2=ACTIVE` · `Borderless` | `42,696` | **`0`** *(in-game)* | `102.5 FPS` | `152.2 FPS` (`3×`) · `233.6` (`5×`) | **`267.4 FPS`** (`49.1 s` sustained) | **`0.24–0.28 ms`** |
| **Pragmata** | `Async=OFF` · `HUDLess=YES` · `AL2=OFF` | `40,195` | **`0`** | `193.7 FPS` (`98%` GPU) | `361.5 FPS` (`0.11 ms`) | **`502.6 FPS`** (`347.1` 1%L, `94%` GPU) | **`0.11–0.19 ms`** |

- **Comparison vs `v1.5.7 / v1.5.7.1` (Section 0):** Real-game numbers between Section 0 and Section 1 are **not directly comparable** due to different scene loads and neural scale settings (for example, Section 0.B *Cyberpunk 2077* ran with opt-in `NeuralScale=50`, whereas Section 1.A ran at `100%`). For the controlled comparison, see **Section 0.C** (3-round interleaved median: `v1.5.7.1` is `-0.066 ms` faster at `2×` and `+0.054–0.066 ms` slightly slower at `4×`/`6×` on `HUDLess=NO`, with `0.00 ms` delta on `HUDLess=YES`).
*Neural scale: `100%` (RDNA 3 `NATIVE` default per Section 1 header; individual game logs do not separately list an override).*
- **New `Auto` Mode (*Pragmata*, `v1.5.6`):** Cleanly locked `2× → 3×` with zero gap/oscillation at **`234.8 FPS`** (`0.19 ms` jitter).
- **Live Scale Hot-Swap (*Cyberpunk 2077*, `v1.5.6`):** 5× live Neural Scale switches completed in **`0.0 ms`**; `AUTO-HUDLESS-GUARD` latched cleanly once with zero mid-gameplay re-probe flashes.
- **VRR-Capped Sub-Frame Precision (*Cyberpunk 2077*, `RX 7800 XT` @ 240 Hz):** **`0.03 ms`** measured sub-frame jitter in `4×` (`57.9 Base → 231.6 Out FPS`).

### B. *Resident Evil Requiem* (`1440p @ 240 Hz`, HDR10 PQ, FSR Quality `67%`, `HUDLess=YES`, `Async=OFF`)
*Measured with: NoExcuse-FG `v1.5.6`.*

| Mode (`RX 7800 XT`) | Output FPS | Base FPS | 1% Low | Avg Jitter | MLFG GPU Time |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `FG=OFF` | `121.8 FPS` | `120.8 FPS` | — | `0.98 ms` | — |
| `2×` | **`143.1 FPS`** | `71.4 FPS` | `92.9 FPS` | `0.17 ms` | `1.41 ms` |
| `3×` (`126.0 s`) | **`215.5 FPS`** | `71.9 FPS` | `170.1 FPS` | `0.14 ms` | `1.61 ms` |
| `4×` | **`264.7 FPS`** | `66.1 FPS` | `215.9 FPS` | **`0.10 ms`** | `1.89 ms` |
| `5×` (`67.7 s`) | **`336.3 FPS`** | `67.3 FPS` | `232.6 FPS` | **`0.10 ms`** | `2.04 ms` |
| `6×` (`28.1 s`) | **`381.2 FPS`** | `63.6 FPS` | `293.8 FPS` | **`0.10 ms`** | `2.29 ms` |
| `Auto` @ 240 Hz | **`217.7 FPS`** | — | — | `0.13 ms` | `1.85 ms` |

*RDNA 2 Path (`ForceRDNA2=1`, Final Boss Fight, `FAST 75%`, `0` errors):* `4×` (`184.0 s`) = **`229.2 FPS`** (`186.8` 1% Low, `0.14 ms` jitter, `2.18 ms` MLFG); `5×` = **`278.2 FPS`** (`210.4` 1% Low, `0.15 ms` jitter).
*Neural scale: `100%` (RDNA 3 `NATIVE` default) for table rows; `75%` (`FAST 75%`) for the `ForceRDNA2=1` footnote.*

---

## 2. Live Real-Game Benchmarks — RDNA 2 (`RX 6800`, `1440p @ 240 Hz`)

Measured on physical **AMD Radeon RX 6800** in *Cyberpunk 2077* (`2560×1440 @ 240 Hz`, FSR 4 Balanced `59%`, `RT=OFF`, `Async=ON`, `Anti-Lag 2=ACTIVE`, `v1.5.4–v1.5.5` baseline):

### A. 4-Profile Performance Scaling (`NATIVE` → `QUALITY` → `BALANCED` → `FAST 75%` / `FAST 50%`)
*Measured with: NoExcuse-FG `v1.5.4–v1.5.5` baseline.*

| Profile (`RDNA2Int8`) | `2×` MLFG GPU (vs `NATIVE`) | `2×` Out FPS & Jitter | `4×` MLFG GPU / Out FPS | `6×` MLFG GPU / Out FPS | `Auto` @ 240 Hz |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`NATIVE`** (`0`) | `7.14 ms` (`1.00×`) | `143.3 FPS` (`71.7` base) | `7.30 ms` | `7.55 ms` | `211.2 FPS` (`107.9` 1%L · `0.34 ms`) |
| **`QUALITY`** (`1`) | **`5.76 ms`** (`-19.7%`, `1.24×`) | `150.3 FPS` | — | — | **`219.2 FPS`** (`137.6` 1%L · `0.30 ms`) |
| **`BALANCED`** (`2`) | **`4.36 ms`** (`-38.9%`, `1.64×`) | `169.1 FPS` (`84.5` base) | **`4.98 ms`** | **`5.26 ms`** | `218.3 FPS` (`127.7` 1%L · `0.35 ms`) |
| **`FAST 75%`** (`3`) | **`3.30 ms`** (**`-53.8%`**, `2.16×`) | **`207.4 FPS`** (`0.22 ms`) | **`3.90 ms`** / **`311.2 FPS`** (`0.17 ms`) | **`4.43 ms`** / **`340.7 FPS`** | **`224.5 FPS`** (**`172.5` 1%L `+59.9%`** · **`0.16 ms`**) |
| **`FAST 50%`** (`3`) | **`2.81 ms`** (**`-60.6%`**, `2.54×`) | **`244.7 FPS`** (`0.20 ms`) | **`3.35 ms`** | **`4.15 ms`** / **`398.1 FPS`** (`241.5` 1%L) | Verified live at `99% GPU` (`2.98–3.01 ms`) |

*Neural scale: `100%` (`NATIVE`, `QUALITY`, `BALANCED`), `75%` (`FAST 75%`), `50%` (`FAST 50%`) per row.*

### B. Fixed-Scene Zero-Restart Live Hot-Swap (`RX 6800`, Stationary Camera, `94–99% GPU`)
*Measured with: NoExcuse-FG `v1.5.4–v1.5.5` baseline.*
*Cyberpunk 2077 `2560×1440`, FSR 4 Quality `67%`, `2×`, `VRR=OFF`, `110+` live hot-swaps (`97,463` presents, `0` errors, `0 MB` VRAM drift):*

| Live Profile (Zero Restart) | Base FPS (`ms`) | Out FPS (`ms`) | `MLFG` GPU (`ms`) | Net Gain vs `NATIVE` |
| :--- | :---: | :---: | :---: | :---: |
| **`NATIVE (SW-WMMA)`** | `62.9` (`15.9 ms`) | `125.8` (`8.0 ms`) | `7.73 ms` | Baseline |
| **`QUALITY (INT8 DYN)`** | `66.7` (`15.0 ms`) | `133.5` (`7.5 ms`) | `6.00 ms` | **`-22.4%` MLFG** · `+6.1%` FPS |
| **`BALANCED (INT8 HYB)`** | `69.0–69.4` (`14.0–14.5 ms`) | `138.0–138.7` (`7.2 ms`) | `5.06–5.78 ms` | **`-25%`–`-35%` MLFG** · `+9.7%` FPS |
| **`FAST (75% INT8)`** | `72.6` (`13.8 ms`) | `145.1` (`6.8 ms`) | `4.28 ms` | **`-44.6%` MLFG** · **`+15.3%` FPS** |
| **`FAST (50% INT8)`** | **`77.0`** (`13.0 ms`) | **`154.0`** (`6.5 ms`) | **`3.06–3.19 ms`** | **`-60.4%` MLFG (`2.53×`)** · **`+22.4%` FPS** |

*Neural scale: `100%` (`NATIVE`, `QUALITY`, `BALANCED`), `75%` (`FAST 75%`), `50%` (`FAST 50%`) per row.*

---

## 3. Image Quality (PSNR) & Sustained 1440p GPU Timing (`RX 7800 XT`)

### A. 4-Scene OOD OutRGB PSNR vs. RDNA 3 HW-WMMA Reference (`ood_psnr.exe`, `2560×1440`)
*Measured with: NoExcuse-FG `v1.5.6` (RDNA 2/3 shader packs unchanged through `v1.5.8`).*

| Profile | Normal SDR | OOD Night | OOD HDR 1000-nit | OOD FastMotion |
| :--- | :---: | :---: | :---: | :---: |
| **`RDNA2 NATIVE`** (`100%`, stock AMD I/O) | **`49.32 dB`** | **`49.74 dB`** | **`48.77 dB`** | `24.49 dB` |
| **`RDNA2 QUALITY`** (`100%`, `47/78` DP4A) | **`41.23 dB`** | **`39.85 dB`** | **`39.60 dB`** | **`19.80 dB`** |
| **`RDNA2 BALANCED`** (`100%`, Hybrid INT8) | **`35.28 dB`** | **`35.57 dB`** | **`36.12 dB`** | **`16.79 dB`** |
| **`RDNA2 FAST 75%`** (`75%` neural + 100% `pass190`) | `26.05 dB` | `27.32 dB` | `19.98 dB` | `8.29 dB` |
| **`RDNA2 FAST 50%`** (`50%` neural + 100% `pass190`) | `26.96 dB` | `24.83 dB` | `19.00 dB` | `9.46 dB` |

### B. Sustained Isolated `FG_ONLY` 1440p GPU Timing (`RX 7800 XT`, `54`-pass RDNA 3 vs RDNA 2 Profiles)
*Measured with: NoExcuse-FG `v1.5.6` (RDNA 2/3 shader packs unchanged through `v1.5.8`).*

| Backend / Profile | Sustained `FG_ONLY` (1440p) | Notes |
| :--- | :---: | :--- |
| **`RDNA3 NATIVE`** (`100%`, `54`-pass HW-WMMA) | **`1.36 ms`** | Down from `1.987 ms` unoptimized (`1.46×` faster) |
| **`RDNA2 NATIVE`** (`100%`, FP16 SW-WMMA) | `2.24 ms` | Exact FP16 reference (`49.32 dB` SDR) |
| **`RDNA2 QUALITY`** (`100%`, Dynamic INT8) | `2.14 ms` | `47/78` DP4A passes |
| **`RDNA2 BALANCED`** (`100%`, Hybrid INT8) | `1.93–2.06 ms` | Full `100%` neural resolution |
| **`RDNA2 FAST 75%`** (`75%` + 100% `pass190`) | **`1.41 ms`** | Matches RDNA 3 NATIVE compute time |
| **`RDNA2 FAST 50%`** (`50%` + 100% `pass190`) | **`1.14 ms`** | Maximum GPU headroom |

*Note: Measured metrics use PSNR, MAE, and `ID3D12QueryHeap` GPU timestamps. SSIM/FLIP, temporal stability, and per-tile PSNR are not yet formally measured.*

---

## 4. Synthetic DX12, OptiScaler/DLSSG & Zero-Touch Verification Suite (`v1.5.7.1` – `v1.5.8`)
*Measured with: NoExcuse-FG `v1.5.7.1` (17-case baseline), `v1.5.7.6` (`CASE 18`), `v1.5.7.9–v1.5.8` (`CASE 19` + 4th suite `test_optiscaler_dlssg.exe`).*

| Test Suite | Target Path | Result |
| :--- | :--- | :--- |
| `test_mfg_swapchain.exe` (`6×` + `ResizeBuffers` & RDNA 2 `FAST` HotSwap) | RDNA 3 & RDNA 2 (`RX 7800 XT`, **`v1.5.8`**) | **`ALL_TESTS_PASSED`** (`devRem=0x00000000`, `rc=0` on both RDNA 3 `6×` and RDNA 2 `FAST`) |
| `test_cross_engine_stress.exe` (`19` isolated edge-case suites, **`v1.5.7.9–v1.5.8`**) | RDNA 3 & RDNA 2 | **`19/19 PASS`** (`0` crashes, `0` D3D12 errors; covers HDR10/scRGB, DRS, odd/ultrawide/>4K, `1080p @ 50%` fallback, broken HUDLess `6×`, GoT `6×`, standalone direct SwapChain `CASE16`, Depth-Aware `CASE17`, Hogwarts 8×2 `HUD-FIX` `CASE18`, Direct-SC `reset=1` double-Real `CASE19`) |
| `test_optiscaler_dlssg.exe` (`36` checks, **`v1.5.8`**) | OptiScaler Plugin v3 + 14-export NVNGX DLSSG (`RX 7800 XT`) | **`36/36 PASS`** (`OPTISCALER_DLSSG_ALL_PASSED`, `devRem=0x00000000`; verifies `OptiPluginInit`, `NoExcuseFG_HasMenu` `1→0`, `2×`/`4×`/`6×` GPU readback, reset anti-leak, `640×360` render-res MV, `960×540`/`RGBA16F` copy guards, clean detach) |
| Live OptiScaler Validation (*Crimson Desert*, **`v1.5.8`**) | `OptiScaler v10.0.0-pre1` (`FGInput/FGOutput=fsrfg`, `Provider=NoExcuse-FG`) | **`PASS`** (`5×: 46.3 Base → 231.6 Out FPS`, `subDt=4.28 ms`, `mlfgGpu=2.00 ms`, `17,000+` presents, live `3×`/`5×`/`6×` switches) |
| Zero-Touch SteamStub & Adrenalin Integrity (`version.dll` & `dxgi.dll`) | Monolithic FFX (`amd_fidelityfx_dx12.dll`) | **`PASS`** (`k32GpaHook=1`, `k32Gpa=5`, `0` bytes altered in host DLL, `0` FG leaks, unload/reload rebind verified, `3/3` installer + `3/3` INI `Vice Sunset` migration cases) |

---

## 5. Historical Baseline: FSR 4.0.2 MLFG vs. FSR 3.1.6 Optical Flow (`RX 7800 XT`, `v1.0.0` Core)
*Measured with: NoExcuse-FG `v1.0.0` core.*

*Controlled synthetic AAA Direct-Queue contention benchmark (`~9.5 ms` base render pass, `±6%` variance + `+15%` spikes every 37 frames, 2 frames in flight, `1440p`, `v1.0.0` `1.89–2.01 ms` core; note that `v1.5.6` RDNA 3 core is further reduced to `~1.36 ms`):*

| Scenario (1440p) | Output FG FPS | Base FPS | 1% Low (FG FPS) | Avg Jitter (`\|dDT\|`) | P95 Jitter (`\|dDT\|`) | Stutter (`>1.5× / >2×`) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **FSR 4.0.2** Uncapped (`Async=ON`, 99% GPU) | `174.3` | `87.2` | `89.8` | `2.15 ms` | `8.02 ms` | `6 / 1` |
| **FSR 4.0.2** Uncapped (`ForceSync`, 99% GPU) | `139.2` | `69.6` | `99.5` | `2.53 ms` | `6.41 ms` | `0 / 0` |
| **FSR 4.0.2 Paced 72 (`Async=ON`, ~88% GPU)** | **`144.1`** | **`72.0`** | **`113.8`** | **`0.51 ms`** | **`3.21 ms`** | **`0 / 0`** |
| **FSR 3.1.6** Uncapped (`Async=ON`, 99% GPU) | `189.2` | `94.6` | `92.0` | `3.83 ms` | `18.06 ms` | `17 / 2` |
| **FSR 3.1.6 Paced 72 (`Async=ON`, ~85% GPU)** | **`144.0`** | **`72.0`** | **`132.4`** | **`0.06 ms`** | **`0.09 ms`** | **`0 / 0`** |

- **Key Takeaway:** Because FSR 4.0.2 runs a full neural network rather than optical flow, the early `v1.0.0` (`~2.0 ms`) build traded slightly lower uncapped FPS (`174.3` vs. `189.2`) for much higher visual quality and **`2.25×` lower P95 jitter spikes** (`8.02 ms` vs. `18.06 ms`) under 99% GPU saturation. Keeping ~10% GPU headroom (`Async=ON` + VRR/Base cap) eliminated stutters (`0 / 0`) while boosting 1% Low by `+26.7%`, and the `v1.5.7.1` RDNA 3 core has since cut MLFG GPU cost from `~2.0 ms` down to **`1.36–1.44 ms`**.

---

## 6. Multi-Resolution & HDR Stability (`RX 7800 XT`, 600-Frame Suite)
*Measured with: `TODO` (exact build version not logged in original baseline; early `v1.0.0` / `v1.5.x` suite).*

| Resolution / Mode | Stability (`DeviceRemoved`) |
| :--- | :---: |
| `1920×1080` SDR | `0x00000000` (Pass) |
| `2560×1440` SDR & HDR (`R16G16B16A16_FLOAT`) | `0x00000000` (Pass) |
| `2560×1440` Async Compute | `0x00000000` (Pass) |
| `3840×2160` 4K HDR10 | `0x00000000` (Pass) |

---

## 7. Input Latency (Hardware Measurement Template — Anti-Lag 2 ON vs. OFF)
*Measured with: `TODO` (not yet measured).*

> Real click-to-photon hardware input latency measurements (`2×–6×` with Anti-Lag 2 toggled) have **not** yet been formally captured. Rows below are intentionally left blank (`TODO`) until measured with hardware instrumentation (e.g., PresentMon PCL / AMD FLM / LDAT). See [docs/LATENCY_METHOD.md](LATENCY_METHOD.md) for the measurement procedure.

| Mode | Anti-Lag 2 | Measurement Method | Tool | Result (ms) |
| :--- | :---: | :--- | :--- | :---: |
| `FG OFF` (Baseline) | OFF / ON | `TODO` | `TODO` | `TODO` |
| `2×` | OFF / ON | `TODO` | `TODO` | `TODO` |
| `3×` | OFF / ON | `TODO` | `TODO` | `TODO` |
| `4×` | OFF / ON | `TODO` | `TODO` | `TODO` |
| `5×` | OFF / ON | `TODO` | `TODO` | `TODO` |
| `6×` | OFF / ON | `TODO` | `TODO` | `TODO` |
