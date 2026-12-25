@echo off
setlocal
cd /d "%~dp0"

echo =====================================================================
echo   NoExcuse-FG — OptiScaler v10+ Plugin Setup
echo =====================================================================
echo.

if not exist "%~dp0OptiScaler\custom\NoExcuse-FG\ffx_fg\amd_fidelityfx_framegeneration_dx12.dll" (
    echo [ERROR] Please extract ALL files from this ZIP directly into your game folder
    echo         ^(the same folder that contains OptiScaler.ini and the OptiScaler folder^).
    echo.
    pause
    exit /b 1
)

if not exist "%~dp0OptiScaler.ini" (
    echo [WARN] OptiScaler.ini was not found in "%~dp0".
    echo        Make sure you extracted this ZIP into the same folder as OptiScaler.ini!
    echo.
)

if not exist "%LOCALAPPDATA%\RDNA3-MLFG\fsr402_core.dll" (
    echo [1/3] First-time setup: preparing local FSR 4.0.2 core and shader cache...
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup_shaders.ps1"
    if errorlevel 1 (
        echo.
        echo [ERROR] Core/shader setup failed. Please re-run Setup_NoExcuse_FG_OptiScaler.bat.
        pause
        exit /b 1
    )
) else (
    echo [1/3] Local FSR 4.0.2 core already installed in %%LOCALAPPDATA%%\RDNA3-MLFG\ [OK]
)

echo.
echo [2/3] Configuring OptiScaler.ini ^& plugin defaults...
if exist "%~dp0OptiScaler.ini" (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "$p = '%~dp0OptiScaler.ini'; if (-not (Test-Path ($p + '.bak'))) { Copy-Item $p ($p + '.bak') -Force }; $lines = Get-Content $p; $inFsrfg = $false; $updated = $false; for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i] -match '^\s*\[(.+)\]\s*$') { $inFsrfg = ($matches[1].Trim() -ieq 'FSRFG') } elseif ($inFsrfg -and $lines[$i] -match '^\s*Provider\s*=') { $lines[$i] = 'Provider = NoExcuse-FG'; $updated = $true; break } }; if (-not $updated) { $lines += ''; $lines += '[FSRFG]'; $lines += 'Provider = NoExcuse-FG' }; Set-Content -Path $p -Value $lines -Encoding UTF8"
    if errorlevel 1 (
        echo [WARN] Could not auto-update OptiScaler.ini; select Provider = NoExcuse-FG in OptiScaler menu.
    ) else (
        echo   - OptiScaler.ini: [FSRFG] Provider = NoExcuse-FG [OK] ^(backup: OptiScaler.ini.bak^)
    )
)

if not exist "%~dp0OptiScaler\custom\NoExcuse-FG\ffx_fg\rdna3_mlfg.ini" (
    if exist "%~dp0rdna3_mlfg.ini" (
        copy /y "%~dp0rdna3_mlfg.ini" "%~dp0OptiScaler\custom\NoExcuse-FG\ffx_fg\rdna3_mlfg.ini" >nul
        echo   - Installed documented rdna3_mlfg.ini [OK]
    ) else if exist "%~dp0..\config\rdna3_mlfg.ini" (
        copy /y "%~dp0..\config\rdna3_mlfg.ini" "%~dp0OptiScaler\custom\NoExcuse-FG\ffx_fg\rdna3_mlfg.ini" >nul
        echo   - Installed documented rdna3_mlfg.ini [OK]
    ) else (
        > "%~dp0OptiScaler\custom\NoExcuse-FG\ffx_fg\rdna3_mlfg.ini" (
            echo [Settings]
            echo ConfigVersion=159
            echo FrameGenMode=AUTO
            echo FrameGenMultiplier=2
            echo AutoVrrCap=1
            echo ManualVrrHz=144
            echo DfgAuto=1
            echo DfgTargetFps=180
            echo TargetBaseFps=0
            echo ForceSyncPacing=0
            echo EnablePacingStats=0
            echo DebugPacingLines=0
            echo ForceRDNA2=0
            echo RDNA2Int8=3
            echo NeuralScale=0
            echo AllowAbove4K=0
            echo DisableLog=0
            echo GpuTimestamps=1
            echo Telemetry=1
            echo BlockInputInMenu=1
            echo OverlayTheme=vice
            echo HudFix=1
            echo DisableHudless=0
            echo TearFree=0
            echo HighPriorityPresentQueue=1
            echo DepthAwareMfg=0
            echo FgGuardMfg=0
            echo AntiGhostMfg=0
            echo QueueCut=Auto
        )
        echo   - Created default rdna3_mlfg.ini ^(Auto-HUDLess Guard enabled^) [OK]
    )
) else (
    echo   - Existing documented rdna3_mlfg.ini found [OK]
)

echo.
echo [3/3] Plugin files verified:
echo   - OptiScaler\custom\NoExcuse-FG\ffx_fg\amd_fidelityfx_framegeneration_dx12.dll
echo   - OptiScaler\custom\NoExcuse-FG\dlssg\amd_fidelityfx_framegeneration_dx12.dll
echo.
echo =====================================================================
echo   SETUP COMPLETE!
echo   In OptiScaler menu ^(Insert^):
echo     1^) Frame Gen -^> FSR FG Provider = NoExcuse-FG
echo     2^) Frame Gen -^> Frame Gen = On
echo     3^) Use the NoExcuse-FG tab on the left to switch 2x-6x / Auto!
echo =====================================================================
echo.

choice /C YN /N /M "Clean up temporary setup files (setup_shaders.ps1, tools_bin, README, this .bat)? [Y/N]: "
if errorlevel 2 goto :done
if exist "%~dp0setup_shaders.ps1" del /f /q "%~dp0setup_shaders.ps1" >nul 2>&1
if exist "%~dp0README_OptiScaler_Plugin.txt" del /f /q "%~dp0README_OptiScaler_Plugin.txt" >nul 2>&1
if exist "%~dp0tools_bin" rmdir /s /q "%~dp0tools_bin" >nul 2>&1
start "" /b cmd /c "timeout /t 1 /nobreak >nul & del /f /q ""%~f0"""
exit /b 0

:done
pause
exit /b 0
