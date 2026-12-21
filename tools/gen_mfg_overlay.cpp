// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// DX12 compute overlay shader generator (Home menu & compact badge)

struct GlyphArt {
    char ch;
    const char* rows[7];
};

// 100% verified pixel-art 5x7 ASCII font (automatically bit-packed into uint2 -> zero manual hex errors!)
static const GlyphArt kArt[] = {
    {' ', {".....",".....",".....",".....",".....",".....","....."}},
    {'!', {"..#..","..#..","..#..","..#..","..#..",".....","..#.."}},
    {'%', {"##..#","##.#.","..#..",".#...","#..##",".....","....."}},
    {'(', {"...#.","..#..",".#...",".#...",".#...","..#..","...#."}},
    {')', {".#...","..#..","...#.","...#.","...#.","..#..",".#..."}},
    {'+', {".....","..#..","..#..","#####","..#..","..#..","....."}},
    {',', {".....",".....",".....",".....","..#..","..#..",".#..."}},
    {'-', {".....",".....",".....","#####",".....",".....","....."}},
    {'.', {".....",".....",".....",".....",".....",".##..",".##.."}},
    {'/', {"....#","...#.","..#..","..#..",".#...","#....","....."}},
    {'0', {".###.","#...#","#..##","#.#.#","##..#","#...#",".###."}},
    {'1', {"..#..",".##..","..#..","..#..","..#..","..#..",".###."}},
    {'2', {".###.","#...#","....#","..##.",".#...","#....","#####"}},
    {'3', {".###.","#...#","....#","..##.","....#","#...#",".###."}},
    {'4', {"...#.","..##.",".#.#.","#..#.","#####","...#.","...#."}},
    {'5', {"#####","#....","####.","....#","....#","#...#",".###."}},
    {'6', {".###.","#....","####.","#...#","#...#","#...#",".###."}},
    {'7', {"#####","....#","...#.","..#..",".#...",".#...",".#..."}},
    {'8', {".###.","#...#","#...#",".###.","#...#","#...#",".###."}},
    {'9', {".###.","#...#","#...#",".####","....#","...#.",".###."}},
    {':', {".....","..#..","..#..",".....","..#..","..#..","....."}},
    {'<', {"...#.","..#..",".#...","#....",".#...","..#..","...#."}},
    {'=', {".....",".....","#####",".....","#####",".....","....."}},
    {'>', {".#...","..#..","...#.","....#","...#.","..#..",".#..."}},
    {'A', {"..#..",".#.#.","#...#","#...#","#####","#...#","#...#"}},
    {'B', {"####.","#...#","#...#","####.","#...#","#...#","####."}},
    {'C', {".###.","#...#","#....","#....","#....","#...#",".###."}},
    {'D', {"####.","#...#","#...#","#...#","#...#","#...#","####."}},
    {'E', {"#####","#....","#....","####.","#....","#....","#####"}},
    {'F', {"#####","#....","#....","####.","#....","#....","#...."}},
    {'G', {".###.","#...#","#....","#.###","#...#","#...#",".###."}},
    {'H', {"#...#","#...#","#...#","#####","#...#","#...#","#...#"}},
    {'I', {".###.","..#..","..#..","..#..","..#..","..#..",".###."}},
    {'J', {"..###","...#.","...#.","...#.","#..#.","#..#.",".##.."}},
    {'K', {"#...#","#..#.","#.#..","##...","#.#..","#..#.","#...#"}},
    {'L', {"#....","#....","#....","#....","#....","#....","#####"}},
    {'M', {"#...#","##.##","#.#.#","#...#","#...#","#...#","#...#"}},
    {'N', {"#...#","##..#","#.#.#","#..##","#...#","#...#","#...#"}},
    {'O', {".###.","#...#","#...#","#...#","#...#","#...#",".###."}},
    {'P', {"####.","#...#","#...#","####.","#....","#....","#...."}},
    {'Q', {".###.","#...#","#...#","#...#","#.#.#","#..#.",".##.#"}},
    {'R', {"####.","#...#","#...#","####.","#.#..","#..#.","#...#"}},
    {'S', {".####","#....","#....",".###.","....#","....#","####."}},
    {'T', {"#####","..#..","..#..","..#..","..#..","..#..","..#.."}},
    {'U', {"#...#","#...#","#...#","#...#","#...#","#...#",".###."}},
    {'V', {"#...#","#...#","#...#","#...#","#...#",".#.#.","..#.."}},
    {'W', {"#...#","#...#","#...#","#...#","#.#.#","##.##","#...#"}},
    {'X', {"#...#","#...#",".#.#.","..#..",".#.#.","#...#","#...#"}},
    {'Y', {"#...#","#...#",".#.#.","..#..","..#..","..#..","..#.."}},
    {'Z', {"#####","....#","...#.","..#..",".#...","#....","#####"}},
    {'[', {".###.",".#...",".#...",".#...",".#...",".#...",".###."}},
    {']', {".###.","...#.","...#.","...#.","...#.","...#.",".###."}},
    {'|', {"..#..","..#..","..#..","..#..","..#..","..#..","..#.."}},
    {'_', {".....",".....",".....",".....",".....",".....","#####"}}
};

