// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

static void initEngine(
    LogFn logFn, const std::string& iniPath, const OverlaySettings& initialCfg,
    const std::string& dllDir = "", const std::string& localDir = "", const std::string& exePath = "",
    const char* version = "1.8.1-preview.5", bool enableTelemetry = true, bool enableGpuTimestamps = true,
    bool blockInputInMenu = true, bool enablePacingDiag = false, bool enableDebugPacingLines = false)
{
    g_mfg.log = logFn;
    g_mfg.iniPath = iniPath;
    g_mfg.pacingDiagEnabled = enablePacingDiag;
    g_mfg.debugPacingLinesEnabled = enableDebugPacingLines;
    g_mfg.hudFixEnabled = (GetPrivateProfileIntA("Settings", "HudFix", 1, iniPath.c_str()) != 0);
    g_mfg.highPrioPresentQueue = (GetPrivateProfileIntA("Settings", "HighPriorityPresentQueue", 1, iniPath.c_str()) != 0);
    bool migratedThemeToVice = false;
    g_mfg.tearFreeMailbox.store(GetPrivateProfileIntA("Settings", "TearFree", 0, iniPath.c_str()) != 0, std::memory_order_release);
    {
        g_mfg.isLarpHost = false;
        g_mfg.larpPostHudActive = false;
        if (!exePath.empty()) {
            const char* base = exePath.c_str();
            for (const char* p = base; *p; ++p) {
                if (*p == '\\' || *p == '/') base = p + 1;
            }
            if (_stricmp(base, "larp.exe") == 0 ||
                _stricmp(base, "vodka.exe") == 0 ||
                _strnicmp(base, "vodka-", 6) == 0 ||
                _strnicmp(base, "vodka_", 6) == 0 ||
                _strnicmp(base, "larp-", 5) == 0 ||
                _strnicmp(base, "larp_", 5) == 0) {
                g_mfg.isLarpHost = true;
            }
        }
        if (g_mfg.isLarpHost) {
            char hbuf[16] = {};
            bool larpHudOff = false;
            DWORD envLen = GetEnvironmentVariableA("LARP_FG_HUDLESS", hbuf, sizeof(hbuf));
            if (envLen == 0) {
                envLen = GetEnvironmentVariableA("VODKA_FG_HUDLESS", hbuf, sizeof(hbuf));
            }
            if (envLen > 0) {
                larpHudOff = (strcmp(hbuf, "0") == 0 || _stricmp(hbuf, "false") == 0 || _stricmp(hbuf, "off") == 0);
            }
            g_mfg.larpPostHudActive = !larpHudOff;
        }
        char dbuf[16] = {};
        if (GetEnvironmentVariableA("MLFG_DIRECT_SC_BUFFERS", dbuf, sizeof(dbuf)) > 0) {
            g_mfg.directBufBumpCfg = atoi(dbuf);
        } else {
            g_mfg.directBufBumpCfg = GetPrivateProfileIntA("Settings", "DirectSwapChainBuffers", 0, iniPath.c_str());
        }
        char rbuf[16] = {};
        int rawRealBufCfg = 0;
        if (GetEnvironmentVariableA("MLFG_REAL_SC_BUFFERS", rbuf, sizeof(rbuf)) > 0) {
            rawRealBufCfg = atoi(rbuf);
        } else {
            rawRealBufCfg = GetPrivateProfileIntA("Settings", "RealSwapChainBuffers", 0, iniPath.c_str());
        }
        g_mfg.realBufCountCfg = std::clamp(rawRealBufCfg, 0, 16);
        g_mfg.rtssBufCapLogged.store(false, std::memory_order_release);
        // Auto-migrate legacy pre-1.5.7.1 rdna3_mlfg.ini files when users drag-and-drop the new DLL without install_game.bat!
        if (!iniPath.empty() && GetFileAttributesA(iniPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const int iniVer = GetPrivateProfileIntA("Settings", "ConfigVersion", 0, iniPath.c_str());
            if (iniVer < 158) {
                const DWORD attrs = GetFileAttributesA(iniPath.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                }
                std::string bakPath = iniPath + ".bak";
                if (GetFileAttributesA(bakPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    CopyFileA(iniPath.c_str(), bakPath.c_str(), TRUE);
                }
                WritePrivateProfileStringA("Settings", "ConfigVersion", "160", iniPath.c_str());
                char tmpCheck[32] = {};
                if (GetPrivateProfileStringA("Settings", "DepthAwareMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "DepthAwareMfg", "0", iniPath.c_str());
                }
                if (GetPrivateProfileStringA("Settings", "FgGuardMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "FgGuardMfg", "0", iniPath.c_str());
                }
                if (GetPrivateProfileStringA("Settings", "AntiGhostMfg", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str()) == 0) {
                    WritePrivateProfileStringA("Settings", "AntiGhostMfg", "0", iniPath.c_str());
                }
                // Upgrade old default OverlayTheme=fluent (or missing) -> new default Vice Sunset!
                char envTh[16] = {};
                if (GetEnvironmentVariableA("MLFG_OVERLAY_THEME", envTh, sizeof(envTh)) == 0) {
                    DWORD thLen = GetPrivateProfileStringA("Settings", "OverlayTheme", "", tmpCheck, sizeof(tmpCheck), iniPath.c_str());
                    if (thLen == 0 || _stricmp(tmpCheck, "fluent") == 0 || _stricmp(tmpCheck, "1") == 0) {
                        WritePrivateProfileStringA("Settings", "OverlayTheme", "vice", iniPath.c_str());
                        migratedThemeToVice = true;
                    }
                }
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] Legacy rdna3_mlfg.ini auto-migrated (ConfigVersion %d -> 158, defaultTheme=vice, backup: rdna3_mlfg.ini.bak)\n", iniVer);
                }
            }
            if (iniVer < 159) {
                const DWORD attrs = GetFileAttributesA(iniPath.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                }
                std::string bakPath = iniPath + ".bak";
                if (GetFileAttributesA(bakPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    CopyFileA(iniPath.c_str(), bakPath.c_str(), TRUE);
                }
                WritePrivateProfileStringA("Settings", "ConfigVersion", "160", iniPath.c_str());
                char envQc[16] = {};
                if (GetEnvironmentVariableA("MLFG_QUEUECUT", envQc, sizeof(envQc)) == 0 &&
                    GetEnvironmentVariableA("MLFG_NOEXCUSE_LL", envQc, sizeof(envQc)) == 0) {
                    char qcCheck[32] = {};
                    DWORD qcCheckLen = GetPrivateProfileStringA("Settings", "QueueCut", "", qcCheck, sizeof(qcCheck), iniPath.c_str());
                    if (qcCheckLen == 0 || _stricmp(qcCheck, "off") == 0 || strcmp(qcCheck, "0") == 0) {
                        WritePrivateProfileStringA("Settings", "QueueCut", "Auto", iniPath.c_str());
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] rdna3_mlfg.ini auto-migrated (ConfigVersion %d -> 159, QueueCut=Off -> Auto)\n", iniVer);
                        }
                    }
                }
            }
            if (iniVer < 160) {
                const DWORD attrs = GetFileAttributesA(iniPath.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                }
                std::string bakPath = iniPath + ".bak";
                if (GetFileAttributesA(bakPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    CopyFileA(iniPath.c_str(), bakPath.c_str(), TRUE);
                }
                WritePrivateProfileStringA("Settings", "ConfigVersion", "160", iniPath.c_str());
                char envAd[16] = {};
                if (GetEnvironmentVariableA("MLFG_DFG_ADAPTIVE", envAd, sizeof(envAd)) == 0) {
                    char adCheck[32] = {};
                    DWORD adLen = GetPrivateProfileStringA("Settings", "DfgAdaptive", "", adCheck, sizeof(adCheck), iniPath.c_str());
                    if (adLen == 0) {
                        WritePrivateProfileStringA("Settings", "DfgAdaptive", "1", iniPath.c_str());
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] rdna3_mlfg.ini auto-migrated (ConfigVersion %d -> 160, DfgAdaptive=1)\n", iniVer);
                        }
                    }
                }
            }
        }
        char zbuf[16] = {};
        bool depthInit = initialCfg.depthAware;
        if (GetEnvironmentVariableA("MLFG_DEPTH_AWARE", zbuf, sizeof(zbuf)) > 0) {
            depthInit = (atoi(zbuf) != 0 || _stricmp(zbuf, "true") == 0 || _stricmp(zbuf, "on") == 0);
        } else {
            depthInit = (GetPrivateProfileIntA("Settings", "DepthAwareMfg", initialCfg.depthAware ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.depthAwareLive.store(depthInit, std::memory_order_release);

        char fbuf[16] = {};
        bool fgGuardInit = initialCfg.fgGuard;
        if (GetEnvironmentVariableA("MLFG_FG_GUARD", fbuf, sizeof(fbuf)) > 0) {
            fgGuardInit = (atoi(fbuf) != 0 || _stricmp(fbuf, "true") == 0 || _stricmp(fbuf, "on") == 0);
        } else {
            fgGuardInit = (GetPrivateProfileIntA("Settings", "FgGuardMfg", initialCfg.fgGuard ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.fgGuardLive.store(fgGuardInit, std::memory_order_release);
        char agbuf[16] = {};
        bool antiGhostInit = initialCfg.antiGhost;
        if (GetEnvironmentVariableA("MLFG_ANTI_GHOST", agbuf, sizeof(agbuf)) > 0) {
            antiGhostInit = (atoi(agbuf) != 0 || _stricmp(agbuf, "true") == 0 || _stricmp(agbuf, "on") == 0);
        } else {
            antiGhostInit = (GetPrivateProfileIntA("Settings", "AntiGhostMfg", initialCfg.antiGhost ? 1 : 0, iniPath.c_str()) != 0);
        }
        g_mfg.antiGhostLive.store(antiGhostInit, std::memory_order_release);
        int qcModeInit = QC_MODE_AUTO;
        char qcbuf[32] = {};
        auto parseQcStr = [](const char* s) -> int {
            if (_stricmp(s, "off") == 0 || strcmp(s, "0") == 0) return QC_MODE_OFF;
            if (_stricmp(s, "conservative") == 0 || strcmp(s, "2") == 0) return QC_MODE_CONSERVATIVE;
            if (_stricmp(s, "aggressive") == 0 || strcmp(s, "3") == 0) return QC_MODE_AGGRESSIVE;
            if (_stricmp(s, "auto") == 0 || strcmp(s, "1") == 0) return QC_MODE_AUTO;
            return QC_MODE_AUTO;
        };
        if (GetEnvironmentVariableA("MLFG_QUEUECUT", qcbuf, sizeof(qcbuf)) > 0 ||
            GetEnvironmentVariableA("MLFG_NOEXCUSE_LL", qcbuf, sizeof(qcbuf)) > 0) {
            qcModeInit = parseQcStr(qcbuf);
        } else {
            DWORD qcLen = GetPrivateProfileStringA("Settings", "QueueCut", "", qcbuf, sizeof(qcbuf), iniPath.c_str());
            if (qcLen == 0) {
                qcLen = GetPrivateProfileStringA("Settings", "NoExcuseLL", "", qcbuf, sizeof(qcbuf), iniPath.c_str());
            }
            if (qcLen > 0) qcModeInit = parseQcStr(qcbuf);
        }
        g_mfg.qc.init(logFn, qcModeInit);
        {
            char qrBuf[16] = {};
            bool qrInit = true;
            if (GetEnvironmentVariableA("MLFG_QUEUECUT_REFLEX", qrBuf, sizeof(qrBuf)) > 0) {
                qrInit = (atoi(qrBuf) != 0 || _stricmp(qrBuf, "true") == 0 || _stricmp(qrBuf, "on") == 0);
            } else {
                qrInit = (GetPrivateProfileIntA("Settings", "QueueCutReflex", 1, iniPath.c_str()) != 0);
            }
            g_mfg.qc.setReflexEnabled(qrInit);
        }
        {
            char apfBuf[16] = {};
            bool apfInit = true;
            if (GetEnvironmentVariableA("MLFG_AL2_PAUSE_FIX", apfBuf, sizeof(apfBuf)) > 0) {
                apfInit = (atoi(apfBuf) != 0 || _stricmp(apfBuf, "true") == 0 || _stricmp(apfBuf, "on") == 0);
            } else {
                apfInit = (GetPrivateProfileIntA("Settings", "Al2PauseFix", 1, iniPath.c_str()) != 0);
            }
            g_mfg.qc.al2PauseFixEnabled.store(apfInit, std::memory_order_release);
        }
        g_mfg.tele.onMfgQualityFlags(depthInit, fgGuardInit);
    }
    if (g_mfg.log) {
        const int depthEff     = g_mfg.depthAwareLive.load(std::memory_order_relaxed) ? 1 : 0;
        const int fgGuardEff   = g_mfg.fgGuardLive.load(std::memory_order_relaxed) ? 1 : 0;
        const int antiGhostEff = g_mfg.antiGhostLive.load(std::memory_order_relaxed) ? 1 : 0;
        g_mfg.log("[RDNA-MLFG] MFG Options: HighPriorityPresentQueue=%d TearFree=%d DirectBufBump=%d RealScBufs=%d Rtss=%d IsLarp=%d LarpPostHud=%d DepthAware=%d FgGuard=%d AntiGhost=%d QueueCutReflex=%d\n",
            g_mfg.highPrioPresentQueue ? 1 : 0,
            g_mfg.tearFreeMailbox.load(std::memory_order_relaxed) ? 1 : 0,
            g_mfg.directBufBumpCfg, g_mfg.realBufCountCfg, isRtssOverlayLoaded() ? 1 : 0,
            g_mfg.isLarpHost ? 1 : 0, g_mfg.larpPostHudActive ? 1 : 0, depthEff, fgGuardEff, antiGhostEff,
            g_mfg.qc.reflexEnabledCfg.load(std::memory_order_relaxed) ? 1 : 0);
    }
    g_mfg.overlay.setInputBlockEnabled(blockInputInMenu && !g_mfg.optiPluginHosted.load(std::memory_order_acquire));
    {
        char kbuf[32] = {};
        if (GetEnvironmentVariableA("MLFG_MENU_KEY", kbuf, sizeof(kbuf)) == 0) {
            GetPrivateProfileStringA("Settings", "MenuKey", "Home", kbuf, sizeof(kbuf), iniPath.c_str());
        }
        g_mfg.overlay.setMenuHotkey(kbuf);
        char fbuf[32] = {};
        if (GetEnvironmentVariableA("MLFG_FPS_KEY", fbuf, sizeof(fbuf)) == 0) {
            GetPrivateProfileStringA("Settings", "FpsCounterKey", "PageUp", fbuf, sizeof(fbuf), iniPath.c_str());
        }
        char ebuf[16] = {};
        bool startFps = false;
        if (GetEnvironmentVariableA("MLFG_FPS_COUNTER", ebuf, sizeof(ebuf)) > 0) {
            startFps = (atoi(ebuf) != 0 || _stricmp(ebuf, "true") == 0 || _stricmp(ebuf, "on") == 0);
        } else {
            startFps = (GetPrivateProfileIntA("Settings", "FpsCounter", 0, iniPath.c_str()) != 0);
        }
        g_mfg.overlay.setFpsCounterHotkey(fbuf, startFps);
    }
    OverlaySettings cfg = initialCfg;
    if (migratedThemeToVice) cfg.overlayTheme = THEME_VICE;
    if (cfg.selectedMode != MODE_DFG && (cfg.selectedMode < 2 || cfg.selectedMode > 6)) cfg.selectedMode = 2;
    if (cfg.vrrMode < VRR_MANUAL || cfg.vrrMode > VRR_OFF) cfg.vrrMode = VRR_AUTO;
    cfg.vrrManualHz  = std::clamp(cfg.vrrManualHz, 30, 600);
    cfg.dfgTargetFps = std::clamp(cfg.dfgTargetFps, 40, 600);
    cfg.rdna2Int8    = std::clamp(cfg.rdna2Int8, 0, 3);
    if (cfg.neuralScale != 50 && cfg.neuralScale != 75 && cfg.neuralScale != 100) cfg.neuralScale = 0;
    cfg.overlayTheme = std::clamp(cfg.overlayTheme, 0, OVERLAY_THEME_COUNT - 1);
    {
        char localApp[MAX_PATH] = {};
        if (GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH) > 0) {
            std::string launcherDir = std::string(localApp) + "\\NoExcuseLauncher";
            g_mfg.themeSyncPath = launcherDir + "\\theme_sync.ini";
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExA(g_mfg.themeSyncPath.c_str(), GetFileExInfoStandard, &fad)) {
                g_mfg.themeSyncLastWrite = (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | uint64_t(fad.ftLastWriteTime.dwLowDateTime);
                g_mfg.themeSyncLastSeq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, g_mfg.themeSyncPath.c_str());
                cfg.themeSync = (GetPrivateProfileIntA("ThemeSync", "SyncEnabled", 1, g_mfg.themeSyncPath.c_str()) != 0);
                char envTh[16] = {};
                if (cfg.themeSync && GetEnvironmentVariableA("MLFG_OVERLAY_THEME", envTh, sizeof(envTh)) == 0) {
                    char syncTh[32] = {};
                    if (GetPrivateProfileStringA("ThemeSync", "Theme", "", syncTh, sizeof(syncTh), g_mfg.themeSyncPath.c_str()) > 0) {
                        cfg.overlayTheme = std::clamp(parseOverlayTheme(syncTh, cfg.overlayTheme), 0, OVERLAY_THEME_COUNT - 1);
                    }
                }
            } else {
                cfg.themeSync = true;
            }
        }
        g_mfg.themeSyncLastSavedTheme = cfg.overlayTheme;
        g_mfg.themeSyncLastSavedEnabled = cfg.themeSync ? 1 : 0;
    }
    cfg.depthAware   = g_mfg.depthAwareLive.load(std::memory_order_relaxed);
    cfg.fgGuard      = g_mfg.fgGuardLive.load(std::memory_order_relaxed);
    cfg.antiGhost    = g_mfg.antiGhostLive.load(std::memory_order_relaxed);
    cfg.llMode       = g_mfg.qc.mode.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        g_mfg.uiCfg = cfg;
    }
    g_mfg.activeRdna2Int8.store(cfg.rdna2Int8, std::memory_order_release);
    g_mfg.activeNeuralScalePct.store(cfg.neuralScale, std::memory_order_release);
    g_mfg.desiredRdna2Profile.store(cfg.rdna2Int8, std::memory_order_release);
    g_mfg.desiredNeuralScale.store(cfg.neuralScale, std::memory_order_release);
    g_mfg.hotSwapPending.store(false, std::memory_order_release);
    g_mfg.hotSwapPsoOverrideActive.store(false, std::memory_order_release);
    g_mfg.atomicSelectedMode.store(cfg.selectedMode, std::memory_order_release);
    g_mfg.vrrMode = cfg.vrrMode;
    int startMult = (cfg.selectedMode == MODE_DFG) ? 2 : cfg.selectedMode;
    g_mfg.multiplier.store(startMult, std::memory_order_release);
    QueryPerformanceFrequency(&g_mfg.qpcFreq);
    refreshMonitorHz(nullptr, true);
    if (!exePath.empty()) {
        g_mfg.tele.init(logFn, dllDir, localDir, exePath, version, enableTelemetry, enableGpuTimestamps, iniPath);
        g_mfg.tele.setAntiGhost(cfg.antiGhost);
    }
}

static void setRdna2HotSwapCallbacks(
    EngineState::EnsureR2PackFn ensureFn,
    EngineState::LookupR2ShaderFn lookupFn,
    EngineState::QuantizeR2ArenaFn quantFn)
{
    g_mfg.cbEnsureR2Pack    = ensureFn;
    g_mfg.cbLookupR2Shader  = lookupFn;
    g_mfg.cbQuantizeR2Arena = quantFn;
}

static int getLiveMultiplier() { return g_mfg.multiplier.load(std::memory_order_acquire); }
static int getDesiredRdna2Profile() { return g_mfg.desiredRdna2Profile.load(std::memory_order_acquire); }
static int getDesiredNeuralScale()  { return g_mfg.desiredNeuralScale.load(std::memory_order_acquire); }
static void notifyMissingRdna2Int8Pack(int liveProfile = 0) {
    int clamped = std::clamp(liveProfile, 0, 3);
    g_mfg.activeRdna2Int8.store(clamped, std::memory_order_release);
    g_mfg.desiredRdna2Profile.store(clamped, std::memory_order_release);
    if (clamped < 3) {
        g_mfg.desiredNeuralScale.store(0, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> clk(g_mfg.cfgMtx);
        g_mfg.uiCfg.rdna2Int8 = clamped;
        if (clamped < 3) g_mfg.uiCfg.neuralScale = 0;
    }
    g_mfg.int8PackMissingSeq.fetch_add(1, std::memory_order_release);
}
static const char* getMenuKeyLabel() { return g_mfg.overlay.getMenuKeyLabel(); }
static uint8_t     getMenuKeyVk()    { return g_mfg.overlay.getMenuVk(); }
static const char* getFpsKeyLabel()  { return g_mfg.overlay.getFpsKeyLabel(); }
static uint8_t     getFpsKeyVk()     { return g_mfg.overlay.getFpsCounterVk(); }

static void setTeleBackendPath(const char* p, const char* fbReason = nullptr) {
    g_mfg.tele.setBackendPath(p, fbReason);
    int gen = 0;
    if (p) {
        if (strstr(p, "FSR 3.1") || strstr(p, "FSR31")) gen = 7;
        else if (strstr(p, "INTEL ARC [XMX"))  gen = 5;
        else if (strstr(p, "INTEL ARC"))  gen = 6;
        else if (strstr(p, "RDNA4"))      gen = 4;
        else if (strstr(p, "RDNA3"))      gen = 3;
        else if (strstr(p, "INT8-SCALE")) gen = 30;
        else if (strstr(p, "INT8-HYBRID") || strstr(p, "INT8-STATIC")) gen = 29;
        else if (strstr(p, "INT8"))       gen = 28;
        else if (strstr(p, "RDNA2"))      gen = 2;
    }
    g_mfg.backendArchGen.store(gen, std::memory_order_release);
    if (gen == 2 || gen == 28 || gen == 29 || gen == 30) {
        int liveI8 = (gen == 30) ? 3 : ((gen == 29) ? 2 : ((gen == 28) ? 1 : 0));
        g_mfg.activeRdna2Int8.store(liveI8, std::memory_order_release);
    }
    if (p) {
        int liveSc = strstr(p, "SCALE50") ? 50 : (strstr(p, "SCALE75") ? 75 : 100);
        g_mfg.activeNeuralScalePct.store(liveSc, std::memory_order_release);
    }
}
static void onTeleDeviceBound(ID3D12Device* dev) { g_mfg.tele.bindAdapterFromDevice(dev); }
static void onTeleFgCreate(uint32_t dW, uint32_t dH, uint32_t rW, uint32_t rH) { g_mfg.tele.onFgCreate(dW, dH, rW, rH); }
static void setDisableHudlessCfg(int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    g_mfg.disableHudlessCfg.store(clamped, std::memory_order_release);
    if (clamped == 2) {
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = true;
    } else if (clamped == 1) {
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = true;
    }
}
static int getDisableHudlessCfg() {
    return g_mfg.disableHudlessCfg.load(std::memory_order_acquire);
}
static uint64_t getSwapChainResizeEpoch() {
    return g_mfg.swapChainResizeEpoch.load(std::memory_order_acquire);
}
static void onB0HudAttObserved(int hudAtt) {
    if (hudAtt != 0) {
        g_mfg.hudlessB0ZeroStreak = 0;
        return;
    }
    if (!g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire)) {
        g_mfg.hudlessB0ZeroStreak = 0;
        return;
    }
    if (++g_mfg.hudlessB0ZeroStreak >= 2) {
        g_mfg.hudlessCurrentlyAttached.store(false, std::memory_order_release);
        const int st = (hasPostHudComposite() && g_mfg.hudFixEnabled) ? 4
                     : (g_mfg.autoDisableHudless.load(std::memory_order_acquire) ? 2 : 0);
        g_mfg.hudlessGuardStatus.store(st, std::memory_order_release);
        g_mfg.hudlessGuardChecked = true;
        if (!g_mfg.hudlessB0MismatchLogged && g_mfg.log) {
            g_mfg.hudlessB0MismatchLogged = true;
            g_mfg.log("[RDNA-MLFG] HUDLESS-B0-SYNC: AMD core reported B0.hudAtt=0 despite attached HUDLess -> syncing CPU state to HUDLess=NO (status=%d)\n", st);
        }
    }
}
static void onTeleFgConfigure(bool asyncW, bool hudless, bool rawHudless = false) {
    g_mfg.curAllowAsync.store(asyncW, std::memory_order_release);
    g_mfg.qc.setPipelineContext(
        g_mfg.fgConfiguredEnabled.load(std::memory_order_acquire),
        asyncW,
        g_mfg.directSwapChainMode.load(std::memory_order_acquire));
    g_mfg.lastFgConfigureTick.store(GetTickCount64(), std::memory_order_release);
    const bool effRaw = (rawHudless || hudless);
    const bool prevRaw = g_mfg.rawHudlessAttached.exchange(effRaw, std::memory_order_acq_rel);
    const int dhCfg = g_mfg.disableHudlessCfg.load(std::memory_order_acquire);
    if (effRaw && !prevRaw && dhCfg == 0 && !g_mfg.hudlessGuardConfirmedGameplayTrip) {
        // Clean reset on HUDLESS-CHANGE (hudless=NULL -> non-NULL) only if gameplay has NOT already confirmed a broken HUDLess.
        // Once gameplay confirms broken HUDLess (hudlessGuardConfirmedGameplayTrip), keep autoDisableHudless latched across
        // pause/settings menus so toggling RT/settings never re-attaches broken HUDLess for ~270 frames!
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = false;
        g_mfg.hudlessGuardBlackStreak = 0;
        g_mfg.hudlessGuardOkStreak = 0;
        g_mfg.hudlessGuardProbeLogCount = 0;
        g_mfg.hudlessB0ZeroStreak = 0;
        g_mfg.diagInspSeq = 0;
        g_mfg.diagInspLastDispatchSeq = 0;
        g_mfg.diagInspPending = false;
    }
    if (hudless) {
        g_mfg.hudlessB0ZeroStreak = 0;
    }
    g_mfg.hudlessCurrentlyAttached.store(hudless, std::memory_order_release);
    const bool isFsr31Arch = (g_mfg.backendArchGen.load(std::memory_order_relaxed) == 7);
    int st = 0;
    if ((dhCfg == 1 || g_mfg.autoDisableHudless.load(std::memory_order_acquire)) && effRaw && !hudless) {
        st = 2; // FALLBACK (forced off or auto-detached)
    } else if (hudless) {
        st = (g_mfg.hudlessGuardChecked || dhCfg == 2 || isFsr31Arch) ? 1 : 3; // OK or CHECK
    } else if (hasPostHudComposite() && g_mfg.hudFixEnabled) {
        st = 4; // HUD-FIX
    }
    g_mfg.hudlessGuardStatus.store(st, std::memory_order_release);
    if (g_mfg.fgConfiguredEnabled.load(std::memory_order_relaxed) || hudless) {
        g_mfg.tele.onFgConfigure(asyncW, hudless);
    }
}
static bool shouldAutoDisableHudless() { return g_mfg.autoDisableHudless.load(std::memory_order_acquire); }
static bool needsHudlessDetachReconfigure() {
    const int dhCfg = g_mfg.disableHudlessCfg.load(std::memory_order_acquire);
    const bool wantOff = (dhCfg == 1) || (dhCfg == 0 && g_mfg.autoDisableHudless.load(std::memory_order_acquire));
    return wantOff && g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire);
}
static bool needsHudlessReattachReconfigure() {
    const int dhCfg = g_mfg.disableHudlessCfg.load(std::memory_order_acquire);
    if (dhCfg == 1) return false;
    if (dhCfg == 0 && g_mfg.autoDisableHudless.load(std::memory_order_acquire)) return false;
    return g_mfg.rawHudlessAttached.load(std::memory_order_acquire) &&
           !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire);
}
static void maybeTickHudlessSelfHeal(bool isResetFrame = false) {
    if (!g_mfg.autoDisableHudless.load(std::memory_order_acquire) ||
        !g_mfg.rawHudlessAttached.load(std::memory_order_acquire) ||
        g_mfg.disableHudlessCfg.load(std::memory_order_relaxed) != 0 ||
        g_mfg.hudlessGuardTrips <= 0 || g_mfg.hudlessGuardTrips >= 3 ||
        g_mfg.hudlessGuardTripTick == 0) {
        return;
    }
    const uint64_t nowTick = GetTickCount64();
    const uint64_t elapsed = (nowTick >= g_mfg.hudlessGuardTripTick) ? (nowTick - g_mfg.hudlessGuardTripTick) : 0ULL;
    // After 1st trip on an ambiguous startup/loading screen, allow 1 timed re-probe at 12s OR on scene reset (>=1.5s).
    // When tripped during confirmed active 3D gameplay (high presentColor illumination + real optical flow, e.g. Cyberpunk 2077),
    // NEVER run the blind 12s timer â€” only re-probe on an explicit scene reset (>=10s) or rawHudless false->true transition!
    const bool allowTimed = (g_mfg.hudlessGuardTrips == 1) && !g_mfg.hudlessGuardConfirmedGameplayTrip && (elapsed >= 12000ULL);
    const bool allowReset = isResetFrame && (elapsed >= ((g_mfg.hudlessGuardTrips == 1 && !g_mfg.hudlessGuardConfirmedGameplayTrip) ? 1500ULL : 10000ULL));
    if (allowTimed || allowReset) {
        g_mfg.hudlessGuardTripTick = nowTick;
        g_mfg.autoDisableHudless.store(false, std::memory_order_release);
        g_mfg.hudlessGuardChecked = false;
        g_mfg.hudlessGuardBlackStreak = 0;
        g_mfg.hudlessGuardOkStreak = 0;
        g_mfg.hudlessGuardProbeLogCount = 0;
        g_mfg.diagInspSeq = 0;
        g_mfg.diagInspLastDispatchSeq = 0;
        g_mfg.hudlessGuardStatus.store(3, std::memory_order_release); // CHECK
    }
}
static void onTelePrepDispatch(uint32_t rW, uint32_t rH, float fovRad) { g_mfg.tele.onPrepDispatch(rW, rH, fovRad); }
static void flushSessionBenchmark(const char* reason) { g_mfg.tele.flushSessionReport(reason); }

static void onConfigureUiResource(bool attached, uint32_t flags) {
    g_mfg.hasUiResource.store(attached, std::memory_order_release);
    g_mfg.uiResourceFlags.store(attached ? flags : 0u, std::memory_order_release);
    if (attached && g_mfg.hudFixEnabled && !g_mfg.hudFixFailed &&
        !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire)) {
        g_mfg.hudlessGuardStatus.store(4, std::memory_order_release); // HUD-FIX active
    } else if (!attached && !hasPostHudComposite() &&
               g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed) == 4) {
        g_mfg.hudlessGuardStatus.store(0, std::memory_order_release); // OFF
    }
}

