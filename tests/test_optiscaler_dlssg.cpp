// NoExcuse-FG OptiScaler Plugin API v3 (Faz A) + NVNGX DLSSG Bridge (Faz B) Real DX12 GPU Test Suite
// Validates:
//   Faz A: OptiPluginInit + mock OptiPluginApi v3 (INI load, RegisterTab, read-only draw, edit + SaveSettings)
//   Faz B: All 14 NVSDK_NGX_D3D12_* exports on real DX12 GPU:
//          - Init_Ext, GetFeatureRequirements, GetScratchBufferSize, PopulateParameters_Impl,
//            AllocateParameters, GetCapabilityParameters, GetParameters, DestroyParameters, CreateFeature
//          - 2x mode (MultiFrameCount=1, UAV & non-UAV outputs)
//          - 4x mode (MultiFrameCount=3, Index=1..3, UAV & non-UAV outputs via extraRing)
//          - 6x mode (MultiFrameCount=5, Index=1..5)
//          - Reset frame leak regression (Scene A red -> Reset Scene B blue -> Index=2,3 must be blue!)
//          - Upscaled render-res MV & Depth (640x360 with 1280x720 display, MvecDilated=0)
//          - Mismatched output size (960x540) & incompatible format (RGBA16F) copy guards
//          - ReleaseFeature -> Shutdown1 -> 4-arg Init/Shutdown -> FreeLibrary (clean DLL_PROCESS_DETACH)

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <unordered_map>
#include <algorithm>

#include "optiscaler_plugin.h"
#include "dlssg_bridge.h"

using namespace dlssg_bridge;

// ============================================================================
// Global test failure tracker
// ============================================================================
static int g_passCount = 0;
static int g_failCount = 0;

static bool checkCond(bool cond, const char* label, const char* detail = "") {
    if (cond) {
        ++g_passCount;
        if (detail && detail[0])
            printf("[PASS] %s (%s)\n", label, detail);
        else
            printf("[PASS] %s\n", label);
        return true;
    } else {
        ++g_failCount;
        if (detail && detail[0])
            printf("[FAIL] %s (%s)\n", label, detail);
        else
            printf("[FAIL] %s\n", label);
        return false;
    }
}

// ============================================================================
// Faz A: Complete Mock OptiPluginApi v3 Host
// ============================================================================
struct OptiPlugin {
    uint32_t magic;
};

struct MockOptiHost {
    std::unordered_map<std::string, int32_t> ints;
    std::unordered_map<std::string, bool>    bools;
    std::unordered_map<std::string, float>   floats;
    std::unordered_map<std::string, std::string> strings;

    std::string    tabName;
    std::string    tabDesc;
    OptiDrawTabFn  drawFn = nullptr;
    void*          drawUserData = nullptr;

    bool simulateEdits = false;

    int registerTabCalls = 0;
    int sectionCalls = 0;
    int textDisabledCalls = 0;
    int comboCalls = 0;
    int checkboxCalls = 0;
    int sliderIntCalls = 0;
    int spacingCalls = 0;
    int buttonCalls = 0;
    int getIntCalls = 0;
    int getBoolCalls = 0;
    int setIntCalls = 0;
    int setBoolCalls = 0;
    int saveSettingsCalls = 0;
    int logCalls = 0;

    OptiLogLevel lastLogLevel = OptiLog_Debug;
    std::string  lastLogMsg;
    std::string  lastTextDisabled;

    // Observed widget initial values during pass 1
    int32_t fgModeIdxSeen = -1;
    int32_t vrrModeIdxSeen = -1;
    bool    depthAwareSeen = false;
    bool    haloGuardSeen = false;
    bool    antiGhostSeen = false;

    void resetDrawCounters() {
        sectionCalls = 0;
        textDisabledCalls = 0;
        comboCalls = 0;
        checkboxCalls = 0;
        sliderIntCalls = 0;
        spacingCalls = 0;
        buttonCalls = 0;
        setIntCalls = 0;
        setBoolCalls = 0;
        saveSettingsCalls = 0;
    }
};

static MockOptiHost g_optiHost;

static bool mockRegisterTab(OptiPlugin*, const char* name, const char* desc, OptiDrawTabFn draw, void* userData) {
    g_optiHost.registerTabCalls++;
    g_optiHost.tabName = name ? name : "";
    g_optiHost.tabDesc = desc ? desc : "";
    g_optiHost.drawFn = draw;
    g_optiHost.drawUserData = userData;
    return true;
}
static void mockSection(const char*) { g_optiHost.sectionCalls++; }
static void mockSeparator(void) {}
static void mockSameLine(void) {}
static void mockSpacing(void) { g_optiHost.spacingCalls++; }
static void mockDisabled(bool) {}
static void mockItemTooltip(const char*) {}
static bool mockItemDeactivatedAfterEdit(void) { return false; }
static void mockText(const char*) {}
static void mockTextDisabled(const char* text) {
    g_optiHost.textDisabledCalls++;
    g_optiHost.lastTextDisabled = text ? text : "";
}
static void mockTextColored(float, float, float, float, const char*) {}
static bool mockButton(const char* label) {
    g_optiHost.buttonCalls++;
    if (g_optiHost.simulateEdits && label && strstr(label, "Save Settings") != nullptr) {
        return true;
    }
    return false;
}
static bool mockCheckbox(const char* label, bool* value) {
    g_optiHost.checkboxCalls++;
    if (!label || !value) return false;
    if (!g_optiHost.simulateEdits) {
        if (strstr(label, "Depth-Aware")) g_optiHost.depthAwareSeen = *value;
        if (strstr(label, "Halo Guard"))  g_optiHost.haloGuardSeen = *value;
        if (strstr(label, "Anti-Ghost"))  g_optiHost.antiGhostSeen = *value;
        return false;
    }
    if (strstr(label, "Auto Target Monitor Hz") ||
        strstr(label, "Depth-Aware") ||
        strstr(label, "Halo Guard") ||
        strstr(label, "Anti-Ghost")) {
        *value = false;
        return true;
    }
    return false;
}
static bool mockSliderFloat(const char*, float*, float, float, const char*) { return false; }
static bool mockSliderInt(const char* label, int32_t* value, int32_t minV, int32_t maxV, const char*) {
    g_optiHost.sliderIntCalls++;
    if (!label || !value || !g_optiHost.simulateEdits) return false;
    if (strstr(label, "Target Output FPS")) {
        *value = std::clamp(200, minV, maxV);
        return true;
    }
    if (strstr(label, "Manual VRR Hz")) {
        *value = std::clamp(165, minV, maxV);
        return true;
    }
    return false;
}
static bool mockCombo(const char* label, int32_t* current, const char* const*, int32_t itemCount, const bool*) {
    g_optiHost.comboCalls++;
    if (!label || !current || itemCount <= 0) return false;
    if (!g_optiHost.simulateEdits) {
        if (strstr(label, "FG Mode")) g_optiHost.fgModeIdxSeen = *current;
        if (strstr(label, "VRR Cap")) g_optiHost.vrrModeIdxSeen = *current;
        return false;
    }
    if (strstr(label, "FG Mode")) {
        *current = 0; // Auto (Dynamic 2x-6x) -> MODE_DFG
        return true;
    }
    if (strstr(label, "VRR Cap")) {
        *current = 0; // Manual Hz -> VRR_MANUAL
        return true;
    }
    return false;
}
static bool mockInputText(const char*, char*, size_t) { return false; }
static bool mockColorEdit(const char*, float*, bool) { return false; }
static bool mockIsMenuOpen(void) { return true; }

static bool mockGetBool(OptiPlugin*, const char* key, bool defVal) {
    g_optiHost.getBoolCalls++;
    if (!key) return defVal;
    auto it = g_optiHost.bools.find(key);
    return (it != g_optiHost.bools.end()) ? it->second : defVal;
}
static int32_t mockGetInt(OptiPlugin*, const char* key, int32_t defVal) {
    g_optiHost.getIntCalls++;
    if (!key) return defVal;
    auto it = g_optiHost.ints.find(key);
    return (it != g_optiHost.ints.end()) ? it->second : defVal;
}
static float mockGetFloat(OptiPlugin*, const char* key, float defVal) {
    if (!key) return defVal;
    auto it = g_optiHost.floats.find(key);
    return (it != g_optiHost.floats.end()) ? it->second : defVal;
}
static bool mockGetString(OptiPlugin*, const char* key, char* buf, size_t sz, const char* defVal) {
    if (!buf || sz == 0) return false;
    const char* src = defVal ? defVal : "";
    bool found = false;
    if (key) {
        auto it = g_optiHost.strings.find(key);
        if (it != g_optiHost.strings.end()) { src = it->second.c_str(); found = true; }
    }
    strncpy(buf, src, sz - 1);
    buf[sz - 1] = '\0';
    return found;
}
static void mockSetBool(OptiPlugin*, const char* key, bool v) {
    g_optiHost.setBoolCalls++;
    if (key) g_optiHost.bools[key] = v;
}
static void mockSetInt(OptiPlugin*, const char* key, int32_t v) {
    g_optiHost.setIntCalls++;
    if (key) g_optiHost.ints[key] = v;
}
static void mockSetFloat(OptiPlugin*, const char* key, float v) {
    if (key) g_optiHost.floats[key] = v;
}
static void mockSetString(OptiPlugin*, const char* key, const char* v) {
    if (key && v) g_optiHost.strings[key] = v;
}
static void mockResetValue(OptiPlugin*, const char* key) {
    if (!key) return;
    g_optiHost.ints.erase(key);
    g_optiHost.bools.erase(key);
    g_optiHost.floats.erase(key);
    g_optiHost.strings.erase(key);
}
static bool mockSaveSettings(OptiPlugin*) {
    g_optiHost.saveSettingsCalls++;
    return true;
}
static void mockLog(OptiPlugin*, OptiLogLevel level, const char* msg) {
    g_optiHost.logCalls++;
    g_optiHost.lastLogLevel = level;
    g_optiHost.lastLogMsg = msg ? msg : "";
}
static bool mockReInitUpscalers(OptiPlugin*) { return true; }
static bool mockRegisterProvider(OptiPlugin*, const char*, OptiProviderKind, OptiGetProcFn, void*) { return true; }

