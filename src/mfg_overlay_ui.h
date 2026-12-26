// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Modern TrueType + Analytical-SDF In-Game UI Renderer for NoExcuse (noexcuse-fg)
// - Zero external dependencies: uses ONLY Windows gdi32!GetGlyphOutlineW (GGO_GRAY8_BITMAP, 65-level AA).
// - Preserves dynamic multiplier accent colors (DFG purple, 2X sky, 3X emerald, 4X amber, 5X red-orange, 6X magenta).
// - Renders 4 distinct modern UI layouts (FLUENT Glass, TACTICAL Esports, MINIMAL OLED, COMPACT Hero Deck)
//   plus sleek floating 1-line FPS HUD pills, producing straight-alpha RGBA8 for exact SDR / HDR10 PQ / scRGB compositing.

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>

namespace mfg {

// Modern layout themes (0 = saved CLASSIC pixel-shader HUD; 1..11 = TrueType modern UI layouts)
static constexpr int THEME_CLASSIC  = 0;
static constexpr int THEME_FLUENT   = 1;
static constexpr int THEME_TACTICAL = 2;
static constexpr int THEME_MINIMAL  = 3;
static constexpr int THEME_COMPACT  = 4;
static constexpr int THEME_VICE     = 5;
static constexpr int THEME_CRIMSON  = 6;
static constexpr int THEME_LIGHT    = 7;
static constexpr int THEME_AURORA   = 8;
static constexpr int THEME_EMERALD  = 9;
static constexpr int THEME_AMBER    = 10;
static constexpr int THEME_SAKURA   = 11;
static constexpr int OVERLAY_THEME_COUNT = 12;

static inline const char* overlayThemeIniName(int id) {
    switch (id) {
        case THEME_CLASSIC:  return "classic";
        case THEME_FLUENT:   return "fluent";
        case THEME_TACTICAL: return "tactical";
        case THEME_MINIMAL:  return "minimal";
        case THEME_COMPACT:  return "compact";
        case THEME_VICE:     return "vice";
        case THEME_CRIMSON:  return "crimson";
        case THEME_LIGHT:    return "light";
        case THEME_AURORA:   return "aurora";
        case THEME_EMERALD:  return "emerald";
        case THEME_AMBER:    return "amber";
        case THEME_SAKURA:   return "sakura";
        default:             return "vice";
    }
}

static inline const char* overlayThemeTitle(int id) {
    switch (id) {
        case THEME_CLASSIC:  return "Classic";
        case THEME_FLUENT:   return "Fluent Glass";
        case THEME_TACTICAL: return "Tactical HUD";
        case THEME_MINIMAL:  return "Minimal OLED";
        case THEME_COMPACT:  return "Compact Pro";
        case THEME_VICE:     return "Vice Sunset";
        case THEME_CRIMSON:  return "Crimson";
        case THEME_LIGHT:    return "Minimal Light";
        case THEME_AURORA:   return "Aurora Violet";
        case THEME_EMERALD:  return "Emerald Carbon";
        case THEME_AMBER:    return "Amber Forge";
        case THEME_SAKURA:   return "Sakura Dusk";
        default:             return "Vice Sunset";
    }
}

static inline const char* overlayThemeDisplay9(int id) {
    switch (id) {
        case THEME_CLASSIC:  return " CLASSIC ";
        case THEME_FLUENT:   return " FLUENT  ";
        case THEME_TACTICAL: return " TACTICAL";
        case THEME_MINIMAL:  return " MINIMAL ";
        case THEME_COMPACT:  return " COMPACT ";
        case THEME_VICE:     return "  VICE   ";
        case THEME_CRIMSON:  return " CRIMSON ";
        case THEME_LIGHT:    return "  LIGHT  ";
        case THEME_AURORA:   return " AURORA  ";
        case THEME_EMERALD:  return " EMERALD ";
        case THEME_AMBER:    return "  AMBER  ";
        case THEME_SAKURA:   return " SAKURA  ";
        default:             return "  VICE   ";
    }
}

static inline const char* overlayThemeTag(int id) {
    switch (id) {
        case THEME_CLASSIC:  return "SAVED";
        case THEME_FLUENT:   return "GLASS";
        case THEME_TACTICAL: return "HUD";
        case THEME_MINIMAL:  return "OLED";
        case THEME_COMPACT:  return "DECK";
        case THEME_VICE:     return "VI";
        case THEME_CRIMSON:  return "RED";
        case THEME_LIGHT:    return "DAY";
        case THEME_AURORA:   return "AUR";
        case THEME_EMERALD:  return "EMR";
        case THEME_AMBER:    return "AMB";
        case THEME_SAKURA:   return "SKR";
        default:             return "VI";
    }
}

static inline int parseOverlayTheme(const char* raw, int defVal = THEME_VICE) {
    if (!raw || !raw[0]) return defVal;
    while (*raw == ' ' || *raw == '\t') raw++;
    char buf[32] = {};
    size_t n = 0;
    while (raw[n] && raw[n] != ' ' && raw[n] != '\t' && raw[n] != '\r' && raw[n] != '\n' && raw[n] != ';' && n + 1 < sizeof(buf)) {
        char c = raw[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        buf[n++] = c;
    }
    buf[n] = '\0';
    if (n == 0) return defVal;
    if (strcmp(buf, "0") == 0 || strcmp(buf, "classic") == 0 || strcmp(buf, "original") == 0 || strcmp(buf, "retro") == 0) return THEME_CLASSIC;
    if (strcmp(buf, "1") == 0 || strcmp(buf, "fluent") == 0 || strcmp(buf, "glass") == 0 || strcmp(buf, "modern") == 0 || strcmp(buf, "obsidian") == 0) return THEME_FLUENT;
    if (strcmp(buf, "2") == 0 || strcmp(buf, "tactical") == 0 || strcmp(buf, "esports") == 0 || strcmp(buf, "hud") == 0) return THEME_TACTICAL;
    if (strcmp(buf, "3") == 0 || strcmp(buf, "minimal") == 0 || strcmp(buf, "oled") == 0 || strcmp(buf, "amoled") == 0 || strcmp(buf, "clean") == 0) return THEME_MINIMAL;
    if (strcmp(buf, "4") == 0 || strcmp(buf, "compact") == 0 || strcmp(buf, "deck") == 0 || strcmp(buf, "pro") == 0 || strcmp(buf, "hero") == 0) return THEME_COMPACT;
    if (strcmp(buf, "5") == 0 || strcmp(buf, "vice") == 0 || strcmp(buf, "gta6") == 0 || strcmp(buf, "gta") == 0 || strcmp(buf, "leonida") == 0 || strcmp(buf, "sunset") == 0 || strcmp(buf, "neon") == 0) return THEME_VICE;
    if (strcmp(buf, "6") == 0 || strcmp(buf, "crimson") == 0 || strcmp(buf, "ruby") == 0 || strcmp(buf, "red") == 0) return THEME_CRIMSON;
    if (strcmp(buf, "7") == 0 || strcmp(buf, "light") == 0 || strcmp(buf, "day") == 0 || strcmp(buf, "bright") == 0 || strcmp(buf, "paper") == 0) return THEME_LIGHT;
    if (strcmp(buf, "8") == 0 || strcmp(buf, "aurora") == 0) return THEME_AURORA;
    if (strcmp(buf, "9") == 0 || strcmp(buf, "emerald") == 0 || strcmp(buf, "matrix") == 0) return THEME_EMERALD;
    if (strcmp(buf, "10") == 0 || strcmp(buf, "amber") == 0 || strcmp(buf, "studio") == 0) return THEME_AMBER;
    if (strcmp(buf, "11") == 0 || strcmp(buf, "sakura") == 0 || strcmp(buf, "dusk") == 0) return THEME_SAKURA;
    return defVal;
}

// Versioned data-driven menu C ABI v1 shared with NoExcuse-SR (zero cross-repo header dependency)
static constexpr int NE_SR_MENU_MAX_ROWS = 6;

enum NoExcuseMenuRowKind : uint32_t {
    NE_MENU_KIND_SEGMENTS = 0, // 2..4 segmented pills (optLabels[0..optCount-1], activeOpt)
    NE_MENU_KIND_STEPPER  = 1, // [-] [valueText] [+] + optional [resetLabel]
    NE_MENU_KIND_TOGGLE   = 2, // [toggle switch] [valueText] (activeOpt: 0=Off, 1=On)
};

enum NoExcuseMenuAction : int32_t {
    NE_MENU_ACT_LEFT       = 0, // Left arrow or '-' button
    NE_MENU_ACT_RIGHT      = 1, // Right arrow or '+' button
    NE_MENU_ACT_ENTER      = 2, // Enter key, toggle click, or stepper value pill click (param=1 for click, 0 for key)
    NE_MENU_ACT_RESET      = 3, // Optional reset/Auto button click (STEPPER)
    NE_MENU_ACT_SELECT_OPT = 4, // Direct segmented pill click (param = option index 0..3)
    NE_MENU_ACT_DIGIT      = 5, // Digit key pressed (param = 0..9)
};

enum NoExcuseMenuAccent : uint8_t {
    NE_MENU_ACCENT_AUTO = 0, // Default (pink/cyan/gold per option)
    NE_MENU_ACCENT_PINK = 1,
    NE_MENU_ACCENT_CYAN = 2,
    NE_MENU_ACCENT_GOLD = 3,
};

struct NoExcuseMenuRowV1 {
    uint32_t structSize;        // sizeof(NoExcuseMenuRowV1) == 272
    uint32_t kind;              // NoExcuseMenuRowKind
    char     label[20];         // Left column label (e.g. "SR Mode", "RCAS")
    char     valueText[40];     // STEPPER center pill text or TOGGLE status text
    char     resetLabel[16];    // Optional STEPPER 4th button (e.g. "Auto"; empty = hidden)
    int32_t  optCount;          // SEGMENTS: 2..4
    int32_t  activeOpt;         // SEGMENTS: active pill idx; TOGGLE: 0/1; STEPPER: <0 auto, 0 off, >0 active
    char     optLabels[4][16];  // SEGMENTS: pill labels
    uint8_t  accent;            // NoExcuseMenuAccent
    uint8_t  resetActive;       // STEPPER: non-zero highlights reset button
    uint8_t  showToastOnChange; // Non-zero: FG shows brief toast when changed
    uint8_t  reserved;
    char     tooltip[112];      // Dynamic footer tooltip (may vary with hoverSub)
};
static_assert(sizeof(NoExcuseMenuRowV1) == 272, "NoExcuseMenuRowV1 ABI size mismatch");

struct UiRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool hit(int x, int y) const { return x1 > x0 && y1 > y0 && x >= x0 && x < x1 && y >= y0 && y < y1; }
};

struct UiHitMap {
    struct SrRowHit {
        uint32_t kind = 0;
        int      optCount = 0;
        UiRect   optPill[4];
        UiRect   dec;
        UiRect   val;
        UiRect   inc;
        UiRect   reset;
        UiRect   toggleRow;
    };
    UiRect   mfgPill[6];   // 0=DFG, 1=2X, 2=3X, 3=4X, 4=5X, 5=6X
    UiRect   vrrRow;
    UiRect   dfgRow;
    UiRect   dfgModePill;  // Right-side Adapt / Tier toggle pill on Auto row
    UiRect   modePill[3];  // 0=100%, 1=75%, 2=50%
    UiRect   depthRow;     // Depth-Aware Z-Occ toggle (cheap)
    UiRect   fgGuardRow;   // FG Guard / Head Protection toggle
    UiRect   antiGhostRow; // Anti-Ghost (Rotor/Hair 2X-6X) toggle
    UiRect   qcRow;        // QueueCut row bounds (hover tooltip)
    UiRect   qcPill[4];    // QueueCut segmented pills: 0=Off, 1=Auto, 2=Cons, 3=Aggr (empty when AL2 Active!)
    int      srRowCount = 0;
    SrRowHit srRows[NE_SR_MENU_MAX_ROWS];
    UiRect   themePrev;
    UiRect   themeNext;
    UiRect   themeSyncBtn;
    UiRect   llPill;       // QueueCut dropdown trigger pill (bottom of menu)
    UiRect   llDropOpt[4]; // QueueCut dropdown items: 0=Off, 1=Auto, 2=Conservative, 3=Aggressive
    UiRect   logBtn;
    UiRect   hdrBadge;
    UiRect   multBadge;
};

struct UiColor {
    float r, g, b;
    static UiColor rgb(uint8_t R, uint8_t G, uint8_t B) { return {R / 255.0f, G / 255.0f, B / 255.0f}; }
    static UiColor lerp(UiColor a, UiColor b, float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
    }
    UiColor mul(float s) const { return {std::clamp(r * s, 0.0f, 1.0f), std::clamp(g * s, 0.0f, 1.0f), std::clamp(b * s, 0.0f, 1.0f)}; }
};

struct ModernRenderParams {
    int   themeId = THEME_VICE;
    bool  themeSync = true;
    bool  compact = false;
    bool  fgActive = false;
    bool  canLiveScale = false;
    bool  isRdna4 = false;
    bool  isRdna3 = false;
    bool  isRdna2 = false;
    bool  telemetryEnabled = true;
    bool  benchRec = false;
    double benchSec = 0.0;
    int   selectedMode = 2;     // 0=DFG, 2..6
    int   activeMult = 2;
    int   selectedRow = 0;
    int   vrrMode = 1;          // 0=MAN, 1=AUTO, 2=OFF
    int   vrrManualHz = 144;
    int   effHz = 144;
    int   dispMonHz = 144;
    int   vrrOutInt = 139;
    bool  dfgAuto = true;
    int   dfgTargetFps = 180;
    bool  dfgAdaptive = true;
    float adaptiveRatio = 0.0f;
    bool  depthAware = false;   // false=v1.5.6 default, true=Z-buffer depth occlusion (cheap)
    bool  fgGuard = false;      // false=v1.5.6 default, true=bidirectional head/whip protection
    bool  antiGhost = false;    // false=off (0.00ms), true=opt-in 2X-6X rotor/hair anti-ghosting
    int   llMode = 1;           // 0=Off, 1=Auto (default), 2=Conservative, 3=Aggressive
    bool  al2Detected = false;  // true whenever native/proxy Anti-Lag 2 is active in-game (locks QueueCut Off!)
    bool  llActive = false;
    bool  llYieldedNative = false;
    int   llPath = 0;           // 0=Off, 1=NativeAL2, 2=Pxy, 3=Fence
    int   llAutoProfile = 2;    // 2=Conservative, 3=Aggressive-lean
    float llRenderLatMs = 0.0f;
    float llSleepMs = 0.0f;
    bool  qcHover = false;      // hovering QueueCut row
    bool  llDropdownOpen = false;
    int   llDropdownHover = -1;
    int               srRowCount = 0;
    NoExcuseMenuRowV1 srRows[NE_SR_MENU_MAX_ROWS] = {};
    int               srHoverRow = -1;
    int               srHoverSub = -1;
    bool  multHover = false;    // hovering top-right "Eff / Set" multiplier badge
    bool  hdrBadgeHover = false;// hovering top-right header backend badge
    bool  isTyping = false;
    int   typingVal = 0;
    int   liveScaleOpt = 0;     // 0=100%, 1=75%, 2=50%, 3=INI
    int   selRdna2Int8 = 3;
    float baseFps = 0.0f;
    float outFps = 0.0f;
    float baseMs = 0.0f;
    float outMs = 0.0f;
    float jitterMs = 0.0f;
    float mlfgGpuMs = 0.0f;
    float gpuUtilPct = 0.0f;
    int   hudStatus = 0;        // 0=OFF, 1=OK, 2=FALLBACK, 3=CHECK, 4=FIX (HUD-Fix)
    int   collectLogState = 0;
    bool  showLogToast = false;
    int   logFeedResult = 0; // 1=saving, 2=saved, 3=failed
    const char* logFeedFolder = "";
    bool  showBenchToast = false;
    int   benchFeedState = 0; // 1=started, 2=saved
    bool  showLiveProfToast = false;
    bool  showPackMissingToast = false;
    const char* archBadge = "";
    const char* modeTag = "";
    const char* menuKeyLabel = "HOME";
    const char* fpsKeyLabel = "PGUP";
};

class TrueTypeFont {
public:
    struct Glyph {
        int   w = 0, h = 0;
        int   offX = 0, offY = 0;
        int   advX = 0;
        std::vector<uint8_t> alpha; // 0..255 smooth AA coverage
    };

    bool init(const wchar_t* facePrimary, const wchar_t* faceFallback, int pxHeight, int weight) {
        release();
        HDC hdc = CreateCompatibleDC(nullptr);
        if (!hdc) return false;

        auto makeFont = [&](const wchar_t* face) -> HFONT {
            return CreateFontW(
                -pxHeight, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
        };

        HFONT hf = makeFont(facePrimary);
        HFONT old = hf ? (HFONT)SelectObject(hdc, hf) : nullptr;
        wchar_t actualFace[64] = {};
        if (hf) GetTextFaceW(hdc, 64, actualFace);
        if (!hf || (_wcsicmp(actualFace, facePrimary) != 0 && faceFallback && faceFallback[0])) {
            if (old) SelectObject(hdc, old);
            if (hf) DeleteObject(hf);
            hf = makeFont(faceFallback ? faceFallback : L"Segoe UI");
            old = hf ? (HFONT)SelectObject(hdc, hf) : nullptr;
        }
        if (!hf) { DeleteDC(hdc); return false; }

        TEXTMETRICW tm{};
        GetTextMetricsW(hdc, &tm);
        m_ascent = tm.tmAscent;
        m_lineH  = tm.tmHeight;

        MAT2 mat{};
        mat.eM11.value = 1;
        mat.eM22.value = 1;

        auto loadChar = [&](wchar_t ch, Glyph& dst) {
            GLYPHMETRICS gm{};
            DWORD bytes = GetGlyphOutlineW(hdc, (UINT)ch, GGO_GRAY8_BITMAP, &gm, 0, nullptr, &mat);
            if (bytes == GDI_ERROR) {
                dst.advX = pxHeight / 2;
                return;
            }
            dst.advX = gm.gmCellIncX;
            dst.offX = gm.gmptGlyphOrigin.x;
            dst.offY = m_ascent - gm.gmptGlyphOrigin.y;
            if (bytes == 0 || gm.gmBlackBoxX == 0 || gm.gmBlackBoxY == 0) {
                dst.w = 0; dst.h = 0;
                return;
            }
            std::vector<uint8_t> raw(bytes);
            if (GetGlyphOutlineW(hdc, (UINT)ch, GGO_GRAY8_BITMAP, &gm, bytes, raw.data(), &mat) == GDI_ERROR) {
                return;
            }
            dst.w = (int)gm.gmBlackBoxX;
            dst.h = (int)gm.gmBlackBoxY;
            const int stride = (dst.w + 3) & ~3;
            dst.alpha.resize((size_t)dst.w * (size_t)dst.h);
            for (int y = 0; y < dst.h; y++) {
                for (int x = 0; x < dst.w; x++) {
                    int v = raw[(size_t)y * (size_t)stride + (size_t)x]; // 0..64
                    if (v <= 0) {
                        dst.alpha[(size_t)y * (size_t)dst.w + (size_t)x] = 0;
                    } else if (v >= 64) {
                        dst.alpha[(size_t)y * (size_t)dst.w + (size_t)x] = 255;
                    } else {
                        // Subtle dark-mode stem lift (gamma 0.84) for crisp light-on-dark typography
                        float f = (float)v / 64.0f;
                        float lifted = powf(f, 0.84f);
                        dst.alpha[(size_t)y * (size_t)dst.w + (size_t)x] = (uint8_t)std::clamp((int)lroundf(lifted * 255.0f), 0, 255);
                    }
                }
            }
        };

        m_ascii.resize(96);
        for (int i = 0; i < 96; i++) loadChar((wchar_t)(32 + i), m_ascii[i]);
        loadChar(0x2192, m_symArrow);  // →
        loadChar(0x00D7, m_symTimes);  // ×
        loadChar(0x2022, m_symBullet); // •
        loadChar(0x2039, m_symPrev);   // ‹
        loadChar(0x203A, m_symNext);   // ›
        loadChar(0x25BE, m_symDown);   // ▾
        loadChar(0x25B4, m_symUp);     // ▴

        if (old) SelectObject(hdc, old);
        DeleteObject(hf);
        DeleteDC(hdc);
        m_ready = true;
        return true;
    }

    void release() {
        m_ascii.clear();
        m_ready = false;
    }

    bool ready() const { return m_ready; }
    int ascent() const { return m_ascent; }
    int lineHeight() const { return m_lineH; }

    // Supports tiny escape tokens in ASCII strings:
    //   \x01 = →, \x02 = ×, \x03 = •, \x04 = ‹, \x05 = ›, \x06 = ▾, \x07 = ▴
    const Glyph& getGlyph(unsigned char c) const {
        if (c == 1) return m_symArrow;
        if (c == 2) return m_symTimes;
        if (c == 3) return m_symBullet;
        if (c == 4) return m_symPrev;
        if (c == 5) return m_symNext;
        if (c == 6) return m_symDown;
        if (c == 7) return m_symUp;
        if (c >= 32 && c < 128 && !m_ascii.empty()) return m_ascii[c - 32];
        return m_ascii[0];
    }

    int measureWidth(const char* s) const {
        if (!m_ready || !s) return 0;
        int w = 0;
        for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
            w += getGlyph(*p).advX;
        }
        return w;
    }

private:
    bool m_ready = false;
    int  m_ascent = 12;
    int  m_lineH  = 16;
    std::vector<Glyph> m_ascii;
    Glyph m_symArrow, m_symTimes, m_symBullet, m_symPrev, m_symNext, m_symDown, m_symUp;
};

class ModernOverlayCanvas {
public:
    static constexpr int MAX_W = 512;
    static constexpr int MAX_H = 800;