static void onConfigureFg(bool enabled, bool hasPresentCb) {
    bool prev = g_mfg.fgConfiguredEnabled.exchange(enabled, std::memory_order_acq_rel);
    g_mfg.hasPresentCb.store(hasPresentCb, std::memory_order_release);
    g_mfg.qc.setPipelineContext(
        enabled,
        g_mfg.curAllowAsync.load(std::memory_order_acquire),
        g_mfg.directSwapChainMode.load(std::memory_order_acquire));
    if (g_mfg.larpPostHudActive && enabled && !g_mfg.rawHudlessAttached.load(std::memory_order_acquire)) {
        g_mfg.hudlessGuardStatus.store(4, std::memory_order_release); // HUD-FIX active
    }
    if (enabled && !prev) {
        // Clean phase resync whenever FG transitions OFF -> ON (e.g. leaving pause menu / loading screen)
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseSkipIsRollback = false;
        g_mfg.phaseInvertStreak = 0;
        g_mfg.lastRealGapG2RMs = -1.0;
        g_mfg.fifoSyncCooldown = 0;
        g_mfg.fifoSyncFullScan = false;
        g_mfg.emaHitchStreak = 0;
        g_mfg.haveRealTarget = false;
        g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
        g_mfg.requestPacerReset.store(2, std::memory_order_release);
        g_mfg.requestDeferredBurstReset.store(true, std::memory_order_release);
        g_mfg.vrrNextProxyQpc = 0;
        g_mfg.lastGamePresentQpc = 0;
        g_mfg.dfgUpSinceTick = 0;
        g_mfg.dfgDownSinceTick = 0;
        g_mfg.dfgLastDownTick = 0;
        g_mfg.dfgDownBackoffMs = 2500ULL;
        g_mfg.dfgProbeBackoffMs = 10000ULL;
        g_mfg.dfgProbeReadySinceTick = 0;
        g_mfg.dfgLightSceneSinceTick = 0;
        g_mfg.dfgSwitchGraceUntilTick = 0;
        g_mfg.dfgBlockedDownMult = 0;
        g_mfg.dfgProbeFailUtil = 0.0;
        g_mfg.adaptPhase = 0.0;
        g_mfg.adaptLastT = 1.0;
        g_mfg.adaptEmaRatio = 2.0;
        g_mfg.adaptRatioSeeded = false;
        g_mfg.adaptCeilingLocked = false;
        g_mfg.adaptSwallowNextCase2 = false;
        g_mfg.pacerPrevAdaptK = 2;
        g_mfg.pacerPrevAdaptD1T = -1;
        g_mfg.pacerPrevAdaptStepT = 0;
        g_mfg.deferredLastC2DurTicks.store(-1, std::memory_order_release);
        g_mfg.emaOrigProxyMs.store(0.0f, std::memory_order_relaxed);
        g_mfg.lastSeenDispatchSeq.store(g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire), std::memory_order_release);
    }
}

static void onSlowPathFgDispatched() {
    const uint64_t nowTick = GetTickCount64();
    const uint64_t prevTick = g_mfg.lastFgDispatchTick.exchange(nowTick, std::memory_order_acq_rel);
    g_mfg.dispatchedFrameSeq.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
    if (prevTick == 0 || (nowTick - prevTick) > 500ULL) {
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseSkipIsRollback = false;
        g_mfg.phaseInvertStreak = 0;
    }
    while (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated && g_mfg.presentQueueFifo.front().mult <= 1) {
        g_mfg.presentQueueFifo.pop_front();
        g_mfg.fifoEpoch++;
    }
    while (g_mfg.presentQueueFifo.size() >= (size_t)((RING_SLOTS - 1) * 2)) {
        if (g_mfg.presentQueueFifo.front().isGenerated) {
            g_mfg.presentQueueFifo.pop_front();
            if (!g_mfg.presentQueueFifo.empty()) g_mfg.presentQueueFifo.pop_front();
        } else {
            g_mfg.presentQueueFifo.erase(g_mfg.presentQueueFifo.begin() + 1, g_mfg.presentQueueFifo.begin() + 3);
        }
        g_mfg.fifoEpoch++;
    }
    g_mfg.presentQueueFifo.push_back({true,  2, -1, 0});
    g_mfg.presentQueueFifo.push_back({false, 2, -1, 0});
}

static uint64_t getThemeSyncWriteTime64(const std::string& path) {
    if (path.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | uint64_t(fad.ftLastWriteTime.dwLowDateTime);
}

static void writeSharedThemeSyncIni(const std::string& syncPath, bool syncEnabled, int themeId, bool writeThemeVal) {
    if (syncPath.empty()) return;
    const size_t slash = syncPath.find_last_of("\\/");
    if (slash != std::string::npos) {
        CreateDirectoryA(syncPath.substr(0, slash).c_str(), nullptr);
    }
    int curSeq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, syncPath.c_str());
    int nextSeq = std::max(curSeq, g_mfg.themeSyncLastSeq) + 1;
    WritePrivateProfileStringA("ThemeSync", "SyncEnabled", syncEnabled ? "1" : "0", syncPath.c_str());
    if (writeThemeVal) {
        WritePrivateProfileStringA("ThemeSync", "Theme", overlayThemeIniName(themeId), syncPath.c_str());
        WritePrivateProfileStringA("ThemeSync", "UpdatedBy", "overlay", syncPath.c_str());
    }
    char seqBuf[24];
    snprintf(seqBuf, sizeof(seqBuf), "%d", nextSeq);
    WritePrivateProfileStringA("ThemeSync", "Seq", seqBuf, syncPath.c_str());
    g_mfg.themeSyncLastSeq = nextSeq;
    g_mfg.themeSyncLastWrite = getThemeSyncWriteTime64(syncPath);
}

