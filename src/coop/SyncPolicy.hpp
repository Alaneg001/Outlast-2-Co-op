#pragma once
#include "Packets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace o2coop::sync_policy {

struct Music {
    uint8_t state;
    float distance;
};

inline bool ValidMusic(Music m) {
    return m.state <= 3 && std::isfinite(m.distance);
}

inline Music ResolveMusic(Music native, Music scripted, bool overrideActive, bool minimum) {
    if (!overrideActive) return native;
    if (!minimum || scripted.state > native.state) return scripted;
    if (scripted.state == native.state) native.distance = std::min(native.distance, scripted.distance);
    return native;
}

inline bool SendMusic(Music current, Music last, float age) {
    return current.state != last.state || age >= 0.8f ||
           (current.state && std::fabs(current.distance - last.distance) >= 50.f);
}

inline bool IsMusicCue(std::string_view name) {
    return name.starts_with("AkEvent ") && name.find("HOME_MENU") == name.npos &&
           (name.starts_with("AkEvent OL2_MU_") || name.find(".MU_") != name.npos ||
            name == "AkEvent OL2_States_Gameplay.StopAll_Music");
}

// Pair one network copy with one native event, in either order. Repetitions
// from the same source (e.g. play, stop, play) must remain audible.
class CueHistory {
public:
    bool ConsumeDuplicate(const std::string& name, bool remote, float now) {
        std::erase_if(recent, [now](const auto& entry) { return entry.second.until <= now; });
        auto it = recent.find(name);
        if (it == recent.end() || it->second.remote == remote) return false;
        recent.erase(it);
        return true;
    }
    void Remember(const std::string& name, bool remote, float now) {
        recent[name] = {now + 1.5f, remote};
    }
    void Clear() { recent.clear(); }
private:
    struct Cue { float until; bool remote; };
    std::unordered_map<std::string, Cue> recent;
};

// The partner's scene started first. Skip ahead only by a gap that a player will not notice as missing story,
// and never go back, because the scene would fire its events again.
inline bool ShouldCatchUpCutscene(float localPos, float partnerPos) {
    const float gap = partnerPos - localPos;
    return std::isfinite(gap) && localPos >= 0.f && gap > 0.2f && gap < 3.f;
}

inline bool CanRedirect(int activity, int chase, bool freshPartner, float distSq, float deltaZ) {
    return chase >= 0 && activity == chase && freshPartner &&
           distSq >= 0.f && distSq <= 1200.f * 1200.f && std::fabs(deltaZ) < 160.f;
}

// Checkpointy w kolejnosci fabuly: czy a jest dalej niz b. Gdy ktoregos nie ma na liscie, nie wiadomo, wiec false.
inline bool IsLaterCheckpoint(const std::vector<std::string>& order, std::string_view a, std::string_view b) {
    const auto ia = std::find(order.begin(), order.end(), a);
    const auto ib = std::find(order.begin(), order.end(), b);
    return ia != order.end() && ib != order.end() && ia > ib;
}

// --- Wczytywanie zapisu we dwoje ---
inline bool ForcesReload(uint8_t mode) { return mode == net::CM_ForceSync || mode == net::CM_SaveLoaded; }
inline bool HostAccepts(uint8_t mode)  { return mode == net::CM_LeaveMenu || mode == net::CM_SaveLoaded; }

// Czy to ladowanie wybral gracz (zapis, rozdzial, nowa gra), a nie smierc, partner albo przejscie fabularne.
// secondsSinceMenu: ile temu na ekranie bylo menu pauzy.
inline bool IsOwnLoad(bool following, bool fromMainMenu, bool dead, double secondsSinceMenu) {
    if (following) return false;
    return fromMainMenu || (!dead && secondsSinceMenu <= 2.0);
}

struct LoadContext {
    bool   isHost            = false;
    bool   ownLoadPending    = false; // sam wlasnie wczytuje zapis i jeszcze tego nie oglosil
    double secondsSinceOwn   = 1e9;   // od ogloszenia wlasnego zapisu
    bool   sameAsFollowed    = false; // ten sam etap co ostatnio wczytany za partnerem
    double secondsSinceFollow = 1e9;
    bool   dead              = false;
};
enum class LoadReply : uint8_t { Ignore, Wait, Follow };

// Obaj wczytali zapis naraz: wygrywa Host, a Klient idzie za nim. Bez tego kazdy sciagalby drugiego w kolko.
// Martwy gracz czeka, bo gra sama zaraz wczyta mu checkpoint i dwa ladowania weszlyby na siebie.
inline LoadReply AnswerSaveLoad(const LoadContext& c) {
    if (c.isHost && (c.ownLoadPending || c.secondsSinceOwn < 10.0)) return LoadReply::Ignore;
    if (c.sameAsFollowed && c.secondsSinceFollow < 8.0) return LoadReply::Ignore;
    return c.dead ? LoadReply::Wait : LoadReply::Follow;
}

// Zwykly postep dla tego samego etapu nie moze wyprzec czekajacego wczytania zapisu.
inline bool ReplacesQueued(uint8_t queuedMode, uint8_t newMode, bool sameCheckpoint) {
    return !(sameCheckpoint && ForcesReload(queuedMode) && !ForcesReload(newMode));
}