static bool runFazATest(HMODULE hDll) {
    printf("\n=== FAZ A: OptiPluginInit (OptiPluginApi v%d) ===\n", OPTI_PLUGIN_API_VERSION);
    using PFN_NoExcuseFG_HasMenu = int (*)(void);
    auto pHasMenu = reinterpret_cast<PFN_NoExcuseFG_HasMenu>(reinterpret_cast<void*>(GetProcAddress(hDll, "NoExcuseFG_HasMenu")));
    auto pInit = reinterpret_cast<PFN_OptiPluginInit>(reinterpret_cast<void*>(GetProcAddress(hDll, OPTI_PLUGIN_INIT_NAME)));
    if (!checkCond(pHasMenu != nullptr, "FazA.ResolveNoExcuseFG_HasMenu")) return false;
    if (!checkCond(pInit != nullptr, "FazA.ResolveOptiPluginInit")) return false;

    const int hasMenuBefore = pHasMenu();
    checkCond(hasMenuBefore == 1, "FazA.HasMenuBeforeOptiPluginInit", hasMenuBefore == 1 ? "1 (standalone)" : "unexpected");

    g_optiHost = MockOptiHost{};
    g_optiHost.ints["FgMode"] = 4;
    g_optiHost.ints["VrrMode"] = 1;
    g_optiHost.bools["DepthAware"] = true;
    g_optiHost.bools["HaloGuard"] = true;
    g_optiHost.bools["AntiGhost"] = true;

    OptiPluginApi api{};
    api.size = sizeof(OptiPluginApi);
    api.version = OPTI_PLUGIN_API_VERSION;
    api.RegisterTab = &mockRegisterTab;
    api.Section = &mockSection;
    api.Separator = &mockSeparator;
    api.SameLine = &mockSameLine;
    api.Spacing = &mockSpacing;
    api.Disabled = &mockDisabled;
    api.ItemTooltip = &mockItemTooltip;
    api.ItemDeactivatedAfterEdit = &mockItemDeactivatedAfterEdit;
    api.Text = &mockText;
    api.TextDisabled = &mockTextDisabled;
    api.TextColored = &mockTextColored;
    api.Button = &mockButton;
    api.Checkbox = &mockCheckbox;
    api.SliderFloat = &mockSliderFloat;
    api.SliderInt = &mockSliderInt;
    api.Combo = &mockCombo;
    api.InputText = &mockInputText;
    api.ColorEdit = &mockColorEdit;
    api.IsMenuOpen = &mockIsMenuOpen;
    api.GetBool = &mockGetBool;
    api.GetInt = &mockGetInt;
    api.GetFloat = &mockGetFloat;
    api.GetString = &mockGetString;
    api.SetBool = &mockSetBool;
    api.SetInt = &mockSetInt;
    api.SetFloat = &mockSetFloat;
    api.SetString = &mockSetString;
    api.ResetValue = &mockResetValue;
    api.SaveSettings = &mockSaveSettings;
    api.Log = &mockLog;
    api.ReInitUpscalers = &mockReInitUpscalers;
    api.RegisterProvider = &mockRegisterProvider;

    OptiPlugin fakePlugin{ 0x504C5547u };
    bool ok = pInit(&api, &fakePlugin);

    bool initPass = (hasMenuBefore == 1);
    initPass &= checkCond(ok, "FazA.OptiPluginInitReturnTrue");
    const int hasMenuAfter = pHasMenu();
    initPass &= checkCond(hasMenuAfter == 0, "FazA.HasMenuAfterOptiPluginInit", hasMenuAfter == 0 ? "0 (suppressed under OptiScaler)" : "unexpected");
    initPass &= checkCond(g_optiHost.registerTabCalls == 1 && g_optiHost.tabName == "NoExcuse-FG" && g_optiHost.drawFn != nullptr,
                          "FazA.RegisterTab", g_optiHost.tabName.c_str());
    initPass &= checkCond(g_optiHost.logCalls >= 1 && g_optiHost.lastLogLevel == OptiLog_Info &&
                          g_optiHost.lastLogMsg.find("NoExcuse-FG") != std::string::npos,
                          "FazA.LogInfo", g_optiHost.lastLogMsg.c_str());
    initPass &= checkCond(g_optiHost.getIntCalls >= 5 && g_optiHost.getBoolCalls >= 5,
                          "FazA.ReadIniOnInit");
    if (!g_optiHost.drawFn) return false;

    // Pass 1: Read-only tab draw
    g_optiHost.resetDrawCounters();
    g_optiHost.simulateEdits = false;
    g_optiHost.drawFn(g_optiHost.drawUserData);

    bool pass1Ok = true;
    pass1Ok &= checkCond(g_optiHost.sectionCalls >= 3 && g_optiHost.textDisabledCalls >= 1 &&
                         g_optiHost.lastTextDisabled.find("Live:") != std::string::npos,
                         "FazA.DrawPass1.StatusAndSections", g_optiHost.lastTextDisabled.c_str());
    pass1Ok &= checkCond(g_optiHost.comboCalls >= 2 && g_optiHost.checkboxCalls >= 4 &&
                         g_optiHost.spacingCalls >= 1 && g_optiHost.buttonCalls >= 1,
                         "FazA.DrawPass1.WidgetsRendered");
    pass1Ok &= checkCond(g_optiHost.fgModeIdxSeen == 3 && g_optiHost.vrrModeIdxSeen == 1 &&
                         g_optiHost.depthAwareSeen && g_optiHost.haloGuardSeen && g_optiHost.antiGhostSeen,
                         "FazA.DrawPass1.PreseededIniApplied");
    pass1Ok &= checkCond(g_optiHost.setIntCalls == 0 && g_optiHost.setBoolCalls == 0 && g_optiHost.saveSettingsCalls == 0,
                         "FazA.DrawPass1.NoSpuriousWrites");

    // Pass 2: Interactive widget edits + Save Settings
    g_optiHost.resetDrawCounters();
    g_optiHost.simulateEdits = true;
    g_optiHost.drawFn(g_optiHost.drawUserData);

    bool pass2Ok = true;
    pass2Ok &= checkCond(g_optiHost.setIntCalls >= 4 &&
                         g_optiHost.ints["FgMode"] == 0 &&
                         g_optiHost.ints["DfgTargetFps"] == 200 &&
                         g_optiHost.ints["VrrMode"] == 0 &&
                         g_optiHost.ints["ManualVrrHz"] == 165,
                         "FazA.DrawPass2.SetIntAndSliders");
    pass2Ok &= checkCond(g_optiHost.setBoolCalls >= 4 &&
                         g_optiHost.bools["DfgAuto"] == false &&
                         g_optiHost.bools["DepthAware"] == false &&
                         g_optiHost.bools["HaloGuard"] == false &&
                         g_optiHost.bools["AntiGhost"] == false,
                         "FazA.DrawPass2.SetBoolCheckboxes");
    pass2Ok &= checkCond(g_optiHost.sliderIntCalls >= 2, "FazA.DrawPass2.SliderIntExercised");
    pass2Ok &= checkCond(g_optiHost.saveSettingsCalls == 1, "FazA.DrawPass2.SaveSettingsInvoked");

    return initPass && pass1Ok && pass2Ok;
}

// ============================================================================
// Independent Mock NgxParam matching MSVC x64 reverse-overload NgxParamVtbl
// (proves binary ABI compatibility with OptiScaler's NVNGX_Parameters)
// ============================================================================
struct MockNgxVal {
    enum Type { NONE, PTR, D3D12, D3D11, I, UI, D, F, ULL } type = NONE;
    union {
        void* p;
        ID3D12Resource* d3d12;
        int i;
        unsigned int ui;
        double d;
        float f;
        unsigned long long ull;
    };
    MockNgxVal() : type(NONE), ull(0) {}
};

struct MockNgxParam : NgxParam {
    std::unordered_map<std::string, MockNgxVal> kv;
    MockNgxParam();
};

static void mSetPtr(NgxParam* p, const char* k, void* v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::PTR; x.p = v; m->kv[k] = x; }
static void mSetD3D12(NgxParam* p, const char* k, ID3D12Resource* v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::D3D12; x.d3d12 = v; m->kv[k] = x; }
static void mSetD3D11(NgxParam* p, const char* k, void* v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::D3D11; x.p = v; m->kv[k] = x; }
static void mSetI(NgxParam* p, const char* k, int v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::I; x.i = v; m->kv[k] = x; }
static void mSetUI(NgxParam* p, const char* k, unsigned int v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::UI; x.ui = v; m->kv[k] = x; }
static void mSetD(NgxParam* p, const char* k, double v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::D; x.d = v; m->kv[k] = x; }
static void mSetF(NgxParam* p, const char* k, float v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::F; x.f = v; m->kv[k] = x; }
static void mSetULL(NgxParam* p, const char* k, unsigned long long v) { auto* m = static_cast<MockNgxParam*>(p); MockNgxVal x; x.type = MockNgxVal::ULL; x.ull = v; m->kv[k] = x; }

