#pragma once
#include "Packets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace o2coop {

// Zegar snapshotow Hosta. Wszyscy wrogowie sa pokazywani w tej samej chwili zegara Hosta, z malym rownym
// opoznieniem, ktore rosnie tylko przy niestabilnym laczu. Bez zaleznosci od silnika gry (testy automatyczne).
class SnapshotClock {
public:
    static constexpr float kMinDelayMs = 55.0f;
    static constexpr float kMaxDelayMs = 240.0f;

    void Reset() { *this = SnapshotClock{}; }
    bool Started() const { return m_hasOffset; }
    float DelayMs() const { return m_delayMs; }

    // Czas snapshotu na osi zegara Hosta. steady = kolejny zwykly snapshot (20 Hz), a nie rzadki pusty sygnal.
    // restarted = Host uruchomil gre ponownie albo dlugo milczal, stare probki sa bezuzyteczne.
    double Push(uint32_t stampMs, double receivedMs, bool steady, bool& restarted) {
        restarted = false;
        if (m_hasOffset) {
            const auto step = static_cast<int32_t>(stampMs - m_lastStamp);
            if (step < -1000 || step > 3000) {
                Reset();
                restarted = true;
            } else if (step > 0 && steady) {
                m_intervalMs += 0.1f * (std::min(static_cast<float>(step), 200.0f) - m_intervalMs);
            }
        }
        if (!m_hasOffset) {
            m_baseStamp = stampMs;
            m_lastStamp = stampMs;
        }
        if (static_cast<int32_t>(stampMs - m_lastStamp) > 0) m_lastStamp = stampMs;

        const double time   = TimeOf(stampMs);
        const double offset = receivedMs - time;
        if (!m_hasOffset || offset < m_offset) {
            m_offset    = offset;
            m_hasOffset = true;
        } else {
            m_offset += std::min(offset - m_offset, 0.05);
        }
        const float late = static_cast<float>(offset - m_offset);
        m_jitterMs += (late > m_jitterMs ? 0.35f : 0.02f) * (std::min(late, kMaxDelayMs) - m_jitterMs);
        return time;
    }

    double TimeOf(uint32_t stampMs) const { return static_cast<double>(static_cast<int32_t>(stampMs - m_baseStamp)); }

    // Wolane raz na klatke. Czas nigdy sie nie cofa.
    double Advance(double nowMs) {
        const float wanted = std::clamp(m_intervalMs * 1.2f + m_jitterMs * 1.25f, kMinDelayMs, kMaxDelayMs);
        if (m_lastNowMs < 0.0) {
            m_delayMs = wanted;
        } else {
            const float step = static_cast<float>(std::clamp(nowMs - m_lastNowMs, 0.0, 100.0)) * 0.05f;
            m_delayMs += std::clamp(wanted - m_delayMs, -step, step);
        }
        m_lastNowMs  = nowMs;
        m_renderTime = std::max(nowMs - m_offset - m_delayMs, m_renderTime);
        return m_renderTime;
    }
    double RenderTime() const { return m_renderTime; }

private:
    uint32_t m_baseStamp  = 0;
    uint32_t m_lastStamp  = 0;
    double   m_offset     = 0.0;
    bool     m_hasOffset  = false;
    float    m_jitterMs   = 0.0f;
    float    m_intervalMs = 50.0f;
    float    m_delayMs    = kMinDelayMs;
    double   m_lastNowMs  = -1.0;
    double   m_renderTime = -1.0e18;
};

// Tor jednego wroga: pozycja miedzy dwoma znanymi stanami Hosta zamiast gonienia ostatniego pakietu.
class EnemyTrack {
public:
    static constexpr float kMaxExtrapolateMs = 150.0f;
    static constexpr float kTeleportCm       = 400.0f;

    void Clear() { m_samples.clear(); }
    bool HasData() const { return !m_samples.empty(); }

