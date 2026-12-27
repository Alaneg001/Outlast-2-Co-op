#pragma once
#include "Packets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace o2coop {

// Bufor ruchu partnera. Pakiety maja znacznik czasu nadawcy, wiec partner jest odtwarzany z malym,
// rownym opoznieniem zamiast skakac do kazdego pakietu. Opoznienie rosnie tylko przy niestabilnym laczu.
// Bez zaleznosci od silnika gry, dzieki czemu logika ma testy automatyczne.
class RemoteMotion {
public:
    static constexpr float kMinDelayMs      = 35.0f;
    static constexpr float kMaxDelayMs      = 180.0f;
    static constexpr float kMaxExtrapolateMs = 200.0f;
    static constexpr float kTeleportCm      = 500.0f;
    static constexpr float kMaxCorrectionCm = 250.0f;
    static constexpr float kCorrectionMs    = 90.0f;

    void Reset() { *this = RemoteMotion{}; }

    void Push(const net::PacketPlayerState& state, uint64_t receivedMs) {
        if (!m_samples.empty()) {
            const auto step = static_cast<int32_t>(state.timestampMs - m_samples.back().state.timestampMs);
            // Another clock (restarted game) or a long silence: old samples say nothing about the new path.
            if (step < -1000 || step > 2000) Reset();
            else if (step <= 0) return;
        }
        if (m_samples.empty()) m_baseStamp = state.timestampMs;
        Sample s{ state, static_cast<double>(static_cast<int32_t>(state.timestampMs - m_baseStamp)) };
        if (!m_samples.empty()) {
            const auto& last = m_samples.back();
            const float interval = static_cast<float>(s.time - last.time);
            m_intervalMs += 0.1f * (std::min(interval, 200.0f) - m_intervalMs);
            const float dx = state.posX - last.state.posX;
            const float dy = state.posY - last.state.posY;
            const float dz = state.posZ - last.state.posZ;
            s.teleport = dx * dx + dy * dy + dz * dz > kTeleportCm * kTeleportCm;
        }

        // The fastest packet shows the true clock offset. Slower ones were delayed on the way.
        const double offset = static_cast<double>(receivedMs) - s.time;
        if (!m_hasOffset || offset < m_offset) {
            m_offset    = offset;
            m_hasOffset = true;
        } else {
            m_offset += std::min(offset - m_offset, 0.02); // clocks drift by a few ms per minute
        }
        const float late = static_cast<float>(offset - m_offset);
        // Rise quickly, so a bad moment is covered. Fall slowly, so the delay does not oscillate.
        m_jitterMs += (late > m_jitterMs ? 0.35f : 0.01f) * (std::min(late, kMaxDelayMs) - m_jitterMs);

        m_samples.push_back(s);
        while (m_samples.size() > 40) m_samples.pop_front();
    }

    bool HasData() const { return !m_samples.empty(); }
    float DelayMs() const { return m_delayMs; }

    bool Evaluate(double nowMs, net::PacketPlayerState& out) {
        const double lastNow = m_lastNowMs;
        const Track track = Sampled(nowMs, out);
        if (track.kind == Track::None) return false;
        const float dt = lastNow < 0.0 ? 0.0f : static_cast<float>(std::clamp(nowMs - lastNow, 0.0, 100.0));
        BlendOutGuess(track, dt, out);
        return true;
    }

private:
    struct Sample {
        net::PacketPlayerState state{};
        double time     = 0.0; // ms, zegar nadawcy
        bool   teleport = false;
    };
    struct Track {
        enum Kind { None, Known, Guess };
        Kind   kind     = None;
        double base     = 0.0; // time of the sample behind the result
        bool   teleport = false;
    };

    Track Sampled(double nowMs, net::PacketPlayerState& out) {
        if (m_samples.empty()) return {};
        const float wanted = std::clamp(m_intervalMs * 1.25f + m_jitterMs * 1.25f, kMinDelayMs, kMaxDelayMs);
        // Change the delay by at most 5 % of real time: the partner never visibly speeds up.
        if (m_lastNowMs < 0.0) {
            m_delayMs = wanted;
        } else {
            const float step = static_cast<float>(std::clamp(nowMs - m_lastNowMs, 0.0, 100.0)) * 0.05f;
            m_delayMs += std::clamp(wanted - m_delayMs, -step, step);
        }
        m_lastNowMs = nowMs;

        double t = nowMs - m_offset - m_delayMs;
        // Time never runs backwards when the clock estimate improves.
        t = std::max(t, m_lastRenderTime);
        m_lastRenderTime = t;

        while (m_samples.size() > 2 && m_samples[1].time <= t) m_samples.pop_front();
        const Sample& a = m_samples.front();
        if (t <= a.time || m_samples.size() == 1) {
            out = a.state;
            if (t <= a.time) return { Track::Known, a.time, a.teleport };
            Extrapolate(a, t, out);
            return { Track::Guess, a.time, a.teleport };
        }
        const Sample& b = m_samples[1];
        if (t >= b.time) {
            out = b.state;
            Extrapolate(b, t, out);
            return { Track::Guess, b.time, b.teleport };
        }
        if (b.teleport) {
            out = a.state;
            return { Track::Known, a.time, a.teleport };
        }
        const float dt = static_cast<float>(b.time - a.time);
        const float u  = static_cast<float>((t - a.time) / dt);
        out = u < 0.5f ? a.state : b.state;
        out.posX = Curve(a.state.posX, b.state.posX, a.state.velX, b.state.velX, dt, u);
        out.posY = Curve(a.state.posY, b.state.posY, a.state.velY, b.state.velY, dt, u);
        out.posZ = Curve(a.state.posZ, b.state.posZ, a.state.velZ, b.state.velZ, dt, u);
        out.velX = Lerp(a.state.velX, b.state.velX, u);
        out.velY = Lerp(a.state.velY, b.state.velY, u);
        out.velZ = Lerp(a.state.velZ, b.state.velZ, u);
        out.meshOriginOffsetZ = Lerp(a.state.meshOriginOffsetZ, b.state.meshOriginOffsetZ, u);
        out.yawURU   = LerpAngle(a.state.yawURU, b.state.yawURU, u);
        out.pitchURU = LerpAngle(a.state.pitchURU, b.state.pitchURU, u);
        out.leanAmount = static_cast<int8_t>(std::lround(Lerp(a.state.leanAmount, b.state.leanAmount, u)));
        return { Track::Known, b.time, false };
    }

