# NoExcuse-FG __TAG__ — Classic Overlay Theme Parity, OPT Row & Hit-Test Fixes

> [!NOTE]
> **Hotfix Release (__TAG__ vs v1.5.9):** Repairs the **Classic** in-game overlay theme (`OverlayTheme=classic`) so it has full feature parity with modern themes, accurate row/pill highlighting, and aligned mouse hit-testing. Reuses existing `v1.5.6–v1.5.9` local shader packs immediately with zero recompilation wait.

## What's New in __TAG__ (vs v1.5.9)

### Classic Overlay Theme Fixes (`src/mfg_overlay.h`, `tools/gen_mfg_overlay.cpp`)
- **Dedicated `OPT : [DEPTH] [HALO] [AG]` Row:** Depth-Aware, Halo Guard, and Anti-Ghost are now always-visible, individually highlighted, and directly clickable pills (`y=140/114`) with per-pill ON/OFF colors and focus borders.
- **Expanded 14-Row `OverlayCB`:** Expanded `OverlayCB::textPacked` from 13 to 14 rows (`1168 B <= 1280 B`), bumped `writeRow` bound to `14u`, and packed `depthAware`, `fgGuard`, `antiGhost`, `themeSync`, and `srCount` into `headerPillFlags` (bits 12..18).
- **Fixed Shader Row Highlight Indices:** Replaced stale hardcoded `themeRowSel` / `maxBodySel` indices in `gen_mfg_overlay.cpp` so keyboard focus (`UP`/`DOWN`) highlights the exact active row across `MFG`, `VRR`, `AUTO`, `MODE`, `OPT`, NoExcuse-SR rows (context help bar), and `THEME`.
- **Aligned Mouse Hit-Testing & `[SYNC]/[FREE]` Pill:** Fixed stale `themeY0` (`140/114` -> `166/140`), removed dead Depth/Halo hitboxes that pointed at footer text, added direct `antiGhost` click hitbox, and added a clickable `[SYNC]/[FREE]` toggle pill on the `THEME` row.
- **NoExcuse-SR Summary & Panel Height:** Added an idle NoExcuse-SR summary line on the context help row when loaded (`srCount > 0`) and adjusted Classic panel height (`358 px` on RDNA 3/2, `332 px` on other GPUs) for clean 16 px bottom margin with zero clipping/overlap.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Overlay Shader Rebuild | `gen_mfg_overlay.exe` + DXC `cs_6_6` (`mfg_overlay_cs -> 14348 bytes`) | **PASS** |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.1` | **AUDIT PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
