# NoExcuse-FG - Benchmarks, Pacing & Latency Report (Current: v1.8.0; Includes v1.0.0 - v1.7.0 Baselines)

> [!NOTE]
> **Applies to:** NoExcuse-FG through `v1.8.0`. Core MLFG shader packs remain identical to `v1.5.7.1` (`0.00 ms` compute delta); Section `00A` records verified **`v1.8.0` Universal SM 6.0 FSR 3.1 MFG fallback (`GpuPath::FSR31_MFG`)** and regression verification metrics (`58/58` Cross-Engine Stress PASS), Section `00` covers **`v1.7.0+` Fractional Adaptive FG (`1.0×-6.0×`)** real-game benchmarks, and Sections `0A-0C` cover `NoExcuse-QC (QueueCut)` render-queue latency reduction and full `2×-6×` × `NeuralScale` matrices. Each table explicitly states the build/settings it was measured with.

This report aggregates verified real-game and synthetic measurements across AMD RDNA 3 (RX 7800 XT) and AMD RDNA 2 (RX 6800), alongside combined NoExcuse-SR + NoExcuse-FG measurements and historical baselines. For independent community field reports across additional GPUs and platforms (RDNA 4 `RX 9060 XT`, RDNA 2 `RX 6900 XT` / `RX 6800`, RDNA 3 `RX 7900 XTX` on Windows & Linux/Proton, Radeon `780M` iGPU), see [docs/COMMUNITY_TESTS.md](COMMUNITY_TESTS.md).

---

## 00A. `v1.8.0` Universal SM 6.0 FSR 3.1 MFG Fallback & Synthetic Verification (`RX 7800 XT`, `2560×1440`)

*Measured with: NoExcuse-FG `v1.8.0` (`DXC 1.8.2502.8`, `verify_release.ps1` `overallPass: true`, `58/58` Cross-Engine Stress PASS, `OPTISCALER_DLSSG_ALL_PASSED`).*

| Benchmark Suite | Backend / Mode | Quality (PSNR / SSIM) | GPU Time / Status |
| :--- | :--- | :---: | :---: |
| **Procedural 1440p 3D (`bench_proc3d`)** | `FSR31_MFG` (`MLFG_FORCE_FSR31_MFG=1`, `3×`) | `34.67 dB` / `0.9544` | `1.67 ms` (`devRem=0`) |
| **Procedural 1440p 3D (`bench_proc3d`)** | `FSR31_MFG` (`MLFG_FORCE_FSR31_MFG=1`, `4×`) | `35.03 dB` / `0.9594` | `2.17 ms` (`devRem=0`) |
| **Procedural 1440p 3D (`bench_proc3d`)** | `FSR31_MFG` (`MLFG_FORCE_FSR31_MFG=1`, `6×`) | `35.48 dB` / `0.9638` | `2.19 ms` (`devRem=0`) |
| **Procedural 1440p 3D (`bench_proc3d`)** | `RDNA3_FP16` (`4×` MLFG regression) | `33.93 dB` / `0.9480` | PASS (`devRem=0`) |
| **Procedural 1440p 3D (`bench_proc3d`)** | `RDNA2_SWM FAST` (`2×` MLFG regression) | `33.24 dB` / `0.9395` | PASS (`devRem=0`) |
| **MPI Sintel Ground-Truth (`bench_sintel`)** | `RDNA2_SWM FAST` (`alley_2`) | `33.32 dB` / `0.9533` | PASS (`devRem=0`) |

---

## 00. `v1.7.0` Fractional Adaptive FG (`1.0×–6.0×`) Real-Game Benchmarks (`RX 7800 XT`, `2560×1440 @ 240 Hz`)

*Measured with: NoExcuse-FG `v1.7.0` (`Auto` mode with `DfgAdaptive=1` fractional scaling and Deferred Burst Pacer; `43/43` Cross-Engine Stress PASS).*