    void ensureFonts() {
        if (m_fontsInit) return;
        m_fontsInit = true;
        // Fluent / Minimal / Compact typography: Segoe UI family
        m_segoeTitle.init (L"Segoe UI",          L"Arial",    20, FW_BOLD);
        m_segoeHero.init  (L"Segoe UI",          L"Arial",    24, FW_BOLD);
        m_segoeBody.init  (L"Segoe UI Semibold", L"Segoe UI", 14, FW_SEMIBOLD);
        m_segoeBold.init  (L"Segoe UI",          L"Arial",    15, FW_BOLD);
        m_segoeSmall.init (L"Segoe UI Semibold", L"Segoe UI", 12, FW_SEMIBOLD);
        m_segoeFooter.init(L"Segoe UI Semibold", L"Segoe UI", 12, FW_SEMIBOLD);
        m_segoeMicro.init (L"Segoe UI",          L"Arial",    11, FW_SEMIBOLD);
        // Tactical esports typography: Bahnschrift family
        m_bahnTitle.init  (L"Bahnschrift",       L"Segoe UI", 20, FW_BOLD);
        m_bahnBody.init   (L"Bahnschrift",       L"Segoe UI", 14, FW_SEMIBOLD);
        m_bahnBold.init   (L"Bahnschrift",       L"Segoe UI", 16, FW_BOLD);
        m_bahnSmall.init  (L"Bahnschrift",       L"Segoe UI", 12, FW_NORMAL);
        m_bahnFooter.init (L"Bahnschrift",       L"Segoe UI", 12, FW_SEMIBOLD);
        // Monospace tabular numbers for telemetry alignment
        m_monoBold.init   (L"Cascadia Mono",     L"Consolas", 16, FW_BOLD);
        m_monoMed.init    (L"Cascadia Mono",     L"Consolas", 13, FW_BOLD);
    }

    struct ThemeAccent {
        UiColor primary;       // Main bright theme accent (focus bars, toggles, borders, highlights)
        UiColor primaryFill;   // Saturated pill fill behind white text (MFG pills, EFF/SET badge, primary pills)
        UiColor secondary;     // Harmonious secondary theme accent (Mode / QueueCut / SR secondary pills)
        UiColor secondaryFill; // Saturated secondary pill fill behind white text
        UiColor tertiary;      // Harmonious tertiary accent (AL2 badge, secondary toggles, subtle highlights)
    };

    static ThemeAccent themeAccent(int themeId) {
        switch (themeId) {
            case THEME_VICE:
                return { UiColor::rgb(255, 68, 166),  UiColor::rgb(198, 34, 120),
                         UiColor::rgb(42, 226, 255),  UiColor::rgb(20, 146, 184),
                         UiColor::rgb(255, 174, 72) };
            case THEME_CRIMSON:
                return { UiColor::rgb(255, 71, 105),  UiColor::rgb(192, 30, 62),
                         UiColor::rgb(255, 112, 134), UiColor::rgb(156, 28, 56),
                         UiColor::rgb(255, 160, 82) };
            case THEME_LIGHT:
                return { UiColor::rgb(219, 39, 119),  UiColor::rgb(196, 26, 102),
                         UiColor::rgb(2, 132, 199),   UiColor::rgb(14, 116, 178),
                         UiColor::rgb(225, 29, 72) };
            case THEME_TACTICAL:
                return { UiColor::rgb(34, 211, 238),  UiColor::rgb(14, 128, 158),
                         UiColor::rgb(56, 189, 248),  UiColor::rgb(16, 108, 168),
                         UiColor::rgb(125, 211, 252) };
            case THEME_MINIMAL:
                return { UiColor::rgb(220, 228, 240), UiColor::rgb(74, 86, 106),
                         UiColor::rgb(164, 176, 196), UiColor::rgb(58, 68, 86),
                         UiColor::rgb(198, 210, 226) };
            case THEME_COMPACT:
                return { UiColor::rgb(96, 165, 250),  UiColor::rgb(36, 102, 224),
                         UiColor::rgb(56, 189, 248),  UiColor::rgb(18, 120, 196),
                         UiColor::rgb(129, 140, 248) };
            case THEME_AURORA:
                return { UiColor::rgb(167, 139, 250), UiColor::rgb(108, 56, 212),
                         UiColor::rgb(96, 165, 250),  UiColor::rgb(56, 92, 206),
                         UiColor::rgb(196, 181, 253) };
            case THEME_EMERALD:
                return { UiColor::rgb(52, 211, 153),  UiColor::rgb(14, 138, 96),
                         UiColor::rgb(45, 212, 191),  UiColor::rgb(16, 130, 118),
                         UiColor::rgb(110, 231, 183) };
            case THEME_AMBER:
                return { UiColor::rgb(251, 191, 36),  UiColor::rgb(186, 102, 12),
                         UiColor::rgb(251, 146, 60),  UiColor::rgb(168, 72, 18),
                         UiColor::rgb(252, 214, 96) };
            case THEME_SAKURA:
                return { UiColor::rgb(244, 114, 182), UiColor::rgb(186, 52, 122),
                         UiColor::rgb(232, 121, 249), UiColor::rgb(148, 44, 166),
                         UiColor::rgb(249, 168, 212) };
            default: // THEME_FLUENT
                return { UiColor::rgb(56, 189, 248),  UiColor::rgb(18, 124, 206),
                         UiColor::rgb(96, 165, 250),  UiColor::rgb(34, 96, 212),
                         UiColor::rgb(147, 197, 253) };
        }
    }

    static const char* hudStatusShort(int st) {
        switch (st) {
            case 1:  return "HUD OK";
            case 2:  return "HUD FBCK";
            case 3:  return "HUD CHK";
            case 4:  return "HUD FIX";
            default: return "HUD OFF";
        }
    }

    static UiColor hudStatusColor(int st, UiColor txtDim, const ThemeAccent& ta) {
        switch (st) {
            case 1:  return ta.primary;
            case 2:  return ta.tertiary;
            case 4:  return ta.secondary;
            case 3:  return UiColor::lerp(txtDim, ta.primary, 0.35f);
            default: return txtDim;
        }
    }

