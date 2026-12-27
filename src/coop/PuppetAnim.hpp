#pragma once
#include "../common/FnvHash.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

// Decyzje animacji partnera bez zaleznosci od silnika gry, dzieki czemu maja testy automatyczne.
namespace o2coop::puppet_anim {

// The game reports PHYS_Falling for a few frames on every stair and kerb. Only a real jump
// starts the jump clip, and a plain fall has to last before the partner leaves the walk cycle.
class AirState {
public:
    static constexpr float kFallGrace    = 0.12f;
    static constexpr float kMinLandTime  = 0.20f;
    static constexpr float kJumpVelZ     = 150.0f;
    static constexpr float kDeepFallVelZ = -420.0f;

    struct Result {
        bool  inAir   = false;
        bool  tookOff = false; // jump started in this update
        bool  landed  = false; // was in the air long enough to deserve a landing clip
        float peakFallVelZ = 0.0f;
    };

    Result Update(bool jumping, bool falling, float velZ, float dt) {
        Result r;
        if (!jumping && !falling) {
            r.landed       = m_inAir && m_time >= kMinLandTime;
            r.peakFallVelZ = m_peakFall;
            *this = AirState{};
            return r;
        }
        const bool jump = jumping || velZ > kJumpVelZ;
        m_time += dt;
        m_peakFall = std::min(m_peakFall, velZ);
        r.tookOff  = jump && !m_jumped && !m_inAir;
        m_jumped   = m_jumped || jump;
        m_inAir    = m_inAir || jump || m_time >= kFallGrace || velZ < kDeepFallVelZ;
        r.inAir        = m_inAir;
        r.peakFallVelZ = m_peakFall;
        return r;
    }

private:
    bool  m_inAir    = false;
    bool  m_jumped   = false;
    float m_time     = 0.0f;
    float m_peakFall = 0.0f;
};

// Two channels can blend only two clips. A third clip has to replace the fading one, which is visible
// as a pop while that clip still has weight. The caller waits until MayReplace() and blends faster meanwhile.
struct Crossfade {
    static constexpr float kReplaceAlpha = 0.85f; // the fading clip has 6 % weight left
    static constexpr float kHurry        = 3.0f;

    float alpha    = 1.0f; // progress of the active channel
    float duration = 0.20f;
    bool  waiting  = false;