| Game | Pipeline Profile | Adaptive Range (`Auto`) | Base Avg / 1% Low | Out Avg / 1% Low | Jitter | MLFG GPU | Notes |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **Cyberpunk 2077** *(FSR 3.1 FG → MLFG 4.0.2)* | `Async=ON`, `HUDLess=YES`, `AL2=ACTIVE`, `RT=ON`, `NoExcuse-SR` | `1.88×–4.68×` | `59.9 / 44.8` *(F7: `60.2 / 50.2`)* | **`223.5 / 138.2`** *(F7: **`229.8 / 189.7`**)* | **`0.13–0.18 ms`** | `2.30–2.35 ms` | `64,946` presents, `0` pacer stalls, live `144↔240 Hz` verified |
| **Pragmata** | `Async=OFF`, `HUDLess=YES`, `AL2=OFF`, `QueueCut=Auto/Cons` | `2.31×–3.39×` | `89.7 / 67.0` | **`230.1 / 145.3`** | `0.40 ms` | `1.77 ms` | `51,948` presents, **`0` stalls**, `QueueCut slp=2.13 ms`, fixed `3×` `272.0 FPS / 0.14 ms` |
| **Crimson Desert** | `Async=OFF`, `HUDLess=YES`, `AL2=ACTIVE` | `4.35×–5.22×` | `49.3 / 33.4` | **`222.3 / 124.9`** *(live `227.6–234.6`)* | `0.41 ms` | `2.24 ms` | `r2g=4.3 ms / g2r=4.3 ms`, `0` in-game ADAPT stalls, `QueueCut -> NativeAL2` |

---

## 0A. `NoExcuse-QC (QueueCut)` & Live `NeuralScale` Static-Scene Benchmarks (*Pragmata*, `RX 7800 XT`, `1440p @ 240 Hz`)

*Measured with: NoExcuse-FG `v1.6.0` (`QueueCut` tuned build, `F7` manual benchmark reports + CSV). **System:** AMD Radeon RX 7800 XT (`RDNA 3 NATIVE [FP16]`, Adrenalin `26.12.1`) · Ryzen 7 7800X3D · 32 GB RAM · Windows 11 (26300). **Render:** `1712×960 → 2560×1440` (`Quality 1.50× / 67%`), `VRR Cap=OFF`, `Async=OFF`, `HUDLess=YES`, `Anti-Lag 2=OFF` (no native AL2 in game), `Depth=ON`, `Guard=OFF`, `AntiGhost=OFF`.*

> [!NOTE]
> `Input-Shift (slp)` and `Present-Queue (pxy)` measure software render-queue wait reduction directly inside the DX12 Present loop (not hardware click-to-photon instrumentation; see Section 7 for the hardware latency template).

### A. `2X–6X` Full Matrix — `QueueCut` Modes (`Off` vs `Conservative` vs `Auto` vs `Aggressive`, `NeuralScale=100%`)

