#include "UdpTransport.hpp"
#include "../common/Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <cstring>
#include <random>

namespace o2coop::net {

namespace {

uint64_t NowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

inline bool SeqMoreRecent(uint16_t s1, uint16_t s2) {
    return static_cast<int16_t>(s1 - s2) > 0;
}

// Keep the entire sequence span inside the receiver's reorder window,
// even when later packets are acknowledged before the missing one.
constexpr uint16_t kReliableWindow = 64;

constexpr uint64_t kUdpTimeoutMs   = 8000;
// Steam P2P is pumped by the game thread, which stalls while a level loads.
// A partner who quits is reported by the lobby at once, so this may cover a slow hard drive.
constexpr uint64_t kSteamTimeoutMs = 45000;
constexpr uint64_t kPingIntervalMs = 500;
// A restarted game on the same PC gets a new port. Let it replace its silent predecessor.
constexpr uint64_t kTakeoverIdleMs = 2000;

uint32_t RandomId() {
    static std::mutex mutex;
    static std::random_device device;
    std::lock_guard<std::mutex> lock(mutex);
    uint32_t id = 0;
    while (id == 0 || static_cast<uint16_t>(id) == 0) id = device();
    return id;
}

// High-rate absolute states: only the newest one per actor matters.
bool IsSupersedable(PacketType type) {
    return type == PacketType::DoorEvent || type == PacketType::WindowEvent ||
           type == PacketType::HidePropEvent || type == PacketType::PushableEvent;
}

bool SameActor(const ReliableMessage& a, const ReliableMessage& b) {
    static_assert(offsetof(PacketDoorEvent, actorHash) == 0 && offsetof(PacketWindowEvent, actorHash) == 0 &&
                  offsetof(PacketHidePropEvent, actorHash) == 0 && offsetof(PacketPushableEvent, actorHash) == 0);
    return a.type == b.type && a.payload.size() == b.payload.size() &&
           std::memcmp(a.payload.data(), b.payload.data(), sizeof(uint64_t)) == 0;
}

bool IsInitialHandshake(const uint8_t* data, size_t len) {
    if (len != sizeof(WireHeader) + sizeof(PacketHandshake)) return false;
    WireHeader h{};
    std::memcpy(&h, data, sizeof(h));
    return h.magic == kWireMagic && h.version == kProtocolVersion &&
           h.channel == Channel::ReliableOrd && h.flags == WF_None &&
           h.type == PacketType::Handshake && h.seq == 1 && h.session != 0 &&
           data[sizeof(h)] == kProtocolVersion;
}

// All consumers (including the loading screen) expect terminated strings.
bool PrepareReliable(ReliableMessage& msg) {
    auto& bytes = msg.payload;
    switch (msg.type) {
        case PacketType::Handshake:
            if (bytes.size() != sizeof(PacketHandshake)) return false;
            bytes[offsetof(PacketHandshake, playerName) + sizeof(PacketHandshake::playerName) - 1] = 0;
            bytes[offsetof(PacketHandshake, checkpointName) + sizeof(PacketHandshake::checkpointName) - 1] = 0;
            return true;
        case PacketType::ChatMessage:
            if (bytes.size() != sizeof(PacketChatMessage)) return false;
            bytes[offsetof(PacketChatMessage, sender) + sizeof(PacketChatMessage::sender) - 1] = 0;
            bytes[offsetof(PacketChatMessage, text) + sizeof(PacketChatMessage::text) - 1] = 0;
            return true;
        case PacketType::MapCheckpointSync:
            if (bytes.size() != sizeof(PacketMapCheckpointSync)) return false;
            bytes[offsetof(PacketMapCheckpointSync, checkpointName) + sizeof(PacketMapCheckpointSync::checkpointName) - 1] = 0;
            return true;
        case PacketType::AIEvent:
            if (bytes.size() != sizeof(PacketAIEvent)) return false;
            bytes[offsetof(PacketAIEvent, animName) + sizeof(PacketAIEvent::animName) - 1] = 0;
            return true;
        case PacketType::WorldObjectEvent:
            if (bytes.size() != sizeof(PacketWorldObjectEvent)) return false;
            bytes[offsetof(PacketWorldObjectEvent, stateName) + sizeof(PacketWorldObjectEvent::stateName) - 1] = 0;
            return true;
        case PacketType::CutsceneSync:
            if (bytes.size() != sizeof(PacketCutsceneSync)) return false;
            bytes[offsetof(PacketCutsceneSync, checkpointName) + sizeof(PacketCutsceneSync::checkpointName) - 1] = 0;
            return true;
        case PacketType::SubtitleSync:
            if (bytes.size() != sizeof(PacketSubtitleSync)) return false;
            bytes[offsetof(PacketSubtitleSync, textUtf8) + sizeof(PacketSubtitleSync::textUtf8) - 1] = 0;
            return true;
        case PacketType::MusicSync:
            if (bytes.size() != sizeof(PacketMusicSync)) return false;
            bytes[offsetof(PacketMusicSync, akEventFullName) + sizeof(PacketMusicSync::akEventFullName) - 1] = 0;
            return true;
        case PacketType::DoorEvent: return bytes.size() == sizeof(PacketDoorEvent);
        case PacketType::WindowEvent: return bytes.size() == sizeof(PacketWindowEvent);
        case PacketType::HidePropEvent: return bytes.size() == sizeof(PacketHidePropEvent);
        case PacketType::PushableEvent: return bytes.size() == sizeof(PacketPushableEvent);
        case PacketType::TeleportSync: return bytes.size() == sizeof(PacketTeleportSync);
        case PacketType::KismetSync: return bytes.size() == sizeof(PacketKismetSync);
        case PacketType::ArrowSync: return bytes.size() == sizeof(PacketArrowSync);
        case PacketType::PingMarker: return bytes.size() == sizeof(PacketPingMarker);
        case PacketType::ItemGift: return bytes.size() == sizeof(PacketItemGift);
        case PacketType::WorldResync:
            if (bytes.size() != sizeof(PacketWorldResync)) return false;
            bytes[offsetof(PacketWorldResync, checkpointName) + sizeof(PacketWorldResync::checkpointName) - 1] = 0;
            return true;
        default: return false;
    }
}

} // namespace

UdpTransport::~UdpTransport() {
    Stop();
}

bool UdpTransport::InitWinsockAndBind(uint16_t port) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        O2_LOG_ERROR("UdpTransport: WSAStartup nie powiodl sie!");
        return false;
    }
    m_wsaInit = true;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        O2_LOG_ERROR("UdpTransport: socket() nie powiodl sie (%d)", WSAGetLastError());
        WSACleanup();
        m_wsaInit = false;
        return false;
    }

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    // Wylaczamy Windows SIO_UDP_CONNRESET, aby ICMP Port Unreachable nigdy nie blokowal recvfrom()
    BOOL bNewBehavior = FALSE;
    DWORD dwBytesReturned = 0;
    constexpr DWORD kSioUdpConnReset = 0x9800000C; // _WSAIOW(IOC_VENDOR, 12)
    WSAIoctl(s, kSioUdpConnReset, &bNewBehavior, sizeof(bNewBehavior),
             nullptr, 0, &dwBytesReturned, nullptr, nullptr);

    sockaddr_in bindAddr{};
    bindAddr.sin_family      = AF_INET;
    bindAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    bindAddr.sin_port        = htons(port);

    if (bind(s, reinterpret_cast<const sockaddr*>(&bindAddr), sizeof(bindAddr)) == SOCKET_ERROR) {
        O2_LOG_ERROR("UdpTransport: bind(port=%u) nie powiodl sie (%d)", port, WSAGetLastError());
        closesocket(s);
        WSACleanup();
        m_wsaInit = false;
        return false;
    }

    int addrLen = sizeof(bindAddr);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&bindAddr), &addrLen) == 0) {
        m_boundPort = ntohs(bindAddr.sin_port);
    } else {
        m_boundPort = port;
    }

    m_socket = static_cast<uintptr_t>(s);
    return true;
}

