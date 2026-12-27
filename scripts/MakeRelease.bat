@echo off
setlocal
rem Paczka dla graczy: tylko pliki moda, bez .pdb, narzedzi i zrzutu SDK.
rem Najpierw uruchom BuildMSVC.bat, bo to on kopiuje do dist wersje, ktora przeszla testy.
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "PKG=%ROOT%\build\release\Outlast2Coop"
for /f "tokens=3" %%V in ('%SystemRoot%\System32\findstr.exe /c:"define O2COOP_VERSION " "%ROOT%\src\coop\Version.hpp"') do set "VER=%%~V"
set "ZIP=%ROOT%\build\release\Outlast2Coop-%VER%.zip"

if not exist "%ROOT%\dist\dinput8.dll" (
    echo [ERROR] Brak dist\dinput8.dll. Uruchom najpierw scripts\BuildMSVC.bat.
    exit /b 1
)
if not exist "%PKG%" mkdir "%PKG%"
copy /Y "%ROOT%\dist\dinput8.dll" "%PKG%\" >nul || exit /b 1
copy /Y "%ROOT%\config\Outlast2Coop.ini" "%PKG%\" >nul || exit /b 1
copy /Y "%ROOT%\scripts\InstallMod.bat" "%PKG%\" >nul || exit /b 1
copy /Y "%ROOT%\release\README.txt" "%PKG%\" >nul || exit /b 1
copy /Y "%ROOT%\release\CZYTAJ.txt" "%PKG%\" >nul || exit /b 1
copy /Y "%ROOT%\release\CREDITS.txt" "%PKG%\" >nul || exit /b 1
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -Command "Compress-Archive -LiteralPath $env:PKG -DestinationPath $env:ZIP -Force" || exit /b 1

"%SystemRoot%\System32\findstr.exe" /i /m /c:"%USERPROFILE%" "%PKG%\dinput8.dll" >nul 2>&1 && echo [UWAGA] dinput8.dll zawiera sciezke z nazwa uzytkownika. Zbuduj go przez BuildMSVC.bat.
"%SystemRoot%\System32\findstr.exe" /c:"[UZUPELNIJ" "%PKG%\CREDITS.txt" >nul && echo [UWAGA] Uzupelnij release\CREDITS.txt przed publikacja.
echo [SUCCESS] %ZIP%
exit /b 0
