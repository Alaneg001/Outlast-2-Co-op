#include "SteamManager.hpp"
#include "../common/Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace o2coop {

namespace {

// Struktury callbackow Steamworks SDK v1.39 (Windows x64: pack(8) - zweryfikowane w steam_api64.dll!)
#pragma pack(push, 8)
struct SteamLobbyCreated_t {
    int32_t  m_eResult;
    uint64_t m_ulSteamIDLobby;
};
struct SteamLobbyEnter_t {
    uint64_t m_ulSteamIDLobby;
    uint32_t m_rgfChatPermissions;
    uint8_t  m_bLocked;
    uint32_t m_EChatRoomEnterResponse;
};
struct SteamLobbyChatUpdate_t {
    uint64_t m_ulSteamIDLobby;
    uint64_t m_ulSteamIDUserChanged;
    uint64_t m_ulSteamIDMakingChange;
    uint32_t m_rgfChatMemberStateChange;
};
struct SteamGameLobbyJoinRequested_t {
    uint64_t m_steamIDLobby;
    uint64_t m_steamIDFriend;
};
struct SteamAvatarImageLoaded_t {
    uint64_t m_steamID;
    int32_t  m_iImage;
    int32_t  m_iWide;
    int32_t  m_iTall;
};
struct SteamP2PSessionRequest_t {
    uint64_t m_steamIDRemote;
};
struct SteamFriendGameInfo_t {
    uint64_t m_gameID;
    uint32_t m_unGameIP;
    uint16_t m_usGamePort;
    uint16_t m_usQueryPort;
    uint64_t m_steamIDLobby;
};
#pragma pack(pop)

static_assert(sizeof(SteamLobbyCreated_t) == 16, "LobbyCreated_t musi miec 16 B (zweryfikowane w steam_api64.dll)");
static_assert(sizeof(SteamLobbyEnter_t) == 24,   "LobbyEnter_t musi miec 24 B (zweryfikowane w steam_api64.dll)");

constexpr int32_t kCbGameLobbyJoinRequested = 333;
constexpr int32_t kCbAvatarImageLoaded      = 334;
constexpr int32_t kCbLobbyEnter             = 504;
constexpr int32_t kCbLobbyChatUpdate        = 506;
constexpr int32_t kCbLobbyCreated           = 513;
constexpr int32_t kCbP2PSessionRequest      = 1202;

constexpr uint32_t kOutlast2AppId = 414700;

uint64_t ParseConnectLobbyFromCommandLine() {
    const char* cmd = GetCommandLineA();
    if (!cmd) return 0;
    const char* p = std::strstr(cmd, "+connect_lobby");
    if (!p) return 0;
    p += 14;
    while (*p == ' ' || *p == '\t' || *p == '"') ++p;
    if (*p < '0' || *p > '9') return 0;
    return std::strtoull(p, nullptr, 10);
}

} // namespace

SteamManager::~SteamManager() {
    Shutdown();
}

void __fastcall SteamManager::ThunkRunCallResult(void* self, void* pvParam, bool /*bIOFailure*/, uint64_t /*hCall*/) {
    auto* slot = static_cast<CallbackSlot*>(self);
    if (slot && slot->owner && pvParam) {
        slot->owner->DispatchCallback(slot->callback, pvParam);
    }
}

void __fastcall SteamManager::ThunkRunCallback(void* self, void* pvParam) {
    auto* slot = static_cast<CallbackSlot*>(self);
    if (slot && slot->owner && pvParam) {
        slot->owner->DispatchCallback(slot->callback, pvParam);
    }
}

int __fastcall SteamManager::ThunkGetSize(void* self) {
    auto* slot = static_cast<CallbackSlot*>(self);
    return slot ? slot->sizeBytes : 0;
}

void SteamManager::RegisterCallbackSlot(CallbackSlot& slot, int32_t cbId, int32_t sizeBytes) {
    static const CallbackVTable kVtbl = {
        &SteamManager::ThunkRunCallResult,
        &SteamManager::ThunkRunCallback,
        &SteamManager::ThunkGetSize
    };
    if (slot.registered || !m_fnRegisterCb) return;
    slot.vptr       = &kVtbl;
    slot.flags      = 0;
    slot.callback   = cbId;
    slot.owner      = this;
    slot.sizeBytes  = sizeBytes;
    slot.registered = true;
    m_fnRegisterCb(&slot, cbId);
}

