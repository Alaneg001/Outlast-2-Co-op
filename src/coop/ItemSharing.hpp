#pragma once
#include "Packets.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>

namespace o2coop {

// Rozliczenie wymiany przedmiotow. Przedmiot jest zawsze u jednego z graczy albo w drodze: nadawca oddaje
// go od razu, a gdy odbiorca odmowi lub polaczenie padnie, przedmiot wraca. Bez zaleznosci od silnika gry.
class ItemSharing {
public:
    static constexpr int kItems = 2; // 0 = bateria, 1 = bandaz

    net::PacketItemGift Send(int item) {
        net::PacketItemGift gift{};
        gift.item   = static_cast<uint8_t>(item);
        gift.giftId = ++m_nextId;
        m_inFlight[gift.giftId] = item;
        return gift;
    }

    // Zwraca numer przedmiotu, ktorego dotyczy odpowiedz, albo -1 dla nieznanej wymiany
    int OnReply(const net::PacketItemGift& reply) {
        const auto it = m_inFlight.find(reply.giftId);
        if (it == m_inFlight.end()) return -1;
        const int item = it->second;
        m_inFlight.erase(it);
        if (reply.action == net::ItemGiftAction::Refuse) ++m_refund[item];
        return item;
    }

    void OnLinkLost() {
        for (const auto& [id, item] : m_inFlight) ++m_refund[item];
        m_inFlight.clear();
    }

    int  PendingRefund(int item) const { return m_refund[item]; }
    void ClearRefund(int item) { m_refund[item] = 0; }

private:
    uint16_t                          m_nextId = 0;
    std::unordered_map<uint16_t, int> m_inFlight;
    std::array<int, kItems>           m_refund{};
};

} // namespace o2coop
