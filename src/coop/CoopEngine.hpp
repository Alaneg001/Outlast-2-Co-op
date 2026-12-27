#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../common/Detour64.hpp"
#include "../ue3/UE3Reflection.hpp"
#include "Config.hpp"
#include "D3D11Overlay.hpp"
#include "HudMenu.hpp"
#include "ItemSharing.hpp"
#include "LanDiscovery.hpp"
#include "Packets.hpp"
#include "RemoteMotion.hpp"
#include "RemotePuppet.hpp"
#include "SteamManager.hpp"
#include "UdpTransport.hpp"
#include "VoiceChat.hpp"
#include "WorldSync.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace o2coop {

class CoopEngine {
public:
    static CoopEngine& Get();

    // Wywolywane w dedykowanym watku startowym z DllMain (zarowno dinput8.dll proxy, jak i Outlast2Coop.dll)
    void Run(HMODULE hModule, bool allowManualEject = false);
    void Shutdown();

private:
    CoopEngine() = default;

    void ResolveHeroAndEngineSymbols();
    void InitSteamAndOverlay();
    bool StartSteamP2PTransport(bool isHost, uint64_t peerSteamId);
    void TryRefreshPartnerAvatar(bool forceRequest);
    HudSnapshot BuildHudSnapshot();
    void ResetPartnerSession();
    void SendHandshake();
    net::PacketHandshake MakeHandshake();
    void ShowLinkNotice(net::LinkNotice notice);
    void PlacePing();
    bool ReadItem(int item, int32_t& count, int32_t& limit);
    void WriteItem(int item, int32_t count);
    void GiveItem(int item);
    void HandleItemGift(const net::PacketItemGift& gift, bool busy);
    void ApplyItemRefunds();

    void ReadLocalHeroState(ue3::UObject* hero, net::PacketPlayerState& outState);
    bool TeleportLocalHeroNear(const ue3::FVector& targetPos);
    bool IsPartnerOnOtherMap(ue3::Reflection& refl);
    bool BeginCheckpointTransition(ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync);
    bool HandleIncomingCheckpointSync(ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync);

    void OnPlayerTick(ue3::UObject* playerCtrl, float deltaTime);
    void OnHudPostRender(ue3::UObject* hudObj);
    void OnViewportPostRender(void* pParms);
    void PushOverlayFrame(const NameplateOverlayData& ov, const HudUiOverlayData& ui);
    void PrepareForWorldChange(ue3::Reflection& refl, const char* reason);
    void NoteLocalLoad();
    void FinishLoad(ue3::Reflection& refl);
    void QueueCheckpoint(const net::PacketMapCheckpointSync& sync);
    void HoldCutscene(const void* payload);
    void HoldSubtitle(const net::PacketSubtitleSync& ev);
    void ApplyHeldStoryPackets(ue3::Reflection& refl, ue3::UObject* playerCtrl);
    void RefreshLiveCamera(ue3::Reflection& refl, ue3::UObject* playerCtrl);

    static void __fastcall HookedProcessEvent(ue3::UObject* pObj, ue3::UObject* pFunc, void* pParms, void* pResult);

    CoopConfig          m_cfg;
    std::string         m_iniPath;
    net::UdpTransport   m_net;
    Detour64            m_peDetour;
    ue3::ProcessEventFn m_origPE = nullptr;

    RemotePuppet        m_puppet;
    WorldSync           m_worldSync;
    HudMenu             m_hudMenu;
    SteamManager        m_steam;
    D3D11Overlay        m_overlay;
    VoiceChat           m_voice;

    bool                         m_steamInitAttempted       = false;
    bool                         m_overlayInitAttempted     = false;
    bool                         m_envNameOverridden        = false;
    bool                         m_pendingOpenInviteOverlay = false;
    uint64_t                     m_pendingInviteFriendId    = 0;
    uint64_t                     m_partnerSteamId           = 0;
    bool                         m_partnerAvatarLoaded      = false;
    float                        m_avatarRetryTimer         = 0.0f;
    std::vector<SteamFriendInfo> m_cachedSteamFriends;