| Mode | QueueCut | Base Avg / 1% Low | Out Avg / 1% Low | Out P99 | Jitter | MLFG GPU | GPU% | CPU→Present (`CPU ms`) | Input-Shift (`slp`) | Present-Queue (`pxy`) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **MLFG 2X** | Off | `94.4 / 87.6` | `189.9 / 163.7` | `6.11 ms` | `0.19 ms` | `1.48 ms` | `98%` | `10.5 ms` | `0.00 ms` | `2.98 ms` |
| **MLFG 2X** | Conservative | `95.0 / 90.1` | `190.0 / 162.7` | `6.15 ms` | `0.17 ms` | `1.46 ms` | `98%` | `9.1 ms` | **`1.39 ms`** | `2.73 ms` |
| **MLFG 2X** | Auto | `96.3 / 90.4` | `192.7 / 162.9` | `6.14 ms` | `0.19 ms` | `1.44 ms` | `98%` | **`6.7 ms`** | **`3.65 ms`** | **`2.48 ms`** |
| **MLFG 2X** | Aggressive | `93.7 / 78.5` | `187.4 / 157.7` | `6.34 ms` | `0.24 ms` | `1.46 ms` | `97%` | **`4.4 ms`** | **`6.25 ms`** | **`1.79 ms`** |
| **MLFG 3X** | Off | `89.2 / 82.9` | `267.4 / 216.4` | `4.62 ms` | `0.21 ms` | `1.66 ms` | `97%` | `11.2 ms` | `0.00 ms` | `3.38 ms` |
| **MLFG 3X** | Conservative | `89.4 / 82.4` | `266.7 / 195.7` | `5.11 ms` | `0.25 ms` | `1.63 ms` | `97%` | `8.9 ms` | **`2.24 ms`** | `3.24 ms` |
| **MLFG 3X** | Auto | `90.1 / 60.4` | `269.1 / 187.4` | `5.34 ms` | `0.25 ms` | `1.61 ms` | `97%` | **`6.6 ms`** | **`4.43 ms`** | **`2.94 ms`** |
| **MLFG 3X** | Aggressive | `89.1 / 78.9` | `266.5 / 216.1` | `4.63 ms` | `0.22 ms` | `1.61 ms` | `97%` | **`4.4 ms`** | **`6.77 ms`** | **`1.77 ms`** |
| **MLFG 4X** | Off | `87.2 / 81.8` | `349.1 / 264.5` | `3.78 ms` | `0.15 ms` | `1.77 ms` | `97%` | `11.4 ms` | `0.00 ms` | `3.69 ms` |
| **MLFG 4X** | Conservative | `87.0 / 81.4` | `347.3 / 264.1` | `3.79 ms` | `0.17 ms` | `1.75 ms` | `97%` | `8.4 ms` | **`3.09 ms`** | `3.15 ms` |
| **MLFG 4X** | Auto | `87.3 / 76.8` | `347.8 / 255.2` | `3.92 ms` | `0.20 ms` | `1.74 ms` | `97%` | **`6.8 ms`** | **`4.59 ms`** | **`3.09 ms`** |
| **MLFG 4X** | Aggressive | `86.2 / 76.8` | `343.2 / 264.4` | `3.78 ms` | `0.19 ms` | `1.77 ms` | `96%` | **`4.6 ms`** | **`6.94 ms`** | **`1.91 ms`** |
| **MLFG 5X** | Off | `84.8 / 79.4` | `424.8 / 314.2` | `3.18 ms` | `0.14 ms` | `1.79 ms` | `96%` | `11.8 ms` | `0.00 ms` | `4.13 ms` |
| **MLFG 5X** | Conservative | `84.4 / 60.0` | `419.7 / 290.8` | `3.44 ms` | `0.18 ms` | `1.79 ms` | `96%` | `8.5 ms` | **`3.33 ms`** | `3.82 ms` |
| **MLFG 5X** | Auto | `85.3 / 78.4` | `424.9 / 308.9` | `3.24 ms` | `0.16 ms` | `1.77 ms` | `97%` | **`6.9 ms`** | **`4.79 ms`** | **`3.04 ms`** |
| **MLFG 5X** | Aggressive | `84.5 / 74.4` | `421.2 / 316.3` | `3.16 ms` | `0.16 ms` | `1.75 ms` | `96%` | **`4.5 ms`** | **`7.30 ms`** | **`1.82 ms`** |
| **MLFG 6X** | Off *(10.8 s)* | `82.2 / 72.1` | `492.2 / 371.6` | `2.69 ms` | `0.13 ms` | `1.92 ms` | `96%` | `12.1 ms` | `0.00 ms` | `5.44 ms` |
| **MLFG 6X** | Conservative | `82.0 / 63.6` | `489.1 / 351.7` | `2.84 ms` | `0.17 ms` | `1.90 ms` | `96%` | `8.9 ms` | **`3.30 ms`** | `4.31 ms` |
| **MLFG 6X** | Auto *(clean run)* | `87.1 / 70.4` | `519.6 / 348.4` | `2.87 ms` | `0.15 ms` | `1.87 ms` | `96%` | **`6.9 ms`** | **`4.60 ms`** | **`3.51 ms`** |
| **MLFG 6X** | Auto *(same-scene)* | `82.0 / 54.4` | `488.7 / 307.8` | `3.25 ms` | `0.19 ms` | `1.85 ms` | `96%` | **`7.3 ms`** | **`4.88 ms`** | **`3.43 ms`** |
| **MLFG 6X** | Aggressive | `81.3 / 51.7` | `486.2 / 312.1` | `3.20 ms` | `0.19 ms` | `1.84 ms` | `95%` | **`4.7 ms`** | **`7.57 ms`** | **`1.94 ms`** |