// --- Scalanie zrzutu stanu swiata (dolaczenie w trakcie gry, zdarzenia zgubione podczas ladowania) ---
// O zrzut prosi ten, kto wlasnie wczytal poziom, wiec przejmuje stan drugiego gracza. Zniszczenia
// (wywazone drzwi, wybite okna, rozbite barykady) nigdy sie nie cofaja: jesli proszacy jest dalej, odsyla swoj stan.
// Zrzut obejmuje tylko fizyczne przeszkody. Klucze, dzwignie i flagi fabularne maja skutki w skryptach poziomu,
// ktorych nie da sie odtworzyc: ukryty klucz po smierci i wczytaniu gry zablokowalby fabule.
enum class Merge : uint8_t { Skip, Apply, SendBack };

inline Merge MergeProgress(int local, int remote, bool sameDetails) {
    if (remote > local) return Merge::Apply;
    if (remote < local) return Merge::SendBack;
    return sameDetails ? Merge::Skip : Merge::Apply;
}

inline bool NearRatio(float a, float b) { return std::fabs(a - b) <= 0.03f; }
inline bool NearAngle(int32_t a, int32_t b, int tolerance) {
    return std::abs(static_cast<int>(static_cast<int16_t>(static_cast<uint16_t>(a) - static_cast<uint16_t>(b)))) <= tolerance;
}
inline bool NearPos(float ax, float ay, float az, float bx, float by, float bz, float tolerance) {
    return std::fabs(ax - bx) <= tolerance && std::fabs(ay - by) <= tolerance && std::fabs(az - bz) <= tolerance;
}

inline Merge MergeDoor(const net::PacketDoorEvent& local, const net::PacketDoorEvent& remote) {
    constexpr uint16_t kLasting = net::DF_Locked | net::DF_Blocked | net::DF_BrokenForward |
                                  net::DF_KnownLocked | net::DF_WasOpenedByPlayer;
    const bool same = local.doorState == remote.doorState && ((local.flags ^ remote.flags) & kLasting) == 0 &&
                      NearRatio(local.openRatio, remote.openRatio) &&
                      NearRatio(local.targetOpenRatio, remote.targetOpenRatio) &&
                      NearRatio(local.lockedRatio, remote.lockedRatio) &&
                      NearAngle(local.doorMeshYaw, remote.doorMeshYaw, 120);
    return MergeProgress(local.doorBreakState != 0, remote.doorBreakState != 0, same);
}

inline Merge MergeWindow(const net::PacketWindowEvent& local, const net::PacketWindowEvent& remote) {
    constexpr uint8_t kLasting = net::WDF_OpenedByPlayer | net::WDF_OpenedFromInside | net::WDF_Disabled;
    const bool same = local.windowState == remote.windowState && ((local.flags ^ remote.flags) & kLasting) == 0 &&
                      NearRatio(local.openRatio, remote.openRatio) &&
                      NearRatio(local.targetOpenRatio, remote.targetOpenRatio) &&
                      NearPos(local.meshTransX, local.meshTransY, local.meshTransZ,
                              remote.meshTransX, remote.meshTransY, remote.meshTransZ, 1.0f) &&
                      NearAngle(local.meshRotYaw, remote.meshRotYaw, 120) &&
                      NearAngle(local.meshRotPitch, remote.meshRotPitch, 120);
    return MergeProgress((local.flags & net::WDF_Broken) != 0, (remote.flags & net::WDF_Broken) != 0, same);
}

inline Merge MergeHideProp(const net::PacketHidePropEvent& local, const net::PacketHidePropEvent& remote) {
    // Beczke trzyma tylko jeden z graczy, wiec ta flaga zawsze sie rozni i nie jest rozjazdem.
    const bool same = ((local.flags ^ remote.flags) & ~net::HPF_Interacting) == 0 &&
                      NearRatio(local.valA, remote.valA) && NearRatio(local.valB, remote.valB) &&
                      NearAngle(local.rotA, remote.rotA, 120) && NearAngle(local.rotB, remote.rotB, 120) &&
                      NearAngle(local.rotC, remote.rotC, 120) &&
                      NearPos(local.transX, local.transY, local.transZ, remote.transX, remote.transY, remote.transZ, 1.0f);
    return MergeProgress(0, 0, same);
}

inline Merge MergePushable(const net::PacketPushableEvent& local, const net::PacketPushableEvent& remote) {
    const bool same = local.flags == remote.flags && NearAngle(local.yawURU, remote.yawURU, 150) &&
                      NearPos(local.posX, local.posY, local.posZ, remote.posX, remote.posY, remote.posZ, 2.0f) &&
                      NearPos(local.dispX, local.dispY, local.dispZ, remote.dispX, remote.dispY, remote.dispZ, 2.0f);
    return MergeProgress(0, 0, same);
}

inline bool InSnapshot(net::WorldObjectKind kind) {
    return kind == net::WorldObjectKind::Bashable || kind == net::WorldObjectKind::Blocking;
}

inline Merge MergeWorldObject(const net::PacketWorldObjectEvent& local, const net::PacketWorldObjectEvent& remote) {
    const bool same = local.intState == remote.intState && local.extraFlags == remote.extraFlags &&
                      (!remote.hasPropTransform ||
                       (NearPos(local.propPosX, local.propPosY, local.propPosZ,
                                remote.propPosX, remote.propPosY, remote.propPosZ, 1.5f) &&
                        NearAngle(local.propYaw, remote.propYaw, 150) && NearAngle(local.propPitch, remote.propPitch, 150) &&
                        NearAngle(local.propRoll, remote.propRoll, 150)));
    // Only a blocking volume can be switched on and off again.
    if (remote.kind == net::WorldObjectKind::Blocking) return MergeProgress(0, 0, same);
    return MergeProgress(local.intState, remote.intState, same);
}

} // namespace o2coop::sync_policy