void SteamManager::UnregisterCallbackSlot(CallbackSlot& slot) {
    if (!slot.registered) return;
    if (m_fnUnregisterCb) {
        m_fnUnregisterCb(&slot);
    }
    slot.registered = false;
}

bool SteamManager::Initialize(const SteamCallbacks& callbacks) {
    if (m_ready) return true;
    m_cb = callbacks;

    HMODULE hSteam = GetModuleHandleA("steam_api64.dll");
    if (!hSteam) {
        hSteam = LoadLibraryA("steam_api64.dll");
    }
    if (!hSteam) {
        O2_LOG_WARN("SteamManager: brak steam_api64.dll w procesie - tryb tylko Direct UDP");
        return false;
    }
    m_steamDll = hSteam;

    auto gp = [&](const char* name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(hSteam, name));
    };

    auto fnSteamClient   = reinterpret_cast<FnSteamClient>(gp("SteamClient"));
    m_fnGetPipe          = reinterpret_cast<FnGetHSteamPipe>(gp("SteamAPI_GetHSteamPipe"));
    m_fnGetUser          = reinterpret_cast<FnGetHSteamUser>(gp("SteamAPI_GetHSteamUser"));
    auto fnGetPipe       = m_fnGetPipe;
    auto fnGetUser       = m_fnGetUser;
    auto fnGetIUser      = reinterpret_cast<FnGetInterface3>(gp("SteamAPI_ISteamClient_GetISteamUser"));
    auto fnGetIFriends   = reinterpret_cast<FnGetInterface3>(gp("SteamAPI_ISteamClient_GetISteamFriends"));
    auto fnGetIMM        = reinterpret_cast<FnGetInterface3>(gp("SteamAPI_ISteamClient_GetISteamMatchmaking"));
    auto fnGetINet       = reinterpret_cast<FnGetInterface3>(gp("SteamAPI_ISteamClient_GetISteamNetworking"));
    auto fnGetIUtils     = reinterpret_cast<FnGetInterface2>(gp("SteamAPI_ISteamClient_GetISteamUtils"));

    m_fnRunCallbacks      = reinterpret_cast<FnRunCallbacks>(gp("SteamAPI_RunCallbacks"));
    m_fnRegisterCb        = reinterpret_cast<FnRegisterCallback>(gp("SteamAPI_RegisterCallback"));
    m_fnUnregisterCb      = reinterpret_cast<FnUnregisterCallback>(gp("SteamAPI_UnregisterCallback"));
    m_fnGetSteamID        = reinterpret_cast<FnUserGetSteamID>(gp("SteamAPI_ISteamUser_GetSteamID"));
    m_fnGetPersonaName    = reinterpret_cast<FnFriendsGetName>(gp("SteamAPI_ISteamFriends_GetPersonaName"));
    m_fnGetFriendName     = reinterpret_cast<FnFriendsGetFriendName>(gp("SteamAPI_ISteamFriends_GetFriendPersonaName"));
    m_fnGetMedAvatar      = reinterpret_cast<FnFriendsGetAvatar>(gp("SteamAPI_ISteamFriends_GetMediumFriendAvatar"));
    m_fnGetLargeAvatar    = reinterpret_cast<FnFriendsGetAvatar>(gp("SteamAPI_ISteamFriends_GetLargeFriendAvatar"));
    m_fnGetSmallAvatar    = reinterpret_cast<FnFriendsGetAvatar>(gp("SteamAPI_ISteamFriends_GetSmallFriendAvatar"));
    m_fnOverlayInvite     = reinterpret_cast<FnFriendsOverlayInvite>(gp("SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog"));
    m_fnSetRichPresence   = reinterpret_cast<FnFriendsSetRP>(gp("SteamAPI_ISteamFriends_SetRichPresence"));
    m_fnClearRichPresence = reinterpret_cast<FnFriendsClearRP>(gp("SteamAPI_ISteamFriends_ClearRichPresence"));
    m_fnGetFriendCount    = reinterpret_cast<FnFriendsGetCount>(gp("SteamAPI_ISteamFriends_GetFriendCount"));
    m_fnGetFriendByIndex  = reinterpret_cast<FnFriendsGetByIndex>(gp("SteamAPI_ISteamFriends_GetFriendByIndex"));
    m_fnGetFriendState    = reinterpret_cast<FnFriendsGetState>(gp("SteamAPI_ISteamFriends_GetFriendPersonaState"));
    m_fnGetFriendGame     = reinterpret_cast<FnFriendsGetGamePlayed>(gp("SteamAPI_ISteamFriends_GetFriendGamePlayed"));
    m_fnReqUserInfo       = reinterpret_cast<FnFriendsReqUserInfo>(gp("SteamAPI_ISteamFriends_RequestUserInformation"));
    m_fnCreateLobby       = reinterpret_cast<FnMMCreateLobby>(gp("SteamAPI_ISteamMatchmaking_CreateLobby"));
    m_fnJoinLobby         = reinterpret_cast<FnMMJoinLobby>(gp("SteamAPI_ISteamMatchmaking_JoinLobby"));
    m_fnLeaveLobby        = reinterpret_cast<FnMMLeaveLobby>(gp("SteamAPI_ISteamMatchmaking_LeaveLobby"));
    m_fnSetLobbyData      = reinterpret_cast<FnMMSetLobbyData>(gp("SteamAPI_ISteamMatchmaking_SetLobbyData"));
    m_fnGetLobbyOwner     = reinterpret_cast<FnMMGetLobbyOwner>(gp("SteamAPI_ISteamMatchmaking_GetLobbyOwner"));
    m_fnGetNumMembers     = reinterpret_cast<FnMMGetNumMembers>(gp("SteamAPI_ISteamMatchmaking_GetNumLobbyMembers"));
    m_fnGetMemberByIndex  = reinterpret_cast<FnMMGetMemberByIndex>(gp("SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex"));
    m_fnInviteToLobby     = reinterpret_cast<FnMMInviteToLobby>(gp("SteamAPI_ISteamMatchmaking_InviteUserToLobby"));
    m_fnSetLobbyJoinable  = reinterpret_cast<FnMMSetJoinable>(gp("SteamAPI_ISteamMatchmaking_SetLobbyJoinable"));
    m_fnAllowRelay        = reinterpret_cast<FnNetAllowRelay>(gp("SteamAPI_ISteamNetworking_AllowP2PPacketRelay"));
    m_fnAcceptP2P         = reinterpret_cast<FnNetAcceptP2P>(gp("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser"));
    m_fnCloseP2P          = reinterpret_cast<FnNetCloseP2P>(gp("SteamAPI_ISteamNetworking_CloseP2PSessionWithUser"));
    m_fnSendP2P           = reinterpret_cast<FnNetSendP2P>(gp("SteamAPI_ISteamNetworking_SendP2PPacket"));
    m_fnIsP2PAvail        = reinterpret_cast<FnNetIsP2PAvail>(gp("SteamAPI_ISteamNetworking_IsP2PPacketAvailable"));
    m_fnReadP2P           = reinterpret_cast<FnNetReadP2P>(gp("SteamAPI_ISteamNetworking_ReadP2PPacket"));
    m_fnIsCallDone        = reinterpret_cast<FnUtilsIsCallDone>(gp("SteamAPI_ISteamUtils_IsAPICallCompleted"));
    m_fnGetCallResult     = reinterpret_cast<FnUtilsGetCallResult>(gp("SteamAPI_ISteamUtils_GetAPICallResult"));
    m_fnGetImageSize      = reinterpret_cast<FnUtilsGetImageSize>(gp("SteamAPI_ISteamUtils_GetImageSize"));
    m_fnGetImageRGBA      = reinterpret_cast<FnUtilsGetImageRGBA>(gp("SteamAPI_ISteamUtils_GetImageRGBA"));
    m_fnIsOverlayEnabled  = reinterpret_cast<FnUtilsIsOverlayEn>(gp("SteamAPI_ISteamUtils_IsOverlayEnabled"));

    if (!fnSteamClient || !fnGetPipe || !fnGetUser || !fnGetIUser || !fnGetIFriends ||
        !fnGetIMM || !fnGetINet || !fnGetIUtils) {
        O2_LOG_WARN("SteamManager: brak wymaganych eksportow flat C w steam_api64.dll");
        return false;
    }

    int32_t hPipe = fnGetPipe();
    int32_t hUser = fnGetUser();
    m_iClient     = fnSteamClient();
    if (!m_iClient || hPipe == 0 || hUser == 0) {
        O2_LOG_INFO("SteamManager: Steam nie jest jeszcze zalogowany (client=%p pipe=%d user=%d)",
                    m_iClient, hPipe, hUser);
        return false;
    }

    m_iUser        = fnGetIUser(m_iClient, hUser, hPipe, "SteamUser019");
    m_iFriends     = fnGetIFriends(m_iClient, hUser, hPipe, "SteamFriends015");
    m_iMatchmaking = fnGetIMM(m_iClient, hUser, hPipe, "SteamMatchMaking009");
    m_iNetworking  = fnGetINet(m_iClient, hUser, hPipe, "SteamNetworking005");
    m_iUtils       = fnGetIUtils(m_iClient, hPipe, "SteamUtils008");

    if (!m_iUser || !m_iFriends || !m_iMatchmaking || !m_iNetworking || !m_iUtils) {
        O2_LOG_WARN("SteamManager: nie udalo sie pobrac interfejsow Steam (U=%p F=%p M=%p N=%p Ut=%p)",
                    m_iUser, m_iFriends, m_iMatchmaking, m_iNetworking, m_iUtils);
        return false;
    }

    if (m_fnGetSteamID) {
        m_localSteamId = m_fnGetSteamID(m_iUser);
    }
    if (m_fnGetPersonaName) {
        const char* nm = m_fnGetPersonaName(m_iFriends);
        if (nm && nm[0]) m_localPersonaName = nm;
    }
    if (m_fnAllowRelay) {
        m_fnAllowRelay(m_iNetworking, true);
    }

    RegisterCallbackSlot(m_cbJoinRequested,   kCbGameLobbyJoinRequested, sizeof(SteamGameLobbyJoinRequested_t));
    RegisterCallbackSlot(m_cbAvatarLoaded,    kCbAvatarImageLoaded,      sizeof(SteamAvatarImageLoaded_t));
    RegisterCallbackSlot(m_cbLobbyChatUpdate, kCbLobbyChatUpdate,        sizeof(SteamLobbyChatUpdate_t));
    RegisterCallbackSlot(m_cbP2PRequest,      kCbP2PSessionRequest,      sizeof(SteamP2PSessionRequest_t));

    m_pendingCliLobby = ParseConnectLobbyFromCommandLine();
    m_ready           = true;

    O2_LOG_INFO("SteamManager: GOTOWY! SteamID=%llu Nick='%s' Overlay=%d CliLobby=%llu",
                static_cast<unsigned long long>(m_localSteamId),
                m_localPersonaName.c_str(),
                IsOverlayEnabled() ? 1 : 0,
                static_cast<unsigned long long>(m_pendingCliLobby));
    return true;
}

