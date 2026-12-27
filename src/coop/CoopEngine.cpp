#include "CoopEngine.hpp"
#include "../common/CrashLog.hpp"
#include "../common/Logger.hpp"
#include "KeyBinding.hpp"
#include "TextEntry.hpp"
#include "Lang.hpp"
#include "Version.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace o2coop {

namespace {

std::string GetExeDirA() {
    char path[MAX_PATH]{};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    size_t pos = s.find_last_of("\\/");
    return (pos != std::string::npos) ? s.substr(0, pos) : ".";
}

std::string GetEnvString(const char* name) {
    char buf[256]{};
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return (n > 0 && n < sizeof(buf)) ? std::string(buf, n) : std::string{};
}

// Ten sam zegar co znaczniki receivedMs w UdpTransport
double NowMsExact() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

uint32_t NowMs32() {
    return static_cast<uint32_t>(static_cast<uint64_t>(NowMsExact()));
}

constexpr float kMarkerSeconds  = 8.0f;
constexpr float kPingRangeCm    = 6000.0f;
constexpr float kGiveDistanceCm = 400.0f;
// item: 0 = bateria, 1 = bandaz
const char* ItemGiven(int item)  { return item == 0 ? Tr("baterie", "a battery") : Tr("bandaz", "a bandage"); }
const char* ItemPlural(int item) { return item == 0 ? Tr("baterii", "batteries") : Tr("bandazy", "bandages"); }

LPTOP_LEVEL_EXCEPTION_FILTER g_prevExceptionFilter = nullptr;

LONG WINAPI CoopCrashLoggerFilter(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord) {
        void* addr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE mod = nullptr;
        char modName[MAX_PATH]{ "unknown" };
        uintptr_t rva = 0;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(addr), &mod) && mod) {
            GetModuleFileNameA(mod, modName, MAX_PATH);
            rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        }
        O2_LOG_ERROR("CRASH DIAGNOSTIC: code=0x%08lX addr=%p mod='%s' rva=0x%llX",
                     ep->ExceptionRecord->ExceptionCode, addr, modName,
                     static_cast<unsigned long long>(rva));
    }
    return g_prevExceptionFilter ? g_prevExceptionFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

CoopEngine& CoopEngine::Get() {
    static CoopEngine instance;
    return instance;
}

void CoopEngine::ResolveHeroAndEngineSymbols() {
    auto& refl = ue3::Reflection::Get();

    m_fnPlayerTick         = refl.FindFunction("Function Engine.PlayerController.PlayerTick");
    m_fnHudPostRender      = refl.FindFunction("Function Engine.HUD.PostRender");
    m_fnOlHudDraw          = refl.FindFunction("Function OLGame.OLHUD.Draw");
    m_fnViewportPostRender = refl.FindFunction("Function Engine.GameViewportClient.PostRender");
    m_fnOnLostFocusPause   = refl.FindFunction("Function OLGame.OLHUD.OnLostFocusPause");
    m_fnSetCinematicMode       = refl.FindFunction("Function OLGame.OLPlayerController.SetCinematicMode");
    if (!m_fnSetCinematicMode) m_fnSetCinematicMode = refl.FindFunction("Function Engine.PlayerController.SetCinematicMode");
    if (m_fnSetCinematicMode) {
        m_setCineActionOff = refl.FindPropertyOffset(m_fnSetCinematicMode, "Action");
        if (auto* propIn = refl.FindProperty(m_fnSetCinematicMode, "bInCinematicMode")) {
            m_setCineInOff  = refl.GetPropertyOffset(propIn);
            m_setCineInMask = refl.GetBoolPropertyBitMask(propIn);
            if (m_setCineInMask == 0) m_setCineInMask = 1U;
        }
    }
    m_fnOnToggleCinematicMode  = refl.FindFunction("Function Engine.PlayerController.OnToggleCinematicMode");
    if (m_fnOnToggleCinematicMode) {
        m_toggleCineActionOff = refl.FindPropertyOffset(m_fnOnToggleCinematicMode, "Action");
    }
    m_fnHeroEnterCinematicMode = refl.FindFunction("Function OLGame.OLHero.EnterCinematicMode");
    if (m_fnHeroEnterCinematicMode) {
        m_heroEnterCineActionOff = refl.FindPropertyOffset(m_fnHeroEnterCinematicMode, "seqAction");
    }
    m_fnPreCommitMapChange     = refl.FindFunction("Function Engine.GameInfo.PreCommitMapChange");
    m_fnPostCommitMapChange    = refl.FindFunction("Function Engine.GameInfo.PostCommitMapChange");
    m_fnPreClientTravel        = refl.FindFunction("Function Engine.PlayerController.PreClientTravel");
    m_fnTravelToStartupMap     = refl.FindFunction("Function OLGame.OLGame.TravelToStartupMap");
    m_fnOnTravelToStartupMap   = refl.FindFunction("Function OLGame.OLGame.OnTravelToStartupMap");
    m_fnHudShowSubtitle        = refl.FindFunction("Function OLGame.OLHUD.ShowSubtitle");
    m_fnHudHideSubtitle        = refl.FindFunction("Function OLGame.OLHUD.HideSubtitle");
    m_fnHudShowObjective       = refl.FindFunction("Function OLGame.OLHUD.ShowObjective");
    m_fnPostAkEvent            = refl.FindFunction("Function Engine.Actor.PostAkEvent");
    m_fnNickSpawnArrow         = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.SpawnNewArrow");
    m_fnNickSpawnAnimArrow     = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.SpawnAndAnimateNewArrow");
    m_fnNickArrowLaunch        = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.ArrowLaunch");
    // Funkcje walki wrogow i obrazen OLHero (100% izolacja obrazen 2P!)
    m_fnEnemyDmgTarget         = refl.FindFunction("Function OLGame.OLEnemyPawn.DamageTarget");
    m_fnEnemyDmgNonFatal       = refl.FindFunction("Function OLGame.OLEnemyPawn.DamageTargetNonFatal");
    m_fnEnemyDmgRangeStart     = refl.FindFunction("Function OLGame.OLEnemyPawn.DamageTargetRangeStartNotify");
    m_fnEnemyDmgRangeTick      = refl.FindFunction("Function OLGame.OLEnemyPawn.DamageTargetRangeTickNotify");
    m_fnBotTryDmgTarget        = refl.FindFunction("Function OLGame.OLBot.TryDamageTarget");
    m_fnBotPerformAtkChk       = refl.FindFunction("Function OLGame.OLBot.PerformAttackCheck");
    m_fnBotPerformGrabChk      = refl.FindFunction("Function OLGame.OLBot.PerformGrabCheck");
    m_fnBotTryKnockback        = refl.FindFunction("Function OLGame.OLBot.TryKnockbackTarget");
    m_fnHeroTakeDamage         = refl.FindFunction("Function OLGame.OLHero.TakeDamage");
    m_fnHeroNativeTakeDmg      = refl.FindFunction("Function OLGame.OLHero.NativeTakeDamage");
    m_fnHeroTakeKnockback      = refl.FindFunction("Function OLGame.OLHero.TakeKnockbackDamage");
    m_fnHeroTryGrabLocker      = refl.FindFunction("Function OLGame.OLHero.TryGrabFromLocker");
    m_fnHeroTryGrabBed         = refl.FindFunction("Function OLGame.OLHero.TryGrabFromBed");
    m_fnHeroTryGrabUnder       = refl.FindFunction("Function OLGame.OLHero.TryGrabFromUnder");
    if (m_fnHeroTakeDamage) {
        m_takeDmgInstOff   = refl.FindPropertyOffset(m_fnHeroTakeDamage, "InstigatedBy");
        m_takeDmgCauserOff = refl.FindPropertyOffset(m_fnHeroTakeDamage, "DamageCauser");
    }
    if (m_fnHeroNativeTakeDmg) m_natDmgInstOff   = refl.FindPropertyOffset(m_fnHeroNativeTakeDmg, "InstigatedBy");
    if (m_fnHeroTakeKnockback) m_kbDmgInstOff    = refl.FindPropertyOffset(m_fnHeroTakeKnockback, "InstigatedBy");
    if (m_fnBotTryDmgTarget)   m_botTryDmgRetOff = refl.FindPropertyOffset(m_fnBotTryDmgTarget, "ReturnValue");
    if (m_fnBotPerformAtkChk)  m_botAtkChkRetOff = refl.FindPropertyOffset(m_fnBotPerformAtkChk, "ReturnValue");
    if (m_fnBotPerformGrabChk) m_botGrabChkRetOff = refl.FindPropertyOffset(m_fnBotPerformGrabChk, "ReturnValue");
    if (m_fnHudShowSubtitle)  m_hudShowSubStrOff = refl.FindPropertyOffset(m_fnHudShowSubtitle, "MessageText");
    if (m_fnHudShowObjective) m_hudShowObjStrOff = refl.FindPropertyOffset(m_fnHudShowObjective, "ObjectiveText");
    if (m_fnPostAkEvent) {
        m_postAkEvOff = refl.FindPropertyOffset(m_fnPostAkEvent, "InAkEvent");
        if (m_postAkEvOff > int(refl.GetFunctionParmsSize(m_fnPostAkEvent)) - int(sizeof(ue3::UObject*))) m_postAkEvOff = -1;
    }
    if (auto* clsNick = refl.FindClass("Class OLGame.OLEnemyNickAndLaird")) {
        m_nickActiveArrowOff = refl.FindPropertyOffset(clsNick, "ActiveArrow");
    }
    m_fnSetLocation        = refl.FindFunction("Function Engine.Actor.SetLocation");
    m_fnGetPlayerViewPoint = refl.FindFunction("Function OLGame.OLPlayerController.GetPlayerViewPoint");
    if (!m_fnGetPlayerViewPoint) m_fnGetPlayerViewPoint = refl.FindFunction("Function Engine.PlayerController.GetPlayerViewPoint");
    m_fnGetFOVAngle        = refl.FindFunction("Function OLGame.OLPlayerController.GetFOVAngle");
    if (!m_fnGetFOVAngle) m_fnGetFOVAngle = refl.FindFunction("Function Engine.PlayerController.GetFOVAngle");
    if (m_fnViewportPostRender) {
        int off = refl.FindPropertyOffset(m_fnViewportPostRender, "Canvas");
        m_vpCanvasParamOff = (off >= 0) ? off : 0;
    }
    if (m_fnGetPlayerViewPoint) {
        m_gvpLocOff = refl.FindPropertyOffset(m_fnGetPlayerViewPoint, "POVLocation");
        if (m_gvpLocOff < 0) m_gvpLocOff = refl.FindPropertyOffset(m_fnGetPlayerViewPoint, "out_Location");
        m_gvpRotOff = refl.FindPropertyOffset(m_fnGetPlayerViewPoint, "POVRotation");
        if (m_gvpRotOff < 0) m_gvpRotOff = refl.FindPropertyOffset(m_fnGetPlayerViewPoint, "out_Rotation");
        m_gvpParmsSize = refl.GetFunctionParmsSize(m_fnGetPlayerViewPoint);
    }
    if (m_fnGetFOVAngle) {
        m_fovRetOff    = refl.FindPropertyOffset(m_fnGetFOVAngle, "ReturnValue");
        m_fovParmsSize = refl.GetFunctionParmsSize(m_fnGetFOVAngle);
    }

    auto* clsOLPC  = refl.FindClass("Class OLGame.OLPlayerController");
    if (clsOLPC) {
        m_pcLeanLeftOff        = refl.FindPropertyOffset(clsOLPC, "bLeanInputLeft");
        m_pcLeanRightOff       = refl.FindPropertyOffset(clsOLPC, "bLeanInputRight");
        m_pcAnalogLeanLeftOff  = refl.FindPropertyOffset(clsOLPC, "AnalogLeanInputLeft");
        m_pcAnalogLeanRightOff = refl.FindPropertyOffset(clsOLPC, "AnalogLeanInputRight");
    }
    auto* clsPC    = clsOLPC ? clsOLPC : refl.FindClass("Class Engine.PlayerController");
    auto* clsActor = refl.FindClass("Class Engine.Actor");
    auto* clsPawn  = refl.FindClass("Class Engine.Pawn");
    auto* clsHero  = refl.FindClass("Class OLGame.OLHero");

    if (clsPC) {
        m_pcPawnOff        = refl.FindPropertyOffset(clsPC, "Pawn");
        m_pcHeroPawnOff    = refl.FindPropertyOffset(clsPC, "HeroPawn");
        m_pcCalcViewLocOff = refl.FindPropertyOffset(clsPC, "CalcViewLocation");
        m_pcCalcViewRotOff = refl.FindPropertyOffset(clsPC, "CalcViewRotation");
        m_itemCountOff[0]  = refl.FindPropertyOffset(clsPC, "NumBatteries");
        m_itemLimitOff[0]  = refl.FindPropertyOffset(clsPC, "MaxNumBatteries");
        m_itemCountOff[1]  = refl.FindPropertyOffset(clsPC, "NumBandages");
        m_itemLimitOff[1]  = refl.FindPropertyOffset(clsPC, "MaxNumBandages");
    }
    if (clsActor) {
        m_actorLocOff     = refl.FindPropertyOffset(clsActor, "Location");
        m_actorRotOff     = refl.FindPropertyOffset(clsActor, "Rotation");
        m_actorVelOff     = refl.FindPropertyOffset(clsActor, "Velocity");
        m_actorPhysicsOff = refl.FindPropertyOffset(clsActor, "Physics");
    }
    if (clsPawn) {
        m_pawnHealthOff   = refl.FindPropertyOffset(clsPawn, "Health");
        m_pawnMeshCompOff = refl.FindPropertyOffset(clsPawn, "Mesh");
        m_propIsCrouched  = refl.FindProperty(clsPawn, "bIsCrouched");
    }
    if (auto* clsPrim = refl.FindClass("Class Engine.PrimitiveComponent")) {
        m_compLocalToWorldOff = refl.FindPropertyOffset(clsPrim, "LocalToWorld");
        m_compTransOff        = refl.FindPropertyOffset(clsPrim, "Translation");
    }
    if (auto* clsOLPawn = refl.FindClass("Class OLGame.OLPawn")) {
        m_olPawnLocoModeOff = refl.FindPropertyOffset(clsOLPawn, "LocomotionMode");
    }
    if (clsHero) {
        m_heroPreciseHealthOff = refl.FindPropertyOffset(clsHero, "PreciseHealth");
        constexpr auto modes = "Enum OLGame.OLHero.ECamcorderMode";
        constexpr auto states = "Enum OLGame.OLHero.ECamcorderState";
        m_camNight = refl.FindEnumValue(modes, "CCM_NightVision", -1);
        m_camPoweredNight = refl.FindEnumValue(modes, "CCM_PoweredNightVision", -1);
        m_camActive = refl.FindEnumValue(states, "CCS_Active", -1);
        m_camReloadActive = refl.FindEnumValue(states, "CCS_ReloadingActive", -1);
        m_camInactive = refl.FindEnumValue(states, "CCS_Inactive", -1);
        m_camReloadInactive = refl.FindEnumValue(states, "CCS_ReloadingInactive", -1);
        m_heroCamModeOff       = refl.FindPropertyOffset(clsHero, "CamcorderMode");
        m_heroCamStateOff      = refl.FindPropertyOffset(clsHero, "CamcorderState");
        m_heroBatteryEnergyOff = refl.FindPropertyOffset(clsHero, "CurrentBatterySetEnergy");
        m_heroCamZoomOff       = refl.FindPropertyOffset(clsHero, "CurrentCamcorderZoomFactor");
        m_heroLeanOff          = refl.FindPropertyOffset(clsHero, "CurrentLean");
        m_heroActiveLockerOff   = refl.FindPropertyOffset(clsHero, "ActiveLocker");
        m_heroActiveWardrobeOff = refl.FindPropertyOffset(clsHero, "ActiveWardrobe");
        m_heroActiveBedOff      = refl.FindPropertyOffset(clsHero, "ActiveBed");
        m_propWardrobeLeft      = refl.FindProperty(clsHero, "ActiveWardrobeIsLeftDoor");
        m_heroActiveCrawlOff    = refl.FindPropertyOffset(clsHero, "ActiveCrawl");
        m_propCamDesired       = refl.FindProperty(clsHero, "bCamcorderDesired");
        m_propMicActive        = refl.FindProperty(clsHero, "bMicrophoneActive");
        m_propHeroJumping      = refl.FindProperty(clsHero, "bJumping");
        m_propHeroLimping      = refl.FindProperty(clsHero, "bLimping");
        m_propHeroHobbling     = refl.FindProperty(clsHero, "bHobbling");
    }
    if (m_fnSetLocation) {
        m_setLocVecOff    = refl.FindPropertyOffset(m_fnSetLocation, "NewLocation");
        m_setLocParmsSize = refl.GetFunctionParmsSize(m_fnSetLocation);
    }

    m_puppet.ResolveSymbols(refl);
    m_worldSync.ResolveSymbols(refl);
    m_hudMenu.ResolveSymbols(refl);

    auto* clsDoor = refl.FindClass("Class OLGame.OLDoor");
    auto* clsOlHud = refl.FindClass("Class OLGame.OLHUD");
    m_olGameSymbolsReady = (clsHero != nullptr &&
                            m_heroBatteryEnergyOff >= 0 &&
                            m_heroCamModeOff >= 0 &&
                            clsDoor != nullptr && refl.FindPropertyOffset(clsDoor, "OpenRatio") >= 0 &&
                            clsOlHud != nullptr && refl.FindPropertyOffset(clsOlHud, "SmallFont") >= 0 &&
                            refl.FindFunction("Function OLGame.OLPlayerController.StartNewGameAtCheckpoint") != nullptr);

    O2_LOG_INFO("CoopEngine: symbols ready (OLGame=%d) | PlayerTick=%p PostRender=%p ToggleCine=%p SetCine=%p HeroCine=%p",
                m_olGameSymbolsReady ? 1 : 0, m_fnPlayerTick, m_fnHudPostRender,
                m_fnOnToggleCinematicMode, m_fnSetCinematicMode, m_fnHeroEnterCinematicMode);
}

