#include "RemotePuppet.hpp"
#include "../ue3/NativeCall.hpp"
#include "../common/Logger.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace o2coop {

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::vector<ue3::UObject*> GetOrderedInputParams(ue3::Reflection& refl, ue3::UObject* fn, ue3::UObject** outRet = nullptr) {
    std::vector<ue3::UObject*> params;
    if (outRet) *outRet = nullptr;
    if (!fn) return params;
    for (ue3::UObject* c = refl.GetChildren(fn); c; c = refl.GetFieldNext(c)) {
        std::string cls = refl.GetObjectClassName(c);
        if (cls.find("Property") == std::string::npos) continue;
        if (refl.GetObjectName(c) == "ReturnValue") {
            if (outRet) *outRet = c;
            continue;
        }
        params.push_back(c);
    }
    std::sort(params.begin(), params.end(), [&](ue3::UObject* a, ue3::UObject* b) {
        return refl.GetPropertyOffset(a) < refl.GetPropertyOffset(b);
    });
    return params;
}

} // namespace

bool RemotePuppet::InvokeSimpleBool(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                    ue3::UObject* obj, ue3::UObject* fn, bool val) {
    if (!obj || !fn || !origPE) return false;
    uint16_t sz = refl.GetFunctionParmsSize(fn);
    if (sz == 0 || sz > 128) return false;
    auto params = GetOrderedInputParams(refl, fn);
    if (params.empty()) return false;
    uint8_t buf[128]{};
    int off = refl.GetPropertyOffset(params[0]);
    if (off < 0 || off + 4 > 128) return false;
    uint32_t mask = refl.GetBoolPropertyBitMask(params[0]);
    uint32_t v = val ? (mask ? mask : 1U) : 0U;
    std::memcpy(buf + off, &v, 4);
    origPE(obj, fn, buf, nullptr);
    return true;
}

bool RemotePuppet::IsLocomotionCycle(AnimSlot slot) {
    switch (slot) {
        case AnimSlot::WalkFwd:    case AnimSlot::WalkBwd:    case AnimSlot::WalkLeft:    case AnimSlot::WalkRight:
        case AnimSlot::RunFwd:     case AnimSlot::RunBwd:     case AnimSlot::RunLeft:     case AnimSlot::RunRight:
        case AnimSlot::CrouchFwd:  case AnimSlot::CrouchBwd:  case AnimSlot::CrouchLeft:  case AnimSlot::CrouchRight:
        case AnimSlot::CrawlFwd:   case AnimSlot::CrawlBwd:   case AnimSlot::CrawlLeft:   case AnimSlot::CrawlRight:
        case AnimSlot::BeamFwd:    case AnimSlot::BeamBwd:
        case AnimSlot::HurtFwd:    case AnimSlot::HurtBwd:    case AnimSlot::HurtLeft:    case AnimSlot::HurtRight:
        case AnimSlot::HobbleFwd:  case AnimSlot::HobbleBwd:  case AnimSlot::HobbleLeft:  case AnimSlot::HobbleRight:
        case AnimSlot::HobbleRunFwd:  case AnimSlot::HobbleRunBwd:
        case AnimSlot::HobbleRunLeft: case AnimSlot::HobbleRunRight:
            return true;
        default:
            return false;
    }
}

bool RemotePuppet::IsAnimUsable(ue3::Reflection& refl, AnimSlot slot) const {
    if (slot >= AnimSlot::Count) return false;
    const auto& anim = m_anims[static_cast<size_t>(slot)];
    return anim.linkupIdx >= 0 && IsObjectAlive(refl, anim.seq, 0x80);
}

void RemotePuppet::ResolveSymbols(ue3::Reflection& refl) {
    m_clsSkelActorSpawnable = refl.FindClass("Class Engine.SkeletalMeshActorSpawnable");
    if (!m_clsSkelActorSpawnable) m_clsSkelActorSpawnable = refl.FindClass("Class Engine.SkeletalMeshActorMATSpawnable");
    m_clsSkelActor       = refl.FindClass("Class Engine.SkeletalMeshActor");
    m_clsDynSMActorSpawn = refl.FindClass("Class Engine.DynamicSMActor_Spawnable");
    if (!m_clsDynSMActorSpawn) m_clsDynSMActorSpawn = refl.FindClass("Class Engine.DynamicSMActor");
    m_clsAnimNodeSeq     = refl.FindClass("Class Engine.AnimNodeSequence");

    m_fnSpawn               = refl.FindFunction("Function Engine.Actor.Spawn");
    m_fnDestroy             = refl.FindFunction("Function Engine.Actor.Destroy");
    m_fnSetLocation         = refl.FindFunction("Function Engine.Actor.SetLocation");
    m_fnSetRotation         = refl.FindFunction("Function Engine.Actor.SetRotation");
    m_fnSetHidden           = refl.FindFunction("Function Engine.Actor.SetHidden");
    m_fnSetCollision        = refl.FindFunction("Function Engine.Actor.SetCollision");
    m_fnSetPhysics          = refl.FindFunction("Function Engine.Actor.SetPhysics");
    m_fnAttachComponent     = refl.FindFunction("Function Engine.Actor.AttachComponent");
    m_fnDetachComponent     = refl.FindFunction("Function Engine.Actor.DetachComponent");
    m_fnForceUpdateComps    = refl.FindFunction("Function Engine.Actor.ForceUpdateComponents");
    m_fnSkelAttachComp      = refl.FindFunction("Function Engine.SkeletalMeshComponent.AttachComponent");
    m_fnSkelDetachComp      = refl.FindFunction("Function Engine.SkeletalMeshComponent.DetachComponent");

    m_fnCompSetHidden       = refl.FindFunction("Function Engine.PrimitiveComponent.SetHidden");
    m_fnCompSetOwnerNoSee   = refl.FindFunction("Function Engine.PrimitiveComponent.SetOwnerNoSee");
    m_fnCompSetOnlyOwnerSee = refl.FindFunction("Function Engine.PrimitiveComponent.SetOnlyOwnerSee");
    m_fnCompSetRotation     = refl.FindFunction("Function Engine.PrimitiveComponent.SetRotation");
    m_fnCompSetTranslation  = refl.FindFunction("Function Engine.PrimitiveComponent.SetTranslation");
    m_fnCompSetScale        = refl.FindFunction("Function Engine.PrimitiveComponent.SetScale");
    m_fnCompSetLightEnv     = refl.FindFunction("Function Engine.PrimitiveComponent.SetLightEnvironment");
    m_fnSetSkeletalMesh     = refl.FindFunction("Function Engine.SkeletalMeshComponent.SetSkeletalMesh");
    m_fnSetAnimTreeTemplate = refl.FindFunction("Function Engine.SkeletalMeshComponent.SetAnimTreeTemplate");
    m_fnSetStaticMesh       = refl.FindFunction("Function Engine.StaticMeshComponent.SetStaticMesh");
    m_fnForceSkelUpdate     = refl.FindFunction("Function Engine.SkeletalMeshComponent.ForceSkelUpdate");
    m_fnUpdateAnimations    = refl.FindFunction("Function Engine.SkeletalMeshComponent.UpdateAnimations");
    m_fnFindAnimSequence    = refl.FindFunction("Function Engine.SkeletalMeshComponent.FindAnimSequence");
    m_fnMatchRefBone = refl.FindFunction("Function Engine.SkeletalMeshComponent.MatchRefBone");
    m_fnBoneMatrix = refl.FindFunction("Function Engine.SkeletalMeshComponent.GetBoneMatrix");
    if (m_fnBoneMatrix) {
        m_matrixSize = refl.GetFunctionParmsSize(m_fnBoneMatrix);
        m_matrixIndex = refl.FindPropertyOffset(m_fnBoneMatrix, "BoneIndex");
        m_matrixResult = refl.FindPropertyOffset(m_fnBoneMatrix, "ReturnValue");
    }
    if (auto* mesh = refl.FindClass("Class Engine.SkeletalMesh"))
        m_refInverseOff = refl.FindPropertyOffset(mesh, "RefBasesInvMatrix");
    m_fnGetBoneLocation     = refl.FindFunction("Function Engine.SkeletalMeshComponent.GetBoneLocation");
    m_fnGetSocketTransform  = refl.FindFunction("Function Engine.SkeletalMeshComponent.GetSocketWorldLocationAndRotation");
    m_fnGetNumElements      = refl.FindFunction("Function Engine.MeshComponent.GetNumElements");
    m_fnGetMaterial         = refl.FindFunction("Function Engine.MeshComponent.GetMaterial");
    m_fnSetMaterial         = refl.FindFunction("Function Engine.MeshComponent.SetMaterial");
    m_fnCreateAndSetMIC     = refl.FindFunction("Function Engine.MeshComponent.CreateAndSetMaterialInstanceConstant");
    m_fnMicSetParent        = refl.FindFunction("Function Engine.MaterialInstanceConstant.SetParent");
    m_fnMicSetTexture       = refl.FindFunction("Function Engine.MaterialInstanceConstant.SetTextureParameterValue");
    m_fnMicSetVector        = refl.FindFunction("Function Engine.MaterialInstanceConstant.SetVectorParameterValue");
    m_fnMicSetScalar        = refl.FindFunction("Function Engine.MaterialInstanceConstant.SetScalarParameterValue");
    m_fnPlayAnim            = refl.FindFunction("Function Engine.AnimNodeSequence.PlayAnim");

    if (m_fnSpawn) {
        m_spawnClassOff     = refl.FindPropertyOffset(m_fnSpawn, "SpawnClass");
        m_spawnLocOff       = refl.FindPropertyOffset(m_fnSpawn, "SpawnLocation");
        m_spawnRotOff       = refl.FindPropertyOffset(m_fnSpawn, "SpawnRotation");
        m_spawnNoColFailOff = refl.FindPropertyOffset(m_fnSpawn, "bNoCollisionFail");
        m_spawnNoFailOff    = refl.FindPropertyOffset(m_fnSpawn, "bNoFail");
        m_spawnRetOff       = refl.FindPropertyOffset(m_fnSpawn, "ReturnValue");
        m_spawnParmsSize    = refl.GetFunctionParmsSize(m_fnSpawn);
    }
    if (m_fnSetLocation) {
        m_setLocVecOff    = refl.FindPropertyOffset(m_fnSetLocation, "NewLocation");
        m_setLocRetOff    = refl.FindPropertyOffset(m_fnSetLocation, "ReturnValue");
        m_setLocParmsSize = refl.GetFunctionParmsSize(m_fnSetLocation);
    }
    if (m_fnSetRotation) {
        m_setRotRotOff    = refl.FindPropertyOffset(m_fnSetRotation, "NewRotation");
        m_setRotRetOff    = refl.FindPropertyOffset(m_fnSetRotation, "ReturnValue");
        m_setRotParmsSize = refl.GetFunctionParmsSize(m_fnSetRotation);
    }
    if (m_fnSetHidden) {
        m_setHiddenBoolOff   = refl.FindPropertyOffset(m_fnSetHidden, "bNewHidden");
        m_setHiddenParmsSize = refl.GetFunctionParmsSize(m_fnSetHidden);
    }
    if (m_fnSetCollision) m_setColParmsSize = refl.GetFunctionParmsSize(m_fnSetCollision);
    if (m_fnForceUpdateComps) {
        m_propForceUpdateTransOnly = refl.FindProperty(m_fnForceUpdateComps, "bTransformOnly");
        m_forceUpdateParmsSize     = refl.GetFunctionParmsSize(m_fnForceUpdateComps);
    }
    if (m_fnSetSkeletalMesh) {
        m_setSkelMeshOff   = refl.FindPropertyOffset(m_fnSetSkeletalMesh, "NewMesh");
        m_setSkelParmsSize = refl.GetFunctionParmsSize(m_fnSetSkeletalMesh);
    }
    if (m_fnSetStaticMesh) {
        m_setStatMeshOff   = refl.FindPropertyOffset(m_fnSetStaticMesh, "NewMesh");
        m_setStatParmsSize = refl.GetFunctionParmsSize(m_fnSetStaticMesh);
    }
    if (m_fnSkelAttachComp) {
        m_skelAttachCompOff   = refl.FindPropertyOffset(m_fnSkelAttachComp, "Component");
        m_skelAttachBoneOff   = refl.FindPropertyOffset(m_fnSkelAttachComp, "BoneName");
        m_skelAttachLocOff    = refl.FindPropertyOffset(m_fnSkelAttachComp, "RelativeLocation");
        m_skelAttachRotOff    = refl.FindPropertyOffset(m_fnSkelAttachComp, "RelativeRotation");
        m_skelAttachScaleOff  = refl.FindPropertyOffset(m_fnSkelAttachComp, "RelativeScale");
        m_skelAttachParmsSize = refl.GetFunctionParmsSize(m_fnSkelAttachComp);
    }
    if (m_fnFindAnimSequence) {
        ue3::UObject* ret = nullptr;
        auto inP = GetOrderedInputParams(refl, m_fnFindAnimSequence, &ret);
        if (!inP.empty()) m_findAnimNameOff = refl.GetPropertyOffset(inP[0]);
        if (ret)          m_findAnimRetOff  = refl.GetPropertyOffset(ret);
        m_findAnimParmsSize = refl.GetFunctionParmsSize(m_fnFindAnimSequence);
    }
    if (m_fnPlayAnim) {
        m_playAnimLoopOff   = refl.FindPropertyOffset(m_fnPlayAnim, "bLoop");
        m_playAnimRateOff   = refl.FindPropertyOffset(m_fnPlayAnim, "InRate");
        m_playAnimStartOff  = refl.FindPropertyOffset(m_fnPlayAnim, "StartTime");
        m_playAnimParmsSize = refl.GetFunctionParmsSize(m_fnPlayAnim);
    }
    if (m_fnGetBoneLocation) {
        ue3::UObject* ret = nullptr;
        auto inP = GetOrderedInputParams(refl, m_fnGetBoneLocation, &ret);
        if (inP.size() >= 1) m_getBoneNameOff  = refl.GetPropertyOffset(inP[0]);
        if (inP.size() >= 2) m_getBoneSpaceOff = refl.GetPropertyOffset(inP[1]);
        if (ret)             m_getBoneRetOff   = refl.GetPropertyOffset(ret);
        m_getBoneParmsSize = refl.GetFunctionParmsSize(m_fnGetBoneLocation);
    }
    if (m_fnGetSocketTransform) {
        m_getSockNameOff   = refl.FindPropertyOffset(m_fnGetSocketTransform, "InSocketName");
        m_getSockLocOff    = refl.FindPropertyOffset(m_fnGetSocketTransform, "OutLocation");
        m_getSockRotOff    = refl.FindPropertyOffset(m_fnGetSocketTransform, "OutRotation");
        m_getSockSpaceOff  = refl.FindPropertyOffset(m_fnGetSocketTransform, "Space");
        m_getSockRetOff    = refl.FindPropertyOffset(m_fnGetSocketTransform, "ReturnValue");
        m_getSockParmsSize = refl.GetFunctionParmsSize(m_fnGetSocketTransform);
    }

    if (m_clsSkelActor) {
        m_smaSkelCompOff = refl.FindPropertyOffset(m_clsSkelActor, "SkeletalMeshComponent");
        m_smaLightEnvOff = refl.FindPropertyOffset(m_clsSkelActor, "LightEnvironment");
    }
    if (m_clsDynSMActorSpawn) {
        m_dynSmCompOff   = refl.FindPropertyOffset(m_clsDynSMActorSpawn, "StaticMeshComponent");
        m_dynLightEnvOff = refl.FindPropertyOffset(m_clsDynSMActorSpawn, "LightEnvironment");
    }
    if (auto* clsStatComp = refl.FindClass("Class Engine.StaticMeshComponent")) {
        m_staticMeshPropOff  = refl.FindPropertyOffset(clsStatComp, "StaticMesh");
        m_compBoundsScaleOff = refl.FindPropertyOffset(clsStatComp, "BoundsScale");
        m_forcedLodOff = refl.FindPropertyOffset(clsStatComp, "ForcedLodModel");
        m_propCompCastShadow    = refl.FindProperty(clsStatComp, "CastShadow");
        m_propCompCastDynShadow = refl.FindProperty(clsStatComp, "bCastDynamicShadow");
    }
    if (auto* clsActor = refl.FindClass("Class Engine.Actor")) {
        m_actorLocOff            = refl.FindPropertyOffset(clsActor, "Location");
        m_actorRotOff            = refl.FindPropertyOffset(clsActor, "Rotation");
        m_actorDrawScaleOff      = refl.FindPropertyOffset(clsActor, "DrawScale");
        m_actorDrawScale3DOff    = refl.FindPropertyOffset(clsActor, "DrawScale3D");
        m_propActorHidden        = refl.FindProperty(clsActor, "bHidden");
        m_propActorDeleteMe      = refl.FindProperty(clsActor, "bDeleteMe");
        m_propActorPendingDelete = refl.FindProperty(clsActor, "bPendingDelete");
        m_propActorCollideWorld  = refl.FindProperty(clsActor, "bCollideWorld");
        m_propActorStatic        = refl.FindProperty(clsActor, "bStatic");
        m_propActorMovable       = refl.FindProperty(clsActor, "bMovable");
    }
    if (auto* clsSmc = refl.FindClass("Class Engine.SkeletalMeshComponent")) {
        m_smcSkelMeshOff           = refl.FindPropertyOffset(clsSmc, "SkeletalMesh");
        m_smcAnimationsOff         = refl.FindPropertyOffset(clsSmc, "Animations");
        m_smcAnimSetsOff           = refl.FindPropertyOffset(clsSmc, "AnimSets");
        m_smcTransOff              = refl.FindPropertyOffset(clsSmc, "Translation");
        m_smcRotOff                = refl.FindPropertyOffset(clsSmc, "Rotation");
        m_smcLtwOff                = refl.FindPropertyOffset(clsSmc, "LocalToWorld");
        m_smcSpaceBasesOff         = refl.FindPropertyOffset(clsSmc, "SpaceBases");
        m_smcUpdateFlagOff         = refl.FindPropertyOffset(clsSmc, "MeshComponentUpdateFlag");
        m_smcForceRefposeOff       = refl.FindPropertyOffset(clsSmc, "bForceRefpose"); // IntProperty!
        m_propCompHiddenGame       = refl.FindProperty(clsSmc, "HiddenGame");
        m_propCompAttached         = refl.FindProperty(clsSmc, "bAttached");
        m_propCompAcceptsLights    = refl.FindProperty(clsSmc, "bAcceptsLights");
        m_propCompAcceptsDynLights = refl.FindProperty(clsSmc, "bAcceptsDynamicLights");
        m_propCompUsePrecompShad   = refl.FindProperty(clsSmc, "bUsePrecomputedShadows");
        m_propUpdateSkelNotRend    = refl.FindProperty(clsSmc, "bUpdateSkelWhenNotRendered");
        m_propTickAnimNotRend      = refl.FindProperty(clsSmc, "bTickAnimNodesWhenNotRendered");
        m_propForceAttachments     = refl.FindProperty(clsSmc, "bForceUpdateAttachmentsInTick");
        m_propSkipBoneAtoms        = refl.FindProperty(clsSmc, "bSkipGetBoneAtoms");
        m_propSkipTickAnimNodes    = refl.FindProperty(clsSmc, "bSkipTickAnimNodes");
        m_propNoSkelUpdate         = refl.FindProperty(clsSmc, "bNoSkeletonUpdate");
        m_propPauseAnims           = refl.FindProperty(clsSmc, "bPauseAnims");
    }
    if (auto* clsAn = refl.FindClass("Class Engine.AnimNode")) {
        m_anNodeTotalWeightOff = refl.FindPropertyOffset(clsAn, "NodeTotalWeight");
        m_anTickArrayIdxOff    = refl.FindPropertyOffset(clsAn, "TickArrayIndex");
        m_propAnRelevant       = refl.FindProperty(clsAn, "bRelevant");
        m_propAnDisableCaching = refl.FindProperty(clsAn, "bDisableCaching");
    }
    if (auto* clsBb = refl.FindClass("Class Engine.AnimNodeBlendBase")) {
        m_blendChildrenOff = refl.FindPropertyOffset(clsBb, "Children");
    }
    if (auto* stChild = refl.FindObjectByFullName("ScriptStruct Engine.AnimNodeBlendBase.AnimBlendChild")) {
        m_blendChildSize      = refl.GetStructSize(stChild);
        m_blendChildAnimOff   = refl.FindPropertyOffset(stChild, "Anim");
        m_blendChildWeightOff = refl.FindPropertyOffset(stChild, "Weight");
        m_blendChildBlendWOff = refl.FindPropertyOffset(stChild, "BlendWeight");
    }
    if (auto* clsSlot = refl.FindClass("Class Engine.AnimNodeSlot")) {
        m_slotTargetWeightOff   = refl.FindPropertyOffset(clsSlot, "TargetWeight");
        m_slotBlendTimeOff      = refl.FindPropertyOffset(clsSlot, "BlendTimeToGo");
        m_slotCustomChildIdxOff = refl.FindPropertyOffset(clsSlot, "CustomChildIndex");
        m_slotTargetChildIdxOff = refl.FindPropertyOffset(clsSlot, "TargetChildIndex");
        m_propSlotPlayingCustom = refl.FindProperty(clsSlot, "bIsPlayingCustomAnim");
    }
    if (auto* clsSeq = refl.FindClass("Class Engine.AnimSequence")) {
        m_seqLengthOff    = refl.FindPropertyOffset(clsSeq, "SequenceLength");
        m_seqNameOff      = refl.FindPropertyOffset(clsSeq, "SequenceName");
        m_clsAnimSequence = clsSeq;
    }
    m_fnSetAnim = refl.FindFunction("Function Engine.AnimNodeSequence.SetAnim");
    if (m_fnSetAnim) m_setAnimNameOff = refl.FindPropertyOffset(m_fnSetAnim, "Sequence");
    if (m_clsAnimNodeSeq) {
        m_ansAnimSeqOff        = refl.FindPropertyOffset(m_clsAnimNodeSeq, "AnimSeq");
        m_ansAnimSeqNameOff    = refl.FindPropertyOffset(m_clsAnimNodeSeq, "AnimSeqName");
        m_ansAnimLinkupIdxOff  = refl.FindPropertyOffset(m_clsAnimNodeSeq, "AnimLinkupIndex");
        m_ansCurrentTimeOff    = refl.FindPropertyOffset(m_clsAnimNodeSeq, "CurrentTime");
        m_ansRateOff           = refl.FindPropertyOffset(m_clsAnimNodeSeq, "Rate");
        m_propAnsPlaying       = refl.FindProperty(m_clsAnimNodeSeq, "bPlaying");
        m_propAnsLooping       = refl.FindProperty(m_clsAnimNodeSeq, "bLooping");
        m_propAnsNoNotifies    = refl.FindProperty(m_clsAnimNodeSeq, "bNoNotifies");
        m_propAnsZeroRootTrans = refl.FindProperty(m_clsAnimNodeSeq, "bZeroRootTranslation");
        m_propAnsZeroRootRot   = refl.FindProperty(m_clsAnimNodeSeq, "bZeroRootRotation");
    }
    if (auto* clsAnimSet = refl.FindClass("Class Engine.AnimSet")) {
        m_animSetLinkupCacheOff = refl.FindPropertyOffset(clsAnimSet, "LinkupCache");
    }
    if (auto* structLinkup = refl.FindObjectByFullName("ScriptStruct Engine.AnimSet.AnimSetMeshLinkup")) {
        m_linkupStructSize   = refl.GetStructSize(structLinkup);
        m_linkupBoneTableOff = refl.FindPropertyOffset(structLinkup, "BoneToTrackTable");
    }
    if (auto* clsPawn = refl.FindClass("Class Engine.Pawn")) {
        m_pawnMeshCompOff = refl.FindPropertyOffset(clsPawn, "Mesh");
    }
    if (auto* clsOLPawn = refl.FindClass("Class OLGame.OLPawn")) {
        m_pawnHeadBoneNameOff = refl.FindPropertyOffset(clsOLPawn, "HeadBoneName");
    }
    if (auto* clsHero = refl.FindClass("Class OLGame.OLHero")) {
        m_heroHeadMeshCompOff = refl.FindPropertyOffset(clsHero, "HeadMesh");
        m_heroGlassesCompOff  = refl.FindPropertyOffset(clsHero, "GlassesMesh");
        m_heroCameraMeshOff   = refl.FindPropertyOffset(clsHero, "CameraMesh");
        m_heroCamSocketOff    = refl.FindPropertyOffset(clsHero, "CamcorderSocketBoneName");
        m_heroCleanBlakeOff   = refl.FindPropertyOffset(clsHero, "CleanBlakeMesh");
        m_heroDirtyBlakeOff   = refl.FindPropertyOffset(clsHero, "DirtyBlakeMesh");
        m_heroHurtSpeedOff      = refl.FindPropertyOffset(clsHero, "LimpingWalkSpeed");
        m_heroHobbleSpeedOff    = refl.FindPropertyOffset(clsHero, "HobblingWalkSpeed");
        m_heroHobbleRunSpeedOff = refl.FindPropertyOffset(clsHero, "HobblingRunSpeed");
    }
    m_lmLadder = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Ladder", -1);
    m_lmBeam   = refl.FindEnumValue("Enum OLGame.OLPawn.ELocomotionMode", "LM_Beam", -1);

    O2_LOG_INFO("RemotePuppet: symbols ready | Spawnable=%p DynSM=%p SetAnimTree=%p GetSock=%p SlotChOff=0x%X(sz=0x%X)",
                m_clsSkelActorSpawnable, m_clsDynSMActorSpawn, m_fnSetAnimTreeTemplate,
                m_fnGetSocketTransform, m_blendChildrenOff, m_blendChildSize);
}