    // Renders the requested modern theme into `m_rgba` (straight-alpha RGBA8, pw x ph) and populates `hitMap`.
    // When `statsOnly == true` and a matching static backdrop is cached, ONLY re-renders & returns the
    // dirty telemetry band `[outDirtyY0, outDirtyY1)` (< 0.05 ms CPU, zero Present-thread stutter!).
    void render(const ModernRenderParams& p, UINT& outW, UINT& outH, UiHitMap& hitMap,
                bool statsOnly, UINT& outDirtyY0, UINT& outDirtyY1,
                UINT* outHdrDirtyY0 = nullptr, UINT* outHdrDirtyY1 = nullptr) {
        if (outHdrDirtyY0) *outHdrDirtyY0 = 0;
        if (outHdrDirtyY1) *outHdrDirtyY1 = 0;
        ensureFonts();
        ensureUnpremulLut();

        const ThemeAccent ta = themeAccent(p.themeId);
        const UiColor acc  = ta.primary;
        const UiColor accF = ta.primaryFill;

        if (p.compact) {
            hitMap = UiHitMap{};
            m_staticReady = false;
            renderCompact(p, ta, outW, outH);
            outDirtyY0 = 0;
            outDirtyY1 = outH;
            return;
        }

        const bool isTact    = (p.themeId == THEME_TACTICAL);
        const bool isMin     = (p.themeId == THEME_MINIMAL);
        const bool isCmp     = (p.themeId == THEME_COMPACT);
        const bool isVice    = (p.themeId == THEME_VICE);
        const bool isCrim    = (p.themeId == THEME_CRIMSON);
        const bool isLight   = (p.themeId == THEME_LIGHT);
        const bool isAurora  = (p.themeId == THEME_AURORA);
        const bool isEmerald = (p.themeId == THEME_EMERALD);
        const bool isAmber   = (p.themeId == THEME_AMBER);
        const bool isSakura  = (p.themeId == THEME_SAKURA);
        // Unified modern Hero-Top layout (Compact Pro / Vice Sunset design language) for ALL modern themes!
        const bool isHeroTop = true;

        const int pw = isVice ? 506 : 496;
        int ph = isVice ? (p.canLiveScale ? 474 : 444) : (p.canLiveScale ? 462 : 432);
        const int srCount = std::clamp(p.srRowCount, 0, NE_SR_MENU_MAX_ROWS);
        ph += srCount * 32;
        outW = (UINT)pw;
        outH = (UINT)ph;

        const TrueTypeFont& fTitle  = isTact ? m_bahnTitle  : m_segoeTitle;
        const TrueTypeFont& fBody   = isTact ? m_bahnBody   : m_segoeBody;
        const TrueTypeFont& fBold   = isTact ? m_bahnBold   : m_segoeBold;
        const TrueTypeFont& fSmall  = isTact ? m_bahnSmall  : m_segoeSmall;
        const TrueTypeFont& fFooter = isTact ? m_bahnFooter : m_segoeFooter;
        const TrueTypeFont& fMicro  = m_segoeMicro;
        const TrueTypeFont& fNum    = isTact ? m_bahnBold   : m_monoBold;

        // Palette by layout style (all keep multiplier `acc` as live reactive accent!)
        UiColor bgTop, bgBot, hdrTop, hdrBot, cardBg, cardRim, trackBg, pillBg, pillRim, txtMain, txtMuted, txtDim, txtFooter, txtFooterSub;
        float bgAlpha = 0.91f;
        float cardRad = 13.0f;

        const UiColor vicePink = UiColor::rgb(255, 68, 166);
        const UiColor viceCyan = UiColor::rgb(42, 226, 255);
        const UiColor viceGold = UiColor::rgb(255, 174, 72);
        const UiColor crimRed  = UiColor::rgb(255, 71, 105);
        const UiColor crimAmb  = UiColor::rgb(255, 160, 82);
        const UiColor lightMag = UiColor::rgb(219, 39, 119);
        const UiColor lightSky = UiColor::rgb(2, 132, 199);

        if (isVice) {
            bgTop        = UiColor::rgb(20, 10, 32);
            bgBot        = UiColor::rgb(36, 13, 42);
            hdrTop       = UiColor::rgb(56, 17, 60);
            hdrBot       = UiColor::rgb(27, 11, 39);
            cardBg       = UiColor::rgb(31, 15, 46);
            cardRim      = UiColor::rgb(116, 52, 122);
            trackBg      = UiColor::rgb(15, 7, 25);
            pillBg       = UiColor::rgb(44, 20, 62);
            pillRim      = UiColor::rgb(142, 62, 144);
            txtMain      = UiColor::rgb(255, 248, 254);
            txtMuted     = UiColor::rgb(218, 184, 226);
            txtDim       = UiColor::rgb(180, 142, 194);
            txtFooter    = UiColor::rgb(236, 214, 244);
            txtFooterSub = UiColor::rgb(218, 190, 228);
            bgAlpha      = 0.92f;
            cardRad      = 14.0f;
        } else if (isCrim) {
            bgTop        = UiColor::rgb(22, 10, 14);
            bgBot        = UiColor::rgb(36, 12, 19);
            hdrTop       = UiColor::rgb(54, 16, 26);
            hdrBot       = UiColor::rgb(28, 10, 16);
            cardBg       = UiColor::rgb(34, 15, 21);
            cardRim      = UiColor::rgb(126, 46, 62);
            trackBg      = UiColor::rgb(16, 7, 10);
            pillBg       = UiColor::rgb(48, 19, 28);
            pillRim      = UiColor::rgb(152, 56, 76);
            txtMain      = UiColor::rgb(255, 245, 246);
            txtMuted     = UiColor::rgb(214, 174, 182);
            txtDim       = UiColor::rgb(168, 124, 134);
            txtFooter    = UiColor::rgb(238, 204, 212);
            txtFooterSub = UiColor::rgb(210, 170, 180);
            bgAlpha      = 0.93f;
            cardRad      = 13.0f;
        } else if (isLight) {
            bgTop        = UiColor::rgb(244, 247, 253);
            bgBot        = UiColor::rgb(230, 236, 248);
            hdrTop       = UiColor::rgb(252, 253, 255);
            hdrBot       = UiColor::rgb(236, 241, 251);
            cardBg       = UiColor::rgb(255, 255, 255);
            cardRim      = UiColor::rgb(196, 206, 224);
            trackBg      = UiColor::rgb(220, 227, 240);
            pillBg       = UiColor::rgb(242, 245, 252);
            pillRim      = UiColor::rgb(178, 190, 214);
            txtMain      = UiColor::rgb(21, 25, 43);
            txtMuted     = UiColor::rgb(75, 85, 117);
            txtDim       = UiColor::rgb(108, 118, 148);
            txtFooter    = UiColor::rgb(46, 56, 86);
            txtFooterSub = UiColor::rgb(82, 92, 124);
            bgAlpha      = 0.94f;
            cardRad      = 14.0f;
        } else if (isTact) {
            bgTop        = UiColor::rgb(12, 15, 20);
            bgBot        = UiColor::rgb(17, 21, 29);
            hdrTop       = UiColor::rgb(20, 26, 36);
            hdrBot       = UiColor::rgb(14, 18, 25);
            cardBg       = UiColor::rgb(18, 23, 32);
            cardRim      = UiColor::rgb(46, 58, 76);
            trackBg      = UiColor::rgb(10, 13, 18);
            pillBg       = UiColor::rgb(24, 30, 42);
            pillRim      = UiColor::rgb(52, 66, 86);
            txtMain      = UiColor::rgb(244, 248, 255);
            txtMuted     = UiColor::rgb(162, 178, 200);
            txtDim       = UiColor::rgb(126, 142, 164);
            txtFooter    = UiColor::rgb(206, 218, 234);
            txtFooterSub = UiColor::rgb(184, 198, 218);
            bgAlpha      = 0.93f;
            cardRad      = 10.0f;
        } else if (isMin) {
            bgTop        = UiColor::rgb(7, 8, 11);
            bgBot        = UiColor::rgb(10, 11, 15);
            hdrTop       = UiColor::rgb(7, 8, 11);
            hdrBot       = UiColor::rgb(9, 10, 14);
            cardBg       = UiColor::rgb(14, 16, 22);
            cardRim      = UiColor::rgb(36, 40, 50);
            trackBg      = UiColor::rgb(12, 14, 19);
            pillBg       = UiColor::rgb(20, 23, 31);
            pillRim      = UiColor::rgb(44, 49, 62);
            txtMain      = UiColor::rgb(248, 249, 252);
            txtMuted     = UiColor::rgb(160, 168, 182);
            txtDim       = UiColor::rgb(124, 132, 148);
            txtFooter    = UiColor::rgb(204, 212, 224);
            txtFooterSub = UiColor::rgb(182, 190, 204);
            bgAlpha      = 0.95f;
            cardRad      = 12.0f;
        } else if (isAurora) {
            bgTop        = UiColor::rgb(9, 13, 24);
            bgBot        = UiColor::rgb(13, 20, 38);
            hdrTop       = UiColor::rgb(18, 28, 52);
            hdrBot       = UiColor::rgb(12, 18, 34);
            cardBg       = UiColor::rgb(17, 25, 44);
            cardRim      = UiColor::rgb(64, 92, 152);
            trackBg      = UiColor::rgb(8, 12, 22);
            pillBg       = UiColor::rgb(24, 36, 62);
            pillRim      = UiColor::rgb(92, 128, 200);
            txtMain      = UiColor::rgb(242, 248, 255);
            txtMuted     = UiColor::rgb(154, 182, 214);
            txtDim       = UiColor::rgb(114, 142, 178);
            txtFooter    = UiColor::rgb(206, 224, 248);
            txtFooterSub = UiColor::rgb(168, 192, 224);
            bgAlpha      = 0.93f;
            cardRad      = 14.0f;
        } else if (isEmerald) {
            bgTop        = UiColor::rgb(7, 15, 13);
            bgBot        = UiColor::rgb(11, 24, 20);
            hdrTop       = UiColor::rgb(16, 36, 30);
            hdrBot       = UiColor::rgb(10, 22, 18);
            cardBg       = UiColor::rgb(14, 30, 25);
            cardRim      = UiColor::rgb(42, 108, 86);
            trackBg      = UiColor::rgb(6, 12, 10);
            pillBg       = UiColor::rgb(20, 42, 35);
            pillRim      = UiColor::rgb(56, 138, 110);
            txtMain      = UiColor::rgb(240, 255, 248);
            txtMuted     = UiColor::rgb(142, 196, 176);
            txtDim       = UiColor::rgb(104, 152, 134);
            txtFooter    = UiColor::rgb(198, 236, 220);
            txtFooterSub = UiColor::rgb(156, 204, 186);
            bgAlpha      = 0.93f;
            cardRad      = 13.0f;
        } else if (isAmber) {
            bgTop        = UiColor::rgb(18, 14, 10);
            bgBot        = UiColor::rgb(29, 22, 15);
            hdrTop       = UiColor::rgb(44, 32, 20);
            hdrBot       = UiColor::rgb(24, 18, 12);
            cardBg       = UiColor::rgb(33, 25, 17);
            cardRim      = UiColor::rgb(118, 86, 48);
            trackBg      = UiColor::rgb(14, 11, 8);
            pillBg       = UiColor::rgb(46, 34, 22);
            pillRim      = UiColor::rgb(148, 108, 60);
            txtMain      = UiColor::rgb(255, 248, 238);
            txtMuted     = UiColor::rgb(206, 182, 154);
            txtDim       = UiColor::rgb(162, 138, 112);
            txtFooter    = UiColor::rgb(238, 218, 192);
            txtFooterSub = UiColor::rgb(206, 182, 154);
            bgAlpha      = 0.93f;
            cardRad      = 13.0f;
        } else if (isSakura) {
            bgTop        = UiColor::rgb(21, 13, 23);
            bgBot        = UiColor::rgb(35, 19, 36);
            hdrTop       = UiColor::rgb(52, 26, 52);
            hdrBot       = UiColor::rgb(28, 16, 30);
            cardBg       = UiColor::rgb(38, 22, 42);
            cardRim      = UiColor::rgb(138, 76, 132);
            trackBg      = UiColor::rgb(16, 10, 18);
            pillBg       = UiColor::rgb(52, 30, 56);
            pillRim      = UiColor::rgb(168, 94, 158);
            txtMain      = UiColor::rgb(255, 244, 252);
            txtMuted     = UiColor::rgb(214, 176, 206);
            txtDim       = UiColor::rgb(172, 134, 164);
            txtFooter    = UiColor::rgb(238, 206, 232);
            txtFooterSub = UiColor::rgb(210, 176, 204);
            bgAlpha      = 0.93f;
            cardRad      = 14.0f;
        } else if (isCmp) {
            bgTop        = UiColor::rgb(13, 16, 24);
            bgBot        = UiColor::rgb(19, 24, 36);
            hdrTop       = UiColor::rgb(22, 28, 42);
            hdrBot       = UiColor::rgb(15, 20, 30);
            cardBg       = UiColor::rgb(20, 26, 39);
            cardRim      = UiColor::rgb(50, 62, 84);
            trackBg      = UiColor::rgb(11, 14, 22);
            pillBg       = UiColor::rgb(25, 32, 47);
            pillRim      = UiColor::rgb(54, 68, 92);
            txtMain      = UiColor::rgb(245, 248, 255);
            txtMuted     = UiColor::rgb(166, 182, 206);
            txtDim       = UiColor::rgb(130, 146, 170);
            txtFooter    = UiColor::rgb(208, 220, 238);
            txtFooterSub = UiColor::rgb(186, 200, 220);
            bgAlpha      = 0.92f;
            cardRad      = 14.0f;
        } else {
            bgTop        = UiColor::rgb(14, 18, 26);
            bgBot        = UiColor::rgb(20, 26, 38);
            hdrTop       = UiColor::rgb(24, 32, 46);
            hdrBot       = UiColor::rgb(16, 22, 33);
            cardBg       = UiColor::rgb(22, 29, 43);
            cardRim      = UiColor::rgb(52, 66, 88);
            trackBg      = UiColor::rgb(11, 15, 22);
            pillBg       = UiColor::rgb(26, 34, 50);
            pillRim      = UiColor::rgb(56, 72, 96);
            txtMain      = UiColor::rgb(244, 248, 255);
            txtMuted     = UiColor::rgb(168, 184, 208);
            txtDim       = UiColor::rgb(130, 146, 170);
            txtFooter    = UiColor::rgb(210, 222, 240);
            txtFooterSub = UiColor::rgb(188, 202, 222);
            bgAlpha      = 0.91f;
            cardRad      = 14.0f;
        }

        const float pad = 4.0f;
        const float x0 = pad, y0 = pad, x1 = (float)pw - pad, y1 = (float)ph - pad;
        const int rowH = 29;
        const int rowGap = 3;
        const int lblX = (int)x0 + 18;
        const int ctrlX = (int)x0 + 82;
        const int ctrlRight = (int)x1 - 14;
        const int depthRowIdx     = p.canLiveScale ? 4 : 3;
        const int fgGuardRowIdx   = p.canLiveScale ? 5 : 4;
        const int antiGhostRowIdx = fgGuardRowIdx + 1;
        const int qcRowIdx        = antiGhostRowIdx + 1;
        const int srRowBase       = qcRowIdx + 1;
        const int themeRowIdx     = srRowBase + srCount;

        // Fast path: if only live telemetry stats (and/or the 1Hz REC timer pill) changed AND we have a cached
        // static backdrop, restore ONLY the dirty rows from `m_staticPremul` and redraw ONLY the live numbers (~0.08 ms CPU!).
        const bool canUseFastStats = statsOnly && m_staticReady && m_w == pw && m_h == ph && m_teleY1 > m_teleY0;
        if (!canUseFastStats) {
            hitMap = UiHitMap{};
            beginCanvas(pw, ph);

            // 1. Floating drop shadow + main card surface
            if (isTact) {
                drawDropShadow(x0, y0, x1, y1, 8.0f, 4.0f, 0.46f);
                fillChamferedRect(x0, y0, x1, y1, 10.0f, bgTop, bgBot, bgAlpha);
                fillChamferedRect(x0, y0, x1, y0 + 38.0f, 10.0f, hdrTop, hdrBot, 0.94f, true, false);
                fillRoundedRect(x0 + 14.0f, y0 + 1.0f, x1 - 14.0f, y0 + 3.5f, 1.2f, acc, acc, 0.96f);
                strokeChamferedRect(x0, y0, x1, y1, 10.0f, 1.25f, UiColor::lerp(cardRim, acc, 0.55f), cardRim, 0.90f);
            } else if (isVice) {
                drawDropShadow(x0, y0, x1, y1, cardRad, 5.0f, 0.52f);
                fillRoundedRect(x0, y0, x1, y1, cardRad, bgTop, bgBot, bgAlpha);
                fillRoundedRectClippedTop(x0, y0, x1, y0 + 38.0f, cardRad, hdrTop, hdrBot, 0.95f);
                drawAmbientGlow(x0 + 95.0f, y0 + 18.0f, 145.0f, 34.0f, vicePink, 0.24f);
                drawAmbientGlow(x1 - 90.0f, y0 + 18.0f, 130.0f, 30.0f, viceCyan, 0.18f);
                drawAmbientGlow(x1 - 74.0f, y1 - 82.0f, 130.0f, 66.0f, vicePink, 0.14f);
                drawAmbientGlow(x1 - 52.0f, y1 - 36.0f, 110.0f, 44.0f, viceCyan, 0.11f);
                // Subtle translucent Vice City palm-bay horizon accent in lower-right open area (never obscures text!)
                drawDivider(x1 - 126.0f, x1 - 18.0f, y1 - 66.0f, vicePink, 0.24f);
                drawDivider(x1 - 102.0f, x1 - 18.0f, y1 - 61.0f, viceCyan, 0.18f);
                // Iconic Vice Sunset 3-stop neon horizon bar across the top rim (gold -> hot pink -> cyan)
                const float bx0 = x0 + 16.0f, bx1 = x1 - 16.0f, by0 = y0 + 1.2f, by1 = y0 + 3.6f;
                const int steps = 24;
                const float sw = (bx1 - bx0) / (float)steps;
                for (int si = 0; si < steps; ++si) {
                    float f0 = ((float)si + 0.5f) / (float)steps;
                    UiColor sc = (f0 < 0.5f) ? UiColor::lerp(viceGold, vicePink, f0 * 2.0f)
                                             : UiColor::lerp(vicePink, viceCyan, (f0 - 0.5f) * 2.0f);
                    fillRoundedRect(bx0 + si * sw, by0, bx0 + (si + 1) * sw + 0.6f, by1, 0.8f, sc, sc, 0.98f);
                }
                strokeRoundedRect(x0, y0, x1, y1, cardRad, 1.45f, UiColor::lerp(vicePink, viceGold, 0.22f), UiColor::lerp(viceCyan, vicePink, 0.28f), 0.92f);
            } else if (isCrim) {
                drawDropShadow(x0, y0, x1, y1, cardRad, 5.0f, 0.52f);
                fillRoundedRect(x0, y0, x1, y1, cardRad, bgTop, bgBot, bgAlpha);
                fillRoundedRectClippedTop(x0, y0, x1, y0 + 38.0f, cardRad, hdrTop, hdrBot, 0.95f);
                drawAmbientGlow(x0 + 90.0f, y0 + 18.0f, 140.0f, 32.0f, crimRed, 0.24f);
                drawAmbientGlow(x1 - 80.0f, y0 + 18.0f, 110.0f, 26.0f, crimAmb, 0.14f);
                fillRoundedRect(x0 + 16.0f, y0 + 1.2f, x1 - 16.0f, y0 + 3.4f, 0.8f, crimRed, crimAmb, 0.96f);
                strokeRoundedRect(x0, y0, x1, y1, cardRad, 1.35f, UiColor::lerp(cardRim, crimRed, 0.65f), UiColor::lerp(cardRim, crimAmb, 0.35f), 0.92f);
            } else if (isLight) {
                drawDropShadow(x0, y0, x1, y1, cardRad, 4.0f, 0.22f);
                fillRoundedRect(x0, y0, x1, y1, cardRad, bgTop, bgBot, bgAlpha);
                fillRoundedRectClippedTop(x0, y0, x1, y0 + 38.0f, cardRad, hdrTop, hdrBot, 0.96f);
                drawAmbientGlow(x0 + 80.0f, y0 + 18.0f, 120.0f, 26.0f, lightMag, 0.08f);
                fillRoundedRect(x0 + 16.0f, y0 + 1.2f, x1 - 16.0f, y0 + 3.2f, 0.8f, lightMag, lightSky, 0.90f);
                strokeRoundedRect(x0, y0, x1, y1, cardRad, 1.25f, UiColor::lerp(cardRim, lightMag, 0.35f), cardRim, 0.92f);
            } else {
                drawDropShadow(x0, y0, x1, y1, cardRad, 4.0f, isMin ? 0.50f : 0.44f);
                fillRoundedRect(x0, y0, x1, y1, cardRad, bgTop, bgBot, bgAlpha);
                if (!isMin) {
                    fillRoundedRectClippedTop(x0, y0, x1, y0 + 38.0f, cardRad, hdrTop, hdrBot, 0.93f);
                    drawAmbientGlow(x0 + 70.0f, y0 + 18.0f, 115.0f, 28.0f, acc, 0.14f);
                } else {
                    fillRoundedRect(x0 + 12.0f, y0 + 11.0f, x0 + 15.0f, y0 + 29.0f, 1.5f, acc, acc, 0.98f);
                }
                UiColor rimTop = isMin ? UiColor::lerp(cardRim, acc, 0.30f) : UiColor::lerp(cardRim, acc, 0.62f);
                UiColor rimBot = isMin ? cardRim : UiColor::lerp(cardRim, bgBot, 0.35f);
                strokeRoundedRect(x0, y0, x1, y1, cardRad, isMin ? 1.1f : 1.35f, rimTop, rimBot, 0.90f);
            }

            // 2. Header row: Bold "NoExcuse" + optional live REC pill (drawn dynamically after static snapshot!) + right arch badge
            const int titleX = isMin ? (int)x0 + 22 : (int)x0 + 16;
            if (isVice) {
                drawText(fTitle, titleX + 1, (int)y0 + 10, "NoExcuse", vicePink, 0.42f);
                drawText(fTitle, titleX,     (int)y0 + 9,  "NoExcuse", UiColor::rgb(255, 246, 252), 1.0f);
            } else if (isCrim) {
                drawText(fTitle, titleX + 1, (int)y0 + 10, "NoExcuse", crimRed, 0.38f);
                drawText(fTitle, titleX,     (int)y0 + 9,  "NoExcuse", txtMain, 1.0f);
            } else if (isLight) {
                drawText(fTitle, titleX,     (int)y0 + 9,  "NoExcuse", UiColor::lerp(txtMain, lightMag, 0.35f), 1.0f);
            } else {
                UiColor titleCol = isMin ? txtMain : UiColor::lerp(txtMain, acc, 0.45f);
                drawText(fTitle, titleX, (int)y0 + 9, "NoExcuse", titleCol, 1.0f);
            }
            const int afterTitleX = titleX + fTitle.measureWidth("NoExcuse") + 8;
            m_recX = afterTitleX;
            m_recY0 = std::max(0, (int)y0 + 10);
            m_recY1 = std::min(ph, (int)y0 + 29);
            m_lastRecSec = -1;
            if (!p.benchRec && !isHeroTop) {
                drawText(fMicro, afterTitleX, (int)y0 + 15, "MFG", txtDim, 0.95f);
            }

            if (p.archBadge && p.archBadge[0]) {
                const int bw = fSmall.measureWidth(p.archBadge) + 28;
                const int bx1 = (int)x1 - 12;
                const int bx0 = bx1 - bw;
                const int by0 = (int)y0 + 8;
                const int by1 = by0 + 22;
                hitMap.hdrBadge = {bx0, by0, bx1, by1};
                UiColor dotCol = isVice ? viceCyan : ta.primary;
                fillRoundedRect((float)bx0, (float)by0, (float)bx1, (float)by1, 11.0f, pillBg.mul(1.08f), pillBg.mul(0.88f), 0.95f);
                strokeRoundedRect((float)bx0, (float)by0, (float)bx1, (float)by1, 11.0f, 1.1f, UiColor::lerp(pillRim, dotCol, 0.65f), UiColor::lerp(pillRim, ta.secondary, 0.40f), 0.92f);
                fillCircle((float)(bx0 + 10), (float)(by0 + 11), 3.2f, dotCol, 1.0f);
                drawText(fSmall, bx0 + 18, by0 + 4, p.archBadge, txtMain, 0.96f);
            }

            if (isVice) {
                // Smooth sunset horizon divider (gold -> hot pink -> electric cyan)
                const float dx0 = x0 + 12.0f, dx1 = x1 - 12.0f;
                const int dSteps = 20;
                const float dsw = (dx1 - dx0) / (float)dSteps;
                for (int si = 0; si < dSteps; ++si) {
                    float f0 = ((float)si + 0.5f) / (float)dSteps;
                    UiColor sc = (f0 < 0.5f) ? UiColor::lerp(viceGold, vicePink, f0 * 2.0f)
                                             : UiColor::lerp(vicePink, viceCyan, (f0 - 0.5f) * 2.0f);
                    drawDivider(dx0 + si * dsw, dx0 + (si + 1) * dsw + 0.5f, y0 + 39.0f, sc, 0.52f);
                }
            } else {
                drawDivider(x0 + 12.0f, x1 - 12.0f, y0 + 39.0f, isMin ? cardRim : UiColor::lerp(cardRim, acc, 0.25f), isMin ? 0.55f : 0.65f);
            }

            int curY = (int)y0 + 44;

            // 3. COMPACT PRO & VICE SUNSET static Hero FPS container (big FPS readout at top!)
            if (isHeroTop) {
                const int hx0 = (int)x0 + 12, hx1 = (int)x1 - 12, hy0 = curY, hy1 = curY + (isVice ? 64 : 52);
                if (isVice) {
                    drawViceHeroBanner(hx0, hy0, hx1, hy1, 11.0f, viceGold, vicePink, viceCyan);
                } else {
                    fillRoundedRect((float)hx0, (float)hy0, (float)hx1, (float)hy1, 10.0f,
                        UiColor::lerp(cardBg, accF, 0.16f), cardBg, 0.96f);
                    strokeRoundedRect((float)hx0, (float)hy0, (float)hx1, (float)hy1, 10.0f, 1.1f,
                        UiColor::lerp(cardRim, acc, 0.45f), cardRim, 0.85f);
                }
                m_teleY0 = hy0;
                m_teleY1 = hy1;
                curY = hy1 + 8;
            }

            auto drawRowFocus = [&](int rowIdx, int ry) {
                if (p.selectedRow != rowIdx) return;
                if (isVice) {
                    UiColor hlL = UiColor::rgb(68, 22, 76);
                    UiColor hlR = UiColor::rgb(34, 13, 48);
                    fillRoundedRect(x0 + 8.0f, (float)ry, x1 - 8.0f, (float)(ry + rowH), 7.0f, hlL, hlR, 0.92f);
                    strokeRoundedRect(x0 + 8.0f, (float)ry, x1 - 8.0f, (float)(ry + rowH), 7.0f, 1.0f, UiColor::lerp(cardRim, vicePink, 0.55f), UiColor::lerp(cardRim, viceCyan, 0.35f), 0.65f);
                    fillRoundedRect(x0 + 10.5f, (float)(ry + 5), x0 + 13.5f, (float)(ry + rowH - 5), 1.5f, viceGold, vicePink, 1.0f);
                } else {
                    UiColor hlL = UiColor::lerp(cardBg, acc, isMin ? 0.10f : 0.16f);
                    UiColor hlR = UiColor::lerp(bgBot, acc, 0.03f);
                    fillRoundedRect(x0 + 8.0f, (float)ry, x1 - 8.0f, (float)(ry + rowH), 7.0f, hlL, hlR, 0.92f);
                    strokeRoundedRect(x0 + 8.0f, (float)ry, x1 - 8.0f, (float)(ry + rowH), 7.0f, 1.0f, UiColor::lerp(cardRim, acc, 0.45f), cardRim, 0.55f);
                    fillRoundedRect(x0 + 10.5f, (float)(ry + 5), x0 + 13.5f, (float)(ry + rowH - 5), 1.5f, acc, acc, 1.0f);
                }
            };

            // 4. Row 0: MFG Segmented Control
            {
                const int ry = curY;
                drawRowFocus(0, ry);
                drawText(fSmall, lblX, ry + 7, "MFG", (p.selectedRow == 0) ? txtMain : txtMuted, 1.0f);

                const int trackW = ctrlRight - ctrlX;
                const int py0 = ry + 3, py1 = ry + rowH - 3;
                fillRoundedRect((float)ctrlX, (float)py0, (float)ctrlRight, (float)py1, 7.0f, trackBg, trackBg, 0.92f);
                strokeRoundedRect((float)ctrlX, (float)py0, (float)ctrlRight, (float)py1, 7.0f, 1.0f, cardRim, cardRim, 0.55f);

                static const char* kMfgLabels[6] = {"Auto", "2\x02", "3\x02", "4\x02", "5\x02", "6\x02"};
                static const int   kMfgVals[6]   = {0, 2, 3, 4, 5, 6};
                const bool mfgAutoActive = (p.selectedMode == 0);
                const int innerPad = 2;
                const float segW = (float)(trackW - innerPad * 2) / 6.0f;
                for (int i = 0; i < 6; i++) {
                    int sx0 = ctrlX + innerPad + (int)lroundf(i * segW) + 1;
                    int sx1 = ctrlX + innerPad + (int)lroundf((i + 1) * segW) - 1;
                    hitMap.mfgPill[i] = {sx0, py0, sx1, py1};
                    const bool active = (p.selectedMode == kMfgVals[i]);
                    const bool dimmedManual = (mfgAutoActive && i > 0);
                    if (active) {
                        fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, ta.primaryFill.mul(1.18f), ta.primaryFill.mul(0.84f), 0.99f);
                        strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, UiColor::lerp(ta.primary, UiColor::rgb(255,255,255), 0.42f), ta.primary, 0.85f);
                    }
                    int tw = fBody.measureWidth(kMfgLabels[i]);
                    UiColor lblCol = active ? UiColor::rgb(255, 255, 255) : (dimmedManual ? txtDim : txtMuted);
                    float lblAlpha = active ? 1.0f : (dimmedManual ? 0.44f : 1.0f);
                    drawText(fBody, (sx0 + sx1 - tw) / 2, py0 + 3, kMfgLabels[i], lblCol, lblAlpha);
                }
                curY += rowH + rowGap;
            }

            // 5. Row 1: VRR Cap
            {
                const int ry = curY;
                drawRowFocus(1, ry);
                hitMap.vrrRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "VRR Cap", (p.selectedRow == 1) ? txtMain : txtMuted, 1.0f);

                const bool vrrOn = (p.vrrMode != 2);
                UiColor vrrCol = (p.vrrMode == 1) ? ta.primary : ta.secondary;
                drawToggleSwitch(ctrlX + 2, ry + 7, vrrOn, vrrCol, trackBg, pillRim);