- **Key Takeaway:** Across `2×–6×`, `QueueCut` forms a clean three-tier staircase while maintaining **`95–98%` GPU utilization** and **~98–100% of baseline FPS**:
  - **`Conservative`:** `1.39–3.33 ms` input-shift with maximum `1% Low` retention (`6×` Out `1% Low: 351.7 FPS`).
  - **`Auto` (Default):** `3.65–4.88 ms` input-shift with balanced `1% Low` (`6×` up to `70.4` Base / `348.4` Out `1% Low`, `0.15 ms` jitter).
  - **`Aggressive`:** `6.25–7.57 ms` input-shift, clamping `Present-Queue (pxy)` to **`1.77–1.94 ms`** across every multiplier (`CPU→Present` cut from `10.5–12.1 ms` down to **`4.4–4.7 ms`**).

### B. Live `NeuralScale` (`100% → 75% → 50%`) FPS & Latency Transitions (`3X–6X`, Single-Session Hot-Swaps)

#### 1. `QueueCut=Off` (`2X–6X` Scaling Baseline)

| Mode | `100%` Out FPS (Base) / `MLFG` | `75%` Out FPS (Base) / `MLFG` | `50%` Out FPS (Base) / `MLFG` | `MLFG GPU` Savings (`100% → 50%`) |
| :--- | :---: | :---: | :---: | :---: |
| **MLFG 2X** | `189.9` (`94.4`) / `1.48 ms` | `196.6` (`98.1`) / `1.09 ms` | `201.9` (`100.6`) / `0.85 ms` | **`-42.6%`** (`-0.63 ms`) |
| **MLFG 3X** | `267.4` (`89.2`) / `1.66 ms` | `278.7` (`92.9`) / `1.29 ms` | `283.2` (`94.3`) / `1.03 ms` | **`-38.0%`** (`-0.63 ms`) |
| **MLFG 4X** | `349.1` (`87.2`) / `1.77 ms` | `359.0` (`89.7`) / `1.37 ms` | `365.5` (`91.2`) / `1.11 ms` | **`-37.3%`** (`-0.66 ms`) |
| **MLFG 5X** | `424.8` (`84.8`) / `1.79 ms` | `433.7` (`86.9`) / `1.41 ms` | `439.6` (`88.1`) / `1.18 ms` | **`-34.1%`** (`-0.61 ms`) |
| **MLFG 6X** | `492.2` (`82.2`) / `1.92 ms` | `506.8` (`84.9`) / `1.52 ms` | `491.6` (`82.2`) / `1.28 ms` | **`-33.3%`** (`-0.64 ms`) |

#### 2. Live `100% → 75% → 50%` Hot-Swap Transitions (`QueueCut=Auto` & `Aggressive`)

