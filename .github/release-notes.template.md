# NoExcuse-FG __TAG__ — Linux/Proton Shader Pack Compatibility (LZNT1/RAW) & RDNA 3 Hint

> [!NOTE]
> **Compatibility Release (__TAG__ vs v1.5.9.1):** Fixes shader pack creation and loading under **Linux / Wine / Proton** (#1) while preserving 100% backwards compatibility with existing Windows `XPRESS_HUFF` shader packs (`v1.5.6–v1.5.9.1` packs continue to work with zero recompilation wait).

## What's New in __TAG__ (vs v1.5.9.1)

### 1. Cross-Platform Shader Pack Compression (`tools/pack_island.cpp`, `tools/pack_rdna2.cpp`, `src/wrapper.cpp`)
- **LZNT1 + Uncompressed Fallback:** `pack_island.exe` and `pack_rdna2.exe` now compress with `COMPRESSION_FORMAT_LZNT1` (`0x0002`, supported natively by both Windows and Wine/Proton `ntdll.dll`), falling back to uncompressed `RAW` storage (`compSize == rawSize`) if compression is unavailable or does not shrink the stream.
- **Universal Runtime Loader (`loadExternalShaderPack`):** Automatically handles `RAW` uncompressed packs, `LZNT1` packs, and legacy Windows `XPRESS_HUFF` (`0x0004`) packs with full entry-table bounds validation — the same `.bin` pack works on both Windows and Linux/Proton.

### 2. Linux/Proton RDNA 3 Detection Hint & Documentation (`src/wrapper.cpp`, `README.md`)
- Detects Wine/Proton via `ntdll!wine_get_version` when the hardware WMMA probe falls back to RDNA 2 SWM, logging the `DXIL_SPIRV_CONFIG=wmma_rdna3_workaround %command%` launch option hint for RDNA 3 GPUs.
- Added a **Linux / Proton Notes** section to `README.md`.

---

## Verification Summary (__TAG__)

| Verification Suite | Scope | Result |
| :--- | :--- | :--- |
| Binary Dependency Audit | `objdump -p` zero-MinGW audit (10/10 binaries), `ProductVersion=1.5.9.2` | **AUDIT PASS** |

---

> [!CAUTION]
> **Single-Player Only — Anti-Cheat Warning:** Do not use this project in online or multiplayer games protected by Anti-Cheat (EAC, BattlEye, Ricochet, Vanguard, VAC, etc.).

> [!IMPORTANT]
> **Zero Proprietary Binaries / Local Shader Generation:** No AMD DLLs, neural weights, or derived shaders are included in this repository or its release archives; the wrapper DLL is compiled from source on GitHub Actions and audited via `objdump -p` for zero MinGW/pthread runtime dependencies.