static NVSDK_NGX_Result mGetPtr(const NgxParam* p, const char* k, void** out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::PTR || it->second.type == MockNgxVal::D3D11) { *out = it->second.p; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::D3D12) { *out = it->second.d3d12; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetD3D12(const NgxParam* p, const char* k, ID3D12Resource** out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::D3D12) { *out = it->second.d3d12; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::PTR) { *out = reinterpret_cast<ID3D12Resource*>(it->second.p); return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetD3D11(const NgxParam* p, const char* k, void** out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::D3D11 || it->second.type == MockNgxVal::PTR) { *out = it->second.p; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetI(const NgxParam* p, const char* k, int* out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::I) { *out = it->second.i; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::UI) { *out = (int)it->second.ui; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetUI(const NgxParam* p, const char* k, unsigned int* out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::UI) { *out = it->second.ui; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::I && it->second.i >= 0) { *out = (unsigned int)it->second.i; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetD(const NgxParam* p, const char* k, double* out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::D) { *out = it->second.d; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::F) { *out = (double)it->second.f; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetF(const NgxParam* p, const char* k, float* out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::F) { *out = it->second.f; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::D) { *out = (float)it->second.d; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static NVSDK_NGX_Result mGetULL(const NgxParam* p, const char* k, unsigned long long* out) {
    const auto* m = static_cast<const MockNgxParam*>(p);
    auto it = m->kv.find(k); if (it == m->kv.end()) return NGX_FAIL;
    if (it->second.type == MockNgxVal::ULL) { *out = it->second.ull; return NGX_SUCCESS; }
    if (it->second.type == MockNgxVal::UI) { *out = it->second.ui; return NGX_SUCCESS; }
    return NGX_FAIL;
}
static void mReset(NgxParam* p) { static_cast<MockNgxParam*>(p)->kv.clear(); }

static const NgxParamVtbl kMockVtbl = {
    &mSetPtr, &mSetD3D12, &mSetD3D11, &mSetI, &mSetUI, &mSetD, &mSetF, &mSetULL,
    &mGetPtr, &mGetD3D12, &mGetD3D11, &mGetI, &mGetUI, &mGetD, &mGetF, &mGetULL,
    &mReset
};

MockNgxParam::MockNgxParam() { vtbl = &kMockVtbl; }

// ============================================================================
// NGX DLL Function Table (all 14 NVSDK_NGX_D3D12_* exports)
// ============================================================================
typedef NVSDK_NGX_Result (*PFN_NGX_Init)(unsigned long long, const wchar_t*, ID3D12Device*, uint32_t);
typedef NVSDK_NGX_Result (*PFN_NGX_Init_Ext)(unsigned long long, const wchar_t*, ID3D12Device*, uint32_t, const void*);
typedef NVSDK_NGX_Result (*PFN_NGX_Shutdown)(void);
typedef NVSDK_NGX_Result (*PFN_NGX_Shutdown1)(ID3D12Device*);
typedef NVSDK_NGX_Result (*PFN_NGX_GetScratchBufferSize)(uint32_t, const NgxParam*, size_t*);
typedef NVSDK_NGX_Result (*PFN_NGX_CreateFeature)(ID3D12GraphicsCommandList*, uint32_t, NgxParam*, NVSDK_NGX_Handle**);
typedef NVSDK_NGX_Result (*PFN_NGX_ReleaseFeature)(NVSDK_NGX_Handle*);
typedef NVSDK_NGX_Result (*PFN_NGX_GetFeatureRequirements)(IDXGIAdapter*, const void*, NVSDK_NGX_FeatureRequirement*);
typedef NVSDK_NGX_Result (*PFN_NGX_EvaluateFeature)(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, NgxParam*, void*);
typedef NVSDK_NGX_Result (*PFN_NGX_PopulateParameters_Impl)(NgxParam*);
typedef NVSDK_NGX_Result (*PFN_NGX_AllocateParameters)(NgxParam**);
typedef NVSDK_NGX_Result (*PFN_NGX_GetCapabilityParameters)(NgxParam**);
typedef NVSDK_NGX_Result (*PFN_NGX_GetParameters)(NgxParam**);
typedef NVSDK_NGX_Result (*PFN_NGX_DestroyParameters)(NgxParam*);

struct NgxApi {
    PFN_NGX_Init                    Init = nullptr;
    PFN_NGX_Init_Ext                Init_Ext = nullptr;
    PFN_NGX_Shutdown                Shutdown = nullptr;
    PFN_NGX_Shutdown1               Shutdown1 = nullptr;
    PFN_NGX_GetScratchBufferSize    GetScratchBufferSize = nullptr;
    PFN_NGX_CreateFeature           CreateFeature = nullptr;
    PFN_NGX_ReleaseFeature          ReleaseFeature = nullptr;
    PFN_NGX_GetFeatureRequirements  GetFeatureRequirements = nullptr;
    PFN_NGX_EvaluateFeature         EvaluateFeature = nullptr;
    PFN_NGX_PopulateParameters_Impl PopulateParameters_Impl = nullptr;
    PFN_NGX_AllocateParameters      AllocateParameters = nullptr;
    PFN_NGX_GetCapabilityParameters GetCapabilityParameters = nullptr;
    PFN_NGX_GetParameters           GetParameters = nullptr;
    PFN_NGX_DestroyParameters       DestroyParameters = nullptr;

    bool load(HMODULE h) {
        auto gp = [h](const char* name) -> void* { return reinterpret_cast<void*>(GetProcAddress(h, name)); };
        Init                    = reinterpret_cast<PFN_NGX_Init>                   (gp("NVSDK_NGX_D3D12_Init"));
        Init_Ext                = reinterpret_cast<PFN_NGX_Init_Ext>               (gp("NVSDK_NGX_D3D12_Init_Ext"));
        Shutdown                = reinterpret_cast<PFN_NGX_Shutdown>               (gp("NVSDK_NGX_D3D12_Shutdown"));
        Shutdown1               = reinterpret_cast<PFN_NGX_Shutdown1>              (gp("NVSDK_NGX_D3D12_Shutdown1"));
        GetScratchBufferSize    = reinterpret_cast<PFN_NGX_GetScratchBufferSize>   (gp("NVSDK_NGX_D3D12_GetScratchBufferSize"));
        CreateFeature           = reinterpret_cast<PFN_NGX_CreateFeature>          (gp("NVSDK_NGX_D3D12_CreateFeature"));
        ReleaseFeature          = reinterpret_cast<PFN_NGX_ReleaseFeature>         (gp("NVSDK_NGX_D3D12_ReleaseFeature"));
        GetFeatureRequirements  = reinterpret_cast<PFN_NGX_GetFeatureRequirements> (gp("NVSDK_NGX_D3D12_GetFeatureRequirements"));
        EvaluateFeature         = reinterpret_cast<PFN_NGX_EvaluateFeature>        (gp("NVSDK_NGX_D3D12_EvaluateFeature"));
        PopulateParameters_Impl = reinterpret_cast<PFN_NGX_PopulateParameters_Impl>(gp("NVSDK_NGX_D3D12_PopulateParameters_Impl"));
        AllocateParameters      = reinterpret_cast<PFN_NGX_AllocateParameters>     (gp("NVSDK_NGX_D3D12_AllocateParameters"));
        GetCapabilityParameters = reinterpret_cast<PFN_NGX_GetCapabilityParameters>(gp("NVSDK_NGX_D3D12_GetCapabilityParameters"));
        GetParameters           = reinterpret_cast<PFN_NGX_GetParameters>          (gp("NVSDK_NGX_D3D12_GetParameters"));
        DestroyParameters       = reinterpret_cast<PFN_NGX_DestroyParameters>      (gp("NVSDK_NGX_D3D12_DestroyParameters"));
        return Init && Init_Ext && Shutdown && Shutdown1 && GetScratchBufferSize &&
               CreateFeature && ReleaseFeature && GetFeatureRequirements && EvaluateFeature &&
               PopulateParameters_Impl && AllocateParameters && GetCapabilityParameters &&
               GetParameters && DestroyParameters;
    }
};

// ============================================================================
// DX12 GPU Helpers (upload, readback, FP16 encoding, pixel stats)
// ============================================================================
static uint16_t floatToHalf(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, 4);
    uint32_t sign = (u >> 16) & 0x8000u;
    int exp = int((u >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = u & 0x7FFFFFu;
    if (exp <= 0) return static_cast<uint16_t>(sign);
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

struct PixelStats {
    uint64_t totalPixels = 0;
    uint64_t nonZeroPixels = 0;
    double   avgR = 0.0;
    double   avgG = 0.0;
    double   avgB = 0.0;
};

struct GpuHarness {
    IDXGIFactory4*             fac = nullptr;
    IDXGIAdapter1*             adapter = nullptr;
    ID3D12Device*              dev = nullptr;
    ID3D12CommandQueue*        cq = nullptr;
    ID3D12CommandAllocator*    ca = nullptr;
    ID3D12GraphicsCommandList* cl = nullptr;
    ID3D12Fence*               fence = nullptr;
    HANDLE                     fenceEv = nullptr;
    UINT64                     fenceVal = 0;

    // Reusable 16 MB staging buffers (covers up to 1280x720x8 RGBA16F with pitch alignment)
    ID3D12Resource*            uploadBuf = nullptr;
    ID3D12Resource*            readbackBuf = nullptr;
    static constexpr UINT64    kStagingBytes = 16ull * 1024ull * 1024ull;

    bool init() {
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) || !fac) return false;
        // Prefer AMD GPU (0x1002) matching repo convention, fallback to first hardware adapter
        IDXGIAdapter1* firstHw = nullptr;
        for (UINT i = 0; fac->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d{};
            adapter->GetDesc1(&d);
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                adapter->Release();
                adapter = nullptr;
                continue;
            }
            if (!firstHw) { firstHw = adapter; firstHw->AddRef(); }
            if (d.VendorId == 0x1002) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter && firstHw) {
            adapter = firstHw;
            firstHw = nullptr;
        }
        if (firstHw) firstHw->Release();
        if (!adapter) return false;

        DXGI_ADAPTER_DESC1 adDesc{};
        adapter->GetDesc1(&adDesc);
        printf("[GPU] Adapter: %ls (Vendor=0x%04X Device=0x%04X)\n", adDesc.Description, adDesc.VendorId, adDesc.DeviceId);

        if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev))) || !dev) return false;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&cq))) || !cq) return false;
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca))) || !ca) return false;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl))) || !cl) return false;
        cl->Close();
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) || !fence) return false;
        fenceEv = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEv) return false;

        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = kStagingBytes;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        D3D12_HEAP_PROPERTIES hpUp{}; hpUp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_HEAP_PROPERTIES hpRb{}; hpRb.Type = D3D12_HEAP_TYPE_READBACK;
        if (FAILED(dev->CreateCommittedResource(&hpUp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuf))))
            return false;
        if (FAILED(dev->CreateCommittedResource(&hpRb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readbackBuf))))
            return false;

        return true;
    }

    ID3D12Resource* createTex2D(UINT w, UINT h, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = fmt;
        rd.SampleDesc.Count = 1;
        rd.Flags = flags;
        ID3D12Resource* r = nullptr;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(&r))))
            return nullptr;
        return r;
    }

    bool beginCL() {
        if (FAILED(ca->Reset())) return false;
        if (FAILED(cl->Reset(ca, nullptr))) return false;
        return true;
    }

    bool endAndWait() {
        if (FAILED(cl->Close())) return false;
        ID3D12CommandList* lists[] = { cl };
        cq->ExecuteCommandLists(1, lists);
        const UINT64 sig = ++fenceVal;
        if (FAILED(cq->Signal(fence, sig))) return false;
        if (FAILED(fence->SetEventOnCompletion(sig, fenceEv))) return false;
        DWORD wr = WaitForSingleObject(fenceEv, 15000);
        return (wr == WAIT_OBJECT_0) && SUCCEEDED(dev->GetDeviceRemovedReason());
    }

    bool uploadTexture(ID3D12Resource* tex, D3D12_RESOURCE_STATES steadyState,
                       const void* srcData, UINT rowBytes) {
        const D3D12_RESOURCE_DESC td = tex->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 totalSz = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &totalSz);
        if (totalSz > kStagingBytes) return false;

        uint8_t* dstPtr = nullptr;
        if (FAILED(uploadBuf->Map(0, nullptr, reinterpret_cast<void**>(&dstPtr)))) return false;
        const uint8_t* s = static_cast<const uint8_t*>(srcData);
        for (UINT y = 0; y < td.Height; ++y) {
            memcpy(dstPtr + fp.Offset + (size_t)y * fp.Footprint.RowPitch, s + (size_t)y * rowBytes, rowBytes);
        }
        uploadBuf->Unmap(0, nullptr);

        if (!beginCL()) return false;
        barrierTransition(cl, tex, steadyState, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dLoc{};
        dLoc.pResource = tex;
        dLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dLoc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION sLoc{};
        sLoc.pResource = uploadBuf;
        sLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sLoc.PlacedFootprint = fp;
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);
        barrierTransition(cl, tex, D3D12_RESOURCE_STATE_COPY_DEST, steadyState);
        return endAndWait();
    }

    bool clearTexZero(ID3D12Resource* tex, D3D12_RESOURCE_STATES steadyState, UINT bpp) {
        const D3D12_RESOURCE_DESC td = tex->GetDesc();
        std::vector<uint8_t> zeros((size_t)td.Width * td.Height * bpp, 0u);
        return uploadTexture(tex, steadyState, zeros.data(), (UINT)td.Width * bpp);
    }

    bool readbackRgba8Stats(ID3D12Resource* tex, D3D12_RESOURCE_STATES steadyState, PixelStats& out) {
        out = PixelStats{};
        const D3D12_RESOURCE_DESC td = tex->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 totalSz = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &totalSz);
        if (totalSz > kStagingBytes) return false;

        if (!beginCL()) return false;
        barrierTransition(cl, tex, steadyState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = readbackBuf;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dstLoc.PlacedFootprint = fp;
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = tex;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        barrierTransition(cl, tex, D3D12_RESOURCE_STATE_COPY_SOURCE, steadyState);
        if (!endAndWait()) return false;

        const uint8_t* ptr = nullptr;
        if (FAILED(readbackBuf->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint8_t**>(&ptr))))) return false;
        uint64_t sumR = 0, sumG = 0, sumB = 0;
        const UINT w = (UINT)td.Width;
        const UINT h = td.Height;
        for (UINT y = 0; y < h; ++y) {
            const uint8_t* row = ptr + fp.Offset + (size_t)y * fp.Footprint.RowPitch;
            for (UINT x = 0; x < w; ++x) {
                const uint8_t r = row[x * 4 + 0];
                const uint8_t g = row[x * 4 + 1];
                const uint8_t b = row[x * 4 + 2];
                sumR += r; sumG += g; sumB += b;
                if ((r | g | b) != 0) out.nonZeroPixels++;
            }
        }
        readbackBuf->Unmap(0, nullptr);
        out.totalPixels = (uint64_t)w * (uint64_t)h;
        if (out.totalPixels > 0) {
            out.avgR = double(sumR) / double(out.totalPixels);
            out.avgG = double(sumG) / double(out.totalPixels);
            out.avgB = double(sumB) / double(out.totalPixels);
        }
        return true;
    }

    void release() {
        if (uploadBuf)   { uploadBuf->Release();   uploadBuf = nullptr; }
        if (readbackBuf) { readbackBuf->Release(); readbackBuf = nullptr; }
        if (fenceEv)     { CloseHandle(fenceEv);   fenceEv = nullptr; }
        if (fence)       { fence->Release();       fence = nullptr; }
        if (cl)          { cl->Release();          cl = nullptr; }
        if (ca)          { ca->Release();          ca = nullptr; }
        if (cq)          { cq->Release();          cq = nullptr; }
        if (dev)         { dev->Release();         dev = nullptr; }
        if (adapter)     { adapter->Release();     adapter = nullptr; }
        if (fac)         { fac->Release();         fac = nullptr; }
    }
};