| Mode & Scale | QueueCut | Base Avg / 1% Low | Out Avg / 1% Low | Out P99 | Jitter | MLFG GPU | GPU% | Input-Shift (`slp`) | Present-Queue (`pxy`) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **3X `100%`** | Auto | `89.8 / 82.2` | `269.5 / 213.7` | `4.68 ms` | `0.21 ms` | `1.62 ms` | `97%` | `4.72 ms` | `2.81 ms` |
| **3X `75%`** | Auto | `92.2 / 80.5` | `276.3 / 216.3` | `4.62 ms` | `0.25 ms` | `1.24 ms` | `97%` | `2.82 ms` | `2.84 ms` |
| **3X `50%`** | Auto | `94.4 / 86.3` | `283.1 / 216.2` | `4.63 ms` | `0.23 ms` | `1.02 ms` | `96%` | `1.21 ms` | `2.51 ms` |
| **4X `100%`** | Auto | `87.3 / 81.1` | `349.0 / 272.3` | `3.67 ms` | `0.18 ms` | `1.77 ms` | `97%` | `5.03 ms` | `2.95 ms` |
| **4X `75%`** | Auto | `89.9 / 77.7` | `359.1 / 270.0` | `3.70 ms` | `0.17 ms` | `1.38 ms` | `97%` | `2.78 ms` | `2.56 ms` |
| **4X `50%`** | Auto | `91.2 / 81.6` | `364.4 / 273.9` | `3.65 ms` | `0.18 ms` | `1.08 ms` | `96%` | `2.00 ms` | `2.87 ms` |
| **5X `100%`** | Auto | `84.7 / 71.1` | `422.0 / 320.0` | `3.13 ms` | `0.18 ms` | `1.77 ms` | `97%` | `5.14 ms` | `3.19 ms` |
| **5X `75%`** | Auto | `87.5 / 73.6` | `436.6 / 307.3` | `3.25 ms` | `0.17 ms` | `1.37 ms` | `96%` | `4.41 ms` | `2.78 ms` |
| **5X `50%`** | Auto | `88.9 / 79.9` | `442.9 / 298.3` | `3.35 ms` | `0.18 ms` | `1.11 ms` | `96%` | `0.94 ms`* | `2.69 ms` |
| **6X `100%`** | Auto | `81.9 / 54.6` | `488.9 / 287.9` | `3.47 ms` | `0.21 ms` | `1.86 ms` | `95%` | `5.09 ms` | `3.54 ms` |
| **6X `75%`** | Auto | `84.4 / 55.7` | `504.5 / 324.3` | `3.08 ms` | `0.17 ms` | `1.48 ms` | `95%` | `4.99 ms` | `3.20 ms` |
| **6X `50%`** | Auto | `84.9 / 55.9` | `507.7 / 356.5` | `2.81 ms` | `0.19 ms` | `1.19 ms` | `95%` | `3.66 ms` | `3.70 ms` |
| **5X `100%`** | Aggressive | `84.6 / 72.7` | `422.9 / 305.9` | `3.27 ms` | `0.16 ms` | `1.75 ms` | `96%` | **`7.32 ms`** | **`1.80 ms`** |
| **5X `75%`** | Aggressive | `85.9 / 63.7` | `428.7 / 268.3` | `3.73 ms` | `0.21 ms` | `1.39 ms` | `95%` | **`7.05 ms`** | **`1.87 ms`** |
| **5X `50%`** | Aggressive | `88.0 / 59.6` | `438.1 / 264.3` | `3.78 ms` | `0.20 ms` | `1.14 ms` | `96%` | **`6.63 ms`** | **`1.84 ms`** |
| **6X `100%`** | Aggressive | `82.1 / 70.1` | `491.9 / 342.2` | `2.92 ms` | `0.14 ms` | `1.83 ms` | `95%` | **`7.63 ms`** | **`1.84 ms`** |
| **6X `75%`** | Aggressive | `83.6 / 49.1` | `497.6 / 318.0` | `3.14 ms` | `0.20 ms` | `1.46 ms` | `95%` | **`7.17 ms`** | **`1.95 ms`** |
| **6X `50%`** | Aggressive | `84.8 / 52.7` | `504.6 / 305.0` | `3.28 ms` | `0.20 ms` | `1.17 ms` | `94%` | **`7.05 ms`** | **`1.92 ms`** |

*\*Short `~3 s` hot-swap window immediately following a live scale transition includes `Auto` warmup/re-settling.*

---

## 0B. *Cyberpunk 2077* — Auto FSR 3.1 → MLFG 4.0.2 (`HUDLess=YES`) + Native Anti-Lag 2 Zero-Conflict (`RX 7800 XT`, `1440p @ 240 Hz`)

*Measured with: NoExcuse-FG `v1.6.0` (`UpgradeFsr31=1`, in-game **FSR 3.1 FG** auto-upgraded to FSR 4.0.2 MLFG + `2×–6×` MFG with real `HUDLess=YES`). **System:** AMD Radeon RX 7800 XT (`Adrenalin 26.12.1`) · Ryzen 7 7800X3D · 32 GB RAM · Windows 11 (26300). **Render:** `1506×847 → 2560×1440` (`FSR 4 Balanced 59%`), `RT=ON`, `Tex=High`, `Shadows=High`, `VolFog=Ultra`, `Async=ON`, `HUDLess=YES`, `Anti-Lag 2=ACTIVE(0x0C)`, `VRR Cap=OFF`.*