void SteamManager::Shutdown() {
    if (m_ready) {
        // KRYTYCZNE: przy zamykaniu procesu Outlast2.exe silnik UE3 czesto wywoluje SteamAPI_Shutdown()
        // ZANIM zadzialaja destruktory statyczne DLL — wtedy wskazniki interfejsow Steam sa juz zwolnione
        // (crash 0xC0000005 w steam_api64.dll+0x4F93). Sprawdzamy czy pipe/user nadal sa aktywne!
        bool steamStillAlive = (GetModuleHandleA("steam_api64.dll") != nullptr) &&
                               m_fnGetPipe && m_fnGetUser &&
                               (m_fnGetPipe() != 0) && (m_fnGetUser() != 0);
        if (steamStillAlive) {
            LeaveLobby();
            UnregisterCallbackSlot(m_cbJoinRequested);
            UnregisterCallbackSlot(m_cbAvatarLoaded);
            UnregisterCallbackSlot(m_cbLobbyChatUpdate);
            UnregisterCallbackSlot(m_cbP2PRequest);
        } else {
            m_lobbyId             = 0;
            m_peerSteamId         = 0;
            m_isLobbyHost         = false;
            m_cbJoinRequested.registered   = false;
            m_cbAvatarLoaded.registered    = false;
            m_cbLobbyChatUpdate.registered = false;
            m_cbP2PRequest.registered      = false;
        }
    }
    m_ready           = false;
    m_createLobbyCall = 0;
    m_joinLobbyCall   = 0;
}