void RemotePuppet::ResetOnMapChange() {
    m_puppetActor       = nullptr;
    m_puppetSkelComp    = nullptr;
    m_puppetAnimNode    = nullptr;
    m_puppetAnimTree    = nullptr;
    m_puppetSlotNode    = nullptr;
    m_seqNodes[0]       = nullptr;
    m_seqNodes[1]       = nullptr;
    m_seqManualTick[0]  = false;
    m_seqManualTick[1]  = false;
    m_pluggedSeqB       = false;
    m_dualBlendReady    = false;
    m_activeCh          = 0;
    m_chSlot[0]         = AnimSlot::Count;
    m_chSlot[1]         = AnimSlot::Count;
    m_chTime[0]         = 0.0f;
    m_chTime[1]         = 0.0f;
    m_chRate[0]         = 1.0f;
    m_chRate[1]         = 1.0f;
    m_chLoop[0]         = true;
    m_chLoop[1]         = true;
    m_blend             = {};

    m_collar = {};
    m_headBoneFName = {};
    m_headActor         = nullptr;
    m_headStaticComp    = nullptr;
    m_camcorderActor    = nullptr;
    m_camcorderSkelComp = nullptr;
    m_lastAppliedMesh   = nullptr;
    m_lastHeroRef       = nullptr;
    m_animsCached       = false;
    m_currentAnimSlot   = AnimSlot::Count;
    for (auto& a : m_anims) a = {};
    m_boneCount  = 0;
    m_seqIndex.clear();
    m_actionRetryAt.clear();
    m_indexedAt  = -1.0e9f;
    m_actionHash = 0;
    m_actionSlot = AnimSlot::Count;

    m_smoothVelX             = 0.0f;
    m_smoothVelY             = 0.0f;
    m_smoothVelZ             = 0.0f;
    m_hasPrevTargetLoc       = false;
    m_moveTier               = 0;
    m_moveDir                = 0;
    m_air                    = {};
    m_ladderRightHand        = false;
    m_leanSide               = 0;
    m_leanRoll               = 0.0f;
    m_headPitch              = 0.0f;
    m_wasCrouched            = false;
    m_wasCamUp               = false;
    m_oneShotSlot            = AnimSlot::Count;
    m_oneShotRemaining       = 0.0f;
    m_oneShotRate            = 1.0f;
    m_oneShotInterruptOnMove = false;
    m_camVisibleNow          = false;
    m_lastCamHidden          = true;

    m_zCalibrated       = false;
    m_calibratedZOffset = 0.0f;
    m_calibWaitFrames   = 0;
    m_hasInitializedPos = false;
    m_curPitchURU       = 0;
    m_lastHidden        = false;
    m_loggedFirstMove   = false;
    m_loggedAnimVerify  = false;
    m_lastLoggedYaw     = 0;
    m_rotChangeLogs     = 0;
    m_mergedBody        = false;
    m_isBlake12         = false;
    m_headHiddenForExt   = false;
    m_headAttachedToBone = false;
    m_wasRemoteDead      = false;
    m_visAuditTimer      = 0.0f;
    m_animVerifyTimer    = 0.0f;
    m_respawnCooldown    = 0.4f;
}

bool RemotePuppet::IsObjectAlive(ue3::Reflection& refl, ue3::UObject* obj, size_t minSize) const {
    if (!obj || !refl.IsReadablePtr(obj, minSize)) return false;
    auto* gObjects = refl.GObjects();
    if (!gObjects || !gObjects->Data || gObjects->Count <= 0) return false;
    int32_t idx = refl.GetObjectIndex(obj);
    return (idx >= 0 && idx < gObjects->Count && gObjects->Data[idx] == obj);
}

void RemotePuppet::DestroyPuppet(ue3::Reflection& refl, ue3::ProcessEventFn origPE, bool invokeDestroy) {
    // Bezpieczne odpiecie recznie wpietego seqB ze slotu AnimTree zanim UE3 zniszczy komponent / GC!
    if (invokeDestroy && m_pluggedSeqB && m_puppetSlotNode && IsObjectAlive(refl, m_puppetSlotNode, 0x120) &&
        m_blendChildrenOff >= 0 && m_blendChildSize >= 16 && m_blendChildAnimOff >= 0) {
        ue3::TArray<uint8_t> ch{};
        if (refl.ReadAt(m_puppetSlotNode, m_blendChildrenOff, ch) && ch.Data && ch.Count >= 2 &&
            refl.IsReadablePtr(ch.Data, static_cast<size_t>(ch.Count) * static_cast<size_t>(m_blendChildSize))) {
            uint8_t* e1 = ch.Data + static_cast<size_t>(m_blendChildSize);
            ue3::UObject* nullObj = nullptr;
            std::memcpy(e1 + m_blendChildAnimOff, &nullObj, sizeof(ue3::UObject*));
            WriteSlotBlendWeights(refl, 1.0f, 0.0f);
        }
        m_pluggedSeqB = false;
    }

    if (invokeDestroy && m_headAttachedToBone && m_fnSkelDetachComp && origPE &&
        m_puppetSkelComp && IsObjectAlive(refl, m_puppetSkelComp, 0x100) &&
        m_headStaticComp && IsObjectAlive(refl, m_headStaticComp, 0x100)) {
        auto dIn = GetOrderedInputParams(refl, m_fnSkelDetachComp);
        uint16_t dsz = refl.GetFunctionParmsSize(m_fnSkelDetachComp);
        if (!dIn.empty() && dsz <= 64) {
            uint8_t dp[64]{};
            int doff = refl.GetPropertyOffset(dIn[0]);
            if (doff >= 0 && doff + 8 <= 64) {
                std::memcpy(dp + doff, &m_headStaticComp, sizeof(ue3::UObject*));
                origPE(m_puppetSkelComp, m_fnSkelDetachComp, dp, nullptr);
            }
        }
        m_headAttachedToBone = false;
    }

    if (invokeDestroy && m_fnDestroy && origPE) {
        auto safeDestroy = [&](ue3::UObject* act) {
            if (!IsObjectAlive(refl, act, 0x100)) return;
            bool deleted = false;
            if (m_propActorDeleteMe && refl.ReadBoolProperty(act, m_propActorDeleteMe, deleted) && deleted) return;
            bool pendDel = false;
            if (m_propActorPendingDelete && refl.ReadBoolProperty(act, m_propActorPendingDelete, pendDel) && pendDel) return;
            ApplyActorHidden(refl, origPE, act, true);
            if (InvokeDestroy(refl, origPE, act))
                std::erase_if(m_ownedActors, [act](const OwnedActor& o) { return o.actor == act; });
        };
        auto detachLE = [&](ue3::UObject* comp) {
            if (IsObjectAlive(refl, comp, 0x100) && m_fnCompSetLightEnv) {
                auto leIn = GetOrderedInputParams(refl, m_fnCompSetLightEnv);
                if (!leIn.empty() && refl.GetFunctionParmsSize(m_fnCompSetLightEnv) <= 32) {
                    uint8_t lp[32]{};
                    origPE(comp, m_fnCompSetLightEnv, lp, nullptr);
                }
            }
        };
        detachLE(m_camcorderSkelComp);
        detachLE(m_headStaticComp);
        safeDestroy(m_camcorderActor);
        safeDestroy(m_headActor);
        safeDestroy(m_puppetActor);
    }
    ResetOnMapChange();
}

void RemotePuppet::Own(ue3::Reflection& refl, ue3::UObject* actor) {
    m_ownedActors.push_back({ actor, refl.GetObjectIndex(actor), refl.GetObjectFName(actor) });
}

bool RemotePuppet::IsStillOurs(ue3::Reflection& refl, const OwnedActor& owned) const {
    if (!IsObjectAlive(refl, owned.actor, 0x100) || refl.GetObjectIndex(owned.actor) != owned.index) return false;
    const auto name = refl.GetObjectFName(owned.actor);
    return name.Index == owned.name.Index && name.Number == owned.name.Number;
}

bool RemotePuppet::InvokeDestroy(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor) {
    uint8_t parms[32]{};
    bool numbered = false;
    {
        ue3::ScopedNativeCall native(refl, m_fnDestroy, 279);
        numbered = native.Active();
        origPE(actor, m_fnDestroy, parms, nullptr);
    }
    bool deleted = !IsObjectAlive(refl, actor, 0x100);
    if (!deleted && m_propActorDeleteMe) refl.ReadBoolProperty(actor, m_propActorDeleteMe, deleted);
    if (!m_loggedDestroy) {
        m_loggedDestroy = true;
        if (deleted) O2_LOG_INFO("RemotePuppet: usuwanie aktorow dziala (iNative=%d)", numbered ? 279 : 0);
        else         O2_LOG_WARN("RemotePuppet: gra nie usunela aktora partnera (iNative=%d), zostaje ukryty", numbered ? 279 : 0);
    }
    return deleted;
}

void RemotePuppet::PurgeOrphanActors(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                     ue3::UObject* localHero, bool destroyCurrent) {
    if (m_ownedActors.empty()) return;
    ue3::UObject* heroOuter = (localHero && IsObjectAlive(refl, localHero, 0x100)) ? refl.GetOuter(localHero) : nullptr;
    std::vector<OwnedActor> survivors;
    survivors.reserve(m_ownedActors.size());
    int destroyedCount = 0;

    const auto owned = std::move(m_ownedActors);
    m_ownedActors.clear();
    for (const auto& entry : owned) {
        ue3::UObject* act = entry.actor;
        if (!IsStillOurs(refl, entry)) continue;
        bool isCurrent = (!destroyCurrent) && (act == m_puppetActor || act == m_headActor || act == m_camcorderActor);
        if (isCurrent) {
            survivors.push_back(entry);
            continue;
        }
        bool deleted = false, pendDel = false;
        if ((m_propActorDeleteMe && refl.ReadBoolProperty(act, m_propActorDeleteMe, deleted) && deleted) ||
            (m_propActorPendingDelete && refl.ReadBoolProperty(act, m_propActorPendingDelete, pendDel) && pendDel)) {
            continue;
        }
        ue3::UObject* actOuter = refl.GetOuter(act);
        if (heroOuter && actOuter == heroOuter && origPE && m_fnDestroy) {
            ApplyActorHidden(refl, origPE, act, true);
            if (InvokeDestroy(refl, origPE, act)) ++destroyedCount;
        } else if (!heroOuter) {
            survivors.push_back(entry);
        }
    }
    m_ownedActors.swap(survivors);
    if (destroyedCount > 0) {
        O2_LOG_INFO("RemotePuppet: usunieto %d osieroconych aktorow puppeta (0 duplikatow w poziomie!)", destroyedCount);
    }
}

bool RemotePuppet::IsAliveInLevel(ue3::Reflection& refl, ue3::UObject* localHero) const {
    return IsPuppetAliveInSameLevel(refl, localHero);
}

bool RemotePuppet::IsPuppetAliveInSameLevel(ue3::Reflection& refl, ue3::UObject* localHero) const {
    if (!IsObjectAlive(refl, m_puppetActor, 0x200) || !IsObjectAlive(refl, localHero, 0x200)) return false;

    bool deleted = false;
    if (m_propActorDeleteMe && refl.ReadBoolProperty(m_puppetActor, m_propActorDeleteMe, deleted) && deleted) {
        return false;
    }
    bool pendDel = false;
    if (m_propActorPendingDelete && refl.ReadBoolProperty(m_puppetActor, m_propActorPendingDelete, pendDel) && pendDel) {
        return false;
    }
    ue3::UObject* puppetOuter = refl.GetOuter(m_puppetActor);
    ue3::UObject* heroOuter   = refl.GetOuter(localHero);
    if (!puppetOuter || !heroOuter || puppetOuter != heroOuter) return false;
    if (m_clsSkelActor && !refl.IsA(m_puppetActor, m_clsSkelActor)) return false;
    if (m_puppetSkelComp && !IsObjectAlive(refl, m_puppetSkelComp, 0x100)) return false;
    return true;
}

void RemotePuppet::ApplyActorHidden(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* actor, bool hidden) {
    if (!actor || !origPE) return;
    // WAŻNE: Wywołujemy najpierw natywne Actor::SetHidden(hidden), zanim cokolwiek zapiszemy do bHidden,
    // ponieważ UE3 w AActor::SetHidden sprawdza (bHidden != bNewHidden) i pomija ponowne podpięcie komponentów!
    if (m_fnSetHidden && m_setHiddenBoolOff >= 0 && m_setHiddenParmsSize <= 64) {
        uint8_t parms[64]{};
        uint32_t flag = hidden ? 1U : 0U;
        std::memcpy(parms + m_setHiddenBoolOff, &flag, 4);
        origPE(actor, m_fnSetHidden, parms, nullptr);
    } else if (m_propActorHidden) {
        refl.WriteBoolProperty(actor, m_propActorHidden, hidden);
    }
}

void RemotePuppet::EnsurePuppetComponentsVisible(ue3::Reflection& refl, ue3::ProcessEventFn origPE) {
    if (!m_puppetActor || !origPE || !IsObjectAlive(refl, m_puppetActor, 0x100)) return;
    ApplyActorHidden(refl, origPE, m_puppetActor, false);
    if (m_puppetSkelComp && IsObjectAlive(refl, m_puppetSkelComp, 0x100)) {
        InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetOwnerNoSee, false);
        InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetOnlyOwnerSee, false);
        InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetHidden, false);
        if (m_propCompHiddenGame) refl.WriteBoolProperty(m_puppetSkelComp, m_propCompHiddenGame, false);
        bool attached = true;
        if (m_propCompAttached) refl.ReadBoolProperty(m_puppetSkelComp, m_propCompAttached, attached);
        if (!attached && m_fnAttachComponent) {
            auto inP = GetOrderedInputParams(refl, m_fnAttachComponent);
            uint16_t sz = refl.GetFunctionParmsSize(m_fnAttachComponent);
            if (!inP.empty() && sz <= 64) {
                uint8_t ap[64]{};
                int off = refl.GetPropertyOffset(inP[0]);
                if (off >= 0 && off + 8 <= 64) {
                    std::memcpy(ap + off, &m_puppetSkelComp, sizeof(ue3::UObject*));
                    origPE(m_puppetActor, m_fnAttachComponent, ap, nullptr);
                }
            }
        }
        if (m_fnForceUpdateComps && m_forceUpdateParmsSize <= 64) {
            uint8_t fup[64]{};
            origPE(m_puppetActor, m_fnForceUpdateComps, fup, nullptr);
        }
        if (m_fnForceSkelUpdate) {
            uint8_t skp[32]{};
            origPE(m_puppetSkelComp, m_fnForceSkelUpdate, skp, nullptr);
        }
    }
}

bool RemotePuppet::GetBoneWorldLocation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        ue3::UObject* skelComp, const ue3::FName& boneName, ue3::FVector& outLoc) const {
    if (!skelComp || !origPE || !m_fnGetBoneLocation || boneName.Index <= 0) return false;
    if (m_getBoneParmsSize <= 0 || m_getBoneParmsSize > 96 ||
        m_getBoneNameOff < 0 || m_getBoneNameOff > m_getBoneParmsSize - int(sizeof(boneName)) ||
        m_getBoneRetOff < 0 || m_getBoneRetOff > m_getBoneParmsSize - int(sizeof(outLoc)) ||
        (m_getBoneSpaceOff >= 0 && m_getBoneSpaceOff > m_getBoneParmsSize - 4)) return false;

    uint8_t parms[96]{};
    std::memcpy(parms + m_getBoneNameOff, &boneName, sizeof(ue3::FName));
    if (m_getBoneSpaceOff >= 0) {
        int32_t worldSpace = 0; // 0 = World space w UE3 GetBoneLocation
        std::memcpy(parms + m_getBoneSpaceOff, &worldSpace, 4);
    }
    origPE(skelComp, m_fnGetBoneLocation, parms, nullptr);
    std::memcpy(&outLoc, parms + m_getBoneRetOff, sizeof(ue3::FVector));
    return std::isfinite(outLoc.X) && std::isfinite(outLoc.Y) && std::isfinite(outLoc.Z);
}

bool RemotePuppet::GetSocketWorldTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                           ue3::UObject* skelComp, const ue3::FName& socketName,
                                           ue3::FVector& outLoc, ue3::FRotator& outRot) const {
    if (!skelComp || !origPE || !m_fnGetSocketTransform || socketName.Index <= 0) return false;
    if (m_getSockNameOff < 0 || m_getSockLocOff < 0 || m_getSockRotOff < 0 || m_getSockParmsSize <= 0 || m_getSockParmsSize > 128) {
        return false;
    }
    uint8_t parms[128]{};
    std::memcpy(parms + m_getSockNameOff, &socketName, sizeof(ue3::FName));
    if (m_getSockSpaceOff >= 0) {
        int32_t worldSpace = 0;
        std::memcpy(parms + m_getSockSpaceOff, &worldSpace, 4);
    }
    origPE(skelComp, m_fnGetSocketTransform, parms, nullptr);
    if (m_getSockRetOff >= 0) {
        uint32_t ret = 0;
        std::memcpy(&ret, parms + m_getSockRetOff, 4);
        if (ret == 0) return false;
    }
    std::memcpy(&outLoc, parms + m_getSockLocOff, sizeof(ue3::FVector));
    std::memcpy(&outRot, parms + m_getSockRotOff, sizeof(ue3::FRotator));
    return true;
}

int32_t RemotePuppet::FindLinkupIndexForSeq(ue3::Reflection& refl, ue3::UObject* seq, int32_t targetBoneCount) const {
    if (!seq || m_animSetLinkupCacheOff < 0 || m_linkupStructSize < 16 || m_linkupBoneTableOff < 0) return 0;
    ue3::UObject* animSet = refl.GetOuter(seq);
    if (!animSet || !refl.IsReadablePtr(animSet, static_cast<size_t>(m_animSetLinkupCacheOff) + 16)) return 0;

    ue3::TArray<uint8_t> cache{};
    if (!refl.ReadAt(animSet, m_animSetLinkupCacheOff, cache) || !cache.Data || cache.Count <= 0 || cache.Count > 256) {
        return 0;
    }
    if (!refl.IsReadablePtr(cache.Data, static_cast<size_t>(cache.Count) * static_cast<size_t>(m_linkupStructSize))) {
        return 0;
    }

    if (targetBoneCount > 0) {
        for (int32_t i = 0; i < cache.Count; ++i) {
            const uint8_t* entry = cache.Data + static_cast<size_t>(i) * static_cast<size_t>(m_linkupStructSize);
            ue3::TArray<int32_t> boneToTrack{};
            std::memcpy(&boneToTrack, entry + m_linkupBoneTableOff, sizeof(boneToTrack));
            if (boneToTrack.Count == targetBoneCount) {
                return i;
            }
        }
        return -1; // Brak zgodnego linkupu dla tej liczby kosci (np. 75 vs 67 w Blake12) — NIE uzywamy!
    }
    return 0;
}