> [!NOTE]
> **Zero-Conflict Verification:** Across every single Cyberpunk 2077 run below, `NoExcuse-QC (QueueCut)` automatically detected Native AMD Anti-Lag 2 and stayed strictly locked off (`Path=NativeAL2 | Active=0% | Input-Shift(slp)=0.00ms`).

### A. Full `2X–6X` × `NeuralScale` (`100%` / `75%` / `50%`) Static-Scene Matrix (`Depth=ON`, `Guard=OFF`)

| Mode & Scale | Base Avg / 1% Low | Out Avg / 1% Low | Out P99 | Jitter | MLFG GPU | GPU% | VRAM MB | QueueCut State |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **2X `100%`** | `66.6 / 59.1` | `133.2 / 123.3` | `8.11 ms` | `0.27 ms` | `2.01 ms` | `92%` | `8937` | `NativeAL2 (0%)` |
| **2X `75%`** | `68.0 / 61.6` | `136.3 / 120.0` | `8.33 ms` | `0.25 ms` | `1.60 ms` | `93%` | `8872` | `NativeAL2 (0%)` |
| **2X `50%`** | `68.9 / 62.8` | `137.9 / 109.5` | `9.13 ms` | `0.31 ms` | **`1.30 ms`** | `93%` | `8872` | `NativeAL2 (0%)` |
| **3X `100%`** | `64.8 / 59.0` | `193.9 / 162.1` | `6.17 ms` | `0.25 ms` | `2.08 ms` | `93%` | `8936` | `NativeAL2 (0%)` |
| **3X `75%`** | `64.0 / 57.6` | `192.4 / 170.7` | `5.86 ms` | `0.23 ms` | `1.70 ms` | `93%` | `8872` | `NativeAL2 (0%)` |
| **3X `50%`** | `67.3 / 60.4` | `201.4 / 173.6` | `5.76 ms` | `0.21 ms` | **`1.44 ms`** | `94%` | `8872` | `NativeAL2 (0%)` |
| **4X `100%`** | `63.2 / 56.3` | `251.3 / 193.2` | `5.18 ms` | `0.25 ms` | `2.10 ms` | `93%` | `8936` | `NativeAL2 (0%)` |
| **4X `75%`** | `61.4 / 53.7` | `245.6 / 174.0` | `5.75 ms` | `0.29 ms` | `1.68 ms` | `91%` | `8872` | `NativeAL2 (0%)` |
| **4X `50%`** | `65.8 / 58.4` | `263.0 / 217.0` | `4.61 ms` | **`0.18 ms`** | **`1.46 ms`** | `93%` | `8872` | `NativeAL2 (0%)` |
| **5X `100%`** | `60.5 / 51.5` | `300.3 / 164.7` | `6.07 ms` | `0.31 ms` | `2.16 ms` | `91%` | `8872` | `NativeAL2 (0%)` |
| **5X `75%`** | `59.9 / 53.0` | `300.9 / 246.1` | `4.06 ms` | `0.21 ms` | `1.69 ms` | `91%` | `8872` | `NativeAL2 (0%)` |
| **5X `50%`** | `63.5 / 55.8` | `316.8 / 234.4` | `4.27 ms` | `0.23 ms` | **`1.50 ms`** | `92%` | `8872` | `NativeAL2 (0%)` |
| **6X `100%`** | `58.0 / 38.7` | `346.7 / 242.3` | `4.13 ms` | `0.25 ms` | `2.15 ms` | `90%` | `8872` | `NativeAL2 (0%)` |
| **6X `75%`** | `59.2 / 51.3` | `355.0 / 221.3` | `4.52 ms` | `0.27 ms` | `1.85 ms` | `90%` | `8872` | `NativeAL2 (0%)` |
| **6X `50%`** | `61.0 / 43.8` | **`363.6 / 235.8`** | `4.24 ms` | `0.27 ms` | **`1.46 ms`** | `91%` | `8872` | `NativeAL2 (0%)` |

*Sustained `22.6 s` `MLFG 4X` (`Scale=50%`, `Depth=ON`, `Guard=OFF`): **`63.4 Base → 253.6 Out FPS`** (`207.3` Out 1% Low, `0.25 ms` jitter, **`1.39 ms`** MLFG GPU, `91%` GPU, `QueueCut=NativeAL2 (0%)`).*