void CoopEngine::InitSteamAndOverlay() {
    if (!m_overlayInitAttempted) {
        m_overlayInitAttempted = true;
        m_overlay.Initialize();
    }

    if (!m_steamInitAttempted) {
        m_steamInitAttempted = true;
        SteamCallbacks scb{};
        scb.onLobbyCreated = [this](uint64_t lobbyId, bool ok) {
            if (!ok || lobbyId == 0) {
                m_pendingOpenInviteOverlay = false;
                m_pendingInviteFriendId    = 0;
                m_hudMenu.ShowToast(Tr("Nie udalo sie utworzyc Steam Lobby!", "Could not create a Steam lobby!"), 4.5f);
                return;
            }
            if (StartSteamP2PTransport(true, 0)) {
                m_hudMenu.ShowToast(Tr("Steam Lobby gotowe! Zapros znajomego [F1]", "Steam lobby is ready! Invite a friend [F1]"), 5.0f);
                m_hudMenu.AddChatLine("STEAM", Tr("Utworzono Lobby - mozesz zaprosic kolege przez F1.", "Lobby created. Press F1 to invite a friend."));
            }
            if (m_pendingOpenInviteOverlay) {
                m_pendingOpenInviteOverlay = false;
                if (!m_steam.OpenInviteOverlay()) {
                    m_hudMenu.ShowToast(Tr("Nakladka Steam jest wylaczona. Zapros znajomego z listy w menu.", "The Steam overlay is disabled. Invite a friend from the list in the menu."), 5.0f);
                }
            }
            if (m_pendingInviteFriendId != 0) {
                uint64_t fid = m_pendingInviteFriendId;
                m_pendingInviteFriendId = 0;
                if (m_steam.InviteFriend(fid)) {
                    m_hudMenu.ShowToast(Tr("Wyslano zaproszenie Steam do: ", "Steam invite sent to: ") + m_steam.GetFriendName(fid), 4.5f);
                }
            }
        };
        scb.onLobbyEntered = [this](uint64_t lobbyId, uint64_t hostSteamId, bool ok) {
            if (!ok || lobbyId == 0 || hostSteamId == 0) {
                m_hudMenu.ShowToast(Tr("Nie udalo sie dolaczyc do Steam Lobby!", "Could not join the Steam lobby!"), 4.5f);
                return;
            }
            auto& refl = ue3::Reflection::Get();
            ResetPartnerSession();
            m_partnerSteamId      = hostSteamId;
            m_partnerAvatarLoaded = false;
            std::string hostName  = m_steam.GetFriendName(hostSteamId);
            if (!hostName.empty()) m_partnerName = hostName;

            m_overlay.UpdateHead({});
            m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
            m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
            m_worldSync.ResetOnMapChange();
            TryRefreshPartnerAvatar(true);

            if (StartSteamP2PTransport(false, hostSteamId)) {
                SendHandshake();
                m_hudMenu.ShowToast(Tr("Dolaczono do Steam Lobby (", "Joined the Steam lobby (") + m_partnerName + ")!", 5.0f);
            }
        };
        scb.onMemberJoined = [this](uint64_t memberSteamId, const std::string& name) {
            if (m_partnerSteamId != memberSteamId) ResetPartnerSession();
            m_partnerSteamId      = memberSteamId;
            m_partnerAvatarLoaded = false;
            if (!name.empty()) m_partnerName = name;
            TryRefreshPartnerAvatar(true);
            if (m_net.IsSteamP2P()) {
                m_net.SetSteamPeer(memberSteamId);
                m_sentHandshake = false;
                SendHandshake();
            }
            m_hudMenu.ShowToast((name.empty() ? std::string(Tr("Znajomy", "Friend")) : name) + Tr(" dolaczyl do Steam Lobby!", " joined the Steam lobby!"), 4.5f);
        };
        scb.onMemberLeft = [this](uint64_t memberSteamId, const std::string& name) {
            if (memberSteamId == m_partnerSteamId) {
                m_partnerSteamId      = 0;
                m_partnerAvatarLoaded = false;
                m_overlay.ClearPartnerAvatar();
            }
            if (m_net.IsSteamP2P() && !m_steam.PeerSteamId()) {
                m_net.SetSteamPeer(0);
                ResetPartnerSession();
            }
            m_hudMenu.ShowToast((name.empty() ? std::string("Partner") : name) + Tr(" opuscil Steam Lobby", " left the Steam lobby"), 4.5f);
        };
        scb.onAvatarLoaded = [this](uint64_t steamId) {
            if (steamId != 0 && (steamId == m_partnerSteamId || (m_partnerSteamId == 0 && steamId == m_steam.LocalSteamId()))) {
                TryRefreshPartnerAvatar(false);
            }
        };

        if (m_steam.Initialize(scb)) {
            if (!m_envNameOverridden && (m_cfg.playerName == "Blake" || m_cfg.playerName.empty())) {
                std::string steamNick = m_steam.LocalPersonaName();
                if (!steamNick.empty()) {
                    m_cfg.playerName = steamNick;
                    O2_LOG_INFO("CoopEngine: ustawiono nick ze Steama: '%s'", m_cfg.playerName.c_str());
                }
            }
            m_cachedSteamFriends = m_steam.GetOnlineFriends();
        }
    }
}

bool CoopEngine::StartSteamP2PTransport(bool isHost, uint64_t peerSteamId) {
    auto sendFn = [this](uint64_t peerId, const uint8_t* data, size_t len, bool reliable) -> bool {
        return m_steam.SendP2P(peerId, data, len, reliable, 0);
    };
    auto recvFn = [this](uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender) -> bool {
        return m_steam.ReadP2P(buf, cap, outLen, outSender, 0);
    };
    return m_net.StartSteamP2P(isHost, peerSteamId, std::move(sendFn), std::move(recvFn));
}

void CoopEngine::TryRefreshPartnerAvatar(bool forceRequest) {
    if (!m_steam.IsReady()) return;
    uint64_t targetId = (m_partnerSteamId != 0) ? m_partnerSteamId : m_steam.LocalSteamId();
    if (targetId == 0) return;

    if (forceRequest) {
        m_steam.RequestUserAvatar(targetId);
    }
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (m_steam.TryGetAvatarRGBA(targetId, rgba, w, h) && w > 0 && h > 0) {
        m_overlay.SetPartnerAvatarRGBA(targetId, rgba, w, h);
        m_partnerAvatarLoaded = true;
        O2_LOG_INFO("CoopEngine: zaladowano awatar Steam partnera (steamId=%llu, %ux%u RGBA)",
                    static_cast<unsigned long long>(targetId), w, h);
    }
}

HudSnapshot CoopEngine::BuildHudSnapshot() {
    auto& refl = ue3::Reflection::Get();
    HudSnapshot snap{};
    snap.isRunning        = m_net.IsRunning();
    snap.isHost           = m_net.IsHost();
    snap.isConnected      = m_net.IsConnected();
    snap.isSteamP2P       = m_net.IsSteamP2P();
    snap.steamReady       = m_steam.IsReady();
    snap.steamInLobby     = m_steam.IsInLobby();
    snap.steamIsLobbyHost = m_steam.IsLobbyHost();
    snap.steamLobbyId     = m_steam.LobbyId();
    snap.d3dOverlayActive = m_overlay.IsActive();
    snap.localSpeaking    = m_voice.IsLocalSpeaking();
    snap.localMicLevel    = m_voice.LocalMicLevel();
    snap.remoteSpeaking   = m_voice.IsRemoteSpeaking();
    snap.remoteSpeakLevel = m_voice.RemoteVoiceLevel();
    snap.hasRemoteState   = m_hasRemoteState;
    snap.hasLocalHero     = (m_localHero != nullptr);
    snap.partnerName      = m_partnerName;
    snap.localPos         = m_lastLocalPos;
    snap.hasCamera        = m_hasCamera;
    snap.camLoc           = m_camLoc;
    snap.camRot           = m_camRot;
    snap.camFovDeg        = m_camFovDeg;
    snap.remoteState      = m_hasShownState ? m_shownState : m_remoteState;
    snap.rttMs            = m_shownRttMs;
    snap.lossPercent      = m_shownLoss;
    snap.lanSearching     = m_lan.IsSearching();
    for (int i = 0; i < 2; ++i) snap.markers[i] = m_markers[i];
    snap.checkpointName   = m_worldSync.GetCurrentCheckpointName(refl);
    // Menu Glowne nie ma checkpointu, a HUD gry nie zawsze juz wtedy istnieje
    snap.onGameMenu       = m_gameMenuOpen || snap.checkpointName.empty();
    if (m_hudMenu.IsMenuOpen()) {
        snap.partnerCheckpoint = m_partnerCheckpoint;
        snap.lanHosts          = m_lanHosts;
        snap.localAddresses    = m_localAddresses;
        snap.steamFriends      = m_cachedSteamFriends;
        int32_t limit = 0;
        if (!ReadItem(0, snap.numBatteries, limit)) snap.numBatteries = -1;
        if (!ReadItem(1, snap.numBandages, limit))  snap.numBandages  = -1;
    }
    return snap;
}

void CoopEngine::ResetPartnerSession() {
    m_worldSync.EndSession(ue3::Reflection::Get(),
        m_isTravellingNow.load(std::memory_order_acquire) ? nullptr : m_origPE, m_lastPlayerCtrl);
    m_voice.Shutdown();
    m_sentHandshake = false;
    m_hasRemoteState = false;
    m_remoteState = {};
    m_partnerCheckpoint.clear();
    m_hasQueuedPostTravelCp = false;
    m_hasDeferredCpSync = false;
    m_heldCutscene = {};
    m_heldSubtitle = {};
    m_heldObjective = {};
    m_pendingTeleportToPartner = false;
    m_pendingTargetCp.clear();
    m_postRespawnWait = 0.f;
    m_wasLocalDead = false;
    m_motion.Reset();
    m_hasShownState = false;
    m_markers[0] = m_markers[1] = {};
    m_shownRttMs = -1;
    m_shownLoss  = 0;
    m_items.OnLinkLost();
}

void CoopEngine::ShowLinkNotice(net::LinkNotice notice) {
    if (notice == net::LinkNotice::None) return;
    // The other side answers every connection attempt, so the same refusal arrives many times.
    const ULONGLONG now = GetTickCount64();
    if (notice == m_lastNotice && now - m_lastNoticeTick < 10000) return;
    m_lastNotice     = notice;
    m_lastNoticeTick = now;
    switch (notice) {
        case net::LinkNotice::Timeout:
            m_hudMenu.ShowToast(Tr("Utracono polaczenie z partnerem. Czekam na powrot...", "Lost connection to your partner. Waiting for them to return..."), 6.0f);
            break;
        case net::LinkNotice::PeerLeft:
            m_hudMenu.ShowToast(m_partnerName + Tr(" opuscil gre.", " left the game."), 5.0f);
            m_hudMenu.AddChatLine("SYSTEM", m_partnerName + Tr(" opuscil gre.", " left the game."));
            break;
        case net::LinkNotice::PeerRestarted:
            m_hudMenu.ShowToast(m_partnerName + Tr(" laczy sie ponownie...", " is reconnecting..."), 4.0f);
            break;
        case net::LinkNotice::HostFull:
            m_hudMenu.ShowToast(Tr("Ten Host gra juz z kims innym.", "This host is already playing with someone else."), 6.0f);
            break;
        case net::LinkNotice::VersionMismatch: {
            O2_LOG_WARN("CoopEngine: rozne wersje protokolu, partner=%d, my=%u", static_cast<int>(m_net.PeerVersion()),
                        static_cast<unsigned>(net::kProtocolVersion));
            m_hudMenu.ShowToast(Tr("Macie rozne wersje moda. Zainstalujcie te sama paczke.",
                                   "You have different versions of the mod. Both of you need the same package."), 10.0f);
            break;
        }
        default: break;
    }
}

void CoopEngine::PlacePing() {
    if (!m_net.IsConnected() || !m_localHero || !m_hasCamera) {
        m_hudMenu.ShowToast(Tr("Zaznaczanie miejsc dziala po polaczeniu z partnerem", "You can mark spots once a partner is connected"));
        return;
    }
    constexpr float kUruToRad = 3.14159265358979323846f / 32768.0f;
    const float pitch = static_cast<float>(m_camRot.Pitch) * kUruToRad;
    const float yaw   = static_cast<float>(m_camRot.Yaw) * kUruToRad;
    const ue3::FVector dir{ std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch) };
    ue3::FVector target{};
    if (!m_worldSync.TraceLook(ue3::Reflection::Get(), m_origPE, m_localHero, m_camLoc, dir, kPingRangeCm, target)) {
        target = { m_camLoc.X + dir.X * 500.0f, m_camLoc.Y + dir.Y * 500.0f, m_camLoc.Z + dir.Z * 500.0f };
    }
    m_markers[1] = { target, kMarkerSeconds };
    net::PacketPingMarker marker{};
    marker.posX = target.X;
    marker.posY = target.Y;
    marker.posZ = target.Z;
    m_net.QueueReliable(net::PacketType::PingMarker, &marker, sizeof(marker));
}

bool CoopEngine::ReadItem(int item, int32_t& count, int32_t& limit) {
    auto& refl = ue3::Reflection::Get();
    return item >= 0 && item < ItemSharing::kItems && m_lastPlayerCtrl && m_localHero &&
           m_itemCountOff[item] >= 0 && m_itemLimitOff[item] >= 0 &&
           m_worldSync.IsActorAliveAndSafe(refl, m_lastPlayerCtrl, 0x200) &&
           refl.ReadAt(m_lastPlayerCtrl, m_itemCountOff[item], count) &&
           refl.ReadAt(m_lastPlayerCtrl, m_itemLimitOff[item], limit) &&
           count >= 0 && count <= 100 && limit > 0 && limit <= 100;
}

void CoopEngine::WriteItem(int item, int32_t count) {
    ue3::Reflection::Get().WriteAt(m_lastPlayerCtrl, m_itemCountOff[item], count);
}

void CoopEngine::GiveItem(int item) {
    int32_t count = 0, limit = 0;
    if (!m_net.IsConnected() || !m_hasRemoteState || m_postTravelSettleTimer > 0.0f || !ReadItem(item, count, limit)) {
        m_hudMenu.ShowToast(Tr("Najpierw polacz sie i wejdz do gry!", "Connect and enter the game first!"));
        return;
    }
    if (count <= 0) {
        m_hudMenu.ShowToast(std::string(Tr("Nie masz ", "You have no ")) + ItemPlural(item) + ".", 2.5f);
        return;
    }
    if ((m_remoteState.moveFlags & net::MF_Dead) ||
        m_lastLocalPos.Dist({ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ }) > kGiveDistanceCm) {
        m_hudMenu.ShowToast(Tr("Podejdz do partnera (do 4 m), aby cos mu dac.", "Get closer to your partner (4 m) to give them something."), 3.0f);
        return;
    }
    WriteItem(item, count - 1);
    const auto gift = m_items.Send(item);
    m_net.QueueReliable(net::PacketType::ItemGift, &gift, sizeof(gift));
}

void CoopEngine::HandleItemGift(const net::PacketItemGift& gift, bool busy) {
    if (gift.action != net::ItemGiftAction::Give) {
        const int item = m_items.OnReply(gift);
        if (item < 0) return;
        m_hudMenu.ShowToast(gift.action == net::ItemGiftAction::Accept
            ? m_partnerName + Tr(" dostal od Ciebie ", " received ") + ItemGiven(item) + "."
            : m_partnerName + Tr(" nie ma miejsca. Przedmiot wraca do Ciebie.", " has no room. The item is back with you."), 3.5f);
        return;
    }
    net::PacketItemGift reply = gift;
    reply.action = net::ItemGiftAction::Refuse;
    int32_t count = 0, limit = 0;
    if (!busy && ReadItem(gift.item, count, limit) && count < limit) {
        WriteItem(gift.item, count + 1);
        reply.action = net::ItemGiftAction::Accept;
        m_hudMenu.ShowToast(m_partnerName + Tr(" dal Ci ", " gave you ") + ItemGiven(gift.item) + "!", 4.0f);
    }
    m_net.QueueReliable(net::PacketType::ItemGift, &reply, sizeof(reply));
}

void CoopEngine::ApplyItemRefunds() {
    for (int item = 0; item < ItemSharing::kItems; ++item) {
        const int refund = m_items.PendingRefund(item);
        int32_t count = 0, limit = 0;
        if (refund <= 0 || !ReadItem(item, count, limit)) continue;
        // More than the limit is possible only if the player picked one up in the meantime.
        WriteItem(item, std::min<int32_t>(count + refund, std::max(limit, count)));
        m_items.ClearRefund(item);
    }
}

net::PacketHandshake CoopEngine::MakeHandshake() {
    net::PacketHandshake hs{};
    hs.isHost  = m_net.IsHost() ? 1 : 0;
    hs.steamId = m_steam.IsReady() ? m_steam.LocalSteamId() : 0;
    text::CopyUtf8(hs.playerName, m_cfg.playerName);
    text::CopyUtf8(hs.checkpointName, m_worldSync.GetCurrentCheckpointName(ue3::Reflection::Get()));
    return hs;
}