static void pollSharedThemeSyncLive(uint64_t nowTick, OverlaySettings& cfg) {
    if (g_mfg.themeSyncPath.empty()) return;
    if ((nowTick - g_mfg.themeSyncLastPollTick) < 500ULL) return;
    g_mfg.themeSyncLastPollTick = nowTick;

    uint64_t wt = getThemeSyncWriteTime64(g_mfg.themeSyncPath);
    if (wt == 0 || wt == g_mfg.themeSyncLastWrite) return;
    g_mfg.themeSyncLastWrite = wt;

    int seq = (int)GetPrivateProfileIntA("ThemeSync", "Seq", 0, g_mfg.themeSyncPath.c_str());
    if (seq <= g_mfg.themeSyncLastSeq) return;
    g_mfg.themeSyncLastSeq = seq;

    bool syncEnabled = (GetPrivateProfileIntA("ThemeSync", "SyncEnabled", 1, g_mfg.themeSyncPath.c_str()) != 0);
    char thBuf[32] = {}, byBuf[32] = {};
    GetPrivateProfileStringA("ThemeSync", "Theme", "", thBuf, sizeof(thBuf), g_mfg.themeSyncPath.c_str());
    GetPrivateProfileStringA("ThemeSync", "UpdatedBy", "", byBuf, sizeof(byBuf), g_mfg.themeSyncPath.c_str());

    bool cfgUpdated = false;
    if (cfg.themeSync != syncEnabled) {
        cfg.themeSync = syncEnabled;
        g_mfg.themeSyncLastSavedEnabled = syncEnabled ? 1 : 0;
        cfgUpdated = true;
    }
    if (syncEnabled && thBuf[0] && _stricmp(byBuf, "launcher") == 0) {
        int parsed = std::clamp(parseOverlayTheme(thBuf, cfg.overlayTheme), 0, OVERLAY_THEME_COUNT - 1);
        if (parsed != cfg.overlayTheme) {
            cfg.overlayTheme = parsed;
            g_mfg.themeSyncLastSavedTheme = parsed;
            cfgUpdated = true;
        }
    }
    if (cfgUpdated) {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        g_mfg.uiCfg.themeSync = cfg.themeSync;
        g_mfg.uiCfg.overlayTheme = cfg.overlayTheme;
    }
}

