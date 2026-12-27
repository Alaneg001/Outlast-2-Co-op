#pragma once
#include "Packets.hpp"
#include <cmath>

namespace o2coop::steps {

enum class Surface { Other, Wood, HollowWood, Beam };

inline bool Grounded(uint16_t flags) {
    return !(flags & (net::MF_InAir | net::MF_Jumping | net::MF_Swimming | net::MF_Climbing |
                      net::MF_Crawling | net::MF_Hiding | net::MF_Dead));
}

// Only the owner knows the surface and real foot contacts. Repeat the last
// contact briefly so a dropped UDP packet does not swallow the sound.
class Sender {
public:
    uint16_t Sample(const net::PacketPlayerState& state, Surface floor, float contactTime) {
        const uint32_t now = state.timestampMs;
        const float distance = std::hypot(state.posX - x, state.posY - y);
        const uint32_t elapsed = now - previous;
        const bool validTime = std::isfinite(contactTime) && contactTime >= 0.f;
        const bool contact = validTime && lastContact >= 0.f && contactTime > lastContact;
        lastContact = validTime ? contactTime : -1.f;
        previous = now;
        x = state.posX;
        y = state.posY;
        const bool reset = !ready || elapsed > 240 || !std::isfinite(distance) ||
                           distance > 12.f + 1.1f * elapsed || !Grounded(state.moveFlags);
        ready = true;
        if (reset || floor == Surface::Other) {
            stride = 0.f;
            marker = 0;
            return 0;
        }
        const bool run = (state.moveFlags & net::MF_Sprinting) != 0;
        // Some balance animations do not update LastFootstepTime. In that case
        // use actual displacement, never a timer while the player stands still.
        const float length = floor == Surface::Beam ? (run ? 89.f : 48.f) :
                             run ? 156.f : (state.moveFlags & net::MF_Crouching) ? 58.f : 87.f;
        stride += distance;
        if (contact) {
            lastNative = now;
            nativeSeen = true;
        }
        const bool fallback = stride >= length && (!nativeSeen || now - lastNative > (run ? 460u : 800u));
        if ((contact || fallback) && (stride > 2.f || distance > .1f) &&
            (!emitted || now - emittedAt >= 155u)) {
            emittedAt = now;
            emitted = true;
            stride = 0.f;
            serial = (serial + 1u) & 7u;
            marker = uint16_t(net::MF_WoodStep | (serial << 13) |
                              (run ? net::MF_RunningStep : 0) |
                              ((floor == Surface::HollowWood || floor == Surface::Beam) ? net::MF_HollowWood : 0));
        }
        if (now - emittedAt > 145u) marker = 0;
        return marker;
    }
private:
    bool ready = false, nativeSeen = false, emitted = false;
    float lastContact = -1.f, x = 0, y = 0, stride = 0;
    uint32_t previous = 0, lastNative = 0, emittedAt = 0, serial = 0;
    uint16_t marker = 0;
};

class Receiver {
public:
    bool Consume(const net::PacketPlayerState& state) {
        const uint16_t flags = state.moveFlags;
        if (!(flags & net::MF_WoodStep) || !Grounded(flags)) return false;
        const uint16_t id = flags & net::MF_StepIdMask;
        const uint32_t age = state.timestampMs - lastTime;
        if (seen && (age < 110u || (id == lastId && age < 900u))) return false;
        seen = true;
        lastTime = state.timestampMs;
        lastId = id;
        return true;
    }
private:
    bool seen = false;
    uint16_t lastId = 0;
    uint32_t lastTime = 0;
};

} // namespace o2coop::steps