    void Push(const net::AIActorState& state, double time) {
        Sample s{ state, time, false };
        if (!m_samples.empty()) {
            const auto& last = m_samples.back();
            if (time <= last.time) return;
            const float dx = state.posX - last.state.posX;
            const float dy = state.posY - last.state.posY;
            const float dz = state.posZ - last.state.posZ;
            s.teleport = dx * dx + dy * dy + dz * dz > kTeleportCm * kTeleportCm;
        }
        m_samples.push_back(s);
        while (m_samples.size() > 24) m_samples.pop_front();
    }

    // Stan wroga w chwili t (zegar Hosta). false = brak danych.
    bool Evaluate(double t, net::AIActorState& out) {
        if (m_samples.empty()) return false;
        while (m_samples.size() > 2 && m_samples[1].time <= t) m_samples.pop_front();
        const Sample& a = m_samples.front();
        if (t <= a.time) {
            out = a.state;
            return true;
        }
        if (m_samples.size() == 1) {
            out = a.state;
            Extrapolate(a, t, out);
            return true;
        }
        const Sample& b = m_samples[1];
        if (t >= b.time) {
            out = b.state;
            Extrapolate(b, t, out);
            return true;
        }
        if (b.teleport) {
            out = a.state;
            return true;
        }
        const float dt = static_cast<float>(b.time - a.time);
        const float u  = static_cast<float>((t - a.time) / dt);
        out = u < 0.5f ? a.state : b.state;
        out.posX = Curve(a.state.posX, b.state.posX, a.state.velX, b.state.velX, dt, u);
        out.posY = Curve(a.state.posY, b.state.posY, a.state.velY, b.state.velY, dt, u);
        out.posZ = Lerp(a.state.posZ, b.state.posZ, u);
        out.velX = Lerp(a.state.velX, b.state.velX, u);
        out.velY = Lerp(a.state.velY, b.state.velY, u);
        out.velZ = Lerp(a.state.velZ, b.state.velZ, u);
        out.animSlider = Lerp(a.state.animSlider, b.state.animSlider, u);
        const auto turn = static_cast<int16_t>(b.state.yawURU - a.state.yawURU);
        out.yawURU = static_cast<uint16_t>(a.state.yawURU + static_cast<int>(std::lround(turn * u)));
        return true;
    }

private:
    struct Sample {
        net::AIActorState state{};
        double time     = 0.0;
        bool   teleport = false;
    };

    static float Lerp(float a, float b, float u) { return a + (b - a) * u; }

    // Hermite, ale tylko gdy zgloszona predkosc zgadza sie z faktycznym ruchem. Inaczej krzywa by przestrzelila.
    static float Curve(float p0, float p1, float v0, float v1, float dtMs, float u) {
        const float dt = dtMs * 0.001f, delta = p1 - p0;
        const float m0 = v0 * dt, m1 = v1 * dt;
        const float tolerance = std::fabs(delta) * 0.75f + 2.0f;
        if (std::fabs(m0 - delta) > tolerance || std::fabs(m1 - delta) > tolerance) return Lerp(p0, p1, u);
        const float u2 = u * u, u3 = u2 * u;
        return (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
    }

    // Zgubione pakiety: jeszcze chwile idzie dalej, coraz wolniej. Z zostaje, zeby nie wszedl pod podloge.
    static void Extrapolate(const Sample& s, double t, net::AIActorState& out) {
        const float ms     = std::min(static_cast<float>(t - s.time), kMaxExtrapolateMs);
        const float travel = (ms - ms * ms / (2.0f * kMaxExtrapolateMs)) * 0.001f;
        const float keep   = 1.0f - ms / kMaxExtrapolateMs;
        out.posX += s.state.velX * travel;
        out.posY += s.state.velY * travel;
        out.velX = s.state.velX * keep;
        out.velY = s.state.velY * keep;
        out.velZ = 0.0f;
        out.animSlider = s.state.animSlider;
    }

    std::deque<Sample> m_samples;
};

} // namespace o2coop