static void writeIniFileSync(const std::string& iniPath, const OverlaySettings& cfg, int activeMult, int archGen) {
    if (iniPath.empty()) return;
    const DWORD attrs = GetFileAttributesA(iniPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesA(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    WritePrivateProfileStringA("Settings", "ConfigVersion", "160", iniPath.c_str());
    char buf[32];
    if (cfg.selectedMode == MODE_DFG) {
        WritePrivateProfileStringA("Settings", "FrameGenMode", "DFG", iniPath.c_str());
    } else {
        snprintf(buf, sizeof(buf), "%d", cfg.selectedMode);
        WritePrivateProfileStringA("Settings", "FrameGenMode", buf, iniPath.c_str());
    }
    snprintf(buf, sizeof(buf), "%d", activeMult);
    WritePrivateProfileStringA("Settings", "FrameGenMultiplier", buf, iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.vrrMode);
    WritePrivateProfileStringA("Settings", "AutoVrrCap", buf, iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.vrrManualHz);
    WritePrivateProfileStringA("Settings", "ManualVrrHz", buf, iniPath.c_str());
    WritePrivateProfileStringA("Settings", "DfgAuto", cfg.dfgAuto ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "DfgAdaptive", cfg.dfgAdaptive ? "1" : "0", iniPath.c_str());
    snprintf(buf, sizeof(buf), "%d", cfg.dfgTargetFps);
    WritePrivateProfileStringA("Settings", "DfgTargetFps", buf, iniPath.c_str());
    WritePrivateProfileStringA("Settings", "OverlayTheme", overlayThemeIniName(cfg.overlayTheme), iniPath.c_str());
    WritePrivateProfileStringA("Settings", "DepthAwareMfg", cfg.depthAware ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "FgGuardMfg", cfg.fgGuard ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "AntiGhostMfg", cfg.antiGhost ? "1" : "0", iniPath.c_str());
    WritePrivateProfileStringA("Settings", "QueueCut", queueCutModeName(cfg.llMode), iniPath.c_str());
    WritePrivateProfileStringA("Settings", "TearFree", g_mfg.tearFreeMailbox.load(std::memory_order_relaxed) ? "1" : "0", iniPath.c_str());
    if (archGen == 2 || archGen == 28 || archGen == 29 || archGen == 30) {
        int clampedI8 = std::clamp(cfg.rdna2Int8, 0, 3);
        snprintf(buf, sizeof(buf), "%d", clampedI8);
        WritePrivateProfileStringA("Settings", "RDNA2Int8", buf, iniPath.c_str());
        int saveSc = (clampedI8 == 3 && (cfg.neuralScale == 50 || cfg.neuralScale == 75)) ? cfg.neuralScale : 0;
        snprintf(buf, sizeof(buf), "%d", saveSc);
        WritePrivateProfileStringA("Settings", "NeuralScale", buf, iniPath.c_str());
    } else if (archGen == 3 || archGen == 5) {
        int saveSc = (cfg.neuralScale == 50 || cfg.neuralScale == 75) ? cfg.neuralScale : 100;
        snprintf(buf, sizeof(buf), "%d", saveSc);
        WritePrivateProfileStringA("Settings", "NeuralScale", buf, iniPath.c_str());
    }
    if (!g_mfg.themeSyncPath.empty()) {
        const bool themeChanged = (cfg.overlayTheme != g_mfg.themeSyncLastSavedTheme);
        const bool syncChanged  = ((cfg.themeSync ? 1 : 0) != g_mfg.themeSyncLastSavedEnabled);
        if (cfg.themeSync && (themeChanged || syncChanged)) {
            writeSharedThemeSyncIni(g_mfg.themeSyncPath, true, cfg.overlayTheme, true);
        } else if (syncChanged && !cfg.themeSync) {
            writeSharedThemeSyncIni(g_mfg.themeSyncPath, false, cfg.overlayTheme, false);
        }
        g_mfg.themeSyncLastSavedTheme = cfg.overlayTheme;
        g_mfg.themeSyncLastSavedEnabled = cfg.themeSync ? 1 : 0;
    }
}

static void flushPendingIniSave(bool force = false) {
    if (g_mfg.iniPath.empty()) return;
    if (!force) {
        if (!g_mfg.iniDirtyAtomic.load(std::memory_order_relaxed)) return;
        if (g_mfg.iniSaveInFlight.load(std::memory_order_acquire)) return;
    } else {
        for (int w = 0; w < 300 && g_mfg.iniSaveInFlight.load(std::memory_order_acquire); ++w) {
            Sleep(1);
        }
    }
    OverlaySettings cfg{};
    int activeMult = 2;
    std::string pathCopy;
    {
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        if (!g_mfg.iniDirty) {
            g_mfg.iniDirtyAtomic.store(false, std::memory_order_relaxed);
            return;
        }
        if (!force && (GetTickCount64() - g_mfg.iniDirtyAtTick) < 350ULL) return;
        cfg = g_mfg.pendingIniCfg;
        activeMult = g_mfg.pendingIniMult;
        pathCopy = g_mfg.iniPath;
        g_mfg.iniDirty = false;
        g_mfg.iniDirtyAtomic.store(false, std::memory_order_release);
    }
    const int archGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    if (force) {
        writeIniFileSync(pathCopy, cfg, activeMult, archGen);
        return;
    }
    bool expected = false;
    if (!g_mfg.iniSaveInFlight.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        // Another writer just started; re-mark dirty so it retries on next tick
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        if (!g_mfg.iniDirty) {
            g_mfg.pendingIniCfg = cfg;
            g_mfg.pendingIniMult = activeMult;
            g_mfg.iniDirty = true;
            g_mfg.iniDirtyAtomic.store(true, std::memory_order_release);
        }
        return;
    }
    struct IniSavePayload {
        std::string     iniPath;
        OverlaySettings cfg;
        int             activeMult;
        int             archGen;
    };
    IniSavePayload* pl = new IniSavePayload{std::move(pathCopy), cfg, activeMult, archGen};
    auto worker = [](LPVOID raw) -> DWORD {
        IniSavePayload* p = (IniSavePayload*)raw;
        writeIniFileSync(p->iniPath, p->cfg, p->activeMult, p->archGen);
        delete p;
        g_mfg.iniSaveInFlight.store(false, std::memory_order_release);
        return 0;
    };
    HANDLE h = CreateThread(nullptr, 0, worker, pl, 0, nullptr);
    if (h) {
        CloseHandle(h);
    } else {
        writeIniFileSync(pl->iniPath, pl->cfg, pl->activeMult, pl->archGen);
        delete pl;
        g_mfg.iniSaveInFlight.store(false, std::memory_order_release);
    }
}

static void saveSettingsToIni(const OverlaySettings& cfg, int activeMult, bool multChanged) {
    g_mfg.vrrNextProxyQpc = 0;
    g_mfg.haveRealTarget = false;
    g_mfg.vrrMode = cfg.vrrMode;
    g_mfg.atomicSelectedMode.store(cfg.selectedMode, std::memory_order_release);
    const bool prevDepth = g_mfg.depthAwareLive.exchange(cfg.depthAware, std::memory_order_acq_rel);
    const bool prevGuard = g_mfg.fgGuardLive.exchange(cfg.fgGuard, std::memory_order_acq_rel);
    if ((prevDepth || prevGuard) && !cfg.depthAware && !cfg.fgGuard) {
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
    }
    g_mfg.antiGhostLive.store(cfg.antiGhost, std::memory_order_release);
    g_mfg.tele.onMfgQualityFlags(cfg.depthAware, cfg.fgGuard);
    if (multChanged) {
        g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
        upgradePacerReset(1);
        g_mfg.diagPresentLogsLeft.store(16, std::memory_order_release);
    }
    const int archGen = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    if (archGen == 2 || archGen == 28 || archGen == 29 || archGen == 30) {
        int clampedI8 = std::clamp(cfg.rdna2Int8, 0, 3);
        int saveSc = (clampedI8 == 3 && (cfg.neuralScale == 50 || cfg.neuralScale == 75)) ? cfg.neuralScale : 0;
        g_mfg.desiredRdna2Profile.store(clampedI8, std::memory_order_release);
        g_mfg.desiredNeuralScale.store(saveSc, std::memory_order_release);
        g_mfg.hotSwapPending.store(true, std::memory_order_release);
    } else if (archGen == 3 || archGen == 5) {
        int saveSc = (cfg.neuralScale == 50 || cfg.neuralScale == 75) ? cfg.neuralScale : 100;
        g_mfg.desiredNeuralScale.store(saveSc, std::memory_order_release);
        g_mfg.hotSwapPending.store(true, std::memory_order_release);
    }
    if (!g_mfg.iniPath.empty()) {
        std::lock_guard<std::mutex> ilk(g_mfg.iniSaveMtx);
        g_mfg.pendingIniCfg = cfg;
        g_mfg.pendingIniMult = activeMult;
        g_mfg.iniDirty = true;
        g_mfg.iniDirtyAtTick = GetTickCount64();
        g_mfg.iniDirtyAtomic.store(true, std::memory_order_release);
    }

    if (g_mfg.log) {
        const char* vrrStr = (cfg.vrrMode == VRR_AUTO) ? "AUTO" : (cfg.vrrMode == VRR_OFF ? "OFF" : "MANUAL");
        char modeStr[16];
        if (cfg.selectedMode == MODE_DFG) snprintf(modeStr, sizeof(modeStr), "DFG");
        else snprintf(modeStr, sizeof(modeStr), "%dX", cfg.selectedMode);
        char activeStr[24];
        if (cfg.selectedMode == MODE_DFG && cfg.dfgAdaptive) {
            const float lr = g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed);
            if (lr >= 1.0f) snprintf(activeStr, sizeof(activeStr), "ADAPT:%.2fx", lr);
            else            snprintf(activeStr, sizeof(activeStr), "ADAPT");
        } else {
            snprintf(activeStr, sizeof(activeStr), "%dx", activeMult);
        }
        g_mfg.tele.setAntiGhost(cfg.antiGhost);
        g_mfg.log("[RDNA-MLFG] MFG: Settings saved -> Mode=%s (active=%s) VrrMode=%s(%d) ManualHz=%d DfgAuto=%d DfgAdaptive=%d DfgTarget=%d RDNA2Int8=%d NeuralScale=%d DepthAware=%d FgGuard=%d AntiGhost=%d Theme=%s\n",
            modeStr, activeStr, vrrStr, cfg.vrrMode, cfg.vrrManualHz, cfg.dfgAuto ? 1 : 0, cfg.dfgAdaptive ? 1 : 0, cfg.dfgTargetFps, cfg.rdna2Int8, cfg.neuralScale, cfg.depthAware ? 1 : 0, cfg.fgGuard ? 1 : 0, cfg.antiGhost ? 1 : 0, overlayThemeIniName(cfg.overlayTheme));
    }
}

static void drainRetiredExtraTexturesLocked(bool releaseAll) {
    if (g_mfg.extraRetired.empty()) return;
    if (releaseAll) {
        for (auto& r : g_mfg.extraRetired) {
            if (r.res) r.res->Release();
        }
        g_mfg.extraRetired.clear();
        return;
    }
    const uint64_t curSeq = g_mfg.writeSlotSeq.load(std::memory_order_acquire);
    const uint64_t nowTick = GetTickCount64();
    const bool overCap = (g_mfg.extraRetired.size() > 64u);
    size_t writeIdx = 0;
    for (size_t i = 0; i < g_mfg.extraRetired.size(); ++i) {
        auto& r = g_mfg.extraRetired[i];
        const bool agedOut = (curSeq >= r.retireSeq + 16ULL) && (nowTick >= r.retireTick + 500ULL);
        const bool capDrop = overCap && (i < g_mfg.extraRetired.size() / 2u) && (curSeq >= r.retireSeq + 8ULL);
        if (agedOut || capDrop) {
            if (r.res) r.res->Release();
        } else {
            g_mfg.extraRetired[writeIdx++] = r;
        }
    }
    g_mfg.extraRetired.resize(writeIdx);
}

static void releaseExtraTextures(bool deferRelease = false) {
    const uint64_t retireSeq = g_mfg.writeSlotSeq.load(std::memory_order_acquire);
    const uint64_t retireTick = GetTickCount64();
    auto disposeRes = [&](ID3D12Resource*& res) {
        if (!res) return;
        if (deferRelease) {
            g_mfg.extraRetired.push_back({ res, retireSeq, retireTick });
        } else {
            res->Release();
        }
        res = nullptr;
    };
    for (int s = 0; s < RING_SLOTS; s++) {
        for (int i = 0; i < MAX_EXTRA_FRAMES; i++) {
            disposeRes(g_mfg.extraRing[s][i]);
        }
        disposeRes(g_mfg.g0RawRing[s]);
        g_mfg.g0RawFilled[s].store(false, std::memory_order_release);
    }
    disposeRes(g_mfg.hudTex);
    if (!deferRelease) {
        drainRetiredExtraTexturesLocked(true);
    }
    g_mfg.hudDescLayers = 0;
    g_mfg.extraUavCapable = false;
    g_mfg.hudRawUavCapable = false;
    g_mfg.extraLayersAlloc = 0;
    g_mfg.extraW = g_mfg.extraH = 0;
    g_mfg.extraFmt = DXGI_FORMAT_UNKNOWN;
    g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
    g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
}

static void drainPresentQueueGpu() {
    if (g_mfg.fence && g_mfg.presentQueue && g_mfg.fenceEv) {
        g_mfg.presentQueue->Signal(g_mfg.fence, ++g_mfg.fenceVal);
        if (g_mfg.fence->GetCompletedValue() < g_mfg.fenceVal) {
            g_mfg.fence->SetEventOnCompletion(g_mfg.fenceVal, g_mfg.fenceEv);
            WaitForSingleObject(g_mfg.fenceEv, 1000);
        }
    }
}

static void stopDiagProbes() {
    if (g_mfg.diagGpuThread) {
        g_mfg.diagGpuStop.store(true, std::memory_order_seq_cst);
        if (g_mfg.diagGpuEvt) SetEvent(g_mfg.diagGpuEvt);
        WaitForSingleObject(g_mfg.diagGpuThread, 1000);
        CloseHandle(g_mfg.diagGpuThread);
        g_mfg.diagGpuThread = nullptr;
    }
    if (g_mfg.diagGpuEvt)   { CloseHandle(g_mfg.diagGpuEvt); g_mfg.diagGpuEvt = nullptr; }
    if (g_mfg.diagGpuFence) { g_mfg.diagGpuFence->Release(); g_mfg.diagGpuFence = nullptr; }
    g_mfg.diagGpuFenceSeq = 0;
    g_mfg.diagGpuWrite.store(0, std::memory_order_release);
    g_mfg.diagGpuRead.store(0, std::memory_order_release);
    g_mfg.diagGpuStop.store(false, std::memory_order_release);
    if (g_mfg.diagPixBuf)   { g_mfg.diagPixBuf->Release(); g_mfg.diagPixBuf = nullptr; }
    g_mfg.diagPixFenceVal = 0;
    g_mfg.diagPixPhase = 0;
    g_mfg.diagPixHaveG1 = false;
    g_mfg.diagPixHaveRaw = false;
    // Note: Keep diagInsp* alive across ResizeBuffers because an in-flight Async Compute CL may
    // still reference them; safely released in finishDestroyContext() after GPU drain.
}

static void releaseDiagInspectorLocked() {
    if (g_mfg.diagInspPso) { g_mfg.diagInspPso->Release(); g_mfg.diagInspPso = nullptr; }
    if (g_mfg.diagInspRs)  { g_mfg.diagInspRs->Release();  g_mfg.diagInspRs = nullptr; }
    if (g_mfg.diagInspGpu) { g_mfg.diagInspGpu->Release(); g_mfg.diagInspGpu = nullptr; }
    if (g_mfg.diagInspRb)  { g_mfg.diagInspRb->Release();  g_mfg.diagInspRb = nullptr; }
    g_mfg.diagInspDev = nullptr;
    g_mfg.diagInspPending = false;
    g_mfg.diagInspSeq = 0;
    g_mfg.diagInspLastDispatchSeq = 0;
}

static void releasePresentGpuResources() {
    drainPresentQueueGpu();
    stopDiagProbes();
    if (g_mfg.fifoSyncBuf) { g_mfg.fifoSyncBuf->Release(); g_mfg.fifoSyncBuf = nullptr; }
    g_mfg.fifoSyncFenceVal = 0;
    g_mfg.fifoSyncPending = false;
    g_mfg.fifoSyncFullScan = false;
    g_mfg.fifoSyncCapturedFull = false;
    g_mfg.fifoSyncFmt = DXGI_FORMAT_UNKNOWN;
    g_mfg.fifoSyncCurSlot = -1;
    g_mfg.fifoSyncValidMask = 0;
    g_mfg.fifoSyncCooldown = 0;
    g_mfg.fifoSyncCaptureEpoch = 0;
    g_mfg.overlay.releaseGpu();
    // NOTE: Do NOT release g_mfg.tele.gpuTs here during ResizeBuffers — the 256 B device-level
    // timestamp heap/readback is SwapChain/resolution-independent and may still be referenced by
    // an in-flight Async Compute MLFG command list! It is safely released in finishDestroyContext().
    releaseExtraTextures();
    {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        g_mfg.presentQueueFifo.clear();
        g_mfg.fifoEpoch++;
        g_mfg.phaseSkipNextGen = false;
        g_mfg.phaseSkipIsRollback = false;
        g_mfg.phaseInvertStreak = 0;
    }
    g_mfg.lastRealFramePresentQpc.store(0, std::memory_order_release);
    if (g_mfg.deferredRealSaveTex) {
        g_mfg.deferredRealSaveTex->Release();
        g_mfg.deferredRealSaveTex = nullptr;
    }
    g_mfg.deferredRealSaveW = 0;
    g_mfg.deferredRealSaveH = 0;
    g_mfg.deferredRealSaveFmt = DXGI_FORMAT_UNKNOWN;
    g_mfg.deferredBurst.active = false;
    g_mfg.deferredBurst.al2Ext = nullptr;
    g_mfg.deferredBurst.al2IsNonNative = false;
    g_mfg.adaptSwallowNextCase2 = false;
    g_mfg.adaptPhase = 0.0;
    g_mfg.adaptLastT = 1.0;
    g_mfg.adaptRatioSeeded = false;
    g_mfg.emaGameBaseDtSeeded.store(false, std::memory_order_release);
    g_mfg.emaGameBaseDtMs.store(12.0, std::memory_order_relaxed);
    g_mfg.dispEmaBaseDtMs = 12.0;
    g_mfg.pacerPrevAdaptK = 2;
    g_mfg.pacerPrevAdaptD1T = -1;
    g_mfg.pacerPrevAdaptStepT = 0;
    g_mfg.emaOrigProxyMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.lastDeferredC2DeltaMs = 0.0;
    g_mfg.pacerPrevQpc = 0;
    g_mfg.pacerRingIdx = 0;
    g_mfg.pacerRingCount = 0;
    g_mfg.pacerLastMult = 0;
    g_mfg.pacerPrevWasDeferred = false;
    g_mfg.lastRealWasDeferred = false;
    g_mfg.deferredAmdDeltaTicks.store(0, std::memory_order_release);
    g_mfg.pacerLastBaseT = 0;
    g_mfg.pacerLastNetPhaseShiftT = 0;
    g_mfg.pacerDecayStreak = 0;
    g_mfg.pacerHitchStreak = 0;
    g_mfg.emaHitchStreak = 0;
    g_mfg.emaG0GpuLagMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.emaG1GpuLagMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.ema2xG0LateMs.store(0.0f, std::memory_order_relaxed);
    g_mfg.last2xG0PresentQpc = 0;
    g_mfg.last2xDtR2G0Ms = 0.0;
    g_mfg.haveRealTarget = false;
    g_mfg.realPresentTargetQpc = 0;
    g_mfg.realPresentMaxWaitMs = 0.0;
    g_mfg.lastOutPresentQpc = 0;
    g_mfg.prevOutPresentDtMs = 0.0f;
    g_mfg.cachedBbValid = false;
    g_mfg.lastSeenDispatchSeq.store(g_mfg.dispatchedFrameSeq.load(std::memory_order_acquire), std::memory_order_release);
    g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
    g_mfg.directCopyTrackerActive.store(false, std::memory_order_release);
    g_mfg.directPrevG0Qpc = 0;
    g_mfg.directPrevRealBaseQpc = 0;
    g_mfg.directG0RingIdx = 0;
    g_mfg.directG0RingCount = 0;
    g_mfg.directHaveRealTarget = false;
    g_mfg.directRealTargetQpc = 0;
    g_mfg.directRealMaxWaitMs = 0.0;
    g_mfg.directPrevRealTickQpc = 0;
    g_mfg.directVrrNextQpc = 0;
    g_mfg.directFmtWarnLogged = false;
}

static void unhookDirectQueueLocked() {
    if (g_mfg.hookedDirectQueueVt) {
        auto origFn = g_mfg.origDirectQueueExecCl.load(std::memory_order_acquire);
        DWORD oldP = 0;
        if (origFn && VirtualProtect(&g_mfg.hookedDirectQueueVt[10], sizeof(void*), PAGE_READWRITE, &oldP)) {
            InterlockedExchangePointer(&g_mfg.hookedDirectQueueVt[10], (void*)origFn);
            VirtualProtect(&g_mfg.hookedDirectQueueVt[10], sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedDirectQueueVt = nullptr;
    }
}

static void unhookSwapChainsLocked() {
    unhookDirectQueueLocked();
    g_mfg.lateAttachedPresentQueue.store(false, std::memory_order_release);
    if (g_mfg.hookedProxyVt) {
        DWORD oldP = 0;
        if (VirtualProtect(g_mfg.hookedProxyVt, 24 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            if (g_mfg.origProxyPresent)  InterlockedExchangePointer(&g_mfg.hookedProxyVt[8],  (void*)g_mfg.origProxyPresent);
            if (g_mfg.origProxyPresent1) InterlockedExchangePointer(&g_mfg.hookedProxyVt[22], (void*)g_mfg.origProxyPresent1);
            VirtualProtect(g_mfg.hookedProxyVt, 24 * sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedProxyVt = nullptr;
    }
    if (g_mfg.hookedRealVt) {
        DWORD oldP = 0;
        if (VirtualProtect(g_mfg.hookedRealVt, 42 * sizeof(void*), PAGE_READWRITE, &oldP)) {
            if (g_mfg.origPresent)        InterlockedExchangePointer(&g_mfg.hookedRealVt[8],  (void*)g_mfg.origPresent);
            if (g_mfg.origResizeBuffers)  InterlockedExchangePointer(&g_mfg.hookedRealVt[13], (void*)g_mfg.origResizeBuffers);
            if (g_mfg.origPresent1)       InterlockedExchangePointer(&g_mfg.hookedRealVt[22], (void*)g_mfg.origPresent1);
            if (g_mfg.origSetMaxLatency)  InterlockedExchangePointer(&g_mfg.hookedRealVt[31], (void*)g_mfg.origSetMaxLatency);
            if (g_mfg.origResizeBuffers1) InterlockedExchangePointer(&g_mfg.hookedRealVt[39], (void*)g_mfg.origResizeBuffers1);
            VirtualProtect(g_mfg.hookedRealVt, 42 * sizeof(void*), oldP, &oldP);
        }
        g_mfg.hookedRealVt = nullptr;
    }
}

static void waitForActiveRealPresentsZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while (g_mfg.activeRealPresents.load(std::memory_order_seq_cst) > 0 &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static void waitForActivePresentsZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while ((g_mfg.activeRealPresents.load(std::memory_order_seq_cst) > 0 ||
            g_mfg.activeProxyPresents.load(std::memory_order_seq_cst) > 0 ||
            g_mfg.activeMfgDispatches.load(std::memory_order_seq_cst) > 0) &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static void waitForActiveDispatchesZero(DWORD maxMs) {
    uint64_t deadline = GetTickCount64() + maxMs;
    while (g_mfg.activeMfgDispatches.load(std::memory_order_seq_cst) > 0 &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

static inline bool isDepthAwareWanted() {
    return g_mfg.depthAwareLive.load(std::memory_order_acquire);
}

static inline bool isFgGuardWanted() {
    return g_mfg.fgGuardLive.load(std::memory_order_acquire);
}
static inline bool isAnyDepthConsumerWanted() {
    return isDepthAwareWanted() || isFgGuardWanted();
}
static inline bool isAntiGhostWanted() {
    return g_mfg.antiGhostLive.load(std::memory_order_acquire);
}

static void onFgCreateFlags(uint32_t fgFlags) {
    g_mfg.fgCreateFlags.store(fgFlags, std::memory_order_release);
}
static inline uint32_t getFgCreateFlags() {
    return g_mfg.fgCreateFlags.load(std::memory_order_acquire);
}

static void clearDepthRingMetaLocked() {
    g_mfg.depthValidFrames.store(0, std::memory_order_release);
    g_mfg.depthCurSlot.store(-1, std::memory_order_release);
    g_mfg.depthPrevSlot.store(-1, std::memory_order_release);
    g_mfg.depthLastPrepFrameId = 0;
    for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
        g_mfg.depthSlotFrameId[i] = 0;
        g_mfg.depthSlotPrevFrameId[i] = 0;
        g_mfg.depthSlotPrevIdx[i] = -1;
        g_mfg.depthSlotReset[i] = false;
        g_mfg.depthSlotValid[i] = false;
    }
}

static void drainRetiredDepthTexturesLocked(bool releaseAll) {
    if (g_mfg.depthRetired.empty()) return;
    if (releaseAll) {
        for (auto& r : g_mfg.depthRetired) {
            if (r.res) r.res->Release();
        }
        g_mfg.depthRetired.clear();
        return;
    }
    const uint64_t curSeq = g_mfg.depthFrameSeq;
    const uint64_t nowTick = GetTickCount64();
    const bool overCap = (g_mfg.depthRetired.size() > 32u);
    size_t writeIdx = 0;
    for (size_t i = 0; i < g_mfg.depthRetired.size(); ++i) {
        auto& r = g_mfg.depthRetired[i];
        const bool agedOut = (curSeq >= r.retireSeq + 16ULL) && (nowTick >= r.retireTick + 500ULL);
        const bool capDrop = overCap && (i < g_mfg.depthRetired.size() / 2u) && (curSeq >= r.retireSeq + 8ULL);
        if (agedOut || capDrop) {
            if (r.res) r.res->Release();
        } else {
            g_mfg.depthRetired[writeIdx++] = r;
        }
    }
    g_mfg.depthRetired.resize(writeIdx);
}

static void releaseDepthCaptureResources() {
    g_mfg.depthTeardownCancel.store(true, std::memory_order_release);
    HANDLE prewarmH = g_mfg.depthPrewarmThread.exchange(nullptr, std::memory_order_acq_rel);
    if (prewarmH) {
        WaitForSingleObject(prewarmH, 2000);
        CloseHandle(prewarmH);
    }
    std::lock_guard<std::mutex> lk(g_mfg.depthMtx);
    clearDepthRingMetaLocked();
    drainRetiredDepthTexturesLocked(true);
    for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
        if (g_mfg.depthRing[i]) { g_mfg.depthRing[i]->Release(); g_mfg.depthRing[i] = nullptr; }
    }
    if (g_mfg.depthPso)     { g_mfg.depthPso->Release();     g_mfg.depthPso = nullptr; }
    if (g_mfg.depthRootSig) { g_mfg.depthRootSig->Release(); g_mfg.depthRootSig = nullptr; }
    if (g_mfg.depthHeap)    { g_mfg.depthHeap->Release();    g_mfg.depthHeap = nullptr; }
    g_mfg.depthDev = nullptr;
    g_mfg.depthDescInc = 0;
    g_mfg.depthW = 0;
    g_mfg.depthH = 0;
    g_mfg.depthSliceSeq = 0;
    g_mfg.depthWriteSeq = 0;
    g_mfg.depthFrameSeq = 0;
    g_mfg.depthCaptureFailed.store(false, std::memory_order_release);
    g_mfg.depthTeardownCancel.store(false, std::memory_order_release);
    g_mfg.depthCaptureLogged = false;
    g_mfg.depthMultiLogged = false;
}

static DXGI_FORMAT depthResourceToSrvFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_TYPELESS:
            return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R16_FLOAT:
            return DXGI_FORMAT_R16_FLOAT;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

static D3D12_RESOURCE_STATES ffxStateToD3d12State(uint32_t s) {
    switch (s) {
        case 0x001u: return D3D12_RESOURCE_STATE_COMMON;
        case 0x002u: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        case 0x004u: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        case 0x008u: return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        case 0x00Cu: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        case 0x010u: return D3D12_RESOURCE_STATE_COPY_SOURCE;
        case 0x020u: return D3D12_RESOURCE_STATE_COPY_DEST;
        case 0x014u: return D3D12_RESOURCE_STATE_GENERIC_READ;
        case 0x040u: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        case 0x080u: return D3D12_RESOURCE_STATE_PRESENT;
        case 0x100u: return D3D12_RESOURCE_STATE_RENDER_TARGET;
        case 0x200u: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
        default:     return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
}

static const char kDepthLinHlsl[] = R"(
cbuffer DepthLinCB : register(b0) {
    uint  capW;
    uint  capH;
    float zNear;
    float zFar;
    uint  flags; // bit0=inverted, bit1=infinite
    uint  _pad;
};
Texture2D<float>     g_rawDepth : register(t0);
RWTexture2D<float2>  g_outLogZ  : register(u0);
float toLogZ(int2 c, int2 maxC) {
    float zRaw = saturate(g_rawDepth.Load(int3(clamp(c, int2(0, 0), maxC), 0)));
    float dInv = ((flags & 1u) != 0u) ? zRaw : (1.0f - zRaw);
    float zLin;
    if ((flags & 2u) != 0u) {
        zLin = zNear / max(dInv, 1e-6f);
    } else {
        zLin = (zNear * zFar) / max(zNear + dInv * (zFar - zNear), 1e-6f);
    }
    return log2(clamp(zLin, 1e-3f, 60000.0f));
}
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= capW || dtid.y >= capH) return;
    int2 maxC = int2((int)capW - 1, (int)capH - 1);
    int2 p = int2(dtid.xy);
    float zC = toLogZ(p, maxC);
    float zN = min(zC, min(
        min(min(toLogZ(p + int2(1, 0), maxC), toLogZ(p + int2(-1, 0), maxC)),
            min(toLogZ(p + int2(0, 1), maxC), toLogZ(p + int2(0, -1), maxC))),
        min(min(toLogZ(p + int2(1, 1), maxC), toLogZ(p + int2(-1, 1), maxC)),
            min(toLogZ(p + int2(1, -1), maxC), toLogZ(p + int2(-1, -1), maxC)))));
    g_outLogZ[dtid.xy] = float2(zC, zN);
}
)";

static bool ensureDepthCapturePipelineLocked(ID3D12Device* dev, uint32_t w, uint32_t h) {
    if (!dev || g_mfg.depthCaptureFailed.load(std::memory_order_acquire)) return false;
    if (g_mfg.depthDev != dev) {
        drainRetiredDepthTexturesLocked(true);
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (g_mfg.depthRing[i]) { g_mfg.depthRing[i]->Release(); g_mfg.depthRing[i] = nullptr; }
        }
        if (g_mfg.depthPso)     { g_mfg.depthPso->Release();     g_mfg.depthPso = nullptr; }
        if (g_mfg.depthRootSig) { g_mfg.depthRootSig->Release(); g_mfg.depthRootSig = nullptr; }
        if (g_mfg.depthHeap)    { g_mfg.depthHeap->Release();    g_mfg.depthHeap = nullptr; }
        g_mfg.depthW = 0; g_mfg.depthH = 0;
        clearDepthRingMetaLocked();
        g_mfg.depthDev = dev;
    }
    if (!g_mfg.depthPso || !g_mfg.depthRootSig || !g_mfg.depthHeap) {
        using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                                LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
        auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
        if (!pCompile) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        ID3DBlob* cs = nullptr; ID3DBlob* err = nullptr;
        HRESULT hr = pCompile(kDepthLinHlsl, sizeof(kDepthLinHlsl) - 1, "noexcuse_depthlin", nullptr, nullptr,
                              "main", "cs_5_0", (1u << 15), 0, &cs, &err);
        if (err) {
            if (FAILED(hr) && g_mfg.log) g_mfg.log("[RDNA-MLFG] DEPTH-AWARE compile err: %s\n", (const char*)err->GetBufferPointer());
            err->Release();
        }
        if (FAILED(hr) || !cs) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 1;
        ranges[0].BaseShaderRegister = 0;
        ranges[0].OffsetInDescriptorsFromTableStart = 0;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = 1;
        ranges[1].BaseShaderRegister = 0;
        ranges[1].OffsetInDescriptorsFromTableStart = 1;

        D3D12_ROOT_PARAMETER rp[2] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp[0].Constants = {0, 0, 6};
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[1].DescriptorTable = {2, ranges};
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob* sig = nullptr; ID3DBlob* serr = nullptr;
        hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &serr);
        if (serr) serr->Release();
        if (FAILED(hr) || !sig) { cs->Release(); g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }
        hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.depthRootSig));
        sig->Release();
        if (FAILED(hr) || !g_mfg.depthRootSig) { cs->Release(); g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_mfg.depthRootSig;
        pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.depthPso));
        cs->Release();
        if (FAILED(hr) || !g_mfg.depthPso) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 16 * 2; // 16 rotating slices x (t0 rawDepth, u0 outLogZ)
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_mfg.depthHeap));
        if (FAILED(hr) || !g_mfg.depthHeap) { g_mfg.depthCaptureFailed.store(true, std::memory_order_release); return false; }
        g_mfg.depthDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (w == 0u || h == 0u) return true;
    drainRetiredDepthTexturesLocked(false);
    if (g_mfg.depthW != w || g_mfg.depthH != h || !g_mfg.depthRing[0]) {
        const uint32_t prevW = g_mfg.depthW;
        const uint32_t prevH = g_mfg.depthH;
        clearDepthRingMetaLocked();
        // Defer Release() of previous depthRing textures so in-flight Direct (kDepthLinHlsl)
        // and Async Compute (pass190_multi t8/t9) command lists NEVER hit an unmapped GPU VA / TDR!
        const uint64_t retireTick = GetTickCount64();
        uint32_t retiredCnt = 0;
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (g_mfg.depthRing[i]) {
                g_mfg.depthRetired.push_back({ g_mfg.depthRing[i], g_mfg.depthFrameSeq, retireTick });
                g_mfg.depthRing[i] = nullptr;
                retiredCnt++;
            }
        }
        if (retiredCnt > 0 && prevW > 0 && prevH > 0 && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: Resolution changed %ux%u -> %ux%u (deferred release %u buffers)\n",
                prevW, prevH, w, h, retiredCnt);
        }
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC td = {};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16G16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.depthRing[i])))) {
                for (int j = 0; j < i; ++j) { g_mfg.depthRing[j]->Release(); g_mfg.depthRing[j] = nullptr; }
                g_mfg.depthW = 0;
                g_mfg.depthH = 0;
                g_mfg.depthCaptureFailed.store(true, std::memory_order_release);
                return false;
            }
        }
        g_mfg.depthW = w;
        g_mfg.depthH = h;
    }
    return true;
}