bool UdpTransport::StartHost(uint16_t bindPort) {
    Stop();
    m_isHost = true;
    m_hasPeerAddr = false;
    m_instanceId = RandomId();

    if (!InitWinsockAndBind(bindPort)) return false;

    m_running.store(true);
    m_thread = std::thread(&UdpTransport::NetworkLoop, this);
    O2_LOG_INFO("UdpTransport: HOST nasluchuje na UDP %u", m_boundPort);
    return true;
}

bool UdpTransport::StartClient(const std::string& hostIp, uint16_t port) {
    Stop();
    m_isHost = false;

    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port   = htons(port);
    if (inet_pton(AF_INET, hostIp.c_str(), &target.sin_addr) != 1) {
        O2_LOG_ERROR("UdpTransport: nieprawidlowy adres IPv4 '%s'", hostIp.c_str());
        return false;
    }

    if (!InitWinsockAndBind(0)) return false;

    std::memcpy(m_peerAddrStorage, &target, sizeof(target));
    m_hasPeerAddr = true;

    m_running.store(true);
    m_thread = std::thread(&UdpTransport::NetworkLoop, this);
    O2_LOG_INFO("UdpTransport: CLIENT laczy z %s:%u (lokalny port UDP %u)", hostIp.c_str(), port, m_boundPort);
    return true;
}

bool UdpTransport::StartSteamP2P(bool isHost, uint64_t peerSteamId, ExternalSendFn sendFn, ExternalRecvFn recvFn) {
    Stop();
    if (!sendFn || !recvFn) return false;
    m_externalMode = true;
    m_isHost       = isHost;
    m_peerSteamId  = peerSteamId;
    m_hasPeerAddr  = (peerSteamId != 0);
    m_extSendFn    = std::move(sendFn);
    m_extRecvFn    = std::move(recvFn);
    m_running.store(true);
    O2_LOG_INFO("UdpTransport: uruchomiono tryb STEAM P2P (%s, peer=%llu)",
                isHost ? "HOST" : "KLIENT", static_cast<unsigned long long>(peerSteamId));
    return true;
}

void UdpTransport::SetSteamPeer(uint64_t peerSteamId) {
    if (!m_externalMode || peerSteamId == m_peerSteamId) return;
    if (m_hasPeerAddr) ResetPeerState();
    m_peerSteamId = peerSteamId;
    m_hasPeerAddr = (peerSteamId != 0);
}

