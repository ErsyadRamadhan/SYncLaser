@echo off
setlocal enabledelayedexpansion

echo ========================================================
echo   Building LaserBridge Suite (Resolume to BEYOND)
echo ========================================================

set SCRIPT_DIR=%~dp0
cd /d "%SCRIPT_DIR%"

set ZIG="%SCRIPT_DIR%tools\zig\zig.exe"
if not exist %ZIG% (
    set ZIG="D:\Resolume Plugin\Abstract Smoke Effects\scratch\zig\zig.exe"
)

if not exist %ZIG% (
    echo [ERROR] Zig compiler not found!
    exit /b 1
)

set ZIG_GLOBAL_CACHE_DIR=%SCRIPT_DIR%build\zcache
if not exist "build" mkdir "build"
if not exist "build\presets" mkdir "build\presets"

echo [1/5] Compiling and Running Test Suite (test_suite.exe)...
%ZIG% c++ -target x86_64-windows-gnu -std=c++20 -O3 -Isrc tests\test_suite.cpp -o build\test_suite.exe -lws2_32 -lwinhttp -luser32
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile test_suite.exe!
    exit /b %ERRORLEVEL%
)

build\test_suite.exe
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Automated verification tests failed!
    exit /b %ERRORLEVEL%
)

echo.
echo [2/5] Compiling LaserBridge Device Bridge Server (LaserBridge_BeyondDevice.exe)...
%ZIG% c++ -target x86_64-windows-gnu -std=c++20 -O3 -Isrc src\bridge_server\bridge_server.cpp -o build\LaserBridge_BeyondDevice.exe -lws2_32 -lwinhttp -luser32
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile LaserBridge_BeyondDevice.exe!
    exit /b %ERRORLEVEL%
)

echo.
echo [3/5] Compiling Native Desktop Studio (LaserBridge_Studio.exe)...
%ZIG% c++ -target x86_64-windows-gnu -std=c++20 -O3 -municode -Wl,--subsystem,windows -Isrc src\desktop_app\main.cpp -o build\LaserBridge_Studio.exe -ld2d1 -ldwrite -ldwmapi -lcomdlg32 -lws2_32 -luser32 -lgdi32
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile LaserBridge_Studio.exe!
    exit /b %ERRORLEVEL%
)

echo.
echo [4/5] Compiling Resolume FFGL 2.1 Video Effect Plugin (FFGLLaserBridge.dll)...
set FFGL_SOURCES=vendor\ffgl\FFGL.cpp vendor\ffgl\FFGLLog.cpp vendor\ffgl\FFGLPluginInfo.cpp vendor\ffgl\FFGLPluginInfoData.cpp vendor\ffgl\FFGLPluginManager.cpp vendor\ffgl\FFGLPluginSDK.cpp vendor\ffgl\FFGLThumbnailInfo.cpp vendor\ffgl\ffglex\FFGLShader.cpp vendor\ffgl\ffglex\FFGLScreenQuad.cpp vendor\ffgl\ffglex\FFGLScopedShaderBinding.cpp vendor\ffgl\ffglex\FFGLScopedVAOBinding.cpp vendor\ffgl\ffglex\FFGLScopedBufferBinding.cpp vendor\ffgl\ffglex\FFGLScopedTextureBinding.cpp vendor\ffgl\ffglex\FFGLUtilities.cpp

%ZIG% c++ -target x86_64-windows-gnu -shared -std=c++20 -O3 -DGLEW_STATIC -DNDEBUG -Ivendor -Ivendor\ffgl -Ivendor\glew -Isrc -Lvendor\glew src\ffgl_plugin\FFGLLaserBridge.cpp %FFGL_SOURCES% vendor\glew\glew32s.lib -o build\FFGLLaserBridge.dll -lopengl32 -luser32 -lgdi32 -lws2_32 -lwinhttp
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile FFGLLaserBridge.dll!
    exit /b %ERRORLEVEL%
)

echo.
echo [5/5] Installing FFGL Plugin and Staging BEYONDIO.dll...
set RESOLUME_DIR=%USERPROFILE%\Documents\Resolume Arena\Extra Effects
if not exist "%RESOLUME_DIR%" mkdir "%RESOLUME_DIR%"
copy /Y "build\FFGLLaserBridge.dll" "%RESOLUME_DIR%\FFGLLaserBridge.dll" >nul

if exist "BEYONDIO.dll" (
    copy /Y "BEYONDIO.dll" "build\BEYONDIO.dll" >nul
) else if exist "C:\BEYOND5.5\BEYONDIO.dll" (
    copy /Y "C:\BEYOND5.5\BEYONDIO.dll" "build\BEYONDIO.dll" >nul
)

echo ========================================================
echo   SUCCESS! All deliverables built and staged:
echo     - build\test_suite.exe
echo     - build\LaserBridge_BeyondDevice.exe
echo     - build\LaserBridge_Studio.exe
echo     - build\FFGLLaserBridge.dll
echo     - build\BEYONDIO.dll
echo     - Installed to: %RESOLUME_DIR%\FFGLLaserBridge.dll
echo ========================================================