static std::atomic<bool> g_depthPrewarmInFlight{false};

static DWORD WINAPI depthPrewarmThreadProc(LPVOID param) {
    auto* dev = reinterpret_cast<ID3D12Device*>(param);
    if (dev) {
        if (!g_mfg.depthTeardownCancel.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lk(g_mfg.depthMtx);
            if (!g_mfg.depthTeardownCancel.load(std::memory_order_acquire)) {
                ensureDepthCapturePipelineLocked(dev, 0u, 0u);
            }
        }
        dev->Release();
    }
    g_depthPrewarmInFlight.store(false, std::memory_order_release);
    return 0;
}

static void launchDepthPrewarmAsync(ID3D12Device* dev) {
    if (!dev || g_mfg.depthCaptureFailed.load(std::memory_order_acquire) ||
        g_mfg.depthTeardownCancel.load(std::memory_order_acquire)) return;
    if (g_depthPrewarmInFlight.exchange(true, std::memory_order_acq_rel)) return;
    dev->AddRef();
    HANDLE h = CreateThread(nullptr, 0, depthPrewarmThreadProc, dev, 0, nullptr);
    if (h) {
        HANDLE prev = g_mfg.depthPrewarmThread.exchange(h, std::memory_order_acq_rel);
        if (prev) CloseHandle(prev);
    } else {
        dev->Release();
        g_depthPrewarmInFlight.store(false, std::memory_order_release);
    }
}