void UdpTransport::Stop() {
    m_running.store(false);
    if (m_thread.joinable()) {
        m_thread.join();
    }
    // Best effort: without it the partner would look at a frozen player until the timeout.
    if (m_peerSession != 0) {
        for (int i = 0; i < 3; ++i) SendControl(WF_Bye, 0, static_cast<uint16_t>(m_peerSession));
    }
    m_connected.store(false);
    m_hasPeerAddr  = false;
    m_externalMode = false;
    m_peerSteamId  = 0;
    m_extSendFn    = nullptr;
    m_extRecvFn    = nullptr;

    if (m_socket != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(m_socket));
        m_socket = ~uintptr_t(0);
    }
    if (m_wsaInit) {
        WSACleanup();
        m_wsaInit = false;
    }

    m_boundPort = 0;
    ResetPeerState();
    m_prevPeerSession = 0;
    m_notice.store(LinkNotice::None);
    m_peerVersion.store(0);
    std::lock_guard<std::mutex> lock(m_outRelMutex);
    m_hasHandshake = false;
}

// Called by the transport owner only (or after joining the worker).
void UdpTransport::ResetPeerState() {
    m_connected.store(false);
    if (m_peerSession != 0) m_prevPeerSession = m_peerSession;
    m_peerSession      = 0;
    m_localSession     = RandomId();
    m_srtt             = -1.0f;
    m_rttVar           = 0.0f;
    m_rttMs.store(-1);
    m_lossPercent.store(0);
    m_lossExpected     = 0;
    m_lossReceived     = 0;
    m_txUnrelSeq       = 1;
    m_rxLastUnrelSeq   = 0;
    m_hasRxUnrelSeq    = false;
    m_txAiSeq          = 1;
    m_rxLastAiSeq      = 0;
    m_hasRxAiSeq       = false;
    m_txRelSeq         = 1;
    m_rxExpectedRelSeq = 1;
    m_lastRxMs         = 0;
    m_lastPingMs       = 0;
    m_inFlightReliable.clear();
    m_reorderBuffer.clear();

    { std::lock_guard<std::mutex> l(m_outStateMutex); m_hasPendingLocalState = false; }
    { std::lock_guard<std::mutex> l(m_outAiMutex);    m_hasPendingAiSnap = false; }
    { std::lock_guard<std::mutex> l(m_outRelMutex);   m_outReliableQueue.clear(); }
    { std::lock_guard<std::mutex> l(m_inStateMutex);  m_hasRemoteState = false; m_inStateQueue.clear(); }
    { std::lock_guard<std::mutex> l(m_inAiMutex);     m_inAiQueue.clear(); }
    { std::lock_guard<std::mutex> l(m_inRelMutex);    m_inReliableQueue.clear(); }
    { std::lock_guard<std::mutex> l(m_outVoiceMutex); m_outVoiceQueue.clear(); }
    { std::lock_guard<std::mutex> l(m_inVoiceMutex);  m_inVoiceQueue.clear(); }
}

// Ends the current link and starts over with a fresh sequence space.
void UdpTransport::DropLink(LinkNotice reason) {
    if (reason != LinkNotice::None) m_notice.store(reason);
    ResetPeerState();
    // A UDP host waits for the next handshake. Everyone else knows whom to call.
    if (m_isHost && !m_externalMode) {
        m_hasPeerAddr = false;
        return;
    }
    std::lock_guard<std::mutex> lock(m_outRelMutex);
    if (!m_hasPeerAddr || !m_hasHandshake) return;
    ReliableMessage msg{};
    msg.type = PacketType::Handshake;
    const auto* p = reinterpret_cast<const uint8_t*>(&m_handshake);
    msg.payload.assign(p, p + sizeof(m_handshake));
    m_outReliableQueue.push_front(std::move(msg));
}

void UdpTransport::EstablishLink(uint32_t peerSession) {
    m_peerSession = peerSession;
    m_lastRxMs    = NowMs();
    m_linkEpoch.fetch_add(1);
    m_connected.store(true);
    O2_LOG_INFO("UdpTransport: polaczenie z partnerem ustanowione!");
}

void UdpTransport::UpdateRtt(uint64_t sampleMs) {
    const float sample = static_cast<float>(std::min<uint64_t>(sampleMs, 5000));
    if (m_srtt < 0.0f) {
        m_srtt   = sample;
        m_rttVar = sample * 0.5f;
    } else {
        m_rttVar += 0.25f * (std::fabs(sample - m_srtt) - m_rttVar);
        m_srtt   += 0.125f * (sample - m_srtt);
    }
    m_rttMs.store(static_cast<int>(std::lround(m_srtt)));
}

// Replies to strangers are rate limited, so they cannot be used to flood anyone.
bool UdpTransport::AllowControlReply(uint64_t now) {
    if (now - m_controlWindowMs >= 1000) {
        m_controlWindowMs = now;
        m_controlReplies  = 0;
    }
    return m_controlReplies++ < 10;
}

void UdpTransport::SetHandshake(const PacketHandshake& hs) {
    std::lock_guard<std::mutex> lock(m_outRelMutex);
    m_handshake = hs;
    m_handshake.playerName[sizeof(m_handshake.playerName) - 1] = 0;
    m_handshake.checkpointName[sizeof(m_handshake.checkpointName) - 1] = 0;
    m_hasHandshake = true;
}

void UdpTransport::QueueLocalPlayerState(const PacketPlayerState& state) {
    std::lock_guard<std::mutex> lock(m_outStateMutex);
    m_pendingLocalState    = state;
    m_hasPendingLocalState = true;
}

void UdpTransport::QueueAISnapshot(const PacketAISnapshot& snap) {
    std::lock_guard<std::mutex> lock(m_outAiMutex);
    if (snap.count > std::size(snap.entries)) return;
    m_pendingAiSnap    = snap;
    m_hasPendingAiSnap = true;
}

