@echo off
setlocal enabledelayedexpansion

rem Polski Windows = polskie komunikaty, kazdy inny = angielskie. O2COOP_LANG=pl lub en wymusza jezyk.
if not defined O2COOP_LANG (
    set "O2COOP_LANG=en"
    for /f "tokens=2,*" %%A in ('reg query "HKCU\Control Panel\International" /v LocaleName 2^>nul ^| "%SystemRoot%\System32\find.exe" "REG_SZ"') do (
        set "LOC=%%B"
        if /i "!LOC:~0,2!"=="pl" set "O2COOP_LANG=pl"
    )
)
if /i "%O2COOP_LANG%"=="pl" (call :TextPl) else (call :TextEn)

for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "DIST=%ROOT%\dist"
rem W paczce dla graczy pliki leza obok instalatora
if exist "%~dp0dinput8.dll" set "DIST=%~dp0."
set "STEAM_DIR=C:\Program Files (x86)\Steam"
set "GAME_SUB=steamapps\common\Outlast 2\Binaries\Win64"

rem Gra moze byc w dowolnej bibliotece Steama, takze na innym dysku
for /f "tokens=2,*" %%A in ('reg query "HKCU\Software\Valve\Steam" /v SteamPath 2^>nul ^| "%SystemRoot%\System32\find.exe" "REG_SZ"') do set "STEAM_DIR=%%B"
set "STEAM_DIR=%STEAM_DIR:/=\%"
set "GAME_DIR=%STEAM_DIR%\%GAME_SUB%"
if not exist "%GAME_DIR%\Outlast2.exe" if exist "%STEAM_DIR%\steamapps\libraryfolders.vdf" (
    for /f usebackq^ tokens^=2^,4^ delims^=^" %%A in ("%STEAM_DIR%\steamapps\libraryfolders.vdf") do if /i "%%A"=="path" (
        set "LIB=%%B"
        set "LIB=!LIB:\\=\!"
        if exist "!LIB!\%GAME_SUB%\Outlast2.exe" set "GAME_DIR=!LIB!\%GAME_SUB%"
    )
)

if not exist "%GAME_DIR%\Outlast2.exe" (
    echo [ERROR] !T_NOTFOUND!
    echo         !GAME_DIR!
    set /p "GAME_DIR=!T_ASKDIR! "
    set "GAME_DIR=!GAME_DIR:"=!"
    if not exist "!GAME_DIR!\Outlast2.exe" (
        echo [ERROR] !T_BADDIR!
        pause
        exit /b 1
    )
)

echo ==============================================================
echo  Outlast 2 Co-op Mod (2P) - !T_TITLE!
echo  !T_DIR! !GAME_DIR!
echo ==============================================================
echo.
echo  [1] !T_1!
echo  [2] !T_2!
echo  [3] !T_3!
echo.
set /p "CHOICE=!T_CHOICE! "

if "%CHOICE%"=="1" (
    if not exist "%DIST%\dinput8.dll" (
        echo [ERROR] !T_NODLL!
        pause
        exit /b 1
    )
    if exist "%GAME_DIR%\dinput8.dll" (
        rem Starsza wersja tego moda to nie jest cudzy plik do przywrocenia przy odinstalowaniu
        call :IsOurMod "%GAME_DIR%\dinput8.dll"
        if errorlevel 1 if not exist "%GAME_DIR%\dinput8.dll.prev-mod.bak" (
            copy /Y "%GAME_DIR%\dinput8.dll" "%GAME_DIR%\dinput8.dll.prev-mod.bak" >nul
            echo [INFO] !T_BACKUP!
        )
    )
    copy /Y "%DIST%\dinput8.dll" "%GAME_DIR%\dinput8.dll" >nul
    if errorlevel 1 (
        echo [ERROR] !T_COPYFAIL!
        pause
        exit /b 1
    )
    if not exist "%GAME_DIR%\Outlast2Coop.ini" (
        copy /Y "%DIST%\Outlast2Coop.ini" "%GAME_DIR%\Outlast2Coop.ini" >nul
    )
    echo [OK] !T_DONE!
    echo      !T_RUN!
    pause
    exit /b 0
)