// Pattern generators
static void fillMovingPatternRgba8(std::vector<uint8_t>& buf, UINT w, UINT h, int frameIdx,
                                   uint8_t bgR, uint8_t bgG, uint8_t bgB,
                                   uint8_t barR, uint8_t barG, uint8_t barB,
                                   bool uniformTint = false) {
    buf.resize((size_t)w * h * 4);
    const int barX = ((int)w / 6) + ((frameIdx * 32) % ((int)w / 2));
    const int barW = (int)w / 8;
    for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
            uint8_t r = bgR, g = bgG, b = bgB;
            if (!uniformTint) {
                r = (uint8_t)std::clamp<int>(int(bgR) + int((x * 48) / w) - 24, 8, 250);
                g = (uint8_t)std::clamp<int>(int(bgG) + int((y * 48) / h) - 24, 8, 250);
                b = (uint8_t)std::clamp<int>(int(bgB) + int(((x ^ y) & 31)) - 16, 8, 250);
            }
            if ((int)x >= barX && (int)x < barX + barW && y >= h / 5 && y < (h * 4) / 5) {
                r = barR; g = barG; b = barB;
            }
            size_t idx = ((size_t)y * w + x) * 4;
            buf[idx + 0] = r;
            buf[idx + 1] = g;
            buf[idx + 2] = b;
            buf[idx + 3] = 255;
        }
    }
}

static void fillDepthR32F(std::vector<float>& buf, UINT w, UINT h, int frameIdx) {
    buf.resize((size_t)w * h);
    const int barX = ((int)w / 6) + ((frameIdx * 32) % ((int)w / 2));
    const int barW = (int)w / 8;
    for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
            bool inBar = ((int)x >= barX && (int)x < barX + barW && y >= h / 5 && y < (h * 4) / 5);
            buf[(size_t)y * w + x] = inBar ? 0.25f : 0.75f;
        }
    }
}

static void fillMotionVectorsR16G16F(std::vector<uint16_t>& buf, UINT w, UINT h, int frameIdx, float vx, float vy) {
    buf.resize((size_t)w * h * 2);
    const uint16_t hxBg = floatToHalf(vx * 0.25f);
    const uint16_t hyBg = floatToHalf(vy * 0.25f);
    const uint16_t hxBar = floatToHalf(vx);
    const uint16_t hyBar = floatToHalf(vy);
    const int barX = ((int)w / 6) + ((frameIdx * 32) % ((int)w / 2));
    const int barW = (int)w / 8;
    for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
            bool inBar = ((int)x >= barX && (int)x < barX + barW && y >= h / 5 && y < (h * 4) / 5);
            size_t idx = ((size_t)y * w + x) * 2;
            buf[idx + 0] = inBar ? hxBar : hxBg;
            buf[idx + 1] = inBar ? hyBar : hyBg;
        }
    }
}

