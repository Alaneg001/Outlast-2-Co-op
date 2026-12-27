// Outlast2Coop.dll - Wersja do recznego wstrzykiwania (Injector.exe) z obsluga odpinania klawiszem END
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "CoopEngine.hpp"

namespace {

DWORD WINAPI InjectableEntryThread(LPVOID hModVoid) {
    o2coop::CoopEngine::Get().Run(static_cast<HMODULE>(hModVoid), true);
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID) {
    if (ulReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        HANDLE th = CreateThread(nullptr, 0, InjectableEntryThread, hModule, 0, nullptr);
        if (th) CloseHandle(th);
    } else if (ulReason == DLL_PROCESS_DETACH) {
        o2coop::CoopEngine::Get().Shutdown();
    }
    return TRUE;
}