bool SteamManager::IsOverlayEnabled() const {
    return (m_ready && m_iUtils && m_fnIsOverlayEnabled) ? m_fnIsOverlayEnabled(m_iUtils) : false;
}

std::string SteamManager::GetFriendName(uint64_t steamId) const {
    if (!m_ready || steamId == 0) return {};
    if (steamId == m_localSteamId) return m_localPersonaName;
    if (m_iFriends && m_fnGetFriendName) {
        const char* nm = m_fnGetFriendName(m_iFriends, steamId);
        if (nm && nm[0] && std::strcmp(nm, "[unknown]") != 0) return nm;
    }
    return {};
}

void SteamManager::UpdateRichPresenceForLobby() {
    if (!m_ready || !m_iFriends || !m_fnSetRichPresence) return;
    if (m_lobbyId != 0) {
        std::string conn = "+connect_lobby " + std::to_string(m_lobbyId);
        m_fnSetRichPresence(m_iFriends, "connect", conn.c_str());
        int num = (m_iMatchmaking && m_fnGetNumMembers) ? m_fnGetNumMembers(m_iMatchmaking, m_lobbyId) : 1;
        std::string st = "Outlast 2 Co-op (" + std::to_string(num) + "/2)";
        m_fnSetRichPresence(m_iFriends, "status", st.c_str());
    } else if (m_fnClearRichPresence) {
        m_fnClearRichPresence(m_iFriends);
    }
}

