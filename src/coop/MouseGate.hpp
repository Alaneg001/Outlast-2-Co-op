#pragma once
#include <atomic>
#include <cstdint>

namespace o2coop {

// Czyja jest mysz. Okno gry i DirectInput pytaja o to przy kazdym zdarzeniu.
enum class MouseGate : uint8_t {
    Game,
    NoClicks, // kursor stoi na przycisku Co-op w menu gry
    Menu      // otwarte menu Co-op: gra nie widzi ani ruchu, ani klikniec
};

struct MouseGateState {
    std::atomic<MouseGate> mode{ MouseGate::Game };
    std::atomic<uint64_t>  untilMs{ 0 };

    // Zgoda wygasa, bo w czasie ladowania mapy nikt jej nie odnawia, a gra musi wtedy odzyskac wejscie.
    void Set(MouseGate m, uint64_t nowMs) {
        untilMs.store(nowMs + 500, std::memory_order_relaxed);
        mode.store(m, std::memory_order_relaxed);
    }
    MouseGate Get(uint64_t nowMs) const {
        return nowMs < untilMs.load(std::memory_order_relaxed) ? mode.load(std::memory_order_relaxed) : MouseGate::Game;
    }
};

inline MouseGateState g_mouseGate;

} // namespace o2coop
