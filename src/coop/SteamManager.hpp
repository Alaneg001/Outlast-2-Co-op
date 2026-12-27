#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace o2coop {

struct SteamFriendInfo {
    uint64_t    steamId     = 0;
    std::string name;
    int         personaState = 0; // 0=Offline, 1=Online, 2=Busy, 3=Away, ...
    bool        inOutlast2   = false;
    uint64_t    lobbyId      = 0; // != 0 jesli znajomy ma aktywne Lobby Outlast 2!
};

struct SteamCallbacks {
    std::function<void(uint64_t lobbyId, bool ok)>              onLobbyCreated;
    std::function<void(uint64_t lobbyId, uint64_t hostSteamId, bool ok)> onLobbyEntered;
    std::function<void(uint64_t memberSteamId, const std::string& name)> onMemberJoined;
    std::function<void(uint64_t memberSteamId, const std::string& name)> onMemberLeft;
    std::function<void(uint64_t steamId)>                       onAvatarLoaded;
};

// Bez-naglowkowa integracja Steamworks SDK v1.39 (flat C ABI z steam_api64.dll w Outlast 2):
// - Steam Lobby (CreateLobby, JoinLobby, LeaveLobby, RichPresence +connect_lobby)
// - Zaproszenia (ActivateGameOverlayInviteDialog + bezposrednie InviteUserToLobby + GameLobbyJoinRequested_t)
// - Steam P2P Relay Networking (ISteamNetworking: brak przekierowywania portow / brak Radmina!)
// - Prawdziwe awatary Steam (GetMediumFriendAvatar -> GetImageRGBA 64x64) i nicki Steam!
class SteamManager {
public:
    SteamManager() = default;
    ~SteamManager();

    SteamManager(const SteamManager&) = delete;
    SteamManager& operator=(const SteamManager&) = delete;

    bool Initialize(const SteamCallbacks& callbacks);
    void Shutdown();
    void Tick();

    bool        IsReady() const          { return m_ready; }
    bool        IsInLobby() const        { return m_lobbyId != 0; }
    bool        IsLobbyHost() const      { return m_lobbyId != 0 && m_isLobbyHost; }
    bool        IsOverlayEnabled() const;
    uint64_t    LocalSteamId() const     { return m_localSteamId; }
    uint64_t    LobbyId() const          { return m_lobbyId; }
    uint64_t    PeerSteamId() const      { return m_peerSteamId; }
    std::string LocalPersonaName() const { return m_localPersonaName; }
    std::string GetFriendName(uint64_t steamId) const;

    // Lobby i zaproszenia
    bool CreateLobby(int maxMembers = 2);
    bool JoinLobby(uint64_t lobbyId);
    void LeaveLobby();
    bool OpenInviteOverlay();
    bool InviteFriend(uint64_t friendSteamId);
    std::vector<SteamFriendInfo> GetOnlineFriends() const;

    // Awatar Steam (RGBA 64x64 lub 184x184 / 32x32)
    bool TryGetAvatarRGBA(uint64_t steamId, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) const;
    void RequestUserAvatar(uint64_t steamId) const;

    // Steam P2P Networking
    void AcceptP2P(uint64_t remoteSteamId);
    void CloseP2P(uint64_t remoteSteamId);
    bool SendP2P(uint64_t remoteSteamId, const uint8_t* data, size_t len, bool reliable, int channel = 0);
    bool ReadP2P(uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender, int channel = 0);

private:
    // Reczna tablica vtable zgodna 1:1 z MSVC x64 CCallbackBase w steam_api64.dll!
    // Zweryfikowane w disasembly steam_api64.dll:
    //   vtable[0] = Run(void* pvParam, bool bIOFailure, uint64_t hSteamAPICall)
    //   vtable[1] = Run(void* pvParam)
    //   vtable[2] = GetCallbackSizeBytes()
    struct CallbackVTable {
        void (__fastcall* RunCallResult)(void* self, void* pvParam, bool bIOFailure, uint64_t hCall);
        void (__fastcall* RunCallback)(void* self, void* pvParam);
        int  (__fastcall* GetSize)(void* self);
    };

    struct CallbackSlot {
        const CallbackVTable* vptr     = nullptr;
        uint8_t               flags    = 0;
        uint8_t               pad[3]{};
        int32_t               callback = 0;
        SteamManager*         owner    = nullptr;
        int32_t               sizeBytes = 0;
        bool                  registered = false;
    };

