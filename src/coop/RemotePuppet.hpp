#pragma once
#include "../ue3/UE3Reflection.hpp"
#include "Packets.hpp"
#include "CollarPose.hpp"
#include "PuppetAnim.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace o2coop {

// Prefer a combined skeletal mesh from the loaded O2Coop package.
// With the stock body, a static proxy on Hero_Head supplies the DX11 pose.
// - Spawnuje prawdziwa kamere Blake'a (01_PlayerCamera.PlayerCamera-01) przypieta co klatke do socketu CamcorderHandSocket
// - Plynny 2-kanalowy cross-fade miedzy WSZYSTKIMI animacjami (02_Behaviors.SkelMesh_AnimTree + OLAnimNodeSlot_0):
//   Idle, Walk/Run/Crouch/Crawl 4-kierunkowy z histereza i ciagloscia fazy kroku, Stand<->Crouch,
//   Jump (takeoff + lot z ruchem rak + ladowanie) oraz Camcorder (podnoszenie, trzymanie, opuszczanie)!
// - Rejestr m_ownedActors + PurgeOrphanActors gwarantuje ZERO duplikatow / 3-go modelu po streamingu poziomu.
class RemotePuppet {
public:
    void ResolveSymbols(ue3::Reflection& refl);
    void ResetOnMapChange();
    void DestroyPuppet(ue3::Reflection& refl, ue3::ProcessEventFn origPE, bool invokeDestroy = true);
    void PurgeOrphanActors(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* localHero, bool destroyCurrent = false);
    bool IsAliveInLevel(ue3::Reflection& refl, ue3::UObject* localHero) const;

    void Update(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                ue3::UObject* playerCtrl, ue3::UObject* localHero,
                const net::PacketPlayerState& targetState,
                bool hasRemoteState, float deltaTime,
                bool localInCinematic = false);

    // true = targetState pochodzi z RemoteMotion i jest juz wygladzony, drugi filtr tylko opoznialby ruch
    void SetInputSmoothed(bool smoothed) { m_inputSmoothed = smoothed; }
    void SetUseExternalHeadMesh(bool enabled) { m_useExternalHeadMesh = enabled; }
    bool HasHeadProxy() const {
        return !m_mergedBody && m_headAttachedToBone && m_headStaticComp && !m_headHiddenForExt && !m_lastHidden;
    }
    CollarPose ReadCollarPose(ue3::Reflection& refl, ue3::ProcessEventFn origPE);
    uint64_t HeadGeneration() const { return m_headGeneration; }
    float HeadScale() const { return m_isBlake12 ? 0.85f : 1.0f; }
    float HeadPitch() const { return m_headPitch; }

    ue3::UObject* Actor() const { return m_puppetActor; }
    ue3::FVector  CurrentLocation() const { return m_curLoc; }
    bool          IsSpawned() const { return m_puppetActor != nullptr; }

private:
    enum class AnimSlot : uint8_t {
        StandIdle = 0,
        StandCamIdle,
        StandCamRaise,
        StandCamLower,
        WalkFwd, WalkBwd, WalkLeft, WalkRight,
        RunFwd,  RunBwd,  RunLeft,  RunRight,
        StandToCrouch,
        CrouchToStand,
        CrouchIdle,
        CrouchCamIdle,
        CrouchCamRaise,
        CrouchCamLower,
        CrouchFwd, CrouchBwd, CrouchLeft, CrouchRight,
        CrawlIdle,
        CrawlCamRaise,
        CrawlCamLower,
        CrawlFwd,  CrawlBwd,  CrawlLeft,  CrawlRight,
        SwimIdle,  SwimFwd,
        JumpOnSpot,
        JumpFromIdle,
        JumpForward,
        JumpFromRun,
        FallLoop,
        FallFwdLoop,
        CrouchFallLoop,
        LandSmall,
        LandBig,
        CrouchLandSmall,
        LadderIdle,
        LadderUpLeft,
        LadderUpRight,
        BeamIdle,
        BeamFwd,
        BeamBwd,
        LeanLeft, LeanRight,
        CrouchLeanLeft, CrouchLeanRight,
        HurtIdle,
        HurtFwd, HurtBwd, HurtLeft, HurtRight,
        HobbleIdle,
        HobbleFwd, HobbleBwd, HobbleLeft, HobbleRight,
        HobbleRunFwd, HobbleRunBwd, HobbleRunLeft, HobbleRunRight,
        // Akcje sciagane od partnera po nazwie. Trzy, bo dwie moga jeszcze grac na kanalach przejscia.
        ActionA, ActionB, ActionC,
        Count
    };