void UdpTransport::QueueReliable(PacketType type, const void* payload, size_t len) {
    ReliableMessage msg{};
    msg.type = type;
    if (payload && len > 0) {
        const auto* p = reinterpret_cast<const uint8_t*>(payload);
        msg.payload.assign(p, p + len);
    }
    if (!PrepareReliable(msg)) {
        O2_LOG_WARN("UdpTransport: invalid reliable packet type=%u size=%zu", unsigned(type), len);
        return;
    }
    std::lock_guard<std::mutex> lock(m_outRelMutex);
    if (type == PacketType::Handshake) {
        std::memcpy(&m_handshake, msg.payload.data(), sizeof(m_handshake));
        m_hasHandshake = true;
        // Before the link is up only a handshake may leave, so it must be first.
        if (!m_connected.load()) {
            std::erase_if(m_outReliableQueue, [](const auto& m) { return m.type == PacketType::Handshake; });
            m_outReliableQueue.push_front(std::move(msg));
            return;
        }
        for (auto& queued : m_outReliableQueue) {
            if (queued.type == PacketType::Handshake) {
                queued = std::move(msg);
                return;
            }
        }
    } else if (IsSupersedable(type)) {
        for (auto& queued : m_outReliableQueue) {
            if (SameActor(queued, msg)) {
                queued = std::move(msg);
                return;
            }
        }
    }
    m_outReliableQueue.push_back(std::move(msg));
}

size_t UdpTransport::QueuedReliable() {
    std::lock_guard<std::mutex> lock(m_outRelMutex);
    return m_outReliableQueue.size();
}

bool UdpTransport::TryGetRemotePlayerState(PacketPlayerState& outState, uint64_t maxAgeMs) {
    std::lock_guard<std::mutex> lock(m_inStateMutex);
    if (!m_hasRemoteState || (maxAgeMs && NowMs() - m_stateReceivedMs > maxAgeMs)) return false;
    outState = m_latestRemoteState;
    return true;
}

std::vector<TimedPlayerState> UdpTransport::DrainRemotePlayerStates() {
    std::lock_guard<std::mutex> lock(m_inStateMutex);
    std::vector<TimedPlayerState> out(m_inStateQueue.begin(), m_inStateQueue.end());
    m_inStateQueue.clear();
    return out;
}

bool UdpTransport::TryGetAISnapshot(PacketAISnapshot& outSnap, uint64_t* outReceivedMs) {
    std::lock_guard<std::mutex> lock(m_inAiMutex);
    if (m_inAiQueue.empty()) return false;
    outSnap = m_inAiQueue.front().snap;
    if (outReceivedMs) *outReceivedMs = m_inAiQueue.front().receivedMs;
    m_inAiQueue.pop_front();
    return true;
}

std::vector<ReliableMessage> UdpTransport::DrainIncomingReliable(DrainMode mode) {
    std::vector<ReliableMessage> out;
    std::lock_guard<std::mutex> lock(m_inRelMutex);
    if (m_inReliableQueue.empty()) return out;
    ReliableMessage handshake{};
    out.reserve(m_inReliableQueue.size());
    for (auto& message : m_inReliableQueue) {
        if (mode == DrainMode::DuringTravel && message.type == PacketType::Handshake)
            handshake = std::move(message);
        else
            out.push_back(std::move(message));
    }
    m_inReliableQueue.clear();
    if (handshake.type == PacketType::Handshake) m_inReliableQueue.push_back(std::move(handshake));
    return out;
}

void UdpTransport::QueueVoice(const PacketVoiceData& voice) {
    std::lock_guard<std::mutex> lock(m_outVoiceMutex);
    if (m_outVoiceQueue.size() >= 12) m_outVoiceQueue.pop_front();
    m_outVoiceQueue.push_back(voice);
}

std::vector<PacketVoiceData> UdpTransport::DrainIncomingVoice() {
    std::vector<PacketVoiceData> out;
    std::lock_guard<std::mutex> lock(m_inVoiceMutex);
    while (!m_inVoiceQueue.empty()) {
        out.push_back(m_inVoiceQueue.front());
        m_inVoiceQueue.pop_front();
    }
    return out;
}

void UdpTransport::SendRawPacket(const uint8_t* data, size_t len, bool reliableHint) {
    if (!m_hasPeerAddr) return;
    if (m_externalMode) {
        if (m_extSendFn && m_peerSteamId != 0) {
            m_extSendFn(m_peerSteamId, data, len, reliableHint);
        }
        return;
    }
    if (m_socket == ~uintptr_t(0)) return;
    sockaddr_in peer{};
    std::memcpy(&peer, m_peerAddrStorage, sizeof(peer));
    sendto(static_cast<SOCKET>(m_socket),
           reinterpret_cast<const char*>(data),
           static_cast<int>(len),
           0,
           reinterpret_cast<const sockaddr*>(&peer),
           sizeof(peer));
}

void UdpTransport::SendControl(uint8_t flag, uint16_t seq, uint16_t ackSeq, const void* payload, size_t len) {
    uint8_t buf[sizeof(WireHeader) + sizeof(uint32_t)]{};
    if (len > sizeof(uint32_t)) return;
    WireHeader hdr{};
    hdr.channel = flag == WF_Ack ? Channel::ReliableOrd : Channel::UnreliableSeq;
    hdr.flags   = flag;
    hdr.seq     = seq;
    hdr.ackSeq  = ackSeq;
    hdr.session = m_localSession;
    std::memcpy(buf, &hdr, sizeof(hdr));
    if (len) std::memcpy(buf + sizeof(hdr), payload, len);
    SendRawPacket(buf, sizeof(hdr) + len, flag == WF_Bye);
}

