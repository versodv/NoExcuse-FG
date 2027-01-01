# NoExcuse-FG — Independent Community Field Reports & Hardware Verification

This page tracks **independent real-world tests** reported by community members on hardware, operating systems, and games outside the maintainer's primary test rig (`RX 7800 XT`, Windows 11).

Every entry links directly to its public GitHub issue and preserves the reporter's exact figures and notes without extrapolation.

---

## Summary Matrix

| Issue | Reporter | GPU (Arch) | OS / Driver / Stack | Game & Settings | Version Verified | Status | Key Verified Result |
| :---: | :--- | :--- | :--- | :--- | :---: | :---: | :--- |
| [#1](https://github.com/versodv/noexcuse-fg/issues/1) | `@namt3llum` | **RX 7900 XTX** *(RDNA 3)* | **Linux (CachyOS)** · Kernel `7.3.10` · Mesa `26.3.2` RADV · `proton-cachyos 11.0` (`vkd3d-proton`) · Wine `11.23` | *CONTROL Resonant* (`4K` out / `1440p` render, HDR10, `Auto MFG`, `120 Hz VRR`) | `v1.5.9.2` | **Verified** | Stock Wine `11.23` + DXC `1.8.2502` builds & loads all 4 shader packs (`RAW`); `101.7–103.7 FPS` (`2.00–3.93 ms` MLFG) |
| [#2](https://github.com/versodv/noexcuse-fg/issues/2) | `@amine1859` | **RX 9060 XT 16 GB** *(RDNA 4)* | Windows 11 · Adrenalin `26.12.1` WHQL | *Death Stranding 2: On the Beach* (`RDNA4 NATIVE [FP8]`, `6×`) | `v1.5.9.4` | **Verified** | **`47 → 283 FPS (6×)`**, `~2.54 ms` FG processing, `DeviceRemoved=0x0` |
| [#8](https://github.com/versodv/noexcuse-fg/issues/8) | `@glitch20333-svg` | **RX 6900 XT** *(RDNA 2)* | Windows · Adrenalin `26.12.1` · **OptiScaler Plugin** | *Ratchet & Clank: Rift Apart* (`3×–6×`, `Async=ON`, SDR) | `v1.5.9.6-preview.6` | **Verified** | `3×–6×` disocclusion & Async Depth desync resolved; live OptiScaler RDNA 2 profile switcher verified (`BALANCED INT8 100%` cleanest) + [video](https://youtu.be/aI5npaz6tbg) |
| [#3](https://github.com/versodv/noexcuse-fg/issues/3) | `@rdznx06-ui` | **RX 9060 XT 16 GB** *(RDNA 4)* | Windows 11 `26H2` · Adrenalin `26.11.2` | *Pragmata* (`RDNA4 NATIVE [FP8]`, SDR, `3×`) | `v1.5.9.6-preview.1` | **Closed / Fixed** | `3×` phase-order regression isolated from `[F6]` diag ZIP and fixed in `v1.5.9.6-preview.1` |
| [#11](https://github.com/versodv/noexcuse-fg/issues/11) | `@MrRobotA` | **RX 6800** *(RDNA 2)* | Windows 11 `26H2` · Adrenalin `26.11.1` · **OptiScaler Plugin** | *Path of Exile 2* (`2×-4×`, isometric) | `v1.7.3` | **Closed / Fixed** | Drove the isometric halo fix, `2×` fused Depth/Halo Guard (`+0.47 dB`), and `AUTO-HUDLESS-GUARD` |
| [#12](https://github.com/versodv/noexcuse-fg/issues/12) | `@Vitallity` | **RX 7900 XTX** *(RDNA 3)* | Windows 11 `23H2` · Adrenalin `26.11.2` WHQL | *Warhammer 40,000: Space Marine 2* (`3×-6×`) | `v1.7.2` | **Closed / Fixed** | Resolved 3×-6× HUD flickering via `RegisterUiResourceDX12` (`0x00030002`) `HUD-FIX` |
| [#16](https://github.com/versodv/noexcuse-fg/issues/16) | `@sensation-XX` | **RX 7900 XTX** *(RDNA 3)* | Windows 11 `24H2` · Adrenalin `26.11.2` WHQL · **OptiScaler Plugin** | *Death Stranding 2* (and *Diablo IV* repro) | `v1.7.3` | **Closed / Fixed** | Fixed OptiScaler DLSSG Bridge depth/camera flags, `DepthAware=0` cleanup, and static-camera VFX protection |
| [#20](https://github.com/versodv/noexcuse-fg/issues/20) | `@sensation-XX` | **RX 7900 XTX** *(RDNA 3)* | Windows 11 `24H2` · Adrenalin `26.11.2` WHQL · **OptiScaler Plugin** | *The Witcher 3: Wild Hunt* (`3×-4×`, 3rd-person) | `v1.8.0` *(awaiting re-test)* | **Open** | Drove 3×/4× character silhouette anti-ghosting & Halo Guard Z-depth capture (`Case 55`) |
| [#24](https://github.com/versodv/noexcuse-fg/issues/24) | `@Rainman-web` | **Radeon 780M** *(RDNA 3 iGPU)* | Windows 11 (`26300`) · Adrenalin `26.12.1` | *Horizon Zero Dawn Remastered* (working) & *FF7 Remake* + Luma DX12 Interop | `v1.8.0` *(awaiting re-test)* | **Open** | Native DX12 HZD Remastered verified on 780M; drove shared-vtable SwapChain isolation, idle AL2 `DirectFallback` guard, `deferredBurst` reset & `0x1900` PCI ID (`Case 58`) |
| [#7](https://github.com/versodv/noexcuse-fg/issues/7) | `@loki777dog` | **RX 9060 XT 16 GB** *(RDNA 4)* | Windows 11 (`26300`) · Adrenalin `26.12.1` | *Cyberpunk 2077* (`1080p @ 144 Hz`, `2×-6×` / `Auto`) | `v1.5.9.7` / `v1.5.9.8` *(pending re-test)* | **Open** | Drove the `UpgradeFsr31=1` (`FSR 3.1 → MLFG 4.0.2` real `HUDLess=YES`) fix; awaiting reporter's follow-up log |

---

## Detailed Community Reports

### 1. Linux / Proton / Mesa RADV — RX 7900 XTX ([Issue #1](https://github.com/versodv/noexcuse-fg/issues/1), `@namt3llum`)

- **Environment:** `RX 7900 XTX` (Navi 31), Mesa `26.3.2` RADV, CachyOS (kernel `7.3.10`), `proton-cachyos 11.0-20261204` (`vkd3d-proton`), Wine `11.23` for offline shader building.
- **Game:** *CONTROL Resonant* (`4K` output / `1440p` render, HDR10, `Auto MFG`, `120 Hz` VRR cap, ~40 s per run, `v1.5.9.2`).
- **Shader Pack Verification:** Stock `tools_bin` + `dxc.exe v1.8.2502` built all four shader packs under plain Wine `11.23` without patches (`RAW` fallback loaded cleanly in Proton).

| Run | Active Backend | Base Avg / 1% Low | Out Avg | MLFG GPU | Notes |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `FG OFF` | — | `60.1 / 55.4` | `60.1` | — | Baseline |
| No launch option | `RDNA2 FAST [INT8-SCALE50]` | `51.8 / 23.8` | `103.7` | `2.00 ms` | Half GPU cost, `HUDLess=NO` in run |
| `DXIL_SPIRV_CONFIG=wmma_rdna3_workaround` | `RDNA4 NATIVE [FP8]` *(vkd3d-proton emulated)* | `37.0 / 17.2` | `101.7` | `3.93 ms` | Visibly cleaner image quality (`HUDLess=YES`) |

*(Reporter noted low `1% Low` figures were mainly caused by first-use PSO compiles in the first few seconds.)*

---

### 2. RDNA 4 (`RX 9060 XT 16 GB`) — *Death Stranding 2: On the Beach* ([Issue #2](https://github.com/versodv/noexcuse-fg/issues/2), `@amine1859`)

- **Environment:** ASRock Challenger `RX 9060 XT 16 GB`, Windows 11, Adrenalin `26.12.1` WHQL, `NoExcuse-FG v1.5.9.4`.
- **Active Backend:** `RDNA4 NATIVE [FP8]` (`DeviceRemoved=0x0`).
- **Verified Result:** **`47 → 283 FPS` at `6×`** with `~2.54 ms` FG processing time.
- **Field Note:** On RDNA 4 (`RX 9000`) GPUs, **do not** install `NoExcuse-SR` alongside `NoExcuse-FG` — RX 9000 already has native hardware FSR 4 via AMD Adrenalin, and users have reported issues with `NoExcuse-SR` on RDNA 4. Use only `NoExcuse-FG` with the stock game upscaler.

---

### 3. RDNA 2 (`RX 6900 XT`) + OptiScaler Plugin — *Ratchet & Clank: Rift Apart* ([Issue #8](https://github.com/versodv/noexcuse-fg/issues/8), `@glitch20333-svg`)

- **Environment:** `RX 6900 XT` (RDNA 2), Adrenalin `26.12.1`, **OptiScaler Plugin** (`v1.5.9.6-preview.6`).
- **What Was Verified:**
  - `3×–6×` disocclusion outline fragments around fast-moving character edges resolved (`pass190_multi` side-validity confidence + 8-slot `frameID`-matched Async Depth ring).
  - Live **RDNA 2 Profile** hot-swap (`Native FP16 100%` / `Quality` / `Balanced` / `Fast` + `Neural Scale`) verified directly inside OptiScaler's `NoExcuse-FG` tab.
  - Reporter's A/B finding on `RX 6900 XT`: **`BALANCED INT8 100%`** delivered the cleanest `3×–6×` visual output and smooth pacing ([YouTube clip](https://youtu.be/aI5npaz6tbg)).

---

## Submit Your Own Verified Field Report

Want your GPU, OS, or game added to this table?

1. Run your game with the latest NoExcuse-FG release.
2. Press **`[Home]` → `[F7]`** for a 10–30 s benchmark and/or **`[F6] COLLECT LOG`** to generate a diagnostic bundle.
3. Open a **[Working Hardware Report](https://github.com/versodv/noexcuse-fg/issues/new/choose)** on GitHub and attach the generated `*_report.txt` / `NoExcuse_Diag_*.zip`.
