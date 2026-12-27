#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <string_view>

namespace o2coop {

// Jezyk tekstow dla gracza. Logi zostaja po polsku.
inline std::atomic<bool> g_polish{ false };

// code: "pl", "en" albo cokolwiek innego = jezyk Windowsa
inline void SetLanguage(std::string_view code) {
    g_polish.store(code == "pl" || (code != "en" && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_POLISH),
                   std::memory_order_relaxed);
}

inline bool IsPolish() { return g_polish.load(std::memory_order_relaxed); }

inline const char* Tr(const char* polish, const char* english) { return IsPolish() ? polish : english; }

} // namespace o2coop
