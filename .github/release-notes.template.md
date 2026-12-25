# NoExcuse-FG __TAG__ — Isometric / 3rd-Person `HUDLess=NO` Character Halo & Bright-Light Silhouette Fix (#11)

> [!NOTE]
> **Preview Build (__TAG__ vs `v1.6.0`):** Targets **[#11](https://github.com/versodv/NoExcuse-FG/issues/11)** (*Path of Exile 2* / isometric & camera-locked 3rd-person character halo/speckle artifacting under `HUDLess=NO` at both `2×` and `3×–6×` / `Auto`, including bright saturated light sources such as the Waypoint glow behind the character). Reuses existing `v1.5.6–v1.6.0` local shader packs immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.6.0)

### 1. Fixed Isometric / Camera-Locked 3D Character Halo, Speckle & Bright-Light Silhouette Artifacts under `HUDLess=NO` ([#11](https://github.com/versodv/NoExcuse-FG/issues/11))
- **3D G-Buffer MV Endpoint Guard (`2×` `PSO_T50_CUSTOM` & `3×–6×` `pass190_nohud_post`):** `rejectHudGhostEndpoints` / `rejectGhostPost` verifies the 3D G-buffer splat velocity at warped endpoints (`u0`/`u1`). Real 2D HUD elements do not write to the 3D G-buffer MV (`splat(uChk) ≈ vVec`) and remain locked, while camera-locked 3D characters, moving limbs, and weapons write their own 3D MV (`splat(uChk) ≠ vVec`) and are no longer misclassified as static 2D HUD ghosts — works even with `DepthAware=OFF` and at `2×`.
- **Dual-Profile 3D Silhouette MV-Cliff Guard (`4-tap` narrow pin vs `8-tap` `flowScale`-aware wide bleed):**
  - `detectNoHudlessPin` keeps the narrow `±3 × resScale` 4-tap guard so 2D crosshairs/text remain locked near 3D edges.
  - Flow-bleed paths (`isSupPx`, `ghostCand`, and `occFlow`) now use an 8-tap (cardinal + diagonal) `flowScale`-aware guard (`~±11 px` at 1440p under RDNA 2 `FAST` 75% Neural Scale, `~±7 px` at 100%) to cover wider optical-flow texel halos around circular/diagonal character silhouettes.
- **Bright-Light `isSupPx` & `occFlow` Silhouette Protection (`preview.2`):** Added `coherent3d` + wide 8-tap MV-cliff + `hasDepth` FG protection to `isSupPx` (plus aligned `max3dMismatch > 0.085` on `2×`), and guarded the `occFlow` fallback branch when `uv` itself sits on a 3D foreground silhouette — eliminating bright-light (e.g., blue Waypoint) halo bleed onto moving characters while preserving ground disocclusion and 2D HUD locks.
- **Isometric / 3rd-Person Depth-Aware Foreground Threshold (`0.55 → 0.06` in `log2(z)`):** Lowered the `DepthAware` 3D foreground guard threshold in `pass190_nohud_post` so distant isometric/3rd-person cameras (e.g., *Path of Exile 2* `near=200`, `far=4500`, `Δlog2(z) ≈ 0.06–0.15`) protect 3D characters across pin/suppression/ghost/eraser stages.
- **New Synthetic DX12 Regressions (`CASE 34` & `CASE 35`):**
  - `CASE 34` (`poe2_isometric_nohudless_character_fidelity`): `0/960` character corruption, `0/3080` halo speckles, `136/136` 2D HUD lock at both `2×` and `3×`.
  - `CASE 35` (`poe2_bright_light_nohudless_halo_fidelity`): bright saturated blue Waypoint glow behind a circular isometric character — `0/613` character punch-through, `0/2724` rim smear, `220/220` 2D HUD lock at both `2×` and `3×`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.6.1-preview.2` | **AUDIT PASS** |
| Synthetic DX12 GPU Suites | RDNA 3 `6x`, RDNA 2 `FAST`, Cross-Engine Stress (**`35/35`** incl. `CASE 34` & `CASE 35` PoE 2 fidelity & `CASE 25/26` shadow fidelity), OptiScaler DLSSG (HDR10 & BGRA8 `4x`) | **4/4 PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
