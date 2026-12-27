#include "LanDiscovery.hpp"
#include "../common/Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

namespace o2coop::net {

namespace {

struct Interface { uint32_t ip = 0, mask = 0; }; // network byte order

std::vector<Interface> ActiveInterfaces(SOCKET s) {
    std::vector<Interface> out;
    INTERFACE_INFO info[32]{};
    DWORD bytes = 0;
    if (WSAIoctl(s, SIO_GET_INTERFACE_LIST, nullptr, 0, info, sizeof(info), &bytes, nullptr, nullptr) != 0) return out;
    for (DWORD i = 0; i < bytes / sizeof(INTERFACE_INFO); ++i) {
        if (!(info[i].iiFlags & IFF_UP) || (info[i].iiFlags & IFF_LOOPBACK)) continue;
        const uint32_t ip = info[i].iiAddress.AddressIn.sin_addr.s_addr;
        if (ip) out.push_back({ ip, info[i].iiNetmask.AddressIn.sin_addr.s_addr });
    }
    return out;
}

// 255.255.255.255 leaves through one interface only. VPN adapters need their own broadcast address.
std::vector<uint32_t> BroadcastTargets(SOCKET s) {
    std::vector<uint32_t> out{ htonl(INADDR_LOOPBACK), htonl(INADDR_BROADCAST) };
    for (const auto& [ip, mask] : ActiveInterfaces(s)) {
        if (!mask || mask == 0xFFFFFFFFu) continue;
        const uint32_t target = ip | ~mask;
        if (std::find(out.begin(), out.end(), target) == out.end()) out.push_back(target);
    }
    return out;
}

} // namespace

std::vector<std::string> LocalAddresses() {
    std::vector<std::string> out;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return out;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET) {
        for (const auto& card : ActiveInterfaces(s)) {
            char ip[INET_ADDRSTRLEN]{};
            // 169.254.x.x: a card without a network
            if ((ntohl(card.ip) >> 16) != 0xA9FE && inet_ntop(AF_INET, &card.ip, ip, sizeof(ip))) out.emplace_back(ip);
        }
        closesocket(s);
    }
    WSACleanup();
    return out;
}

bool LanDiscovery::Start(uint16_t port, uint32_t durationMs, std::vector<HostAddress> known) {
    if (m_searching.load()) return false;
    Stop();
    m_stop.store(false);
    m_ready.store(false);
    m_searching.store(true);
    m_thread = std::thread(&LanDiscovery::Run, this, port, durationMs, std::move(known));
    return true;
}

void LanDiscovery::Stop() {
    m_stop.store(true);
    if (m_thread.joinable()) m_thread.join();
    m_searching.store(false);
    m_ready.store(false);
}

bool LanDiscovery::TakeResults(std::vector<LanHost>& out) {
    if (!m_ready.exchange(false)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    out = std::move(m_hosts);
    m_hosts.clear();
    return true;
}

void LanDiscovery::Run(uint16_t port, uint32_t durationMs, std::vector<HostAddress> known) {
    std::vector<LanHost> hosts;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s != INVALID_SOCKET) {
            BOOL on = TRUE;
            setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
            // An ICMP "port unreachable" from localhost must not break recvfrom().
            BOOL reset = FALSE;
            DWORD bytes = 0;
            WSAIoctl(s, 0x9800000C /* SIO_UDP_CONNRESET */, &reset, sizeof(reset), nullptr, 0, &bytes, nullptr, nullptr);
            sockaddr_in local{};
            local.sin_family = AF_INET;
            bind(s, reinterpret_cast<const sockaddr*>(&local), sizeof(local));

            WireHeader hdr{};
            hdr.flags = WF_Discover;
            std::random_device device;
            while (hdr.session == 0) hdr.session = device();
            uint8_t request[sizeof(WireHeader) + sizeof(PacketLanInfo)]{};
            std::memcpy(request, &hdr, sizeof(hdr));

            std::vector<sockaddr_in> targets;
            const auto addTarget = [&](uint32_t address, uint16_t targetPort) {
                sockaddr_in to{};
                to.sin_family      = AF_INET;
                to.sin_port        = htons(targetPort);
                to.sin_addr.s_addr = address;
                targets.push_back(to);
            };
            for (uint32_t target : BroadcastTargets(s)) addTarget(target, port);
            for (const auto& host : known) {
                in_addr address{};
                if (inet_pton(AF_INET, host.ip.c_str(), &address) == 1) addTarget(address.s_addr, host.port);
            }
            using clock = std::chrono::steady_clock;
            const auto end = clock::now() + std::chrono::milliseconds(durationMs);
            auto nextSend  = clock::now();
            auto sentAt    = nextSend;
            while (!m_stop.load() && clock::now() < end) {
                if (clock::now() >= nextSend) {
                    nextSend += std::chrono::milliseconds(400);
                    sentAt = clock::now();
                    for (const auto& to : targets) {
                        sendto(s, reinterpret_cast<const char*>(request), sizeof(request), 0,
                               reinterpret_cast<const sockaddr*>(&to), sizeof(to));
                    }
                }
                fd_set set{};
                FD_ZERO(&set);
                FD_SET(s, &set);
                timeval tv{ 0, 50000 };
                if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;

                uint8_t buf[512]{};
                sockaddr_in from{};
                int fromLen = sizeof(from);
                const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                       reinterpret_cast<sockaddr*>(&from), &fromLen);
                if (n != static_cast<int>(sizeof(WireHeader) + sizeof(PacketLanInfo))) continue;
                WireHeader reply{};
                std::memcpy(&reply, buf, sizeof(reply));
                if (reply.magic != kWireMagic || reply.version != kProtocolVersion ||
                    reply.flags != WF_DiscoverReply || reply.session != hdr.session) continue;
                PacketLanInfo info{};
                std::memcpy(&info, buf + sizeof(reply), sizeof(info));
                info.playerName[sizeof(info.playerName) - 1] = 0;
                info.checkpointName[sizeof(info.checkpointName) - 1] = 0;
                char ip[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                const auto same = std::find_if(hosts.begin(), hosts.end(),
                                               [&](const LanHost& h) { return h.instanceId == info.instanceId; });
                if (same != hosts.end()) {
                    const auto known = [&](const HostAddress& a) { return a.ip == ip && a.port == info.port; };
                    if (!known({ same->ip, same->port }) && std::none_of(same->also.begin(), same->also.end(), known))
                        same->also.push_back({ ip, info.port });
                    continue;
                }
                hosts.push_back({ ip, info.port, info.instanceId, info.busy != 0, info.playerName, info.checkpointName,
                                  std::max(1, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - sentAt).count())) });
            }
            closesocket(s);
        }
        WSACleanup();
    }
    O2_LOG_INFO("LanDiscovery: znaleziono hostow: %zu (port %u)", hosts.size(), port);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hosts = std::move(hosts);
    }
    m_ready.store(true);
    m_searching.store(false);
}

} // namespace o2coop::net