static std::string buildFontTable() {
    uint32_t lo[96] = {}, hi[96] = {}; // ASCII 32..127 (96 entries -> covers '|'=124!)
    for (const auto& g : kArt) {
        int idx = (int)g.ch - 32;
        if (idx < 0 || idx >= 96) continue;
        uint32_t vLo = 0, vHi = 0;
        for (int r = 0; r < 6; r++) {
            uint32_t rowBits = 0;
            for (int c = 0; c < 5; c++) {
                if (g.rows[r][c] == '#') rowBits |= (1u << (4 - c));
            }
            vLo |= (rowBits << ((5 - r) * 5));
        }
        for (int c = 0; c < 5; c++) {
            if (g.rows[6][c] == '#') vHi |= (1u << (4 - c));
        }
        lo[idx] = vLo;
        hi[idx] = vHi;
    }
    std::string out = "static const uint2 kFont5x7[96] = {\n";
    for (int i = 0; i < 96; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "    uint2(0x%08Xu, 0x%02Xu)%s\n", lo[i], hi[i], (i + 1 < 96) ? "," : "");
        out += buf;
    }
    out += "};\n";
    return out;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <dxc.exe> <work_dir> <out_mfg_overlay_shader.h>\n", argv[0]);
        return 1;
    }
    std::string dxcPath = argv[1];
    std::string workDir = argv[2];
    std::string outHdr  = argv[3];
    CreateDirectoryA(workDir.c_str(), nullptr);
    std::string outHlsl = workDir + "\\mfg_overlay.hlsl";
    std::string outDxbc = workDir + "\\mfg_overlay.dxbc";

    std::string hlsl;
    hlsl += R"HLSL(
cbuffer OverlayCB : register(b0) {
    uint  panelW;
    uint  panelH;
    uint  selectedMode; // 0=DFG, 2=2X, 3=3X, 4=4X, 5=5X, 6=6X
    uint  compactMode;
    uint  transferMode;
    uint  numRows;
    uint  selectedRow;      // 0=MFG,1=VRR,2=DFG,[3=MODE],DEPTH,HALO,AG,[SR...],THEME
    uint  activeMult;       // 2..6 (live scale when DFG active)
    uint  telemetryEnabled; // 1=enabled, 0=disabled
    uint  headerPillX0;     // right-aligned header badge left X (0=disabled)
    uint  headerPillFlags;  // bit2=canLiveScale, bits5..6=liveScaleOpt, bits8..11=themeId, bit12=depth, bit13=fgGuard, bit14=antiGhost, bit15=themeSync, bits16..18=srCount
    uint  headerPillX1;     // right-aligned header badge right X
    uint4 textPacked[70];   // 1120 bytes = 14 rows x 80 chars (total CB = 1168 B <= 1280 B)
};
RWTexture2D<float4> g_patch : register(u0);
Texture2D<float4>   g_uiTex : register(t0);
)HLSL";
    hlsl += buildFontTable();
    hlsl += R"HLSL(