### B. `2X–6X` Static-Scene with Both Artifact Guards Enabled (`Depth=ON`, `Guard=ON`, `NeuralScale=100%`)

| Mode (`Depth=ON, Guard=ON`) | Base Avg / 1% Low | Out Avg / 1% Low | Out P99 | Jitter | MLFG GPU | GPU% | VRAM MB | QueueCut State |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **MLFG 2X** | `64.4 / 58.5` | `129.1 / 120.3` | `8.31 ms` | `0.19 ms` | `2.07 ms` | `94%` | `8793` | `NativeAL2 (0%)` |
| **MLFG 3X** | `61.0 / 56.1` | `183.4 / 163.3` | `6.12 ms` | `0.24 ms` | `2.21 ms` | `93%` | `8792` | `NativeAL2 (0%)` |
| **MLFG 4X** | `60.1 / 50.9` | `239.5 / 202.0` | `4.95 ms` | `0.23 ms` | `2.24 ms` | `92%` | `8792` | `NativeAL2 (0%)` |
| **MLFG 5X** | `60.9 / 54.8` | `304.8 / 246.6` | `4.06 ms` | **`0.17 ms`** | `2.36 ms` | `93%` | `8768` | `NativeAL2 (0%)` |
| **MLFG 6X** | `60.4 / 54.8` | **`362.3 / 255.3`** | `3.92 ms` | `0.22 ms` | `2.36 ms` | `92%` | `8768` | `NativeAL2 (0%)` |

*Comparing `Guard=OFF` vs `Guard=ON` at `100%` (`HUDLess=YES`, `Depth=ON`): Halo Guard adds only **`+0.06–0.21 ms`** (`2.01→2.07 ms` at `2×`, `2.15→2.36 ms` at `6×`) with zero HUD ghosting.*

---

## 0C. *Crimson Desert* — `2X–6X` × `NeuralScale` (`100%` / `75%` / `50%`) + Native Anti-Lag 2 (`RX 7800 XT`, `1440p @ 240 Hz`)

*Measured with: NoExcuse-FG `v1.6.0` (`F7` manual benchmark). **System:** AMD Radeon RX 7800 XT (`Adrenalin 26.12.1`) · Ryzen 7 7800X3D · 32 GB RAM · Windows 11 (26300). **Render:** `1704×960 → 2560×1440` (`Quality 1.50× / 67%`), `Async=OFF`, `HUDLess=YES`, `Anti-Lag 2=ACTIVE(0x0C)`, `Depth=ON`, `Guard=OFF`, `AntiGhost=OFF`, `VRR Cap=OFF`.*

