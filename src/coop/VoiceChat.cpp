#include "VoiceChat.hpp"
#include "../common/Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace o2coop {

namespace {

static_assert(sizeof(WAVEHDR) <= 64, "WAVEHDR przekracza rozmiar WaveBufSlot::hdrStorage");

constexpr int kImaIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

constexpr int kImaStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

inline WAVEHDR* AsWaveHdr(uint8_t* storage) {
    return reinterpret_cast<WAVEHDR*>(storage);
}

inline bool SeqMoreRecent(uint16_t a, uint16_t b) {
    return static_cast<int16_t>(a - b) > 0;
}

inline int16_t SoftClampPcm(float v) {
    constexpr float kKnee = 27500.0f;
    constexpr float kMax  = 32767.0f;
    float av = std::fabs(v);
    if (av > kKnee) {
        float excess = (av - kKnee) / (kMax - kKnee);
        float shaped = kKnee + (kMax - kKnee) * std::tanh(excess);
        v = (v >= 0.0f) ? shaped : -shaped;
    }
    return static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f));
}

bool IsCurrentProcessForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return (fgPid == GetCurrentProcessId());
}

} // namespace

VoiceChat::~VoiceChat() {
    Shutdown();
}

void VoiceChat::EncodeFrame(const int16_t* pcm, size_t sampleCount,
                            int32_t& ioPredictor, int32_t& ioStepIndex,
                            net::PacketVoiceData& outPkt) {
    size_t n = std::min<size_t>(sampleCount, kFrameSamples);
    if (ioPredictor == 0 && ioStepIndex == 0 && n >= 2) {
        ioPredictor = pcm[0];
        int initDiff = std::abs(static_cast<int>(pcm[1]) - static_cast<int>(pcm[0])) / 2;
        int bestIdx = 0;
        while (bestIdx < 80 && kImaStepTable[bestIdx] < initDiff) {
            ++bestIdx;
        }
        ioStepIndex = bestIdx;
    }
    ioPredictor = std::clamp(ioPredictor, -32768, 32767);
    ioStepIndex = std::clamp(ioStepIndex, 0, 88);

    outPkt.predictor    = static_cast<int16_t>(ioPredictor);
    outPkt.stepIndex    = static_cast<uint8_t>(ioStepIndex);
    outPkt.sampleCount  = static_cast<uint16_t>(n);
    outPkt.encodedBytes = static_cast<uint16_t>((n + 1) / 2);
    std::memset(outPkt.adpcm, 0, sizeof(outPkt.adpcm));

    for (size_t i = 0; i < n; ++i) {
        int step = kImaStepTable[ioStepIndex];
        int diff = static_cast<int>(pcm[i]) - ioPredictor;
        int code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }
        int vpdiff = step >> 3;
        if (diff >= step) {
            code |= 4;
            diff -= step;
            vpdiff += step;
        }
        if (diff >= (step >> 1)) {
            code |= 2;
            diff -= (step >> 1);
            vpdiff += (step >> 1);
        }
        if (diff >= (step >> 2)) {
            code |= 1;
            vpdiff += (step >> 2);
        }

        ioPredictor += (code & 8) ? -vpdiff : vpdiff;
        ioPredictor = std::clamp(ioPredictor, -32768, 32767);
        ioStepIndex = std::clamp(ioStepIndex + kImaIndexTable[code], 0, 88);

        if ((i & 1) == 0) {
            outPkt.adpcm[i >> 1] = static_cast<uint8_t>(code & 0x0F);
        } else {
            outPkt.adpcm[i >> 1] |= static_cast<uint8_t>((code & 0x0F) << 4);
        }
    }
}