void CoopEngine::SendHandshake() {
    const auto hs = MakeHandshake();
    m_net.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));
    m_sentHandshake = true;
}

void CoopEngine::ReadLocalHeroState(ue3::UObject* hero, net::PacketPlayerState& out) {
    auto& refl = ue3::Reflection::Get();
    out = {};
    out.timestampMs = NowMs32();

    ue3::FVector  loc{}, vel{};
    ue3::FRotator heroRot{}, pcRot{}, rot{};
    if (m_actorLocOff >= 0) refl.ReadAt(hero, m_actorLocOff, loc);
    if (m_actorRotOff >= 0) refl.ReadAt(hero, m_actorRotOff, heroRot);
    if (m_lastPlayerCtrl && m_actorRotOff >= 0) refl.ReadAt(m_lastPlayerCtrl, m_actorRotOff, pcRot);
    if (m_actorVelOff >= 0) refl.ReadAt(hero, m_actorVelOff, vel);

    // Kierunek patrzenia sterowany myszka: kamera z GetPlayerViewPoint -> fallback PlayerController.Rotation -> OLHero.Rotation.
    // W Outlast 2 OLHero::Rotation nie obraca sie od razu przy ruszaniu myszka w miejscu (i ma Pitch=0),
    // natomiast kamera (m_camRot) oraz ControlRotation (pcRot) reaguja natychmiast 1:1 na kazdy ruch myszy!
    if (m_hasCamera) {
        rot = m_camRot;
    } else if (m_lastPlayerCtrl && m_actorRotOff >= 0) {
        rot = pcRot;
    } else {
        rot = heroRot;
    }

    if (!m_loggedRotSource && (m_hasCamera || pcRot.Yaw != 0 || heroRot.Yaw != 0)) {
        m_loggedRotSource = true;
        O2_LOG_INFO("CoopEngine: rotacja myszy -> hasCam=%d cam=(P=%d,Y=%d) pc=(P=%d,Y=%d) hero=(P=%d,Y=%d)",
                    m_hasCamera ? 1 : 0, m_camRot.Pitch, m_camRot.Yaw,
                    pcRot.Pitch, pcRot.Yaw, heroRot.Pitch, heroRot.Yaw);
    }

    out.posX = loc.X; out.posY = loc.Y; out.posZ = loc.Z;
    out.velX = vel.X; out.velY = vel.Y; out.velZ = vel.Z;
    static const int s_testYawAdd = []() {
        std::string v = GetEnvString("O2COOP_TEST_YAW_ADD");
        return v.empty() ? 0 : std::atoi(v.c_str());
    }();
    out.yawURU   = ue3::PackAngleURU(rot.Yaw + s_testYawAdd);
    out.pitchURU = ue3::PackAngleURU(rot.Pitch);
    m_lastLocalPos = loc;

    // Zdrowie i stan smierci / krwawienia (priorytetowo OLHero::PreciseHealth float -> fallback Pawn::Health!)
    int32_t hp = 100;
    bool gotPreciseHp = false;
    if (m_heroPreciseHealthOff >= 0) {
        float php = 100.0f;
        if (refl.ReadAt(hero, m_heroPreciseHealthOff, php) && std::isfinite(php) && php >= -50.0f && php <= 1000.0f) {
            hp = static_cast<int32_t>(std::ceil(std::max(0.0f, php)));
            gotPreciseHp = true;
        }
    }
    if (!gotPreciseHp && m_pawnHealthOff >= 0) {
        refl.ReadAt(hero, m_pawnHealthOff, hp);
    }
    out.health = static_cast<int16_t>(std::clamp(hp, 0, 1000));
    if (hp <= 0)       out.moveFlags |= net::MF_Dead;
    else if (hp < 55)  out.moveFlags |= net::MF_Injured;

    // Kucanie, pelzanie, kryjowki (szafka/szafa/lozko/beczka/pod woda), sprint
    bool crouched = false;
    if (m_propIsCrouched && refl.ReadBoolProperty(hero, m_propIsCrouched, crouched) && crouched) {
        out.moveFlags |= net::MF_Crouching;
    }
    if (m_heroActiveCrawlOff >= 0) {
        ue3::UObject* crawlMarker = nullptr;
        if (refl.ReadAt(hero, m_heroActiveCrawlOff, crawlMarker) && crawlMarker != nullptr) {
            out.moveFlags |= net::MF_Crawling;
        }
    }
    auto checkHidePtr = [&](int off) -> bool {
        if (off < 0) return false;
        ue3::UObject* p = nullptr;
        return refl.ReadAt(hero, off, p) && p != nullptr;
    };
    auto hidePlace = puppet_anim::HidePlace::None;
    if (checkHidePtr(m_heroActiveLockerOff)) {
        hidePlace = puppet_anim::HidePlace::Locker;
    } else if (checkHidePtr(m_heroActiveWardrobeOff)) {
        bool left = false;
        if (m_propWardrobeLeft) refl.ReadBoolProperty(hero, m_propWardrobeLeft, left);
        hidePlace = left ? puppet_anim::HidePlace::WardrobeLeft : puppet_anim::HidePlace::WardrobeRight;
    } else if (checkHidePtr(m_heroActiveBedOff)) {
        hidePlace = puppet_anim::HidePlace::Bed;
    }
    if (hidePlace != puppet_anim::HidePlace::None) out.moveFlags |= net::MF_Hiding;
    float horizSpeedSq = vel.X * vel.X + vel.Y * vel.Y;
    if (horizSpeedSq > 480.0f * 480.0f) {
        out.moveFlags |= net::MF_Sprinting;
    }

    // Fizyka ruchu (skok, spadanie, plywanie, drabina), LocomotionMode oraz dokladna wysokosc kapsuly kolizji
    bool heroJumping = false;
    if (m_propHeroJumping && refl.ReadBoolProperty(hero, m_propHeroJumping, heroJumping) && heroJumping) {
        out.moveFlags |= net::MF_Jumping;
        out.moveFlags |= net::MF_InAir;
    }
    if (m_actorPhysicsOff >= 0) {
        uint8_t phys = 0;
        if (refl.ReadAt(hero, m_actorPhysicsOff, phys)) {
            if (phys == 2) out.moveFlags |= net::MF_InAir;    // PHYS_Falling
            if (phys == 3) out.moveFlags |= net::MF_Swimming; // PHYS_Swimming
            if (phys == 9) out.moveFlags |= net::MF_Climbing; // PHYS_Ladder
        }
    }
    if (m_olPawnLocoModeOff >= 0) {
        refl.ReadAt(hero, m_olPawnLocoModeOff, out.locomotionMode);
    }
    // Dokladny offset Z korzenia siatki OLHero->Mesh (stopy Blake'a) z macierzy UE3 LocalToWorld:
    // Automatycznie obsluguje stanie (-82.5), kucanie (~-50), pelzanie (~-25), schody i Menu (0.0) co do 1 mm!
    out.meshOriginOffsetZ = 0.0f;
    if (m_pawnMeshCompOff >= 0) {
        ue3::UObject* heroMesh = nullptr;
        if (refl.ReadAt(hero, m_pawnMeshCompOff, heroMesh) && heroMesh && refl.IsReadablePtr(heroMesh, 0x200)) {
            bool gotLtw = false;
            if (m_compLocalToWorldOff >= 0) {
                float m[16]{};
                if (refl.ReadAt(heroMesh, m_compLocalToWorldOff, m) &&
                    std::fabs(m[15] - 1.0f) < 0.05f &&
                    std::fabs(m[14] - loc.Z) < 160.0f) {
                    out.meshOriginOffsetZ = m[14] - loc.Z;
                    gotLtw = true;
                }
            }
            if (!gotLtw && m_compTransOff >= 0) {
                ue3::FVector tr{};
                if (refl.ReadAt(heroMesh, m_compTransOff, tr) && std::fabs(tr.Z) < 160.0f) {
                    out.meshOriginOffsetZ = tr.Z;
                }
            }
        }
    }

    // Wychylenie (Lean)
    if (m_heroLeanOff >= 0) {
        float lean = 0.0f;
        if (refl.ReadAt(hero, m_heroLeanOff, lean)) {
            const auto pressed = [&](int keyOff, int analogOff) {
                uint8_t key    = 0;
                float   analog = 0.0f;
                if (!m_lastPlayerCtrl) return false;
                if (keyOff >= 0) refl.ReadAt(m_lastPlayerCtrl, keyOff, key);
                if (analogOff >= 0) refl.ReadAt(m_lastPlayerCtrl, analogOff, analog);
                return key != 0 || std::fabs(analog) > 0.2f;
            };
            const bool known = m_leanInput.Known();
            const float side = m_leanInput.Update(lean, pressed(m_pcLeanLeftOff, m_pcAnalogLeanLeftOff),
                                                  pressed(m_pcLeanRightOff, m_pcAnalogLeanRightOff));
            out.leanAmount = static_cast<int8_t>(std::lround(side * 127.0f));
            if (!known && m_leanInput.Known())
                O2_LOG_INFO("CoopEngine: wychylenie rozpoznane, CurrentLean=%.2f -> strona %.2f", lean, side);
        }
    }
    bool walkStyle = false;
    if (m_propHeroLimping && refl.ReadBoolProperty(hero, m_propHeroLimping, walkStyle) && walkStyle)
        out.camFlags |= net::CF_Limping;
    if (m_propHeroHobbling && refl.ReadBoolProperty(hero, m_propHeroHobbling, walkStyle) && walkStyle)
        out.camFlags |= net::CF_Hobbling;

    // Kamera (podniesiona, noktowizor, mikrofon, zoom, bateria)
    if (m_localCamRaised) out.camFlags |= net::CF_Raised;
    if (m_localNightVision) out.camFlags |= net::CF_NightVision;
    bool micOn = false;
    if (m_propMicActive && refl.ReadBoolProperty(hero, m_propMicActive, micOn) && micOn) {
        out.camFlags |= net::CF_MicActive;
    }
    if (m_heroBatteryEnergyOff >= 0) {
        float energy = 1.0f;
        if (refl.ReadAt(hero, m_heroBatteryEnergyOff, energy)) {
            float pct = (energy <= 1.05f) ? (energy * 100.0f) : energy;
            out.batteryPercent = static_cast<uint8_t>(std::clamp(pct, 0.0f, 100.0f));
        }
    }
    if (m_heroCamZoomOff >= 0) {
        float zf = 0.0f;
        if (refl.ReadAt(hero, m_heroCamZoomOff, zf)) {
            out.camZoom = static_cast<uint8_t>(std::clamp(zf * 255.0f, 0.0f, 255.0f));
        }
    }

    uint8_t camState = 0;
    int     reload   = 0;
    if (m_heroCamStateOff >= 0 && refl.ReadAt(hero, m_heroCamStateOff, camState))
        reload = camState == m_camReloadActive ? 1 : camState == m_camReloadInactive ? 2 : 0;
    m_worldSync.ReadHeroAction(refl, m_origPE, hero, reload, hidePlace, NowMsExact(), out);
    if (out.actionHash != 0 && !(out.actionFlags & net::AF_Arms)) {
        // W trakcie akcji kamera jest prowadzona animacja glowy. Cialo stoi tak, jak ustawila je gra.
        out.yawURU     = ue3::PackAngleURU(heroRot.Yaw + s_testYawAdd);
        out.pitchURU   = 0;
        out.leanAmount = 0;
    }
}

bool CoopEngine::TeleportLocalHeroNear(const ue3::FVector& targetPos) {
    auto& refl = ue3::Reflection::Get();
    if (!m_localHero || !m_origPE || !m_worldSync.IsActorAliveAndSafe(refl, m_localHero, 0x200)) return false;
    if (std::fabs(targetPos.Z - 1985.0f) < 5.0f ||
        (std::fabs(targetPos.X) < 1.0f && std::fabs(targetPos.Y) < 1.0f && std::fabs(targetPos.Z) < 1.0f)) {
        return false;
    }

    constexpr float kUruToRad = 3.14159265358979323846f / 32768.0f;
    float yawRad = static_cast<float>(m_hasRemoteState ? m_remoteState.yawURU : m_camRot.Yaw) * kUruToRad;
    float fx = std::cos(yawRad), fy = std::sin(yawRad);
    float rx = -fy, ry = fx;

    ue3::FVector beforeLoc{};
    if (m_actorLocOff >= 0) refl.ReadAt(m_localHero, m_actorLocOff, beforeLoc);

    // KROK 1: Probujemy czystych, kolizyjnych pozycji ~1.2m przed/obok partnera z zapasem +42cm w Z (omija zbocza i nierownosci!)
    const ue3::FVector candidates[5] = {
        { targetPos.X + fx * 125.0f, targetPos.Y + fy * 125.0f, targetPos.Z + 42.0f },
        { targetPos.X + rx * 105.0f, targetPos.Y + ry * 105.0f, targetPos.Z + 42.0f },
        { targetPos.X - rx * 105.0f, targetPos.Y - ry * 105.0f, targetPos.Z + 42.0f },
        { targetPos.X - fx * 105.0f, targetPos.Y - fy * 105.0f, targetPos.Z + 42.0f },
        { targetPos.X + fx * 75.0f,  targetPos.Y + fy * 75.0f,  targetPos.Z + 42.0f }
    };

    bool moved = false;
    for (const auto& dst : candidates) {
        if (m_worldSync.SafeTeleportActor(refl, m_origPE, m_localHero, dst, false)) {
            ue3::FVector afterLoc{};
            if (m_actorLocOff >= 0 && refl.ReadAt(m_localHero, m_actorLocOff, afterLoc) &&
                afterLoc.Dist(dst) < 48.0f) {
                moved = true;
                break;
            }
        }
    }

    // KROK 2 (gwarantowany sukces!): Jesli kolizyjny SetLocation nie przesunal OLHero:
    // - gdy jestesmy daleko (>1m, np. F6/F8 przez mape), ladujemy dokladnie na bezpiecznej podlodze partnera (+18cm Z),
    // - gdy stoimy w tym samym punkcie spawnu (<1m), rozdzielamy graczy o ~1.2m przed partnerem zeby nie stac w sobie!
    if (!moved) {
        ue3::FVector fallbackSpot = (beforeLoc.Dist(targetPos) <= 100.0f)
            ? candidates[0]
            : ue3::FVector{ targetPos.X, targetPos.Y, targetPos.Z + 18.0f };
        moved = m_worldSync.SafeTeleportActor(refl, m_origPE, m_localHero, fallbackSpot, true);
    }

    ue3::FVector finalLoc = targetPos;
    if (m_actorLocOff >= 0) refl.ReadAt(m_localHero, m_actorLocOff, finalLoc);
    m_lastLocalPos = finalLoc;
    O2_LOG_INFO("CoopEngine: [TELEPORT] moved=%d | (%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f) [target=(%.0f,%.0f,%.0f), err=%.1fcm]",
                moved ? 1 : 0, beforeLoc.X, beforeLoc.Y, beforeLoc.Z,
                finalLoc.X, finalLoc.Y, finalLoc.Z,
                targetPos.X, targetPos.Y, targetPos.Z, finalLoc.Dist(targetPos));
    return moved;
}

// Wspolrzedne partnera z innej mapy u nas leza gdzies pod podloga albo w pustce.
bool CoopEngine::IsPartnerOnOtherMap(ue3::Reflection& refl) {
    if (!m_cfg.autoSyncCheckpoint) return false; // bez tej opcji gracze nie informuja sie o zmianie etapu
    const std::string localCp = m_worldSync.GetCurrentCheckpointName(refl);
    return !localCp.empty() && !m_partnerCheckpoint.empty() &&
           !m_worldSync.AreCheckpointsSamePersistentLevel(refl, localCp, m_partnerCheckpoint);
}