static void onPrepareDispatchDepth(const void* prepDesc) {
    if (!prepDesc || !isAnyDepthConsumerWanted() || g_mfg.depthCaptureFailed.load(std::memory_order_acquire)) return;

    const uint8_t* pr = (const uint8_t*)prepDesc;
    const uint64_t prepFrameId = *(const uint64_t*)(pr + 16);
    auto* cl = *(ID3D12GraphicsCommandList* const*)(pr + 32);
    const uint32_t renderW = *(const uint32_t*)(pr + 40);
    const uint32_t renderH = *(const uint32_t*)(pr + 44);
    const bool reset = (pr[68] != 0);
    const float rawNear = *(const float*)(pr + 72);
    const float rawFar  = *(const float*)(pr + 76);
    auto* depthRes = *(ID3D12Resource* const*)(pr + 88);
    const uint32_t depthFfxState = *(const uint32_t*)(pr + 128);
    if (!cl || !depthRes || renderW < 64u || renderH < 64u) return;

    D3D12_RESOURCE_DESC rd = depthRes->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.SampleDesc.Count != 1 ||
        (rd.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
        return;
    }
    const DXGI_FORMAT srvFmt = depthResourceToSrvFormat(rd.Format);
    if (srvFmt == DXGI_FORMAT_UNKNOWN) {
        if (!g_mfg.depthCaptureLogged && g_mfg.log) {
            g_mfg.depthCaptureLogged = true;
            g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: unsupported depth format=%d -> silent fallback to calcPerspOcc\n", (int)rd.Format);
        }
        g_mfg.depthValidFrames.store(0, std::memory_order_release);
        return;
    }
    const uint32_t capW = std::min<uint32_t>(renderW, (uint32_t)rd.Width);
    const uint32_t capH = std::min<uint32_t>(renderH, rd.Height);
    if (capW < 64u || capH < 64u) return;

    ID3D12Device* dev = nullptr;
    if (FAILED(depthRes->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return;
    // Never block the game render thread with synchronous D3DCompile on the first Depth-Aware frame:
    // compile kDepthLinHlsl asynchronously and skip capture for the 1-2 frames until depthPso is ready.
    {
        std::unique_lock<std::mutex> tryLk(g_mfg.depthMtx, std::try_to_lock);
        if (!tryLk.owns_lock() || g_mfg.depthDev != dev || !g_mfg.depthPso) {
            if (tryLk.owns_lock()) tryLk.unlock();
            launchDepthPrewarmAsync(dev);
            dev->Release();
            return;
        }
    }

    std::lock_guard<std::mutex> lk(g_mfg.depthMtx);
    g_mfg.depthFrameSeq++;
    if (!ensureDepthCapturePipelineLocked(dev, capW, capH)) {
        dev->Release();
        return;
    }

    const uint32_t fgFlags = g_mfg.fgCreateFlags.load(std::memory_order_acquire);
    const bool inverted = ((fgFlags & 0x8u) != 0u);
    float zNear = (std::isfinite(rawNear) && rawNear > 1e-5f) ? rawNear : 0.1f;
    float zFar  = (std::isfinite(rawFar)  && rawFar  > 1e-5f) ? rawFar  : 10000.0f;
    if (zNear > zFar) std::swap(zNear, zFar);
    const bool infinite = ((fgFlags & 0x10u) != 0u) || (zFar <= zNear * 1.01f) || (zFar > 1e8f);

    const int writeSlot = (int)((g_mfg.depthWriteSeq++) % (uint32_t)EngineState::DEPTH_RING_SLOTS);
    ID3D12Resource* outTex = g_mfg.depthRing[writeSlot];
    const uint32_t slice = (g_mfg.depthSliceSeq++) & 15u;
    const SIZE_T sliceCpu = g_mfg.depthHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(slice * 2u) * g_mfg.depthDescInc;
    const UINT64 sliceGpu = g_mfg.depthHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(slice * 2u) * g_mfg.depthDescInc;

    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = srvFmt;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(depthRes, &sv, {sliceCpu});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
    uv.Format = DXGI_FORMAT_R16G16_FLOAT;
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(outTex, nullptr, &uv, {sliceCpu + g_mfg.depthDescInc});

    const D3D12_RESOURCE_STATES origState = ffxStateToD3d12State(depthFfxState);
    const bool needDepthTrans = ((origState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0);

    D3D12_RESOURCE_BARRIER bIn[2] = {};
    UINT nIn = 0;
    if (needDepthTrans) {
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nIn++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, origState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    }
    bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bIn[nIn++].Transition = {outTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    cl->ResourceBarrier(nIn, bIn);

    ID3D12DescriptorHeap* heaps[1] = { g_mfg.depthHeap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(g_mfg.depthRootSig);
    cl->SetPipelineState(g_mfg.depthPso);
    uint32_t nearBits = 0, farBits = 0;
    memcpy(&nearBits, &zNear, sizeof(nearBits));
    memcpy(&farBits,  &zFar,  sizeof(farBits));
    const uint32_t linFlags = (inverted ? 1u : 0u) | (infinite ? 2u : 0u);
    const uint32_t consts[6] = {capW, capH, nearBits, farBits, linFlags, 0u};
    cl->SetComputeRoot32BitConstants(0, 6, consts, 0);
    cl->SetComputeRootDescriptorTable(1, {sliceGpu});
    cl->Dispatch((capW + 7u) / 8u, (capH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER bOut[2] = {};
    UINT nOut = 0;
    bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bOut[nOut++].Transition = {outTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
    if (needDepthTrans) {
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[nOut++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, origState};
    }
    cl->ResourceBarrier(nOut, bOut);

    const int prevCur = g_mfg.depthCurSlot.load(std::memory_order_relaxed);
    const uint64_t prevFid = (prevCur >= 0 && prevCur < EngineState::DEPTH_RING_SLOTS && g_mfg.depthSlotValid[prevCur])
        ? g_mfg.depthSlotFrameId[prevCur] : 0ULL;
    g_mfg.depthSlotFrameId[writeSlot]     = prepFrameId;
    g_mfg.depthSlotPrevFrameId[writeSlot] = prevFid;
    g_mfg.depthSlotPrevIdx[writeSlot]     = reset ? -1 : prevCur;
    g_mfg.depthSlotReset[writeSlot]       = reset;
    g_mfg.depthSlotValid[writeSlot]       = true;
    g_mfg.depthLastPrepFrameId            = prepFrameId;
    g_mfg.depthPrevSlot.store(prevCur, std::memory_order_release);
    g_mfg.depthCurSlot.store(writeSlot, std::memory_order_release);
    const int prevValid = g_mfg.depthValidFrames.load(std::memory_order_relaxed);
    g_mfg.depthValidFrames.store(reset ? 1 : std::min(prevValid + 1, 2), std::memory_order_release);

    if (!g_mfg.depthCaptureLogged && g_mfg.log) {
        g_mfg.depthCaptureLogged = true;
        char farBuf[32];
        if (infinite || !std::isfinite(zFar) || zFar > 1e12f) snprintf(farBuf, sizeof(farBuf), "INF");
        else snprintf(farBuf, sizeof(farBuf), "%.1f", zFar);
        g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: ACTIVE (Z-buffer capture %ux%u fmt=%d->srv=%d ffxState=0x%X inv=%d inf=%d near=%.3f far=%s)\n",
            capW, capH, (int)rd.Format, (int)srvFmt, depthFfxState, inverted ? 1 : 0, infinite ? 1 : 0, zNear, farBuf);
    }
    dev->Release();
}

static void releaseAllPresentObjects() {
    releaseDepthCaptureResources();
    g_mfg.overlay.detachInputBlocker();
    releasePresentGpuResources();
    g_mfg.tele.releaseGpu(/*releaseTs=*/g_mfg.ctxPsos.empty());
    g_mfg.lastFgDevice.store(nullptr, std::memory_order_release);
    if (g_mfg.hudPso)     { g_mfg.hudPso->Release();     g_mfg.hudPso = nullptr; }
    if (g_mfg.hudRootSig) { g_mfg.hudRootSig->Release(); g_mfg.hudRootSig = nullptr; }
    if (g_mfg.hudHeap)    { g_mfg.hudHeap->Release();    g_mfg.hudHeap = nullptr; }
    g_mfg.hudDev = nullptr;
    g_mfg.hudDescLayers = 0;
    g_mfg.hasUiResource.store(false, std::memory_order_release);
    g_mfg.uiResourceFlags.store(0u, std::memory_order_release);
    for (int i = 0; i < CMD_RING_SLOTS; i++) {
        if (g_mfg.cmdList[i])  { g_mfg.cmdList[i]->Release();  g_mfg.cmdList[i] = nullptr; }
        if (g_mfg.cmdAlloc[i]) { g_mfg.cmdAlloc[i]->Release(); g_mfg.cmdAlloc[i] = nullptr; }
        g_mfg.cmdFenceVal[i] = 0;
    }
    if (g_mfg.fence)        { g_mfg.fence->Release();        g_mfg.fence = nullptr; }
    if (g_mfg.fenceEv)      { CloseHandle(g_mfg.fenceEv);    g_mfg.fenceEv = nullptr; }
    g_mfg.fenceVal = 0;
    if (g_mfg.paceFence)      { g_mfg.paceFence->Release();      g_mfg.paceFence = nullptr; }
    if (g_mfg.paceFenceG0Evt) { CloseHandle(g_mfg.paceFenceG0Evt); g_mfg.paceFenceG0Evt = nullptr; }
    if (g_mfg.paceFenceG1Evt) { CloseHandle(g_mfg.paceFenceG1Evt); g_mfg.paceFenceG1Evt = nullptr; }
    g_mfg.paceFenceSeq = 0;
    g_mfg.qc.releaseGpuResources();
    g_mfg.scGameQueue = nullptr;
    if (g_mfg.al2DirectExt) {
        ((IUnknown*)g_mfg.al2DirectExt)->Release();
        g_mfg.al2DirectExt = nullptr;
    }
    g_mfg.al2DirectDev = nullptr;
    g_mfg.al2DirectProbed = false;
    g_mfg.al2DirectMarkFailed = false;
    if (g_mfg.presentDev)   { g_mfg.presentDev->Release();   g_mfg.presentDev = nullptr; }
    if (g_mfg.presentQueue) { g_mfg.presentQueue->Release(); g_mfg.presentQueue = nullptr; }
    for (int i = 0; i < EngineState::STAGING_CMD_SLOTS; ++i) {
        if (g_mfg.stagingCmdList[i])  { g_mfg.stagingCmdList[i]->Release();  g_mfg.stagingCmdList[i] = nullptr; }
        if (g_mfg.stagingCmdAlloc[i]) { g_mfg.stagingCmdAlloc[i]->Release(); g_mfg.stagingCmdAlloc[i] = nullptr; }
        g_mfg.stagingCmdFenceVal[i] = 0;
    }
    if (g_mfg.stagingCmdFence)   { g_mfg.stagingCmdFence->Release();   g_mfg.stagingCmdFence = nullptr; }
    if (g_mfg.stagingCmdFenceEv) { CloseHandle(g_mfg.stagingCmdFenceEv); g_mfg.stagingCmdFenceEv = nullptr; }
    g_mfg.stagingCmdFenceSeq = 0;
    g_mfg.stagingCmdIdx = 0;
    if (g_mfg.directStagingQueue) { g_mfg.directStagingQueue->Release(); g_mfg.directStagingQueue = nullptr; }
    if (g_mfg.directSyncFence) { g_mfg.directSyncFence->Release(); g_mfg.directSyncFence = nullptr; }
    g_mfg.directSyncFenceVal.store(0, std::memory_order_release);
    g_mfg.directLastGenFrameFence.store(0, std::memory_order_release);
    g_mfg.directHaveGenFenceForReal.store(false, std::memory_order_release);
    g_mfg.directPresClRedirected.store(false, std::memory_order_release);
    for (int i = 0; i < 16; ++i) {
        g_mfg.directProxyBufRedirected[i].store(0u, std::memory_order_release);
        g_mfg.directProxyStageFence[i].store(0ULL, std::memory_order_release);
    }
    if (g_mfg.directGameQueue) { g_mfg.directGameQueue->Release(); g_mfg.directGameQueue = nullptr; }
    g_mfg.directAddedWaitableFlag = false;
    g_mfg.realSC = nullptr;
    g_mfg.proxySC = nullptr;
    g_mfg.scContext = nullptr;
    stopGpuProbeThread();
    g_mfg.gpuProbeTrustworthy.store(false, std::memory_order_relaxed);
    g_mfg.gpuProbeSamples = 0;
    g_mfg.gpuActiveGlobalMask = 0;
    g_mfg.gpuActiveNodeMask = 0;
    g_mfg.gpuPollCycle = 0;
    g_mfg.al2NegCachedSc = nullptr;
    g_mfg.al2NegProbeTick = 0;
}

static void releasePass190SetLocked(EngineState::Pass190Set& s) {
    for (uint32_t i = 0; i < EngineState::PSO_COUNT; ++i) {
        if (auto* p = s.psos[i].exchange(nullptr, std::memory_order_acq_rel)) {
            p->Release();
        }
    }
    s.failedMask.store(0, std::memory_order_relaxed);
    if (s.stockDesc.pRootSignature) {
        s.stockDesc.pRootSignature->Release();
        s.stockDesc.pRootSignature = nullptr;
    }
    s.stockDesc = {};
    s.hasDesc = false;
    s.is8k = false;
    s.psoStock190 = nullptr;
}

static void releasePass190Set(EngineState::Pass190Set& s, std::mutex* mtx = nullptr) {
    if (mtx) {
        std::lock_guard<std::mutex> lk(*mtx);
        releasePass190SetLocked(s);
    } else {
        releasePass190SetLocked(s);
    }
}

static void releaseContextPsos(EngineState::ContextPsos& cp) {
    if (cp.prewarmThread) {
        InterlockedExchange(&cp.prewarmCancel, 1);
        WaitForSingleObject(cp.prewarmThread, INFINITE);
        CloseHandle(cp.prewarmThread);
        cp.prewarmThread = nullptr;
    }
    if (cp.psoCreateMtx) {
        std::lock_guard<std::mutex> lk(*cp.psoCreateMtx);
        releasePass190SetLocked(cp.set4k);
        releasePass190SetLocked(cp.set8k);
        if (cp.multiRootSig) { cp.multiRootSig->Release(); cp.multiRootSig = nullptr; }
        if (cp.multiHeap)    { cp.multiHeap->Release();    cp.multiHeap = nullptr; }
        if (cp.ghostMaskBuf) { cp.ghostMaskBuf->Release(); cp.ghostMaskBuf = nullptr; }
        if (cp.fsr31.multiPso)     { cp.fsr31.multiPso->Release();     cp.fsr31.multiPso = nullptr; }
        if (cp.fsr31.multiRootSig) { cp.fsr31.multiRootSig->Release(); cp.fsr31.multiRootSig = nullptr; }
        if (cp.fsr31.multiHeap)    { cp.fsr31.multiHeap->Release();    cp.fsr31.multiHeap = nullptr; }
        cp.fsr31 = {};
        InterlockedExchange(&cp.multiReady, 0);
        InterlockedExchange(&cp.ghostMaskReady, 0);
    } else {
        releasePass190SetLocked(cp.set4k);
        releasePass190SetLocked(cp.set8k);
        if (cp.multiRootSig) { cp.multiRootSig->Release(); cp.multiRootSig = nullptr; }
        if (cp.multiHeap)    { cp.multiHeap->Release();    cp.multiHeap = nullptr; }
        if (cp.ghostMaskBuf) { cp.ghostMaskBuf->Release(); cp.ghostMaskBuf = nullptr; }
        if (cp.fsr31.multiPso)     { cp.fsr31.multiPso->Release();     cp.fsr31.multiPso = nullptr; }
        if (cp.fsr31.multiRootSig) { cp.fsr31.multiRootSig->Release(); cp.fsr31.multiRootSig = nullptr; }
        if (cp.fsr31.multiHeap)    { cp.fsr31.multiHeap->Release();    cp.fsr31.multiHeap = nullptr; }
        cp.fsr31 = {};
        InterlockedExchange(&cp.multiReady, 0);
        InterlockedExchange(&cp.ghostMaskReady, 0);
    }
    cp.origCreateComputePSO = nullptr;
    cp.multiDescInc = 0;
    cp.multiSliceSeq = 0;
    if (cp.scale.cbBuf) { cp.scale.cbBuf->Release(); cp.scale.cbBuf = nullptr; }
    cp.scale.slot75 = {};
    cp.scale.slot50 = {};
    cp.scale.ready = false;
    cp.scale.active = false;
    cp.scale.scalePct = 100;
    memset(cp.scale.psoHash, 0, sizeof(cp.scale.psoHash));
    cp.scale.psoHashReady = false;
    cp.scale.psoPassMap.clear();

    auto& hs = cp.hotSwap;
    if (hs.asyncPrepThread) {
        WaitForSingleObject(hs.asyncPrepThread, INFINITE);
        CloseHandle(hs.asyncPrepThread);
        hs.asyncPrepThread = nullptr;
    }
    for (int i = 0; i < 191; ++i) {
        if (hs.asyncPsos[i]) { hs.asyncPsos[i]->Release(); hs.asyncPsos[i] = nullptr; }
    }
    if (hs.asyncStageBuf) { hs.asyncStageBuf->Release(); hs.asyncStageBuf = nullptr; }
    InterlockedExchange(&hs.asyncPrepState, 0);
    hs.asyncPrepTargetSet = -1;
    for (int s = 0; s < 3; ++s) {
        for (int i = 0; i < 191; ++i) {
            if (hs.setPsos[s][i]) {
                if (s != hs.initShaderSet) hs.setPsos[s][i]->Release();
                hs.setPsos[s][i] = nullptr;
            }
        }
        hs.setReady[s] = false;
    }
    for (int i = 0; i < 191; ++i) {
        if (hs.passMeta[i].rootSig) { hs.passMeta[i].rootSig->Release(); hs.passMeta[i].rootSig = nullptr; }
        hs.passMeta[i].valid = false;
    }
    if (hs.stageDynUp) { hs.stageDynUp->Release(); hs.stageDynUp = nullptr; }
    if (hs.stageHybUp) { hs.stageHybUp->Release(); hs.stageHybUp = nullptr; }
    if (hs.initDef)    { hs.initDef->Release();    hs.initDef = nullptr; }
    if (hs.initUp)     { hs.initUp->Release();     hs.initUp = nullptr; }
    if (hs.psoPass0Scaled)   { hs.psoPass0Scaled->Release();   hs.psoPass0Scaled = nullptr; }
    if (hs.psoPass152Scaled) { hs.psoPass152Scaled->Release(); hs.psoPass152Scaled = nullptr; }
    if (hs.psoPass190Scaled) { hs.psoPass190Scaled->Release(); hs.psoPass190Scaled = nullptr; }
    hs.enabled = false;
    hs.weightsReady = false;
    cp.fgDevice = nullptr;
}

static const EngineState::NeuralScaleState::ScaleSlot* activeScaleSlot(const EngineState::NeuralScaleState& sc) {
    if (!sc.active) return nullptr;
    if (sc.scalePct == 50 && sc.slot50.valid) return &sc.slot50;
    if (sc.scalePct == 75 && sc.slot75.valid) return &sc.slot75;
    return nullptr;
}

static bool buildNeuralScaleSlot(
    uint32_t dispW, uint32_t dispH, int scalePct,
    uint8_t* cbDst, D3D12_GPU_VIRTUAL_ADDRESS cbGpuAddr,
    EngineState::NeuralScaleState::ScaleSlot& slot)
{
    slot = {};
    uint32_t neuralW = (scalePct == 50) ? ((dispW / 2u) & ~7u) : (((dispW * 3u) / 4u) & ~7u);
    uint32_t neuralH = (scalePct == 50) ? ((dispH / 2u) & ~7u) : (((dispH * 3u) / 4u) & ~7u);
    // 1920x1080 @ 50% rounds 540 down to 536 (8-aligned: 540 & ~7u == 536), so allow >= 536.
    if (neuralW < 960u || neuralH < 536u) return false;

    const uint32_t flowW = neuralW / 8u;
    const uint32_t flowH = neuralH / 8u;
    const uint32_t W1 = (flowW + 31u) & ~31u;
    const uint32_t H1 = (flowH + 31u) & ~31u;
    const uint32_t W2 = ((neuralW / 4u) + 3u) & ~3u;
    const uint32_t H2 = ((neuralH / 4u) + 3u) & ~3u;

    static const uint8_t kStage1Shifts[70] = {
        0,0,1,1,1,0,1,1,1,0,2,3,3,4,4,4,4,4,4,4,4,4,3,2,1,0,2,2,3,3,3,3,3,3,3,3,3,2,1,0,
        0,1,1,2,2,2,2,2,2,2,2,2,1,0,0,0,1,1,2,2,2,2,2,2,2,2,2,1,0,0
    };
    uint32_t ts[92 * 4] = {};
    for (int i = 0; i < 70; ++i) {
        ts[i * 4 + 0] = W1 >> kStage1Shifts[i];
        ts[i * 4 + 1] = H1 >> kStage1Shifts[i];
    }
    ts[70 * 4 + 0] = flowW; ts[70 * 4 + 1] = flowH;
    ts[71 * 4 + 0] = flowW; ts[71 * 4 + 1] = flowH;
    for (int i = 72; i <= 90; ++i) {
        uint32_t div = (i >= 79 && i <= 83) ? 4u : ((i >= 74 && i <= 88) ? 2u : 1u);
        ts[i * 4 + 0] = W2 / div;
        ts[i * 4 + 1] = H2 / div;
    }
    ts[91 * 4 + 0] = dispW;
    ts[91 * 4 + 1] = dispH;
    memcpy(cbDst, ts, sizeof(ts));

    // Verified 190-pass dispatch rule table (0=keep, 1=S1(W1,H1), 2=FL(flowW,flowH), 3=S2(W2,H2), 4=1D border with dx=cbIdx)
    struct Rule { uint8_t src; uint16_t dx; uint8_t dy; };
    static const Rule kDispRules[190] = {
        {1,8,8},{4,1,0},{1,64,2},{4,2,0},{1,64,2},{4,3,0},{1,64,2},{4,4,0},{1,32,2},{4,1,0},
        {1,64,2},{4,6,0},{1,64,2},{4,7,0},{1,64,2},{4,8,0},{1,32,2},{4,1,0},{1,32,32},{4,10,0},
        {1,128,8},{4,11,0},{1,128,8},{4,12,0},{1,256,16},{4,13,0},{1,256,16},{4,14,0},{0,0,0},{1,256,16},
        {4,15,0},{0,0,0},{1,256,16},{4,16,0},{0,0,0},{1,256,16},{4,17,0},{0,0,0},{1,256,16},{4,18,0},
        {0,0,0},{1,256,16},{4,19,0},{0,0,0},{1,256,16},{4,20,0},{0,0,0},{1,256,16},{4,21,0},{0,0,0},
        {1,256,16},{4,22,0},{1,128,8},{4,23,0},{1,64,2},{4,24,0},{4,25,0},{1,128,4},{4,26,0},{1,128,4},
        {4,27,0},{1,128,8},{4,28,0},{1,256,8},{4,29,0},{1,256,8},{4,30,0},{1,256,8},{4,31,0},{1,256,8},
        {4,32,0},{1,256,8},{4,33,0},{1,256,8},{4,34,0},{1,256,8},{4,35,0},{1,256,8},{4,36,0},{1,128,8},
        {4,37,0},{1,64,4},{4,38,0},{1,32,1},{4,39,0},{4,40,0},{1,64,2},{4,41,0},{1,64,2},{4,42,0},
        {1,64,4},{4,43,0},{1,128,4},{4,44,0},{1,128,4},{4,45,0},{1,128,4},{4,46,0},{1,128,4},{4,47,0},
        {1,128,4},{4,48,0},{1,128,4},{4,49,0},{1,128,4},{4,50,0},{1,128,4},{4,51,0},{1,64,4},{4,52,0},
        {1,32,2},{4,53,0},{1,32,1},{4,54,0},{4,55,0},{1,64,2},{4,56,0},{1,64,2},{4,57,0},{1,128,4},
        {4,58,0},{1,128,4},{4,59,0},{0,0,0},{1,128,4},{4,60,0},{0,0,0},{1,128,4},{4,61,0},{0,0,0},
        {1,128,4},{4,62,0},{0,0,0},{1,128,4},{4,63,0},{0,0,0},{1,128,4},{4,64,0},{0,0,0},{1,128,4},
        {4,65,0},{0,0,0},{1,128,4},{4,66,0},{0,0,0},{1,64,4},{4,67,0},{1,32,2},{4,68,0},{1,32,1},
        {4,69,0},{2,8,8},{3,8,8},{4,72,0},{3,32,1},{4,73,0},{3,64,2},{4,74,0},{3,32,2},{4,75,0},
        {3,32,2},{4,76,0},{3,32,2},{4,77,0},{3,32,2},{4,78,0},{3,128,4},{4,79,0},{3,64,4},{4,80,0},
        {3,64,4},{4,81,0},{3,64,4},{4,82,0},{3,64,4},{4,83,0},{3,64,4},{4,84,0},{3,32,2},{4,85,0},
        {3,32,2},{4,86,0},{3,32,2},{4,87,0},{3,32,2},{4,88,0},{3,32,2},{4,89,0},{3,32,1},{4,90,0}
    };
    for (int i = 0; i < 190; ++i) {
        const auto& r = kDispRules[i];
        if (r.src == 0) {
            slot.disp[i] = {0u, 0u, 0};
        } else if (r.src == 4) {
            const uint32_t cbIdx = (r.dx < 91u) ? (uint32_t)r.dx : 90u;
            const uint32_t sw = ts[cbIdx * 4u + 0u];
            const uint32_t sh = ts[cbIdx * 4u + 1u];
            // All 88 1D border-zeroer passes use padR = min(subW - W, 33), padB = min(subH - H, 1),
            // totalThreads = (W + 1 + padR)*(1 + padB) + H*(1 + padR) with NumThreads=(32,1,1).
            const uint32_t totalThreads = (sw + 34u) * 2u + sh * 34u;
            const UINT gx = (totalThreads + 31u) / 32u;
            slot.disp[i] = {gx, 1u, 4};
        } else {
            uint32_t sw = (r.src == 1) ? W1 : ((r.src == 2) ? flowW : W2);
            uint32_t sh = (r.src == 1) ? H1 : ((r.src == 2) ? flowH : H2);
            UINT gx = (sw + r.dx - 1u) / r.dx;
            UINT gy = (sh + r.dy - 1u) / r.dy;
            slot.disp[i] = {gx, gy, 1};
        }
    }
    slot.valid = true;
    slot.cbGpuAddr = cbGpuAddr;
    slot.neuralW = neuralW; slot.neuralH = neuralH;
    slot.flowW = flowW;     slot.flowH = flowH;
    slot.maskW = W2;        slot.maskH = H2;
    return true;
}

static bool configureNeuralScale(ID3D12Device* dev, uint32_t dispW, uint32_t dispH, int initialScalePct, bool prebuildAll = false) {
    auto& sc = g_mfg.pendingCreatePsos.scale;
    if (sc.cbBuf) { sc.cbBuf->Release(); sc.cbBuf = nullptr; }
    sc = {};
    sc.dispW = dispW;
    sc.dispH = dispH;
    if (!dev || dispW < 1280u || dispH < 720u || dispW > 3840u || dispH > 2160u) {
        return false;
    }
    const bool wantInit = (initialScalePct == 75 || initialScalePct == 50);
    if (!wantInit && !prebuildAll) return false;

    D3D12_HEAP_PROPERTIES uhp{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 4096; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&sc.cbBuf))) || !sc.cbBuf) {
        return false;
    }
    uint8_t* ptr = nullptr;
    if (FAILED(sc.cbBuf->Map(0, nullptr, (void**)&ptr)) || !ptr) {
        sc.cbBuf->Release(); sc.cbBuf = nullptr;
        return false;
    }
    memset(ptr, 0, 4096);
    const D3D12_GPU_VIRTUAL_ADDRESS baseAddr = sc.cbBuf->GetGPUVirtualAddress();
    buildNeuralScaleSlot(dispW, dispH, 75, ptr + 0,    baseAddr + 0ULL,    sc.slot75);
    buildNeuralScaleSlot(dispW, dispH, 50, ptr + 2048, baseAddr + 2048ULL, sc.slot50);
    sc.cbBuf->Unmap(0, nullptr);

    sc.ready = (sc.slot75.valid || sc.slot50.valid);
    if (!sc.ready) {
        sc.cbBuf->Release(); sc.cbBuf = nullptr;
        return false;
    }
    if (initialScalePct == 50 && sc.slot50.valid) {
        sc.active = true;
        sc.scalePct = 50;
    } else if ((initialScalePct == 75 || initialScalePct == 50) && sc.slot75.valid) {
        sc.active = true;
        sc.scalePct = 75;
    } else {
        sc.active = false;
        sc.scalePct = 100;
    }
    if (sc.active && g_mfg.log) {
        const auto* sl = activeScaleSlot(sc);
        if (sl) {
            g_mfg.log("[RDNA-MLFG] Neural Scale %d%% ACTIVE: display=%ux%u -> neural=%ux%u (flow=%ux%u, mask=%ux%u, pass190=100%% full-res)\n",
                sc.scalePct, dispW, dispH, sl->neuralW, sl->neuralH, sl->flowW, sl->flowH, sl->maskW, sl->maskH);
        }
    }
    return sc.active;
}

static int getPendingNeuralScalePct() {
    return g_mfg.pendingCreatePsos.scale.active ? g_mfg.pendingCreatePsos.scale.scalePct : 100;
}

static void beginRdna2HotSwap(int initShaderSet) {
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    hs.enabled = true;
    hs.weightsReady = false;
    hs.initShaderSet = std::clamp(initShaderSet, 0, 2);
    hs.activeShaderSet = hs.initShaderSet;
    hs.setReady[hs.initShaderSet] = true;
}

static void registerHotSwapPassMeta(int passId, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) {
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    if (!hs.enabled || !desc || !pso || passId < 0 || passId > 190) return;
    if (desc->pRootSignature) {
        if (hs.passMeta[passId].rootSig) hs.passMeta[passId].rootSig->Release();
        hs.passMeta[passId].rootSig = desc->pRootSignature;
        hs.passMeta[passId].rootSig->AddRef();
        hs.passMeta[passId].nodeMask = desc->NodeMask;
        hs.passMeta[passId].flags    = desc->Flags;
        hs.passMeta[passId].valid    = true;
    }
    hs.setPsos[hs.initShaderSet][passId] = pso; // non-owning; owned by AMD context
}

static void attachRdna2HotSwapBuffers(void* ctx, ID3D12Resource* initDef, ID3D12Resource* initUp, int uploadedInt8Set) {
    if (!ctx || !initDef || !initUp) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    auto it = g_mfg.ctxPsos.find(ctx);
    if (it == g_mfg.ctxPsos.end() || !it->second || !it->second->hotSwap.enabled) return;
    auto& hs = it->second->hotSwap;
    if (hs.initDef) hs.initDef->Release();
    if (hs.initUp)  hs.initUp->Release();
    hs.initDef = initDef; hs.initDef->AddRef();
    hs.initUp  = initUp;  hs.initUp->AddRef();
    hs.uploadedInt8Set = uploadedInt8Set;
}

static void markHotSwapWeightsReady(void* ctx) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_mfg.mtx);
    auto it = g_mfg.ctxPsos.find(ctx);
    if (it != g_mfg.ctxPsos.end() && it->second && it->second->hotSwap.enabled) {
        it->second->hotSwap.weightsReady = true;
    }
}

static void registerScaledIoPso(
    ID3D12Device* dev, int passId, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc,
    HRESULT (STDMETHODCALLTYPE *origCreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**))
{
    if (!dev || !desc || !origCreateComputePSO) return;
    if (!g_mfg.pendingCreatePsos.scale.ready && !g_mfg.pendingCreatePsos.hotSwap.enabled) return;
    auto& hs = g_mfg.pendingCreatePsos.hotSwap;
    D3D12_COMPUTE_PIPELINE_STATE_DESC mod = *desc;
    mod.CachedPSO.pCachedBlob = nullptr;
    mod.CachedPSO.CachedBlobSizeInBytes = 0;
    ID3D12PipelineState** dstSlot = nullptr;
    const char* tag = "";
    if (passId == 0) {
        mod.CS.pShaderBytecode = k_mfg_pass0_scaled;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass0_scaled);
        dstSlot = &hs.psoPass0Scaled;
        tag = "pass0_scaled";
    } else if (passId == 152) {
        mod.CS.pShaderBytecode = k_mfg_pass152_scaled;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass152_scaled);
        dstSlot = &hs.psoPass152Scaled;
        tag = "pass152_scaled";
    } else if (passId == 190) {
        mod.CS.pShaderBytecode = k_mfg_pass190_t50_clean;
        mod.CS.BytecodeLength  = sizeof(k_mfg_pass190_t50_clean);
        dstSlot = &hs.psoPass190Scaled;
        tag = "pass190_t50_clean";
    } else {
        return;
    }
    if (*dstSlot) { (*dstSlot)->Release(); *dstSlot = nullptr; }
    HRESULT hr = origCreateComputePSO(dev, &mod, IID_PPV_ARGS(dstSlot));
    if (FAILED(hr) && g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] ERROR: registerScaledIoPso(%s) FAILED hr=0x%08lX\n", tag, hr);
    }
}

