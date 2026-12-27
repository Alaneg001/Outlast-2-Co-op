#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>

namespace o2coop {

// Klawisze pisane w czacie i w polach menu. Gra nie moze ich zobaczyc, bo postac chodzilaby podczas pisania.
struct TypedKey {
    int     vk = 0;
    wchar_t chars[4]{};
    int     count = 0;
};

struct KeyCapture {
    static constexpr uint64_t kLateMs = 200;

    std::mutex            mutex;
    bool                  typing = false; // przechwytuj wszystko
    bool                  menu   = false; // otwarte menu zaslania gre, wiec zabiera cala klawiature
    int                   wheel  = 0;     // obroty kolka od ostatniego odczytu, > 0 = w gore
    bool                  held[256]{};    // klawisz nalezy do moda az do puszczenia
    uint64_t              heldSince[256]{};
    std::vector<TypedKey> queue;

    void Hold(int vk) {
        held[vk]      = true;
        heldSince[vk] = GetTickCount64();
    }

    static bool IsMenuKey(int vk) {
        return vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_RETURN || vk == VK_ESCAPE;
    }

    // Puszczenie przycisku zawsze dochodzi do gry, inaczej uznalaby, ze jest dalej wcisniety.
    // menuOpen = false: gra traci tylko klikniecia, a ruch widzi dalej.
    bool FilterMouse(UINT msg, WPARAM wParam, bool menuOpen) {
        if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP) return false;
        if (!menuOpen) return msg != WM_MOUSEMOVE && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL;
        if (msg == WM_MOUSEWHEEL) {
            std::lock_guard<std::mutex> lock(mutex);
            wheel += GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1 : -1;
        }
        return true;
    }

    // true = komunikat nie trafia do gry
    bool Filter(UINT msg, WPARAM wParam, LPARAM lParam) {
        std::lock_guard<std::mutex> lock(mutex);
        if (msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR) return typing;
        const int vk = static_cast<int>(wParam & 0xFF);
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            held[vk] = false;
            return false; // gra musi zobaczyc puszczenie klawisza wcisnietego przed otwarciem czatu
        }
        if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return false;
        if (msg == WM_SYSKEYDOWN && (vk == VK_F4 || vk == VK_TAB)) return false;

        if (held[vk]) {
            // PollInput reads the key state directly, so the message about the same press can arrive later.
            const bool repeat = (lParam & (1 << 30)) != 0;
            if (repeat || GetTickCount64() - heldSince[vk] < kLateMs) return true;
            held[vk] = false;
        }
        if (typing) {
            if (queue.size() < 256) {
                TypedKey key{};
                key.vk = vk;
                BYTE state[256]{};
                GetKeyboardState(state);
                // Flag 4: do not disturb the dead-key state of the window.
                key.count = std::clamp(ToUnicodeEx(vk, (lParam >> 16) & 0xFF, state, key.chars, 4, 4, GetKeyboardLayout(0)), 0, 4);
                queue.push_back(key);
            }
            return true;
        }
        if (menu) {
            Hold(vk);
            return true;
        }
        return false;
    }
};

} // namespace o2coop