bool SteamManager::CreateLobby(int maxMembers) {
    if (!m_ready || !m_iMatchmaking || !m_fnCreateLobby) return false;
    if (m_lobbyId != 0) LeaveLobby();
    // k_ELobbyTypeFriendsOnly = 1 (znajomi ze Steama moga dolaczac z listy znajomych i przez zaproszenia!)
    m_createLobbyCall = m_fnCreateLobby(m_iMatchmaking, 1, std::clamp(maxMembers, 2, 4));
    m_isLobbyHost     = true;
    O2_LOG_INFO("SteamManager: tworzenie Steam Lobby (FriendsOnly, max=%d, call=%llu)...",
                maxMembers, static_cast<unsigned long long>(m_createLobbyCall));
    return (m_createLobbyCall != 0);
}

bool SteamManager::JoinLobby(uint64_t lobbyId) {
    if (!m_ready || !m_iMatchmaking || !m_fnJoinLobby || lobbyId == 0) return false;
    if (m_lobbyId != 0 && m_lobbyId != lobbyId) LeaveLobby();
    m_joinLobbyCall = m_fnJoinLobby(m_iMatchmaking, lobbyId);
    m_isLobbyHost   = false;
    O2_LOG_INFO("SteamManager: dolaczanie do Steam Lobby %llu (call=%llu)...",
                static_cast<unsigned long long>(lobbyId),
                static_cast<unsigned long long>(m_joinLobbyCall));
    return (m_joinLobbyCall != 0);
}

void SteamManager::LeaveLobby() {
    if (m_peerSteamId != 0) {
        CloseP2P(m_peerSteamId);
        m_peerSteamId = 0;
    }
    if (m_lobbyId != 0 && m_iMatchmaking && m_fnLeaveLobby) {
        O2_LOG_INFO("SteamManager: opuszczam Steam Lobby %llu", static_cast<unsigned long long>(m_lobbyId));
        m_fnLeaveLobby(m_iMatchmaking, m_lobbyId);
    }
    m_lobbyId         = 0;
    m_isLobbyHost     = false;
    m_createLobbyCall = 0;
    m_joinLobbyCall   = 0;
    UpdateRichPresenceForLobby();
}

bool SteamManager::OpenInviteOverlay() {
    if (!m_ready || m_lobbyId == 0 || !m_iFriends || !m_fnOverlayInvite) return false;
    m_fnOverlayInvite(m_iFriends, m_lobbyId);
    O2_LOG_INFO("SteamManager: otwarto okno zaproszen Steam Overlay dla Lobby %llu",
                static_cast<unsigned long long>(m_lobbyId));
    return true;
}

bool SteamManager::InviteFriend(uint64_t friendSteamId) {
    if (!m_ready || m_lobbyId == 0 || friendSteamId == 0 || !m_iMatchmaking || !m_fnInviteToLobby) return false;
    bool ok = m_fnInviteToLobby(m_iMatchmaking, m_lobbyId, friendSteamId);
    O2_LOG_INFO("SteamManager: zaproszono znajomego %llu ('%s') do Lobby %llu -> ok=%d",
                static_cast<unsigned long long>(friendSteamId),
                GetFriendName(friendSteamId).c_str(),
                static_cast<unsigned long long>(m_lobbyId), ok ? 1 : 0);
    return ok;
}