bool CoopEngine::BeginCheckpointTransition(ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync) {
    auto& refl = ue3::Reflection::Get();
    if (!playerCtrl || !m_origPE || sync.checkpointName[0] == '\0') return false;

    std::string targetCp(sync.checkpointName);
    std::string localCp = m_worldSync.GetCurrentCheckpointName(refl);
    if (sync.forceReload == net::CM_LeaveMenu && !localCp.empty()) return false;

    if (!sync_policy::ForcesReload(sync.forceReload) && localCp == targetCp) {
        // Obok partnera stajemy tylko po polaczeniu albo na prosbe (F7). Zwykly checkpoint, do ktorego obaj doszli
        // sami, nie moze przestawiac gracza w srodku zabawy.
        if (NowMsExact() < m_placeNearUntilMs && m_localHero && m_worldSync.IsActorAliveAndSafe(refl, m_localHero, 0x200)) {
            ue3::FVector targetPos = m_hasRemoteState
                ? ue3::FVector{ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ }
                : ue3::FVector{ sync.posX, sync.posY, sync.posZ };
            // Handshake przychodzi przed pierwsza pozycja partnera i sam jej nie niesie. Wtedy czekamy na nastepny pakiet.
            const bool known = std::fabs(targetPos.X) > 1.0f || std::fabs(targetPos.Y) > 1.0f;
            if (known && std::fabs(targetPos.Z - 1985.0f) > 5.0f) {
                m_placeNearUntilMs = -1.0e9;
                if (m_lastLocalPos.Dist(targetPos) > 180.0f && !m_worldSync.IsPlayerInCinematic(refl, playerCtrl) &&
                    TeleportLocalHeroNear(targetPos))
                    m_hudMenu.ShowToast(Tr("Przeniesiono obok partnera (", "Moved next to your partner (") + m_partnerName + ")!");
            }
        }
        return false;
    }

    if (m_worldSync.IsTravellingOrLoading(refl, playerCtrl)) {
        QueueCheckpoint(sync);
        O2_LOG_INFO("CoopEngine: kolejkuje checkpoint '%s' na czas po zakonczeniu biezacego ladowania", targetCp.c_str());
        return false;
    }

    // KRYTYCZNE: przed wywolaniem StartNewGameAtCheckpoint czysto usuwamy puppeta i zerujemy cache WorldSync,
    // a nastepnie zamrazamy ticki Co-op/HUD na czas CommitMapChange + FlushingStreaming + GC!
    m_overlay.UpdateHead({});
    m_puppet.DestroyPuppet(refl, m_origPE, true);
    m_worldSync.ResetOnMapChange();
    m_hasDeferredCpSync = false;

    // Ustawione przed wywolaniem gry: PreCommitMapChange moze przyjsc jeszcze w jego trakcie.
    m_ownLoad       = false;
    m_following     = true;
    m_loadArrived   = false;
    m_followStartMs = NowMsExact();
    m_followTarget  = targetCp;
    crashlog::Phase("StartNewGameAtCheckpoint");
    auto res = m_worldSync.ApplyRemoteCheckpointSync(refl, m_origPE, playerCtrl, sync);
    if (res != CheckpointSyncResult::StartedLoading) {
        m_following     = false;
        m_followStartMs = -1.0e9;
    } else {
        m_isTravellingNow.store(true, std::memory_order_release);
        m_travelLockTimer          = 2.0f;
        m_postTravelSettleTimer    = 1.5f;
        m_placeNearUntilMs         = -1.0e9;
        m_pendingTeleportToPartner = true;
        m_pendingTargetCp          = targetCp;
        m_pendingSyncPos           = { sync.posX, sync.posY, sync.posZ };
        m_pendingTeleportDelay     = 1.4f;
        m_pendingTeleportTimeout   = 25.0f;
        m_hudMenu.ShowToast(sync.forceReload == net::CM_SaveLoaded
                                ? m_partnerName + Tr(" wczytal zapis (", " loaded a save (") + m_pendingTargetCp + Tr("). Wczytuje u Ciebie...", "). Loading it for you...")
                                : Tr("Wczytywanie etapu partnera (", "Loading your partner's chapter (") + m_pendingTargetCp + ")...");
        return true;
    }
    return false;
}

void CoopEngine::QueueCheckpoint(const net::PacketMapCheckpointSync& sync) {
    if (m_hasQueuedPostTravelCp &&
        !sync_policy::ReplacesQueued(m_queuedPostTravelCp.forceReload, sync.forceReload,
                                     std::strcmp(m_queuedPostTravelCp.checkpointName, sync.checkpointName) == 0)) {
        return;
    }
    m_queuedPostTravelCp    = sync;
    m_hasQueuedPostTravelCp = true;
}

// Swiat zaraz zniknie. Model partnera i wskazniki do aktorow musza zniknac przed nim, a nie po GC.
void CoopEngine::PrepareForWorldChange(ue3::Reflection& refl, const char* reason) {
    O2_LOG_INFO("CoopEngine: %s -> bezpieczne czyszczenie Puppet+WorldSync przed zmiana mapy", reason);
    m_isTravellingNow.store(true, std::memory_order_release);
    m_voice.Shutdown();
    m_overlay.SetGameHudLayers(false, false);
    m_overlay.UpdateHead({});
    m_puppet.DestroyPuppet(refl, m_origPE, true);
    m_worldSync.ResetOnMapChange();
    m_travelLockTimer       = std::max(m_travelLockTimer, 2.0f);
    m_postTravelSettleTimer = std::max(m_postTravelSettleTimer, 1.8f);
    m_prevHeroOuter         = nullptr;
}

void CoopEngine::NoteLocalLoad() {
    if (m_ownLoad || !m_net.IsConnected() || !m_cfg.autoSyncCheckpoint) return;
    const double now = NowMsExact();
    const bool following = m_following && now - m_followStartMs < 45000.0;
    if (!sync_policy::IsOwnLoad(following, m_wasInMainMenu, m_wasLocalDead, (now - m_menuSeenMs) * 0.001)) return;
    m_ownLoad        = true;
    m_loadArrived    = false;
    m_ownLoadStartMs = now;
    O2_LOG_INFO("CoopEngine: gracz sam wczytuje gre -> po zaladowaniu partner wczyta ten sam etap");
}

// Wolane po stabilizacji, gdy OLHero nowego etapu juz stoi w swiecie.
void CoopEngine::FinishLoad(ue3::Reflection& refl) {
    const double now = NowMsExact();
    if (m_following && (m_loadArrived || now - m_followStartMs > 45000.0)) {
        m_following = false;
        // Etap wczytany za partnerem nie jest oglaszany jak zwykly postep, a partner musi wiedziec, ze juz tu jestesmy
        // (F6, F8 i odrodzenie sprawdzaja mape). W tym trybie grajacy partner tylko zapisuje nazwe etapu.
        if (m_net.IsConnected()) m_worldSync.RequestCheckpointSyncFromHost(refl, m_net, m_localHero, net::CM_LeaveMenu);
    }
    if (!m_ownLoad) return;
    m_worldSync.KeepLocalWorld();
    const double waited = now - m_ownLoadStartMs;
    // Stary OLHero (np. ten z menu) zyje jeszcze kilka sekund po PreCommitMapChange. Ladowanie w obrebie
    // tego samego poziomu moze go w ogole nie wymienic, stad limit czasu.
    if (!m_loadArrived && waited < 12000.0) return;
    // Bez checkpointu to byl powrot do menu. Bez polaczenia czekamy, bo dlugie ladowanie moglo je zerwac.
    if (!m_net.IsConnected() || m_worldSync.GetCurrentCheckpointName(refl).empty()) {
        if (waited > 30000.0) m_ownLoad = false;
        return;
    }
    m_ownLoad = false;
    m_worldSync.RequestCheckpointSyncFromHost(refl, m_net, m_localHero, net::CM_SaveLoaded);
    m_ownLoadSentMs     = NowMsExact();
    m_hasDeferredCpSync = false;
    m_hudMenu.ShowToast(Tr("Zapis wczytany. ", "Save loaded. ") + m_partnerName + Tr(" wczytuje ten sam etap...", " is loading the same chapter..."), 4.0f);
}

bool CoopEngine::HandleIncomingCheckpointSync(ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync) {
    auto& refl = ue3::Reflection::Get();
    if (!playerCtrl || sync.checkpointName[0] == '\0') return false;
    if (m_net.IsHost() && !sync_policy::HostAccepts(sync.forceReload)) return false;

    std::string targetCp(sync.checkpointName);
    if (sync.forceReload == net::CM_SaveLoaded) {
        const double now = NowMsExact();
        sync_policy::LoadContext ctx{};
        ctx.isHost             = m_net.IsHost();
        // Po wyjsciu do menu m_ownLoad jeszcze chwile wisi, ale nie ma czego oglaszac.
        ctx.ownLoadPending     = m_ownLoad && !(m_loadArrived && m_worldSync.GetCurrentCheckpointName(refl).empty());
        ctx.secondsSinceOwn    = (now - m_ownLoadSentMs) * 0.001;
        ctx.sameAsFollowed     = targetCp == m_followTarget;
        ctx.secondsSinceFollow = (now - m_followStartMs) * 0.001;
        ctx.dead               = m_wasLocalDead && m_localHero;
        switch (sync_policy::AnswerSaveLoad(ctx)) {
            case sync_policy::LoadReply::Ignore:
                O2_LOG_INFO("CoopEngine: zapis partnera '%s' pominiety (wlasne lub to samo ladowanie w toku)", targetCp.c_str());
                return false;
            case sync_policy::LoadReply::Wait:
                QueueCheckpoint(sync);
                return false;
            case sync_policy::LoadReply::Follow:
                return BeginCheckpointTransition(playerCtrl, sync);
        }
    }

    std::string localCp = m_worldSync.GetCurrentCheckpointName(refl);
    if (sync.forceReload == net::CM_LeaveMenu && !localCp.empty()) return false;
    if (!sync_policy::ForcesReload(sync.forceReload) && localCp == targetCp) {
        return BeginCheckpointTransition(playerCtrl, sync);
    }
    // Partner dopiero doszedl do miejsca, ktore my mamy juz za soba. Ladowanie cofneloby nas w fabule.
    if (sync.forceReload == net::CM_Progress && NowMsExact() >= m_placeNearUntilMs &&
        m_worldSync.IsCheckpointAhead(refl, localCp, targetCp)) {
        m_hasDeferredCpSync = false;
        O2_LOG_INFO("CoopEngine: jestem dalej ('%s') niz partner ('%s') -> bez ladowania", localCp.c_str(), targetCp.c_str());
        return false;
    }

    // W Menu Glownym, przy wymuszonym F7 (mode=1) albo zmianie PersistentLevel (np. Crash -> Szkola): laduj od razu!
    bool samePersistent = m_worldSync.AreCheckpointsSamePersistentLevel(refl, localCp, targetCp);
    if (localCp.empty() || sync.forceReload == 1 || !samePersistent) {
        return BeginCheckpointTransition(playerCtrl, sync);
    }

    // Oba gracze w tym samym PersistentLevel (np. przejscie do kaplicy):
    // Jesli partner odszedl daleko (>30m) - bezpiecznie przejdz od razu; jesli jest blisko, daj 4.5s na naturalne dojscie bez ekranu ladowania!
    ue3::FVector partnerPos = (m_hasRemoteState && std::fabs(m_remoteState.posZ - 1985.0f) > 5.0f)
        ? ue3::FVector{ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ }
        : ue3::FVector{ sync.posX, sync.posY, sync.posZ };
    float dist = (std::fabs(partnerPos.Z - 1985.0f) > 5.0f && m_localHero)
        ? m_lastLocalPos.Dist(partnerPos)
        : 99999.0f;

    // Jesli wlasnie ogladamy wspolna cutscenke na tym samym PersistentLevel i to zwykly auto-sync (mode=0),
    // NIE przerywamy jej ekranem ladowania - odraczamy i czekamy na zakonczenie cutscenki!
    if (sync.forceReload == 0 && (m_worldSync.IsPlayerInCinematic(refl, playerCtrl) || m_worldSync.IsCutscenePullActive())) {
        m_deferredCpSync    = sync;
        m_deferredCpTimer   = 4.5f;
        m_hasDeferredCpSync = true;
        O2_LOG_INFO("CoopEngine: gracz w cutscence -> odraczam checkpoint '%s' do jej zakonczenia", targetCp.c_str());
        return false;
    }

    if (dist >= 3000.0f) {
        O2_LOG_INFO("CoopEngine: partner daleko (%.0fm) na nowym checkpoincie '%s' -> bezpieczne przejscie",
                    dist / 100.0f, targetCp.c_str());
        return BeginCheckpointTransition(playerCtrl, sync);
    }

    m_deferredCpSync    = sync;
    m_deferredCpTimer   = 4.5f;
    m_hasDeferredCpSync = true;
    O2_LOG_INFO("CoopEngine: partner blisko (%.0fm) na '%s' -> 4.5s na naturalne dojscie przed reloadem",
                dist / 100.0f, targetCp.c_str());
    return false;
}