void RemotePuppet::CacheBlakeAnimations(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                        ue3::UObject* heroMeshComp, int32_t targetBoneCount) {
    if (m_animsCached || !heroMeshComp || !origPE || !m_fnFindAnimSequence) return;
    if (m_findAnimNameOff < 0 || m_findAnimRetOff < 0 || m_findAnimParmsSize <= 0 || m_findAnimParmsSize > 64) return;

    auto lookupOne = [&](AnimSlot slot, std::initializer_list<const char*> candidates) {
        for (const char* cname : candidates) {
            int32_t idx = refl.FindNameIndex(cname);
            if (idx <= 0) continue;
            ue3::FName fn{ idx, 0 };
            uint8_t parms[64]{};
            std::memcpy(parms + m_findAnimNameOff, &fn, sizeof(ue3::FName));
            origPE(heroMeshComp, m_fnFindAnimSequence, parms, nullptr);
            ue3::UObject* seq = nullptr;
            std::memcpy(&seq, parms + m_findAnimRetOff, sizeof(ue3::UObject*));
            if (seq && refl.IsReadablePtr(seq, 0x80)) {
                int32_t linkup = FindLinkupIndexForSeq(refl, seq, targetBoneCount);
                if (targetBoneCount > 0 && linkup < 0) continue;
                float len = 1.0f;
                if (m_seqLengthOff >= 0) {
                    float rawLen = 0.0f;
                    if (refl.ReadAt(seq, m_seqLengthOff, rawLen) && rawLen > 0.05f && rawLen < 60.0f) {
                        len = rawLen;
                    }
                }
                m_anims[static_cast<size_t>(slot)] = { seq, fn, linkup, len };
                return;
            }
        }
    };

    lookupOne(AnimSlot::StandIdle,       { "player_stand_idle", "player_stand_breathe_idle", "stand_idle" });
    lookupOne(AnimSlot::StandCamIdle,    { "player_camcorder_idle", "player_stand_idle" });
    lookupOne(AnimSlot::StandCamRaise,   { "player_camcorder_raise", "player_camcorder_idle" });
    lookupOne(AnimSlot::StandCamLower,   { "player_camcorder_lower", "player_stand_idle" });
    lookupOne(AnimSlot::WalkFwd,         { "player_walk_forward", "walk_fwd_med_cycle" });
    lookupOne(AnimSlot::WalkBwd,         { "player_walk_backward", "player_walk_forward" });
    lookupOne(AnimSlot::WalkLeft,        { "player_walk_strafe_left", "player_walk_forward" });
    lookupOne(AnimSlot::WalkRight,       { "player_walk_strafe_right", "player_walk_forward" });
    lookupOne(AnimSlot::RunFwd,          { "player_run_forward", "run_fwd_cycle" });
    lookupOne(AnimSlot::RunBwd,          { "player_run_backwards", "player_run_forward" });
    lookupOne(AnimSlot::RunLeft,         { "player_run_left", "player_run_forward" });
    lookupOne(AnimSlot::RunRight,        { "player_run_right", "player_run_forward" });
    lookupOne(AnimSlot::StandToCrouch,   { "player_stand_to_crouch", "player_crouch_idle" });
    lookupOne(AnimSlot::CrouchToStand,   { "player_crouch_to_stand", "player_stand_idle" });
    lookupOne(AnimSlot::CrouchIdle,      { "player_crouch_idle", "crouch_idle" });
    lookupOne(AnimSlot::CrouchCamIdle,   { "player_crouch_camcorder_idle", "player_crouch_idle" });
    lookupOne(AnimSlot::CrouchCamRaise,  { "player_crouch_camcorder_raise", "player_crouch_camcorder_idle" });
    lookupOne(AnimSlot::CrouchCamLower,  { "player_crouch_camcorder_lower", "player_crouch_idle" });
    lookupOne(AnimSlot::CrouchFwd,       { "player_crouch_forward", "player_crouch_idle" });
    lookupOne(AnimSlot::CrouchBwd,       { "player_crouch_backward", "player_crouch_forward" });
    lookupOne(AnimSlot::CrouchLeft,      { "player_crouch_strafe_left", "player_crouch_forward" });
    lookupOne(AnimSlot::CrouchRight,     { "player_crouch_strafe_right", "player_crouch_forward" });
    lookupOne(AnimSlot::CrawlIdle,       { "player_crawl_idle", "crawl_idle" });
    lookupOne(AnimSlot::CrawlCamRaise,   { "player_crawl_camcorder_raise", "player_crawl_idle" });
    lookupOne(AnimSlot::CrawlCamLower,   { "player_crawl_camcorder_lower", "player_crawl_idle" });
    lookupOne(AnimSlot::CrawlFwd,        { "player_crawl_forwards", "player_crawl_idle" });
    lookupOne(AnimSlot::CrawlBwd,        { "player_crawl_backwards", "player_crawl_forwards" });
    lookupOne(AnimSlot::CrawlLeft,       { "player_crawl_left", "player_crawl_forwards" });
    lookupOne(AnimSlot::CrawlRight,      { "player_crawl_right", "player_crawl_forwards" });
    lookupOne(AnimSlot::SwimIdle,        { "player_swim_onplace", "player_stand_idle" });
    lookupOne(AnimSlot::SwimFwd,         { "player_swim_front", "player_swim_onplace" });
    lookupOne(AnimSlot::JumpOnSpot,      { "player_jump_on_spot", "player_jump_from_idle", "player_falling_loop" });
    lookupOne(AnimSlot::JumpFromIdle,    { "player_jump_from_idle", "player_jump_on_spot", "player_falling_loop" });
    lookupOne(AnimSlot::JumpForward,     { "player_jump_forward", "player_jump_from_run", "player_falling_forward_loop" });
    lookupOne(AnimSlot::JumpFromRun,     { "player_jump_from_run", "player_jump_forward", "player_falling_forward_loop" });
    lookupOne(AnimSlot::FallLoop,        { "player_falling_loop", "player_stand_idle" });
    lookupOne(AnimSlot::FallFwdLoop,     { "player_falling_forward_loop", "player_falling_loop" });
    lookupOne(AnimSlot::CrouchFallLoop,  { "player_crouch_fall_loop", "player_falling_loop" });
    lookupOne(AnimSlot::LandSmall,       { "player_landing_small", "player_stand_idle" });
    lookupOne(AnimSlot::LandBig,         { "player_landing_big", "player_landing_small" });
    lookupOne(AnimSlot::CrouchLandSmall, { "player_crouch_land_small", "player_crouch_idle" });
    // Bez zamiennikow: gdy gra nie ma tych animacji w pamieci, partner uzywa zwyklego chodu.
    lookupOne(AnimSlot::LadderIdle,      { "player_ladder_lh_idle", "player_ladder_rh_idle" });
    lookupOne(AnimSlot::LadderUpLeft,    { "player_ladder_move_up_lh" });
    lookupOne(AnimSlot::LadderUpRight,   { "player_ladder_move_up_rh" });
    lookupOne(AnimSlot::BeamIdle,        { "player_beam_idle" });
    lookupOne(AnimSlot::BeamFwd,         { "player_beam_walk_forward" });
    lookupOne(AnimSlot::BeamBwd,         { "player_beam_walk_backward" });
    lookupOne(AnimSlot::LeanLeft,        { "player_lean_left_idle" });
    lookupOne(AnimSlot::LeanRight,       { "player_lean_right_idle" });
    lookupOne(AnimSlot::CrouchLeanLeft,  { "player_crouch_lean_left" });
    lookupOne(AnimSlot::CrouchLeanRight, { "player_crouch_lean_right" });
    lookupOne(AnimSlot::HurtIdle,        { "player_stand_idle_hurt" });
    lookupOne(AnimSlot::HurtFwd,         { "player_walk_hurt_forward" });
    lookupOne(AnimSlot::HurtBwd,         { "player_walk_hurt_backward" });
    lookupOne(AnimSlot::HurtLeft,        { "player_walk_hurt_left" });
    lookupOne(AnimSlot::HurtRight,       { "player_walk_hurt_right" });
    lookupOne(AnimSlot::HobbleIdle,      { "player_stand_idle_hobble" });
    lookupOne(AnimSlot::HobbleFwd,       { "player_walk_hobble_forward" });
    lookupOne(AnimSlot::HobbleBwd,       { "player_walk_hobble_backward" });
    lookupOne(AnimSlot::HobbleLeft,      { "player_walk_hobble_left" });
    lookupOne(AnimSlot::HobbleRight,     { "player_walk_hobble_right" });
    lookupOne(AnimSlot::HobbleRunFwd,    { "player_run_hobble_forward" });
    lookupOne(AnimSlot::HobbleRunBwd,    { "player_run_hobble_backward" });
    lookupOne(AnimSlot::HobbleRunLeft,   { "player_run_hobble_left" });
    lookupOne(AnimSlot::HobbleRunRight,  { "player_run_hobble_right" });

    std::string missing;
    const auto report = [&](const char* name, AnimSlot first, AnimSlot last) {
        for (auto i = static_cast<size_t>(first); i <= static_cast<size_t>(last); ++i)
            if (!m_anims[i].seq) { missing += name; return; }
    };
    report(" lean", AnimSlot::LeanLeft, AnimSlot::CrouchLeanRight);
    report(" hurt", AnimSlot::HurtIdle, AnimSlot::HurtRight);
    report(" hobble", AnimSlot::HobbleIdle, AnimSlot::HobbleRunRight);
    if (!missing.empty()) O2_LOG_WARN("RemotePuppet: niepelne animacje:%s (uzywam zamiennikow)", missing.c_str());

    int loadedCount = 0;
    for (const auto& a : m_anims) {
        if (a.seq) loadedCount++;
    }
    m_animsCached = (loadedCount > 0);
    O2_LOG_INFO("RemotePuppet: zaladowano %d/%zu animacji Blake'a (Jump=%p/%p Cam=%p/%p CrouchTr=%p/%p)",
                loadedCount, static_cast<size_t>(AnimSlot::Count),
                m_anims[static_cast<size_t>(AnimSlot::JumpOnSpot)].seq,
                m_anims[static_cast<size_t>(AnimSlot::JumpFromRun)].seq,
                m_anims[static_cast<size_t>(AnimSlot::StandCamRaise)].seq,
                m_anims[static_cast<size_t>(AnimSlot::StandCamIdle)].seq,
                m_anims[static_cast<size_t>(AnimSlot::StandToCrouch)].seq,
                m_anims[static_cast<size_t>(AnimSlot::CrouchToStand)].seq);
}

void RemotePuppet::SetupDualBlendAnimTree(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* origSeqNode) {
    // Najpierw bezpiecznie odpinamy ewentualne poprzednie SeqB przed przebudowa drzewa!
    if (m_pluggedSeqB && m_puppetSlotNode && IsObjectAlive(refl, m_puppetSlotNode, 0x120) &&
        m_blendChildrenOff >= 0 && m_blendChildSize >= 16 && m_blendChildAnimOff >= 0) {
        ue3::TArray<uint8_t> oldCh{};
        if (refl.ReadAt(m_puppetSlotNode, m_blendChildrenOff, oldCh) && oldCh.Data && oldCh.Count >= 2 &&
            refl.IsReadablePtr(oldCh.Data, static_cast<size_t>(oldCh.Count) * static_cast<size_t>(m_blendChildSize))) {
            uint8_t* e1 = oldCh.Data + static_cast<size_t>(m_blendChildSize);
            ue3::UObject* nullObj = nullptr;
            std::memcpy(e1 + m_blendChildAnimOff, &nullObj, sizeof(ue3::UObject*));
        }
    }

    // KRYTYCZNE ZABEZPIECZENIE: origSeqNode MUSI byc prawdziwym Engine.AnimNodeSequence!
    // Jesli na komponencie wisial juz UAnimTree, NIE wolno go nigdy wpinac jako SeqB (korumpowalo UAnimTree i crashowalo GC/TickAnim)!
    bool origIsValidSeq = (origSeqNode != nullptr && IsObjectAlive(refl, origSeqNode, 0x100) &&
                           m_clsAnimNodeSeq != nullptr && refl.IsA(origSeqNode, m_clsAnimNodeSeq));
    if (!origIsValidSeq) {
        origSeqNode = nullptr;
    }

    m_puppetAnimTree   = nullptr;
    m_puppetSlotNode   = nullptr;
    m_seqNodes[0]      = origSeqNode;
    m_seqNodes[1]      = nullptr;
    m_seqManualTick[0] = false;
    m_seqManualTick[1] = false;
    m_pluggedSeqB      = false;
    m_dualBlendReady   = false;
    m_puppetAnimNode   = origSeqNode;

    if (!m_puppetSkelComp || !origPE || !m_fnSetAnimTreeTemplate) return;
    if (m_blendChildrenOff < 0 || m_blendChildSize < 16 || m_blendChildAnimOff < 0 || m_blendChildWeightOff < 0) return;

    ue3::UObject* skelTreeTmpl = refl.FindObjectByFullName("AnimTree 02_Behaviors.SkelMesh_AnimTree");
    if (!skelTreeTmpl) return;

    auto setIn = GetOrderedInputParams(refl, m_fnSetAnimTreeTemplate);
    uint16_t sz = refl.GetFunctionParmsSize(m_fnSetAnimTreeTemplate);
    if (setIn.empty() || sz == 0 || sz > 64) return;
    int tOff = refl.GetPropertyOffset(setIn[0]);
    if (tOff < 0 || tOff + 8 > 64) return;

    uint8_t parms[64]{};
    std::memcpy(parms + tOff, &skelTreeTmpl, sizeof(ue3::UObject*));
    origPE(m_puppetSkelComp, m_fnSetAnimTreeTemplate, parms, nullptr);

    ue3::UObject* animTree = nullptr;
    if (!refl.ReadAt(m_puppetSkelComp, m_smcAnimationsOff, animTree) || !IsObjectAlive(refl, animTree, 0x120)) {
        return;
    }
    m_puppetAnimTree = animTree;

    // Tree->Children[0] = OLAnimNodeSlot_0
    ue3::TArray<uint8_t> treeCh{};
    if (!refl.ReadAt(animTree, m_blendChildrenOff, treeCh) || !treeCh.Data || treeCh.Count < 1 ||
        !refl.IsReadablePtr(treeCh.Data, static_cast<size_t>(treeCh.Count) * static_cast<size_t>(m_blendChildSize))) {
        return;
    }
    ue3::UObject* slotNode = nullptr;
    std::memcpy(&slotNode, treeCh.Data + m_blendChildAnimOff, sizeof(ue3::UObject*));
    if (!IsObjectAlive(refl, slotNode, 0x120)) return;
    m_puppetSlotNode = slotNode;

    // Slot->Children[0] = AnimNodeSequence_0 (Source), Slot->Children[1] = Channel 0
    ue3::TArray<uint8_t> slotCh{};
    if (!refl.ReadAt(slotNode, m_blendChildrenOff, slotCh) || !slotCh.Data || slotCh.Count < 2 ||
        !refl.IsReadablePtr(slotCh.Data, static_cast<size_t>(slotCh.Count) * static_cast<size_t>(m_blendChildSize))) {
        return;
    }

    ue3::UObject* seqA = nullptr;
    ue3::UObject* seqB = nullptr;
    std::memcpy(&seqA, slotCh.Data + m_blendChildAnimOff, sizeof(ue3::UObject*));
    std::memcpy(&seqB, slotCh.Data + static_cast<size_t>(m_blendChildSize) + m_blendChildAnimOff, sizeof(ue3::UObject*));

    if (!IsObjectAlive(refl, seqA, 0x100)) return;
    m_seqNodes[0]    = seqA;
    m_puppetAnimNode = seqA;

    if (!IsObjectAlive(refl, seqB, 0x100) && origSeqNode && origSeqNode != seqA && IsObjectAlive(refl, origSeqNode, 0x100)) {
        // SetAnimTreeTemplate zeruje SkelComponent w starym origSeqNode! W UE3 x64 wskazniki czesto leza na off%8==4,
        // wiec skanujemy z krokiem 4 bajty (0x40..0x180) w zywym seqA i przywracamy SkelComponent w origSeqNode!
        int skelCompPtrOff = -1;
        for (int off = 0x40; off <= 0x180; off += 4) {
            ue3::UObject* val = nullptr;
            if (refl.ReadAt(seqA, off, val) && val == m_puppetSkelComp) {
                skelCompPtrOff = off;
                refl.WriteAt(origSeqNode, off, m_puppetSkelComp);
                break;
            }
        }
        uint8_t* e1 = slotCh.Data + static_cast<size_t>(m_blendChildSize);
        std::memcpy(e1 + m_blendChildAnimOff, &origSeqNode, sizeof(ue3::UObject*));
        seqB          = origSeqNode;
        m_pluggedSeqB = true;
        O2_LOG_INFO("RemotePuppet: wpieto SeqB w Channel 0 (SkelComponentOff=0x%X)", skelCompPtrOff);
    }

    if (IsObjectAlive(refl, seqB, 0x100) && seqB != seqA) {
        m_seqNodes[1]    = seqB;
        m_dualBlendReady = true;

        if (m_propAnDisableCaching) {
            refl.WriteBoolProperty(animTree, m_propAnDisableCaching, true);
            refl.WriteBoolProperty(slotNode, m_propAnDisableCaching, true);
            refl.WriteBoolProperty(seqA,     m_propAnDisableCaching, true);
            refl.WriteBoolProperty(seqB,     m_propAnDisableCaching, true);
        }

        int32_t tickIdxA = -1, tickIdxB = -1;
        if (m_anTickArrayIdxOff >= 0) {
            refl.ReadAt(seqA, m_anTickArrayIdxOff, tickIdxA);
            refl.ReadAt(seqB, m_anTickArrayIdxOff, tickIdxB);
        }
        // Jesli SeqB zostal recznie wpiety po SetAnimTreeTemplate, jego stary TickArrayIndex pochodzi
        // z poprzedniego drzewa — NIE jest w nowym AnimTickArray, wiec ZAWSZE tykamy go recznie!
        m_seqManualTick[0] = (tickIdxA < 0);
        m_seqManualTick[1] = m_pluggedSeqB || (tickIdxB < 0);

        WriteSlotBlendWeights(refl, 1.0f, 0.0f);
        O2_LOG_INFO("RemotePuppet: aktywowano plynny 2-kanalowy cross-fade AnimTree (Slot=%p SeqA=%p[tick=%d,man=%d] SeqB=%p[tick=%d,man=%d,plugged=%d])",
                    slotNode, seqA, tickIdxA, m_seqManualTick[0] ? 1 : 0,
                    seqB, tickIdxB, m_seqManualTick[1] ? 1 : 0, m_pluggedSeqB ? 1 : 0);
    }
}

void RemotePuppet::WriteSlotBlendWeights(ue3::Reflection& refl, float wA, float wB) {
    if (!m_puppetSlotNode || !IsObjectAlive(refl, m_puppetSlotNode, 0x120)) return;
    if (m_blendChildrenOff < 0 || m_blendChildSize < 16 || m_blendChildWeightOff < 0) return;

    ue3::TArray<uint8_t> ch{};
    if (refl.ReadAt(m_puppetSlotNode, m_blendChildrenOff, ch) && ch.Data && ch.Count >= 2 &&
        refl.IsReadablePtr(ch.Data, static_cast<size_t>(ch.Count) * static_cast<size_t>(m_blendChildSize))) {
        for (int32_t i = 0; i < ch.Count; ++i) {
            float w = (i == 0) ? wA : ((i == 1) ? wB : 0.0f);
            uint8_t* e = ch.Data + static_cast<size_t>(i) * static_cast<size_t>(m_blendChildSize);
            std::memcpy(e + m_blendChildWeightOff, &w, 4);
            if (m_blendChildBlendWOff >= 0 && m_blendChildBlendWOff + 4 <= m_blendChildSize) {
                std::memcpy(e + m_blendChildBlendWOff, &w, 4);
            }
        }
    }

    if (m_slotTargetWeightOff >= 0) {
        ue3::TArray<float> tw{};
        if (refl.ReadAt(m_puppetSlotNode, m_slotTargetWeightOff, tw) && tw.Data && tw.Count >= 2 &&
            refl.IsReadablePtr(tw.Data, static_cast<size_t>(tw.Count) * sizeof(float))) {
            for (int32_t i = 0; i < tw.Count; ++i) {
                tw.Data[i] = (i == 0) ? wA : ((i == 1) ? wB : 0.0f);
            }
        }
    }
    if (m_slotBlendTimeOff >= 0) {
        float zero = 0.0f;
        refl.WriteAt(m_puppetSlotNode, m_slotBlendTimeOff, zero);
    }
    if (m_slotCustomChildIdxOff >= 0) {
        int32_t custIdx = 1; // Channel 0 (SeqB) musi miec CustomChildIndex=1 zeby OLAnimNodeSlot ocenial go w GetBoneAtoms!
        refl.WriteAt(m_puppetSlotNode, m_slotCustomChildIdxOff, custIdx);
    }
    if (m_slotTargetChildIdxOff >= 0) {
        int32_t targetIdx = (wB > wA) ? 1 : 0;
        refl.WriteAt(m_puppetSlotNode, m_slotTargetChildIdxOff, targetIdx);
    }
    if (m_propSlotPlayingCustom) {
        refl.WriteBoolProperty(m_puppetSlotNode, m_propSlotPlayingCustom, wB > 0.001f);
    }

    auto updateNodeMeta = [&](ue3::UObject* node, float w) {
        if (!node || !IsObjectAlive(refl, node, 0x100)) return;
        if (m_anNodeTotalWeightOff >= 0) refl.WriteAt(node, m_anNodeTotalWeightOff, w);
        if (m_propAnRelevant)            refl.WriteBoolProperty(node, m_propAnRelevant, w > 0.0005f);
    };
    updateNodeMeta(m_seqNodes[0], wA);
    updateNodeMeta(m_seqNodes[1], wB);
}

void RemotePuppet::ApplySeqToNode(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* seqNode, AnimSlot slot, float rate, float startTime,
                                  bool loop, bool manualTick) {
    if (!seqNode || !IsObjectAlive(refl, seqNode, 0x100) || slot >= AnimSlot::Count) return;
    if (m_clsAnimNodeSeq && !refl.IsA(seqNode, m_clsAnimNodeSeq)) return;
    const auto& chosen = m_anims[static_cast<size_t>(slot)];
    if (!IsObjectAlive(refl, chosen.seq, 0x80) || chosen.linkupIdx < 0) return;

    float safeStart = std::clamp(startTime, 0.0f, std::max(0.0f, chosen.length - 0.02f));

    refl.WriteAt(seqNode, m_ansAnimSeqOff, chosen.seq);
    if (m_ansAnimLinkupIdxOff >= 0) refl.WriteAt(seqNode, m_ansAnimLinkupIdxOff, chosen.linkupIdx);
    if (m_ansAnimSeqNameOff >= 0)   refl.WriteAt(seqNode, m_ansAnimSeqNameOff, chosen.fname);
    if (m_propAnsLooping)           refl.WriteBoolProperty(seqNode, m_propAnsLooping, loop);
    if (m_propAnsPlaying)           refl.WriteBoolProperty(seqNode, m_propAnsPlaying, true);
    if (m_propAnsNoNotifies)        refl.WriteBoolProperty(seqNode, m_propAnsNoNotifies, true);
    if (m_propAnsZeroRootTrans)     refl.WriteBoolProperty(seqNode, m_propAnsZeroRootTrans, true);
    if (m_propAnsZeroRootRot)       refl.WriteBoolProperty(seqNode, m_propAnsZeroRootRot, true);
    if (m_ansRateOff >= 0)          refl.WriteAt(seqNode, m_ansRateOff, rate);
    if (m_ansCurrentTimeOff >= 0)   refl.WriteAt(seqNode, m_ansCurrentTimeOff, safeStart);

    if (!manualTick && m_fnPlayAnim && origPE && m_playAnimParmsSize > 0 && m_playAnimParmsSize <= 64) {
        uint8_t pp[64]{};
        if (m_playAnimLoopOff >= 0)  { uint32_t lv = loop ? 1U : 0U; std::memcpy(pp + m_playAnimLoopOff, &lv, 4); }
        if (m_playAnimRateOff >= 0)  std::memcpy(pp + m_playAnimRateOff, &rate, 4);
        if (m_playAnimStartOff >= 0) std::memcpy(pp + m_playAnimStartOff, &safeStart, 4);
        origPE(seqNode, m_fnPlayAnim, pp, nullptr);
        // PlayAnim moze zresetowac AnimLinkupIndex lub StartTime — przywracamy dokladna faze i linkup!
        if (m_ansAnimLinkupIdxOff >= 0) refl.WriteAt(seqNode, m_ansAnimLinkupIdxOff, chosen.linkupIdx);
        if (m_ansCurrentTimeOff >= 0 && safeStart > 0.005f) refl.WriteAt(seqNode, m_ansCurrentTimeOff, safeStart);
    }
}