                char vTxt[64];
                if (p.vrrMode == 1) {
                    snprintf(vTxt, sizeof(vTxt), "Auto  %d Hz   \x03   %d FPS cap", p.effHz, p.vrrOutInt);
                } else if (p.vrrMode == 2) {
                    snprintf(vTxt, sizeof(vTxt), "Off   (Uncapped max FPS)");
                } else if (p.isTyping && p.selectedRow == 1) {
                    snprintf(vTxt, sizeof(vTxt), "Manual  %d_ Hz", p.typingVal);
                } else {
                    snprintf(vTxt, sizeof(vTxt), "Manual  \x04 %d Hz \x05   \x03   %d FPS", p.vrrManualHz, p.vrrOutInt);
                }
                drawText(fBody, ctrlX + 42, ry + 6, vTxt, vrrOn ? txtMain : txtMuted, 1.0f);
                curY += rowH + rowGap;
            }

            // 6. Row 2: Auto (DFG) Target — clearly shows active vs dimmed state based on whether MFG=Auto!
            {
                const int ry = curY;
                const bool mfgAutoActive = (p.selectedMode == 0);
                drawRowFocus(2, ry);
                hitMap.dfgRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "Auto", (p.selectedRow == 2) ? txtMain : (mfgAutoActive ? txtMuted : txtDim), mfgAutoActive || (p.selectedRow == 2) ? 1.0f : 0.72f);

                UiColor autoAcc = isVice ? ta.tertiary : ta.primary;
                if (mfgAutoActive) {
                    drawToggleSwitch(ctrlX + 2, ry + 7, p.dfgAuto, autoAcc, trackBg, pillRim);
                } else {
                    drawToggleSwitch(ctrlX + 2, ry + 7, p.dfgAuto, UiColor::lerp(trackBg, txtDim, 0.35f), trackBg, cardRim);
                }

                char dTxt[64];
                if (p.dfgAuto) {
                    if (p.vrrMode == 2) {
                        int autoOutInt = (int)(((p.dispMonHz >= 30 ? (double)p.dispMonHz : (double)p.effHz) * 0.965) + 0.5);
                        snprintf(dTxt, sizeof(dTxt), "Match Hz   \x03   %d FPS", autoOutInt);
                    } else {
                        snprintf(dTxt, sizeof(dTxt), "Fill VRR   \x03   %d FPS", p.vrrOutInt);
                    }
                } else if (p.isTyping && p.selectedRow == 2) {
                    snprintf(dTxt, sizeof(dTxt), "Target  %d_ FPS", p.typingVal);
                } else {
                    snprintf(dTxt, sizeof(dTxt), "Target  \x04 %d FPS \x05", p.dfgTargetFps);
                }
                UiColor dCol = mfgAutoActive ? txtMain : txtDim;
                float dAlpha = mfgAutoActive ? 1.0f : ((p.selectedRow == 2) ? 0.72f : 0.48f);
                drawText(fBody, ctrlX + 42, ry + 6, dTxt, dCol, dAlpha);