size_t VoiceChat::DecodeFrame(const net::PacketVoiceData& pkt, int16_t* outPcm, size_t maxSamples) {
    if (!outPcm || maxSamples == 0) return 0;
    size_t maxByBytes = static_cast<size_t>(std::min<uint16_t>(pkt.encodedBytes, sizeof(pkt.adpcm))) * 2;
    size_t n = std::min({ static_cast<size_t>(pkt.sampleCount), maxByBytes, maxSamples, kFrameSamples });
    int32_t predictor = pkt.predictor;
    int32_t stepIndex = std::clamp<int32_t>(pkt.stepIndex, 0, 88);

    for (size_t i = 0; i < n; ++i) {
        uint8_t byteVal = pkt.adpcm[i >> 1];
        int code = ((i & 1) == 0) ? (byteVal & 0x0F) : ((byteVal >> 4) & 0x0F);

        int step = kImaStepTable[stepIndex];
        int vpdiff = step >> 3;
        if (code & 4) vpdiff += step;
        if (code & 2) vpdiff += (step >> 1);
        if (code & 1) vpdiff += (step >> 2);

        predictor += (code & 8) ? -vpdiff : vpdiff;
        predictor = std::clamp(predictor, -32768, 32767);
        stepIndex = std::clamp(stepIndex + kImaIndexTable[code], 0, 88);
        outPcm[i] = static_cast<int16_t>(predictor);
    }
    return n;
}

void VoiceChat::ComputeSpatialGains(const ue3::FVector& camLoc, const ue3::FRotator& camRot,
                                    const ue3::FVector& speakerPos, float maxDistMeters,
                                    float masterVolume, float& outLeftGain, float& outRightGain) {
    constexpr float kPi       = 3.14159265358979323846f;
    constexpr float kUruToRad = kPi / 32768.0f;

    float vol = std::clamp(masterVolume, 0.0f, 2.5f);
    if (!std::isfinite(masterVolume) || !std::isfinite(maxDistMeters) || vol <= 0.001f) {
        outLeftGain = outRightGain = 0.0f;
        return;
    }

    float dx = speakerPos.X - camLoc.X;
    float dy = speakerPos.Y - camLoc.Y;
    float dz = speakerPos.Z - camLoc.Z;
    float distUnits  = std::sqrt(dx * dx + dy * dy + dz * dz);
    float distMeters = distUnits / 100.0f;

    float maxDist = std::clamp(maxDistMeters, 5.0f, 120.0f);
    if (!std::isfinite(distMeters) || distMeters >= maxDist) {
        outLeftGain = outRightGain = 0.0f;
        return;
    }

    // 1. Tlumienie odleglosci 3D: pelna glosnosc do 2.5m, potem naturalny lagodniejszy spadek do maxDist
    constexpr float kFullDist = 2.5f;
    float atten = 1.0f;
    if (distMeters > kFullDist) {
        float t = std::clamp((distMeters - kFullDist) / std::max(1.0f, maxDist - kFullDist), 0.0f, 1.0f);
        // Plynna krzywa (1-t)^1.55: dobrze slyszalna rozmowa z 10-15m, cichy szept pod maxDist
        atten = std::pow(1.0f - t, 1.55f);
    }

    // 2. Wektory Forward i Right kamery UE3 (lewo-skretny: X=Forward, Y=Right, Z=Up)
    float p = static_cast<float>(camRot.Pitch) * kUruToRad;
    float y = static_cast<float>(camRot.Yaw)   * kUruToRad;
    float r = static_cast<float>(camRot.Roll)  * kUruToRad;
    float sp = std::sin(p), cp = std::cos(p);
    float sy = std::sin(y), cy = std::cos(y);
    float sr = std::sin(r), cr = std::cos(r);

    float fwdX   = cp * cy;
    float fwdY   = cp * sy;
    float fwdZ   = sp;
    float rightX = sr * sp * cy - cr * sy;
    float rightY = sr * sp * sy + cr * cy;
    float rightZ = -sr * cp;

    float pan = 0.0f;
    float rearFactor = 1.0f;
    if (distUnits > 1.0f) {
        float invD = 1.0f / distUnits;
        float nx = dx * invD, ny = dy * invD, nz = dz * invD;
        pan = std::clamp(nx * rightX + ny * rightY + nz * rightZ, -1.0f, 1.0f);
        if (distMeters < 1.2f) pan *= (distMeters / 1.2f);
        float fwdDot = std::clamp(nx * fwdX + ny * fwdY + nz * fwdZ, -1.0f, 1.0f);
        if (fwdDot < 0.0f) {
            rearFactor = 0.86f + 0.14f * (1.0f + fwdDot);
        }
    }

    // Constant-power stereo panning z naturalnym przesluchem akustycznym
    float angle = (pan * 0.80f + 1.0f) * (kPi * 0.25f);
    float panL  = std::cos(angle) * 1.41421356f;
    float panR  = std::sin(angle) * 1.41421356f;

    float baseGain = atten * rearFactor * vol;
    outLeftGain  = baseGain * panL;
    outRightGain = baseGain * panR;
}