void CoopEngine::OnPlayerTick(ue3::UObject* playerCtrl, float deltaTime) {
    auto& refl = ue3::Reflection::Get();
    m_hudDrawnThisFrame = false;
    crashlog::Phase("PlayerTick");

    // Anti-pause hook gdy jestesmy w sesji sieciowej lub Steam Lobby (kluczowe dla testu 2 okien na 1 PC!)
    m_hudMenu.InstallAntiPauseHook();
    m_hudMenu.SetAntiPauseActive(m_net.IsRunning() || m_steam.IsInLobby());

    // Jednorazowa inicjalizacja D3D11Overlay (Awatar Steam + TrueType) i SteamManager na GameThread
    InitSteamAndOverlay();

    // Zawsze pompujemy Steamworks callbacks + Steam P2P IO (nawet podczas ekranu ladowania!)
    m_steam.Tick();
    if (m_net.IsSteamP2P()) {
        m_net.PumpExternalIO();
    }

    // Jesli dinput8.dll wystartowal zanim OLGame.u zaladowalo sie do GObjects, do-rozwiaz symbole przy pierwszym ticku gry
    if (!m_olGameSymbolsReady) {
        refl.ClearCache();
        ResolveHeroAndEngineSymbols();
    }

    // 1. Detekcja zmiany poziomu / nowego PlayerControllera lub nowego OLHero (checkpoint / streaming!)
    if (playerCtrl != m_lastPlayerCtrl) {
        if (m_lastPlayerCtrl) NoteLocalLoad();
        m_lastPlayerCtrl        = playerCtrl;
        m_localHero             = nullptr;
        m_prevHeroObj           = nullptr;
        m_loggedRotSource       = false;
        m_postTravelSettleTimer = std::max(m_postTravelSettleTimer, 1.4f);
        m_overlay.UpdateHead({});
        m_puppet.ResetOnMapChange();
        m_worldSync.ResetOnMapChange();
        O2_LOG_INFO("CoopEngine: nowy PlayerController %p (zaladowano mape/checkpoint)", playerCtrl);
    }

    // Sprawdzamy czy silnik UE3 jest w trakcie przejscia checkpointu / ladowania / czyszczenia streamingu
    // UWAGA: NIE wywolujemy tu m_puppet.ResetOnMapChange()! Zwykly streaming podpoziomow na tym samym
    // PersistentLevel (np. schody w szkole) NIE niszczy puppeta — wyzerowanie wskaznika bez Destroy()
    // zostawialo zamrozony trzeci model Blake'a! Po zakonczeniu streamingu RemotePuppet::Update sprawdzi
    // IsPuppetAliveInSameLevel i zachowa istniejacy model albo czysto go usunie i zespawnuje nowy.
    bool engineTravelling = m_worldSync.IsTravellingOrLoading(refl, playerCtrl);
    if (engineTravelling) {
        if (!m_wasEngineTravelling) {
            m_wasEngineTravelling = true;
            m_worldSync.ResetOnMapChange();
            O2_LOG_INFO("CoopEngine: wykryto przejscie/streaming poziomu -> zamrozenie Co-op do zakonczenia ladowania");
        }
        m_postTravelSettleTimer = 1.4f;
    } else if (m_wasEngineTravelling) {
        m_wasEngineTravelling = false;
        m_postTravelSettleTimer = std::max(m_postTravelSettleTimer, 1.4f);
        O2_LOG_INFO("CoopEngine: przejscie/ladowanie zakonczone -> 1.4s stabilizacji przed wznowieniem Co-op");
    }
    if (m_travelLockTimer > 0.0f) m_travelLockTimer -= deltaTime;

    bool frozenForTravel = engineTravelling || (m_travelLockTimer > 0.0f);
    m_isTravellingNow.store(frozenForTravel, std::memory_order_release);

    if (frozenForTravel) {
        // Never replay microphone buffers recorded while tick processing is suspended.
        m_voice.Shutdown();
        m_net.DrainIncomingVoice();
        // Chowamy wizytowke i glowe 3D DX11 podczas ekranu ladowania
        m_overlay.UpdateNameplate(NameplateOverlayData{});
        m_overlay.UpdateHead(Head3DOverlayData{});
        // Podczas ladowania NIE dotykamy OLHero, RemotePuppet, WorldSync ani HUD Canvas;
        // opróżniamy tylko kolejki sieciowe z przestarzalych pakietow drzwi/AI, zachowujac czat i najnowszy checkpoint!
        if (m_net.IsConnected()) {
            // Keep the handshake queued until UE3 can safely process it.
            auto relBatch = m_net.DrainIncomingReliable(net::DrainMode::DuringTravel);
            for (const auto& msg : relBatch) {
                if (msg.type == net::PacketType::ChatMessage && msg.payload.size() == sizeof(net::PacketChatMessage)) {
                    net::PacketChatMessage cm{};
                    std::memcpy(&cm, msg.payload.data(), sizeof(cm));
                    m_hudMenu.AddChatLine(cm.sender, cm.text);
                } else if (msg.type == net::PacketType::MapCheckpointSync && msg.payload.size() == sizeof(net::PacketMapCheckpointSync)) {
                    net::PacketMapCheckpointSync sync{};
                    std::memcpy(&sync, msg.payload.data(), sizeof(sync));
                    if (sync.checkpointName[0] != '\0') m_partnerCheckpoint = sync.checkpointName;
                    if (!m_net.IsHost() || sync_policy::HostAccepts(sync.forceReload)) QueueCheckpoint(sync);
                } else if (msg.type == net::PacketType::WorldResync && msg.payload.size() == sizeof(net::PacketWorldResync)) {
                    net::PacketWorldResync rs{};
                    std::memcpy(&rs, msg.payload.data(), sizeof(rs));
                    m_worldSync.OnResyncPacket(refl, m_net, rs, true);
                } else if (msg.type == net::PacketType::CutsceneSync && msg.payload.size() == sizeof(net::PacketCutsceneSync)) {
                    HoldCutscene(msg.payload.data());
                } else if (msg.type == net::PacketType::SubtitleSync && msg.payload.size() == sizeof(net::PacketSubtitleSync)) {
                    net::PacketSubtitleSync ev{};
                    std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                    HoldSubtitle(ev);
                } else if (msg.type == net::PacketType::ItemGift && msg.payload.size() == sizeof(net::PacketItemGift)) {
                    net::PacketItemGift gift{};
                    std::memcpy(&gift, msg.payload.data(), sizeof(gift));
                    HandleItemGift(gift, true);
                }
            }
            net::PacketAISnapshot discardAi{};
            while (m_net.TryGetAISnapshot(discardAi)) {}
            net::PacketPlayerState latestRem{};
            if (m_net.TryGetRemotePlayerState(latestRem)) {
                m_remoteState    = latestRem;
                m_hasRemoteState = true;
            }
        }
        return;
    }

    // Odczyt aktualnego OLHero (walidowany przez GObjects + !bDeleteMe + !bPendingDelete)
    ue3::UObject* hero = nullptr;
    if (m_pcHeroPawnOff >= 0) refl.ReadAt(playerCtrl, m_pcHeroPawnOff, hero);
    if (!hero && m_pcPawnOff >= 0) refl.ReadAt(playerCtrl, m_pcPawnOff, hero);
    m_localHero = (hero && m_worldSync.IsActorAliveAndSafe(refl, hero, 0x200)) ? hero : nullptr;

    if (m_localHero) {
        ue3::UObject* curHeroOuter = refl.GetOuter(m_localHero);
        bool heroChanged  = (m_localHero != m_prevHeroObj);
        bool levelChanged = (m_prevHeroOuter != nullptr && curHeroOuter != nullptr && curHeroOuter != m_prevHeroOuter);
        if (heroChanged || levelChanged) {
            bool hadPrev = (m_prevHeroObj != nullptr);
            m_prevHeroObj   = m_localHero;
            m_prevHeroOuter = curHeroOuter;
            NoteLocalLoad();
            m_loadArrived = true;
            if (hadPrev) {
                bool sameLevel = m_puppet.IsAliveInLevel(refl, m_localHero);
                m_overlay.UpdateHead({});
                m_puppet.DestroyPuppet(refl, m_origPE, sameLevel);
                m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
                m_worldSync.ResetOnMapChange();
                m_loggedRotSource       = false;
                m_postTravelSettleTimer = std::max(m_postTravelSettleTimer, 1.4f);
                O2_LOG_INFO("CoopEngine: wykryto zmiane %s (%p, sameLevel=%d -> czysty Destroy+Reset Puppet+WorldSync)",
                            levelChanged ? "poziomu (seamless)" : "OLHero",
                            m_localHero, sameLevel ? 1 : 0);
            }
        } else if (!m_prevHeroOuter && curHeroOuter) {
            m_prevHeroOuter = curHeroOuter;
        }
    }

    // Ochrona przed muzyka z Menu Glownego grajaca po wejsciu do gry (np. przy auto-syncu z Menu Glownego):
    // Gdy wykryjemy przejscie z Menu (cp=="") do aktywnego checkpointu, dodatkowo wysylamy menu.HOME_MENU_OUT.
    m_menuAudioCheckTimer -= deltaTime;
    if (m_menuAudioCheckTimer <= 0.0f) {
        m_menuAudioCheckTimer = 0.45f;
        std::string curCp = m_worldSync.GetCurrentCheckpointName(refl);
        // Reconnects and LAN searches are answered without the game thread, so keep their data current.
        if (m_net.IsRunning()) m_net.SetHandshake(MakeHandshake());
        m_shownRttMs = m_net.IsConnected() ? m_net.RttMs() : -1;
        m_shownLoss  = m_net.LossPercent();
        if (m_hudMenu.IsMenuOpen() && m_net.IsRunning() && m_net.IsHost() && !m_net.IsSteamP2P())
            m_localAddresses = net::LocalAddresses();
        if (curCp.empty()) {
            m_wasInMainMenu = true;
        } else if (m_wasInMainMenu && m_localHero) {
            m_wasInMainMenu = false;
            m_worldSync.StopMainMenuMusic(refl, m_origPE, playerCtrl, false);
        }
    }

    // Aktualizacja kamery gracza (odswiezana takze bezposrednio w PostRender dla ZERO laga glowy 3D!)
    RefreshLiveCamera(refl, playerCtrl);

    // Aktualizacja stanu lokalnego noktowizora co klatke (natychmiastowa zmiana shadera IR glowy 3D!)
    m_localCamRaised   = false;
    m_localNightVision = false;
    if (m_localHero) {
        uint8_t camMode = 0, camState = 0;
        bool camDesired = false;
        if (m_heroCamModeOff >= 0)  refl.ReadAt(m_localHero, m_heroCamModeOff, camMode);
        if (m_heroCamStateOff >= 0) refl.ReadAt(m_localHero, m_heroCamStateOff, camState);
        if (m_propCamDesired)       refl.ReadBoolProperty(m_localHero, m_propCamDesired, camDesired);
        const bool active = camState == m_camActive || camState == m_camReloadActive;
        const bool inactive = camState == m_camInactive || camState == m_camReloadInactive;
        m_localCamRaised = camDesired || active || (!inactive && camState > 0);
        const bool nv = camMode == m_camNight || camMode == m_camPoweredNight ||
                        (m_camNight < 0 && m_camPoweredNight < 0 && camMode > 0);
        // A stored IR mode can outlive the camera being lowered.
        m_localNightVision = nv && (m_camActive >= 0 ? active : m_localCamRaised);
    }

    // Opcjonalny testowy auto-load jednego lub sekwencji checkpointow (O2COOP_AUTOLOAD_CP=cp1,cp2,...)
    if (m_autoCpIndex < m_autoLoadCps.size() && m_net.IsConnected() && m_postTravelSettleTimer <= 0.0f) {
        bool allowThisRole = (m_autoLoadCps.size() == 1) || m_net.IsHost();
        if (allowThisRole) {
            m_autoCpDelay -= deltaTime;
            if (m_autoCpDelay <= 0.0f) {
                std::string nextCp = m_autoLoadCps[m_autoCpIndex++];
                m_autoCpDelay = 11.0f;
                m_overlay.UpdateHead({});
                m_puppet.DestroyPuppet(refl, m_origPE, true);
                m_worldSync.ResetOnMapChange();
                if (m_worldSync.LoadCheckpointLocal(refl, m_origPE, playerCtrl, nextCp)) {
                    m_isTravellingNow.store(true, std::memory_order_release);
                    m_travelLockTimer       = 2.0f;
                    m_postTravelSettleTimer = 1.5f;
                    return;
                }
            }
        }
    }

    // 2. Obsluga klawiszy Menu (F1), Czatu (T), Teleportu (F6), Syncu (F7) + Steam Lobby
    HudMenuCallbacks cb{};
    cb.onSteamCreateLobby = [&]() {
        if (!m_steam.IsReady()) {
            m_hudMenu.ShowToast(Tr("Steam niedostepny - uruchom gre ze Steama!", "Steam is not available. Start the game through Steam!"), 4.5f);
            return;
        }
        if (m_steam.IsInLobby()) {
            m_hudMenu.ShowToast(Tr("Steam Lobby juz aktywne! Uzyj Opcji 2 lub 3 aby zaprosic kolege", "You already have a Steam lobby. Invite a friend from the menu."), 4.5f);
            return;
        }
        ResetPartnerSession();
        m_net.Stop();
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
        m_worldSync.ResetOnMapChange();
        if (m_steam.CreateLobby(2)) {
            m_hudMenu.ShowToast(Tr("Tworzenie Steam Lobby (FriendsOnly)...", "Creating a Steam lobby (friends only)..."), 3.5f);
        } else {
            m_hudMenu.ShowToast(Tr("Blad wywolania Steam CreateLobby", "Steam could not create the lobby"), 4.0f);
        }
    };
    cb.onSteamInviteOverlay = [&]() {
        if (!m_steam.IsReady()) {
            m_hudMenu.ShowToast(Tr("Steam niedostepny - uruchom gre ze Steama!", "Steam is not available. Start the game through Steam!"), 4.5f);
            return;
        }
        if (!m_steam.IsInLobby()) {
            m_pendingOpenInviteOverlay = true;
            ResetPartnerSession();
            m_net.Stop();
            m_overlay.UpdateHead({});
            m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
            m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
            m_worldSync.ResetOnMapChange();
            if (m_steam.CreateLobby(2)) {
                m_hudMenu.ShowToast(Tr("Tworzenie Lobby i otwieranie nakladki Steam...", "Creating a lobby and opening the Steam overlay..."), 4.0f);
            }
            return;
        }
        if (!m_steam.OpenInviteOverlay()) {
            m_hudMenu.ShowToast(Tr("Nakladka Steam jest wylaczona. Zapros znajomego z listy w menu.", "The Steam overlay is disabled. Invite a friend from the list in the menu."), 5.0f);
        }
    };
    cb.onSteamInviteFriend = [&](uint64_t friendSteamId) {
        if (!m_steam.IsReady() || friendSteamId == 0) return;
        if (!m_steam.IsInLobby()) {
            m_pendingInviteFriendId = friendSteamId;
            ResetPartnerSession();
            m_net.Stop();
            m_overlay.UpdateHead({});
            m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
            m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
            m_worldSync.ResetOnMapChange();
            if (m_steam.CreateLobby(2)) {
                m_hudMenu.ShowToast(Tr("Tworzenie Lobby i wysylanie zaproszenia...", "Creating a lobby and sending the invite..."), 4.0f);
            }
            return;
        }
        if (m_steam.InviteFriend(friendSteamId)) {
            m_hudMenu.ShowToast(Tr("Zaproszono znajomego Steam: ", "Invited Steam friend: ") + m_steam.GetFriendName(friendSteamId), 4.5f);
        } else {
            m_hudMenu.ShowToast(Tr("Nie udalo sie wyslac zaproszenia Steam", "Could not send the Steam invite"), 4.0f);
        }
    };
    cb.onSteamJoinLobby = [&](uint64_t lobbyId) {
        if (!m_steam.IsReady() || lobbyId == 0) return;
        ResetPartnerSession();
        m_net.Stop();
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
        m_worldSync.ResetOnMapChange();
        if (m_steam.JoinLobby(lobbyId)) {
            m_hudMenu.ShowToast(Tr("Dolaczanie do Steam Lobby znajomego...", "Joining your friend's Steam lobby..."), 4.0f);
        } else {
            m_hudMenu.ShowToast(Tr("Blad dolaczania do Steam Lobby", "Could not join the Steam lobby"), 4.0f);
        }
    };
    cb.onSteamRefreshFriends = [&]() {
        if (m_steam.IsReady()) {
            m_cachedSteamFriends = m_steam.GetOnlineFriends();
        } else {
            m_cachedSteamFriends.clear();
        }
    };
    cb.onStartHost = [&]() {
        m_steam.LeaveLobby();
        ResetPartnerSession();
        m_partnerSteamId = 0;
        m_partnerAvatarLoaded = false;
        m_overlay.ClearPartnerAvatar();
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
        m_worldSync.ResetOnMapChange();
        if (m_net.StartHost(m_cfg.port)) {
            m_net.SetHandshake(MakeHandshake());
            m_hudMenu.ShowToast(Tr("Host UDP uruchomiony na porcie ", "Hosting on UDP port ") + std::to_string(m_cfg.port));
        } else {
            m_hudMenu.ShowToast(Tr("Blad startu Hosta UDP (port zajety?)", "Could not start hosting (is the port in use?)"));
        }
    };
    cb.onJoinHost = [&]() {
        m_steam.LeaveLobby();
        ResetPartnerSession();
        m_partnerSteamId = 0;
        m_partnerAvatarLoaded = false;
        m_overlay.ClearPartnerAvatar();
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_puppet.PurgeOrphanActors(refl, m_origPE, m_localHero, true);
        m_worldSync.ResetOnMapChange();
        if (m_net.StartClient(m_cfg.hostIp, m_cfg.port)) {
            SendHandshake();
            m_hudMenu.ShowToast(Tr("Laczenie z ", "Connecting to ") + m_cfg.hostIp + ":" + std::to_string(m_cfg.port) + "...");
        } else {
            m_hudMenu.ShowToast(Tr("Nieprawidlowy adres IPv4: ", "Invalid IPv4 address: ") + m_cfg.hostIp);
        }
    };
    cb.onDisconnect = [&]() {
        m_steam.LeaveLobby();
        m_net.Stop();
        ResetPartnerSession();
        m_partnerSteamId      = 0;
        m_partnerAvatarLoaded = false;
        m_overlay.ClearPartnerAvatar();
        m_overlay.UpdateNameplate(NameplateOverlayData{});
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_worldSync.ResetOnMapChange();
        m_hudMenu.ShowToast(Tr("Rozlaczono sesje Co-op i opuszczono Lobby", "Co-op session ended"));
    };
    cb.onTeleportToPartner = [&]() {
        if (!m_net.IsConnected() || !m_hasRemoteState || !m_localHero) {
            m_hudMenu.ShowToast(Tr("Brak pozycji partnera do teleportacji", "Your partner's position is not known yet"));
            return;
        }
        if (IsPartnerOnOtherMap(refl)) {
            m_hudMenu.ShowToast(Tr("Partner jest na innej mapie! Nacisnij [F7] aby zsynchronizowac etap.", "Your partner is on another map! Press [F7] to sync the chapter."), 5.0f);
            return;
        }
        if (TeleportLocalHeroNear({ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ })) {
            m_hudMenu.ShowToast(Tr("Teleportowano obok partnera (", "Teleported next to your partner (") + m_partnerName + ")");
        } else {
            m_hudMenu.ShowToast(Tr("Nie udalo sie przeteleportowac (partner w Menu?)", "Could not teleport (is your partner in the menu?)"));
        }
    };
    cb.onSummonPartner = [&]() {
        if (!m_net.IsConnected() || !m_localHero) {
            m_hudMenu.ShowToast(Tr("Najpierw polacz sie i wejdz do gry!", "Connect and enter the game first!"));
            return;
        }
        ue3::FVector myPos = m_lastLocalPos;
        if (m_actorLocOff >= 0) refl.ReadAt(m_localHero, m_actorLocOff, myPos);
        if (std::fabs(myPos.Z - 1985.0f) < 5.0f) {
            m_hudMenu.ShowToast(Tr("Wejdz do gry przed przywolaniem partnera!", "Enter the game before summoning your partner!"));
            return;
        }
        if (IsPartnerOnOtherMap(refl)) {
            m_hudMenu.ShowToast(Tr("Partner jest na innej mapie! Nacisnij [F7] aby zsynchronizowac etap.", "Your partner is on another map! Press [F7] to sync the chapter."), 5.0f);
            return;
        }
        net::PacketTeleportSync tp{};
        tp.posX   = myPos.X;
        tp.posY   = myPos.Y;
        tp.posZ   = myPos.Z;
        tp.yawURU = ue3::PackAngleURU(m_hasCamera ? m_camRot.Yaw : 0);
        tp.reason = 1; // Przywolanie przez partnera [F8]
        m_net.QueueReliable(net::PacketType::TeleportSync, &tp, sizeof(tp));
        m_hudMenu.ShowToast(Tr("Przywolano partnera (", "Summoned your partner (") + m_partnerName + Tr(") do siebie!", ")!"));
        O2_LOG_INFO("CoopEngine: [TX SUMMON F8] wyslano prosbe o teleport partnera na (%.0f,%.0f,%.0f)",
                    tp.posX, tp.posY, tp.posZ);
    };
    cb.onForceSyncMap = [&]() {
        if (!m_net.IsConnected()) {
            m_hudMenu.ShowToast(Tr("Najpierw polacz sie z partnerem (F1)", "Connect with a partner first (F1)"));
            return;
        }
        if (m_net.IsHost()) {
            m_worldSync.RequestCheckpointSyncFromHost(refl, m_net, m_localHero, 1);
            m_hudMenu.ShowToast(Tr("Wyslano wymuszona synchronizacje checkpointu do Klienta", "Sent your chapter to the client"));
        } else {
            m_placeNearUntilMs = NowMsExact() + 30000.0;
            SendHandshake();
            m_hudMenu.ShowToast(Tr("Poproszono Hosta o synchronizacje checkpointu", "Asked the host to sync the chapter"));
        }
    };
    cb.onSearchLan = [&]() {
        if (m_net.IsRunning() || m_steam.IsInLobby()) return;
        std::vector<net::HostAddress> known;
        for (const auto& h : m_cfg.recentHosts) known.push_back({ h.ip, h.port });
        m_lan.Start(m_cfg.port, 1500, std::move(known));
    };
    cb.onPing     = [&]() { PlacePing(); };
    cb.onGiveItem = [&](int item) { GiveItem(item); };
    cb.onSaveConfig = [&]() {
        if (!m_cfg.Save(m_iniPath)) m_hudMenu.ShowToast(Tr("Nie udalo sie zapisac ustawien Co-op.", "Could not save the Co-op settings."), 3.5f);
    };
    cb.onSendChat = [&](const std::string& line) {
        m_hudMenu.AddChatLine(m_cfg.playerName, line);
        if (m_net.IsConnected()) {
            net::PacketChatMessage cm{};
            text::CopyUtf8(cm.sender, m_cfg.playerName);
            text::CopyUtf8(cm.text, line);
            m_net.QueueReliable(net::PacketType::ChatMessage, &cm, sizeof(cm));
        }
    };

    m_hudMenu.PollInput(m_cfg, cb, [&] { return BuildHudSnapshot(); }, deltaTime);
    if (std::vector<net::LanHost> found; m_lan.TakeResults(found)) m_lanHosts = std::move(found);
    for (auto& marker : m_markers) marker.ttlSec = std::max(0.0f, marker.ttlSec - deltaTime);

    // 3. Reakcja na polaczenie / rozlaczenie
    // Zerwanie i powrot moga zmiescic sie w jednej klatce lub w ekranie ladowania, wiec liczy sie numer lacza.
    const uint32_t linkEpoch = m_net.LinkEpoch();
    const bool     connected = m_net.IsConnected();
    const auto     notice    = m_net.TakeNotice();
    ShowLinkNotice(notice);
    if (m_wasConnected && (!connected || linkEpoch != m_linkEpoch)) {
        if (!connected && notice == net::LinkNotice::None && m_net.IsRunning()) m_hudMenu.ShowToast(Tr("Utracono polaczenie z partnerem.", "Lost connection to your partner."));
        ResetPartnerSession();
        // Everyone except a UDP host has the handshake of the next link already queued by the transport.
        m_sentHandshake = !m_net.IsHost() || m_net.IsSteamP2P();
        m_partnerAvatarLoaded = false;
        m_overlay.UpdateNameplate(NameplateOverlayData{});
        m_overlay.UpdateHead({});
        m_puppet.DestroyPuppet(refl, m_origPE, m_puppet.IsAliveInLevel(refl, m_localHero));
        m_wasConnected = false;
    }
    if (connected && !m_wasConnected) {
        m_hudMenu.ShowToast(Tr("Polaczono z partnerem!", "Connected to your partner!"));
        if (!m_sentHandshake) SendHandshake();
        m_linkEpoch = linkEpoch;
        m_placeNearUntilMs = m_net.IsHost() ? -1.0e9 : NowMsExact() + 30000.0;
        m_worldSync.BeginResyncSession(m_net.IsHost());
    }
    m_wasConnected = connected;

    // 3D Proximity Voice Chat (bezpiecznie zamyka mikrofon po rozlaczeniu)
    net::PacketPlayerState speaker{};
    const bool freshSpeaker = connected && m_net.TryGetRemotePlayerState(speaker, 750);
    m_voice.Tick(m_cfg, m_net, m_hasCamera, m_camLoc, m_camRot,
                 freshSpeaker, speaker, m_hudMenu.IsInputBlocked(), deltaTime);

    if (!connected) {
        m_overlay.UpdateNameplate(NameplateOverlayData{});
        m_overlay.UpdateHead(Head3DOverlayData{});
        return;
    }

    // Okresowe ponawianie pobrania awatara Steam partnera az do jego pobrania przez klienta Steam
    if (!m_partnerAvatarLoaded && m_steam.IsReady()) {
        m_avatarRetryTimer -= deltaTime;
        if (m_avatarRetryTimer <= 0.0f) {
            m_avatarRetryTimer = 0.75f;
            TryRefreshPartnerAvatar(false);
        }
    }

    // 4. Przetwarzanie pakietow Reliable (Handshake, Drzwi, Checkpoint, Teleport, Chat)
    const auto epoch = m_worldSync.MapEpoch();
    const auto worldChanged = [&] {
        return epoch != m_worldSync.MapEpoch() || m_isTravellingNow.load(std::memory_order_acquire) ||
               m_lastPlayerCtrl != playerCtrl || !m_worldSync.IsActorAliveAndSafe(refl, playerCtrl, 0x200);
    };
    // Starsze pakiety ida pierwsze, zeby nie nadpisaly nowszego napisu z tej klatki.
    ApplyHeldStoryPackets(refl, playerCtrl);
    if (worldChanged()) return;

    auto relBatch = m_net.DrainIncomingReliable();
    for (const auto& msg : relBatch) {
        if (worldChanged()) return;
        if (msg.type == net::PacketType::Handshake && msg.payload.size() == sizeof(net::PacketHandshake)) {
            net::PacketHandshake hs{};
            std::memcpy(&hs, msg.payload.data(), sizeof(hs));
            if (hs.playerName[0] != '\0') m_partnerName = hs.playerName;
            if (hs.checkpointName[0] != '\0') m_partnerCheckpoint = hs.checkpointName;
            if (!m_net.IsSteamP2P() && hs.steamId != 0 && hs.steamId != m_partnerSteamId) {
                m_partnerSteamId      = hs.steamId;
                m_partnerAvatarLoaded = false;
                TryRefreshPartnerAvatar(true);
            } else if (!m_partnerAvatarLoaded) {
                TryRefreshPartnerAvatar(true);
            }
            O2_LOG_INFO("CoopEngine: handshake od '%s' (isHost=%u, steamId=%llu, cp='%s')",
                        m_partnerName.c_str(), hs.isHost,
                        static_cast<unsigned long long>(hs.steamId), hs.checkpointName);
            if (m_announcedEpoch != m_linkEpoch) {
                m_announcedEpoch = m_linkEpoch;
                m_hudMenu.AddChatLine("SYSTEM", m_partnerName + Tr(" dolaczyl do gry.", " joined the game."));
                if (!m_net.IsHost() && !m_net.IsSteamP2P() && !m_envNameOverridden) {
                    m_cfg.RememberHost(m_partnerName, m_cfg.hostIp, m_cfg.port);
                    m_cfg.Save(m_iniPath);
                }
            }
            if (m_net.IsHost()) {
                if (!m_sentHandshake) SendHandshake();
                if (m_cfg.autoSyncCheckpoint && !m_hasQueuedPostTravelCp) {
                    std::string hostCp = m_worldSync.GetCurrentCheckpointName(refl);
                    if (!hostCp.empty()) {
                        m_worldSync.RequestCheckpointSyncFromHost(refl, m_net, m_localHero, 0);
                    } else if (hs.checkpointName[0] != '\0') {
                        // Jesli Host siedzi w Menu a Klient jest juz w grze -> dolacz Hosta do tego checkpointu!
                        net::PacketMapCheckpointSync pull{};
                        text::CopyUtf8(pull.checkpointName, hs.checkpointName);
                        pull.forceReload = 2;
                        if (BeginCheckpointTransition(playerCtrl, pull)) return;
                    }
                }
            } else if (m_cfg.autoSyncCheckpoint && !m_hasQueuedPostTravelCp && hs.checkpointName[0] != '\0') {
                // Klient otrzymal handshake od Hosta, ktory juz jest na checkpoincie
                net::PacketMapCheckpointSync pull{};
                text::CopyUtf8(pull.checkpointName, hs.checkpointName);
                pull.forceReload = 0;
                if (HandleIncomingCheckpointSync(playerCtrl, pull)) return;
            }
        } else if (msg.type == net::PacketType::DoorEvent && msg.payload.size() == sizeof(net::PacketDoorEvent)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketDoorEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteDoorEvent(refl, m_origPE, m_localHero, ev);
            }
        } else if (msg.type == net::PacketType::WindowEvent && msg.payload.size() == sizeof(net::PacketWindowEvent)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketWindowEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteWindowEvent(refl, m_origPE, m_localHero, ev);
            }
        } else if (msg.type == net::PacketType::HidePropEvent && msg.payload.size() == sizeof(net::PacketHidePropEvent)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketHidePropEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteHidePropEvent(refl, m_origPE, ev);
            }
        } else if (msg.type == net::PacketType::PushableEvent && msg.payload.size() == sizeof(net::PacketPushableEvent)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketPushableEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemotePushableEvent(refl, m_origPE, ev);
            }
        } else if (msg.type == net::PacketType::WorldObjectEvent && msg.payload.size() == sizeof(net::PacketWorldObjectEvent)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketWorldObjectEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteWorldObjectEvent(refl, m_origPE, ev);
            }
        } else if (msg.type == net::PacketType::AIEvent && msg.payload.size() == sizeof(net::PacketAIEvent)) {
            if (m_cfg.syncEnemies && m_postTravelSettleTimer <= 0.0f) {
                net::PacketAIEvent ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteAIEvent(refl, m_origPE, m_net.IsHost(), m_localHero, ev);
            }
        } else if (msg.type == net::PacketType::CutsceneSync && msg.payload.size() == sizeof(net::PacketCutsceneSync)) {
            HoldCutscene(msg.payload.data());
        } else if (msg.type == net::PacketType::SubtitleSync && msg.payload.size() == sizeof(net::PacketSubtitleSync)) {
            net::PacketSubtitleSync ev{};
            std::memcpy(&ev, msg.payload.data(), sizeof(ev));
            if (m_postTravelSettleTimer <= 0.0f) m_worldSync.ApplyRemoteSubtitleSync(refl, m_origPE, playerCtrl, ev);
            else                                 HoldSubtitle(ev);
        } else if (msg.type == net::PacketType::MusicSync && msg.payload.size() == sizeof(net::PacketMusicSync)) {
            if (!m_net.IsHost() && m_postTravelSettleTimer <= 0.0f) {
                net::PacketMusicSync ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteMusicSync(refl, m_origPE, playerCtrl, ev);
            }
        } else if (msg.type == net::PacketType::KismetSync && msg.payload.size() == sizeof(net::PacketKismetSync)) {
            if (m_cfg.syncDoors && m_postTravelSettleTimer <= 0.0f) {
                net::PacketKismetSync ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                if (m_net.IsHost() && ev.kind == net::KismetSyncKind::MatineeStart) continue;
                m_worldSync.ApplyRemoteKismetSync(refl, m_origPE, playerCtrl, m_localHero, ev);
            }
        } else if (msg.type == net::PacketType::ArrowSync && msg.payload.size() == sizeof(net::PacketArrowSync)) {
            if (m_cfg.syncEnemies && !m_net.IsHost() && m_postTravelSettleTimer <= 0.0f) {
                net::PacketArrowSync ev{};
                std::memcpy(&ev, msg.payload.data(), sizeof(ev));
                m_worldSync.ApplyRemoteArrowSync(refl, m_origPE, ev);
            }
        } else if (msg.type == net::PacketType::MapCheckpointSync && msg.payload.size() == sizeof(net::PacketMapCheckpointSync)) {
            net::PacketMapCheckpointSync sync{};
            std::memcpy(&sync, msg.payload.data(), sizeof(sync));
            if (sync.checkpointName[0] != '\0') m_partnerCheckpoint = sync.checkpointName;
            if (m_cfg.autoSyncCheckpoint && HandleIncomingCheckpointSync(playerCtrl, sync)) return;
        } else if (msg.type == net::PacketType::TeleportSync && msg.payload.size() == sizeof(net::PacketTeleportSync)) {
            net::PacketTeleportSync tp{};
            std::memcpy(&tp, msg.payload.data(), sizeof(tp));
            if (!std::isfinite(tp.posX) || !std::isfinite(tp.posY) || !std::isfinite(tp.posZ)) continue;
            if (IsPartnerOnOtherMap(refl)) {
                m_hudMenu.ShowToast(m_partnerName + Tr(" Cie wola, ale jest na innej mapie. Nacisnij [F7].", " is calling you, but is on another map. Press [F7]."), 5.0f);
            } else if (m_worldSync.IsPlayerInCinematic(refl, playerCtrl) || m_wasLocalDead) {
                m_hudMenu.ShowToast(m_partnerName + Tr(" Cie wola. Nacisnij [F6], gdy bedziesz mogl isc.", " is calling you. Press [F6] when you can go."), 5.0f);
            } else if (TeleportLocalHeroNear({ tp.posX, tp.posY, tp.posZ })) {
                m_hudMenu.ShowToast("Partner (" + m_partnerName + Tr(") przywolal Cie do siebie!", ") summoned you!"), 3.5f);
            }
        } else if (msg.type == net::PacketType::ChatMessage && msg.payload.size() == sizeof(net::PacketChatMessage)) {
            net::PacketChatMessage cm{};
            std::memcpy(&cm, msg.payload.data(), sizeof(cm));
            m_hudMenu.AddChatLine(cm.sender, cm.text);
        } else if (msg.type == net::PacketType::WorldResync && msg.payload.size() == sizeof(net::PacketWorldResync)) {
            net::PacketWorldResync rs{};
            std::memcpy(&rs, msg.payload.data(), sizeof(rs));
            m_worldSync.OnResyncPacket(refl, m_net, rs, !m_cfg.syncDoors || m_postTravelSettleTimer > 0.0f);
        } else if (msg.type == net::PacketType::PingMarker && msg.payload.size() == sizeof(net::PacketPingMarker)) {
            net::PacketPingMarker pm{};
            std::memcpy(&pm, msg.payload.data(), sizeof(pm));
            if (std::isfinite(pm.posX) && std::isfinite(pm.posY) && std::isfinite(pm.posZ))
                m_markers[0] = { { pm.posX, pm.posY, pm.posZ }, kMarkerSeconds };
        } else if (msg.type == net::PacketType::ItemGift && msg.payload.size() == sizeof(net::PacketItemGift)) {
            net::PacketItemGift gift{};
            std::memcpy(&gift, msg.payload.data(), sizeof(gift));
            HandleItemGift(gift, m_postTravelSettleTimer > 0.0f);
        }
    }

    if (worldChanged()) return;

    for (const auto& sample : m_net.DrainRemotePlayerStates()) m_motion.Push(sample.state, sample.receivedMs);

    // Jesli w trakcie poprzedniego ladowania dotarl jeszcze nowszy checkpoint od Hosta -> odpal po stabilizacji
    if (m_hasQueuedPostTravelCp && m_postTravelSettleTimer <= 0.0f) {
        net::PacketMapCheckpointSync q = m_queuedPostTravelCp;
        m_hasQueuedPostTravelCp = false;
        if (HandleIncomingCheckpointSync(playerCtrl, q)) return;
    }

    // Obsluga odroczonego przejscia (4.5s grace period gdy partner byl blisko lub gracz oglada cutscenke!)
    if (m_hasDeferredCpSync) {
        std::string curLocalCp = m_worldSync.GetCurrentCheckpointName(refl);
        if (curLocalCp == m_deferredCpSync.checkpointName) {
            m_hasDeferredCpSync = false;
            O2_LOG_INFO("CoopEngine: gracz sam dotarl do checkpointu '%s' -> brak ekranu ladowania!", curLocalCp.c_str());
        } else if (curLocalCp.empty()) {
            m_hasDeferredCpSync = false; // wrocil do menu, wiec stare przejscie go nie dotyczy
        } else if (m_worldSync.IsPlayerInCinematic(refl, playerCtrl) || m_worldSync.IsCutscenePullActive()) {
            // Pauzujemy odliczanie podczas cutscenki, zeby nie przerwac jej w polowie!
            if (m_deferredCpTimer < 2.5f) m_deferredCpTimer = 2.5f;
        } else {
            m_deferredCpTimer -= deltaTime;
            if (m_deferredCpTimer <= 0.0f) {
                net::PacketMapCheckpointSync d = m_deferredCpSync;
                m_hasDeferredCpSync = false;
                const bool behind = NowMsExact() < m_placeNearUntilMs ||
                                    !m_worldSync.IsCheckpointAhead(refl, curLocalCp, d.checkpointName);
                if (behind && BeginCheckpointTransition(playerCtrl, d)) return;
            }
        }
    }

    // 5. Wysylka stanu lokalnego Blake'a (45 Hz dla blyskawicznej reakcji obrotu myszka) + detekcja Co-op Respawn
    constexpr float kSendInterval = 1.0f / 45.0f;
    m_sendAccum += deltaTime;
    if (m_localHero && m_sendAccum >= kSendInterval) {
        // Reszta przechodzi dalej. Zerowanie dawaloby przy 60 FPS tylko 30 stanow na sekunde zamiast 45.
        m_sendAccum = std::min(m_sendAccum - kSendInterval, kSendInterval);
        net::PacketPlayerState localPkt{};
        ReadLocalHeroState(m_localHero, localPkt);
        if (m_postTravelSettleTimer <= 0.f && !m_worldSync.IsPlayerInCinematic(refl, playerCtrl))
            m_worldSync.CaptureStep(refl, m_localHero, localPkt);
        m_net.QueueLocalPlayerState(localPkt);

        bool isDeadNow = (localPkt.moveFlags & net::MF_Dead) != 0;
        if (m_wasLocalDead && !isDeadNow && m_cfg.autoRespawnNearPartner && m_hasRemoteState &&
            !(m_remoteState.moveFlags & net::MF_Dead)) {
            m_postRespawnWait = 0.8f;
        }
        m_wasLocalDead = isDeadNow;
    }

    // Odliczamy dopiero po ustaniu ladowania. Poziom wokol partnera moze sie jeszcze wczytywac i nie miec podlogi.
    if (m_postRespawnWait > 0.0f && m_postTravelSettleTimer <= 0.0f) {
        m_postRespawnWait -= deltaTime;
        if (m_postRespawnWait <= 0.0f && m_localHero && m_hasRemoteState && !(m_remoteState.moveFlags & net::MF_Dead) &&
            !IsPartnerOnOtherMap(refl) &&
            TeleportLocalHeroNear({ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ })) {
            m_hudMenu.ShowToast(Tr("Co-op Respawn obok partnera!", "Respawned next to your partner!"));
        }
    }

    // Stabilizacja po wczytaniu mapy/etapu zanim zespawnujemy Blake'a i zaczniemy skanowac drzwi/AI
    if (m_postTravelSettleTimer > 0.0f) {
        m_postTravelSettleTimer -= deltaTime;
        net::PacketPlayerState latestRem{};
        if (m_net.TryGetRemotePlayerState(latestRem)) {
            m_remoteState    = latestRem;
            m_hasRemoteState = true;
        }
        return;
    }

    ApplyItemRefunds();
    if (m_localHero) FinishLoad(refl);

    // Automatyczny teleport obok partnera natychmiast po zakonczeniu ladowania jego checkpointu!
    if (m_pendingTeleportToPartner) {
        m_pendingTeleportTimeout -= deltaTime;
        if (m_pendingTeleportTimeout <= 0.0f) {
            m_pendingTeleportToPartner = false;
        } else if (m_localHero && m_worldSync.GetCurrentCheckpointName(refl) == m_pendingTargetCp) {
            m_pendingTeleportDelay -= deltaTime;
            if (m_pendingTeleportDelay <= 0.0f) {
                ue3::FVector targetPos = (m_hasRemoteState && std::fabs(m_remoteState.posZ - 1985.0f) > 5.0f)
                    ? ue3::FVector{ m_remoteState.posX, m_remoteState.posY, m_remoteState.posZ }
                    : m_pendingSyncPos;
                if (std::fabs(targetPos.Z - 1985.0f) > 5.0f &&
                    (std::fabs(targetPos.X) > 1.0f || std::fabs(targetPos.Y) > 1.0f)) {
                    float curDist = m_lastLocalPos.Dist(targetPos);
                    bool partnerHiding = m_hasRemoteState && ((m_remoteState.moveFlags & net::MF_Hiding) != 0);
                    if ((curDist > 150.0f || (!m_net.IsHost() && curDist < 45.0f && !partnerHiding)) &&
                        !m_worldSync.IsPlayerInCinematic(refl, playerCtrl)) {
                        TeleportLocalHeroNear(targetPos);
                        O2_LOG_INFO("CoopEngine: auto-teleport po wczytaniu '%s' obok partnera @ (%.1f, %.1f, %.1f) [dist=%.1f]",
                                    m_pendingTargetCp.c_str(), targetPos.X, targetPos.Y, targetPos.Z, curDist);
                        m_hudMenu.ShowToast(Tr("Dolaczono obok partnera (", "Joined next to your partner (") + m_partnerName + ")!");
                    }
                }
                m_pendingTeleportToPartner = false;
            }
        }
    }

    // 6. Odbior stanu partnera + aktualizacja widocznego modelu Blake'a (RemotePuppet)
    net::PacketPlayerState latestRem{};
    const bool freshPartner = m_net.TryGetRemotePlayerState(latestRem, 240);
    if (freshPartner) {
        m_remoteState    = latestRem;
        m_hasRemoteState = true;
    }
    bool localInCine = m_worldSync.IsPlayerInCinematic(refl, playerCtrl);
    m_puppet.SetUseExternalHeadMesh(m_overlay.Has3DHeadMesh());
    m_hasShownState = m_hasRemoteState && m_motion.Evaluate(NowMsExact(), m_shownState);
    m_puppet.SetInputSmoothed(m_hasShownState);
    m_puppet.Update(refl, m_origPE, playerCtrl, m_localHero, m_hasShownState ? m_shownState : m_remoteState,
                    m_hasRemoteState, deltaTime, localInCine);

    if (worldChanged()) return;
    if (freshPartner && (latestRem.moveFlags & net::MF_WoodStep) && !localInCine &&
        m_puppet.IsAliveInLevel(refl, m_localHero)) {
        m_worldSync.PlayPartnerStep(refl, m_origPE, m_localHero, m_puppet.Actor(), latestRem);
        if (worldChanged()) return;
    }

    // Publish visibility with the puppet, independent of HUD callbacks.
    Head3DOverlayData head{};
    if (!m_isTravellingNow.load(std::memory_order_acquire) && m_net.IsConnected() &&
        m_hasRemoteState && m_puppet.HasHeadProxy()) {
        head.visible = true;
        head.generation = m_puppet.HeadGeneration();
        head.headScale = m_puppet.HeadScale();
        head.collar = m_puppet.ReadCollarPose(refl, m_origPE);
        head.pitch = m_puppet.HeadPitch();
        if (worldChanged() || head.generation != m_puppet.HeadGeneration() || !m_puppet.HasHeadProxy()) {
            m_overlay.UpdateHead({});
            return;
        }
        head.localNightVision = m_localNightVision;
        head.localCamRaised = m_localCamRaised;
    }
    m_overlay.UpdateHead(head);

    // 7. Synchronizacja swiata (checkpointy, drzwi OLDoor, Kismet/strzaly, muzyka poscigow, wrogowie AI)
    m_worldSync.Tick(refl, m_origPE, m_cfg, m_net, playerCtrl, m_localHero, deltaTime, NowMsExact(),
                     m_hasRemoteState ? &m_remoteState : nullptr);
    if (m_worldSync.TakeResyncResult() > 0) m_hudMenu.ShowToast(Tr("Swiat zsynchronizowany z partnerem.", "World synced with your partner."), 3.0f);

    // Natychmiastowe wyslanie swiezo zakolejkowanych ramek glosu / stanu w trybie Steam P2P (nizsze opoznienie)
    if (m_net.IsSteamP2P()) {
        m_net.PumpExternalIO();
    }
}