void UdpTransport::SendAck(uint16_t seqToAck) {
    SendControl(WF_Ack, static_cast<uint16_t>(m_peerSession), seqToAck);
}

// Decides whether a datagram belongs to the current link, starts a new one or gets refused.
void UdpTransport::ReceiveDatagram(const uint8_t* data, size_t len, const void* from, uint64_t steamSender) {
    if (len < 5) return;
    WireHeader hdr{};
    std::memcpy(&hdr, data, std::min(len, sizeof(hdr)));
    if (hdr.magic != kWireMagic) return;

    const uint64_t now = NowMs();
    bool samePeer = false, sameIp = false;
    sockaddr_in addr{};
    if (from) {
        sockaddr_in peer{};
        std::memcpy(&addr, from, sizeof(addr));
        std::memcpy(&peer, m_peerAddrStorage, sizeof(peer));
        sameIp   = m_hasPeerAddr && peer.sin_addr.s_addr == addr.sin_addr.s_addr;
        samePeer = sameIp && peer.sin_port == addr.sin_port;
    } else {
        samePeer = m_hasPeerAddr && steamSender == m_peerSteamId;
    }
    auto adoptSender = [&] {
        if (from) std::memcpy(m_peerAddrStorage, &addr, sizeof(addr));
        else      m_peerSteamId = steamSender;
        m_hasPeerAddr = true;
    };
    auto reply = [&](uint8_t flag, uint16_t seq, uint16_t ackSeq) {
        if (!AllowControlReply(now)) return;
        WireHeader out{};
        out.flags   = flag;
        out.seq     = seq;
        out.ackSeq  = ackSeq;
        out.session = m_localSession;
        if (from) {
            sendto(static_cast<SOCKET>(m_socket), reinterpret_cast<const char*>(&out), sizeof(out), 0,
                   reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        } else if (m_extSendFn) {
            m_extSendFn(steamSender, reinterpret_cast<const uint8_t*>(&out), sizeof(out), false);
        }
    };

    if (hdr.version != kProtocolVersion) {
        if (m_peerSession != 0 || (!samePeer && m_hasPeerAddr)) return;
        m_peerVersion.store(hdr.version);
        m_notice.store(LinkNotice::VersionMismatch);
        if (!(hdr.flags & WF_Reject)) reply(WF_Reject, static_cast<uint16_t>(RejectReason::Version), 0);
        return;
    }
    if (len < sizeof(WireHeader)) return;

    if (hdr.flags == WF_Discover) {
        // The request is at least as long as the reply: no amplification.
        if (!from || !m_isHost || len < sizeof(WireHeader) + sizeof(PacketLanInfo) || !AllowControlReply(now)) return;
        PacketLanInfo info{};
        info.instanceId = m_instanceId;
        info.port       = m_boundPort;
        info.busy       = m_peerSession != 0 ? 1 : 0;
        {
            std::lock_guard<std::mutex> lock(m_outRelMutex);
            std::memcpy(info.playerName, m_handshake.playerName, sizeof(info.playerName));
            std::memcpy(info.checkpointName, m_handshake.checkpointName, sizeof(info.checkpointName));
        }
        WireHeader out{};
        out.flags   = WF_DiscoverReply;
        out.session = hdr.session;
        uint8_t buf[sizeof(out) + sizeof(info)]{};
        std::memcpy(buf, &out, sizeof(out));
        std::memcpy(buf + sizeof(out), &info, sizeof(info));
        sendto(static_cast<SOCKET>(m_socket), reinterpret_cast<const char*>(buf), sizeof(buf), 0,
               reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        return;
    }

    const bool hello = IsInitialHandshake(data, len);
    if (m_peerSession != 0) {
        if (hdr.session == m_peerSession) {
            if (!samePeer) {
                // Same session from a new address: the router remapped the partner.
                if (!from || !m_isHost || now - m_lastRxMs < 1000) return;
                adoptSender();
            }
            HandleIncomingDatagram(data, len);
            return;
        }
        if (!hello) {
            if (samePeer && hdr.flags == WF_Reset && hdr.ackSeq == LocalTag()) DropLink(LinkNotice::PeerRestarted);
            return;
        }
        if (hdr.session == m_prevPeerSession) return;
        if (!samePeer && !(m_isHost && sameIp && now - m_lastRxMs > kTakeoverIdleMs)) {
            if (m_isHost) reply(WF_Reject, static_cast<uint16_t>(RejectReason::Full), static_cast<uint16_t>(hdr.session));
            return;
        }
        O2_LOG_INFO("UdpTransport: partner uruchomil gre ponownie -> nowe lacze");
        DropLink(LinkNotice::PeerRestarted);
        adoptSender();
        EstablishLink(hdr.session);
        HandleIncomingDatagram(data, len);
        return;
    }

    if (hello && hdr.session == m_prevPeerSession) {
        // Either a late duplicate or a peer that missed the end of the old link. Ask for a new session.
        reply(WF_Reset, 0, static_cast<uint16_t>(hdr.session));
    } else if (hdr.flags == WF_Reset) {
        if (samePeer && hdr.ackSeq == LocalTag()) DropLink(LinkNotice::None);
    } else if (hello) {
        if (m_hasPeerAddr ? !samePeer : !m_isHost) return;
        if (!m_hasPeerAddr) {
            if (from) ResetPeerState();
            adoptSender();
        }
        EstablishLink(hdr.session);
        HandleIncomingDatagram(data, len);
    } else if (hdr.flags == WF_Ack) {
        // Only the peer that received our handshake knows the tag of this session.
        if (samePeer && hdr.session != 0 && hdr.seq == LocalTag()) {
            EstablishLink(hdr.session);
            HandleIncomingDatagram(data, len);
        }
    } else if (hdr.flags == WF_Reject) {
        if (samePeer && hdr.ackSeq == LocalTag() && hdr.seq == static_cast<uint16_t>(RejectReason::Full))
            m_notice.store(LinkNotice::HostFull);
    } else if (hdr.flags == WF_None || hdr.flags == WF_Ping) {
        reply(WF_Reset, 0, static_cast<uint16_t>(hdr.session));
    }
}

void UdpTransport::HandleIncomingDatagram(const uint8_t* data, size_t len) {
    WireHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));

    const uint8_t* payload    = data + sizeof(WireHeader);
    const size_t   payloadLen = len - sizeof(WireHeader);

    ReliableMessage msg{};
    if (hdr.flags == WF_Ack) {
        if (hdr.channel != Channel::ReliableOrd || hdr.type != PacketType::None || payloadLen != 0 ||
            hdr.seq != LocalTag()) return;
    } else if (hdr.flags == WF_Ping || hdr.flags == WF_Pong) {
        if (hdr.type != PacketType::None || payloadLen != sizeof(uint32_t)) return;
    } else if (hdr.flags == WF_Bye) {
        if (payloadLen != 0 || hdr.ackSeq != LocalTag()) return;
        O2_LOG_INFO("UdpTransport: partner zakonczyl sesje.");
        DropLink(LinkNotice::PeerLeft);
        return;
    } else if (hdr.flags != WF_None) {
        return;
    } else if (hdr.channel == Channel::UnreliableSeq) {
        if (hdr.type != PacketType::PlayerState || payloadLen != sizeof(PacketPlayerState)) return;
        PacketPlayerState st{};
        std::memcpy(&st, payload, sizeof(st));
        if (!std::isfinite(st.posX) || !std::isfinite(st.posY) || !std::isfinite(st.posZ) ||
            !std::isfinite(st.velX) || !std::isfinite(st.velY) || !std::isfinite(st.velZ) ||
            !std::isfinite(st.meshOriginOffsetZ)) return;
    } else if (hdr.channel == Channel::AISnapshot) {
        if (hdr.type != PacketType::AISnapshot || payloadLen < offsetof(PacketAISnapshot, entries) ||
            payloadLen > sizeof(PacketAISnapshot) ||
            payloadLen != offsetof(PacketAISnapshot, entries) + payload[0] * sizeof(AIActorState)) return;
    } else if (hdr.channel == Channel::Voice) {
        constexpr size_t prefix = offsetof(PacketVoiceData, adpcm);
        if (hdr.type != PacketType::VoiceData || payloadLen < prefix || payloadLen > sizeof(PacketVoiceData)) return;
        PacketVoiceData voice{};
        std::memcpy(&voice, payload, prefix);
        if (voice.sampleCount == 0 || voice.sampleCount > 320 || voice.stepIndex > 88 ||
            voice.encodedBytes != (voice.sampleCount + 1) / 2 || payloadLen != prefix + voice.encodedBytes) return;
    } else {
        if (hdr.channel != Channel::ReliableOrd) return;
        msg.type = hdr.type;
        msg.payload.assign(payload, payload + payloadLen);
        if (!PrepareReliable(msg)) return;
    }

    m_lastRxMs = NowMs();

    if (hdr.flags == WF_Ack) {
        for (const auto& p : m_inFlightReliable) {
            // A retransmitted packet does not say which copy was acknowledged.
            if (p.seq == hdr.ackSeq && p.retries == 0) UpdateRtt(m_lastRxMs - p.firstSendMs);
        }
        std::erase_if(m_inFlightReliable, [&](const PendingReliable& p) { return p.seq == hdr.ackSeq; });
        return;
    }
    if (hdr.flags == WF_Ping) {
        SendControl(WF_Pong, 0, 0, payload, payloadLen);
        return;
    }
    if (hdr.flags == WF_Pong) {
        uint32_t sent = 0;
        std::memcpy(&sent, payload, sizeof(sent));
        const uint32_t rtt = static_cast<uint32_t>(m_lastRxMs) - sent;
        if (rtt < 10000) UpdateRtt(rtt);
        return;
    }

    if (hdr.channel == Channel::UnreliableSeq) {
        if (m_hasRxUnrelSeq && !SeqMoreRecent(hdr.seq, m_rxLastUnrelSeq)) return;
        if (m_hasRxUnrelSeq) {
            m_lossExpected += static_cast<uint16_t>(hdr.seq - m_rxLastUnrelSeq);
            ++m_lossReceived;
            if (m_lossExpected >= 90) {
                m_lossPercent.store(static_cast<int>((m_lossExpected - m_lossReceived) * 100 / m_lossExpected));
                m_lossExpected = m_lossReceived = 0;
            }
        }
        m_rxLastUnrelSeq = hdr.seq;
        m_hasRxUnrelSeq  = true;

        std::lock_guard<std::mutex> lock(m_inStateMutex);
        std::memcpy(&m_latestRemoteState, payload, sizeof(m_latestRemoteState));
        m_stateReceivedMs = m_lastRxMs;
        m_hasRemoteState = true;
        if (m_inStateQueue.size() >= 32) m_inStateQueue.pop_front();
        m_inStateQueue.push_back({ m_latestRemoteState, m_lastRxMs });
        return;
    }

    if (hdr.channel == Channel::AISnapshot) {
        if (m_hasRxAiSeq && !SeqMoreRecent(hdr.seq, m_rxLastAiSeq)) return;
        m_rxLastAiSeq = hdr.seq;
        m_hasRxAiSeq = true;
        std::lock_guard<std::mutex> lock(m_inAiMutex);
        if (m_inAiQueue.size() >= 12) m_inAiQueue.pop_front();
        auto& slot = m_inAiQueue.emplace_back();
        std::memcpy(&slot.snap, payload, payloadLen);
        slot.receivedMs = m_lastRxMs;
        return;
    }

    if (hdr.channel == Channel::Voice) {
        PacketVoiceData v{};
        std::memcpy(&v, payload, payloadLen);
        std::lock_guard<std::mutex> lock(m_inVoiceMutex);
        if (m_inVoiceQueue.size() >= 16) m_inVoiceQueue.pop_front();
        m_inVoiceQueue.push_back(v);
        return;
    }

    // Re-ack duplicates if the first ACK got lost. Never acknowledge a
    // future packet that we cannot keep: the sender must retry it later.
    if (SeqMoreRecent(m_rxExpectedRelSeq, hdr.seq)) {
        SendAck(hdr.seq);
        return;
    }
    const auto distance = static_cast<uint16_t>(hdr.seq - m_rxExpectedRelSeq);
    if (distance >= kReliableWindow) return;
    if (std::any_of(m_reorderBuffer.begin(), m_reorderBuffer.end(),
                    [&](const auto& entry) { return entry.first == hdr.seq; })) {
        SendAck(hdr.seq);
        return;
    }

    if (distance != 0) {
        m_reorderBuffer.emplace_back(hdr.seq, std::move(msg));
    } else {
        std::lock_guard<std::mutex> lock(m_inRelMutex);
        m_inReliableQueue.push_back(std::move(msg));
        ++m_rxExpectedRelSeq;
        while (!m_reorderBuffer.empty()) {
            auto it = std::find_if(m_reorderBuffer.begin(), m_reorderBuffer.end(),
                                   [&](const auto& entry) { return entry.first == m_rxExpectedRelSeq; });
            if (it == m_reorderBuffer.end()) break;
            m_inReliableQueue.push_back(std::move(it->second));
            m_reorderBuffer.erase(it);
            ++m_rxExpectedRelSeq;
        }
    }
    SendAck(hdr.seq);
}

