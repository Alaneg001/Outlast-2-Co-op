#pragma once
#include <cctype>
#include <cstdlib>
#include <string>

namespace o2coop::keys {

// Kody klawiszy sa rowne kodom VK_* z Windows. 0 = funkcja bez klawisza.
inline constexpr int kF1 = 0x70;
inline constexpr int kMouseMiddle = 0x04, kMouse4 = 0x05, kMouse5 = 0x06;

// Klawisze zajete na stale przez mod: F1, F6, F7, F8, T (czat), V (mikrofon)
inline bool IsReserved(int vk) {
    return vk == kF1 || (vk >= kF1 + 5 && vk <= kF1 + 7) || vk == 'T' || vk == 'V';
}

inline std::string Name(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= kF1 && vk < kF1 + 12) return "F" + std::to_string(vk - kF1 + 1);
    if (vk == kMouseMiddle) return "MOUSE3";
    if (vk == kMouse4) return "MOUSE4";
    if (vk == kMouse5) return "MOUSE5";
    return "NONE";
}

// Nieznana lub zajeta nazwa daje klawisz domyslny
inline int Parse(std::string text, int fallback) {
    std::string s;
    for (char c : text) if (!std::isspace(static_cast<unsigned char>(c))) s += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (s == "NONE") return 0;
    int vk = 0;
    if (s.size() == 1 && std::isalnum(static_cast<unsigned char>(s[0]))) vk = s[0];
    else if (s == "MOUSE3") vk = kMouseMiddle;
    else if (s == "MOUSE4") vk = kMouse4;
    else if (s == "MOUSE5") vk = kMouse5;
    else if (s.size() >= 2 && s.size() <= 3 && s[0] == 'F') {
        const int n = std::atoi(s.c_str() + 1);
        if (n >= 1 && n <= 12) vk = kF1 + n - 1;
    }
    return vk == 0 || IsReserved(vk) ? fallback : vk;
}

} // namespace o2coop::keys