// Cutscenka i napis moga nadejsc, gdy nasza gra jeszcze laduje poziom. Trzymamy ostatni pakiet
// i odtwarzamy go po stabilizacji, zamiast gubic dialog albo wspolna scene.
void CoopEngine::HoldCutscene(const void* payload) {
    if (!m_cfg.autoSyncCheckpoint) return;
    std::memcpy(&m_heldCutscene.packet, payload, sizeof(m_heldCutscene.packet));
    m_heldCutscene.receivedMs = NowMsExact();
    m_heldCutscene.active     = true;
}

void CoopEngine::HoldSubtitle(const net::PacketSubtitleSync& ev) {
    auto& slot = ev.kind == static_cast<uint8_t>(net::SubtitleSyncKind::Objective) ? m_heldObjective : m_heldSubtitle;
    if (ev.action == 1) {
        slot = { ev, NowMsExact(), true };
    } else if (ev.action == 0 && slot.packet.textHash == ev.textHash) {
        slot.active = false;
    }
}

void CoopEngine::ApplyHeldStoryPackets(ue3::Reflection& refl, ue3::UObject* playerCtrl) {
    if (m_postTravelSettleTimer > 0.0f) return;
    const double now = NowMsExact();

    if (m_heldObjective.active) {
        m_heldObjective.active = false;
        m_worldSync.ApplyRemoteSubtitleSync(refl, m_origPE, playerCtrl, m_heldObjective.packet);
    }
    if (m_heldSubtitle.active) {
        m_heldSubtitle.active = false;
        auto ev = m_heldSubtitle.packet;
        ev.duration -= static_cast<float>((now - m_heldSubtitle.receivedMs) * 0.001);
        if (ev.duration >= 1.0f) m_worldSync.ApplyRemoteSubtitleSync(refl, m_origPE, playerCtrl, ev);
    }
    if (m_heldCutscene.active) {
        const float age = static_cast<float>((now - m_heldCutscene.receivedMs) * 0.001);
        if (age > 8.0f) {
            m_heldCutscene.active = false; // scena partnera juz sie skonczyla albo jest daleko w przodzie
        } else if (m_localHero && m_worldSync.IsWorldSettled()) {
            m_heldCutscene.active = false;
            if (m_worldSync.ApplyRemoteCutsceneSync(refl, m_origPE, playerCtrl, m_localHero, m_heldCutscene.packet, age)) {
                m_hudMenu.ShowToast(Tr("Partner uruchomil cutscenke - dolaczanie...", "Your partner started a cutscene. Joining..."), 4.5f);
            }
        }
    }
}

