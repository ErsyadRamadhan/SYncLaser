@echo off
title LaserBridge Studio
cd /d "%~dp0build"

if /I "%~1"=="--headless" (
    echo ======================================================
    echo   LaserBridge Beyond Device Bridge ^(--headless CLI^)
    echo   Resolume Arena ^<--^> Pangolin BEYOND
    echo ======================================================
    LaserBridge_BeyondDevice.exe %*
    if %ERRORLEVEL% NEQ 0 (
        echo.
        echo [ERROR] Bridge exited with code %ERRORLEVEL%
        pause
    )
    exit /b %ERRORLEVEL%
)

if exist "LaserBridge_Studio.exe" (
    start "" "LaserBridge_Studio.exe"
) else (
    LaserBridge_BeyondDevice.exe --headless
)