static void registerMlfgPassPso(int passId, ID3D12PipelineState* pso) {
    if (!pso || passId < 0 || passId > 190) return;
    g_mfg.pendingCreatePsos.scale.psoPassMap.push_back({pso, passId});
}

static inline uint32_t hashPsoPtr(ID3D12PipelineState* pso) {
    uint64_t v = (uint64_t)(uintptr_t)pso;
    v ^= (v >> 16);
    v *= 0x9E3779B97F4A7C15ULL;
    return (uint32_t)(v >> 55) & (EngineState::NeuralScaleState::PSO_HASH_CAP - 1u);
}

static inline int findMlfgPassId(const EngineState::NeuralScaleState& sc, ID3D12PipelineState* pso) {
    if (!pso || !sc.psoHashReady) return -1;
    uint32_t idx = hashPsoPtr(pso);
    constexpr uint32_t kMask = EngineState::NeuralScaleState::PSO_HASH_CAP - 1u;
    for (uint32_t step = 0; step < EngineState::NeuralScaleState::PSO_HASH_CAP; ++step) {
        const auto& sl = sc.psoHash[(idx + step) & kMask];
        if (!sl.key) return -1;
        if (sl.key == pso) return sl.passId;
    }
    return -1;
}

static DWORD WINAPI pass190PrewarmProc(LPVOID param);

static void beginCreateContextPsos() {
    releaseContextPsos(g_mfg.pendingCreatePsos);
}

static void commitCreateContextPsos(void* ctx) {
    std::unique_ptr<EngineState::ContextPsos> oldToRelease;
    if (ctx && g_mfg.pendingCreatePsos.hasAny()) {
        auto& sc = g_mfg.pendingCreatePsos.scale;
        memset(sc.psoHash, 0, sizeof(sc.psoHash));
        sc.psoHashReady = false;
        if (!sc.psoPassMap.empty()) {
            constexpr uint32_t kMask = EngineState::NeuralScaleState::PSO_HASH_CAP - 1u;
            for (const auto& kv : sc.psoPassMap) {
                if (!kv.first) continue;
                uint32_t idx = hashPsoPtr(kv.first);
                for (uint32_t step = 0; step < EngineState::NeuralScaleState::PSO_HASH_CAP; ++step) {
                    auto& sl = sc.psoHash[(idx + step) & kMask];
                    if (!sl.key || sl.key == kv.first) {
                        sl.key = kv.first;
                        sl.passId = kv.second;
                        break;
                    }
                }
            }
            sc.psoHashReady = true;
            sc.psoPassMap.clear();
            sc.psoPassMap.shrink_to_fit();
        }
        auto up = std::make_unique<EngineState::ContextPsos>(std::move(g_mfg.pendingCreatePsos));
        g_mfg.pendingCreatePsos = {};
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end()) {
            oldToRelease = std::move(it->second);
        }
        g_mfg.lastFgDevice.store(up->fgDevice, std::memory_order_release);
        EngineState::ContextPsos* cpRaw = up.get();
        g_mfg.ctxPsos[ctx] = std::move(up);
        bool anySc = false, anyOv = false;
        for (const auto& kv : g_mfg.ctxPsos) {
            if (!kv.second) continue;
            if (kv.second->scale.active) anySc = true;
            if (kv.second->hotSwap.enabled && kv.second->hotSwap.activeShaderSet != kv.second->hotSwap.initShaderSet) anyOv = true;
        }
        g_mfg.hasAnyNeuralScaleCtx.store(anySc, std::memory_order_release);
        g_mfg.hotSwapPsoOverrideActive.store(anyOv, std::memory_order_release);
        if (cpRaw && cpRaw->fgDevice && cpRaw->origCreateComputePSO && cpRaw->psoCreateMtx) {
            cpRaw->prewarmCancel = 0;
            cpRaw->prewarmThread = CreateThread(nullptr, 0, pass190PrewarmProc, cpRaw, 0, nullptr);
        }
    } else {
        releaseContextPsos(g_mfg.pendingCreatePsos);
    }
    if (oldToRelease) {
        waitForActiveDispatchesZero(500);
        releaseContextPsos(*oldToRelease);
    }
}

static void beginDestroyContext(void* ctx) {
    if (!ctx) return;
    bool isSc = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        isSc = (ctx == g_mfg.scContext);
        if (isSc) {
            g_mfg.scShuttingDown.store(true, std::memory_order_seq_cst);
            // Restore original SwapChain vtables immediately so AMD's teardown and post-FG game presents run pure native DXGI!
            unhookSwapChainsLocked();
        }
    }
    if (isSc) {
        // Wait until any in-flight handleRealPresent / handleProxyPresent has cleanly exited!
        waitForActivePresentsZero(500);
        flushPendingIniSave(true);
        g_mfg.tele.flushSessionReport("swapchain-destroy");
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Destroying SwapChain ctx=%p (totalRealPresents=%llu, totalMfgBursts=%llu, pacerHits=%llu, pacerResets=%llu, ratchetUnwinds=%llu, al2Tags=%llu)\n",
                ctx, (unsigned long long)g_mfg.totalRealPresents.load(), (unsigned long long)g_mfg.totalMfgBursts.load(),
                (unsigned long long)g_mfg.pacerHookHits.load(), (unsigned long long)g_mfg.pacerResetCount.load(),
                (unsigned long long)g_mfg.ratchetUnwindCount.load(),
                (unsigned long long)g_mfg.antiLag2TagCount.load());
        }
        releaseAllPresentObjects();
    }
}

static void finishDestroyContext(void* ctx) {
    if (!ctx) return;
    std::unique_ptr<EngineState::ContextPsos> toRelease;
    bool allContextsGone = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end()) {
            toRelease = std::move(it->second);
            g_mfg.ctxPsos.erase(it);
        }
        bool anySc = false, anyOv = false;
        for (const auto& kv : g_mfg.ctxPsos) {
            if (!kv.second) continue;
            if (kv.second->scale.active) anySc = true;
            if (kv.second->hotSwap.enabled && kv.second->hotSwap.activeShaderSet != kv.second->hotSwap.initShaderSet) anyOv = true;
        }
        g_mfg.hasAnyNeuralScaleCtx.store(anySc, std::memory_order_release);
        g_mfg.hotSwapPsoOverrideActive.store(anyOv, std::memory_order_release);
        if (g_mfg.ctxPsos.empty()) {
            allContextsGone = true;
            g_mfg.lastFgDevice.store(nullptr, std::memory_order_release);
            g_mfg.lastKnownTransferFunc.store(-1, std::memory_order_release);
            g_mfg.hudlessGuardChecked = false;
            g_mfg.hudlessGuardBlackStreak = 0;
            g_mfg.hudlessGuardOkStreak = 0;
            g_mfg.hudlessGuardProbeLogCount = 0;
            g_mfg.hudlessB0ZeroStreak = 0;
            g_mfg.hudlessB0MismatchLogged = false;
            g_mfg.hasT7MissingLogged = false;
            g_mfg.autoDisableHudless.store(false, std::memory_order_release);
            g_mfg.hudlessGuardStatus.store(0, std::memory_order_release);
            if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
                    g_mfg.presentQueueFifo.clear();
                    g_mfg.fifoEpoch++;
                    g_mfg.phaseSkipNextGen = false;
                    g_mfg.phaseSkipIsRollback = false;
                    g_mfg.phaseInvertStreak = 0;
                }
                for (int i = 0; i < EngineState::DIRECT_GEN_OUT_CAP; ++i) {
                    g_mfg.directGenOutRing[i].store(nullptr, std::memory_order_relaxed);
                }
                g_mfg.directPendingGenBb.store(nullptr, std::memory_order_release);
                g_mfg.directCopyTrackerActive.store(false, std::memory_order_release);
                g_mfg.directHaveRealTarget = false;
                g_mfg.directPrevG0Qpc = 0;
                g_mfg.directG0RingCount = 0;
                g_mfg.directVrrNextQpc = 0;
            }
        }
    }
    if (toRelease || allContextsGone) {
        waitForActiveDispatchesZero(500);
        if (toRelease) releaseContextPsos(*toRelease);
        // Safe to release device-level resources now: AMD's origDestroyContext() has already
        // finished draining both Direct and Async Compute queues, and drainPresentQueueGpu()
        // drains any in-flight Direct/Present command lists before releasing depth/extra/ts objects.
        if (allContextsGone) {
            if (!g_mfg.scShuttingDown.load(std::memory_order_acquire)) {
                drainPresentQueueGpu();
            }
            {
                std::lock_guard<std::mutex> lk(g_mfg.mtx);
                drainRetiredExtraTexturesLocked(true);
            }
            releaseDiagInspectorLocked();
            releaseDepthCaptureResources();
            g_mfg.tele.gpuTs.release();
        }
    }
}

struct Pass190PsoSpec {
    const uint8_t* bc;
    size_t len;
    bool usesMultiRootSig;
    const char* tag;
};

static const Pass190PsoSpec& getPass190PsoSpec(bool is8k, EngineState::Pass190PsoId id) {
    static const Pass190PsoSpec kSpecs4k[EngineState::PSO_COUNT] = {
        { k_mfg_pass190_t17,         sizeof(k_mfg_pass190_t17),         false, "t17"        },
        { k_mfg_pass190_t20,         sizeof(k_mfg_pass190_t20),         false, "t20"        },
        { k_mfg_pass190_t25,         sizeof(k_mfg_pass190_t25),         false, "t25"        },
        { k_mfg_pass190_t33,         sizeof(k_mfg_pass190_t33),         false, "t33"        },
        { k_mfg_pass190_t40,         sizeof(k_mfg_pass190_t40),         false, "t40"        },
        { k_mfg_pass190_t50,         sizeof(k_mfg_pass190_t50),         false, "t50"        },
        { k_mfg_pass190_t60,         sizeof(k_mfg_pass190_t60),         false, "t60"        },
        { k_mfg_pass190_t67,         sizeof(k_mfg_pass190_t67),         false, "t67"        },
        { k_mfg_pass190_t75,         sizeof(k_mfg_pass190_t75),         false, "t75"        },
        { k_mfg_pass190_t80,         sizeof(k_mfg_pass190_t80),         false, "t80"        },
        { k_mfg_pass190_t83,         sizeof(k_mfg_pass190_t83),         false, "t83"        },
        { k_mfg_pass190_m3,          sizeof(k_mfg_pass190_m3),          true,  "m3"         },
        { k_mfg_pass190_m4,          sizeof(k_mfg_pass190_m4),          true,  "m4"         },
        { k_mfg_pass190_m5,          sizeof(k_mfg_pass190_m5),          true,  "m5"         },
        { k_mfg_pass190_m6,          sizeof(k_mfg_pass190_m6),          true,  "m6"         },
        { k_mfg_pass190_clean_m3,    sizeof(k_mfg_pass190_clean_m3),    true,  "clean_m3"   },
        { k_mfg_pass190_clean_m4,    sizeof(k_mfg_pass190_clean_m4),    true,  "clean_m4"   },
        { k_mfg_pass190_clean_m5,    sizeof(k_mfg_pass190_clean_m5),    true,  "clean_m5"   },
        { k_mfg_pass190_clean_m6,    sizeof(k_mfg_pass190_clean_m6),    true,  "clean_m6"   },
        { k_mfg_pass190_zm3,         sizeof(k_mfg_pass190_zm3),         true,  "zm3"        },
        { k_mfg_pass190_zm4,         sizeof(k_mfg_pass190_zm4),         true,  "zm4"        },
        { k_mfg_pass190_zm5,         sizeof(k_mfg_pass190_zm5),         true,  "zm5"        },
        { k_mfg_pass190_zm6,         sizeof(k_mfg_pass190_zm6),         true,  "zm6"        },
        { k_mfg_pass190_clean_zm3,   sizeof(k_mfg_pass190_clean_zm3),   true,  "clean_zm3"  },
        { k_mfg_pass190_clean_zm4,   sizeof(k_mfg_pass190_clean_zm4),   true,  "clean_zm4"  },
        { k_mfg_pass190_clean_zm5,   sizeof(k_mfg_pass190_clean_zm5),   true,  "clean_zm5"  },
        { k_mfg_pass190_clean_zm6,   sizeof(k_mfg_pass190_clean_zm6),   true,  "clean_zm6"  },
        { k_mfg_pass190_dm3,         sizeof(k_mfg_pass190_dm3),         true,  "dm3"        },
        { k_mfg_pass190_dm4,         sizeof(k_mfg_pass190_dm4),         true,  "dm4"        },
        { k_mfg_pass190_dm5,         sizeof(k_mfg_pass190_dm5),         true,  "dm5"        },
        { k_mfg_pass190_dm6,         sizeof(k_mfg_pass190_dm6),         true,  "dm6"        },
        { k_mfg_pass190_clean_dm3,   sizeof(k_mfg_pass190_clean_dm3),   true,  "clean_dm3"  },
        { k_mfg_pass190_clean_dm4,   sizeof(k_mfg_pass190_clean_dm4),   true,  "clean_dm4"  },
        { k_mfg_pass190_clean_dm5,   sizeof(k_mfg_pass190_clean_dm5),   true,  "clean_dm5"  },
        { k_mfg_pass190_clean_dm6,   sizeof(k_mfg_pass190_clean_dm6),   true,  "clean_dm6"  },
        { k_mfg_pass190_nohud_post,     sizeof(k_mfg_pass190_nohud_post),     true,  "nohud_post"    },
        { k_mfg_pass190_t50_antighost,  sizeof(k_mfg_pass190_t50_antighost),  false, "t50_antighost" },
        { k_mfg_pass190_adapt,          sizeof(k_mfg_pass190_adapt),          true,  "adapt"         },
        { k_mfg_pass190_clean_adapt,    sizeof(k_mfg_pass190_clean_adapt),    true,  "clean_adapt"   },
        { k_mfg_pass190_zadapt,         sizeof(k_mfg_pass190_zadapt),         true,  "zadapt"        },
        { k_mfg_pass190_clean_zadapt,   sizeof(k_mfg_pass190_clean_zadapt),   true,  "clean_zadapt"  },
        { k_mfg_pass190_dadapt,         sizeof(k_mfg_pass190_dadapt),         true,  "dadapt"        },
        { k_mfg_pass190_clean_dadapt,   sizeof(k_mfg_pass190_clean_dadapt),   true,  "clean_dadapt"  },
    };
    static const Pass190PsoSpec kSpecs8k[EngineState::PSO_COUNT] = {
        { k_mfg_pass190_8k_t17,      sizeof(k_mfg_pass190_8k_t17),      false, "t17"        },
        { k_mfg_pass190_8k_t20,      sizeof(k_mfg_pass190_8k_t20),      false, "t20"        },
        { k_mfg_pass190_8k_t25,      sizeof(k_mfg_pass190_8k_t25),      false, "t25"        },
        { k_mfg_pass190_8k_t33,      sizeof(k_mfg_pass190_8k_t33),      false, "t33"        },
        { k_mfg_pass190_8k_t40,      sizeof(k_mfg_pass190_8k_t40),      false, "t40"        },
        { k_mfg_pass190_8k_t50,      sizeof(k_mfg_pass190_8k_t50),      false, "t50"        },
        { k_mfg_pass190_8k_t60,      sizeof(k_mfg_pass190_8k_t60),      false, "t60"        },
        { k_mfg_pass190_8k_t67,      sizeof(k_mfg_pass190_8k_t67),      false, "t67"        },
        { k_mfg_pass190_8k_t75,      sizeof(k_mfg_pass190_8k_t75),      false, "t75"        },
        { k_mfg_pass190_8k_t80,      sizeof(k_mfg_pass190_8k_t80),      false, "t80"        },
        { k_mfg_pass190_8k_t83,      sizeof(k_mfg_pass190_8k_t83),      false, "t83"        },
        { k_mfg_pass190_8k_m3,       sizeof(k_mfg_pass190_8k_m3),       true,  "m3"         },
        { k_mfg_pass190_8k_m4,       sizeof(k_mfg_pass190_8k_m4),       true,  "m4"         },
        { k_mfg_pass190_8k_m5,       sizeof(k_mfg_pass190_8k_m5),       true,  "m5"         },
        { k_mfg_pass190_8k_m6,       sizeof(k_mfg_pass190_8k_m6),       true,  "m6"         },
        { k_mfg_pass190_8k_clean_m3,  sizeof(k_mfg_pass190_8k_clean_m3),  true,  "clean_m3"   },
        { k_mfg_pass190_8k_clean_m4,  sizeof(k_mfg_pass190_8k_clean_m4),  true,  "clean_m4"   },
        { k_mfg_pass190_8k_clean_m5,  sizeof(k_mfg_pass190_8k_clean_m5),  true,  "clean_m5"   },
        { k_mfg_pass190_8k_clean_m6,  sizeof(k_mfg_pass190_8k_clean_m6),  true,  "clean_m6"   },
        { k_mfg_pass190_8k_zm3,       sizeof(k_mfg_pass190_8k_zm3),       true,  "zm3"        },
        { k_mfg_pass190_8k_zm4,       sizeof(k_mfg_pass190_8k_zm4),       true,  "zm4"        },
        { k_mfg_pass190_8k_zm5,       sizeof(k_mfg_pass190_8k_zm5),       true,  "zm5"        },
        { k_mfg_pass190_8k_zm6,       sizeof(k_mfg_pass190_8k_zm6),       true,  "zm6"        },
        { k_mfg_pass190_8k_clean_zm3, sizeof(k_mfg_pass190_8k_clean_zm3), true,  "clean_zm3"  },
        { k_mfg_pass190_8k_clean_zm4, sizeof(k_mfg_pass190_8k_clean_zm4), true,  "clean_zm4"  },
        { k_mfg_pass190_8k_clean_zm5, sizeof(k_mfg_pass190_8k_clean_zm5), true,  "clean_zm5"  },
        { k_mfg_pass190_8k_clean_zm6, sizeof(k_mfg_pass190_8k_clean_zm6), true,  "clean_zm6"  },
        { k_mfg_pass190_8k_dm3,       sizeof(k_mfg_pass190_8k_dm3),       true,  "dm3"        },
        { k_mfg_pass190_8k_dm4,       sizeof(k_mfg_pass190_8k_dm4),       true,  "dm4"        },
        { k_mfg_pass190_8k_dm5,       sizeof(k_mfg_pass190_8k_dm5),       true,  "dm5"        },
        { k_mfg_pass190_8k_dm6,       sizeof(k_mfg_pass190_8k_dm6),       true,  "dm6"        },
        { k_mfg_pass190_8k_clean_dm3, sizeof(k_mfg_pass190_8k_clean_dm3), true,  "clean_dm3"  },
        { k_mfg_pass190_8k_clean_dm4, sizeof(k_mfg_pass190_8k_clean_dm4), true,  "clean_dm4"  },
        { k_mfg_pass190_8k_clean_dm5, sizeof(k_mfg_pass190_8k_clean_dm5), true,  "clean_dm5"  },
        { k_mfg_pass190_8k_clean_dm6, sizeof(k_mfg_pass190_8k_clean_dm6), true,  "clean_dm6"  },
        { k_mfg_pass190_nohud_post,       sizeof(k_mfg_pass190_nohud_post),       true,  "nohud_post"    },
        { k_mfg_pass190_t50_antighost,    sizeof(k_mfg_pass190_t50_antighost),    false, "t50_antighost" },
        { k_mfg_pass190_8k_adapt,         sizeof(k_mfg_pass190_8k_adapt),         true,  "adapt"         },
        { k_mfg_pass190_8k_clean_adapt,   sizeof(k_mfg_pass190_8k_clean_adapt),   true,  "clean_adapt"   },
        { k_mfg_pass190_8k_zadapt,        sizeof(k_mfg_pass190_8k_zadapt),        true,  "zadapt"        },
        { k_mfg_pass190_8k_clean_zadapt,  sizeof(k_mfg_pass190_8k_clean_zadapt),  true,  "clean_zadapt"  },
        { k_mfg_pass190_8k_dadapt,        sizeof(k_mfg_pass190_8k_dadapt),        true,  "dadapt"        },
        { k_mfg_pass190_8k_clean_dadapt,  sizeof(k_mfg_pass190_8k_clean_dadapt),  true,  "clean_dadapt"  },
    };
    return is8k ? kSpecs8k[id] : kSpecs4k[id];
}

