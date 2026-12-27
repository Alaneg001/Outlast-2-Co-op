#pragma once
#include "SyncPolicy.hpp"
#include "Footsteps.hpp"
#include "../ue3/UE3Reflection.hpp"
#include "Config.hpp"
#include "EnemyMotion.hpp"
#include "ObjectLedger.hpp"
#include "Packets.hpp"
#include "PuppetAnim.hpp"
#include "SmartAIDirector.hpp"
#include "UdpTransport.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace o2coop {

enum class CheckpointSyncResult : uint8_t {
    None = 0,
    StartedLoading,
    AlreadySameCheckpointTeleport
};

// Kompletna synchronizacja swiata Outlast 2 (Protokol v4, 100% bez ForceUpdateComponents!):
//  1. Checkpointy i mapy (OLHUD::HideMenu + OLGame::ClearPause + StartNewGameAtCheckpoint + auto-teleport)
//  2. Drzwi OLDoor (OpenRatio/LockedRatio/bLocked/DoorState/BreakDoor + BEZPOSREDNIA rotacja DoorMainMesh,
//     transformacja zamka LockPartA i kolizja BlockingCollision!)
//  3. Okna OLWindow + OLBasementWindow (OpenRatio/WindowState/ScriptBreakWindow + BEZPOSREDNIA transformacja MovingWindowMesh/WindowMesh!)
//  4. Szafy OLWardrobe (lewe/prawe drzwiczki: DesiredAngle + InsideLeft/RightDoorMesh::SetRotation!)
//     + Beczki OLHidingBarrel (CoverMesh::SetRotation + SetTranslation!)
//  5. Obiekty do przepychania OLPushableObject (wozki kopalniane, skrzynie, wrota, przeszkody)
//  6. Barykady OLBashableObject + Blokady OLBlockingObject (widocznosc + kolizja komponentu!)
//  7. Dzwignie/Zawory/Generatory/Bramy OLCSA (+ transformacja AnimatedProp!) + Klucze OLGameplayItemPickup
//  8. Flagi postepu fabularnego OLGameStateList
//  9. Wrogowie AI OLEnemyPawn + OLBot (Host 20 Hz -> Klient 60 FPS interpolacja + natywne animacje ruchu!)
class WorldSync {
public:
    void ResolveSymbols(ue3::Reflection& refl);
    void ResetOnMapChange();
    void CaptureStep(ue3::Reflection& refl, ue3::UObject* hero, net::PacketPlayerState& state);
    void PlayPartnerStep(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                         ue3::UObject* puppet, const net::PacketPlayerState& state);
    uint64_t MapEpoch() const { return m_mapEpoch; }

    // Punkt, na ktory patrzy gracz. false = gra nie udostepnia testu kolizji.
    bool TraceLook(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                   const ue3::FVector& start, const ue3::FVector& dir, float maxDist, ue3::FVector& out) const;

    // Pelny zrzut stanu swiata. busy = gra laduje poziom, wiec nie wolno czytac ani zmieniac aktorow.
    void OnResyncPacket(ue3::Reflection& refl, net::UdpTransport& net, const net::PacketWorldResync& pkt, bool busy);
    // Nowe lacze. Na starcie sesji swiat Hosta jest wzorem, pozniej wzorem jest ten, kto nie wczytywal gry.
    void BeginResyncSession(bool isHost);
    // Swiezo zakonczona synchronizacja, do komunikatu dla gracza (liczba poprawionych obiektow, -1 = brak)
    int  TakeResyncResult() { const int n = m_resyncResult; m_resyncResult = -1; return n; }
    void EndSession(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* playerCtrl);

    void Tick(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
              const CoopConfig& cfg, net::UdpTransport& net,
              ue3::UObject* playerCtrl, ue3::UObject* localHero, float deltaTime, double nowMs,
              const net::PacketPlayerState* remotePlayerState = nullptr);

    void InterpolateEnemiesFrame(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 const CoopConfig& cfg, float deltaTime, double nowMs);

    void ApplyRemoteDoorEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              ue3::UObject* localHero, const net::PacketDoorEvent& ev);
    void ApplyRemoteWindowEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                ue3::UObject* localHero, const net::PacketWindowEvent& ev);
    void ApplyRemoteHidePropEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE, const net::PacketHidePropEvent& ev);
    void ApplyRemotePushableEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE, const net::PacketPushableEvent& ev);
    void ApplyRemoteWorldObjectEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE, const net::PacketWorldObjectEvent& ev);
    void ApplyRemoteAIEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                            bool isHost, ue3::UObject* localHero, const net::PacketAIEvent& ev);
    void NotifyLocalSetCinematicMode(ue3::Reflection& refl, ue3::UObject* playerCtrl,
                                     ue3::UObject* localHero, ue3::UObject* cineAction,
                                     bool entered, const ue3::FVector& preHeroPos);
    bool ApplyRemoteCutsceneSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* playerCtrl, ue3::UObject* localHero,
                                 const net::PacketCutsceneSync& ev, float ageSec = 0.0f);
    bool IsCutscenePullActive() const { return m_activeCutscenePull.active; }
    // false = krotko po wczytaniu poziomu, gdy skrypty dopiero startuja
    bool IsWorldSettled() const { return m_postLoadGrace <= 0.0f; }

    // Izolacja obrazen (gdy Gracz 1 dostaje cios od wroga, Gracz 2 NIE dostaje obrazen i odwrotnie!)
    bool IsApplyingRemoteEnemyDamage() const { return m_applyingRemoteEnemyDmg; }
    bool ShouldBlockEnemyCombatCall(ue3::Reflection& refl, bool isHost, ue3::UObject* callerObj) const;
    bool ShouldBlockHeroTakeDamage(ue3::Reflection& refl, bool isHost,
                                   ue3::UObject* instigatedBy, ue3::UObject* damageCauser) const;

    // Niezawodny teleport aktora (probuje kolizyjny SetLocation, a nastepnie bezpieczny NoClip FarMoveActor)
    bool SafeTeleportActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                           ue3::UObject* actor, const ue3::FVector& dest, bool allowNoClip = true) const;

    void NotifyLocalSubtitleEvent(ue3::Reflection& refl, net::UdpTransport& net,
                                  bool show, const std::string& textUtf8);
    void NotifyLocalObjectiveEvent(ue3::Reflection& refl, net::UdpTransport& net,
                                   const std::string& textUtf8);
    void ApplyRemoteSubtitleSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* playerCtrl, const net::PacketSubtitleSync& ev);
    struct HudLayers { bool menu = false, subtitles = false; };
    // Menu glowne albo menu pauzy, ale nie ekwipunek ani dokumenty
    bool IsGameMenuOpen(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* playerCtrl) const;
    HudLayers QueryHudLayers(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                             ue3::UObject* playerCtrl) const;
    bool IsApplyingRemoteSubtitle() const { return m_applyingRemoteSub; }
    bool ShouldBlockLocalHideSubtitle(ue3::UObject* hud) const;
    void ResetSubtitleSync();

    bool BeforeLocalMusicAkEvent(ue3::Reflection& refl, net::UdpTransport& net, ue3::UObject* akEvent);
    void ApplyRemoteMusicSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              ue3::UObject* playerCtrl, const net::PacketMusicSync& ev);

    void ApplyRemoteKismetSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                               ue3::UObject* playerCtrl, ue3::UObject* localHero,
                               const net::PacketKismetSync& ev);

    void NotifyHostArrowEvent(ue3::Reflection& refl, net::UdpTransport& net,
                              ue3::UObject* enemyActor, ue3::UObject* arrowActor, bool isLaunch);
    void ApplyRemoteArrowSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              const net::PacketArrowSync& ev);

    static std::string ReadFStringUtf8(const ue3::Reflection& refl, const ue3::FString& fs, size_t maxBytes = 383);
    CheckpointSyncResult ApplyRemoteCheckpointSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                                   ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync);
    bool LoadCheckpointLocal(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                             ue3::UObject* playerCtrl, const std::string& targetCp);
    void StopMainMenuMusic(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                           ue3::UObject* playerCtrl, bool fullStop);
    void OnRemoteAISnapshot(const net::PacketAISnapshot& snap, double receivedMs);

    void RequestCheckpointSyncFromHost(ue3::Reflection& refl, net::UdpTransport& net,
                                       ue3::UObject* localHero, uint8_t forceReloadMode);

    // Animacja akcji odtwarzana teraz przez cialo lokalnego gracza. Uzupelnia pola action* pakietu.
    // reloadState: 0 = nie zmienia baterii, 1 = z podniesiona kamera, 2 = z opuszczona
    void ReadHeroAction(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                        int reloadState, puppet_anim::HidePlace hidePlace, double nowMs, net::PacketPlayerState& out);

    // Po wczytaniu zapisu wzorem jest nasz swiat. Nie pytamy partnera o jego drzwi i okna sprzed wczytania.
    void KeepLocalWorld() { m_resyncWanted = false; }

    std::string GetCurrentCheckpointName(ue3::Reflection& refl) const;
    std::string GetPendingCheckpointName(ue3::Reflection& refl) const;
    bool IsTravellingOrLoading(ue3::Reflection& refl, ue3::UObject* playerCtrl) const;
    bool IsPlayerInCinematic(ue3::Reflection& refl, ue3::UObject* playerCtrl) const;
    bool AreCheckpointsSamePersistentLevel(ue3::Reflection& refl, const std::string& cpA, const std::string& cpB) const;
    // Czy cpA jest w fabule dalej niz cpB (kolejnosc z OLCheckpointList). Nieznana kolejnosc = false.
    bool IsCheckpointAhead(ue3::Reflection& refl, const std::string& cpA, const std::string& cpB) const;
    bool IsActorAliveAndSafe(ue3::Reflection& refl, ue3::UObject* actor, size_t minSize = 0x100) const;