void RemotePuppet::StartCrossfadeTo(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                    AnimSlot slot, float rate, float blendTime, bool loop, bool preservePhase,
                                    float startAt) {
    if (slot >= AnimSlot::Count) return;
    if (!IsAnimUsable(refl, slot)) return;
    const auto& nextAnim = m_anims[static_cast<size_t>(slot)];

    float startTime = std::clamp(startAt, 0.0f, std::max(0.0f, nextAnim.length - 0.02f));
    if (preservePhase && m_currentAnimSlot < AnimSlot::Count && m_chSlot[m_activeCh] < AnimSlot::Count) {
        const auto& prevAnim = m_anims[static_cast<size_t>(m_chSlot[m_activeCh])];
        if (prevAnim.length > 0.05f && nextAnim.length > 0.05f) {
            float normPhase = std::fmod(std::max(0.0f, m_chTime[m_activeCh]), prevAnim.length) / prevAnim.length;
            startTime = normPhase * nextAnim.length;
        }
    }

    if (m_dualBlendReady && IsObjectAlive(refl, m_seqNodes[0], 0x100) && IsObjectAlive(refl, m_seqNodes[1], 0x100)) {
        if (m_currentAnimSlot == AnimSlot::Count) {
            // Pierwsza animacja po spawnie — bez crossfade'u z A-Pose!
            m_activeCh       = 0;
            m_chSlot[0]      = slot;
            m_chTime[0]      = startTime;
            m_chRate[0]      = rate;
            m_chLoop[0]      = loop;
            m_blend          = {};
            ApplySeqToNode(refl, origPE, m_seqNodes[0], slot, rate, startTime, loop, m_seqManualTick[0]);
            WriteSlotBlendWeights(refl, 1.0f, 0.0f);
        } else {
            // Jesli docelowa animacja nadal zyje na nieaktywnym kanale w trakcie blendu, plynnie odwracamy blend!
            int otherCh = 1 - m_activeCh;
            bool reverseExisting = (m_chSlot[otherCh] == slot && m_blend.alpha < 0.98f);
            if (!reverseExisting && !m_blend.MayReplace()) {
                // Drugi kanal jest jeszcze widoczny: podmiana animacji bylaby skokiem pozy.
                // Konczymy obecne przejscie szybciej, a UpdateAnimation ponowi prosbe w nastepnej klatce.
                m_blend.waiting = true;
                return;
            }
            m_activeCh = otherCh;
            if (reverseExisting) {
                m_blend.Reverse(blendTime);
                m_chRate[m_activeCh] = rate;
                m_chLoop[m_activeCh] = loop;
                ue3::UObject* node = m_seqNodes[m_activeCh];
                if (m_ansRateOff >= 0) refl.WriteAt(node, m_ansRateOff, rate);
                if (m_propAnsLooping)  refl.WriteBoolProperty(node, m_propAnsLooping, loop);
                if (m_propAnsPlaying)  refl.WriteBoolProperty(node, m_propAnsPlaying, true);
            } else {
                m_chSlot[m_activeCh] = slot;
                m_chTime[m_activeCh] = startTime;
                m_chRate[m_activeCh] = rate;
                m_chLoop[m_activeCh] = loop;
                m_blend.Start(blendTime);
                ApplySeqToNode(refl, origPE, m_seqNodes[m_activeCh], slot, rate, startTime, loop, m_seqManualTick[m_activeCh]);
            }
        }
        m_currentAnimSlot = slot;
        m_currentAnimRate = rate;
    } else if (m_puppetAnimNode && IsObjectAlive(refl, m_puppetAnimNode, 0x100)) {
        m_activeCh        = 0;
        m_chSlot[0]       = slot;
        m_chTime[0]       = startTime;
        m_chRate[0]       = rate;
        m_chLoop[0]       = loop;
        m_currentAnimSlot = slot;
        m_currentAnimRate = rate;
        ApplySeqToNode(refl, origPE, m_puppetAnimNode, slot, rate, startTime, loop, false);
    }
}

void RemotePuppet::IndexAnimSequences(ue3::Reflection& refl) {
    m_seqIndex.clear();
    m_indexedAt = m_actionClock;
    if (!m_clsAnimSequence || m_seqNameOff < 0) return;
    for (auto* seq : refl.FindInstancesOfClass(m_clsAnimSequence, true)) {
        ue3::FName name{};
        if (refl.ReadAt(seq, m_seqNameOff, name) && name.Index > 0)
            m_seqIndex.emplace(puppet_anim::ActionHash(refl.GetNameByIndex(name.Index), name.Number), seq);
    }
}

// Animacja z zestawu, ktorego model partnera jeszcze nie uzywal (np. egzekucja konkretnego wroga), nie ma tabeli
// kosc -> sciezka. Tworzy ja sama gra w AnimNodeSequence.SetAnim, gdy zestaw jest podpiety pod model.
bool RemotePuppet::BuildLinkup(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* seq,
                               const ue3::FName& name, int32_t& outLinkup) {
    if (!m_dualBlendReady || !m_fnSetAnim || m_setAnimNameOff < 0 || m_setAnimNameOff > 56 ||
        refl.GetFunctionParmsSize(m_fnSetAnim) > 64 || m_smcAnimSetsOff < 0 || m_ansAnimLinkupIdxOff < 0) return false;
    const int spare = 1 - m_activeCh;
    ue3::UObject* node = m_seqNodes[spare];
    ue3::UObject* set  = refl.GetOuter(seq);
    if (!IsObjectAlive(refl, node, 0x100) || !IsObjectAlive(refl, set, 0x80) || refl.GetObjectClassName(set) != "AnimSet" ||
        !IsObjectAlive(refl, m_puppetSkelComp, 0x100)) return false;

    ue3::TArray<ue3::UObject*> saved{};
    if (!refl.ReadAt(m_puppetSkelComp, m_smcAnimSetsOff, saved)) return false;
    const ue3::TArray<ue3::UObject*> only{ &set, 1, 1 };
    uint8_t parms[64]{};
    std::memcpy(parms + m_setAnimNameOff, &name, sizeof(name));
    refl.WriteAt(m_puppetSkelComp, m_smcAnimSetsOff, only);
    origPE(node, m_fnSetAnim, parms, nullptr);
    refl.WriteAt(m_puppetSkelComp, m_smcAnimSetsOff, saved);
    m_chSlot[spare] = AnimSlot::Count; // na tym kanale nie ma juz poprzedniej animacji

    outLinkup = FindLinkupIndexForSeq(refl, seq, m_boneCount);
    return outLinkup >= 0;
}

void RemotePuppet::PrepareAction(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 const net::PacketPlayerState& st, float deltaTime) {
    m_actionClock += std::clamp(deltaTime, 0.0f, 0.1f);
    if (st.actionHash == 0 || !m_animsCached || m_boneCount <= 0) {
        m_actionHash = 0;
        m_actionSlot = AnimSlot::Count;
        return;
    }
    if (st.actionHash == m_actionHash && IsAnimUsable(refl, m_actionSlot)) return;
    m_actionHash = st.actionHash;
    m_actionSlot = AnimSlot::Count;
    const auto retry = m_actionRetryAt.find(st.actionHash);
    if (retry != m_actionRetryAt.end() && m_actionClock < retry->second) return;

    CachedAnim found{};
    found.linkupIdx = -1;
    const auto search = [&] {
        ue3::UObject* unlinked = nullptr;
        const auto range = m_seqIndex.equal_range(st.actionHash);
        for (auto it = range.first; it != range.second; ++it) {
            ue3::UObject* seq = it->second;
            ue3::FName name{};
            // Zestaw mogl zniknac z pamieci razem z poziomem, a adres przejac inny obiekt.
            if (!IsObjectAlive(refl, seq, 0x80) || !refl.IsA(seq, m_clsAnimSequence) ||
                !refl.ReadAt(seq, m_seqNameOff, name) ||
                puppet_anim::ActionHash(refl.GetNameByIndex(name.Index), name.Number) != st.actionHash) continue;
            const int32_t linkup = FindLinkupIndexForSeq(refl, seq, m_boneCount);
            if (linkup >= 0) {
                found = { seq, name, linkup, 1.0f };
                return true;
            }
            if (!unlinked) {
                unlinked    = seq;
                found.seq   = seq;
                found.fname = name;
            }
        }
        return false;
    };
    bool ready = search();
    if (!ready && !found.seq && m_actionClock - m_indexedAt > 5.0f) {
        IndexAnimSequences(refl); // poziom mogl w miedzyczasie doczytac nowe animacje
        ready = search();
    }
    if (!ready && found.seq) {
        if (!m_blend.MayReplace()) { // zapasowy kanal jest jeszcze widoczny, sprobujemy za chwile
            m_blend.waiting = true;
            return;
        }
        ready = BuildLinkup(refl, origPE, found.seq, found.fname, found.linkupIdx);
    }
    if (!ready) {
        m_actionRetryAt[st.actionHash] = m_actionClock + 5.0f;
        O2_LOG_WARN("RemotePuppet: brak animacji akcji partnera (hash=%08X, plik=%d), zostaje zwykly ruch",
                    st.actionHash, found.seq ? 1 : 0);
        return;
    }
    float length = 0.0f;
    if (m_seqLengthOff >= 0 && refl.ReadAt(found.seq, m_seqLengthOff, length) && length > 0.05f && length < 120.0f)
        found.length = length;
    for (AnimSlot slot : { AnimSlot::ActionA, AnimSlot::ActionB, AnimSlot::ActionC }) {
        if (slot == m_chSlot[0] || slot == m_chSlot[1]) continue;
        m_anims[static_cast<size_t>(slot)] = found;
        m_actionSlot = slot;
        break;
    }
}

void RemotePuppet::UpdateAnimation(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                   const net::PacketPlayerState& st, float deltaTime) {
    if (!m_puppetSkelComp || !m_animsCached || !origPE) return;
    if (m_ansAnimSeqOff < 0) return;
    if (!IsObjectAlive(refl, m_puppetSkelComp, 0x100)) return;
    if (!m_dualBlendReady && (!m_puppetAnimNode || !IsObjectAlive(refl, m_puppetAnimNode, 0x100))) {
        m_puppetAnimNode = nullptr;
        return;
    }

    float dt = std::clamp(deltaTime, 0.001f, 0.1f);

    // 1. Plynne filtrowanie predkosci (eliminuje migotanie Idle<->Walk<->Run przy starcie ruchu!)
    float rawVx = st.velX;
    float rawVy = st.velY;
    float rawVz = st.velZ;
    if (m_hasPrevTargetLoc && std::fabs(rawVz) < 5.0f) {
        // Ruch po drabinie prowadzi animacja, wiec silnik gry potrafi zglaszac predkosc 0
        const float stepZ = st.posZ - m_prevTargetLoc.Z;
        if (std::fabs(stepZ) < 40.0f) rawVz = stepZ / dt;
    }
    if (m_hasPrevTargetLoc && (rawVx * rawVx + rawVy * rawVy) < 25.0f) {
        // Jesli pakiety przez ulamek sekundy raportuja vel=0 mimo ciaglego ruchu (np. schody), wspomagamy sie mala delta pozycji
        float stepX = st.posX - m_prevTargetLoc.X;
        float stepY = st.posY - m_prevTargetLoc.Y;
        float stepDistSq = stepX * stepX + stepY * stepY;
        if (stepDistSq > 0.04f && stepDistSq < 40.0f * 40.0f) {
            float dx = stepX / dt;
            float dy = stepY / dt;
            if (dx * dx + dy * dy < 700.0f * 700.0f) {
                rawVx = dx;
                rawVy = dy;
            }
        }
    }
    m_prevTargetLoc    = { st.posX, st.posY, st.posZ };
    m_hasPrevTargetLoc = true;

    float velAlpha = 1.0f - std::exp(-18.0f * dt);
    m_smoothVelX += (rawVx - m_smoothVelX) * velAlpha;
    m_smoothVelY += (rawVy - m_smoothVelY) * velAlpha;
    m_smoothVelZ += (rawVz - m_smoothVelZ) * (1.0f - std::exp(-9.0f * dt));

    float yawRad = (static_cast<float>(st.yawURU) / 65536.0f) * 2.0f * kPi;
    float fwdX   = std::cos(yawRad);
    float fwdY   = std::sin(yawRad);
    float rightX = -fwdY;
    float rightY =  fwdX;

    float fwdSpeed   = m_smoothVelX * fwdX   + m_smoothVelY * fwdY;
    float rightSpeed = m_smoothVelX * rightX + m_smoothVelY * rightY;
    float horizSpeed = std::sqrt(m_smoothVelX * m_smoothVelX + m_smoothVelY * m_smoothVelY);

    bool crouched  = (st.moveFlags & net::MF_Crouching) != 0;
    bool crawling  = (st.moveFlags & net::MF_Crawling)  != 0;
    bool swimming  = (st.moveFlags & net::MF_Swimming)  != 0;
    bool sprinting = (st.moveFlags & net::MF_Sprinting) != 0;
    bool jumping   = (st.moveFlags & net::MF_Jumping)   != 0;
    bool falling   = ((st.moveFlags & net::MF_InAir) != 0) || (st.locomotionMode == 8);
    bool camUp     = (st.camFlags  & net::CF_Raised)    != 0;
    bool climbing  = ((st.moveFlags & net::MF_Climbing) != 0 ||
                      (m_lmLadder >= 0 && st.locomotionMode == m_lmLadder)) &&
                     IsAnimUsable(refl, AnimSlot::LadderIdle);
    bool onBeam    = m_lmBeam >= 0 && st.locomotionMode == m_lmBeam && IsAnimUsable(refl, AnimSlot::BeamIdle);

    const auto air = m_air.Update(jumping && !climbing, falling && !climbing, st.velZ, dt);
    const bool inAir = air.inAir;

    // 2. Histereza predkosci (0=Idle, 1=Walk, 2=Run) oraz kierunku (0=Fwd,1=Bwd,2=Left,3=Right)
    if (crouched || crawling) {
        if (m_moveTier == 0 && horizSpeed > 22.0f)      m_moveTier = 1;
        else if (m_moveTier > 0 && horizSpeed < 10.0f)  m_moveTier = 0;
        else if (m_moveTier > 1)                        m_moveTier = 1;
    } else {
        if (m_moveTier == 0) {
            if (horizSpeed > 280.0f || (sprinting && horizSpeed > 200.0f)) m_moveTier = 2;
            else if (horizSpeed > 26.0f)                                   m_moveTier = 1;
        } else if (m_moveTier == 1) {
            if (horizSpeed > 280.0f || (sprinting && horizSpeed > 220.0f)) m_moveTier = 2;
            else if (horizSpeed < 13.0f)                                   m_moveTier = 0;
        } else {
            if (horizSpeed < 13.0f)                                        m_moveTier = 0;
            else if (horizSpeed < 225.0f && !sprinting)                    m_moveTier = 1;
        }
    }

    if (m_moveTier > 0) {
        float absF = std::fabs(fwdSpeed);
        float absR = std::fabs(rightSpeed);
        bool curIsFwdAxis = (m_moveDir == 0 || m_moveDir == 1);
        if (curIsFwdAxis) {
            if (absR > absF * 1.25f) m_moveDir = (rightSpeed >= 0.0f) ? 3 : 2;
            else                     m_moveDir = (fwdSpeed >= 0.0f) ? 0 : 1;
        } else {
            if (absF > absR * 1.25f) m_moveDir = (fwdSpeed >= 0.0f) ? 0 : 1;
            else                     m_moveDir = (rightSpeed >= 0.0f) ? 3 : 2;
        }
    }

    // 3. Obsluga zdarzen jednorazowych (one-shot): Skok -> Lot -> Ladowanie, Stand<->Crouch, Kamera Podnies/Opusc
    auto triggerOneShot = [&](AnimSlot slot, float duration, float playRate, bool interruptOnMove) {
        if (!IsAnimUsable(refl, slot)) return;
        m_oneShotSlot            = slot;
        m_oneShotRemaining       = puppet_anim::OneShotTime(duration, m_anims[static_cast<size_t>(slot)].length, playRate);
        m_oneShotRate            = playRate;
        m_oneShotInterruptOnMove = interruptOnMove;
    };

    if (air.tookOff) {
        // Wybicie do skoku z pelnym ruchem rak!
        if (horizSpeed > 230.0f) {
            triggerOneShot(AnimSlot::JumpFromRun, 0.22f, 1.05f, false);
        } else if (horizSpeed > 45.0f) {
            triggerOneShot(AnimSlot::JumpForward, 0.44f, 1.15f, false);
        } else {
            triggerOneShot(AnimSlot::JumpOnSpot,  0.48f, 1.15f, false);
        }
    } else if (air.landed) {
        // Ladowanie po skoku / upadku!
        if (crouched) {
            triggerOneShot(AnimSlot::CrouchLandSmall, 0.24f, 1.15f, true);
        } else if (air.peakFallVelZ < -500.0f) {
            triggerOneShot(AnimSlot::LandBig, 0.55f, 1.20f, false);
        } else {
            triggerOneShot(AnimSlot::LandSmall, 0.26f, 1.15f, true);
        }
    } else if (climbing) {
        m_oneShotSlot      = AnimSlot::Count;
        m_oneShotRemaining = 0.0f;
    }

    // Plynne przejscie Stanie <-> Kucanie w miejscu (gdy idzie, plynny 0.22s crossfade od razu do chodu w kucki!)
    if (!inAir && !swimming && !crawling && !climbing && crouched != m_wasCrouched && m_oneShotRemaining <= 0.0f) {
        if (m_moveTier == 0) {
            if (crouched) triggerOneShot(AnimSlot::StandToCrouch, 0.40f, 1.85f, true);
            else          triggerOneShot(AnimSlot::CrouchToStand, 0.38f, 1.85f, true);
        }
    }

    // Podnoszenie / opuszczanie kamery (Blake unosi prawa reke z kamera do oka lub ja opuszcza!)
    if (!inAir && !swimming && !climbing && camUp != m_wasCamUp) {
        if (camUp) {
            if (crawling)      triggerOneShot(AnimSlot::CrawlCamRaise,  0.46f, 1.20f, true);
            else if (crouched) triggerOneShot(AnimSlot::CrouchCamRaise, 0.44f, 1.25f, true);
            else               triggerOneShot(AnimSlot::StandCamRaise,  0.44f, 1.25f, true);
        } else {
            if (crawling)      triggerOneShot(AnimSlot::CrawlCamLower,  0.44f, 1.25f, true);
            else if (crouched) triggerOneShot(AnimSlot::CrouchCamLower, 0.42f, 1.25f, true);
            else               triggerOneShot(AnimSlot::StandCamLower,  0.42f, 1.25f, true);
        }
    }

    m_wasCrouched = crouched;
    m_wasCamUp    = camUp;

    if (m_oneShotRemaining > 0.0f) {
        m_oneShotRemaining -= dt;
        // Przerwij one-shot (np. StandToCrouch/CamRaise/LandSmall) jesli gracz zaczal biec lub ruszyl zdecydowanie
        // Skok i twarde ladowanie graja do konca, takze w biegu
        bool movingStrongly = m_oneShotInterruptOnMove && (m_moveTier == 2 || (m_moveTier == 1 && horizSpeed > 70.0f));
        if (m_oneShotRemaining <= 0.0f || movingStrongly) {
            m_oneShotSlot      = AnimSlot::Count;
            m_oneShotRemaining = 0.0f;
        }
    }

    // Prawdziwa akcja partnera ma pierwszenstwo przed odgadywaniem ruchu z predkosci. Sama praca rak
    // (np. baterie) ustepuje w biegu nogom, bo model partnera ma jeden kanal na cale cialo.
    const bool action = m_actionSlot != AnimSlot::Count && IsAnimUsable(refl, m_actionSlot) &&
                        (!(st.actionFlags & net::AF_Arms) || (m_moveTier < 2 && !inAir && !swimming && !climbing));
    if (action) {
        m_oneShotSlot      = AnimSlot::Count;
        m_oneShotRemaining = 0.0f;
    }

    // Widocznosc prawdziwej kamery 3D w prawej dloni Blake'a (podczas podnoszenia, trzymania i opuszczania)
    m_camVisibleNow = camUp || (action && (st.actionFlags & net::AF_Camera)) ||
                      m_oneShotSlot == AnimSlot::StandCamRaise  || m_oneShotSlot == AnimSlot::StandCamLower ||
                      m_oneShotSlot == AnimSlot::CrouchCamRaise || m_oneShotSlot == AnimSlot::CrouchCamLower ||
                      m_oneShotSlot == AnimSlot::CrawlCamRaise  || m_oneShotSlot == AnimSlot::CrawlCamLower;

    // Wychylenie: w miejscu gra wlasna animacja gry. W ruchu i z kamera przy oku ta animacja zastapilaby
    // nogi albo rece, wiec wtedy tylko przechylamy cale cialo wokol stop.
    const bool canLean = !inAir && !swimming && !crawling && !climbing && !onBeam && m_moveTier < 2;
    m_leanSide = canLean ? puppet_anim::LeanSide(m_leanSide, st.leanAmount) : 0;
    const AnimSlot leanSlot = crouched ? (m_leanSide < 0 ? AnimSlot::CrouchLeanLeft : AnimSlot::CrouchLeanRight)
                                       : (m_leanSide < 0 ? AnimSlot::LeanLeft : AnimSlot::LeanRight);
    const bool leanClip = m_leanSide != 0 && m_moveTier == 0 && !camUp && m_oneShotRemaining <= 0.0f &&
                          IsAnimUsable(refl, leanSlot);
    const float leanAngle = crouched ? 0.13f : 0.17f;
    m_leanRoll = puppet_anim::Approach(m_leanRoll, leanClip ? 0.0f : leanAngle * static_cast<float>(m_leanSide), 11.0f, dt);

    // Utykanie z fabuly albo chod rannego przy malym zdrowiu
    auto gait = puppet_anim::ChooseGait((st.camFlags & net::CF_Limping) != 0, (st.camFlags & net::CF_Hobbling) != 0,
                                        (st.moveFlags & net::MF_Injured) != 0, m_moveTier == 2);
    const bool hobble = gait == puppet_anim::Gait::Hobble;
    if (!IsAnimUsable(refl, hobble ? AnimSlot::HobbleFwd : AnimSlot::HurtFwd)) gait = puppet_anim::Gait::Normal;

    // 4. Wybor docelowej animacji + czasu plynnego przejscia (blendTime)
    AnimSlot desired    = AnimSlot::StandIdle;
    float    rate       = 1.0f;
    float    blendTime  = 0.20f;
    bool     shouldLoop = true;

    const float actionTime = static_cast<float>(st.actionTimeMs) * 0.001f;
    if (action) {
        desired    = m_actionSlot;
        rate       = std::clamp(static_cast<float>(st.actionRate) / 50.0f, 0.02f, 5.0f);
        shouldLoop = (st.actionFlags & net::AF_Loop) != 0;
        blendTime  = 0.12f;
    } else if (m_oneShotSlot != AnimSlot::Count && m_oneShotRemaining > 0.0f) {
        desired    = m_oneShotSlot;
        rate       = m_oneShotRate;
        shouldLoop = false;
        bool isJumpOrLand = (desired == AnimSlot::JumpOnSpot || desired == AnimSlot::JumpFromIdle ||
                             desired == AnimSlot::JumpForward || desired == AnimSlot::JumpFromRun ||
                             desired == AnimSlot::LandSmall || desired == AnimSlot::LandBig ||
                             desired == AnimSlot::CrouchLandSmall);
        blendTime  = isJumpOrLand ? 0.08f : 0.14f;
    } else if (climbing) {
        // Kazdy klip to jeden szczebel, wiec rece zmieniaja sie dopiero po jego koncu
        if (std::fabs(m_smoothVelZ) > 14.0f && IsAnimUsable(refl, AnimSlot::LadderUpLeft) &&
            IsAnimUsable(refl, AnimSlot::LadderUpRight)) {
            const AnimSlot hand = m_ladderRightHand ? AnimSlot::LadderUpRight : AnimSlot::LadderUpLeft;
            if (m_currentAnimSlot == hand &&
                m_chTime[m_activeCh] >= m_anims[static_cast<size_t>(hand)].length * 0.94f) {
                m_ladderRightHand = !m_ladderRightHand;
            }
            desired    = m_ladderRightHand ? AnimSlot::LadderUpRight : AnimSlot::LadderUpLeft;
            rate       = std::clamp(std::fabs(m_smoothVelZ) / 110.0f, 0.7f, 1.6f);
            shouldLoop = false;
            blendTime  = 0.10f;
        } else {
            desired   = AnimSlot::LadderIdle;
            blendTime = 0.20f;
        }
    } else if (inAir) {
        if (crouched)              desired = AnimSlot::CrouchFallLoop;
        else if (horizSpeed > 110) desired = AnimSlot::FallFwdLoop;
        else                       desired = AnimSlot::FallLoop;
        rate      = 1.0f;
        blendTime = 0.14f;
    } else if (swimming) {
        desired   = (horizSpeed > 25.0f) ? AnimSlot::SwimFwd : AnimSlot::SwimIdle;
        rate      = 1.0f;
        blendTime = 0.22f;
    } else if (crawling) {
        if (m_moveTier == 0) {
            desired = AnimSlot::CrawlIdle;
            rate    = 1.0f;
        } else {
            const AnimSlot crawlDirs[4] = { AnimSlot::CrawlFwd, AnimSlot::CrawlBwd, AnimSlot::CrawlLeft, AnimSlot::CrawlRight };
            desired = crawlDirs[m_moveDir];
            rate    = std::clamp(horizSpeed / 95.0f, 0.7f, 1.4f);
        }
        blendTime = 0.20f;
    } else if (onBeam) {
        if (m_moveTier > 0) {
            desired = (m_moveDir == 1) ? AnimSlot::BeamBwd : AnimSlot::BeamFwd;
            rate    = std::clamp(horizSpeed / 90.0f, 0.7f, 1.4f);
        } else {
            desired = AnimSlot::BeamIdle;
        }
        blendTime = 0.22f;
    } else if (leanClip) {
        desired   = leanSlot;
        blendTime = 0.24f;
    } else if (crouched) {
        if (m_moveTier == 0) {
            desired = camUp ? AnimSlot::CrouchCamIdle : AnimSlot::CrouchIdle;
            rate    = 1.0f;
        } else {
            const AnimSlot crouchDirs[4] = { AnimSlot::CrouchFwd, AnimSlot::CrouchBwd, AnimSlot::CrouchLeft, AnimSlot::CrouchRight };
            desired = crouchDirs[m_moveDir];
            rate    = std::clamp(horizSpeed / 115.0f, 0.72f, 1.45f);
        }
        blendTime = 0.22f;
    } else if (gait != puppet_anim::Gait::Normal && (m_moveTier > 0 || !camUp)) {
        const AnimSlot hurt[4]      = { AnimSlot::HurtFwd, AnimSlot::HurtBwd, AnimSlot::HurtLeft, AnimSlot::HurtRight };
        const AnimSlot hobbles[4]   = { AnimSlot::HobbleFwd, AnimSlot::HobbleBwd, AnimSlot::HobbleLeft, AnimSlot::HobbleRight };
        const AnimSlot hobbleRun[4] = { AnimSlot::HobbleRunFwd, AnimSlot::HobbleRunBwd, AnimSlot::HobbleRunLeft, AnimSlot::HobbleRunRight };
        if (m_moveTier == 0) {
            desired   = hobble ? AnimSlot::HobbleIdle : AnimSlot::HurtIdle;
            blendTime = 0.30f;
        } else {
            // HobblingRunSpeed bywa mniejsze niz prog zwyklego biegu
            const bool run = hobble && horizSpeed > 0.5f * (m_hobbleSpeed + m_hobbleRunSpeed) &&
                             IsAnimUsable(refl, hobbleRun[m_moveDir]);
            desired = run ? hobbleRun[m_moveDir] : hobble ? hobbles[m_moveDir] : hurt[m_moveDir];
            if (!IsAnimUsable(refl, desired)) desired = hobble ? AnimSlot::HobbleFwd : AnimSlot::HurtFwd;
            const float nominal = run ? m_hobbleRunSpeed : hobble ? m_hobbleSpeed : m_hurtSpeed;
            rate      = std::clamp(horizSpeed / nominal, 0.70f, 1.45f);
            blendTime = 0.24f;
        }
    } else if (m_moveTier == 2) {
        const AnimSlot runDirs[4] = { AnimSlot::RunFwd, AnimSlot::RunBwd, AnimSlot::RunLeft, AnimSlot::RunRight };
        desired   = runDirs[m_moveDir];
        rate      = std::clamp(horizSpeed / 430.0f, 0.85f, 1.50f);
        blendTime = 0.18f;
    } else if (m_moveTier == 1) {
        const AnimSlot walkDirs[4] = { AnimSlot::WalkFwd, AnimSlot::WalkBwd, AnimSlot::WalkLeft, AnimSlot::WalkRight };
        desired   = walkDirs[m_moveDir];
        rate      = std::clamp(horizSpeed / 185.0f, 0.75f, 1.35f);
        blendTime = 0.20f;
    } else {
        desired   = camUp ? AnimSlot::StandCamIdle : AnimSlot::StandIdle;
        rate      = 1.0f;
        blendTime = 0.22f;
    }

    // Brak animacji nie moze zatrzymac przejscia w polowie: bierzemy najblizsza dostepna poze.
    if (!IsAnimUsable(refl, desired)) {
        desired = crawling ? AnimSlot::CrawlIdle : crouched ? AnimSlot::CrouchIdle : AnimSlot::StandIdle;
        if (!IsAnimUsable(refl, desired)) desired = AnimSlot::StandIdle;
        if (!IsAnimUsable(refl, desired)) desired = m_currentAnimSlot;
        if (!IsAnimUsable(refl, desired)) return;
        rate       = 1.0f;
        shouldLoop = true;
    }
    const auto& chosen = m_anims[static_cast<size_t>(desired)];

    // 5. Plynny cross-fade przy zmianie stanu (z zachowaniem fazy kroku miedzy cyklami chodu/biegu/kucania!)
    if (desired != m_currentAnimSlot) {
        bool preservePhase = IsLocomotionCycle(m_currentAnimSlot) && IsLocomotionCycle(desired);
        StartCrossfadeTo(refl, origPE, desired, rate, blendTime, shouldLoop, preservePhase, action ? actionTime : 0.0f);
    } else {
        if (action && m_ansCurrentTimeOff >= 0 &&
            puppet_anim::NeedsActionSeek(m_chTime[m_activeCh], actionTime, chosen.length, shouldLoop)) {
            m_chTime[m_activeCh] = actionTime;
            ue3::UObject* node = m_dualBlendReady ? m_seqNodes[m_activeCh] : m_puppetAnimNode;
            if (IsObjectAlive(refl, node, 0x100)) refl.WriteAt(node, m_ansCurrentTimeOff, actionTime);
        }
        // Plynna korekta szybkosci animacji (Rate) na aktywnym kanale
        if (std::fabs(rate - m_currentAnimRate) > 0.02f) {
            m_currentAnimRate    = rate;
            m_chRate[m_activeCh] = rate;
            ue3::UObject* actNode = m_dualBlendReady ? m_seqNodes[m_activeCh] : m_puppetAnimNode;
            if (actNode && IsObjectAlive(refl, actNode, 0x100) && m_ansRateOff >= 0) {
                refl.WriteAt(actNode, m_ansRateOff, rate);
            }
        }
    }

    // 6. Aktualizacja wag 2-kanalowego cross-fadera + czasu odtwarzania i ochrona AnimSeq/Linkup
    if (m_dualBlendReady) {
        m_blend.Step(dt);
        float wAct   = m_blend.ActiveWeight();
        float wOther = 1.0f - wAct;
        float wA     = (m_activeCh == 0) ? wAct : wOther;
        float wB     = (m_activeCh == 1) ? wAct : wOther;

        for (int ch = 0; ch < 2; ++ch) {
            ue3::UObject* node = m_seqNodes[ch];
            float w = (ch == 0) ? wA : wB;
            if (!node || !IsObjectAlive(refl, node, 0x100) || m_chSlot[ch] >= AnimSlot::Count) continue;
            if (w <= 0.0005f) continue;

            const auto& ca = m_anims[static_cast<size_t>(m_chSlot[ch])];
            if (!IsObjectAlive(refl, ca.seq, 0x80)) continue;

            // Upewnij sie ze UE3 nie wyzerowal AnimSeq ani AnimLinkupIndex
            ue3::UObject* curSeq = nullptr;
            if (refl.ReadAt(node, m_ansAnimSeqOff, curSeq) && curSeq != ca.seq) {
                refl.WriteAt(node, m_ansAnimSeqOff, ca.seq);
                if (m_propAnsPlaying) refl.WriteBoolProperty(node, m_propAnsPlaying, true);
            }
            if (m_ansAnimLinkupIdxOff >= 0) {
                int32_t curLink = -1;
                if (refl.ReadAt(node, m_ansAnimLinkupIdxOff, curLink) && curLink != ca.linkupIdx) {
                    refl.WriteAt(node, m_ansAnimLinkupIdxOff, ca.linkupIdx);
                }
            }

            if (m_ansCurrentTimeOff >= 0) {
                if (m_seqManualTick[ch]) {
                    m_chTime[ch] += dt * m_chRate[ch];
                    if (ca.length > 0.05f) {
                        if (m_chLoop[ch]) m_chTime[ch] = std::fmod(m_chTime[ch], ca.length);
                        else              m_chTime[ch] = std::min(m_chTime[ch], ca.length - 0.01f);
                    }
                    refl.WriteAt(node, m_ansCurrentTimeOff, m_chTime[ch]);
                } else {
                    float curT = 0.0f;
                    if (refl.ReadAt(node, m_ansCurrentTimeOff, curT)) m_chTime[ch] = curT;
                }
            }
        }
        WriteSlotBlendWeights(refl, wA, wB);
    } else if (m_puppetAnimNode && IsObjectAlive(refl, m_puppetAnimNode, 0x100)) {
        ue3::UObject* curSeq = nullptr;
        if (refl.ReadAt(m_puppetAnimNode, m_ansAnimSeqOff, curSeq) && curSeq != chosen.seq) {
            refl.WriteAt(m_puppetAnimNode, m_ansAnimSeqOff, chosen.seq);
            if (m_propAnsPlaying) refl.WriteBoolProperty(m_puppetAnimNode, m_propAnsPlaying, true);
        }
        if (m_ansAnimLinkupIdxOff >= 0) {
            int32_t curLink = -1;
            if (refl.ReadAt(m_puppetAnimNode, m_ansAnimLinkupIdxOff, curLink) && curLink != chosen.linkupIdx) {
                refl.WriteAt(m_puppetAnimNode, m_ansAnimLinkupIdxOff, chosen.linkupIdx);
            }
        }
        if (m_ansCurrentTimeOff >= 0) {
            float curT = 0.0f;
            if (refl.ReadAt(m_puppetAnimNode, m_ansCurrentTimeOff, curT)) m_chTime[0] = curT;
        }
    }

    // Jednorazowa diagnostyka po ~0.6s: weryfikacja odtwarzania animacji i dual-blendu
    if (!m_loggedAnimVerify) {
        m_animVerifyTimer += dt;
        if (m_animVerifyTimer >= 0.6f) {
            m_loggedAnimVerify = true;
            ue3::UObject* actNode = m_dualBlendReady ? m_seqNodes[m_activeCh] : m_puppetAnimNode;
            float curTime = -1.0f;
            int32_t curLink = -1;
            ue3::UObject* curSeq = nullptr;
            bool playing = false;
            if (actNode && IsObjectAlive(refl, actNode, 0x100)) {
                if (m_ansCurrentTimeOff >= 0)   refl.ReadAt(actNode, m_ansCurrentTimeOff, curTime);
                if (m_ansAnimLinkupIdxOff >= 0) refl.ReadAt(actNode, m_ansAnimLinkupIdxOff, curLink);
                if (m_ansAnimSeqOff >= 0)       refl.ReadAt(actNode, m_ansAnimSeqOff, curSeq);
                if (m_propAnsPlaying)           refl.ReadBoolProperty(actNode, m_propAnsPlaying, playing);
            }
            ue3::FVector lHand{}, rHand{};
            float handSpan = -1.0f;
            int32_t lIdx = refl.FindNameIndex("Hero_L_Hand");
            int32_t rIdx = refl.FindNameIndex("Hero_R_Hand");
            if (lIdx > 0 && rIdx > 0 &&
                GetBoneWorldLocation(refl, origPE, m_puppetSkelComp, { lIdx, 0 }, lHand) &&
                GetBoneWorldLocation(refl, origPE, m_puppetSkelComp, { rIdx, 0 }, rHand)) {
                handSpan = lHand.Dist(rHand);
            }
            O2_LOG_INFO("RemotePuppet: WERYFIKACJA ANIMACJI po 0.6s -> dualBlend=%d CurrentTime=%.3f playing=%d linkup=%d handSpan=%.1fcm animSeq=%p slot=%u owned=%zu",
                        m_dualBlendReady ? 1 : 0, curTime, playing ? 1 : 0, curLink, handSpan, curSeq,
                        static_cast<unsigned>(m_currentAnimSlot), m_ownedActors.size());
        }
    }
}

