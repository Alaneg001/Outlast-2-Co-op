#pragma once
#include "Packets.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2coop::net {

enum class DrainMode { All, DuringTravel };

// Powod ostatniej zmiany lacza, do pokazania graczowi
enum class LinkNotice : uint8_t { None, Timeout, PeerLeft, PeerRestarted, HostFull, VersionMismatch };

struct TimedPlayerState {
    PacketPlayerState state{};
    uint64_t          receivedMs = 0;
};

struct TimedAISnapshot {
    PacketAISnapshot snap{};
    uint64_t         receivedMs = 0;
};

struct ReliableMessage {
    PacketType           type = PacketType::None;
    std::vector<uint8_t> payload;
};

// Samodzielny, bez-zaleznosciowy transport UDP (Winsock2):
// - Channel 0: Unreliable Sequenced (PlayerState 45 Hz)
// - Channel 1: Reliable Ordered (ACK + retransmisja zalezna od RTT: Handshake, Drzwi, Checkpoint, Teleport, Chat)
// - Channel 2: Unreliable Sequenced (AISnapshot 20 Hz)
// Lacze zaczyna sie od handshake z numerem 1. Kazda strona ma losowy numer sesji, wiec restart gry
// lub zerwanie polaczenia tworzy nowe lacze zamiast mieszac stare numery pakietow z nowymi.
class UdpTransport {
public:
    UdpTransport() = default;
    ~UdpTransport();

    UdpTransport(const UdpTransport&) = delete;
    UdpTransport& operator=(const UdpTransport&) = delete;

    bool StartHost(uint16_t bindPort);
    bool StartClient(const std::string& hostIp, uint16_t port);

    // Tryb Steam P2P (ten sam protokol Ch0/Ch1/Ch2/Ch3 przez SteamNetworking zamiast socketow UDP!)
    using ExternalSendFn = std::function<bool(uint64_t peerId, const uint8_t* data, size_t len, bool reliable)>;
    using ExternalRecvFn = std::function<bool(uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender)>;
    bool StartSteamP2P(bool isHost, uint64_t peerSteamId, ExternalSendFn sendFn, ExternalRecvFn recvFn);
    void SetSteamPeer(uint64_t peerSteamId);
    void PumpExternalIO(); // Wywolywane na Game Thread w trybie Steam P2P

    void Stop();

    bool     IsRunning() const   { return m_running.load(); }
    bool     IsHost() const      { return m_isHost; }
    bool     IsConnected() const { return m_connected.load(); }
    bool     IsSteamP2P() const  { return m_externalMode; }
    uint16_t BoundPort() const   { return m_boundPort; }

    // --- API bezpieczne dla Game Thread ---
    // Rosnie przy kazdym nowym laczu. Pozwala zauwazyc rozlaczenie krotsze niz jedna klatka gry.
    uint32_t   LinkEpoch() const   { return m_linkEpoch.load(); }
    LinkNotice TakeNotice()        { return m_notice.exchange(LinkNotice::None); }
    int        PeerVersion() const { return m_peerVersion.load(); }
    int        RttMs() const       { return m_rttMs.load(); }   // -1 = brak pomiaru
    int        LossPercent() const { return m_lossPercent.load(); }

    // Dane wysylane automatycznie przy ponownym laczeniu i w odpowiedzi na wyszukiwanie w LAN
    void SetHandshake(const PacketHandshake& hs);

    void QueueLocalPlayerState(const PacketPlayerState& state);
    void QueueAISnapshot(const PacketAISnapshot& snap);
    void QueueReliable(PacketType type, const void* payload, size_t len);
    void QueueVoice(const PacketVoiceData& voice);
    size_t QueuedReliable(); // pakiety czekajace na pierwsza wysylke

