#pragma once
#include "UE3Reflection.hpp"
#include "../common/Logger.hpp"

namespace o2coop::ue3 {

// Natywne funkcje Actor z numerem w bajtkodzie. Zwykly ProcessEvent po cichu ich nie wykonuje (patrz ScopedNativeCall).
// Numery odczytane z rejestracji GRegisterNative w Outlast2.exe.
enum class NativeFn : uint16_t {
    SetCollision = 262,
    SetLocation  = 267,
    SetRotation  = 299,
    FastTrace    = 548,
    SetPhysics   = 3970
};

inline void CallNative(ProcessEventFn origPE, UObject* obj, UObject* fn, void* parms, NativeFn id) {
    if (!origPE || !obj || !fn) return;
    const auto& refl = Reflection::Get();
    {
        const ScopedNativeCall open(refl, fn, static_cast<uint16_t>(id));
        // Zagniezdzone wywolanie widzi juz numer 0, wiec wpis do logu powstaje raz na numer i raz na niezgodnosc.
        static uint16_t reported[8]{};
        static int      reportedCount = 0;
        bool known = false;
        for (int i = 0; i < reportedCount; ++i) known |= reported[i] == static_cast<uint16_t>(id);
        if (!known && reportedCount < 8) {
            reported[reportedCount++] = static_cast<uint16_t>(id);
            uint16_t current = 0;
            refl.ReadAt(fn, ScopedNativeCall::kINativeOff, current);
            if (open.Active())     O2_LOG_INFO("NativeCall: funkcja %u odblokowana", static_cast<unsigned>(id));
            else if (current != 0) O2_LOG_WARN("NativeCall: oczekiwano numeru %u, jest %u. Gra odrzuci to wywolanie.",
                                               static_cast<unsigned>(id), static_cast<unsigned>(current));
        }
        origPE(obj, fn, parms, nullptr);
    }
}

} // namespace o2coop::ue3
