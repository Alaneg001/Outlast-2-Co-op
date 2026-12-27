# Outlast 2 Co-op - source code

Source of the 2-player co-op mod for Outlast 2 (Steam, 64-bit), version 1.0.0.
Unofficial, not affiliated with Red Barrels.

## Build

Requirements: Windows 10 or 11 and Visual Studio 2022 (or Build Tools) with "Desktop development with C++".
No other libraries or downloads are needed.

1. Open a command prompt in this folder.
2. Run `scripts\BuildMSVC.bat notest`. It creates `dist\dinput8.dll`.
3. Run `scripts\MakeRelease.bat`. It creates `build\release\Outlast2Coop-1.0.0.zip`, with the same files as the download.

`scripts\BuildMSVC.bat` without `notest` also runs the unit tests.
Two builds are not byte-identical, because the linker stores timestamps and debug IDs in the DLL. In our test, a clean build differed from the released DLL in 25 of 48,517,120 bytes.

## What the DLL does

- The game loads `dinput8.dll` from its own folder. The DLL passes the original DirectInput calls on to the Windows one (`src/proxy`).
- It hooks functions inside the game process only, to read and change the game state and to draw the menu (`src/common/Detour64.cpp`, `src/coop/D3D11Overlay.cpp`, `src/proxy/MouseHook.cpp`). It does not open or inject into other processes.
- It connects the two players directly over UDP (default port 27788) or through the Steam API that comes with the game (`src/coop/UdpTransport.cpp`, `src/coop/SteamManager.cpp`, `src/coop/LanDiscovery.cpp`).
- It records the microphone for voice chat with the partner (`src/coop/VoiceChat.cpp`).
- It reads the keyboard for its shortcuts and text chat (`src/coop/CoopEngine.cpp`, `src/coop/HudMenu.cpp`).
- It writes its settings and log files in the game folder.

The DLL is large because the partner's head model and textures (`assets/head`) are embedded in it.
`scripts/InstallMod.bat` finds the Outlast 2 folder and copies or removes the mod files.