    bool TryGetRemotePlayerState(PacketPlayerState& outState, uint64_t maxAgeMs = 0);
    std::vector<TimedPlayerState> DrainRemotePlayerStates();
    // Oddaje snapshoty po kolei, od najstarszego
    bool TryGetAISnapshot(PacketAISnapshot& outSnap, uint64_t* outReceivedMs = nullptr);
    std::vector<ReliableMessage> DrainIncomingReliable(DrainMode mode = DrainMode::All);
    std::vector<PacketVoiceData> DrainIncomingVoice();

private:
    bool InitWinsockAndBind(uint16_t port);
    void NetworkLoop();
    void ResetPeerState();
    void DropLink(LinkNotice reason);
    void EstablishLink(uint32_t peerSession);
    void UpdateRtt(uint64_t sampleMs);
    bool AllowControlReply(uint64_t now);
    void PumpOutgoingAndTimers(uint64_t now);
    void SendRawPacket(const uint8_t* data, size_t len, bool reliableHint = false);
    void SendAck(uint16_t seqToAck);
    void SendControl(uint8_t flag, uint16_t seq, uint16_t ackSeq, const void* payload = nullptr, size_t len = 0);
    // from: adres UDP nadawcy (sockaddr_in*), nullptr w trybie Steam P2P
    void ReceiveDatagram(const uint8_t* data, size_t len, const void* from, uint64_t steamSender);
    void HandleIncomingDatagram(const uint8_t* data, size_t len);
    uint16_t LocalTag() const { return static_cast<uint16_t>(m_localSession); }

    struct PendingReliable {
        uint16_t             seq = 0;
        PacketType           type = PacketType::None;
        std::vector<uint8_t> wireBytes;
        uint64_t             firstSendMs = 0;
        uint64_t             lastSendMs = 0;
        uint32_t             retries = 0;
    };

    uintptr_t         m_socket    = ~uintptr_t(0);
    bool              m_wsaInit   = false;
    bool              m_isHost    = false;
    uint16_t          m_boundPort = 0;

    uint8_t           m_peerAddrStorage[32]{};
    bool              m_hasPeerAddr  = false;

    bool              m_externalMode = false;
    uint64_t          m_peerSteamId  = 0;
    ExternalSendFn    m_extSendFn;
    ExternalRecvFn    m_extRecvFn;

    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_connected{ false };
    std::thread       m_thread;

    std::atomic<uint32_t>   m_linkEpoch{ 0 };
    std::atomic<LinkNotice> m_notice{ LinkNotice::None };
    std::atomic<int>        m_peerVersion{ 0 };
    std::atomic<int>        m_rttMs{ -1 };
    std::atomic<int>        m_lossPercent{ 0 };

    // Tylko watek obslugujacy transport
    uint32_t m_localSession    = 0;
    uint32_t m_peerSession     = 0; // 0 = brak lacza
    uint32_t m_prevPeerSession = 0; // spozniony handshake starej sesji nie moze zerwac nowej
    uint32_t m_instanceId      = 0;
    float    m_srtt            = -1.0f;
    float    m_rttVar          = 0.0f;
    uint32_t m_lossExpected    = 0;
    uint32_t m_lossReceived    = 0;
    uint64_t m_controlWindowMs = 0;
    uint32_t m_controlReplies  = 0;

    uint16_t m_txUnrelSeq       = 1;
    uint16_t m_rxLastUnrelSeq   = 0;
    bool     m_hasRxUnrelSeq    = false;

    uint16_t m_txAiSeq          = 1;
    uint16_t m_rxLastAiSeq      = 0;
    bool     m_hasRxAiSeq       = false;

    uint16_t m_txRelSeq         = 1;
    uint16_t m_rxExpectedRelSeq = 1;
    uint64_t m_lastRxMs         = 0;
    uint64_t m_lastPingMs       = 0;

    std::deque<PendingReliable>                       m_inFlightReliable;
    std::vector<std::pair<uint16_t, ReliableMessage>> m_reorderBuffer;

    std::mutex                   m_outStateMutex;
    PacketPlayerState            m_pendingLocalState{};
    bool                         m_hasPendingLocalState = false;

    std::mutex                   m_outAiMutex;
    PacketAISnapshot             m_pendingAiSnap{};
    bool                         m_hasPendingAiSnap = false;

    std::mutex                   m_outRelMutex;
    std::deque<ReliableMessage>  m_outReliableQueue;
    PacketHandshake              m_handshake{};
    bool                         m_hasHandshake = false;

    std::mutex                   m_inStateMutex;
    PacketPlayerState            m_latestRemoteState{};
    uint64_t                     m_stateReceivedMs = 0;
    bool                         m_hasRemoteState = false;
    std::deque<TimedPlayerState> m_inStateQueue;

    std::mutex                   m_inAiMutex;
    std::deque<TimedAISnapshot>  m_inAiQueue;

    std::mutex                   m_inRelMutex;
    std::deque<ReliableMessage>  m_inReliableQueue;

    std::mutex                   m_outVoiceMutex;
    std::deque<PacketVoiceData>  m_outVoiceQueue;

    std::mutex                   m_inVoiceMutex;
    std::deque<PacketVoiceData>  m_inVoiceQueue;
};

} // namespace o2coop::net