void CoopEngine::RefreshLiveCamera(ue3::Reflection& refl, ue3::UObject* playerCtrl) {
    m_hasCamera = false;
    if (!playerCtrl || !m_localHero || !m_origPE) return;
    if (!m_worldSync.IsActorAliveAndSafe(refl, playerCtrl, 0x200)) return;

    // 1. Priorytetowo OLPlayerController::CalcViewLocation/Rotation (DOKLADNA kamera uzyta przez UE3 do wyrenderowania
    //    biezacego BackBuffera w tej samej klatce — lacznie z headbobem, drganiami i ruchem myszy!) -> fallback GetPlayerViewPoint!
    if (m_pcCalcViewLocOff >= 0 && m_pcCalcViewRotOff >= 0) {
        ue3::FVector  cl{};
        ue3::FRotator cr{};
        if (refl.ReadAt(playerCtrl, m_pcCalcViewLocOff, cl) && refl.ReadAt(playerCtrl, m_pcCalcViewRotOff, cr) &&
            std::isfinite(cl.X) && std::isfinite(cl.Y) && std::isfinite(cl.Z) &&
            (std::fabs(cl.X) > 1.0f || std::fabs(cl.Y) > 1.0f || std::fabs(cl.Z) > 1.0f)) {
            m_camLoc    = cl;
            m_camRot    = cr;
            m_hasCamera = true;
        }
    }
    if (!m_hasCamera && m_fnGetPlayerViewPoint && m_gvpLocOff >= 0 && m_gvpRotOff >= 0 && m_gvpParmsSize <= 128) {
        uint8_t vp[128]{};
        m_origPE(playerCtrl, m_fnGetPlayerViewPoint, vp, nullptr);
        std::memcpy(&m_camLoc, vp + m_gvpLocOff, sizeof(ue3::FVector));
        std::memcpy(&m_camRot, vp + m_gvpRotOff, sizeof(ue3::FRotator));
        m_hasCamera = true;
    }
    if (m_fnGetFOVAngle && m_fovRetOff >= 0 && m_fovParmsSize <= 128) {
        uint8_t fp[128]{};
        m_origPE(playerCtrl, m_fnGetFOVAngle, fp, nullptr);
        float fov = 90.0f;
        std::memcpy(&fov, fp + m_fovRetOff, 4);
        if (fov >= 20.0f && fov <= 135.0f) m_camFovDeg = fov;
    }
}

void CoopEngine::PushOverlayFrame(const NameplateOverlayData& ov, const HudUiOverlayData& ui) {
    // HUD and viewport callbacks may both run. Neither advances the render frame.
    m_overlay.UpdateNameplate(ov);
    m_overlay.UpdateHudUi(ui);
}

void CoopEngine::OnHudPostRender(ue3::UObject* hudObj) {
    auto& refl = ue3::Reflection::Get();
    HudSnapshot snap = BuildHudSnapshot();
    NameplateOverlayData ov{};
    HudUiOverlayData     ui{};
    m_hudMenu.RenderOnHud(refl, m_origPE, hudObj, m_cfg, snap, &ov, &ui);
    PushOverlayFrame(ov, ui);
}

void CoopEngine::OnViewportPostRender(void* pParms) {
    if (!pParms) return;
    ue3::UObject* canvas = nullptr;
    std::memcpy(&canvas, reinterpret_cast<const uint8_t*>(pParms) + m_vpCanvasParamOff, sizeof(ue3::UObject*));
    if (!canvas) return;

    auto& refl = ue3::Reflection::Get();
    HudSnapshot snap = BuildHudSnapshot();
    NameplateOverlayData ov{};
    HudUiOverlayData     ui{};
    m_hudMenu.RenderOnCanvas(refl, m_origPE, canvas, nullptr, m_cfg, snap, &ov, &ui);
    PushOverlayFrame(ov, ui);
}