uint getChar(uint row, uint col) {
    uint idx = row * 80u + col;
    uint wordIdx = idx >> 2u;
    uint byteShift = (idx & 3u) * 8u;
    uint4 vec = textPacked[wordIdx >> 2u];
    uint lane = wordIdx & 3u;
    uint word = (lane == 0u) ? vec.x : ((lane == 1u) ? vec.y : ((lane == 2u) ? vec.z : vec.w));
    return (word >> byteShift) & 0xFFu;
}

bool sampleGlyph(uint ch, uint gx, uint gy) {
    if (ch >= 97u && ch <= 122u) ch -= 32u; // fold lowercase a-z -> A-Z for 5x7 uppercase font
    if (ch < 32u || ch >= 128u || gx >= 5u || gy >= 7u) return false;
    uint2 g = kFont5x7[ch - 32u];
    if (gy < 6u) {
        uint bitIdx = (5u - gy) * 5u + (4u - gx);
        return ((g.x >> bitIdx) & 1u) != 0u;
    } else {
        uint bitIdx = 4u - gx;
        return ((g.y >> bitIdx) & 1u) != 0u;
    }
}

float3 encodeOutput(float3 srgbCol) {
    if (transferMode == 1u) {
        float3 rec709 = pow(max(srgbCol, 0.0f), 2.2f);
        float3 rec2020 = float3(
            0.627404f * rec709.r + 0.329283f * rec709.g + 0.043313f * rec709.b,
            0.069097f * rec709.r + 0.919540f * rec709.g + 0.011362f * rec709.b,
            0.016391f * rec709.r + 0.088013f * rec709.g + 0.895595f * rec709.b);
        float3 lin = max(rec2020, 0.0f) * (180.0f / 10000.0f);
        float3 y = pow(max(lin, 0.0f), 0.1593017578125f);
        const float c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
        return pow((c1 + c2 * y) / (1.0f + c3 * y), 78.84375f);
    } else if (transferMode == 2u) {
        return pow(max(srgbCol, 0.0f), 2.2f) * 2.25f;
    }
    return srgbCol;
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= panelW || tid.y >= panelH) return;

    float4 dst = g_patch[tid.xy];
    uint themeId = (headerPillFlags >> 8u) & 15u;

    // Modern TrueType + Analytical-SDF themes (1=FLUENT, 2=TACTICAL, 3=MINIMAL, 4=COMPACT):
    // Composite pre-rendered straight-alpha RGBA8 canvas with exact SDR / HDR10 PQ / scRGB Linear transfer!
    if (themeId != 0u) {
        float4 ui = g_uiTex.Load(int3(tid.xy, 0));
        if (ui.a > 0.001f) {
            float3 baseBg = (transferMode == 2u) ? min(max(dst.rgb, 0.0f), 2.5f) : dst.rgb;
            float3 outModern = lerp(baseBg, encodeOutput(ui.rgb), ui.a);
            g_patch[tid.xy] = float4(outModern, dst.a);
        }
        return;
    }

    // =========================================================================
    // THEME 0: CLASSIC (Complete feature parity pixel-art NoExcuse HUD)
    // =========================================================================
    uint x = tid.x, y = tid.y;
    bool canScale   = ((headerPillFlags & 4u) != 0u);
    uint scaleOpt   = (headerPillFlags >> 5u) & 3u;
    bool depthOn    = ((headerPillFlags & (1u << 12u)) != 0u);
    bool fgGuardOn  = ((headerPillFlags & (1u << 13u)) != 0u);
    bool antiGhostOn= ((headerPillFlags & (1u << 14u)) != 0u);
    bool themeSyncOn= ((headerPillFlags & (1u << 15u)) != 0u);
    uint srCount    = (headerPillFlags >> 16u) & 7u;

    uint yShift     = canScale ? 26u : 0u;
    uint optRowY0   = 114u + yShift;
    uint themeRowY0 = 140u + yShift;
    uint depthSel   = canScale ? 4u : 3u;
    uint fgGuardSel = depthSel + 1u;
    uint agSel      = depthSel + 2u;
    uint srRowBase  = depthSel + 3u;
    uint themeRowSel= srRowBase + srCount;
    bool onOptRow   = (selectedRow == depthSel || selectedRow == fgGuardSel || selectedRow == agSel);
    bool onSrRow    = (srCount > 0u && selectedRow >= srRowBase && selectedRow < themeRowSel);
    bool onThemeRow = (selectedRow == themeRowSel);

    bool isBorder  = (x < 2u || y < 2u || x + 2u >= panelW || y + 2u >= panelH);
    bool isHeader  = (compactMode == 0u && y >= 2u && y < 30u);
    bool isDivider = (compactMode == 0u && (y == 30u || y == (168u + yShift) || y == (272u + yShift)));

    float3 accent = (selectedMode == 0u) ? float3(0.76f, 0.40f, 0.98f)
                  : ((selectedMode == 2u) ? float3(0.20f, 0.72f, 0.98f)
                  : ((selectedMode == 3u) ? float3(0.18f, 0.90f, 0.58f)
                  : ((selectedMode == 4u) ? float3(0.98f, 0.68f, 0.18f)
                  : ((selectedMode == 5u) ? float3(0.98f, 0.36f, 0.24f)
                                          : float3(0.98f, 0.22f, 0.62f)))));
    float3 cardCol = isHeader ? float3(0.06f, 0.14f, 0.22f) : float3(0.04f, 0.06f, 0.09f);
    float  cardAlpha = isHeader ? 0.92f : 0.86f;

    if (isBorder) {
        cardCol = accent;
        cardAlpha = 0.96f;
    } else if (isDivider) {
        cardCol = float3(0.22f, 0.34f, 0.44f);
        cardAlpha = 0.85f;
    }

    if (compactMode == 0u && !isBorder) {
        if (headerPillX1 > headerPillX0 && y >= 5u && y < 27u && x >= headerPillX0 && x < headerPillX1) {
            bool pb = (x == headerPillX0 || x + 1u == headerPillX1 || y == 5u || y == 26u);
            float3 badgeBdr = canScale
                ? ((scaleOpt == 0u) ? float3(0.22f, 0.68f, 0.98f)
                 : ((scaleOpt == 1u) ? float3(0.18f, 0.86f, 0.54f)
                 : ((scaleOpt == 2u) ? float3(0.98f, 0.64f, 0.18f) : float3(0.45f, 0.62f, 0.82f))))
                : float3(0.24f, 0.38f, 0.52f);
            cardCol = pb ? badgeBdr : float3(0.08f, 0.17f, 0.27f);
            cardAlpha = 0.95f;
        }
        bool hasHl = false;
        uint hlY0 = 0u, hlY1 = 0u;
        if (selectedRow == 0u)                 { hlY0 = 34u; hlY1 = 58u; hasHl = true; }
        else if (selectedRow == 1u)            { hlY0 = 62u; hlY1 = 86u; hasHl = true; }
        else if (selectedRow == 2u)            { hlY0 = 88u; hlY1 = 112u; hasHl = true; }
        else if (canScale && selectedRow == 3u){ hlY0 = 114u; hlY1 = 138u; hasHl = true; }
        else if (onOptRow)                     { hlY0 = optRowY0; hlY1 = optRowY0 + 24u; hasHl = true; }
        else if (onThemeRow)                   { hlY0 = themeRowY0; hlY1 = themeRowY0 + 24u; hasHl = true; }
        else if (onSrRow)                      { hlY0 = 277u + yShift; hlY1 = 291u + yShift; hasHl = true; }

        if (hasHl && y >= hlY0 && y < hlY1 && x >= 4u && x + 4u < panelW) {
            if (x < 8u) {
                cardCol = accent;
                cardAlpha = 0.98f;
            } else {
                cardCol = float3(0.10f, 0.17f, 0.25f);
                cardAlpha = 0.92f;
            }
        }
    }

    // MFG pills: "MFG : [AUTO] [2X] [3X] [4X] [5X] [6X]"
    if (compactMode == 0u && y >= 35u && y < 57u) {
        bool inModeBtn = false;
        uint mx0 = 0u, mx1 = 0u;
        if      (x >=  82u && x < 160u) { mx0 =  82u; mx1 = 160u; inModeBtn = true; }
        else if (x >= 166u && x < 220u) { mx0 = 166u; mx1 = 220u; inModeBtn = true; }
        else if (x >= 226u && x < 280u) { mx0 = 226u; mx1 = 280u; inModeBtn = true; }
        else if (x >= 286u && x < 340u) { mx0 = 286u; mx1 = 340u; inModeBtn = true; }
        else if (x >= 346u && x < 400u) { mx0 = 346u; mx1 = 400u; inModeBtn = true; }
        else if (x >= 406u && x < 460u) { mx0 = 406u; mx1 = 460u; inModeBtn = true; }
        if (inModeBtn) {
            bool onModeBdr = (x == mx0 || x + 1u == mx1 || y == 35u || y == 56u);
            cardCol = onModeBdr ? float3(0.28f, 0.40f, 0.54f) : float3(0.07f, 0.12f, 0.18f);
            cardAlpha = 0.92f;
        }
        uint pillX0 = (selectedMode == 0u) ? 82u
                    : ((selectedMode == 2u) ? 166u
                    : ((selectedMode == 3u) ? 226u
                    : ((selectedMode == 4u) ? 286u
                    : ((selectedMode == 5u) ? 346u : 406u))));
        uint pillW  = (selectedMode == 0u) ? 78u : 54u;
        uint pillX1 = pillX0 + pillW;
        if (x >= pillX0 && x < pillX1) {
            bool pb = (x == pillX0 || x + 1u == pillX1 || y == 35u || y == 56u);
            float3 ac = (selectedMode == 0u) ? float3(0.48f, 0.20f, 0.72f)
                      : ((selectedMode == 2u) ? float3(0.10f, 0.52f, 0.82f)
                      : ((selectedMode == 3u) ? float3(0.08f, 0.62f, 0.38f)
                      : ((selectedMode == 4u) ? float3(0.80f, 0.44f, 0.08f)
                      : ((selectedMode == 5u) ? float3(0.80f, 0.20f, 0.12f)
                                              : float3(0.76f, 0.12f, 0.44f)))));
            cardCol = pb ? float3(0.95f, 0.98f, 1.0f) : ac;
            cardAlpha = 0.96f;
        }
    }

    // MODE pills: "MODE: [100%] [75%] [50%]  NATIVE"
    if (compactMode == 0u && canScale && y >= 115u && y < 137u) {
        uint rx0 = 0u, rx1 = 0u, rIdx = 99u;
        if      (x >=  82u && x < 160u) { rx0 =  82u; rx1 = 160u; rIdx = 0u; }
        else if (x >= 166u && x < 232u) { rx0 = 166u; rx1 = 232u; rIdx = 1u; }
        else if (x >= 238u && x < 304u) { rx0 = 238u; rx1 = 304u; rIdx = 2u; }
        if (rIdx < 3u) {
            bool pb = (x == rx0 || x + 1u == rx1 || y == 115u || y == 136u);
            if (rIdx == scaleOpt) {
                float3 ac = (rIdx == 0u) ? float3(0.10f, 0.52f, 0.84f)
                          : ((rIdx == 1u) ? float3(0.08f, 0.62f, 0.38f)
                                          : float3(0.82f, 0.46f, 0.08f));
                cardCol = pb ? float3(0.96f, 0.99f, 1.0f) : ac;
                cardAlpha = 0.97f;
            } else {
                cardCol = pb ? float3(0.36f, 0.52f, 0.68f) : float3(0.08f, 0.14f, 0.21f);
                cardAlpha = 0.94f;
            }
        }
    }

    // OPT pills: "OPT : [DEPTH:OFF] [HALO:OFF] [AG:OFF]"
    if (compactMode == 0u && y >= (optRowY0 + 1u) && y < (optRowY0 + 23u)) {
        uint ox0 = 0u, ox1 = 0u, oIdx = 99u;
        if      (x >=  82u && x < 220u) { ox0 =  82u; ox1 = 220u; oIdx = 0u; }
        else if (x >= 226u && x < 352u) { ox0 = 226u; ox1 = 352u; oIdx = 1u; }
        else if (x >= 358u && x < 460u) { ox0 = 358u; ox1 = 460u; oIdx = 2u; }
        if (oIdx < 3u) {
            bool pb = (x == ox0 || x + 1u == ox1 || y == (optRowY0 + 1u) || y == (optRowY0 + 22u));
            bool isOn = (oIdx == 0u) ? depthOn : ((oIdx == 1u) ? fgGuardOn : antiGhostOn);
            bool isFoc = (oIdx == 0u && selectedRow == depthSel)
                      || (oIdx == 1u && selectedRow == fgGuardSel)
                      || (oIdx == 2u && selectedRow == agSel);
            if (isOn) {
                float3 ac = (oIdx == 0u) ? float3(0.08f, 0.56f, 0.72f)
                          : ((oIdx == 1u) ? float3(0.10f, 0.62f, 0.40f)
                                          : float3(0.76f, 0.42f, 0.10f));
                cardCol = pb ? (isFoc ? float3(1.0f, 1.0f, 1.0f) : accent) : ac;
                cardAlpha = 0.96f;
            } else {
                cardCol = pb ? (isFoc ? float3(0.95f, 0.98f, 1.0f) : float3(0.32f, 0.46f, 0.62f))
                             : float3(0.07f, 0.12f, 0.19f);
                cardAlpha = 0.94f;
            }
        }
    }

    // THEME pills: "THEME: [<]  CLASSIC  [>]  1/8 [SYNC]"
    if (compactMode == 0u && y >= (themeRowY0 + 1u) && y < (themeRowY0 + 23u)) {
        uint tx0 = 0u, tx1 = 0u, tPart = 0u;
        if      (x >=  94u && x < 136u) { tx0 =  94u; tx1 = 136u; tPart = 1u; }
        else if (x >= 140u && x < 258u) { tx0 = 140u; tx1 = 258u; tPart = 2u; }
        else if (x >= 262u && x < 304u) { tx0 = 262u; tx1 = 304u; tPart = 3u; }
        else if (x >= 370u && x < 448u) { tx0 = 370u; tx1 = 448u; tPart = 4u; }
        if (tPart > 0u) {
            bool pb = (x == tx0 || x + 1u == tx1 || y == (themeRowY0 + 1u) || y == (themeRowY0 + 22u));
            if (tPart == 2u) {
                cardCol = pb ? accent : float3(0.08f, 0.16f, 0.24f);
                cardAlpha = 0.95f;
            } else if (tPart == 4u) {
                cardCol = pb ? (themeSyncOn ? accent : float3(0.34f, 0.46f, 0.60f))
                             : (themeSyncOn ? float3(0.10f, 0.36f, 0.46f) : float3(0.07f, 0.12f, 0.18f));
                cardAlpha = 0.94f;
            } else {
                cardCol = pb ? float3(0.36f, 0.52f, 0.68f) : float3(0.07f, 0.13f, 0.20f);
                cardAlpha = 0.93f;
            }
        }
    }

    float3 baseBgC = (transferMode == 2u) ? min(max(dst.rgb, 0.0f), 2.5f) : dst.rgb;
    float3 outRgb = lerp(baseBgC, encodeOutput(cardCol), cardAlpha);

    uint rowIdx = 99u;
    uint rowY0 = 0u;
    uint charScale = 2u;
    uint startX = 14u;

    if (compactMode != 0u) {
        if (y >= 9u && y < 23u) { rowIdx = 0u; rowY0 = 9u; charScale = 2u; startX = 12u; }
    } else if (canScale) {
        if      (y >=   9u && y <  23u) { rowIdx =  0u; rowY0 =   9u; charScale = 2u; }
        else if (y >=  39u && y <  53u) { rowIdx =  1u; rowY0 =  39u; charScale = 2u; }
        else if (y >=  67u && y <  81u) { rowIdx =  2u; rowY0 =  67u; charScale = 2u; }
        else if (y >=  93u && y < 107u) { rowIdx =  3u; rowY0 =  93u; charScale = 2u; }
        else if (y >= 119u && y < 133u) { rowIdx =  4u; rowY0 = 119u; charScale = 2u; }
        else if (y >= 145u && y < 159u) { rowIdx =  5u; rowY0 = 145u; charScale = 2u; }
        else if (y >= 171u && y < 185u) { rowIdx =  6u; rowY0 = 171u; charScale = 2u; }
        else if (y >= 202u && y < 216u) { rowIdx =  7u; rowY0 = 202u; charScale = 2u; }
        else if (y >= 226u && y < 240u) { rowIdx =  8u; rowY0 = 226u; charScale = 2u; }
        else if (y >= 250u && y < 264u) { rowIdx =  9u; rowY0 = 250u; charScale = 2u; }
        else if (y >= 274u && y < 288u) { rowIdx = 10u; rowY0 = 274u; charScale = 2u; }
        else if (y >= 306u && y < 313u) { rowIdx = 11u; rowY0 = 306u; charScale = 1u; }
        else if (y >= 320u && y < 327u) { rowIdx = 12u; rowY0 = 320u; charScale = 1u; }
        else if (y >= 334u && y < 341u) { rowIdx = 13u; rowY0 = 334u; charScale = 1u; }
    } else {
        if      (y >=   9u && y <  23u) { rowIdx =  0u; rowY0 =   9u; charScale = 2u; }
        else if (y >=  39u && y <  53u) { rowIdx =  1u; rowY0 =  39u; charScale = 2u; }
        else if (y >=  67u && y <  81u) { rowIdx =  2u; rowY0 =  67u; charScale = 2u; }
        else if (y >=  93u && y < 107u) { rowIdx =  3u; rowY0 =  93u; charScale = 2u; }
        else if (y >= 119u && y < 133u) { rowIdx =  4u; rowY0 = 119u; charScale = 2u; }
        else if (y >= 145u && y < 159u) { rowIdx =  5u; rowY0 = 145u; charScale = 2u; }
        else if (y >= 176u && y < 190u) { rowIdx =  6u; rowY0 = 176u; charScale = 2u; }
        else if (y >= 200u && y < 214u) { rowIdx =  7u; rowY0 = 200u; charScale = 2u; }
        else if (y >= 224u && y < 238u) { rowIdx =  8u; rowY0 = 224u; charScale = 2u; }
        else if (y >= 248u && y < 262u) { rowIdx =  9u; rowY0 = 248u; charScale = 2u; }
        else if (y >= 280u && y < 287u) { rowIdx = 10u; rowY0 = 280u; charScale = 1u; }
        else if (y >= 294u && y < 301u) { rowIdx = 11u; rowY0 = 294u; charScale = 1u; }
        else if (y >= 308u && y < 315u) { rowIdx = 12u; rowY0 = 308u; charScale = 1u; }
    }

    uint optTextRow   = canScale ? 5u : 4u;
    uint themeTextRow = canScale ? 6u : 5u;
    uint helpRow0     = canScale ? 11u : 10u;
    uint botRow       = canScale ? 13u : 12u;
    if (rowIdx < numRows && x >= startX) {
        uint pitch = 6u * charScale;
        uint relX = x - startX;
        uint col = relX / pitch;
        uint subX = (relX % pitch) / charScale;
        uint subY = (y - rowY0) / charScale;
        if (col < 80u && subX < 5u && subY < 7u) {
            uint ch = getChar(rowIdx, col);
            if (sampleGlyph(ch, subX, subY)) {
                float3 textCol = float3(0.96f, 0.98f, 1.0f);
                if (compactMode == 0u && rowIdx == 0u) {
                    if (col < 16u) textCol = accent;
                    else textCol = canScale ? float3(0.92f, 0.97f, 1.00f) : float3(0.76f, 0.85f, 0.94f);
                } else if (compactMode == 0u && canScale && rowIdx == 4u && col >= 25u) {
                    textCol = (scaleOpt == 0u) ? float3(0.45f, 0.82f, 1.00f)
                            : ((scaleOpt == 1u) ? float3(0.35f, 0.96f, 0.65f)
                            : ((scaleOpt == 2u) ? float3(1.00f, 0.78f, 0.30f) : float3(0.82f, 0.88f, 0.94f)));
                } else if (compactMode == 0u && rowIdx == optTextRow) {
                    if (col >= 6u && col <= 16u)       textCol = depthOn ? float3(1.0f, 1.0f, 1.0f) : float3(0.76f, 0.84f, 0.92f);
                    else if (col >= 18u && col <= 27u) textCol = fgGuardOn ? float3(1.0f, 1.0f, 1.0f) : float3(0.76f, 0.84f, 0.92f);
                    else if (col >= 29u && col <= 36u) textCol = antiGhostOn ? float3(1.0f, 1.0f, 1.0f) : float3(0.76f, 0.84f, 0.92f);
                } else if (compactMode == 0u && rowIdx == themeTextRow) {
                    if (col >= 11u && col <= 19u)      textCol = accent;
                    else if (col >= 30u && col <= 35u) textCol = themeSyncOn ? float3(0.45f, 0.96f, 0.88f) : float3(0.68f, 0.76f, 0.86f);
                    else if (col >= 25u)               textCol = float3(0.72f, 0.80f, 0.88f);
                } else if (compactMode == 0u && rowIdx == botRow && col >= 56u) {
                    textCol = accent;
                } else if (compactMode == 0u && rowIdx >= helpRow0) {
                    bool hiHelp = (rowIdx == helpRow0) && ((canScale && selectedRow == 3u) || onOptRow || onSrRow || onThemeRow);
                    textCol = hiHelp ? accent : float3(0.72f, 0.80f, 0.88f);
                }
                outRgb = encodeOutput(textCol);
            }
        }
    }

    g_patch[tid.xy] = float4(outRgb, dst.a);
}
)HLSL";

    FILE* f = fopen(outHlsl.c_str(), "wb");
    if (!f || fwrite(hlsl.data(), 1, hlsl.size(), f) != hlsl.size() || fclose(f) != 0) {
        if (f) fclose(f);
        fprintf(stderr, "Failed to write %s\n", outHlsl.c_str());
        return 1;
    }

    std::string cmd = "\"" + dxcPath + "\" -T cs_6_6 -E main -O3 -Fo \"" + outDxbc + "\" \"" + outHlsl + "\"";
    STARTUPINFOA si = {}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back('\0');
    if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "CreateProcessA failed err=%lu\n", GetLastError());
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 1; GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (ec != 0) { fprintf(stderr, "DXC failed rc=%lu\n", ec); return 1; }

    FILE* bf = fopen(outDxbc.c_str(), "rb");
    if (!bf || fseek(bf, 0, SEEK_END) != 0) {
        if (bf) fclose(bf);
        fprintf(stderr, "Failed to open %s\n", outDxbc.c_str());
        return 1;
    }
    long sz = ftell(bf);
    if (sz <= 0 || fseek(bf, 0, SEEK_SET) != 0) {
        fclose(bf);
        fprintf(stderr, "Invalid compiled shader size in %s\n", outDxbc.c_str());
        return 1;
    }
    std::vector<uint8_t> bin((size_t)sz);
    if (fread(bin.data(), 1, (size_t)sz, bf) != (size_t)sz) {
        fclose(bf);
        fprintf(stderr, "Failed to read %s\n", outDxbc.c_str());
        return 1;
    }
    fclose(bf);

    FILE* hdr = fopen(outHdr.c_str(), "wb");
    if (!hdr) {
        fprintf(stderr, "Failed to open %s\n", outHdr.c_str());
        return 1;
    }
    fprintf(hdr, "#pragma once\n#include <cstdint>\n\nstatic const uint8_t k_mfg_overlay_cs[%zu] = {\n", bin.size());
    for (size_t i = 0; i < bin.size(); i++) {
        if (i % 16 == 0) fprintf(hdr, "    ");
        fprintf(hdr, "0x%02X%s", bin[i], (i + 1 < bin.size()) ? "," : "");
        if (i % 16 == 15 || i + 1 == bin.size()) fprintf(hdr, "\n");
    }
    fprintf(hdr, "};\n");
    if (ferror(hdr) || fclose(hdr) != 0) {
        fprintf(stderr, "Failed while writing %s\n", outHdr.c_str());
        return 1;
    }
    printf("Compiled pixel-perfect mfg_overlay_cs -> %zu bytes\n", bin.size());
    return 0;
}