if "%CHOICE%"=="2" (
    if exist "%GAME_DIR%\dinput8.dll" (
        call :IsOurMod "%GAME_DIR%\dinput8.dll"
        if errorlevel 1 (
            echo [INFO] !T_NOTOURS!
            pause
            exit /b 0
        )
        del /F /Q "%GAME_DIR%\dinput8.dll"
        if exist "%GAME_DIR%\dinput8.dll" (
            echo [ERROR] !T_DELFAIL!
            pause
            exit /b 1
        )
    )
    if exist "%GAME_DIR%\dinput8.dll.prev-mod.bak" (
        call :IsOurMod "%GAME_DIR%\dinput8.dll.prev-mod.bak"
        if errorlevel 1 (
            move /Y "%GAME_DIR%\dinput8.dll.prev-mod.bak" "%GAME_DIR%\dinput8.dll" >nul
            echo [INFO] !T_RESTORED!
        ) else (
            echo [INFO] !T_OLDBAK!
        )
    )
    echo [OK] !T_REMOVED!
    pause
    exit /b 0
)

exit /b 0

rem errorlevel 0 = plik jest dowolna wersja Outlast2Coop
:IsOurMod
"%SystemRoot%\System32\findstr.exe" /m /c:"Outlast2Coop" "%~1" >nul 2>&1
exit /b %errorlevel%

rem W tekstach nie moze byc wykrzyknika (delayed expansion)
:TextPl
set "T_NOTFOUND=Nie znaleziono Outlast2.exe w bibliotekach Steama. Sprawdzono m.in.:"
set "T_ASKDIR=Podaj pelna sciezke do folderu Binaries\Win64 gry Outlast 2:"
set "T_BADDIR=W tym folderze nie ma Outlast2.exe."
set "T_TITLE=Instalator"
set "T_DIR=Folder gry:"
set "T_1=Zainstaluj albo zaktualizuj mod"
set "T_2=Odinstaluj mod"
set "T_3=Wyjdz"
set "T_CHOICE=Wybierz opcje (1/2/3):"
set "T_NODLL=Brak pliku dinput8.dll obok instalatora. Rozpakuj cala paczke."
set "T_BACKUP=Zapisano kopie poprzedniego dinput8.dll jako dinput8.dll.prev-mod.bak"
set "T_COPYFAIL=Nie udalo sie skopiowac plikow. Zamknij Outlast 2 i sprobuj ponownie."
set "T_DONE=Zainstalowano Outlast 2 Co-op Mod."
set "T_RUN=Uruchom Outlast 2 przez Steam i nacisnij F1, aby otworzyc menu Co-op."
set "T_NOTOURS=Plik dinput8.dll w folderze gry nie nalezy do tego moda. Zostawiam bez zmian."
set "T_DELFAIL=Nie udalo sie usunac moda. Zamknij Outlast 2 i sprobuj ponownie."
set "T_RESTORED=Przywrocono poprzedni dinput8.dll z kopii zapasowej."
set "T_OLDBAK=Kopia dinput8.dll.prev-mod.bak to starsza wersja tego moda, wiec jej nie przywracam."
set "T_REMOVED=Odinstalowano Outlast 2 Co-op Mod."
exit /b 0

:TextEn
set "T_NOTFOUND=Outlast2.exe was not found in your Steam libraries. Checked, among others:"
set "T_ASKDIR=Enter the full path to the Binaries\Win64 folder of Outlast 2:"
set "T_BADDIR=There is no Outlast2.exe in that folder."
set "T_TITLE=Installer"
set "T_DIR=Game folder:"
set "T_1=Install or update the mod"
set "T_2=Uninstall the mod"
set "T_3=Exit"
set "T_CHOICE=Choose an option (1/2/3):"
set "T_NODLL=dinput8.dll is missing next to the installer. Extract the whole package first."
set "T_BACKUP=Saved the previous dinput8.dll as dinput8.dll.prev-mod.bak"
set "T_COPYFAIL=Could not copy the files. Close Outlast 2 and try again."
set "T_DONE=Outlast 2 Co-op Mod is installed."
set "T_RUN=Start Outlast 2 through Steam and press F1 to open the Co-op menu."
set "T_NOTOURS=The dinput8.dll in the game folder does not belong to this mod. Leaving it as it is."
set "T_DELFAIL=Could not remove the mod. Close Outlast 2 and try again."
set "T_RESTORED=Restored the previous dinput8.dll from the backup."
set "T_OLDBAK=The backup dinput8.dll.prev-mod.bak is an older version of this mod, so it is not restored."
set "T_REMOVED=Outlast 2 Co-op Mod is uninstalled."
exit /b 0