    bool IsObjectAlive(ue3::Reflection& refl, ue3::UObject* obj, size_t minSize = 0x60) const;
    bool IsPuppetAliveInSameLevel(ue3::Reflection& refl, ue3::UObject* localHero) const;
    bool SpawnPuppet(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                     ue3::UObject* playerCtrl, ue3::UObject* localHero,
                     const ue3::FVector& spawnLoc, uint16_t yawURU);
    void SpawnHeadActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                        ue3::UObject* localHero, const ue3::FVector& spawnLoc);
    void SpawnCamcorderActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                             ue3::UObject* localHero, const ue3::FVector& spawnLoc);
    void ApplyCleanHeadMaterial(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                int32_t slot, ue3::UObject* parentMat,
                                ue3::UObject* diffuseTex, ue3::UObject* whiteTex, ue3::UObject* normalTex,
                                float r, float g, float b,
                                float roughMin, float roughMax, float normalIntensity);
    void SetupDualBlendAnimTree(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* origSeqNode);
    bool TryMergedBody(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                       ue3::UObject* sourceComponent, ue3::UObject* sourceMesh);
    void ConfigureVisibleMesh(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* localHero);
    int32_t FindLinkupIndexForSeq(ue3::Reflection& refl, ue3::UObject* seq, int32_t targetBoneCount) const;
    void CacheBlakeAnimations(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              ue3::UObject* heroMeshComp, int32_t targetBoneCount);
    void ApplySeqToNode(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                        ue3::UObject* seqNode, AnimSlot slot, float rate, float startTime, bool loop, bool manualTick);
    void StartCrossfadeTo(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                          AnimSlot slot, float rate, float blendTime, bool loop, bool preservePhase,
                          float startAt = 0.0f);
    void PrepareAction(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                       const net::PacketPlayerState& targetState, float deltaTime);
    void IndexAnimSequences(ue3::Reflection& refl);
    bool BuildLinkup(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* seq,
                     const ue3::FName& name, int32_t& outLinkup);
    void WriteSlotBlendWeights(ue3::Reflection& refl, float wA, float wB);
    void UpdateAnimation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                         const net::PacketPlayerState& targetState, float deltaTime);
    void CalibrateExactZOffset(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* localHero);
    void UpdateHeadAndCamcorderTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                         const net::PacketPlayerState& targetState);
    void ApplyActorHidden(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor, bool hidden);
    void EnsurePuppetComponentsVisible(ue3::Reflection& refl, ue3::ProcessEventFn origPE);
    void SyncAttachedActorTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                    ue3::UObject* actor, const ue3::FVector& pos, const ue3::FRotator& rot);

    bool GetBoneWorldLocation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                              ue3::UObject* skelComp, const ue3::FName& boneName, ue3::FVector& outLoc) const;
    bool GetSocketWorldTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* skelComp, const ue3::FName& socketName,
                                 ue3::FVector& outLoc, ue3::FRotator& outRot) const;

    static bool InvokeSimpleBool(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* obj, ue3::UObject* fn, bool val);
    static bool IsLocomotionCycle(AnimSlot slot);
    bool IsAnimUsable(ue3::Reflection& refl, AnimSlot slot) const;

    // Klasy i funkcje UE3
    ue3::UObject* m_clsSkelActorSpawnable = nullptr;
    ue3::UObject* m_clsSkelActor          = nullptr;
    ue3::UObject* m_clsDynSMActorSpawn    = nullptr;
    ue3::UObject* m_clsAnimNodeSeq        = nullptr;

    ue3::UObject* m_fnSpawn               = nullptr;
    ue3::UObject* m_fnDestroy             = nullptr;
    ue3::UObject* m_fnSetLocation         = nullptr;
    ue3::UObject* m_fnSetRotation         = nullptr;
    ue3::UObject* m_fnSetHidden           = nullptr;
    ue3::UObject* m_fnSetCollision        = nullptr;
    ue3::UObject* m_fnSetPhysics          = nullptr;
    ue3::UObject* m_fnAttachComponent     = nullptr;
    ue3::UObject* m_fnDetachComponent     = nullptr;
    ue3::UObject* m_fnForceUpdateComps    = nullptr;
    ue3::UObject* m_fnSkelAttachComp      = nullptr;
    ue3::UObject* m_fnSkelDetachComp      = nullptr;

    ue3::UObject* m_fnCompSetHidden       = nullptr;
    ue3::UObject* m_fnCompSetOwnerNoSee   = nullptr;
    ue3::UObject* m_fnCompSetOnlyOwnerSee = nullptr;
    ue3::UObject* m_fnCompSetRotation     = nullptr;
    ue3::UObject* m_fnCompSetTranslation  = nullptr;
    ue3::UObject* m_fnCompSetScale        = nullptr;
    ue3::UObject* m_fnCompSetLightEnv     = nullptr;
    ue3::UObject* m_fnSetSkeletalMesh     = nullptr;
    ue3::UObject* m_fnSetAnimTreeTemplate = nullptr;
    ue3::UObject* m_fnSetStaticMesh       = nullptr;
    ue3::UObject* m_fnForceSkelUpdate     = nullptr;
    ue3::UObject* m_fnUpdateAnimations    = nullptr;
    ue3::UObject* m_fnFindAnimSequence    = nullptr;
    ue3::UObject* m_fnGetBoneLocation     = nullptr;
    ue3::UObject* m_fnGetSocketTransform  = nullptr;
    ue3::UObject* m_fnGetNumElements      = nullptr;
    ue3::UObject* m_fnGetMaterial         = nullptr;
    ue3::UObject* m_fnSetMaterial         = nullptr;
    ue3::UObject* m_fnCreateAndSetMIC     = nullptr;
    ue3::UObject* m_fnMicSetParent        = nullptr;
    ue3::UObject* m_fnMicSetTexture       = nullptr;
    ue3::UObject* m_fnMicSetVector        = nullptr;
    ue3::UObject* m_fnMicSetScalar        = nullptr;
    ue3::UObject* m_fnPlayAnim            = nullptr;

    // Offsety parametrow
    int m_spawnClassOff      = -1;
    int m_spawnLocOff        = -1;
    int m_spawnRotOff        = -1;
    int m_spawnNoColFailOff  = -1;
    int m_spawnNoFailOff     = -1;
    int m_spawnRetOff        = -1;
    int m_spawnParmsSize     = 0;

    int m_setLocVecOff       = -1;
    int m_setLocRetOff       = -1;
    int m_setLocParmsSize    = 0;
    int m_setRotRotOff       = -1;
    int m_setRotRetOff       = -1;
    int m_setRotParmsSize    = 0;
    int m_setHiddenBoolOff   = -1;
    int m_setHiddenParmsSize = 0;
    int           m_setColParmsSize          = 0;
    ue3::UObject* m_propForceUpdateTransOnly = nullptr;
    int           m_forceUpdateParmsSize     = 0;
    int m_setSkelMeshOff     = -1;
    int m_setSkelParmsSize   = 0;
    int m_setStatMeshOff     = -1;
    int m_setStatParmsSize   = 0;

    int m_findAnimNameOff    = -1;
    int m_findAnimRetOff     = -1;
    int m_findAnimParmsSize  = 0;

    int m_playAnimLoopOff    = -1;
    int m_playAnimRateOff    = -1;
    int m_playAnimStartOff   = -1;
    int m_playAnimParmsSize  = 0;

    int m_getBoneNameOff     = -1;
    int m_getBoneSpaceOff    = -1;
    int m_getBoneRetOff      = -1;
    int m_getBoneParmsSize   = 0;


    int m_getSockNameOff     = -1;
    int m_getSockLocOff      = -1;
    int m_getSockRotOff      = -1;
    int m_getSockSpaceOff    = -1;
    int m_getSockRetOff      = -1;
    int m_getSockParmsSize   = 0;

    // Offsety pol
    int m_smaSkelCompOff      = -1;
    int m_smaLightEnvOff      = -1;
    int m_dynSmCompOff        = -1;
    int m_dynLightEnvOff      = -1;
    int m_heroGlassesCompOff  = -1;
    int m_heroCameraMeshOff   = -1;
    int m_heroCamSocketOff    = -1;
    int m_staticMeshPropOff   = -1;
    int m_compBoundsScaleOff  = -1;
    int m_skelAttachCompOff   = -1;
    int m_skelAttachBoneOff   = -1;
    int m_skelAttachLocOff    = -1;
    int m_skelAttachRotOff    = -1;
    int m_skelAttachScaleOff  = -1;
    int m_skelAttachParmsSize = 0;
    int m_smcSkelMeshOff      = -1;
    int m_smcAnimationsOff    = -1;
    int m_smcTransOff         = -1;
    int m_smcRotOff           = -1;
    int m_smcLtwOff           = -1;
    int m_smcSpaceBasesOff    = -1;
    int m_smcUpdateFlagOff    = -1;
    int m_smcForceRefposeOff  = -1; // IntProperty!
    int m_actorLocOff         = -1;
    int m_actorRotOff         = -1;
    int m_actorDrawScaleOff   = -1;
    int m_actorDrawScale3DOff = -1;
    int m_pawnMeshCompOff     = -1;
    int m_pawnHeadBoneNameOff = -1;
    int m_heroHeadMeshCompOff = -1;
    int m_heroCleanBlakeOff   = -1;
    int m_heroDirtyBlakeOff   = -1;

    // Pola AnimNode / AnimNodeBlendBase / AnimNodeSlot / AnimNodeSequence / AnimSequence
    int           m_anNodeTotalWeightOff  = -1;
    int           m_anTickArrayIdxOff     = -1;
    ue3::UObject* m_propAnRelevant        = nullptr;
    ue3::UObject* m_propAnDisableCaching  = nullptr;
    int           m_blendChildrenOff      = -1;
    int           m_blendChildSize        = 0;
    int           m_blendChildAnimOff     = -1;
    int           m_blendChildWeightOff   = -1;
    int           m_blendChildBlendWOff   = -1;
    int           m_slotTargetWeightOff   = -1;
    int           m_slotBlendTimeOff      = -1;
    int           m_slotCustomChildIdxOff = -1;
    int           m_slotTargetChildIdxOff = -1;
    ue3::UObject* m_propSlotPlayingCustom = nullptr;
    int           m_seqLengthOff          = -1;

    int           m_ansAnimSeqOff         = -1;
    int           m_ansAnimSeqNameOff     = -1;
    int           m_ansAnimLinkupIdxOff   = -1;
    int           m_ansCurrentTimeOff     = -1;
    int           m_ansRateOff            = -1;
    ue3::UObject* m_propAnsPlaying        = nullptr;
    ue3::UObject* m_propAnsLooping        = nullptr;
    ue3::UObject* m_propAnsNoNotifies     = nullptr;
    ue3::UObject* m_propAnsZeroRootTrans  = nullptr;
    ue3::UObject* m_propAnsZeroRootRot    = nullptr;
    int           m_animSetLinkupCacheOff = -1;
    int           m_linkupStructSize      = 0;
    int           m_linkupBoneTableOff    = -1;

    // BoolProperties
    ue3::UObject* m_propActorHidden          = nullptr;
    ue3::UObject* m_propActorDeleteMe        = nullptr;
    ue3::UObject* m_propActorPendingDelete   = nullptr;
    ue3::UObject* m_propActorCollideWorld    = nullptr;
    ue3::UObject* m_propActorStatic          = nullptr;
    ue3::UObject* m_propActorMovable         = nullptr;
    ue3::UObject* m_propCompHiddenGame       = nullptr;
    ue3::UObject* m_propCompAttached         = nullptr;
    ue3::UObject* m_propCompAcceptsLights    = nullptr;
    ue3::UObject* m_propCompAcceptsDynLights = nullptr;
    ue3::UObject* m_propCompUsePrecompShad   = nullptr;
    ue3::UObject* m_propCompCastShadow       = nullptr;
    ue3::UObject* m_propCompCastDynShadow    = nullptr;
    ue3::UObject* m_propUpdateSkelNotRend    = nullptr;
    ue3::UObject* m_propTickAnimNotRend      = nullptr;
    ue3::UObject* m_propForceAttachments     = nullptr;
    ue3::UObject* m_propSkipBoneAtoms        = nullptr;
    ue3::UObject* m_propSkipTickAnimNodes    = nullptr;
    ue3::UObject* m_propNoSkelUpdate         = nullptr;
    ue3::UObject* m_propPauseAnims           = nullptr;

    // Cache animacji Blake'a (UAnimSequence* + FName + AnimLinkupIndex + SequenceLength)
    struct CachedAnim {
        ue3::UObject* seq       = nullptr;
        ue3::FName    fname{};
        int32_t       linkupIdx = 0;
        float         length    = 1.0f;
    };
    CachedAnim    m_anims[static_cast<size_t>(AnimSlot::Count)]{};
    bool          m_animsCached       = false;
    int32_t       m_boneCount         = 0;

    // Akcja partnera (bandaz, baterie, drzwi, przeskok, egzekucja...)
    ue3::UObject* m_clsAnimSequence   = nullptr;
    ue3::UObject* m_fnSetAnim         = nullptr;
    int           m_setAnimNameOff    = -1;
    int           m_seqNameOff        = -1;
    int           m_smcAnimSetsOff    = -1;
    std::unordered_multimap<uint32_t, ue3::UObject*> m_seqIndex; // ActionHash -> AnimSequence
    std::unordered_map<uint32_t, float> m_actionRetryAt;
    float         m_actionClock       = 0.0f;
    float         m_indexedAt         = -1.0e9f;
    uint32_t      m_actionHash        = 0;
    AnimSlot      m_actionSlot        = AnimSlot::Count;
    AnimSlot      m_currentAnimSlot   = AnimSlot::Count;
    float         m_currentAnimRate   = 1.0f;
    struct CollarBinding {
        collar::Matrix invHead{}, invNeck{};
        int head = -1, neck = -1, bones = 0;
        bool attempted = false, logged = false;
    } m_collar;
    ue3::UObject* m_fnMatchRefBone = nullptr;
    ue3::UObject* m_fnBoneMatrix = nullptr;
    int m_refInverseOff = -1;
    int m_matrixSize = 0, m_matrixIndex = -1, m_matrixResult = -1;
    ue3::FName    m_headBoneFName{};
    ue3::FName    m_camSocketFName{};

    // Stan 2-kanalowego cross-fadera (SkelMesh_AnimTree -> OLAnimNodeSlot_0 -> seqA/seqB)
    ue3::UObject* m_puppetAnimTree    = nullptr;
    ue3::UObject* m_puppetSlotNode    = nullptr;
    ue3::UObject* m_seqNodes[2]{};
    bool          m_seqManualTick[2]{};
    bool          m_pluggedSeqB       = false;
    bool          m_dualBlendReady    = false;
    int           m_activeCh          = 0;
    AnimSlot      m_chSlot[2]         = { AnimSlot::Count, AnimSlot::Count };
    float         m_chTime[2]         = { 0.0f, 0.0f };
    float         m_chRate[2]         = { 1.0f, 1.0f };
    bool          m_chLoop[2]         = { true, true };
    puppet_anim::Crossfade m_blend{};

    // Filtr predkosci + histereza ruchu + one-shoty (skok, ladowanie, kucanie, kamera)
    float         m_smoothVelX        = 0.0f;
    float         m_smoothVelY        = 0.0f;
    float         m_smoothVelZ        = 0.0f; // tylko drabina
    ue3::FVector  m_prevTargetLoc{};
    bool          m_hasPrevTargetLoc  = false;
    int           m_moveTier          = 0; // 0=Idle, 1=Walk, 2=Run
    int           m_moveDir           = 0; // 0=Fwd, 1=Bwd, 2=Left, 3=Right
    puppet_anim::AirState m_air{};
    bool          m_ladderRightHand   = false;
    int           m_lmLadder          = -1;
    int           m_lmBeam            = -1;
    int           m_leanSide          = 0;    // -1 w lewo, 1 w prawo
    float         m_leanRoll          = 0.0f; // przechyl calego ciala, gdy nie gra animacja wychylenia (radiany)
    float         m_headPitch         = 0.0f; // radiany, w gore dodatnio
    float         m_hurtSpeed         = 110.0f;
    float         m_hobbleSpeed       = 110.0f;
    float         m_hobbleRunSpeed    = 200.0f;
    int           m_heroHurtSpeedOff      = -1;
    int           m_heroHobbleSpeedOff    = -1;
    int           m_heroHobbleRunSpeedOff = -1;
    bool          m_wasCrouched       = false;
    bool          m_wasCamUp          = false;
    AnimSlot      m_oneShotSlot       = AnimSlot::Count;
    float         m_oneShotRemaining  = 0.0f;
    float         m_oneShotRate       = 1.0f;
    bool          m_oneShotInterruptOnMove = false;
    bool          m_camVisibleNow     = false;
    bool          m_lastCamHidden     = true;

    // Stan runtime (Game Thread)
    ue3::UObject* m_puppetActor       = nullptr;
    ue3::UObject* m_puppetSkelComp    = nullptr;
    ue3::UObject* m_puppetAnimNode    = nullptr; // Fallback single-node lub m_seqNodes[0]
    ue3::UObject* m_headActor         = nullptr;
    ue3::UObject* m_headStaticComp    = nullptr;
    ue3::UObject* m_camcorderActor    = nullptr;
    ue3::UObject* m_camcorderSkelComp = nullptr;
    ue3::UObject* m_lastAppliedMesh   = nullptr;
    ue3::UObject* m_lastHeroRef       = nullptr;
    // Rejestr WSZYSTKICH zespawnowanych aktorow puppeta (gwarancja 0 sierot / 3-go modelu po streamingu!)
    // Po GC pod starym adresem moze stac obcy obiekt, dlatego obok wskaznika trzymamy indeks i nazwe.
    struct OwnedActor {
        ue3::UObject* actor = nullptr;
        int32_t       index = -1;
        ue3::FName    name{};
    };
    std::vector<OwnedActor> m_ownedActors;
    bool m_loggedDestroy = false;
    void Own(ue3::Reflection& refl, ue3::UObject* actor);
    bool IsStillOurs(ue3::Reflection& refl, const OwnedActor& owned) const;
    bool InvokeDestroy(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor);

    ue3::FVector  m_curLoc{};
    uint16_t      m_curYawURU         = 0;
    uint16_t      m_curPitchURU       = 0;
    ue3::FRotator m_heroMeshBaseRot{};
    ue3::FRotator m_heroHeadBaseRot{};
    float         m_calibratedZOffset = 0.0f;
    bool          m_zCalibrated       = false;
    int           m_calibWaitFrames   = 0;
    bool          m_hasInitializedPos = false;
    bool m_inputSmoothed = false;
    bool          m_lastHidden        = false;
    bool          m_loggedFirstMove   = false;
    bool          m_loggedAnimVerify  = false;
    uint16_t      m_lastLoggedYaw     = 0;
    int           m_rotChangeLogs     = 0;
    bool           m_useExternalHeadMesh = false;
    bool           m_mergedBody = false;
    bool           m_isBlake12           = false;
    bool           m_headHiddenForExt    = false;
    bool           m_headAttachedToBone  = false;
    uint64_t       m_headGeneration = 0;
    unsigned       m_socketRefreshes = 0;
    int            m_forcedLodOff = -1;
    bool           m_wasRemoteDead       = false;
    float          m_visAuditTimer       = 0.0f;
    float          m_animVerifyTimer     = 0.0f;
    float          m_respawnCooldown     = 0.0f;
};

} // namespace o2coop