    static void __fastcall ThunkRunCallResult(void* self, void* pvParam, bool bIOFailure, uint64_t hCall);
    static void __fastcall ThunkRunCallback(void* self, void* pvParam);
    static int  __fastcall ThunkGetSize(void* self);

    void RegisterCallbackSlot(CallbackSlot& slot, int32_t cbId, int32_t sizeBytes);
    void UnregisterCallbackSlot(CallbackSlot& slot);
    void DispatchCallback(int32_t cbId, void* pvParam);
    void PollAsyncCalls();
    void UpdateRichPresenceForLobby();

    bool           m_ready         = false;
    void*          m_steamDll      = nullptr;
    void*          m_iClient       = nullptr;
    void*          m_iUser         = nullptr;
    void*          m_iFriends      = nullptr;
    void*          m_iMatchmaking  = nullptr;
    void*          m_iNetworking   = nullptr;
    void*          m_iUtils        = nullptr;

    uint64_t       m_localSteamId  = 0;
    std::string    m_localPersonaName;
    uint64_t       m_lobbyId       = 0;
    uint64_t       m_peerSteamId   = 0;
    bool           m_isLobbyHost   = false;
    uint64_t       m_pendingCliLobby = 0;

    uint64_t       m_createLobbyCall = 0;
    uint64_t       m_joinLobbyCall   = 0;

    SteamCallbacks m_cb{};

    CallbackSlot   m_cbJoinRequested{};
    CallbackSlot   m_cbAvatarLoaded{};
    CallbackSlot   m_cbLobbyChatUpdate{};
    CallbackSlot   m_cbP2PRequest{};

    // Wskazniki funkcji flat C API ze steam_api64.dll
    using FnSteamClient          = void*(__cdecl*)();
    using FnGetHSteamPipe        = int32_t(__cdecl*)();
    using FnGetHSteamUser        = int32_t(__cdecl*)();
    using FnRunCallbacks         = void(__cdecl*)();
    using FnRegisterCallback     = void(__cdecl*)(void*, int32_t);
    using FnUnregisterCallback   = void(__cdecl*)(void*);
    using FnGetInterface3        = void*(__cdecl*)(void*, int32_t, int32_t, const char*);
    using FnGetInterface2        = void*(__cdecl*)(void*, int32_t, const char*);
    using FnUserGetSteamID       = uint64_t(__cdecl*)(void*);
    using FnFriendsGetName       = const char*(__cdecl*)(void*);
    using FnFriendsGetFriendName = const char*(__cdecl*)(void*, uint64_t);
    using FnFriendsGetAvatar     = int32_t(__cdecl*)(void*, uint64_t);
    using FnFriendsOverlayInvite = void(__cdecl*)(void*, uint64_t);
    using FnFriendsSetRP         = bool(__cdecl*)(void*, const char*, const char*);
    using FnFriendsClearRP       = void(__cdecl*)(void*);
    using FnFriendsGetCount      = int32_t(__cdecl*)(void*, int32_t);
    using FnFriendsGetByIndex    = uint64_t(__cdecl*)(void*, int32_t, int32_t);
    using FnFriendsGetState      = int32_t(__cdecl*)(void*, uint64_t);
    using FnFriendsGetGamePlayed = bool(__cdecl*)(void*, uint64_t, void*);
    using FnFriendsReqUserInfo   = bool(__cdecl*)(void*, uint64_t, bool);
    using FnMMCreateLobby        = uint64_t(__cdecl*)(void*, int32_t, int32_t);
    using FnMMJoinLobby          = uint64_t(__cdecl*)(void*, uint64_t);
    using FnMMLeaveLobby         = void(__cdecl*)(void*, uint64_t);
    using FnMMSetLobbyData       = bool(__cdecl*)(void*, uint64_t, const char*, const char*);
    using FnMMGetLobbyOwner      = uint64_t(__cdecl*)(void*, uint64_t);
    using FnMMGetNumMembers      = int32_t(__cdecl*)(void*, uint64_t);
    using FnMMGetMemberByIndex   = uint64_t(__cdecl*)(void*, uint64_t, int32_t);
    using FnMMInviteToLobby      = bool(__cdecl*)(void*, uint64_t, uint64_t);
    using FnMMSetJoinable        = bool(__cdecl*)(void*, uint64_t, bool);
    using FnNetAllowRelay        = bool(__cdecl*)(void*, bool);
    using FnNetAcceptP2P         = bool(__cdecl*)(void*, uint64_t);
    using FnNetCloseP2P          = bool(__cdecl*)(void*, uint64_t);
    using FnNetSendP2P           = bool(__cdecl*)(void*, uint64_t, const void*, uint32_t, int32_t, int32_t);
    using FnNetIsP2PAvail        = bool(__cdecl*)(void*, uint32_t*, int32_t);
    using FnNetReadP2P           = bool(__cdecl*)(void*, void*, uint32_t, uint32_t*, uint64_t*, int32_t);
    using FnUtilsIsCallDone      = bool(__cdecl*)(void*, uint64_t, bool*);
    using FnUtilsGetCallResult   = bool(__cdecl*)(void*, uint64_t, void*, int32_t, int32_t, bool*);
    using FnUtilsGetImageSize    = bool(__cdecl*)(void*, int32_t, uint32_t*, uint32_t*);
    using FnUtilsGetImageRGBA    = bool(__cdecl*)(void*, int32_t, uint8_t*, int32_t);
    using FnUtilsIsOverlayEn     = bool(__cdecl*)(void*);