static void setupCommonNgxEvalParams(
    NgxParam* p,
    ID3D12Resource* bb,
    ID3D12Resource* outTex,
    ID3D12Resource* depth,
    ID3D12Resource* mvecs,
    ID3D12Resource* hudless,
    UINT dispW, UINT dispH,
    UINT mvW, UINT mvH,
    UINT multiCount, UINT multiIndex,
    UINT frameId, UINT resetFlag)
{
    p->vtbl->Reset(p);
    p->vtbl->SetD3D12(p, "DLSSG.Backbuffer", bb);
    p->vtbl->SetD3D12(p, "DLSSG.OutputInterpolated", outTex);
    if (depth)   p->vtbl->SetD3D12(p, "DLSSG.Depth", depth);
    if (mvecs)   p->vtbl->SetD3D12(p, "DLSSG.MVecs", mvecs);
    if (hudless) p->vtbl->SetD3D12(p, "DLSSG.HUDLess", hudless);

    p->vtbl->SetUI(p, "DLSSG.MultiFrameCount", multiCount);
    p->vtbl->SetUI(p, "DLSSG.MultiFrameIndex", multiIndex);
    p->vtbl->SetUI(p, "DLSSG.BackbufferFrameID", frameId);
    p->vtbl->SetUI(p, "DLSSG.Reset", resetFlag);
    p->vtbl->SetUI(p, "DLSSG.DepthInverted", 0u);
    p->vtbl->SetUI(p, "DLSSG.ColorBuffersHDR", 0u);
    p->vtbl->SetUI(p, "DLSSG.MvecJittered", 0u);
    p->vtbl->SetUI(p, "DLSSG.MvecDilated", (mvW == dispW && mvH == dispH) ? 1u : 0u);

    p->vtbl->SetUI(p, "DLSSG.BackbufferSubrectBaseX", 0u);
    p->vtbl->SetUI(p, "DLSSG.BackbufferSubrectBaseY", 0u);
    p->vtbl->SetUI(p, "DLSSG.BackbufferSubrectWidth", dispW);
    p->vtbl->SetUI(p, "DLSSG.BackbufferSubrectHeight", dispH);
    p->vtbl->SetUI(p, "DLSSG.DepthSubrectWidth", mvW);
    p->vtbl->SetUI(p, "DLSSG.DepthSubrectHeight", mvH);
    p->vtbl->SetUI(p, "DLSSG.MVecsSubrectWidth", mvW);
    p->vtbl->SetUI(p, "DLSSG.MVecsSubrectHeight", mvH);

    p->vtbl->SetF(p, "DLSSG.CameraNear", 0.1f);
    p->vtbl->SetF(p, "DLSSG.CameraFar", 1000.0f);
    p->vtbl->SetF(p, "DLSSG.CameraFOV", 1.0472f);
    p->vtbl->SetF(p, "DLSSG.JitterOffsetX", 0.0f);
    p->vtbl->SetF(p, "DLSSG.JitterOffsetY", 0.0f);
    p->vtbl->SetF(p, "DLSSG.MvecScaleX", 1.0f);
    p->vtbl->SetF(p, "DLSSG.MvecScaleY", 1.0f);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("NoExcuse-FG OptiScaler Plugin + NVNGX DLSSG Bridge Synthetic DX12 Test Suite\n");

    HMODULE hDll = LoadLibraryA("amd_fidelityfx_framegeneration_dx12.dll");
    if (!checkCond(hDll != nullptr, "LoadDll", "amd_fidelityfx_framegeneration_dx12.dll")) {
        printf("OPTISCALER_DLSSG_FAILED\n");
        return 1;
    }

    // ---- FAZ A ----
    runFazATest(hDll);

    // ---- FAZ B ----
    printf("\n=== FAZ B: NVSDK_NGX_D3D12_* Real DX12 GPU Suite ===\n");
    NgxApi ngx{};
    if (!checkCond(ngx.load(hDll), "FazB.ResolveAll14NgxExports")) {
        FreeLibrary(hDll);
        printf("OPTISCALER_DLSSG_FAILED\n");
        return 1;
    }

    GpuHarness gpu{};
    if (!checkCond(gpu.init(), "FazB.Dx12DeviceInit")) {
        gpu.release();
        FreeLibrary(hDll);
        printf("OPTISCALER_DLSSG_FAILED\n");
        return 1;
    }

    constexpr UINT DISP_W = 1280, DISP_H = 720;
    constexpr UINT REND_W = 640,  REND_H = 360;
    constexpr UINT SMALL_W = 960, SMALL_H = 540;

    ID3D12Resource* texBackbuffer     = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* texHudless        = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12Resource* texOutUav         = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texOutNoUav       = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* texOutSmall       = gpu.createTex2D(SMALL_W, SMALL_H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texOutIncompatFmt = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texDepthDisp      = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12Resource* texMvDisp         = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12Resource* texDepthRender    = gpu.createTex2D(REND_W, REND_H, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12Resource* texMvRender       = gpu.createTex2D(REND_W, REND_H, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);

    bool texOk = texBackbuffer && texHudless && texOutUav && texOutNoUav && texOutSmall &&
                 texOutIncompatFmt && texDepthDisp && texMvDisp && texDepthRender && texMvRender;
    checkCond(texOk, "FazB.CreateGpuTextures");

    if (texOk) {
        // ---- B1: Init_Ext, GetFeatureRequirements, GetScratchBufferSize, PopulateParameters, Param-Bag Exports, CreateFeature ----
        MockNgxParam mockParam{};
        NVSDK_NGX_Result rInit = ngx.Init_Ext(0x4E454647ull, L".", gpu.dev, 0x00000015u, nullptr);
        checkCond(rInit == NGX_SUCCESS, "FazB.B1.Init_Ext");

        NVSDK_NGX_FeatureRequirement req{};
        req.FeatureSupported = -1;
        NVSDK_NGX_Result rReq = ngx.GetFeatureRequirements(gpu.adapter, nullptr, &req);
        checkCond(rReq == NGX_SUCCESS && req.FeatureSupported == 0, "FazB.B1.GetFeatureRequirements");

        size_t scratchSz = 12345;
        NVSDK_NGX_Result rScr = ngx.GetScratchBufferSize(NGX_FEATURE_FRAME_GENERATION, &mockParam, &scratchSz);
        checkCond(rScr == NGX_SUCCESS && scratchSz == 0, "FazB.B1.GetScratchBufferSize");

        NVSDK_NGX_Result rPop = ngx.PopulateParameters_Impl(&mockParam);
        unsigned int mfMax = 0;
        int fgAvail = 0, fgNeedsDrv = -1, fgInitRes = 0;
        mockParam.vtbl->GetUI(&mockParam, "DLSSG.MultiFrameCountMax", &mfMax);
        mockParam.vtbl->GetI(&mockParam, "FrameGeneration.Available", &fgAvail);
        mockParam.vtbl->GetI(&mockParam, "FrameGeneration.NeedsUpdatedDriver", &fgNeedsDrv);
        mockParam.vtbl->GetI(&mockParam, "FrameGeneration.FeatureInitResult", &fgInitRes);
        checkCond(rPop == NGX_SUCCESS && mfMax == 5u && fgAvail == 1 && fgNeedsDrv == 0 && fgInitRes == 1,
                  "FazB.B1.PopulateParameters_Impl(MockNgxParam)");

        // Exercise real DLL parameter-bag exports: GetCapabilityParameters, GetParameters, AllocateParameters, DestroyParameters
        {
            NgxParam* capBag = nullptr;
            NVSDK_NGX_Result rcCap = ngx.GetCapabilityParameters(&capBag);
            unsigned int capMax = 0;
            int capAvail = 0;
            if (capBag && capBag->vtbl) {
                capBag->vtbl->GetUI(capBag, "DLSSG.MultiFrameCountMax", &capMax);
                capBag->vtbl->GetI(capBag, "FrameGeneration.Available", &capAvail);
            }
            NVSDK_NGX_Result rcCapDel = ngx.DestroyParameters(capBag);
            checkCond(rcCap == NGX_SUCCESS && capBag != nullptr && capMax == 5u && capAvail == 1 && rcCapDel == NGX_SUCCESS,
                      "FazB.B1.GetCapabilityParameters+Destroy");

            NgxParam* getBag = nullptr;
            NVSDK_NGX_Result rcGet = ngx.GetParameters(&getBag);
            unsigned int getMax = 0;
            if (getBag && getBag->vtbl) getBag->vtbl->GetUI(getBag, "DLSSG.MultiFrameCountMax", &getMax);
            NVSDK_NGX_Result rcGetDel = ngx.DestroyParameters(getBag);
            checkCond(rcGet == NGX_SUCCESS && getBag != nullptr && getMax == 5u && rcGetDel == NGX_SUCCESS,
                      "FazB.B1.GetParameters+Destroy");

            NgxParam* allocBag = nullptr;
            NVSDK_NGX_Result rcAlloc = ngx.AllocateParameters(&allocBag);
            unsigned int rtUI = 0; float rtF = 0.0f; ID3D12Resource* rtRes = nullptr;
            bool allocRoundtrip = false;
            if (rcAlloc == NGX_SUCCESS && allocBag && allocBag->vtbl) {
                allocBag->vtbl->SetUI(allocBag, "Test.UI", 42u);
                allocBag->vtbl->SetF(allocBag, "Test.F", 3.5f);
                allocBag->vtbl->SetD3D12(allocBag, "Test.Res", texBackbuffer);
                bool ok1 = (allocBag->vtbl->GetUI(allocBag, "Test.UI", &rtUI) == NGX_SUCCESS && rtUI == 42u);
                bool ok2 = (allocBag->vtbl->GetF(allocBag, "Test.F", &rtF) == NGX_SUCCESS && std::fabs(rtF - 3.5f) < 1e-4f);
                bool ok3 = (allocBag->vtbl->GetD3D12(allocBag, "Test.Res", &rtRes) == NGX_SUCCESS && rtRes == texBackbuffer);
                allocBag->vtbl->Reset(allocBag);
                bool ok4 = (allocBag->vtbl->GetUI(allocBag, "Test.UI", &rtUI) != NGX_SUCCESS);
                allocRoundtrip = ok1 && ok2 && ok3 && ok4;
            }
            NVSDK_NGX_Result rcAllocDel = ngx.DestroyParameters(allocBag);
            checkCond(rcAlloc == NGX_SUCCESS && allocRoundtrip && rcAllocDel == NGX_SUCCESS,
                      "FazB.B1.AllocateParameters+Roundtrip+Reset+Destroy");
        }

        mockParam.vtbl->Reset(&mockParam);
        mockParam.vtbl->SetUI(&mockParam, "DLSSG.BackbufferFormat", (unsigned int)DXGI_FORMAT_R8G8B8A8_UNORM);
        NVSDK_NGX_Handle* handle = nullptr;
        gpu.beginCL();
        NVSDK_NGX_Result rCreate = ngx.CreateFeature(gpu.cl, NGX_FEATURE_FRAME_GENERATION, &mockParam, &handle);
        gpu.endAndWait();
        checkCond(rCreate == NGX_SUCCESS && handle != nullptr, "FazB.B1.CreateFeature");

        std::vector<uint8_t> rgbaBuf;
        std::vector<float>   depthBuf;
        std::vector<uint16_t> mvBuf;
        UINT frameSeq = 1;

        auto uploadDispInputs = [&](int fIdx, uint8_t bgR, uint8_t bgG, uint8_t bgB,
                                    uint8_t barR, uint8_t barG, uint8_t barB,
                                    bool uniformTint, bool uploadHudless) -> bool {
            fillMovingPatternRgba8(rgbaBuf, DISP_W, DISP_H, fIdx, bgR, bgG, bgB, barR, barG, barB, uniformTint);
            if (!gpu.uploadTexture(texBackbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaBuf.data(), DISP_W * 4))
                return false;
            if (uploadHudless) {
                if (!gpu.uploadTexture(texHudless, D3D12_RESOURCE_STATE_COPY_DEST, rgbaBuf.data(), DISP_W * 4))
                    return false;
            }
            fillDepthR32F(depthBuf, DISP_W, DISP_H, fIdx);
            if (!gpu.uploadTexture(texDepthDisp, D3D12_RESOURCE_STATE_COPY_DEST, depthBuf.data(), DISP_W * 4))
                return false;
            fillMotionVectorsR16G16F(mvBuf, DISP_W, DISP_H, fIdx, -32.0f / float(DISP_W), 0.0f);
            if (!gpu.uploadTexture(texMvDisp, D3D12_RESOURCE_STATE_COPY_DEST, mvBuf.data(), DISP_W * 4))
                return false;
            return true;
        };

        auto evalOnce = [&](NgxParam* p, ID3D12Resource* outTex, D3D12_RESOURCE_STATES outState,
                            bool clearFirst, bool doReadback, PixelStats* statsOut) -> bool {
            if (clearFirst) {
                const D3D12_RESOURCE_DESC od = outTex->GetDesc();
                UINT bpp = (od.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 8u : 4u;
                if (!gpu.clearTexZero(outTex, outState, bpp)) return false;
            }
            if (!gpu.beginCL()) return false;
            NVSDK_NGX_Result er = ngx.EvaluateFeature(gpu.cl, handle, p, nullptr);
            bool execOk = gpu.endAndWait();
            if (er != NGX_SUCCESS || !execOk) return false;
            if (doReadback && statsOut) {
                if (!gpu.readbackRgba8Stats(outTex, outState, *statsOut)) return false;
            }
            return SUCCEEDED(gpu.dev->GetDeviceRemovedReason());
        };

        // ---- B2: 2x mode (MultiFrameCount=1, MultiFrameIndex=1, 4 frames + non-UAV check) ----
        {
            bool ok2x = true;
            PixelStats stUav{}, stNoUav{};
            for (int f = 1; f <= 4; ++f) {
                ok2x &= uploadDispInputs(f, 50, 110, 170, 235, 190, 45, false, true);
                setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, texHudless,
                                         DISP_W, DISP_H, DISP_W, DISP_H, 1u, 1u, frameSeq++, (f == 1) ? 1u : 0u);
                ok2x &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, (f == 4), &stUav);
            }
            // Extra 2x frame into non-UAV target
            ok2x &= uploadDispInputs(5, 50, 110, 170, 235, 190, 45, false, true);
            setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutNoUav, texDepthDisp, texMvDisp, texHudless,
                                     DISP_W, DISP_H, DISP_W, DISP_H, 1u, 1u, frameSeq++, 0u);
            ok2x &= evalOnce(&mockParam, texOutNoUav, D3D12_RESOURCE_STATE_COMMON, true, true, &stNoUav);

            char msg[160];
            snprintf(msg, sizeof(msg), "uavNz=%llu/%llu avg=(%.1f,%.1f,%.1f) noUavNz=%llu devRem=0x%08lX",
                     (unsigned long long)stUav.nonZeroPixels, (unsigned long long)stUav.totalPixels,
                     stUav.avgR, stUav.avgG, stUav.avgB, (unsigned long long)stNoUav.nonZeroPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(ok2x && stUav.nonZeroPixels > (stUav.totalPixels / 2) &&
                      stNoUav.nonZeroPixels > (stNoUav.totalPixels / 2) &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B2.Mode2x(UAV+NonUAV)", msg);
        }

        // ---- B3: 4x mode (MultiFrameCount=3, MultiFrameIndex=1,2,3, 4 frames, UAV & non-UAV targets) ----
        {
            bool ok4x = true;
            PixelStats stUav[3]{}, stMix[3]{};
            for (int f = 1; f <= 4; ++f) {
                ok4x &= uploadDispInputs(10 + f, 40, 150, 90, 240, 90, 200, false, true);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    const bool useNoUav = (f == 4 && idx <= 2); // test non-UAV on both Index=1 (g0Scratch) and Index=2 (extraRing copy)
                    ID3D12Resource* outT = useNoUav ? texOutNoUav : texOutUav;
                    D3D12_RESOURCE_STATES outS = useNoUav ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    setupCommonNgxEvalParams(&mockParam, texBackbuffer, outT, texDepthDisp, texMvDisp, texHudless,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    PixelStats* dstSt = (f == 3) ? &stUav[idx - 1] : ((f == 4) ? &stMix[idx - 1] : nullptr);
                    ok4x &= evalOnce(&mockParam, outT, outS, true, (dstSt != nullptr), dstSt);
                }
            }
            bool allNz = true;
            for (int i = 0; i < 3; ++i) {
                allNz &= (stUav[i].nonZeroPixels > stUav[i].totalPixels / 2);
                allNz &= (stMix[i].nonZeroPixels > stMix[i].totalPixels / 2);
            }
            char msg[192];
            snprintf(msg, sizeof(msg), "f3_uav=[%llu,%llu,%llu] f4_noUav=[%llu,%llu] uav3=%llu devRem=0x%08lX",
                     (unsigned long long)stUav[0].nonZeroPixels, (unsigned long long)stUav[1].nonZeroPixels,
                     (unsigned long long)stUav[2].nonZeroPixels, (unsigned long long)stMix[0].nonZeroPixels,
                     (unsigned long long)stMix[1].nonZeroPixels, (unsigned long long)stMix[2].nonZeroPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(ok4x && allNz && SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B3.Mode4x(Index1..3+NonUAV)", msg);
        }

        // ---- B4: 6x mode (MultiFrameCount=5, MultiFrameIndex=1..5, 3 frames) ----
        {
            bool ok6x = true;
            PixelStats st6[5]{};
            for (int f = 1; f <= 3; ++f) {
                ok6x &= uploadDispInputs(20 + f, 120, 60, 160, 245, 220, 40, false, true);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 5; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, texHudless,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 5u, idx, fid, 0u);
                    ok6x &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                     true, (f == 3), &st6[idx - 1]);
                }
            }
            bool allNz = true;
            for (int i = 0; i < 5; ++i) allNz &= (st6[i].nonZeroPixels > st6[i].totalPixels / 2);
            char msg[192];
            snprintf(msg, sizeof(msg), "idx1..5_nz=[%llu,%llu,%llu,%llu,%llu] devRem=0x%08lX",
                     (unsigned long long)st6[0].nonZeroPixels, (unsigned long long)st6[1].nonZeroPixels,
                     (unsigned long long)st6[2].nonZeroPixels, (unsigned long long)st6[3].nonZeroPixels,
                     (unsigned long long)st6[4].nonZeroPixels, gpu.dev->GetDeviceRemovedReason());
            checkCond(ok6x && allNz && SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B4.Mode6x(Index1..5)", msg);
        }

        // ---- B5: Reset frame leak regression test (Scene A bright RED -> Reset Scene B bright BLUE) ----
        {
            bool okReset = true;
            PixelStats red2{}, red3{}, blue1{}, blue2{}, blue3{};
            // Populate extraRing with 4 frames of bright RED Scene A at 4x
            for (int f = 1; f <= 4; ++f) {
                okReset &= uploadDispInputs(30 + f, 230, 18, 18, 250, 28, 20, true, false);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    PixelStats* dst = (f == 4 && idx == 2) ? &red2 : ((f == 4 && idx == 3) ? &red3 : nullptr);
                    okReset &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                        true, (dst != nullptr), dst);
                }
            }
            // Now submit a RESET frame (DLSSG.Reset=1) with bright BLUE Scene B at 4x
            okReset &= uploadDispInputs(40, 18, 28, 235, 24, 40, 250, true, false);
            const UINT resetFid = frameSeq++;
            for (UINT idx = 1; idx <= 3; ++idx) {
                setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                         DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, resetFid, 1u);
                PixelStats* dst = (idx == 1) ? &blue1 : ((idx == 2) ? &blue2 : &blue3);
                okReset &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, true, dst);
            }
            const bool redPopulated = (red2.avgR > 160.0 && red2.avgB < 60.0) &&
                                      (red3.avgR > 160.0 && red3.avgB < 60.0);
            const bool blueClean    = (blue2.nonZeroPixels > blue2.totalPixels / 2) &&
                                      (blue3.nonZeroPixels > blue3.totalPixels / 2) &&
                                      (blue2.avgB > 180.0 && blue2.avgR < 60.0) &&
                                      (blue3.avgB > 180.0 && blue3.avgR < 60.0);
            char msg[224];
            snprintf(msg, sizeof(msg),
                     "preResetRed2=(%.0f,%.0f,%.0f) postResetBlue2=(%.0f,%.0f,%.0f) blue3=(%.0f,%.0f,%.0f) devRem=0x%08lX",
                     red2.avgR, red2.avgG, red2.avgB,
                     blue2.avgR, blue2.avgG, blue2.avgB,
                     blue3.avgR, blue3.avgG, blue3.avgB,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okReset && redPopulated && blueClean && SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B5.ResetAntiLeak(NoStaleExtraRing)", msg);
        }

        // ---- B6: Upscaled render-res MV & Depth (640x360 MVs + 640x360 Depth, 1280x720 display, MvecDilated=0) ----
        // Also exercises the real DLL AllocateParameters bag end-to-end inside EvaluateFeature!
        {
            NgxParam* dllBag = nullptr;
            bool okUpscaled = (ngx.AllocateParameters(&dllBag) == NGX_SUCCESS && dllBag != nullptr);
            PixelStats stUp[3]{};
            for (int f = 1; f <= 4 && okUpscaled; ++f) {
                fillMovingPatternRgba8(rgbaBuf, DISP_W, DISP_H, 50 + f, 30, 140, 190, 240, 140, 30, false);
                okUpscaled &= gpu.uploadTexture(texBackbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaBuf.data(), DISP_W * 4);
                fillDepthR32F(depthBuf, REND_W, REND_H, 50 + f);
                okUpscaled &= gpu.uploadTexture(texDepthRender, D3D12_RESOURCE_STATE_COPY_DEST, depthBuf.data(), REND_W * 4);
                fillMotionVectorsR16G16F(mvBuf, REND_W, REND_H, 50 + f, -16.0f / float(REND_W), 0.0f);
                okUpscaled &= gpu.uploadTexture(texMvRender, D3D12_RESOURCE_STATE_COPY_DEST, mvBuf.data(), REND_W * 4);

                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    setupCommonNgxEvalParams(dllBag, texBackbuffer, texOutUav, texDepthRender, texMvRender, nullptr,
                                             DISP_W, DISP_H, REND_W, REND_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    okUpscaled &= evalOnce(dllBag, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                           true, (f == 4), &stUp[idx - 1]);
                }
            }
            if (dllBag) okUpscaled &= (ngx.DestroyParameters(dllBag) == NGX_SUCCESS);

            bool allNz = true;
            for (int i = 0; i < 3; ++i) allNz &= (stUp[i].nonZeroPixels > stUp[i].totalPixels / 2);
            char msg[192];
            snprintf(msg, sizeof(msg), "640x360_MV->1280x720 idx1..3_nz=[%llu,%llu,%llu] devRem=0x%08lX",
                     (unsigned long long)stUp[0].nonZeroPixels, (unsigned long long)stUp[1].nonZeroPixels,
                     (unsigned long long)stUp[2].nonZeroPixels, gpu.dev->GetDeviceRemovedReason());
            checkCond(okUpscaled && allNz && SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B6.UpscaledRenderResMV(640x360+DllParamBag)", msg);
        }

        // ---- B7: Mismatched output size (960x540) & incompatible format (RGBA16F) copy guards ----
        {
            bool okGuard = true;
            // Ensure extraRing is populated at 1280x720 via 2 non-reset 4x frames
            for (int f = 1; f <= 2; ++f) {
                okGuard &= uploadDispInputs(60 + f, 60, 175, 130, 240, 210, 50, false, false);
                const UINT fid = frameSeq++;
                setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                         DISP_W, DISP_H, DISP_W, DISP_H, 3u, 1u, fid, 0u);
                okGuard &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, false, nullptr);
            }
            // Now evaluate Index=2 into a smaller 960x540 output texture -> must use clamped CopyTextureRegion without DeviceRemoved!
            PixelStats stSmall{};
            setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutSmall, texDepthDisp, texMvDisp, nullptr,
                                     DISP_W, DISP_H, DISP_W, DISP_H, 3u, 2u, frameSeq, 0u);
            okGuard &= evalOnce(&mockParam, texOutSmall, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, true, &stSmall);

            // Bonus: evaluate Index=3 into incompatible format RGBA16F -> must skip copy cleanly without crash/DeviceRemoved!
            setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutIncompatFmt, texDepthDisp, texMvDisp, nullptr,
                                     DISP_W, DISP_H, DISP_W, DISP_H, 3u, 3u, frameSeq, 0u);
            okGuard &= evalOnce(&mockParam, texOutIncompatFmt, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, false, false, nullptr);

            char msg[192];
            snprintf(msg, sizeof(msg), "small960x540_nz=%llu/%llu incompatFmtSafe=1 devRem=0x%08lX",
                     (unsigned long long)stSmall.nonZeroPixels, (unsigned long long)stSmall.totalPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okGuard && stSmall.nonZeroPixels > (stSmall.totalPixels / 2) &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7.MismatchedSizeAndFormatGuard", msg);
        }

        // ---- B7b: FfxApiSurfaceFormat conformance + real GPU HDR10 (R10G10B10A2_UNORM) & BGRA8 4x DLSSG test ----
        {
            const bool fmtMapOk =
                (dxgiToFfxFormat(DXGI_FORMAT_R16G16B16A16_FLOAT) == 4u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R8G8B8A8_UNORM)     == 10u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)== 12u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_B8G8R8A8_UNORM)     == 14u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)== 15u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R11G11B10_FLOAT)    == 16u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R10G10B10A2_UNORM)  == 17u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R16G16_FLOAT)       == 18u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_R32_FLOAT)          == 28u) &&
                (dxgiToFfxFormat(DXGI_FORMAT_D32_FLOAT)          == 28u);
            checkCond(fmtMapOk, "FazB.B7b.FfxApiSurfaceFormatEnumConformance");

            ID3D12Resource* texBb10   = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ID3D12Resource* texOut10  = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ID3D12Resource* texBbBgra = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ID3D12Resource* texOutBgra= gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            bool ok10 = (texBb10 && texOut10);
            PixelStats st10{};
            for (int f = 1; f <= 3 && ok10; ++f) {
                fillMovingPatternRgba8(rgbaBuf, DISP_W, DISP_H, 80 + f, 120, 160, 200, 240, 220, 180, false);
                ok10 &= gpu.uploadTexture(texBb10, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaBuf.data(), DISP_W * 4);
                fillDepthR32F(depthBuf, DISP_W, DISP_H, 80 + f);
                ok10 &= gpu.uploadTexture(texDepthDisp, D3D12_RESOURCE_STATE_COPY_DEST, depthBuf.data(), DISP_W * 4);
                fillMotionVectorsR16G16F(mvBuf, DISP_W, DISP_H, 80 + f, -8.0f / float(DISP_W), 0.0f);
                ok10 &= gpu.uploadTexture(texMvDisp, D3D12_RESOURCE_STATE_COPY_DEST, mvBuf.data(), DISP_W * 4);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBb10, texOut10, texDepthDisp, texMvDisp, nullptr,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    ngxSetUI(&mockParam, "DLSSG.ColorBuffersHDR", 1u);
                    ok10 &= evalOnce(&mockParam, texOut10, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                     true, (f == 3 && idx == 2), &st10);
                }
            }

            bool okBgra = (texBbBgra && texOutBgra);
            PixelStats stBgra{};
            for (int f = 1; f <= 3 && okBgra; ++f) {
                fillMovingPatternRgba8(rgbaBuf, DISP_W, DISP_H, 90 + f, 180, 90, 60, 220, 180, 80, false);
                okBgra &= gpu.uploadTexture(texBbBgra, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rgbaBuf.data(), DISP_W * 4);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBbBgra, texOutBgra, texDepthDisp, texMvDisp, nullptr,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    okBgra &= evalOnce(&mockParam, texOutBgra, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       true, (f == 3 && idx == 2), &stBgra);
                }
            }

            if (texOutBgra) texOutBgra->Release();
            if (texBbBgra)  texBbBgra->Release();
            if (texOut10)   texOut10->Release();
            if (texBb10)    texBb10->Release();

            char msg[192];
            snprintf(msg, sizeof(msg), "hdr10_nz=%llu/%llu bgra8_nz=%llu/%llu devRem=0x%08lX",
                     (unsigned long long)st10.nonZeroPixels, (unsigned long long)st10.totalPixels,
                     (unsigned long long)stBgra.nonZeroPixels, (unsigned long long)stBgra.totalPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(ok10 && okBgra &&
                      st10.nonZeroPixels > (st10.totalPixels / 2) &&
                      stBgra.nonZeroPixels > (stBgra.totalPixels / 2) &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7b.Hdr10AndBgra8Dlssg4x", msg);
        }

        // ---- B7c: Streamline / Nvngx ABI conformance (Issue #14):
        //   1) PopulateParameters_Impl exposes DLSSG.GetCurrentSettingsCallback & DLSSG.EstimateVRAMCallback
        //   2) DLSSG.OutputReal receives real backbuffer copy (Streamline / DLSSG-via-Nvngx path)
        //   3) DepthInverted=1 + CameraFar=+INF + CameraFOV=90 deg + CameraPos/Up/Right/Fwd + incompatible HUDLess
        {
            NgxParam* capBag = nullptr;
            bool okCb = (ngx.GetCapabilityParameters(&capBag) == NGX_SUCCESS && capBag != nullptr);
            void* pGetSettings = nullptr;
            void* pEstVram = nullptr;
            if (okCb) {
                okCb &= (capBag->vtbl->GetPtr(capBag, "DLSSG.GetCurrentSettingsCallback", &pGetSettings) == NGX_SUCCESS && pGetSettings != nullptr);
                okCb &= (capBag->vtbl->GetPtr(capBag, "DLSSG.EstimateVRAMCallback", &pEstVram) == NGX_SUCCESS && pEstVram != nullptr);
            }
            int mustCallEval = 0;
            size_t estBytes = 0;
            if (okCb) {
                using PFN_GetSettings = NVSDK_NGX_Result(*)(NVSDK_NGX_Handle*, NgxParam*);
                using PFN_EstVram = NVSDK_NGX_Result(*)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, size_t*);
                NgxParam* outBag = nullptr;
                okCb &= (ngx.AllocateParameters(&outBag) == NGX_SUCCESS && outBag != nullptr);
                if (okCb) {
                    okCb &= (reinterpret_cast<PFN_GetSettings>(pGetSettings)(handle, outBag) == NGX_SUCCESS);
                    okCb &= (outBag->vtbl->GetI(outBag, "DLSSG.MustCallEval", &mustCallEval) == NGX_SUCCESS && mustCallEval == 1);
                    ngx.DestroyParameters(outBag);
                }
                okCb &= (reinterpret_cast<PFN_EstVram>(pEstVram)(DISP_W, DISP_H, DISP_W, DISP_H, 28, 34, 39, 0, 0, &estBytes) == NGX_SUCCESS && estBytes > 0);
            }
            if (capBag) ngx.DestroyParameters(capBag);
            char cbMsg[128];
            snprintf(cbMsg, sizeof(cbMsg), "mustCallEval=%d estVramMB=%llu", mustCallEval, (unsigned long long)(estBytes / (1024ULL * 1024ULL)));
            checkCond(okCb, "FazB.B7c.StreamlineCallbacks(GetSettings+EstimateVRAM)", cbMsg);

            ID3D12Resource* texOutReal = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            bool okStreamline = (texOutReal != nullptr);
            PixelStats stInterp{}, stReal{};
            for (int f = 1; f <= 3 && okStreamline; ++f) {
                // Bright green scene so OutputReal readback can verify exact copy
                okStreamline &= uploadDispInputs(100 + f, 20, 210, 40, 40, 240, 60, false, false);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 2; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, texOutIncompatFmt,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 2u, idx, fid, (f == 1) ? 1u : 0u);
                    mockParam.vtbl->SetD3D12(&mockParam, "DLSSG.OutputReal", texOutReal);
                    ngxSetUI(&mockParam, "DLSSG.DepthInverted", 1u);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraNear", 0.1f);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraFar", INFINITY);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraFOV", 90.0f); // degrees -> must convert to rad
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraPosX", 10.0f);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraUpZ", 1.0f);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraRightY", 1.0f);
                    mockParam.vtbl->SetF(&mockParam, "DLSSG.CameraFwdX", 1.0f);
                    okStreamline &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             true, (f == 3 && idx == 1), &stInterp);
                }
            }
            if (okStreamline && texOutReal) {
                okStreamline &= gpu.readbackRgba8Stats(texOutReal, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, stReal);
            }
            if (texOutReal) texOutReal->Release();
            char slMsg[192];
            snprintf(slMsg, sizeof(slMsg), "interp_nz=%llu real_rgb=(%.0f,%.0f,%.0f) devRem=0x%08lX",
                     (unsigned long long)stInterp.nonZeroPixels,
                     stReal.avgR, stReal.avgG, stReal.avgB,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okStreamline &&
                      stInterp.nonZeroPixels > (stInterp.totalPixels / 2) &&
                      stReal.nonZeroPixels > (stReal.totalPixels / 2) &&
                      stReal.avgG > 160.0 && stReal.avgR < 80.0 &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7c.StreamlineOutputReal+InfDepth+IncompatHudless", slMsg);
        }

        // ---- B7d: CameraViewToClip projection matrix frustum extraction & finite near/far normalization ----
        {
            // Build row-vector RH reversed-Z infinite perspective matrix (vFov=60 deg, aspect=16/9, near=0.25)
            const float vFovRad = 60.0f * 0.017453292519943295f;
            const float yScale  = 1.0f / std::tan(vFovRad * 0.5f);
            const float xScale  = yScale / (16.0f / 9.0f);
            float projRevInf[4][4] = {
                { xScale, 0.0f,   0.0f, 0.0f  },
                { 0.0f,   yScale, 0.0f, 0.0f  },
                { 0.0f,   0.0f,   0.0f, -1.0f },
                { 0.0f,   0.0f,   0.25f, 0.0f }
            };
            MockNgxParam pMat;
            pMat.vtbl->SetUI(&pMat, "DLSSG.OrthoProjection", 0u);
            pMat.vtbl->SetPtr(&pMat, "DLSSG.CameraViewToClip", projRevInf);
            // Deliberately pass bogus separate Near/Far/FOV to confirm matrix takes precedence
            pMat.vtbl->SetF(&pMat, "DLSSG.CameraNear", 5.0f);
            pMat.vtbl->SetF(&pMat, "DLSSG.CameraFar", 50.0f);
            pMat.vtbl->SetF(&pMat, "DLSSG.CameraFOV", 120.0f);
            CameraFrustum frMat = resolveFfxFrustum(&pMat, false);
            const bool matOk = frMat.fromMatrix && frMat.inverted && frMat.infinite &&
                               std::fabs(frMat.nearPlane - 0.25f) < 1e-4f &&
                               std::fabs(frMat.farPlane - 1.25f) < 1e-4f &&
                               std::fabs(frMat.verticalFov - vFovRad) < 1e-3f;

            // Identity matrix must be rejected -> fallback to separate values
            float projIdent[4][4] = {
                { 1,0,0,0 }, { 0,1,0,0 }, { 0,0,1,0 }, { 0,0,0,1 }
            };
            MockNgxParam pFb;
            pFb.vtbl->SetPtr(&pFb, "DLSSG.CameraViewToClip", projIdent);
            pFb.vtbl->SetF(&pFb, "DLSSG.CameraNear", 0.2f);
            pFb.vtbl->SetF(&pFb, "DLSSG.CameraFar", 0.0f); // infinite
            pFb.vtbl->SetF(&pFb, "DLSSG.CameraFOV", 90.0f);
            CameraFrustum frFb = resolveFfxFrustum(&pFb, true);
            const bool fbOk = !frFb.fromMatrix && frFb.inverted && frFb.infinite &&
                              std::fabs(frFb.nearPlane - 0.2f) < 1e-4f &&
                              std::fabs(frFb.farPlane - 1.2f) < 1e-4f &&
                              std::fabs(frFb.verticalFov - 1.5707963f) < 1e-3f;

            char frMsg[160];
            snprintf(frMsg, sizeof(frMsg), "mat(near=%.2f,far=%.2f,fov=%.3f,inv=%d,inf=%d) fb(near=%.2f,far=%.2f,inf=%d)",
                     frMat.nearPlane, frMat.farPlane, frMat.verticalFov, frMat.inverted ? 1 : 0, frMat.infinite ? 1 : 0,
                     frFb.nearPlane, frFb.farPlane, frFb.infinite ? 1 : 0);
            checkCond(matOk && fbOk, "FazB.B7d.FrustumMatrixExtractionAndInfinitePlanes", frMsg);
        }

        // ---- B7e: Real GPU RegionConvert (non-zero Depth/MV subrects, mismatched MV size, SRGB/R11G11B10 HUDLess, DistortionField) ----
        {
            ID3D12Resource* texHudR11 = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R11G11B10_FLOAT,
                                                        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            ID3D12Resource* texDist   = gpu.createTex2D(320, 180, DXGI_FORMAT_R16G16_FLOAT,
                                                        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            bool okConv = (texHudR11 && texDist);
            if (okConv) {
                std::vector<uint32_t> distZero(320 * 180, 0u);
                okConv &= gpu.uploadTexture(texDist, D3D12_RESOURCE_STATE_COPY_DEST, distZero.data(), 320 * 4);
                std::vector<uint32_t> hudZero(DISP_W * DISP_H, 0u);
                okConv &= gpu.uploadTexture(texHudR11, D3D12_RESOURCE_STATE_COPY_DEST, hudZero.data(), DISP_W * 4);
            }
            PixelStats stSub{};
            for (int f = 1; f <= 3 && okConv; ++f) {
                okConv &= uploadDispInputs(120 + f, 80, 140, 210, 200, 180, 90, false, false);
                const UINT fid = frameSeq++;
                // Non-zero subrect offset on Depth (32,16,640x360) + mismatched MVecs subrect (16,8,320x180) + R11G11B10 HUDLess + DistortionField
                setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, texHudR11,
                                         DISP_W, DISP_H, 640, 360, 1u, 1u, fid, (f == 1) ? 1u : 0u);
                ngxSetUI(&mockParam, "DLSSG.DepthSubrectBaseX", 32u);
                ngxSetUI(&mockParam, "DLSSG.DepthSubrectBaseY", 16u);
                ngxSetUI(&mockParam, "DLSSG.DepthSubrectWidth", 640u);
                ngxSetUI(&mockParam, "DLSSG.DepthSubrectHeight", 360u);
                ngxSetUI(&mockParam, "DLSSG.MVecsSubrectBaseX", 16u);
                ngxSetUI(&mockParam, "DLSSG.MVecsSubrectBaseY", 8u);
                ngxSetUI(&mockParam, "DLSSG.MVecsSubrectWidth", 320u);
                ngxSetUI(&mockParam, "DLSSG.MVecsSubrectHeight", 180u);
                mockParam.vtbl->SetD3D12(&mockParam, "DLSSG.BidirectionalDistortionField", texDist);
                okConv &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   true, (f == 3), &stSub);
            }
            if (texDist)   texDist->Release();
            if (texHudR11) texHudR11->Release();
            char cMsg[160];
            snprintf(cMsg, sizeof(cMsg), "subrect_dist_nz=%llu/%llu devRem=0x%08lX",
                     (unsigned long long)stSub.nonZeroPixels, (unsigned long long)stSub.totalPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okConv && stSub.nonZeroPixels > (stSub.totalPixels / 2) &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7e.Subrect+MismatchedMV+R11Hudless+DistortionField", cMsg);
        }

        // ---- B7f: EnableInterp=0, Missing Depth/MVs (no stale extraRing leak), and FlipMeter InterpolationTime ----
        {
            // First populate 4x extraRing with bright red scene
            bool okState = true;
            for (int f = 1; f <= 2 && okState; ++f) {
                okState &= uploadDispInputs(140 + f, 230, 20, 20, 240, 30, 30, false, false);
                const UINT fid = frameSeq++;
                for (UINT idx = 1; idx <= 3; ++idx) {
                    setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                             DISP_W, DISP_H, DISP_W, DISP_H, 3u, idx, fid, (f == 1) ? 1u : 0u);
                    okState &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, false, false, nullptr);
                }
            }
            // Now send EnableInterp=0 with bright BLUE backbuffer -> index 1 AND index 2 must both be BLUE (no red leak!)
            okState &= uploadDispInputs(145, 20, 30, 235, 20, 30, 235, false, false);
            PixelStats stDis1{}, stDis2{};
            const UINT fidDis = frameSeq++;
            setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                     DISP_W, DISP_H, DISP_W, DISP_H, 3u, 1u, fidDis, 0u);
            ngxSetUI(&mockParam, "DLSSG.EnableInterp", 0u);
            okState &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, true, &stDis1);
            ngxSetUI(&mockParam, "DLSSG.MultiFrameIndex", 2u);
            okState &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, true, &stDis2);

            // Now send Depth=nullptr with bright GREEN backbuffer -> must return NGX_SUCCESS & output GREEN
            okState &= uploadDispInputs(146, 20, 220, 30, 20, 220, 30, false, false);
            PixelStats stNoDepth{};
            setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, nullptr, texMvDisp, nullptr,
                                     DISP_W, DISP_H, DISP_W, DISP_H, 1u, 1u, frameSeq++, 0u);
            okState &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, true, &stNoDepth);

            // Resume with valid inputs + FlipMeter constant-rate FrameInterpolation.InterpolationTime = 0.30
            PixelStats stCustomT{};
            for (int f = 1; f <= 2 && okState; ++f) {
                okState &= uploadDispInputs(150 + f, 180, 150, 90, 220, 190, 120, false, false);
                setupCommonNgxEvalParams(&mockParam, texBackbuffer, texOutUav, texDepthDisp, texMvDisp, nullptr,
                                         DISP_W, DISP_H, DISP_W, DISP_H, 1u, 1u, frameSeq++, 0u);
                mockParam.vtbl->SetF(&mockParam, "FrameInterpolation.InterpolationTime", 0.30f);
                okState &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true, (f == 2), &stCustomT);
            }

            const bool disOk = (stDis1.avgB > 180.0 && stDis1.avgR < 60.0 && stDis2.avgB > 180.0 && stDis2.avgR < 60.0);
            const bool noDepthOk = (stNoDepth.avgG > 170.0 && stNoDepth.avgR < 60.0);
            const bool customTOk = (stCustomT.nonZeroPixels > (stCustomT.totalPixels / 2));
            char stMsg[192];
            snprintf(stMsg, sizeof(stMsg), "dis2_rgb=(%.0f,%.0f,%.0f) noDepth_rgb=(%.0f,%.0f,%.0f) customT_nz=%llu devRem=0x%08lX",
                     stDis2.avgR, stDis2.avgG, stDis2.avgB,
                     stNoDepth.avgR, stNoDepth.avgG, stNoDepth.avgB,
                     (unsigned long long)stCustomT.nonZeroPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okState && disOk && noDepthOk && customTOk &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7f.EnableInterp0+MissingDepth+FlipMeterCustomT", stMsg);
        }

        // ---- B7g: Group 4 (_SRGB) Backbuffer + FP16/UNORM HUDLess RegionConvert & State Handling ----
        {
            const bool grp4FmtOk = (getHudlessTargetDxgiFormat(4) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
            const bool encFp16ToSrgb = shouldEncodeSrgbForHudlessConvert(DXGI_FORMAT_R16G16B16A16_FLOAT, 4, false);
            const bool encSrgbToFp16 = !shouldEncodeSrgbForHudlessConvert(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1, false);
            const bool encUnormToSrgb = !shouldEncodeSrgbForHudlessConvert(DXGI_FORMAT_R8G8B8A8_UNORM, 4, false);

            ID3D12Resource* texBbSrgb = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                                                        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ID3D12Resource* texHudFp16 = gpu.createTex2D(DISP_W, DISP_H, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            bool okSrgb = (texBbSrgb && texHudFp16 && grp4FmtOk && encFp16ToSrgb && encSrgbToFp16 && encUnormToSrgb);
            if (okSrgb) {
                std::vector<uint8_t> bbBytes((size_t)DISP_W * DISP_H * 4, 180u);
                okSrgb &= gpu.uploadTexture(texBbSrgb, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, bbBytes.data(), DISP_W * 4);
                std::vector<uint16_t> fp16Bytes((size_t)DISP_W * DISP_H * 4, 0x3800u); // 0.5f linear
                okSrgb &= gpu.uploadTexture(texHudFp16, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fp16Bytes.data(), DISP_W * 8);
            }
            PixelStats stSrgb{};
            for (int f = 1; f <= 3 && okSrgb; ++f) {
                const UINT fid = frameSeq++;
                setupCommonNgxEvalParams(&mockParam, texBbSrgb, texOutUav, texDepthDisp, texMvDisp, texHudFp16,
                                         DISP_W, DISP_H, DISP_W, DISP_H, 1u, 1u, fid, (f == 1) ? 1u : 0u);
                ngxSetUI(&mockParam, "DLSSG.HUDLessState", (unsigned int)D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                okSrgb &= evalOnce(&mockParam, texOutUav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   true, (f == 3), &stSrgb);
            }
            if (texHudFp16) texHudFp16->Release();
            if (texBbSrgb)  texBbSrgb->Release();
            char sMsg[192];
            snprintf(sMsg, sizeof(sMsg), "grp4=%d enc=(%d,%d,%d) srgb_nz=%llu/%llu devRem=0x%08lX",
                     grp4FmtOk ? 1 : 0, encFp16ToSrgb ? 1 : 0, encSrgbToFp16 ? 1 : 0, encUnormToSrgb ? 1 : 0,
                     (unsigned long long)stSrgb.nonZeroPixels, (unsigned long long)stSrgb.totalPixels,
                     gpu.dev->GetDeviceRemovedReason());
            checkCond(okSrgb && stSrgb.nonZeroPixels > (stSrgb.totalPixels / 2) &&
                      SUCCEEDED(gpu.dev->GetDeviceRemovedReason()),
                      "FazB.B7g.SrgbGroup4Backbuffer+Fp16HudlessRegionConvert", sMsg);
        }

        // ---- B8: ReleaseFeature -> Shutdown1 -> 4-arg Init/Shutdown -> FreeLibrary (DLL_PROCESS_DETACH) ----
        NVSDK_NGX_Result rRel = ngx.ReleaseFeature(handle);
        NVSDK_NGX_Result rShut1 = ngx.Shutdown1(gpu.dev);
        NVSDK_NGX_Result rInit4 = ngx.Init(0x4E454647ull, L".", gpu.dev, 0x00000015u);
        NVSDK_NGX_Result rShut0 = ngx.Shutdown();
        HRESULT devRemBeforeUnload = gpu.dev->GetDeviceRemovedReason();
        checkCond(rRel == NGX_SUCCESS && rShut1 == NGX_SUCCESS && rInit4 == NGX_SUCCESS &&
                  rShut0 == NGX_SUCCESS && SUCCEEDED(devRemBeforeUnload),
                  "FazB.B8.ReleaseFeature+Shutdown1+Init4+Shutdown");
    }

    // Release textures before unloading DLL and device
    if (texMvRender)       texMvRender->Release();
    if (texDepthRender)    texDepthRender->Release();
    if (texMvDisp)         texMvDisp->Release();
    if (texDepthDisp)      texDepthDisp->Release();
    if (texOutIncompatFmt) texOutIncompatFmt->Release();
    if (texOutSmall)       texOutSmall->Release();
    if (texOutNoUav)       texOutNoUav->Release();
    if (texOutUav)         texOutUav->Release();
    if (texHudless)        texHudless->Release();
    if (texBackbuffer)     texBackbuffer->Release();

    HRESULT finalDevRem = gpu.dev->GetDeviceRemovedReason();
    BOOL unloadOk = FreeLibrary(hDll);
    checkCond(unloadOk != 0, "FazB.B8.FreeLibraryDetachClean");

    gpu.release();

    printf("\nSUMMARY: passed=%d failed=%d devRem=0x%08lX\n", g_passCount, g_failCount, finalDevRem);
    if (g_failCount == 0 && SUCCEEDED(finalDevRem)) {
        printf("OPTISCALER_DLSSG_ALL_PASSED\n");
        return 0;
    } else {
        printf("OPTISCALER_DLSSG_FAILED\n");
        return 1;
    }
}