private:
    enum class ClassBucket : uint8_t {
        Ignore = 0,
        Door,
        Window,
        BasementWindow,
        Wardrobe,
        Barrel,
        Pushable,
        Bashable,
        Blocking,
        CSA,
        StoryPickup,
        GameStateList,
        Enemy,
        AISpawner,
        SeqEvent,
        SeqInterp,
        SeqCineMode,
        SeqSyncOp
    };

    struct TrackedSeqEvent {
        ue3::UObject* obj           = nullptr;
        uint64_t      hash          = 0;
        int32_t       triggerCount  = 0;
        int32_t       activateCount = 0;
        float         suppressUntil = 0.0f;
    };

    struct TrackedSeqOp {
        ue3::UObject* obj           = nullptr;
        uint64_t      hash          = 0;
        bool          isArrow       = false;
        bool          isArrowGen    = false;
        int32_t       activateCount = 0;
        int32_t       launchedCount = 0;
        bool          running       = false;
        float         suppressUntil = 0.0f;
    };

    struct TrackedMatinee {
        ue3::UObject* obj           = nullptr;
        uint64_t      hash          = 0;
        bool          wasPlaying    = false;
        float         suppressUntil = 0.0f;
    };

    struct TrackedDoor {
        ue3::UObject* actor             = nullptr;
        uint64_t      hash              = 0;
        uint8_t       doorState         = 0;
        uint8_t       doorBreakState    = 0;
        uint16_t      flags             = 0;
        float         openRatio         = 0.0f;
        float         targetOpenRatio   = 0.0f;
        float         lockedRatio       = 0.0f;
        float         targetLockedRatio = 0.0f;
        ue3::FRotator doorMeshRot{};
        ue3::FRotator lockARot{};
        ue3::FVector  lockATrans{};
        ue3::FRotator lockBRot{};
        ue3::FVector  lockBTrans{};
        ue3::FRotator lockCRot{};
        ue3::FVector  lockCTrans{};
        float         suppressUntil     = 0.0f;
        float         lastLogTime       = -10.0f;
    };

    struct TrackedWindow {
        ue3::UObject* actor           = nullptr;
        uint64_t      hash            = 0;
        bool          isBasement      = false;
        uint8_t       windowState     = 0;
        uint8_t       flags           = 0;
        float         openRatio       = 0.0f;
        float         targetOpenRatio = 0.0f;
        ue3::FVector  meshTrans{};
        ue3::FRotator meshRot{};
        float         suppressUntil   = 0.0f;
        float         lastLogTime     = -10.0f;
    };

    struct TrackedHideProp {
        ue3::UObject* actor         = nullptr;
        uint64_t      hash          = 0;
        uint8_t       propType      = 0; // 0=Wardrobe, 1=Barrel
        uint8_t       flags         = 0;
        float         valA          = 0.0f;
        float         valB          = 0.0f;
        int32_t       rotA          = 0;
        int32_t       rotB          = 0;
        int32_t       rotC          = 0;
        ue3::FVector  trans{};
        float         suppressUntil = 0.0f;
    };

    struct TrackedPushable {
        ue3::UObject* actor         = nullptr;
        uint64_t      hash          = 0;
        ue3::FVector  pos{};
        ue3::FVector  disp{};
        uint16_t      yawURU        = 0;
        uint8_t       flags         = 0;
        float         suppressUntil = 0.0f;
    };

    struct TrackedSimpleObj {
        ue3::UObject*        actor         = nullptr;
        uint64_t             hash          = 0;
        net::WorldObjectKind kind          = net::WorldObjectKind::Bashable;
        int32_t              intState      = 0;
        uint8_t              extraFlags    = 0;
        ue3::FVector         propPos{};
        ue3::FRotator        propRot{};
        bool                 hasProp       = false;
        float                suppressUntil = 0.0f;
    };

    struct TrackedEnemy {
        ue3::UObject*   actor             = nullptr;
        uint32_t        hostId            = 0;
        uint64_t        actorHash         = 0;
        uint64_t        spawnerHash       = 0;
        uint32_t        classHash         = 0;
        uint32_t        meshHash          = 0;
        bool            isFriendlyNpc     = false;
        bool            suppressedByCoop  = false;
        bool            originalHidden    = false;
        bool            originalCollide   = false;
        bool            originalBlock     = false;
        ue3::UObject*   silencedBot       = nullptr;
        bool            isMovingSynced    = false;
        bool            wasEverBound      = false;
        float           firstSeenAt       = 0.0f;
        float           blockedFor        = 0.0f; // jak dlugo kolizja nie wpuszcza aktora na pozycje Hosta
        SmartEnemyBrain brain{};
        std::string     lastFullBodyAnim;
        float           lastFullBodyTime   = 0.0f;
        float           lastFullBodySentAt = -10.0f;
        bool            wasPlayingFullBody = false;
    };

    struct RemoteEnemyTarget {
        uint32_t     hostId             = 0;
        uint64_t     spawnerHash        = 0;
        uint64_t     actorHash          = 0;
        uint32_t     classHash          = 0;
        uint32_t     meshHash           = 0;
        ue3::FVector pos{};
        ue3::FVector vel{};
        uint16_t     yawURU             = 0;
        float        targetYaw          = 0.0f;
        float        animSlider         = 0.0f;
        uint8_t      locomotionMode     = 0;
        uint8_t      animStyle          = 0;
        uint8_t      physics            = 0;
        uint8_t      botActivity        = 0;
        uint8_t      flags              = 0;
        uint8_t      specialMove        = 0;
        uint8_t      animState          = 0;
        int8_t       animChildIdx       = 0;
        uint16_t     animSeqTag         = 0;
        float        firstSeenAt        = 0.0f;
        float        receivedAt         = 0.0f;
        float        lastSpawnAttemptAt = -10.0f;
        bool         activeInLastSnap   = false;
        EnemyTrack   track;
    };

    // Animacja wroga czeka tu na swoja chwile: ruch jest pokazywany z opoznieniem, wiec cios tez musi.
    struct PendingEnemyAnim {
        net::PacketAIEvent ev{};
        float              receivedAt = 0.0f;
    };
    enum class AnimResult : uint8_t { Done, NotReady };

    // Plynne przejscie do stanu z sieci zamiast skoku co pakiet (skrzydla drzwi, zasuwy, wieka, wozki)
    struct Tween {
        bool          isActor  = false;
        bool          hasRot   = false;
        bool          hasTrans = false;
        ue3::FRotator r0{}, r1{};
        ue3::FVector  t0{}, t1{};
        float         time     = 0.0f;
        float         duration = 0.09f;
    };

    ClassBucket ClassifyClass(ue3::Reflection& refl, ue3::UObject* cls);
    bool IsActorValidAlive(ue3::Reflection& refl, ue3::UObject* actor,
                           ue3::UObject* expectedClass = nullptr, size_t minSize = 0x200) const;
    bool IsComponentValid(ue3::Reflection& refl, ue3::UObject* comp) const;
    uint64_t ComputeActorGuidHash(ue3::Reflection& refl, ue3::UObject* actor, int guidOff) const;
    uint64_t ComputeEnemySpawnerHash(ue3::Reflection& refl, ue3::UObject* enemy) const;
    uint32_t ComputeEnemyMeshHash(ue3::Reflection& refl, ue3::UObject* enemy) const;
    bool ReadEnemyFullBodyAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* enemy,
                               std::string& outName, ue3::FName& outRaw, float& outTime, float& outRate, bool& outLoop) const;
    bool ReadSlotAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* slot,
                      ue3::FName& outName, float& outTime, float& outRate, bool& outLoop) const;

    // Przeglad obiektow gry. RefreshWorldCaches robi go naraz, StepWorldScan po kawalku na klatke.
    void RefreshWorldCaches(ue3::Reflection& refl);
    bool StepWorldScan(ue3::Reflection& refl, int32_t maxObjects); // true = przeglad skonczony
    void FinishWorldScan(ue3::Reflection& refl);
    void RefreshEnemiesFast(ue3::Reflection& refl);
    TrackedEnemy TrackEnemy(ue3::Reflection& refl, ue3::UObject* enemy) const;
    void NoteCurrentGame(ue3::Reflection& refl, ue3::UObject* playerCtrl) const;
    const std::vector<ue3::UObject*>& LiveGames(ue3::Reflection& refl) const;

    static net::PacketDoorEvent        MakeDoorEvent(uint64_t hash, const TrackedDoor& td);
    static net::PacketWindowEvent      MakeWindowEvent(uint64_t hash, const TrackedWindow& tw);
    static net::PacketHidePropEvent    MakeHidePropEvent(uint64_t hash, const TrackedHideProp& hp);
    static net::PacketPushableEvent    MakePushableEvent(uint64_t hash, const TrackedPushable& tp);
    static net::PacketWorldObjectEvent MakeWorldObjectEvent(uint64_t hash, const TrackedSimpleObj& so);
    bool CanTrace(ue3::Reflection& refl, ue3::ProcessEventFn origPE) const;
    bool TraceClear(ue3::ProcessEventFn origPE, ue3::UObject* actor,
                    ue3::FVector start, ue3::FVector end, ue3::FVector extent) const;
    void RequestResync(float delay);
    void TickResync(ue3::Reflection& refl, net::UdpTransport& net, float deltaTime);
    void TickAudit(ue3::Reflection& refl, net::UdpTransport& net, float deltaTime);
    bool SendTrackedState(net::UdpTransport& net, net::PacketType type, uint64_t hash, net::StateMode mode);
    // Jedyna bramka dla cudzego stanu obiektu. false = nie wolno go zastosowac.
    bool AdmitRemoteState(net::PacketType type, uint64_t hash, const net::StateStamp& stamp,
                          sync_policy::Merge merge, bool partnerHolds);
    template <typename T>
    void SendLocalChange(net::UdpTransport& net, net::PacketType type, T ev) {
        ev.stamp = { m_ledger.Bump(ev.actorHash, m_worldTime), net::StateMode::Live };
        net.QueueReliable(type, &ev, sizeof(ev));
    }
    bool IsHeroNear(ue3::Reflection& refl, ue3::UObject* actor, float radius = 300.0f) const;
    void TweenComponent(ue3::Reflection& refl, ue3::UObject* comp, const ue3::FRotator* rot,
                        const ue3::FVector* trans, float duration = 0.09f);
    void TweenActor(ue3::Reflection& refl, ue3::UObject* actor, const ue3::FVector& pos,
                    const ue3::FRotator& rot, float duration);
    void TickTweens(ue3::Reflection& refl, ue3::ProcessEventFn origPE, float deltaTime);
    static void ApplyEnemyState(RemoteEnemyTarget& rt, const net::AIActorState& e);
    AnimResult ApplyEnemyAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE, const net::PacketAIEvent& ev, float lateSec);
    void FlushEnemyAnims(ue3::Reflection& refl, ue3::ProcessEventFn origPE);
    void AlertBotToClient(ue3::Reflection& refl, ue3::UObject* bot, const ue3::FVector& clientPos) const;
    void PollDoors(ue3::Reflection& refl, net::UdpTransport& net);
    void PollWindows(ue3::Reflection& refl, net::UdpTransport& net);
    void PollHideProps(ue3::Reflection& refl, net::UdpTransport& net);
    void PollPushables(ue3::Reflection& refl, net::UdpTransport& net);
    void PollWorldObjects(ue3::Reflection& refl, net::UdpTransport& net);
    void PollGameStates(ue3::Reflection& refl, net::UdpTransport& net);
    void PollEnemiesHost(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                         net::UdpTransport& net, ue3::UObject* localHero,
                         const net::PacketPlayerState* remotePlayerState);
    bool IsScriptedActivity(int activity) const;
    bool HasClearPath(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor,
                      ue3::FVector start, ue3::FVector end) const;
    bool IsScriptedPawn(ue3::Reflection& refl, ue3::UObject* enemy) const;
    void ReleaseClientBot(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* enemy, TrackedEnemy& te);
    void SilenceClientBot(ue3::Reflection& refl, ue3::UObject* enemy, TrackedEnemy& te);
    bool TryActivateAISpawner(ue3::Reflection& refl, ue3::ProcessEventFn origPE, uint64_t spawnerHash);
    ue3::UObject* FindOrBindClientEnemy(ue3::Reflection& refl, RemoteEnemyTarget& rt);

    bool InvokeSetLocation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                           ue3::UObject* actor, const ue3::FVector& loc, bool fallbackDirectWrite = false) const;
    bool InvokeSetLocationNoClip(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* actor, const ue3::FVector& loc) const;
    // Ustawia aktora dokladnie w punkcie znanym od partnera: bez dopychania od scian, z aktualizacja komponentow
    bool InvokeSetLocationExact(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                ue3::UObject* actor, const ue3::FVector& loc, bool fallbackDirectWrite) const;
    float MeasureEnemyFootStride(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* enemy) const;
    bool  ReadEnemyMeshWorldPos(ue3::Reflection& refl, ue3::UObject* enemy, ue3::FVector& outPos) const;
    void InvokeSetRotation(ue3::ProcessEventFn origPE, ue3::UObject* actor, const ue3::FRotator& rot) const;
    void InvokeSetHidden(ue3::ProcessEventFn origPE, ue3::UObject* actor, bool hidden) const;
    void InvokeSetCollision(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                            ue3::UObject* actor, bool collide, bool block) const;
    void InvokeDisableCollision(ue3::ProcessEventFn origPE, ue3::UObject* actor) const;
    void InvokeCompSetRotation(ue3::ProcessEventFn origPE, ue3::UObject* comp, const ue3::FRotator& rot) const;
    void InvokeCompSetTranslation(ue3::ProcessEventFn origPE, ue3::UObject* comp, const ue3::FVector& trans) const;
    void InvokeCompSetHidden(ue3::ProcessEventFn origPE, ue3::UObject* comp, bool hidden) const;
    void InvokeCompSetActorCollision(ue3::ProcessEventFn origPE, ue3::UObject* comp, bool collide, bool block) const;

    void TickCutsceneSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                          net::UdpTransport& net, ue3::UObject* playerCtrl,
                          ue3::UObject* localHero, float deltaTime);
    void TickSubtitleSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                          net::UdpTransport& net, ue3::UObject* playerCtrl, float deltaTime);
    bool ReadNativeMusic(ue3::Reflection& refl, ue3::UObject* pc, net::PacketMusicSync& pkt) const;
    void ReleaseMusic(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* pc);
    void TickMusicSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                       net::UdpTransport& net, ue3::UObject* playerCtrl, float deltaTime);
    void PollKismetSync(ue3::Reflection& refl, net::UdpTransport& net, ue3::UObject* playerCtrl);
    bool HasSequenceLink(ue3::Reflection& refl, ue3::UObject* obj, int offset, int index) const;
    bool ShouldTrackKismetEvent(ue3::Reflection& refl, ue3::UObject* evObj) const;
    void InvokeSetMusicStateAndRTPC(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                    ue3::UObject* playerCtrl, uint8_t musicState, float aiDist,
                                    bool forceStateCall);
    ue3::UObject* GetLocalOLHud(ue3::Reflection& refl, ue3::UObject* playerCtrl) const;
    bool HasSubtitleQueue(ue3::Reflection& refl, ue3::UObject* hud) const;
    void ClearRemoteSubtitle();
    bool InvokeHudShowingSubtitle(ue3::ProcessEventFn origPE, ue3::UObject* hud) const;
    bool InvokeHudShowSubtitle(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hud, const std::string& textUtf8);
    void InvokeHudHideSubtitle(ue3::ProcessEventFn origPE, ue3::UObject* hud);
    void InvokeHudShowObjective(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hud, const std::string& textUtf8);
    ue3::UObject* FindRootSequenceEvent(ue3::Reflection& refl, ue3::UObject* startOp, int32_t* outLinkIdx = nullptr) const;
    ue3::UObject* FindRecentlyStartedMatinee(ue3::Reflection& refl, ue3::UObject* preferredParentSeq,
                                             float& outPos, bool& outHasDirectorCuts) const;
    bool IsMatineeStoryCutscene(ue3::Reflection& refl, ue3::UObject* mat) const;
    bool IsHeroInCinematicLoco(ue3::Reflection& refl, ue3::UObject* localHero) const;
    bool IsHeroInDeathOrHideLoco(ue3::Reflection& refl, ue3::UObject* localHero) const;
    bool IsCutsceneSuppressed(uint64_t actionHash, uint64_t rootEvHash, uint64_t matineeHash) const;
    void SuppressCutscene(uint64_t actionHash, uint64_t rootEvHash, uint64_t matineeHash, float durationSec);
    void InvokeBotMoveToPoint(ue3::ProcessEventFn origPE, ue3::UObject* bot,
                              const ue3::FVector& dest, float desiredOffset) const;
    void InvokeMatineeDirectorSync(ue3::ProcessEventFn origPE, ue3::UObject* mat,
                                   ue3::UObject* playerCtrl, float pos) const;
    // Dogania scene partnera. Nigdy nie cofa, bo zdarzenia fabularne odpalilyby sie drugi raz.
    void AlignMatinee(ue3::ProcessEventFn origPE, ue3::UObject* mat, float partnerPos) const;
    void BeginCutsceneAlign(const net::PacketCutsceneSync& ev, float ageSec);
    void TickCutsceneAlign(ue3::Reflection& refl, ue3::ProcessEventFn origPE, float halfRttSec, float deltaTime);
    // Licznik uruchomien zdarzenia Kismet, -1 = nieznane zdarzenie
    int32_t ReadEventFires(ue3::Reflection& refl, uint64_t eventHash) const;

    struct PendingCutsceneSend {
        bool          active           = false;
        float         delay            = 0.0f;
        ue3::UObject* cineAction       = nullptr;
        ue3::UObject* rootEvent        = nullptr;
        ue3::UObject* matinee          = nullptr;
        uint64_t      cineActionHash   = 0;
        uint64_t      rootEventHash    = 0;
        uint64_t      matineeHash      = 0;
        int8_t        rootOutputIdx    = 0;
        uint8_t       triggerKind      = 0;
        bool          hasDirectorCuts  = false;
        ue3::FVector  triggerPos{};
    };

    struct ActiveCutscenePull {
        bool                   active = false;
        uint8_t                stage  = 0; // 1=po teleporcie, 2=po CheckActivate, 3=po ForceActivateOutput, 4=koniec
        float                  timer  = 0.0f;
        float                  age    = 0.0f; // sekundy od wyslania pakietu
        int32_t                fires  = -1;   // licznik rootEvent sprzed teleportu
        net::PacketCutsceneSync ev{};
    };

    struct CutsceneAlign {
        uint64_t matineeHash = 0;
        float    partnerPos  = 0.0f;
        float    timeLeft    = 0.0f;
    };

    // Klasy UE3 / OLGame
    ue3::UObject* m_clsOLGame          = nullptr;
    ue3::UObject* m_clsOLCheckpoint    = nullptr;
    ue3::UObject* m_clsOLDoor          = nullptr;
    ue3::UObject* m_clsOLWindow        = nullptr;
    ue3::UObject* m_clsOLBasementWin   = nullptr;
    ue3::UObject* m_clsOLWardrobe      = nullptr;
    ue3::UObject* m_clsOLHidingBarrel  = nullptr;
    ue3::UObject* m_clsOLPushable      = nullptr;
    ue3::UObject* m_clsOLBashable      = nullptr;
    ue3::UObject* m_clsOLBlocking      = nullptr;
    ue3::UObject* m_clsOLCSA           = nullptr;
    ue3::UObject* m_clsOLStoryPickup   = nullptr;
    ue3::UObject* m_clsOLGameStateList = nullptr;
    ue3::UObject* m_clsOLEnemyPawn     = nullptr;
    ue3::UObject* m_clsOLSeqActAISpawn = nullptr;
    ue3::UObject* m_clsOLPawnLynn      = nullptr;
    ue3::UObject* m_clsOLPawnJessica   = nullptr;
    ue3::UObject* m_clsSeqEvent        = nullptr;
    ue3::UObject* m_clsSeqInterp       = nullptr;
    ue3::UObject* m_clsSeqCineMode     = nullptr;
    ue3::UObject* m_clsOLHUD           = nullptr;
    ue3::UObject* m_clsOLSeqActArrow    = nullptr;
    ue3::UObject* m_clsOLSeqActArrowGen = nullptr;
    ue3::UObject* m_clsOLSeqEvDoor      = nullptr;
    ue3::UObject* m_clsOLSeqEvWindow    = nullptr;
    ue3::UObject* m_clsOLSeqEvBashable  = nullptr;
    ue3::UObject* m_clsOLSeqEvCSA       = nullptr;
    ue3::UObject* m_clsOLSeqEvPickup    = nullptr;
    ue3::UObject* m_clsOLSeqEvPushable  = nullptr;
    ue3::UObject* m_clsOLSeqEvPushTrig  = nullptr;
    ue3::UObject* m_clsOLSeqEvWardrobe  = nullptr;
    ue3::UObject* m_clsOLSeqEvBarrel    = nullptr;
    ue3::UObject* m_clsOLNickAndLaird   = nullptr;
    ue3::UObject* m_clsOLArrow          = nullptr;

    // Funkcje UE3 / OLGame
    ue3::UObject* m_fnStartAtCP         = nullptr;
    // Funkcja OLHUD bez argumentow, ktora zwraca bool
    struct HudQuery {
        ue3::UObject* fn        = nullptr;
        int           resultOff = -1;
        int           parmsSize = 0;
        uint32_t      mask      = 0;
    };
    static HudQuery ResolveHudQuery(ue3::Reflection& refl, const char* path);
    static bool     AskHud(ue3::ProcessEventFn origPE, ue3::UObject* hud, const HudQuery& query);
    HudQuery m_isMenuOpen, m_isMainMenu, m_isPauseMenu;
    ue3::UObject* m_fnHudHideMenu       = nullptr;
    ue3::UObject* m_fnHudShowSubtitle   = nullptr;
    ue3::UObject* m_fnHudHideSubtitle   = nullptr;
    ue3::UObject* m_fnHudShowingSub     = nullptr;
    ue3::UObject* m_fnHudShowObjective  = nullptr;
    ue3::UObject* m_fnClearPause        = nullptr;
    ue3::UObject* m_fnPostAkEvent       = nullptr;
    ue3::UObject* m_fnStopAllSounds     = nullptr;
    ue3::UObject* m_fnSetState          = nullptr;
    ue3::UObject* m_fnSetRTPCValue      = nullptr;
    ue3::UObject* m_fnSeqForceActOutput = nullptr;
    ue3::UObject* m_fnNickSpawnArrow    = nullptr;
    ue3::UObject* m_fnNickSpawnAnimArrow = nullptr;
    ue3::UObject* m_fnNickArrowLaunch   = nullptr;
    ue3::UObject* m_fnSetLocation       = nullptr;
    ue3::UObject* m_fnSetRotation       = nullptr;
    ue3::UObject* m_fnSetHidden         = nullptr;
    ue3::UObject* m_fnSetCollision      = nullptr;
    ue3::UObject* m_fnCompSetHidden     = nullptr;
    ue3::UObject* m_fnCompSetRotation   = nullptr;
    ue3::UObject* m_fnCompSetTrans      = nullptr;
    ue3::UObject* m_fnCompSetActorCol   = nullptr;
    ue3::UObject* m_fnDoorBreak         = nullptr;
    ue3::UObject* m_fnDoorOnStateChg    = nullptr;
    ue3::UObject* m_fnWinScriptBreak    = nullptr;
    ue3::UObject* m_fnBlockDisable      = nullptr;
    ue3::UObject* m_fnBlockEnable       = nullptr;
    ue3::UObject* m_fnCsaSetEnabled     = nullptr;
    ue3::UObject* m_fnBotMoveToPoint    = nullptr;
    ue3::UObject* m_fnEnemyPlayFullBody = nullptr;
    ue3::UObject* m_fnEnemyStartMoving  = nullptr;
    ue3::UObject* m_fnEnemyStopMoving   = nullptr;
    ue3::UObject* m_fnEnemyStartAttack  = nullptr;
    ue3::UObject* m_fnEnemyShowWeapon   = nullptr;
    ue3::UObject* m_fnEnemyHideWeapon   = nullptr;
    ue3::UObject* m_clsAnimSlot         = nullptr;
    ue3::UObject* m_clsAnimSequence     = nullptr;
    ue3::UObject* m_fnSlotGetPlayedAnim = nullptr;
    ue3::UObject* m_fnSlotGetCustomSeq  = nullptr;
    ue3::UObject* m_fnSlotStopCustomAnim = nullptr;
    ue3::UObject* m_fnSeqForceActInput  = nullptr;
    ue3::UObject* m_fnSeqEvCheckAct     = nullptr;
    ue3::UObject* m_fnInterpAddDirector = nullptr;
    ue3::UObject* m_fnInterpSetPos      = nullptr;
    ue3::UObject* m_fnHeroTakeDamage    = nullptr;
    ue3::UObject* m_fnHeroResetTeleport = nullptr;
    ue3::UObject* m_fnActorSetPhysics   = nullptr;
    ue3::UObject* m_fnGetBoneLocation   = nullptr;

    // Offsety Actor / Pawn / PrimitiveComponent / StaticMeshComponent
    int           m_actorLocOff            = -1;
    int           m_actorRotOff            = -1;
    int           m_actorVelOff            = -1;
    int           m_actorAccelOff          = -1;
    int           m_actorPhysicsOff        = -1;
    int           m_actorWorldInfoOff      = -1;
    int           m_worldGameOff           = -1;
    int           m_worldPawnListOff       = -1;
    int           m_pawnNextOff            = -1;
    int           m_worldTimeSecOff        = -1;
    ue3::UObject* m_propActorHidden        = nullptr;
    ue3::UObject* m_propActorDeleteMe      = nullptr;
    ue3::UObject* m_propActorPendingDelete = nullptr;
    ue3::UObject* m_propActorCollideWorld  = nullptr;
    ue3::UObject* m_propActorCollideActors = nullptr;
    ue3::UObject* m_propActorBlockActors   = nullptr;
    int           m_pawnHealthOff          = -1;
    int           m_pawnMeshOff            = -1;
    int           m_pawnDesiredRotOff      = -1;
    int           m_skelMeshAssetOff       = -1;
    int           m_primCompLtwOff         = -1;
    int           m_olPawnRealVelOff       = -1;
    int           m_olPawnPrevLocOff       = -1;
    int           m_olPawnLocoModeOff      = -1;
    int           m_olPawnSpecialMoveOff   = -1;
    int           m_olPawnFullBodySlotOff  = -1;
    int           m_olPawnMoveAnimsOff     = -1; // PlayingSpecialMoveAnims
    ue3::UObject* m_propPlayingMoveAnim    = nullptr;
    int           m_heroArmSlotOff[3]      = { -1, -1, -1 };
    int           m_heroBandageAnimOff     = -1; // AnimNameUseBandage
    int           m_smUseBandage           = -1;
    uint64_t      m_loggedMoves[4]{};            // ruchy specjalne bez znanej animacji, bit na numer
    uint32_t      m_timedActionHash        = 0;    // akcja bez wlasnego czasu z gry
    double        m_timedActionStartMs     = 0.0;
    uint32_t      m_loggedActions[24]{};
    int           m_loggedActionCount      = 0;
    int           m_olPawnLeftFootOff      = -1;
    int           m_olPawnRightFootOff     = -1;
    int           m_compRotOff             = -1;
    int           m_compTransOff           = -1;
    int           m_staticMeshOff          = -1;

    // OLGame / OLCheckpoint / OLPlayerController
    int           m_gameCurCpOff           = -1;
    int           m_gamePendCpOff          = -1;
    int           m_cpNameOff              = -1;
    int           m_cpPersistLevelOff      = -1;
    int           m_pcMyHudOff             = -1;
    int           m_pcSndStopMusicOff      = -1;
    int           m_pcSndResetMixOff       = -1;
    int           m_postAkEvOff            = -1;
    int           m_postAkParmsSize        = 0;
    int           m_clearPausePcOff        = -1;
    int           m_clearPauseParmsSize    = 0;
    ue3::UObject* m_propPcFlushing         = nullptr;
    ue3::UObject* m_propPcBlockedLoad      = nullptr;
    ue3::UObject* m_propPcLoadingOverlay   = nullptr;
    ue3::UObject* m_propPcKismetLoad       = nullptr;
    ue3::UObject* m_propPcTravelling       = nullptr;
    ue3::UObject* m_propPcCinematic        = nullptr;

    // OLDoor
    int           m_doorMainMeshOff     = -1;
    int           m_doorLockPartAOff    = -1;
    int           m_doorLockPartBOff    = -1;
    int           m_doorLockPartCOff    = -1;
    int           m_doorBlockColOff     = -1;
    int           m_doorStateOff        = -1;
    int           m_doorBreakStateOff   = -1;
    int           m_doorOpenRatioOff    = -1;
    int           m_doorTargetOpenOff   = -1;
    int           m_doorLockedRatioOff  = -1;
    int           m_doorTargetLockedOff = -1;
    int           m_doorUserOff         = -1;
    int           m_doorGuidOff         = -1;
    ue3::UObject* m_propDoorLocked      = nullptr;
    ue3::UObject* m_propDoorBlocked     = nullptr;
    ue3::UObject* m_propDoorBrokenFwd   = nullptr;
    ue3::UObject* m_propDoorAnimLock    = nullptr;
    ue3::UObject* m_propDoorKnownLocked = nullptr;
    ue3::UObject* m_propDoorOpenedByPly = nullptr;

    // OLWindow & OLBasementWindow
    int           m_winStateOff         = -1;
    int           m_winOpenRatioOff     = -1;
    int           m_winTargetOpenOff    = -1;
    int           m_winMovingMeshOff    = -1;
    int           m_winBrokenMeshOff    = -1;
    int           m_winUserOff          = -1;
    int           m_winGuidOff          = -1;
    ue3::UObject* m_propWinDisabled     = nullptr;
    ue3::UObject* m_propWinOpenedPlayer = nullptr;
    ue3::UObject* m_propWinOpenedInside = nullptr;
    int           m_bwinMeshOff         = -1;
    ue3::UObject* m_propBwinDisabled    = nullptr;
    ue3::UObject* m_propBwinInteracting = nullptr;

    // OLWardrobe & OLHidingBarrel
    int           m_wardLeftAngleOff    = -1;
    int           m_wardRightAngleOff   = -1;
    int           m_wardLeftMeshOff     = -1;
    int           m_wardRightMeshOff    = -1;
    ue3::UObject* m_propWardLeftEn      = nullptr;
    ue3::UObject* m_propWardRightEn     = nullptr;
    int           m_barrelCoverMeshOff  = -1;
    ue3::UObject* m_propBarrelHasCover  = nullptr;
    ue3::UObject* m_propBarrelEnabled   = nullptr;
    ue3::UObject* m_propBarrelInteract  = nullptr;

    // OLPushableObject
    int           m_pushLastPosOff      = -1;
    int           m_pushLastDispOff     = -1;
    int           m_pushCurDispOff      = -1;
    int           m_pushGuidOff         = -1;
    ue3::UObject* m_propPushEnabled     = nullptr;
    ue3::UObject* m_propPushPhysActive  = nullptr;

    // OLBashableObject & OLBlockingObject
    int           m_bashMeshOff         = -1;
    ue3::UObject* m_propBashEnabled     = nullptr;
    ue3::UObject* m_propBashBreaking    = nullptr;
    ue3::UObject* m_propBashBroken      = nullptr;
    ue3::UObject* m_propBashBrokenFwd   = nullptr;
    int           m_blockMeshOff        = -1;
    ue3::UObject* m_propBlockEnabled    = nullptr;

    // OLCSA & OLGameplayItemPickup
    int           m_csaTrigCountOff     = -1;
    int           m_csaAnimPropOff      = -1;
    ue3::UObject* m_propMarkerEnabled   = nullptr;
    int           m_pickupMeshOff       = -1;
    ue3::UObject* m_propPickupUsed      = nullptr;
    ue3::UObject* m_propPickupDisabled  = nullptr;

    // OLGameStateList
    int m_gsListArrayOff                = -1;

    // OLEnemyPawn / OLBot / OLSeqAct_AISpawn / AnimNodeSlot / OLHero
    int           m_enemyBotOff          = -1;
    int           m_enemyLocoModeOff     = -1;
    int           m_enemyRotModeOff      = -1;
    int           m_enemyAnimStyleOff    = -1;
    int           m_enemyTargetVelOff    = -1;
    int           m_enemyTargetYawOff    = -1;
    int           m_enemyBaseVelOff      = -1;
    int           m_enemyBaseTgtVelOff   = -1;
    int           m_enemyInstTgtSpdOff   = -1;
    int           m_enemyGndSpdTgtOff    = -1;
    int           m_enemyWeaponOff       = -1;
    int           m_enemyFlashlightOff   = -1;
    int           m_enemyAtkDamageOff    = -1;
    int           m_enemyAnimNodesOff    = -1;
    ue3::UObject* m_propEnemyAnticipate  = nullptr;
    int           m_botEnemyPawnOff      = -1;
    int           m_botSightCompOff      = -1;
    int           m_botNavHandleOff      = -1;
    int           m_botSpawnerActOff     = -1;
    int           m_botActivityOff       = -1;
    ue3::UObject* m_propBotBrainDead     = nullptr;
    ue3::UObject* m_propBotOpeningDoor   = nullptr;
    ue3::UObject* m_propBotBreachingDoor = nullptr;
    ue3::UObject* m_propSightCanSee      = nullptr;
    ue3::UObject* m_propPawnColDisabled  = nullptr;
    ue3::UObject* m_clsOLBot             = nullptr;
    int           m_botMoveDestOff       = -1;
    int           m_botMoveFocusOff      = -1;
    int           m_botMoveOffsetOff     = -1;
    int           m_botMoveParmsSize     = 0;
    int           m_interpDirPcOff       = -1;
    int           m_interpDirParmsSize   = 0;
    int           m_interpSetPosValOff   = -1;
    ue3::UObject* m_propInterpSetJump    = nullptr;
    int           m_interpSetPosSize     = 0;
    int           m_interpCamCutsOff     = -1;
    ue3::UObject* m_propInterpLooping    = nullptr;
    int           m_setPhysParamOff      = -1;
    int           m_setPhysParmsSize     = 0;
    bool          m_applyingRemoteEnemyDmg = false;

    // Rozwiazane dynamicznie wartosci enumow UE3 (UEnum::Names)
    int           m_lmWalk               = -1;
    int           m_lmCinematic          = -1;
    int           m_lmDeathGrip          = -1;
    int           m_lmHiddenWardrobe     = -1;
    int           m_lmHiddenBarrel       = -1;
    int           m_lmHiddenUnderwater   = -1;
    int           m_lmBed                = -1;
    int           m_lmLocker             = -1;
    int           m_aiaChase             = -1;
    int           m_aiaScripted          = -1;
    int           m_aiaMatinee           = -1;
    int           m_aiaPaired            = -1;
    int           m_aiaAmbush            = -1;
    int           m_aiaInvestigate       = -1;
    int           m_aiaPatrol            = -1;
    int           m_aiaIdle              = -1;
    int           m_botScriptDisturbOff  = -1;
    int           m_disturbNormal        = -1;
    int           m_disturbGoThere       = -1;
    ue3::UObject* m_fnFastTrace          = nullptr;
    int           m_traceStart = -1, m_traceEnd = -1, m_traceExtent = -1;
    int           m_traceResult = -1, m_traceSize = 0;
    uint32_t      m_traceMask = 0;
    int           m_afSpawnCountOff      = -1;
    int           m_afSpawnedCountOff    = -1;
    ue3::UObject* m_propAfEnabled        = nullptr;
    ue3::UObject* m_propAfCheckCol       = nullptr;
    ue3::UObject* m_propSlotPlayingCust  = nullptr;
    int           m_seqAnimNameOff       = -1;
    int           m_seqCurTimeOff        = -1;
    int           m_seqRateOff           = -1;
    ue3::UObject* m_propSeqLooping       = nullptr;
    ue3::UObject* m_propSeqPlaying       = nullptr;
    int           m_locoAnimSliderOff    = -1;
    int           m_locoAnimActiveIdxOff = -1;
    int           m_locoAnimStateOff     = -1;
    ue3::UObject* m_propSetColCol        = nullptr;
    ue3::UObject* m_propSetColBlk        = nullptr;
    ue3::UObject* m_propSetColIgn        = nullptr;
    ue3::UObject* m_propPlayFBA_Loop     = nullptr;

    // Rozmiary i offsety parametrow UFunction
    int m_startCpStrOff      = -1;
    int m_startCpSaveOff     = -1;
    int m_startCpParmsSize   = 0;
    int m_setLocVecOff       = -1;
    int m_setLocRetOff       = -1;
    int m_setLocParmsSize    = 0;
    int m_setRotRotOff       = -1;
    int m_setRotParmsSize    = 0;
    int m_setHidBoolOff      = -1;
    int m_setHidParmsSize    = 0;
    int m_setColParmsSize    = 0;
    int m_compRotParamOff    = -1;
    int m_compRotParmsSize   = 0;
    int m_compTransParamOff  = -1;
    int m_compTransParmsSize = 0;
    int m_compHidBoolOff     = -1;
    int m_compHidParmsSize   = 0;
    int m_compColColOff      = -1;
    int m_compColBlkOff      = -1;
    int m_compColParmsSize   = 0;
    int m_doorBrkBreakerOff  = -1;
    int m_doorBrkRevOff      = -1;
    int m_doorBrkParmsSize   = 0;
    int m_winBrkTrigOff      = -1;
    int m_winBrkParmsSize    = 0;
    int m_csaEnParamOff      = -1;
    int m_csaEnParmsSize     = 0;
    int m_playFBANameOff     = -1;
    int m_playFBARateOff     = -1;
    int m_playFBABlendInOff  = -1;
    int m_playFBABlendOutOff = -1;
    int m_playFBAStartOff    = -1;
    int m_playFBAEndOff      = -1;
    int m_playFBAParmsSize   = 0;
    int m_slotGetAnimRetOff  = -1;
    int m_slotGetAnimSize    = 0;
    int m_slotGetSeqRetOff   = -1;
    int m_slotGetSeqSize     = 0;
    int m_slotStopBlendOff   = -1;
    int m_slotStopSize       = 0;
    int m_seqForceIdxOff     = -1;
    int m_seqForceParmsSize  = 0;
    int m_heroDmgAmtOff      = -1;
    int m_heroDmgHitLocOff   = -1;
    int m_heroDmgMomOff      = -1;
    int m_heroDmgCauserOff   = -1;
    int m_heroDmgParmsSize   = 0;
    int m_getBoneNameOff     = -1;
    int m_getBoneSpaceOff    = -1;
    int m_getBoneRetOff      = -1;
    int m_getBoneParmsSize   = 0;

    // Cutscenki / Matinee / Kismet SequenceOp / SequenceEvent
    int           m_seqObjParentOff      = -1;
    int           m_seqOpActivatorOff    = -1;
    int           m_seqEvOriginatorOff   = -1;
    int           m_seqEvTrigCountOff    = -1;
    int           m_seqEvMaxTrigOff      = -1;
    ue3::UObject* m_propSeqEvEnabled     = nullptr;
    int           m_interpPosOff         = -1;
    ue3::UObject* m_propInterpPlaying    = nullptr;
    int           m_evCheckOrigOff       = -1;
    int           m_evCheckInstOff       = -1;
    int           m_evCheckParmsSize     = 0;
    ue3::UObject* m_propEvCheckTest      = nullptr;
    ue3::UObject* m_propEvCheckPushTop   = nullptr;
    ue3::UObject* m_propEvCheckRet       = nullptr;

    // Napisy dialogowe i cele fabularne (OLHUD)
    int           m_hudSubQueueOff       = -1;
    int           m_hudCurSubOff         = -1;
    int           m_hudSubStrOff         = -1;
    int           m_hudSubScreenOff      = -1;
    int           m_hudObjScreenOff      = -1;
    int           m_hudCurObjOff         = -1;
    ue3::UObject* m_propHudShowSubs      = nullptr;
    int           m_showSubStrOff        = -1;
    int           m_showSubParmsSize     = 0;
    int           m_showingSubRetOff     = -1;
    int           m_showingSubParmsSize  = 0;
    int           m_showObjStrOff        = -1;
    int           m_showObjParmsSize     = 0;

    // Timery i cache runtime
    uint64_t m_mapEpoch            = 0;
    float    m_worldTime           = 0.0f;
    float    m_rescanTimer         = 0.0f;
    float    m_enemyScanTimer      = 0.0f;
    float    m_fastPollTimer       = 0.0f;
    float    m_slowPollTimer       = 0.0f;
    float    m_aiSendTimer         = 0.0f;
    float    m_aiEmptyHeartbeat    = 0.0f;
    float    m_aiDiagLogTimer      = 0.0f;
    float    m_lastRemoteSnapAt    = -100.0f;
    float    m_lastEnemyPollAt     = 0.0f;
    float    m_lastClientDamageAt  = -10.0f;
    float    m_cpPollTimer         = 0.0f;
    float    m_postLoadGrace       = 0.0f;

    struct ResyncItem {
        net::PacketType type = net::PacketType::None;
        uint64_t        hash = 0;
    };
    // Nadawanie: stany sa odczytywane dopiero przy wysylce, wiec nigdy nie nadpisza nowszego zdarzenia.
    struct ResyncSend {
        bool                     active    = false;
        bool                     aborted   = false;
        uint16_t                 id        = 0;
        uint16_t                 sent      = 0;
        size_t                   next      = 0;
        std::vector<ResyncItem>  items;
    };
    struct ResyncReceive {
        bool                         active  = false; // miedzy Begin a End
        bool                         valid   = false; // zrzut dotyczy biezacego etapu
        int                          applied = 0;
    };
    ResyncSend              m_resyncTx;
    ResyncReceive           m_resyncRx;
    std::vector<ResyncItem> m_resyncSendBack;
    std::vector<ResyncItem> CollectSnapshotItems() const;

    ObjectLedger            m_ledger;
    std::unordered_map<ue3::UObject*, Tween> m_tweens;
    std::vector<ResyncItem> m_auditItems;
    size_t                  m_auditNext        = 0;
    float                   m_auditTimer       = 0.0f;
    bool                    m_auditValid       = false; // Klient: ostatnia porcja kontroli dotyczy naszego etapu
    bool                    m_isHost           = false;
    ue3::UObject*           m_tickHero         = nullptr; // wazny tylko w trakcie Tick
    ue3::FVector            m_heroPos{};
    bool                    m_hasHeroPos       = false;

    SnapshotClock                 m_enemyClock;
    std::vector<PendingEnemyAnim> m_pendingEnemyAnims;
    bool                    m_resyncWanted     = true;
    float                   m_resyncTimer      = 0.5f;
    float                   m_resyncDripTimer  = 0.0f;
    float                   m_resyncLastDone   = -100.0f;
    float                   m_kismetMuteUntil  = -100.0f;
    uint16_t                m_resyncRequestId  = 0;
    int                     m_resyncResult     = -1;
    uint64_t                m_scannedEpoch     = ~uint64_t(0);
    float    m_lastOnDemandScan    = -10.0f;
    float    m_cpSettleTimer       = 0.0f;
    bool     m_loggedFirstEnemy    = false;
    uint32_t m_nextHostEnemyId     = 1;

    std::string m_lastBroadcastCp;
    int         m_emptyCpPolls = 0;
    std::string m_pendingBroadcastCp;
    void TryOnDemandRescan(ue3::Reflection& refl);
    std::unordered_map<ue3::UObject*, ClassBucket>     m_classBucketCache;
    // Aktualny OLGame. Bez tego kazde pytanie o checkpoint (kilka na klatke) przegladalo wszystkie obiekty gry.
    mutable std::vector<ue3::UObject*> m_games;
    mutable bool                       m_gameFromWorld = false; // z WorldInfo.Game, wiec nie trzeba szukac
    mutable uint64_t                   m_gamesScanMs   = 0;
    mutable ue3::UObject*              m_worldInfo     = nullptr;

    struct WorldScan {
        bool    active = false;
        int32_t index  = 0;
        std::unordered_map<uint64_t, TrackedDoor>       doors;
        std::unordered_map<uint64_t, TrackedWindow>     windows;
        std::unordered_map<uint64_t, TrackedHideProp>   hide;
        std::unordered_map<uint64_t, TrackedPushable>   push;
        std::unordered_map<uint64_t, TrackedSimpleObj>  simple;
        std::unordered_map<ue3::UObject*, TrackedEnemy> enemies;
        std::unordered_map<uint64_t, ue3::UObject*>     spawners;
        std::unordered_map<uint64_t, ue3::UObject*>     seqEvents;
        std::unordered_map<uint64_t, ue3::UObject*>     matinees;
        std::unordered_map<uint64_t, ue3::UObject*>     cineActions;
        std::unordered_map<uint64_t, TrackedSeqEvent>   trackedSeqEvs;
        std::unordered_map<uint64_t, TrackedSeqOp>      trackedSeqOps;
        std::unordered_map<uint64_t, TrackedMatinee>    trackedMatinees;
        std::vector<ue3::UObject*>                      gsLists;
    };
    WorldScan m_scan;

    std::unordered_map<uint64_t, TrackedDoor>          m_doors;
    std::unordered_map<uint64_t, TrackedWindow>        m_windows;
    std::unordered_map<uint64_t, TrackedHideProp>      m_hideProps;
    std::unordered_map<uint64_t, TrackedPushable>      m_pushables;
    std::unordered_map<uint64_t, TrackedSimpleObj>     m_worldObjects;
    std::vector<ue3::UObject*>                         m_gameStateLists;
    std::unordered_map<uint64_t, bool>                 m_knownGameStates;
    std::unordered_map<uint64_t, float>                m_gameStateSuppress;
    std::unordered_map<ue3::UObject*, TrackedEnemy>    m_enemies;
    std::unordered_map<uint32_t, RemoteEnemyTarget>    m_remoteEnemies;
    std::unordered_map<uint32_t, ue3::UObject*>        m_hostIdToClientActor;
    std::unordered_map<uint64_t, ue3::UObject*>        m_aiSpawners;
    std::unordered_map<uint64_t, float>                m_lastSpawnerActivateAt;

    // Cache i stan synchronizacji cutscenek / Matinee
    std::unordered_map<uint64_t, ue3::UObject*>        m_seqEvents;
    std::unordered_map<uint64_t, ue3::UObject*>        m_matinees;
    std::unordered_map<uint64_t, ue3::UObject*>        m_cineActions;
    std::unordered_map<uint64_t, float>                m_cutsceneSuppressUntil;
    PendingCutsceneSend                                m_pendingCutsceneSend{};
    ActiveCutscenePull                                 m_activeCutscenePull{};
    CutsceneAlign                                      m_cutsceneAlign{};
    bool                                               m_wasLocalInCinematic = false;
    bool                                               m_wasLocalCineLoco    = false;
    bool                                               m_hasLastPreCinePos   = false;
    ue3::FVector                                       m_lastPreCinePos{};
    float                                              m_localCineHeldTime   = 0.0f;
    // Ostatnio odpalone SequenceEventy (do powiazania z cutscenka nawet gdy cineAction==nullptr!)
    uint64_t                                           m_lastFiredSeqEvHash  = 0;
    int8_t                                             m_lastFiredSeqEvOut   = 0;
    float                                              m_lastFiredSeqEvTime  = -100.0f;

    // Stan synchronizacji napisow i celow (OLHUD)
    float                                              m_subPollTimer        = 0.0f;
    bool                                               m_applyingRemoteSub   = false;
    ue3::UObject*                                      m_remoteSubHud = nullptr; // identity only
    float                                              m_remoteSubTtl = 0.f;
    float                                              m_remoteSubMinTime = 0.f;
    float                                              m_localSubMissingTime = 0.f;
    float                                              m_localSubKeepAlive = 0.f;
    uint32_t                                           m_remoteSubHash = 0;
    bool                                               m_localSubOwned       = false;
    uint32_t                                           m_lastSentSubHash     = 0;
    uint32_t                                           m_lastSentObjHash     = 0;
    std::unordered_map<uint32_t, float>                m_subSuppressUntil;
    std::unordered_map<uint32_t, float>                m_objSuppressUntil;

    steps::Sender m_stepSender;
    steps::Receiver m_stepReceiver;
    ue3::UObject* m_fnSetSwitch = nullptr;
    int m_switchGroupOff = -1, m_switchValueOff = -1, m_switchSize = 0;
    int m_floorGroupOff = -1, m_lastSurfaceOff = -1, m_lastFootTimeOff = -1;
    int m_floorPropertyOff = -1, m_materialTypeOff = -1;
    int m_woodName = -1, m_hollowName = -1;
    int m_lmBeam = -1, m_activeBeamOff = -1;
    ue3::UObject* m_floorClass = nullptr;
    ue3::UObject* m_akEventClass = nullptr;
    ue3::UObject* m_stepEvents[2]{};
    bool m_loggedStep = false;

    // Chase & Wwise Music Sync (OLPlayerController + AkEvent)
    int           m_setStateGroupOff       = -1;
    int           m_setStateNameOff        = -1;
    int           m_setStateParmsSize      = 0;
    int           m_setRtpcNameOff         = -1;
    int           m_setRtpcValOff          = -1;
    int           m_setRtpcParmsSize       = 0;
    int           m_pcAiMusicOff           = -1;
    int           m_pcOvrMusicStateOff     = -1;
    int           m_pcAiDistOff            = -1;
    int           m_pcOvrMusicDistOff      = -1;
    int           m_pcMusicGroupOff        = -1;
    int           m_pcMusicNoneOff         = -1;
    int           m_pcMusicPatrolOff       = -1;
    int           m_pcMusicInvestOff       = -1;
    int           m_pcMusicChaseOff        = -1;
    int           m_pcAiDistRtpcOff        = -1;
    ue3::UObject* m_propPcOverriddenMusic  = nullptr;
    ue3::UObject* m_propPcOverrideMusicMin = nullptr;

    float         m_musicPollTimer         = 0.0f;
    float         m_musicRtpcTimer         = 0.0f;
    uint8_t       m_lastSentMusicState     = 255;
    float         m_lastMusicRx            = 0.f;
    float         m_lastSentMusicDist      = 9999.0f;
    float         m_lastMusicHeartbeat     = 0.0f;
    bool          m_hasRemoteMusic         = false;
    uint8_t       m_remoteMusicState       = 0;
    uint8_t       m_lastAppliedMusicState  = 255;
    float         m_remoteMusicDist        = 9999.0f;
    bool          m_applyingRemoteAudio    = false;
    sync_policy::CueHistory m_musicCues;

    // Kismet Event / ArrowGenerator / Matinee Sync + Live OLEnemyNickAndLaird Arrows
    int           m_seqForceOutIdxOff      = -1;
    int           m_seqForceOutParmsSize   = 0;
    int           m_seqOpActCountOff       = -1;
    int           m_seqOpLastInOff         = -1;
    int           m_inputLinksOff          = -1;
    int           m_outputLinksOff         = -1;
    int           m_seqOpLastOutOff        = -1;
    ue3::UObject* m_propArrowOpRunning     = nullptr;
    ue3::UObject* m_propArrowGenRunning    = nullptr;
    int           m_arrowGenLaunchedOff    = -1;
    int           m_nickActiveArrowOff     = -1;
    int           m_arrowSettingsOff       = -1;
    int           m_arrowPreciseOff        = -1;

    float                                              m_kismetPollTimer = 0.0f;
    std::unordered_map<uint64_t, TrackedSeqEvent>      m_trackedSeqEvs;
    std::unordered_map<uint64_t, TrackedSeqOp>         m_trackedSeqOps;
    std::unordered_map<uint64_t, TrackedMatinee>       m_trackedMatinees;
};

} // namespace o2coop