    FnGetHSteamPipe        m_fnGetPipe            = nullptr;
    FnGetHSteamUser        m_fnGetUser            = nullptr;
    FnRunCallbacks         m_fnRunCallbacks       = nullptr;
    FnRegisterCallback     m_fnRegisterCb         = nullptr;
    FnUnregisterCallback   m_fnUnregisterCb       = nullptr;
    FnUserGetSteamID       m_fnGetSteamID         = nullptr;
    FnFriendsGetName       m_fnGetPersonaName     = nullptr;
    FnFriendsGetFriendName m_fnGetFriendName      = nullptr;
    FnFriendsGetAvatar     m_fnGetMedAvatar       = nullptr;
    FnFriendsGetAvatar     m_fnGetLargeAvatar     = nullptr;
    FnFriendsGetAvatar     m_fnGetSmallAvatar     = nullptr;
    FnFriendsOverlayInvite m_fnOverlayInvite      = nullptr;
    FnFriendsSetRP         m_fnSetRichPresence    = nullptr;
    FnFriendsClearRP       m_fnClearRichPresence  = nullptr;
    FnFriendsGetCount      m_fnGetFriendCount     = nullptr;
    FnFriendsGetByIndex    m_fnGetFriendByIndex   = nullptr;
    FnFriendsGetState      m_fnGetFriendState     = nullptr;
    FnFriendsGetGamePlayed m_fnGetFriendGame      = nullptr;
    FnFriendsReqUserInfo   m_fnReqUserInfo        = nullptr;
    FnMMCreateLobby        m_fnCreateLobby        = nullptr;
    FnMMJoinLobby          m_fnJoinLobby          = nullptr;
    FnMMLeaveLobby         m_fnLeaveLobby         = nullptr;
    FnMMSetLobbyData       m_fnSetLobbyData       = nullptr;
    FnMMGetLobbyOwner      m_fnGetLobbyOwner      = nullptr;
    FnMMGetNumMembers      m_fnGetNumMembers      = nullptr;
    FnMMGetMemberByIndex   m_fnGetMemberByIndex   = nullptr;
    FnMMInviteToLobby      m_fnInviteToLobby      = nullptr;
    FnMMSetJoinable        m_fnSetLobbyJoinable   = nullptr;
    FnNetAllowRelay        m_fnAllowRelay         = nullptr;
    FnNetAcceptP2P         m_fnAcceptP2P          = nullptr;
    FnNetCloseP2P          m_fnCloseP2P           = nullptr;
    FnNetSendP2P           m_fnSendP2P            = nullptr;
    FnNetIsP2PAvail        m_fnIsP2PAvail         = nullptr;
    FnNetReadP2P           m_fnReadP2P            = nullptr;
    FnUtilsIsCallDone      m_fnIsCallDone         = nullptr;
    FnUtilsGetCallResult   m_fnGetCallResult      = nullptr;
    FnUtilsGetImageSize    m_fnGetImageSize       = nullptr;
    FnUtilsGetImageRGBA    m_fnGetImageRGBA       = nullptr;
    FnUtilsIsOverlayEn     m_fnIsOverlayEnabled   = nullptr;
};

} // namespace o2coop
