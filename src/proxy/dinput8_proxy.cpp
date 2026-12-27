// dinput8.dll Proxy Loader dla Outlast 2 (Binaries\Win64\dinput8.dll)
// Przekierowuje wszystkie wywolania DirectInput8 do System32\dinput8.dll i startuje Outlast2Coop.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../coop/CoopEngine.hpp"
#include "MouseHook.hpp"

#include <mutex>

namespace {

HMODULE    g_realDInput8 = nullptr;
std::mutex g_loadMutex;

using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
using DllNoArgFn           = HRESULT(WINAPI*)();
using DllGetClassObjectFn  = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);

DirectInput8CreateFn g_pDirectInput8Create = nullptr;
DllNoArgFn           g_pDllCanUnloadNow    = nullptr;
DllGetClassObjectFn  g_pDllGetClassObject  = nullptr;
DllNoArgFn           g_pDllRegisterServer  = nullptr;
DllNoArgFn           g_pDllUnregisterServer = nullptr;

void EnsureRealDInput8Loaded() {
    if (g_realDInput8) return;
    std::lock_guard<std::mutex> lock(g_loadMutex);
    if (g_realDInput8) return;

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring path = std::wstring(sysDir) + L"\\dinput8.dll";

    g_realDInput8 = LoadLibraryW(path.c_str());
    if (g_realDInput8) {
        g_pDirectInput8Create  = reinterpret_cast<DirectInput8CreateFn>(GetProcAddress(g_realDInput8, "DirectInput8Create"));
        g_pDllCanUnloadNow     = reinterpret_cast<DllNoArgFn>(GetProcAddress(g_realDInput8, "DllCanUnloadNow"));
        g_pDllGetClassObject   = reinterpret_cast<DllGetClassObjectFn>(GetProcAddress(g_realDInput8, "DllGetClassObject"));
        g_pDllRegisterServer   = reinterpret_cast<DllNoArgFn>(GetProcAddress(g_realDInput8, "DllRegisterServer"));
        g_pDllUnregisterServer = reinterpret_cast<DllNoArgFn>(GetProcAddress(g_realDInput8, "DllUnregisterServer"));
    }
}

DWORD WINAPI StartupThread(LPVOID hModVoid) {
    o2coop::CoopEngine::Get().Run(static_cast<HMODULE>(hModVoid));
    return 0;
}

} // namespace

extern "C" {

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, void* punkOuter) {
    EnsureRealDInput8Loaded();
    if (!g_pDirectInput8Create) return E_FAIL;
    const HRESULT hr = g_pDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
    if (SUCCEEDED(hr) && ppvOut) HookGameMouse(*ppvOut);
    return hr;
}

HRESULT WINAPI Proxy_DllCanUnloadNow() {
    EnsureRealDInput8Loaded();
    return g_pDllCanUnloadNow ? g_pDllCanUnloadNow() : S_FALSE;
}

HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    EnsureRealDInput8Loaded();
    return g_pDllGetClassObject ? g_pDllGetClassObject(rclsid, riid, ppv) : CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI Proxy_DllRegisterServer() {
    EnsureRealDInput8Loaded();
    return g_pDllRegisterServer ? g_pDllRegisterServer() : E_FAIL;
}

HRESULT WINAPI Proxy_DllUnregisterServer() {
    EnsureRealDInput8Loaded();
    return g_pDllUnregisterServer ? g_pDllUnregisterServer() : E_FAIL;
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID) {
    if (ulReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        HANDLE th = CreateThread(nullptr, 0, StartupThread, hModule, 0, nullptr);
        if (th) CloseHandle(th);
    } else if (ulReason == DLL_PROCESS_DETACH) {
        o2coop::CoopEngine::Get().Shutdown();
    }
    return TRUE;
}