                // Compact clickable mode pill on right side of Auto row: "Adapt" (fractional) <-> "Tier" (2x-6x) when MFG=Auto, "Off" when fixed
                const char* stLbl = mfgAutoActive ? (p.dfgAdaptive ? "Adapt" : "Tier") : "Off";
                const int stW = fMicro.measureWidth(stLbl) + 14;
                const int stX1 = ctrlRight - 2;
                const int stX0 = stX1 - stW;
                const int stY0 = ry + 6;
                const int stY1 = ry + rowH - 6;
                if (mfgAutoActive) {
                    hitMap.dfgModePill = {stX0 - 4, ry, stX1 + 2, ry + rowH};
                    UiColor stFill = UiColor::lerp(pillBg, autoAcc, p.dfgAdaptive ? 0.36f : 0.22f);
                    fillRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 5.0f, stFill, stFill.mul(0.84f), 0.96f);
                    strokeRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 5.0f, 1.0f, autoAcc, autoAcc.mul(0.72f), 0.90f);
                    drawText(fMicro, stX0 + 7, stY0 + 2, stLbl, txtMain, 1.0f);
                } else {
                    hitMap.dfgModePill = {};
                    fillRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 5.0f, trackBg, trackBg, 0.65f);
                    strokeRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 5.0f, 1.0f, cardRim, cardRim, 0.45f);
                    drawText(fMicro, stX0 + 7, stY0 + 2, stLbl, txtDim, 0.65f);
                }
                curY += rowH + rowGap;
            }

            // 7. Row 3 (RDNA 3 & RDNA 2): MODE Segmented Control
            if (p.canLiveScale) {
                const int ry = curY;
                drawRowFocus(3, ry);
                drawText(fSmall, lblX, ry + 7, "Mode", (p.selectedRow == 3) ? txtMain : txtMuted, 1.0f);

                const int segTrackW = 216;
                const int py0 = ry + 3, py1 = ry + rowH - 3;
                fillRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, trackBg, trackBg, 0.92f);
                strokeRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, 1.0f, cardRim, cardRim, 0.55f);

                static const char* kScaleLbl[3] = {"100%", "75%", "50%"};
                const float sw = (float)(segTrackW - 4) / 3.0f;
                for (int i = 0; i < 3; i++) {
                    int sx0 = ctrlX + 2 + (int)lroundf(i * sw) + 1;
                    int sx1 = ctrlX + 2 + (int)lroundf((i + 1) * sw) - 1;
                    hitMap.modePill[i] = {sx0, py0, sx1, py1};
                    const bool active = (p.liveScaleOpt == i);
                    if (active) {
                        UiColor sCol  = isVice ? ta.secondary : ta.primary;
                        UiColor sFill = isVice ? ta.secondaryFill : ta.primaryFill;
                        fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, sFill.mul(1.18f), sFill.mul(0.84f), 0.99f);
                        strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, UiColor::lerp(sCol, UiColor::rgb(255,255,255), 0.42f), sCol, 0.85f);
                    }
                    int tw = fBody.measureWidth(kScaleLbl[i]);
                    drawText(fBody, (sx0 + sx1 - tw) / 2, py0 + 3, kScaleLbl[i], active ? UiColor::rgb(255, 255, 255) : txtMuted, 1.0f);
                }

                if (p.modeTag && p.modeTag[0]) {
                    UiColor tCol = isVice ? ta.secondary : ta.primary;
                    drawText(fBody, ctrlX + segTrackW + 14, ry + 6, p.modeTag, tCol, 1.0f);
                }
                curY += rowH + rowGap;
            }

            // 7b. Depth-Aware Z-Occ toggle row (cheap Z-buffer occlusion)
            {
                const int ry = curY;
                drawRowFocus(depthRowIdx, ry);
                hitMap.depthRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "Depth", (p.selectedRow == depthRowIdx) ? txtMain : txtMuted, 1.0f);

                drawToggleSwitch(ctrlX + 2, ry + 7, p.depthAware, isVice ? ta.secondary : ta.primary, trackBg, pillRim);
                const char* zTxt = p.depthAware ? ((p.activeMult <= 2) ? "On    (3X-6X Only)" : "On    (Z-Buffer)") : "Off";
                drawText(fBody, ctrlX + 42, ry + 6, zTxt, p.depthAware ? ((p.activeMult <= 2) ? txtMuted : txtMain) : txtMuted, 1.0f);
                curY += rowH + rowGap;
            }

            // 7c. FG Guard / Head Protection toggle row (bidirectional occlusion + whip protection)
            {
                const int ry = curY;
                drawRowFocus(fgGuardRowIdx, ry);
                hitMap.fgGuardRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "Halo Guard", (p.selectedRow == fgGuardRowIdx) ? txtMain : txtMuted, 1.0f);

                drawToggleSwitch(ctrlX + 2, ry + 7, p.fgGuard, ta.primary, trackBg, pillRim);
                const char* fTxt = p.fgGuard ? ((p.activeMult <= 2) ? "On    (3X-6X Only)" : "On    (Head + Whip)") : "Off";
                drawText(fBody, ctrlX + 42, ry + 6, fTxt, p.fgGuard ? ((p.activeMult <= 2) ? txtMuted : txtMain) : txtMuted, 1.0f);
                curY += rowH + rowGap;
            }

            // 7d. Anti-Ghost toggle row (opt-in 2X-6X rotor/hair flow+photometric disocclusion snap)
            {
                const int ry = curY;
                drawRowFocus(antiGhostRowIdx, ry);
                hitMap.antiGhostRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "Anti-Ghost", (p.selectedRow == antiGhostRowIdx) ? txtMain : txtMuted, 1.0f);

                drawToggleSwitch(ctrlX + 2, ry + 7, p.antiGhost, isVice ? ta.tertiary : ta.secondary, trackBg, pillRim);
                const char* agTxt = p.antiGhost ? "On    (2X-6X)" : "Off";
                drawText(fBody, ctrlX + 42, ry + 6, agTxt, p.antiGhost ? txtMain : txtMuted, 1.0f);
                curY += rowH + rowGap;
            }

            // 7e. QueueCut (AL2-Absent Low-Latency) segmented row + live status / AL2 Active lock badge
            {
                const int ry = curY;
                const bool al2Locked = p.al2Detected;
                const int dispMode   = al2Locked ? 0 : std::clamp(p.llMode, 0, 3);
                drawRowFocus(qcRowIdx, ry);
                hitMap.qcRow = {ctrlX, ry, ctrlRight, ry + rowH};
                drawText(fSmall, lblX, ry + 7, "QueueCut",
                         (p.selectedRow == qcRowIdx) ? txtMain : (al2Locked ? txtDim : txtMuted),
                         al2Locked && (p.selectedRow != qcRowIdx) ? 0.78f : 1.0f);

                const int segTrackW = 264;
                const int py0 = ry + 3, py1 = ry + rowH - 3;
                fillRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, trackBg, trackBg, al2Locked ? 0.72f : 0.92f);
                strokeRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, 1.0f, cardRim, cardRim, al2Locked ? 0.42f : 0.55f);

                static const char* kQcLabels[4] = {"Off", "Auto", "Cons", "Aggr"};
                const float sw = (float)(segTrackW - 4) / 4.0f;
                for (int i = 0; i < 4; ++i) {
                    int sx0 = ctrlX + 2 + (int)lroundf(i * sw) + 1;
                    int sx1 = ctrlX + 2 + (int)lroundf((i + 1) * sw) - 1;
                    // When AL2 is active, keep pill hitboxes empty so QueueCut cannot be manually clicked!
                    hitMap.qcPill[i] = al2Locked ? UiRect{} : UiRect{sx0, py0, sx1, py1};
                    const bool active = (dispMode == i);
                    if (active) {
                        if (al2Locked) {
                            UiColor lockFill = UiColor::lerp(pillBg, cardRim, 0.30f);
                            fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, lockFill, lockFill.mul(0.86f), 0.88f);
                            strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, pillRim, cardRim, 0.65f);
                        } else if (i == 0) {
                            UiColor offFill = UiColor::lerp(pillBg, cardRim, 0.38f);
                            fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, offFill.mul(1.10f), offFill.mul(0.88f), 0.96f);
                            strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, pillRim, cardRim, 0.80f);
                        } else {
                            UiColor qCol  = (i == 2) ? ta.secondary : ta.primary;
                            UiColor qFill = (i == 2) ? ta.secondaryFill : ta.primaryFill;
                            fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, qFill.mul(1.18f), qFill.mul(0.84f), 0.99f);
                            strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, UiColor::lerp(qCol, UiColor::rgb(255,255,255), 0.42f), qCol, 0.85f);
                        }
                    }
                    int tw = fBody.measureWidth(kQcLabels[i]);
                    UiColor tCol = active ? (al2Locked ? txtMuted : UiColor::rgb(255, 255, 255))
                                          : (al2Locked ? txtDim : txtMuted);
                    float tAlpha = active ? 1.0f : (al2Locked ? 0.36f : 1.0f);
                    drawText(fBody, (sx0 + sx1 - tw) / 2, py0 + 3, kQcLabels[i], tCol, tAlpha);
                }

                // Right-side status badge: prominent "AL2 Active" when Anti-Lag 2 is detected; live state otherwise
                const char* qcBadgeTxt = "Off";
                UiColor badgeCol = txtDim;
                bool badgeLit = false;
                if (al2Locked) {
                    qcBadgeTxt = "AL2 Active";
                    badgeCol = ta.tertiary;
                    badgeLit = true;
                } else if (dispMode != 0 && p.llActive) {
                    qcBadgeTxt = (p.llPath == 3) ? "Fence" : "Active";
                    badgeCol = ta.primary;
                    badgeLit = true;
                } else if (dispMode != 0) {
                    qcBadgeTxt = "Standby";
                    badgeCol = txtMuted;
                }

                const int stW  = fSmall.measureWidth(qcBadgeTxt) + (badgeLit ? 22 : 14);
                const int stX1 = ctrlRight - 2;
                const int stX0 = std::max(ctrlX + segTrackW + 6, stX1 - stW);
                const int stY0 = py0 + 1;
                const int stY1 = py1 - 1;
                if (badgeLit) {
                    UiColor bgT = UiColor::lerp(pillBg, badgeCol, isLight ? 0.20f : 0.28f);
                    UiColor bgB = UiColor::lerp(pillBg, badgeCol, isLight ? 0.12f : 0.15f);
                    fillRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 6.0f, bgT, bgB, 0.96f);
                    strokeRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 6.0f, 1.0f, badgeCol, badgeCol.mul(0.75f), 0.90f);
                    fillCircle((float)(stX0 + 8), (float)((stY0 + stY1) * 0.5f), 2.8f, badgeCol, 1.0f);
                    drawText(fSmall, stX0 + 15, stY0 + 3, qcBadgeTxt, txtMain, 1.0f);
                } else {
                    fillRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 6.0f, trackBg, trackBg, 0.72f);
                    strokeRoundedRect((float)stX0, (float)stY0, (float)stX1, (float)stY1, 6.0f, 1.0f, cardRim, cardRim, 0.50f);
                    int bw = fSmall.measureWidth(qcBadgeTxt);
                    drawText(fSmall, (stX0 + stX1 - bw) / 2, stY0 + 3, qcBadgeTxt, badgeCol, 0.85f);
                }
                curY += rowH + rowGap;
            }

            // 7f. Generic data-driven NoExcuse-SR rows (SEGMENTS / STEPPER / TOGGLE) — 100% theme-synced!
            auto resolveSrAccent = [&](uint8_t accentCode, int optIdx) -> UiColor {
                switch (accentCode) {
                    case NE_MENU_ACCENT_PINK: return ta.primary;
                    case NE_MENU_ACCENT_CYAN: return ta.secondary;
                    case NE_MENU_ACCENT_GOLD: return ta.tertiary;
                    default:
                        if (optIdx == 1) return ta.secondary;
                        if (optIdx >= 2) return ta.tertiary;
                        return ta.primary;
                }
            };

            hitMap.srRowCount = srCount;
            for (int r = 0; r < srCount; ++r) {
                const NoExcuseMenuRowV1& sr = p.srRows[r];
                const int rowIdx = srRowBase + r;
                const int ry = curY;
                UiHitMap::SrRowHit& rh = hitMap.srRows[r];
                rh = UiHitMap::SrRowHit{};
                rh.kind = sr.kind;

                drawRowFocus(rowIdx, ry);
                drawText(fSmall, lblX, ry + 7, sr.label, (p.selectedRow == rowIdx) ? txtMain : txtMuted, 1.0f);

                if (sr.kind == NE_MENU_KIND_SEGMENTS) {
                    const int oc = std::clamp(sr.optCount, 0, 4);
                    rh.optCount = oc;
                    if (oc > 0) {
                        const int segTrackW = 216;
                        const int py0 = ry + 3, py1 = ry + rowH - 3;
                        fillRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, trackBg, trackBg, 0.92f);
                        strokeRoundedRect((float)ctrlX, (float)py0, (float)(ctrlX + segTrackW), (float)py1, 7.0f, 1.0f, cardRim, cardRim, 0.55f);

                        const float sw = (float)(segTrackW - 4) / (float)oc;
                        for (int i = 0; i < oc; ++i) {
                            int sx0 = ctrlX + 2 + (int)lroundf(i * sw) + 1;
                            int sx1 = ctrlX + 2 + (int)lroundf((i + 1) * sw) - 1;
                            rh.optPill[i] = {sx0, py0, sx1, py1};
                            const bool active = (sr.activeOpt == i);
                            const bool hovered = (!active && p.srHoverRow == r && p.srHoverSub == i);
                            UiColor sCol = (oc == 2 && (sr.accent == NE_MENU_ACCENT_AUTO || sr.accent == NE_MENU_ACCENT_PINK || sr.accent == NE_MENU_ACCENT_CYAN))
                                ? ((i == 1) ? ta.secondary : ta.primary)
                                : resolveSrAccent(sr.accent, i);
                            if (active) {
                                UiColor sFill = (i == 1 && oc == 2) ? ta.secondaryFill : ta.primaryFill;
                                fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, sFill.mul(1.18f), sFill.mul(0.84f), 0.99f);
                                strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, UiColor::lerp(sCol, UiColor::rgb(255,255,255), 0.42f), sCol, 0.85f);
                            } else if (hovered) {
                                fillRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, sCol.mul(0.24f), sCol.mul(0.14f), 0.90f);
                                strokeRoundedRect((float)sx0, (float)(py0 + 2), (float)sx1, (float)(py1 - 2), 5.5f, 1.0f, sCol.mul(0.70f), sCol.mul(0.50f), 0.72f);
                            }
                            int tw = fBody.measureWidth(sr.optLabels[i]);
                            drawText(fBody, (sx0 + sx1 - tw) / 2, py0 + 3, sr.optLabels[i], (active || hovered) ? UiColor::rgb(255, 255, 255) : txtMuted, 1.0f);
                        }
                    }
                } else if (sr.kind == NE_MENU_KIND_STEPPER) {
                    const int py0 = ry + 3, py1 = ry + rowH - 3;
                    const int decX0 = ctrlX,     decX1 = ctrlX + 26;
                    const int valX0 = decX1 + 4, valX1 = valX0 + 156;
                    const int incX0 = valX1 + 4, incX1 = incX0 + 26;
                    rh.dec = {decX0, py0, decX1, py1};
                    rh.val = {valX0, py0, valX1, py1};
                    rh.inc = {incX0, py0, incX1, py1};

                    const UiColor shCol = resolveSrAccent(sr.accent == NE_MENU_ACCENT_AUTO ? NE_MENU_ACCENT_GOLD : sr.accent, 0);
                    auto drawShBtn = [&](int bx0, int bx1, const char* lbl, bool active, bool hovered, UiColor col) {
                        UiColor bTop = active ? UiColor::lerp(pillBg, col, 0.42f) : (hovered ? UiColor::lerp(pillBg, col, 0.22f) : pillBg);
                        UiColor bBot = active ? UiColor::lerp(pillBg, col, 0.24f) : (hovered ? UiColor::lerp(pillBg, col, 0.10f) : pillBg.mul(0.88f));
                        UiColor bRim = (active || hovered) ? col : pillRim;
                        fillRoundedRect((float)bx0, (float)py0, (float)bx1, (float)py1, 6.0f, bTop, bBot, 0.94f);
                        strokeRoundedRect((float)bx0, (float)py0, (float)bx1, (float)py1, 6.0f, 1.0f, bRim, bRim, (active || hovered) ? 0.92f : 0.72f);
                        int bw = fBody.measureWidth(lbl);
                        drawText(fBody, (bx0 + bx1 - bw) / 2, py0 + 2, lbl, (active || hovered) ? UiColor::rgb(255, 255, 255) : txtMain, 1.0f);
                    };
                    drawShBtn(decX0, decX1, "-", false, p.srHoverRow == r && p.srHoverSub == 0, shCol);

                    fillRoundedRect((float)valX0, (float)py0, (float)valX1, (float)py1, 6.0f, trackBg, trackBg, 0.92f);
                    UiColor vRim = (sr.activeOpt > 0) ? shCol : ((sr.activeOpt == 0) ? ta.secondary : cardRim);
                    strokeRoundedRect((float)valX0, (float)py0, (float)valX1, (float)py1, 6.0f, 1.0f, vRim, vRim, (sr.activeOpt >= 0) ? 0.85f : 0.55f);
                    int vw = fBody.measureWidth(sr.valueText);
                    drawText(fBody, (valX0 + valX1 - vw) / 2, py0 + 3, sr.valueText, (sr.activeOpt >= 0) ? txtMain : txtMuted, 1.0f);

                    drawShBtn(incX0, incX1, "+", false, p.srHoverRow == r && p.srHoverSub == 1, shCol);
                    if (sr.resetLabel[0] != '\0') {
                        const int autoX0 = incX1 + 6, autoX1 = autoX0 + 48;
                        rh.reset = {autoX0, py0, autoX1, py1};
                        drawShBtn(autoX0, autoX1, sr.resetLabel, sr.resetActive != 0, p.srHoverRow == r && p.srHoverSub == 2, ta.primary);
                    }
                } else if (sr.kind == NE_MENU_KIND_TOGGLE) {
                    rh.toggleRow = {ctrlX, ry, ctrlRight, ry + rowH};
                    const bool isOn = (sr.activeOpt != 0);
                    UiColor tCol = resolveSrAccent(sr.accent == NE_MENU_ACCENT_AUTO ? NE_MENU_ACCENT_CYAN : sr.accent, 0);
                    drawToggleSwitch(ctrlX + 2, ry + 7, isOn, tCol, trackBg, pillRim);
                    const char* tTxt = sr.valueText[0] ? sr.valueText : (isOn ? "On" : "Off");
                    drawText(fBody, ctrlX + 42, ry + 6, tTxt, isOn ? txtMain : txtMuted, 1.0f);
                }
                curY += rowH + rowGap;
            }

            // 8. Theme selector row
            {
                const int ry = curY;
                drawRowFocus(themeRowIdx, ry);
                drawText(fSmall, lblX, ry + 7, "Theme", (p.selectedRow == themeRowIdx) ? txtMain : txtMuted, 1.0f);

                const int py0 = ry + 3, py1 = ry + rowH - 3;
                const int prevX0 = ctrlX, prevX1 = ctrlX + 26;
                const int nameX0 = prevX1 + 4, nameX1 = nameX0 + 156;
                const int nextX0 = nameX1 + 4, nextX1 = nextX0 + 26;
                hitMap.themePrev = {prevX0, py0, prevX1, py1};
                hitMap.themeNext = {nameX0, py0, nextX1, py1};

                fillRoundedRect((float)prevX0, (float)py0, (float)prevX1, (float)py1, 6.0f, pillBg, pillBg.mul(0.88f), 0.94f);
                strokeRoundedRect((float)prevX0, (float)py0, (float)prevX1, (float)py1, 6.0f, 1.0f, pillRim, pillRim, 0.72f);
                int aw = fBody.measureWidth("\x04");
                drawText(fBody, (prevX0 + prevX1 - aw) / 2, py0 + 2, "\x04", txtMain, 1.0f);

                fillRoundedRect((float)nameX0, (float)py0, (float)nameX1, (float)py1, 6.0f,
                    UiColor::lerp(pillBg, acc, 0.14f), UiColor::lerp(pillBg, acc, 0.06f), 0.96f);
                strokeRoundedRect((float)nameX0, (float)py0, (float)nameX1, (float)py1, 6.0f, 1.0f,
                    UiColor::lerp(pillRim, acc, 0.55f), pillRim, 0.85f);
                const char* thName = overlayThemeTitle(p.themeId);
                int nw = fBody.measureWidth(thName);
                drawText(fBody, (nameX0 + nameX1 - nw) / 2, py0 + 3, thName, txtMain, 1.0f);

                fillRoundedRect((float)nextX0, (float)py0, (float)nextX1, (float)py1, 6.0f, pillBg, pillBg.mul(0.88f), 0.94f);
                strokeRoundedRect((float)nextX0, (float)py0, (float)nextX1, (float)py1, 6.0f, 1.0f, pillRim, pillRim, 0.72f);
                int rw = fBody.measureWidth("\x05");
                drawText(fBody, (nextX0 + nextX1 - rw) / 2, py0 + 2, "\x05", txtMain, 1.0f);

                char thMeta[24];
                snprintf(thMeta, sizeof(thMeta), "%d / %d", p.themeId + 1, OVERLAY_THEME_COUNT);
                drawText(fSmall, nextX1 + 10, ry + 7, thMeta, txtMuted, 0.95f);

                // Clickable Launcher <-> Overlay Theme Sync toggle pill on right side of Theme row
                const char* syncLbl = p.themeSync ? "Sync: ON" : "Sync: OFF";
                const int syncW = fSmall.measureWidth(syncLbl) + 20;
                const int syncX1 = ctrlRight - 2;
                const int syncX0 = syncX1 - syncW;
                hitMap.themeSyncBtn = {syncX0, py0, syncX1, py1};
                UiColor syncAcc = isVice ? ta.secondary : ta.primary;
                UiColor syncBgTop = p.themeSync ? UiColor::lerp(pillBg, syncAcc, isLight ? 0.20f : 0.32f) : pillBg;
                UiColor syncBgBot = p.themeSync ? UiColor::lerp(pillBg, syncAcc, isLight ? 0.12f : 0.18f) : pillBg.mul(0.92f);
                UiColor syncRim   = p.themeSync ? syncAcc : pillRim;
                fillRoundedRect((float)syncX0, (float)py0, (float)syncX1, (float)py1, 6.0f, syncBgTop, syncBgBot, 0.95f);
                strokeRoundedRect((float)syncX0, (float)py0, (float)syncX1, (float)py1, 6.0f, 1.0f, syncRim, syncRim, p.themeSync ? 0.90f : 0.65f);
                int slw = fSmall.measureWidth(syncLbl);
                drawText(fSmall, (syncX0 + syncX1 - slw) / 2, py0 + 4, syncLbl, p.themeSync ? txtMain : txtMuted, 1.0f);

                curY += rowH + rowGap;
            }

            // 9. Static telemetry containers (empty cards / dividers)
            if (!isHeroTop) {
                drawDivider(x0 + 12.0f, x1 - 12.0f, (float)curY, cardRim, 0.55f);
                curY += 8;
                m_teleY0 = curY;
                if (isMin) {
                    const int bx0 = (int)x0 + 14, bx1 = (int)x1 - 14;
                    const int colW = (bx1 - bx0) / 4;
                    for (int ci = 1; ci < 4; ci++) {
                        int cx = bx0 + ci * colW;
                        drawVertDivider((float)(cx - 4), (float)(curY + 4), (float)(curY + 46), cardRim, 0.45f);
                    }
                    m_teleY1 = curY + 54;
                    curY += 58;
                } else {
                    const int gx0 = (int)x0 + 12, gx1 = (int)x1 - 12;
                    const int gap = 8;
                    const int cw = (gx1 - gx0 - gap) / 2;
                    const int ch = 36;
                    const float cRad = isTact ? 5.0f : 8.0f;
                    for (int r = 0; r < 2; r++) {
                        for (int c = 0; c < 2; c++) {
                            int cx0 = gx0 + c * (cw + gap);
                            int cy0 = curY + r * (ch + 6);
                            fillRoundedRect((float)cx0, (float)cy0, (float)(cx0 + cw), (float)(cy0 + ch), cRad, cardBg.mul(1.04f), cardBg.mul(0.90f), 0.94f);
                            strokeRoundedRect((float)cx0, (float)cy0, (float)(cx0 + cw), (float)(cy0 + ch), cRad, 1.0f, cardRim, cardRim, 0.58f);
                        }
                    }
                    m_teleY1 = curY + ch * 2 + 8;
                    curY += ch * 2 + 14;
                }
            }

            // 10. Clean symmetric 2-line Footer
            drawDivider(x0 + 12.0f, x1 - 12.0f, (float)curY, cardRim, 0.48f);
            curY += 6;

            char hint1[112];
            UiColor hint1Col = txtFooter;
            if (p.showLogToast) {
                if (p.logFeedResult == 2) {
                    snprintf(hint1, sizeof(hint1), "\x03 Log Saved: %.34s", (p.logFeedFolder && p.logFeedFolder[0]) ? p.logFeedFolder : "Game Dir");
                    hint1Col = UiColor::rgb(72, 232, 152);
                } else if (p.logFeedResult == 3) {
                    snprintf(hint1, sizeof(hint1), "\x03 Collect Log failed");
                    hint1Col = UiColor::rgb(252, 108, 92);
                } else {
                    snprintf(hint1, sizeof(hint1), "\x03 Collecting diagnostic log bundle...");
                    hint1Col = acc;
                }
            } else if (p.showBenchToast) {
                if (p.benchFeedState == 1) {
                    snprintf(hint1, sizeof(hint1), "\x03 Benchmark Recording STARTED  (press F7 again to stop & save)");
                    hint1Col = UiColor::rgb(255, 112, 102);
                } else {
                    snprintf(hint1, sizeof(hint1), "\x03 Benchmark SAVED  (CSV + summary report in game dir)");
                    hint1Col = UiColor::rgb(72, 232, 152);
                }
            } else if (p.showPackMissingToast) {
                snprintf(hint1, sizeof(hint1), "\x03 INT8 shader pack missing \x03 Run setup_shaders.bat once");
                hint1Col = UiColor::rgb(250, 180, 52);
            } else if (p.collectLogState == 1) {
                snprintf(hint1, sizeof(hint1), "\x03 Collecting diagnostic log bundle...");
                hint1Col = acc;
            } else if (p.multHover) {
                snprintf(hint1, sizeof(hint1), "EFF / SET: Effective live output multiplier vs set target");
                hint1Col = isVice ? viceCyan : acc;
            } else if (p.hdrBadgeHover) {
                if (p.isRdna4)
                    snprintf(hint1, sizeof(hint1), "GPU Backend: RDNA 4 native OCP FP8 WMMA (zero shader packs)");
                else if (p.isRdna3)
                    snprintf(hint1, sizeof(hint1), "GPU Backend: RDNA 3 FP16 HW WMMA (Mode row sets neural scale)");
                else if (p.isRdna2)
                    snprintf(hint1, sizeof(hint1), "GPU Backend: RDNA 2 DP4A/FP16 path (Mode row sets neural scale)");
                else
                    snprintf(hint1, sizeof(hint1), "GPU Backend: Active hardware MLFG compute path");
                hint1Col = isVice ? viceCyan : acc;
            } else if (p.canLiveScale && p.selectedRow == 3) {
                snprintf(hint1, sizeof(hint1), "%s Mode: 100%% %s  \x03  75%% %s  \x03  50%% Fast",
                    p.isRdna3 ? "RDNA3" : "RDNA2", p.isRdna3 ? "Native" : "Balanced", p.isRdna3 ? "Balanced" : "Fast");
                hint1Col = isVice ? viceCyan : acc;
            } else if (p.qcHover || p.selectedRow == qcRowIdx) {
                if (p.al2Detected) {
                    snprintf(hint1, sizeof(hint1), "QueueCut: Locked Off (AL2 Active \x03 Native Anti-Lag 2 manages latency)");
                    hint1Col = ta.tertiary;
                } else if (p.llMode == 0) {
                    snprintf(hint1, sizeof(hint1), "QueueCut: Off \x03 Auto cuts render-queue lag when Anti-Lag 2 is absent");
                    hint1Col = isVice ? ta.secondary : ta.primary;
                } else {
                    const char* modeLbl = (p.llMode == 2) ? "Conservative" : ((p.llMode == 3) ? "Aggressive" : "Auto");
                    const char* stLbl   = p.llActive ? ((p.llPath == 3) ? "Active (Fence)" : "Active (Pxy)") : "Standby";
                    snprintf(hint1, sizeof(hint1), "QueueCut (%s): %s \x03 AL2-free low latency (yields if AL2 activates)", modeLbl, stLbl);
                    hint1Col = ta.primary;
                }
            } else if (srCount > 0 && ((p.srHoverRow >= 0 && p.srHoverRow < srCount) || (p.selectedRow >= srRowBase && p.selectedRow < srRowBase + srCount))) {
                const int activeSrIdx = (p.srHoverRow >= 0 && p.srHoverRow < srCount) ? p.srHoverRow : (p.selectedRow - srRowBase);
                const NoExcuseMenuRowV1& srRow = p.srRows[activeSrIdx];
                if (srRow.tooltip[0] != '\0')
                    snprintf(hint1, sizeof(hint1), "%s", srRow.tooltip);
                else
                    snprintf(hint1, sizeof(hint1), "%s: Adjust with Left/Right or Click", srRow.label);
                hint1Col = resolveSrAccent(srRow.accent, srRow.activeOpt);
            } else if (p.selectedRow == themeRowIdx) {
                snprintf(hint1, sizeof(hint1), "Theme (\x04\x05): %s (%d/%d)  \x03  Click Sync to toggle Launcher sync", overlayThemeTitle(p.themeId), p.themeId + 1, OVERLAY_THEME_COUNT);
                hint1Col = isVice ? ta.secondary : ta.primary;
            } else {
                snprintf(hint1, sizeof(hint1), "Arrows: Nav \x03 Enter: Toggle \x03 %s: FPS HUD \x03 %s: Hide", p.fpsKeyLabel, p.menuKeyLabel);
            }
            drawText(fFooter, (int)x0 + 14, curY, hint1, hint1Col, 1.0f);

            char hint2[112];
            snprintf(hint2, sizeof(hint2), "F6: Log \x03 F7: Bench \x03 F9-11: 2-4\x02 \x03 Sh+F10/11: 5-6\x02 \x03 F12: Auto");
            drawText(fFooter, (int)x0 + 14, curY + 16, hint2, txtFooterSub, 1.0f);

            // Snapshot static backdrop BEFORE drawing dynamic live telemetry numbers!
            m_staticPremul = m_premul;
            m_staticReady = true;
        } else {
            // Ultra-fast stats-only path: restore ONLY the telemetry band rows from static cache!
            const size_t rowBytes = (size_t)pw * 4u;
            memcpy(m_premul.data() + (size_t)m_teleY0 * rowBytes,
                   m_staticPremul.data() + (size_t)m_teleY0 * rowBytes,
                   (size_t)(m_teleY1 - m_teleY0) * rowBytes);
        }

        // Dynamic live REC pill in header (repainted on 1Hz tick using only 19 rows from static cache!)
        const int curRecSec = p.benchRec ? (int)p.benchSec : -1;
        const bool recNeedsDraw = p.benchRec && (!canUseFastStats || curRecSec != m_lastRecSec);
        if (recNeedsDraw) {
            if (canUseFastStats && m_recY1 > m_recY0) {
                const size_t rowBytes = (size_t)pw * 4u;
                memcpy(m_premul.data() + (size_t)m_recY0 * rowBytes,
                       m_staticPremul.data() + (size_t)m_recY0 * rowBytes,
                       (size_t)(m_recY1 - m_recY0) * rowBytes);
            }
            char recLbl[20];
            snprintf(recLbl, sizeof(recLbl), "REC %02d:%02d", curRecSec / 60, curRecSec % 60);
            int rw = fMicro.measureWidth(recLbl) + 20;
            fillRoundedRect((float)m_recX, (float)(y0 + 11), (float)(m_recX + rw), (float)(y0 + 27), 8.0f, UiColor::rgb(176, 30, 38), UiColor::rgb(132, 20, 28), 0.96f);
            fillCircle((float)(m_recX + 8), (float)(y0 + 19), 2.8f, UiColor::rgb(255, 210, 210), 1.0f);
            drawText(fMicro, m_recX + 14, (int)y0 + 13, recLbl, UiColor::rgb(255, 255, 255), 1.0f);
            m_lastRecSec = curRecSec;
        }

        // Dynamic live telemetry overlay (drawn cleanly on top of the static telemetry containers!)
        const bool isAdaptLive = (p.fgActive && p.selectedMode == 0 && p.dfgAdaptive && p.adaptiveRatio >= 1.0f);
        const float realMult = (p.fgActive && p.baseFps > 1.0f && p.outFps > 1.0f) ? (p.outFps / p.baseFps) : 0.0f;
        const bool multDegraded = (!isAdaptLive && p.fgActive && p.activeMult >= 2 && p.baseFps > 5.0f && realMult < ((float)p.activeMult * 0.80f));
        const UiColor multCol = multDegraded ? UiColor::rgb(252, 108, 92) : acc;
        const char* hudTxt = hudStatusShort(p.hudStatus);
        const UiColor hudCol = hudStatusColor(p.hudStatus, txtDim, ta);

        if (isHeroTop) {
            const int hx0 = (int)x0 + 12, hx1 = (int)x1 - 12, hy0 = m_teleY0;
            const int textOffX = isVice ? 16 : 14;
            const int heroYOff = isVice ? 8 : 5;
            char heroStr[64];
            if (p.fgActive) snprintf(heroStr, sizeof(heroStr), "%.0f \x01 %.0f FPS", p.baseFps, p.outFps);
            else            snprintf(heroStr, sizeof(heroStr), "FG OFF  \x03  %.0f FPS", p.baseFps);
            if (isVice) {
                // Crisp dark drop shadow behind huge FPS digits for 100% legibility over sunset artwork
                drawText(m_segoeHero, hx0 + textOffX + 1, hy0 + heroYOff + 1, heroStr, UiColor::rgb(18, 4, 28), 0.85f);
            }
            drawText(m_segoeHero, hx0 + textOffX, hy0 + heroYOff, heroStr, txtMain, 1.0f);

            hitMap.multBadge = {};
            if (p.fgActive) {
                char multBadge[24];
                if (isAdaptLive)       snprintf(multBadge, sizeof(multBadge), "%.2f\x02", p.adaptiveRatio);
                else if (realMult > 0.05f) snprintf(multBadge, sizeof(multBadge), "%.2f\x02 / %d\x02", realMult, p.activeMult);
                else                  snprintf(multBadge, sizeof(multBadge), "%d\x02", p.activeMult);
                int mw = fBold.measureWidth(multBadge) + 18;
                // Multiplier pill stays 100% synced to the active theme accent (warning red only if degraded)!
                UiColor bTop = multDegraded ? UiColor::rgb(220, 54, 54) : accF.mul(1.18f);
                UiColor bBot = multDegraded ? UiColor::rgb(164, 34, 34) : accF.mul(0.84f);
                const int badgeR  = isVice ? (hx1 - 44) : (hx1 - 12); // leave clean space on right for Vice palm silhouette!
                const int badgeY0 = isVice ? (hy0 + 6) : (hy0 + 4);
                const int badgeY1 = badgeY0 + 22;
                fillRoundedRect((float)(badgeR - mw), (float)badgeY0, (float)badgeR, (float)badgeY1, 6.5f, bTop, bBot, 0.98f);
                strokeRoundedRect((float)(badgeR - mw), (float)badgeY0, (float)badgeR, (float)badgeY1, 6.5f, 1.0f, UiColor::lerp(acc, UiColor::rgb(255,255,255), 0.40f), acc, 0.85f);
                drawText(fBold, badgeR - mw + 9, badgeY0 + 2, multBadge, UiColor::rgb(255, 255, 255), 1.0f);
                if (isAdaptLive || realMult > 0.05f) {
                    const char* effCap = isAdaptLive ? "ADAPTIVE" : "EFF / SET";
                    int cw = fMicro.measureWidth(effCap);
                    int capX = badgeR - mw + (mw - cw) / 2;
                    int capY = badgeY1 + 1;
                    if (isVice) drawText(fMicro, capX + 1, capY + 1, effCap, UiColor::rgb(18, 4, 28), 0.82f);
                    drawText(fMicro, capX, capY, effCap, txtFooter, 0.95f);
                    hitMap.multBadge = {badgeR - mw, badgeY0, badgeR, capY + 12};
                } else {
                    hitMap.multBadge = {badgeR - mw, badgeY0, badgeR, badgeY1};
                }
            }

            char subStats[112];
            if (p.fgActive) {
                if (p.mlfgGpuMs > 0.05f)
                    snprintf(subStats, sizeof(subStats), "MLFG %.2f ms  \x03  MLFG Jit %.2f ms  \x03  GPU %.0f%%  \x03  %s", p.mlfgGpuMs, p.jitterMs, p.gpuUtilPct, hudTxt);
                else
                    snprintf(subStats, sizeof(subStats), "MLFG -- ms  \x03  MLFG Jit %.2f ms  \x03  GPU %.0f%%  \x03  %s", p.jitterMs, p.gpuUtilPct, hudTxt);
            } else {
                snprintf(subStats, sizeof(subStats), "GPU %.0f%%  \x03  %d Hz  \x03  %s  \x03  %s", p.gpuUtilPct, p.dispMonHz, hudTxt, p.benchRec ? "REC LIVE" : "F7 Bench");
            }
            UiColor subCol = (p.fgActive && p.hudStatus == 2) ? hudCol : (isVice ? UiColor::lerp(viceCyan, txtMain, 0.34f) : txtMuted);
            if (isVice) {
                drawText(fMicro, hx0 + textOffX + 1, hy0 + 46, subStats, UiColor::rgb(16, 4, 24), 0.80f);
            }
            drawText(fMicro, hx0 + textOffX, hy0 + (isVice ? 45 : 33), subStats, subCol, 0.98f);
        } else if (isMin) {
            const int bx0 = (int)x0 + 14, bx1 = (int)x1 - 14;
            const int colW = (bx1 - bx0) / 4;
            auto drawCol = [&](int ci, const char* k, const char* v, const char* sub, UiColor valCol, UiColor subCol) {
                int cx = bx0 + ci * colW;
                drawText(fMicro, cx + 4, m_teleY0 + 2, k, txtDim, 1.0f);
                drawText(fNum,   cx + 4, m_teleY0 + 17, v, valCol, 1.0f);
                drawText(fMicro, cx + 4, m_teleY0 + 37, sub, subCol, 0.95f);
            };
            char v0[24], s0[24], v1[24], s1[24], v2[24], s2[24], v3[24], s3[24];
            if (p.fgActive) {
                snprintf(v0, sizeof(v0), "%.1f", p.baseFps);
                snprintf(s0, sizeof(s0), "%.1f ms", p.baseMs);
                snprintf(v1, sizeof(v1), "%.1f", p.outFps);
                if (realMult > 0.05f) snprintf(s1, sizeof(s1), "%.2f\x02/%d\x02  %.1fms", realMult, p.activeMult, p.outMs);
                else                  snprintf(s1, sizeof(s1), "%d\x02  %.1f ms", p.activeMult, p.outMs);
                snprintf(v2, sizeof(v2), "%.2f", p.jitterMs);
                snprintf(s2, sizeof(s2), "GPU %.0f%%", p.gpuUtilPct);
                if (p.mlfgGpuMs > 0.05f) snprintf(v3, sizeof(v3), "%.2f ms", p.mlfgGpuMs);
                else snprintf(v3, sizeof(v3), "-- ms");
                snprintf(s3, sizeof(s3), "%s", hudTxt);
            } else {
                snprintf(v0, sizeof(v0), "%.1f", p.baseFps);
                snprintf(s0, sizeof(s0), "FG OFF");
                snprintf(v1, sizeof(v1), p.selectedMode == 0 ? "Auto" : "%d\x02", p.selectedMode == 0 ? 0 : p.selectedMode);
                snprintf(s1, sizeof(s1), "Standby");
                snprintf(v2, sizeof(v2), "%.0f%%", p.gpuUtilPct);
                snprintf(s2, sizeof(s2), "GPU Load");
                snprintf(v3, sizeof(v3), "%d Hz", p.dispMonHz);
                snprintf(s3, sizeof(s3), "%s", p.benchRec ? "REC LIVE" : hudTxt);
            }
            drawCol(0, "BASE FPS", v0, s0, txtMain, txtMuted);
            drawCol(1, p.fgActive && realMult > 0.05f ? "OUTPUT (EFF/SET)" : "OUTPUT", v1, s1, multCol, multDegraded ? multCol : txtMuted);
            drawCol(2, p.fgActive ? "MLFG JITTER" : "GPU", v2, s2, txtMain, txtMuted);
            drawCol(3, "MLFG GPU", v3, s3, txtMain, p.fgActive ? hudCol : txtMuted);
            hitMap.multBadge = p.fgActive ? UiRect{bx0 + colW, m_teleY0, bx0 + colW * 2, m_teleY0 + 50} : UiRect{};
        } else {
            const int gx0 = (int)x0 + 12, gx1 = (int)x1 - 12;
            const int gap = 8;
            const int cw = (gx1 - gx0 - gap) / 2;
            const int ch = 36;
            UiRect c00{gx0, m_teleY0, gx0 + cw, m_teleY0 + ch};
            UiRect c10{gx0 + cw + gap, m_teleY0, gx0 + cw * 2 + gap, m_teleY0 + ch};
            UiRect c01{gx0, m_teleY0 + ch + 6, gx0 + cw, m_teleY0 + ch * 2 + 6};
            UiRect c11{gx0 + cw + gap, m_teleY0 + ch + 6, gx0 + cw * 2 + gap, m_teleY0 + ch * 2 + 6};

            char b1[32], b2[32];
            if (p.fgActive) {
                drawText(fMicro, c00.x0 + 10, c00.y0 + 4, "BASE", txtDim, 1.0f);
                snprintf(b1, sizeof(b1), "%.1f FPS", p.baseFps);
                drawText(fNum,   c00.x0 + 10, c00.y0 + 16, b1, txtMain, 1.0f);
                snprintf(b2, sizeof(b2), "%.1f ms", p.baseMs);
                int w2 = fSmall.measureWidth(b2);
                drawText(fSmall, c00.x1 - 10 - w2, c00.y0 + 18, b2, txtMuted, 1.0f);

                drawText(fMicro, c10.x0 + 10, c10.y0 + 4, (realMult > 0.05f) ? "OUTPUT (EFF/SET)" : "OUTPUT", txtDim, 1.0f);
                snprintf(b1, sizeof(b1), "%.1f FPS", p.outFps);
                drawText(fNum,   c10.x0 + 10, c10.y0 + 16, b1, multCol, 1.0f);
                if (realMult > 0.05f) snprintf(b2, sizeof(b2), "%.2f\x02/%d\x02", realMult, p.activeMult);
                else                  snprintf(b2, sizeof(b2), "%d\x02", p.activeMult);
                int mw = fMicro.measureWidth(b2) + 12;
                UiColor bFill = multDegraded ? UiColor::rgb(196, 48, 48) : accF;
                fillRoundedRect((float)(c10.x1 - 8 - mw), (float)(c10.y0 + 4), (float)(c10.x1 - 8), (float)(c10.y0 + 18), 4.0f, bFill.mul(1.1f), bFill.mul(0.85f), 0.96f);
                drawText(fMicro, c10.x1 - 8 - mw + 6, c10.y0 + 5, b2, UiColor::rgb(255,255,255), 1.0f);
                hitMap.multBadge = {c10.x1 - 8 - mw, c10.y0 + 2, c10.x1 - 6, c10.y0 + 20};
                snprintf(b2, sizeof(b2), "%.1f ms", p.outMs);
                w2 = fMicro.measureWidth(b2);
                drawText(fMicro, c10.x1 - 10 - w2, c10.y0 + 21, b2, txtMuted, 0.95f);

                drawText(fMicro, c01.x0 + 10, c01.y0 + 4, "MLFG JITTER / GPU", txtDim, 1.0f);
                snprintf(b1, sizeof(b1), "%.2f ms", p.jitterMs);
                drawText(fNum,   c01.x0 + 10, c01.y0 + 16, b1, txtMain, 1.0f);
                snprintf(b2, sizeof(b2), "%.0f%%", p.gpuUtilPct);
                w2 = fSmall.measureWidth(b2);
                drawText(fSmall, c01.x1 - 10 - w2, c01.y0 + 6, b2, txtMuted, 1.0f);
                float gpuFrac = std::clamp(p.gpuUtilPct / 100.0f, 0.0f, 1.0f);
                if (isTact) drawSegmentedBar((float)(c01.x1 - 86), (float)(c01.y0 + 22), (float)(c01.x1 - 10), (float)(c01.y0 + 29), 8, gpuFrac, acc, trackBg);
                else        drawProgressBar ((float)(c01.x1 - 86), (float)(c01.y0 + 23), (float)(c01.x1 - 10), (float)(c01.y0 + 29), gpuFrac, acc, trackBg);

                drawText(fMicro, c11.x0 + 10, c11.y0 + 4, "MLFG GPU", txtDim, 1.0f);
                if (p.mlfgGpuMs > 0.05f) snprintf(b1, sizeof(b1), "%.2f ms", p.mlfgGpuMs);
                else                     snprintf(b1, sizeof(b1), "-- ms");
                drawText(fNum,   c11.x0 + 10, c11.y0 + 16, b1, txtMain, 1.0f);
                snprintf(b2, sizeof(b2), "%d Hz", p.dispMonHz);
                w2 = fMicro.measureWidth(b2);
                drawText(fMicro, c11.x1 - 10 - w2, c11.y0 + 5, b2, txtDim, 0.95f);
                w2 = fMicro.measureWidth(hudTxt);
                drawText(fMicro, c11.x1 - 10 - w2, c11.y0 + 20, hudTxt, hudCol, 1.0f);
            } else {
                hitMap.multBadge = {};
                drawText(fMicro, c00.x0 + 10, c00.y0 + 4, "STATUS", txtDim, 1.0f);
                snprintf(b1, sizeof(b1), "FG OFF  \x03  %.0f FPS", p.baseFps);
                drawText(fBody,  c00.x0 + 10, c00.y0 + 17, b1, txtMain, 1.0f);

                drawText(fMicro, c10.x0 + 10, c10.y0 + 4, "NEXT MODE", txtDim, 1.0f);
                if (p.selectedMode == 0) {
                    if (p.dfgAuto) {
                        if (p.vrrOutInt > 0) snprintf(b1, sizeof(b1), "Auto (%d FPS)", p.vrrOutInt);
                        else                 snprintf(b1, sizeof(b1), "Auto (VRR OFF)");
                    } else {
                        snprintf(b1, sizeof(b1), "Auto Target (%d FPS)", p.dfgTargetFps);
                    }
                } else {
                    snprintf(b1, sizeof(b1), "Fixed %d\x02 Frame Gen", p.selectedMode);
                }
                drawText(fBody,  c10.x0 + 10, c10.y0 + 17, b1, acc, 1.0f);

                drawText(fMicro, c01.x0 + 10, c01.y0 + 4, "GPU / DISPLAY", txtDim, 1.0f);
                snprintf(b1, sizeof(b1), "%.0f%%  \x03  %d Hz", p.gpuUtilPct, p.dispMonHz);
                drawText(fBody,  c01.x0 + 10, c01.y0 + 17, b1, txtMain, 1.0f);

                drawText(fMicro, c11.x0 + 10, c11.y0 + 4, "BENCHMARK", txtDim, 1.0f);
                if (p.benchRec) {
                    int sec = (int)p.benchSec;
                    snprintf(b1, sizeof(b1), "REC %02d:%02d  [F7 Save]", sec / 60, sec % 60);
                } else {
                    snprintf(b1, sizeof(b1), "F7 Record CSV");
                }
                drawText(fBody,  c11.x0 + 10, c11.y0 + 17, b1, p.benchRec ? acc : txtMuted, 1.0f);
            }
        }

        if (canUseFastStats) {
            outDirtyY0 = (UINT)std::clamp(m_teleY0, 0, ph);
            outDirtyY1 = (UINT)std::clamp(m_teleY1, (int)outDirtyY0, ph);
            finalizeStraightAlphaRows((int)outDirtyY0, (int)outDirtyY1);
            if (recNeedsDraw && m_recY1 > m_recY0) {
                const int ry0 = std::clamp(m_recY0, 0, ph);
                const int ry1 = std::clamp(m_recY1, ry0, ph);
                finalizeStraightAlphaRows(ry0, ry1);
                if (outHdrDirtyY0 && outHdrDirtyY1) {
                    *outHdrDirtyY0 = (UINT)ry0;
                    *outHdrDirtyY1 = (UINT)ry1;
                } else {
                    outDirtyY0 = std::min<UINT>(outDirtyY0, (UINT)ry0);
                    finalizeStraightAlphaRows((int)outDirtyY0, (int)outDirtyY1);
                }
            }
        } else {
            outDirtyY0 = 0;
            outDirtyY1 = (UINT)ph;
            finalizeStraightAlphaRows(0, ph);
        }
    }

    const uint8_t* rgbaData() const { return m_rgba.data(); }
    int width() const { return m_w; }
    int height() const { return m_h; }