static bool ensureMultiResourcesLocked(EngineState::ContextPsos* cp, bool needGhostMask) {
    if (!cp || !cp->fgDevice) return false;
    ID3D12Device* dev = cp->fgDevice;
    if (!cp->multiRootSig) {
        D3D12_DESCRIPTOR_RANGE uavRange = {};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 9; // u0..u7 + u8(rw_out5 for 6-frame adaptive)
        uavRange.BaseShaderRegister = 0;
        uavRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_DESCRIPTOR_RANGE srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 9; // t1..t7 + t8(depth0) + t9(depth1)
        srvRange.BaseShaderRegister = 1;
        srvRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[5] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable = {1, &uavRange};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &srvRange};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor = {0, 0}; // b0
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[3].Descriptor = {1, 0}; // b1
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[4].Constants = {2, 0, 8}; // b2: [0]=flags/cfg, [1]=numOutsDyn, [2..7]=tVals0..5
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC samp = {};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderRegister = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 5;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &samp;

        ID3DBlob* sig = nullptr;
        ID3DBlob* sigErr = nullptr;
        if (SUCCEEDED(zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &sigErr)) && sig) {
            dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&cp->multiRootSig));
            sig->Release();
        }
        if (sigErr) sigErr->Release();
    }
    if (cp->multiRootSig && !cp->multiHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 16 * 20; // 16 rotating slices x 20 descriptors (u0..u7 + t1..t9)
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&cp->multiHeap)))) {
            cp->multiDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    if (needGhostMask && cp->multiRootSig && cp->multiHeap && !cp->ghostMaskBuf) {
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 1024ULL * 544ULL * 8ULL; // Up to 8K (960x540 8x8 groups x 2 uints = 4.45 MB)
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.Format = DXGI_FORMAT_UNKNOWN;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&cp->ghostMaskBuf));
    }
    const bool baseOk = (cp->multiRootSig != nullptr && cp->multiHeap != nullptr && cp->multiDescInc > 0);
    if (baseOk) InterlockedExchange(&cp->multiReady, 1);
    if (baseOk && cp->ghostMaskBuf) InterlockedExchange(&cp->ghostMaskReady, 1);
    return baseOk;
}

static bool ensureMultiResources(EngineState::ContextPsos* cp, bool needGhostMask) {
    if (!cp || !cp->fgDevice || !cp->psoCreateMtx) return false;
    // Lock-free fast path so background PSO prewarm NEVER stalls live tryFusedMultiDispatch frames!
    if (InterlockedCompareExchange(&cp->multiReady, 0, 0) != 0 &&
        (!needGhostMask || InterlockedCompareExchange(&cp->ghostMaskReady, 0, 0) != 0)) {
        return true;
    }
    std::lock_guard<std::mutex> lk(*cp->psoCreateMtx);
    return ensureMultiResourcesLocked(cp, needGhostMask);
}

static ID3D12PipelineState* getOrCreatePso(
    EngineState::ContextPsos* cp,
    EngineState::Pass190Set* ps,
    EngineState::Pass190PsoId id)
{
    if (!cp || !ps || id >= EngineState::PSO_COUNT) return nullptr;
    // Lock-free fast path (steady state: zero mutex overhead)
    if (auto* cached = ps->psos[id].load(std::memory_order_acquire)) return cached;
    const uint64_t bit = 1ULL << static_cast<uint32_t>(id);
    if ((ps->failedMask.load(std::memory_order_acquire) & bit) != 0ULL) return nullptr;
    if (!cp->fgDevice || !cp->origCreateComputePSO || !cp->psoCreateMtx || !ps->hasDesc) return nullptr;

    std::lock_guard<std::mutex> lk(*cp->psoCreateMtx);
    if (auto* cached = ps->psos[id].load(std::memory_order_relaxed)) return cached;
    if ((ps->failedMask.load(std::memory_order_relaxed) & bit) != 0ULL) return nullptr;

    const auto& spec = getPass190PsoSpec(ps->is8k, id);
    if (!spec.bc || spec.len == 0) {
        ps->failedMask.fetch_or(bit, std::memory_order_release);
        return nullptr;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC d = ps->stockDesc;
    if (spec.usesMultiRootSig) {
        if (!ensureMultiResourcesLocked(cp, false) || !cp->multiRootSig) {
            ps->failedMask.fetch_or(bit, std::memory_order_release);
            return nullptr;
        }
        d.pRootSignature = cp->multiRootSig;
    }
    d.CS.pShaderBytecode = spec.bc;
    d.CS.BytecodeLength  = spec.len;
    d.CachedPSO.pCachedBlob = nullptr;
    d.CachedPSO.CachedBlobSizeInBytes = 0;

    ID3D12PipelineState* p = nullptr;
    HRESULT hr = cp->origCreateComputePSO(cp->fgDevice, &d, IID_PPV_ARGS(&p));
    if (FAILED(hr) || !p) {
        ps->failedMask.fetch_or(bit, std::memory_order_release);
        const bool isDevRemoved = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DEVICE_RESET);
        if (isDevRemoved) {
            InterlockedExchange(&cp->prewarmCancel, 1);
            if (g_mfg.log) {
                const HRESULT reason = cp->fgDevice ? cp->fgDevice->GetDeviceRemovedReason() : S_OK;
                g_mfg.log("[RDNA-MLFG] MFG ERROR: lazy clone %s pass190_%s failed hr=0x%08lX (deviceRemovedReason=0x%08lX; cancelling prewarm)\n",
                    ps->is8k ? "8K" : "4K", spec.tag, hr, reason);
            }
        } else if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG ERROR: lazy clone %s pass190_%s failed hr=0x%08lX\n",
                ps->is8k ? "8K" : "4K", spec.tag, hr);
        }
        return nullptr;
    }
    ps->psos[id].store(p, std::memory_order_release);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Lazy-compiled %s pass190_%s (%p)\n",
            ps->is8k ? "8K" : "4K", spec.tag, p);
    }
    return p;
}

static void onPass190Created(
    ID3D12Device* dev,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc,
    ID3D12PipelineState* stockPso,
    HRESULT (STDMETHODCALLTYPE *origCreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**),
    bool is8k = false)
{
    if (!dev || !desc || !stockPso || !origCreateComputePSO) return;
    auto& pending = g_mfg.pendingCreatePsos;
    if (!pending.psoCreateMtx) pending.psoCreateMtx = std::make_unique<std::mutex>();
    auto& dst = is8k ? pending.set8k : pending.set4k;
    releasePass190Set(dst, pending.psoCreateMtx.get());

    dst.psoStock190 = stockPso;
    dst.stockDesc = *desc;
    dst.stockDesc.CS.pShaderBytecode = nullptr;
    dst.stockDesc.CS.BytecodeLength = 0;
    dst.stockDesc.CachedPSO.pCachedBlob = nullptr;
    dst.stockDesc.CachedPSO.CachedBlobSizeInBytes = 0;
    if (dst.stockDesc.pRootSignature) dst.stockDesc.pRootSignature->AddRef();
    dst.is8k = is8k;
    dst.hasDesc = true;

    pending.fgDevice = dev;
    pending.origCreateComputePSO = origCreateComputePSO;
    if (pending.multiDescInc == 0) {
        pending.multiDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (!is8k && (pending.scale.ready || pending.hotSwap.enabled)) {
        registerMlfgPassPso(190, stockPso);
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Registered %s pass190 template (stock=%p, lazy PSO mode: 0 compiled at startup)\n",
            is8k ? "8K" : "4K", stockPso);
    }
}

static void onFsr31PsoCreated(ID3D12Device* dev, ID3D12PipelineState* pso, bool isInpainting) {
    if (!dev || !pso) return;
    auto& pending = g_mfg.pendingCreatePsos;
    if (!pending.psoCreateMtx) pending.psoCreateMtx = std::make_unique<std::mutex>();
    pending.fgDevice = dev;
    if (pending.multiDescInc == 0) {
        pending.multiDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    pending.fsr31.active = true;
    if (isInpainting) {
        pending.fsr31.psoInpainting = pso;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] FSR31-MFG: Captured FSR 3.1.6 Inpainting PSO (%p)\n", pso);
        }
    } else {
        pending.fsr31.psoFrameInterp = pso;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] FSR31-MFG: Captured FSR 3.1.6 FrameInterpolation PSO (%p)\n", pso);
        }
    }
}

static DXGI_FORMAT hudFixStripSrgb(DXGI_FORMAT f) {
    if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_TYPELESS) return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_TYPELESS) return DXGI_FORMAT_B8G8R8A8_UNORM;
    if (f == DXGI_FORMAT_R10G10B10A2_TYPELESS)  return DXGI_FORMAT_R10G10B10A2_UNORM;
    if (f == DXGI_FORMAT_R16G16B16A16_TYPELESS) return DXGI_FORMAT_R16G16B16A16_FLOAT;
    return f;
}

static bool hudFixFormatOk(DXGI_FORMAT f) {
    f = hudFixStripSrgb(f);
    return f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R16G16B16A16_FLOAT ||
           f == DXGI_FORMAT_R8G8B8A8_UNORM    || f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_R11G11B10_FLOAT;
}

static bool ensureExtraTextures(ID3D12Device* dev, ID3D12Resource* refOut, int neededLayers) {
    if (!dev || !refOut) return false;
    drainRetiredExtraTexturesLocked(false);
    neededLayers = std::clamp(neededLayers, 1, MAX_EXTRA_FRAMES);
    D3D12_RESOURCE_DESC rd = refOut->GetDesc();
    // Enable UAV on ALL games whose output format supports UAV -> powers fused 1-dispatch pass190_multi (zero CopyResource!)
    const bool needUav = hudFixFormatOk(rd.Format);
    const DXGI_FORMAT wantFmt = needUav ? hudFixStripSrgb(rd.Format) : rd.Format;
    if (g_mfg.extraW != (UINT)rd.Width || g_mfg.extraH != rd.Height ||
        (g_mfg.extraFmt != wantFmt && g_mfg.extraFmt != rd.Format) ||
        (needUav && g_mfg.extraLayersAlloc > 0 && !g_mfg.extraUavCapable)) {
        const bool hadAlloc = (g_mfg.extraLayersAlloc > 0 || g_mfg.extraW > 0);
        const UINT prevW = g_mfg.extraW;
        const UINT prevH = g_mfg.extraH;
        const bool wasResizing = g_mfg.scResizing.exchange(true, std::memory_order_seq_cst);
        waitForActiveRealPresentsZero(500);
        drainPresentQueueGpu();
        // Defer Release() of previous extraRing/g0RawRing/hudTex so in-flight AMD Async Compute
        // pass190_multi dispatches NEVER fault on an unmapped VRAM page during resolution switches!
        releaseExtraTextures(/*deferRelease=*/hadAlloc);
        if (!wasResizing) g_mfg.scResizing.store(false, std::memory_order_seq_cst);
        if (hadAlloc && prevW > 0 && prevH > 0 && g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] MFG: Extra ring resized %ux%u -> %ux%u (deferred release active)\n",
                prevW, prevH, (UINT)rd.Width, rd.Height);
        }
    }
    if (g_mfg.extraLayersAlloc >= neededLayers && g_mfg.extraRing[0][neededLayers - 1]) {
        return true;
    }
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC nd = {};
    nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    nd.Width = rd.Width; nd.Height = rd.Height;
    nd.DepthOrArraySize = 1; nd.MipLevels = 1;
    nd.SampleDesc.Count = 1;
    if (g_mfg.extraLayersAlloc == 0) {
        g_mfg.extraUavCapable = needUav;
    }
    nd.Format = g_mfg.extraUavCapable ? hudFixStripSrgb(rd.Format) : rd.Format;
    nd.Flags = g_mfg.extraUavCapable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    g_mfg.extraW = (UINT)rd.Width;
    g_mfg.extraH = rd.Height;
    g_mfg.extraFmt = nd.Format;
    for (int i = g_mfg.extraLayersAlloc; i < neededLayers; i++) {
        for (int s = 0; s < RING_SLOTS; s++) {
            HRESULT hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.extraRing[s][i]));
            if (FAILED(hrc) && nd.Flags != D3D12_RESOURCE_FLAG_NONE) {
                g_mfg.extraUavCapable = false;
                nd.Format = rd.Format;
                nd.Flags = D3D12_RESOURCE_FLAG_NONE;
                g_mfg.extraFmt = nd.Format;
                hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.extraRing[s][i]));
            }
            if (FAILED(hrc)) {
                // Clean up partially allocated layer i without breaking previously allocated layers!
                for (int k = 0; k < s; k++) {
                    if (g_mfg.extraRing[k][i]) { g_mfg.extraRing[k][i]->Release(); g_mfg.extraRing[k][i] = nullptr; }
                }
                return false;
            }
        }
        std::atomic_thread_fence(std::memory_order_release);
        g_mfg.extraLayersAlloc = i + 1;
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] MFG: Allocated %dx%d ring buffers lazily (%ux%u fmt=%d)\n",
            RING_SLOTS, g_mfg.extraLayersAlloc, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt);
    }
    return true;
}

static bool ensurePresentCmd(ID3D12Resource* bb) {
    if (!g_mfg.presentQueue || !bb) return false;
    if (!g_mfg.presentDev) {
        if (FAILED(g_mfg.presentQueue->GetDevice(IID_PPV_ARGS(&g_mfg.presentDev)))) return false;
    }
    if (!g_mfg.fence) {
        if (FAILED(g_mfg.presentDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.fence)))) return false;
        g_mfg.fenceEv = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    if (!g_mfg.paceFence) {
        if (SUCCEEDED(g_mfg.presentDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mfg.paceFence)))) {
            g_mfg.paceFenceG0Evt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            g_mfg.paceFenceG1Evt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        }
    }
    for (int i = 0; i < CMD_RING_SLOTS; i++) {
        if (!g_mfg.cmdAlloc[i]) {
            if (FAILED(g_mfg.presentDev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_mfg.cmdAlloc[i])))) return false;
        }
        if (!g_mfg.cmdList[i]) {
            if (FAILED(g_mfg.presentDev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_mfg.cmdAlloc[i], nullptr, IID_PPV_ARGS(&g_mfg.cmdList[i])))) return false;
            g_mfg.cmdList[i]->Close();
        }
    }
    return true;
}

// Acquire a non-stalling CommandList from the 32-slot ring (only waits if that 32-subframes-old slot is still busy)
static ID3D12GraphicsCommandList* beginPresentCmd(uint32_t& outSlot) {
    outSlot = (g_mfg.cmdIdx++) % CMD_RING_SLOTS;
    UINT64 needed = g_mfg.cmdFenceVal[outSlot];
    if (needed > 0 && g_mfg.fence->GetCompletedValue() < needed) {
        LARGE_INTEGER w0{}, w1{};
        QueryPerformanceCounter(&w0);
        g_mfg.fence->SetEventOnCompletion(needed, g_mfg.fenceEv);
        WaitForSingleObject(g_mfg.fenceEv, 500);
        QueryPerformanceCounter(&w1);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            double wMs = 1000.0 * double(w1.QuadPart - w0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
            double prev = g_mfg.maxBlitWaitMs.load(std::memory_order_relaxed);
            if (wMs > prev) g_mfg.maxBlitWaitMs.store(wMs, std::memory_order_relaxed);
        }
    }
    g_mfg.cmdAlloc[outSlot]->Reset();
    g_mfg.cmdList[outSlot]->Reset(g_mfg.cmdAlloc[outSlot], nullptr);
    return g_mfg.cmdList[outSlot];
}

// Non-blocking submit on presentQueue (ZERO CPU wait! GPU executes Copy -> Present strictly in-order!)
static void submitPresentCmdAsync(uint32_t slot) {
    g_mfg.cmdList[slot]->Close();
    ID3D12CommandList* lists[] = {g_mfg.cmdList[slot]};
    g_mfg.presentQueue->ExecuteCommandLists(1, lists);
    UINT64 fv = ++g_mfg.fenceVal;
    g_mfg.presentQueue->Signal(g_mfg.fence, fv);
    g_mfg.cmdFenceVal[slot] = fv;
}