std::vector<SteamFriendInfo> SteamManager::GetOnlineFriends() const {
    std::vector<SteamFriendInfo> list;
    if (!m_ready || !m_iFriends || !m_fnGetFriendCount || !m_fnGetFriendByIndex) return list;

    constexpr int32_t kFriendFlagImmediate = 0x04;
    int32_t count = m_fnGetFriendCount(m_iFriends, kFriendFlagImmediate);
    if (count <= 0) return list;
    if (count > 256) count = 256;

    for (int32_t i = 0; i < count; ++i) {
        uint64_t fid = m_fnGetFriendByIndex(m_iFriends, i, kFriendFlagImmediate);
        if (fid == 0) continue;
        int state = m_fnGetFriendState ? m_fnGetFriendState(m_iFriends, fid) : 0;
        if (state == 0) continue; // Pomijamy offline

        SteamFriendInfo info{};
        info.steamId      = fid;
        info.name         = GetFriendName(fid);
        info.personaState = state;
        if (info.name.empty()) info.name = std::to_string(fid);

        if (m_fnGetFriendGame) {
            SteamFriendGameInfo_t gi{};
            if (m_fnGetFriendGame(m_iFriends, fid, &gi)) {
                uint32_t appId = static_cast<uint32_t>(gi.m_gameID & 0xFFFFFFULL);
                if (appId == kOutlast2AppId) {
                    info.inOutlast2 = true;
                    info.lobbyId    = gi.m_steamIDLobby;
                }
            }
        }
        list.push_back(std::move(info));
    }

    // Sortowanie: najpierw znajomi w Lobby Outlast 2 -> grajacy w Outlast 2 -> online alfabetycznie
    std::sort(list.begin(), list.end(), [](const SteamFriendInfo& a, const SteamFriendInfo& b) {
        int sa = (a.lobbyId != 0 ? 4 : 0) + (a.inOutlast2 ? 2 : 0) + (a.personaState == 1 ? 1 : 0);
        int sb = (b.lobbyId != 0 ? 4 : 0) + (b.inOutlast2 ? 2 : 0) + (b.personaState == 1 ? 1 : 0);
        if (sa != sb) return sa > sb;
        return a.name < b.name;
    });
    return list;
}

void SteamManager::RequestUserAvatar(uint64_t steamId) const {
    if (!m_ready || steamId == 0 || !m_iFriends || !m_fnReqUserInfo) return;
    m_fnReqUserInfo(m_iFriends, steamId, false);
}