private:
    bool m_fontsInit = false;
    bool m_lutInit   = false;
    uint16_t m_unpremulScale[256] = {}; // fixed-point (255<<8)/a for zero-division straight-alpha unpack
    TrueTypeFont m_segoeTitle, m_segoeHero, m_segoeBody, m_segoeBold, m_segoeSmall, m_segoeFooter, m_segoeMicro;
    TrueTypeFont m_bahnTitle, m_bahnBody, m_bahnBold, m_bahnSmall, m_bahnFooter;
    TrueTypeFont m_monoBold, m_monoMed;

    int m_w = 0, m_h = 0;
    int m_teleY0 = 0, m_teleY1 = 0;
    int m_recX = 0, m_recY0 = 0, m_recY1 = 0, m_lastRecSec = -1;
    bool m_staticReady = false;
    std::vector<uint8_t> m_premul;       // L2-resident 8-bit premultiplied RGBA (753 KB vs 3.0 MB float!)
    std::vector<uint8_t> m_staticPremul; // cached static backdrop for <0.05ms stats-only updates!
    std::vector<uint8_t> m_rgba;         // straight-alpha RGBA8 output (w * h * 4)

    void ensureUnpremulLut() {
        if (m_lutInit) return;
        m_lutInit = true;
        m_unpremulScale[0] = 0;
        for (int a = 1; a < 256; a++) {
            m_unpremulScale[a] = (uint16_t)((255u * 256u + (unsigned)(a / 2)) / (unsigned)a);
        }
    }

    void beginCanvas(int w, int h) {
        m_w = std::clamp(w, 1, MAX_W);
        m_h = std::clamp(h, 1, MAX_H);
        m_premul.assign((size_t)m_w * (size_t)m_h * 4u, 0u);
        m_rgba.resize((size_t)m_w * (size_t)m_h * 4u);
    }

    static inline uint8_t toU8(float f) {
        int v = (int)(f * 255.0f + 0.5f);
        return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }

    inline void blendPixelU8(int x, int y, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t a8) {
        if ((unsigned)x >= (unsigned)m_w || (unsigned)y >= (unsigned)m_h || a8 == 0u) return;
        uint8_t* p = &m_premul[((size_t)y * (size_t)m_w + (size_t)x) * 4u];
        if (a8 == 255u) {
            p[0] = cr; p[1] = cg; p[2] = cb; p[3] = 255u;
            return;
        }
        const uint32_t a = a8;
        const uint32_t inv = 255u - a;
        p[0] = (uint8_t)((cr * a + p[0] * inv + 127u) / 255u);
        p[1] = (uint8_t)((cg * a + p[1] * inv + 127u) / 255u);
        p[2] = (uint8_t)((cb * a + p[2] * inv + 127u) / 255u);
        p[3] = (uint8_t)(a + ((p[3] * inv + 127u) / 255u));
    }

    inline void blendPixel(int x, int y, UiColor c, float a) {
        if (a <= 0.002f) return;
        uint8_t a8 = (a >= 0.998f) ? 255u : toU8(a);
        blendPixelU8(x, y, toU8(c.r), toU8(c.g), toU8(c.b), a8);
    }

    void finalizeStraightAlphaRows(int yStart, int yEnd) {
        yStart = std::clamp(yStart, 0, m_h);
        yEnd   = std::clamp(yEnd, yStart, m_h);
        const size_t iStart = (size_t)yStart * (size_t)m_w;
        const size_t iEnd   = (size_t)yEnd   * (size_t)m_w;
        const uint8_t* src = m_premul.data();
        uint8_t* dst = m_rgba.data();
        for (size_t i = iStart; i < iEnd; i++) {
            const size_t o = i * 4u;
            const uint8_t pa = src[o + 3u];
            if (pa == 255u) {
                dst[o + 0u] = src[o + 0u];
                dst[o + 1u] = src[o + 1u];
                dst[o + 2u] = src[o + 2u];
                dst[o + 3u] = 255u;
            } else if (pa > 0u) {
                const uint32_t sc = m_unpremulScale[pa];
                uint32_t r = ((uint32_t)src[o + 0u] * sc + 128u) >> 8u;
                uint32_t g = ((uint32_t)src[o + 1u] * sc + 128u) >> 8u;
                uint32_t b = ((uint32_t)src[o + 2u] * sc + 128u) >> 8u;
                dst[o + 0u] = (uint8_t)(r > 255u ? 255u : r);
                dst[o + 1u] = (uint8_t)(g > 255u ? 255u : g);
                dst[o + 2u] = (uint8_t)(b > 255u ? 255u : b);
                dst[o + 3u] = pa;
            } else {
                dst[o + 0u] = dst[o + 1u] = dst[o + 2u] = dst[o + 3u] = 0u;
            }
        }
    }

    static inline float sdRounded(float px, float py, float cx, float cy, float hx, float hy, float r) {
        float qx = fabsf(px - cx) - hx + r;
        float qy = fabsf(py - cy) - hy + r;
        float mx = std::max(qx, 0.0f), my = std::max(qy, 0.0f);
        return sqrtf(mx * mx + my * my) + std::min(std::max(qx, qy), 0.0f) - r;
    }

    static inline float sdChamfer(float px, float py, float cx, float cy, float hx, float hy, float cut, bool topCut = true, bool botCut = true) {
        float dx = fabsf(px - cx) - hx;
        float dy = fabsf(py - cy) - hy;
        float dBox = std::max(dx, dy);
        bool isTop = (py < cy);
        if ((isTop && topCut) || (!isTop && botCut)) {
            float dDiag = (fabsf(px - cx) + fabsf(py - cy) - (hx + hy - cut)) * 0.70710678f;
            return std::max(dBox, dDiag);
        }
        return dBox;
    }

    // Bespoke Vice City / Leonida Sunset Hero Banner artwork (baked into static cache ONCE — 0.00ms live cost!)
    // Draws: twilight-to-coral sky gradient, sliced retro-Miami sun, stylized curving palm silhouette,
    // glowing ocean horizon shimmer line, and neon pink-to-cyan rim — all clipped cleanly to the rounded hero box!
    void drawViceHeroBanner(int hx0, int hy0, int hx1, int hy1, float rad, UiColor viceGold, UiColor vicePink, UiColor viceCyan) {
        const float fx0 = (float)hx0, fy0 = (float)hy0, fx1 = (float)hx1, fy1 = (float)hy1;
        const float cx = (fx0 + fx1) * 0.5f, cy = (fy0 + fy1) * 0.5f;
        const float hx = (fx1 - fx0) * 0.5f, hy = (fy1 - fy0) * 0.5f;
        const float hSpan = std::max(fy1 - fy0, 1.0f);
        const float horizY = fy1 - 21.0f; // horizon line cleanly separates sunset sky (FPS) from twilight water (telemetry strip)

        // Retro sliced Miami sun centered in the open sunset sky between the FPS readout and the multiplier badge!
        const float sunCx = fx1 - 182.0f;
        const float sunCy = horizY - 3.0f;
        const float sunR  = 24.0f;

        // Helper: distance from point p to segment (a, b) for crisp anti-aliased palm trunk & fronds
        auto sdSeg = [](float px, float py, float ax, float ay, float bx, float by, float& outT) -> float {
            float pax = px - ax, pay = py - ay;
            float bax = bx - ax, bay = by - ay;
            float denom = bax * bax + bay * bay;
            float t = denom > 1e-5f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
            outT = t;
            float dx = pax - bax * t, dy = pay - bay * t;
            return sqrtf(dx * dx + dy * dy);
        };

        // Palm tree anchor on far-right edge (strictly right of multiplier badge, zero text overlap!)
        const float pBaseX = fx1 - 15.0f, pBaseY = fy1 - 1.0f;
        const float pMidX  = fx1 - 21.0f, pMidY  = fy0 + 36.0f;
        const float pTopX  = fx1 - 24.0f, pTopY  = fy0 + 18.0f;

        // 6 graceful arching palm frond endpoints radiating from (pTopX, pTopY)
        struct Frond { float mx, my, ex, ey; };
        const Frond fronds[6] = {
            { pTopX - 11.0f, pTopY - 4.0f, pTopX - 21.0f, pTopY + 5.0f  }, // upper-left arch
            { pTopX - 9.0f,  pTopY + 2.0f, pTopX - 18.0f, pTopY + 14.0f }, // lower-left droop
            { pTopX - 5.0f,  pTopY - 9.0f, pTopX - 13.0f, pTopY - 10.0f }, // crown-left
            { pTopX + 6.0f,  pTopY - 8.0f, pTopX + 15.0f, pTopY - 5.0f  }, // crown-right
            { pTopX + 10.0f, pTopY - 2.0f, pTopX + 19.0f, pTopY + 7.0f  }, // upper-right arch
            { pTopX + 8.0f,  pTopY + 4.0f, pTopX + 15.0f, pTopY + 15.0f }  // lower-right droop
        };

        const int ix0 = std::max(0, hx0 - 1), ix1 = std::min(m_w, hx1 + 1);
        const int iy0 = std::max(0, hy0 - 1), iy1 = std::min(m_h, hy1 + 1);
        for (int y = iy0; y < iy1; ++y) {
            const float py = y + 0.5f;
            const float ty = std::clamp((py - fy0) / hSpan, 0.0f, 1.0f);

            // Multi-stop Leonida twilight sky -> coral horizon -> deep violet water reflection
            UiColor skyCol;
            if (py <= horizY) {
                float sy = std::clamp((py - fy0) / std::max(horizY - fy0, 1.0f), 0.0f, 1.0f);
                if (sy < 0.58f)
                    skyCol = UiColor::lerp(UiColor::rgb(34, 13, 58), UiColor::rgb(82, 20, 74), sy / 0.58f);
                else
                    skyCol = UiColor::lerp(UiColor::rgb(82, 20, 74), UiColor::rgb(138, 42, 74), (sy - 0.58f) / 0.42f);
            } else {
                float wy = std::clamp((py - horizY) / std::max(fy1 - horizY, 1.0f), 0.0f, 1.0f);
                skyCol = UiColor::lerp(UiColor::rgb(46, 15, 58), UiColor::rgb(20, 9, 34), wy);
            }

            // Compute subtle retro sun scanline slice factor for this row
            float sliceKeep = 1.0f;
            if (py > sunCy - 3.0f && py < horizY) {
                float dy = py - (sunCy - 3.0f);
                // 4 horizontal gaps widening downward (classic Vice City synthwave sun)
                const float gY[4] = { 3.5f, 8.5f, 14.0f, 19.5f };
                const float gH[4] = { 0.85f, 1.20f, 1.55f, 1.95f };
                for (int gi = 0; gi < 4; ++gi) {
                    float dd = fabsf(dy - gY[gi]) - gH[gi];
                    if (dd < 0.7f) sliceKeep = std::min(sliceKeep, std::clamp((dd + 0.7f) / 1.4f, 0.0f, 1.0f));
                }
            }

            for (int x = ix0; x < ix1; ++x) {
                const float px = x + 0.5f;
                const float dBox = sdRounded(px, py, cx, cy, hx, hy, rad);
                const float boxCov = std::clamp(0.5f - dBox, 0.0f, 1.0f);
                if (boxCov <= 0.0f) continue;

                // Subtle horizontal depth shading (darker left behind big FPS numbers for razor-sharp readability!)
                const float tx = std::clamp((px - fx0) / std::max(fx1 - fx0, 1.0f), 0.0f, 1.0f);
                UiColor col = UiColor::lerp(skyCol.mul(0.76f), skyCol, smoothstepF(0.18f, 0.65f, tx));

                // Soft atmospheric sun bloom & sliced Miami sun disc above horizon
                const float sdx = px - sunCx, sdy = py - sunCy;
                const float sDist = sqrtf(sdx * sdx + sdy * sdy);
                if (sDist < sunR * 2.5f) {
                    float bloom = std::max(0.0f, 1.0f - sDist / (sunR * 2.5f));
                    col = UiColor::lerp(col, UiColor::lerp(vicePink, viceGold, 0.45f), bloom * bloom * 0.24f);
                }
                if (py <= horizY && sDist < sunR + 1.0f) {
                    float sunCov = std::clamp(sunR + 0.5f - sDist, 0.0f, 1.0f) * sliceKeep;
                    if (sunCov > 0.0f) {
                        float st = std::clamp((py - (sunCy - sunR)) / (sunR * 1.45f), 0.0f, 1.0f);
                        UiColor sunCol = (st < 0.52f)
                            ? UiColor::lerp(UiColor::rgb(255, 224, 96), UiColor::rgb(255, 118, 70), st / 0.52f)
                            : UiColor::lerp(UiColor::rgb(255, 118, 70), UiColor::rgb(255, 44, 142), (st - 0.52f) / 0.48f);
                        col = UiColor::lerp(col, sunCol, sunCov * 0.72f);
                    }
                }

                // Subtle Miami Ocean Drive Art-Deco skyline silhouettes along horizon (framing the sun cleanly)
                if (py <= horizY && px > fx1 - 240.0f && px < fx1 - 46.0f) {
                    const float rx = fx1 - px; // distance from right edge
                    float bH = 0.0f;
                    if (rx >= 218.0f && rx < 234.0f) bH = 10.0f;
                    else if (rx >= 200.0f && rx < 216.0f) bH = 16.0f;
                    else if (rx >= 186.0f && rx < 198.0f) bH = 11.0f;
                    else if (rx >= 134.0f && rx < 152.0f) bH = 14.0f;
                    else if (rx >= 114.0f && rx < 132.0f) bH = 19.0f;
                    else if (rx >= 98.0f  && rx < 112.0f) bH = 12.0f;
                    else if (rx >= 58.0f  && rx < 76.0f)  bH = 15.0f;
                    if (bH > 0.0f && py >= horizY - bH) {
                        col = UiColor::lerp(col, UiColor::rgb(26, 8, 44), 0.54f);
                    }
                }

                // Glowing water reflection ripples directly under the sun below the horizon
                if (py > horizY) {
                    float wy = py - horizY;
                    float refW = sunR * (1.25f - 0.025f * wy);
                    float rx = fabsf(px - sunCx);
                    if (rx < refW) {
                        float rFade = (1.0f - rx / refW) * std::max(0.0f, 1.0f - wy / 19.0f);
                        float ripple = 0.55f + 0.45f * sinf(wy * 2.1f);
                        col = UiColor::lerp(col, UiColor::lerp(viceGold, vicePink, wy / 19.0f), rFade * ripple * 0.42f);
                    }
                }

                // Razor-thin glowing Miami neon horizon reflection line
                float hDist = fabsf(py - horizY);
                if (hDist < 1.35f) {
                    float hCov = std::clamp(1.0f - hDist / 1.35f, 0.0f, 1.0f);
                    UiColor hCol = (tx < 0.55f) ? UiColor::lerp(vicePink, viceGold, tx / 0.55f)
                                                : UiColor::lerp(viceGold, viceCyan, (tx - 0.55f) / 0.45f);
                    col = UiColor::lerp(col, hCol, hCov * 0.72f);
                }

                // Stylized dark-plum Twin Palm silhouettes on far right (px > fx1 - 54)
                if (px > fx1 - 54.0f) {
                    float t1 = 0.0f, t2 = 0.0f;
                    float dTrunk1 = sdSeg(px, py, pBaseX, pBaseY, pMidX, pMidY, t1) - (2.7f - 0.7f * t1);
                    float dTrunk2 = sdSeg(px, py, pMidX, pMidY, pTopX, pTopY, t2) - (1.9f - 0.6f * t2);
                    float dPalm = std::min(dTrunk1, dTrunk2);
                    for (int fi = 0; fi < 6; ++fi) {
                        float ft1 = 0.0f, ft2 = 0.0f;
                        float df1 = sdSeg(px, py, pTopX, pTopY, fronds[fi].mx, fronds[fi].my, ft1) - (1.8f - 0.4f * ft1);
                        float df2 = sdSeg(px, py, fronds[fi].mx, fronds[fi].my, fronds[fi].ex, fronds[fi].ey, ft2) - (1.35f - 0.9f * ft2);
                        dPalm = std::min(dPalm, std::min(df1, df2));
                    }
                    // Second smaller leaning palm near bottom-right corner
                    float p2Bx = fx1 - 5.0f, p2By = fy1 - 1.0f, p2Tx = fx1 - 12.0f, p2Ty = fy0 + 36.0f;
                    float t3 = 0.0f;
                    dPalm = std::min(dPalm, sdSeg(px, py, p2Bx, p2By, p2Tx, p2Ty, t3) - (1.7f - 0.5f * t3));
                    float ft3 = 0.0f;
                    dPalm = std::min(dPalm, sdSeg(px, py, p2Tx, p2Ty, p2Tx - 12.0f, p2Ty + 3.0f, ft3) - (1.2f - 0.7f * ft3));
                    dPalm = std::min(dPalm, sdSeg(px, py, p2Tx, p2Ty, p2Tx - 8.0f,  p2Ty - 6.0f, ft3) - (1.2f - 0.7f * ft3));
                    dPalm = std::min(dPalm, sdSeg(px, py, p2Tx, p2Ty, p2Tx + 8.0f,  p2Ty - 3.0f, ft3) - (1.2f - 0.7f * ft3));

                    float palmCov = std::clamp(0.6f - dPalm, 0.0f, 1.0f);
                    if (palmCov > 0.0f) {
                        col = UiColor::lerp(col, UiColor::rgb(18, 6, 30), palmCov * 0.94f);
                    }
                }

                blendPixelU8(x, y, toU8(col.r), toU8(col.g), toU8(col.b), toU8(0.97f * boxCov));
            }
        }

        // Left vertical sunset neon accent bar inside hero deck + crisp neon pink-to-cyan border
        fillRoundedRect(fx0 + 4.0f, fy0 + 7.0f, fx0 + 7.0f, fy1 - 7.0f, 1.5f, viceGold, vicePink, 0.98f);
        strokeRoundedRect(fx0, fy0, fx1, fy1, rad, 1.3f, UiColor::lerp(vicePink, viceGold, 0.28f), UiColor::lerp(viceCyan, vicePink, 0.25f), 0.94f);
    }

    static inline float smoothstepF(float e0, float e1, float x) {
        float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-5f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // Perimeter-only drop shadow (skips 96% interior pixels -> ~30x faster!)
    void drawDropShadow(float x0, float y0, float x1, float y1, float r, float spread, float maxAlpha) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f + 1.0f;
        float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        int ix0 = std::max(0, (int)floorf(x0 - spread - 1.0f));
        int iy0 = std::max(0, (int)floorf(y0 - spread - 1.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + spread + 1.0f));
        int iy1 = std::min(m_h, (int)ceilf(y1 + spread + 2.0f));
        int inX0 = (int)ceilf(x0 + r + 1.0f), inX1 = (int)floorf(x1 - r - 1.0f);
        int inY0 = (int)ceilf(y0 + r + 2.0f), inY1 = (int)floorf(y1 - r - 1.0f);
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            bool skipMid = (y >= inY0 && y < inY1 && inX1 > inX0);
            for (int x = ix0; x < ix1; x++) {
                if (skipMid && x == inX0) { x = inX1 - 1; continue; }
                float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                if (d > 0.0f && d < spread) {
                    float t = 1.0f - d / spread;
                    blendPixelU8(x, y, 0u, 0u, 0u, toU8(t * t * maxAlpha));
                }
            }
        }
    }

    // Fast 4-corner-only SDF fillRoundedRect (zero sqrtf on 98% interior pixels -> ~50x faster!)
    void fillRoundedRect(float x0, float y0, float x1, float y1, float r, UiColor cTop, UiColor cBot, float alpha) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        r = std::min(r, std::min(hx, hy));
        int ix0 = std::max(0, (int)floorf(x0 - 1.0f));
        int iy0 = std::max(0, (int)floorf(y0 - 1.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + 1.0f));
        int iy1 = std::min(m_h, (int)ceilf(y1 + 1.0f));
        int flatX0 = std::clamp((int)ceilf(x0 + r + 0.5f), ix0, ix1);
        int flatX1 = std::clamp((int)floorf(x1 - r - 0.5f), flatX0, ix1);
        int flatY0 = (int)ceilf(y0 + r + 0.5f);
        int flatY1 = (int)floorf(y1 - r - 0.5f);
        int edgeX0 = std::clamp((int)ceilf(x0 + 0.5f), ix0, ix1);
        int edgeX1 = std::clamp((int)floorf(x1 - 0.5f), edgeX0, ix1);
        float invH = 1.0f / std::max(y1 - y0, 1.0f);
        uint8_t aFull = toU8(alpha);
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            UiColor c = UiColor::lerp(cTop, cBot, (py - y0) * invH);
            uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
            if (y >= flatY0 && y < flatY1) {
                for (int x = ix0; x < edgeX0; x++) {
                    float cov = std::clamp(0.5f - (x0 - (x + 0.5f)), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
                for (int x = edgeX0; x < edgeX1; x++) blendPixelU8(x, y, cr, cg, cb, aFull);
                for (int x = edgeX1; x < ix1; x++) {
                    float cov = std::clamp(0.5f - ((x + 0.5f) - x1), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            } else {
                float covY = std::clamp(0.5f - (fabsf(py - cy) - hy), 0.0f, 1.0f);
                uint8_t aSpan = toU8(covY * alpha);
                for (int x = ix0; x < flatX0; x++) {
                    float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                    float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
                if (aSpan > 0u) {
                    for (int x = flatX0; x < flatX1; x++) blendPixelU8(x, y, cr, cg, cb, aSpan);
                }
                for (int x = flatX1; x < ix1; x++) {
                    float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                    float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            }
        }
    }

    void fillRoundedRectClippedTop(float x0, float y0, float x1, float yCut, float r, UiColor cTop, UiColor cBot, float alpha) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + yCut + r) * 0.5f;
        float hx = (x1 - x0) * 0.5f, hy = (yCut + r - y0) * 0.5f;
        int ix0 = std::max(0, (int)floorf(x0 - 1.0f));
        int iy0 = std::max(0, (int)floorf(y0 - 1.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + 1.0f));
        int iy1 = std::min(m_h, (int)ceilf(yCut));
        int flatX0 = std::clamp((int)ceilf(x0 + r + 0.5f), ix0, ix1);
        int flatX1 = std::clamp((int)floorf(x1 - r - 0.5f), flatX0, ix1);
        int flatY0 = (int)ceilf(y0 + r + 0.5f);
        int edgeX0 = std::clamp((int)ceilf(x0 + 0.5f), ix0, ix1);
        int edgeX1 = std::clamp((int)floorf(x1 - 0.5f), edgeX0, ix1);
        float invH = 1.0f / std::max(yCut - y0, 1.0f);
        uint8_t aFull = toU8(alpha);
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            UiColor c = UiColor::lerp(cTop, cBot, (py - y0) * invH);
            uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
            if (y >= flatY0) {
                for (int x = ix0; x < edgeX0; x++) {
                    float cov = std::clamp(0.5f - (x0 - (x + 0.5f)), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
                for (int x = edgeX0; x < edgeX1; x++) blendPixelU8(x, y, cr, cg, cb, aFull);
                for (int x = edgeX1; x < ix1; x++) {
                    float cov = std::clamp(0.5f - ((x + 0.5f) - x1), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            } else {
                float covY = std::clamp(0.5f - (y0 - py), 0.0f, 1.0f);
                uint8_t aSpan = toU8(covY * alpha);
                for (int x = ix0; x < flatX0; x++) {
                    float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                    float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
                if (aSpan > 0u) {
                    for (int x = flatX0; x < flatX1; x++) blendPixelU8(x, y, cr, cg, cb, aSpan);
                }
                for (int x = flatX1; x < ix1; x++) {
                    float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                    float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            }
        }
    }

    // Perimeter-only strokeRoundedRect (skips 98% interior pixels -> ~75x faster!)
    void strokeRoundedRect(float x0, float y0, float x1, float y1, float r, float thick, UiColor cTop, UiColor cBot, float alpha) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        r = std::min(r, std::min(hx, hy));
        int ix0 = std::max(0, (int)floorf(x0 - 2.0f));
        int iy0 = std::max(0, (int)floorf(y0 - 2.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + 2.0f));
        int iy1 = std::min(m_h, (int)ceilf(y1 + 2.0f));
        float padIn = std::max(r, thick) + 2.0f;
        int inX0 = (int)ceilf(x0 + thick + 2.0f), inX1 = (int)floorf(x1 - thick - 2.0f);
        int inY0 = (int)ceilf(y0 + padIn),       inY1 = (int)floorf(y1 - padIn);
        float invH = 1.0f / std::max(y1 - y0, 1.0f);
        float halfT = thick * 0.5f;
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            UiColor c = UiColor::lerp(cTop, cBot, (py - y0) * invH);
            uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
            bool skipMid = (y >= inY0 && y < inY1 && inX1 > inX0);
            for (int x = ix0; x < ix1; x++) {
                if (skipMid && x == inX0) { x = inX1 - 1; continue; }
                float d = sdRounded(x + 0.5f, py, cx, cy, hx, hy, r);
                float ring = halfT + 0.5f - fabsf(d + halfT);
                if (ring > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(std::min(ring, 1.0f) * alpha));
            }
        }
    }

    void fillChamferedRect(float x0, float y0, float x1, float y1, float cut, UiColor cTop, UiColor cBot, float alpha, bool topCut = true, bool botCut = true) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        int ix0 = std::max(0, (int)floorf(x0 - 1.0f));
        int iy0 = std::max(0, (int)floorf(y0 - 1.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + 1.0f));
        int iy1 = std::min(m_h, (int)ceilf(y1 + 1.0f));
        int flatY0 = topCut ? (int)ceilf(y0 + cut + 1.0f) : (int)ceilf(y0 + 1.0f);
        int flatY1 = botCut ? (int)floorf(y1 - cut - 1.0f) : (int)floorf(y1 - 1.0f);
        int edgeX0 = std::clamp((int)ceilf(x0 + 0.5f), ix0, ix1);
        int edgeX1 = std::clamp((int)floorf(x1 - 0.5f), edgeX0, ix1);
        float invH = 1.0f / std::max(y1 - y0, 1.0f);
        uint8_t aFull = toU8(alpha);
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            UiColor c = UiColor::lerp(cTop, cBot, (py - y0) * invH);
            uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
            if (y >= flatY0 && y < flatY1) {
                for (int x = ix0; x < edgeX0; x++) {
                    float cov = std::clamp(0.5f - (x0 - (x + 0.5f)), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
                for (int x = edgeX0; x < edgeX1; x++) blendPixelU8(x, y, cr, cg, cb, aFull);
                for (int x = edgeX1; x < ix1; x++) {
                    float cov = std::clamp(0.5f - ((x + 0.5f) - x1), 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            } else {
                for (int x = ix0; x < ix1; x++) {
                    float d = sdChamfer(x + 0.5f, py, cx, cy, hx, hy, cut, topCut, botCut);
                    float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
                }
            }
        }
    }

    void strokeChamferedRect(float x0, float y0, float x1, float y1, float cut, float thick, UiColor cTop, UiColor cBot, float alpha) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        int ix0 = std::max(0, (int)floorf(x0 - 2.0f));
        int iy0 = std::max(0, (int)floorf(y0 - 2.0f));
        int ix1 = std::min(m_w, (int)ceilf(x1 + 2.0f));
        int iy1 = std::min(m_h, (int)ceilf(y1 + 2.0f));
        int inX0 = (int)ceilf(x0 + thick + 2.0f), inX1 = (int)floorf(x1 - thick - 2.0f);
        int inY0 = (int)ceilf(y0 + cut + 2.0f),   inY1 = (int)floorf(y1 - cut - 2.0f);
        float invH = 1.0f / std::max(y1 - y0, 1.0f);
        float halfT = thick * 0.5f;
        for (int y = iy0; y < iy1; y++) {
            float py = y + 0.5f;
            UiColor c = UiColor::lerp(cTop, cBot, (py - y0) * invH);
            uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
            bool skipMid = (y >= inY0 && y < inY1 && inX1 > inX0);
            for (int x = ix0; x < ix1; x++) {
                if (skipMid && x == inX0) { x = inX1 - 1; continue; }
                float d = sdChamfer(x + 0.5f, py, cx, cy, hx, hy, cut);
                float ring = halfT + 0.5f - fabsf(d + halfT);
                if (ring > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(std::min(ring, 1.0f) * alpha));
            }
        }
    }

    void fillCircle(float cx, float cy, float r, UiColor c, float alpha) {
        int ix0 = std::max(0, (int)floorf(cx - r - 1.0f));
        int iy0 = std::max(0, (int)floorf(cy - r - 1.0f));
        int ix1 = std::min(m_w, (int)ceilf(cx + r + 1.0f));
        int iy1 = std::min(m_h, (int)ceilf(cy + r + 1.0f));
        uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
        for (int y = iy0; y < iy1; y++) {
            float dy = (y + 0.5f) - cy;
            for (int x = ix0; x < ix1; x++) {
                float dx = (x + 0.5f) - cx;
                float d = sqrtf(dx * dx + dy * dy) - r;
                float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (cov > 0.002f) blendPixelU8(x, y, cr, cg, cb, toU8(cov * alpha));
            }
        }
    }

    // Fast polynomial radial glow (zero expf() calls!)
    void drawAmbientGlow(float cx, float cy, float rx, float ry, UiColor c, float strength) {
        float radX = rx * 1.4f, radY = ry * 1.4f;
        int ix0 = std::max(0, (int)floorf(cx - radX));
        int iy0 = std::max(0, (int)floorf(cy - radY));
        int ix1 = std::min(m_w, (int)ceilf(cx + radX));
        int iy1 = std::min(m_h, (int)ceilf(cy + radY));
        float invRx = 1.0f / radX, invRy = 1.0f / radY;
        float addR = c.r * strength, addG = c.g * strength, addB = c.b * strength;
        for (int y = iy0; y < iy1; y++) {
            float dy = ((y + 0.5f) - cy) * invRy;
            float dy2 = dy * dy;
            uint8_t* row = &m_premul[(size_t)y * (size_t)m_w * 4u];
            for (int x = ix0; x < ix1; x++) {
                float dx = ((x + 0.5f) - cx) * invRx;
                float u = 1.0f - (dx * dx + dy2);
                if (u > 0.0f) {
                    float g = u * u;
                    uint8_t* p = row + (size_t)x * 4u;
                    uint8_t pa = p[3];
                    if (pa > 24u) {
                        int nr = (int)p[0] + (int)(addR * g * (float)pa);
                        int ng = (int)p[1] + (int)(addG * g * (float)pa);
                        int nb = (int)p[2] + (int)(addB * g * (float)pa);
                        p[0] = (uint8_t)(nr > pa ? pa : nr);
                        p[1] = (uint8_t)(ng > pa ? pa : ng);
                        p[2] = (uint8_t)(nb > pa ? pa : nb);
                    }
                }
            }
        }
    }

    void drawDivider(float x0, float x1, float y, UiColor c, float alpha) {
        int iy = (int)lroundf(y);
        if (iy < 0 || iy >= m_h) return;
        int ix0 = std::max(0, (int)floorf(x0));
        int ix1 = std::min(m_w, (int)ceilf(x1));
        uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
        for (int x = ix0; x < ix1; x++) {
            float fL = std::clamp(((float)x - x0) / 32.0f, 0.0f, 1.0f);
            float fR = std::clamp((x1 - (float)x) / 32.0f, 0.0f, 1.0f);
            blendPixelU8(x, iy, cr, cg, cb, toU8(alpha * fL * fR));
        }
    }

    void drawVertDivider(float x, float y0, float y1, UiColor c, float alpha) {
        int ix = (int)lroundf(x);
        if (ix < 0 || ix >= m_w) return;
        int iy0 = std::max(0, (int)floorf(y0));
        int iy1 = std::min(m_h, (int)ceilf(y1));
        uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
        for (int y = iy0; y < iy1; y++) {
            float fT = std::clamp(((float)y - y0) / 8.0f, 0.0f, 1.0f);
            float fB = std::clamp((y1 - (float)y) / 8.0f, 0.0f, 1.0f);
            blendPixelU8(ix, y, cr, cg, cb, toU8(alpha * fT * fB));
        }
    }

    void drawToggleSwitch(int x, int y, bool on, UiColor acc, UiColor trackBg, UiColor rim) {
        const float w = 30.0f, h = 16.0f;
        UiColor trFill = on ? acc.mul(0.80f) : trackBg;
        UiColor trRim  = on ? acc : rim;
        fillRoundedRect((float)x, (float)y, (float)x + w, (float)y + h, h * 0.5f, trFill.mul(1.12f), trFill.mul(0.88f), 0.96f);
        strokeRoundedRect((float)x, (float)y, (float)x + w, (float)y + h, h * 0.5f, 1.0f, trRim, trRim, 0.85f);
        float kx = on ? ((float)x + w - 8.0f) : ((float)x + 8.0f);
        float ky = (float)y + h * 0.5f;
        fillCircle(kx, ky + 0.6f, 5.6f, UiColor{0,0,0}, 0.28f);
        fillCircle(kx, ky, 5.4f, on ? UiColor::rgb(255, 255, 255) : UiColor::rgb(176, 188, 206), 1.0f);
    }

    void drawProgressBar(float x0, float y0, float x1, float y1, float frac, UiColor acc, UiColor trackBg) {
        float r = (y1 - y0) * 0.5f;
        fillRoundedRect(x0, y0, x1, y1, r, trackBg, trackBg, 0.95f);
        float fw = (x1 - x0) * std::clamp(frac, 0.0f, 1.0f);
        if (fw > 2.0f) {
            fillRoundedRect(x0, y0, x0 + std::max(fw, r * 2.0f), y1, r, acc, acc.mul(0.75f), 0.98f);
        }
    }

    void drawSegmentedBar(float x0, float y0, float x1, float y1, int segs, float frac, UiColor acc, UiColor trackBg) {
        float gap = 2.0f;
        float sw = ((x1 - x0) - gap * (segs - 1)) / (float)segs;
        int lit = (int)lroundf(std::clamp(frac, 0.0f, 1.0f) * (float)segs);
        for (int i = 0; i < segs; i++) {
            float sx0 = x0 + i * (sw + gap);
            float sx1 = sx0 + sw;
            UiColor c = (i < lit) ? acc : trackBg;
            fillRoundedRect(sx0, y0, sx1, y1, 1.5f, c, c.mul(0.85f), (i < lit) ? 0.96f : 0.85f);
        }
    }

    void drawText(const TrueTypeFont& font, int x, int y, const char* s, UiColor c, float alpha) {
        if (!font.ready() || !s) return;
        const uint8_t cr = toU8(c.r), cg = toU8(c.g), cb = toU8(c.b);
        const uint32_t aScale = toU8(alpha);
        int cx = x;
        for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
            const auto& g = font.getGlyph(*p);
            if (g.w > 0 && g.h > 0 && !g.alpha.empty()) {
                int gx0 = cx + g.offX;
                int gy0 = y  + g.offY;
                for (int gy = 0; gy < g.h; gy++) {
                    int py = gy0 + gy;
                    if ((unsigned)py >= (unsigned)m_h) continue;
                    const uint8_t* gRow = &g.alpha[(size_t)gy * (size_t)g.w];
                    for (int gx = 0; gx < g.w; gx++) {
                        uint8_t a8 = gRow[gx];
                        if (a8 == 0u) continue;
                        uint8_t effA = (aScale == 255u) ? a8 : (uint8_t)((a8 * aScale + 127u) / 255u);
                        blendPixelU8(gx0 + gx, py, cr, cg, cb, effA);
                    }
                }
            }
            cx += g.advX;
        }
    }

    void renderCompact(const ModernRenderParams& p, const ThemeAccent& ta, UINT& outW, UINT& outH) {
        const bool isTact    = (p.themeId == THEME_TACTICAL);
        const bool isMin     = (p.themeId == THEME_MINIMAL);
        const bool isVice    = (p.themeId == THEME_VICE);
        const bool isCrim    = (p.themeId == THEME_CRIMSON);
        const bool isLight   = (p.themeId == THEME_LIGHT);
        const bool isAurora  = (p.themeId == THEME_AURORA);
        const bool isEmerald = (p.themeId == THEME_EMERALD);
        const bool isAmber   = (p.themeId == THEME_AMBER);
        const bool isSakura  = (p.themeId == THEME_SAKURA);
        const TrueTypeFont& fBody = isTact ? m_bahnBody : m_segoeBody;
        const TrueTypeFont& fBold = isTact ? m_bahnBold : m_segoeBold;

        char msBuf[16];
        if (p.mlfgGpuMs >= 10.0f)      snprintf(msBuf, sizeof(msBuf), "%.1f ms", p.mlfgGpuMs);
        else if (p.mlfgGpuMs > 0.05f)  snprintf(msBuf, sizeof(msBuf), "%.2f ms", p.mlfgGpuMs);
        else                           snprintf(msBuf, sizeof(msBuf), "-- ms");

        char badge[20] = {};
        char mainTxt[96] = {};
        UiColor badgeFill = ta.primaryFill;
        if (p.showLogToast) {
            snprintf(badge, sizeof(badge), "LOG");
            if (p.logFeedResult == 2) {
                snprintf(mainTxt, sizeof(mainTxt), "Log Saved: %.28s", (p.logFeedFolder && p.logFeedFolder[0]) ? p.logFeedFolder : "Game Dir");
                badgeFill = UiColor::rgb(20, 146, 86);
            } else if (p.logFeedResult == 3) {
                snprintf(mainTxt, sizeof(mainTxt), "Collect Log failed");
                badgeFill = UiColor::rgb(190, 44, 44);
            } else {
                snprintf(mainTxt, sizeof(mainTxt), "Collecting diagnostic log...");
            }
        } else if (p.showBenchToast) {
            snprintf(badge, sizeof(badge), "BENCH");
            if (p.benchFeedState == 1) {
                snprintf(mainTxt, sizeof(mainTxt), "Recording started  \x03  F7 to stop & save");
                badgeFill = UiColor::rgb(190, 36, 44);
            } else {
                snprintf(mainTxt, sizeof(mainTxt), "Benchmark saved  (CSV + report)");
                badgeFill = UiColor::rgb(20, 146, 86);
            }
        } else if (p.showPackMissingToast) {
            snprintf(badge, sizeof(badge), "RDNA2");
            snprintf(mainTxt, sizeof(mainTxt), "INT8 pack missing  \x03  Run setup_shaders.bat");
            badgeFill = UiColor::rgb(196, 118, 16);
        } else if (p.showLiveProfToast) {
            snprintf(badge, sizeof(badge), p.isRdna3 ? "RDNA3" : "RDNA2");
            snprintf(mainTxt, sizeof(mainTxt), "Mode: %s  (Live)", p.modeTag ? p.modeTag : "");
        } else if (p.benchRec) {
            int sec = (int)p.benchSec;
            snprintf(badge, sizeof(badge), "REC %02d:%02d", sec / 60, sec % 60);
            badgeFill = UiColor::rgb(186, 34, 42);
            if (p.fgActive) snprintf(mainTxt, sizeof(mainTxt), "%d\x02  \x03  %.0f \x01 %.0f FPS  \x03  %s", p.activeMult, p.baseFps, p.outFps, msBuf);
            else            snprintf(mainTxt, sizeof(mainTxt), "FG OFF  \x03  %.0f FPS", p.baseFps);
        } else if (p.fgActive) {
            const bool isAdaptPill = (p.selectedMode == 0 && p.dfgAdaptive && p.adaptiveRatio >= 1.0f);
            const float rMult = (p.baseFps > 1.0f && p.outFps > 1.0f) ? (p.outFps / p.baseFps) : 0.0f;
            const bool mWarn = (!isAdaptPill && p.activeMult >= 2 && p.baseFps > 5.0f && rMult < ((float)p.activeMult * 0.80f));
            if (mWarn) badgeFill = UiColor::rgb(196, 48, 48);
            if (isAdaptPill)         snprintf(badge, sizeof(badge), "Adapt %.2f\x02", p.adaptiveRatio);
            else if (p.selectedMode == 0) snprintf(badge, sizeof(badge), "Auto %d\x02", p.activeMult);
            else                     snprintf(badge, sizeof(badge), "%d\x02", p.activeMult);
            if (rMult > 0.05f)
                snprintf(mainTxt, sizeof(mainTxt), "%.0f \x01 %.0f (%.2f\x02)  \x03  %s  \x03  %s", p.baseFps, p.outFps, rMult, msBuf, hudStatusShort(p.hudStatus));
            else
                snprintf(mainTxt, sizeof(mainTxt), "%.0f \x01 %.0f FPS  \x03  %s  \x03  %s", p.baseFps, p.outFps, msBuf, hudStatusShort(p.hudStatus));
        } else {
            snprintf(badge, sizeof(badge), "FG OFF");
            snprintf(mainTxt, sizeof(mainTxt), "%.0f FPS  \x03  MLFG -- ms", p.baseFps);
        }

        const int bw = fBold.measureWidth(badge) + 18;
        const int mw = fBody.measureWidth(mainTxt);
        const int pw = std::clamp(bw + mw + 38, 220, MAX_W);
        const int ph = 36;
        outW = (UINT)pw;
        outH = (UINT)ph;
        beginCanvas(pw, ph);

        UiColor bgTop = isVice    ? UiColor::rgb(26, 12, 40)
                      : isCrim    ? UiColor::rgb(28, 10, 16)
                      : isLight   ? UiColor::rgb(246, 248, 253)
                      : isAurora  ? UiColor::rgb(11, 16, 30)
                      : isEmerald ? UiColor::rgb(8, 18, 15)
                      : isAmber   ? UiColor::rgb(22, 16, 11)
                      : isSakura  ? UiColor::rgb(26, 15, 28)
                      : isMin     ? UiColor::rgb(7, 8, 11)
                      : isTact    ? UiColor::rgb(12, 15, 20)
                                  : UiColor::rgb(15, 19, 28);
        UiColor bgBot = isVice    ? UiColor::rgb(42, 15, 48)
                      : isCrim    ? UiColor::rgb(44, 14, 24)
                      : isLight   ? UiColor::rgb(232, 238, 249)
                      : isAurora  ? UiColor::rgb(16, 24, 46)
                      : isEmerald ? UiColor::rgb(13, 28, 23)
                      : isAmber   ? UiColor::rgb(35, 26, 17)
                      : isSakura  ? UiColor::rgb(40, 22, 42)
                      : isMin     ? UiColor::rgb(10, 11, 15)
                      : isTact    ? UiColor::rgb(18, 22, 31)
                                  : UiColor::rgb(21, 27, 40);
        UiColor rim   = isMin ? UiColor::rgb(46, 52, 66) : ta.primary;
        UiColor rimB  = isMin ? UiColor::rgb(34, 38, 48) : (isCrim ? ta.tertiary : ta.secondary);

        drawDropShadow(3.0f, 3.0f, (float)pw - 3.0f, (float)ph - 3.0f, 11.0f, 3.0f, isLight ? 0.22f : 0.44f);
        if (isTact) {
            fillChamferedRect(3.0f, 3.0f, (float)pw - 3.0f, (float)ph - 3.0f, 7.0f, bgTop, bgBot, 0.92f);
            strokeChamferedRect(3.0f, 3.0f, (float)pw - 3.0f, (float)ph - 3.0f, 7.0f, 1.2f, rim, rimB, 0.90f);
        } else {
            fillRoundedRect(3.0f, 3.0f, (float)pw - 3.0f, (float)ph - 3.0f, 11.0f, bgTop, bgBot, isMin ? 0.94f : (isLight ? 0.95f : 0.91f));
            strokeRoundedRect(3.0f, 3.0f, (float)pw - 3.0f, (float)ph - 3.0f, 11.0f, (isVice || isCrim) ? 1.35f : 1.2f, rim, rimB, 0.90f);
        }

        // Theme-synced status/multiplier pill badge on left
        fillRoundedRect(9.0f, 8.0f, (float)(9 + bw), 28.0f, 6.5f, badgeFill.mul(1.18f), badgeFill.mul(0.84f), 0.98f);
        if (isVice) {
            // Subtle Vice neon sunset hairline along top of the floating FPS pill
            const float lx0 = 14.0f, lx1 = (float)pw - 14.0f;
            const int lSteps = 12;
            const float lsw = (lx1 - lx0) / (float)lSteps;
            for (int si = 0; si < lSteps; ++si) {
                float f0 = ((float)si + 0.5f) / (float)lSteps;
                UiColor sc = (f0 < 0.5f) ? UiColor::lerp(UiColor::rgb(255, 174, 72), UiColor::rgb(255, 68, 166), f0 * 2.0f)
                                         : UiColor::lerp(UiColor::rgb(255, 68, 166), UiColor::rgb(42, 226, 255), (f0 - 0.5f) * 2.0f);
                fillRoundedRect(lx0 + si * lsw, 3.6f, lx0 + (si + 1) * lsw + 0.6f, 5.2f, 0.5f, sc, sc, 0.95f);
            }
        }
        drawText(fBold, 9 + 9, 9, badge, UiColor::rgb(255, 255, 255), 1.0f);
        UiColor pillMainTxt = isLight ? UiColor::rgb(21, 25, 43) : (isVice ? UiColor::rgb(255, 246, 254) : UiColor::rgb(244, 248, 255));
        drawText(fBody, 9 + bw + 11, 10, mainTxt, pillMainTxt, 1.0f);

        finalizeStraightAlphaRows(0, ph);
    }
};

} // namespace mfg
