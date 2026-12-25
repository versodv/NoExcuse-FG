# NoExcuse-FG __TAG__ — Isometric / 3rd-Person `HUDLess=NO` Character Halo & Speckle Fix (#11)

> [!NOTE]
> **Preview Build (__TAG__ vs `v1.6.0`):** Targets **[#11](https://github.com/versodv/NoExcuse-FG/issues/11)** (*Path of Exile 2* / isometric & camera-locked 3rd-person character halo/speckle artifacting under `HUDLess=NO` at both `2×` and `3×–6×` / `Auto`). Reuses existing `v1.5.6–v1.6.0` local shader packs immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.6.0)

### 1. Fixed Isometric / Camera-Locked 3D Character Halo & Speckle Artifacts under `HUDLess=NO` ([#11](https://github.com/versodv/NoExcuse-FG/issues/11))
- **3D G-Buffer MV Endpoint Guard (`2×` `PSO_T50_CUSTOM` & `3×–6×` `pass190_nohud_post`):** `rejectHudGhostEndpoints` / `rejectGhostPost` now verifies the 3D G-buffer splat velocity at warped endpoints (`u0`/`u1`). Real 2D HUD elements do not write to the 3D G-buffer MV (`splat(uChk) ≈ vVec`) and remain locked, while camera-locked 3D characters, moving limbs, and weapons write their own 3D MV (`splat(uChk) ≠ vVec`) and are no longer misclassified as static 2D HUD ghosts — works even with `DepthAware=OFF` and at `2×`.
- **3D Silhouette MV-Cliff Guard & Strict `coherent3dPin`:** `detectNoHudlessPin`, `detectSemiHudLinear`, `applyNoHudlessUiFix`/`applyUiFixPost`, and the `bgMid` flow-smear eraser now skip pixels on `!coherent3dPin` disocclusion edges or within `±3 px` of a 3D G-buffer MV cliff, eliminating 1×1 salt-and-pepper speckles around moving legs/feet while keeping 2D HUD/crosshair locking intact.
- **Isometric / 3rd-Person Depth-Aware Foreground Threshold (`0.55 → 0.06` in `log2(z)`):** Lowered the `DepthAware` 3D foreground guard threshold in `pass190_nohud_post` so distant isometric/3rd-person cameras (e.g., *Path of Exile 2* `near=200`, `far=37000`, `Δlog2(z) ≈ 0.06–0.15`) protect 3D characters across all pin/ghost/eraser stages.
- **New Synthetic DX12 Regression (`CASE 34`):** `poe2_isometric_nohudless_character_fidelity` verifies `0/960` character corruption, `0/3080` halo speckles, and `136/136` 2D HUD preservation at both `2×` and `3×`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.6.1-preview.1` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (**`34/34`** incl. `CASE 34` PoE 2 isometric fidelity & `CASE 25/26` shadow fidelity), OptiScaler DLSSG (HDR10 & BGRA8 `4x`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