CollarPose RemotePuppet::ReadCollarPose(ue3::Reflection& refl, ue3::ProcessEventFn origPE) {
    if (!HasHeadProxy() || !origPE || m_isBlake12 || !m_fnMatchRefBone || !m_fnBoneMatrix ||
        m_smcLtwOff < 0 || m_refInverseOff < 0 || m_smcSpaceBasesOff < 0 || m_smcSkelMeshOff < 0 ||
        m_matrixSize > 128 || m_matrixIndex < 0 || m_matrixIndex > m_matrixSize-4 ||
        m_matrixResult < 0 || m_matrixResult > m_matrixSize-64 ||
        !IsObjectAlive(refl, m_puppetSkelComp, size_t(std::max(m_smcSkelMeshOff, m_smcSpaceBasesOff))+16) ||
        !IsObjectAlive(refl, m_headStaticComp, size_t(m_smcLtwOff)+sizeof(collar::Matrix)))
        return {};
    ue3::UObject* mesh = nullptr;
    if (!refl.ReadAt(m_puppetSkelComp, m_smcSkelMeshOff, mesh) || mesh != m_lastAppliedMesh) return {};
    auto& bind = m_collar;
    if (!bind.attempted) {
        if (!IsObjectAlive(refl, mesh, size_t(m_refInverseOff)+16) ||
            !IsObjectAlive(refl, m_fnMatchRefBone, 0x80) || !IsObjectAlive(refl, m_fnBoneMatrix, 0x80)) return {};
        // Reference transforms can be populated after component creation.
        // Leave an empty array retryable. Copy values only, no cached array pointers.
        ue3::TArray<collar::Matrix> inv{};
        if (!refl.ReadAt(mesh, m_refInverseOff, inv) || !inv.Data || inv.Count == 0) return {};
        bind.attempted = true;
        const auto name = refl.GetFullName(mesh);
        if (name != "SkeletalMesh 02_Blake.Blake_Clean" && name != "SkeletalMesh 02_Blake.Blake") return {};
        if (inv.Count != 75 || inv.Max < inv.Count ||
            !refl.IsReadablePtr(inv.Data, sizeof(collar::Matrix)*75)) return {};
        const auto generation = m_headGeneration;
        const auto* component = m_puppetSkelComp;
        const int arg = refl.FindPropertyOffset(m_fnMatchRefBone, "BoneName");
        const int ret = refl.FindPropertyOffset(m_fnMatchRefBone, "ReturnValue");
        const int size = refl.GetFunctionParmsSize(m_fnMatchRefBone);
        if (size > 64 || arg < 0 || arg > size-8 || ret < 0 || ret > size-4) return {};
        auto index = [&](ue3::FName bone) {
            if (bone.Index <= 0) return -1;
            alignas(16) uint8_t params[64]{};
            std::memcpy(params+arg, &bone, sizeof(bone));
            origPE(m_puppetSkelComp, m_fnMatchRefBone, params, nullptr);
            int i = -1;
            std::memcpy(&i, params+ret, sizeof(i));
            return i;
        };
        const int head = index(m_headBoneFName);
        if (generation != m_headGeneration || component != m_puppetSkelComp || !HasHeadProxy()) return {};
        const int neck = index({refl.FindNameIndex("Hero_Neck"), 0});
        if (generation != m_headGeneration || component != m_puppetSkelComp || !HasHeadProxy() ||
            head < 0 || head >= inv.Count || neck < 0 || neck >= inv.Count || head == neck ||
            !refl.IsReadablePtr(inv.Data, sizeof(collar::Matrix)*75)) return {};
        std::memcpy(&bind.invHead, inv.Data+head, sizeof(bind.invHead));
        std::memcpy(&bind.invNeck, inv.Data+neck, sizeof(bind.invNeck));
        bind.head = head;
        bind.neck = neck;
        bind.bones = inv.Count;
    }
    ue3::TArray<uint8_t> poses{};
    if (!bind.bones || !refl.ReadAt(m_puppetSkelComp, m_smcSpaceBasesOff, poses) ||
        !poses.Data || poses.Count != bind.bones || poses.Max < poses.Count) return {};
    auto matrix = [&](int index) {
        alignas(16) uint8_t args[128]{};
        std::memcpy(args+m_matrixIndex, &index, sizeof(index));
        origPE(m_puppetSkelComp, m_fnBoneMatrix, args, nullptr);
        collar::Matrix result{};
        std::memcpy(&result, args+m_matrixResult, sizeof(result));
        return result;
    };
    collar::Matrix carrier{};
    if (!refl.ReadAt(m_headStaticComp, m_smcLtwOff, carrier)) return {};
    const auto generation = m_headGeneration;
    const auto* component = m_puppetSkelComp;
    const auto head = matrix(bind.head);
    if (generation != m_headGeneration || component != m_puppetSkelComp || !HasHeadProxy()) return {};
    const auto neck = matrix(bind.neck);
    CollarPose pose{};
    if (generation != m_headGeneration || component != m_puppetSkelComp || !HasHeadProxy() ||
        !collar::relative(bind.invHead, bind.invNeck, head, neck, carrier, pose)) return {};
    if (!bind.logged) {
        bind.logged = true;
        O2_LOG_INFO("BlakeCleanV6: two-bone skin active, head=%d neck=%d", bind.head, bind.neck);
    }
    return pose;
}

void RemotePuppet::CalibrateExactZOffset(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* localHero) {
    if (m_zCalibrated || !m_puppetSkelComp || !localHero || !origPE) return;
    if (m_headBoneFName.Index <= 0 || m_pawnMeshCompOff < 0 || m_actorLocOff < 0) {
        m_zCalibrated = true;
        return;
    }

    ++m_calibWaitFrames;
    if (m_calibWaitFrames < 5) return;

    ue3::UObject* heroMesh = nullptr;
    if (!refl.ReadAt(localHero, m_pawnMeshCompOff, heroMesh) || !refl.IsReadablePtr(heroMesh, 0x100)) return;

    ue3::FVector heroLoc{}, puppetLoc{}, heroHead{}, puppetHead{};
    if (!refl.ReadAt(localHero, m_actorLocOff, heroLoc) ||
        !refl.ReadAt(m_puppetActor, m_actorLocOff, puppetLoc)) return;
    if (!GetBoneWorldLocation(refl, origPE, heroMesh, m_headBoneFName, heroHead) ||
        !GetBoneWorldLocation(refl, origPE, m_puppetSkelComp, m_headBoneFName, puppetHead)) return;

    float heroRelHeadZ   = heroHead.Z   - heroLoc.Z;
    float puppetRelHeadZ = puppetHead.Z - puppetLoc.Z;
    if (heroRelHeadZ > 20.0f && heroRelHeadZ < 220.0f && puppetRelHeadZ > 20.0f && puppetRelHeadZ < 220.0f) {
        m_calibratedZOffset = 0.0f;
        m_zCalibrated = true;
        O2_LOG_INFO("RemotePuppet: WERYFIKACJA PODLOGI -> heroZ=%.1f puppetZ=%.1f | heroHeadZ=%.1f puppetHeadZ=%.1f (relH=%.1f relP=%.1f)",
                    heroLoc.Z, puppetLoc.Z, heroHead.Z, puppetHead.Z, heroRelHeadZ, puppetRelHeadZ);
        if (m_smcLtwOff >= 0) {
            float hm[16]{}, pm[16]{};
            refl.ReadAt(heroMesh, m_smcLtwOff, hm);
            refl.ReadAt(m_puppetSkelComp, m_smcLtwOff, pm);
            ue3::FRotator hr{}, pr{};
            if (m_actorRotOff >= 0) {
                refl.ReadAt(localHero, m_actorRotOff, hr);
                refl.ReadAt(m_puppetActor, m_actorRotOff, pr);
            }
            O2_LOG_INFO("RemotePuppet: WERYFIKACJA OBROTU -> heroYaw=%d puppetYaw=%d | heroFwd=(%.2f,%.2f,%.2f) puppetFwd=(%.2f,%.2f,%.2f)",
                        hr.Yaw, pr.Yaw, hm[0], hm[1], hm[2], pm[0], pm[1], pm[2]);
            ue3::UObject* heroHeadComp = nullptr;
            if (m_heroHeadMeshCompOff >= 0 && refl.ReadAt(localHero, m_heroHeadMeshCompOff, heroHeadComp) &&
                heroHeadComp && refl.IsReadablePtr(heroHeadComp, 0x200) && m_headStaticComp) {
                float hhm[16]{}, phm[16]{};
                refl.ReadAt(heroHeadComp, m_smcLtwOff, hhm);
                refl.ReadAt(m_headStaticComp, m_smcLtwOff, phm);
                O2_LOG_INFO("RemotePuppet: WERYFIKACJA GLOWY -> heroHeadX=(%.2f,%.2f,%.2f) Z=(%.2f,%.2f,%.2f) | puppetHeadX=(%.2f,%.2f,%.2f) Z=(%.2f,%.2f,%.2f)",
                            hhm[0], hhm[1], hhm[2], hhm[8], hhm[9], hhm[10],
                            phm[0], phm[1], phm[2], phm[8], phm[9], phm[10]);
            }
        }
        return;
    }

    if (m_calibWaitFrames >= 20) {
        m_zCalibrated = true;
    }
}