void UdpTransport::PumpExternalIO() {
    if (!m_externalMode || !m_running.load()) return;
    uint8_t recvBuf[2048]{};
    if (m_extRecvFn) {
        for (int burst = 0; burst < 48; ++burst) {
            size_t n = 0;
            uint64_t sender = 0;
            if (!m_extRecvFn(recvBuf, sizeof(recvBuf), n, sender) || n == 0) break;
            if (n > sizeof(recvBuf) || !sender) continue;
            ReceiveDatagram(recvBuf, n, nullptr, sender);
        }
    }
    PumpOutgoingAndTimers(NowMs());
}

void UdpTransport::PumpOutgoingAndTimers(uint64_t now) {
    if (m_hasPeerAddr) {
        // Reliable. Before the link is up only the handshake may leave.
        const bool linked = m_peerSession != 0;
        const size_t window = linked ? kReliableWindow : 1;
        std::deque<ReliableMessage> toSend;
        {
            std::lock_guard<std::mutex> lock(m_outRelMutex);
            const auto used = m_inFlightReliable.empty() ? 0u :
                static_cast<uint16_t>(m_txRelSeq - m_inFlightReliable.front().seq);
            while (!m_outReliableQueue.empty() && used + toSend.size() < window &&
                   (linked || m_outReliableQueue.front().type == PacketType::Handshake)) {
                toSend.push_back(std::move(m_outReliableQueue.front()));
                m_outReliableQueue.pop_front();
            }
        }
        for (auto& msg : toSend) {
            PendingReliable pr{};
            pr.seq        = m_txRelSeq++;
            pr.type       = msg.type;
            pr.firstSendMs = now;
            pr.lastSendMs  = now;

            WireHeader hdr{};
            hdr.channel = Channel::ReliableOrd;
            hdr.seq     = pr.seq;
            hdr.type    = msg.type;
            hdr.session = m_localSession;

            pr.wireBytes.resize(sizeof(WireHeader) + msg.payload.size());
            std::memcpy(pr.wireBytes.data(), &hdr, sizeof(WireHeader));
            if (!msg.payload.empty()) {
                std::memcpy(pr.wireBytes.data() + sizeof(WireHeader), msg.payload.data(), msg.payload.size());
            }
            SendRawPacket(pr.wireBytes.data(), pr.wireBytes.size(), true);
            m_inFlightReliable.push_back(std::move(pr));
        }
        const float baseRto = m_srtt < 0.0f ? 250.0f : std::clamp(m_srtt + 4.0f * m_rttVar + 10.0f, 50.0f, 1000.0f);
        for (auto& pr : m_inFlightReliable) {
            const auto rto = static_cast<uint64_t>(baseRto * static_cast<float>(1u << std::min(pr.retries, 2u)));
            if (now >= pr.lastSendMs && now - pr.lastSendMs >= std::min<uint64_t>(rto, 1000)) {
                if (!linked && pr.type == PacketType::Handshake) {
                    // The partner has not seen it yet: send the current checkpoint, not the original one.
                    std::lock_guard<std::mutex> lock(m_outRelMutex);
                    if (m_hasHandshake) std::memcpy(pr.wireBytes.data() + sizeof(WireHeader), &m_handshake, sizeof(m_handshake));
                }
                SendRawPacket(pr.wireBytes.data(), pr.wireBytes.size(), true);
                pr.lastSendMs = now;
                ++pr.retries;
            }
        }

        // PlayerState (Channel 0) + AISnapshot (Channel 2) + Voice (Channel 3)
        if (m_connected.load()) {
            PacketPlayerState st{};
            bool hasState = false;
            {
                std::lock_guard<std::mutex> lock(m_outStateMutex);
                if (m_hasPendingLocalState) {
                    st = m_pendingLocalState;
                    m_hasPendingLocalState = false;
                    hasState = true;
                }
            }
            if (hasState) {
                uint8_t buf[sizeof(WireHeader) + sizeof(PacketPlayerState)]{};
                WireHeader hdr{};
                hdr.channel = Channel::UnreliableSeq;
                hdr.seq     = m_txUnrelSeq++;
                hdr.type    = PacketType::PlayerState;
                hdr.session = m_localSession;
                std::memcpy(buf, &hdr, sizeof(WireHeader));
                std::memcpy(buf + sizeof(WireHeader), &st, sizeof(st));
                SendRawPacket(buf, sizeof(buf), false);
            }

            PacketAISnapshot aiSnap{};
            bool hasAi = false;
            {
                std::lock_guard<std::mutex> lock(m_outAiMutex);
                if (m_hasPendingAiSnap) {
                    aiSnap = m_pendingAiSnap;
                    m_hasPendingAiSnap = false;
                    hasAi = true;
                }
            }
            if (hasAi) {
                size_t payloadSz = offsetof(PacketAISnapshot, entries) + static_cast<size_t>(aiSnap.count) * sizeof(AIActorState);
                std::vector<uint8_t> buf(sizeof(WireHeader) + payloadSz);
                WireHeader hdr{};
                hdr.channel = Channel::AISnapshot;
                hdr.seq     = m_txAiSeq++;
                hdr.type    = PacketType::AISnapshot;
                hdr.session = m_localSession;
                std::memcpy(buf.data(), &hdr, sizeof(WireHeader));
                std::memcpy(buf.data() + sizeof(WireHeader), &aiSnap, payloadSz);
                SendRawPacket(buf.data(), buf.size(), false);
            }

            std::deque<PacketVoiceData> voiceBatch;
            {
                std::lock_guard<std::mutex> lock(m_outVoiceMutex);
                voiceBatch.swap(m_outVoiceQueue);
            }
            for (const auto& v : voiceBatch) {
                size_t payloadSz = offsetof(PacketVoiceData, adpcm) + static_cast<size_t>(v.encodedBytes);
                if (payloadSz > sizeof(PacketVoiceData)) payloadSz = sizeof(PacketVoiceData);
                uint8_t buf[sizeof(WireHeader) + sizeof(PacketVoiceData)]{};
                WireHeader hdr{};
                hdr.channel = Channel::Voice;
                hdr.seq     = v.seq;
                hdr.type    = PacketType::VoiceData;
                hdr.session = m_localSession;
                std::memcpy(buf, &hdr, sizeof(WireHeader));
                std::memcpy(buf + sizeof(WireHeader), &v, payloadSz);
                SendRawPacket(buf, sizeof(WireHeader) + payloadSz, false);
            }
        }

        if (linked && now >= m_lastPingMs && now - m_lastPingMs >= kPingIntervalMs) {
            const auto stamp = static_cast<uint32_t>(now);
            SendControl(WF_Ping, 0, 0, &stamp, sizeof(stamp));
            m_lastPingMs = now;
        }
    }

    if (m_peerSession != 0 && now > m_lastRxMs &&
        now - m_lastRxMs > (m_externalMode ? kSteamTimeoutMs : kUdpTimeoutMs)) {
        O2_LOG_WARN("UdpTransport: timeout polaczenia (brak odpowiedzi partnera).");
        DropLink(LinkNotice::Timeout);
    }
}

void UdpTransport::NetworkLoop() {
    uint8_t recvBuf[2048]{};
    SOCKET  sock = static_cast<SOCKET>(m_socket);

    while (m_running.load()) {
        uint64_t now = NowMs();

        for (int burst = 0; burst < 32; ++burst) {
            sockaddr_in fromAddr{};
            int fromLen = sizeof(fromAddr);
            int n = recvfrom(sock, reinterpret_cast<char*>(recvBuf), sizeof(recvBuf), 0,
                             reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
            if (n <= 0) break;

            ReceiveDatagram(recvBuf, static_cast<size_t>(n), &fromAddr, 0);
        }

        PumpOutgoingAndTimers(now);

        fd_set readSet{};
        FD_ZERO(&readSet);
        FD_SET(sock, &readSet);
        timeval tv{ 0, 4000 };
        select(0, &readSet, nullptr, nullptr, &tv);
    }
}

} // namespace o2coop::net