bool VoiceChat::EnsureCaptureOpen() {
    if (m_hWaveIn) return true;
    if (m_capRetryTimer > 0.0f) return false;

    WAVEFORMATEX wf{};
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 1;
    wf.nSamplesPerSec  = kSampleRate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = 2;
    wf.nAvgBytesPerSec = kSampleRate * 2;

    HWAVEIN hIn = nullptr;
    MMRESULT mr = waveInOpen(&hIn, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR || !hIn) {
        m_captureUnavailable = true;
        m_capRetryTimer      = 6.0f;
        O2_LOG_WARN("VoiceChat: brak dostepnego mikrofonu (waveInOpen err=%u)", static_cast<unsigned>(mr));
        return false;
    }

    m_hWaveIn            = hIn;
    m_capReadIdx         = 0;
    m_captureUnavailable = false;
    auto failCapture = [&]() {
        CloseCapture();
        m_captureUnavailable = true;
        m_capRetryTimer = 6.f;
        O2_LOG_WARN("VoiceChat: nie udalo sie uruchomic buforow mikrofonu");
        return false;
    };
    for (size_t i = 0; i < kCapBufCount; ++i) {
        auto* hdr = AsWaveHdr(m_capSlots[i].hdrStorage);
        std::memset(hdr, 0, sizeof(WAVEHDR));
        hdr->lpData         = reinterpret_cast<LPSTR>(m_capPcm[i].data());
        hdr->dwBufferLength = static_cast<DWORD>(kFrameSamples * sizeof(int16_t));
        if (waveInPrepareHeader(hIn, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) return failCapture();
        m_capSlots[i].prepared = true;
        if (waveInAddBuffer(hIn, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) return failCapture();
        m_capSlots[i].queued = true;
    }
    if (waveInStart(hIn) != MMSYSERR_NOERROR) return failCapture();
    O2_LOG_INFO("VoiceChat: mikrofon aktywny (16 kHz mono -> IMA-ADPCM 4:1, AGC + 3D Proximity)");
    return true;
}

void VoiceChat::CloseCapture() {
    if (!m_hWaveIn) return;
    HWAVEIN hIn = reinterpret_cast<HWAVEIN>(m_hWaveIn);
    m_hWaveIn = nullptr;
    waveInReset(hIn);
    for (size_t i = 0; i < kCapBufCount; ++i) {
        if (m_capSlots[i].prepared) {
            waveInUnprepareHeader(hIn, AsWaveHdr(m_capSlots[i].hdrStorage), sizeof(WAVEHDR));
            m_capSlots[i].prepared = false;
            m_capSlots[i].queued   = false;
        }
    }
    waveInClose(hIn);
    m_captureMode = -1;
    m_vadLead = {};
    m_encPredictor = m_encStepIndex = 0;
    m_hpPrevIn = m_hpPrevOut = m_vadHangover = 0.f;
    m_agcGain = 1.8f;
    m_capReadIdx    = 0;
    m_localSpeaking = false;
    m_localMicLevel = 0.0f;
}

bool VoiceChat::EnsurePlaybackOpen() {
    if (m_hWaveOut) return true;
    if (m_playRetryTimer > 0.0f) return false;

    WAVEFORMATEX wf{};
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 2; // Stereo dla 3D Proximity Panning L/R
    wf.nSamplesPerSec  = kSampleRate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = 4;
    wf.nAvgBytesPerSec = kSampleRate * 4;

    HWAVEOUT hOut = nullptr;
    MMRESULT mr = waveOutOpen(&hOut, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR || !hOut) {
        m_playbackUnavailable = true;
        m_playRetryTimer      = 6.0f;
        O2_LOG_WARN("VoiceChat: brak urzadzenia odtwarzania audio (waveOutOpen err=%u)", static_cast<unsigned>(mr));
        return false;
    }

    m_hWaveOut            = hOut;
    m_playWriteIdx        = 0;
    m_playbackUnavailable = false;
    for (size_t i = 0; i < kPlayBufCount; ++i) {
        auto* hdr = AsWaveHdr(m_playSlots[i].hdrStorage);
        std::memset(hdr, 0, sizeof(WAVEHDR));
        hdr->lpData         = reinterpret_cast<LPSTR>(m_playStereoPcm[i].data());
        hdr->dwBufferLength = static_cast<DWORD>(kFrameSamples * 2 * sizeof(int16_t));
        if (waveOutPrepareHeader(hOut, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            ClosePlayback();
            m_playbackUnavailable = true;
            m_playRetryTimer = 2.f;
            return false;
        }
        m_playSlots[i].prepared = true;
        m_playSlots[i].queued = false;
    }
    O2_LOG_INFO("VoiceChat: odtwarzacz 3D Stereo Proximity gotowy (16 kHz stereo, 40ms jitter buffer)");
    return true;
}

void VoiceChat::ClosePlayback() {
    if (!m_hWaveOut) return;
    HWAVEOUT hOut = reinterpret_cast<HWAVEOUT>(m_hWaveOut);
    m_hWaveOut = nullptr;
    waveOutReset(hOut);
    for (size_t i = 0; i < kPlayBufCount; ++i) {
        if (m_playSlots[i].prepared) {
            waveOutUnprepareHeader(hOut, AsWaveHdr(m_playSlots[i].hdrStorage), sizeof(WAVEHDR));
            m_playSlots[i].prepared = false;
            m_playSlots[i].queued   = false;
        }
    }
    waveOutClose(hOut);
    m_jitterQueue.clear();
    m_playbackPrimed   = false;
    m_jitterWaitTimer  = 0.0f;
    m_hasLastPlayedSeq = false;
}

void VoiceChat::Shutdown() {
    CloseCapture();
    ClosePlayback();
    m_jitterQueue.clear();
    m_playbackPrimed = m_hasLastPlayedSeq = false;
    m_smoothGainL = m_smoothGainR = m_jitterWaitTimer = m_reorderWait = 0.f;
    m_remoteSpeakTimer = 0.0f;
    m_remoteSpeakLevel = 0.0f;
    m_loggedFirstTx    = false;
    m_loggedFirstRx    = false;
}

void VoiceChat::PumpCapture(const CoopConfig& cfg, net::UdpTransport& net, bool pttActive) {
    // Do not transmit samples collected before a mode switch or a new PTT press.
    if (m_hWaveIn && m_captureMode != cfg.voiceMode) CloseCapture();
    if (cfg.voiceMode != 1 && !(cfg.voiceMode == 0 && pttActive)) {
        CloseCapture();
        return;
    }

    if (!EnsureCaptureOpen()) {
        m_localSpeaking = false;
        m_localMicLevel = 0.0f;
        return;
    }

    HWAVEIN hIn = reinterpret_cast<HWAVEIN>(m_hWaveIn);
    m_captureMode = cfg.voiceMode;
    bool transmittedAny = false;
    int16_t procPcm[kFrameSamples]{};

    // KRYTYCZNE: odczyt w SCISLEJ kolejnosci FIFO od m_capReadIdx — nigdy poza kolejnoscia przy zawinieciu!
    for (size_t k = 0; k < kCapBufCount; ++k) {
        size_t idx = m_capReadIdx;
        auto* hdr = AsWaveHdr(m_capSlots[idx].hdrStorage);
        if (!m_capSlots[idx].prepared || !(hdr->dwFlags & WHDR_DONE)) break;

        size_t samples = std::min<size_t>(hdr->dwBytesRecorded / sizeof(int16_t), kFrameSamples);
        if (samples > 0) {
            const int16_t* raw = m_capPcm[idx].data();

            // 1. Filtr gornoprzepustowy (usuwa DC offset i buczenie <80Hz) + pomiar RMS surowego sygnalu
            double rawSumSq = 0.0;
            float filtered[kFrameSamples]{};
            for (size_t s = 0; s < samples; ++s) {
                float x = static_cast<float>(raw[s]);
                float y = x - m_hpPrevIn + 0.96f * m_hpPrevOut;
                m_hpPrevIn  = x;
                m_hpPrevOut = y;
                filtered[s] = y;
                double vn = static_cast<double>(y) / 32768.0;
                rawSumSq += vn * vn;
            }
            float rawRms = static_cast<float>(std::sqrt(rawSumSq / static_cast<double>(samples)));

            // 2. Plynny AGC (Automatic Gain Control 1.2x..4.0x) - wyrazny glos nawet na cichych mikrofonach!
            if (rawRms > 0.004f) {
                float targetGain = std::clamp(0.18f / rawRms, 1.2f, 4.0f);
                float alpha = (targetGain < m_agcGain) ? 0.35f : 0.06f; // szybki atak, plynne podbicie
                m_agcGain += (targetGain - m_agcGain) * alpha;
            }

            double outSumSq = 0.0;
            for (size_t s = 0; s < samples; ++s) {
                int16_t sp = SoftClampPcm(filtered[s] * m_agcGain);
                procPcm[s] = sp;
                double vn = static_cast<double>(sp) / 32768.0;
                outSumSq += vn * vn;
            }
            float outRms = static_cast<float>(std::sqrt(outSumSq / static_cast<double>(samples)));
            m_localMicLevel = std::clamp(outRms * 4.2f, 0.0f, 1.0f);

            // A slow render frame can return several audio blocks at once.
            if (cfg.voiceMode == 1) {
                m_vadHangover = std::max(0.f, m_vadHangover - float(samples) / kSampleRate);
                if (rawRms >= .008f) m_vadHangover = .32f;
            }
            net::PacketVoiceData pkt{};
            pkt.flags = 1;
            EncodeFrame(procPcm, samples, m_encPredictor, m_encStepIndex, pkt);
            if (cfg.voiceMode == 1 && m_vadHangover <= 0.f) {
                m_vadLead = pkt;
            } else {
                if (cfg.voiceMode == 1 && m_vadLead.sampleCount) {
                    m_vadLead.seq = m_txSeq++;
                    net.QueueVoice(m_vadLead);
                    m_vadLead = {};
                }
                pkt.seq = m_txSeq++;
                net.QueueVoice(pkt);
                transmittedAny = true;
                if (!m_loggedFirstTx) {
                    m_loggedFirstTx = true;
                    O2_LOG_INFO("VoiceChat: [TX] aktywna transmisja glosu (mode=%d, rawRms=%.4f, agc=%.2fx, bytes=%u)",
                                cfg.voiceMode, rawRms, m_agcGain, pkt.encodedBytes);
                }
            }
        }

        hdr->dwFlags &= ~WHDR_DONE;
        if (waveInAddBuffer(hIn, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            CloseCapture();
            m_captureUnavailable = true;
            m_capRetryTimer = 6.f;
            return;
        }
        m_capReadIdx = (m_capReadIdx + 1) % kCapBufCount;
    }

    if (transmittedAny) {
        m_localSpeaking = true;
    } else if (cfg.voiceMode == 1 && m_vadHangover <= 0.0f) {
        m_localSpeaking = false;
    }
}

void VoiceChat::PumpPlayback(const CoopConfig& cfg, net::UdpTransport& net,
                             bool hasCamera, const ue3::FVector& camLoc, const ue3::FRotator& camRot,
                             bool hasRemoteState, const net::PacketPlayerState& remoteState,
                             float deltaTime) {
    // 1. Odzyskujemy zakonczone bufory wyjsciowe i liczymy ile aktualnie gra w karcie dzwiekowej
    size_t queuedInHardware = 0;
    if (m_hWaveOut) {
        for (size_t i = 0; i < kPlayBufCount; ++i) {
            auto* hdr = AsWaveHdr(m_playSlots[i].hdrStorage);
            if (m_playSlots[i].queued) {
                if (hdr->dwFlags & WHDR_DONE) {
                    m_playSlots[i].queued = false;
                } else {
                    ++queuedInHardware;
                }
            }
        }
    }

    // No reliable position means no proximity playback, including queued samples.
    float targetGainL = 0.f, targetGainR = 0.f;
    float dbgDistM = 0.0f;
    if (hasCamera && hasRemoteState) {
        float headOffZ = 160.0f;
        if (remoteState.moveFlags & net::MF_Crawling)       headOffZ = 55.0f;
        else if (remoteState.moveFlags & net::MF_Crouching) headOffZ = 110.0f;
        ue3::FVector speakerPos{
            remoteState.posX,
            remoteState.posY,
            remoteState.posZ + remoteState.meshOriginOffsetZ + headOffZ
        };
        dbgDistM = camLoc.Dist(speakerPos) / 100.0f;
        ComputeSpatialGains(camLoc, camRot, speakerPos, cfg.voiceMaxDistMeters,
                            cfg.voiceVolume, targetGainL, targetGainR);
    }

    auto batch = net.DrainIncomingVoice();
    const float audibleGain = std::max(targetGainL, targetGainR);
    if (audibleGain <= .002f) {
        if (queuedInHardware && m_hWaveOut) {
            if (waveOutReset(reinterpret_cast<HWAVEOUT>(m_hWaveOut)) == MMSYSERR_NOERROR) {
                for (auto& slot : m_playSlots) slot.queued = false;
            }
        }
        m_jitterQueue.clear();
        m_hasLastPlayedSeq = false;
        m_playbackPrimed = false;
        m_jitterWaitTimer = m_reorderWait = 0.f;
        m_smoothGainL = m_smoothGainR = 0.f;
        m_remoteSpeakTimer = m_remoteSpeakLevel = 0.f;
        return;
    }
    // Sort only unplayed packets. Sequence comparisons also handle wrap-around.
    for (const auto& pkt : batch) {
        if (pkt.sampleCount == 0 || pkt.encodedBytes == 0) continue;
        if (m_hasLastPlayedSeq && !SeqMoreRecent(pkt.seq, m_lastPlayedSeq)) continue;

        bool dup = false;
        auto insPos = m_jitterQueue.end();
        for (auto it = m_jitterQueue.begin(); it != m_jitterQueue.end(); ++it) {
            if (it->seq == pkt.seq) { dup = true; break; }
            if (SeqMoreRecent(it->seq, pkt.seq)) { insPos = it; break; }
        }
        if (!dup) {
            m_jitterQueue.insert(insPos, pkt);
        }
    }

    // Ograniczamy kolejke do 6 ramek (120 ms), zeby po lagu glos nie narastal z opoznieniem
    while (m_jitterQueue.size() > 6) {
        m_jitterQueue.pop_front();
    }

    if (m_jitterQueue.empty()) {
        if (queuedInHardware == 0) {
            m_playbackPrimed  = false;
            m_jitterWaitTimer = 0.0f;
        }
        return;
    }

    // 3. Pre-roll 2 ramek (40 ms) na starcie nowej wypowiedzi eliminuje rwanie przy jitterze Steam P2P!
    if (!m_playbackPrimed) {
        m_jitterWaitTimer += deltaTime;
        if (m_jitterQueue.size() < 2 && m_jitterWaitTimer < 0.040f) {
            return;
        }
        m_playbackPrimed  = true;
        m_jitterWaitTimer = 0.0f;
    }

    int16_t monoPcm[kFrameSamples]{};
    bool firstOfBurst = (queuedInHardware == 0);

    while (!m_jitterQueue.empty() && queuedInHardware < 4) {
        const auto next = static_cast<uint16_t>(m_lastPlayedSeq + 1);
        // Wait for a late packet only while hardware still has audio to play.
        if (m_hasLastPlayedSeq && m_jitterQueue.front().seq != next &&
            queuedInHardware && m_jitterQueue.size() < 4 && m_reorderWait < .020f) {
            m_reorderWait += deltaTime;
            break;
        }
        m_reorderWait = 0.f;
        net::PacketVoiceData pkt = m_jitterQueue.front();
        m_jitterQueue.pop_front();
        m_lastPlayedSeq    = pkt.seq;
        m_hasLastPlayedSeq = true;

        size_t n = DecodeFrame(pkt, monoPcm, kFrameSamples);
        if (n == 0) continue;

        double sumSq = 0.0;
        for (size_t s = 0; s < n; ++s) {
            double v = static_cast<double>(monoPcm[s]) / 32768.0;
            sumSq += v * v;
        }
        float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(n)));

        if (!EnsurePlaybackOpen()) {
            m_jitterQueue.clear();
            m_playbackPrimed = false;
            return;
        }

        // Szukamy wolnego slotu waveOut w kolejnosci pierscienia
        size_t freeIdx = kPlayBufCount;
        for (size_t k = 0; k < kPlayBufCount; ++k) {
            size_t cand = (m_playWriteIdx + k) % kPlayBufCount;
            if (m_playSlots[cand].prepared && !m_playSlots[cand].queued) {
                freeIdx = cand;
                m_playWriteIdx = (cand + 1) % kPlayBufCount;
                break;
            }
        }
        if (freeIdx == kPlayBufCount) break;

        int16_t* stereo = m_playStereoPcm[freeIdx].data();
        float invN = 1.0f / static_cast<float>(n);
        float startL = firstOfBurst ? targetGainL : m_smoothGainL;
        float startR = firstOfBurst ? targetGainR : m_smoothGainR;
        constexpr size_t kFadeSamples = 64; // 4 ms anty-klik na starcie serii
        for (size_t s = 0; s < n; ++s) {
            float t = static_cast<float>(s + 1) * invN;
            float gL = startL + (targetGainL - startL) * t;
            float gR = startR + (targetGainR - startR) * t;
            if (firstOfBurst && s < kFadeSamples) {
                float f = static_cast<float>(s + 1) / static_cast<float>(kFadeSamples);
                gL *= f;
                gR *= f;
            }
            float sample = static_cast<float>(monoPcm[s]);
            stereo[s * 2 + 0] = SoftClampPcm(sample * gL);
            stereo[s * 2 + 1] = SoftClampPcm(sample * gR);
        }
        m_smoothGainL = targetGainL;
        m_smoothGainR = targetGainR;
        firstOfBurst  = false;

        auto* hdr = AsWaveHdr(m_playSlots[freeIdx].hdrStorage);
        hdr->dwBufferLength = static_cast<DWORD>(n * 2 * sizeof(int16_t));
        hdr->dwFlags &= ~WHDR_DONE;
        MMRESULT wr = waveOutWrite(reinterpret_cast<HWAVEOUT>(m_hWaveOut), hdr, sizeof(WAVEHDR));
        if (wr != MMSYSERR_NOERROR) {
            O2_LOG_WARN("VoiceChat: waveOutWrite failed (%u), reopening audio", unsigned(wr));
            ClosePlayback();
            m_playbackUnavailable = true;
            m_playRetryTimer = 1.f;
            return;
        }
        if (rms > 0.005f && audibleGain > 0.015f) {
            m_remoteSpeakTimer = 0.30f;
            m_remoteSpeakLevel = std::clamp(rms * 5.0f * std::min(1.25f, audibleGain), 0.15f, 1.0f);
        }
        m_playSlots[freeIdx].queued = true;
        ++queuedInHardware;
        if (!m_loggedFirstRx) {
            m_loggedFirstRx = true;
            O2_LOG_INFO("VoiceChat: [RX] odbior glosu 3D (dist=%.1fm, gainL=%.2f, gainR=%.2f, rms=%.4f)",
                        dbgDistM, targetGainL, targetGainR, rms);
        }
    }
}

void VoiceChat::Tick(const CoopConfig& cfg, net::UdpTransport& net,
                     bool hasCamera, const ue3::FVector& camLoc, const ue3::FRotator& camRot,
                     bool hasRemoteState, const net::PacketPlayerState& remoteState,
                     bool inputBlocked, float deltaTime) {
    if (m_capRetryTimer > 0.0f)    m_capRetryTimer    = std::max(0.0f, m_capRetryTimer - deltaTime);
    if (m_playRetryTimer > 0.0f)   m_playRetryTimer   = std::max(0.0f, m_playRetryTimer - deltaTime);
    if (m_remoteSpeakTimer > 0.0f) m_remoteSpeakTimer = std::max(0.0f, m_remoteSpeakTimer - deltaTime);

    if (!net.IsConnected()) {
        Shutdown();
        return;
    }

    if (inputBlocked || !IsCurrentProcessForeground()) {
        CloseCapture();
    } else {
        const bool pttHeld = cfg.voiceMode == 0 && (GetAsyncKeyState('V') & 0x8000) != 0;
        PumpCapture(cfg, net, pttHeld);
    }
    PumpPlayback(cfg, net, hasCamera, camLoc, camRot, hasRemoteState, remoteState, deltaTime);
}

} // namespace o2coop