void RemotePuppet::ApplyCleanHeadMaterial(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                          int32_t slot, ue3::UObject* parentMat,
                                          ue3::UObject* diffuseTex, ue3::UObject* whiteTex, ue3::UObject* normalTex,
                                          float r, float g, float b,
                                          float roughMin, float roughMax, float normalIntensity) {
    if (!m_headStaticComp || !origPE || !parentMat || !m_fnCreateAndSetMIC || !m_fnMicSetParent) return;

    ue3::UObject* retProp = nullptr;
    auto createIn = GetOrderedInputParams(refl, m_fnCreateAndSetMIC, &retProp);
    uint16_t createSz = refl.GetFunctionParmsSize(m_fnCreateAndSetMIC);
    if (createIn.empty() || !retProp || createSz == 0 || createSz > 64) return;

    uint8_t cp[64]{};
    int idxOff = refl.GetPropertyOffset(createIn[0]);
    int retOff = refl.GetPropertyOffset(retProp);
    if (idxOff < 0 || retOff < 0 || idxOff + 4 > 64 || retOff + 8 > 64) return;
    std::memcpy(cp + idxOff, &slot, 4);
    origPE(m_headStaticComp, m_fnCreateAndSetMIC, cp, nullptr);

    ue3::UObject* mic = nullptr;
    std::memcpy(&mic, cp + retOff, sizeof(ue3::UObject*));
    if (!IsObjectAlive(refl, mic, 0x80)) return;

    {
        auto parIn = GetOrderedInputParams(refl, m_fnMicSetParent);
        uint16_t parSz = refl.GetFunctionParmsSize(m_fnMicSetParent);
        if (!parIn.empty() && parSz > 0 && parSz <= 64) {
            int pOff = refl.GetPropertyOffset(parIn[0]);
            if (pOff >= 0 && pOff + 8 <= 64) {
                uint8_t pp[64]{};
                std::memcpy(pp + pOff, &parentMat, sizeof(ue3::UObject*));
                origPE(mic, m_fnMicSetParent, pp, nullptr);
            }
        }
    }

    auto setTex = [&](const char* paramName, ue3::UObject* tex) {
        if (!tex || !m_fnMicSetTexture) return;
        int32_t nameIdx = refl.FindNameIndex(paramName);
        if (nameIdx <= 0) return;
        auto inP = GetOrderedInputParams(refl, m_fnMicSetTexture);
        uint16_t sz = refl.GetFunctionParmsSize(m_fnMicSetTexture);
        if (inP.size() < 2 || sz == 0 || sz > 64) return;
        int nOff = refl.GetPropertyOffset(inP[0]);
        int vOff = refl.GetPropertyOffset(inP[1]);
        if (nOff < 0 || vOff < 0 || nOff + 8 > 64 || vOff + 8 > 64) return;
        uint8_t buf[64]{};
        ue3::FName fn{ nameIdx, 0 };
        std::memcpy(buf + nOff, &fn, sizeof(ue3::FName));
        std::memcpy(buf + vOff, &tex, sizeof(ue3::UObject*));
        origPE(mic, m_fnMicSetTexture, buf, nullptr);
    };

    auto setVec = [&](const char* paramName, float cr, float cg, float cb, float ca) {
        if (!m_fnMicSetVector) return;
        int32_t nameIdx = refl.FindNameIndex(paramName);
        if (nameIdx <= 0) return;
        auto inP = GetOrderedInputParams(refl, m_fnMicSetVector);
        uint16_t sz = refl.GetFunctionParmsSize(m_fnMicSetVector);
        if (inP.size() < 2 || sz == 0 || sz > 64) return;
        int nOff = refl.GetPropertyOffset(inP[0]);
        int vOff = refl.GetPropertyOffset(inP[1]);
        if (nOff < 0 || vOff < 0 || nOff + 8 > 64 || vOff + 16 > 64) return;
        uint8_t buf[64]{};
        ue3::FName fn{ nameIdx, 0 };
        float rgba[4] = { cr, cg, cb, ca };
        std::memcpy(buf + nOff, &fn, sizeof(ue3::FName));
        std::memcpy(buf + vOff, rgba, 16);
        origPE(mic, m_fnMicSetVector, buf, nullptr);
    };

    auto setScalar = [&](const char* paramName, float val) {
        if (!m_fnMicSetScalar) return;
        int32_t nameIdx = refl.FindNameIndex(paramName);
        if (nameIdx <= 0) return;
        auto inP = GetOrderedInputParams(refl, m_fnMicSetScalar);
        uint16_t sz = refl.GetFunctionParmsSize(m_fnMicSetScalar);
        if (inP.size() < 2 || sz == 0 || sz > 64) return;
        int nOff = refl.GetPropertyOffset(inP[0]);
        int vOff = refl.GetPropertyOffset(inP[1]);
        if (nOff < 0 || vOff < 0 || nOff + 8 > 64 || vOff + 4 > 64) return;
        uint8_t buf[64]{};
        ue3::FName fn{ nameIdx, 0 };
        std::memcpy(buf + nOff, &fn, sizeof(ue3::FName));
        std::memcpy(buf + vOff, &val, 4);
        origPE(mic, m_fnMicSetScalar, buf, nullptr);
    };

    ue3::UObject* effDiff = diffuseTex ? diffuseTex : whiteTex;
    if (effDiff) {
        setTex("DiffuseMap1", effDiff);
        setTex("DiffuseMap2", effDiff);
        setTex("DiffuseMap3", effDiff);
        setTex("DiffuseMap", effDiff);
    }
    if (whiteTex) {
        setTex("Mask(R:1 B:2 G:3)", whiteTex);
        setTex("Cavity_Map", whiteTex);
    }
    if (normalTex) {
        setTex("bASENormalMap", normalTex);
        setTex("NormalMap", normalTex);
        setTex("NormalMap1", normalTex);
    }
    setVec("DiffuseColor",  r, g, b, 1.0f);
    setVec("DiffuseColor2", r, g, b, 1.0f);
    setVec("DiffuseColor3", r, g, b, 1.0f);
    setScalar("BaseNormalMap_Intensity", normalIntensity);
    setScalar("NormalIntensity", normalIntensity);
    setScalar("Normal1_Intensity", normalIntensity > 0.01f ? normalIntensity : 0.0f);
    setScalar("NormalMap1 uvs", 8.0f);
    setScalar("Cavity_intensity", 0.0f);
    setScalar("DetailNormalIntensity", 0.0f);
    setScalar("PatchDetailNormalIntensity", 0.0f);
    setScalar("Roughness1_Min", roughMin);
    setScalar("Roughness1_Max", roughMax);
    setScalar("RoughnessMin", roughMin);
    setScalar("RoughnessMax", roughMax);
}

void RemotePuppet::SpawnHeadActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                  ue3::UObject* localHero, const ue3::FVector& spawnLoc) {
    // Use the same LOD0 carrier even when the skeletal mesh changes to Blake12.
    if (m_mergedBody || m_headActor || !m_clsDynSMActorSpawn || !m_fnSpawn || !localHero || !origPE ||
        !m_fnSetStaticMesh || m_setStatMeshOff < 0 || m_setStatMeshOff + 8 > m_setStatParmsSize ||
        m_setStatParmsSize > 128 || m_staticMeshPropOff < 0 || m_dynSmCompOff < 0 ||
        !m_puppetSkelComp || !m_fnSkelAttachComp || m_headBoneFName.Index <= 0 ||
        m_skelAttachCompOff < 0 || m_skelAttachCompOff + 8 > m_skelAttachParmsSize ||
        m_skelAttachBoneOff < 0 || m_skelAttachBoneOff + 8 > m_skelAttachParmsSize ||
        m_skelAttachParmsSize > 128) return;

    constexpr const char* carrier = "StaticMesh 02_Blake.Blake_head";
    // Prefer the live hero's reference. The reflection name cache can outlive a map.
    ue3::UObject* headStaticMesh = nullptr;
    ue3::UObject* source = nullptr;
    if (m_heroHeadMeshCompOff >= 0 && refl.ReadAt(localHero, m_heroHeadMeshCompOff, source) &&
        IsObjectAlive(refl, source, 0x100)) {
        refl.ReadAt(source, m_staticMeshPropOff, headStaticMesh);
    }
    auto knownCarrier = [&] {
        return IsObjectAlive(refl, headStaticMesh, 0x70) && refl.GetFullName(headStaticMesh) == carrier;
    };
    if (!knownCarrier()) headStaticMesh = refl.FindObjectByFullName(carrier);
    if (!knownCarrier()) {
        O2_LOG_WARN("RemotePuppet: missing proxy %s (Blake12=%d)", carrier, int(m_isBlake12));
        return;
    }

    uint8_t parms[256]{};
    std::memcpy(parms + m_spawnClassOff, &m_clsDynSMActorSpawn, sizeof(ue3::UObject*));
    if (m_spawnLocOff >= 0)       std::memcpy(parms + m_spawnLocOff, &spawnLoc, sizeof(ue3::FVector));
    if (m_spawnNoColFailOff >= 0) { uint32_t one = 1; std::memcpy(parms + m_spawnNoColFailOff, &one, 4); }
    if (m_spawnNoFailOff >= 0)    { uint32_t one = 1; std::memcpy(parms + m_spawnNoFailOff, &one, 4); }
    origPE(localHero, m_fnSpawn, parms, nullptr);

    ue3::UObject* spawned = nullptr;
    std::memcpy(&spawned, parms + m_spawnRetOff, sizeof(ue3::UObject*));
    if (!spawned || !refl.IsReadablePtr(spawned, 0x100)) return;

    m_headActor = spawned;
    Own(refl, m_headActor);

    if (m_fnSetCollision && m_setColParmsSize > 0 && m_setColParmsSize <= 128) {
        uint8_t colP[128]{};
        ue3::CallNative(origPE, m_headActor, m_fnSetCollision, colP, ue3::NativeFn::SetCollision);
    }
    if (m_propActorCollideWorld) refl.WriteBoolProperty(m_headActor, m_propActorCollideWorld, false);
    if (m_propActorStatic)       refl.WriteBoolProperty(m_headActor, m_propActorStatic, false);
    if (m_propActorMovable)      refl.WriteBoolProperty(m_headActor, m_propActorMovable, true);
    if (m_fnSetPhysics) { uint8_t p[32]{}; ue3::CallNative(origPE, m_headActor, m_fnSetPhysics, p, ue3::NativeFn::SetPhysics); }
    ApplyActorHidden(refl, origPE, m_headActor, false);

    m_headStaticComp = nullptr;
    refl.ReadAt(m_headActor, m_dynSmCompOff, m_headStaticComp);
    if (!m_headStaticComp || !refl.IsReadablePtr(m_headStaticComp, 0x100)) return;

    if (m_fnSetStaticMesh && m_setStatMeshOff >= 0 && m_setStatParmsSize <= 128) {
        uint8_t mp[128]{};
        std::memcpy(mp + m_setStatMeshOff, &headStaticMesh, sizeof(ue3::UObject*));
        origPE(m_headStaticComp, m_fnSetStaticMesh, mp, nullptr);
    }
    m_heroHeadBaseRot = { 0, -16384, 0 };
    if (m_fnCompSetRotation) {
        auto inP = GetOrderedInputParams(refl, m_fnCompSetRotation);
        if (!inP.empty() && refl.GetFunctionParmsSize(m_fnCompSetRotation) <= 64) {
            uint8_t rp[64]{};
            int roff = refl.GetPropertyOffset(inP[0]);
            if (roff >= 0 && roff + 12 <= 64) {
                std::memcpy(rp + roff, &m_heroHeadBaseRot, sizeof(ue3::FRotator));
                origPE(m_headStaticComp, m_fnCompSetRotation, rp, nullptr);
            }
        }
    }
    InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetOwnerNoSee, false);
    InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetOnlyOwnerSee, false);
    InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetHidden, false);
    if (m_propCompHiddenGame)       refl.WriteBoolProperty(m_headStaticComp, m_propCompHiddenGame, false);
    if (m_propCompAcceptsLights)    refl.WriteBoolProperty(m_headStaticComp, m_propCompAcceptsLights, true);
    if (m_propCompAcceptsDynLights) refl.WriteBoolProperty(m_headStaticComp, m_propCompAcceptsDynLights, true);
    if (m_propCompUsePrecompShad)   refl.WriteBoolProperty(m_headStaticComp, m_propCompUsePrecompShad, false);

    ue3::UObject* skinParent   = refl.FindObjectByFullName("Material 01_Material.Character.Skin_Blend-01_Mat");
    if (!skinParent) skinParent = refl.FindObjectByFullName("MaterialInstanceConstant 02_Blake.Blake_Hands_Inst");
    ue3::UObject* whiteTex     = refl.FindObjectByFullName("Texture2D EngineResources.WhiteSquareTexture");
    ue3::UObject* flatNormTex  = refl.FindObjectByFullName("Texture2D EngineMaterials.DefaultNormal");
    ue3::UObject* eyeDiffTex   = refl.FindObjectByFullName("Texture2D 01_Material.Character.Eye_Test_d");
    ue3::UObject* eyeNormTex   = refl.FindObjectByFullName("Texture2D 01_Material.Character.Eye_Test_n");

    if (skinParent && whiteTex && m_fnCreateAndSetMIC && m_fnMicSetParent) {
        ApplyCleanHeadMaterial(refl, origPE, 0, skinParent, whiteTex, whiteTex, flatNormTex,
                               0.15f, 0.088f, 0.060f, 0.65f, 0.88f, 0.0f);
        ApplyCleanHeadMaterial(refl, origPE, 1, skinParent,
                               eyeDiffTex ? eyeDiffTex : whiteTex, whiteTex,
                               eyeNormTex ? eyeNormTex : flatNormTex,
                               0.20f, 0.20f, 0.20f, 0.08f, 0.16f, eyeNormTex ? 0.35f : 0.0f);
    }

    if (m_puppetActor && m_smaLightEnvOff >= 0 && m_fnCompSetLightEnv) {
        ue3::UObject* puppetLE = nullptr;
        if (refl.ReadAt(m_puppetActor, m_smaLightEnvOff, puppetLE) && IsObjectAlive(refl, puppetLE, 0x80)) {
            auto leIn = GetOrderedInputParams(refl, m_fnCompSetLightEnv);
            if (!leIn.empty() && refl.GetFunctionParmsSize(m_fnCompSetLightEnv) <= 32) {
                uint8_t lp[32]{};
                int off = refl.GetPropertyOffset(leIn[0]);
                if (off >= 0 && off + 8 <= 32) {
                    std::memcpy(lp + off, &puppetLE, sizeof(ue3::UObject*));
                    origPE(m_headStaticComp, m_fnCompSetLightEnv, lp, nullptr);
                }
            }
        }
    }

    m_headAttachedToBone = false;
    {
        if (m_forcedLodOff >= 0) refl.WriteAt<int32_t>(m_headStaticComp, m_forcedLodOff, 1);
        if (m_propCompCastShadow)    refl.WriteBoolProperty(m_headStaticComp, m_propCompCastShadow, false);
        if (m_propCompCastDynShadow) refl.WriteBoolProperty(m_headStaticComp, m_propCompCastDynShadow, false);
        if (m_compBoundsScaleOff >= 0) {
            // Keep the proxy bounds around the upper body while the head
            // crosses the near plane or a door frame. Depth still clips its pixels.
            float bs = 9.0f;
            refl.WriteAt<float>(m_headStaticComp, m_compBoundsScaleOff, bs);
        }
        // Odlaczamy od pustego m_headActor i przypinamy bezposrednio do kosci Hero_Head na szkielecie puppeta
        if (m_fnDetachComponent) {
            auto dIn = GetOrderedInputParams(refl, m_fnDetachComponent);
            uint16_t dsz = refl.GetFunctionParmsSize(m_fnDetachComponent);
            if (!dIn.empty() && dsz <= 64) {
                uint8_t dp[64]{};
                int doff = refl.GetPropertyOffset(dIn[0]);
                if (doff >= 0 && doff + 8 <= 64) {
                    std::memcpy(dp + doff, &m_headStaticComp, sizeof(ue3::UObject*));
                    origPE(m_headActor, m_fnDetachComponent, dp, nullptr);
                }
            }
        }
        uint8_t ap[128]{};
        std::memcpy(ap + m_skelAttachCompOff, &m_headStaticComp, sizeof(ue3::UObject*));
        std::memcpy(ap + m_skelAttachBoneOff, &m_headBoneFName, sizeof(ue3::FName));
        if (m_skelAttachLocOff >= 0 && m_skelAttachLocOff + 12 <= 128) {
            ue3::FVector zeroLoc{ 0.0f, 0.0f, 0.0f };
            std::memcpy(ap + m_skelAttachLocOff, &zeroLoc, sizeof(ue3::FVector));
        }
        if (m_skelAttachRotOff >= 0 && m_skelAttachRotOff + 12 <= 128) {
            ue3::FRotator zeroRot{ 0, 0, 0 };
            std::memcpy(ap + m_skelAttachRotOff, &zeroRot, sizeof(ue3::FRotator));
        }
        if (m_skelAttachScaleOff >= 0 && m_skelAttachScaleOff + 12 <= 128) {
            ue3::FVector oneScale{ 1.0f, 1.0f, 1.0f };
            std::memcpy(ap + m_skelAttachScaleOff, &oneScale, sizeof(ue3::FVector));
        }
        origPE(m_puppetSkelComp, m_fnSkelAttachComp, ap, nullptr);
        m_headAttachedToBone = true;
        ++m_headGeneration;
        m_collar = {};
        m_socketRefreshes = 0;
        m_headHiddenForExt = !m_useExternalHeadMesh;
        if (m_headHiddenForExt) InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetHidden, true);
        if (m_fnForceUpdateComps && m_forceUpdateParmsSize <= 64) {
            uint8_t fup[64]{};
            origPE(m_puppetActor, m_fnForceUpdateComps, fup, nullptr);
        }
        float hm[16]{};
        if (m_smcLtwOff >= 0) refl.ReadAt(m_headStaticComp, m_smcLtwOff, hm);
        O2_LOG_INFO("RemotePuppet: NATYWNIE PRZYPIETO m_headStaticComp=%p do kosci Hero_Head! LTW_pos=(%.1f,%.1f,%.1f) X=(%.2f,%.2f,%.2f) Y=(%.2f,%.2f,%.2f) Z=(%.2f,%.2f,%.2f)",
                    m_headStaticComp, hm[12], hm[13], hm[14],
                    hm[0], hm[1], hm[2], hm[4], hm[5], hm[6], hm[8], hm[9], hm[10]);
        return;
    }

}

void RemotePuppet::SpawnCamcorderActor(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                       ue3::UObject* localHero, const ue3::FVector& spawnLoc) {
    if (m_camcorderActor || !m_clsSkelActorSpawnable || !m_fnSpawn || !localHero || !origPE) return;
    if (m_heroCameraMeshOff < 0 || m_smaSkelCompOff < 0 || m_smcSkelMeshOff < 0) return;

    ue3::UObject* heroCamComp = nullptr;
    if (!refl.ReadAt(localHero, m_heroCameraMeshOff, heroCamComp) || !refl.IsReadablePtr(heroCamComp, 0x100)) return;
    ue3::UObject* camSkelMesh = nullptr;
    if (!refl.ReadAt(heroCamComp, m_smcSkelMeshOff, camSkelMesh) || !refl.IsReadablePtr(camSkelMesh, 0x70)) return;

    // Pobierz nazwe socketu kamery z OLHero::CamcorderSocketBoneName ("CamcorderHandSocket")
    if (m_camSocketFName.Index <= 0) {
        if (m_heroCamSocketOff >= 0) refl.ReadAt(localHero, m_heroCamSocketOff, m_camSocketFName);
        if (m_camSocketFName.Index <= 0) {
            int32_t idx = refl.FindNameIndex("CamcorderHandSocket");
            if (idx > 0) m_camSocketFName = { idx, 0 };
        }
    }

    uint8_t parms[256]{};
    std::memcpy(parms + m_spawnClassOff, &m_clsSkelActorSpawnable, sizeof(ue3::UObject*));
    if (m_spawnLocOff >= 0)       std::memcpy(parms + m_spawnLocOff, &spawnLoc, sizeof(ue3::FVector));
    if (m_spawnNoColFailOff >= 0) { uint32_t one = 1; std::memcpy(parms + m_spawnNoColFailOff, &one, 4); }
    if (m_spawnNoFailOff >= 0)    { uint32_t one = 1; std::memcpy(parms + m_spawnNoFailOff, &one, 4); }
    origPE(localHero, m_fnSpawn, parms, nullptr);

    ue3::UObject* spawned = nullptr;
    std::memcpy(&spawned, parms + m_spawnRetOff, sizeof(ue3::UObject*));
    if (!spawned || !refl.IsReadablePtr(spawned, 0x100)) return;

    m_camcorderActor = spawned;
    Own(refl, m_camcorderActor);

    if (m_fnSetCollision && m_setColParmsSize > 0 && m_setColParmsSize <= 128) {
        uint8_t colP[128]{};
        ue3::CallNative(origPE, m_camcorderActor, m_fnSetCollision, colP, ue3::NativeFn::SetCollision);
    }
    if (m_propActorCollideWorld) refl.WriteBoolProperty(m_camcorderActor, m_propActorCollideWorld, false);
    if (m_propActorStatic)       refl.WriteBoolProperty(m_camcorderActor, m_propActorStatic, false);
    if (m_propActorMovable)      refl.WriteBoolProperty(m_camcorderActor, m_propActorMovable, true);
    if (m_fnSetPhysics) { uint8_t p[32]{}; ue3::CallNative(origPE, m_camcorderActor, m_fnSetPhysics, p, ue3::NativeFn::SetPhysics); }

    // Domyslnie ukryta do chwili gdy Blake wyciaga/podnosi kamere
    ApplyActorHidden(refl, origPE, m_camcorderActor, true);
    m_lastCamHidden = true;

    m_camcorderSkelComp = nullptr;
    refl.ReadAt(m_camcorderActor, m_smaSkelCompOff, m_camcorderSkelComp);
    if (!m_camcorderSkelComp || !refl.IsReadablePtr(m_camcorderSkelComp, 0x100)) return;

    if (m_fnSetSkeletalMesh && m_setSkelMeshOff >= 0 && m_setSkelParmsSize <= 128) {
        uint8_t mp[128]{};
        std::memcpy(mp + m_setSkelMeshOff, &camSkelMesh, sizeof(ue3::UObject*));
        origPE(m_camcorderSkelComp, m_fnSetSkeletalMesh, mp, nullptr);
    } else {
        refl.WriteAt(m_camcorderSkelComp, m_smcSkelMeshOff, camSkelMesh);
    }

    // Kopiujemy materialy kamery z OLHero->CameraMesh
    if (m_fnGetMaterial && m_fnSetMaterial) {
        ue3::UObject* getRet = nullptr;
        auto getIn = GetOrderedInputParams(refl, m_fnGetMaterial, &getRet);
        auto setIn = GetOrderedInputParams(refl, m_fnSetMaterial);
        if (!getIn.empty() && getRet && setIn.size() >= 2 &&
            refl.GetFunctionParmsSize(m_fnGetMaterial) <= 64 &&
            refl.GetFunctionParmsSize(m_fnSetMaterial) <= 64) {
            int gIdx = refl.GetPropertyOffset(getIn[0]), gRet = refl.GetPropertyOffset(getRet);
            int sIdx = refl.GetPropertyOffset(setIn[0]), sMat = refl.GetPropertyOffset(setIn[1]);
            for (int32_t slot = 0; slot < 6; ++slot) {
                uint8_t gp[64]{};
                std::memcpy(gp + gIdx, &slot, 4);
                origPE(heroCamComp, m_fnGetMaterial, gp, nullptr);
                ue3::UObject* mat = nullptr;
                std::memcpy(&mat, gp + gRet, sizeof(ue3::UObject*));
                if (mat && refl.IsReadablePtr(mat, 0x70)) {
                    uint8_t sp[64]{};
                    std::memcpy(sp + sIdx, &slot, 4);
                    std::memcpy(sp + sMat, &mat, sizeof(ue3::UObject*));
                    origPE(m_camcorderSkelComp, m_fnSetMaterial, sp, nullptr);
                }
            }
        }
    }

    InvokeSimpleBool(refl, origPE, m_camcorderSkelComp, m_fnCompSetOwnerNoSee, false);
    InvokeSimpleBool(refl, origPE, m_camcorderSkelComp, m_fnCompSetOnlyOwnerSee, false);
    InvokeSimpleBool(refl, origPE, m_camcorderSkelComp, m_fnCompSetHidden, false);
    if (m_propCompHiddenGame)       refl.WriteBoolProperty(m_camcorderSkelComp, m_propCompHiddenGame, false);
    if (m_propCompAcceptsLights)    refl.WriteBoolProperty(m_camcorderSkelComp, m_propCompAcceptsLights, true);
    if (m_propCompAcceptsDynLights) refl.WriteBoolProperty(m_camcorderSkelComp, m_propCompAcceptsDynLights, true);
    if (m_propCompUsePrecompShad)   refl.WriteBoolProperty(m_camcorderSkelComp, m_propCompUsePrecompShad, false);
    if (m_smcForceRefposeOff >= 0)  refl.WriteAt<int32_t>(m_camcorderSkelComp, m_smcForceRefposeOff, 1);

    if (m_puppetActor && m_smaLightEnvOff >= 0 && m_fnCompSetLightEnv) {
        ue3::UObject* puppetLE = nullptr;
        if (refl.ReadAt(m_puppetActor, m_smaLightEnvOff, puppetLE) && IsObjectAlive(refl, puppetLE, 0x80)) {
            auto leIn = GetOrderedInputParams(refl, m_fnCompSetLightEnv);
            if (!leIn.empty() && refl.GetFunctionParmsSize(m_fnCompSetLightEnv) <= 32) {
                uint8_t lp[32]{};
                int off = refl.GetPropertyOffset(leIn[0]);
                if (off >= 0 && off + 8 <= 32) {
                    std::memcpy(lp + off, &puppetLE, sizeof(ue3::UObject*));
                    origPE(m_camcorderSkelComp, m_fnCompSetLightEnv, lp, nullptr);
                }
            }
        }
    }

    if (m_fnForceUpdateComps) {
        uint8_t fup[64]{};
        origPE(m_camcorderActor, m_fnForceUpdateComps, fup, nullptr);
    }

    O2_LOG_INFO("RemotePuppet: zespawnowano kamere 3D Blake'a %p (%s, socket='%s')",
                m_camcorderActor, refl.GetFullName(camSkelMesh).c_str(),
                m_camSocketFName.Index > 0 ? refl.GetNameByIndex(m_camSocketFName.Index).c_str() : "NONE");
}

