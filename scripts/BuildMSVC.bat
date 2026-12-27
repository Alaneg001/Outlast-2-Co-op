@echo off
setlocal enabledelayedexpansion

rem Alternative to Build.bat for machines without zig: uses Visual Studio 2022 (Build Tools).
rem   BuildMSVC.bat        build the mod and run the tests
rem   BuildMSVC.bat test   build and run the tests only
rem   BuildMSVC.bat notest build the mod without running the tests

for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "DIST=%ROOT%\dist"
set "OUT=%ROOT%\build\msvc"
set "SRC=%ROOT%\src"

if not defined VSCMD_VER (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" for /f "usebackq delims=" %%I in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
    if not defined VSDIR (
        echo [ERROR] Nie znaleziono Visual Studio 2022 z narzedziami C++.
        exit /b 1
    )
    call "!VSDIR!\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
)

if not exist "%DIST%" mkdir "%DIST%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

rem /MT: the DLL must not depend on the VC++ redistributable being installed.
set "CXXFLAGS=/nologo /std:c++20 /O2 /MT /EHsc /W3 /utf-8 /MP /Zi /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS"
set "LIBS=ws2_32.lib psapi.lib user32.lib kernel32.lib d3d11.lib dxgi.lib gdi32.lib winmm.lib"
set CORE="%SRC%\common\Logger.cpp" "%SRC%\common\PatternScan.cpp" "%SRC%\common\Detour64.cpp" "%SRC%\ue3\UE3Reflection.cpp" "%SRC%\coop\Config.cpp" "%SRC%\coop\UdpTransport.cpp" "%SRC%\coop\LanDiscovery.cpp" "%SRC%\coop\VoiceChat.cpp"
set MOD="%SRC%\coop\SteamManager.cpp" "%SRC%\coop\HeadAssetData.cpp" "%SRC%\coop\D3D11Overlay.cpp" "%SRC%\coop\RemotePuppet.cpp" "%SRC%\coop\WorldSync.cpp" "%SRC%\coop\WorldResync.cpp" "%SRC%\coop\MenuCanvas.cpp" "%SRC%\coop\CoopMenu.cpp" "%SRC%\coop\HudMenu.cpp" "%SRC%\coop\CoopEngine.cpp" "%SRC%\coop\CoopMain.cpp" "%SRC%\proxy\dinput8_proxy.cpp" "%SRC%\proxy\MouseHook.cpp"
set TESTS="%SRC%\dumper\SdkGenerator.cpp" "%ROOT%\tests\test_suite.cpp"

rem Every source is compiled once and in parallel. The two DLLs and the tests share the objects.
pushd "%OUT%\obj"
del /q *.obj 2>nul
if /i "%~1"=="test" (set SOURCES=%CORE% %TESTS%) else (set SOURCES=%CORE% %TESTS% %MOD%)
echo [1/3] Kompilacja...
cl %CXXFLAGS% /c %SOURCES% /Fd"%OUT%\obj\vc.pdb" || (popd & exit /b 1)
set CORE_OBJ=Logger.obj PatternScan.obj Detour64.obj UE3Reflection.obj Config.obj UdpTransport.obj LanDiscovery.obj VoiceChat.obj
set MOD_OBJ=SteamManager.obj HeadAssetData.obj D3D11Overlay.obj RemotePuppet.obj WorldSync.obj WorldResync.obj MenuCanvas.obj CoopMenu.obj HudMenu.obj CoopEngine.obj

if /i not "%~1"=="test" (
    echo [2/3] dinput8.dll i Outlast2Coop.dll...
    rc /nologo /fo "%OUT%\HeadAssetData.res" "%SRC%\coop\HeadAssetData.rc" || (popd & exit /b 1)
    link /nologo /DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO /DLL /DEF:"%SRC%\proxy\dinput8.def" /OUT:"%OUT%\dinput8.dll" /PDB:"%OUT%\dinput8.pdb" /PDBALTPATH:%%_PDB%% ^
        dinput8_proxy.obj MouseHook.obj !CORE_OBJ! !MOD_OBJ! "%OUT%\HeadAssetData.res" %LIBS% || (popd & exit /b 1)
    link /nologo /DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO /DLL /OUT:"%OUT%\Outlast2Coop.dll" /PDB:"%OUT%\Outlast2Coop.pdb" /PDBALTPATH:%%_PDB%% ^
        CoopMain.obj !CORE_OBJ! !MOD_OBJ! "%OUT%\HeadAssetData.res" %LIBS% || (popd & exit /b 1)
)

echo [3/3] test_suite.exe...
link /nologo /DEBUG /INCREMENTAL:NO /OUT:"%OUT%\test_suite.exe" /PDB:"%OUT%\test_suite.pdb" test_suite.obj SdkGenerator.obj !CORE_OBJ! ^
    ws2_32.lib psapi.lib user32.lib kernel32.lib winmm.lib || (popd & exit /b 1)
popd
pushd "%ROOT%"
if /i "%~1"=="notest" (
    echo [UWAGA] Testy pominiete / tests skipped.
    set "RC=0"
) else (
    "%OUT%\test_suite.exe"
    set "RC=!errorlevel!"
)
popd
if not "!RC!"=="0" (
    echo [ERROR] Testy nie przeszly, dist bez zmian.
    exit /b 1
)
if /i "%~1"=="test" exit /b 0

rem Publish only binaries that were built from sources that pass the tests.
for %%F in (dinput8.dll dinput8.pdb Outlast2Coop.dll Outlast2Coop.pdb) do copy /Y "%OUT%\%%F" "%DIST%\%%F" >nul || exit /b 1
copy /Y "%ROOT%\config\Outlast2Coop.ini" "%DIST%\Outlast2Coop.ini" >nul
copy /Y "%ROOT%\scripts\InstallMod.bat" "%DIST%\InstallMod.bat" >nul
echo [SUCCESS] Gotowe: %DIST%
exit /b 0