    // Cache funkcji i pol Outlast 2 (rozwiazywane dynamicznie z OLGame)
    ue3::UObject* m_fnPlayerTick         = nullptr;
    ue3::UObject* m_fnHudPostRender      = nullptr;
    ue3::UObject* m_fnOlHudDraw          = nullptr;
    ue3::UObject* m_fnViewportPostRender = nullptr;
    ue3::UObject* m_fnOnLostFocusPause       = nullptr;
    ue3::UObject* m_fnSetCinematicMode       = nullptr;
    ue3::UObject* m_fnOnToggleCinematicMode  = nullptr;
    ue3::UObject* m_fnHeroEnterCinematicMode = nullptr;
    ue3::UObject* m_fnPreCommitMapChange     = nullptr;
    ue3::UObject* m_fnPostCommitMapChange    = nullptr;
    ue3::UObject* m_propWardrobeLeft         = nullptr; // OLHero.ActiveWardrobeIsLeftDoor
    ue3::UObject* m_fnPreClientTravel        = nullptr;
    ue3::UObject* m_fnTravelToStartupMap     = nullptr;
    ue3::UObject* m_fnOnTravelToStartupMap   = nullptr;
    ue3::UObject* m_fnHudShowSubtitle        = nullptr;
    ue3::UObject* m_fnHudHideSubtitle        = nullptr;
    ue3::UObject* m_fnHudShowObjective       = nullptr;
    ue3::UObject* m_fnPostAkEvent            = nullptr;
    ue3::UObject* m_fnNickSpawnArrow         = nullptr;
    ue3::UObject* m_fnNickSpawnAnimArrow     = nullptr;
    ue3::UObject* m_fnNickArrowLaunch        = nullptr;
    ue3::UObject* m_fnEnemyDmgTarget         = nullptr;
    ue3::UObject* m_fnEnemyDmgNonFatal       = nullptr;
    ue3::UObject* m_fnEnemyDmgRangeStart     = nullptr;
    ue3::UObject* m_fnEnemyDmgRangeTick      = nullptr;
    ue3::UObject* m_fnBotTryDmgTarget        = nullptr;
    ue3::UObject* m_fnBotPerformAtkChk       = nullptr;
    ue3::UObject* m_fnBotPerformGrabChk      = nullptr;
    ue3::UObject* m_fnBotTryKnockback        = nullptr;
    ue3::UObject* m_fnHeroTakeDamage         = nullptr;
    ue3::UObject* m_fnHeroNativeTakeDmg      = nullptr;
    ue3::UObject* m_fnHeroTakeKnockback      = nullptr;
    ue3::UObject* m_fnHeroTryGrabLocker      = nullptr;
    ue3::UObject* m_fnHeroTryGrabBed         = nullptr;
    ue3::UObject* m_fnHeroTryGrabUnder       = nullptr;
    int           m_takeDmgInstOff           = -1;
    int           m_takeDmgCauserOff         = -1;
    int           m_natDmgInstOff            = -1;
    int           m_kbDmgInstOff             = -1;
    int           m_botTryDmgRetOff          = -1;
    int           m_botAtkChkRetOff          = -1;
    int           m_botGrabChkRetOff         = -1;
    ue3::UObject* m_fnSetLocation            = nullptr;
    ue3::UObject* m_fnGetPlayerViewPoint     = nullptr;
    ue3::UObject* m_fnGetFOVAngle            = nullptr;
    int           m_vpCanvasParamOff         = 0;
    int           m_setCineActionOff         = -1;
    int           m_setCineInOff             = -1;
    uint32_t      m_setCineInMask            = 1U;
    int           m_toggleCineActionOff      = -1;
    int           m_heroEnterCineActionOff   = -1;
    int           m_hudShowSubStrOff         = -1;
    int           m_hudShowObjStrOff         = -1;
    int           m_postAkEvOff              = -1;
    int           m_nickActiveArrowOff       = -1;
    int           m_gvpLocOff            = -1;
    int           m_gvpRotOff            = -1;
    int           m_gvpParmsSize         = 0;
    int           m_fovRetOff            = -1;
    int           m_fovParmsSize         = 0;
    bool          m_hudDrawnThisFrame    = false;

    int m_itemCountOff[ItemSharing::kItems] = { -1, -1 };
    int m_itemLimitOff[ItemSharing::kItems] = { -1, -1 };

    int m_pcPawnOff             = -1;
    int m_pcHeroPawnOff         = -1;
    int m_pcCalcViewLocOff      = -1;
    int m_pcCalcViewRotOff      = -1;
    int m_actorLocOff           = -1;
    int m_actorRotOff           = -1;
    int m_actorVelOff           = -1;
    int m_actorPhysicsOff       = -1;
    int m_pawnHealthOff         = -1;
    int m_heroPreciseHealthOff  = -1;
    int m_pawnMeshCompOff       = -1;
    int m_compLocalToWorldOff   = -1;
    int m_compTransOff          = -1;
    int m_olPawnLocoModeOff     = -1;
    int m_camNight = -1, m_camPoweredNight = -1;
    int m_camActive = -1, m_camReloadActive = -1, m_camInactive = -1, m_camReloadInactive = -1;
    int m_heroCamModeOff        = -1;
    int m_heroCamStateOff       = -1;
    int m_heroBatteryEnergyOff  = -1;
    int m_heroCamZoomOff        = -1;
    int m_heroLeanOff           = -1;
    int m_pcLeanLeftOff         = -1;
    int m_pcLeanRightOff        = -1;
    int m_pcAnalogLeanLeftOff   = -1;
    int m_pcAnalogLeanRightOff  = -1;
    ue3::UObject* m_propHeroLimping  = nullptr;
    ue3::UObject* m_propHeroHobbling = nullptr;
    puppet_anim::LeanInput m_leanInput{};
    int m_heroActiveLockerOff   = -1;
    int m_heroActiveWardrobeOff = -1;
    int m_heroActiveBedOff      = -1;
    int m_heroActiveCrawlOff    = -1;
    int m_setLocVecOff          = -1;
    int m_setLocParmsSize       = 0;

