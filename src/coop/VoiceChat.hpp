#pragma once
#include "../ue3/UE3Reflection.hpp"
#include "Config.hpp"
#include "Packets.hpp"
#include "UdpTransport.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace o2coop {

// 3D Spatial Proximity Voice Chat (winmm waveIn/waveOut, 16 kHz, IMA-ADPCM 4:1):
// - Scisla kolejnosc FIFO buforow capture (zero przekrecania klatek na zawinieciu pierscienia!)
// - Filtr gornoprzepustowy DC + automatyczna normalizacja mikrofonu (AGC 1.2x..4.0x)
// - Bufor anty-jitter sortowany po numerze sekwencji (40 ms pre-roll) -> plynny glos bez rwania na Steam P2P!
// - Prawdziwe tlumienie dystansu 3D + panoramowanie stereo L/R wzgledem obrotu kamery lokalnego gracza!
// - Tryby: 0 = Push-to-Talk [V], 1 = Otwarty mikrofon (VAD), 2 = Wyciszony
class VoiceChat {
public:
    static constexpr uint32_t kSampleRate   = 16000;
    static constexpr size_t   kFrameSamples = 320; // 20 ms @ 16 kHz
    static constexpr size_t   kFrameBytes   = 160; // 4:1 IMA-ADPCM

    VoiceChat() = default;
    ~VoiceChat();

    VoiceChat(const VoiceChat&) = delete;
    VoiceChat& operator=(const VoiceChat&) = delete;

    void Tick(const CoopConfig& cfg, net::UdpTransport& net,
              bool hasCamera, const ue3::FVector& camLoc, const ue3::FRotator& camRot,
              bool hasRemoteState, const net::PacketPlayerState& remoteState,
              bool inputBlocked, float deltaTime);

    void Shutdown();

    bool  IsLocalSpeaking() const   { return m_localSpeaking; }
    float LocalMicLevel() const     { return m_localMicLevel; }
    bool  IsRemoteSpeaking() const  { return m_remoteSpeakTimer > 0.0f; }
    float RemoteVoiceLevel() const  { return (m_remoteSpeakTimer > 0.0f) ? m_remoteSpeakLevel : 0.0f; }
    bool  HasCaptureDevice() const  { return !m_captureUnavailable; }
    bool  HasPlaybackDevice() const { return !m_playbackUnavailable; }

    // Statyczne funkcje pomocnicze (uzywane tez w testach jednostkowych test_suite.cpp)
    static void EncodeFrame(const int16_t* pcm, size_t sampleCount,
                            int32_t& ioPredictor, int32_t& ioStepIndex,
                            net::PacketVoiceData& outPkt);
    static size_t DecodeFrame(const net::PacketVoiceData& pkt, int16_t* outPcm, size_t maxSamples);
    static void ComputeSpatialGains(const ue3::FVector& camLoc, const ue3::FRotator& camRot,
                                    const ue3::FVector& speakerPos, float maxDistMeters,
                                    float masterVolume, float& outLeftGain, float& outRightGain);

private:
    bool EnsureCaptureOpen();
    void CloseCapture();
    bool EnsurePlaybackOpen();
    void ClosePlayback();

    void PumpCapture(const CoopConfig& cfg, net::UdpTransport& net, bool pttActive);
    void PumpPlayback(const CoopConfig& cfg, net::UdpTransport& net,
                      bool hasCamera, const ue3::FVector& camLoc, const ue3::FRotator& camRot,
                      bool hasRemoteState, const net::PacketPlayerState& remoteState,
                      float deltaTime);

    static constexpr size_t kCapBufCount  = 8;  // 160 ms pierscien wejscia FIFO
    static constexpr size_t kPlayBufCount = 16; // 320 ms pierscien wyjscia stereo

    void* m_hWaveIn  = nullptr;
    void* m_hWaveOut = nullptr;

    struct WaveBufSlot {
        alignas(8) uint8_t hdrStorage[64]{};
        bool               prepared = false;
        bool               queued   = false;
    };

    std::array<WaveBufSlot, kCapBufCount>  m_capSlots{};
    std::array<std::array<int16_t, kFrameSamples>, kCapBufCount> m_capPcm{};
    size_t m_capReadIdx = 0;

    std::array<WaveBufSlot, kPlayBufCount> m_playSlots{};
    std::array<std::array<int16_t, kFrameSamples * 2>, kPlayBufCount> m_playStereoPcm{}; // L,R interleaved
    size_t m_playWriteIdx = 0;

    // Bufor anty-jitter po stronie odbiorcy (sortowany po 16-bit seq)
    std::deque<net::PacketVoiceData> m_jitterQueue;
    bool     m_playbackPrimed      = false;
    float    m_jitterWaitTimer     = 0.0f;
    uint16_t m_lastPlayedSeq       = 0;
    bool     m_hasLastPlayedSeq    = false;

    bool     m_captureUnavailable  = false;
    bool     m_playbackUnavailable = false;
    float    m_capRetryTimer       = 0.0f;
    float    m_playRetryTimer      = 0.0f;

    uint16_t m_txSeq               = 1;
    int32_t  m_encPredictor        = 0;
    int32_t  m_encStepIndex        = 0;
    float    m_hpPrevIn            = 0.0f;
    float    m_hpPrevOut           = 0.0f;
    float    m_agcGain             = 1.8f;

    int      m_captureMode         = -1;
    bool     m_localSpeaking       = false;
    float    m_localMicLevel       = 0.0f;
    float    m_vadHangover         = 0.0f;
    // Keep only the preceding 20 ms while voice activation is enabled.
    net::PacketVoiceData m_vadLead{};
    float    m_reorderWait = 0.f;

    float    m_remoteSpeakTimer    = 0.0f;
    float    m_remoteSpeakLevel    = 0.0f;
    float    m_smoothGainL         = 0.0f;
    float    m_smoothGainR         = 0.0f;
    bool     m_loggedFirstTx       = false;
    bool     m_loggedFirstRx       = false;
};

} // namespace o2coop
