# NoExcuse-FG __TAG__ — VRR Cap Jitter Fix, Multi-Node GPU Probe & Anti-Lag 2 Pacer Guard

> [!NOTE]
> **Patch Release (__TAG__ vs v1.5.7.9):** Fixes `VRR=AUTO/MANUAL` sawtooth jitter, mode-switch pacing stutters, and false `AUTO MFG` downshifts / `Anti-Lag 2` `ratchetUnwind` spikes when running below or near the VRR ceiling. Zero shader pack generator changes; existing `v1.5.6–v1.5.7.9` local shader packs are reused immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.7.9)

### 1. VRR Cap Pacing & Mode-Switch Stability (`src/mfg_swapchain.h`)
- **Accurate `effProxyMs` Below VRR Ceiling:** Only clamps `lastOrigProxyMs` to `2.5 ms` when the VRR limiter is actually sleeping (`emaVrrWaitMs >= 0.5 ms`), preserving accurate `CPU MS` (`rawRenderMs`) on `Async=OFF` + `Anti-Lag 2` titles running below the VRR cap.
- **Zero-Sawtooth Mode Switching Under `VRR=AUTO`:** Only releases `emaGameBaseDtMs` on VRR/mode changes when the limiter was actively throttling (`emaVrrWaitMs >= 1.0 ms`), eliminating `2×` sawtooth oscillations and `3×` mode-switch stutters when switching multipliers below the VRR cap.
- **Tightened Phase-Lock Catch-Up (`FFX-SC` & `Direct-SC`):** Tightens `vrrNextProxyQpc` / `directVrrNextQpc` catch-up slack from `minTicks / 4` (`4–6 ms`) to `min(minTicks / 16, 1.0 ms)` so frames hovering right at the VRR boundary re-anchor cleanly instead of oscillating against `Anti-Lag 2`.

### 2. Multi-Node `D3DKMT` GPU Probe & Anti-Lag 2 Pacer Guard (`src/mfg_swapchain.h`)
- **All Active Global GPU Nodes (`type=5`):** Expands global `D3DKMTQueryStatistics` polling beyond Node 0 to cover all active global GPU nodes (including RDNA 3 high-priority / compute engines such as Node 7) alongside per-process `PROCESS_NODE` queries.
- **Hardware GPU-Timestamp Trustworthiness Check:** Cross-checks `D3DKMT` utilization against live D3D12 MLFG GPU timestamps (`liveMlfgGpuMs / baseDt`). If `D3DKMT` ever under-reports below `75%` of the proven MLFG GPU floor, `gpuProbeTrustworthy` automatically disables bogus low-GPU readings so `AUTO MFG` (`DFG`) never falsely steps down and `Anti-Lag 2` never fires false `-%10` `ratchetUnwind` yanks.

---

## Verification Summary (__TAG__, Live RX 7800 XT)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Cross-Engine Stress Suite (`test_cross_engine_stress.exe`) | 19 isolated scenarios (*Cyberpunk 6×*, *GoT 6×*, *Hogwarts 8×2 HUD-FIX*, *Vodka Direct-SC*, *RDNA 2 FAST*, *HDR/DRS/Resize*), `devRem=0x00000000` | **19/19 PASS** |
| Binary Dependency & Version Audit | `objdump -p` zero-MinGW audit (10/10 binaries) + `ProductVersion=1.5.7.10` (`FileVersion=4.0.2.4571`) | **AUDIT PASS** |

*(Full real-game & combined SR+FG benchmark tables are maintained in [docs/BENCHMARKS.md](BENCHMARKS.md).)*

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.

## Quick Installation & Upgrading
1. Extract `__ZIPNAME__` to any folder (e.g. `C:\NoExcuse\`).
2. Double-click `install_game.bat` (or drag and drop your game folder onto it):
   - Upgrading from `v1.5.6 – v1.5.7.9`: existing local shader packs are reused immediately with zero shader recompilation wait.
   - Pairing with NoExcuse-SR: install [NoExcuse-SR v2.2.0+](https://github.com/versodv/noexcuse-sr/releases/latest) in the same game folder (Modular or Monolithic) for decoupled unified `[Home]` menu control (`FSR4+` / `FSR4-` / `FSR4- Lite` + live pre-HUD `RCAS` sharpness).
3. Launch the game, enable FSR Frame Generation, and press `Home` to control Frame Generation and (when installed) Super Resolution live.

## Checksums (`SHA-256`) & VirusTotal
```text
__ZIPHASH__  __ZIPNAME__
__DLLHASH__  amd_fidelityfx_framegeneration_dx12.dll
```
- VirusTotal (`__ZIPNAME__`): https://www.virustotal.com/gui/file/__ZIPHASH__
- VirusTotal (`amd_fidelityfx_framegeneration_dx12.dll`): https://www.virustotal.com/gui/file/__DLLHASH__
*(Automatically populated and submitted during the GitHub Actions release build.)*
