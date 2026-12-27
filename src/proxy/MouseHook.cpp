#include "MouseHook.hpp"
#include "../coop/MouseGate.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <atomic>
#include <cstring>

namespace {

using o2coop::MouseGate;

// Kolejnosc metod w IDirectInput8 i IDirectInputDevice8
constexpr int kCreateDevice = 3, kGetDeviceState = 9, kGetDeviceData = 10;

constexpr GUID  kSysMouse{ 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
constexpr DWORD kButtons = offsetof(DIMOUSESTATE, rgbButtons);

using CreateDeviceFn   = HRESULT(STDMETHODCALLTYPE*)(void*, REFGUID, void**, IUnknown*);
using GetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, void*);
using GetDeviceDataFn  = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, DIDEVICEOBJECTDATA*, DWORD*, DWORD);

CreateDeviceFn     g_createDevice   = nullptr;
GetDeviceStateFn   g_getDeviceState = nullptr;
GetDeviceDataFn    g_getDeviceData  = nullptr;
std::atomic<void*> g_mouse{ nullptr };
bool               g_swallowed[8]{}; // przycisk wcisniety w menu nalezy do menu az do puszczenia

template <class Fn>
bool PatchSlot(void* object, int slot, Fn replacement, Fn& original) {
    void** entry = *static_cast<void***>(object) + slot;
    if (*entry == reinterpret_cast<void*>(replacement)) return true;
    if (original) return false; // inna tablica metod niz ta juz podpieta
    DWORD old = 0;
    if (!VirtualProtect(entry, sizeof(void*), PAGE_READWRITE, &old)) return false;
    original = reinterpret_cast<Fn>(*entry);
    *entry   = reinterpret_cast<void*>(replacement);
    VirtualProtect(entry, sizeof(void*), old, &old);
    return true;
}

HRESULT STDMETHODCALLTYPE HookGetDeviceState(void* self, DWORD size, void* data) {
    const HRESULT hr = g_getDeviceState(self, size, data);
    if (FAILED(hr) || !data || self != g_mouse.load(std::memory_order_relaxed) || size < sizeof(DIMOUSESTATE)) return hr;
    const MouseGate gate  = o2coop::g_mouseGate.Get(GetTickCount64());
    auto*           state = static_cast<BYTE*>(data);
    if (gate == MouseGate::Menu) std::memset(state, 0, kButtons);
    for (DWORD i = 0; i < 8 && kButtons + i < size; ++i) {
        const bool down = (state[kButtons + i] & 0x80) != 0;
        g_swallowed[i] = down && (g_swallowed[i] || gate != MouseGate::Game);
        if (g_swallowed[i]) state[kButtons + i] = 0;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE HookGetDeviceData(void* self, DWORD size, DIDEVICEOBJECTDATA* data, DWORD* count, DWORD flags) {
    const HRESULT hr = g_getDeviceData(self, size, data, count, flags);
    if (FAILED(hr) || !data || !count || self != g_mouse.load(std::memory_order_relaxed) || size != sizeof(DIDEVICEOBJECTDATA)) return hr;
    const MouseGate gate = o2coop::g_mouseGate.Get(GetTickCount64());
    if (gate == MouseGate::Game) return hr;
    DWORD kept = 0;
    for (DWORD i = 0; i < *count; ++i) {
        const bool button = data[i].dwOfs >= kButtons;
        // Puszczenie przycisku zawsze dochodzi do gry
        if (button ? (data[i].dwData & 0x80) == 0 : gate == MouseGate::NoClicks) data[kept++] = data[i];
    }
    *count = kept;
    return hr;
}

HRESULT STDMETHODCALLTYPE HookCreateDevice(void* self, REFGUID guid, void** device, IUnknown* outer) {
    const HRESULT hr = g_createDevice(self, guid, device, outer);
    if (SUCCEEDED(hr) && device && *device && std::memcmp(&guid, &kSysMouse, sizeof(GUID)) == 0 &&
        PatchSlot(*device, kGetDeviceState, &HookGetDeviceState, g_getDeviceState) &&
        PatchSlot(*device, kGetDeviceData, &HookGetDeviceData, g_getDeviceData)) {
        g_mouse.store(*device, std::memory_order_relaxed);
    }
    return hr;
}

} // namespace

void HookGameMouse(void* directInput8) {
    if (directInput8) PatchSlot(directInput8, kCreateDevice, &HookCreateDevice, g_createDevice);
}
