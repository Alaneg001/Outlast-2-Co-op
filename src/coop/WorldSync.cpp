#include "WorldSync.hpp"
#include "../common/FnvHash.hpp"
#include "../common/Logger.hpp"
#include "../ue3/NativeCall.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace o2coop {

namespace {

// Ten sam zegar co znaczniki receivedMs w UdpTransport
inline uint32_t SteadyMs() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// Pelna nazwa UE3: numer 3 w FName to przyrostek "_2"
inline std::string NumberedName(std::string base, int32_t number) {
    return number > 0 && !base.empty() ? base + "_" + std::to_string(number - 1) : base;
}

inline bool ReadBool(const ue3::Reflection& refl, ue3::UObject* obj, ue3::UObject* prop, bool def = false) {
    if (!obj || !prop) return def;
    bool v = def;
    return refl.ReadBoolProperty(obj, prop, v) ? v : def;
}

inline void WriteParamBool(uint8_t* parms, size_t parmsCap, const ue3::Reflection& refl, ue3::UObject* boolProp, bool val) {
    if (!parms || !boolProp) return;
    int off = refl.GetPropertyOffset(boolProp);
    uint32_t mask = refl.GetBoolPropertyBitMask(boolProp);
    if (off < 0 || static_cast<size_t>(off) + 4 > parmsCap || mask == 0) return;
    uint32_t cur = 0;
    std::memcpy(&cur, parms + off, 4);
    if (val) cur |= mask;
    else     cur &= ~mask;
    std::memcpy(parms + off, &cur, 4);
}

inline int32_t AngleDiffAbsURU(uint16_t a, uint16_t b) {
    int16_t d = static_cast<int16_t>(a - b);
    return (d < 0) ? -static_cast<int32_t>(d) : static_cast<int32_t>(d);
}

constexpr const char* kStepEvents[] = {
    "AkEvent NPCs_Sounds.Footsteps_Walk_NPC", "AkEvent NPCs_Sounds.Footsteps_Run_NPC"
};

inline int32_t RotDeltaMax(const ue3::FRotator& a, const ue3::FRotator& b) {
    int32_t dp = AngleDiffAbsURU(ue3::PackAngleURU(a.Pitch), ue3::PackAngleURU(b.Pitch));
    int32_t dy = AngleDiffAbsURU(ue3::PackAngleURU(a.Yaw),   ue3::PackAngleURU(b.Yaw));
    int32_t dr = AngleDiffAbsURU(ue3::PackAngleURU(a.Roll),  ue3::PackAngleURU(b.Roll));
    return std::max({ dp, dy, dr });
}

inline bool IsLockTransSane(const ue3::FVector& v) {
    return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z) &&
           std::fabs(v.X) < 600.0f && std::fabs(v.Y) < 600.0f && std::fabs(v.Z) < 600.0f;
}

} // namespace

void WorldSync::ResolveSymbols(ue3::Reflection& refl) {
    m_classBucketCache.clear();

    m_clsOLGame          = refl.FindClass("Class OLGame.OLGame");
    m_clsOLCheckpoint    = refl.FindClass("Class OLGame.OLCheckpoint");
    m_clsOLDoor          = refl.FindClass("Class OLGame.OLDoor");
    m_clsOLWindow        = refl.FindClass("Class OLGame.OLWindow");
    m_clsOLBasementWin   = refl.FindClass("Class OLGame.OLBasementWindow");
    m_clsOLWardrobe      = refl.FindClass("Class OLGame.OLWardrobe");
    m_clsOLHidingBarrel  = refl.FindClass("Class OLGame.OLHidingBarrel");
    m_clsOLPushable      = refl.FindClass("Class OLGame.OLPushableObject");
    m_clsOLBashable      = refl.FindClass("Class OLGame.OLBashableObject");
    m_clsOLBlocking      = refl.FindClass("Class OLGame.OLBlockingObject");
    m_clsOLCSA           = refl.FindClass("Class OLGame.OLCSA");
    m_clsOLStoryPickup   = refl.FindClass("Class OLGame.OLGameplayItemPickup");
    m_clsOLGameStateList = refl.FindClass("Class OLGame.OLGameStateList");
    m_clsOLEnemyPawn     = refl.FindClass("Class OLGame.OLEnemyPawn");
    m_clsOLSeqActAISpawn = refl.FindClass("Class OLGame.OLSeqAct_AISpawn");
    m_clsOLPawnLynn      = refl.FindClass("Class OLGame.OLPawnLynn");
    m_clsOLPawnJessica   = refl.FindClass("Class OLGame.OLPawnJessica");
    m_clsSeqEvent        = refl.FindClass("Class Engine.SequenceEvent");
    m_clsSeqInterp       = refl.FindClass("Class Engine.SeqAct_Interp");
    m_clsSeqCineMode     = refl.FindClass("Class Engine.SeqAct_ToggleCinematicMode");
    m_clsOLHUD           = refl.FindClass("Class OLGame.OLHUD");
    m_clsOLSeqActArrow    = refl.FindClass("Class OLGame.OLSeqAct_Arrow");
    m_clsOLSeqActArrowGen = refl.FindClass("Class OLGame.OLSeqAct_ArrowGenerator");
    m_clsOLSeqEvDoor      = refl.FindClass("Class OLGame.OLSeqEvent_Door");
    m_clsOLSeqEvWindow    = refl.FindClass("Class OLGame.OLSeqEvent_Window");
    m_clsOLSeqEvBashable  = refl.FindClass("Class OLGame.OLSeqEvent_Bashable");
    m_clsOLSeqEvCSA       = refl.FindClass("Class OLGame.OLSeqEvent_CSAActivated");
    m_clsOLSeqEvPickup    = refl.FindClass("Class OLGame.OLSeqEvent_Pickup");
    m_clsOLSeqEvPushable  = refl.FindClass("Class OLGame.OLSeqEvent_Pushable");
    m_clsOLSeqEvPushTrig  = refl.FindClass("Class OLGame.OLSeqEvent_PushableTrigger");
    m_clsOLSeqEvWardrobe  = refl.FindClass("Class OLGame.OLSeqEvent_Wardrobe");
    m_clsOLSeqEvBarrel    = refl.FindClass("Class OLGame.OLSeqEvent_Barrel");
    m_clsOLNickAndLaird   = refl.FindClass("Class OLGame.OLEnemyNickAndLaird");
    m_clsOLArrow          = refl.FindClass("Class OLGame.OLArrow");

    m_fnStartAtCP         = refl.FindFunction("Function OLGame.OLPlayerController.StartNewGameAtCheckpoint");
    m_isMenuOpen  = ResolveHudQuery(refl, "Function OLGame.OLHUD.IsAMenuOpen");
    m_isMainMenu  = ResolveHudQuery(refl, "Function OLGame.OLHUD.IsMainMenuOpen");
    m_isPauseMenu = ResolveHudQuery(refl, "Function OLGame.OLHUD.IsInPauseMenu");
    m_fnHudHideMenu       = refl.FindFunction("Function OLGame.OLHUD.HideMenu");
    m_fnHudShowSubtitle   = refl.FindFunction("Function OLGame.OLHUD.ShowSubtitle");
    m_fnHudHideSubtitle   = refl.FindFunction("Function OLGame.OLHUD.HideSubtitle");
    m_fnHudShowingSub     = refl.FindFunction("Function OLGame.OLHUD.ShowingSubtitle");
    m_fnHudShowObjective  = refl.FindFunction("Function OLGame.OLHUD.ShowObjective");
    m_fnClearPause        = refl.FindFunction("Function OLGame.OLGame.ClearPause");
    m_fnPostAkEvent       = refl.FindFunction("Function Engine.Actor.PostAkEvent");
    m_fnStopAllSounds     = refl.FindFunction("Function OLGame.OLPlayerController.StopAllSounds");
    m_fnSetSwitch = refl.FindFunction("Function Engine.Actor.SetSwitch");
    if (m_fnSetSwitch) {
        m_switchGroupOff = refl.FindPropertyOffset(m_fnSetSwitch, "InSwitchGroup");
        m_switchValueOff = refl.FindPropertyOffset(m_fnSetSwitch, "InSwitch");
        m_switchSize = refl.GetFunctionParmsSize(m_fnSetSwitch);
    }
    m_woodName = refl.FindNameIndex("Wood");
    m_hollowName = refl.FindNameIndex("Wood_Hollow");
    m_floorClass = refl.FindClass("Class Engine.OLPhysicalMaterialProperty");
    if (m_floorClass) m_materialTypeOff = refl.FindPropertyOffset(m_floorClass, "MaterialType");
    m_lmBeam = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Beam", -1);
    if (auto* hero = refl.FindClass("Class OLGame.OLHero"))
        m_activeBeamOff = refl.FindPropertyOffset(hero, "ActiveBeam");
    m_akEventClass = refl.FindClass("Class Engine.AkEvent");
    for (int i = 0; i < 2; ++i) m_stepEvents[i] = refl.FindObjectByFullName(kStepEvents[i]);
    m_fnSetState          = refl.FindFunction("Function Engine.Actor.SetState");
    m_fnSetRTPCValue      = refl.FindFunction("Function Engine.Actor.SetRTPCValue");
    m_fnSeqForceActOutput = refl.FindFunction("Function Engine.SequenceOp.ForceActivateOutput");
    m_fnNickSpawnArrow    = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.SpawnNewArrow");
    m_fnNickSpawnAnimArrow = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.SpawnAndAnimateNewArrow");
    m_fnNickArrowLaunch   = refl.FindFunction("Function OLGame.OLEnemyNickAndLaird.ArrowLaunch");
    if (m_fnPostAkEvent) {
        m_postAkEvOff     = refl.FindPropertyOffset(m_fnPostAkEvent, "InAkEvent");
        m_postAkParmsSize = refl.GetFunctionParmsSize(m_fnPostAkEvent);
    }
    if (m_fnSetState) {
        m_setStateGroupOff  = refl.FindPropertyOffset(m_fnSetState, "InStateGroup");
        m_setStateNameOff   = refl.FindPropertyOffset(m_fnSetState, "InState");
        m_setStateParmsSize = refl.GetFunctionParmsSize(m_fnSetState);
    }
    if (m_fnSetRTPCValue) {
        m_setRtpcNameOff   = refl.FindPropertyOffset(m_fnSetRTPCValue, "InRTPC");
        m_setRtpcValOff    = refl.FindPropertyOffset(m_fnSetRTPCValue, "targetvalue");
        m_setRtpcParmsSize = refl.GetFunctionParmsSize(m_fnSetRTPCValue);
    }
    if (m_fnSeqForceActOutput) {
        m_seqForceOutIdxOff    = refl.FindPropertyOffset(m_fnSeqForceActOutput, "OutputIdx");
        m_seqForceOutParmsSize = refl.GetFunctionParmsSize(m_fnSeqForceActOutput);
    }
    m_fnSetLocation       = refl.FindFunction("Function Engine.Actor.SetLocation");
    m_fnSetRotation       = refl.FindFunction("Function Engine.Actor.SetRotation");
    m_fnSetHidden         = refl.FindFunction("Function Engine.Actor.SetHidden");
    m_fnSetCollision      = refl.FindFunction("Function Engine.Actor.SetCollision");
    m_fnCompSetHidden     = refl.FindFunction("Function Engine.PrimitiveComponent.SetHidden");
    m_fnCompSetRotation   = refl.FindFunction("Function Engine.PrimitiveComponent.SetRotation");
    m_fnCompSetTrans      = refl.FindFunction("Function Engine.PrimitiveComponent.SetTranslation");
    m_fnCompSetActorCol   = refl.FindFunction("Function Engine.PrimitiveComponent.SetActorCollision");
    m_fnDoorBreak         = refl.FindFunction("Function OLGame.OLDoor.BreakDoor");
    m_fnDoorOnStateChg    = refl.FindFunction("Function OLGame.OLDoor.OnStateChanged");
    m_fnWinScriptBreak    = refl.FindFunction("Function OLGame.OLWindow.ScriptBreakWindow");
    m_fnBlockDisable      = refl.FindFunction("Function OLGame.OLBlockingObject.OnDisable");
    m_fnBlockEnable       = refl.FindFunction("Function OLGame.OLBlockingObject.OnEnable");
    m_fnCsaSetEnabled     = refl.FindFunction("Function OLGame.OLCSA.SetEnabled");
    m_fnBotMoveToPoint    = refl.FindFunction("Function OLGame.OLBot.MoveToPoint");
    m_fnEnemyPlayFullBody = refl.FindFunction("Function OLGame.OLEnemyPawn.PlayFullBodyAnim");
    m_fnEnemyStartMoving  = refl.FindFunction("Function OLGame.OLEnemyPawn.StartMoving");
    m_fnEnemyStopMoving   = refl.FindFunction("Function OLGame.OLEnemyPawn.StopMoving");
    m_fnEnemyStartAttack  = refl.FindFunction("Function OLGame.OLEnemyPawn.StartNormalAttack");
    m_fnEnemyShowWeapon   = refl.FindFunction("Function OLGame.OLEnemyPawn.ShowWeapon");
    m_fnEnemyHideWeapon   = refl.FindFunction("Function OLGame.OLEnemyPawn.HideWeapon");
    m_fnSlotGetPlayedAnim = refl.FindFunction("Function Engine.AnimNodeSlot.GetPlayedAnimation");
    m_fnSlotGetCustomSeq  = refl.FindFunction("Function Engine.AnimNodeSlot.GetCustomAnimNodeSeq");
    m_fnSlotStopCustomAnim = refl.FindFunction("Function Engine.AnimNodeSlot.StopCustomAnim");
    m_fnSeqForceActInput  = refl.FindFunction("Function Engine.SequenceOp.ForceActivateInput");
    m_fnSeqEvCheckAct     = refl.FindFunction("Function Engine.SequenceEvent.CheckActivate");
    m_fnInterpAddDirector = refl.FindFunction("Function Engine.SeqAct_Interp.AddPlayerToDirectorTracks");
    m_fnInterpSetPos      = refl.FindFunction("Function Engine.SeqAct_Interp.SetPosition");
    m_fnHeroTakeDamage    = refl.FindFunction("Function OLGame.OLHero.TakeDamage");
    m_fnHeroResetTeleport = refl.FindFunction("Function OLGame.OLHero.ResetAfterTeleport");
    m_fnActorSetPhysics   = refl.FindFunction("Function Engine.Actor.SetPhysics");
    m_fnGetBoneLocation   = refl.FindFunction("Function Engine.SkeletalMeshComponent.GetBoneLocation");

    if (auto* clsActor = refl.FindClass("Class Engine.Actor")) {
        m_actorLocOff            = refl.FindPropertyOffset(clsActor, "Location");
        m_actorRotOff            = refl.FindPropertyOffset(clsActor, "Rotation");
        m_actorVelOff            = refl.FindPropertyOffset(clsActor, "Velocity");
        m_actorAccelOff          = refl.FindPropertyOffset(clsActor, "Acceleration");
        m_actorPhysicsOff        = refl.FindPropertyOffset(clsActor, "Physics");
        m_actorWorldInfoOff      = refl.FindPropertyOffset(clsActor, "WorldInfo");
        m_propActorHidden        = refl.FindProperty(clsActor, "bHidden");
        m_propActorDeleteMe      = refl.FindProperty(clsActor, "bDeleteMe");
        m_propActorPendingDelete = refl.FindProperty(clsActor, "bPendingDelete");
        m_propActorCollideWorld  = refl.FindProperty(clsActor, "bCollideWorld");
        m_propActorCollideActors = refl.FindProperty(clsActor, "bCollideActors");
        m_propActorBlockActors   = refl.FindProperty(clsActor, "bBlockActors");
    }
    if (auto* clsWorldInfo = refl.FindClass("Class Engine.WorldInfo")) {
        m_worldTimeSecOff  = refl.FindPropertyOffset(clsWorldInfo, "TimeSeconds");
        m_worldGameOff     = refl.FindPropertyOffset(clsWorldInfo, "Game");
        m_worldPawnListOff = refl.FindPropertyOffset(clsWorldInfo, "PawnList");
    }
    if (auto* clsPawn = refl.FindClass("Class Engine.Pawn")) {
        m_pawnHealthOff     = refl.FindPropertyOffset(clsPawn, "Health");
        m_pawnNextOff       = refl.FindPropertyOffset(clsPawn, "NextPawn");
        m_pawnMeshOff       = refl.FindPropertyOffset(clsPawn, "Mesh");
        m_pawnDesiredRotOff = refl.FindPropertyOffset(clsPawn, "DesiredRotation");
    }
    if (auto* clsSkelComp = refl.FindClass("Class Engine.SkeletalMeshComponent")) {
        m_skelMeshAssetOff = refl.FindPropertyOffset(clsSkelComp, "SkeletalMesh");
    }
    if (auto* clsOLPawn = refl.FindClass("Class OLGame.OLPawn")) {
        m_floorGroupOff = refl.FindPropertyOffset(clsOLPawn, "FloorMaterialGroup");
        m_lastFootTimeOff = refl.FindPropertyOffset(clsOLPawn, "LastFootstepTime");
        m_lastSurfaceOff = refl.FindPropertyOffset(clsOLPawn, "LastSurfaceType");
        m_floorPropertyOff = refl.FindPropertyOffset(clsOLPawn, "CachedFloorMaterialProperty");
        m_olPawnRealVelOff      = refl.FindPropertyOffset(clsOLPawn, "RealVelocity");
        m_olPawnPrevLocOff      = refl.FindPropertyOffset(clsOLPawn, "PreviousLocation");
        m_olPawnLocoModeOff     = refl.FindPropertyOffset(clsOLPawn, "LocomotionMode");
        m_olPawnSpecialMoveOff  = refl.FindPropertyOffset(clsOLPawn, "SpecialMove");
        m_olPawnFullBodySlotOff = refl.FindPropertyOffset(clsOLPawn, "FullBodyAnimSlot");
        m_olPawnMoveAnimsOff    = refl.FindPropertyOffset(clsOLPawn, "PlayingSpecialMoveAnims");
        m_propPlayingMoveAnim   = refl.FindProperty(clsOLPawn, "bPlayingSpecialMoveAnim");
        auto* clsHeroNodes = refl.FindClass("Class OLGame.OLHero");
        auto* heroNodes    = refl.FindObjectByFullName("ScriptStruct OLGame.OLHero.HeroAnimNodes");
        m_heroBandageAnimOff = clsHeroNodes ? refl.FindPropertyOffset(clsHeroNodes, "AnimNameUseBandage") : -1;
        m_smUseBandage = refl.FindEnumValue("Enum OLGame.OLPawn.ESpecialMoveType", "SMT_UseBandage", -1);
        const int nodesOff = clsHeroNodes ? refl.FindPropertyOffset(clsHeroNodes, "AnimNodes") : -1;
        const char* const armSlots[3] = { "RightArmAnimSlot", "RightArmNoCamSpaceAnimSlot", "LeftArmAnimSlot" };
        for (int i = 0; i < 3; ++i) {
            const int off = heroNodes ? refl.FindPropertyOffset(heroNodes, armSlots[i]) : -1;
            m_heroArmSlotOff[i] = nodesOff >= 0 && off >= 0 ? nodesOff + off : -1;
        }
        m_olPawnLeftFootOff     = refl.FindPropertyOffset(clsOLPawn, "LeftFootBoneName");
        m_olPawnRightFootOff    = refl.FindPropertyOffset(clsOLPawn, "RightFootBoneName");
        m_propPawnColDisabled   = refl.FindProperty(clsOLPawn, "bCollisionDisabled");
    }
    if (auto* clsPrimComp = refl.FindClass("Class Engine.PrimitiveComponent")) {
        m_compRotOff   = refl.FindPropertyOffset(clsPrimComp, "Rotation");
        m_compTransOff = refl.FindPropertyOffset(clsPrimComp, "Translation");
        m_primCompLtwOff = refl.FindPropertyOffset(clsPrimComp, "LocalToWorld");
    }
    if (auto* clsStatComp = refl.FindClass("Class Engine.StaticMeshComponent")) {
        m_staticMeshOff = refl.FindPropertyOffset(clsStatComp, "StaticMesh");
    }
    if (m_clsOLGame) {
        m_gameCurCpOff  = refl.FindPropertyOffset(m_clsOLGame, "CurrentCheckpointName");
        m_gamePendCpOff = refl.FindPropertyOffset(m_clsOLGame, "PendingCheckpointName");
    }
    if (m_clsOLCheckpoint) {
        m_cpNameOff         = refl.FindPropertyOffset(m_clsOLCheckpoint, "CheckpointName");
        m_cpPersistLevelOff = refl.FindPropertyOffset(m_clsOLCheckpoint, "PersistentLevelName");
    }
    if (auto* clsPC = refl.FindClass("Class Engine.PlayerController")) {
        m_pcMyHudOff      = refl.FindPropertyOffset(clsPC, "myHUD");
        m_propPcCinematic = refl.FindProperty(clsPC, "bCinematicMode");
    }
    if (auto* clsOLPC = refl.FindClass("Class OLGame.OLPlayerController")) {
        m_pcSndStopMusicOff      = refl.FindPropertyOffset(clsOLPC, "SndStopAllMusic");
        m_pcSndResetMixOff       = refl.FindPropertyOffset(clsOLPC, "SndResetMixStates");
        m_pcAiMusicOff           = refl.FindPropertyOffset(clsOLPC, "AIMusic");
        m_pcOvrMusicStateOff     = refl.FindPropertyOffset(clsOLPC, "OverriddenMusicState");
        m_pcAiDistOff            = refl.FindPropertyOffset(clsOLPC, "AIDistance");
        m_pcOvrMusicDistOff      = refl.FindPropertyOffset(clsOLPC, "OverriddenMusicDistance");
        m_pcMusicGroupOff        = refl.FindPropertyOffset(clsOLPC, "MusicAIStateGroup");
        m_pcMusicNoneOff         = refl.FindPropertyOffset(clsOLPC, "MusicAIStateNone");
        m_pcMusicPatrolOff       = refl.FindPropertyOffset(clsOLPC, "MusicAIStatePatrol");
        m_pcMusicInvestOff       = refl.FindPropertyOffset(clsOLPC, "MusicAIStateInvestigate");
        m_pcMusicChaseOff        = refl.FindPropertyOffset(clsOLPC, "MusicAIStateChase");
        m_pcAiDistRtpcOff        = refl.FindPropertyOffset(clsOLPC, "AIDistanceRTPC");
        m_propPcOverriddenMusic  = refl.FindProperty(clsOLPC, "bOverriddenMusic");
        m_propPcOverrideMusicMin = refl.FindProperty(clsOLPC, "bOverrideMusicStateAsMinimum");
        m_propPcFlushing         = refl.FindProperty(clsOLPC, "bFlushingStreaming");
        m_propPcBlockedLoad    = refl.FindProperty(clsOLPC, "bBlockedOnLoading");
        m_propPcLoadingOverlay = refl.FindProperty(clsOLPC, "bShowingLoadingOverlay");
        m_propPcKismetLoad     = refl.FindProperty(clsOLPC, "bShowingKismetControlledLoadingScreen");
        m_propPcTravelling     = refl.FindProperty(clsOLPC, "bTravellingToCheckpoint");
    }
    if (m_fnClearPause) {
        m_clearPausePcOff     = refl.FindPropertyOffset(m_fnClearPause, "PC");
        m_clearPauseParmsSize = refl.GetFunctionParmsSize(m_fnClearPause);
    }
    if (m_clsOLDoor) {
        m_doorMainMeshOff     = refl.FindPropertyOffset(m_clsOLDoor, "DoorMainMesh");
        m_doorLockPartAOff    = refl.FindPropertyOffset(m_clsOLDoor, "LockPartA");
        m_doorLockPartBOff    = refl.FindPropertyOffset(m_clsOLDoor, "LockPartB");
        m_doorLockPartCOff    = refl.FindPropertyOffset(m_clsOLDoor, "LockPartC");
        m_doorBlockColOff     = refl.FindPropertyOffset(m_clsOLDoor, "BlockingCollision");
        m_doorStateOff        = refl.FindPropertyOffset(m_clsOLDoor, "DoorState");
        m_doorBreakStateOff   = refl.FindPropertyOffset(m_clsOLDoor, "DoorBreakState");
        m_doorOpenRatioOff    = refl.FindPropertyOffset(m_clsOLDoor, "OpenRatio");
        m_doorTargetOpenOff   = refl.FindPropertyOffset(m_clsOLDoor, "TargetOpenRatio");
        m_doorLockedRatioOff  = refl.FindPropertyOffset(m_clsOLDoor, "LockedRatio");
        m_doorTargetLockedOff = refl.FindPropertyOffset(m_clsOLDoor, "TargetLockedRatio");
        m_doorUserOff         = refl.FindPropertyOffset(m_clsOLDoor, "DoorUser");
        m_doorGuidOff         = refl.FindPropertyOffset(m_clsOLDoor, "DoorGuid");
        m_propDoorLocked      = refl.FindProperty(m_clsOLDoor, "bLocked");
        m_propDoorBlocked     = refl.FindProperty(m_clsOLDoor, "bBlocked");
        m_propDoorBrokenFwd   = refl.FindProperty(m_clsOLDoor, "bBrokenForward");
        m_propDoorAnimLock    = refl.FindProperty(m_clsOLDoor, "bAnimatingLockHandle");
        m_propDoorKnownLocked = refl.FindProperty(m_clsOLDoor, "bKnownLocked");
        m_propDoorOpenedByPly = refl.FindProperty(m_clsOLDoor, "bWasOpenedByPlayer");
    }
    if (m_clsOLWindow) {
        m_winStateOff         = refl.FindPropertyOffset(m_clsOLWindow, "WindowState");
        m_winOpenRatioOff     = refl.FindPropertyOffset(m_clsOLWindow, "OpenRatio");
        m_winTargetOpenOff    = refl.FindPropertyOffset(m_clsOLWindow, "TargetOpenRatio");
        m_winMovingMeshOff    = refl.FindPropertyOffset(m_clsOLWindow, "MovingWindowMesh");
        m_winBrokenMeshOff    = refl.FindPropertyOffset(m_clsOLWindow, "BrokenMesh");
        m_winUserOff          = refl.FindPropertyOffset(m_clsOLWindow, "WindowUser");
        m_winGuidOff          = refl.FindPropertyOffset(m_clsOLWindow, "WindowGuid");
        m_propWinDisabled     = refl.FindProperty(m_clsOLWindow, "bDisabled");
        m_propWinOpenedPlayer = refl.FindProperty(m_clsOLWindow, "bWasOpenedByPlayer");
        m_propWinOpenedInside = refl.FindProperty(m_clsOLWindow, "bWasOpenedByPlayerFromInside");
    }
    if (m_clsOLBasementWin) {
        m_bwinMeshOff         = refl.FindPropertyOffset(m_clsOLBasementWin, "WindowMesh");
        m_propBwinDisabled    = refl.FindProperty(m_clsOLBasementWin, "bDisabled");
        m_propBwinInteracting = refl.FindProperty(m_clsOLBasementWin, "bHeroInteracting");
    }
    if (m_clsOLWardrobe) {
        m_wardLeftAngleOff  = refl.FindPropertyOffset(m_clsOLWardrobe, "InsideLeftDoorDesiredAngle");
        m_wardRightAngleOff = refl.FindPropertyOffset(m_clsOLWardrobe, "InsideRightDoorDesiredAngle");
        m_wardLeftMeshOff   = refl.FindPropertyOffset(m_clsOLWardrobe, "InsideLeftDoorMesh");
        m_wardRightMeshOff  = refl.FindPropertyOffset(m_clsOLWardrobe, "InsideRightDoorMesh");
        m_propWardLeftEn    = refl.FindProperty(m_clsOLWardrobe, "bInsideLeftDoorEnabled");
        m_propWardRightEn   = refl.FindProperty(m_clsOLWardrobe, "bInsideRightDoorEnabled");
    }
    if (m_clsOLHidingBarrel) {
        m_barrelCoverMeshOff = refl.FindPropertyOffset(m_clsOLHidingBarrel, "CoverMesh");
        m_propBarrelHasCover = refl.FindProperty(m_clsOLHidingBarrel, "bHasCover");
        m_propBarrelEnabled  = refl.FindProperty(m_clsOLHidingBarrel, "bEnabled");
        m_propBarrelInteract = refl.FindProperty(m_clsOLHidingBarrel, "bHeroInteracting");
    }
    if (m_clsOLPushable) {
        m_pushLastPosOff     = refl.FindPropertyOffset(m_clsOLPushable, "LastUncollidedPosition");
        m_pushLastDispOff    = refl.FindPropertyOffset(m_clsOLPushable, "LastUncollidedDisplacement");
        m_pushCurDispOff     = refl.FindPropertyOffset(m_clsOLPushable, "CurrentDisplacement");
        m_pushGuidOff        = refl.FindPropertyOffset(m_clsOLPushable, "StateGUID");
        m_propPushEnabled    = refl.FindProperty(m_clsOLPushable, "bEnabled");
        m_propPushPhysActive = refl.FindProperty(m_clsOLPushable, "bPhysicsActive");
    }
    if (m_clsOLBashable) {
        m_bashMeshOff       = refl.FindPropertyOffset(m_clsOLBashable, "Mesh");
        m_propBashEnabled   = refl.FindProperty(m_clsOLBashable, "bEnabled");
        m_propBashBreaking  = refl.FindProperty(m_clsOLBashable, "bBreaking");
        m_propBashBroken    = refl.FindProperty(m_clsOLBashable, "bBroken");
        m_propBashBrokenFwd = refl.FindProperty(m_clsOLBashable, "bBrokenFwd");
    }
    if (m_clsOLBlocking) {
        m_blockMeshOff     = refl.FindPropertyOffset(m_clsOLBlocking, "Mesh");
        m_propBlockEnabled = refl.FindProperty(m_clsOLBlocking, "bEnabled");
    }
    if (m_clsOLCSA) {
        m_csaTrigCountOff   = refl.FindPropertyOffset(m_clsOLCSA, "TriggerCount");
        m_csaAnimPropOff    = refl.FindPropertyOffset(m_clsOLCSA, "AnimatedProp");
        m_propMarkerEnabled = refl.FindProperty(m_clsOLCSA, "bEnabled");
    }
    if (m_clsOLStoryPickup) {
        m_pickupMeshOff      = refl.FindPropertyOffset(m_clsOLStoryPickup, "PickupMesh");
        m_propPickupUsed     = refl.FindProperty(m_clsOLStoryPickup, "bUsed");
        m_propPickupDisabled = refl.FindProperty(m_clsOLStoryPickup, "bDisabled");
    }
    if (m_clsOLGameStateList) {
        m_gsListArrayOff = refl.FindPropertyOffset(m_clsOLGameStateList, "GameStateList");
    }
    if (m_clsOLEnemyPawn) {
        m_enemyBotOff          = refl.FindPropertyOffset(m_clsOLEnemyPawn, "Bot");
        m_enemyLocoModeOff     = refl.FindPropertyOffset(m_clsOLEnemyPawn, "LocoMode");
        m_enemyRotModeOff      = refl.FindPropertyOffset(m_clsOLEnemyPawn, "RotationMode");
        m_enemyAnimStyleOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "AnimStyle");
        m_enemyTargetVelOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "TargetVelocity");
        m_enemyTargetYawOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "TargetYaw");
        m_enemyBaseVelOff      = refl.FindPropertyOffset(m_clsOLEnemyPawn, "BaseVelocity");
        m_enemyBaseTgtVelOff   = refl.FindPropertyOffset(m_clsOLEnemyPawn, "BaseTargetVelocity");
        m_enemyInstTgtSpdOff   = refl.FindPropertyOffset(m_clsOLEnemyPawn, "InstantTargetSpeed");
        m_enemyGndSpdTgtOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "GroundSpeedTarget");
        m_enemyWeaponOff       = refl.FindPropertyOffset(m_clsOLEnemyPawn, "Weapon");
        m_enemyFlashlightOff   = refl.FindPropertyOffset(m_clsOLEnemyPawn, "Flashlight");
        m_enemyAtkDamageOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "AttackNormalDamage");
        m_enemyAnimNodesOff    = refl.FindPropertyOffset(m_clsOLEnemyPawn, "AnimNodes");
        m_propEnemyAnticipate  = refl.FindProperty(m_clsOLEnemyPawn, "bAnticipatingAttack");
    }
    m_clsOLBot = refl.FindClass("Class OLGame.OLBot");
    if (m_clsOLBot) {
        m_botEnemyPawnOff      = refl.FindPropertyOffset(m_clsOLBot, "EnemyPawn");
        m_botSightCompOff      = refl.FindPropertyOffset(m_clsOLBot, "SightComponent");
        m_botNavHandleOff      = refl.FindPropertyOffset(m_clsOLBot, "OLNavHandle");
        m_botSpawnerActOff     = refl.FindPropertyOffset(m_clsOLBot, "SpawnerAct");
        m_botActivityOff       = refl.FindPropertyOffset(m_clsOLBot, "CurrentActivity");
        m_propBotBrainDead     = refl.FindProperty(m_clsOLBot, "bBrainDead");
        m_propBotOpeningDoor   = refl.FindProperty(m_clsOLBot, "bOpeningDoor");
        m_propBotBreachingDoor = refl.FindProperty(m_clsOLBot, "bBreachingDoor");
    }
    if (auto* clsSight = refl.FindClass("Class OLGame.OLAISightComponent")) {
        m_propSightCanSee = refl.FindProperty(clsSight, "CanSeeTarget");
    }
    if (auto* clsAF = refl.FindClass("Class Engine.SeqAct_ActorFactory")) {
        m_afSpawnCountOff   = refl.FindPropertyOffset(clsAF, "SpawnCount");
        m_afSpawnedCountOff = refl.FindPropertyOffset(clsAF, "SpawnedCount");
        m_propAfEnabled     = refl.FindProperty(clsAF, "bEnabled");
        m_propAfCheckCol    = refl.FindProperty(clsAF, "bCheckSpawnCollision");
    }
    if (auto* clsSlot = refl.FindClass("Class Engine.AnimNodeSlot")) {
        m_clsAnimSlot = clsSlot;
        m_propSlotPlayingCust = refl.FindProperty(clsSlot, "bIsPlayingCustomAnim");
    }
    if (auto* clsSeq = refl.FindClass("Class Engine.AnimNodeSequence")) {
        m_clsAnimSequence = clsSeq;
        m_seqAnimNameOff = refl.FindPropertyOffset(clsSeq, "AnimSeqName");
        m_seqCurTimeOff  = refl.FindPropertyOffset(clsSeq, "CurrentTime");
        m_seqRateOff     = refl.FindPropertyOffset(clsSeq, "Rate");
        m_propSeqLooping = refl.FindProperty(clsSeq, "bLooping");
        m_propSeqPlaying = refl.FindProperty(clsSeq, "bPlaying");
    }
    if (auto* clsLocoAnim = refl.FindClass("Class OLGame.OLAnimLocomotion")) {
        m_locoAnimSliderOff    = refl.FindPropertyOffset(clsLocoAnim, "SliderPosition");
        m_locoAnimActiveIdxOff = refl.FindPropertyOffset(clsLocoAnim, "ActiveChildIdx");
        m_locoAnimStateOff     = refl.FindPropertyOffset(clsLocoAnim, "AnimState");
    }

    // Offsety i rozmiary parametrow UFunction
    if (m_fnStartAtCP) {
        m_startCpStrOff    = refl.FindPropertyOffset(m_fnStartAtCP, "CheckpointStr");
        m_startCpSaveOff   = refl.FindPropertyOffset(m_fnStartAtCP, "bSaveToDisk");
        m_startCpParmsSize = refl.GetFunctionParmsSize(m_fnStartAtCP);
    }
    if (m_fnSetLocation) {
        m_setLocVecOff    = refl.FindPropertyOffset(m_fnSetLocation, "NewLocation");
        m_setLocRetOff    = refl.FindPropertyOffset(m_fnSetLocation, "ReturnValue");
        m_setLocParmsSize = refl.GetFunctionParmsSize(m_fnSetLocation);
    }
    if (m_fnSetRotation) {
        m_setRotRotOff    = refl.FindPropertyOffset(m_fnSetRotation, "NewRotation");
        m_setRotParmsSize = refl.GetFunctionParmsSize(m_fnSetRotation);
    }
    if (m_fnSetHidden) {
        m_setHidBoolOff   = refl.FindPropertyOffset(m_fnSetHidden, "bNewHidden");
        m_setHidParmsSize = refl.GetFunctionParmsSize(m_fnSetHidden);
    }
    if (m_fnSetCollision) {
        m_propSetColCol   = refl.FindProperty(m_fnSetCollision, "bNewColActors");
        m_propSetColBlk   = refl.FindProperty(m_fnSetCollision, "bNewBlockActors");
        m_propSetColIgn   = refl.FindProperty(m_fnSetCollision, "bNewIgnoreEncroachers");
        m_setColParmsSize = refl.GetFunctionParmsSize(m_fnSetCollision);
    }
    if (m_fnCompSetRotation) {
        m_compRotParamOff  = refl.FindPropertyOffset(m_fnCompSetRotation, "NewRotation");
        m_compRotParmsSize = refl.GetFunctionParmsSize(m_fnCompSetRotation);
    }
    if (m_fnCompSetTrans) {
        m_compTransParamOff  = refl.FindPropertyOffset(m_fnCompSetTrans, "NewTranslation");
        m_compTransParmsSize = refl.GetFunctionParmsSize(m_fnCompSetTrans);
    }
    if (m_fnCompSetHidden) {
        m_compHidBoolOff   = refl.FindPropertyOffset(m_fnCompSetHidden, "NewHidden");
        m_compHidParmsSize = refl.GetFunctionParmsSize(m_fnCompSetHidden);
    }
    if (m_fnCompSetActorCol) {
        m_compColColOff    = refl.FindPropertyOffset(m_fnCompSetActorCol, "NewCollideActors");
        m_compColBlkOff    = refl.FindPropertyOffset(m_fnCompSetActorCol, "NewBlockActors");
        m_compColParmsSize = refl.GetFunctionParmsSize(m_fnCompSetActorCol);
    }
    if (m_fnDoorBreak) {
        m_doorBrkBreakerOff = refl.FindPropertyOffset(m_fnDoorBreak, "Breaker");
        m_doorBrkRevOff     = refl.FindPropertyOffset(m_fnDoorBreak, "bReversed");
        m_doorBrkParmsSize  = refl.GetFunctionParmsSize(m_fnDoorBreak);
    }
    if (m_fnWinScriptBreak) {
        m_winBrkTrigOff   = refl.FindPropertyOffset(m_fnWinScriptBreak, "Triggerer");
        m_winBrkParmsSize = refl.GetFunctionParmsSize(m_fnWinScriptBreak);
    }
    if (m_fnCsaSetEnabled) {
        m_csaEnParamOff  = refl.FindPropertyOffset(m_fnCsaSetEnabled, "bNewEnabled");
        m_csaEnParmsSize = refl.GetFunctionParmsSize(m_fnCsaSetEnabled);
    }
    if (m_fnBotMoveToPoint) {
        m_botMoveDestOff   = refl.FindPropertyOffset(m_fnBotMoveToPoint, "Dest");
        m_botMoveFocusOff  = refl.FindPropertyOffset(m_fnBotMoveToPoint, "ViewFocus");
        m_botMoveOffsetOff = refl.FindPropertyOffset(m_fnBotMoveToPoint, "DesiredOffset");
        m_botMoveParmsSize = refl.GetFunctionParmsSize(m_fnBotMoveToPoint);
    }
    if (m_fnInterpAddDirector) {
        m_interpDirPcOff     = refl.FindPropertyOffset(m_fnInterpAddDirector, "PC");
        m_interpDirParmsSize = refl.GetFunctionParmsSize(m_fnInterpAddDirector);
    }
    if (m_fnInterpSetPos) {
        m_interpSetPosValOff = refl.FindPropertyOffset(m_fnInterpSetPos, "NewPosition");
        m_propInterpSetJump  = refl.FindProperty(m_fnInterpSetPos, "bJump");
        m_interpSetPosSize   = refl.GetFunctionParmsSize(m_fnInterpSetPos);
    }
    if (m_fnActorSetPhysics) {
        m_setPhysParamOff  = refl.FindPropertyOffset(m_fnActorSetPhysics, "newPhysics");
        m_setPhysParmsSize = refl.GetFunctionParmsSize(m_fnActorSetPhysics);
    }
    if (m_fnEnemyPlayFullBody) {
        m_playFBANameOff     = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "AnimName");
        m_playFBARateOff     = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "Rate");
        m_playFBABlendInOff  = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "BlendInTime");
        m_playFBABlendOutOff = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "BlendOutTime");
        m_propPlayFBA_Loop   = refl.FindProperty(m_fnEnemyPlayFullBody, "bLooping");
        m_playFBAStartOff    = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "StartTime");
        m_playFBAEndOff      = refl.FindPropertyOffset(m_fnEnemyPlayFullBody, "EndTime");
        m_playFBAParmsSize   = refl.GetFunctionParmsSize(m_fnEnemyPlayFullBody);
    }
    if (m_fnSlotGetPlayedAnim) {
        m_slotGetAnimRetOff = refl.FindPropertyOffset(m_fnSlotGetPlayedAnim, "ReturnValue");
        m_slotGetAnimSize   = refl.GetFunctionParmsSize(m_fnSlotGetPlayedAnim);
    }
    if (m_fnSlotGetCustomSeq) {
        m_slotGetSeqRetOff = refl.FindPropertyOffset(m_fnSlotGetCustomSeq, "ReturnValue");
        m_slotGetSeqSize   = refl.GetFunctionParmsSize(m_fnSlotGetCustomSeq);
    }
    if (m_fnSlotStopCustomAnim) {
        m_slotStopBlendOff = refl.FindPropertyOffset(m_fnSlotStopCustomAnim, "BlendOutTime");
        m_slotStopSize     = refl.GetFunctionParmsSize(m_fnSlotStopCustomAnim);
    }
    if (m_fnSeqForceActInput) {
        m_seqForceIdxOff    = refl.FindPropertyOffset(m_fnSeqForceActInput, "InputIdx");
        m_seqForceParmsSize = refl.GetFunctionParmsSize(m_fnSeqForceActInput);
    }
    if (m_fnHeroTakeDamage) {
        m_heroDmgAmtOff    = refl.FindPropertyOffset(m_fnHeroTakeDamage, "Damage");
        m_heroDmgHitLocOff = refl.FindPropertyOffset(m_fnHeroTakeDamage, "HitLocation");
        m_heroDmgMomOff    = refl.FindPropertyOffset(m_fnHeroTakeDamage, "Momentum");
        m_heroDmgCauserOff = refl.FindPropertyOffset(m_fnHeroTakeDamage, "DamageCauser");
        m_heroDmgParmsSize = refl.GetFunctionParmsSize(m_fnHeroTakeDamage);
    }
    if (m_fnGetBoneLocation) {
        m_getBoneNameOff   = refl.FindPropertyOffset(m_fnGetBoneLocation, "BoneName");
        m_getBoneSpaceOff  = refl.FindPropertyOffset(m_fnGetBoneLocation, "Space");
        m_getBoneRetOff    = refl.FindPropertyOffset(m_fnGetBoneLocation, "ReturnValue");
        m_getBoneParmsSize = refl.GetFunctionParmsSize(m_fnGetBoneLocation);
    }
    if (auto* clsSeqObj = refl.FindClass("Class Engine.SequenceObject")) {
        m_seqObjParentOff = refl.FindPropertyOffset(clsSeqObj, "ParentSequence");
    }
    if (auto* clsSeqOp = refl.FindClass("Class Engine.SequenceOp")) {
        m_seqOpActivatorOff = refl.FindPropertyOffset(clsSeqOp, "ActivatorSeqOp");
        m_seqOpActCountOff  = refl.FindPropertyOffset(clsSeqOp, "ActivateCount");
        m_seqOpLastInOff    = refl.FindPropertyOffset(clsSeqOp, "LastActivatedInputLink");
        m_inputLinksOff     = refl.FindPropertyOffset(clsSeqOp, "InputLinks");
        m_outputLinksOff    = refl.FindPropertyOffset(clsSeqOp, "OutputLinks");
        m_seqOpLastOutOff   = refl.FindPropertyOffset(clsSeqOp, "LastActivatedOutputLink");
    }
    if (m_clsOLSeqActArrow) {
        m_propArrowOpRunning = refl.FindProperty(m_clsOLSeqActArrow, "bRunning");
    }
    if (m_clsOLSeqActArrowGen) {
        m_propArrowGenRunning = refl.FindProperty(m_clsOLSeqActArrowGen, "bRunning");
        m_arrowGenLaunchedOff = refl.FindPropertyOffset(m_clsOLSeqActArrowGen, "NbArrowsLaunched");
    }
    if (m_clsOLNickAndLaird) {
        m_nickActiveArrowOff = refl.FindPropertyOffset(m_clsOLNickAndLaird, "ActiveArrow");
    }
    if (m_clsOLArrow) {
        m_arrowSettingsOff = refl.FindPropertyOffset(m_clsOLArrow, "Settings");
        m_arrowPreciseOff  = refl.FindPropertyOffset(m_clsOLArrow, "PreciseTravel");
    }
    if (m_clsSeqEvent) {
        m_seqEvOriginatorOff = refl.FindPropertyOffset(m_clsSeqEvent, "Originator");
        m_seqEvTrigCountOff  = refl.FindPropertyOffset(m_clsSeqEvent, "TriggerCount");
        m_seqEvMaxTrigOff    = refl.FindPropertyOffset(m_clsSeqEvent, "MaxTriggerCount");
        m_propSeqEvEnabled   = refl.FindProperty(m_clsSeqEvent, "bEnabled");
    }
    if (m_clsSeqInterp) {
        m_interpPosOff      = refl.FindPropertyOffset(m_clsSeqInterp, "Position");
        m_interpCamCutsOff  = refl.FindPropertyOffset(m_clsSeqInterp, "CameraCuts");
        m_propInterpPlaying = refl.FindProperty(m_clsSeqInterp, "bIsPlaying");
        m_propInterpLooping = refl.FindProperty(m_clsSeqInterp, "bLooping");
    }
    if (m_fnSeqEvCheckAct) {
        m_evCheckOrigOff     = refl.FindPropertyOffset(m_fnSeqEvCheckAct, "InOriginator");
        m_evCheckInstOff     = refl.FindPropertyOffset(m_fnSeqEvCheckAct, "InInstigator");
        m_propEvCheckTest    = refl.FindProperty(m_fnSeqEvCheckAct, "bTest");
        m_propEvCheckPushTop = refl.FindProperty(m_fnSeqEvCheckAct, "bPushTop");
        m_propEvCheckRet     = refl.FindProperty(m_fnSeqEvCheckAct, "ReturnValue");
        m_evCheckParmsSize   = refl.GetFunctionParmsSize(m_fnSeqEvCheckAct);
    }
    if (m_clsOLHUD) {
        m_hudSubQueueOff  = refl.FindPropertyOffset(m_clsOLHUD, "SubtitleQueue");
        m_hudCurSubOff    = refl.FindPropertyOffset(m_clsOLHUD, "CurrentSubtitle");
        m_hudSubStrOff    = refl.FindPropertyOffset(m_clsOLHUD, "SubtitlesString");
        m_hudSubScreenOff = refl.FindPropertyOffset(m_clsOLHUD, "SubtitleScreen");
        m_hudObjScreenOff = refl.FindPropertyOffset(m_clsOLHUD, "ObjectiveScreen");
        m_hudCurObjOff    = refl.FindPropertyOffset(m_clsOLHUD, "CurrentObjectiveText");
        m_propHudShowSubs = refl.FindProperty(m_clsOLHUD, "bShowSubtitles");
    }
    if (m_fnHudShowSubtitle) {
        m_showSubStrOff    = refl.FindPropertyOffset(m_fnHudShowSubtitle, "MessageText");
        m_showSubParmsSize = refl.GetFunctionParmsSize(m_fnHudShowSubtitle);
    }
    if (m_fnHudShowingSub) {
        m_showingSubRetOff    = refl.FindPropertyOffset(m_fnHudShowingSub, "ReturnValue");
        m_showingSubParmsSize = refl.GetFunctionParmsSize(m_fnHudShowingSub);
    }
    if (m_fnHudShowObjective) {
        m_showObjStrOff    = refl.FindPropertyOffset(m_fnHudShowObjective, "ObjectiveText");
        m_showObjParmsSize = refl.GetFunctionParmsSize(m_fnHudShowObjective);
    }

    if (m_lmCinematic < 0) m_lmCinematic = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Cinematic", -1);
    m_lmWalk = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Walk", -1);
    m_lmDeathGrip        = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_DeathGrip", -1);
    m_lmHiddenWardrobe   = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_HiddenInWardrobe", -1);
    m_lmHiddenBarrel     = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_HiddenInBarrel", -1);
    m_lmHiddenUnderwater = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_HiddenUnderwater", -1);
    m_lmBed              = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Bed", -1);
    m_lmLocker           = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Locker", -1);
    auto activity = [&](const char* name) {
        return refl.FindEnumValue("Enum OLGame.OLBot.EAIActivity", name, -1);
    };
    m_aiaChase = activity("AIA_Chase");
    m_aiaScripted = activity("AIA_Scripted");
    m_aiaMatinee = activity("AIA_Matinee");
    m_aiaPaired = activity("AIA_PairedWalk");
    m_aiaAmbush = activity("AIA_Ambush");
    m_aiaInvestigate = activity("AIA_Investigate");
    m_aiaPatrol = activity("AIA_Patrol");
    m_aiaIdle = activity("AIA_Idle");
    m_disturbNormal  = refl.FindEnumValue("Enum OLGame.OLBot.DisturbanceType", "DT_Normal", -1);
    m_disturbGoThere = refl.FindEnumValue("Enum OLGame.OLBot.DisturbanceReactionType", "DRT_StraightToInvestigate", -1);
    if (m_clsOLBot) m_botScriptDisturbOff = refl.FindPropertyOffset(m_clsOLBot, "ScriptedDisturbance");
    m_fnFastTrace = refl.FindFunction("Function Engine.Actor.FastTrace");
    if (m_fnFastTrace) {
        m_traceStart = refl.FindPropertyOffset(m_fnFastTrace, "TraceStart");
        m_traceEnd = refl.FindPropertyOffset(m_fnFastTrace, "TraceEnd");
        m_traceExtent = refl.FindPropertyOffset(m_fnFastTrace, "BoxExtent");
        auto* result = refl.FindProperty(m_fnFastTrace, "ReturnValue");
        m_traceResult = result ? refl.GetPropertyOffset(result) : -1;
        m_traceMask = result ? refl.GetBoolPropertyBitMask(result) : 0;
        m_traceSize = refl.GetFunctionParmsSize(m_fnFastTrace);
    }

    O2_LOG_INFO("WorldSync v10: gotowy | LockParts=%X/%X/%X DoorOnChg=%p BotMove=%p(sz=%d) DirTrack=%p LM_Cine=%d LM_DG=%d Chase=%d",
                m_doorLockPartAOff, m_doorLockPartBOff, m_doorLockPartCOff,
                m_fnDoorOnStateChg, m_fnBotMoveToPoint, m_botMoveParmsSize,
                m_fnInterpAddDirector, m_lmCinematic, m_lmDeathGrip, m_aiaChase);
}

void WorldSync::EndSession(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* pc) {
    m_stepSender = {};
    m_stepReceiver = {};
    ResetSubtitleSync();
    if (!IsActorValidAlive(refl, pc, nullptr, 0xF60) || IsTravellingOrLoading(refl, pc)) origPE = nullptr;
    ReleaseMusic(refl, origPE, pc);
    const auto epoch = m_mapEpoch;
    for (auto& [actor, te] : m_enemies) {
        te.brain = {};
        ReleaseClientBot(refl, origPE, actor, te);
        if (epoch != m_mapEpoch) return;
    }
    m_remoteEnemies.clear();
    m_hostIdToClientActor.clear();
    m_lastRemoteSnapAt = -100.f;
}

void WorldSync::ResetOnMapChange() {
    m_stepSender = {};
    m_stepReceiver = {};
    ++m_mapEpoch;
    if (m_resyncTx.active) m_resyncTx.aborted = true;
    m_resyncRx.valid = false;
    ++m_resyncRequestId; // odpowiedz na prosbe sprzed ladowania jest juz nieaktualna
    m_resyncSendBack.clear();
    m_resyncWanted = true;
    m_resyncTimer  = 0.5f;
    m_ledger.Clear();
    m_tweens.clear();
    m_scan          = {};
    m_games.clear();
    m_gameFromWorld = false;
    m_gamesScanMs   = 0;
    m_worldInfo     = nullptr;
    m_auditItems.clear();
    m_auditNext  = 0;
    m_auditTimer = 3.0f;
    m_auditValid = false;
    m_pendingEnemyAnims.clear();
    m_tickHero   = nullptr;
    m_hasHeroPos = false;
    // Streaming can keep a pawn alive. Do not call ProcessEvent during teardown.
    for (auto& [actor, te] : m_enemies)
        ReleaseClientBot(ue3::Reflection::Get(), nullptr, actor, te);
    m_doors.clear();
    m_windows.clear();
    m_hideProps.clear();
    m_pushables.clear();
    m_worldObjects.clear();
    m_gameStateLists.clear();
    m_knownGameStates.clear();
    m_gameStateSuppress.clear();
    m_enemies.clear();
    m_remoteEnemies.clear();
    m_hostIdToClientActor.clear();
    m_aiSpawners.clear();
    m_lastSpawnerActivateAt.clear();
    m_seqEvents.clear();
    m_matinees.clear();
    m_cineActions.clear();
    m_cutsceneSuppressUntil.clear();
    m_pendingCutsceneSend = {};
    m_activeCutscenePull  = {};
    m_cutsceneAlign       = {};
    m_wasLocalInCinematic   = false;
    m_wasLocalCineLoco      = false;
    m_hasLastPreCinePos     = false;
    m_localCineHeldTime     = 0.0f;
    m_lastFiredSeqEvHash    = 0;
    m_lastFiredSeqEvOut     = 0;
    m_lastFiredSeqEvTime    = -100.0f;
    m_applyingRemoteEnemyDmg   = false;

    ResetSubtitleSync();

    m_musicPollTimer        = 0.35f;
    m_musicRtpcTimer        = 0.0f;
    m_lastSentMusicState    = 255;
    m_lastSentMusicDist     = 9999.0f;
    m_lastMusicHeartbeat    = 0.0f;
    m_hasRemoteMusic        = false;
    m_remoteMusicState      = 0;
    m_lastAppliedMusicState = 255;
    m_remoteMusicDist       = 9999.0f;
    m_applyingRemoteAudio   = false;
    m_musicCues.Clear();

    m_kismetPollTimer       = 0.4f;
    m_trackedSeqEvs.clear();
    m_trackedSeqOps.clear();
    m_trackedMatinees.clear();

    m_rescanTimer        = 0.8f;
    m_enemyScanTimer     = 0.35f;
    m_fastPollTimer      = 0.9f;
    m_slowPollTimer      = 1.2f;
    m_aiSendTimer        = 0.4f;
    m_aiEmptyHeartbeat   = 0.0f;
    m_aiDiagLogTimer     = 1.0f;
    m_lastRemoteSnapAt   = -100.0f;
    m_lastClientDamageAt = -10.0f;
    m_cpPollTimer        = 0.8f;
    m_postLoadGrace      = 2.2f;
    m_cpSettleTimer      = 0.0f;
    m_pendingBroadcastCp.clear();
    m_loggedFirstEnemy   = false;
}

WorldSync::ClassBucket WorldSync::ClassifyClass(ue3::Reflection& refl, ue3::UObject* cls) {
    if (!cls) return ClassBucket::Ignore;
    auto it = m_classBucketCache.find(cls);
    if (it != m_classBucketCache.end()) return it->second;

    ClassBucket b = ClassBucket::Ignore;
    for (ue3::UObject* cur = cls; cur; cur = refl.GetSuperField(cur)) {
        if      (cur == m_clsOLDoor)          { b = ClassBucket::Door; break; }
        else if (cur == m_clsOLWindow)        { b = ClassBucket::Window; break; }
        else if (cur == m_clsOLBasementWin)   { b = ClassBucket::BasementWindow; break; }
        else if (cur == m_clsOLWardrobe)      { b = ClassBucket::Wardrobe; break; }
        else if (cur == m_clsOLHidingBarrel)  { b = ClassBucket::Barrel; break; }
        else if (cur == m_clsOLPushable)      { b = ClassBucket::Pushable; break; }
        else if (cur == m_clsOLBashable)      { b = ClassBucket::Bashable; break; }
        else if (cur == m_clsOLBlocking)      { b = ClassBucket::Blocking; break; }
        else if (cur == m_clsOLCSA)           { b = ClassBucket::CSA; break; }
        else if (cur == m_clsOLStoryPickup)   { b = ClassBucket::StoryPickup; break; }
        else if (cur == m_clsOLGameStateList) { b = ClassBucket::GameStateList; break; }
        else if (cur == m_clsOLEnemyPawn)     { b = ClassBucket::Enemy; break; }
        else if (cur == m_clsOLSeqActAISpawn) { b = ClassBucket::AISpawner; break; }
        else if (cur == m_clsSeqEvent)        { b = ClassBucket::SeqEvent; break; }
        else if (cur == m_clsSeqInterp)       { b = ClassBucket::SeqInterp; break; }
        else if (cur == m_clsSeqCineMode)     { b = ClassBucket::SeqCineMode; break; }
        else if (cur == m_clsOLSeqActArrow || cur == m_clsOLSeqActArrowGen) {
            b = ClassBucket::SeqSyncOp;
            break;
        }
    }

    m_classBucketCache.emplace(cls, b);
    return b;
}

bool WorldSync::IsActorValidAlive(ue3::Reflection& refl, ue3::UObject* actor,
                                  ue3::UObject* expectedClass, size_t minSize) const {
    if (!actor || !refl.IsReadablePtr(actor, minSize)) return false;
    auto* gObjects = refl.GObjects();
    if (!gObjects || !gObjects->Data || gObjects->Count <= 0) return false;
    int32_t idx = refl.GetObjectIndex(actor);
    if (idx < 0 || idx >= gObjects->Count || gObjects->Data[idx] != actor) return false;
    if (m_propActorDeleteMe && ReadBool(refl, actor, m_propActorDeleteMe, false)) return false;
    if (m_propActorPendingDelete && ReadBool(refl, actor, m_propActorPendingDelete, false)) return false;
    if (expectedClass && !refl.IsA(actor, expectedClass)) return false;
    return true;
}

bool WorldSync::IsActorAliveAndSafe(ue3::Reflection& refl, ue3::UObject* actor, size_t minSize) const {
    return IsActorValidAlive(refl, actor, nullptr, minSize);
}

bool WorldSync::IsComponentValid(ue3::Reflection& refl, ue3::UObject* comp) const {
    if (!comp || !refl.IsReadablePtr(comp, 0x100)) return false;
    auto* gObjects = refl.GObjects();
    if (!gObjects || !gObjects->Data || gObjects->Count <= 0) return false;
    int32_t idx = refl.GetObjectIndex(comp);
    return (idx >= 0 && idx < gObjects->Count && gObjects->Data[idx] == comp);
}

uint64_t WorldSync::ComputeActorGuidHash(ue3::Reflection& refl, ue3::UObject* actor, int guidOff) const {
    uint64_t seed = Fnv1a64(refl.GetFullName(actor));
    if (guidOff >= 0) {
        uint8_t guid[16]{};
        if (refl.ReadAt(actor, guidOff, guid)) {
            seed = Fnv1a64(std::string_view(reinterpret_cast<const char*>(guid), 16), seed);
        }
    }
    return seed;
}

uint64_t WorldSync::ComputeEnemySpawnerHash(ue3::Reflection& refl, ue3::UObject* enemy) const {
    if (!enemy || m_enemyBotOff < 0 || m_botSpawnerActOff < 0) return 0;
    ue3::UObject* bot = nullptr;
    if (!refl.ReadAt(enemy, m_enemyBotOff, bot) || !IsActorValidAlive(refl, bot, nullptr, 0xA00)) return 0;
    ue3::UObject* spawner = nullptr;
    if (!refl.ReadAt(bot, m_botSpawnerActOff, spawner) || !IsComponentValid(refl, spawner)) return 0;
    std::string full = refl.GetFullName(spawner);
    return full.empty() ? 0 : Fnv1a64(full);
}

uint32_t WorldSync::ComputeEnemyMeshHash(ue3::Reflection& refl, ue3::UObject* enemy) const {
    if (!enemy || m_pawnMeshOff < 0 || m_skelMeshAssetOff < 0) return 0;
    ue3::UObject* meshComp = nullptr;
    if (!refl.ReadAt(enemy, m_pawnMeshOff, meshComp) || !IsComponentValid(refl, meshComp)) return 0;
    ue3::UObject* skelMesh = nullptr;
    if (!refl.ReadAt(meshComp, m_skelMeshAssetOff, skelMesh) || !IsComponentValid(refl, skelMesh)) return 0;
    std::string name = refl.GetObjectName(skelMesh);
    return name.empty() ? 0 : Fnv1a32(name);
}

bool WorldSync::ReadEnemyFullBodyAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* enemy,
                                      std::string& outName, ue3::FName& outRaw, float& outTime, float& outRate,
                                      bool& outLoop) const {
    outName.clear();
    outRaw  = {};
    outTime = 0.0f;
    outRate = 1.0f;
    outLoop = false;
    ue3::UObject* slot = nullptr;
    if (!enemy || m_olPawnFullBodySlotOff < 0 || !refl.ReadAt(enemy, m_olPawnFullBodySlotOff, slot) ||
        !ReadSlotAnim(refl, origPE, slot, outRaw, outTime, outRate, outLoop)) return false;
    outName = refl.GetNameByIndex(outRaw.Index);
    if (outName.empty() || outName == "None") return false;
    outName = NumberedName(std::move(outName), outRaw.Number);
    return true;
}

bool WorldSync::ReadSlotAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* slot,
                             ue3::FName& outName, float& outTime, float& outRate, bool& outLoop) const {
    outName = {};
    outTime = 0.0f;
    outRate = 1.0f;
    outLoop = false;
    if (!origPE || !IsComponentValid(refl, slot)) return false;

    if (!m_clsAnimSlot || !refl.IsA(slot, m_clsAnimSlot) ||
        !ReadBool(refl, slot, m_propSlotPlayingCust, false)) return false;

    // Odczyt aktywnego AnimNodeSequence (dokladny czas, predkosc, bLooping i nazwa animacji)
    if (IsComponentValid(refl, m_fnSlotGetCustomSeq) && m_slotGetSeqRetOff >= 0 &&
        m_slotGetSeqRetOff <= m_slotGetSeqSize - int(sizeof(ue3::UObject*)) && m_slotGetSeqSize <= 32) {
        uint8_t p[32]{};
        origPE(slot, m_fnSlotGetCustomSeq, p, nullptr);
        ue3::UObject* seq = nullptr;
        std::memcpy(&seq, p + m_slotGetSeqRetOff, sizeof(ue3::UObject*));
        if (m_clsAnimSequence && IsComponentValid(refl, seq) && refl.IsA(seq, m_clsAnimSequence)) {
            if (m_seqAnimNameOff >= 0) refl.ReadAt(seq, m_seqAnimNameOff, outName);
            if (m_seqCurTimeOff >= 0) refl.ReadAt(seq, m_seqCurTimeOff, outTime);
            if (m_seqRateOff >= 0)    refl.ReadAt(seq, m_seqRateOff, outRate);
            if (m_propSeqLooping)     outLoop = ReadBool(refl, seq, m_propSeqLooping, false);
        }
    }

    if (outName.Index <= 0 && IsComponentValid(refl, slot) &&
        IsComponentValid(refl, m_fnSlotGetPlayedAnim) && m_slotGetAnimRetOff >= 0 &&
        m_slotGetAnimRetOff <= m_slotGetAnimSize - int(sizeof(ue3::FName)) && m_slotGetAnimSize <= 32) {
        uint8_t p[32]{};
        origPE(slot, m_fnSlotGetPlayedAnim, p, nullptr);
        std::memcpy(&outName, p + m_slotGetAnimRetOff, sizeof(ue3::FName));
    }

    if (!(outRate > 0.01f && outRate <= 5.0f)) outRate = 1.0f; // lapie tez NaN
    if (!std::isfinite(outTime) || outTime < 0.0f) outTime = 0.0f;
    return outName.Index > 0;
}

void WorldSync::ReadHeroAction(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                               int reloadState, puppet_anim::HidePlace hidePlace, double nowMs,
                               net::PacketPlayerState& out) {
    using namespace puppet_anim;
    if (!hero || !origPE) return;

    const auto publish = [&](const std::string& name, int32_t number, float time, float rate, bool loop, bool arms) {
        const std::string low = LowerName(name);
        const ActionBody body = ClassifyAction(low, arms);
        if (body == ActionBody::Skip) return false;
        out.actionHash   = ActionHash(name, number);
        out.actionTimeMs = static_cast<uint16_t>(std::clamp(time * 1000.0f, 0.0f, 65535.0f));
        out.actionRate   = static_cast<uint8_t>(std::clamp(rate * 50.0f, 1.0f, 250.0f));
        out.actionFlags  = static_cast<uint8_t>((loop ? net::AF_Loop : 0) |
                                                (body == ActionBody::Arms ? net::AF_Arms : 0) |
                                                (HasAnyOf(low, { "camcorder", "camera" }) ? net::AF_Camera : 0));
        // Kazda nowa akcja raz w logu: bez tego nie wiadomo, czego brakuje na modelu partnera.
        const auto end = m_loggedActions + m_loggedActionCount;
        if (m_loggedActionCount < 24 && std::find(m_loggedActions, end, out.actionHash) == end) {
            m_loggedActions[m_loggedActionCount++] = out.actionHash;
            O2_LOG_INFO("WorldSync: akcja gracza '%s' (%s, t=%.2f)", name.c_str(), arms ? "rece" : "cale cialo", time);
        }
        return true;
    };
    // Gra zna nazwe, ale nie czas: liczymy go od pierwszej klatki akcji.
    const auto publishTimed = [&](const std::string& name, int32_t number, bool arms, bool loop = false) {
        const uint32_t hash = ActionHash(name, number);
        if (hash != m_timedActionHash) {
            m_timedActionHash    = hash;
            m_timedActionStartMs = nowMs;
        }
        return publish(name, number, static_cast<float>((nowMs - m_timedActionStartMs) * 0.001), 1.0f, loop, arms);
    };

    // Bandaz nie pojawia sie w zadnym slocie animacji ani na liscie PlayingSpecialMoveAnims. Widac tylko sam ruch.
    uint8_t move = 0;
    if (m_olPawnSpecialMoveOff >= 0) refl.ReadAt(hero, m_olPawnSpecialMoveOff, move);
    if (m_smUseBandage > 0 && move == m_smUseBandage) {
        ue3::FName clip{};
        if (m_heroBandageAnimOff >= 0) refl.ReadAt(hero, m_heroBandageAnimOff, clip);
        std::string name = clip.Index > 0 ? refl.GetNameByIndex(clip.Index) : std::string();
        if (LowerName(name).find("bandage") == std::string::npos) {
            name = "player_bandage";
            clip = {};
        }
        if (publishTimed(name, clip.Number, true)) return;
    }

    const auto fromSlot = [&](int off, bool arms) {
        ue3::UObject* slot = nullptr;
        ue3::FName    name{};
        float time = 0.0f, rate = 1.0f;
        bool  loop = false;
        return off >= 0 && refl.ReadAt(hero, off, slot) &&
               ReadSlotAnim(refl, origPE, slot, name, time, rate, loop) &&
               publish(refl.GetNameByIndex(name.Index), name.Number, time, rate, loop, arms);
    };
    bool found = fromSlot(m_olPawnFullBodySlotOff, false);
    if (!found && m_olPawnMoveAnimsOff >= 0 && ReadBool(refl, hero, m_propPlayingMoveAnim, false)) {
        ue3::TArray<ue3::FName> names{};
        if (refl.ReadAt(hero, m_olPawnMoveAnimsOff, names) && names.Count > 0 && names.Count <= 16 &&
            refl.IsReadablePtr(names.Data, sizeof(ue3::FName))) {
            const ue3::FName name = names.Data[0];
            if (publishTimed(refl.GetNameByIndex(name.Index), name.Number, false)) return;
        }
    }
    for (int i = 0; i < 3 && !found; ++i) found = fromSlot(m_heroArmSlotOff[i], true);
    if (!found && reloadState != 0) {
        const auto name = ReloadClip(hidePlace, (out.moveFlags & net::MF_Crawling) != 0,
                                     (out.moveFlags & net::MF_Crouching) != 0, reloadState == 2);
        if (publishTimed(name, 0, true)) return;
    }
    if (!found && move != 0 && !(m_loggedMoves[move >> 6] >> (move & 63) & 1)) {
        m_loggedMoves[move >> 6] |= uint64_t(1) << (move & 63);
        O2_LOG_INFO("WorldSync: ruch specjalny %u bez znanej animacji, partner go nie zobaczy", move);
    }
    if (!found && hidePlace != HidePlace::None && publishTimed(HideIdleClip(hidePlace), 0, false, true)) return;
    m_timedActionHash = 0;
}

bool WorldSync::InvokeSetLocation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* actor, const ue3::FVector& loc, bool fallbackDirectWrite) const {
    if (!actor || !origPE) return false;
    bool ok = false;
    if (m_fnSetLocation && m_setLocVecOff >= 0 && m_setLocParmsSize <= 128) {
        uint8_t parms[128]{};
        std::memcpy(parms + m_setLocVecOff, &loc, sizeof(ue3::FVector));
        ue3::CallNative(origPE, actor, m_fnSetLocation, parms, ue3::NativeFn::SetLocation);
        if (m_setLocRetOff >= 0) {
            uint32_t ret = 0;
            std::memcpy(&ret, parms + m_setLocRetOff, 4);
            ok = (ret != 0);
        } else {
            ok = true;
        }
    }
    if (!ok && fallbackDirectWrite && m_actorLocOff >= 0) {
        refl.WriteAt(actor, m_actorLocOff, loc);
        ok = true;
    }
    return ok;
}

bool WorldSync::InvokeSetLocationExact(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor,
                                       const ue3::FVector& loc, bool fallbackDirectWrite) const {
    // Bez bCollideWorld silnik nie szuka "wolnego miejsca" obok, wiec aktor laduje dokladnie tam, gdzie u partnera.
    const bool collideWorld = ReadBool(refl, actor, m_propActorCollideWorld, false);
    if (collideWorld) refl.WriteBoolProperty(actor, m_propActorCollideWorld, false);
    const bool ok = InvokeSetLocation(refl, origPE, actor, loc, fallbackDirectWrite);
    if (collideWorld && IsActorValidAlive(refl, actor, nullptr, 0x200))
        refl.WriteBoolProperty(actor, m_propActorCollideWorld, true);
    return ok;
}

bool WorldSync::IsHeroNear(ue3::Reflection& refl, ue3::UObject* actor, float radius) const {
    ue3::FVector loc{};
    return m_hasHeroPos && m_actorLocOff >= 0 && refl.ReadAt(actor, m_actorLocOff, loc) &&
           loc.DistSq(m_heroPos) < radius * radius;
}

void WorldSync::TweenComponent(ue3::Reflection& refl, ue3::UObject* comp, const ue3::FRotator* rot,
                               const ue3::FVector* trans, float duration) {
    Tween tw{};
    tw.duration = duration;
    if (rot && m_compRotOff >= 0 && refl.ReadAt(comp, m_compRotOff, tw.r0)) {
        tw.r1     = *rot;
        tw.hasRot = RotDeltaMax(tw.r0, tw.r1) > 0;
    }
    if (trans && m_compTransOff >= 0 && refl.ReadAt(comp, m_compTransOff, tw.t0)) {
        tw.t1       = *trans;
        tw.hasTrans = tw.t0.DistSq(tw.t1) > 1e-6f;
    }
    if (tw.hasRot || tw.hasTrans) m_tweens[comp] = tw;
    else                          m_tweens.erase(comp);
}

void WorldSync::TweenActor(ue3::Reflection& refl, ue3::UObject* actor, const ue3::FVector& pos,
                           const ue3::FRotator& rot, float duration) {
    Tween tw{};
    tw.isActor  = true;
    tw.hasRot   = m_actorRotOff >= 0 && refl.ReadAt(actor, m_actorRotOff, tw.r0);
    tw.hasTrans = m_actorLocOff >= 0 && refl.ReadAt(actor, m_actorLocOff, tw.t0);
    tw.r1       = rot;
    tw.t1       = pos;
    tw.duration = tw.hasTrans && tw.t0.DistSq(tw.t1) > 300.0f * 300.0f ? 0.0f : duration;
    m_tweens[actor] = tw;
}

void WorldSync::TickTweens(ue3::Reflection& refl, ue3::ProcessEventFn origPE, float deltaTime) {
    if (m_tweens.empty() || !origPE) return;
    const auto epoch = m_mapEpoch;
    // Przesuniety aktor moze uruchomic skrypt poziomu, a ten zmienic mape. Dlatego idziemy po kopii kluczy.
    std::vector<ue3::UObject*> keys;
    keys.reserve(m_tweens.size());
    for (const auto& kv : m_tweens) keys.push_back(kv.first);
    for (auto* obj : keys) {
        const auto it = m_tweens.find(obj);
        if (it == m_tweens.end()) continue;
        Tween& live = it->second;
        live.time += deltaTime;
        const Tween tw = live;
        const float u  = tw.duration > 0.0f ? std::min(tw.time / tw.duration, 1.0f) : 1.0f;
        if (u >= 1.0f) m_tweens.erase(it);
        if (tw.isActor ? !IsActorValidAlive(refl, obj, nullptr, 0x200) : !IsComponentValid(refl, obj)) {
            m_tweens.erase(obj);
            continue;
        }
        auto turn = [u](int32_t a, int32_t b) {
            return u >= 1.0f ? b : a + static_cast<int32_t>(std::lround(
                static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(b) - static_cast<uint16_t>(a))) * u));
        };
        const ue3::FRotator r{ turn(tw.r0.Pitch, tw.r1.Pitch), turn(tw.r0.Yaw, tw.r1.Yaw), turn(tw.r0.Roll, tw.r1.Roll) };
        const ue3::FVector  t = u >= 1.0f ? tw.t1 : ue3::FVector::Lerp(tw.t0, tw.t1, u);
        if (tw.isActor) {
            if (tw.hasTrans) InvokeSetLocationExact(refl, origPE, obj, t, true);
            if (epoch != m_mapEpoch || !IsActorValidAlive(refl, obj, nullptr, 0x200)) return;
            if (tw.hasRot) InvokeSetRotation(origPE, obj, r);
        } else {
            if (tw.hasRot)   InvokeCompSetRotation(origPE, obj, r);
            if (tw.hasTrans) InvokeCompSetTranslation(origPE, obj, t);
        }
        if (epoch != m_mapEpoch) return;
    }
}

void WorldSync::AlertBotToClient(ue3::Reflection& refl, ue3::UObject* bot, const ue3::FVector& clientPos) const {
    // OLBot::ScriptedDisturbanceData, ta sama droga, ktora skrypty poziomu wysylaja wroga do halasu.
    // Wrog idzie sprawdzic miejsce wlasna nawigacja i sam wraca na patrol.
    ue3::UObject* worldInfo = nullptr;
    float now = 0.0f;
    if (m_botScriptDisturbOff < 0 || m_disturbNormal < 0 || m_disturbGoThere < 0 ||
        m_actorWorldInfoOff < 0 || m_worldTimeSecOff < 0 || !refl.ReadAt(bot, m_actorWorldInfoOff, worldInfo) ||
        !IsActorValidAlive(refl, worldInfo, nullptr, static_cast<size_t>(m_worldTimeSecOff) + 4) ||
        !refl.ReadAt(worldInfo, m_worldTimeSecOff, now)) return;
    const int off = m_botScriptDisturbOff;
    refl.WriteAt(bot, off + 0x10, clientPos);
    refl.WriteAt(bot, off + 0x0C, 1.0f);
    refl.WriteAt<uint8_t>(bot, off + 0x08, static_cast<uint8_t>(m_disturbNormal));
    refl.WriteAt<uint8_t>(bot, off + 0x09, static_cast<uint8_t>(m_disturbGoThere));
    refl.WriteAt(bot, off + 0x04, now);
    uint32_t bits = 0;
    if (refl.ReadAt(bot, off, bits)) refl.WriteAt(bot, off, bits | 1U);
}

bool WorldSync::InvokeSetLocationNoClip(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        ue3::UObject* actor, const ue3::FVector& loc) const {
    if (!actor || !origPE) return false;
    if (InvokeSetLocation(refl, origPE, actor, loc, false)) return true;

    // Tymczasowo wylaczamy kolizje przez natywne Actor::SetCollision(false, false, true) + bCollideWorld=false + bCollisionDisabled=true
    // na czas jednego wywolania FarMoveActor -> dzieki temu SetLocation ZAWSZE aktualizuje Location, OLCharacterProxy i wszystkie komponenty!
    bool oldCW = ReadBool(refl, actor, m_propActorCollideWorld, true);
    bool oldBA = ReadBool(refl, actor, m_propActorBlockActors, true);
    bool oldCA = ReadBool(refl, actor, m_propActorCollideActors, true);
    bool oldCD = ReadBool(refl, actor, m_propPawnColDisabled, false);

    InvokeSetCollision(refl, origPE, actor, false, false);
    if (m_propActorCollideWorld) refl.WriteBoolProperty(actor, m_propActorCollideWorld, false);
    if (m_propPawnColDisabled)   refl.WriteBoolProperty(actor, m_propPawnColDisabled, true);

    bool ok = InvokeSetLocation(refl, origPE, actor, loc, false);

    if (m_propPawnColDisabled)   refl.WriteBoolProperty(actor, m_propPawnColDisabled, oldCD);
    if (m_propActorCollideWorld) refl.WriteBoolProperty(actor, m_propActorCollideWorld, oldCW);
    InvokeSetCollision(refl, origPE, actor, oldCA, oldBA);
    if (m_propActorBlockActors)   refl.WriteBoolProperty(actor, m_propActorBlockActors, oldBA);
    if (m_propActorCollideActors) refl.WriteBoolProperty(actor, m_propActorCollideActors, oldCA);

    if (!ok && m_actorLocOff >= 0) {
        ue3::FVector cur{};
        if (refl.ReadAt(actor, m_actorLocOff, cur) && cur.Dist(loc) < 25.0f) {
            ok = true;
        } else {
            refl.WriteAt(actor, m_actorLocOff, loc);
        }
    }
    return ok;
}

bool WorldSync::SafeTeleportActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* actor, const ue3::FVector& dest, bool allowNoClip) const {
    if (!actor || !origPE || !IsActorValidAlive(refl, actor, nullptr, 0x200)) return false;

    ue3::FVector beforeLoc{};
    bool hasBefore = (m_actorLocOff >= 0 && refl.ReadAt(actor, m_actorLocOff, beforeLoc));
    const float reqMove = hasBefore ? beforeLoc.Dist(dest) : 0.0f;

    // Zerujemy predkosc i przyspieszenie przed teleportacja (chroni przed obrazeniami od upadku!)
    ue3::FVector zero{ 0.0f, 0.0f, 0.0f };
    if (m_actorVelOff >= 0)   refl.WriteAt(actor, m_actorVelOff, zero);
    if (m_actorAccelOff >= 0) refl.WriteAt(actor, m_actorAccelOff, zero);

    // Jesli gracz byl ukryty w szafie/beczce/lozku i teleportuje sie daleko (>1.8m), wypuszczamy go z trybu ukrycia!
    if (hasBefore && m_olPawnLocoModeOff >= 0 && m_lmWalk >= 0 && IsHeroInDeathOrHideLoco(refl, actor)) {
        if (reqMove > 180.0f) {
            uint8_t walkLm = static_cast<uint8_t>(m_lmWalk);
            refl.WriteAt(actor, m_olPawnLocoModeOff, walkLm);
        }
    }

    // UWAGA: NIE wywolujemy OLHero::ResetAfterTeleport(), poniewaz w Outlast 2 cofa pozycje z OLCharacterProxy!
    auto reachedDest = [&](ue3::FVector& outLoc) -> bool {
        if (m_actorLocOff < 0 || !refl.ReadAt(actor, m_actorLocOff, outLoc)) return false;
        if (outLoc.Dist(dest) >= 35.0f) return false;
        if (reqMove > 10.0f && hasBefore && outLoc.Dist(beforeLoc) < 4.0f) return false;
        return true;
    };

    InvokeSetLocation(refl, origPE, actor, dest, false);
    ue3::FVector finalLoc = dest;
    bool ok = reachedDest(finalLoc);

    if (!ok && allowNoClip) {
        InvokeSetLocationNoClip(refl, origPE, actor, dest);
        ok = reachedDest(finalLoc);
        if (!ok && m_actorLocOff >= 0) {
            // Bezposredni zapis Location dla OLHero (OLCharacterProxy synchronizuje sie z Actor::Location w nastepnym ticku!)
            refl.WriteAt(actor, m_actorLocOff, dest);
            finalLoc = dest;
            ok = true;
        }
    }

    if (ok) {
        if (m_olPawnPrevLocOff >= 0) refl.WriteAt(actor, m_olPawnPrevLocOff, finalLoc);
        if (m_actorVelOff >= 0)      refl.WriteAt(actor, m_actorVelOff, zero);
        if (m_actorAccelOff >= 0)    refl.WriteAt(actor, m_actorAccelOff, zero);
    }
    return ok;
}

void WorldSync::InvokeBotMoveToPoint(ue3::ProcessEventFn origPE, ue3::UObject* bot,
                                     const ue3::FVector& dest, float desiredOffset) const {
    if (!bot || !origPE || !m_fnBotMoveToPoint || m_botMoveDestOff < 0 || m_botMoveParmsSize <= 0 || m_botMoveParmsSize > 64) return;
    uint8_t parms[64]{};
    std::memcpy(parms + m_botMoveDestOff, &dest, sizeof(ue3::FVector));
    if (m_botMoveFocusOff >= 0) {
        ue3::UObject* nullFocus = nullptr;
        std::memcpy(parms + m_botMoveFocusOff, &nullFocus, sizeof(ue3::UObject*));
    }
    if (m_botMoveOffsetOff >= 0) {
        std::memcpy(parms + m_botMoveOffsetOff, &desiredOffset, sizeof(float));
    }
    origPE(bot, m_fnBotMoveToPoint, parms, nullptr);
}

void WorldSync::InvokeMatineeDirectorSync(ue3::ProcessEventFn origPE, ue3::UObject* mat,
                                          ue3::UObject* playerCtrl, float pos) const {
    if (!mat || !origPE) return;
    const auto epoch = m_mapEpoch;
    if (playerCtrl && m_fnInterpAddDirector && m_interpDirPcOff >= 0 && m_interpDirParmsSize <= 32) {
        uint8_t dp[32]{};
        std::memcpy(dp + m_interpDirPcOff, &playerCtrl, sizeof(ue3::UObject*));
        origPE(mat, m_fnInterpAddDirector, dp, nullptr);
        if (epoch != m_mapEpoch || !IsComponentValid(ue3::Reflection::Get(), mat)) return;
    }
    AlignMatinee(origPE, mat, pos);
}

void WorldSync::AlignMatinee(ue3::ProcessEventFn origPE, ue3::UObject* mat, float partnerPos) const {
    if (!mat || !origPE || !m_fnInterpSetPos || m_interpPosOff < 0 || m_interpSetPosValOff < 0 ||
        m_interpSetPosSize > 32) return;
    auto& refl = ue3::Reflection::Get();
    float local = 0.0f;
    if (!IsComponentValid(refl, mat) || !refl.ReadAt(mat, m_interpPosOff, local) ||
        !sync_policy::ShouldCatchUpCutscene(local, partnerPos)) return;
    alignas(16) uint8_t sp[32]{};
    std::memcpy(sp + m_interpSetPosValOff, &partnerPos, sizeof(float));
    // bJump = false: sciezki kamery i tak ustawiaja sie na zadany czas, a zdarzenia z pominietego
    // fragmentu (dialogi, kolejne kroki fabuly) zostaja wykonane zamiast przepasc.
    if (m_propInterpSetJump) WriteParamBool(sp, sizeof(sp), refl, m_propInterpSetJump, false);
    origPE(mat, m_fnInterpSetPos, sp, nullptr);
    O2_LOG_INFO("WorldSync: [CUTSCENE ALIGN] %.2fs -> %.2fs", local, partnerPos);
}

void WorldSync::BeginCutsceneAlign(const net::PacketCutsceneSync& ev, float ageSec) {
    if (ev.matineeHash == 0) return;
    m_cutsceneAlign = { ev.matineeHash, ev.matineePos + ageSec, 1.5f };
}

void WorldSync::TickCutsceneAlign(ue3::Reflection& refl, ue3::ProcessEventFn origPE, float halfRttSec, float deltaTime) {
    if (m_cutsceneAlign.matineeHash == 0) return;
    m_cutsceneAlign.partnerPos += deltaTime;
    m_cutsceneAlign.timeLeft   -= deltaTime;
    auto it = m_matinees.find(m_cutsceneAlign.matineeHash);
    const bool playing = it != m_matinees.end() && IsComponentValid(refl, it->second) && m_propInterpPlaying &&
                         ReadBool(refl, it->second, m_propInterpPlaying, false);
    if (!playing && m_cutsceneAlign.timeLeft > 0.0f) return;
    const float target = m_cutsceneAlign.partnerPos + halfRttSec;
    m_cutsceneAlign = {};
    if (playing) AlignMatinee(origPE, it->second, target);
}

int32_t WorldSync::ReadEventFires(ue3::Reflection& refl, uint64_t eventHash) const {
    auto it = m_seqEvents.find(eventHash);
    if (eventHash == 0 || it == m_seqEvents.end() || !IsComponentValid(refl, it->second)) return -1;
    int32_t trig = 0, act = 0;
    const bool hasTrig = m_seqEvTrigCountOff >= 0 && refl.ReadAt(it->second, m_seqEvTrigCountOff, trig);
    const bool hasAct  = m_seqOpActCountOff >= 0 && refl.ReadAt(it->second, m_seqOpActCountOff, act);
    return (hasTrig || hasAct) && trig >= 0 && act >= 0 ? trig + act : -1;
}

bool WorldSync::ShouldBlockEnemyCombatCall(ue3::Reflection& refl, bool isHost, ue3::UObject* callerObj) const {
    if (!callerObj) return false;
    if (!isHost) {
        // Klient: lokalne wrogi sa lalkami Hosta -> blokujemy WSZYSTKIE lokalne wywolania ciosow/chwytow/AnimNotify!
        // Klient dostaje obrazenia od wroga WYLACZNIE przez autoryzowany pakiet AIEventKind::EnemyDamageClient!
        return !m_applyingRemoteEnemyDmg;
    }

    // Host: znajdujemy odpowiadajacego OLEnemyPawn (jesli wywolujacy to OLBot -> czytamy EnemyPawn)
    ue3::UObject* enemyPawn = callerObj;
    if (m_clsOLBot && refl.IsA(callerObj, m_clsOLBot) && m_botEnemyPawnOff >= 0) {
        ue3::UObject* ep = nullptr;
        if (refl.ReadAt(callerObj, m_botEnemyPawnOff, ep) && ep) enemyPawn = ep;
    }

    auto it = m_enemies.find(enemyPawn);
    if (it == m_enemies.end()) return false;
    return SmartAIDirector::ShouldBlockEnemyDamage(true, it->second.brain.targetPlayer, m_applyingRemoteEnemyDmg);
}

bool WorldSync::ShouldBlockHeroTakeDamage(ue3::Reflection& refl, bool isHost,
                                          ue3::UObject* instigatedBy, ue3::UObject* damageCauser) const {
    if (m_applyingRemoteEnemyDmg) return false;

    // Sprawdzamy, czy zrodlem obrazen jest zsynchronizowany wrog (OLEnemyPawn lub OLBot) —
    // obrazenia srodowiskowe (upadek, ogien, drut, fizyczna strzala) przepuszczamy niezaleznie dla kazdego gracza!
    ue3::UObject* enemyActor = nullptr;
    auto resolveEnemy = [&](ue3::UObject* obj) -> ue3::UObject* {
        if (!obj || !IsComponentValid(refl, obj)) return nullptr;
        if (m_clsOLEnemyPawn && refl.IsA(obj, m_clsOLEnemyPawn)) return obj;
        if (m_clsOLBot && refl.IsA(obj, m_clsOLBot)) {
            ue3::UObject* ep = nullptr;
            if (m_botEnemyPawnOff >= 0 && refl.ReadAt(obj, m_botEnemyPawnOff, ep) && ep) return ep;
            return obj;
        }
        return nullptr;
    };

    enemyActor = resolveEnemy(damageCauser);
    if (!enemyActor) enemyActor = resolveEnemy(instigatedBy);
    if (!enemyActor) return false; // Nie pochodzi od wroga AI -> przepuszczamy!

    if (!isHost) {
        // Klient: blokujemy lokalne obrazenia od wroga (bo nie ustawiono m_applyingRemoteEnemyDmg)
        return true;
    }

    // Host: blokujemy obrazenia na Hoscie, jesli ten konkretny wrog aktualnie atakuje Klienta!
    auto it = m_enemies.find(enemyActor);
    if (it == m_enemies.end()) return false;
    return SmartAIDirector::ShouldBlockEnemyDamage(true, it->second.brain.targetPlayer, false);
}

bool WorldSync::ReadEnemyMeshWorldPos(ue3::Reflection& refl, ue3::UObject* enemy, ue3::FVector& outPos) const {
    if (!enemy || m_pawnMeshOff < 0 || m_primCompLtwOff < 0) return false;
    ue3::UObject* mesh = nullptr;
    if (!refl.ReadAt(enemy, m_pawnMeshOff, mesh) || !IsComponentValid(refl, mesh)) return false;
    // FMatrix.WPlane (wiersz 3, bajty +48..+59) zawiera pozycje XYZ komponentu w swiecie!
    return refl.ReadAt(mesh, m_primCompLtwOff + 48, outPos);
}

float WorldSync::MeasureEnemyFootStride(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* enemy) const {
    if (!enemy || !origPE || m_pawnMeshOff < 0 || m_olPawnLeftFootOff < 0 || m_olPawnRightFootOff < 0) return -1.0f;
    if (!m_fnGetBoneLocation || m_getBoneNameOff < 0 || m_getBoneRetOff < 0 || m_getBoneParmsSize > 64) return -1.0f;
    ue3::UObject* mesh = nullptr;
    if (!refl.ReadAt(enemy, m_pawnMeshOff, mesh) || !IsComponentValid(refl, mesh)) return -1.0f;
    ue3::FName lf{}, rf{};
    if (!refl.ReadAt(enemy, m_olPawnLeftFootOff, lf) || !refl.ReadAt(enemy, m_olPawnRightFootOff, rf)) return -1.0f;
    if (lf.Index <= 0 || rf.Index <= 0) return -1.0f;

    auto getBone = [&](ue3::FName bn, ue3::FVector& outV) {
        uint8_t p[64]{};
        std::memcpy(p + m_getBoneNameOff, &bn, sizeof(ue3::FName));
        if (m_getBoneSpaceOff >= 0) { int32_t sp = 0; std::memcpy(p + m_getBoneSpaceOff, &sp, 4); }
        origPE(mesh, m_fnGetBoneLocation, p, nullptr);
        std::memcpy(&outV, p + m_getBoneRetOff, sizeof(ue3::FVector));
    };
    ue3::FVector lv{}, rv{};
    getBone(lf, lv);
    getBone(rf, rv);
    return lv.Dist(rv);
}

void WorldSync::InvokeSetRotation(ue3::ProcessEventFn origPE, ue3::UObject* actor, const ue3::FRotator& rot) const {
    if (!actor || !origPE || !m_fnSetRotation || m_setRotRotOff < 0 || m_setRotParmsSize > 128) return;
    uint8_t parms[128]{};
    std::memcpy(parms + m_setRotRotOff, &rot, sizeof(ue3::FRotator));
    ue3::CallNative(origPE, actor, m_fnSetRotation, parms, ue3::NativeFn::SetRotation);
}

void WorldSync::InvokeSetHidden(ue3::ProcessEventFn origPE, ue3::UObject* actor, bool hidden) const {
    if (!actor || !origPE || !m_fnSetHidden || m_setHidBoolOff < 0 || m_setHidParmsSize > 64) return;
    uint8_t parms[64]{};
    uint32_t v = hidden ? 1U : 0U;
    std::memcpy(parms + m_setHidBoolOff, &v, 4);
    origPE(actor, m_fnSetHidden, parms, nullptr);
}

void WorldSync::InvokeSetCollision(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                   ue3::UObject* actor, bool collide, bool block) const {
    if (!actor || !origPE || !m_fnSetCollision || m_setColParmsSize <= 0 || m_setColParmsSize > 128) return;
    uint8_t parms[128]{};
    WriteParamBool(parms, sizeof(parms), refl, m_propSetColCol, collide);
    WriteParamBool(parms, sizeof(parms), refl, m_propSetColBlk, block);
    WriteParamBool(parms, sizeof(parms), refl, m_propSetColIgn, !collide);
    ue3::CallNative(origPE, actor, m_fnSetCollision, parms, ue3::NativeFn::SetCollision);
}

void WorldSync::InvokeDisableCollision(ue3::ProcessEventFn origPE, ue3::UObject* actor) const {
    if (!actor || !origPE || !m_fnSetCollision || m_setColParmsSize <= 0 || m_setColParmsSize > 128) return;
    uint8_t parms[128]{};
    ue3::CallNative(origPE, actor, m_fnSetCollision, parms, ue3::NativeFn::SetCollision);
}

void WorldSync::InvokeCompSetRotation(ue3::ProcessEventFn origPE, ue3::UObject* comp, const ue3::FRotator& rot) const {
    if (!comp || !origPE || !m_fnCompSetRotation || m_compRotParamOff < 0 || m_compRotParmsSize > 64) return;
    uint8_t parms[64]{};
    std::memcpy(parms + m_compRotParamOff, &rot, sizeof(ue3::FRotator));
    origPE(comp, m_fnCompSetRotation, parms, nullptr);
}

void WorldSync::InvokeCompSetTranslation(ue3::ProcessEventFn origPE, ue3::UObject* comp, const ue3::FVector& trans) const {
    if (!comp || !origPE || !m_fnCompSetTrans || m_compTransParamOff < 0 || m_compTransParmsSize > 64) return;
    uint8_t parms[64]{};
    std::memcpy(parms + m_compTransParamOff, &trans, sizeof(ue3::FVector));
    origPE(comp, m_fnCompSetTrans, parms, nullptr);
}

void WorldSync::InvokeCompSetHidden(ue3::ProcessEventFn origPE, ue3::UObject* comp, bool hidden) const {
    if (!comp || !origPE || !m_fnCompSetHidden || m_compHidBoolOff < 0 || m_compHidParmsSize > 32) return;
    uint8_t parms[32]{};
    uint32_t v = hidden ? 1U : 0U;
    std::memcpy(parms + m_compHidBoolOff, &v, 4);
    origPE(comp, m_fnCompSetHidden, parms, nullptr);
}

void WorldSync::InvokeCompSetActorCollision(ue3::ProcessEventFn origPE, ue3::UObject* comp, bool collide, bool block) const {
    if (!comp || !origPE || !m_fnCompSetActorCol || m_compColParmsSize <= 0 || m_compColParmsSize > 64) return;
    uint8_t parms[64]{};
    if (m_compColColOff >= 0) { uint32_t v = collide ? 1U : 0U; std::memcpy(parms + m_compColColOff, &v, 4); }
    if (m_compColBlkOff >= 0) { uint32_t v = block ? 1U : 0U;   std::memcpy(parms + m_compColBlkOff, &v, 4); }
    origPE(comp, m_fnCompSetActorCol, parms, nullptr);
}

// Silnik sam trzyma wskaznik na biezacy OLGame w WorldInfo.Game, wiec nie trzeba go szukac.
void WorldSync::NoteCurrentGame(ue3::Reflection& refl, ue3::UObject* playerCtrl) const {
    ue3::UObject* world = nullptr;
    if (m_actorWorldInfoOff < 0 || !refl.ReadAt(playerCtrl, m_actorWorldInfoOff, world) ||
        !IsActorValidAlive(refl, world, nullptr, 0x200)) return;
    m_worldInfo = world;
    ue3::UObject* game = nullptr;
    if (m_worldGameOff < 0 || !refl.ReadAt(world, m_worldGameOff, game)) return;
    if (m_gameFromWorld && m_games.size() == 1 && m_games[0] == game) return;
    if (!IsActorValidAlive(refl, game, m_clsOLGame, 0x500)) return;
    m_games.assign(1, game);
    m_gameFromWorld = true;
}

const std::vector<ue3::UObject*>& WorldSync::LiveGames(ue3::Reflection& refl) const {
    const bool alive = !m_games.empty() && std::all_of(m_games.begin(), m_games.end(), [&](ue3::UObject* g) {
        return IsActorValidAlive(refl, g, m_clsOLGame, 0x500);
    });
    const uint64_t now = SteadyMs();
    if (alive && (m_gameFromWorld || now - m_gamesScanMs < 2000)) return m_games;
    if (m_games.empty() && now - m_gamesScanMs < 250) return m_games; // ekran ladowania: nie szukaj co klatke
    m_games         = refl.FindInstancesOfClass(m_clsOLGame, true);
    m_gameFromWorld = false;
    m_gamesScanMs   = now;
    return m_games;
}

std::string WorldSync::GetCurrentCheckpointName(ue3::Reflection& refl) const {
    if (!m_clsOLGame || m_gameCurCpOff < 0) return {};
    for (auto* g : LiveGames(refl)) {
        if (!IsActorValidAlive(refl, g, m_clsOLGame, 0x500)) continue;
        ue3::FName fn{};
        if (refl.ReadAt(g, m_gameCurCpOff, fn)) {
            std::string s = refl.GetNameByIndex(fn.Index);
            if (!s.empty() && s != "None") return s;
        }
    }
    return {};
}

std::string WorldSync::GetPendingCheckpointName(ue3::Reflection& refl) const {
    if (!m_clsOLGame || m_gamePendCpOff < 0) return {};
    for (auto* g : LiveGames(refl)) {
        if (!IsActorValidAlive(refl, g, m_clsOLGame, 0x500)) continue;
        ue3::FName fn{};
        if (refl.ReadAt(g, m_gamePendCpOff, fn)) {
            std::string s = refl.GetNameByIndex(fn.Index);
            if (!s.empty() && s != "None") return s;
        }
    }
    return {};
}

bool WorldSync::IsTravellingOrLoading(ue3::Reflection& refl, ue3::UObject* playerCtrl) const {
    if (playerCtrl && IsActorValidAlive(refl, playerCtrl, nullptr, 0xC80)) {
        NoteCurrentGame(refl, playerCtrl);
        if (m_propPcTravelling && ReadBool(refl, playerCtrl, m_propPcTravelling, false)) return true;
        if (m_propPcFlushing && ReadBool(refl, playerCtrl, m_propPcFlushing, false)) return true;
        if (m_propPcBlockedLoad && ReadBool(refl, playerCtrl, m_propPcBlockedLoad, false)) return true;
        if (m_propPcLoadingOverlay && ReadBool(refl, playerCtrl, m_propPcLoadingOverlay, false)) return true;
        if (m_propPcKismetLoad && ReadBool(refl, playerCtrl, m_propPcKismetLoad, false)) return true;
    }
    if (!GetPendingCheckpointName(refl).empty()) return true;
    return false;
}

bool WorldSync::IsPlayerInCinematic(ue3::Reflection& refl, ue3::UObject* playerCtrl) const {
    if (!playerCtrl || !m_propPcCinematic || !IsActorValidAlive(refl, playerCtrl, nullptr, 0x500)) return false;
    return ReadBool(refl, playerCtrl, m_propPcCinematic, false);
}

bool WorldSync::IsCheckpointAhead(ue3::Reflection& refl, const std::string& cpA, const std::string& cpB) const {
    if (cpA.empty() || cpB.empty() || cpA == cpB) return false;
    auto* cls = refl.FindClass("Class OLGame.OLCheckpointList");
    const int off = cls ? refl.FindPropertyOffset(cls, "CheckpointList") : -1;
    if (off < 0) return false;
    for (auto* list : refl.FindInstancesOfClass(cls, true)) {
        ue3::TArray<ue3::FName> names{};
        if (!IsActorValidAlive(refl, list, cls, static_cast<size_t>(off) + 16) || !refl.ReadAt(list, off, names) ||
            names.Count <= 0 || names.Count > 1024 || names.Max < names.Count ||
            !refl.IsReadablePtr(names.Data, static_cast<size_t>(names.Count) * sizeof(ue3::FName))) continue;
        std::vector<std::string> order;
        order.reserve(static_cast<size_t>(names.Count));
        for (int32_t i = 0; i < names.Count; ++i) order.push_back(refl.GetNameByIndex(names.Data[i].Index));
        if (sync_policy::IsLaterCheckpoint(order, cpA, cpB)) return true;
    }
    return false;
}

bool WorldSync::AreCheckpointsSamePersistentLevel(ue3::Reflection& refl,
                                                  const std::string& cpA, const std::string& cpB) const {
    if (cpA.empty() || cpB.empty()) return false;
    if (cpA == cpB) return true;

    std::string lvlA, lvlB;
    if (m_clsOLCheckpoint && m_cpNameOff >= 0 && m_cpPersistLevelOff >= 0) {
        auto cps = refl.FindInstancesOfClass(m_clsOLCheckpoint, true);
        for (auto* cp : cps) {
            if (!IsActorValidAlive(refl, cp, m_clsOLCheckpoint, 0x260)) continue;
            ue3::FName n{}, p{};
            if (!refl.ReadAt(cp, m_cpNameOff, n) || !refl.ReadAt(cp, m_cpPersistLevelOff, p)) continue;
            std::string name = refl.GetNameByIndex(n.Index);
            if (name == cpA) lvlA = refl.GetNameByIndex(p.Index);
            if (name == cpB) lvlB = refl.GetNameByIndex(p.Index);
            if (!lvlA.empty() && !lvlB.empty()) break;
        }
    }
    if (!lvlA.empty() && !lvlB.empty() && lvlA != "None" && lvlB != "None") {
        return lvlA == lvlB;
    }

    // Fallback po prefiksie nazwy checkpointu (np. CP_Crash_* vs CP_School_*)
    auto prefixOf = [](const std::string& s) -> std::string {
        if (s.rfind("CP_", 0) != 0) return {};
        size_t pos = s.find('_', 3);
        return (pos != std::string::npos) ? s.substr(0, pos) : s;
    };
    std::string pa = prefixOf(cpA), pb = prefixOf(cpB);
    return !pa.empty() && pa == pb;
}

void WorldSync::TryOnDemandRescan(ue3::Reflection& refl) {
    if ((m_worldTime - m_lastOnDemandScan) < 2.0f) return;
    m_lastOnDemandScan = m_worldTime;
    RefreshWorldCaches(refl);
}

// ============================================================================
// JEDNOPRZEBIEGOWE ODSWIEZANIE CACHE CALA MAPA (<0.4ms dla ~130k obiektow)
// ============================================================================
void WorldSync::RefreshWorldCaches(ue3::Reflection& refl) {
    m_scan = {};
    StepWorldScan(refl, std::numeric_limits<int32_t>::max());
    m_rescanTimer = 3.5f;
}

bool WorldSync::StepWorldScan(ue3::Reflection& refl, int32_t maxObjects) {
    auto* gObjects = refl.GObjects();
    if (!gObjects || !gObjects->Data || gObjects->Count <= 0) {
        m_scan = {};
        return true;
    }

    auto& nextDoors           = m_scan.doors;
    auto& nextWindows         = m_scan.windows;
    auto& nextHide            = m_scan.hide;
    auto& nextPush            = m_scan.push;
    auto& nextSimple          = m_scan.simple;
    auto& nextEnemies         = m_scan.enemies;
    auto& nextSpawners        = m_scan.spawners;
    auto& nextSeqEvents       = m_scan.seqEvents;
    auto& nextMatinees        = m_scan.matinees;
    auto& nextCineActions     = m_scan.cineActions;
    auto& nextTrackedSeqEvs   = m_scan.trackedSeqEvs;
    auto& nextTrackedSeqOps   = m_scan.trackedSeqOps;
    auto& nextTrackedMatinees = m_scan.trackedMatinees;
    auto& nextGSLists         = m_scan.gsLists;

    if (!m_scan.active) {
        m_scan.active = true;
        m_scan.index  = 0;
        // Reacquire streamed AkEvents during the normal world scan, never per footfall.
        for (int i = 0; i < 2; ++i) {
            auto*& event = m_stepEvents[i];
            if (!IsComponentValid(refl, event) || refl.GetFullName(event) != kStepEvents[i]) event = nullptr;
        }
    }

    const int32_t first = m_scan.index;
    const int32_t count = first + std::min(maxObjects, std::max(gObjects->Count - first, 0));
    m_scan.index = count;
    for (int32_t i = first; i < count; ++i) {
        ue3::UObject* obj = gObjects->Data[i];
        if (!obj) continue;

        ue3::UObject* cls = refl.GetClass(obj);
        if ((!m_stepEvents[0] || !m_stepEvents[1]) && cls && cls == m_akEventClass) {
            const auto full = refl.GetFullName(obj);
            for (int n = 0; n < 2; ++n) if (full == kStepEvents[n]) m_stepEvents[n] = obj;
            continue;
        }
        ClassBucket bucket = ClassifyClass(refl, cls);
        if (bucket == ClassBucket::Ignore) continue;

        std::string objName = refl.GetObjectName(obj);
        if (objName.rfind("Default__", 0) == 0) continue;

        // Obiekty Kismet (SequenceObject - NIE Actor!): nie wywolujemy IsActorValidAlive!
        if (bucket == ClassBucket::AISpawner) {
            if (IsComponentValid(refl, obj) && refl.IsReadablePtr(obj, 0x1E0)) {
                std::string full = refl.GetFullName(obj);
                if (!full.empty()) nextSpawners[Fnv1a64(full)] = obj;
            }
            continue;
        }
        if (bucket == ClassBucket::SeqEvent) {
            if (IsComponentValid(refl, obj) && refl.IsReadablePtr(obj, 0x170)) {
                std::string full = refl.GetFullName(obj);
                if (!full.empty()) {
                    uint64_t h = Fnv1a64(full);
                    nextSeqEvents[h] = obj;
                    if (ShouldTrackKismetEvent(refl, obj)) {
                        auto prev = m_trackedSeqEvs.find(h);
                        if (prev != m_trackedSeqEvs.end() && prev->second.obj == obj) {
                            nextTrackedSeqEvs[h] = prev->second;
                        } else {
                            TrackedSeqEvent tse{};
                            tse.obj  = obj;
                            tse.hash = h;
                            if (m_seqEvTrigCountOff >= 0) refl.ReadAt(obj, m_seqEvTrigCountOff, tse.triggerCount);
                            if (m_seqOpActCountOff >= 0)  refl.ReadAt(obj, m_seqOpActCountOff, tse.activateCount);
                            nextTrackedSeqEvs[h] = tse;
                        }
                    }
                }
            }
            continue;
        }
        if (bucket == ClassBucket::SeqSyncOp) {
            if (IsComponentValid(refl, obj) && refl.IsReadablePtr(obj, 0x158)) {
                std::string full = refl.GetFullName(obj);
                if (!full.empty()) {
                    uint64_t h = Fnv1a64(full);
                    auto prev = m_trackedSeqOps.find(h);
                    if (prev != m_trackedSeqOps.end() && prev->second.obj == obj) {
                        nextTrackedSeqOps[h] = prev->second;
                    } else {
                        TrackedSeqOp tso{};
                        tso.obj        = obj;
                        tso.hash       = h;
                        tso.isArrow    = (m_clsOLSeqActArrow && refl.IsA(obj, m_clsOLSeqActArrow));
                        tso.isArrowGen = (m_clsOLSeqActArrowGen && refl.IsA(obj, m_clsOLSeqActArrowGen));
                        if (m_seqOpActCountOff >= 0) refl.ReadAt(obj, m_seqOpActCountOff, tso.activateCount);
                        if (tso.isArrow && m_propArrowOpRunning) {
                            tso.running = ReadBool(refl, obj, m_propArrowOpRunning, false);
                        } else if (tso.isArrowGen) {
                            if (m_propArrowGenRunning) tso.running = ReadBool(refl, obj, m_propArrowGenRunning, false);
                            if (m_arrowGenLaunchedOff >= 0) refl.ReadAt(obj, m_arrowGenLaunchedOff, tso.launchedCount);
                        }
                        nextTrackedSeqOps[h] = tso;
                    }
                }
            }
            continue;
        }
        if (bucket == ClassBucket::SeqInterp) {
            if (IsComponentValid(refl, obj) && refl.IsReadablePtr(obj, 0x260)) {
                std::string full = refl.GetFullName(obj);
                if (!full.empty()) {
                    uint64_t h = Fnv1a64(full);
                    nextMatinees[h] = obj;
                    auto prev = m_trackedMatinees.find(h);
                    if (prev != m_trackedMatinees.end() && prev->second.obj == obj) {
                        nextTrackedMatinees[h] = prev->second;
                    } else {
                        TrackedMatinee tm{};
                        tm.obj        = obj;
                        tm.hash       = h;
                        tm.wasPlaying = m_propInterpPlaying ? ReadBool(refl, obj, m_propInterpPlaying, false) : false;
                        nextTrackedMatinees[h] = tm;
                    }
                }
            }
            continue;
        }
        if (bucket == ClassBucket::SeqCineMode) {
            if (IsComponentValid(refl, obj) && refl.IsReadablePtr(obj, 0x158)) {
                std::string full = refl.GetFullName(obj);
                if (!full.empty()) nextCineActions[Fnv1a64(full)] = obj;
            }
            continue;
        }

        if (!IsActorValidAlive(refl, obj, nullptr, 0x240)) continue;

        switch (bucket) {
            case ClassBucket::Door: {
                uint64_t h = ComputeActorGuidHash(refl, obj, m_doorGuidOff);
                auto prev = m_doors.find(h);
                if (prev != m_doors.end() && prev->second.actor == obj) {
                    nextDoors[h] = prev->second;
                    break;
                }
                TrackedDoor td{};
                td.actor = obj;
                td.hash  = h;
                if (m_doorStateOff >= 0)        refl.ReadAt(obj, m_doorStateOff, td.doorState);
                if (m_doorBreakStateOff >= 0)   refl.ReadAt(obj, m_doorBreakStateOff, td.doorBreakState);
                if (m_doorOpenRatioOff >= 0)    refl.ReadAt(obj, m_doorOpenRatioOff, td.openRatio);
                if (m_doorTargetOpenOff >= 0)   refl.ReadAt(obj, m_doorTargetOpenOff, td.targetOpenRatio);
                if (m_doorLockedRatioOff >= 0)  refl.ReadAt(obj, m_doorLockedRatioOff, td.lockedRatio);
                if (m_doorTargetLockedOff >= 0) refl.ReadAt(obj, m_doorTargetLockedOff, td.targetLockedRatio);
                uint16_t fl = 0;
                if (ReadBool(refl, obj, m_propDoorLocked))      fl |= net::DF_Locked;
                if (ReadBool(refl, obj, m_propDoorBlocked))     fl |= net::DF_Blocked;
                if (ReadBool(refl, obj, m_propDoorBrokenFwd))   fl |= net::DF_BrokenForward;
                if (ReadBool(refl, obj, m_propDoorAnimLock))    fl |= net::DF_AnimatingLock;
                if (ReadBool(refl, obj, m_propDoorKnownLocked)) fl |= net::DF_KnownLocked;
                if (ReadBool(refl, obj, m_propDoorOpenedByPly)) fl |= net::DF_WasOpenedByPlayer;
                ue3::UObject* dUser = nullptr;
                if (m_doorUserOff >= 0 && refl.ReadAt(obj, m_doorUserOff, dUser) && dUser) fl |= net::DF_Interacting;
                if (m_doorMainMeshOff >= 0 && m_compRotOff >= 0) {
                    ue3::UObject* dm = nullptr;
                    if (refl.ReadAt(obj, m_doorMainMeshOff, dm) && IsComponentValid(refl, dm)) {
                        refl.ReadAt(dm, m_compRotOff, td.doorMeshRot);
                        fl |= net::DF_HasDoorMesh;
                    }
                }
                auto readLockPart = [&](int partOff, ue3::FRotator& outR, ue3::FVector& outT, uint16_t flagBit) {
                    if (partOff >= 0 && m_compRotOff >= 0 && m_compTransOff >= 0) {
                        ue3::UObject* lp = nullptr;
                        if (refl.ReadAt(obj, partOff, lp) && IsComponentValid(refl, lp)) {
                            refl.ReadAt(lp, m_compRotOff, outR);
                            refl.ReadAt(lp, m_compTransOff, outT);
                            if (IsLockTransSane(outT)) fl |= flagBit;
                        }
                    }
                };
                readLockPart(m_doorLockPartAOff, td.lockARot, td.lockATrans, net::DF_HasLockA);
                readLockPart(m_doorLockPartBOff, td.lockBRot, td.lockBTrans, net::DF_HasLockB);
                readLockPart(m_doorLockPartCOff, td.lockCRot, td.lockCTrans, net::DF_HasLockC);
                td.flags = fl;
                nextDoors[h] = td;
                break;
            }
            case ClassBucket::Window: {
                uint64_t h = ComputeActorGuidHash(refl, obj, m_winGuidOff);
                auto prev = m_windows.find(h);
                if (prev != m_windows.end() && prev->second.actor == obj) {
                    nextWindows[h] = prev->second;
                    break;
                }
                TrackedWindow tw{};
                tw.actor = obj; tw.hash = h; tw.isBasement = false;
                if (m_winStateOff >= 0)      refl.ReadAt(obj, m_winStateOff, tw.windowState);
                if (m_winOpenRatioOff >= 0)  refl.ReadAt(obj, m_winOpenRatioOff, tw.openRatio);
                if (m_winTargetOpenOff >= 0) refl.ReadAt(obj, m_winTargetOpenOff, tw.targetOpenRatio);
                uint8_t fl = 0;
                if (ReadBool(refl, obj, m_propWinOpenedPlayer)) fl |= net::WDF_OpenedByPlayer;
                if (ReadBool(refl, obj, m_propWinOpenedInside)) fl |= net::WDF_OpenedFromInside;
                if (ReadBool(refl, obj, m_propWinDisabled))     fl |= net::WDF_Disabled;
                ue3::UObject* wUser = nullptr;
                if (m_winUserOff >= 0 && refl.ReadAt(obj, m_winUserOff, wUser) && wUser) fl |= net::WDF_Interacting;
                if (m_winMovingMeshOff >= 0) {
                    ue3::UObject* mc = nullptr;
                    if (refl.ReadAt(obj, m_winMovingMeshOff, mc) && IsComponentValid(refl, mc)) {
                        if (m_compTransOff >= 0) refl.ReadAt(mc, m_compTransOff, tw.meshTrans);
                        if (m_compRotOff >= 0)   refl.ReadAt(mc, m_compRotOff, tw.meshRot);
                        fl |= net::WDF_HasMeshTransform;
                        ue3::UObject* brkMesh = nullptr;
                        if (m_winBrokenMeshOff >= 0 && m_staticMeshOff >= 0 && refl.ReadAt(obj, m_winBrokenMeshOff, brkMesh) && brkMesh) {
                            ue3::UObject* curMesh = nullptr;
                            if (refl.ReadAt(mc, m_staticMeshOff, curMesh) && curMesh == brkMesh) fl |= net::WDF_Broken;
                        }
                    }
                }
                tw.flags = fl;
                nextWindows[h] = tw;
                break;
            }
            case ClassBucket::BasementWindow: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_windows.find(h);
                if (prev != m_windows.end() && prev->second.actor == obj) {
                    nextWindows[h] = prev->second;
                    break;
                }
                TrackedWindow tw{};
                tw.actor = obj; tw.hash = h; tw.isBasement = true;
                uint8_t fl = 0;
                if (ReadBool(refl, obj, m_propBwinDisabled))    fl |= net::WDF_Disabled;
                if (ReadBool(refl, obj, m_propBwinInteracting)) fl |= net::WDF_Interacting;
                if (m_bwinMeshOff >= 0) {
                    ue3::UObject* wm = nullptr;
                    if (refl.ReadAt(obj, m_bwinMeshOff, wm) && IsComponentValid(refl, wm)) {
                        if (m_compRotOff >= 0)   refl.ReadAt(wm, m_compRotOff, tw.meshRot);
                        if (m_compTransOff >= 0) refl.ReadAt(wm, m_compTransOff, tw.meshTrans);
                        fl |= net::WDF_HasMeshTransform;
                    }
                }
                tw.flags = fl;
                nextWindows[h] = tw;
                break;
            }
            case ClassBucket::Wardrobe: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_hideProps.find(h);
                if (prev != m_hideProps.end() && prev->second.actor == obj) {
                    nextHide[h] = prev->second;
                    break;
                }
                TrackedHideProp hp{};
                hp.actor = obj; hp.hash = h; hp.propType = 0;
                if (m_wardLeftAngleOff >= 0)  refl.ReadAt(obj, m_wardLeftAngleOff, hp.valA);
                if (m_wardRightAngleOff >= 0) refl.ReadAt(obj, m_wardRightAngleOff, hp.valB);
                uint8_t fl = 0;
                if (ReadBool(refl, obj, m_propWardLeftEn, true))  fl |= 1;
                if (ReadBool(refl, obj, m_propWardRightEn, true)) fl |= 2;
                if (m_wardLeftMeshOff >= 0 && m_compRotOff >= 0) {
                    ue3::UObject* lm = nullptr; ue3::FRotator r{};
                    if (refl.ReadAt(obj, m_wardLeftMeshOff, lm) && IsComponentValid(refl, lm) && refl.ReadAt(lm, m_compRotOff, r)) {
                        hp.rotA = r.Yaw; fl |= 8;
                    }
                }
                if (m_wardRightMeshOff >= 0 && m_compRotOff >= 0) {
                    ue3::UObject* rm = nullptr; ue3::FRotator r{};
                    if (refl.ReadAt(obj, m_wardRightMeshOff, rm) && IsComponentValid(refl, rm) && refl.ReadAt(rm, m_compRotOff, r)) {
                        hp.rotB = r.Yaw; fl |= 16;
                    }
                }
                hp.flags = fl;
                nextHide[h] = hp;
                break;
            }
            case ClassBucket::Barrel: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_hideProps.find(h);
                if (prev != m_hideProps.end() && prev->second.actor == obj) {
                    nextHide[h] = prev->second;
                    break;
                }
                TrackedHideProp hp{};
                hp.actor = obj; hp.hash = h; hp.propType = 1;
                uint8_t fl = 0;
                if (ReadBool(refl, obj, m_propBarrelHasCover)) fl |= 1;
                if (ReadBool(refl, obj, m_propBarrelEnabled))  fl |= 2;
                if (ReadBool(refl, obj, m_propBarrelInteract)) fl |= net::HPF_Interacting;
                if (m_barrelCoverMeshOff >= 0) {
                    ue3::UObject* cm = nullptr;
                    if (refl.ReadAt(obj, m_barrelCoverMeshOff, cm) && IsComponentValid(refl, cm)) {
                        ue3::FRotator r{};
                        if (m_compRotOff >= 0 && refl.ReadAt(cm, m_compRotOff, r)) {
                            hp.rotA = r.Pitch; hp.rotB = r.Yaw; hp.rotC = r.Roll;
                            fl |= 8;
                        }
                        if (m_compTransOff >= 0) refl.ReadAt(cm, m_compTransOff, hp.trans);
                    }
                }
                hp.flags = fl;
                nextHide[h] = hp;
                break;
            }
            case ClassBucket::Pushable: {
                uint64_t h = ComputeActorGuidHash(refl, obj, m_pushGuidOff);
                auto prev = m_pushables.find(h);
                if (prev != m_pushables.end() && prev->second.actor == obj) {
                    nextPush[h] = prev->second;
                    break;
                }
                TrackedPushable tp{};
                tp.actor = obj; tp.hash = h;
                if (m_actorLocOff >= 0) refl.ReadAt(obj, m_actorLocOff, tp.pos);
                ue3::FRotator r{};
                if (m_actorRotOff >= 0 && refl.ReadAt(obj, m_actorRotOff, r)) tp.yawURU = ue3::PackAngleURU(r.Yaw);
                if (m_pushCurDispOff >= 0) refl.ReadAt(obj, m_pushCurDispOff, tp.disp);
                uint8_t fl = 0;
                if (ReadBool(refl, obj, m_propPushEnabled))    fl |= 1;
                if (ReadBool(refl, obj, m_propPushPhysActive)) fl |= 2;
                tp.flags = fl;
                nextPush[h] = tp;
                break;
            }
            case ClassBucket::Bashable: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_worldObjects.find(h);
                if (prev != m_worldObjects.end() && prev->second.actor == obj) { nextSimple[h] = prev->second; break; }
                TrackedSimpleObj so{};
                so.actor = obj; so.hash = h; so.kind = net::WorldObjectKind::Bashable;
                so.intState   = ReadBool(refl, obj, m_propBashBroken) ? 2 : (ReadBool(refl, obj, m_propBashBreaking) ? 1 : 0);
                so.extraFlags = (ReadBool(refl, obj, m_propBashEnabled) ? 1 : 0) | (ReadBool(refl, obj, m_propBashBrokenFwd) ? 2 : 0);
                nextSimple[h] = so;
                break;
            }
            case ClassBucket::Blocking: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_worldObjects.find(h);
                if (prev != m_worldObjects.end() && prev->second.actor == obj) { nextSimple[h] = prev->second; break; }
                TrackedSimpleObj so{};
                so.actor = obj; so.hash = h; so.kind = net::WorldObjectKind::Blocking;
                so.intState = ReadBool(refl, obj, m_propBlockEnabled) ? 1 : 0;
                nextSimple[h] = so;
                break;
            }
            case ClassBucket::CSA: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_worldObjects.find(h);
                if (prev != m_worldObjects.end() && prev->second.actor == obj) { nextSimple[h] = prev->second; break; }
                TrackedSimpleObj so{};
                so.actor = obj; so.hash = h; so.kind = net::WorldObjectKind::CSA;
                if (m_csaTrigCountOff >= 0) refl.ReadAt(obj, m_csaTrigCountOff, so.intState);
                so.extraFlags = ReadBool(refl, obj, m_propMarkerEnabled) ? 1 : 0;
                if (m_csaAnimPropOff >= 0) {
                    ue3::UObject* ap = nullptr;
                    if (refl.ReadAt(obj, m_csaAnimPropOff, ap) && IsActorValidAlive(refl, ap, nullptr, 0x100)) {
                        if (m_actorLocOff >= 0) refl.ReadAt(ap, m_actorLocOff, so.propPos);
                        if (m_actorRotOff >= 0) refl.ReadAt(ap, m_actorRotOff, so.propRot);
                        so.hasProp = true;
                    }
                }
                nextSimple[h] = so;
                break;
            }
            case ClassBucket::StoryPickup: {
                uint64_t h = ComputeActorGuidHash(refl, obj, -1);
                auto prev = m_worldObjects.find(h);
                if (prev != m_worldObjects.end() && prev->second.actor == obj) { nextSimple[h] = prev->second; break; }
                TrackedSimpleObj so{};
                so.actor = obj; so.hash = h; so.kind = net::WorldObjectKind::StoryPickup;
                so.intState   = ReadBool(refl, obj, m_propPickupUsed) ? 1 : 0;
                so.extraFlags = ReadBool(refl, obj, m_propPickupDisabled) ? 1 : 0;
                nextSimple[h] = so;
                break;
            }
            case ClassBucket::GameStateList:
                nextGSLists.push_back(obj);
                break;
            case ClassBucket::Enemy:
                nextEnemies[obj] = TrackEnemy(refl, obj);
                break;
            default: break;
        }
    }
    if (m_scan.index < gObjects->Count) return false;
    FinishWorldScan(refl);
    return true;
}

void WorldSync::FinishWorldScan(ue3::Reflection& refl) {
    auto& nextDoors   = m_scan.doors;
    auto& nextWindows = m_scan.windows;
    auto& nextHide    = m_scan.hide;
    auto& nextPush    = m_scan.push;
    auto& nextSimple  = m_scan.simple;

    // Przeglad trwa kilkanascie klatek, a w tym czasie stany znanych obiektow sie zmienialy. Bierzemy je z biezacych
    // map, bo starsza kopia wygladalaby przy nastepnym odczycie jak ruch lokalnego gracza.
    const auto keepActor = [](auto& next, auto& current) {
        for (auto& [hash, entry] : next)
            if (auto it = current.find(hash); it != current.end() && it->second.actor == entry.actor) entry = it->second;
    };
    const auto keepObject = [](auto& next, auto& current) {
        for (auto& [hash, entry] : next)
            if (auto it = current.find(hash); it != current.end() && it->second.obj == entry.obj) entry = it->second;
    };
    keepActor(nextDoors, m_doors);
    keepActor(nextWindows, m_windows);
    keepActor(nextHide, m_hideProps);
    keepActor(nextPush, m_pushables);
    keepActor(nextSimple, m_worldObjects);
    keepObject(m_scan.trackedSeqEvs, m_trackedSeqEvs);
    keepObject(m_scan.trackedSeqOps, m_trackedSeqOps);
    keepObject(m_scan.trackedMatinees, m_trackedMatinees);
    auto& nextEnemies = m_scan.enemies;
    std::erase_if(nextEnemies, [&](const auto& kv) { return !IsActorValidAlive(refl, kv.first, m_clsOLEnemyPawn, 0x800); });
    for (const auto& [enemy, te] : m_enemies) {
        if (!IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) continue;
        auto& entry = nextEnemies[enemy]; // takze wrog, ktory pojawil sie juz w trakcie przegladu
        const uint64_t spawner = entry.spawnerHash;
        const uint32_t mesh    = entry.meshHash;
        entry = te;
        if (entry.spawnerHash == 0) entry.spawnerHash = spawner;
        if (entry.meshHash == 0)    entry.meshHash    = mesh;
    }

    bool firstNonEmpty = m_doors.empty() && m_windows.empty() && m_matinees.empty() && m_seqEvents.empty() &&
                         (!nextDoors.empty() || !nextWindows.empty() || !nextHide.empty() ||
                          !nextEnemies.empty() || !m_scan.matinees.empty() || !m_scan.seqEvents.empty());

    // A sublevel streamed in later starts in its default state, so its changes are still missing.
    auto grown = [](const auto& now, const auto& before) {
        return std::any_of(now.begin(), now.end(), [&](const auto& kv) { return !before.contains(kv.first); });
    };
    if (m_scannedEpoch == m_mapEpoch && !m_resyncWanted &&
        (grown(nextDoors, m_doors) || grown(nextWindows, m_windows) || grown(nextHide, m_hideProps) ||
         grown(nextPush, m_pushables) || grown(nextSimple, m_worldObjects))) {
        RequestResync(std::max(1.5f, m_resyncLastDone + 8.0f - m_worldTime));
    }
    m_scannedEpoch = m_mapEpoch;

    m_doors.swap(nextDoors);
    m_windows.swap(nextWindows);
    m_hideProps.swap(nextHide);
    m_pushables.swap(nextPush);
    m_worldObjects.swap(nextSimple);
    m_gameStateLists.swap(m_scan.gsLists);
    m_enemies.swap(nextEnemies);
    m_aiSpawners.swap(m_scan.spawners);
    m_seqEvents.swap(m_scan.seqEvents);
    m_matinees.swap(m_scan.matinees);
    m_cineActions.swap(m_scan.cineActions);
    m_trackedSeqEvs.swap(m_scan.trackedSeqEvs);
    m_trackedSeqOps.swap(m_scan.trackedSeqOps);
    m_trackedMatinees.swap(m_scan.trackedMatinees);
    m_scan = {};

    if (firstNonEmpty) {
        O2_LOG_INFO("WorldSync: zeskanowano mape -> Doors=%zu Windows=%zu HideProps=%zu Pushables=%zu WorldObjs=%zu Enemies=%zu Spawners=%zu Matinees=%zu SeqEvs=%zu(sync=%zu) SeqOps=%zu CineActs=%zu",
                    m_doors.size(), m_windows.size(), m_hideProps.size(), m_pushables.size(),
                    m_worldObjects.size(), m_enemies.size(), m_aiSpawners.size(), m_matinees.size(),
                    m_seqEvents.size(), m_trackedSeqEvs.size(), m_trackedSeqOps.size(), m_cineActions.size());
    }
}

WorldSync::TrackedEnemy WorldSync::TrackEnemy(ue3::Reflection& refl, ue3::UObject* enemy) const {
    if (const auto prev = m_enemies.find(enemy); prev != m_enemies.end()) {
        TrackedEnemy te = prev->second;
        if (te.spawnerHash == 0) te.spawnerHash = ComputeEnemySpawnerHash(refl, enemy);
        if (te.meshHash == 0)    te.meshHash    = ComputeEnemyMeshHash(refl, enemy);
        return te;
    }
    TrackedEnemy te{};
    te.actor         = enemy;
    te.actorHash     = ComputeActorGuidHash(refl, enemy, -1);
    te.spawnerHash   = ComputeEnemySpawnerHash(refl, enemy);
    te.classHash     = Fnv1a32(refl.GetObjectClassName(enemy));
    te.meshHash      = ComputeEnemyMeshHash(refl, enemy);
    te.isFriendlyNpc = (m_clsOLPawnLynn && refl.IsA(enemy, m_clsOLPawnLynn)) ||
                       (m_clsOLPawnJessica && refl.IsA(enemy, m_clsOLPawnJessica));
    te.firstSeenAt   = m_worldTime;
    return te;
}

void WorldSync::RefreshEnemiesFast(ue3::Reflection& refl) {
    if (!m_clsOLEnemyPawn) return;
    auto* gObjects = refl.GObjects();
    if (!gObjects || !gObjects->Data || gObjects->Count <= 0) return;

    // Silnik ma gotowa liste postaci (WorldInfo.PawnList -> NextPawn). Jest na niej takze Blake, wiec pusta lista
    // znaczy, ze nie da sie z niej skorzystac. Kogo by na niej zabraklo, tego znajdzie zwykly przeglad mapy.
    if (m_worldPawnListOff >= 0 && m_pawnNextOff >= 0 && IsActorValidAlive(refl, m_worldInfo, nullptr, 0x200)) {
        ue3::UObject* pawn = nullptr;
        refl.ReadAt(m_worldInfo, m_worldPawnListOff, pawn);
        int seen = 0;
        while (seen < 512 && refl.IsReadablePtr(pawn, static_cast<size_t>(m_pawnNextOff) + 8) && IsComponentValid(refl, pawn)) {
            ++seen;
            if (IsActorValidAlive(refl, pawn, m_clsOLEnemyPawn, 0x800)) m_enemies[pawn] = TrackEnemy(refl, pawn);
            ue3::UObject* next = nullptr;
            refl.ReadAt(pawn, m_pawnNextOff, next);
            pawn = next;
        }
        if (seen > 0) {
            std::erase_if(m_enemies, [&](const auto& kv) { return !IsActorValidAlive(refl, kv.first, m_clsOLEnemyPawn, 0x800); });
            return;
        }
    }

    std::unordered_map<ue3::UObject*, TrackedEnemy> nextEnemies;
    nextEnemies.reserve(m_enemies.size() + 8);

    const int32_t count = gObjects->Count;
    for (int32_t i = 0; i < count; ++i) {
        ue3::UObject* obj = gObjects->Data[i];
        if (!obj) continue;

        ue3::UObject* cls = refl.GetClass(obj);
        ClassBucket bucket = ClassifyClass(refl, cls);
        if (bucket != ClassBucket::Enemy) continue;

        std::string objName = refl.GetObjectName(obj);
        if (objName.rfind("Default__", 0) == 0) continue;
        if (!IsActorValidAlive(refl, obj, m_clsOLEnemyPawn, 0x800)) continue;
        nextEnemies[obj] = TrackEnemy(refl, obj);
    }

    m_enemies.swap(nextEnemies);
}

// ============================================================================
// 1. DRZWI + ZAMKI/ZASUWY (OLDoor + DoorMainMesh + LockPartA/B/C + OnStateChanged + BlockingCollision)
// ============================================================================
void WorldSync::PollDoors(ue3::Reflection& refl, net::UdpTransport& net) {
    for (auto& [hash, td] : m_doors) {
        if (!IsActorValidAlive(refl, td.actor, m_clsOLDoor, 0x450)) continue;
        // Gracz, ktory sam chwycil drzwi, nadaje od razu, nawet tuz po zmianie partnera
        ue3::UObject* dUser = nullptr;
        if (m_doorUserOff >= 0) refl.ReadAt(td.actor, m_doorUserOff, dUser);
        const bool heroHolds = dUser && dUser == m_tickHero;
        if (m_worldTime < td.suppressUntil && !heroHolds) continue;

        uint8_t curState = 0, curBreak = 0;
        float curOpen = 0.0f, curTargetOpen = 0.0f;
        float curLock = 0.0f, curTargetLock = 0.0f;
        if (m_doorStateOff >= 0)        refl.ReadAt(td.actor, m_doorStateOff, curState);
        if (m_doorBreakStateOff >= 0)   refl.ReadAt(td.actor, m_doorBreakStateOff, curBreak);
        if (m_doorOpenRatioOff >= 0)    refl.ReadAt(td.actor, m_doorOpenRatioOff, curOpen);
        if (m_doorTargetOpenOff >= 0)   refl.ReadAt(td.actor, m_doorTargetOpenOff, curTargetOpen);
        if (m_doorLockedRatioOff >= 0)  refl.ReadAt(td.actor, m_doorLockedRatioOff, curLock);
        if (m_doorTargetLockedOff >= 0) refl.ReadAt(td.actor, m_doorTargetLockedOff, curTargetLock);

        uint16_t curFlags = 0;
        if (ReadBool(refl, td.actor, m_propDoorLocked))      curFlags |= net::DF_Locked;
        if (ReadBool(refl, td.actor, m_propDoorBlocked))     curFlags |= net::DF_Blocked;
        if (ReadBool(refl, td.actor, m_propDoorBrokenFwd))   curFlags |= net::DF_BrokenForward;
        if (ReadBool(refl, td.actor, m_propDoorAnimLock))    curFlags |= net::DF_AnimatingLock;
        if (ReadBool(refl, td.actor, m_propDoorKnownLocked)) curFlags |= net::DF_KnownLocked;
        if (ReadBool(refl, td.actor, m_propDoorOpenedByPly)) curFlags |= net::DF_WasOpenedByPlayer;
        if (dUser) curFlags |= net::DF_Interacting;

        ue3::FRotator curDoorRot = td.doorMeshRot;
        if (m_doorMainMeshOff >= 0 && m_compRotOff >= 0) {
            ue3::UObject* dm = nullptr;
            if (refl.ReadAt(td.actor, m_doorMainMeshOff, dm) && IsComponentValid(refl, dm)) {
                refl.ReadAt(dm, m_compRotOff, curDoorRot);
                curFlags |= net::DF_HasDoorMesh;
            }
        }

        ue3::FRotator curLockARot = td.lockARot, curLockBRot = td.lockBRot, curLockCRot = td.lockCRot;
        ue3::FVector  curLockATr  = td.lockATrans, curLockBTr = td.lockBTrans, curLockCTr = td.lockCTrans;
        auto pollLockPart = [&](int partOff, ue3::FRotator& r, ue3::FVector& t, uint16_t bit) {
            if (partOff >= 0 && m_compRotOff >= 0 && m_compTransOff >= 0) {
                ue3::UObject* lp = nullptr;
                if (refl.ReadAt(td.actor, partOff, lp) && IsComponentValid(refl, lp)) {
                    ue3::FRotator rr{}; ue3::FVector tt{};
                    if (refl.ReadAt(lp, m_compRotOff, rr) && refl.ReadAt(lp, m_compTransOff, tt) && IsLockTransSane(tt)) {
                        r = rr; t = tt;
                        curFlags |= bit;
                    }
                }
            }
        };
        pollLockPart(m_doorLockPartAOff, curLockARot, curLockATr, net::DF_HasLockA);
        pollLockPart(m_doorLockPartBOff, curLockBRot, curLockBTr, net::DF_HasLockB);
        pollLockPart(m_doorLockPartCOff, curLockCRot, curLockCTr, net::DF_HasLockC);

        bool changed = (curState != td.doorState) ||
                       (curBreak != td.doorBreakState) ||
                       (curFlags != td.flags) ||
                       (std::fabs(curOpen - td.openRatio) > 0.025f) ||
                       (std::fabs(curTargetOpen - td.targetOpenRatio) > 0.025f) ||
                       (std::fabs(curLock - td.lockedRatio) > 0.03f) ||
                       (std::fabs(curTargetLock - td.targetLockedRatio) > 0.03f) ||
                       (RotDeltaMax(curDoorRot, td.doorMeshRot) > 90) ||
                       (RotDeltaMax(curLockARot, td.lockARot) > 80) ||
                       (curLockATr.DistSq(td.lockATrans) > 0.16f) ||
                       (RotDeltaMax(curLockBRot, td.lockBRot) > 80) ||
                       (curLockBTr.DistSq(td.lockBTrans) > 0.16f) ||
                       (RotDeltaMax(curLockCRot, td.lockCRot) > 80) ||
                       (curLockCTr.DistSq(td.lockCTrans) > 0.16f);

        const bool send = m_ledger.ShouldSend(hash, changed, dUser != nullptr || IsHeroNear(refl, td.actor), m_worldTime);
        if (changed) {
            bool logThis = (curState != td.doorState) ||
                           ((curFlags & (net::DF_Locked | net::DF_Blocked | net::DF_AnimatingLock)) !=
                            (td.flags & (net::DF_Locked | net::DF_Blocked | net::DF_AnimatingLock))) ||
                           ((m_worldTime - td.lastLogTime) > 1.0f);

            td.doorState         = curState;
            td.doorBreakState    = curBreak;
            td.flags             = curFlags;
            td.openRatio         = curOpen;
            td.targetOpenRatio   = curTargetOpen;
            td.lockedRatio       = curLock;
            td.targetLockedRatio = curTargetLock;
            td.doorMeshRot       = curDoorRot;
            td.lockARot          = curLockARot;
            td.lockATrans        = curLockATr;
            td.lockBRot          = curLockBRot;
            td.lockBTrans        = curLockBTr;
            td.lockCRot          = curLockCRot;
            td.lockCTrans        = curLockCTr;

            if (send) SendLocalChange(net, net::PacketType::DoorEvent, MakeDoorEvent(hash, td));

            if (send && logThis) {
                td.lastLogTime = m_worldTime;
                O2_LOG_INFO("WorldSync: [TX DOOR] %s | state=%u open=%.2f->%.2f lock=%d(%.2f->%.2f anim=%d) meshYaw=%d locks=%d%d%d",
                            refl.GetObjectName(td.actor).c_str(), curState, curOpen, curTargetOpen,
                            (curFlags & net::DF_Locked) ? 1 : 0, curLock, curTargetLock,
                            (curFlags & net::DF_AnimatingLock) ? 1 : 0, curDoorRot.Yaw,
                            (curFlags & net::DF_HasLockA) ? 1 : 0,
                            (curFlags & net::DF_HasLockB) ? 1 : 0,
                            (curFlags & net::DF_HasLockC) ? 1 : 0);
            }
        }
    }
}

void WorldSync::ApplyRemoteDoorEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                     ue3::UObject* localHero, const net::PacketDoorEvent& ev) {
    auto it = m_doors.find(ev.actorHash);
    if (it == m_doors.end()) {
        TryOnDemandRescan(refl);
        it = m_doors.find(ev.actorHash);
        if (it == m_doors.end()) return;
    }

    auto& td = it->second;
    if (!IsActorValidAlive(refl, td.actor, m_clsOLDoor, 0x450)) return;

    // Ochrona przed nadpisaniem drzwi/zamka, z ktorymi LOKALNY gracz wlasnie w tej chwili wchodzi w interakcje!
    ue3::UObject* localDoorUser = nullptr;
    if (m_doorUserOff >= 0) refl.ReadAt(td.actor, m_doorUserOff, localDoorUser);
    bool localInteractingNow = (localDoorUser != nullptr && localHero != nullptr && localDoorUser == localHero);
    if (localInteractingNow && ev.doorBreakState == 0) {
        m_ledger.Outrank(ev.actorHash, ev.stamp.rev);
        return;
    }
    if (!AdmitRemoteState(net::PacketType::DoorEvent, ev.actorHash, ev.stamp,
                          sync_policy::MergeDoor(MakeDoorEvent(ev.actorHash, td), ev),
                          (ev.flags & net::DF_Interacting) != 0)) return;
    // An old break replayed by a snapshot must not fire the level script a second time.
    if (ev.stamp.mode != net::StateMode::Live && ev.doorBreakState != 0 && td.doorBreakState == 0)
        m_kismetMuteUntil = m_worldTime + 1.0f;

    const bool wantLocked   = (ev.flags & net::DF_Locked) != 0;
    const bool wantBlocked  = (ev.flags & net::DF_Blocked) != 0;
    const bool wantAnimLock = (ev.flags & net::DF_AnimatingLock) != 0;
    const bool wantInteract = (ev.flags & net::DF_Interacting) != 0;
    const bool lockOrBlockChanged = (wantLocked != ((td.flags & net::DF_Locked) != 0)) ||
                                    (wantBlocked != ((td.flags & net::DF_Blocked) != 0));

    // 1. Logiczne pola drzwi i zamka (lacznie z bKnownLocked i bWasOpenedByPlayer!)
    if (m_propDoorLocked)      refl.WriteBoolProperty(td.actor, m_propDoorLocked, wantLocked);
    if (m_propDoorBlocked)     refl.WriteBoolProperty(td.actor, m_propDoorBlocked, wantBlocked);
    if (m_propDoorBrokenFwd)   refl.WriteBoolProperty(td.actor, m_propDoorBrokenFwd, (ev.flags & net::DF_BrokenForward) != 0);
    if (m_propDoorAnimLock)    refl.WriteBoolProperty(td.actor, m_propDoorAnimLock, wantAnimLock);
    if (m_propDoorKnownLocked) refl.WriteBoolProperty(td.actor, m_propDoorKnownLocked, (ev.flags & net::DF_KnownLocked) != 0);
    if (m_propDoorOpenedByPly) refl.WriteBoolProperty(td.actor, m_propDoorOpenedByPly, (ev.flags & net::DF_WasOpenedByPlayer) != 0);

    float tgtOpen = wantInteract ? ev.openRatio : ev.targetOpenRatio;
    float tgtLock = wantAnimLock ? ev.lockedRatio : (wantLocked ? 1.0f : 0.0f);
    float curLock = wantAnimLock ? ev.lockedRatio : (wantLocked ? 1.0f : 0.0f);
    // Drzwi, ktore gra sama domyka lub otwiera do tego samego celu, zostawiamy jej. Stany z sieci sa o kilkadziesiat
    // milisekund starsze, wiec cofalyby skrzydlo co pakiet. Poprawiamy dopiero wyrazny rozjazd.
    uint8_t localState = 0;
    float   localOpen = 0.0f, localTarget = 0.0f;
    const bool selfRunning = !wantInteract && ev.doorState != 0 &&
        m_doorStateOff >= 0      && refl.ReadAt(td.actor, m_doorStateOff, localState) && localState == ev.doorState &&
        m_doorOpenRatioOff >= 0  && refl.ReadAt(td.actor, m_doorOpenRatioOff, localOpen) &&
        m_doorTargetOpenOff >= 0 && refl.ReadAt(td.actor, m_doorTargetOpenOff, localTarget) &&
        std::fabs(localTarget - tgtOpen) < 0.03f && std::fabs(localOpen - ev.openRatio) < 0.20f;
    if (m_doorOpenRatioOff >= 0 && !selfRunning) refl.WriteAt(td.actor, m_doorOpenRatioOff, ev.openRatio);
    if (m_doorTargetOpenOff >= 0)   refl.WriteAt(td.actor, m_doorTargetOpenOff, tgtOpen);
    if (m_doorLockedRatioOff >= 0)  refl.WriteAt(td.actor, m_doorLockedRatioOff, curLock);
    if (m_doorTargetLockedOff >= 0) refl.WriteAt(td.actor, m_doorTargetLockedOff, tgtLock);

    // KRYTYCZNE: gdy partner trzyma drzwi (wantInteract) a u nas DoorUser==nullptr, trzymamy DS_Idle (0),
    // zeby OLDoor::Tick NIE cofal zamka/drzwi i NIE rozjezdzal LockPartA/B/C!
    if (m_doorStateOff >= 0) {
        uint8_t safeState = wantInteract ? 0 : ev.doorState;
        refl.WriteAt(td.actor, m_doorStateOff, safeState);
    }

    // Gdy zmienil sie stan zamka/blokady -> powiadamiamy natywny OLDoor::OnStateChanged (prompt + navmesh + stan wewnetrzny)
    if (lockOrBlockChanged && m_fnDoorOnStateChg && origPE) {
        uint8_t dummy[16]{};
        origPE(td.actor, m_fnDoorOnStateChg, dummy, nullptr);
    }

    // 2. BEZPOSREDNIA rotacja skrzydla drzwi (DoorMainMesh::SetRotation)
    ue3::FRotator newDoorRot{ ev.doorMeshPitch, ev.doorMeshYaw, ev.doorMeshRoll };
    if ((ev.flags & net::DF_HasDoorMesh) && m_doorMainMeshOff >= 0 && !selfRunning) {
        ue3::UObject* dm = nullptr;
        if (refl.ReadAt(td.actor, m_doorMainMeshOff, dm) && IsComponentValid(refl, dm)) {
            if (wantInteract || ev.doorState == 0) {
                TweenComponent(refl, dm, &newDoorRot, nullptr);
            } else { // od teraz skrzydlem steruje OLDoor::Tick
                m_tweens.erase(dm);
                InvokeCompSetRotation(origPE, dm, newDoorRot);
            }
        }
    }

    // 3. BEZPOSREDNIA aktualizacja kolizji przejscia (BlockingCollision)
    if (m_doorBlockColOff >= 0) {
        ue3::UObject* bc = nullptr;
        if (refl.ReadAt(td.actor, m_doorBlockColOff, bc) && IsComponentValid(refl, bc)) {
            bool doorClosed = (wantLocked || wantBlocked) ||
                              ((std::fabs(ev.openRatio) < 0.20f) && (std::abs(ev.doorMeshYaw) < 2500) && (ev.doorBreakState == 0));
            InvokeCompSetActorCollision(origPE, bc, doorClosed, doorClosed);
        }
    }

    // 4. BEZPOSREDNIA transformacja WSZYSTKICH 3 czesci zamka/zasuwy (LockPartA + LockPartB + LockPartC!)
    auto applyLockPart = [&](uint16_t hasBit, int partOff, const ue3::FRotator& r, const ue3::FVector& t) {
        if ((ev.flags & hasBit) && partOff >= 0 && IsLockTransSane(t)) {
            ue3::UObject* lp = nullptr;
            if (refl.ReadAt(td.actor, partOff, lp) && IsComponentValid(refl, lp)) TweenComponent(refl, lp, &r, &t);
        }
    };
    ue3::FRotator newLockARot{ ev.lockAPitch, ev.lockAYaw, ev.lockARoll };
    ue3::FVector  newLockATr { ev.lockATransX, ev.lockATransY, ev.lockATransZ };
    ue3::FRotator newLockBRot{ ev.lockBPitch, ev.lockBYaw, ev.lockBRoll };
    ue3::FVector  newLockBTr { ev.lockBTransX, ev.lockBTransY, ev.lockBTransZ };
    ue3::FRotator newLockCRot{ ev.lockCPitch, ev.lockCYaw, ev.lockCRoll };
    ue3::FVector  newLockCTr { ev.lockCTransX, ev.lockCTransY, ev.lockCTransZ };

    applyLockPart(net::DF_HasLockA, m_doorLockPartAOff, newLockARot, newLockATr);
    applyLockPart(net::DF_HasLockB, m_doorLockPartBOff, newLockBRot, newLockBTr);
    applyLockPart(net::DF_HasLockC, m_doorLockPartCOff, newLockCRot, newLockCTr);

    // 5. Wywazenie drzwi (BreakDoor)
    if (ev.doorBreakState != 0 && td.doorBreakState == 0) {
        if (m_doorBreakStateOff >= 0) refl.WriteAt(td.actor, m_doorBreakStateOff, ev.doorBreakState);
        if (m_fnDoorBreak && origPE && localHero && m_doorBrkParmsSize > 0 && m_doorBrkParmsSize <= 64) {
            uint8_t parms[64]{};
            if (m_doorBrkBreakerOff >= 0) std::memcpy(parms + m_doorBrkBreakerOff, &localHero, sizeof(ue3::UObject*));
            if (m_doorBrkRevOff >= 0) {
                uint32_t rev = ((ev.flags & net::DF_BrokenForward) == 0) ? 1U : 0U;
                std::memcpy(parms + m_doorBrkRevOff, &rev, 4);
            }
            origPE(td.actor, m_fnDoorBreak, parms, nullptr);
        }
    }

    bool logThis = (ev.doorState != td.doorState) || lockOrBlockChanged || ((m_worldTime - td.lastLogTime) > 1.0f);
    if (logThis) {
        td.lastLogTime = m_worldTime;
        O2_LOG_INFO("WorldSync: [RX DOOR] %s | state=%u open=%.2f lock=%d(%.2f anim=%d) meshYaw=%d locks=%d%d%d",
                    refl.GetObjectName(td.actor).c_str(), ev.doorState, ev.openRatio,
                    wantLocked ? 1 : 0, curLock, wantAnimLock ? 1 : 0, ev.doorMeshYaw,
                    (ev.flags & net::DF_HasLockA) ? 1 : 0,
                    (ev.flags & net::DF_HasLockB) ? 1 : 0,
                    (ev.flags & net::DF_HasLockC) ? 1 : 0);
    }

    td.doorState         = wantInteract ? 0 : ev.doorState;
    td.doorBreakState    = ev.doorBreakState;
    // U nas nikt tych drzwi nie trzyma. Zapamietana flaga partnera wygladalaby potem jak nasza zmiana i wracala do niego.
    td.flags             = static_cast<uint16_t>(ev.flags & ~net::DF_Interacting);
    td.openRatio         = ev.openRatio;
    td.targetOpenRatio   = tgtOpen;
    td.lockedRatio       = curLock;
    td.targetLockedRatio = tgtLock;
    td.doorMeshRot       = newDoorRot;
    td.lockARot          = newLockARot;
    td.lockATrans        = newLockATr;
    td.lockBRot          = newLockBRot;
    td.lockBTrans        = newLockBTr;
    td.lockCRot          = newLockCRot;
    td.lockCTrans        = newLockCTr;
    // Dluzsze tlumienie echa podczas animacji/zmiany zamka (1.35s) eliminuje cofanie zasuwy!
    td.suppressUntil     = m_worldTime + ((lockOrBlockChanged || wantAnimLock || wantInteract) ? 1.0f : 0.5f);
}

// ============================================================================
// 2. OKNA I OKNA PIWNICZNE (OLWindow + MovingWindowMesh, OLBasementWindow + WindowMesh)
// ============================================================================
void WorldSync::PollWindows(ue3::Reflection& refl, net::UdpTransport& net) {
    for (auto& [hash, tw] : m_windows) {
        if (!IsActorValidAlive(refl, tw.actor, tw.isBasement ? m_clsOLBasementWin : m_clsOLWindow, 0x260)) continue;
        ue3::UObject* wUser = nullptr;
        if (!tw.isBasement && m_winUserOff >= 0) refl.ReadAt(tw.actor, m_winUserOff, wUser);
        if (m_worldTime < tw.suppressUntil && !(wUser && wUser == m_tickHero)) continue;

        uint8_t curState = tw.windowState;
        float curOpen = tw.openRatio, curTarget = tw.targetOpenRatio;
        uint8_t curFlags = 0;
        ue3::FVector  curTr  = tw.meshTrans;
        ue3::FRotator curRot = tw.meshRot;

        if (!tw.isBasement) {
            if (m_winStateOff >= 0)      refl.ReadAt(tw.actor, m_winStateOff, curState);
            if (m_winOpenRatioOff >= 0)  refl.ReadAt(tw.actor, m_winOpenRatioOff, curOpen);
            if (m_winTargetOpenOff >= 0) refl.ReadAt(tw.actor, m_winTargetOpenOff, curTarget);
            if (ReadBool(refl, tw.actor, m_propWinOpenedPlayer)) curFlags |= net::WDF_OpenedByPlayer;
            if (ReadBool(refl, tw.actor, m_propWinOpenedInside)) curFlags |= net::WDF_OpenedFromInside;
            if (ReadBool(refl, tw.actor, m_propWinDisabled))     curFlags |= net::WDF_Disabled;
            if (wUser) curFlags |= net::WDF_Interacting;
            if (m_winMovingMeshOff >= 0) {
                ue3::UObject* mc = nullptr;
                if (refl.ReadAt(tw.actor, m_winMovingMeshOff, mc) && IsComponentValid(refl, mc)) {
                    if (m_compTransOff >= 0) refl.ReadAt(mc, m_compTransOff, curTr);
                    if (m_compRotOff >= 0)   refl.ReadAt(mc, m_compRotOff, curRot);
                    curFlags |= net::WDF_HasMeshTransform;
                    ue3::UObject* brkMesh = nullptr;
                    if (m_winBrokenMeshOff >= 0 && m_staticMeshOff >= 0 && refl.ReadAt(tw.actor, m_winBrokenMeshOff, brkMesh) && brkMesh) {
                        ue3::UObject* curMesh = nullptr;
                        if (refl.ReadAt(mc, m_staticMeshOff, curMesh) && curMesh == brkMesh) curFlags |= net::WDF_Broken;
                    }
                }
            }
        } else {
            if (ReadBool(refl, tw.actor, m_propBwinDisabled))    curFlags |= net::WDF_Disabled;
            if (ReadBool(refl, tw.actor, m_propBwinInteracting)) curFlags |= net::WDF_Interacting;
            if (m_bwinMeshOff >= 0) {
                ue3::UObject* wm = nullptr;
                if (refl.ReadAt(tw.actor, m_bwinMeshOff, wm) && IsComponentValid(refl, wm)) {
                    if (m_compTransOff >= 0) refl.ReadAt(wm, m_compTransOff, curTr);
                    if (m_compRotOff >= 0)   refl.ReadAt(wm, m_compRotOff, curRot);
                    curFlags |= net::WDF_HasMeshTransform;
                }
            }
        }

        bool changed = (curState != tw.windowState) ||
                       (curFlags != tw.flags) ||
                       (std::fabs(curOpen - tw.openRatio) > 0.03f) ||
                       (std::fabs(curTarget - tw.targetOpenRatio) > 0.03f) ||
                       (curTr.DistSq(tw.meshTrans) > 1.0f) ||
                       (RotDeltaMax(curRot, tw.meshRot) > 120);

        const bool send = m_ledger.ShouldSend(hash, changed, wUser != nullptr || IsHeroNear(refl, tw.actor), m_worldTime);
        if (changed) {
            tw.windowState     = curState;
            tw.flags           = curFlags;
            tw.openRatio       = curOpen;
            tw.targetOpenRatio = curTarget;
            tw.meshTrans       = curTr;
            tw.meshRot         = curRot;

            if (send) SendLocalChange(net, net::PacketType::WindowEvent, MakeWindowEvent(hash, tw));

            if (send && (m_worldTime - tw.lastLogTime) > 1.0f) {
                tw.lastLogTime = m_worldTime;
                O2_LOG_INFO("WorldSync: [TX WIN] %s | state=%u open=%.2f transZ=%.1f broken=%d",
                            refl.GetObjectName(tw.actor).c_str(), curState, curOpen, curTr.Z,
                            (curFlags & net::WDF_Broken) ? 1 : 0);
            }
        }
    }
}

void WorldSync::ApplyRemoteWindowEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                       ue3::UObject* localHero, const net::PacketWindowEvent& ev) {
    auto it = m_windows.find(ev.actorHash);
    if (it == m_windows.end()) {
        TryOnDemandRescan(refl);
        it = m_windows.find(ev.actorHash);
        if (it == m_windows.end()) return;
    }

    auto& tw = it->second;
    if (!IsActorValidAlive(refl, tw.actor, tw.isBasement ? m_clsOLBasementWin : m_clsOLWindow, 0x260)) return;
    ue3::UObject* localWinUser = nullptr;
    if (!tw.isBasement && localHero && !(ev.flags & net::WDF_Broken) && m_winUserOff >= 0 &&
        refl.ReadAt(tw.actor, m_winUserOff, localWinUser) && localWinUser == localHero) {
        m_ledger.Outrank(ev.actorHash, ev.stamp.rev); // okno trzyma lokalny gracz
        return;
    }
    if (!AdmitRemoteState(net::PacketType::WindowEvent, ev.actorHash, ev.stamp,
                          sync_policy::MergeWindow(MakeWindowEvent(ev.actorHash, tw), ev),
                          (ev.flags & net::WDF_Interacting) != 0)) return;
    if (ev.stamp.mode != net::StateMode::Live && (ev.flags & net::WDF_Broken) && !(tw.flags & net::WDF_Broken))
        m_kismetMuteUntil = m_worldTime + 1.0f;

    ue3::FVector  newTr{ ev.meshTransX, ev.meshTransY, ev.meshTransZ };
    ue3::FRotator newRot{ ev.meshRotPitch, ev.meshRotYaw, ev.meshRotRoll };
    const bool  partnerHolds = (ev.flags & net::WDF_Interacting) != 0;
    const float tgtOpen      = partnerHolds ? ev.openRatio : ev.targetOpenRatio;

    if (!tw.isBasement) {
        if (m_propWinOpenedPlayer) refl.WriteBoolProperty(tw.actor, m_propWinOpenedPlayer, (ev.flags & net::WDF_OpenedByPlayer) != 0);
        if (m_propWinOpenedInside) refl.WriteBoolProperty(tw.actor, m_propWinOpenedInside, (ev.flags & net::WDF_OpenedFromInside) != 0);
        if (m_propWinDisabled)     refl.WriteBoolProperty(tw.actor, m_propWinDisabled, (ev.flags & net::WDF_Disabled) != 0);

        if (m_winOpenRatioOff >= 0)  refl.WriteAt(tw.actor, m_winOpenRatioOff, ev.openRatio);
        if (m_winTargetOpenOff >= 0) refl.WriteAt(tw.actor, m_winTargetOpenOff, tgtOpen);
        if (!partnerHolds && m_winStateOff >= 0) refl.WriteAt(tw.actor, m_winStateOff, ev.windowState);

        // BEZPOSREDNIE przesuniecie/obrot szyby okna (MovingWindowMesh::SetTranslation + SetRotation!)
        if ((ev.flags & net::WDF_HasMeshTransform) && m_winMovingMeshOff >= 0) {
            ue3::UObject* mc = nullptr;
            if (refl.ReadAt(tw.actor, m_winMovingMeshOff, mc) && IsComponentValid(refl, mc))
                TweenComponent(refl, mc, &newRot, &newTr);
        }

        if ((ev.flags & net::WDF_Broken) && !(tw.flags & net::WDF_Broken) &&
            m_fnWinScriptBreak && origPE && localHero && m_winBrkParmsSize > 0 && m_winBrkParmsSize <= 32) {
            uint8_t parms[32]{};
            if (m_winBrkTrigOff >= 0) std::memcpy(parms + m_winBrkTrigOff, &localHero, sizeof(ue3::UObject*));
            origPE(tw.actor, m_fnWinScriptBreak, parms, nullptr);
        }
    } else {
        if (m_propBwinDisabled) refl.WriteBoolProperty(tw.actor, m_propBwinDisabled, (ev.flags & net::WDF_Disabled) != 0);
        if ((ev.flags & net::WDF_HasMeshTransform) && m_bwinMeshOff >= 0) {
            ue3::UObject* wm = nullptr;
            if (refl.ReadAt(tw.actor, m_bwinMeshOff, wm) && IsComponentValid(refl, wm))
                TweenComponent(refl, wm, &newRot, &newTr);
        }
    }

    if ((m_worldTime - tw.lastLogTime) > 1.0f) {
        tw.lastLogTime = m_worldTime;
        O2_LOG_INFO("WorldSync: [RX WIN] %s | state=%u open=%.2f transZ=%.1f",
                    refl.GetObjectName(tw.actor).c_str(), ev.windowState, ev.openRatio, ev.meshTransZ);
    }

    // Zapamietujemy to, co naprawde ustawilismy u siebie. Inaczej nastepny odczyt okna wygladalby jak ruch naszego gracza.
    if (!partnerHolds) {
        tw.windowState = ev.windowState;
    } else if (!tw.isBasement && m_winStateOff >= 0) {
        refl.ReadAt(tw.actor, m_winStateOff, tw.windowState);
    }
    tw.flags           = static_cast<uint8_t>(ev.flags & ~net::WDF_Interacting);
    tw.openRatio       = ev.openRatio;
    tw.targetOpenRatio = tgtOpen;
    if (ev.flags & net::WDF_HasMeshTransform) {
        tw.meshTrans = newTr;
        tw.meshRot   = newRot;
    }
    tw.suppressUntil   = m_worldTime + (partnerHolds ? 1.0f : 0.5f);
}

// ============================================================================
// 3. SZAFY (OLWardrobe + InsideLeft/RightDoorMesh) I BECZKI (OLHidingBarrel + CoverMesh)
// ============================================================================
void WorldSync::PollHideProps(ue3::Reflection& refl, net::UdpTransport& net) {
    for (auto& [hash, hp] : m_hideProps) {
        if (!IsActorValidAlive(refl, hp.actor, hp.propType == 0 ? m_clsOLWardrobe : m_clsOLHidingBarrel, 0x280)) continue;
        if (m_worldTime < hp.suppressUntil) continue;

        if (hp.propType == 0) {
            float curL = 0.0f, curR = 0.0f;
            if (m_wardLeftAngleOff >= 0)  refl.ReadAt(hp.actor, m_wardLeftAngleOff, curL);
            if (m_wardRightAngleOff >= 0) refl.ReadAt(hp.actor, m_wardRightAngleOff, curR);
            uint8_t curFl = 0;
            if (ReadBool(refl, hp.actor, m_propWardLeftEn, true))  curFl |= 1;
            if (ReadBool(refl, hp.actor, m_propWardRightEn, true)) curFl |= 2;

            int32_t curYawL = hp.rotA, curYawR = hp.rotB;
            if (m_wardLeftMeshOff >= 0 && m_compRotOff >= 0) {
                ue3::UObject* lm = nullptr; ue3::FRotator r{};
                if (refl.ReadAt(hp.actor, m_wardLeftMeshOff, lm) && IsComponentValid(refl, lm) && refl.ReadAt(lm, m_compRotOff, r)) {
                    curYawL = r.Yaw; curFl |= 8;
                }
            }
            if (m_wardRightMeshOff >= 0 && m_compRotOff >= 0) {
                ue3::UObject* rm = nullptr; ue3::FRotator r{};
                if (refl.ReadAt(hp.actor, m_wardRightMeshOff, rm) && IsComponentValid(refl, rm) && refl.ReadAt(rm, m_compRotOff, r)) {
                    curYawR = r.Yaw; curFl |= 16;
                }
            }

            bool changed = (curFl != hp.flags) ||
                           (std::fabs(curL - hp.valA) > 0.04f) ||
                           (std::fabs(curR - hp.valB) > 0.04f) ||
                           (AngleDiffAbsURU(ue3::PackAngleURU(curYawL), ue3::PackAngleURU(hp.rotA)) > 120) ||
                           (AngleDiffAbsURU(ue3::PackAngleURU(curYawR), ue3::PackAngleURU(hp.rotB)) > 120);
            const bool send = m_ledger.ShouldSend(hash, changed, IsHeroNear(refl, hp.actor), m_worldTime);
            if (changed) {
                hp.flags = curFl; hp.valA = curL; hp.valB = curR; hp.rotA = curYawL; hp.rotB = curYawR;
                if (send) SendLocalChange(net, net::PacketType::HidePropEvent, MakeHidePropEvent(hash, hp));
            }
        } else {
            uint8_t curFl = 0;
            if (ReadBool(refl, hp.actor, m_propBarrelHasCover)) curFl |= 1;
            if (ReadBool(refl, hp.actor, m_propBarrelEnabled))  curFl |= 2;
            if (ReadBool(refl, hp.actor, m_propBarrelInteract)) curFl |= net::HPF_Interacting;
            int32_t curP = hp.rotA, curY = hp.rotB, curR = hp.rotC;
            ue3::FVector curTr = hp.trans;
            if (m_barrelCoverMeshOff >= 0) {
                ue3::UObject* cm = nullptr;
                if (refl.ReadAt(hp.actor, m_barrelCoverMeshOff, cm) && IsComponentValid(refl, cm)) {
                    ue3::FRotator r{};
                    if (m_compRotOff >= 0 && refl.ReadAt(cm, m_compRotOff, r)) {
                        curP = r.Pitch; curY = r.Yaw; curR = r.Roll; curFl |= 8;
                    }
                    if (m_compTransOff >= 0) refl.ReadAt(cm, m_compTransOff, curTr);
                }
            }

            bool changed = (curFl != hp.flags) ||
                           (RotDeltaMax({ curP, curY, curR }, { hp.rotA, hp.rotB, hp.rotC }) > 120) ||
                           (curTr.DistSq(hp.trans) > 1.0f);
            const bool send = m_ledger.ShouldSend(hash, changed, IsHeroNear(refl, hp.actor), m_worldTime);
            if (changed) {
                hp.flags = curFl; hp.rotA = curP; hp.rotB = curY; hp.rotC = curR; hp.trans = curTr;
                if (send) SendLocalChange(net, net::PacketType::HidePropEvent, MakeHidePropEvent(hash, hp));
            }
        }
    }
}

void WorldSync::ApplyRemoteHidePropEvent(ue3::Reflection& refl, ue3::ProcessEventFn /*origPE*/, const net::PacketHidePropEvent& ev) {
    auto it = m_hideProps.find(ev.actorHash);
    if (it == m_hideProps.end()) {
        TryOnDemandRescan(refl);
        it = m_hideProps.find(ev.actorHash);
        if (it == m_hideProps.end()) return;
    }

    auto& hp = it->second;
    if (!IsActorValidAlive(refl, hp.actor, hp.propType == 0 ? m_clsOLWardrobe : m_clsOLHidingBarrel, 0x280)) return;
    if (hp.propType == 1 && ReadBool(refl, hp.actor, m_propBarrelInteract)) {
        m_ledger.Outrank(ev.actorHash, ev.stamp.rev); // w tej beczce siedzi lokalny gracz
        return;
    }
    if (!AdmitRemoteState(net::PacketType::HidePropEvent, ev.actorHash, ev.stamp,
                          sync_policy::MergeHideProp(MakeHidePropEvent(ev.actorHash, hp), ev),
                          (ev.flags & net::HPF_Interacting) != 0)) return;

    if (hp.propType == 0) {
        if (m_wardLeftAngleOff >= 0)  refl.WriteAt(hp.actor, m_wardLeftAngleOff, ev.valA);
        if (m_wardRightAngleOff >= 0) refl.WriteAt(hp.actor, m_wardRightAngleOff, ev.valB);
        if (m_propWardLeftEn)         refl.WriteBoolProperty(hp.actor, m_propWardLeftEn, (ev.flags & 1) != 0);
        if (m_propWardRightEn)        refl.WriteBoolProperty(hp.actor, m_propWardRightEn, (ev.flags & 2) != 0);
        if ((ev.flags & 8) && m_wardLeftMeshOff >= 0 && m_compRotOff >= 0) {
            ue3::UObject* lm = nullptr; ue3::FRotator r{};
            if (refl.ReadAt(hp.actor, m_wardLeftMeshOff, lm) && IsComponentValid(refl, lm) && refl.ReadAt(lm, m_compRotOff, r)) {
                r.Yaw = ev.rotA;
                TweenComponent(refl, lm, &r, nullptr);
            }
        }
        if ((ev.flags & 16) && m_wardRightMeshOff >= 0 && m_compRotOff >= 0) {
            ue3::UObject* rm = nullptr; ue3::FRotator r{};
            if (refl.ReadAt(hp.actor, m_wardRightMeshOff, rm) && IsComponentValid(refl, rm) && refl.ReadAt(rm, m_compRotOff, r)) {
                r.Yaw = ev.rotB;
                TweenComponent(refl, rm, &r, nullptr);
            }
        }
    } else {
        if (m_propBarrelHasCover) refl.WriteBoolProperty(hp.actor, m_propBarrelHasCover, (ev.flags & 1) != 0);
        if (m_propBarrelEnabled)  refl.WriteBoolProperty(hp.actor, m_propBarrelEnabled, (ev.flags & 2) != 0);
        if ((ev.flags & 8) && m_barrelCoverMeshOff >= 0) {
            ue3::UObject* cm = nullptr;
            if (refl.ReadAt(hp.actor, m_barrelCoverMeshOff, cm) && IsComponentValid(refl, cm)) {
                const ue3::FRotator coverRot{ ev.rotA, ev.rotB, ev.rotC };
                const ue3::FVector  coverTr{ ev.transX, ev.transY, ev.transZ };
                TweenComponent(refl, cm, &coverRot, &coverTr);
            }
        }
    }

    hp.flags         = static_cast<uint8_t>(ev.flags & ~net::HPF_Interacting);
    hp.valA          = ev.valA;
    hp.valB          = ev.valB;
    hp.rotA          = ev.rotA;
    hp.rotB          = ev.rotB;
    hp.rotC          = ev.rotC;
    hp.trans         = { ev.transX, ev.transY, ev.transZ };
    hp.suppressUntil = m_worldTime + 0.5f;
}

// ============================================================================
// 4. OBIEKTY DO PRZEPYCHANIA (OLPushableObject - wozki, wrota, skrzynie)
// ============================================================================
void WorldSync::PollPushables(ue3::Reflection& refl, net::UdpTransport& net) {
    if (m_actorLocOff < 0) return;
    for (auto& [hash, tp] : m_pushables) {
        if (!IsActorValidAlive(refl, tp.actor, m_clsOLPushable, 0x380)) continue;
        if (m_worldTime < tp.suppressUntil) continue;

        ue3::FVector curPos{}, curDisp{};
        ue3::FRotator curRot{};
        refl.ReadAt(tp.actor, m_actorLocOff, curPos);
        if (m_actorRotOff >= 0)    refl.ReadAt(tp.actor, m_actorRotOff, curRot);
        if (m_pushCurDispOff >= 0) refl.ReadAt(tp.actor, m_pushCurDispOff, curDisp);
        uint16_t curYaw = ue3::PackAngleURU(curRot.Yaw);

        uint8_t curFl = 0;
        if (ReadBool(refl, tp.actor, m_propPushEnabled))    curFl |= 1;
        if (ReadBool(refl, tp.actor, m_propPushPhysActive)) curFl |= 2;

        bool moved = (curPos.DistSq(tp.pos) > 4.0f) ||
                     (curDisp.DistSq(tp.disp) > 4.0f) ||
                     (AngleDiffAbsURU(curYaw, tp.yawURU) > 150) ||
                     (curFl != tp.flags);

        const bool send = m_ledger.ShouldSend(hash, moved, IsHeroNear(refl, tp.actor), m_worldTime);
        if (moved) {
            tp.pos = curPos; tp.disp = curDisp; tp.yawURU = curYaw; tp.flags = curFl;
            if (send) SendLocalChange(net, net::PacketType::PushableEvent, MakePushableEvent(hash, tp));
        }
    }
}

void WorldSync::ApplyRemotePushableEvent(ue3::Reflection& refl, ue3::ProcessEventFn /*origPE*/, const net::PacketPushableEvent& ev) {
    auto it = m_pushables.find(ev.actorHash);
    if (it == m_pushables.end()) {
        TryOnDemandRescan(refl);
        it = m_pushables.find(ev.actorHash);
        if (it == m_pushables.end()) return;
    }

    auto& tp = it->second;
    if (!IsActorValidAlive(refl, tp.actor, m_clsOLPushable, 0x380)) return;
    if (!AdmitRemoteState(net::PacketType::PushableEvent, ev.actorHash, ev.stamp,
                          sync_policy::MergePushable(MakePushableEvent(ev.actorHash, tp), ev), false)) return;

    ue3::FVector  newPos{ ev.posX, ev.posY, ev.posZ };
    ue3::FVector  newDisp{ ev.dispX, ev.dispY, ev.dispZ };
    ue3::FRotator newRot{ 0, static_cast<int32_t>(ev.yawURU), 0 };

    if (m_propPushEnabled)    refl.WriteBoolProperty(tp.actor, m_propPushEnabled, (ev.flags & 1) != 0);
    if (m_propPushPhysActive) refl.WriteBoolProperty(tp.actor, m_propPushPhysActive, (ev.flags & 2) != 0);
    if (m_pushCurDispOff >= 0)  refl.WriteAt(tp.actor, m_pushCurDispOff, newDisp);
    if (m_pushLastDispOff >= 0) refl.WriteAt(tp.actor, m_pushLastDispOff, newDisp);
    if (m_pushLastPosOff >= 0)  refl.WriteAt(tp.actor, m_pushLastPosOff, newPos);

    TweenActor(refl, tp.actor, newPos, newRot, 0.09f);

    tp.pos = newPos; tp.disp = newDisp; tp.yawURU = ev.yawURU; tp.flags = ev.flags;
    tp.suppressUntil = m_worldTime + 0.5f;
}

// ============================================================================
// 5. BARYKADY (OLBashable), BLOKADY (OLBlocking), DZWIGNIE (OLCSA+AnimatedProp), KLUCZE, GAMESTATE
// ============================================================================
void WorldSync::PollWorldObjects(ue3::Reflection& refl, net::UdpTransport& net) {
    for (auto& [hash, so] : m_worldObjects) {
        if (!IsActorValidAlive(refl, so.actor, nullptr, 0x250)) continue;
        if (m_worldTime < so.suppressUntil) continue;

        int32_t curInt = so.intState;
        uint8_t curExt = so.extraFlags;
        ue3::FVector  curPropPos = so.propPos;
        ue3::FRotator curPropRot = so.propRot;
        bool propMoved = false;

        switch (so.kind) {
            case net::WorldObjectKind::Bashable:
                curInt = ReadBool(refl, so.actor, m_propBashBroken) ? 2 : (ReadBool(refl, so.actor, m_propBashBreaking) ? 1 : 0);
                curExt = (ReadBool(refl, so.actor, m_propBashEnabled) ? 1 : 0) |
                         (ReadBool(refl, so.actor, m_propBashBrokenFwd) ? 2 : 0);
                break;
            case net::WorldObjectKind::Blocking:
                curInt = ReadBool(refl, so.actor, m_propBlockEnabled) ? 1 : 0;
                break;
            case net::WorldObjectKind::CSA:
                if (m_csaTrigCountOff >= 0) refl.ReadAt(so.actor, m_csaTrigCountOff, curInt);
                curExt = ReadBool(refl, so.actor, m_propMarkerEnabled) ? 1 : 0;
                if (m_csaAnimPropOff >= 0) {
                    ue3::UObject* ap = nullptr;
                    if (refl.ReadAt(so.actor, m_csaAnimPropOff, ap) && IsActorValidAlive(refl, ap, nullptr, 0x100)) {
                        if (m_actorLocOff >= 0) refl.ReadAt(ap, m_actorLocOff, curPropPos);
                        if (m_actorRotOff >= 0) refl.ReadAt(ap, m_actorRotOff, curPropRot);
                        so.hasProp = true;
                        if (curPropPos.DistSq(so.propPos) > 2.0f || RotDeltaMax(curPropRot, so.propRot) > 150) {
                            propMoved = true;
                        }
                    }
                }
                break;
            case net::WorldObjectKind::StoryPickup:
                curInt = ReadBool(refl, so.actor, m_propPickupUsed) ? 1 : 0;
                curExt = ReadBool(refl, so.actor, m_propPickupDisabled) ? 1 : 0;
                break;
            default:
                continue;
        }

        const bool changed = curInt != so.intState || curExt != so.extraFlags || propMoved;
        const bool send    = m_ledger.ShouldSend(hash, changed, IsHeroNear(refl, so.actor, 400.0f), m_worldTime);
        if (changed) {
            so.intState   = curInt;
            so.extraFlags = curExt;
            so.propPos    = curPropPos;
            so.propRot    = curPropRot;
            if (!send) continue;

            SendLocalChange(net, net::PacketType::WorldObjectEvent, MakeWorldObjectEvent(hash, so));
            O2_LOG_INFO("WorldSync: [TX OBJ] kind=%u %s int=%d ext=%u",
                        static_cast<unsigned>(so.kind), refl.GetObjectName(so.actor).c_str(), curInt, curExt);
        }
    }
}

void WorldSync::PollGameStates(ue3::Reflection& refl, net::UdpTransport& net) {
    if (m_postLoadGrace > 0.0f) return;
    if (m_gsListArrayOff < 0 || m_gameStateLists.empty()) return;

    constexpr size_t kEntryStride = 0x14;
    for (auto* gsl : m_gameStateLists) {
        if (!IsActorValidAlive(refl, gsl, m_clsOLGameStateList, 0x250)) continue;
        ue3::TArray<uint8_t> arr{};
        if (!refl.ReadAt(gsl, m_gsListArrayOff, arr) || !arr.Data || arr.Count <= 0 || arr.Count > 4096) continue;
        if (!refl.IsReadablePtr(arr.Data, static_cast<size_t>(arr.Count) * kEntryStride)) continue;

        for (int32_t i = 0; i < arr.Count; ++i) {
            const uint8_t* ent = arr.Data + static_cast<size_t>(i) * kEntryStride;
            ue3::FName fn{};
            uint32_t flags = 0;
            std::memcpy(&fn, ent, sizeof(ue3::FName));
            std::memcpy(&flags, ent + 0x10, 4);
            bool activated = (flags & 0x2U) != 0;

            std::string name = refl.GetNameByIndex(fn.Index);
            if (name.empty() || name == "None") continue;
            uint64_t h = Fnv1a64(name);

            auto supIt = m_gameStateSuppress.find(h);
            if (supIt != m_gameStateSuppress.end() && m_worldTime < supIt->second) {
                m_knownGameStates[h] = activated;
                continue;
            }

            auto it = m_knownGameStates.find(h);
            if (it == m_knownGameStates.end()) {
                m_knownGameStates[h] = activated;
            } else if (!it->second && activated) {
                it->second = true;
                net::PacketWorldObjectEvent ev{};
                ev.actorHash = h;
                ev.kind      = net::WorldObjectKind::GameState;
                ev.intState  = 1;
                std::strncpy(ev.stateName, name.c_str(), sizeof(ev.stateName) - 1);
                net.QueueReliable(net::PacketType::WorldObjectEvent, &ev, sizeof(ev));
                O2_LOG_INFO("WorldSync: [TX GAMESTATE] '%s'", name.c_str());
            }
        }
    }
}

void WorldSync::ApplyRemoteWorldObjectEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE, const net::PacketWorldObjectEvent& ev) {
    if (ev.kind == net::WorldObjectKind::GameState) {
        if (m_postLoadGrace > 0.0f) return;
        if (m_gsListArrayOff < 0 || ev.stateName[0] == '\0') return;
        if (m_gameStateLists.empty()) TryOnDemandRescan(refl);

        std::string targetName(ev.stateName);
        constexpr size_t kEntryStride = 0x14;
        for (auto* gsl : m_gameStateLists) {
            if (!IsActorValidAlive(refl, gsl, m_clsOLGameStateList, 0x250)) continue;
            ue3::TArray<uint8_t> arr{};
            if (!refl.ReadAt(gsl, m_gsListArrayOff, arr) || !arr.Data || arr.Count <= 0 || arr.Count > 4096) continue;
            if (!refl.IsReadablePtr(arr.Data, static_cast<size_t>(arr.Count) * kEntryStride)) continue;

            for (int32_t i = 0; i < arr.Count; ++i) {
                uint8_t* ent = arr.Data + static_cast<size_t>(i) * kEntryStride;
                ue3::FName fn{};
                std::memcpy(&fn, ent, sizeof(ue3::FName));
                if (refl.GetNameByIndex(fn.Index) == targetName) {
                    uint32_t flags = 0;
                    std::memcpy(&flags, ent + 0x10, 4);
                    if (ev.intState != 0) flags |= 0x2U;
                    else                  flags &= ~0x2U;
                    std::memcpy(ent + 0x10, &flags, 4);

                    uint64_t h = Fnv1a64(targetName);
                    m_knownGameStates[h]   = (ev.intState != 0);
                    m_gameStateSuppress[h] = m_worldTime + 1.5f;
                    O2_LOG_INFO("WorldSync: [RX GAMESTATE] '%s' = %d", targetName.c_str(), ev.intState);
                }
            }
        }
        return;
    }

    auto it = m_worldObjects.find(ev.actorHash);
    if (it == m_worldObjects.end()) {
        TryOnDemandRescan(refl);
        it = m_worldObjects.find(ev.actorHash);
        if (it == m_worldObjects.end()) return;
    }

    auto& so = it->second;
    if (!IsActorValidAlive(refl, so.actor, nullptr, 0x250) || so.kind != ev.kind) return;
    if (sync_policy::InSnapshot(ev.kind) &&
        !AdmitRemoteState(net::PacketType::WorldObjectEvent, ev.actorHash, ev.stamp,
                          sync_policy::MergeWorldObject(MakeWorldObjectEvent(ev.actorHash, so), ev), false)) return;

    switch (ev.kind) {
        case net::WorldObjectKind::Bashable: {
            bool broken    = (ev.intState >= 2);
            bool breaking  = (ev.intState == 1);
            bool enabled   = (ev.extraFlags & 1) != 0;
            bool brokenFwd = (ev.extraFlags & 2) != 0;
            if (m_propBashEnabled)   refl.WriteBoolProperty(so.actor, m_propBashEnabled, enabled);
            if (m_propBashBreaking)  refl.WriteBoolProperty(so.actor, m_propBashBreaking, breaking);
            if (m_propBashBroken)    refl.WriteBoolProperty(so.actor, m_propBashBroken, broken);
            if (m_propBashBrokenFwd) refl.WriteBoolProperty(so.actor, m_propBashBrokenFwd, brokenFwd);
            if (broken) {
                InvokeSetHidden(origPE, so.actor, true);
                InvokeDisableCollision(origPE, so.actor);
                if (m_bashMeshOff >= 0) {
                    ue3::UObject* mesh = nullptr;
                    if (refl.ReadAt(so.actor, m_bashMeshOff, mesh) && IsComponentValid(refl, mesh)) {
                        InvokeCompSetHidden(origPE, mesh, true);
                        InvokeCompSetActorCollision(origPE, mesh, false, false);
                    }
                }
            }
            break;
        }
        case net::WorldObjectKind::Blocking: {
            bool enabled = (ev.intState != 0);
            if (!enabled && m_fnBlockDisable && origPE) {
                uint8_t p[32]{};
                origPE(so.actor, m_fnBlockDisable, p, nullptr);
            } else if (enabled && m_fnBlockEnable && origPE) {
                uint8_t p[32]{};
                origPE(so.actor, m_fnBlockEnable, p, nullptr);
            } else {
                if (m_propBlockEnabled) refl.WriteBoolProperty(so.actor, m_propBlockEnabled, enabled);
                InvokeSetHidden(origPE, so.actor, !enabled);
                if (!enabled) InvokeDisableCollision(origPE, so.actor);
                if (m_blockMeshOff >= 0) {
                    ue3::UObject* mesh = nullptr;
                    if (refl.ReadAt(so.actor, m_blockMeshOff, mesh) && IsComponentValid(refl, mesh)) {
                        InvokeCompSetHidden(origPE, mesh, !enabled);
                        InvokeCompSetActorCollision(origPE, mesh, enabled, enabled);
                    }
                }
            }
            break;
        }
        case net::WorldObjectKind::CSA: {
            if (m_csaTrigCountOff >= 0) refl.WriteAt(so.actor, m_csaTrigCountOff, ev.intState);
            bool enabled = (ev.extraFlags & 1) != 0;
            if (m_fnCsaSetEnabled && origPE && m_csaEnParamOff >= 0 && m_csaEnParmsSize <= 32) {
                uint8_t p[32]{};
                uint32_t v = enabled ? 1U : 0U;
                std::memcpy(p + m_csaEnParamOff, &v, 4);
                origPE(so.actor, m_fnCsaSetEnabled, p, nullptr);
            } else if (m_propMarkerEnabled) {
                refl.WriteBoolProperty(so.actor, m_propMarkerEnabled, enabled);
            }
            if (ev.hasPropTransform && m_csaAnimPropOff >= 0) {
                ue3::UObject* ap = nullptr;
                if (refl.ReadAt(so.actor, m_csaAnimPropOff, ap) && IsActorValidAlive(refl, ap, nullptr, 0x100)) {
                    // Dzwignie i bramy sa odczytywane co 0,25 s, wiec ruch rozkladamy na caly odstep
                    TweenActor(refl, ap, { ev.propPosX, ev.propPosY, ev.propPosZ }, { ev.propPitch, ev.propYaw, ev.propRoll }, 0.27f);
                }
            }
            break;
        }
        case net::WorldObjectKind::StoryPickup: {
            bool used     = (ev.intState != 0);
            bool disabled = (ev.extraFlags & 1) != 0;
            if (m_propPickupUsed)     refl.WriteBoolProperty(so.actor, m_propPickupUsed, used);
            if (m_propPickupDisabled) refl.WriteBoolProperty(so.actor, m_propPickupDisabled, disabled);
            if (used || disabled) {
                InvokeSetHidden(origPE, so.actor, true);
                InvokeDisableCollision(origPE, so.actor);
                if (m_pickupMeshOff >= 0) {
                    ue3::UObject* pm = nullptr;
                    if (refl.ReadAt(so.actor, m_pickupMeshOff, pm) && IsComponentValid(refl, pm)) {
                        InvokeCompSetHidden(origPE, pm, true);
                        InvokeCompSetActorCollision(origPE, pm, false, false);
                    }
                }
            }
            break;
        }
        default: break;
    }

    O2_LOG_INFO("WorldSync: [RX OBJ] kind=%u %s int=%d ext=%u",
                static_cast<unsigned>(ev.kind), refl.GetObjectName(so.actor).c_str(), ev.intState, ev.extraFlags);

    so.intState      = ev.intState;
    so.extraFlags    = ev.extraFlags;
    if (ev.hasPropTransform) {
        so.propPos   = { ev.propPosX, ev.propPosY, ev.propPosZ };
        so.propRot   = { ev.propPitch, ev.propYaw, ev.propRoll };
    }
    so.suppressUntil = m_worldTime + 0.8f;
}

// ============================================================================
// 6. WROGOWIE AI (WSPOLNY PRZECIWNIK: HOST-AUTHORITATIVE 20 Hz -> KLIENT 60 FPS)
//    - Deterministyczne mapowanie 1:1 po OLBot::SpawnerAct (OLSeqAct_AISpawn) + klasie/meshu
//    - Auto-spawn brakujacego wroga u Klienta z tego samego OLSeqAct_AISpawn
//    - Powiadamianie Hosta gdy Klient wejdzie w trigger spawnera przed Hostem
//    - Pelne wyciszenie lokalnego OLBot u Klienta (bBrainDead + ToggleAIIgnorePlayer + ClearAllActivities)
//    - Wyciszenie i ukrycie nadmiarowych niesparowanych wrogow Klienta (zero "osobnych" wrogow!)
//    - Synchronizacja FullBodyAnimSlot (ataki, wywazanie drzwi, szukanie) + swiadomosc obu graczy u Hosta!
// ============================================================================
bool WorldSync::IsScriptedActivity(int activity) const {
    return activity >= 0 && (activity == m_aiaScripted || activity == m_aiaMatinee ||
                             activity == m_aiaPaired || activity == m_aiaAmbush);
}

bool WorldSync::IsScriptedPawn(ue3::Reflection& refl, ue3::UObject* enemy) const {
    ue3::UObject* bot = nullptr;
    uint8_t activity = 0;
    return m_enemyBotOff >= 0 && m_botActivityOff >= 0 && refl.ReadAt(enemy, m_enemyBotOff, bot) &&
           IsActorValidAlive(refl, bot, m_clsOLBot, 0xA00) &&
           refl.ReadAt(bot, m_botActivityOff, activity) && IsScriptedActivity(activity);
}

bool WorldSync::HasClearPath(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor,
                             ue3::FVector start, ue3::FVector end) const {
    // Pawn locations are capsule centers. A small swept box prevents a ray
    // through a narrow opening from counting as a clear route.
    return CanTrace(refl, origPE) && IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800) &&
           TraceClear(origPE, actor, start, end, {9.f,9.f,16.f});
}

bool WorldSync::CanTrace(ue3::Reflection& refl, ue3::ProcessEventFn origPE) const {
    // A missing function/return mask must never turn into a successful visibility test.
    if (!origPE || !m_fnFastTrace || !m_traceMask || m_traceSize <= 0 || m_traceSize > 96 ||
        !IsComponentValid(refl, m_fnFastTrace)) return false;
    auto fits = [&](int off, size_t size) { return off >= 0 && off <= m_traceSize - static_cast<int>(size); };
    return fits(m_traceStart, sizeof(ue3::FVector)) && fits(m_traceEnd, sizeof(ue3::FVector)) &&
           fits(m_traceExtent, sizeof(ue3::FVector)) && fits(m_traceResult, sizeof(uint32_t));
}

bool WorldSync::TraceLook(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                          const ue3::FVector& start, const ue3::FVector& dir, float maxDist, ue3::FVector& out) const {
    if (!CanTrace(refl, origPE) || !IsActorValidAlive(refl, hero, nullptr, 0x200)) return false;
    auto at = [&](float d) { return ue3::FVector{ start.X + dir.X * d, start.Y + dir.Y * d, start.Z + dir.Z * d }; };
    float dist = maxDist;
    if (!TraceClear(origPE, hero, start, at(maxDist), {})) {
        // FastTrace only answers yes or no. Every segment past the wall is blocked, so bisect the distance.
        float clear = 0.0f, blocked = maxDist;
        for (int i = 0; i < 10; ++i) {
            const float mid = (clear + blocked) * 0.5f;
            (TraceClear(origPE, hero, start, at(mid), {}) ? clear : blocked) = mid;
        }
        dist = clear;
    }
    out = at(dist);
    return true;
}

bool WorldSync::TraceClear(ue3::ProcessEventFn origPE, ue3::UObject* actor,
                           ue3::FVector start, ue3::FVector end, ue3::FVector extent) const {
    if (!std::isfinite(start.DistSq(end))) return false;
    alignas(16) uint8_t args[96]{};
    std::memcpy(args + m_traceStart, &start, sizeof(start));
    std::memcpy(args + m_traceEnd, &end, sizeof(end));
    std::memcpy(args + m_traceExtent, &extent, sizeof(extent));
    ue3::CallNative(origPE, actor, m_fnFastTrace, args, ue3::NativeFn::FastTrace);
    uint32_t result{};
    std::memcpy(&result, args + m_traceResult, sizeof(result));
    return (result & m_traceMask) != 0;
}

void WorldSync::ReleaseClientBot(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* enemy, TrackedEnemy& te) {
    if ((!te.silencedBot && !te.suppressedByCoop) ||
        !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
    ue3::UObject *bot = nullptr, *pawn = nullptr;
    if (te.silencedBot && m_propBotBrainDead && m_enemyBotOff >= 0 && m_botEnemyPawnOff >= 0 &&
        refl.ReadAt(enemy, m_enemyBotOff, bot) && bot == te.silencedBot &&
        IsActorValidAlive(refl, bot, m_clsOLBot, 0xA00) &&
        refl.ReadAt(bot, m_botEnemyPawnOff, pawn) && pawn == enemy) {
        refl.WriteBoolProperty(bot, m_propBotBrainDead, false);
    }
    te.silencedBot = nullptr;
    if (!te.suppressedByCoop) return;
    te.suppressedByCoop = false;
    if (!origPE) {
        if (m_propActorHidden) refl.WriteBoolProperty(enemy, m_propActorHidden, te.originalHidden);
        if (m_propActorCollideActors) refl.WriteBoolProperty(enemy, m_propActorCollideActors, te.originalCollide);
        if (m_propActorBlockActors) refl.WriteBoolProperty(enemy, m_propActorBlockActors, te.originalBlock);
        return;
    }
    const auto epoch = m_mapEpoch;
    InvokeSetHidden(origPE, enemy, te.originalHidden);
    if (epoch == m_mapEpoch && IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800))
        InvokeSetCollision(refl, origPE, enemy, te.originalCollide, te.originalBlock);
}

void WorldSync::SilenceClientBot(ue3::Reflection& refl, ue3::UObject* enemy, TrackedEnemy& te) {
    // Do not tear down the native controller's navigation/latent actions while
    // it may still be executing a scripted sequence.
    if (!m_propBotBrainDead || m_enemyBotOff < 0 || m_botEnemyPawnOff < 0) return;
    ue3::UObject *bot = nullptr, *pawn = nullptr;
    if (!refl.ReadAt(enemy, m_enemyBotOff, bot) || !IsActorValidAlive(refl, bot, m_clsOLBot, 0xA00) ||
        !refl.ReadAt(bot, m_botEnemyPawnOff, pawn) || pawn != enemy) return;
    bool paused = false;
    if (refl.ReadBoolProperty(bot, m_propBotBrainDead, paused) && !paused &&
        refl.WriteBoolProperty(bot, m_propBotBrainDead, true)) te.silencedBot = bot;
    if (m_actorAccelOff >= 0) refl.WriteAt(enemy, m_actorAccelOff, ue3::FVector{});
}

bool WorldSync::TryActivateAISpawner(ue3::Reflection& refl, ue3::ProcessEventFn origPE, uint64_t spawnerHash) {
    if (spawnerHash == 0 || !origPE || !m_fnSeqForceActInput || m_seqForceIdxOff < 0 || m_seqForceIdxOff > m_seqForceParmsSize - 4 || m_seqForceParmsSize > 32) {
        return false;
    }

    auto cdIt = m_lastSpawnerActivateAt.find(spawnerHash);
    if (cdIt != m_lastSpawnerActivateAt.end() && (m_worldTime - cdIt->second) < 4.0f) {
        return false;
    }

    auto it = m_aiSpawners.find(spawnerHash);
    if (it == m_aiSpawners.end() || !IsComponentValid(refl, it->second)) {
        TryOnDemandRescan(refl);
        it = m_aiSpawners.find(spawnerHash);
        if (it == m_aiSpawners.end() || !IsComponentValid(refl, it->second)) {
            return false;
        }
    }

    ue3::UObject* spawner = it->second;
    if (!refl.IsReadablePtr(spawner, 0x1E0)) return false;

    // Respect Kismet spawn limits and collision checks.
    if (!ReadBool(refl, spawner, m_propAfEnabled, true)) return false;
    if (m_afSpawnCountOff >= 0 && m_afSpawnedCountOff >= 0) {
        int32_t limit{}, count{};
        if (refl.ReadAt(spawner, m_afSpawnCountOff, limit) &&
            refl.ReadAt(spawner, m_afSpawnedCountOff, count) && limit > 0 && count >= limit) return false;
    }

    m_lastSpawnerActivateAt[spawnerHash] = m_worldTime;

    uint8_t parms[32]{};
    int32_t inputIdx = 0; // Input 0 = "Spawn Actor" w SeqAct_ActorFactory / OLSeqAct_AISpawn
    std::memcpy(parms + m_seqForceIdxOff, &inputIdx, 4);
    const auto epoch = m_mapEpoch;
    origPE(spawner, m_fnSeqForceActInput, parms, nullptr);
    if (epoch != m_mapEpoch || !IsComponentValid(refl, spawner)) return false;

    O2_LOG_INFO("WorldSync: [AI SPAWN] aktywowano spawner %s (hash=0x%llX)",
                refl.GetObjectName(spawner).c_str(), static_cast<unsigned long long>(spawnerHash));
    m_enemyScanTimer = 0.04f;
    return true;
}

void WorldSync::PollEnemiesHost(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                net::UdpTransport& net, ue3::UObject* localHero,
                                const net::PacketPlayerState* remotePlayerState) {
    if (m_actorLocOff < 0) return;
    const auto epoch = m_mapEpoch;

    ue3::FVector heroPos{};
    bool hasHeroPos = (localHero && refl.ReadAt(localHero, m_actorLocOff, heroPos));

    // A delayed player packet must not keep an old target alive.
    net::PacketPlayerState freshClient{};
    remotePlayerState = net.TryGetRemotePlayerState(freshClient, 350) ? &freshClient : nullptr;
    bool hasClientTarget = false;
    ue3::FVector clientPos{};
    float clientSpeed2D = 0.0f;
    uint16_t clientMoveFlags = 0;
    if (remotePlayerState) {
        clientPos = { remotePlayerState->posX, remotePlayerState->posY, remotePlayerState->posZ };
        clientMoveFlags = remotePlayerState->moveFlags;
        clientSpeed2D = std::hypot(remotePlayerState->velX, remotePlayerState->velY);
        bool inMainMenu = (std::fabs(clientPos.Z - 1985.0f) < 5.0f) ||
                          (std::fabs(clientPos.X) < 1.0f && std::fabs(clientPos.Y) < 1.0f);
        bool clientDeadOrHiding = (clientMoveFlags & (net::MF_Dead | net::MF_Hiding)) != 0;
        hasClientTarget = (!inMainMenu && !clientDeadOrHiding);
    }

    struct EnemyCand {
        ue3::UObject* actor;
        TrackedEnemy* te;
        ue3::FVector  loc;
        float         distSq;
        bool          hidden;
    };
    std::vector<EnemyCand> cands;
    cands.reserve(m_enemies.size());

    for (auto it = m_enemies.begin(); it != m_enemies.end(); ) {
        ue3::UObject* actor = it->first;
        TrackedEnemy& te    = it->second;
        if (!IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800)) {
            it = m_enemies.erase(it);
            continue;
        }
        ++it;

        if (te.hostId == 0) {
            te.hostId = m_nextHostEnemyId++;
            if (te.hostId == 0) te.hostId = m_nextHostEnemyId++;
        }
        if (te.spawnerHash == 0) te.spawnerHash = ComputeEnemySpawnerHash(refl, actor);
        if (te.meshHash == 0)    te.meshHash    = ComputeEnemyMeshHash(refl, actor);

        ue3::FVector loc{};
        if (!refl.ReadAt(actor, m_actorLocOff, loc)) continue;
        bool hidden = ReadBool(refl, actor, m_propActorHidden, false);

        float dSq = hasHeroPos ? loc.DistSq(heroPos) : 0.0f;
        if (hasClientTarget) {
            float dcSq = loc.DistSq(clientPos);
            if (!hasHeroPos || dcSq < dSq) dSq = dcSq;
        }
        if (hidden) dSq += 1e12f;
        cands.push_back({ actor, &te, loc, dSq, hidden });
    }

    if (cands.empty()) {
        // Wysylamy pusty snapshot (count=0) co 0.25s, zeby Klient natychmiast wiedzial, ze Host nie ma wrogow!
        if ((m_worldTime - m_aiEmptyHeartbeat) >= 0.25f) {
            m_aiEmptyHeartbeat = m_worldTime;
            net::PacketAISnapshot emptySnap{};
            emptySnap.count       = 0;
            emptySnap.timestampMs = SteadyMs();
            net.QueueAISnapshot(emptySnap);
        }
        return;
    }

    if (cands.size() > 16) {
        std::partial_sort(cands.begin(), cands.begin() + 16, cands.end(),
                          [](const EnemyCand& a, const EnemyCand& b) { return a.distSq < b.distSq; });
        for (size_t i = 16; i < cands.size(); ++i) {
            cands[i].te->brain.DropTarget();
        }
        cands.resize(16);
    }

    net::PacketAISnapshot snap{};
    snap.count       = 0;
    snap.timestampMs = SteadyMs();
    const float pollDt = std::clamp(m_worldTime - m_lastEnemyPollAt, 0.0f, 0.2f);
    m_lastEnemyPollAt = m_worldTime;

    bool doDiagLog = (m_worldTime >= m_aiDiagLogTimer);
    if (doDiagLog) m_aiDiagLogTimer = m_worldTime + 6.0f;

    for (size_t ci = 0; ci < cands.size(); ++ci) {
        const auto& c = cands[ci];
        TrackedEnemy& te = *c.te;

        ue3::FRotator rot{};
        ue3::FVector  vel{}, realVel{};
        if (m_actorRotOff >= 0)      refl.ReadAt(c.actor, m_actorRotOff, rot);
        if (m_actorVelOff >= 0)      refl.ReadAt(c.actor, m_actorVelOff, vel);
        if (m_olPawnRealVelOff >= 0) refl.ReadAt(c.actor, m_olPawnRealVelOff, realVel);
        if (realVel.X * realVel.X + realVel.Y * realVel.Y > vel.X * vel.X + vel.Y * vel.Y) {
            vel = realVel;
        }

        uint8_t pawnLoco = 0, enemyLoco = 0, animStyle = 0, phys = 0, specialMove = 0, botActivity = 0;
        if (m_olPawnLocoModeOff >= 0)    refl.ReadAt(c.actor, m_olPawnLocoModeOff, pawnLoco);
        if (m_enemyLocoModeOff >= 0)     refl.ReadAt(c.actor, m_enemyLocoModeOff, enemyLoco);
        if (m_enemyAnimStyleOff >= 0)    refl.ReadAt(c.actor, m_enemyAnimStyleOff, animStyle);
        if (m_actorPhysicsOff >= 0)      refl.ReadAt(c.actor, m_actorPhysicsOff, phys);
        if (m_olPawnSpecialMoveOff >= 0) refl.ReadAt(c.actor, m_olPawnSpecialMoveOff, specialMove);

        ue3::UObject* bot = nullptr;
        if (m_enemyBotOff >= 0 && refl.ReadAt(c.actor, m_enemyBotOff, bot) &&
            IsActorValidAlive(refl, bot, m_clsOLBot, 0xA00)) {
            ue3::UObject* pawn = nullptr;
            if (m_botEnemyPawnOff < 0 || !refl.ReadAt(bot, m_botEnemyPawnOff, pawn) || pawn != c.actor ||
                m_botActivityOff < 0 || !refl.ReadAt(bot, m_botActivityOff, botActivity)) bot = nullptr;
        } else {
            bot = nullptr;
        }

        int32_t hp = 100;
        if (m_pawnHealthOff >= 0) refl.ReadAt(c.actor, m_pawnHealthOff, hp);

        uint8_t flags = net::AIF_Active;
        if (c.hidden)             flags |= net::AIF_Hidden;
        if (hp <= 0)              flags |= net::AIF_Dead;
        if (te.spawnerHash != 0)  flags |= net::AIF_HasSpawner;
        if (m_propEnemyAnticipate && ReadBool(refl, c.actor, m_propEnemyAnticipate, false)) {
            flags |= net::AIF_AnticipateAtk;
        }
        if (m_enemyWeaponOff >= 0) {
            uint32_t wBits = 0;
            if (refl.ReadAt(c.actor, m_enemyWeaponOff + 0x04, wBits) && (wBits & 0x2U)) {
                flags |= net::AIF_WeaponVisible;
            }
        }
        if (m_enemyFlashlightOff >= 0) {
            uint32_t fBits = 0;
            if (refl.ReadAt(c.actor, m_enemyFlashlightOff + 0x00, fBits) && (fBits & 0x1U)) {
                flags |= net::AIF_FlashlightOn;
            }
        }

        // Synchronizacja pelnych animacji z FullBodyAnimSlot (ataki, wywazanie drzwi, szukanie, przeskoki!)
        uint16_t animTag = 0;
        std::string fbName;
        ue3::FName  fbRaw{};
        float fbTime = 0.0f, fbRate = 1.0f;
        bool fbLoop = false;
        const bool hasAnim = !c.hidden && phys != 8 && !IsScriptedActivity(botActivity) &&
            ReadEnemyFullBodyAnim(refl, origPE, c.actor, fbName, fbRaw, fbTime, fbRate, fbLoop);
        if (epoch != m_mapEpoch) return;
        if (hasAnim) {
            animTag = static_cast<uint16_t>((Fnv1a32(fbName) & 0xFFFFU) | 1U);
            bool startedOrRestarted = !te.wasPlayingFullBody ||
                                      (fbName != te.lastFullBodyAnim) ||
                                      (fbTime + 0.15f < te.lastFullBodyTime);
            bool periodicRefresh = fbLoop && ((m_worldTime - te.lastFullBodySentAt) >= 2.5f);
            if (startedOrRestarted || periodicRefresh) {
                te.lastFullBodySentAt = m_worldTime;
                net::PacketAIEvent ev{};
                ev.kind        = net::AIEventKind::PlayFullBodyAnim;
                ev.hostId      = te.hostId;
                ev.spawnerHash = te.spawnerHash;
                ev.flags       = fbLoop ? 1 : 0;
                ev.paramA      = fbRate;
                ev.paramB      = fbTime;
                ev.timestampMs = snap.timestampMs;
                ev.animNumber  = fbRaw.Number;
                std::strncpy(ev.animName, refl.GetNameByIndex(fbRaw.Index).c_str(), sizeof(ev.animName) - 1);
                net.QueueReliable(net::PacketType::AIEvent, &ev, sizeof(ev));
            }
            te.wasPlayingFullBody = true;
            te.lastFullBodyAnim   = fbName;
            te.lastFullBodyTime   = fbTime;
            if (fbName.find("Attack") != std::string::npos || fbName.find("attack") != std::string::npos ||
                fbName.find("Punch") != std::string::npos || fbName.find("Bash") != std::string::npos) {
                flags |= net::AIF_Attacking;
            }
        } else if (te.wasPlayingFullBody) {
            te.wasPlayingFullBody = false;
            te.lastFullBodyAnim.clear();
            net::PacketAIEvent ev{};
            ev.kind        = net::AIEventKind::StopFullBodyAnim;
            ev.hostId      = te.hostId;
            ev.timestampMs = snap.timestampMs;
            net.QueueReliable(net::PacketType::AIEvent, &ev, sizeof(ev));
        }

        // ====================================================================
        // Only a native chase may be redirected toward the partner.
        // Patrols, idle actors, ambushes and Kismet remain under UE3 control.
        // Wyjatek: wrog, ktory sam zauwazyl Klienta. Idzie do niego wlasna nawigacja (badanie halasu),
        // a gdy juz stoi obok, moze go uderzyc.
        const bool calm = bot && hasClientTarget && !te.isFriendlyNpc && !c.hidden && hp > 0 && phys != 8 && !specialMove &&
                          botActivity >= 0 && (botActivity == m_aiaPatrol || botActivity == m_aiaIdle ||
                                               botActivity == m_aiaInvestigate) &&
                          !m_activeCutscenePull.active && !IsHeroInCinematicLoco(refl, localHero) &&
                          m_postLoadGrace <= 0.f && !ReadBool(refl, bot, m_propBotBrainDead);
        if (calm) {
            AIPlayerSensor seen{};
            seen.valid     = true;
            seen.pos       = clientPos;
            seen.speed2D   = clientSpeed2D;
            seen.moveFlags = clientMoveFlags;
            seen.camFlags  = remotePlayerState->camFlags;
            const float yaw    = static_cast<float>(rot.Yaw) * (3.14159265f / 32768.0f);
            const float threat = SmartAIDirector::ComputePlayerThreat(c.loc, yaw, seen, false);
            const bool  clear  = threat >= 0.30f && CanTrace(refl, origPE) &&
                TraceClear(origPE, c.actor, { c.loc.X, c.loc.Y, c.loc.Z + 55.0f },
                           { clientPos.X, clientPos.Y, clientPos.Z + 30.0f }, {});
            if (SmartAIDirector::ShouldAlert(te.brain, threat, clear, pollDt, m_worldTime)) {
                AlertBotToClient(refl, bot, clientPos);
                O2_LOG_INFO("WorldSync: [SMART AI] %s (id=%u) zauwazyl Klienta (threat=%.2f, act=%u)",
                            refl.GetObjectName(c.actor).c_str(), te.hostId, threat, botActivity);
            }
        }
        const bool alerted = calm && botActivity == m_aiaInvestigate && m_worldTime - te.brain.lastDisturbAt < 10.0f;
        const bool chase = bot && sync_policy::CanRedirect(botActivity, alerted ? m_aiaInvestigate : m_aiaChase, hasClientTarget,
                           c.loc.DistSq(clientPos), c.loc.Z - clientPos.Z) && !te.isFriendlyNpc && !c.hidden &&
                           hp > 0 && phys != 8 && !specialMove && !m_activeCutscenePull.active &&
                           !IsHeroInCinematicLoco(refl, localHero) && m_postLoadGrace <= 0.f &&
                           !ReadBool(refl, bot, m_propBotBrainDead) &&
                           !ReadBool(refl, bot, m_propBotOpeningDoor) &&
                           !ReadBool(refl, bot, m_propBotBreachingDoor);
        const bool canReach = chase && HasClearPath(refl, origPE, c.actor, c.loc, clientPos);
        if (!canReach) {
            te.brain.DropTarget();
        } else {
            AIPlayerSensor hostSensor{};
            hostSensor.valid = hasHeroPos;
            if (hasHeroPos) {
                hostSensor.pos = heroPos;
                ue3::FVector hVel{};
                if (m_actorVelOff >= 0 && refl.ReadAt(localHero, m_actorVelOff, hVel)) {
                    hostSensor.speed2D = std::hypot(hVel.X, hVel.Y);
                }
                int32_t hostHp = 100;
                if (m_pawnHealthOff >= 0) refl.ReadAt(localHero, m_pawnHealthOff, hostHp);
                if (hostHp <= 0) hostSensor.moveFlags |= net::MF_Dead;
                else if (hostHp < 55) hostSensor.moveFlags |= net::MF_Injured;
                if (hostSensor.speed2D > 470.0f) hostSensor.moveFlags |= net::MF_Sprinting;
                if (IsHeroInDeathOrHideLoco(refl, localHero)) hostSensor.moveFlags |= net::MF_Hiding;
                if (m_botSightCompOff >= 0 && m_propSightCanSee) {
                    ue3::UObject* sc = nullptr;
                    if (refl.ReadAt(bot, m_botSightCompOff, sc) && IsComponentValid(refl, sc)) {
                        hostSensor.nativeSight = ReadBool(refl, sc, m_propSightCanSee, false);
                    }
                }
            }

            AIPlayerSensor clientSensor{};
            if (remotePlayerState) {
                bool cliMenu = (std::fabs(clientPos.Z - 1985.0f) < 5.0f) ||
                               (std::fabs(clientPos.X) < 1.0f && std::fabs(clientPos.Y) < 1.0f);
                clientSensor.valid     = !cliMenu;
                clientSensor.pos       = clientPos;
                clientSensor.speed2D   = clientSpeed2D;
                clientSensor.moveFlags = clientMoveFlags;
                clientSensor.camFlags  = remotePlayerState->camFlags;
            }

            // Koordynacja watahy (Pack Split): liczymy ilu INNYCH wrogow w promieniu 26m goni juz Hosta vs Klienta
            int othersOnHost = 0, othersOnClient = 0;
            for (const auto& oc : cands) {
                if (oc.actor == c.actor || oc.te->isFriendlyNpc || oc.hidden) continue;
                if (oc.loc.DistSq(c.loc) > 2600.0f * 2600.0f) continue;
                if (oc.te->brain.targetPlayer == AI_TARGET_HOST)   ++othersOnHost;
                if (oc.te->brain.targetPlayer == AI_TARGET_CLIENT) ++othersOnClient;
            }

            constexpr float kUruToRad = 3.14159265358979323846f / 32768.0f;
            float enemyYawRad = static_cast<float>(rot.Yaw) * kUruToRad;

            SmartAIDecision dec = SmartAIDirector::EvaluateEnemy(
                te.brain, c.loc, enemyYawRad, hostSensor, clientSensor,
                othersOnHost, othersOnClient, m_worldTime);

            if (dec.targetSwitched) {
                O2_LOG_INFO("WorldSync: [SMART AI] %s (id=%u) cel -> %s (mode=%u, tH=%.2f tC=%.2f, pack H=%d/C=%d)",
                            refl.GetObjectName(c.actor).c_str(), te.hostId,
                            dec.targetPlayer == AI_TARGET_CLIENT ? "KLIENT" : (dec.targetPlayer == AI_TARGET_HOST ? "HOST" : "PATROL"),
                            dec.mode, dec.threatHost, dec.threatClient, othersOnHost, othersOnClient);
            }

            if (dec.targetPlayer == AI_TARGET_CLIENT && dec.hasMoveGoal) {
                const float distClient = c.loc.Dist(clientPos);
                const float dzClient = std::fabs(c.loc.Z - clientPos.Z);
                ue3::UObject* nav = nullptr;
                if (!alerted && dec.mode == AI_MODE_CHASE_CLIENT && distClient > 155.f &&
                    m_worldTime - te.brain.lastMoveCmdAt >= .38f &&
                    m_botNavHandleOff >= 0 && refl.ReadAt(bot, m_botNavHandleOff, nav) &&
                    IsComponentValid(refl, nav)) {
                    te.brain.lastMoveCmdAt = m_worldTime;
                    InvokeBotMoveToPoint(origPE, bot, dec.moveGoal, 75.f);
                    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, c.actor, m_clsOLEnemyPawn, 0x800)) return;
                }

                // 5. Uczciwy, sygnalizowany atak wrecz na Klienta (0.32s windup -> daje szanse na unik!)
                bool clientVulnerable = clientSensor.valid &&
                                        !(clientMoveFlags & (net::MF_Hiding | net::MF_Dead));
                if (dec.mode == AI_MODE_CHASE_CLIENT && clientVulnerable && !te.brain.windupActive &&
                    distClient < 155.0f && dzClient < 110.0f &&
                    m_worldTime >= te.brain.attackCooldownUntil && origPE &&
                    IsComponentValid(refl, m_fnEnemyStartAttack) && refl.GetFunctionParmsSize(m_fnEnemyStartAttack) == 0) {
                    float dx = clientPos.X - c.loc.X;
                    float dy = clientPos.Y - c.loc.Y;
                    int32_t yawToClient = static_cast<int32_t>(std::atan2(dy, dx) * (32768.0f / 3.14159265f));
                    InvokeSetRotation(origPE, c.actor, { 0, yawToClient, 0 });
                    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, c.actor, m_clsOLEnemyPawn, 0x800)) return;
                    if (m_enemyTargetYawOff >= 0) {
                        float yawDeg = std::atan2(dy, dx) * (180.0f / 3.14159265f);
                        refl.WriteAt(c.actor, m_enemyTargetYawOff, yawDeg);
                    }
                    alignas(16) uint8_t ap[32]{};
                    origPE(c.actor, m_fnEnemyStartAttack, ap, nullptr);
                    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, c.actor, m_clsOLEnemyPawn, 0x800)) return;
                    te.brain.windupActive        = true;
                    te.brain.windupHitAt         = m_worldTime + 0.32f;
                    te.brain.attackCooldownUntil = m_worldTime + 1.85f;
                    flags |= net::AIF_Attacking;
                }

                if (dec.mode != AI_MODE_CHASE_CLIENT || !clientVulnerable ||
                    m_worldTime > te.brain.windupHitAt + .20f) te.brain.windupActive = false;
                if (te.brain.windupActive && m_worldTime >= te.brain.windupHitAt) {
                    te.brain.windupActive = false;
                    if (clientVulnerable && distClient < 185.0f && dzClient < 115.0f) {
                        float dx = clientPos.X - c.loc.X;
                        float dy = clientPos.Y - c.loc.Y;
                        float d2 = std::hypot(dx, dy);
                        float cosAng = (d2 > 10.0f) ? ((dx * std::cos(enemyYawRad) + dy * std::sin(enemyYawRad)) / d2) : 1.0f;
                        if (cosAng > 0.05f || distClient < 95.0f) {
                            float dmg = 50.0f;
                            if (m_enemyAtkDamageOff >= 0) {
                                float d = 0.0f;
                                if (refl.ReadAt(c.actor, m_enemyAtkDamageOff, d) && d >= 10.0f && d <= 200.0f) dmg = d;
                            }
                            net::PacketAIEvent ev{};
                            ev.kind   = net::AIEventKind::EnemyDamageClient;
                            ev.hostId = te.hostId;
                            ev.flags  = 1;
                            ev.paramA = dmg;
                            ev.posX   = c.loc.X; ev.posY = c.loc.Y; ev.posZ = c.loc.Z;
                            net.QueueReliable(net::PacketType::AIEvent, &ev, sizeof(ev));
                            flags |= net::AIF_Attacking;
                            O2_LOG_INFO("WorldSync: [SMART AI] %s (id=%u) trafil Klienta po windupie (dist=%.0fcm, dmg=%.0f)",
                                        refl.GetObjectName(c.actor).c_str(), te.hostId, distClient, dmg);
                        }
                    }
                }
            } else {
                te.brain.windupActive = false;
            }
        }

        float targetYaw = 0.0f;
        if (m_enemyTargetYawOff >= 0) refl.ReadAt(c.actor, m_enemyTargetYawOff, targetYaw);

        float animSlider = 0.0f;
        int32_t animIdx = 0;
        uint8_t animState = 0;
        if (m_enemyAnimNodesOff >= 0) {
            ue3::UObject* locoNode = nullptr;
            if (refl.ReadAt(c.actor, m_enemyAnimNodesOff + 0x20, locoNode) && IsComponentValid(refl, locoNode)) {
                if (m_locoAnimSliderOff >= 0)    refl.ReadAt(locoNode, m_locoAnimSliderOff, animSlider);
                if (m_locoAnimActiveIdxOff >= 0) refl.ReadAt(locoNode, m_locoAnimActiveIdxOff, animIdx);
                if (m_locoAnimStateOff >= 0)     refl.ReadAt(locoNode, m_locoAnimStateOff, animState);
            }
        }

        auto& ent          = snap.entries[snap.count++];
        ent.hostId         = te.hostId;
        ent.spawnerHash    = te.spawnerHash;
        ent.actorHash      = te.actorHash;
        ent.classHash      = te.classHash;
        ent.meshHash       = te.meshHash;
        ent.posX           = c.loc.X; ent.posY = c.loc.Y; ent.posZ = c.loc.Z;
        ent.velX           = vel.X;   ent.velY = vel.Y;   ent.velZ = vel.Z;
        ent.yawURU         = ue3::PackAngleURU(rot.Yaw);
        ent.targetYaw      = targetYaw;
        ent.animSlider     = animSlider;
        ent.locomotionMode = static_cast<uint8_t>((pawnLoco & 0x0F) | ((enemyLoco & 0x0F) << 4));
        ent.animStyle      = animStyle;
        ent.physics        = phys;
        ent.botActivity    = net::PackBotActivityAndTarget(botActivity, te.brain.targetPlayer);
        ent.flags          = flags;
        ent.specialMove    = specialMove;
        ent.animState      = animState;
        ent.animChildIdx   = static_cast<int8_t>(std::clamp(animIdx, -128, 127));
        ent.animSeqTag     = animTag;

        if (doDiagLog && ci < 3) {
            float spd = std::hypot(vel.X, vel.Y);
            float stride = MeasureEnemyFootStride(refl, origPE, c.actor);
            O2_LOG_INFO("WorldSync: [HOST AI DIAG] (%zu/%zu) id=%u %s pos=(%.0f,%.0f,%.0f) spd=%.0f yaw=%u tYaw=%.2f loco=%u/%u style=%u act=%u aSt=%u stride=%.1fcm fb='%s'",
                        ci + 1, cands.size(), te.hostId, refl.GetObjectName(c.actor).c_str(),
                        c.loc.X, c.loc.Y, c.loc.Z, spd, ent.yawURU, targetYaw,
                        pawnLoco, enemyLoco, animStyle, botActivity, animState, stride, fbName.c_str());
        }
    }

    if (snap.count > 0) {
        if (!m_loggedFirstEnemy) {
            m_loggedFirstEnemy = true;
            O2_LOG_INFO("WorldSync: [HOST AI] wysylanie snapshotow %u wspolnych wrogow (20 Hz)", snap.count);
        }
        net.QueueAISnapshot(snap);
    }
}

void WorldSync::ApplyEnemyState(RemoteEnemyTarget& rt, const net::AIActorState& e) {
    rt.spawnerHash    = e.spawnerHash;
    rt.actorHash      = e.actorHash;
    rt.classHash      = e.classHash;
    rt.meshHash       = e.meshHash;
    rt.pos            = { e.posX, e.posY, e.posZ };
    rt.vel            = { e.velX, e.velY, e.velZ };
    rt.yawURU         = e.yawURU;
    rt.targetYaw      = e.targetYaw;
    rt.animSlider     = e.animSlider;
    rt.locomotionMode = e.locomotionMode;
    rt.animStyle      = e.animStyle;
    rt.physics        = e.physics;
    rt.botActivity    = e.botActivity;
    rt.flags          = e.flags;
    rt.specialMove    = e.specialMove;
    rt.animState      = e.animState;
    rt.animChildIdx   = e.animChildIdx;
    rt.animSeqTag     = e.animSeqTag;
}

void WorldSync::OnRemoteAISnapshot(const net::PacketAISnapshot& snap, double receivedMs) {
    m_lastRemoteSnapAt = m_worldTime;
    bool restarted = false;
    const double stamp = m_enemyClock.Push(snap.timestampMs, receivedMs, snap.count > 0, restarted);
    if (restarted) {
        for (auto& [id, rt] : m_remoteEnemies) rt.track.Clear();
        m_pendingEnemyAnims.clear();
    }

    for (auto& [id, rt] : m_remoteEnemies) {
        rt.activeInLastSnap = false;
    }

    for (uint8_t i = 0; i < snap.count && i < 16; ++i) {
        const auto& e = snap.entries[i];
        if (!e.hostId || !std::isfinite(e.posX) || !std::isfinite(e.posY) || !std::isfinite(e.posZ) ||
            !std::isfinite(e.velX) || !std::isfinite(e.velY) || !std::isfinite(e.velZ)) continue;

        auto it = m_remoteEnemies.find(e.hostId);
        if (it == m_remoteEnemies.end()) {
            RemoteEnemyTarget rt{};
            rt.hostId             = e.hostId;
            rt.firstSeenAt        = m_worldTime;
            rt.lastSpawnAttemptAt = -10.0f;
            ApplyEnemyState(rt, e);
            it = m_remoteEnemies.emplace(e.hostId, std::move(rt)).first;
        }
        RemoteEnemyTarget& rt = it->second;
        rt.track.Push(e, stamp); // stan do pokazania wybiera co klatke InterpolateEnemiesFrame
        rt.receivedAt       = m_worldTime;
        rt.activeInLastSnap = true;
    }

    // Usuwamy wrogow, ktorych Host juz nie posiada (np. zostali zdespawnowani przez Kismet)
    for (auto it = m_remoteEnemies.begin(); it != m_remoteEnemies.end(); ) {
        if (!it->second.activeInLastSnap && (m_worldTime - it->second.receivedAt) > 1.2f) {
            auto bIt = m_hostIdToClientActor.find(it->first);
            if (bIt != m_hostIdToClientActor.end()) {
                auto eIt = m_enemies.find(bIt->second);
                if (eIt != m_enemies.end()) eIt->second.hostId = 0;
                m_hostIdToClientActor.erase(bIt);
            }
            it = m_remoteEnemies.erase(it);
        } else {
            ++it;
        }
    }
}

ue3::UObject* WorldSync::FindOrBindClientEnemy(ue3::Reflection& refl, RemoteEnemyTarget& rt) {
    // 0. Sprawdzamy istniejace powiazanie hostId -> aktor Klienta
    auto bindIt = m_hostIdToClientActor.find(rt.hostId);
    if (bindIt != m_hostIdToClientActor.end()) {
        ue3::UObject* existing = bindIt->second;
        const auto tracked = m_enemies.find(existing);
        if (tracked != m_enemies.end() && tracked->second.hostId == rt.hostId &&
            (!rt.classHash || rt.classHash == tracked->second.classHash) &&
            (!rt.spawnerHash || !tracked->second.spawnerHash || rt.spawnerHash == tracked->second.spawnerHash) &&
            IsActorValidAlive(refl, existing, m_clsOLEnemyPawn, 0x800)) {
            return existing;
        }
        m_hostIdToClientActor.erase(bindIt);
    }

    // Zbieramy zbior aktorow juz przypisanych do innych aktywnych wrogow Hosta
    std::unordered_set<ue3::UObject*> usedActors;
    usedActors.reserve(m_hostIdToClientActor.size());
    for (const auto& [hid, act] : m_hostIdToClientActor) {
        if (m_remoteEnemies.find(hid) != m_remoteEnemies.end() &&
            IsActorValidAlive(refl, act, m_clsOLEnemyPawn, 0x800)) {
            usedActors.insert(act);
        }
    }

    ue3::UObject* bestActor = nullptr;
    int           bestTier  = 99;
    float         bestDistSq = 1e30f;

    for (auto& [actor, te] : m_enemies) {
        if (usedActors.count(actor) || te.isFriendlyNpc) continue;
        if (rt.classHash && te.classHash && te.classHash != rt.classHash) continue;
        if (!IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800)) continue;
        if (te.spawnerHash == 0) te.spawnerHash = ComputeEnemySpawnerHash(refl, actor);
        if (te.meshHash == 0)    te.meshHash    = ComputeEnemyMeshHash(refl, actor);

        ue3::FVector loc{};
        if (!refl.ReadAt(actor, m_actorLocOff, loc)) continue;
        float dSq = loc.DistSq(rt.pos);

        if (te.spawnerHash && rt.spawnerHash && te.spawnerHash != rt.spawnerHash) continue;
        int tier = 99;
        if (rt.spawnerHash != 0 && te.spawnerHash == rt.spawnerHash) {
            tier = (te.classHash == rt.classHash && (rt.meshHash == 0 || te.meshHash == rt.meshHash)) ? 1 : 2;
        } else if (rt.actorHash != 0 && te.actorHash == rt.actorHash) {
            tier = 3;
        } else if (rt.classHash != 0 && te.classHash == rt.classHash && rt.meshHash != 0 && te.meshHash == rt.meshHash) {
            tier = 4;
        } else if (rt.classHash != 0 && te.classHash == rt.classHash) {
            tier = 5;
        }

        if (tier >= 99 || (tier >= 4 && (dSq > 500.f * 500.f || IsScriptedPawn(refl, actor) ||
            IsScriptedActivity(net::UnpackBotActivity(rt.botActivity))))) continue;

        if (tier < bestTier || (tier == bestTier && dSq < bestDistSq)) {
            bestTier   = tier;
            bestDistSq = dSq;
            bestActor  = actor;
        }
    }

    if (bestActor) {
        m_hostIdToClientActor[rt.hostId] = bestActor;
        m_enemies[bestActor].lastFullBodyAnim.clear();
        m_enemies[bestActor].hostId       = rt.hostId;
        m_enemies[bestActor].wasEverBound = true;
        O2_LOG_INFO("WorldSync: [CLIENT AI BIND] hostId=%u <-> %s (tier=%d, spawner=0x%llX, dist=%.1fm)",
                    rt.hostId, refl.GetObjectName(bestActor).c_str(), bestTier,
                    static_cast<unsigned long long>(rt.spawnerHash), std::sqrt(bestDistSq) / 100.0f);
    }
    return bestActor;
}

void WorldSync::InterpolateEnemiesFrame(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        const CoopConfig& cfg, float deltaTime, double nowMs) {
    if (!cfg.syncEnemies || !origPE || m_actorLocOff < 0) return;
    const auto epoch = m_mapEpoch;
    if (!m_enemyClock.Started()) return;
    const double renderTime = m_enemyClock.Advance(nowMs);
    if (m_postLoadGrace > 0.0f) return;
    // Dopoki Host nie przyslal ani jednego swiezego snapshotu (<3s), nie ingerujemy w lokalnych wrogow
    if ((m_worldTime - m_lastRemoteSnapAt) > 3.0f) return;

    float safeDt   = std::clamp(deltaTime, 0.001f, 0.1f);
    float posAlpha = 1.0f - std::exp(-18.0f * safeDt);

    std::unordered_set<ue3::UObject*> boundThisFrame;
    boundThisFrame.reserve(m_remoteEnemies.size());

    bool doDiagLog = (m_worldTime >= m_aiDiagLogTimer);
    if (doDiagLog) m_aiDiagLogTimer = m_worldTime + 6.0f;
    size_t diagLogged = 0;

    // KROK A: 1:1 synchronizacja kazdego aktywnego wroga Hosta na odpowiadajacego aktora Klienta
    for (auto& [hostId, rt] : m_remoteEnemies) {
        if (!rt.activeInLastSnap || (m_worldTime - rt.receivedAt) > 2.5f) continue;
        if (net::AIActorState shown{}; rt.track.Evaluate(renderTime, shown)) ApplyEnemyState(rt, shown);

        ue3::UObject* enemy = FindOrBindClientEnemy(refl, rt);
        if (!enemy) {
            // Host ma widocznego, zywego wroga spoza Matinee, ktorego Klient jeszcze nie zespawnowal -> uruchamiamy ten sam OLSeqAct_AISpawn!
            bool hostVisible = !(rt.flags & net::AIF_Hidden) && !(rt.flags & net::AIF_Dead) && (rt.physics != 8);
            if (hostVisible && !IsScriptedActivity(net::UnpackBotActivity(rt.botActivity)) && rt.spawnerHash != 0 &&
                (m_worldTime - rt.firstSeenAt) >= 0.35f &&
                (m_worldTime - rt.lastSpawnAttemptAt) >= 4.0f) {
                rt.lastSpawnAttemptAt = m_worldTime;
                RefreshEnemiesFast(refl);
                enemy = FindOrBindClientEnemy(refl, rt);
                if (!enemy) {
                    TryActivateAISpawner(refl, origPE, rt.spawnerHash);
                    if (epoch != m_mapEpoch) return;
                }
            }
            if (!enemy) continue;
        }

        auto eIt = m_enemies.find(enemy);
        if (eIt == m_enemies.end() || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) continue;
        TrackedEnemy& te = eIt->second;
        boundThisFrame.insert(enemy);

        // Nie ingerujemy w aktora podczas Matinee/Kismet (PHYS_Interpolating = 8) po ktorejkolwiek stronie!
        uint8_t localPhys = 0;
        if (m_actorPhysicsOff >= 0) refl.ReadAt(enemy, m_actorPhysicsOff, localPhys);
        if (rt.physics == 8 || localPhys == 8 || te.isFriendlyNpc ||
            IsScriptedActivity(net::UnpackBotActivity(rt.botActivity)) || IsScriptedPawn(refl, enemy)) {
            ReleaseClientBot(refl, origPE, enemy, te);
            if (epoch != m_mapEpoch) return;
            continue;
        }

        // KRYTYCZNE: calkowicie wyciszamy lokalnego OLBot u Klienta, zeby nigdy nie chodzil wlasna sciezka!
        SilenceClientBot(refl, enemy, te);

        bool wantHidden = (rt.flags & net::AIF_Hidden) != 0;
        bool isHidden   = ReadBool(refl, enemy, m_propActorHidden, false);
        if (wantHidden != isHidden) {
            InvokeSetHidden(origPE, enemy, wantHidden);
            if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
        }
        if (te.suppressedByCoop && !wantHidden) {
            te.suppressedByCoop = false;
            InvokeSetCollision(refl, origPE, enemy, te.originalCollide, te.originalBlock);
            if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
            O2_LOG_INFO("WorldSync: [CLIENT AI] przywrocono wspolnego wroga %s (hostId=%u)",
                        refl.GetObjectName(enemy).c_str(), hostId);
        }
        if (wantHidden) continue;

        // rt.pos lezy juz na torze Hosta w biezacej chwili (EnemyTrack), wiec wystarczy ustawic wroga dokladnie tam.
        // Wygladzamy tylko dogonienie po blokadzie. Bardzo daleki punkt to teleport u Hosta.
        ue3::FVector curLoc{};
        refl.ReadAt(enemy, m_actorLocOff, curLoc);

        const float dist = curLoc.Dist(rt.pos);
        bool setLocOk = true;
        ue3::FVector appliedLoc = curLoc;
        ue3::FVector driveVel   = rt.vel;
        // Kilka milimetrow roznicy dogoni sama fizyka (ma predkosc Hosta). SetLocation co klatke odrywalby wroga od podlogi.
        if (dist > 2.0f) {
            const ue3::FVector nextLoc = (dist < 45.0f || dist > 350.0f) ? rt.pos : ue3::FVector::Lerp(curLoc, rt.pos, posAlpha);
            setLocOk = InvokeSetLocationExact(refl, origPE, enemy, nextLoc, false);
            if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
            if (setLocOk) {
                te.blockedFor = 0.0f;
                appliedLoc    = nextLoc;
            } else {
                // Stoi w nim gracz albo drugi wrog. Natywna fizyka obchodzi przeszkode, my tylko nadajemy kierunek.
                te.blockedFor += safeDt;
                driveVel.X += std::clamp((rt.pos.X - curLoc.X) * 4.0f, -250.0f, 250.0f);
                driveVel.Y += std::clamp((rt.pos.Y - curLoc.Y) * 4.0f, -250.0f, 250.0f);
                if (te.blockedFor > 0.4f && dist > 60.0f) {
                    te.blockedFor = 0.0f;
                    setLocOk = InvokeSetLocationNoClip(refl, origPE, enemy, rt.pos);
                    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
                    if (setLocOk) appliedLoc = rt.pos;
                }
            }
        } else {
            te.blockedFor = 0.0f;
        }
        // Zabezpieczamy PreviousLocation, zeby OLPawn::Tick wyliczal prawdziwe RealVelocity = (Location - PreviousLocation)/dt!
        if (m_olPawnPrevLocOff >= 0) {
            ue3::FVector synthPrev{
                appliedLoc.X - rt.vel.X * safeDt,
                appliedLoc.Y - rt.vel.Y * safeDt,
                appliedLoc.Z - rt.vel.Z * safeDt
            };
            refl.WriteAt(enemy, m_olPawnPrevLocOff, synthPrev);
        }

        // Obrot jest juz wygladzony przez EnemyTrack. Nadpisujemy wszystkie zrodla docelowego obrotu OLEnemyPawn/OLBot.
        ue3::FRotator targetRot{ 0, static_cast<int32_t>(rt.yawURU), 0 };
        InvokeSetRotation(origPE, enemy, targetRot);
        if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
        if (m_actorRotOff >= 0)       refl.WriteAt(enemy, m_actorRotOff, targetRot);
        if (m_pawnDesiredRotOff >= 0) refl.WriteAt(enemy, m_pawnDesiredRotOff, targetRot);
        if (m_enemyTargetYawOff >= 0) refl.WriteAt(enemy, m_enemyTargetYawOff, rt.targetYaw);
        if (m_enemyBotOff >= 0 && m_actorRotOff >= 0) {
            ue3::UObject* b = nullptr;
            if (refl.ReadAt(enemy, m_enemyBotOff, b) && IsActorValidAlive(refl, b, nullptr, 0xA00)) {
                refl.WriteAt(b, m_actorRotOff, targetRot);
            }
        }

        // Przelaczanie stanu ruchu OLEnemyPawn (StartMoving/StopMoving) dla natywnego OLAnimLocomotion!
        float speed2D = std::hypot(rt.vel.X, rt.vel.Y);
        bool hostMoving = (speed2D > 20.0f) || (rt.animSlider > 0.03f) || (rt.animState != 0);
        if (hostMoving && !te.isMovingSynced) {
            te.isMovingSynced = true;
            if (IsComponentValid(refl, m_fnEnemyStartMoving) && refl.GetFunctionParmsSize(m_fnEnemyStartMoving) <= 16) {
                uint8_t mp[16]{};
                origPE(enemy, m_fnEnemyStartMoving, mp, nullptr);
                if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
            }
        } else if (!hostMoving && te.isMovingSynced && speed2D < 10.0f && rt.animSlider <= 0.01f) {
            te.isMovingSynced = false;
            if (IsComponentValid(refl, m_fnEnemyStopMoving) && refl.GetFunctionParmsSize(m_fnEnemyStopMoving) <= 16) {
                uint8_t mp[16]{};
                origPE(enemy, m_fnEnemyStopMoving, mp, nullptr);
                if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return;
            }
        }

        // Zasilanie natywnego drzewa animacji OLAnimLocomotion / OLAnimSelectByAILocoMode
        if (m_actorVelOff >= 0)        refl.WriteAt(enemy, m_actorVelOff, driveVel);
        if (m_olPawnRealVelOff >= 0)   refl.WriteAt(enemy, m_olPawnRealVelOff, rt.vel);
        if (m_enemyTargetVelOff >= 0)  refl.WriteAt(enemy, m_enemyTargetVelOff, rt.vel);
        if (m_enemyBaseVelOff >= 0)    refl.WriteAt(enemy, m_enemyBaseVelOff, rt.vel);
        if (m_enemyBaseTgtVelOff >= 0) refl.WriteAt(enemy, m_enemyBaseTgtVelOff, rt.vel);
        if (m_enemyInstTgtSpdOff >= 0) refl.WriteAt(enemy, m_enemyInstTgtSpdOff, speed2D);
        if (m_enemyGndSpdTgtOff >= 0)  refl.WriteAt(enemy, m_enemyGndSpdTgtOff, speed2D);

        uint8_t pawnLoco  = rt.locomotionMode & 0x0F;
        uint8_t enemyLoco = (rt.locomotionMode >> 4) & 0x0F;
        if (m_olPawnLocoModeOff >= 0) refl.WriteAt(enemy, m_olPawnLocoModeOff, pawnLoco);
        if (m_enemyLocoModeOff >= 0)  refl.WriteAt(enemy, m_enemyLocoModeOff, enemyLoco);
        if (m_enemyAnimStyleOff >= 0) refl.WriteAt(enemy, m_enemyAnimStyleOff, rt.animStyle);
        if (m_propEnemyAnticipate) {
            refl.WriteBoolProperty(enemy, m_propEnemyAnticipate, (rt.flags & net::AIF_AnticipateAtk) != 0);
        }

        // Synchronizacja widocznosci broni i latarki wroga
        if (m_enemyWeaponOff >= 0 && (m_fnEnemyShowWeapon || m_fnEnemyHideWeapon)) {
            uint32_t wBits = 0;
            if (refl.ReadAt(enemy, m_enemyWeaponOff + 0x04, wBits)) {
                bool localVis = (wBits & 0x2U) != 0;
                bool wantVis  = (rt.flags & net::AIF_WeaponVisible) != 0;
                if (localVis != wantVis) {
                    uint8_t p[16]{};
                    if (wantVis && m_fnEnemyShowWeapon)  origPE(enemy, m_fnEnemyShowWeapon, p, nullptr);
                    if (!wantVis && m_fnEnemyHideWeapon) origPE(enemy, m_fnEnemyHideWeapon, p, nullptr);
                }
            }
        }
        if (m_enemyFlashlightOff >= 0) {
            uint32_t fBits = 0;
            if (refl.ReadAt(enemy, m_enemyFlashlightOff + 0x00, fBits)) {
                bool wantFl = (rt.flags & net::AIF_FlashlightOn) != 0;
                bool curFl  = (fBits & 0x1U) != 0;
                if (wantFl != curFl) {
                    if (wantFl) fBits |= 0x1U; else fBits &= ~0x1U;
                    refl.WriteAt(enemy, m_enemyFlashlightOff + 0x00, fBits);
                }
            }
        }

        // A missing tag can also mean the host could not read its slot. Only
        // StopFullBodyAnim may end a clip this client actually started.
        if (!m_loggedFirstEnemy) {
            m_loggedFirstEnemy = true;
            O2_LOG_INFO("WorldSync: [CLIENT AI] aktywna wspolna synchronizacja 60 FPS dla %s (hostId=%u)",
                        refl.GetObjectName(enemy).c_str(), hostId);
        }

        if (doDiagLog && diagLogged < 3) {
            ++diagLogged;
            ue3::FVector postLoc{};
            ue3::FRotator postRot{};
            refl.ReadAt(enemy, m_actorLocOff, postLoc);
            if (m_actorRotOff >= 0) refl.ReadAt(enemy, m_actorRotOff, postRot);
            float errCm = postLoc.Dist(rt.pos);
            int32_t yawErr = AngleDiffAbsURU(ue3::PackAngleURU(postRot.Yaw), rt.yawURU);
            bool bd = false;
            if (m_enemyBotOff >= 0 && m_propBotBrainDead) {
                ue3::UObject* b = nullptr;
                if (refl.ReadAt(enemy, m_enemyBotOff, b) && IsActorValidAlive(refl, b, nullptr, 0xA00)) {
                    bd = ReadBool(refl, b, m_propBotBrainDead, false);
                }
            }
            float animSlider = -1.0f;
            int32_t animIdx = -1;
            uint8_t animSt = 0;
            if (m_enemyAnimNodesOff >= 0 && m_locoAnimSliderOff >= 0) {
                ue3::UObject* locoNode = nullptr;
                if (refl.ReadAt(enemy, m_enemyAnimNodesOff + 0x20, locoNode) && IsComponentValid(refl, locoNode)) {
                    refl.ReadAt(locoNode, m_locoAnimSliderOff, animSlider);
                    if (m_locoAnimActiveIdxOff >= 0) refl.ReadAt(locoNode, m_locoAnimActiveIdxOff, animIdx);
                    if (m_locoAnimStateOff >= 0)     refl.ReadAt(locoNode, m_locoAnimStateOff, animSt);
                }
            }
            ue3::FVector meshPos{};
            float meshErrXY = -1.0f;
            if (ReadEnemyMeshWorldPos(refl, enemy, meshPos)) {
                meshErrXY = std::hypot(meshPos.X - rt.pos.X, meshPos.Y - rt.pos.Y);
            }
            float stride = MeasureEnemyFootStride(refl, origPE, enemy);
            O2_LOG_INFO("WorldSync: [CLIENT AI DIAG] hostId=%u %s err=%.1fcm meshXYErr=%.1fcm yawErr=%d setLocOk=%d spd=%.0f bd=%d aSt=%u(h=%u) stride=%.1fcm",
                        hostId, refl.GetObjectName(enemy).c_str(), errCm, meshErrXY, yawErr, setLocOk ? 1 : 0, speed2D,
                        bd ? 1 : 0, animSt, rt.animState, stride);
        }
    }

    FlushEnemyAnims(refl, origPE);
    if (epoch != m_mapEpoch) return;

    // KROK B: Wyciszamy i ukrywamy niesparowanych lokalnych wrogow Klienta (zero "osobnych" wrogow!)
    size_t suppressedCount = 0;
    for (auto& [actor, te] : m_enemies) {
        if (boundThisFrame.count(actor)) continue;
        if (te.isFriendlyNpc) continue; // Nie ukrywamy Lynn / Jessiki
        if (!IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800)) continue;

        uint8_t localPhys = 0;
        if (m_actorPhysicsOff >= 0) refl.ReadAt(actor, m_actorPhysicsOff, localPhys);
        // Unmatched local story actors belong to Kismet. Never start a host
        // spawner solely because the client has entered an area first.
        if (localPhys == 8 || IsScriptedPawn(refl, actor) || !te.wasEverBound) {
            ReleaseClientBot(refl, origPE, actor, te);
            if (epoch != m_mapEpoch) return;
            continue;
        }

        // Natychmiast wyciszamy bota, zeby lokalny wrog nie biegal na wlasna reke
        SilenceClientBot(refl, actor, te);

        // Jesli po 0.65s Host nadal nie posiada tego wroga -> ukrywamy i wylaczamy kolizje
        if ((m_worldTime - te.firstSeenAt) >= 0.65f) {
            ++suppressedCount;
            if (!te.suppressedByCoop) {
                te.originalHidden = ReadBool(refl, actor, m_propActorHidden);
                te.originalCollide = ReadBool(refl, actor, m_propActorCollideActors);
                te.originalBlock = ReadBool(refl, actor, m_propActorBlockActors);
                te.suppressedByCoop = true;
                InvokeSetHidden(origPE, actor, true);
                if (epoch != m_mapEpoch || !IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800)) return;
                InvokeSetCollision(refl, origPE, actor, false, false);
                if (epoch != m_mapEpoch || !IsActorValidAlive(refl, actor, m_clsOLEnemyPawn, 0x800)) return;
                O2_LOG_INFO("WorldSync: [CLIENT AI] ukryto niesparowanego wroga %s (brak u Hosta)",
                            refl.GetObjectName(actor).c_str());
            } else {
                if (!ReadBool(refl, actor, m_propActorHidden, false)) {
                    InvokeSetHidden(origPE, actor, true);
                    if (epoch != m_mapEpoch) return;
                }
            }
        }
    }

    if (doDiagLog && (m_remoteEnemies.size() > 0 || m_enemies.size() > 0)) {
        O2_LOG_INFO("WorldSync: [CLIENT AI SUMMARY] hostRemote=%zu localEnemies=%zu bound=%zu suppressed=%zu spawners=%zu",
                    m_remoteEnemies.size(), m_enemies.size(), boundThisFrame.size(), suppressedCount, m_aiSpawners.size());
    }
}

WorldSync::AnimResult WorldSync::ApplyEnemyAnim(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                                const net::PacketAIEvent& ev, float lateSec) {
    const auto epoch = m_mapEpoch;
    const auto remote = m_remoteEnemies.find(ev.hostId);
    const auto bound  = m_hostIdToClientActor.find(ev.hostId);
    if (remote == m_remoteEnemies.end() || bound == m_hostIdToClientActor.end()) return AnimResult::NotReady;
    const auto& rt = remote->second;
    if (!rt.activeInLastSnap || m_worldTime - rt.receivedAt > .35f) return AnimResult::NotReady;
    ue3::UObject* enemy = bound->second;
    uint8_t phys{};
    if (rt.physics == 8 || (rt.flags & (net::AIF_Hidden | net::AIF_Dead)) ||
        IsScriptedActivity(net::UnpackBotActivity(rt.botActivity)) ||
        !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800) || IsScriptedPawn(refl, enemy) ||
        (m_actorPhysicsOff >= 0 && refl.ReadAt(enemy, m_actorPhysicsOff, phys) && phys == 8)) return AnimResult::Done;
    const auto tracked = m_enemies.find(enemy);
    if (tracked == m_enemies.end() || tracked->second.hostId != ev.hostId) return AnimResult::NotReady;

    std::string curName;
    ue3::FName  curRaw{};
    float curTime = 0.0f, curRate = 1.0f;
    bool  curLoop = false;

    if (ev.kind == net::AIEventKind::StopFullBodyAnim) {
        ue3::UObject* slot = nullptr;
        if (m_olPawnFullBodySlotOff < 0 || !IsComponentValid(refl, m_fnSlotStopCustomAnim) ||
            m_slotStopSize > 32 || m_slotStopBlendOff < 0 || m_slotStopBlendOff > m_slotStopSize - 4 ||
            tracked->second.lastFullBodyAnim.empty()) return AnimResult::Done;
        const auto expected = std::move(tracked->second.lastFullBodyAnim);
        tracked->second.lastFullBodyAnim.clear();
        if (!ReadEnemyFullBodyAnim(refl, origPE, enemy, curName, curRaw, curTime, curRate, curLoop) || expected != curName ||
            epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800) ||
            !refl.ReadAt(enemy, m_olPawnFullBodySlotOff, slot) || !IsComponentValid(refl, slot) ||
            !refl.IsA(slot, m_clsAnimSlot)) return AnimResult::Done;
        uint8_t parms[32]{};
        const float blendOut = 0.15f;
        std::memcpy(parms + m_slotStopBlendOff, &blendOut, 4);
        origPE(slot, m_fnSlotStopCustomAnim, parms, nullptr);
        return AnimResult::Done;
    }

    if (!ev.animName[0] || !std::memchr(ev.animName, '\0', sizeof(ev.animName)) || !std::isfinite(ev.paramB) ||
        !IsComponentValid(refl, m_fnEnemyPlayFullBody) || m_playFBANameOff < 0 ||
        m_playFBANameOff > m_playFBAParmsSize - int(sizeof(ue3::FName)) || m_playFBAParmsSize > 64 ||
        m_playFBARateOff > m_playFBAParmsSize - 4 || m_playFBABlendInOff > m_playFBAParmsSize - 4 ||
        m_playFBABlendOutOff > m_playFBAParmsSize - 4 || m_playFBAStartOff > m_playFBAParmsSize - 4 ||
        m_playFBAEndOff > m_playFBAParmsSize - 4) return AnimResult::Done;
    const bool loop = (ev.flags & 1) != 0;
    const std::string fullName = NumberedName(ev.animName, ev.animNumber);
    // Jesli to okresowe odswiezenie zapetlonej animacji i Klient JUZ ja gra -> nie restartujemy!
    if (loop && ReadEnemyFullBodyAnim(refl, origPE, enemy, curName, curRaw, curTime, curRate, curLoop) &&
        curName == fullName) return AnimResult::Done;
    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, enemy, m_clsOLEnemyPawn, 0x800)) return AnimResult::Done;
    const int32_t nameIdx = refl.FindNameIndex(ev.animName);
    if (nameIdx <= 0) return AnimResult::Done;

    uint8_t parms[64]{};
    const ue3::FName fn{ nameIdx, std::max(ev.animNumber, 0) };
    std::memcpy(parms + m_playFBANameOff, &fn, sizeof(ue3::FName));
    const float rate = (ev.paramA > 0.05f && ev.paramA <= 4.0f) ? ev.paramA : 1.0f;
    const float blendIn = 0.10f, blendOut = 0.15f, endTime = 0.0f;
    const float startTime = std::clamp(ev.paramB + std::clamp(lateSec, 0.0f, 2.0f) * rate, 0.0f, 30.0f);
    if (m_playFBARateOff >= 0)     std::memcpy(parms + m_playFBARateOff, &rate, 4);
    if (m_playFBABlendInOff >= 0)  std::memcpy(parms + m_playFBABlendInOff, &blendIn, 4);
    if (m_playFBABlendOutOff >= 0) std::memcpy(parms + m_playFBABlendOutOff, &blendOut, 4);
    WriteParamBool(parms, sizeof(parms), refl, m_propPlayFBA_Loop, loop);
    if (m_playFBAStartOff >= 0)    std::memcpy(parms + m_playFBAStartOff, &startTime, 4);
    if (m_playFBAEndOff >= 0)      std::memcpy(parms + m_playFBAEndOff, &endTime, 4);
    tracked->second.lastFullBodyAnim = fullName;
    origPE(enemy, m_fnEnemyPlayFullBody, parms, nullptr);
    return AnimResult::Done;
}

void WorldSync::FlushEnemyAnims(ue3::Reflection& refl, ue3::ProcessEventFn origPE) {
    if (m_pendingEnemyAnims.empty() || !m_enemyClock.Started()) return;
    const auto epoch = m_mapEpoch;
    std::vector<PendingEnemyAnim> pending;
    pending.swap(m_pendingEnemyAnims); // wywolanie gry moze zmienic mape i wyczyscic kolejke
    std::vector<PendingEnemyAnim> kept;
    std::unordered_set<uint32_t>  waiting; // zdarzenia jednego wroga musza zostac w kolejnosci
    for (auto& item : pending) {
        const auto& ev = item.ev;
        const double late = m_enemyClock.RenderTime() - m_enemyClock.TimeOf(ev.timestampMs);
        if (m_worldTime - item.receivedAt > 1.5f) continue;
        if (late < 0.0 || waiting.contains(ev.hostId) ||
            ApplyEnemyAnim(refl, origPE, ev, static_cast<float>(late * 0.001)) == AnimResult::NotReady) {
            waiting.insert(ev.hostId);
            kept.push_back(item);
        }
        if (epoch != m_mapEpoch) return;
    }
    m_pendingEnemyAnims = std::move(kept);
}

void WorldSync::ApplyRemoteAIEvent(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                   bool isHost, ue3::UObject* localHero, const net::PacketAIEvent& ev) {
    if (!origPE || m_postLoadGrace > 0.0f || isHost || !ev.hostId) return;
    const auto epoch = m_mapEpoch;
    switch (ev.kind) {
        case net::AIEventKind::ClientSpawnerNotice:
            return;
        case net::AIEventKind::PlayFullBodyAnim:
        case net::AIEventKind::StopFullBodyAnim:
            if (m_pendingEnemyAnims.size() >= 64) m_pendingEnemyAnims.erase(m_pendingEnemyAnims.begin());
            m_pendingEnemyAnims.push_back({ ev, m_worldTime }); // odtworzy FlushEnemyAnims
            return;
        case net::AIEventKind::EnemyDamageClient: {
            if (isHost || !localHero || !IsActorValidAlive(refl, localHero, nullptr, 0x500)) return;
            if ((m_worldTime - m_lastClientDamageAt) < 1.15f) return;
            if (IsHeroInDeathOrHideLoco(refl, localHero)) return;
            if (!IsComponentValid(refl, m_fnHeroTakeDamage) || m_heroDmgAmtOff < 0 ||
                m_heroDmgAmtOff > m_heroDmgParmsSize - 4 || m_heroDmgParmsSize > 160 ||
                m_heroDmgHitLocOff > m_heroDmgParmsSize - int(sizeof(ue3::FVector)) ||
                m_heroDmgMomOff > m_heroDmgParmsSize - int(sizeof(ue3::FVector)) ||
                m_heroDmgCauserOff > m_heroDmgParmsSize - int(sizeof(ue3::UObject*))) return;

            ue3::FVector heroLoc{};
            if (m_actorLocOff < 0 || !refl.ReadAt(localHero, m_actorLocOff, heroLoc)) return;
            ue3::FVector enemyLoc{ ev.posX, ev.posY, ev.posZ };
            if (!std::isfinite(ev.paramA) || ev.paramA <= 0.f || ev.paramA > 200.f ||
                !std::isfinite(heroLoc.DistSq(enemyLoc)) || heroLoc.DistSq(enemyLoc) > 205.f * 205.f ||
                IsHeroInCinematicLoco(refl, localHero) || m_activeCutscenePull.active) return;
            auto bIt = m_hostIdToClientActor.find(ev.hostId);
            auto remote = m_remoteEnemies.find(ev.hostId);
            if (bIt == m_hostIdToClientActor.end() || remote == m_remoteEnemies.end()) return;
            const auto& rt = remote->second;
            const int activity = net::UnpackBotActivity(rt.botActivity);
            if (!rt.activeInLastSnap || m_worldTime - rt.receivedAt > .35f ||
                (rt.flags & (net::AIF_Dead | net::AIF_Hidden)) || rt.physics == 8 ||
                (activity != m_aiaChase && activity != m_aiaInvestigate) ||
                net::UnpackBotTargetPlayer(rt.botActivity) != AI_TARGET_CLIENT) return;
            ue3::UObject* causer = bIt->second;
            ue3::FVector localEnemy{};
            if (!IsActorValidAlive(refl, causer, m_clsOLEnemyPawn, 0x800) ||
                IsScriptedPawn(refl, causer) || ReadBool(refl, causer, m_propActorHidden) ||
                !refl.ReadAt(causer, m_actorLocOff, localEnemy) || localEnemy.DistSq(heroLoc) > 225.f * 225.f ||
                !HasClearPath(refl, origPE, causer, localEnemy, heroLoc) ||
                !HasClearPath(refl, origPE, causer, enemyLoc, heroLoc) || epoch != m_mapEpoch ||
                !IsActorValidAlive(refl, localHero, nullptr, 0x500)) return;

            int32_t dmg = std::clamp(static_cast<int32_t>(std::lround(ev.paramA)), 15, 120);
            ue3::FVector pushDir{ heroLoc.X - enemyLoc.X, heroLoc.Y - enemyLoc.Y, 40.0f };
            float len = std::hypot(pushDir.X, pushDir.Y);
            if (len > 1.0f) { pushDir.X = (pushDir.X / len) * 280.0f; pushDir.Y = (pushDir.Y / len) * 280.0f; }

            uint8_t parms[160]{};
            std::memcpy(parms + m_heroDmgAmtOff, &dmg, 4);
            if (m_heroDmgHitLocOff >= 0) std::memcpy(parms + m_heroDmgHitLocOff, &heroLoc, sizeof(ue3::FVector));
            if (m_heroDmgMomOff >= 0)    std::memcpy(parms + m_heroDmgMomOff, &pushDir, sizeof(ue3::FVector));
            if (m_heroDmgCauserOff >= 0) std::memcpy(parms + m_heroDmgCauserOff, &causer, sizeof(ue3::UObject*));

            // Autoryzowane wywolanie TakeDamage — przepuszczane przez hook izolacji obrazen!
            m_applyingRemoteEnemyDmg = true;
            origPE(localHero, m_fnHeroTakeDamage, parms, nullptr);
            m_applyingRemoteEnemyDmg = false;

            m_lastClientDamageAt = m_worldTime;
            O2_LOG_INFO("WorldSync: [CLIENT AI] otrzymano autoryzowany cios od wspolnego wroga (hostId=%u, dmg=%d)", ev.hostId, dmg);
            break;
        }
        default: break;
    }
}

// ============================================================================
// 6b. SYNCHRONIZACJA CUTSCENEK / MATINEE (AUTO-DOCIAGANIE PARTNERA DO SCENY — W TYM TRUMNA / POGRZEB!)
// ============================================================================
bool WorldSync::IsHeroInCinematicLoco(ue3::Reflection& refl, ue3::UObject* localHero) const {
    if (!localHero || m_olPawnLocoModeOff < 0 || m_lmCinematic < 0) return false;
    if (!IsActorValidAlive(refl, localHero, nullptr, 0x800)) return false;
    uint8_t lm = 0;
    return refl.ReadAt(localHero, m_olPawnLocoModeOff, lm) && (static_cast<int>(lm) == m_lmCinematic);
}

bool WorldSync::IsHeroInDeathOrHideLoco(ue3::Reflection& refl, ue3::UObject* localHero) const {
    if (!localHero || m_olPawnLocoModeOff < 0) return false;
    if (!IsActorValidAlive(refl, localHero, nullptr, 0x800)) return false;
    uint8_t lm = 0;
    if (!refl.ReadAt(localHero, m_olPawnLocoModeOff, lm)) return false;
    int v = static_cast<int>(lm);
    return (m_lmDeathGrip >= 0 && v == m_lmDeathGrip) ||
           (m_lmHiddenWardrobe >= 0 && v == m_lmHiddenWardrobe) ||
           (m_lmHiddenBarrel >= 0 && v == m_lmHiddenBarrel) ||
           (m_lmHiddenUnderwater >= 0 && v == m_lmHiddenUnderwater) ||
           (m_lmBed >= 0 && v == m_lmBed) ||
           (m_lmLocker >= 0 && v == m_lmLocker);
}

bool WorldSync::IsMatineeStoryCutscene(ue3::Reflection& refl, ue3::UObject* mat) const {
    if (!mat || !IsComponentValid(refl, mat) || !refl.IsReadablePtr(mat, 0x268)) return false;
    if (m_propInterpLooping && ReadBool(refl, mat, m_propInterpLooping, false)) return false;

    // 1. Najbardziej niezawodny znak cutscenki w UE3: Matinee ma sciezke kamery (CameraCuts.Count > 0)!
    if (m_interpCamCutsOff >= 0) {
        ue3::TArray<uint8_t> cuts{};
        if (refl.ReadAt(mat, m_interpCamCutsOff, cuts) && cuts.Count > 0 && cuts.Count < 128) {
            return true;
        }
    }

    // 2. Fallback po nazwie sekwencji / obiektu (np. trumna / pogrzeb / Nick & Laird / cutscenki fabularne)
    std::string full = refl.GetFullName(mat);
    std::string low = full;
    for (char& c : low) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    static const char* kStoryKeys[] = {
        "coffin", "buried", "bury", "cutscene", "cine_", "_cine", "crucifix",
        "capture", "ambush_cine", "nickandlaird", "laird", "knoth", "marta_cine"
    };
    for (const char* kw : kStoryKeys) {
        if (low.find(kw) != std::string::npos) return true;
    }
    return false;
}

ue3::UObject* WorldSync::FindRootSequenceEvent(ue3::Reflection& refl, ue3::UObject* startOp, int32_t* outLinkIdx) const {
    if (outLinkIdx) *outLinkIdx = 0;
    if (!startOp || !m_clsSeqEvent || m_seqOpActivatorOff < 0) return nullptr;
    ue3::UObject* cur = startOp;
    std::unordered_set<ue3::UObject*> visited;
    for (int hop = 0; hop < 20 && cur; ++hop) {
        if (!visited.insert(cur).second) break;
        if (!IsComponentValid(refl, cur)) break;
        if (refl.IsA(cur, m_clsSeqEvent)) {
            if (outLinkIdx && m_seqOpLastOutOff >= 0) {
                int32_t oi = 0;
                if (refl.ReadAt(cur, m_seqOpLastOutOff, oi) && oi >= 0 && oi <= 16) *outLinkIdx = oi;
            }
            return cur;
        }
        ue3::UObject* prevOp = nullptr;
        if (!refl.ReadAt(cur, m_seqOpActivatorOff, prevOp)) break;
        cur = prevOp;
    }
    return nullptr;
}

ue3::UObject* WorldSync::FindRecentlyStartedMatinee(ue3::Reflection& refl,
                                                    ue3::UObject* preferredParentSeq,
                                                    float& outPos,
                                                    bool& outHasDirectorCuts) const {
    outPos = 0.0f;
    outHasDirectorCuts = false;
    if (!m_propInterpPlaying || m_interpPosOff < 0 || m_matinees.empty()) return nullptr;

    ue3::UObject* bestMat = nullptr;
    float bestScore = 1e9f;
    float bestPos   = 0.0f;
    bool  bestDir   = false;

    for (const auto& [h, mat] : m_matinees) {
        if (!IsComponentValid(refl, mat) || !refl.IsReadablePtr(mat, 0x268)) continue;
        if (!ReadBool(refl, mat, m_propInterpPlaying, false)) continue;
        if (m_propInterpLooping && ReadBool(refl, mat, m_propInterpLooping, false)) continue;

        float pos = 0.0f;
        if (!refl.ReadAt(mat, m_interpPosOff, pos)) continue;
        if (pos < 0.0f || pos > 6.5f) continue; // Okno 6.5s (lapie rowniez dluzsze wejscia jak zakopywanie w trumnie!)

        bool hasDir = IsMatineeStoryCutscene(refl, mat);
        float score = pos;
        if (hasDir) score -= 50.0f; // Silna preferencja dla Matinee ze sciezka kamery / cutscenki!
        if (preferredParentSeq && m_seqObjParentOff >= 0) {
            ue3::UObject* pSeq = nullptr;
            if (refl.ReadAt(mat, m_seqObjParentOff, pSeq) && pSeq == preferredParentSeq) {
                score -= 100.0f;
            }
        }
        if (score < bestScore) {
            bestScore = score;
            bestMat   = mat;
            bestPos   = pos;
            bestDir   = hasDir;
        }
    }

    outPos = bestPos;
    outHasDirectorCuts = bestDir;
    return bestMat;
}

bool WorldSync::IsCutsceneSuppressed(uint64_t actionHash, uint64_t rootEvHash, uint64_t matineeHash) const {
    auto check = [&](uint64_t h) {
        if (h == 0) return false;
        auto it = m_cutsceneSuppressUntil.find(h);
        return (it != m_cutsceneSuppressUntil.end() && m_worldTime < it->second);
    };
    return check(actionHash) || check(rootEvHash) || check(matineeHash);
}

void WorldSync::SuppressCutscene(uint64_t actionHash, uint64_t rootEvHash, uint64_t matineeHash, float durationSec) {
    float until = m_worldTime + durationSec;
    std::erase_if(m_cutsceneSuppressUntil, [&](const auto& entry) { return entry.second <= m_worldTime; });
    if (actionHash != 0)  m_cutsceneSuppressUntil[actionHash]  = until;
    if (rootEvHash != 0)  m_cutsceneSuppressUntil[rootEvHash]  = until;
    if (matineeHash != 0) m_cutsceneSuppressUntil[matineeHash] = until;
}

void WorldSync::NotifyLocalSetCinematicMode(ue3::Reflection& refl, ue3::UObject* playerCtrl,
                                            ue3::UObject* localHero, ue3::UObject* cineAction,
                                            bool entered, const ue3::FVector& preHeroPos) {
    if (!entered) return;
    if (!localHero || !IsActorValidAlive(refl, localHero, nullptr, 0x200)) return;
    if (IsTravellingOrLoading(refl, playerCtrl)) return;

    if (m_postLoadGrace > 0.0f) return;
    if (GetCurrentCheckpointName(refl).empty()) return;

    // Wymagamy zywego gracza i wykluczamy animacje smierci / szafek / beczek!
    int32_t hp = 100;
    if (m_pawnHealthOff >= 0) refl.ReadAt(localHero, m_pawnHealthOff, hp);
    if (hp <= 0 || IsHeroInDeathOrHideLoco(refl, localHero)) return;

    // Jesli wlasnie dolaczamy do cutscenki partnera, nie odsylamy echa z powrotem!
    if (m_activeCutscenePull.active) {
        O2_LOG_INFO("WorldSync: [RX CUTSCENE OK] dolaczono naturalnie do cutscenki partnera (%s)",
                    (cineAction && IsComponentValid(refl, cineAction)) ? refl.GetObjectName(cineAction).c_str() : "native/null");
        m_activeCutscenePull.active = false;
        BeginCutsceneAlign(m_activeCutscenePull.ev, m_activeCutscenePull.age);
        return;
    }

    // KRYTYCZNA POPRAWKA: akceptujemy ZAROWNO SeqAct_ToggleCinematicMode, jak i natywne cutscenki gdzie
    // cineAction == nullptr (np. zakopywanie Blake'a w trumnie przez Nicka & Lairda i skryptowe przechwyty!).
    ue3::UObject* validCineAct = nullptr;
    if (cineAction && IsComponentValid(refl, cineAction)) {
        if (!m_clsSeqCineMode || refl.IsA(cineAction, m_clsSeqCineMode)) {
            validCineAct = cineAction;
        }
    }

    // Deduplikacja: OnToggleCinematicMode + SetCinematicMode + EnterCinematicMode
    if (m_pendingCutsceneSend.active) {
        if (validCineAct && !m_pendingCutsceneSend.cineAction) {
            m_pendingCutsceneSend.cineAction     = validCineAct;
            std::string af = refl.GetFullName(validCineAct);
            if (!af.empty()) m_pendingCutsceneSend.cineActionHash = Fnv1a64(af);
        }
        return;
    }

    uint64_t actionHash = 0;
    if (validCineAct) {
        std::string actFull = refl.GetFullName(validCineAct);
        if (!actFull.empty()) actionHash = Fnv1a64(actFull);
    }

    int32_t rootOut = 0;
    ue3::UObject* rootEv = validCineAct ? FindRootSequenceEvent(refl, validCineAct, &rootOut) : nullptr;
    uint64_t rootEvHash = 0;
    if (rootEv) {
        std::string evFull = refl.GetFullName(rootEv);
        if (!evFull.empty()) rootEvHash = Fnv1a64(evFull);
    }

    if (IsCutsceneSuppressed(actionHash, rootEvHash, 0)) return;

    // Odczekamy 0.14s, zeby rownolegly SeqAct_Interp zdazyl ustawic bIsPlaying=true i trafil w ten sam pakiet!
    m_pendingCutsceneSend.active          = true;
    m_pendingCutsceneSend.delay           = 0.14f;
    m_pendingCutsceneSend.cineAction      = validCineAct;
    m_pendingCutsceneSend.rootEvent       = rootEv;
    m_pendingCutsceneSend.matinee         = nullptr;
    m_pendingCutsceneSend.cineActionHash  = actionHash;
    m_pendingCutsceneSend.rootEventHash   = rootEvHash;
    m_pendingCutsceneSend.matineeHash     = 0;
    m_pendingCutsceneSend.rootOutputIdx   = static_cast<int8_t>(rootOut);
    m_pendingCutsceneSend.triggerKind     = validCineAct ? 0 : 2;
    m_pendingCutsceneSend.hasDirectorCuts = false;
    m_pendingCutsceneSend.triggerPos      = preHeroPos;
}

bool WorldSync::ApplyRemoteCutsceneSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        ue3::UObject* playerCtrl, ue3::UObject* localHero,
                                        const net::PacketCutsceneSync& ev, float ageSec) {
    if (!(ev.flags & 1) || !origPE || !playerCtrl || !localHero) return false;
    if (!std::isfinite(ev.posX) || !std::isfinite(ev.posY) || !std::isfinite(ev.posZ) ||
        !std::isfinite(ev.matineePos)) return false;
    if (m_postLoadGrace > 0.0f || IsTravellingOrLoading(refl, playerCtrl)) return false;
    if (!IsActorValidAlive(refl, localHero, nullptr, 0x200)) return false;

    // Jesli juz jestesmy w cutscence (bCinematicMode albo LM_Cinematic), tylko wyciszamy echo i nie przerywamy!
    if (IsPlayerInCinematic(refl, playerCtrl) || IsHeroInCinematicLoco(refl, localHero)) {
        SuppressCutscene(ev.cineActionHash, ev.rootEventHash, ev.matineeHash, 14.0f);
        BeginCutsceneAlign(ev, ageSec);
        return false;
    }

    if (IsCutsceneSuppressed(ev.cineActionHash, ev.rootEventHash, ev.matineeHash)) return false;

    // Zabezpieczenie przed teleportem na wspolrzedne innej mapy (innego PersistentLevel)!
    std::string localCp = GetCurrentCheckpointName(refl);
    if (ev.checkpointName[0] != '\0' && !localCp.empty() &&
        !AreCheckpointsSamePersistentLevel(refl, localCp, std::string(ev.checkpointName))) {
        O2_LOG_INFO("WorldSync: [RX CUTSCENE] pomijam teleport z innego poziomu ('%s' != '%s') - poczekam na MapCheckpointSync",
                    ev.checkpointName, localCp.c_str());
        return false;
    }

    if (std::fabs(ev.posZ - 1985.0f) < 5.0f || (std::fabs(ev.posX) < 1.0f && std::fabs(ev.posY) < 1.0f)) {
        return false;
    }

    SuppressCutscene(ev.cineActionHash, ev.rootEventHash, ev.matineeHash, 14.0f);

    // ETAP 1: Niezawodny teleport lokalnego Blake'a dokladnie w punkt triggera partnera!
    // Najpierw SafeTeleportActor (NoClip + reset predkosci/fizyki), potem kolizyjny SetLocation zeby odpalic TriggerVolume::Touch!
    ue3::FVector targetPos{ ev.posX, ev.posY, ev.posZ + 6.0f };
    // Stan zapisujemy przed teleportem: wejscie w trigger moze od razu wlaczyc cutscenke, a wtedy
    // NotifyLocalSetCinematicMode musi wiedziec, ze to scena partnera i nie odsylac jej z powrotem.
    m_activeCutscenePull        = {};
    m_activeCutscenePull.active = true;
    m_activeCutscenePull.stage  = 1;
    m_activeCutscenePull.timer  = 0.30f;
    m_activeCutscenePull.age    = ageSec;
    m_activeCutscenePull.fires  = ReadEventFires(refl, ev.rootEventHash);
    m_activeCutscenePull.ev     = ev;

    const auto epoch = m_mapEpoch;
    SafeTeleportActor(refl, origPE, localHero, targetPos, true);
    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, localHero, nullptr, 0x200)) return false;
    if (m_activeCutscenePull.active) InvokeSetLocation(refl, origPE, localHero, targetPos, false);
    if (epoch != m_mapEpoch) return false;

    O2_LOG_INFO("WorldSync: [RX CUTSCENE STAGE 1] teleport w trigger (%.0f,%.0f,%.0f) | kind=%u action=0x%llX rootEv=0x%llX(out=%d) matinee=0x%llX(t=%.2f)",
                targetPos.X, targetPos.Y, targetPos.Z, ev.triggerKind,
                static_cast<unsigned long long>(ev.cineActionHash),
                static_cast<unsigned long long>(ev.rootEventHash), static_cast<int>(ev.rootOutputIdx),
                static_cast<unsigned long long>(ev.matineeHash), ev.matineePos);
    return true;
}

void WorldSync::TickCutsceneSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 net::UdpTransport& net, ue3::UObject* playerCtrl,
                                 ue3::UObject* localHero, float deltaTime) {
    bool localInCine = IsPlayerInCinematic(refl, playerCtrl);
    bool localCineLoco = IsHeroInCinematicLoco(refl, localHero);
    bool anyCineNow = localInCine || localCineLoco;
    if (anyCineNow) m_localCineHeldTime += deltaTime;
    else            m_localCineHeldTime = 0.0f;

    if (localInCine != m_wasLocalInCinematic && m_postLoadGrace <= 0.0f && !GetCurrentCheckpointName(refl).empty()) {
        int playingMats = 0;
        if (m_propInterpPlaying) {
            for (const auto& [mh, mObj] : m_matinees) {
                if (IsComponentValid(refl, mObj) && refl.IsReadablePtr(mObj, 0x260) &&
                    ReadBool(refl, mObj, m_propInterpPlaying, false)) {
                    ++playingMats;
                }
            }
        }
        O2_LOG_INFO("WorldSync: [CINE STATE] bCinematicMode=%d cineLoco=%d (prev=%d) playingMat=%d/%zu",
                    localInCine ? 1 : 0, localCineLoco ? 1 : 0, m_wasLocalInCinematic ? 1 : 0,
                    playingMats, m_matinees.size());
    }

    // Zapamietujemy ostatnia normalna pozycje sprzed wejscia w cutscenke
    if (!anyCineNow && localHero && m_actorLocOff >= 0 && IsActorValidAlive(refl, localHero, nullptr, 0x200)) {
        ue3::FVector loc{};
        if (refl.ReadAt(localHero, m_actorLocOff, loc) && std::fabs(loc.Z - 1985.0f) > 5.0f) {
            m_lastPreCinePos    = loc;
            m_hasLastPreCinePos = true;
        }
    }

    bool heroAliveAndFree = (localHero && IsActorValidAlive(refl, localHero, nullptr, 0x200) &&
                             !IsHeroInDeathOrHideLoco(refl, localHero));
    if (heroAliveAndFree && m_pawnHealthOff >= 0) {
        int32_t hp = 100;
        if (refl.ReadAt(localHero, m_pawnHealthOff, hp) && hp <= 0) heroAliveAndFree = false;
    }

    // Sciezka B: bCinematicMode LUB LM_Cinematic zapalilo sie bezposrednio w C++ (np. pogrzeb w trumnie / chwyt bossa!)
    bool cineEnteredEdge = (localInCine && !m_wasLocalInCinematic) || (localCineLoco && !m_wasLocalCineLoco);
    if (cineEnteredEdge && !m_pendingCutsceneSend.active && !m_activeCutscenePull.active &&
        m_postLoadGrace <= 0.0f && m_hasLastPreCinePos && heroAliveAndFree &&
        !GetCurrentCheckpointName(refl).empty()) {
        float matPos = 0.0f;
        bool hasDir = false;
        ue3::UObject* mat = FindRecentlyStartedMatinee(refl, nullptr, matPos, hasDir);
        uint64_t matHash = 0;
        ue3::UObject* rootEv = nullptr;
        int32_t rootOut = 0;
        if (mat) {
            std::string matFull = refl.GetFullName(mat);
            if (!matFull.empty()) matHash = Fnv1a64(matFull);
            rootEv = FindRootSequenceEvent(refl, mat, &rootOut);
        }
        uint64_t rootEvHash = rootEv ? Fnv1a64(refl.GetFullName(rootEv)) : 0;
        if (rootEvHash == 0 && (m_worldTime - m_lastFiredSeqEvTime) < 1.5f) {
            rootEvHash = m_lastFiredSeqEvHash;
            rootOut    = m_lastFiredSeqEvOut;
        }
        if (!IsCutsceneSuppressed(0, rootEvHash, matHash)) {
            m_pendingCutsceneSend.active          = true;
            m_pendingCutsceneSend.delay           = 0.16f;
            m_pendingCutsceneSend.cineAction      = nullptr;
            m_pendingCutsceneSend.rootEvent       = rootEv;
            m_pendingCutsceneSend.matinee         = mat;
            m_pendingCutsceneSend.cineActionHash  = 0;
            m_pendingCutsceneSend.rootEventHash   = rootEvHash;
            m_pendingCutsceneSend.matineeHash     = matHash;
            m_pendingCutsceneSend.rootOutputIdx   = static_cast<int8_t>(rootOut);
            m_pendingCutsceneSend.triggerKind     = 2;
            m_pendingCutsceneSend.hasDirectorCuts = hasDir;
            m_pendingCutsceneSend.triggerPos      = m_lastPreCinePos;
        }
    }

    // Sciezka C: wykrycie fabularnego Matinee ze sciezka kamery (CameraCuts > 0 lub coffin/buried/cutscene)
    // nawet zanim bCinematicMode zdazy sie przelaczyc!
    if (!m_pendingCutsceneSend.active && !m_activeCutscenePull.active &&
        m_postLoadGrace <= 0.0f && m_hasLastPreCinePos && heroAliveAndFree &&
        !GetCurrentCheckpointName(refl).empty() && m_propInterpPlaying) {
        for (auto& kv : m_trackedMatinees) {
            auto& tm = kv.second;
            if (!IsComponentValid(refl, tm.obj)) continue;
            bool playing = ReadBool(refl, tm.obj, m_propInterpPlaying, false);
            if (playing && !tm.wasPlaying && m_worldTime >= tm.suppressUntil && IsMatineeStoryCutscene(refl, tm.obj)) {
                tm.wasPlaying = true;
                tm.suppressUntil = m_worldTime + 12.0f;
                int32_t rootOut = 0;
                ue3::UObject* rootEv = FindRootSequenceEvent(refl, tm.obj, &rootOut);
                uint64_t rootEvHash = rootEv ? Fnv1a64(refl.GetFullName(rootEv)) : 0;
                if (rootEvHash == 0 && (m_worldTime - m_lastFiredSeqEvTime) < 1.5f) {
                    rootEvHash = m_lastFiredSeqEvHash;
                    rootOut    = m_lastFiredSeqEvOut;
                }
                if (!IsCutsceneSuppressed(0, rootEvHash, tm.hash)) {
                    m_pendingCutsceneSend.active          = true;
                    m_pendingCutsceneSend.delay           = 0.12f;
                    m_pendingCutsceneSend.cineAction      = nullptr;
                    m_pendingCutsceneSend.rootEvent       = rootEv;
                    m_pendingCutsceneSend.matinee         = tm.obj;
                    m_pendingCutsceneSend.cineActionHash  = 0;
                    m_pendingCutsceneSend.rootEventHash   = rootEvHash;
                    m_pendingCutsceneSend.matineeHash     = tm.hash;
                    m_pendingCutsceneSend.rootOutputIdx   = static_cast<int8_t>(rootOut);
                    m_pendingCutsceneSend.triggerKind     = 1;
                    m_pendingCutsceneSend.hasDirectorCuts = true;
                    m_pendingCutsceneSend.triggerPos      = m_lastPreCinePos;
                    O2_LOG_INFO("WorldSync: [DETECT STORY MATINEE] %s (0x%llX) -> kolejkuje synchronizacje cutscenki!",
                                refl.GetObjectName(tm.obj).c_str(), static_cast<unsigned long long>(tm.hash));
                    break;
                }
            }
        }
    }

    m_wasLocalInCinematic = localInCine;
    m_wasLocalCineLoco    = localCineLoco;

    // 1. Wysylka odroczonego pakietu CutsceneSync po wykryciu cutscenki u nas
    if (m_pendingCutsceneSend.active) {
        m_pendingCutsceneSend.delay -= deltaTime;
        if (m_pendingCutsceneSend.delay <= 0.0f) {
            auto ps = m_pendingCutsceneSend;
            m_pendingCutsceneSend.active = false;

            bool matPlaying = (ps.matinee && IsComponentValid(refl, ps.matinee) &&
                               m_propInterpPlaying && ReadBool(refl, ps.matinee, m_propInterpPlaying, false));
            if ((anyCineNow || matPlaying) && heroAliveAndFree) {
                ue3::UObject* prefParent = nullptr;
                if (ps.cineAction && IsComponentValid(refl, ps.cineAction) && m_seqObjParentOff >= 0) {
                    refl.ReadAt(ps.cineAction, m_seqObjParentOff, prefParent);
                }
                float matPos = 0.0f;
                bool hasDir = ps.hasDirectorCuts;
                ue3::UObject* mat = ps.matinee;
                if (!mat || !IsComponentValid(refl, mat)) {
                    mat = FindRecentlyStartedMatinee(refl, prefParent, matPos, hasDir);
                } else {
                    if (m_interpPosOff >= 0) refl.ReadAt(mat, m_interpPosOff, matPos);
                    if (!hasDir) hasDir = IsMatineeStoryCutscene(refl, mat);
                }

                uint64_t matHash = ps.matineeHash;
                if (mat && matHash == 0) {
                    std::string mf = refl.GetFullName(mat);
                    if (!mf.empty()) matHash = Fnv1a64(mf);
                }
                int32_t rootOut = ps.rootOutputIdx;
                if (ps.rootEventHash == 0 && mat) {
                    if (auto* rev = FindRootSequenceEvent(refl, mat, &rootOut)) {
                        std::string rf = refl.GetFullName(rev);
                        if (!rf.empty()) ps.rootEventHash = Fnv1a64(rf);
                    }
                }
                if (ps.rootEventHash == 0 && (m_worldTime - m_lastFiredSeqEvTime) < 2.0f) {
                    ps.rootEventHash = m_lastFiredSeqEvHash;
                    rootOut          = m_lastFiredSeqEvOut;
                }

                // Zabezpieczenie przed falszywym alarmem (np. chwilowy skok bez Matinee/Akcji/Zdarzenia):
                // Jesli brak hash'y, wymagamy co najmniej 0.25s ciaglego bCinematicMode/LM_Cinematic!
                bool hasConcreteTarget = (ps.cineActionHash != 0 || ps.rootEventHash != 0 || matHash != 0);
                if (!hasConcreteTarget && m_localCineHeldTime < 0.25f) {
                    // Przedluzamy delikatnie sprawdzenie o 0.15s
                    m_pendingCutsceneSend        = ps;
                    m_pendingCutsceneSend.active = true;
                    m_pendingCutsceneSend.delay  = 0.15f;
                } else if (!IsCutsceneSuppressed(ps.cineActionHash, ps.rootEventHash, matHash)) {
                    SuppressCutscene(ps.cineActionHash, ps.rootEventHash, matHash, 12.0f);

                    net::PacketCutsceneSync pkt{};
                    pkt.cineActionHash = ps.cineActionHash;
                    pkt.rootEventHash  = ps.rootEventHash;
                    pkt.matineeHash    = matHash;
                    pkt.posX           = ps.triggerPos.X;
                    pkt.posY           = ps.triggerPos.Y;
                    pkt.posZ           = ps.triggerPos.Z;
                    pkt.matineePos     = matPos;
                    pkt.flags          = static_cast<uint8_t>(1U | (hasDir ? 2U : 0U));
                    pkt.rootOutputIdx  = static_cast<int8_t>(std::clamp(rootOut, 0, 16));
                    pkt.triggerKind    = ps.triggerKind;
                    std::string cp = GetCurrentCheckpointName(refl);
                    if (!cp.empty()) std::strncpy(pkt.checkpointName, cp.c_str(), sizeof(pkt.checkpointName) - 1);

                    net.QueueReliable(net::PacketType::CutsceneSync, &pkt, sizeof(pkt));
                    O2_LOG_INFO("WorldSync: [TX CUTSCENE] kind=%u dir=%d action=0x%llX rootEv=0x%llX(out=%d) matinee=0x%llX(t=%.2f) pos=(%.0f,%.0f,%.0f) cp='%s'",
                                pkt.triggerKind, hasDir ? 1 : 0,
                                static_cast<unsigned long long>(pkt.cineActionHash),
                                static_cast<unsigned long long>(pkt.rootEventHash), static_cast<int>(pkt.rootOutputIdx),
                                static_cast<unsigned long long>(pkt.matineeHash), pkt.matineePos,
                                pkt.posX, pkt.posY, pkt.posZ, pkt.checkpointName);
                }
            }
        }
    }

    const float halfRtt = std::clamp(static_cast<float>(net.RttMs()), 0.0f, 600.0f) * 0.0005f;
    const auto alignEpoch = m_mapEpoch;
    TickCutsceneAlign(refl, origPE, halfRtt, deltaTime);
    if (alignEpoch != m_mapEpoch) return;

    // 2. Obsluga 4-etapowego dociagania nas do cutscenki partnera (Teleport -> CheckActivate -> ForceActivateOutput -> Matinee+Director+CineAction!)
    if (m_activeCutscenePull.active) {
        m_activeCutscenePull.age += deltaTime;
        // Scena partnera gra dalej, kiedy my dolaczamy, wiec celem jest jej biezacy czas, a nie czas z pakietu.
        const float partnerPos = m_activeCutscenePull.ev.matineePos + m_activeCutscenePull.age + halfRtt;
        if (anyCineNow) {
            BeginCutsceneAlign(m_activeCutscenePull.ev, m_activeCutscenePull.age);
            O2_LOG_INFO("WorldSync: [RX CUTSCENE OK] bCinematicMode/LM_Cinematic aktywne (etap=%u) - ogladamy wspolnie!",
                        static_cast<unsigned>(m_activeCutscenePull.stage));
            m_activeCutscenePull.active = false;
            return;
        }
        if (m_activeCutscenePull.ev.matineeHash != 0 && m_propInterpPlaying) {
            auto mIt = m_matinees.find(m_activeCutscenePull.ev.matineeHash);
            if (mIt != m_matinees.end() && IsComponentValid(refl, mIt->second) &&
                ReadBool(refl, mIt->second, m_propInterpPlaying, false)) {
                InvokeMatineeDirectorSync(origPE, mIt->second, playerCtrl, partnerPos);
                O2_LOG_INFO("WorldSync: [RX CUTSCENE OK] Matinee 0x%llX juz gra lokalnie!",
                            static_cast<unsigned long long>(m_activeCutscenePull.ev.matineeHash));
                m_activeCutscenePull.active = false;
                return;
            }
        }

        m_activeCutscenePull.timer -= deltaTime;
        if (m_activeCutscenePull.timer > 0.0f) return;

        const auto ev = m_activeCutscenePull.ev;
        const auto epoch = m_mapEpoch;

        // Teleport w trigger albo CheckActivate juz uruchomil zdarzenie. Drugie uruchomienie powtorzyloby
        // caly skrypt sceny, wiec dajemy mu czas (moze miec wlasne opoznienie), zanim siegniemy po Matinee.
        if (m_activeCutscenePull.stage < 3 && m_activeCutscenePull.fires >= 0 &&
            ReadEventFires(refl, ev.rootEventHash) > m_activeCutscenePull.fires) {
            O2_LOG_INFO("WorldSync: [RX CUTSCENE] zdarzenie 0x%llX juz sie uruchomilo (etap=%u) - czekam na scene",
                        static_cast<unsigned long long>(ev.rootEventHash),
                        static_cast<unsigned>(m_activeCutscenePull.stage));
            m_activeCutscenePull.stage = 3;
            m_activeCutscenePull.timer = 1.4f;
            return;
        }

        if (m_activeCutscenePull.stage == 1) {
            // ETAP 2: CheckActivate na rootEvent (zachowuje Instigator=localHero)
            m_activeCutscenePull.stage = 2;
            m_activeCutscenePull.timer = 0.26f;

            if (ev.rootEventHash != 0 && origPE && m_fnSeqEvCheckAct && m_evCheckParmsSize <= 96 && localHero) {
                auto it = m_seqEvents.find(ev.rootEventHash);
                if (it == m_seqEvents.end() || !IsComponentValid(refl, it->second)) {
                    TryOnDemandRescan(refl);
                    it = m_seqEvents.find(ev.rootEventHash);
                }
                if (it != m_seqEvents.end() && IsComponentValid(refl, it->second) && refl.IsReadablePtr(it->second, 0x170)) {
                    ue3::UObject* seqEv = it->second;
                    bool enabled = m_propSeqEvEnabled ? ReadBool(refl, seqEv, m_propSeqEvEnabled, true) : true;
                    int32_t trigCnt = 0, maxTrig = 0;
                    if (m_seqEvTrigCountOff >= 0) refl.ReadAt(seqEv, m_seqEvTrigCountOff, trigCnt);
                    if (m_seqEvMaxTrigOff >= 0)   refl.ReadAt(seqEv, m_seqEvMaxTrigOff, maxTrig);

                    if (enabled && (maxTrig == 0 || trigCnt < maxTrig)) {
                        ue3::UObject* origActor = nullptr;
                        if (m_seqEvOriginatorOff >= 0) {
                            refl.ReadAt(seqEv, m_seqEvOriginatorOff, origActor);
                            if (origActor && !IsActorValidAlive(refl, origActor, nullptr, 0x100)) origActor = nullptr;
                        }
                        if (!origActor) origActor = localHero;

                        uint8_t parms[96]{};
                        if (m_evCheckOrigOff >= 0) std::memcpy(parms + m_evCheckOrigOff, &origActor, sizeof(ue3::UObject*));
                        if (m_evCheckInstOff >= 0) std::memcpy(parms + m_evCheckInstOff, &localHero, sizeof(ue3::UObject*));
                        WriteParamBool(parms, sizeof(parms), refl, m_propEvCheckTest, false);
                        WriteParamBool(parms, sizeof(parms), refl, m_propEvCheckPushTop, false);
                        const auto name = refl.GetObjectName(seqEv);
                        origPE(seqEv, m_fnSeqEvCheckAct, parms, nullptr);

                        O2_LOG_INFO("WorldSync: [RX CUTSCENE STAGE 2] CheckActivate na %s (hash=0x%llX)",
                                    name.c_str(),
                                    static_cast<unsigned long long>(ev.rootEventHash));
                        return;
                    }
                }
            }
            // Jesli nie bylo rootEventu do CheckActivate, przechodzimy od razu dalej bez czekania
            m_activeCutscenePull.timer = 0.0f;
        }

        if (m_activeCutscenePull.stage == 2) {
            // ETAP 3: ForceActivateOutput na rootEvent (omija MaxTriggerCount / brak dotyku wroga / Originator!)
            m_activeCutscenePull.stage = 3;
            m_activeCutscenePull.timer = 0.26f;

            if (ev.rootEventHash != 0 && origPE && m_fnSeqForceActOutput && m_seqForceOutIdxOff >= 0 && m_seqForceOutParmsSize <= 32) {
                auto it = m_seqEvents.find(ev.rootEventHash);
                const int32_t outIdx = std::max<int32_t>(0, ev.rootOutputIdx);
                if (it != m_seqEvents.end() && IsComponentValid(refl, it->second) &&
                    HasSequenceLink(refl, it->second, m_outputLinksOff, outIdx)) {
                    uint8_t parms[32]{};
                    std::memcpy(parms + m_seqForceOutIdxOff, &outIdx, 4);
                    const auto name = refl.GetObjectName(it->second);
                    origPE(it->second, m_fnSeqForceActOutput, parms, nullptr);
                    O2_LOG_INFO("WorldSync: [RX CUTSCENE STAGE 3] ForceActivateOutput(%d) na %s (0x%llX)",
                                outIdx, name.c_str(),
                                static_cast<unsigned long long>(ev.rootEventHash));
                    return;
                }
            }
            m_activeCutscenePull.timer = 0.0f;
        }

        // ETAP 4: Bezposrednia aktywacja Matinee (SeqAct_Interp) + AddPlayerToDirectorTracks + SetPosition + CineAction!
        {
            m_activeCutscenePull.active = false;
            if (origPE && m_fnSeqForceActInput && m_seqForceIdxOff >= 0 && m_seqForceParmsSize <= 32) {
                auto activateNode = [&](std::unordered_map<uint64_t, ue3::UObject*>& map, uint64_t h, const char* tag) -> ue3::UObject* {
                    if (h == 0) return nullptr;
                    auto it = map.find(h);
                    if (it == map.end() || !IsComponentValid(refl, it->second)) {
                        TryOnDemandRescan(refl);
                        it = map.find(h);
                    }
                    if (it == map.end() || !IsComponentValid(refl, it->second)) return nullptr;
                    if (tag[0] == 'M' && m_propInterpPlaying && ReadBool(refl, it->second, m_propInterpPlaying, false)) {
                        return it->second;
                    }
                    uint8_t parms[32]{};
                    int32_t idx = 0;
                    std::memcpy(parms + m_seqForceIdxOff, &idx, 4);
                    auto* node = it->second;
                    if (!HasSequenceLink(refl, node, m_inputLinksOff, idx)) return nullptr;
                    origPE(node, m_fnSeqForceActInput, parms, nullptr);
                    if (epoch != m_mapEpoch || !IsComponentValid(refl, node)) return nullptr;
                    O2_LOG_INFO("WorldSync: [RX CUTSCENE STAGE 4] ForceActivateInput(0) na %s %s (0x%llX)",
                                tag, refl.GetObjectName(node).c_str(), static_cast<unsigned long long>(h));
                    return node;
                };

                ue3::UObject* matObj = activateNode(m_matinees, ev.matineeHash, "Matinee");
                if (matObj) {
                    InvokeMatineeDirectorSync(origPE, matObj, playerCtrl, partnerPos);
                }
                if (epoch != m_mapEpoch) return;
                if (!IsPlayerInCinematic(refl, playerCtrl) && ev.cineActionHash != 0) {
                    activateNode(m_cineActions, ev.cineActionHash, "CineAction");
                }
            }
        }
    }
}

// ============================================================================
// 6c. DWUKIERUNKOWA SYNCHRONIZACJA NAPISOW DIALOGOWYCH I CELOW (OLHUD, UTF-8)
// ============================================================================
std::string WorldSync::ReadFStringUtf8(const ue3::Reflection& refl, const ue3::FString& fs, size_t maxBytes) {
    if (!fs.Data || fs.Count <= 1 || fs.Count > 1024) return {};
    size_t wcharCount = static_cast<size_t>(fs.Count - 1);
    if (!refl.IsReadablePtr(fs.Data, static_cast<size_t>(fs.Count) * sizeof(wchar_t))) return {};

    std::string out;
    out.reserve(std::min(maxBytes, wcharCount * 2));
    for (size_t i = 0; i < wcharCount; ++i) {
        uint32_t cp = static_cast<uint16_t>(fs.Data[i]);
        if (cp == 0) break;
        if (cp >= 0xD800 && cp <= 0xDBFF && (i + 1) < wcharCount) {
            uint32_t low = static_cast<uint16_t>(fs.Data[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                ++i;
            }
        }
        char enc[4];
        size_t encLen = 0;
        if (cp < 0x80) {
            enc[0] = static_cast<char>(cp);
            encLen = 1;
        } else if (cp < 0x800) {
            enc[0] = static_cast<char>(0xC0 | (cp >> 6));
            enc[1] = static_cast<char>(0x80 | (cp & 0x3F));
            encLen = 2;
        } else if (cp < 0x10000) {
            enc[0] = static_cast<char>(0xE0 | (cp >> 12));
            enc[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            enc[2] = static_cast<char>(0x80 | (cp & 0x3F));
            encLen = 3;
        } else {
            enc[0] = static_cast<char>(0xF0 | (cp >> 18));
            enc[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            enc[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            enc[3] = static_cast<char>(0x80 | (cp & 0x3F));
            encLen = 4;
        }
        if (out.size() + encLen > maxBytes) break;
        out.append(enc, encLen);
    }

    // Jesli napis zawiera wylacznie biale znaki, traktujemy go jako pusty
    bool hasNonSpace = false;
    for (unsigned char c : out) {
        if (c > ' ') { hasNonSpace = true; break; }
    }
    return hasNonSpace ? out : std::string{};
}

ue3::UObject* WorldSync::GetLocalOLHud(ue3::Reflection& refl, ue3::UObject* playerCtrl) const {
    if (!playerCtrl || m_pcMyHudOff < 0 || !IsActorValidAlive(refl, playerCtrl, nullptr, 0x500)) return nullptr;
    ue3::UObject* hud = nullptr;
    if (!refl.ReadAt(playerCtrl, m_pcMyHudOff, hud) || !hud) return nullptr;
    if (!IsActorValidAlive(refl, hud, m_clsOLHUD, 0x8E0)) return nullptr;
    return hud;
}

WorldSync::HudQuery WorldSync::ResolveHudQuery(ue3::Reflection& refl, const char* path) {
    HudQuery query{};
    query.fn = refl.FindFunction(path);
    if (!query.fn) return query;
    auto* result    = refl.FindProperty(query.fn, "ReturnValue");
    query.resultOff = result ? refl.GetPropertyOffset(result) : -1;
    query.mask      = result ? refl.GetBoolPropertyBitMask(result) : 0;
    query.parmsSize = refl.GetFunctionParmsSize(query.fn);
    return query;
}

bool WorldSync::AskHud(ue3::ProcessEventFn origPE, ue3::UObject* hud, const HudQuery& query) {
    if (!query.fn || query.resultOff < 0 || query.parmsSize > 32 || query.resultOff > query.parmsSize - 4) return false;
    alignas(8) uint8_t args[32]{};
    origPE(hud, query.fn, args, nullptr);
    uint32_t result = 0;
    std::memcpy(&result, args + query.resultOff, sizeof(result));
    return query.mask ? (result & query.mask) != 0 : result != 0;
}

bool WorldSync::IsGameMenuOpen(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* playerCtrl) const {
    auto* hud = origPE && m_clsOLHUD ? GetLocalOLHud(refl, playerCtrl) : nullptr;
    return hud && (AskHud(origPE, hud, m_isMainMenu) || AskHud(origPE, hud, m_isPauseMenu));
}

WorldSync::HudLayers WorldSync::QueryHudLayers(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                               ue3::UObject* playerCtrl) const {
    HudLayers state{};
    if (!origPE || !m_clsOLHUD) return state;
    auto* hud = GetLocalOLHud(refl, playerCtrl);
    if (!hud) return state;
    state.menu = AskHud(origPE, hud, m_isMenuOpen);
    state.subtitles = !state.menu && ReadBool(refl, hud, m_propHudShowSubs, true) &&
                      (hud == m_remoteSubHud || m_localSubOwned || HasSubtitleQueue(refl, hud) ||
                       InvokeHudShowingSubtitle(origPE, hud));
    return state;
}

void WorldSync::ClearRemoteSubtitle() {
    m_remoteSubHud = nullptr;
    m_remoteSubHash = 0;
    m_remoteSubTtl = m_remoteSubMinTime = 0.f;
}

void WorldSync::ResetSubtitleSync() {
    ClearRemoteSubtitle();
    m_applyingRemoteSub = false;
    m_localSubOwned = false;
    m_localSubMissingTime = m_subPollTimer = m_localSubKeepAlive = 0.f;
    m_lastSentSubHash = m_lastSentObjHash = 0;
    m_subSuppressUntil.clear();
    m_objSuppressUntil.clear();
}

bool WorldSync::HasSubtitleQueue(ue3::Reflection& refl, ue3::UObject* hud) const {
    ue3::TArray<uint8_t> queue{};
    return hud && m_hudSubQueueOff >= 0 && refl.ReadAt(hud, m_hudSubQueueOff, queue) &&
           queue.Count > 0 && queue.Count <= 256;
}

bool WorldSync::ShouldBlockLocalHideSubtitle(ue3::UObject* hud) const {
    if (!hud || hud != m_remoteSubHud || m_applyingRemoteSub || m_localSubOwned || m_remoteSubTtl <= 0.f)
        return false;
    auto& refl = ue3::Reflection::Get();
    return ReadBool(refl, hud, m_propHudShowSubs, true) && !HasSubtitleQueue(refl, hud);
}

bool WorldSync::InvokeHudShowingSubtitle(ue3::ProcessEventFn origPE, ue3::UObject* hud) const {
    if (!hud || !origPE || !m_fnHudShowingSub || m_showingSubRetOff < 0 || m_showingSubParmsSize > 32 ||
        m_showingSubRetOff > m_showingSubParmsSize - 4) return false;
    uint8_t parms[32]{};
    origPE(hud, m_fnHudShowingSub, parms, nullptr);
    uint32_t ret = 0;
    std::memcpy(&ret, parms + m_showingSubRetOff, 4);
    return (ret != 0);
}

bool WorldSync::InvokeHudShowSubtitle(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                      ue3::UObject* hud, const std::string& textUtf8) {
    if (!hud || !origPE || !m_fnHudShowSubtitle || m_showSubStrOff < 0 || m_showSubParmsSize > 64 ||
        m_showSubStrOff > m_showSubParmsSize - int(sizeof(ue3::FString)) || textUtf8.empty() ||
        !ReadBool(refl, hud, m_propHudShowSubs, true)) return false;

    uint8_t parms[64]{};
    ue3::FStringView view(textUtf8);
    std::memcpy(parms + m_showSubStrOff, &view.ue, sizeof(ue3::FString));

    m_applyingRemoteSub = true;
    origPE(hud, m_fnHudShowSubtitle, parms, nullptr);
    m_applyingRemoteSub = false;
    return true;
}

void WorldSync::InvokeHudHideSubtitle(ue3::ProcessEventFn origPE, ue3::UObject* hud) {
    if (!hud || !origPE || !m_fnHudHideSubtitle) return;
    uint8_t parms[32]{};
    m_applyingRemoteSub = true;
    origPE(hud, m_fnHudHideSubtitle, parms, nullptr);
    m_applyingRemoteSub = false;
}

void WorldSync::InvokeHudShowObjective(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                       ue3::UObject* hud, const std::string& textUtf8) {
    if (!hud || !origPE || !m_fnHudShowObjective || m_showObjStrOff < 0 || m_showObjParmsSize > 64 ||
        m_showObjStrOff > m_showObjParmsSize - int(sizeof(ue3::FString))) return;
    if (textUtf8.empty()) return;

    uint8_t parms[64]{};
    ue3::FStringView view(textUtf8);
    std::memcpy(parms + m_showObjStrOff, &view.ue, sizeof(ue3::FString));

    m_applyingRemoteSub = true;
    origPE(hud, m_fnHudShowObjective, parms, nullptr);
    m_applyingRemoteSub = false;
}

void WorldSync::NotifyLocalSubtitleEvent(ue3::Reflection& refl, net::UdpTransport& net,
                                         bool show, const std::string& textUtf8) {
    if (m_applyingRemoteSub || !net.IsConnected()) return;
    if (GetCurrentCheckpointName(refl).empty()) return;

    if (show) {
        if (textUtf8.empty()) return;
        uint32_t h = Fnv1a32(textUtf8);
        // A genuine local Show takes ownership even when the partner said the
        // same line first. Hide events for that remote line cannot erase it.
        const bool sameRemote = m_remoteSubHud && h == m_remoteSubHash;
        ClearRemoteSubtitle();
        m_localSubMissingTime = 0.f;
        if (m_localSubOwned && h == m_lastSentSubHash) return;
        m_localSubOwned = true;
        m_localSubKeepAlive = 3.f;
        m_lastSentSubHash = h;
        m_subSuppressUntil[h] = m_worldTime + .45f;
        if (sameRemote) return;

        net::PacketSubtitleSync pkt{};
        pkt.kind     = static_cast<uint8_t>(net::SubtitleSyncKind::Subtitle);
        pkt.action   = 1;
        pkt.textHash = h;
        pkt.duration = 7.5f;
        std::strncpy(pkt.textUtf8, textUtf8.c_str(), sizeof(pkt.textUtf8) - 1);
        net.QueueReliable(net::PacketType::SubtitleSync, &pkt, sizeof(pkt));

        O2_LOG_INFO("WorldSync: [TX SUBTITLE] hash=0x%08X len=%zu '%.*s'",
                    h, textUtf8.size(), 96, pkt.textUtf8);
    } else {
        if (!m_localSubOwned) return;
        uint32_t prevH    = m_lastSentSubHash;
        m_subSuppressUntil[prevH] = m_worldTime + .45f;
        m_localSubMissingTime = 0.f;
        m_localSubOwned   = false;
        m_lastSentSubHash = 0;

        net::PacketSubtitleSync pkt{};
        pkt.kind     = static_cast<uint8_t>(net::SubtitleSyncKind::Subtitle);
        pkt.action   = 0;
        pkt.textHash = prevH;
        pkt.duration = 0.0f;
        net.QueueReliable(net::PacketType::SubtitleSync, &pkt, sizeof(pkt));

        O2_LOG_INFO("WorldSync: [TX SUBTITLE HIDE] hash=0x%08X", prevH);
    }
}

void WorldSync::NotifyLocalObjectiveEvent(ue3::Reflection& refl, net::UdpTransport& net,
                                          const std::string& textUtf8) {
    if (m_applyingRemoteSub || !net.IsConnected() || textUtf8.empty()) return;
    if (GetCurrentCheckpointName(refl).empty()) return;

    uint32_t h = Fnv1a32(textUtf8);
    auto it = m_objSuppressUntil.find(h);
    if (it != m_objSuppressUntil.end() && m_worldTime < it->second) return;
    if (h == m_lastSentObjHash) return;

    m_lastSentObjHash     = h;
    m_objSuppressUntil[h] = m_worldTime + 10.0f;

    net::PacketSubtitleSync pkt{};
    pkt.kind     = static_cast<uint8_t>(net::SubtitleSyncKind::Objective);
    pkt.action   = 1;
    pkt.textHash = h;
    pkt.duration = 6.0f;
    std::strncpy(pkt.textUtf8, textUtf8.c_str(), sizeof(pkt.textUtf8) - 1);
    net.QueueReliable(net::PacketType::SubtitleSync, &pkt, sizeof(pkt));

    O2_LOG_INFO("WorldSync: [TX OBJECTIVE] hash=0x%08X '%.*s'", h, 96, pkt.textUtf8);
}

void WorldSync::ApplyRemoteSubtitleSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        ue3::UObject* playerCtrl, const net::PacketSubtitleSync& ev) {
    if (!origPE || !playerCtrl || IsTravellingOrLoading(refl, playerCtrl)) return;
    if (GetCurrentCheckpointName(refl).empty()) return;

    ue3::UObject* hud = GetLocalOLHud(refl, playerCtrl);
    if (!hud) return;

    auto kind = static_cast<net::SubtitleSyncKind>(ev.kind);
    if (kind == net::SubtitleSyncKind::Subtitle) {
        if (ev.action == 0) {
            // Ordered show and hide can arrive in the same network batch.
            if (m_remoteSubHud == hud && ev.textHash == m_remoteSubHash)
                m_remoteSubTtl = std::min(m_remoteSubTtl, m_remoteSubMinTime);
            return;
        }
        if (!std::isfinite(ev.duration)) return;
        if (ev.action == 2) {
            // The partner still sees this line. Never start a new one here: it may already be over locally.
            if (m_remoteSubHud == hud && ev.textHash == m_remoteSubHash)
                m_remoteSubTtl = std::max(m_remoteSubTtl, std::clamp(ev.duration, 1.f, 10.f));
            return;
        }
        if (ev.action != 1 || !ev.textUtf8[0]) return;
        std::string txt(ev.textUtf8, strnlen(ev.textUtf8, sizeof(ev.textUtf8)));
        const uint32_t h = Fnv1a32(txt);
        if (ev.textHash && ev.textHash != h) return;
        if (m_localSubOwned || HasSubtitleQueue(refl, hud)) return;
        if (m_remoteSubHud == hud && m_remoteSubHash == h) return;
        if (auto it = m_subSuppressUntil.find(h); it != m_subSuppressUntil.end() && it->second > m_worldTime)
            return;
        if (m_remoteSubHud != hud && InvokeHudShowingSubtitle(origPE, hud)) return;
        if (!InvokeHudShowSubtitle(refl, origPE, hud, txt)) return;
        m_remoteSubHud = hud;
        m_remoteSubHash = h;
        m_remoteSubTtl = std::clamp(ev.duration, 1.f, 10.f);
        m_remoteSubMinTime = .65f;
        m_subSuppressUntil[h] = m_worldTime + .45f;
    } else if (kind == net::SubtitleSyncKind::Objective && ev.action == 1 && ev.textUtf8[0] != '\0') {
        std::string txt(ev.textUtf8, strnlen(ev.textUtf8, sizeof(ev.textUtf8)));
        uint32_t h = (ev.textHash != 0) ? ev.textHash : Fnv1a32(txt);
        m_objSuppressUntil[h] = m_worldTime + 12.0f;
        if (h == m_lastSentObjHash) return;

        m_lastSentObjHash = h;
        InvokeHudShowObjective(refl, origPE, hud, txt);
        O2_LOG_INFO("WorldSync: [RX OBJECTIVE] hash=0x%08X '%.*s'", h, 96, txt.c_str());
    }
}

void WorldSync::TickSubtitleSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 net::UdpTransport& net, ue3::UObject* playerCtrl, float deltaTime) {
    ue3::UObject* hud = GetLocalOLHud(refl, playerCtrl);
    if (!hud) {
        ClearRemoteSubtitle();
        return;
    }

    const bool queued = HasSubtitleQueue(refl, hud);
    if (m_remoteSubHud) {
        if (m_remoteSubHud != hud || m_localSubOwned || queued) {
            ClearRemoteSubtitle();
        } else {
            m_remoteSubMinTime = std::max(0.f, m_remoteSubMinTime - deltaTime);
            m_remoteSubTtl -= deltaTime;
            if (m_remoteSubTtl <= 0.f || !ReadBool(refl, hud, m_propHudShowSubs, true)) {
                m_subSuppressUntil[m_remoteSubHash] = m_worldTime + .45f;
                ClearRemoteSubtitle();
                InvokeHudHideSubtitle(origPE, hud);
            }
        }
    }

    // The TTL only guards against a lost partner. Lines longer than it would vanish too early.
    if (m_localSubOwned && (m_localSubKeepAlive -= deltaTime) <= 0.f) {
        m_localSubKeepAlive = 3.f;
        net::PacketSubtitleSync pkt{};
        pkt.kind     = static_cast<uint8_t>(net::SubtitleSyncKind::Subtitle);
        pkt.action   = 2;
        pkt.textHash = m_lastSentSubHash;
        pkt.duration = 7.5f;
        net.QueueReliable(net::PacketType::SubtitleSync, &pkt, sizeof(pkt));
    }

    m_subPollTimer -= deltaTime;
    if (m_subPollTimer > 0.f) return;
    m_subPollTimer = .06f;
    const auto expired = [&](const auto& entry) { return entry.second <= m_worldTime; };
    std::erase_if(m_subSuppressUntil, expired);
    std::erase_if(m_objSuppressUntil, expired);
    if (GetCurrentCheckpointName(refl).empty()) return;

    bool hudShowing = InvokeHudShowingSubtitle(origPE, hud);
    std::string curSub;
    if (hudShowing || queued) {
        if (m_hudSubStrOff >= 0) {
            ue3::FString fs{};
            if (refl.ReadAt(hud, m_hudSubStrOff, fs)) curSub = ReadFStringUtf8(refl, fs);
        }
        if (curSub.empty() && m_hudCurSubOff >= 0) {
            ue3::FString fs{};
            if (refl.ReadAt(hud, m_hudCurSubOff, fs)) curSub = ReadFStringUtf8(refl, fs);
        }
    }

    if (!curSub.empty()) {
        m_localSubMissingTime = 0.f;
        const uint32_t h = Fnv1a32(curSub);
        // Polling also sees our own ShowSubtitle calls. Never echo those back.
        if ((!m_remoteSubHud || h != m_remoteSubHash) && h != m_lastSentSubHash &&
            !m_subSuppressUntil.contains(h)) {
            NotifyLocalSubtitleEvent(refl, net, true, curSub);
        }
    } else if (m_localSubOwned && !queued && !hudShowing) {
        // A brief gap between HUD updates is not a native HideSubtitle event.
        m_localSubMissingTime += .06f;
        if (m_localSubMissingTime >= .12f) NotifyLocalSubtitleEvent(refl, net, false, {});
    } else {
        m_localSubMissingTime = 0.f;
    }

    if (m_hudCurObjOff >= 0) {
        ue3::FString ofs{};
        if (refl.ReadAt(hud, m_hudCurObjOff, ofs)) {
            std::string curObj = ReadFStringUtf8(refl, ofs);
            if (!curObj.empty() && Fnv1a32(curObj) != m_lastSentObjHash) {
                NotifyLocalObjectiveEvent(refl, net, curObj);
            }
        }
    }
}

// ============================================================================
// 7. CHECKPOINTY I GLOWNY TICK
// ============================================================================
bool WorldSync::LoadCheckpointLocal(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                    ue3::UObject* playerCtrl, const std::string& targetCp) {
    if (!playerCtrl || !origPE || targetCp.empty()) return false;
    if (!IsActorValidAlive(refl, playerCtrl, nullptr, 0xC80)) return false;
    if (IsTravellingOrLoading(refl, playerCtrl)) {
        O2_LOG_INFO("WorldSync: pomijam StartNewGameAtCheckpoint('%s') - gra juz laduje/streamuje checkpoint", targetCp.c_str());
        return false;
    }
    if (!m_fnStartAtCP || m_startCpStrOff < 0 || m_startCpParmsSize <= 0 || m_startCpParmsSize > 128) {
        O2_LOG_WARN("WorldSync: brak funkcji StartNewGameAtCheckpoint (fn=%p off=%d sz=%d)",
                    m_fnStartAtCP, m_startCpStrOff, m_startCpParmsSize);
        return false;
    }

    // OLHUD::HideMenu + OLGame::ClearPause wywolujemy WYLACZNIE gdy gracz siedzi w Menu Glownym (localCp puste)!
    // Wywolanie HideMenu podczas aktywnej rozgrywki potrafi zdestabilizowac Scaleform/HUD przy przejsciu etapu.
    // Wyjatek: partner wczytal zapis, a tu jest otwarte menu pauzy. Menu i pauza nie moga przejsc przez zmiane mapy.
    std::string localCp = GetCurrentCheckpointName(refl);
    if (localCp.empty() || QueryHudLayers(refl, origPE, playerCtrl).menu) {
        if (m_pcMyHudOff >= 0 && m_fnHudHideMenu) {
            ue3::UObject* hud = nullptr;
            if (refl.ReadAt(playerCtrl, m_pcMyHudOff, hud) && IsActorValidAlive(refl, hud, nullptr, 0x200)) {
                uint8_t hp[32]{};
                origPE(hud, m_fnHudHideMenu, hp, nullptr);
            }
        }

        if (m_clsOLGame && m_fnClearPause && m_clearPauseParmsSize <= 32) {
            auto games = refl.FindInstancesOfClass(m_clsOLGame, true);
            for (auto* g : games) {
                if (!IsActorValidAlive(refl, g, m_clsOLGame, 0x200)) continue;
                uint8_t cp[32]{};
                if (m_clearPausePcOff >= 0) std::memcpy(cp + m_clearPausePcOff, &playerCtrl, sizeof(ue3::UObject*));
                origPE(g, m_fnClearPause, cp, nullptr);
                break;
            }
        }

        // KRYTYCZNE: przy wyjsciu z Menu Glownego przez StartNewGameAtCheckpoint gra pomija zdarzenie
        // Wwise menu.HOME_MENU_OUT (z UI MainMenu), przez co muzyka z menu gra dalej w trakcie rozgrywki!
        if (localCp.empty()) StopMainMenuMusic(refl, origPE, playerCtrl, true);
    }

    O2_LOG_INFO("WorldSync: uruchamiam StartNewGameAtCheckpoint('%s', bSaveToDisk=0, from='%s')",
                targetCp.c_str(), localCp.c_str());
    uint8_t parms[128]{};
    ue3::FStringView cpView(targetCp);
    std::memcpy(parms + m_startCpStrOff, &cpView.ue, sizeof(ue3::FString));
    if (m_startCpSaveOff >= 0) {
        uint32_t saveFlag = 0;
        std::memcpy(parms + m_startCpSaveOff, &saveFlag, 4);
    }
    origPE(playerCtrl, m_fnStartAtCP, parms, nullptr);
    return true;
}

void WorldSync::StopMainMenuMusic(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* playerCtrl, bool fullStop) {
    if (!playerCtrl || !origPE || !IsActorValidAlive(refl, playerCtrl, nullptr, 0x200)) return;

    auto isObjInGObjects = [&](ue3::UObject* obj) -> bool {
        if (!obj || !refl.IsReadablePtr(obj, 0x60)) return false;
        auto* gObj = refl.GObjects();
        if (!gObj || !gObj->Data || gObj->Count <= 0) return false;
        int32_t idx = refl.GetObjectIndex(obj);
        return (idx >= 0 && idx < gObj->Count && gObj->Data[idx] == obj);
    };

    auto postAkOn = [&](ue3::UObject* actor, ue3::UObject* akEvent) {
        if (!m_fnPostAkEvent || m_postAkEvOff < 0 || m_postAkParmsSize > 64) return;
        if (!IsActorValidAlive(refl, actor, nullptr, 0x100) || !isObjInGObjects(akEvent)) return;
        uint8_t parms[64]{};
        std::memcpy(parms + m_postAkEvOff, &akEvent, sizeof(ue3::UObject*));
        origPE(actor, m_fnPostAkEvent, parms, nullptr);
    };

    ue3::UObject* hud = nullptr;
    if (m_pcMyHudOff >= 0) refl.ReadAt(playerCtrl, m_pcMyHudOff, hud);
    ue3::UObject* worldInfo = nullptr;
    if (m_actorWorldInfoOff >= 0) refl.ReadAt(playerCtrl, m_actorWorldInfoOff, worldInfo);

    ue3::UObject* akHomeOut = refl.FindObjectByFullName("AkEvent menu.HOME_MENU_OUT");
    if (akHomeOut && isObjInGObjects(akHomeOut)) {
        postAkOn(playerCtrl, akHomeOut);
        if (hud)       postAkOn(hud, akHomeOut);
        if (worldInfo) postAkOn(worldInfo, akHomeOut);
    }

    if (fullStop) {
        ue3::UObject* akStopMusic = nullptr;
        if (m_pcSndStopMusicOff >= 0) refl.ReadAt(playerCtrl, m_pcSndStopMusicOff, akStopMusic);
        if (!isObjInGObjects(akStopMusic)) {
            akStopMusic = refl.FindObjectByFullName("AkEvent OL2_States_Gameplay.StopAll_Music");
        }
        if (akStopMusic && isObjInGObjects(akStopMusic)) {
            postAkOn(playerCtrl, akStopMusic);
        }

        ue3::UObject* akResetMix = nullptr;
        if (m_pcSndResetMixOff >= 0) refl.ReadAt(playerCtrl, m_pcSndResetMixOff, akResetMix);
        if (akResetMix && isObjInGObjects(akResetMix)) {
            postAkOn(playerCtrl, akResetMix);
        }

        if (m_fnStopAllSounds) {
            uint8_t dummy[16]{};
            origPE(playerCtrl, m_fnStopAllSounds, dummy, nullptr);
        }
    }

    O2_LOG_INFO("WorldSync: zatrzymano muzyke z Menu Glownego (full=%d, homeOut=%p, stopAll=%d)",
                fullStop ? 1 : 0, akHomeOut, (fullStop && m_fnStopAllSounds) ? 1 : 0);
}

// ============================================================================
// 7B. SYNCHRONIZACJA MUZYKI (CHASE AI MUSIC + SKRYPTOWE AKEVENTY MUZYCZNE)
// ============================================================================
void WorldSync::InvokeSetMusicStateAndRTPC(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                           ue3::UObject* playerCtrl, uint8_t musicState, float aiDist,
                                           bool forceStateCall) {
    if (!playerCtrl || !origPE || !IsActorValidAlive(refl, playerCtrl, nullptr, 0xF60)) return;

    // Send to Wwise only. Kismet retains ownership of both native and override fields.
    if ((forceStateCall || musicState != m_lastAppliedMusicState) &&
        IsComponentValid(refl, m_fnSetState) && m_setStateParmsSize <= 64 &&
        m_setStateGroupOff >= 0 && m_setStateGroupOff <= m_setStateParmsSize - int(sizeof(ue3::FName)) &&
        m_setStateNameOff >= 0 && m_setStateNameOff <= m_setStateParmsSize - int(sizeof(ue3::FName)) &&
        m_pcMusicGroupOff >= 0) {
        ue3::FName grp{}, st{};
        refl.ReadAt(playerCtrl, m_pcMusicGroupOff, grp);
        int stOff = m_pcMusicNoneOff;
        if (musicState == 1)      stOff = m_pcMusicPatrolOff;
        else if (musicState == 2) stOff = m_pcMusicInvestOff;
        else if (musicState >= 3) stOff = m_pcMusicChaseOff;
        if (stOff >= 0) refl.ReadAt(playerCtrl, stOff, st);
        if (grp.Index > 0 && st.Index > 0) {
            uint8_t parms[64]{};
            std::memcpy(parms + m_setStateGroupOff, &grp, sizeof(ue3::FName));
            std::memcpy(parms + m_setStateNameOff, &st, sizeof(ue3::FName));
            origPE(playerCtrl, m_fnSetState, parms, nullptr);
            m_lastAppliedMusicState = musicState;
        }
    }

    // 3. Aktualizacja parametru odleglosci Wwise RTPC (intensywnosc muzyki poscigu!)
    if (IsActorValidAlive(refl, playerCtrl, nullptr, 0xF60) && IsComponentValid(refl, m_fnSetRTPCValue) &&
        m_setRtpcNameOff >= 0 && m_setRtpcNameOff <= m_setRtpcParmsSize - int(sizeof(ue3::FName)) &&
        m_setRtpcValOff >= 0 && m_setRtpcValOff <= m_setRtpcParmsSize - int(sizeof(float)) &&
        m_setRtpcParmsSize <= 64 && m_pcAiDistRtpcOff >= 0) {
        ue3::FName rtpc{};
        if (refl.ReadAt(playerCtrl, m_pcAiDistRtpcOff, rtpc) && rtpc.Index > 0) {
            uint8_t parms[64]{};
            std::memcpy(parms + m_setRtpcNameOff, &rtpc, sizeof(ue3::FName));
            std::memcpy(parms + m_setRtpcValOff, &aiDist, sizeof(float));
            origPE(playerCtrl, m_fnSetRTPCValue, parms, nullptr);
        }
    }
}

void WorldSync::CaptureStep(ue3::Reflection& refl, ue3::UObject* hero, net::PacketPlayerState& state) {
    float time = -1.f;
    if (m_lastFootTimeOff >= 0) refl.ReadAt(hero, m_lastFootTimeOff, time);
    ue3::FName material{};
    ue3::UObject* property = nullptr;
    if (m_floorPropertyOff >= 0 && m_materialTypeOff >= 0 && m_floorClass &&
        refl.ReadAt(hero, m_floorPropertyOff, property) && IsComponentValid(refl, property) &&
        refl.IsA(property, m_floorClass)) {
        refl.ReadAt(property, m_materialTypeOff, material);
    }
    if (material.Index <= 0 && m_lastSurfaceOff >= 0) refl.ReadAt(hero, m_lastSurfaceOff, material);
    auto floor = steps::Surface::Other;
    if (material.Index > 0) {
        if (material.Index == m_woodName) floor = steps::Surface::Wood;
        else if (material.Index == m_hollowName) floor = steps::Surface::HollowWood;
        else if (m_hollowName < 0 && refl.GetNameByIndex(material.Index) == "Wood_Hollow") {
            m_hollowName = material.Index; // A streamed level can add the name later.
            floor = steps::Surface::HollowWood;
        }
    }
    // A balancing pawn can keep the approach material cached all the way
    // across a plank. LM_Beam is the game's explicit balancing locomotion.
    ue3::UObject* beam = nullptr;
    if (state.locomotionMode == m_lmBeam ||
        (m_lmBeam < 0 && m_activeBeamOff >= 0 && refl.ReadAt(hero, m_activeBeamOff, beam) &&
         IsActorValidAlive(refl, beam, nullptr, 0x100))) floor = steps::Surface::Beam;
    state.moveFlags |= m_stepSender.Sample(state, floor, time);
}

void WorldSync::PlayPartnerStep(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* hero,
                                ue3::UObject* puppet, const net::PacketPlayerState& state) {
    if (!m_stepReceiver.Consume(state) || !origPE || m_floorGroupOff < 0 ||
        !IsActorValidAlive(refl, hero, nullptr, 0x500) || !IsActorValidAlive(refl, puppet, nullptr, 0x200) ||
        !IsComponentValid(refl, m_fnSetSwitch) || !IsComponentValid(refl, m_fnPostAkEvent)) return;
    ue3::FName group{};
    if (!refl.ReadAt(hero, m_floorGroupOff, group) || group.Index <= 0) return;
    const bool hollow = (state.moveFlags & net::MF_HollowWood) != 0;
    const bool run = (state.moveFlags & net::MF_RunningStep) != 0;
    const ue3::FName surface{hollow && m_hollowName > 0 ? m_hollowName : m_woodName, 0};
    auto* sound = m_stepEvents[run ? 1 : 0];
    const char* expected = kStepEvents[run ? 1 : 0];
    if (surface.Index <= 0 || !IsComponentValid(refl, sound) || refl.GetFullName(sound) != expected ||
        m_switchSize > 64 || m_switchGroupOff < 0 || m_switchGroupOff > m_switchSize - int(sizeof(group)) ||
        m_switchValueOff < 0 || m_switchValueOff > m_switchSize - int(sizeof(surface)) ||
        m_postAkParmsSize > 64 || m_postAkEvOff < 0 || m_postAkEvOff > m_postAkParmsSize - int(sizeof(sound))) return;
    // Use the puppet's own 3D Wwise emitter, never the listener or the local pawn.
    const auto epoch = m_mapEpoch;
    alignas(16) uint8_t sw[64]{}, post[64]{};
    std::memcpy(sw + m_switchGroupOff, &group, sizeof(group));
    std::memcpy(sw + m_switchValueOff, &surface, sizeof(surface));
    origPE(puppet, m_fnSetSwitch, sw, nullptr);
    if (epoch != m_mapEpoch || !IsActorValidAlive(refl, puppet, nullptr, 0x200) || !IsComponentValid(refl, sound)) return;
    std::memcpy(post + m_postAkEvOff, &sound, sizeof(sound));
    origPE(puppet, m_fnPostAkEvent, post, nullptr);
    if (!m_loggedStep) {
        m_loggedStep = true;
        O2_LOG_INFO("WorldSync: [STEP] posted %s on partner, hollow=%d", expected, int(hollow));
    }
}

bool WorldSync::ReadNativeMusic(ue3::Reflection& refl, ue3::UObject* pc, net::PacketMusicSync& pkt) const {
    sync_policy::Music native{}, scripted{};
    if (!IsActorValidAlive(refl, pc, nullptr, 0xF60) || m_pcAiMusicOff < 0 || m_pcAiDistOff < 0 ||
        !refl.ReadAt(pc, m_pcAiMusicOff, native.state) || !refl.ReadAt(pc, m_pcAiDistOff, native.distance) ||
        !sync_policy::ValidMusic(native)) return false;
    bool active = ReadBool(refl, pc, m_propPcOverriddenMusic);
    bool minimum = active && ReadBool(refl, pc, m_propPcOverrideMusicMin);
    if (active && (m_pcOvrMusicStateOff < 0 || m_pcOvrMusicDistOff < 0 ||
        !refl.ReadAt(pc, m_pcOvrMusicStateOff, scripted.state) ||
        !refl.ReadAt(pc, m_pcOvrMusicDistOff, scripted.distance) || !sync_policy::ValidMusic(scripted))) return false;
    const auto mix = sync_policy::ResolveMusic(native, scripted, active, minimum);
    pkt.kind = 0;
    pkt.flags = (active ? 1 : 0) | (minimum ? 2 : 0);
    pkt.musicState = mix.state;
    pkt.aiDistance = std::clamp(mix.distance, 0.f, 15000.f);
    return true;
}

void WorldSync::ReleaseMusic(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* pc) {
    const bool wasFollowing = m_hasRemoteMusic;
    m_hasRemoteMusic = false;
    net::PacketMusicSync native{};
    if (wasFollowing && origPE && ReadNativeMusic(refl, pc, native))
        InvokeSetMusicStateAndRTPC(refl, origPE, pc, native.musicState, native.aiDistance, true);
    m_lastAppliedMusicState = 255;
    m_lastSentMusicState = 255;
    m_musicPollTimer = m_musicRtpcTimer = 0.f;
    m_musicCues.Clear();
}

void WorldSync::TickMusicSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              net::UdpTransport& net, ue3::UObject* playerCtrl, float deltaTime) {
    if (!origPE || !IsActorValidAlive(refl, playerCtrl, nullptr, 0xF60)) return;
    if (net.IsHost()) {
        m_musicPollTimer -= deltaTime;
        if (m_musicPollTimer > 0.f) return;
        m_musicPollTimer = 0.08f;
        net::PacketMusicSync pkt{};
        if (!ReadNativeMusic(refl, playerCtrl, pkt)) return;
        if (sync_policy::SendMusic({pkt.musicState, pkt.aiDistance}, {m_lastSentMusicState, m_lastSentMusicDist},
                                   m_worldTime - m_lastMusicHeartbeat)) {
            net.QueueReliable(net::PacketType::MusicSync, &pkt, sizeof(pkt));
            m_lastSentMusicState = pkt.musicState;
            m_lastSentMusicDist = pkt.aiDistance;
            m_lastMusicHeartbeat = m_worldTime;
        }
        return;
    }

    if (!m_hasRemoteMusic) return;
    if (m_worldTime - m_lastMusicRx > 3.f) {
        ReleaseMusic(refl, origPE, playerCtrl);
        return;
    }
    m_musicRtpcTimer -= deltaTime;
    if (m_musicRtpcTimer > 0.f) return;
    // Local AI can change Wwise during PlayerTick. Reassert the host mix after that tick.
    InvokeSetMusicStateAndRTPC(refl, origPE, playerCtrl, m_remoteMusicState, m_remoteMusicDist, true);
    m_musicRtpcTimer = 0.20f;
}

bool WorldSync::BeforeLocalMusicAkEvent(ue3::Reflection& refl, net::UdpTransport& net, ue3::UObject* akEvent) {
    if (m_applyingRemoteAudio || !net.IsConnected() || !IsComponentValid(refl, akEvent)) return false;
    const std::string full = refl.GetFullName(akEvent);
    net::PacketMusicSync pkt{};
    if (full.size() >= sizeof(pkt.akEventFullName) || !sync_policy::IsMusicCue(full)) return false;
    if (!net.IsHost()) {
        if (m_musicCues.ConsumeDuplicate(full, false, m_worldTime)) return true;
        m_musicCues.Remember(full, false, m_worldTime);
        return false;
    }
    pkt.kind = 1;
    std::memcpy(pkt.akEventFullName, full.c_str(), full.size() + 1);
    net.QueueReliable(net::PacketType::MusicSync, &pkt, sizeof(pkt));
    return false;
}

void WorldSync::ApplyRemoteMusicSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                     ue3::UObject* playerCtrl, const net::PacketMusicSync& ev) {
    if (!origPE || !IsActorValidAlive(refl, playerCtrl, nullptr, 0xF60)) return;
    if (ev.kind == 0) {
        if (!sync_policy::ValidMusic({ev.musicState, ev.aiDistance}) || ev.aiDistance < 0.f || ev.aiDistance > 15000.f) return;
        m_hasRemoteMusic = true;
        m_remoteMusicState = ev.musicState;
        m_remoteMusicDist = ev.aiDistance;
        m_lastMusicRx = m_worldTime;
        m_musicRtpcTimer = 0.f;
        return;
    }
    if (ev.kind != 1 || !std::memchr(ev.akEventFullName, '\0', sizeof(ev.akEventFullName)) ||
        !IsComponentValid(refl, m_fnPostAkEvent) || m_postAkParmsSize > 64 ||
        m_postAkEvOff < 0 || m_postAkEvOff > m_postAkParmsSize - int(sizeof(ue3::UObject*))) return;
    const std::string full(ev.akEventFullName);
    if (!sync_policy::IsMusicCue(full)) return;
    if (m_musicCues.ConsumeDuplicate(full, true, m_worldTime)) return;
    auto* ak = refl.FindObjectByFullName(full);
    if (!IsComponentValid(refl, ak) || refl.GetFullName(ak) != full) return;
    m_musicCues.Remember(full, true, m_worldTime);
    alignas(16) uint8_t parms[64]{};
    std::memcpy(parms + m_postAkEvOff, &ak, sizeof(ak));
    m_applyingRemoteAudio = true;
    origPE(playerCtrl, m_fnPostAkEvent, parms, nullptr);
    m_applyingRemoteAudio = false;
}

// ============================================================================
// 7C. SYNCHRONIZACJA ZDARZEN KISMET POZIOMU (DRZWI -> STRZALY, PULAPKI, MATINEE)
// ============================================================================
bool WorldSync::ShouldTrackKismetEvent(ue3::Reflection& refl, ue3::UObject* evObj) const {
    if (!evObj) return false;
    // Generic Touch / RemoteEvent nodes may start entire story branches.
    // Only relay explicit world interactions. Music uses its own host channel.
    if ((m_clsOLSeqEvDoor     && refl.IsA(evObj, m_clsOLSeqEvDoor)) ||
        (m_clsOLSeqEvWindow   && refl.IsA(evObj, m_clsOLSeqEvWindow)) ||
        (m_clsOLSeqEvBashable && refl.IsA(evObj, m_clsOLSeqEvBashable)) ||
        (m_clsOLSeqEvCSA      && refl.IsA(evObj, m_clsOLSeqEvCSA)) ||
        (m_clsOLSeqEvPickup   && refl.IsA(evObj, m_clsOLSeqEvPickup)) ||
        (m_clsOLSeqEvPushable && refl.IsA(evObj, m_clsOLSeqEvPushable)) ||
        (m_clsOLSeqEvPushTrig && refl.IsA(evObj, m_clsOLSeqEvPushTrig)) ||
        (m_clsOLSeqEvWardrobe && refl.IsA(evObj, m_clsOLSeqEvWardrobe)) ||
        (m_clsOLSeqEvBarrel   && refl.IsA(evObj, m_clsOLSeqEvBarrel))) return true;
    return false;
}

bool WorldSync::HasSequenceLink(ue3::Reflection& refl, ue3::UObject* obj, int offset, int index) const {
    ue3::TArray<uint8_t> links{};
    return offset >= 0 && index >= 0 && IsComponentValid(refl, obj) && refl.ReadAt(obj, offset, links) &&
           links.Data && links.Count > index && links.Count <= links.Max && refl.IsReadablePtr(links.Data, 1);
}

void WorldSync::PollKismetSync(ue3::Reflection& refl, net::UdpTransport& net, ue3::UObject* playerCtrl) {
    if (m_postLoadGrace > 0.0f) return;

    // 1. Zdarzenia SequenceEvent (np. OLSeqEvent_Door na OLDoor_10 -> SY_ArrowHouse!)
    for (auto& kv : m_trackedSeqEvs) {
        auto& e = kv.second;
        if (!IsComponentValid(refl, e.obj)) continue;

        int32_t trig = e.triggerCount, act = e.activateCount;
        if (m_seqEvTrigCountOff >= 0) refl.ReadAt(e.obj, m_seqEvTrigCountOff, trig);
        if (m_seqOpActCountOff >= 0)  refl.ReadAt(e.obj, m_seqOpActCountOff, act);

        if (trig > e.triggerCount || act > e.activateCount) {
            e.triggerCount  = trig;
            e.activateCount = act;
            if (m_worldTime < e.suppressUntil || m_worldTime < m_kismetMuteUntil) continue;

            int32_t outIdx = 0;
            if (m_seqOpLastOutOff >= 0) {
                refl.ReadAt(e.obj, m_seqOpLastOutOff, outIdx);
                if (outIdx < 0 || outIdx > 16) outIdx = 0;
            }
            e.suppressUntil = m_worldTime + 1.2f;
            m_lastFiredSeqEvHash = e.hash;
            m_lastFiredSeqEvOut  = static_cast<int8_t>(outIdx);
            m_lastFiredSeqEvTime = m_worldTime;

            net::PacketKismetSync pkt{};
            pkt.objHash = e.hash;
            pkt.kind    = net::KismetSyncKind::SeqEventOutput;
            pkt.linkIdx = static_cast<int8_t>(outIdx);
            net.QueueReliable(net::PacketType::KismetSync, &pkt, sizeof(pkt));
            O2_LOG_INFO("WorldSync: [TX KISMET EV] %s out=%d (trig=%d act=%d)",
                        refl.GetObjectName(e.obj).c_str(), outIdx, trig, act);
        } else {
            // Gra zeruje liczniki przy powrocie do checkpointu. Bez tego kolejne uruchomienie byloby niezauwazone.
            e.triggerCount  = trig;
            e.activateCount = act;
        }
    }

    // 2. Bezposrednie akcje skryptowe
    for (auto& kv : m_trackedSeqOps) {
        auto& op = kv.second;
        if (!IsComponentValid(refl, op.obj)) continue;

        int32_t act = op.activateCount, launched = op.launchedCount;
        bool running = op.running;
        if (m_seqOpActCountOff >= 0) refl.ReadAt(op.obj, m_seqOpActCountOff, act);
        if (op.isArrow && m_propArrowOpRunning) {
            running = ReadBool(refl, op.obj, m_propArrowOpRunning, false);
        } else if (op.isArrowGen) {
            if (m_propArrowGenRunning) running = ReadBool(refl, op.obj, m_propArrowGenRunning, false);
            if (m_arrowGenLaunchedOff >= 0) refl.ReadAt(op.obj, m_arrowGenLaunchedOff, launched);
        }

        bool fired = (act > op.activateCount) || (running && !op.running) ||
                     (op.isArrowGen && launched > op.launchedCount && !op.running);
        op.activateCount = act;
        op.running       = running;
        op.launchedCount = launched;

        if (fired && m_worldTime >= op.suppressUntil && m_worldTime >= m_kismetMuteUntil) {
            int32_t inIdx = 0;
            if (m_seqOpLastInOff >= 0) {
                refl.ReadAt(op.obj, m_seqOpLastInOff, inIdx);
                if (inIdx < 0 || inIdx > 8) inIdx = 0;
            }
            op.suppressUntil = m_worldTime + 1.5f;

            net::PacketKismetSync pkt{};
            pkt.objHash = op.hash;
            pkt.kind    = net::KismetSyncKind::SeqOpInput;
            pkt.linkIdx = static_cast<int8_t>(inIdx);
            net.QueueReliable(net::PacketType::KismetSync, &pkt, sizeof(pkt));
            O2_LOG_INFO("WorldSync: [TX KISMET OP] %s in=%d (act=%d run=%d)",
                        refl.GetObjectName(op.obj).c_str(), inIdx, act, running ? 1 : 0);
        }
    }

    // 3. Niekutscenkowe Matinee (np. zawalenia, otwierane bramy, wybuchajace lampy, straszaki)
    bool inCine = IsPlayerInCinematic(refl, playerCtrl) || m_activeCutscenePull.active;
    for (auto& kv : m_trackedMatinees) {
        auto& tm = kv.second;
        if (!IsComponentValid(refl, tm.obj)) continue;
        bool playing = m_propInterpPlaying ? ReadBool(refl, tm.obj, m_propInterpPlaying, false) : false;
        if (playing && !tm.wasPlaying) {
            tm.wasPlaying = true;
            if (net.IsHost() && !inCine && m_worldTime >= tm.suppressUntil) {
                float pos = 0.0f;
                if (m_interpPosOff >= 0) refl.ReadAt(tm.obj, m_interpPosOff, pos);
                tm.suppressUntil = m_worldTime + 2.0f;

                net::PacketKismetSync pkt{};
                pkt.objHash = tm.hash;
                pkt.kind    = net::KismetSyncKind::MatineeStart;
                pkt.linkIdx = 0;
                pkt.paramA  = pos;
                net.QueueReliable(net::PacketType::KismetSync, &pkt, sizeof(pkt));
                O2_LOG_INFO("WorldSync: [TX MATINEE] %s pos=%.2f", refl.GetObjectName(tm.obj).c_str(), pos);
            }
        } else if (!playing) {
            tm.wasPlaying = false;
        }
    }
}

void WorldSync::ApplyRemoteKismetSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                      ue3::UObject* /*playerCtrl*/, ue3::UObject* localHero,
                                      const net::PacketKismetSync& ev) {
    if (!origPE || !IsActorValidAlive(refl, localHero, nullptr, 0x200) || !ev.objHash ||
        ev.linkIdx < 0 || ev.linkIdx > 16 || m_postLoadGrace > 0.f) return;
    const auto epoch = m_mapEpoch;

    if (ev.kind == net::KismetSyncKind::SeqEventOutput) {
        auto it = m_trackedSeqEvs.find(ev.objHash);
        if (it == m_trackedSeqEvs.end()) {
            TryOnDemandRescan(refl);
            it = m_trackedSeqEvs.find(ev.objHash);
        }
        if (it == m_trackedSeqEvs.end() || m_worldTime < it->second.suppressUntil) return;
        auto* obj = it->second.obj;
        if (!HasSequenceLink(refl, obj, m_outputLinksOff, ev.linkIdx) ||
            Fnv1a64(refl.GetFullName(obj)) != ev.objHash || !ShouldTrackKismetEvent(refl, obj) ||
            !IsComponentValid(refl, m_fnSeqForceActOutput) || m_seqForceOutIdxOff < 0 ||
            m_seqForceOutIdxOff > m_seqForceOutParmsSize - 4 || m_seqForceOutParmsSize > 32) return;
        it->second.suppressUntil = m_worldTime + 3.f;
        alignas(16) uint8_t parms[32]{};
        int32_t outIdx = ev.linkIdx;
        std::memcpy(parms + m_seqForceOutIdxOff, &outIdx, sizeof(outIdx));
        origPE(obj, m_fnSeqForceActOutput, parms, nullptr);
        // Kismet may synchronously load a new level and invalidate all cached iterators.
        if (epoch != m_mapEpoch || !IsComponentValid(refl, obj)) return;
        auto current = m_trackedSeqEvs.find(ev.objHash);
        if (current == m_trackedSeqEvs.end() || current->second.obj != obj) return;
        if (m_seqEvTrigCountOff >= 0) refl.ReadAt(obj, m_seqEvTrigCountOff, current->second.triggerCount);
        if (m_seqOpActCountOff >= 0) refl.ReadAt(obj, m_seqOpActCountOff, current->second.activateCount);
        return;
    }

    if (!IsComponentValid(refl, m_fnSeqForceActInput) || m_seqForceIdxOff < 0 ||
        m_seqForceIdxOff > m_seqForceParmsSize - 4 || m_seqForceParmsSize > 32) return;
    if (ev.kind == net::KismetSyncKind::SeqOpInput) {
        auto it = m_trackedSeqOps.find(ev.objHash);
        if (it == m_trackedSeqOps.end()) {
            TryOnDemandRescan(refl);
            it = m_trackedSeqOps.find(ev.objHash);
        }
        if (it == m_trackedSeqOps.end() || !IsComponentValid(refl, it->second.obj)) return;
        auto& op = it->second;
        if (m_worldTime < op.suppressUntil || !HasSequenceLink(refl, op.obj, m_inputLinksOff, ev.linkIdx) ||
            Fnv1a64(refl.GetFullName(op.obj)) != ev.objHash) return;

        // Jesli np. OLSeqAct_ArrowGenerator juz zostal uruchomiony klatke wczesniej przez OLSeqEvent_Door, nie dublujemy!
        bool alreadyRunning = false;
        if (op.isArrow && m_propArrowOpRunning)       alreadyRunning = ReadBool(refl, op.obj, m_propArrowOpRunning, false);
        else if (op.isArrowGen && m_propArrowGenRunning) alreadyRunning = ReadBool(refl, op.obj, m_propArrowGenRunning, false);
        op.suppressUntil = m_worldTime + 3.0f;
        if (alreadyRunning) return;

        alignas(16) uint8_t parms[32]{};
        int32_t inIdx = ev.linkIdx;
        std::memcpy(parms + m_seqForceIdxOff, &inIdx, sizeof(inIdx));
        auto* obj = op.obj;
        op.running = true;
        origPE(obj, m_fnSeqForceActInput, parms, nullptr);
        if (epoch != m_mapEpoch || !IsComponentValid(refl, obj)) return;
        auto current = m_trackedSeqOps.find(ev.objHash);
        if (current != m_trackedSeqOps.end() && current->second.obj == obj && m_seqOpActCountOff >= 0)
            refl.ReadAt(obj, m_seqOpActCountOff, current->second.activateCount);
        return;
    }

    if (ev.kind == net::KismetSyncKind::MatineeStart) {
        auto it = m_trackedMatinees.find(ev.objHash);
        if (it == m_trackedMatinees.end()) {
            TryOnDemandRescan(refl);
            it = m_trackedMatinees.find(ev.objHash);
        }
        if (it == m_trackedMatinees.end() || !IsComponentValid(refl, it->second.obj)) return;
        auto& tm = it->second;
        if (m_worldTime < tm.suppressUntil || ev.linkIdx != 0 ||
            !HasSequenceLink(refl, tm.obj, m_inputLinksOff, 0) || Fnv1a64(refl.GetFullName(tm.obj)) != ev.objHash ||
            ReadBool(refl, tm.obj, m_propInterpPlaying, true)) return;
        tm.suppressUntil = m_worldTime + 3.f;
        tm.wasPlaying = true;
        alignas(16) uint8_t parms[32]{};
        origPE(tm.obj, m_fnSeqForceActInput, parms, nullptr);
    }
}

// ============================================================================
// 7D. SYNCHRONIZACJA ZYWYCH STRZAL OLEnemyNickAndLaird (HOST -> KLIENT)
// ============================================================================
void WorldSync::NotifyHostArrowEvent(ue3::Reflection& refl, net::UdpTransport& net,
                                     ue3::UObject* enemyActor, ue3::UObject* arrowActor, bool isLaunch) {
    if (!net.IsConnected() || !net.IsHost() || !enemyActor) return;
    auto it = m_enemies.find(enemyActor);
    if (it == m_enemies.end() || it->second.hostId == 0) return;

    net::PacketArrowSync pkt{};
    pkt.action      = isLaunch ? net::ArrowSyncAction::Launch : net::ArrowSyncAction::Spawn;
    pkt.hostEnemyId = it->second.hostId;

    if (isLaunch && arrowActor && IsActorValidAlive(refl, arrowActor, nullptr, 0x330)) {
        ue3::FVector loc{}, vel{};
        ue3::FRotator rot{};
        if (m_actorLocOff >= 0) refl.ReadAt(arrowActor, m_actorLocOff, loc);
        if (m_actorVelOff >= 0) refl.ReadAt(arrowActor, m_actorVelOff, vel);
        if (m_actorRotOff >= 0) refl.ReadAt(arrowActor, m_actorRotOff, rot);
        pkt.posX = loc.X; pkt.posY = loc.Y; pkt.posZ = loc.Z;
        pkt.velX = vel.X; pkt.velY = vel.Y; pkt.velZ = vel.Z;
        pkt.rotPitch = rot.Pitch; pkt.rotYaw = rot.Yaw; pkt.rotRoll = rot.Roll;

        if (m_arrowSettingsOff >= 0) {
            float spd = 1800.0f;
            uint32_t onFire = 0;
            refl.ReadAt(arrowActor, m_arrowSettingsOff + 0x0, spd);
            refl.ReadAt(arrowActor, m_arrowSettingsOff + 0x5C, onFire);
            pkt.arrowSpeed = spd;
            if (onFire & 1U) pkt.flags |= 1;
        }
        if (m_arrowPreciseOff >= 0) {
            float dur = 0.0f, vz = 0.0f;
            ue3::FVector sp{}, tp{};
            refl.ReadAt(arrowActor, m_arrowPreciseOff + 0x0, dur);
            refl.ReadAt(arrowActor, m_arrowPreciseOff + 0x4, vz);
            refl.ReadAt(arrowActor, m_arrowPreciseOff + 0x8, sp);
            refl.ReadAt(arrowActor, m_arrowPreciseOff + 0x14, tp);
            pkt.totalAirDuration = dur;
            pkt.initialVelZ      = vz;
            pkt.startX = sp.X; pkt.startY = sp.Y; pkt.startZ = sp.Z;
            pkt.targetX = tp.X; pkt.targetY = tp.Y; pkt.targetZ = tp.Z;
            if (dur > 0.01f) pkt.flags |= 2;
        }
    }

    net.QueueReliable(net::PacketType::ArrowSync, &pkt, sizeof(pkt));
    O2_LOG_INFO("WorldSync: [TX ARROW] hostId=%u action=%s fire=%d target=(%.0f,%.0f,%.0f)",
                pkt.hostEnemyId, isLaunch ? "Launch" : "Spawn",
                (pkt.flags & 1) ? 1 : 0, pkt.targetX, pkt.targetY, pkt.targetZ);
}

void WorldSync::ApplyRemoteArrowSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                     const net::PacketArrowSync& ev) {
    if (!origPE || ev.hostEnemyId == 0) return;
    auto it = m_hostIdToClientActor.find(ev.hostEnemyId);
    if (it == m_hostIdToClientActor.end()) return;
    ue3::UObject* enemy = it->second;
    if (!IsActorValidAlive(refl, enemy, m_clsOLNickAndLaird, 0xB600)) return;

    if (ev.action == net::ArrowSyncAction::Spawn) {
        ue3::UObject* fn = m_fnNickSpawnAnimArrow ? m_fnNickSpawnAnimArrow : m_fnNickSpawnArrow;
        if (fn) {
            uint8_t dummy[16]{};
            origPE(enemy, fn, dummy, nullptr);
            O2_LOG_INFO("WorldSync: [RX ARROW] hostId=%u -> SpawnArrow", ev.hostEnemyId);
        }
        return;
    }

    if (ev.action == net::ArrowSyncAction::Launch && m_fnNickArrowLaunch && m_nickActiveArrowOff >= 0) {
        ue3::UObject* arrow = nullptr;
        refl.ReadAt(enemy, m_nickActiveArrowOff, arrow);
        if (!IsActorValidAlive(refl, arrow, m_clsOLArrow, 0x330) && m_fnNickSpawnArrow) {
            uint8_t dummy[16]{};
            origPE(enemy, m_fnNickSpawnArrow, dummy, nullptr);
            refl.ReadAt(enemy, m_nickActiveArrowOff, arrow);
        }

        auto applyArrowTrajectory = [&](ue3::UObject* a) {
            if (!IsActorValidAlive(refl, a, m_clsOLArrow, 0x330)) return;
            if (m_arrowSettingsOff >= 0) {
                refl.WriteAt(a, m_arrowSettingsOff + 0x0, ev.arrowSpeed);
                uint32_t onFire = 0;
                if (refl.ReadAt(a, m_arrowSettingsOff + 0x5C, onFire)) {
                    if (ev.flags & 1) onFire |= 1U;
                    else              onFire &= ~1U;
                    refl.WriteAt(a, m_arrowSettingsOff + 0x5C, onFire);
                }
            }
            if ((ev.flags & 2) && m_arrowPreciseOff >= 0) {
                refl.WriteAt(a, m_arrowPreciseOff + 0x0, ev.totalAirDuration);
                refl.WriteAt(a, m_arrowPreciseOff + 0x4, ev.initialVelZ);
                ue3::FVector sp{ ev.startX, ev.startY, ev.startZ };
                ue3::FVector tp{ ev.targetX, ev.targetY, ev.targetZ };
                ue3::FVector zeroInacc{ 0.0f, 0.0f, 0.0f };
                ue3::UObject* nullTarget = nullptr;
                refl.WriteAt(a, m_arrowPreciseOff + 0x8, sp);
                refl.WriteAt(a, m_arrowPreciseOff + 0x14, tp);
                refl.WriteAt(a, m_arrowPreciseOff + 0x20, zeroInacc);
                refl.WriteAt(a, m_arrowPreciseOff + 0x2C, nullTarget);
            }
            ue3::FVector loc{ ev.posX, ev.posY, ev.posZ };
            ue3::FVector vel{ ev.velX, ev.velY, ev.velZ };
            ue3::FRotator rot{ ev.rotPitch, ev.rotYaw, ev.rotRoll };
            if (std::fabs(loc.X) > 1.0f || std::fabs(loc.Y) > 1.0f) {
                InvokeSetLocation(refl, origPE, a, loc, true);
            }
            InvokeSetRotation(origPE, a, rot);
            if (m_actorVelOff >= 0) refl.WriteAt(a, m_actorVelOff, vel);
        };

        applyArrowTrajectory(arrow);
        uint8_t dummy[16]{};
        origPE(enemy, m_fnNickArrowLaunch, dummy, nullptr);
        // Po ArrowLaunch ponownie zapisujemy dokladna trajektorie (zeby bBrainDead bot nie wyzerowal celu!)
        applyArrowTrajectory(arrow);
        O2_LOG_INFO("WorldSync: [RX ARROW] hostId=%u -> ArrowLaunch (fire=%d target=%.0f,%.0f,%.0f)",
                    ev.hostEnemyId, (ev.flags & 1) ? 1 : 0, ev.targetX, ev.targetY, ev.targetZ);
    }
}

void WorldSync::RequestCheckpointSyncFromHost(ue3::Reflection& refl, net::UdpTransport& net,
                                              ue3::UObject* localHero, uint8_t forceReloadMode) {
    std::string cp = GetCurrentCheckpointName(refl);
    if (cp.empty()) return;

    net::PacketMapCheckpointSync sync{};
    std::strncpy(sync.checkpointName, cp.c_str(), sizeof(sync.checkpointName) - 1);
    if (localHero && IsActorValidAlive(refl, localHero, nullptr, 0x100) && m_actorLocOff >= 0) {
        ue3::FVector loc{};
        if (refl.ReadAt(localHero, m_actorLocOff, loc)) {
            sync.posX = loc.X; sync.posY = loc.Y; sync.posZ = loc.Z;
        }
    }
    sync.forceReload = forceReloadMode;
    net.QueueReliable(net::PacketType::MapCheckpointSync, &sync, sizeof(sync));
    m_lastBroadcastCp = cp;
    m_pendingBroadcastCp.clear();
    m_cpSettleTimer = 0.0f;
    O2_LOG_INFO("WorldSync: wyslano checkpoint '%s' do partnera (mode=%u, pos=%.0f,%.0f,%.0f)",
                cp.c_str(), forceReloadMode, sync.posX, sync.posY, sync.posZ);
}

CheckpointSyncResult WorldSync::ApplyRemoteCheckpointSync(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                                          ue3::UObject* playerCtrl, const net::PacketMapCheckpointSync& sync) {
    if (!playerCtrl || !origPE || sync.checkpointName[0] == '\0') return CheckpointSyncResult::None;
    std::string targetCp(sync.checkpointName);
    std::string localCp = GetCurrentCheckpointName(refl);

    if (sync.forceReload == net::CM_LeaveMenu && !localCp.empty()) {
        return CheckpointSyncResult::None;
    }

    if (!sync_policy::ForcesReload(sync.forceReload) && localCp == targetCp) {
        O2_LOG_INFO("WorldSync: juz na checkpoincie '%s' -> teleportacja obok partnera", targetCp.c_str());
        return CheckpointSyncResult::AlreadySameCheckpointTeleport;
    }

    O2_LOG_INFO("WorldSync: synchronizacja checkpointu -> cel='%s' (obecny='%s', mode=%u)",
                targetCp.c_str(), localCp.c_str(), sync.forceReload);
    if (LoadCheckpointLocal(refl, origPE, playerCtrl, targetCp)) {
        m_lastBroadcastCp = targetCp;
        return CheckpointSyncResult::StartedLoading;
    }
    return CheckpointSyncResult::None;
}

void WorldSync::Tick(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                     const CoopConfig& cfg, net::UdpTransport& net,
                     ue3::UObject* playerCtrl, ue3::UObject* localHero, float deltaTime, double nowMs,
                     const net::PacketPlayerState* remotePlayerState) {
    const auto epoch = m_mapEpoch;
    m_worldTime += deltaTime;
    m_isHost     = net.IsHost();
    m_tickHero   = localHero;
    m_hasHeroPos = localHero && m_actorLocOff >= 0 && refl.ReadAt(localHero, m_actorLocOff, m_heroPos);
    if (m_postLoadGrace > 0.0f) m_postLoadGrace -= deltaTime;
    if (!net.IsConnected()) return;
    if (IsTravellingOrLoading(refl, playerCtrl)) return;

    if (cfg.syncDoors || cfg.syncEnemies) {
        // Pierwszy przeglad po wczytaniu robimy naraz, nastepne po kawalku, zeby nie przycinaly gry co kilka sekund.
        constexpr int32_t kScanPerFrame = 8000;
        m_rescanTimer -= deltaTime;
        if (m_rescanTimer <= 0.0f) {
            if (m_scannedEpoch != m_mapEpoch)            RefreshWorldCaches(refl);
            else if (StepWorldScan(refl, kScanPerFrame)) m_rescanTimer = 3.5f;
        }
    }
    if (cfg.syncEnemies) {
        m_enemyScanTimer -= deltaTime;
        if (m_enemyScanTimer <= 0.0f) {
            RefreshEnemiesFast(refl);
            m_enemyScanTimer = 0.30f;
        }
    }

    if (cfg.syncDoors) {
        TickTweens(refl, origPE, deltaTime);
        if (epoch != m_mapEpoch) return;
        m_fastPollTimer -= deltaTime;
        if (m_fastPollTimer <= 0.0f) {
            PollDoors(refl, net);
            PollWindows(refl, net);
            PollHideProps(refl, net);
            PollPushables(refl, net);
            PollKismetSync(refl, net, playerCtrl);
            m_fastPollTimer = 0.06f;
        }

        m_slowPollTimer -= deltaTime;
        if (m_slowPollTimer <= 0.0f) {
            PollWorldObjects(refl, net);
            PollGameStates(refl, net);
            m_slowPollTimer = 0.25f;
        }
        TickResync(refl, net, deltaTime);
    }

    TickSubtitleSync(refl, origPE, net, playerCtrl, deltaTime);
    if (epoch != m_mapEpoch) return;
    TickMusicSync(refl, origPE, net, playerCtrl, deltaTime);
    if (epoch != m_mapEpoch) return;

    if (cfg.autoSyncCheckpoint) {
        TickCutsceneSync(refl, origPE, net, playerCtrl, localHero, deltaTime);
        if (epoch != m_mapEpoch) return;

        m_cpPollTimer -= deltaTime;
        if (m_cpPollTimer <= 0.0f) {
            std::string curCp = GetCurrentCheckpointName(refl);
            // Powrot do menu konczy ten etap. Bez tego ponowne wejscie na ten sam checkpoint niczego nie wysylalo.
            // Okolo 2 s, bo nazwa bywa pusta takze przez chwile w trakcie ladowania.
            m_emptyCpPolls = curCp.empty() ? m_emptyCpPolls + 1 : 0;
            if (m_emptyCpPolls == 6) m_lastBroadcastCp.clear();
            if (!curCp.empty() && curCp != m_lastBroadcastCp) {
                if (m_pendingBroadcastCp != curCp) {
                    // Czekamy 1.0s az zapisywanie (autosave) i streaming nowego etapu u nadawcy sie ustabilizuja!
                    m_pendingBroadcastCp = curCp;
                    m_cpSettleTimer      = 1.0f;
                }
            } else {
                m_pendingBroadcastCp.clear();
                m_cpSettleTimer = 0.0f;
            }
            m_cpPollTimer = 0.35f;
        }

        if (!m_pendingBroadcastCp.empty()) {
            m_cpSettleTimer -= deltaTime;
            if (m_cpSettleTimer <= 0.0f) {
                std::string curCp = GetCurrentCheckpointName(refl);
                if (curCp == m_pendingBroadcastCp) {
                    uint8_t mode = net.IsHost() ? net::CM_Progress : net::CM_LeaveMenu;
                    RequestCheckpointSyncFromHost(refl, net, localHero, mode);
                } else {
                    m_pendingBroadcastCp.clear();
                }
            }
        }
    }

    if (net.IsHost()) {
        if (cfg.syncEnemies) {
            m_aiSendTimer -= deltaTime;
            if (m_aiSendTimer <= 0.0f) {
                PollEnemiesHost(refl, origPE, net, localHero, remotePlayerState);
                m_aiSendTimer = 1.0f / 20.0f;
            }
        }
    } else if (cfg.syncEnemies) {
        net::PacketAISnapshot snap{};
        uint64_t receivedMs = 0;
        while (net.TryGetAISnapshot(snap, &receivedMs)) {
            OnRemoteAISnapshot(snap, static_cast<double>(receivedMs));
        }
        InterpolateEnemiesFrame(refl, origPE, cfg, deltaTime, nowMs);
    }
}

} // namespace o2coop