void __fastcall CoopEngine::HookedProcessEvent(ue3::UObject* pObj, ue3::UObject* pFunc, void* pParms, void* pResult) {
    auto& self = Get();

    // Only the thread that initialized UE3 on PlayerTick may access the world caches.
    static thread_local bool gameThread = false;
    if (self.m_stopRequested.load(std::memory_order_acquire) ||
        (self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) && !gameThread)) {
        self.m_origPE(pObj, pFunc, pParms, pResult);
        return;
    }

    // PostAkEvent returns void. Match the event before Wwise can start a second copy.
    if (gameThread && pFunc && pFunc == self.m_fnPostAkEvent && pParms && self.m_postAkEvOff >= 0 &&
        !self.m_isTravellingNow.load(std::memory_order_acquire) && self.m_postTravelSettleTimer <= 0.f &&
        self.m_net.IsConnected()) {
        ue3::UObject* akEv = nullptr;
        std::memcpy(&akEv, static_cast<const uint8_t*>(pParms) + self.m_postAkEvOff, sizeof(akEv));
        if (self.m_worldSync.BeforeLocalMusicAkEvent(ue3::Reflection::Get(), self.m_net, akEv)) return;
    }

    // Blokujemy automatyczna pauze po utracie fokusu okna podczas aktywnej sesji Co-op
    if (pFunc && pFunc == self.m_fnOnLostFocusPause && self.m_net.IsRunning()) {
        return;
    }

    // Chronimy aktywny zdalny napis od partnera przed natychmiastowym wygaszeniem przez pusta lokalna SubtitleQueue!
    if (pFunc && pFunc == self.m_fnHudHideSubtitle &&
        self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
        !self.m_isTravellingNow.load(std::memory_order_acquire) &&
        self.m_net.IsConnected() && self.m_worldSync.ShouldBlockLocalHideSubtitle(pObj)) {
        return;
    }

    // =========================================================================
    // 100% IZOLACJA OBRAZEN 2P: gdy jeden gracz dostaje cios/chwyt od wroga,
    // drugi gracz NIGDY nie dostaje widmowych obrazen z AnimNotify ani lokalnego AI!
    // =========================================================================
    if (pFunc && self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
        self.m_net.IsConnected() && self.m_cfg.syncEnemies &&
        !self.m_isTravellingNow.load(std::memory_order_acquire)) {
        const bool isHost = self.m_net.IsHost();
        if (pFunc == self.m_fnEnemyDmgTarget ||
            pFunc == self.m_fnEnemyDmgNonFatal ||
            pFunc == self.m_fnEnemyDmgRangeStart ||
            pFunc == self.m_fnEnemyDmgRangeTick ||
            pFunc == self.m_fnBotTryDmgTarget ||
            pFunc == self.m_fnBotPerformAtkChk ||
            pFunc == self.m_fnBotPerformGrabChk ||
            pFunc == self.m_fnBotTryKnockback) {
            auto& refl = ue3::Reflection::Get();
            if (self.m_worldSync.ShouldBlockEnemyCombatCall(refl, isHost, pObj)) {
                if (pParms) {
                    if (pFunc == self.m_fnBotTryDmgTarget && self.m_botTryDmgRetOff >= 0) {
                        uint32_t zero = 0;
                        std::memcpy(reinterpret_cast<uint8_t*>(pParms) + self.m_botTryDmgRetOff, &zero, 4);
                    } else if (pFunc == self.m_fnBotPerformAtkChk && self.m_botAtkChkRetOff >= 0) {
                        uint32_t zero = 0;
                        std::memcpy(reinterpret_cast<uint8_t*>(pParms) + self.m_botAtkChkRetOff, &zero, 4);
                    } else if (pFunc == self.m_fnBotPerformGrabChk && self.m_botGrabChkRetOff >= 0) {
                        uint32_t zero = 0;
                        std::memcpy(reinterpret_cast<uint8_t*>(pParms) + self.m_botGrabChkRetOff, &zero, 4);
                    }
                }
                return;
            }
        } else if (!isHost && pObj == self.m_localHero &&
                   (pFunc == self.m_fnHeroTryGrabLocker ||
                    pFunc == self.m_fnHeroTryGrabBed ||
                    pFunc == self.m_fnHeroTryGrabUnder)) {
            return;
        } else if (pObj == self.m_localHero && pParms && !self.m_worldSync.IsApplyingRemoteEnemyDamage()) {
            if (pFunc == self.m_fnHeroTakeDamage) {
                ue3::UObject* inst = nullptr;
                ue3::UObject* causer = nullptr;
                if (self.m_takeDmgInstOff >= 0)   std::memcpy(&inst, reinterpret_cast<const uint8_t*>(pParms) + self.m_takeDmgInstOff, sizeof(ue3::UObject*));
                if (self.m_takeDmgCauserOff >= 0) std::memcpy(&causer, reinterpret_cast<const uint8_t*>(pParms) + self.m_takeDmgCauserOff, sizeof(ue3::UObject*));
                auto& refl = ue3::Reflection::Get();
                if (self.m_worldSync.ShouldBlockHeroTakeDamage(refl, isHost, inst, causer)) {
                    return;
                }
            } else if (pFunc == self.m_fnHeroNativeTakeDmg && self.m_natDmgInstOff >= 0) {
                ue3::UObject* inst = nullptr;
                std::memcpy(&inst, reinterpret_cast<const uint8_t*>(pParms) + self.m_natDmgInstOff, sizeof(ue3::UObject*));
                auto& refl = ue3::Reflection::Get();
                if (self.m_worldSync.ShouldBlockHeroTakeDamage(refl, isHost, inst, nullptr)) {
                    return;
                }
            } else if (pFunc == self.m_fnHeroTakeKnockback && self.m_kbDmgInstOff >= 0) {
                ue3::UObject* inst = nullptr;
                std::memcpy(&inst, reinterpret_cast<const uint8_t*>(pParms) + self.m_kbDmgInstOff, sizeof(ue3::UObject*));
                auto& refl = ue3::Reflection::Get();
                if (self.m_worldSync.ShouldBlockHeroTakeDamage(refl, isHost, inst, nullptr)) {
                    return;
                }
            }
        }
    }

    // KRYTYCZNE dla seamless map transitions (np. CP_Start -> CP_Chopper -> Crash_Persistent):
    // PRZED wywolaniem PreCommitMapChange odpinamy SeqB, niszczymy puppeta i zerujemy WorldSync,
    // zanim UE3 wyladuje stary PersistentLevel i uruchomi GC!
    if (pFunc && self.m_symbolsInitOnGameThread.load(std::memory_order_acquire)) {
        if (pFunc == self.m_fnPreCommitMapChange) {
            crashlog::Phase("PreCommitMapChange");
            self.NoteLocalLoad();
            self.PrepareForWorldChange(ue3::Reflection::Get(), "PreCommitMapChange");
        } else if (pFunc == self.m_fnTravelToStartupMap || pFunc == self.m_fnOnTravelToStartupMap) {
            // Wyjscie do Menu Glownego to pelne LoadMap, bez PreCommitMapChange. To nie jest wczytanie zapisu.
            crashlog::Phase("wyjscie do menu");
            self.m_menuSeenMs = -1.0e9;
            if (!self.m_isTravellingNow.load(std::memory_order_acquire))
                self.PrepareForWorldChange(ue3::Reflection::Get(), "wyjscie do menu");
        } else if (pFunc == self.m_fnPreClientTravel) {
            crashlog::Phase("PreClientTravel");
            self.NoteLocalLoad();
            if (!self.m_isTravellingNow.load(std::memory_order_acquire))
                self.PrepareForWorldChange(ue3::Reflection::Get(), "PreClientTravel");
        }
    }

    // Przed wywolaniem funkcji wejscia w cutscenke zapamietujemy dokladna pozycje Blake'a wewnatrz triggera!
    bool cineReady = (pFunc != nullptr && pParms != nullptr &&
                      self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
                      self.m_net.IsConnected() && self.m_cfg.autoSyncCheckpoint &&
                      !self.m_isTravellingNow.load(std::memory_order_acquire));
    bool isSetCine    = cineReady && (pFunc == self.m_fnSetCinematicMode);
    bool isToggleCine = cineReady && (pFunc == self.m_fnOnToggleCinematicMode);
    bool isHeroCine   = cineReady && (pFunc == self.m_fnHeroEnterCinematicMode) && (pObj == self.m_localHero);
    bool wasInCineBefore = false;
    ue3::FVector preCineLoc = self.m_lastLocalPos;
    if (isSetCine || isToggleCine || isHeroCine) {
        auto& refl = ue3::Reflection::Get();
        if (self.m_localHero && self.m_actorLocOff >= 0 &&
            self.m_worldSync.IsActorAliveAndSafe(refl, self.m_localHero, 0x200)) {
            refl.ReadAt(self.m_localHero, self.m_actorLocOff, preCineLoc);
        }
        if (isToggleCine) {
            wasInCineBefore = self.m_worldSync.IsPlayerInCinematic(refl, pObj);
        }
    }

    // Przed ArrowLaunch (Host) zapamietujemy ActiveArrow (bo ArrowLaunch moze wyzerowac wskaznik na wrogu!)
    ue3::UObject* preLaunchedArrow = nullptr;
    bool isHostNickLaunch = (pFunc != nullptr && pFunc == self.m_fnNickArrowLaunch &&
                             self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
                             self.m_net.IsConnected() && self.m_net.IsHost() && self.m_cfg.syncEnemies &&
                             !self.m_isTravellingNow.load(std::memory_order_acquire));
    if (isHostNickLaunch && pObj && self.m_nickActiveArrowOff >= 0) {
        auto& refl = ue3::Reflection::Get();
        refl.ReadAt(pObj, self.m_nickActiveArrowOff, preLaunchedArrow);
    }

    self.m_origPE(pObj, pFunc, pParms, pResult);

    if (!pObj || !pFunc || self.m_stopRequested.load(std::memory_order_relaxed)) return;

    if (pFunc == self.m_fnPostCommitMapChange && self.m_symbolsInitOnGameThread.load(std::memory_order_acquire)) {
        crashlog::Phase("po PostCommitMapChange");
        O2_LOG_INFO("CoopEngine: PostCommitMapChange -> 1.6s stabilizacji po seamless transition");
        self.m_worldSync.ResetOnMapChange();
        self.m_prevHeroOuter         = nullptr;
        self.m_postTravelSettleTimer = std::max(self.m_postTravelSettleTimer, 1.6f);
    }

    if (self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
        self.m_net.IsConnected() && !self.m_isTravellingNow.load(std::memory_order_acquire)) {
        if (self.m_net.IsHost() && self.m_cfg.syncEnemies) {
            if (pFunc == self.m_fnNickSpawnArrow || pFunc == self.m_fnNickSpawnAnimArrow) {
                auto& refl = ue3::Reflection::Get();
                self.m_worldSync.NotifyHostArrowEvent(refl, self.m_net, pObj, nullptr, false);
            } else if (isHostNickLaunch) {
                auto& refl = ue3::Reflection::Get();
                ue3::UObject* postArrow = nullptr;
                if (self.m_nickActiveArrowOff >= 0) refl.ReadAt(pObj, self.m_nickActiveArrowOff, postArrow);
                ue3::UObject* arrow = preLaunchedArrow ? preLaunchedArrow : postArrow;
                self.m_worldSync.NotifyHostArrowEvent(refl, self.m_net, pObj, arrow, true);
            }
        }
    }

    // Sciezka A synchronizacji napisow i celow (bezposrednie przechwycenie OLHUD::ShowSubtitle / HideSubtitle / ShowObjective)
    if (self.m_symbolsInitOnGameThread.load(std::memory_order_acquire) &&
        self.m_net.IsConnected() && !self.m_isTravellingNow.load(std::memory_order_acquire) &&
        !self.m_worldSync.IsApplyingRemoteSubtitle()) {
        if (pFunc == self.m_fnHudShowSubtitle && pParms && self.m_hudShowSubStrOff >= 0) {
            auto& refl = ue3::Reflection::Get();
            ue3::FString fs{};
            std::memcpy(&fs, reinterpret_cast<const uint8_t*>(pParms) + self.m_hudShowSubStrOff, sizeof(ue3::FString));
            std::string txt = WorldSync::ReadFStringUtf8(refl, fs);
            if (!txt.empty()) {
                self.m_worldSync.NotifyLocalSubtitleEvent(refl, self.m_net, true, txt);
            }
        } else if (pFunc == self.m_fnHudHideSubtitle) {
            auto& refl = ue3::Reflection::Get();
            self.m_worldSync.NotifyLocalSubtitleEvent(refl, self.m_net, false, {});
        } else if (pFunc == self.m_fnHudShowObjective && pParms && self.m_hudShowObjStrOff >= 0) {
            auto& refl = ue3::Reflection::Get();
            ue3::FString fs{};
            std::memcpy(&fs, reinterpret_cast<const uint8_t*>(pParms) + self.m_hudShowObjStrOff, sizeof(ue3::FString));
            std::string txt = WorldSync::ReadFStringUtf8(refl, fs);
            if (!txt.empty()) {
                self.m_worldSync.NotifyLocalObjectiveEvent(refl, self.m_net, txt);
            }
        }
    }

    if (isSetCine && self.m_setCineInOff >= 0) {
        auto& refl = ue3::Reflection::Get();
        uint32_t rawBool = 0;
        std::memcpy(&rawBool, reinterpret_cast<const uint8_t*>(pParms) + self.m_setCineInOff, 4);
        bool entered = (rawBool & self.m_setCineInMask) != 0;
        ue3::UObject* action = nullptr;
        if (self.m_setCineActionOff >= 0) {
            std::memcpy(&action, reinterpret_cast<const uint8_t*>(pParms) + self.m_setCineActionOff, sizeof(ue3::UObject*));
        }
        self.m_worldSync.NotifyLocalSetCinematicMode(refl, pObj, self.m_localHero, action, entered, preCineLoc);
    } else if (isToggleCine && self.m_toggleCineActionOff >= 0) {
        auto& refl = ue3::Reflection::Get();
        bool isNowInCine = self.m_worldSync.IsPlayerInCinematic(refl, pObj);
        if (isNowInCine && !wasInCineBefore) {
            ue3::UObject* action = nullptr;
            std::memcpy(&action, reinterpret_cast<const uint8_t*>(pParms) + self.m_toggleCineActionOff, sizeof(ue3::UObject*));
            self.m_worldSync.NotifyLocalSetCinematicMode(refl, pObj, self.m_localHero, action, true, preCineLoc);
        }
    } else if (isHeroCine && self.m_heroEnterCineActionOff >= 0 && self.m_lastPlayerCtrl) {
        auto& refl = ue3::Reflection::Get();
        ue3::UObject* action = nullptr;
        std::memcpy(&action, reinterpret_cast<const uint8_t*>(pParms) + self.m_heroEnterCineActionOff, sizeof(ue3::UObject*));
        self.m_worldSync.NotifyLocalSetCinematicMode(refl, self.m_lastPlayerCtrl, self.m_localHero, action, true, preCineLoc);
    }

    // 100% thread-safe inicjalizacja symboli na GAME THREADZIE przy pierwszym wywolaniu PlayerTick!
    if (!self.m_symbolsInitOnGameThread.load(std::memory_order_relaxed)) {
        auto& refl = ue3::Reflection::Get();
        if (refl.GetObjectName(pFunc) == "PlayerTick") {
            refl.ClearCache();
            self.ResolveHeroAndEngineSymbols();
            self.InitSteamAndOverlay();
            gameThread = true;
            self.m_symbolsInitOnGameThread.store(true, std::memory_order_release);

            // Auto-start Hosta / Klienta w trybie TestTwoGames.bat (bezpiecznie po starcie gry)
            if (!self.m_autoStarted && !self.m_autoRole.empty()) {
                self.m_autoStarted = true;
                if (self.m_autoRole == "host" || self.m_autoRole == "HOST") {
                    if (self.m_net.StartHost(self.m_cfg.port)) {
                        O2_LOG_INFO("CoopEngine: auto-start HOST na UDP %u", self.m_cfg.port);
                        self.m_hudMenu.ShowToast(Tr("Auto-Host aktywny na UDP ", "Auto-hosting on UDP ") + std::to_string(self.m_cfg.port), 6.0f);
                    }
                } else if (self.m_autoRole == "client" || self.m_autoRole == "CLIENT") {
                    if (self.m_net.StartClient(self.m_cfg.hostIp, self.m_cfg.port)) {
                        self.SendHandshake();
                        O2_LOG_INFO("CoopEngine: auto-start CLIENT -> %s:%u", self.m_cfg.hostIp.c_str(), self.m_cfg.port);
                        self.m_hudMenu.ShowToast("Auto-Join -> " + self.m_cfg.hostIp + ":" + std::to_string(self.m_cfg.port), 6.0f);
                    }
                } else if (self.m_autoRole == "steam_lobby") {
                    if (self.m_steam.IsReady() && self.m_steam.CreateLobby(2)) {
                        O2_LOG_INFO("CoopEngine: auto-start STEAM LOBBY");
                        self.m_hudMenu.ShowToast("Auto-Steam Lobby...", 5.0f);
                    }
                }
            }
        } else {
            return;
        }
    }

    // A paused viewport may keep drawing with no intervening PlayerTick.
    // Sample the local HUD even if the co-op canvas was already built this tick.
    if (gameThread && pFunc && (pFunc == self.m_fnViewportPostRender || pFunc == self.m_fnHudPostRender ||
        pFunc == self.m_fnOlHudDraw) && !self.m_isTravellingNow.load(std::memory_order_acquire)) {
        auto& refl = ue3::Reflection::Get();
        self.m_gameMenuOpen = self.m_worldSync.IsGameMenuOpen(refl, self.m_origPE, self.m_lastPlayerCtrl);
        if (self.m_net.IsConnected()) {
            const auto layers = self.m_worldSync.QueryHudLayers(refl, self.m_origPE, self.m_lastPlayerCtrl);
            self.m_overlay.SetGameHudLayers(layers.menu, layers.subtitles);
            if (layers.menu) self.m_menuSeenMs = NowMsExact();
        }
    }

    if (pFunc == self.m_fnPlayerTick && pParms) {
        float dt = 0.016f;
        std::memcpy(&dt, pParms, sizeof(float));
        static thread_local bool ticking = false;
        if (!ticking && dt > 0.0f && dt < 0.5f &&
            self.m_worldSync.IsActorAliveAndSafe(ue3::Reflection::Get(), pObj, 0x200)) {
            ticking = true;
            self.OnPlayerTick(pObj, dt);
            ticking = false;
        }
    } else if ((pFunc == self.m_fnHudPostRender || pFunc == self.m_fnOlHudDraw) && !self.m_hudDrawnThisFrame) {
        self.m_hudDrawnThisFrame = true;
        if (!self.m_isTravellingNow.load(std::memory_order_acquire)) {
            self.OnHudPostRender(pObj);
        }
    } else if (pFunc == self.m_fnViewportPostRender && !self.m_hudDrawnThisFrame) {
        self.m_hudDrawnThisFrame = true;
        if (!self.m_isTravellingNow.load(std::memory_order_acquire)) {
            self.OnViewportPostRender(pParms);
        }
    }
}

void CoopEngine::Run(HMODULE hModule, bool allowManualEject) {
    if (m_started.exchange(true)) return;

    std::string exeDir = GetExeDirA();
    m_iniPath = exeDir + "\\Outlast2Coop.ini";
    m_cfg.Load(m_iniPath);
    SetLanguage(m_cfg.language);

    // Opcjonalne nadpisanie przez zmienne srodowiskowe (do testu 2 instancji na 1 PC: TestTwoGames.bat)
    std::string envName = GetEnvString("O2COOP_NAME");
    std::string envHost = GetEnvString("O2COOP_HOST");
    std::string envPort = GetEnvString("O2COOP_PORT");
    std::string envLog  = GetEnvString("O2COOP_LOG");
    std::string envAuto = GetEnvString("O2COOP_AUTO");
    std::string envCps  = GetEnvString("O2COOP_AUTOLOAD_CP");
    m_autoLoadCps.clear();
    m_autoCpIndex = 0;
    {
        size_t pos = 0;
        while (pos < envCps.size()) {
            size_t comma = envCps.find(',', pos);
            std::string tok = (comma == std::string::npos) ? envCps.substr(pos) : envCps.substr(pos, comma - pos);
            if (!tok.empty()) m_autoLoadCps.push_back(tok);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }

    if (!envName.empty()) {
        m_cfg.playerName    = envName;
        m_envNameOverridden = true;
    }
    if (!envHost.empty()) m_cfg.hostIp     = envHost;
    if (!envPort.empty()) {
        int p = std::atoi(envPort.c_str());
        if (p > 0 && p <= 65535) m_cfg.port = static_cast<uint16_t>(p);
    }

    std::string logName = envLog.empty() ? "Outlast2Coop.log" : envLog;
    std::string fullLogA = exeDir + "\\" + logName;
    std::wstring logPath(fullLogA.begin(), fullLogA.end());
    if (!Logger::Get().Init(logPath, m_cfg.openDebugConsole)) {
        // Jesli drugi proces trzyma Outlast2Coop.log, utworz plik z PID
        std::string pidLogA = exeDir + "\\Outlast2Coop_" + std::to_string(GetCurrentProcessId()) + ".log";
        std::wstring pidLogW(pidLogA.begin(), pidLogA.end());
        Logger::Get().Init(pidLogW, m_cfg.openDebugConsole);
    }

    O2_LOG_INFO("=============================================================");
    O2_LOG_INFO(" Outlast 2 Co-op Mod (2P) v" O2COOP_VERSION " | PID=%lu | Nick=%s | Target=%s:%u | Auto=%s",
                GetCurrentProcessId(), m_cfg.playerName.c_str(), m_cfg.hostIp.c_str(), m_cfg.port,
                envAuto.empty() ? "none" : envAuto.c_str());
    O2_LOG_INFO("=============================================================");

    g_prevExceptionFilter = SetUnhandledExceptionFilter(&CoopCrashLoggerFilter);
    m_crashHandler = crashlog::Install((exeDir + "\\Outlast2Coop_crash.log").c_str());

    m_autoRole = envAuto;

    // Oczekiwanie na start silnika UE3 przed skanem refleksji (z ponawianiem gdy dysk wolniej laduje pakiety!)
    Sleep(3500);

    auto& refl = ue3::Reflection::Get();
    bool reflOk = false;
    for (int attempt = 1; attempt <= 6 && !m_stopRequested.load(); ++attempt) {
        if (refl.InitializeLive(m_cfg.overrides)) {
            reflOk = true;
            break;
        }
        O2_LOG_WARN("CoopEngine: UE3 jeszcze laduje pakiety (proba %d/6) -> ponawiam za 1.5s...", attempt);
        Sleep(1500);
    }
    if (!reflOk) {
        O2_LOG_ERROR("CoopEngine: nie udalo sie zainicjalizowac UE3Reflection!");
        return;
    }

    uintptr_t peAddr = refl.ProcessEventAddr();
    if (!peAddr) {
        O2_LOG_ERROR("CoopEngine: brak adresu UObject::ProcessEvent!");
        return;
    }

    // Instalujemy hook natychmiast; cala dalsza refleksja OLGame wykona sie bezpiecznie
    // na GAME THREADZIE przy pierwszym PlayerTick (zero wyscigow z loaderem pakietow UE3!)
    bool hooked = m_peDetour.Install(
        reinterpret_cast<void*>(peAddr),
        reinterpret_cast<void*>(&CoopEngine::HookedProcessEvent),
        [&](void* tramp) { m_origPE = reinterpret_cast<ue3::ProcessEventFn>(tramp); });

    if (!hooked) {
        O2_LOG_ERROR("CoopEngine: instalacja hooka Detour64 na ProcessEvent nie powiodla sie!");
        return;
    }

    O2_LOG_INFO("CoopEngine: Hook ProcessEvent aktywny! Oczekiwanie na GameThread (PlayerTick)...");

    if (allowManualEject) {
        while (!m_stopRequested.load() && !(GetAsyncKeyState(VK_END) & 1)) {
            Sleep(100);
        }
        Shutdown();
        FreeLibraryAndExitThread(hModule, 0);
    }
}

void CoopEngine::Shutdown() {
    if (m_stopRequested.exchange(true)) return;
    m_lan.Stop();
    m_voice.Shutdown();
    m_overlay.Shutdown();
    m_steam.Shutdown();
    m_hudMenu.RemoveAntiPauseHook();
    m_net.Stop();
    m_peDetour.Uninstall();
    if (m_crashHandler) RemoveVectoredExceptionHandler(m_crashHandler);
    m_crashHandler = nullptr;
    Logger::Get().Shutdown();
}

} // namespace o2coop
