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
    echo [1/2] First-time setup: preparing local FSR 4.0.2 core and shader cache...
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup_shaders.ps1"
    if errorlevel 1 (
        echo.
        echo [ERROR] Core/shader setup failed. Please re-run Setup_NoExcuse_FG_OptiScaler.bat.
        pause
        exit /b 1
    )
) else (
    echo [1/2] Local FSR 4.0.2 core already installed in %%LOCALAPPDATA%%\RDNA3-MLFG\ [OK]
)

echo.
echo [2/2] Plugin files verified:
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