| Mode & Scale | Base Avg / 1% Low | Out Avg / 1% Low / 0.1% | Out P99 | Jitter | MLFG GPU | GPU% | VRAM MB | QueueCut State |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **2X `100%`** | `59.1 / 55.4` | `118.4 / 108.7 / 88.8` | `9.20 ms` | `0.27 ms` | `1.76 ms` | `100%` | `7007` | `NativeAL2 (0%)` |
| **2X `75%`** | `60.4 / 55.8` | `120.8 / 112.8 / 90.8` | `8.86 ms` | `0.24 ms` | `1.32 ms` | `100%` | `7007` | `NativeAL2 (0%)` |
| **2X `50%`** | `61.5 / 56.8` | `123.3 / 114.5 / 109.4` | `8.73 ms` | `0.20 ms` | **`1.01 ms`** | `100%` | `7011` | `NativeAL2 (0%)` |
| **3X `100%`** | `57.7 / 53.3` | `173.3 / 154.6 / 141.1` | `6.47 ms` | `0.16 ms` | `1.89 ms` | `100%` | `7007` | `NativeAL2 (0%)` |
| **3X `75%`** | `58.9 / 54.9` | `176.2 / 157.4 / 111.3` | `6.35 ms` | `0.17 ms` | `1.43 ms` | `100%` | `7007` | `NativeAL2 (0%)` |
| **3X `50%`** | `59.8 / 54.9` | `179.8 / 161.5 / 146.8` | `6.19 ms` | `0.15 ms` | **`1.19 ms`** | `100%` | `7012` | `NativeAL2 (0%)` |
| **4X `100%`** | `56.8 / 52.3` | `227.3 / 205.8 / 176.3` | `4.86 ms` | **`0.10 ms`** | `1.98 ms` | `99%` | `7007` | `NativeAL2 (0%)` |
| **4X `75%`** | `58.3 / 53.9` | `232.9 / 210.6 / 165.9` | `4.75 ms` | **`0.10 ms`** | `1.49 ms` | `99%` | `7008` | `NativeAL2 (0%)` |
| **4X `50%`** | `59.3 / 55.2` | **`237.6 / 219.1 / 184.1`** | `4.56 ms` | **`0.10 ms`** | **`1.27 ms`** | `99%` | `7011` | `NativeAL2 (0%)` |
| **5X `100%`** | `56.2 / 52.6` | `281.2 / 252.8 / 232.6` | `3.96 ms` | **`0.09 ms`** | `2.07 ms` | `99%` | `7007` | `NativeAL2 (0%)` |
| **5X `75%`** | `57.5 / 52.8` | `287.1 / 248.4 / 196.4` | `4.03 ms` | **`0.10 ms`** | `1.55 ms` | `99%` | `7008` | `NativeAL2 (0%)` |
| **5X `50%`** | `58.3 / 54.5` | **`291.6 / 266.3 / 248.5`** | `3.76 ms` | **`0.08 ms`** | **`1.33 ms`** | `99%` | `7011` | `NativeAL2 (0%)` |
| **6X `100%`** | `55.2 / 51.3` | `331.4 / 295.6 / 205.9` | `3.38 ms` | **`0.10 ms`** | `2.14 ms` | `99%` | `7007` | `NativeAL2 (0%)` |
| **6X `75%`** | `56.6 / 53.3` | `339.3 / 291.1 / 187.5` | `3.44 ms` | `0.11 ms` | `1.68 ms` | `99%` | `7006` | `NativeAL2 (0%)` |
| **6X `50%`** | `57.4 / 53.3` | **`344.7 / 292.4 / 188.2`** | `3.42 ms` | `0.12 ms` | **`1.43 ms`** | `99%` | `7011` | `NativeAL2 (0%)` |

*Sustained `99–100%` GPU utilization across all 15 configurations (`0.08–0.12 ms` jitter at `4×–6×`), with `QueueCut` cleanly yielding to Native Anti-Lag 2 (`Active=0%`, `slp=0.00 ms`).*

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

## 4. Synthetic DX12, OptiScaler/DLSSG & Zero-Touch Verification Suite (`v1.5.7.1` – `v1.6.0`)
*Measured with: NoExcuse-FG `v1.5.7.1` (17-case baseline), `v1.5.7.6` (`CASE 18`), `v1.5.7.9–v1.5.8` (`CASE 19` + 4th suite `test_optiscaler_dlssg.exe`), `v1.5.9.6–v1.6.0` (`CASE 20–33`: static-zero HUDLess guard, `pass190_nohud_post`, `NoExcuse-QC` AL2 yield/Pxy/Fence regressions).*

| Test Suite | Target Path | Result |
| :--- | :--- | :--- |
| `test_mfg_swapchain.exe` (`6×` + `ResizeBuffers` & RDNA 2 `FAST` HotSwap) | RDNA 3 & RDNA 2 (`RX 7800 XT`, **`v1.6.0`**) | **`ALL_TESTS_PASSED`** (`devRem=0x00000000`, `rc=0` on both RDNA 3 `6×` and RDNA 2 `FAST`) |
| `test_cross_engine_stress.exe` (`33` isolated edge-case suites, **`v1.6.0`**) | RDNA 3 & RDNA 2 | **`33/33 PASS`** (`0` crashes, `0` D3D12 errors; covers HDR10/scRGB, DRS, odd/ultrawide/>4K, `1080p @ 50%` fallback, broken/static-zero HUDLess `4×`/`6×`, GoT `6×`, standalone direct SwapChain `CASE16`, Depth-Aware `CASE17`, Hogwarts 8×2 `HUD-FIX` `CASE18`, Direct-SC `reset=1` double-Real `CASE19`, `pass190_nohud_post` & `NoExcuse-QC` `CASE29–33`) |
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
