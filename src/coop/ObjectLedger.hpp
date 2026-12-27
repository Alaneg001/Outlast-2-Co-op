#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace o2coop {

// Rejestr wersji wspolnych obiektow (drzwi, okna, kryjowki, skrzynie, barykady, blokady).
// Kazda lokalna zmiana dostaje nowszy numer. Gdy obaj gracze rusza ten sam obiekt naraz, wygrywa Host,
// wiec po obu stronach zawsze zostaje ten sam stan. Bez zaleznosci od silnika gry (testy automatyczne).
class ObjectLedger {
public:
    enum class Verdict : uint8_t { Apply, Ignore, Reject }; // Reject = zostaje nasz stan i trzeba go wyslac ponownie

    static constexpr float kContestSeconds = 1.0f; // okno, w ktorym dwie zmiany uznajemy za jednoczesne
    static constexpr float kQuietSeconds   = 3.0f;
    static constexpr float kSettleSeconds  = 3.0f;
    static constexpr int   kMaxFixes       = 4;    // na obiekt i etap, zeby dwie symulacje nie walczyly bez konca

    void Clear() { m_entries.clear(); }

    uint16_t Rev(uint64_t hash) const {
        const auto it = m_entries.find(hash);
        return it == m_entries.end() ? 0 : it->second.rev;
    }

    // Lokalna zmiana albo ponowne wyslanie naszego stanu
    uint16_t Bump(uint64_t hash, float now) {
        auto& e = m_entries[hash];
        e.localAt = e.touchedAt = now;
        return ++e.rev;
    }

    // Partner jest w trakcie trzymania obiektu (interacting) albo wlasnie go zmienil
    Verdict OnRemote(uint64_t hash, uint16_t rev, bool isHost, bool partnerHolds, float now) {
        auto& e = m_entries[hash];
        const int16_t ahead = static_cast<int16_t>(rev - e.rev);
        if (ahead <= 0 && !partnerHolds && now - e.localAt < kContestSeconds) {
            if (isHost) return Verdict::Reject;
            if (ahead < 0) return Verdict::Ignore; // Host dostanie nasza nowsza zmiane i sam rozstrzygnie
        }
        Raise(e, rev);
        e.touchedAt   = now;
        e.settling    = true;
        e.settleUntil = now + kSettleSeconds;
        return Verdict::Apply;
    }

    // Lokalny gracz trzyma obiekt i pomija cudzy stan. Jego nastepna zmiana musi byc nowsza.
    void Outrank(uint64_t hash, uint16_t rev) { Raise(m_entries[hash], rev); }

    // Po zmianie partnera gra jeszcze dokancza ruch po swojemu (drzwi dochodza do futryny). To nie jest nasza zmiana.
    // localCause = lokalny gracz lub wrog Hosta jest przy obiekcie, wiec to on mogl go ruszyc.
    bool ShouldSend(uint64_t hash, bool changed, bool localCause, float now) {
        const auto it = m_entries.find(hash);
        if (it == m_entries.end() || !it->second.settling) return changed;
        auto& e = it->second;
        if (!changed || localCause || now > e.settleUntil) {
            e.settling = false;
            return changed;
        }
        e.touchedAt = now;
        return false;
    }

    bool Quiet(uint64_t hash, float now) const {
        const auto it = m_entries.find(hash);
        return it == m_entries.end() || (now - it->second.touchedAt >= kQuietSeconds && !it->second.settling);
    }

    // Zgoda na poprawienie rozjazdu, ktory wykryla kontrola. Licznik zapobiega wiecznemu cofaniu.
    bool AllowFix(uint64_t hash) {
        auto& e = m_entries[hash];
        if (e.fixes >= kMaxFixes) return false;
        ++e.fixes;
        return true;
    }

private:
    struct Entry {
        uint16_t rev         = 0;
        uint8_t  fixes       = 0;
        bool     settling    = false;
        float    localAt     = -100.0f;
        float    touchedAt   = -100.0f;
        float    settleUntil = 0.0f;
    };
    static void Raise(Entry& e, uint16_t rev) {
        if (static_cast<int16_t>(rev - e.rev) > 0) e.rev = rev;
    }
    std::unordered_map<uint64_t, Entry> m_entries;
};

} // namespace o2coop