bool SteamManager::TryGetAvatarRGBA(uint64_t steamId, std::vector<uint8_t>& outRgba,
                                    uint32_t& outW, uint32_t& outH) const {
    outRgba.clear();
    outW = 0; outH = 0;
    if (!m_ready || steamId == 0 || !m_iFriends || !m_iUtils || !m_fnGetImageSize || !m_fnGetImageRGBA) {
        return false;
    }

    int32_t handle = 0;
    if (m_fnGetMedAvatar)   handle = m_fnGetMedAvatar(m_iFriends, steamId);
    if (handle <= 0 && m_fnGetLargeAvatar) handle = m_fnGetLargeAvatar(m_iFriends, steamId);
    if (handle <= 0 && m_fnGetSmallAvatar) handle = m_fnGetSmallAvatar(m_iFriends, steamId);

    if (handle == -1) {
        // Steam wlasnie pobiera awatar w tle — AvatarImageLoaded_t da znac gdy bedzie gotowy!
        return false;
    }
    if (handle <= 0) {
        RequestUserAvatar(steamId);
        return false;
    }

    uint32_t w = 0, h = 0;
    if (!m_fnGetImageSize(m_iUtils, handle, &w, &h) || w == 0 || h == 0 || w > 512 || h > 512) {
        return false;
    }

    size_t byteCount = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    outRgba.resize(byteCount);
    if (!m_fnGetImageRGBA(m_iUtils, handle, outRgba.data(), static_cast<int32_t>(byteCount))) {
        outRgba.clear();
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

void SteamManager::AcceptP2P(uint64_t remoteSteamId) {
    if (!m_ready || remoteSteamId == 0 || !m_iNetworking || !m_fnAcceptP2P) return;
    m_fnAcceptP2P(m_iNetworking, remoteSteamId);
}

void SteamManager::CloseP2P(uint64_t remoteSteamId) {
    if (!m_ready || remoteSteamId == 0 || !m_iNetworking || !m_fnCloseP2P) return;
    m_fnCloseP2P(m_iNetworking, remoteSteamId);
}

bool SteamManager::SendP2P(uint64_t remoteSteamId, const uint8_t* data, size_t len, bool reliable, int channel) {
    if (!m_ready || remoteSteamId == 0 || !data || len == 0 || !m_iNetworking || !m_fnSendP2P) return false;
    // k_EP2PSendUnreliableNoDelay = 1, k_EP2PSendReliable = 2
    int32_t sendType = reliable ? 2 : 1;
    return m_fnSendP2P(m_iNetworking, remoteSteamId, data, static_cast<uint32_t>(len), sendType, channel);
}

bool SteamManager::ReadP2P(uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender, int channel) {
    outLen = 0;
    outSender = 0;
    if (!m_ready || !buf || cap == 0 || !m_iNetworking || !m_fnIsP2PAvail || !m_fnReadP2P) return false;

    uint32_t msgSz = 0;
    if (!m_fnIsP2PAvail(m_iNetworking, &msgSz, channel) || msgSz == 0) return false;
    uint32_t bytesRead = 0;
    uint64_t sender = 0;
    if (!m_fnReadP2P(m_iNetworking, buf, static_cast<uint32_t>(cap), &bytesRead, &sender, channel)) {
        return false;
    }
    outLen    = bytesRead;
    outSender = sender == m_peerSteamId ? sender : 0;
    return (bytesRead > 0);
}

void SteamManager::DispatchCallback(int32_t cbId, void* pvParam) {
    if (cbId == kCbGameLobbyJoinRequested) {
        auto* p = static_cast<const SteamGameLobbyJoinRequested_t*>(pvParam);
        O2_LOG_INFO("SteamManager: zaproszenie / dolaczenie z nakladki Steam -> Lobby %llu (od znajomego %llu)",
                    static_cast<unsigned long long>(p->m_steamIDLobby),
                    static_cast<unsigned long long>(p->m_steamIDFriend));
        if (p->m_steamIDLobby != 0) {
            JoinLobby(p->m_steamIDLobby);
        }
    } else if (cbId == kCbAvatarImageLoaded) {
        auto* p = static_cast<const SteamAvatarImageLoaded_t*>(pvParam);
        O2_LOG_INFO("SteamManager: pobrano awatar Steam dla %llu (%dx%d)",
                    static_cast<unsigned long long>(p->m_steamID), p->m_iWide, p->m_iTall);
        if (m_cb.onAvatarLoaded) m_cb.onAvatarLoaded(p->m_steamID);
    } else if (cbId == kCbP2PSessionRequest) {
        auto* p = static_cast<const SteamP2PSessionRequest_t*>(pvParam);
        // Lobby entry callbacks set the peer and also accept the session
        // if the request arrived before the membership notification.
        const bool allow = m_lobbyId && m_peerSteamId && p->m_steamIDRemote == m_peerSteamId;
        if (allow) {
            AcceptP2P(p->m_steamIDRemote);
            O2_LOG_INFO("SteamManager: zaakceptowano sesje P2P od %llu ('%s')",
                        static_cast<unsigned long long>(p->m_steamIDRemote),
                        GetFriendName(p->m_steamIDRemote).c_str());
        }
    } else if (cbId == kCbLobbyChatUpdate) {
        auto* p = static_cast<const SteamLobbyChatUpdate_t*>(pvParam);
        if (p->m_ulSteamIDLobby != m_lobbyId || p->m_ulSteamIDUserChanged == m_localSteamId) return;

        uint64_t uid = p->m_ulSteamIDUserChanged;
        std::string name = GetFriendName(uid);
        if (name.empty()) name = "Gracz Steam";

        if (p->m_rgfChatMemberStateChange & 0x01) { // Entered
            m_peerSteamId = uid;
            AcceptP2P(uid);
            RequestUserAvatar(uid);
            UpdateRichPresenceForLobby();
            O2_LOG_INFO("SteamManager: gracz '%s' (%llu) dolaczyl do Lobby!",
                        name.c_str(), static_cast<unsigned long long>(uid));
            if (m_cb.onMemberJoined) m_cb.onMemberJoined(uid, name);
        } else if (p->m_rgfChatMemberStateChange & (0x02 | 0x04 | 0x08 | 0x10)) { // Left/Disconnected/Kicked
            O2_LOG_INFO("SteamManager: gracz '%s' (%llu) opuscil Lobby.",
                        name.c_str(), static_cast<unsigned long long>(uid));
            if (m_peerSteamId == uid) {
                CloseP2P(uid);
                m_peerSteamId = 0;
            }
            UpdateRichPresenceForLobby();
            if (m_cb.onMemberLeft) m_cb.onMemberLeft(uid, name);
        }
    }
}

void SteamManager::PollAsyncCalls() {
    if (!m_iUtils || !m_fnIsCallDone || !m_fnGetCallResult) return;

    if (m_createLobbyCall != 0) {
        bool failed = false;
        if (m_fnIsCallDone(m_iUtils, m_createLobbyCall, &failed)) {
            uint64_t call = m_createLobbyCall;
            m_createLobbyCall = 0;
            SteamLobbyCreated_t res{};
            bool callFailed = false;
            bool ok = !failed && m_fnGetCallResult(m_iUtils, call, &res, sizeof(res), kCbLobbyCreated, &callFailed) &&
                      !callFailed && res.m_eResult == 1 && res.m_ulSteamIDLobby != 0;
            if (ok) {
                m_lobbyId     = res.m_ulSteamIDLobby;
                m_isLobbyHost = true;
                m_peerSteamId = 0;
                if (m_fnSetLobbyData) {
                    m_fnSetLobbyData(m_iMatchmaking, m_lobbyId, "game", "Outlast2Coop");
                    m_fnSetLobbyData(m_iMatchmaking, m_lobbyId, "host", m_localPersonaName.c_str());
                }
                if (m_fnSetLobbyJoinable) {
                    m_fnSetLobbyJoinable(m_iMatchmaking, m_lobbyId, true);
                }
                UpdateRichPresenceForLobby();
                O2_LOG_INFO("SteamManager: utworzono Steam Lobby %llu! Mozesz zapraszac znajomych.",
                            static_cast<unsigned long long>(m_lobbyId));
            } else {
                m_isLobbyHost = false;
                O2_LOG_ERROR("SteamManager: blad tworzenia Lobby (result=%d failed=%d)", res.m_eResult, failed ? 1 : 0);
            }
            if (m_cb.onLobbyCreated) m_cb.onLobbyCreated(m_lobbyId, ok);
        }
    }

    if (m_joinLobbyCall != 0) {
        bool failed = false;
        if (m_fnIsCallDone(m_iUtils, m_joinLobbyCall, &failed)) {
            uint64_t call = m_joinLobbyCall;
            m_joinLobbyCall = 0;
            SteamLobbyEnter_t res{};
            bool callFailed = false;
            bool ok = !failed && m_fnGetCallResult(m_iUtils, call, &res, sizeof(res), kCbLobbyEnter, &callFailed) &&
                      !callFailed && res.m_EChatRoomEnterResponse == 1 && res.m_ulSteamIDLobby != 0;
            uint64_t hostId = 0;
            if (ok) {
                m_lobbyId = res.m_ulSteamIDLobby;
                if (m_fnGetLobbyOwner) hostId = m_fnGetLobbyOwner(m_iMatchmaking, m_lobbyId);
                m_isLobbyHost = (hostId == m_localSteamId);
                m_peerSteamId = (hostId != m_localSteamId) ? hostId : 0;
                if (m_peerSteamId != 0) {
                    AcceptP2P(m_peerSteamId);
                    RequestUserAvatar(m_peerSteamId);
                }
                UpdateRichPresenceForLobby();
                O2_LOG_INFO("SteamManager: dolaczono do Lobby %llu (Host=%llu '%s')",
                            static_cast<unsigned long long>(m_lobbyId),
                            static_cast<unsigned long long>(hostId),
                            GetFriendName(hostId).c_str());
            } else {
                O2_LOG_ERROR("SteamManager: nie udalo sie dolaczyc do Lobby (resp=%u failed=%d)",
                             res.m_EChatRoomEnterResponse, failed ? 1 : 0);
            }
            if (m_cb.onLobbyEntered) m_cb.onLobbyEntered(m_lobbyId, hostId, ok);
        }
    }
}

void SteamManager::Tick() {
    if (!m_ready) return;
    if (m_fnRunCallbacks) {
        m_fnRunCallbacks();
    }
    PollAsyncCalls();

    if (m_pendingCliLobby != 0 && m_lobbyId == 0 && m_joinLobbyCall == 0) {
        uint64_t lid = m_pendingCliLobby;
        m_pendingCliLobby = 0;
        O2_LOG_INFO("SteamManager: auto-dolaczanie z linii polecen (+connect_lobby %llu)",
                    static_cast<unsigned long long>(lid));
        JoinLobby(lid);
    }
}

} // namespace o2coop