void RemotePuppet::SyncAttachedActorTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                              ue3::UObject* act, const ue3::FVector& pos, const ue3::FRotator& rot) {
    if (!act || !origPE || !IsObjectAlive(refl, act, 0x100)) return;
    bool d = false, pd = false;
    if ((m_propActorDeleteMe && refl.ReadBoolProperty(act, m_propActorDeleteMe, d) && d) ||
        (m_propActorPendingDelete && refl.ReadBoolProperty(act, m_propActorPendingDelete, pd) && pd)) {
        return;
    }

    bool locOk = false;
    if (m_fnSetLocation && m_setLocVecOff >= 0 && m_setLocParmsSize <= 128) {
        uint8_t lp[128]{};
        std::memcpy(lp + m_setLocVecOff, &pos, sizeof(ue3::FVector));
        ue3::CallNative(origPE, act, m_fnSetLocation, lp, ue3::NativeFn::SetLocation);
        if (m_setLocRetOff >= 0) {
            uint32_t ret = 0;
            std::memcpy(&ret, lp + m_setLocRetOff, 4);
            locOk = (ret != 0);
        }
    }
    if (!locOk && m_actorLocOff >= 0) {
        ue3::FVector checkLoc{};
        if (refl.ReadAt(act, m_actorLocOff, checkLoc) && checkLoc.DistSq(pos) < 1.0f) locOk = true;
    }

    bool rotOk = false;
    if (m_fnSetRotation && m_setRotRotOff >= 0 && m_setRotParmsSize <= 128) {
        uint8_t rp[128]{};
        std::memcpy(rp + m_setRotRotOff, &rot, sizeof(ue3::FRotator));
        ue3::CallNative(origPE, act, m_fnSetRotation, rp, ue3::NativeFn::SetRotation);
        if (m_setRotRetOff >= 0) {
            uint32_t ret = 0;
            std::memcpy(&ret, rp + m_setRotRetOff, 4);
            rotOk = (ret != 0);
        }
    }
    if (!rotOk && m_actorRotOff >= 0) {
        ue3::FRotator checkRot{};
        if (refl.ReadAt(act, m_actorRotOff, checkRot) &&
            (checkRot.Yaw & 0xFFFF) == (rot.Yaw & 0xFFFF) &&
            (checkRot.Pitch & 0xFFFF) == (rot.Pitch & 0xFFFF)) {
            rotOk = true;
        }
    }

    if (!locOk && m_actorLocOff >= 0) refl.WriteAt(act, m_actorLocOff, pos);
    if (!rotOk && m_actorRotOff >= 0) refl.WriteAt(act, m_actorRotOff, rot);
    if ((!locOk || !rotOk) && m_fnForceUpdateComps && m_forceUpdateParmsSize <= 64) {
        uint8_t fup[64]{};
        if (m_propForceUpdateTransOnly) {
            int off = refl.GetPropertyOffset(m_propForceUpdateTransOnly);
            uint32_t mask = refl.GetBoolPropertyBitMask(m_propForceUpdateTransOnly);
            if (off >= 0 && off + 4 <= 64) {
                uint32_t v = mask ? mask : 1U;
                std::memcpy(fup + off, &v, 4);
            }
        }
        origPE(act, m_fnForceUpdateComps, fup, nullptr);
    }
}

void RemotePuppet::UpdateHeadAndCamcorderTransform(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                                   const net::PacketPlayerState& /*st*/) {
    if (!m_puppetSkelComp || !origPE || !IsObjectAlive(refl, m_puppetSkelComp, 0x100)) return;
    if (m_headActor && (!IsObjectAlive(refl, m_headActor, 0x100) ||
                        !IsObjectAlive(refl, m_headStaticComp, 0x100))) {
        m_headActor = m_headStaticComp = nullptr;
        m_headAttachedToBone = false;
    }
    if (m_headAttachedToBone && m_headStaticComp) {
        const bool hide = m_lastHidden || !m_useExternalHeadMesh;
        if (hide != m_headHiddenForExt) {
            InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetHidden, hide);
            if (m_propCompHiddenGame) refl.WriteBoolProperty(m_headStaticComp, m_propCompHiddenGame, hide);
            m_headHiddenForExt = hide;
        }
    }

    // 2. Prawdziwa kamera 3D (PlayerCamera-01) w prawej dloni Blake'a (CamcorderHandSocket)
    if (m_camcorderActor) {
        if (!IsObjectAlive(refl, m_camcorderActor, 0x100)) {
            m_camcorderActor = nullptr;
            m_camcorderSkelComp = nullptr;
        } else {
            bool hideCam = m_lastHidden || !m_camVisibleNow;
            if (hideCam != m_lastCamHidden) {
                ApplyActorHidden(refl, origPE, m_camcorderActor, hideCam);
                m_lastCamHidden = hideCam;
            }
            if (!hideCam) {
                ue3::FVector  camPos{};
                ue3::FRotator camRot{};
                bool gotSock = (m_camSocketFName.Index > 0) &&
                               GetSocketWorldTransform(refl, origPE, m_puppetSkelComp, m_camSocketFName, camPos, camRot);
                if (!gotSock || camPos.DistSq(m_curLoc) > 250.0f * 250.0f) {
                    int32_t rHandIdx = refl.FindNameIndex("Hero_R_Hand");
                    if (rHandIdx > 0 && GetBoneWorldLocation(refl, origPE, m_puppetSkelComp, { rHandIdx, 0 }, camPos)) {
                        camRot = { static_cast<int16_t>(m_curPitchURU), static_cast<int32_t>(m_curYawURU), 0 };
                        gotSock = true;
                    }
                }
                if (gotSock) {
                    SyncAttachedActorTransform(refl, origPE, m_camcorderActor, camPos, camRot);
                }
            }
        }
    }
}

// Optional cooked bodies already resident in UE3. No edits to shared meshes,
// no raw reads of native FMeshBone records, and no UObject kept across travel.
// The caller restores the stock body on every failure, before animation setup.
bool RemotePuppet::TryMergedBody(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                                 ue3::UObject* sourceComponent, ue3::UObject* sourceMesh) {
    if (!sourceComponent || m_headBoneFName.Index <= 0 ||
        !IsObjectAlive(refl, sourceComponent) || !IsObjectAlive(refl, sourceMesh)) return false;
    const auto source = refl.GetFullName(sourceMesh);
    const char* asset = nullptr;
    if (source == "SkeletalMesh 02_Blake.Blake") asset = "BlakeV6";
    else if (source == "SkeletalMesh 02_Blake.Blake_Clean") asset = "BlakeCleanV6";
    else if (source == "SkeletalMesh 02_Blake.Blake12") asset = "Blake12V6";
    if (!asset || refl.FindNameIndex(asset) <= 0) return false;
    const auto path = std::string("SkeletalMesh O2Coop.") + asset;
    auto* body = refl.FindObjectByFullName(path);
    if (!IsObjectAlive(refl, body) || refl.GetFullName(body) != path) return false;

    auto* cls = refl.FindClass("Class Engine.SkeletalMesh");
    auto* getBone = refl.FindFunction("Function Engine.SkeletalMeshComponent.GetBoneName");
    if (!cls || !getBone) return false;
    const int bones = refl.FindPropertyOffset(cls, "RefSkeleton");
    const int materials = refl.FindPropertyOffset(cls, "Materials");
    const int arg = refl.FindPropertyOffset(getBone, "BoneIndex");
    const int ret = refl.FindPropertyOffset(getBone, "ReturnValue");
    const int size = refl.GetFunctionParmsSize(getBone);
    if (bones < 0 || materials < 0 || arg < 0 || ret < 0 || size > 64 ||
        arg + 4 > size || ret + int(sizeof(ue3::FName)) > size) return false;
    auto count = [&](ue3::UObject* mesh, int offset) {
        ue3::TArray<uint8_t> header{};
        return refl.ReadAt(mesh, offset, header) && header.Data && header.Count > 0 &&
               header.Count <= header.Max ? header.Count : 0;
    };
    const int n = count(sourceMesh, bones);
    const int slots = count(sourceMesh, materials);
    if (n <= 0 || n > 256 || n != count(body, bones) || slots <= 0 ||
        count(body, materials) <= slots) return false;
    ue3::UObject* current = nullptr;
    if (!refl.ReadAt(sourceComponent, m_smcSkelMeshOff, current) || current != sourceMesh) return false;

    alignas(8) uint8_t set[128]{};
    std::memcpy(set + m_setSkelMeshOff, &body, sizeof(body));
    origPE(m_puppetSkelComp, m_fnSetSkeletalMesh, set, nullptr);
    if (!refl.ReadAt(m_puppetSkelComp, m_smcSkelMeshOff, current) || current != body) return false;
    auto boneAt = [&](ue3::UObject* comp, int32_t i) {
        alignas(8) uint8_t params[64]{};
        std::memcpy(params + arg, &i, sizeof(i));
        origPE(comp, getBone, params, nullptr);
        ue3::FName name{};
        std::memcpy(&name, params + ret, sizeof(name));
        return name;
    };
    bool foundHead = false;
    for (int i = 0; i < n; ++i) {
        const auto src = boneAt(sourceComponent, i);
        const auto dst = boneAt(m_puppetSkelComp, i);
        if (src.Index <= 0 || src.Index != dst.Index || src.Number != dst.Number) return false;
        foundHead |= src.Index == m_headBoneFName.Index && src.Number == m_headBoneFName.Number;
    }
    if (foundHead) O2_LOG_INFO("RemotePuppet: native body %s, %d bones, no proxy", path.c_str(), n);
    return foundHead;
}

void RemotePuppet::ConfigureVisibleMesh(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* localHero) {
    if (!localHero || !m_puppetActor || !m_puppetSkelComp || !origPE) return;
    if (m_smcSkelMeshOff < 0) return;

    // Jesli puppet ma juz poprawnie skonfigurowana, zywa siatke doroslego Blake'a (75 kosci + AnimTree),
    // NIE podmieniamy jej w locie (np. gdy w cutscence/retrospekcji OLHero tymczasowo zmienia mesh na 67-kosciowy Blake12)!
    if (m_lastAppliedMesh && IsObjectAlive(refl, m_lastAppliedMesh, 0x70)) {
        return;
    }

    if (m_headBoneFName.Index <= 0) {
        if (m_pawnHeadBoneNameOff >= 0) refl.ReadAt(localHero, m_pawnHeadBoneNameOff, m_headBoneFName);
        if (m_headBoneFName.Index <= 0) {
            int32_t idx = refl.FindNameIndex("Hero_Head");
            if (idx <= 0) idx = refl.FindNameIndex("Hero-Head");
            if (idx > 0) m_headBoneFName = { idx, 0 };
        }
    }

    ue3::UObject* srcComp = nullptr;
    ue3::UObject* srcMesh = nullptr;

    if (m_pawnMeshCompOff >= 0) {
        ue3::UObject* heroMeshComp = nullptr;
        if (refl.ReadAt(localHero, m_pawnMeshCompOff, heroMeshComp) && refl.IsReadablePtr(heroMeshComp, 0x100)) {
            srcComp = heroMeshComp;
            ue3::UObject* sm = nullptr;
            if (refl.ReadAt(heroMeshComp, m_smcSkelMeshOff, sm) && refl.IsReadablePtr(sm, 0x70)) {
                srcMesh = sm;
            }
        }
    }
    if (!srcMesh && m_heroDirtyBlakeOff >= 0) {
        ue3::UObject* sm = nullptr;
        if (refl.ReadAt(localHero, m_heroDirtyBlakeOff, sm) && refl.IsReadablePtr(sm, 0x70)) srcMesh = sm;
    }
    if (!srcMesh && m_heroCleanBlakeOff >= 0) {
        ue3::UObject* sm = nullptr;
        if (refl.ReadAt(localHero, m_heroCleanBlakeOff, sm) && refl.IsReadablePtr(sm, 0x70)) srcMesh = sm;
    }
    if (!srcMesh && srcComp) {
        ue3::UObject* sm = nullptr;
        if (refl.ReadAt(srcComp, m_smcSkelMeshOff, sm) && refl.IsReadablePtr(sm, 0x70)) srcMesh = sm;
    }
    if (!srcMesh || srcMesh == m_lastAppliedMesh) return;

    // Keep source identity for level changes even when using a combined mesh.
    const bool canSet = m_fnSetSkeletalMesh && m_setSkelMeshOff >= 0 &&
                        m_setSkelParmsSize <= 128 && m_setSkelMeshOff <= m_setSkelParmsSize - 8;
    m_mergedBody = canSet && TryMergedBody(refl, origPE, srcComp, srcMesh);
    if (!m_mergedBody && canSet) {
        alignas(8) uint8_t parms[128]{};
        std::memcpy(parms + m_setSkelMeshOff, &srcMesh, sizeof(ue3::UObject*));
        origPE(m_puppetSkelComp, m_fnSetSkeletalMesh, parms, nullptr);
    } else if (!canSet) {
        refl.WriteAt(m_puppetSkelComp, m_smcSkelMeshOff, srcMesh);
    }

    // The supplied Clean FBX preserves the five body slots. Reuse UE3's live
    // material instances, including their parameters. Never touch the V6 face
    // or hair slots. Unknown layouts retain their own materials.
    int32_t bodySlots = m_mergedBody ? 0 : 8;
    if (m_mergedBody && refl.GetFullName(srcMesh) == "SkeletalMesh 02_Blake.Blake_Clean") {
        auto* cls = refl.FindClass("Class Engine.SkeletalMesh");
        const int offset = cls ? refl.FindPropertyOffset(cls, "Materials") : -1;
        ue3::TArray<ue3::UObject*> table{};
        if (offset >= 0 && refl.ReadAt(srcMesh, offset, table) && table.Data &&
            table.Count == 5 && table.Max >= table.Count) bodySlots = table.Count;
        else O2_LOG_WARN("RemotePuppet: unexpected Clean material layout, keeping merged defaults");
    }
    if (bodySlots && srcComp && m_fnGetMaterial && m_fnSetMaterial) {
        ue3::UObject* getRet = nullptr;
        auto getIn = GetOrderedInputParams(refl, m_fnGetMaterial, &getRet);
        auto setIn = GetOrderedInputParams(refl, m_fnSetMaterial);
        uint16_t getSz = refl.GetFunctionParmsSize(m_fnGetMaterial);
        uint16_t setSz = refl.GetFunctionParmsSize(m_fnSetMaterial);

        if (!getIn.empty() && getRet && setIn.size() >= 2 && getSz <= 64 && setSz <= 64) {
            int gIdxOff = refl.GetPropertyOffset(getIn[0]);
            int gRetOff = refl.GetPropertyOffset(getRet);
            int sIdxOff = refl.GetPropertyOffset(setIn[0]);
            int sMatOff = refl.GetPropertyOffset(setIn[1]);

            auto fits = [](int offset, int width, int size) {
                return offset >= 0 && offset <= size - width;
            };
            const bool valid = fits(gIdxOff, 4, getSz) && fits(gRetOff, sizeof(ue3::UObject*), getSz) &&
                               fits(sIdxOff, 4, setSz) && fits(sMatOff, sizeof(ue3::UObject*), setSz);
            for (int32_t slot = 0; valid && slot < bodySlots; ++slot) {
                alignas(8) uint8_t gp[64]{};
                std::memcpy(gp + gIdxOff, &slot, 4);
                origPE(srcComp, m_fnGetMaterial, gp, nullptr);
                ue3::UObject* mat = nullptr;
                std::memcpy(&mat, gp + gRetOff, sizeof(ue3::UObject*));
                if (mat && refl.IsReadablePtr(mat, 0x70)) {
                    alignas(8) uint8_t sp[64]{};
                    std::memcpy(sp + sIdxOff, &slot, 4);
                    std::memcpy(sp + sMatOff, &mat, sizeof(ue3::UObject*));
                    origPE(m_puppetSkelComp, m_fnSetMaterial, sp, nullptr);
                }
            }
        }
    }

    // 3. Zlapanie wbudowanego AnimNodeSequence i aktywacja 2-kanalowego cross-fadera SkelMesh_AnimTree!
    ue3::UObject* origSeqNode = nullptr;
    if (m_smcAnimationsOff >= 0) {
        ue3::UObject* animObj = nullptr;
        if (refl.ReadAt(m_puppetSkelComp, m_smcAnimationsOff, animObj) && refl.IsReadablePtr(animObj, 0x100)) {
            origSeqNode = animObj;
        }
    }
    SetupDualBlendAnimTree(refl, origPE, origSeqNode);

    // 4. Oswietlenie + odswiezanie kosci i tickowanie AnimTree (nawet poza kadrem)
    if (m_propCompAcceptsLights)    refl.WriteBoolProperty(m_puppetSkelComp, m_propCompAcceptsLights, true);
    if (m_propCompAcceptsDynLights) refl.WriteBoolProperty(m_puppetSkelComp, m_propCompAcceptsDynLights, true);
    if (m_propCompUsePrecompShad)   refl.WriteBoolProperty(m_puppetSkelComp, m_propCompUsePrecompShad, false);
    if (m_propUpdateSkelNotRend)    refl.WriteBoolProperty(m_puppetSkelComp, m_propUpdateSkelNotRend, true);
    if (m_propTickAnimNotRend)      refl.WriteBoolProperty(m_puppetSkelComp, m_propTickAnimNotRend, true);
    // Update attached components when UE3 evaluates the puppet pose, including
    // turns that change the socket orientation without moving its origin.
    if (m_propForceAttachments) refl.WriteBoolProperty(m_puppetSkelComp, m_propForceAttachments, true);
    if (m_propSkipBoneAtoms) refl.WriteBoolProperty(m_puppetSkelComp, m_propSkipBoneAtoms, false);
    if (m_propSkipTickAnimNodes)    refl.WriteBoolProperty(m_puppetSkelComp, m_propSkipTickAnimNodes, false);
    if (m_propNoSkelUpdate)         refl.WriteBoolProperty(m_puppetSkelComp, m_propNoSkelUpdate, false);
    if (m_propPauseAnims)           refl.WriteBoolProperty(m_puppetSkelComp, m_propPauseAnims, false);
    if (m_smcUpdateFlagOff >= 0)    refl.WriteAt<uint8_t>(m_puppetSkelComp, m_smcUpdateFlagOff, 0);

    // 5. Kopiowanie orientacji komponentu z OLHero->Mesh
    m_heroMeshBaseRot = {};
    if (srcComp && m_smcRotOff >= 0 && m_fnCompSetRotation) {
        ue3::FRotator heroMeshRot{};
        if (refl.ReadAt(srcComp, m_smcRotOff, heroMeshRot)) {
            m_heroMeshBaseRot = heroMeshRot;
            auto inP = GetOrderedInputParams(refl, m_fnCompSetRotation);
            uint16_t sz = refl.GetFunctionParmsSize(m_fnCompSetRotation);
            if (!inP.empty() && sz <= 64) {
                uint8_t rp[64]{};
                int roff = refl.GetPropertyOffset(inP[0]);
                if (roff >= 0 && roff + 12 <= 64) {
                    std::memcpy(rp + roff, &heroMeshRot, sizeof(ue3::FRotator));
                    origPE(m_puppetSkelComp, m_fnCompSetRotation, rp, nullptr);
                }
            }
        }
    }

    // 6. Pelna widocznosc + skala 1.0
    InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetOwnerNoSee, false);
    InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetOnlyOwnerSee, false);
    InvokeSimpleBool(refl, origPE, m_puppetSkelComp, m_fnCompSetHidden, false);
    if (m_propCompHiddenGame) refl.WriteBoolProperty(m_puppetSkelComp, m_propCompHiddenGame, false);
    if (m_actorDrawScale3DOff >= 0) {
        ue3::FVector one{ 1.0f, 1.0f, 1.0f };
        refl.WriteAt(m_puppetActor, m_actorDrawScale3DOff, one);
    }

    // 7. AttachComponent + ForceUpdateComponents + ForceSkelUpdate
    bool attached = false;
    if (m_propCompAttached) refl.ReadBoolProperty(m_puppetSkelComp, m_propCompAttached, attached);
    if (!attached && m_fnAttachComponent) {
        auto inP = GetOrderedInputParams(refl, m_fnAttachComponent);
        uint16_t sz = refl.GetFunctionParmsSize(m_fnAttachComponent);
        if (!inP.empty() && sz <= 64) {
            uint8_t ap[64]{};
            int off = refl.GetPropertyOffset(inP[0]);
            if (off >= 0 && off + 8 <= 64) {
                std::memcpy(ap + off, &m_puppetSkelComp, sizeof(ue3::UObject*));
                origPE(m_puppetActor, m_fnAttachComponent, ap, nullptr);
            }
        }
    }
    if (m_fnForceUpdateComps) {
        uint8_t fup[64]{};
        origPE(m_puppetActor, m_fnForceUpdateComps, fup, nullptr);
    }
    if (m_fnForceSkelUpdate) {
        uint8_t skp[32]{};
        origPE(m_puppetSkelComp, m_fnForceSkelUpdate, skp, nullptr);
    }

    int32_t sbCount = 0;
    if (m_smcSpaceBasesOff >= 0) {
        ue3::TArray<uint8_t> sb{};
        if (refl.ReadAt(m_puppetSkelComp, m_smcSpaceBasesOff, sb)) sbCount = sb.Count;
    }

    if (srcComp) {
        m_animsCached = false;
        for (auto& a : m_anims) a = {};
        CacheBlakeAnimations(refl, origPE, srcComp, sbCount);
        m_boneCount = sbCount;
        IndexAnimSequences(refl); // teraz, a nie przy pierwszej akcji, zeby nie bylo przyciecia w grze
        // Animacje utykania sa zrobione pod predkosci z ustawien gry
        const auto readSpeed = [&](int off, float& speed) {
            float value = 0.0f;
            if (off >= 0 && refl.ReadAt(localHero, off, value) && value > 40.0f && value < 500.0f) speed = value;
        };
        readSpeed(m_heroHurtSpeedOff, m_hurtSpeed);
        readSpeed(m_heroHobbleSpeedOff, m_hobbleSpeed);
        readSpeed(m_heroHobbleRunSpeedOff, m_hobbleRunSpeed);
    }
    if (m_smcForceRefposeOff >= 0) {
        int32_t forceRef = ((m_dualBlendReady || m_puppetAnimNode) && m_animsCached) ? 0 : 1;
        refl.WriteAt<int32_t>(m_puppetSkelComp, m_smcForceRefposeOff, forceRef);
    }

    m_lastAppliedMesh = srcMesh;
    std::string meshFullName = refl.GetFullName(srcMesh);
    m_isBlake12 = (meshFullName.find("Blake12") != std::string::npos || meshFullName.find("blake12") != std::string::npos);
    O2_LOG_INFO("RemotePuppet: skonfigurowano '%s' (dualBlend=%d anims=%d idleLinkup=%d headBone='%s' spaceBases=%d blake12=%d)",
                meshFullName.c_str(),
                m_dualBlendReady ? 1 : 0, m_animsCached ? 1 : 0,
                m_anims[static_cast<size_t>(AnimSlot::StandIdle)].linkupIdx,
                refl.GetNameByIndex(m_headBoneFName.Index).c_str(), sbCount, m_isBlake12 ? 1 : 0);

    // 8. Startowa animacja Idle (bez zanieczyszczania m_prevTargetLoc!) + spawn glowy + spawn kamery 3D!
    if ((m_dualBlendReady || m_puppetAnimNode) && m_animsCached) {
        StartCrossfadeTo(refl, origPE, AnimSlot::StandIdle, 1.0f, 0.20f, true, false);
        if (m_fnForceSkelUpdate) {
            uint8_t skp[32]{};
            origPE(m_puppetSkelComp, m_fnForceSkelUpdate, skp, nullptr);
        }
    }
    if (!m_mergedBody) SpawnHeadActor(refl, origPE, localHero, m_curLoc);
    SpawnCamcorderActor(refl, origPE, localHero, m_curLoc);
}