    bool MayReplace() const { return alpha >= kReplaceAlpha; }
    void Start(float seconds) {
        alpha    = 0.0f;
        duration = std::max(0.05f, seconds);
        waiting  = false;
    }
    void Reverse(float seconds) {
        alpha    = 1.0f - alpha;
        duration = std::max(0.05f, seconds);
        waiting  = false;
    }
    void Step(float dt) {
        alpha   = std::min(1.0f, alpha + dt * (waiting ? kHurry : 1.0f) / duration);
        waiting = false;
    }
    float ActiveWeight() const {
        return alpha >= 0.999f ? 1.0f : alpha * alpha * (3.0f - 2.0f * alpha);
    }
};

// How far the head nods for the partner's camera pitch. Radians, positive looks up.
// The rest of the angle belongs to the eyes and the spine, which stay in the body animation.
inline float HeadPitch(uint16_t pitchURU, bool camRaised, bool crawling) {
    const float camera = static_cast<float>(static_cast<int16_t>(pitchURU)) * (3.14159265f / 32768.0f);
    // The raised camcorder and the crawl pose already fix the head to the arms and to the ground.
    const float share = camRaised ? 0.30f : crawling ? 0.45f : 0.65f;
    return std::clamp(camera * share, -0.45f, 0.45f);
}

inline float Approach(float current, float target, float speed, float dt) {
    const float next = current + (target - current) * (1.0f - std::exp(-speed * dt));
    return std::fabs(target - next) < 0.0005f ? target : next;
}

// OLHero.CurrentLean does not document which sign means left. The pressed key does, so the sender learns
// the direction while the lean grows and always sends negative for left, positive for right.
class LeanInput {
public:
    float Update(float raw, bool left, bool right) {
        if (!std::isfinite(raw)) return 0.0f;
        raw = std::clamp(raw, -1.0f, 1.0f);
        const float size = std::fabs(raw);
        if (left != right && size > 0.08f && size > m_lastSize + 0.0001f && raw * m_lastRaw >= 0.0f) {
            m_sign  = (raw > 0.0f) == right ? 1.0f : -1.0f;
            m_known = true;
        }
        m_lastSize = size;
        m_lastRaw  = raw;
        return m_known ? raw * m_sign : 0.0f;
    }
    bool Known() const { return m_known; }

private:
    float m_sign = 1.0f, m_lastSize = 0.0f, m_lastRaw = 0.0f;
    bool  m_known = false;
};

// -1 left, 0 none, 1 right. Different thresholds stop the pose from flickering at the edge.
inline int LeanSide(int current, int8_t amount) {
    const float lean = static_cast<float>(amount) / 127.0f;
    if (current != 0 && lean * static_cast<float>(current) > 0.25f) return current;
    return lean > 0.45f ? 1 : lean < -0.45f ? -1 : 0;
}

enum class Gait { Normal, Hurt, Hobble };

// The story limp always wins. Low health alone shows only in a walk, because the game lets a hurt player run.
inline Gait ChooseGait(bool limping, bool hobbling, bool injured, bool running) {
    if (hobbling) return Gait::Hobble;
    if (limping)  return Gait::Hurt;
    return injured && !running ? Gait::Hurt : Gait::Normal;
}

// A one-shot must not outlive its clip, otherwise the partner freezes in the last pose.
inline float OneShotTime(float wanted, float clipLength, float rate) {
    if (clipLength <= 0.1f || rate <= 0.05f) return wanted;
    return std::min(wanted, std::max(0.12f, clipLength / rate - 0.04f));
}

// --- Akcje: animacje, ktore gra sama odtwarza na ciele gracza ---

// The engine splits a trailing _N off the name, so both parts identify the clip.
inline uint32_t ActionHash(std::string_view name, int32_t number) {
    const uint32_t h = Fnv1a32(name) ^ (static_cast<uint32_t>(number) * 0x9E3779B1U);
    return h ? h : 1U;
}

inline std::string LowerName(std::string_view name) {
    std::string low(name);
    for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return low;
}

inline bool HasAnyOf(std::string_view text, std::initializer_list<std::string_view> words) {
    return std::any_of(words.begin(), words.end(),
                       [&](std::string_view w) { return text.find(w) != std::string_view::npos; });
}

enum class ActionBody : uint8_t { Skip, Full, Arms };

// low = LowerName(). The arm slots also run idle and additive clips that make no sense as a whole-body pose.
// Raising and lowering the camcorder already has its own clips on the partner.
inline ActionBody ClassifyAction(std::string_view low, bool armSlot) {
    if (low.empty() || low == "none" || low.substr(0, 4) == "add_" ||
        HasAnyOf(low, { "additive", "camcorder_raise", "camcorder_lower", "camcorder_idle" })) return ActionBody::Skip;
    if (!armSlot) return ActionBody::Full;
    return HasAnyOf(low, { "reload", "bandage", "batter", "door", "lock", "pickup", "grab", "window", "push", "knock" })
               ? ActionBody::Arms : ActionBody::Skip;
}

// Inside a hiding place the game poses the body with its own blend nodes, not with a clip in a slot.
enum class HidePlace : uint8_t { None, Locker, WardrobeLeft, WardrobeRight, Bed };

inline const char* HideIdleClip(HidePlace place) {
    switch (place) {
        case HidePlace::Locker:        return "player_locker_inside_idle";
        case HidePlace::WardrobeLeft:  return "player_wardrobe_left_idle";
        case HidePlace::WardrobeRight: return "player_wardrobe_right_idle";
        case HidePlace::Bed:           return "player_bed_idle";
        default:                       return nullptr;
    }
}

// lowered = the camcorder is not at the eye.
inline std::string ReloadClip(HidePlace place, bool crawling, bool crouching, bool lowered) {
    std::string name = place == HidePlace::Bed ? "player_bed_camcorder_reload"
                       : crawling              ? "player_crawl_camcorder_reload"
                       : crouching             ? "player_crouch_camcorder_reload"
                                               : "player_camcorder_reload";
    return lowered ? name + "_inactive" : name;
}

// The clip runs on its own between packets. Only a clear difference (restart, lost packets) moves it.
inline bool NeedsActionSeek(float shown, float wanted, float length, bool loop) {
    return !loop && wanted < length - 0.05f && std::fabs(shown - wanted) > 0.25f;
}

} // namespace o2coop::puppet_anim
