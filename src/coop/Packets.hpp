#pragma once
#include <cstdint>

namespace o2coop::net {

inline constexpr uint16_t kWireMagic       = 0x324F; // "O2"
inline constexpr uint8_t  kProtocolVersion = 14;

enum class Channel : uint8_t {
    UnreliableSeq = 0, // Pozycja, predkosc, rotacja, stan kamery gracza (45 Hz)
    ReliableOrd   = 1, // Drzwi+zamki, okna, szafki, wozki, dzwignie, GameState, checkpoint, czat, napisy
    AISnapshot    = 2, // Snapshoty wrogow AI z predkoscia i lokomocja (20 Hz)
    Voice         = 3  // 3D Proximity Voice Chat (IMA-ADPCM 16 kHz, 50 Hz)
};

enum WireFlags : uint8_t {
    WF_None          = 0,
    WF_Ack           = 1 << 0, // ackSeq = potwierdzany numer, seq = znacznik sesji odbiorcy
    WF_Ping          = 1 << 1, // payload: uint32 czas nadawcy
    WF_Pong          = 1 << 2, // payload: odeslany czas z WF_Ping (pomiar RTT)
    WF_Bye           = 1 << 3, // partner wychodzi z sesji (bez czekania na timeout)
    WF_Reset         = 1 << 4, // "nie znam tej sesji" (nadawca byl uruchomiony ponownie)
    WF_Reject        = 1 << 5, // seq = RejectReason
    WF_Discover      = 1 << 6, // broadcast LAN: "kto hostuje?"
    WF_DiscoverReply = 1 << 7
};

enum class RejectReason : uint16_t {
    Full    = 1, // Host ma juz partnera
    Version = 2  // inna wersja protokolu
};

enum class PacketType : uint8_t {
    None              = 0,
    Handshake         = 1,
    PlayerState       = 2,
    DoorEvent         = 3,
    MapCheckpointSync = 4,
    TeleportSync      = 5,
    ChatMessage       = 6,
    AISnapshot        = 7,
    WindowEvent       = 8,
    HidePropEvent     = 9,
    PushableEvent     = 10,
    WorldObjectEvent  = 11,
    AIEvent           = 12,
    CutsceneSync      = 13,
    SubtitleSync      = 14,
    VoiceData         = 15,
    MusicSync         = 16,
    KismetSync        = 17,
    ArrowSync         = 18,
    WorldResync       = 19,
    PingMarker        = 20,
    ItemGift          = 21
};

enum MoveFlags : uint16_t {
    MF_None      = 0,
    MF_Crouching = 1 << 0,
    MF_Sprinting = 1 << 1,
    MF_Crawling  = 1 << 2,
    MF_InAir     = 1 << 3,
    MF_Swimming  = 1 << 4,
    MF_Climbing  = 1 << 5,
    MF_Hiding    = 1 << 6,
    MF_Injured   = 1 << 7,
    MF_Dead      = 1 << 8,
    MF_Jumping   = 1 << 9,
    // Short-lived contact, repeated in several sequenced snapshots (v10 stays 45 bytes).
    MF_WoodStep   = 1 << 10,
    MF_HollowWood = 1 << 11,
    MF_RunningStep = 1 << 12,
    MF_StepIdMask = 7 << 13
};

enum CamcorderFlags : uint8_t {
    CF_None        = 0,
    CF_Raised      = 1 << 0,
    CF_NightVision = 1 << 1,
    CF_MicActive   = 1 << 2,
    CF_Recording   = 1 << 3,
    // MoveFlags is full, so the walking style travels here. Older builds ignore these bits.
    CF_Limping     = 1 << 4,
    CF_Hobbling    = 1 << 5
};

enum DoorSyncFlags : uint16_t {
    DF_Locked            = 1 << 0,
    DF_Blocked           = 1 << 1,
    DF_BrokenForward     = 1 << 2,
    DF_AnimatingLock     = 1 << 3,
    DF_Interacting       = 1 << 4,
    DF_HasDoorMesh       = 1 << 5,
    DF_HasLockA          = 1 << 6,
    DF_HasLockB          = 1 << 7,
    DF_HasLockC          = 1 << 8,
    DF_KnownLocked       = 1 << 9,
    DF_WasOpenedByPlayer = 1 << 10
};

enum WindowSyncFlags : uint8_t {
    WDF_OpenedByPlayer    = 1 << 0,
    WDF_OpenedFromInside  = 1 << 1,
    WDF_Disabled          = 1 << 2,
    WDF_Broken            = 1 << 3,
    WDF_Interacting       = 1 << 4,
    WDF_HasMeshTransform  = 1 << 5
};

enum HidePropFlags : uint8_t { // pozostale bity zaleza od rodzaju kryjowki (PollHideProps)
    HPF_Interacting       = 1 << 2 // tylko beczka: ktos w niej siedzi albo wlasnie wchodzi
};

enum class WorldObjectKind : uint8_t {
    Bashable    = 0, // OLBashableObject (deski / barykady do wywazenia)
    Blocking    = 1, // OLBlockingObject
    CSA         = 2, // OLCSA (dzwignie, zawory, generatory, korby, bramy + AnimatedProp)
    StoryPickup = 3, // OLGameplayItemPickup (klucze / bezpieczniki / przedmioty fabularne)
    GameState   = 4  // OLGameStateList (flagi postepu fabularnego)
};

#pragma pack(push, 1)

struct WireHeader {
    uint16_t   magic   = kWireMagic;
    uint8_t    version = kProtocolVersion;
    Channel    channel = Channel::UnreliableSeq;
    uint8_t    flags   = WF_None;
    uint16_t   seq     = 0;
    uint16_t   ackSeq  = 0;
    PacketType type    = PacketType::None;
    uint32_t   session = 0; // Losowy identyfikator sesji nadawcy (nowy po kazdym restarcie lub zerwaniu)
};

struct PacketHandshake {
    uint8_t  protocolVersion = kProtocolVersion;
    uint8_t  isHost          = 0;
    uint64_t steamId         = 0; // SteamID64 nadawcy (do pobierania prawdziwego awatara Steam i nazwy!)
    char     playerName[32]{};
    char     checkpointName[64]{};
};

struct PacketPlayerState {
    uint32_t timestampMs       = 0;
    float    posX              = 0.0f;
    float    posY              = 0.0f;
    float    posZ              = 0.0f;
    float    velX              = 0.0f;
    float    velY              = 0.0f;
    float    velZ              = 0.0f;
    uint16_t yawURU            = 0;
    uint16_t pitchURU          = 0;
    int8_t   leanAmount        = 0;    // -127 w lewo, 127 w prawo (puppet_anim::LeanInput)
    uint16_t moveFlags         = MF_None;
    uint8_t  camFlags          = CF_None;
    uint8_t  camZoom           = 0;
    uint8_t  batteryPercent    = 100;
    int16_t  health            = 100;
    uint8_t  locomotionMode    = 0;    // OLPawn::LocomotionMode
    float    meshOriginOffsetZ = 0.0f; // OLHero->Mesh->LocalToWorld.WPlane.Z - Actor.Location.Z
    // Akcja odtwarzana teraz na ciele gracza (bandaz, baterie, drzwi, przeskok, egzekucja). Jest w kazdym
    // stanie, wiec zgubiony pakiet nic nie psuje, a akcja idzie w parze z ruchem.
    uint32_t actionHash        = 0;    // puppet_anim::ActionHash, 0 = brak
    uint16_t actionTimeMs      = 0;
    uint8_t  actionRate        = 50;   // 50 = normalna predkosc
    uint8_t  actionFlags       = 0;    // ActionFlags
};

enum ActionFlags : uint8_t {
    AF_Loop    = 1 << 0,
    AF_Arms    = 1 << 1, // tylko rece: w biegu wazniejsze sa nogi
    AF_Camera  = 1 << 3  // w dloni jest kamera
};

enum class StateMode : uint8_t {
    Live   = 0, // cos sie wlasnie zmienilo
    Resync = 1, // element zrzutu swiata po dolaczeniu lub wczytaniu
    Audit  = 2  // okresowa kontrola Hosta: popraw tylko, jesli jest inaczej
};

// Wersja stanu obiektu. Rozstrzyga, czyja zmiana jest nowsza (ObjectLedger).
struct StateStamp {
    uint16_t  rev  = 0;
    StateMode mode = StateMode::Live;
};

// Pelna synchronizacja OLDoor (logika + DoorMainMesh + wszystkie 3 czesci zamka LockPartA/B/C!)
struct PacketDoorEvent {
    uint64_t actorHash         = 0;
    StateStamp stamp{};
    uint8_t  doorState         = 0;
    uint8_t  doorBreakState    = 0;
    uint16_t flags             = 0; // DoorSyncFlags
    float    openRatio         = 0.0f;
    float    targetOpenRatio   = 0.0f;
    float    lockedRatio       = 0.0f;
    float    targetLockedRatio = 0.0f;
    int32_t  doorMeshPitch     = 0;
    int32_t  doorMeshYaw       = 0;
    int32_t  doorMeshRoll      = 0;
    int32_t  lockAPitch        = 0;
    int32_t  lockAYaw          = 0;
    int32_t  lockARoll         = 0;
    float    lockATransX       = 0.0f;
    float    lockATransY       = 0.0f;
    float    lockATransZ       = 0.0f;
    int32_t  lockBPitch        = 0;
    int32_t  lockBYaw          = 0;
    int32_t  lockBRoll         = 0;
    float    lockBTransX       = 0.0f;
    float    lockBTransY       = 0.0f;
    float    lockBTransZ       = 0.0f;
    int32_t  lockCPitch        = 0;
    int32_t  lockCYaw          = 0;
    int32_t  lockCRoll         = 0;
    float    lockCTransX       = 0.0f;
    float    lockCTransY       = 0.0f;
    float    lockCTransZ       = 0.0f;
};

// Synchronizacja OLWindow i OLBasementWindow (logika + bezposrednia transformacja MovingWindowMesh/WindowMesh!)
struct PacketWindowEvent {
    uint64_t actorHash       = 0;
    StateStamp stamp{};
    uint8_t  isBasement      = 0;
    uint8_t  windowState     = 0;
    uint8_t  flags           = 0; // WindowSyncFlags
    float    openRatio       = 0.0f;
    float    targetOpenRatio = 0.0f;
    float    meshTransX      = 0.0f;
    float    meshTransY      = 0.0f;
    float    meshTransZ      = 0.0f;
    int32_t  meshRotPitch    = 0;
    int32_t  meshRotYaw      = 0;
    int32_t  meshRotRoll     = 0;
};

// Synchronizacja OLWardrobe (lewe/prawe drzwiczki) i OLHidingBarrel (wieka beczek)
struct PacketHidePropEvent {
    uint64_t actorHash = 0;
    StateStamp stamp{};
    uint8_t  propType  = 0; // 0=OLWardrobe, 1=OLHidingBarrel
    uint8_t  flags     = 0;
    float    valA      = 0.0f; // Wardrobe: InsideLeftDoorDesiredAngle
    float    valB      = 0.0f; // Wardrobe: InsideRightDoorDesiredAngle
    int32_t  rotA      = 0;    // Wardrobe: LeftDoorMesh.Yaw   | Barrel: CoverMesh.Pitch
    int32_t  rotB      = 0;    // Wardrobe: RightDoorMesh.Yaw  | Barrel: CoverMesh.Yaw
    int32_t  rotC      = 0;    // Barrel: CoverMesh.Roll
    float    transX    = 0.0f; // Barrel: CoverMesh.Translation
    float    transY    = 0.0f;
    float    transZ    = 0.0f;
};

// Synchronizacja OLPushableObject (wozki kopalniane, skrzynie, wrota stodoly, przeszkody)
struct PacketPushableEvent {
    uint64_t actorHash = 0;
    StateStamp stamp{};
    float    posX      = 0.0f;
    float    posY      = 0.0f;
    float    posZ      = 0.0f;
    uint16_t yawURU    = 0;
    float    dispX     = 0.0f;
    float    dispY     = 0.0f;
    float    dispZ     = 0.0f;
    uint8_t  flags     = 0; // bit0=bEnabled, bit1=bPhysicsActive
};

// Uniwersalny pakiet dla OLBashableObject, OLBlockingObject, OLCSA (+AnimatedProp), OLGameplayItemPickup i OLGameStateList
struct PacketWorldObjectEvent {
    uint64_t        actorHash        = 0;
    StateStamp      stamp{};
    WorldObjectKind kind             = WorldObjectKind::Bashable;
    int32_t         intState         = 0;
    uint8_t         extraFlags       = 0;
    uint8_t         hasPropTransform = 0;
    float           propPosX         = 0.0f;
    float           propPosY         = 0.0f;
    float           propPosZ         = 0.0f;
    int32_t         propPitch        = 0;
    int32_t         propYaw          = 0;
    int32_t         propRoll         = 0;
    char            stateName[48]{}; // Dla OLGameState: nazwa flagi FName
};

struct PacketMapCheckpointSync {
    char    checkpointName[64]{};
    float   posX        = 0.0f;
    float   posY        = 0.0f;
    float   posZ        = 0.0f;
    uint8_t forceReload = 0; // net::CheckpointMode
};

enum CheckpointMode : uint8_t {
    CM_Progress   = 0, // Host doszedl do nowego checkpointu
    CM_ForceSync  = 1, // F7
    CM_LeaveMenu  = 2, // wyciagnij partnera z Menu Glownego, w grze bez skutku
    CM_SaveLoaded = 3  // nadawca sam wczytal zapis: druga strona wczytuje ten sam etap, takze gdy juz na nim jest
};

struct PacketTeleportSync {
    float    posX   = 0.0f;
    float    posY   = 0.0f;
    float    posZ   = 0.0f;
    uint16_t yawURU = 0;
    uint8_t  reason = 0;
};

struct PacketChatMessage {
    char sender[24]{};
    char text[128]{};
};

enum AIActorFlags : uint8_t {
    AIF_None          = 0,
    AIF_Active        = 1 << 0,
    AIF_Hidden        = 1 << 1,
    AIF_Dead          = 1 << 2,
    AIF_WeaponVisible = 1 << 3,
    AIF_FlashlightOn  = 1 << 4,
    AIF_Attacking     = 1 << 5,
    AIF_AnticipateAtk = 1 << 6,
    AIF_HasSpawner    = 1 << 7
};

enum class AIEventKind : uint8_t {
    PlayFullBodyAnim    = 0, // Host -> Client: wrog rozpoczal pelna animacje (atak, wywazanie drzwi, szukanie, itp.)
    StopFullBodyAnim    = 1, // Host -> Client: wrog zakonczyl pelna animacje
    ClientSpawnerNotice = 2, // Client -> Host: Klient wszedl w trigger spawnera OLSeqAct_AISpawn przed Hostem
    EnemyDamageClient   = 3  // Host -> Client: wspolny wrog trafil Klienta w walce wrecz
};

// Kompletny stan wspolnego wroga AI (72 B/wroga; max 16 wrogow = 1157 B, brak fragmentacji MTU)
struct AIActorState {
    uint32_t hostId         = 0; // Stabilne ID po stronie Hosta
    uint64_t spawnerHash    = 0; // Hash OLBot::SpawnerAct (identyczny u Hosta i Klienta mimo roznych sufiksow _0/_1!)
    uint64_t actorHash      = 0; // Hash FullName aktora (dla wrogow pre-placed)
    uint32_t classHash      = 0; // FNV-32 nazwy klasy (OLEnemyMarta, OLEnemyGeneric, OLEnemyInnerDemon, ...)
    uint32_t meshHash       = 0; // FNV-32 nazwy SkeletalMesh (rozroznia warianty villagerow)
    float    posX           = 0.0f;
    float    posY           = 0.0f;
    float    posZ           = 0.0f;
    float    velX           = 0.0f;
    float    velY           = 0.0f;
    float    velZ           = 0.0f;
    uint16_t yawURU         = 0;
    float    targetYaw      = 0.0f; // Natywny OLEnemyPawn::TargetYaw
    float    animSlider     = 0.0f; // Natywny OLAnimLocomotion::SliderPosition
    uint8_t  locomotionMode = 0; // low 4b = OLPawn::LocomotionMode, high 4b = OLEnemyPawn::LocoMode
    uint8_t  animStyle      = 0; // OLEnemyPawn::AnimStyle (Unaware/Alert/Chase)
    uint8_t  physics        = 0; // Actor::Physics (8 = PHYS_Interpolating Matinee)
    uint8_t  botActivity    = 0; // bity 0..5 = OLBot::CurrentActivity, bity 6..7 = Smart AI targetPlayer (0=None,1=Host,2=Client)
    uint8_t  flags          = 0; // AIActorFlags
    uint8_t  specialMove    = 0; // OLPawn::SpecialMove
    uint8_t  animState      = 0; // OLAnimLocomotion::AnimState
    int8_t   animChildIdx   = 0; // OLAnimLocomotion::ActiveChildIdx
    uint16_t animSeqTag     = 0; // 16-bit tag aktywnej animacji FullBodyAnimSlot (0 = brak)
};

struct PacketAISnapshot {
    uint8_t      count       = 0;
    uint32_t     timestampMs = 0; // zegar Hosta, Klient odtwarza ruch wedlug niego (EnemyMotion)
    AIActorState entries[16]{};
};

// Zdarzenia dyskretne AI (Channel 1 Reliable: pelne animacje ataku/interakcji, trigger spawnera, obrazenia)
struct PacketAIEvent {
    AIEventKind kind         = AIEventKind::PlayFullBodyAnim;
    uint32_t    hostId       = 0;
    uint64_t    spawnerHash  = 0;
    uint8_t     flags        = 0; // PlayFullBodyAnim: bit0=bLooping
    float       paramA       = 0.0f; // PlayAnim: rate | Damage: amount
    float       paramB       = 0.0f; // PlayAnim: startTime
    float       posX         = 0.0f;
    float       posY         = 0.0f;
    float       posZ         = 0.0f;
    uint32_t    timestampMs  = 0; // zegar Hosta, wspolny z PacketAISnapshot
    int32_t     animNumber   = 0; // FName.Number, bez niego nazwy "..._2" wskazywalyby zla animacje
    char        animName[48]{};
};

// Synchronizacja cutscenek / Matinee (automatyczne dociaganie drugiego gracza do wspolnej sceny!)
struct PacketCutsceneSync {
    uint64_t cineActionHash  = 0;    // Fnv1a64(FullName(SeqAct_ToggleCinematicMode))
    uint64_t rootEventHash   = 0;    // Fnv1a64(FullName(SequenceEvent)) z lancucha ActivatorSeqOp
    uint64_t matineeHash     = 0;    // Fnv1a64(FullName(SeqAct_Interp)) aktywnego Matinee
    float    posX            = 0.0f; // Pozycja gracza w momencie wejscia w trigger cutscenki
    float    posY            = 0.0f;
    float    posZ            = 0.0f;
    float    matineePos      = 0.0f;
    uint8_t  flags           = 0;    // bit0=entered, bit1=hasDirectorCamera
    int8_t   rootOutputIdx   = 0;    // Ostatnie aktywowane wyjscie rootEvent (do ForceActivateOutput)
    uint8_t  triggerKind     = 0;    // 0=SetCinematicMode, 1=DirectorMatinee, 2=CinematicLoco/SpecialMove
    char     checkpointName[64]{};   // Checkpoint nadawcy (guard na ten sam PersistentLevel)
};

enum class SubtitleSyncKind : uint8_t {
    Subtitle  = 0, // OLHUD::ShowSubtitle / HideSubtitle (dialogi, kwestie VO, cutscenki)
    Objective = 1  // OLHUD::ShowObjective (nowy cel fabularny na dalszym etapie)
};

// Dwukierunkowa synchronizacja napisow dialogowych i celow fabularnych (UTF-8, z pelna obsluga polskich znakow)
struct PacketSubtitleSync {
    uint8_t  kind          = 0;    // SubtitleSyncKind
    uint8_t  action        = 0;    // 0=Hide, 1=Show, 2=napis nadal widoczny (przedluza TTL, bez tekstu)
    uint32_t textHash      = 0;    // Fnv1a32(textUtf8) do deduplikacji i tlumienia echa
    float    duration      = 7.0f; // Bezpieczny TTL (sekundy) dla odbiorcy
    char     textUtf8[384]{};      // Tekst napisu w UTF-8 (lacznie z ew. tagami kolorow Outlast 2)
};

// Ramka 3D Proximity Voice Chat: 16 kHz mono, IMA-ADPCM 4:1 (20 ms = 320 probek -> 160 B + stan predyktora)
struct PacketVoiceData {
    uint16_t seq          = 0;
    int16_t  predictor    = 0;
    uint8_t  stepIndex    = 0;
    uint8_t  flags        = 0;    // bit0=proximity3D (domyslnie 1), bit1=globalRadio
    uint16_t sampleCount  = 0;    // Liczba probek PCM zakodowanych w adpcm[] (max 320)
    uint16_t encodedBytes = 0;    // Liczba bajtow w adpcm[] (max 160)
    uint8_t  adpcm[160]{};
};

// Synchronizacja muzyki (chase AI music na OLPlayerController + skryptowe muzyczne AkEventy)
struct PacketMusicSync {
    uint8_t  kind            = 0; // 0 = AI/Chase music state + distance, 1 = Scripted Music AkEvent
    uint8_t  musicState      = 0; // 0=None, 1=Patrol, 2=Investigate, 3=Chase
    uint8_t  flags           = 0; // bit0=isOverride, bit1=asMinimum
    float    aiDistance      = 9999.0f;
    char     akEventFullName[96]{};
};

enum class KismetSyncKind : uint8_t {
    SeqEventOutput = 0, // SequenceEvent (OLSeqEvent_Door/Window/Bashable/CSA/Pickup/Pushable/Touch/Remote) -> ForceActivateOutput
    SeqOpInput     = 1, // SequenceOp (OLSeqAct_Arrow, OLSeqAct_ArrowGenerator, OLSeqAct_OverrideAIMusic) -> ForceActivateInput
    MatineeStart   = 2  // Niekutscenkowe SeqAct_Interp (zawalenia, bramy, skryptowane sceny) -> ForceActivateInput(0)
};

// Dwukierunkowa synchronizacja zdarzen Kismet poziomu (drzwi uruchamiajace strzaly, pulapki, zawalenia, efekty)
struct PacketKismetSync {
    uint64_t       objHash = 0;
    KismetSyncKind kind    = KismetSyncKind::SeqEventOutput;
    int8_t         linkIdx = 0;
    float          paramA  = 0.0f;
};

enum class ArrowSyncAction : uint8_t {
    Spawn  = 0, // OLEnemyNickAndLaird wyciagnal i zapalil strzale
    Launch = 1  // OLEnemyNickAndLaird wystrzelil strzale (pelna trajektoria 3D!)
};

enum class ResyncPhase : uint8_t {
    Request = 0, // "przeslij mi stan swiata" (po dolaczeniu lub wczytaniu etapu)
    Begin   = 1, // poczatek zrzutu; kolejne zdarzenia az do End to pelne stany
    End     = 2,
    Refused = 3, // nadawca jest na innym checkpoincie lub sam sie jeszcze laduje
    Audit   = 4  // Host zaczyna kolejna porcje kontroli (StateMode::Audit) dla podanego checkpointu
};

// Zrzut stanu swiata dla gracza, ktory dolaczyl pozniej lub stracil zdarzenia podczas ladowania.
struct PacketWorldResync {
    ResyncPhase phase     = ResyncPhase::Request;
    uint16_t    requestId = 0;
    uint16_t    count     = 0; // End: liczba wyslanych stanow
    char        checkpointName[64]{};
};

// Znacznik "patrz tutaj" widoczny u obu graczy
struct PacketPingMarker {
    float   posX = 0.0f;
    float   posY = 0.0f;
    float   posZ = 0.0f;
};

enum class ItemGiftAction : uint8_t {
    Give   = 0,
    Accept = 1,
    Refuse = 2  // pelny ekwipunek odbiorcy: przedmiot wraca do nadawcy
};

struct PacketItemGift {
    ItemGiftAction action = ItemGiftAction::Give;
    uint8_t        item   = 0; // 0 = bateria, 1 = bandaz
    uint16_t       giftId = 0;
};

// Odpowiedz Hosta na zapytanie broadcast w sieci LAN / VPN
struct PacketLanInfo {
    uint32_t instanceId = 0; // ten sam Host widziany przez kilka kart sieciowych
    uint16_t port       = 0;
    uint8_t  busy       = 0;
    char     playerName[32]{};
    char     checkpointName[64]{};
};

// Synchronizacja zywych strzal wystrzeliwanych przez OLEnemyNickAndLaird (Host -> Klient)
struct PacketArrowSync {
    ArrowSyncAction action           = ArrowSyncAction::Launch;
    uint32_t        hostEnemyId      = 0;
    uint8_t         flags            = 0; // bit0=bOnFire, bit1=hasPreciseTravel
    float           posX             = 0.0f;
    float           posY             = 0.0f;
    float           posZ             = 0.0f;
    float           velX             = 0.0f;
    float           velY             = 0.0f;
    float           velZ             = 0.0f;
    int32_t         rotPitch         = 0;
    int32_t         rotYaw           = 0;
    int32_t         rotRoll          = 0;
    float           startX           = 0.0f;
    float           startY           = 0.0f;
    float           startZ           = 0.0f;
    float           targetX          = 0.0f;
    float           targetY          = 0.0f;
    float           targetZ          = 0.0f;
    float           totalAirDuration = 0.0f;
    float           initialVelZ      = 0.0f;
    float           arrowSpeed       = 1800.0f;
};

#pragma pack(pop)

inline constexpr uint8_t PackBotActivityAndTarget(uint8_t activity, uint8_t targetPlayer) {
    return static_cast<uint8_t>((activity & 0x3FU) | ((targetPlayer & 0x03U) << 6));
}

inline constexpr uint8_t UnpackBotActivity(uint8_t packed) {
    return static_cast<uint8_t>(packed & 0x3FU);
}

inline constexpr uint8_t UnpackBotTargetPlayer(uint8_t packed) {
    return static_cast<uint8_t>((packed >> 6) & 0x03U);
}

static_assert(sizeof(WireHeader) == 14, "WireHeader musi miec dokladnie 14 bajtow");
static_assert(sizeof(PacketPlayerState) == 53, "PacketPlayerState musi miec dokladnie 53 bajty");
static_assert(sizeof(AIActorState) == 72, "AIActorState musi miec dokladnie 72 bajty");
static_assert(sizeof(PacketAISnapshot) <= 1200, "PacketAISnapshot musi zmiescic sie ponizej MTU");

} // namespace o2coop::net