bool RemotePuppet::SpawnPuppet(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                               ue3::UObject* playerCtrl, ue3::UObject* localHero,
                               const ue3::FVector& spawnLoc, uint16_t yawURU) {
    ue3::UObject* spawnTarget = localHero ? localHero : playerCtrl;
    ue3::UObject* spawnClass  = m_clsSkelActorSpawnable ? m_clsSkelActorSpawnable : m_clsSkelActor;
    if (!spawnTarget || !origPE || !m_fnSpawn || !spawnClass) return false;
    if (m_spawnClassOff < 0 || m_spawnRetOff < 0 || m_spawnParmsSize <= 0 || m_spawnParmsSize > 256) return false;

    // Zanim zespawnujemy nowego puppeta, posprzataj ewentualne stare osierocone aktory w tym poziomie!
    PurgeOrphanActors(refl, origPE, localHero, true);

    uint8_t parms[256]{};
    std::memcpy(parms + m_spawnClassOff, &spawnClass, sizeof(ue3::UObject*));
    if (m_spawnLocOff >= 0) std::memcpy(parms + m_spawnLocOff, &spawnLoc, sizeof(ue3::FVector));
    if (m_spawnRotOff >= 0) {
        ue3::FRotator rot{ 0, static_cast<int32_t>(yawURU), 0 };
        std::memcpy(parms + m_spawnRotOff, &rot, sizeof(ue3::FRotator));
    }
    if (m_spawnNoColFailOff >= 0) { uint32_t one = 1; std::memcpy(parms + m_spawnNoColFailOff, &one, 4); }
    if (m_spawnNoFailOff >= 0)    { uint32_t one = 1; std::memcpy(parms + m_spawnNoFailOff, &one, 4); }

    origPE(spawnTarget, m_fnSpawn, parms, nullptr);

    ue3::UObject* spawned = nullptr;
    std::memcpy(&spawned, parms + m_spawnRetOff, sizeof(ue3::UObject*));
    if (!spawned || !refl.IsReadablePtr(spawned, 0x100)) return false;

    m_puppetActor       = spawned;
    Own(refl, m_puppetActor);
    m_puppetSkelComp    = nullptr;
    m_puppetAnimNode    = nullptr;
    m_lastAppliedMesh   = nullptr;
    m_lastHeroRef       = localHero;
    m_loggedFirstMove   = false;
    m_rotChangeLogs     = 0;
    m_lastLoggedYaw     = yawURU;
    m_zCalibrated       = false;
    m_calibWaitFrames   = 0;
    m_calibratedZOffset = 0.0f;

    if (m_smaSkelCompOff >= 0) refl.ReadAt(m_puppetActor, m_smaSkelCompOff, m_puppetSkelComp);

    if (m_fnSetCollision && m_setColParmsSize > 0 && m_setColParmsSize <= 128) {
        uint8_t colP[128]{};
        ue3::CallNative(origPE, m_puppetActor, m_fnSetCollision, colP, ue3::NativeFn::SetCollision);
    }
    if (m_propActorCollideWorld)  refl.WriteBoolProperty(m_puppetActor, m_propActorCollideWorld, false);
    if (m_propActorStatic)        refl.WriteBoolProperty(m_puppetActor, m_propActorStatic, false);
    if (m_propActorMovable)       refl.WriteBoolProperty(m_puppetActor, m_propActorMovable, true);
    if (m_actorDrawScaleOff >= 0) refl.WriteAt<float>(m_puppetActor, m_actorDrawScaleOff, 1.0f);
    if (m_fnSetPhysics)           { uint8_t p[32]{}; ue3::CallNative(origPE, m_puppetActor, m_fnSetPhysics, p, ue3::NativeFn::SetPhysics); }
    ApplyActorHidden(refl, origPE, m_puppetActor, false);
    m_lastHidden         = false;

    m_curLoc            = spawnLoc;
    m_curYawURU         = yawURU;
    m_curPitchURU       = 0;
    m_hasInitializedPos = true;

    O2_LOG_INFO("RemotePuppet: zespawnowano %s (%p) @ (%.1f, %.1f, %.1f)",
                refl.GetObjectName(m_puppetActor).c_str(), m_puppetActor,
                spawnLoc.X, spawnLoc.Y, spawnLoc.Z);

    ConfigureVisibleMesh(refl, origPE, localHero);
    return true;
}

void RemotePuppet::Update(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                          ue3::UObject* playerCtrl, ue3::UObject* localHero,
                          const net::PacketPlayerState& targetState,
                          bool hasRemoteState, float deltaTime,
                          bool localInCinematic) {
    if (!hasRemoteState || !localHero || !origPE) return;
    if (!IsObjectAlive(refl, localHero, 0x200)) return;
    bool heroDel = false, heroPend = false;
    if ((m_propActorDeleteMe && refl.ReadBoolProperty(localHero, m_propActorDeleteMe, heroDel) && heroDel) ||
        (m_propActorPendingDelete && refl.ReadBoolProperty(localHero, m_propActorPendingDelete, heroPend) && heroPend)) {
        return;
    }

    if (m_puppetActor) {
        bool sameLevel   = IsPuppetAliveInSameLevel(refl, localHero);
        bool meshChanged = false;
        if (sameLevel && m_lastAppliedMesh && m_pawnMeshCompOff >= 0 && m_smcSkelMeshOff >= 0) {
            ue3::UObject* heroMeshComp = nullptr;
            ue3::UObject* curHeroMesh  = nullptr;
            if (refl.ReadAt(localHero, m_pawnMeshCompOff, heroMeshComp) && refl.IsReadablePtr(heroMeshComp, 0x100) &&
                refl.ReadAt(heroMeshComp, m_smcSkelMeshOff, curHeroMesh) && IsObjectAlive(refl, curHeroMesh, 0x70)) {
                meshChanged = (curHeroMesh != m_lastAppliedMesh);
            }
        }
        if (!sameLevel || localHero != m_lastHeroRef || meshChanged) {
            O2_LOG_INFO("RemotePuppet: zmiana %s (sameLevel=%d) -> bezpieczny reset/respawn partnera",
                        meshChanged ? "modelu Blake'a (Blake<->Blake12)" : "poziomu/OLHero",
                        sameLevel ? 1 : 0);
            DestroyPuppet(refl, origPE, sameLevel);
            PurgeOrphanActors(refl, origPE, localHero, true);
        }
    }
    if (m_ownedActors.size() > 3) {
        PurgeOrphanActors(refl, origPE, localHero, false);
    }

    // 100% GWARANCJA POWROTU MODELU PO SMIERCI PARTNERA!
    // Gdy partner przechodzi ze stanu MF_Dead=1 -> MF_Dead=0 (odrodzenie po smierci),
    // czyscimy stary ukryty aktor i natychmiast spawnujemy swiezego, widocznego Blake'a na jego nowej pozycji!
    bool isRemoteDead = (targetState.moveFlags & net::MF_Dead) != 0;
    bool justRespawned = (m_wasRemoteDead && !isRemoteDead);
    m_wasRemoteDead = isRemoteDead;
    if (justRespawned) {
        O2_LOG_INFO("RemotePuppet: partner odrodzil sie po smierci (MF_Dead 1->0) -> czysty respawn widocznego Blake'a!");
        bool sameLevel = m_puppetActor && IsPuppetAliveInSameLevel(refl, localHero);
        DestroyPuppet(refl, origPE, sameLevel);
        PurgeOrphanActors(refl, origPE, localHero, true);
        m_respawnCooldown = 0.0f;
        m_wasRemoteDead   = false;
    }

    if (m_respawnCooldown > 0.0f) {
        m_respawnCooldown -= deltaTime;
        return;
    }

    float meshOffZ = (targetState.meshOriginOffsetZ >= -150.0f && targetState.meshOriginOffsetZ <= 150.0f)
                         ? targetState.meshOriginOffsetZ
                         : 0.0f;

    ue3::FVector targetLoc{
        targetState.posX,
        targetState.posY,
        targetState.posZ + meshOffZ
    };

    if (!m_puppetActor) {
        if (isRemoteDead) return; // Nie spawnujemy nowego puppeta dopoki partner jeszcze lezy na ekranie smierci
        if (!SpawnPuppet(refl, origPE, playerCtrl, localHero, targetLoc, targetState.yawURU)) {
            m_respawnCooldown = 0.6f;
        }
        return;
    }

    ConfigureVisibleMesh(refl, origPE, localHero);

    PrepareAction(refl, origPE, targetState, deltaTime);
    // Martwy i schowany partner jest widoczny, dopoki znamy jego poze (egzekucja, wejscie do szafki, siedzenie
    // w srodku). Bez niej stalby w szafce albo pod lozkiem w pozie spoczynkowej, wiec lepiej go ukryc.
    bool shouldHide = m_actionSlot == AnimSlot::Count && (targetState.moveFlags & (net::MF_Hiding | net::MF_Dead)) != 0;
    // Podczas wspolnej cutscenki pierwszoosobowej ukrywamy puppeta stojacego w kamerze (<1.5m), zeby nie zaslanial sceny!
    if (!shouldHide && localInCinematic && localHero && m_actorLocOff >= 0) {
        ue3::FVector heroLoc{};
        if (refl.ReadAt(localHero, m_actorLocOff, heroLoc) && heroLoc.DistSq(targetLoc) < 150.0f * 150.0f) {
            shouldHide = true;
        }
    }
    if (shouldHide != m_lastHidden) {
        if (!shouldHide) {
            EnsurePuppetComponentsVisible(refl, origPE);
        } else {
            ApplyActorHidden(refl, origPE, m_puppetActor, true);
        }
        if (m_headActor) {
            if (m_headAttachedToBone && m_headStaticComp && IsObjectAlive(refl, m_headStaticComp, 0x100)) {
                m_headHiddenForExt = shouldHide || !m_useExternalHeadMesh;
                InvokeSimpleBool(refl, origPE, m_headStaticComp, m_fnCompSetHidden, m_headHiddenForExt);
                if (m_propCompHiddenGame) refl.WriteBoolProperty(m_headStaticComp, m_propCompHiddenGame, m_headHiddenForExt);
            } else {
                ApplyActorHidden(refl, origPE, m_headActor, true);
            }
        }
        if (m_camcorderActor) {
            bool hideCam = shouldHide || !m_camVisibleNow;
            ApplyActorHidden(refl, origPE, m_camcorderActor, hideCam);
            m_lastCamHidden = hideCam;
        }
        m_lastHidden = shouldHide;
    }

    // Okresowy self-heal widocznosci (co 0.5s): jesli Outlast 2 (np. po smierci/checkpoincie/cutscence)
    // ukrylo bHidden aktora lub odpielo SkeletalMeshComponent, natychmiast przywracamy pelna widocznosc!
    if (!shouldHide) {
        m_visAuditTimer += deltaTime;
        if (m_visAuditTimer >= 0.5f) {
            m_visAuditTimer = 0.0f;
            if (m_headAttachedToBone && m_propCompAttached && IsObjectAlive(refl, m_headStaticComp, 0x100)) {
                bool attached = true;
                if (refl.ReadBoolProperty(m_headStaticComp, m_propCompAttached, attached) && !attached &&
                    !m_headHiddenForExt) {
                    // Rebuild only on the next safe tick, never reattach during GC.
                    O2_LOG_WARN("RemotePuppet: detached head component, rebuilding puppet");
                    DestroyPuppet(refl, origPE, true);
                    return;
                }
            }
            if (!m_mergedBody && !m_headActor && m_useExternalHeadMesh) {
                SpawnHeadActor(refl, origPE, localHero, m_curLoc);
            }
            bool actorHid = false, compHid = false, compAtt = true;
            if (m_propActorHidden) refl.ReadBoolProperty(m_puppetActor, m_propActorHidden, actorHid);
            if (m_puppetSkelComp && IsObjectAlive(refl, m_puppetSkelComp, 0x100)) {
                if (m_propCompHiddenGame) refl.ReadBoolProperty(m_puppetSkelComp, m_propCompHiddenGame, compHid);
                if (m_propCompAttached)   refl.ReadBoolProperty(m_puppetSkelComp, m_propCompAttached, compAtt);
            }
            if (actorHid || compHid || !compAtt) {
                O2_LOG_INFO("RemotePuppet: [AUTO-HEAL] wykryto ukryty/odpiety model partnera (actorHid=%d compHid=%d att=%d) -> przywracam!",
                            actorHid ? 1 : 0, compHid ? 1 : 0, compAtt ? 1 : 0);
                EnsurePuppetComponentsVisible(refl, origPE);
            }
        }
    }

    const uint16_t oldYaw = m_curYawURU;
    const float oldRoll = m_leanRoll;
    if (m_inputSmoothed || !m_hasInitializedPos || m_curLoc.DistSq(targetLoc) > 250000.0f) {
        m_curLoc      = targetLoc;
        m_curYawURU   = targetState.yawURU;
        m_curPitchURU = targetState.pitchURU;
        m_hasInitializedPos = true;
    } else {
        float safeDt   = std::clamp(deltaTime, 0.001f, 0.1f);
        float posAlpha = 1.0f - std::exp(-22.0f * safeDt);
        float rotAlpha = 1.0f - std::exp(-28.0f * safeDt);
        m_curLoc       = ue3::FVector::Lerp(m_curLoc, targetLoc, posAlpha);
        m_curYawURU    = ue3::LerpAngleURU(m_curYawURU, targetState.yawURU, rotAlpha);
        m_curPitchURU  = ue3::LerpAngleURU(m_curPitchURU, targetState.pitchURU, rotAlpha);
    }

    // Aktualizacja transformacji aktora (pozycja + obrot Blake'a podazajacy za myszka gracza)
    bool setLocOk = false;
    if (m_fnSetLocation && m_setLocVecOff >= 0 && m_setLocParmsSize <= 128) {
        uint8_t parms[128]{};
        std::memcpy(parms + m_setLocVecOff, &m_curLoc, sizeof(ue3::FVector));
        ue3::CallNative(origPE, m_puppetActor, m_fnSetLocation, parms, ue3::NativeFn::SetLocation);
        if (m_setLocRetOff >= 0) {
            uint32_t ret = 0;
            std::memcpy(&ret, parms + m_setLocRetOff, 4);
            setLocOk = (ret != 0);
        }
    }
    if (!setLocOk && m_actorLocOff >= 0) {
        ue3::FVector checkLoc{};
        if (refl.ReadAt(m_puppetActor, m_actorLocOff, checkLoc) && checkLoc.DistSq(m_curLoc) < 1.0f) {
            setLocOk = true;
        }
    }

    // Dodatni Roll w UE3 przechyla czubek glowy w prawo. Poczatek aktora lezy przy stopach.
    ue3::FRotator targetRot{ 0, static_cast<int32_t>(m_curYawURU),
                             static_cast<int32_t>(m_leanRoll * (32768.0f / kPi)) };
    m_headPitch = puppet_anim::Approach(
        m_headPitch,
        puppet_anim::HeadPitch(m_curPitchURU, (targetState.camFlags & net::CF_Raised) != 0,
                               (targetState.moveFlags & net::MF_Crawling) != 0),
        16.0f, std::clamp(deltaTime, 0.001f, 0.1f));
    bool setRotOk = false;
    if (m_fnSetRotation && m_setRotRotOff >= 0 && m_setRotParmsSize <= 128) {
        uint8_t parms[128]{};
        std::memcpy(parms + m_setRotRotOff, &targetRot, sizeof(ue3::FRotator));
        ue3::CallNative(origPE, m_puppetActor, m_fnSetRotation, parms, ue3::NativeFn::SetRotation);
        if (m_setRotRetOff >= 0) {
            uint32_t ret = 0;
            std::memcpy(&ret, parms + m_setRotRetOff, 4);
            setRotOk = (ret != 0);
        }
    }
    if (!setRotOk && m_actorRotOff >= 0) {
        ue3::FRotator checkRot{};
        if (refl.ReadAt(m_puppetActor, m_actorRotOff, checkRot) &&
            (checkRot.Yaw & 0xFFFF) == (targetRot.Yaw & 0xFFFF)) {
            setRotOk = true;
        }
    }

    if (!setLocOk && m_actorLocOff >= 0) {
        refl.WriteAt(m_puppetActor, m_actorLocOff, m_curLoc);
    }
    if (!setRotOk && m_actorRotOff >= 0) {
        refl.WriteAt(m_puppetActor, m_actorRotOff, targetRot);
    }
    UpdateAnimation(refl, origPE, targetState, deltaTime);

    // A transform-only actor update can leave the child at the old bone
    // location. Check the actual socket after applying both movement and blend.
    const auto generation = m_headGeneration;
    auto validPair = [&] {
        return generation == m_headGeneration && HasHeadProxy() && m_smcLtwOff >= 0 &&
               IsObjectAlive(refl, m_headStaticComp, size_t(m_smcLtwOff) + 64) &&
               IsObjectAlive(refl, m_puppetSkelComp, 0x100);
    };
    auto socketErrorSq = [&]() -> float {
        ue3::FVector socket{}, child{};
        if (!validPair() || !GetBoneWorldLocation(refl, origPE, m_puppetSkelComp, m_headBoneFName, socket) ||
            !refl.ReadAt(m_headStaticComp, m_smcLtwOff + 12 * sizeof(float), child)) return 0.f;
        return socket.DistSq(child);
    };
    constexpr float toleranceSq = .05f * .05f; // 0.5 mm in UE3 units
    const float errorSq = socketErrorSq();
    const bool stale = errorSq > toleranceSq;
    const bool turning = HasHeadProxy() && (std::abs(int(static_cast<int16_t>(m_curYawURU - oldYaw))) >= 92 ||
                                            std::fabs(m_leanRoll - oldRoll) > 0.0005f);
    if ((!setLocOk || !setRotOk || stale || turning) && m_fnForceUpdateComps &&
        m_forceUpdateParmsSize >= 0 && m_forceUpdateParmsSize <= 64 &&
        IsObjectAlive(refl, m_puppetActor, 0x100)) {
        alignas(16) uint8_t fup[64]{};
        if (m_propForceUpdateTransOnly) {
            const int off = refl.GetPropertyOffset(m_propForceUpdateTransOnly);
            const uint32_t mask = refl.GetBoolPropertyBitMask(m_propForceUpdateTransOnly);
            if (mask && off >= 0 && off <= m_forceUpdateParmsSize - 4)
                std::memcpy(fup + off, &mask, sizeof(mask));
        }
        origPE(m_puppetActor, m_fnForceUpdateComps, fup, nullptr);
        if (!IsPuppetAliveInSameLevel(refl, localHero)) return;
    }
    // A second pose evaluation is reserved for a verified residual error.
    // Never smooth the head separately or feed game-thread positions to DX11.
    if (stale && socketErrorSq() > toleranceSq && m_fnForceSkelUpdate &&
        IsObjectAlive(refl, m_fnForceSkelUpdate, 0x80) &&
        refl.GetFunctionParmsSize(m_fnForceSkelUpdate) == 0) {
        alignas(16) uint8_t args[16]{};
        origPE(m_puppetSkelComp, m_fnForceSkelUpdate, args, nullptr);
        if (!IsPuppetAliveInSameLevel(refl, localHero) || !validPair()) return;
        if (++m_socketRefreshes <= 3 || m_socketRefreshes % 300 == 0)
            O2_LOG_INFO("RemotePuppet: Hero_Head refresh #%u, error %.3f -> %.3f cm",
                        m_socketRefreshes, std::sqrt(errorSq), std::sqrt(socketErrorSq()));
    }

    // Jednorazowa weryfikacja pozycji i osi kosci
    CalibrateExactZOffset(refl, origPE, localHero);

    // Glowa na Hero_Head + prawdziwa kamera 3D (PlayerCamera-01) na CamcorderHandSocket!
    UpdateHeadAndCamcorderTransform(refl, origPE, targetState);

    if (!m_loggedFirstMove && m_actorLocOff >= 0) {
        m_loggedFirstMove = true;
        m_lastLoggedYaw   = m_curYawURU;
        ue3::FVector  actual{};
        ue3::FRotator actualRot{};
        refl.ReadAt(m_puppetActor, m_actorLocOff, actual);
        if (m_actorRotOff >= 0) refl.ReadAt(m_puppetActor, m_actorRotOff, actualRot);
        O2_LOG_INFO("RemotePuppet: first move actual=(%.1f,%.1f,%.1f) rotYaw=%d(target=%u,setLoc=%d,setRot=%d) meshOffZ=%.1f animSlot=%u",
                    actual.X, actual.Y, actual.Z, actualRot.Yaw, static_cast<unsigned>(m_curYawURU),
                    setLocOk ? 1 : 0, setRotOk ? 1 : 0, meshOffZ, static_cast<unsigned>(m_currentAnimSlot));
    } else if (m_loggedFirstMove && m_rotChangeLogs < 3) {
        int16_t yawDiff = static_cast<int16_t>(m_curYawURU - m_lastLoggedYaw);
        if (yawDiff > 2500 || yawDiff < -2500) {
            m_lastLoggedYaw = m_curYawURU;
            ++m_rotChangeLogs;
            ue3::FRotator actualRot{};
            float pm[16]{};
            if (m_actorRotOff >= 0) refl.ReadAt(m_puppetActor, m_actorRotOff, actualRot);
            if (m_smcLtwOff >= 0 && m_puppetSkelComp) refl.ReadAt(m_puppetSkelComp, m_smcLtwOff, pm);
            O2_LOG_INFO("RemotePuppet: LIVE OBROT #%d -> targetYaw=%u actualYaw=%d setRot=%d puppetFwd=(%.2f,%.2f,%.2f)",
                        m_rotChangeLogs, static_cast<unsigned>(m_curYawURU), actualRot.Yaw,
                        setRotOk ? 1 : 0, pm[0], pm[1], pm[2]);
        }
    }
}

} // namespace o2coop
