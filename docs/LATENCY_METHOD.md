# Input Latency Measurement Method (`TODO` — Results Pending)

This document defines the repeatable procedure for capturing **NoExcuse-FG** input-latency measurements (`FG OFF` vs `2×–6×`, Anti-Lag 2 `OFF` vs `ON`) to populate Section 7 of [BENCHMARKS.md](BENCHMARKS.md#7-input-latency-hardware-measurement-template--anti-lag-2-on-vs-off).

> [!NOTE]
> No formal hardware input-latency numbers have been captured yet. All result cells below are intentionally left blank (`TODO`).

## 1. Supported Measurement Tools
- **Intel PresentMon (PCL / PC Latency):** Captures software/present-chain latency metrics (`Click-to-Photon` / `PCL` when supported by the game).
- **AMD Frame Latency Meter (FLM):** Measures end-to-end input-to-response latency using AMD's frame-latency capture pipeline on Radeon GPUs.
- Record the exact tool version, capture mode, and metric name alongside every run.

## 2. Scenario Matrix (12 Conditions)
Test every multiplier with **Anti-Lag 2 `OFF`** and **Anti-Lag 2 `ON`**:

| Frame Gen Mode | Anti-Lag 2 `OFF` | Anti-Lag 2 `ON` |
| :--- | :---: | :---: |
| `FG OFF` (Baseline) | Capture | Capture |
| `2×` | Capture | Capture |
| `3×` | Capture | Capture |
| `4×` | Capture | Capture |
| `5×` | Capture | Capture |
| `6×` | Capture | Capture |

## 3. Controlled Environment Requirements
- **Fixed scene & camera:** Use the same stationary scene, camera angle, and deterministic action trigger across all runs.
- **Fixed rendering settings:** Keep resolution, upscaler preset, graphics preset, and `DepthAwareMfg` / `FgGuardMfg` state identical.
- **Explicit `NeuralScale`:** Log the exact neural scale used (`100%`, `75%`, or `50%`) and do not mix scales across rows.
- **VRR cap state:** Measure uncapped (`AutoVrrCap=2`) and VRR-capped (`AutoVrrCap=1`) as separate tables; never mix them.
- **Minimal background overhead:** Disable screen recording (e.g., ReLive), third-party overlays, and unnecessary background apps.
- **Metadata to record:** GPU model, driver version, Windows build, monitor refresh rate, game build, NoExcuse-FG version, and `rdna3_mlfg.ini` settings.

## 4. Warm-Up, Repeats & Reporting
- **Warm-up:** Run each condition for at least **30 seconds** before recording.
- **Repeats:** Perform a minimum of **3 independent interleaved runs** per condition (e.g., `OFF → 2× → 3× → 4× → 5× → 6×`, repeated in reverse order on subsequent rounds) to reduce thermal/boost drift.
- **Capture length per run:**
  - PresentMon: ≥ **60 seconds** continuous capture per run.
  - AMD FLM: ≥ **50–100 triggers** per run.
- **Reported statistics:** Report **median**, **P95**, and **min–max spread across runs** (ms).

## 5. Results Template (`TODO`)

| Mode | Anti-Lag 2 | VRR Cap State | Neural Scale | Tool & Version | Runs | Median (ms) | P95 (ms) | Spread (ms) | Notes |
| :--- | :---: | :--- | :---: | :--- | :---: | :---: | :---: | :---: | :--- |
| `FG OFF` | OFF | `TODO` | N/A | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `FG OFF` | ON | `TODO` | N/A | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `2×` | OFF | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `2×` | ON | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `3×` | OFF | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `3×` | ON | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `4×` | OFF | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `4×` | ON | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `5×` | OFF | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `5×` | ON | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `6×` | OFF | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
| `6×` | ON | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` | `TODO` |
