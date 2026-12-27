#pragma once
#include "Packets.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2coop::net {

struct HostAddress {
    std::string ip;
    uint16_t    port = 0;
};

struct LanHost {
    std::string ip;
    uint16_t    port = 0;
    uint32_t    instanceId = 0;
    bool        busy = false;
    std::string playerName;
    std::string checkpointName;
    int         pingMs = 0;
    std::vector<HostAddress> also; // ten sam Host widziany przez inne sieci, np. VPN
};

// Adresy IPv4 tego komputera, bez petli zwrotnej
std::vector<std::string> LocalAddresses();

// Szuka Hosta UDP w sieci lokalnej i w sieciach VPN (Radmin, ZeroTier, Hamachi) przez broadcast.
class LanDiscovery {
public:
    LanDiscovery() = default;
    ~LanDiscovery() { Stop(); }

    LanDiscovery(const LanDiscovery&) = delete;
    LanDiscovery& operator=(const LanDiscovery&) = delete;

    // known: znane adresy, ktore pytamy wprost, bo broadcast nie wychodzi poza siec lokalna
    bool Start(uint16_t port, uint32_t durationMs = 1500, std::vector<HostAddress> known = {});
    void Stop();

    bool IsSearching() const { return m_searching.load(); }
    // Zwraca true dokladnie raz po zakonczeniu wyszukiwania
    bool TakeResults(std::vector<LanHost>& out);

private:
    void Run(uint16_t port, uint32_t durationMs, std::vector<HostAddress> known);

    std::thread          m_thread;
    std::atomic<bool>    m_searching{ false };
    std::atomic<bool>    m_stop{ false };
    std::atomic<bool>    m_ready{ false };
    std::mutex           m_mutex;
    std::vector<LanHost> m_hosts;
};

} // namespace o2coop::net