    // After lost packets the guessed position differs from the real path. Keep the shown position
    // continuous and let the error fade, instead of snapping the partner onto the path in one frame.
    void BlendOutGuess(const Track& track, float dtMs, net::PacketPlayerState& out) {
        const bool replaced = m_shownGuess && (track.kind == Track::Known || track.base != m_guessBase);
        if (track.teleport && track.base != m_guessBase) {
            ClearError();
        } else if (replaced) {
            const float dt = dtMs * 0.001f;
            const float ex = m_shown.posX + out.velX * dt - out.posX;
            const float ey = m_shown.posY + out.velY * dt - out.posY;
            const float ez = m_shown.posZ - out.posZ;
            ClearError();
            if (ex * ex + ey * ey + ez * ez < kMaxCorrectionCm * kMaxCorrectionCm) {
                m_error[0] = ex;
                m_error[1] = ey;
                m_error[2] = ez;
                m_yawError = static_cast<float>(static_cast<int16_t>(m_shown.yawURU - out.yawURU));
            }
        }
        const float keep = std::exp(-dtMs / kCorrectionMs);
        for (float& e : m_error) e *= keep;
        m_yawError *= keep;
        out.posX += m_error[0];
        out.posY += m_error[1];
        out.posZ += m_error[2];
        out.yawURU = static_cast<uint16_t>(out.yawURU + static_cast<int>(std::lround(m_yawError)));

        m_shown      = out;
        m_shownGuess = track.kind == Track::Guess;
        m_guessBase  = track.base;
    }
    void ClearError() {
        m_error[0] = m_error[1] = m_error[2] = 0.0f;
        m_yawError = 0.0f;
    }

    static float Lerp(float a, float b, float u) { return a + (b - a) * u; }
    static uint16_t LerpAngle(uint16_t a, uint16_t b, float u) {
        const auto diff = static_cast<int16_t>(b - a);
        return static_cast<uint16_t>(a + static_cast<int>(std::lround(diff * u)));
    }

    // Cubic Hermite. The reported velocity is ignored when it does not fit the actual movement
    // (walking into a wall, scripted animation), because the curve would overshoot.
    static float Curve(float p0, float p1, float v0, float v1, float dtMs, float u) {
        const float dt    = dtMs * 0.001f;
        const float delta = p1 - p0;
        float m0 = v0 * dt, m1 = v1 * dt;
        const float tolerance = std::fabs(delta) * 0.75f + 1.0f;
        if (std::fabs(m0 - delta) > tolerance || std::fabs(m1 - delta) > tolerance) return Lerp(p0, p1, u);
        const float u2 = u * u, u3 = u2 * u;
        return (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
    }

    // Missing packets: keep going with fading speed instead of freezing in mid-step.
    static void Extrapolate(const Sample& s, double t, net::PacketPlayerState& out) {
        const float ms = std::min(static_cast<float>(t - s.time), kMaxExtrapolateMs);
        const float travel = (ms - ms * ms / (2.0f * kMaxExtrapolateMs)) * 0.001f;
        out.posX += s.state.velX * travel;
        out.posY += s.state.velY * travel;
        // A wrong guess on Z puts the partner under the floor.
        if (s.state.moveFlags & (net::MF_InAir | net::MF_Climbing)) out.posZ += s.state.velZ * travel;
    }

    std::deque<Sample> m_samples;
    uint32_t m_baseStamp      = 0;
    double   m_offset         = 0.0;
    bool     m_hasOffset      = false;
    float    m_jitterMs       = 0.0f;
    float    m_intervalMs     = 22.0f;
    float    m_delayMs        = kMinDelayMs;
    double   m_lastNowMs      = -1.0;
    double   m_lastRenderTime = -1.0e18;

    // Fading difference between the shown (guessed) and the real path.
    net::PacketPlayerState m_shown{};
    bool     m_shownGuess = false;
    double   m_guessBase  = -1.0e18;
    float    m_error[3]{};
    float    m_yawError   = 0.0f;
};

} // namespace o2coop
