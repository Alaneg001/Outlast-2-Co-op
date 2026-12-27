#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

namespace o2coop {

// Samodzielny x64 inline detour hooker:
// - Dekoduje instrukcje prologu x64 (w tym obsluguje relokacje RIP-relative typu mov rax, [rip+__security_cookie])
// - Alokuje trampoline w promieniu +/-1.5 GB od funkcji docelowej (gdy mozliwe)
// - Zamraza pozostale watki na czas atomowej podmiany bajtow (Install i Uninstall)
// - Opcjonalnie mozna kompilowac z -DUSE_MINHOOK, aby przekierowac backend do biblioteki MinHook
class Detour64 {
public:
    Detour64() = default;
    ~Detour64();

    Detour64(const Detour64&) = delete;
    Detour64& operator=(const Detour64&) = delete;

    bool Install(void* targetFunc, void* hookFunc, std::function<void(void* trampoline)> onBeforePatch = nullptr);
    void Uninstall();

    bool  IsInstalled() const { return m_installed; }
    void* Trampoline() const  { return m_trampoline; }

    template <typename Fn>
    Fn Original() const {
        return reinterpret_cast<Fn>(m_trampoline);
    }

    // Zwraca bezpieczna dlugosc patcha (>= minBytes) lub 0 jesli prolog jest nieobslugiwany
    static size_t ComputeSafePatchLength(const uint8_t* code, size_t minBytes, bool allowRipRelative);

private:
    void*   m_target     = nullptr;
    void*   m_trampoline = nullptr;
    size_t  m_patchLen   = 0;
    uint8_t m_origBytes[48]{};
    bool    m_installed  = false;
};

} // namespace o2coop