    ue3::UObject* m_propIsCrouched      = nullptr;
    ue3::UObject* m_propHeroJumping     = nullptr;
    ue3::UObject* m_propCamDesired      = nullptr;
    ue3::UObject* m_propMicActive       = nullptr;
    bool          m_olGameSymbolsReady  = false;

    // Stan Game Thread
    ue3::UObject*          m_lastPlayerCtrl  = nullptr;
    ue3::UObject*          m_localHero       = nullptr;
    ue3::UObject*          m_prevHeroObj     = nullptr;
    ue3::UObject*          m_prevHeroOuter   = nullptr;
    ue3::FVector           m_lastLocalPos{};
    bool                   m_hasCamera       = false;
    ue3::FVector           m_camLoc{};
    ue3::FRotator          m_camRot{};
    float                  m_camFovDeg        = 90.0f;
    bool                   m_localCamRaised   = false;
    bool                   m_localNightVision = false;
    bool                   m_wasLocalDead     = false;
    bool                   m_loggedRotSource = false;
    bool                   m_sentHandshake   = false;
    bool                   m_wasConnected    = false;
    bool                   m_hasRemoteState  = false;
    net::PacketPlayerState m_remoteState{};
    uint32_t               m_linkEpoch       = 0;
    uint32_t               m_announcedEpoch  = 0;
    RemoteMotion           m_motion;              // plynna pozycja partnera do rysowania
    net::PacketPlayerState m_shownState{};
    bool                   m_hasShownState   = false;
    WorldMarker            m_markers[2];          // [0] = partnera, [1] = wlasny
    ItemSharing            m_items;
    net::LanDiscovery      m_lan;
    std::vector<net::LanHost> m_lanHosts;       // wynik ostatniego wyszukiwania
    std::vector<std::string>  m_localAddresses; // adresy, ktore Host podaje znajomemu
    bool                      m_gameMenuOpen = false;
    int                    m_shownRttMs      = -1;
    int                    m_shownLoss       = 0;
    net::LinkNotice        m_lastNotice      = net::LinkNotice::None;
    ULONGLONG              m_lastNoticeTick  = 0;
    std::string            m_partnerName     = "Partner";
    std::string            m_partnerCheckpoint;
    float                  m_sendAccum       = 0.0f;

    template <class T> struct Held {
        T      packet{};
        double receivedMs = 0.0;
        bool   active     = false;
    };
    Held<net::PacketCutsceneSync> m_heldCutscene{};
    Held<net::PacketSubtitleSync> m_heldSubtitle{};
    Held<net::PacketSubtitleSync> m_heldObjective{};
    float                  m_postRespawnWait = 0.0f;

    // Auto-teleport po wczytaniu checkpointu partnera + bezpieczne przejscia miedzy etapami
    bool                         m_pendingTeleportToPartner = false;
    float                        m_pendingTeleportDelay     = 0.0f;
    float                        m_pendingTeleportTimeout   = 0.0f;
    std::string                  m_pendingTargetCp;
    ue3::FVector                 m_pendingSyncPos{};

    std::atomic<bool>            m_isTravellingNow{ false };
    bool                         m_wasEngineTravelling      = false;
    float                        m_travelLockTimer          = 0.0f;
    float                        m_postTravelSettleTimer    = 0.0f;

    bool                         m_hasDeferredCpSync        = false;
    float                        m_deferredCpTimer          = 0.0f;
    net::PacketMapCheckpointSync m_deferredCpSync{};

    double                       m_placeNearUntilMs         = -1.0e9; // po polaczeniu lub F7: stan obok partnera
    bool                         m_hasQueuedPostTravelCp    = false;
    net::PacketMapCheckpointSync m_queuedPostTravelCp{};
    // Wczytywanie zapisu we dwoje (sync_policy::IsOwnLoad / AnswerSaveLoad)
    bool                         m_ownLoad                  = false;  // gracz wczytal zapis, partner jeszcze nie wie
    double                       m_ownLoadStartMs           = -1.0e9;
    double                       m_ownLoadSentMs            = -1.0e9;
    double                       m_menuSeenMs               = -1.0e9;
    bool                         m_following                = false;  // trwa ladowanie za partnerem
    bool                         m_loadArrived              = false;  // po zmianie mapy stoi juz nowy OLHero
    double                       m_followStartMs            = -1.0e9;
    std::string                  m_followTarget;
    void*                        m_crashHandler             = nullptr;

    bool                         m_wasInMainMenu            = false;
    float                        m_menuAudioCheckTimer      = 0.0f;

    std::atomic<bool>            m_started{ false };
    std::atomic<bool>            m_stopRequested{ false };
    std::atomic<bool>            m_symbolsInitOnGameThread{ false };
    std::string                  m_autoRole;
    std::vector<std::string>     m_autoLoadCps;
    size_t                       m_autoCpIndex              = 0;
    bool                         m_autoStarted              = false;
    float                        m_autoCpDelay              = 2.0f;
};

} // namespace o2coop
