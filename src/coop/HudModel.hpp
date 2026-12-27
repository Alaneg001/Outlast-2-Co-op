#pragma once
#include "../ue3/UE3Types.hpp"
#include "LanDiscovery.hpp"
#include "Packets.hpp"
#include "SteamManager.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace o2coop {

// Miejsce zaznaczone w swiecie. ttlSec <= 0 = brak znacznika.
struct WorldMarker {
    ue3::FVector pos{};
    float        ttlSec = 0.0f;
};

struct HudSnapshot {
    bool                         isRunning        = false;
    bool                         isHost           = false;
    bool                         isConnected      = false;
    bool                         isSteamP2P       = false;
    bool                         steamReady       = false;
    bool                         steamInLobby     = false;
    bool                         steamIsLobbyHost = false;
    uint64_t                     steamLobbyId     = 0;
    bool                         d3dOverlayActive = false;
    bool                         localSpeaking    = false;
    float                        localMicLevel    = 0.0f;
    bool                         remoteSpeaking   = false;
    float                        remoteSpeakLevel = 0.0f;
    bool                         hasRemoteState   = false;
    bool                         hasLocalHero     = false;
    bool                         onGameMenu       = false; // widac menu glowne albo menu pauzy gry
    std::string                  partnerName      = "Partner";
    std::string                  partnerCheckpoint;
    std::string                  checkpointName;
    int                          rttMs            = -1; // -1 = brak pomiaru
    int                          lossPercent      = 0;
    int                          numBatteries     = -1; // -1 = gra nie udostepnia ekwipunku
    int                          numBandages      = -1;
    WorldMarker                  markers[2];            // [0] = partnera, [1] = wlasny
    ue3::FVector                 localPos{};
    bool                         hasCamera        = false;
    ue3::FVector                 camLoc{};
    ue3::FRotator                camRot{};
    float                        camFovDeg        = 90.0f;
    net::PacketPlayerState       remoteState{};

    // Tylko dla otwartego menu
    bool                         lanSearching     = false;
    std::vector<net::LanHost>    lanHosts;
    std::vector<std::string>     localAddresses;
    std::vector<SteamFriendInfo> steamFriends;
};

struct HudMenuCallbacks {
    std::function<void()>                    onStartHost;
    std::function<void()>                    onJoinHost;
    std::function<void()>                    onDisconnect;
    std::function<void()>                    onTeleportToPartner;
    std::function<void()>                    onSummonPartner;
    std::function<void()>                    onForceSyncMap;
    std::function<void()>                    onSearchLan;
    std::function<void()>                    onPing;
    std::function<void(int item)>            onGiveItem; // 0 = bateria, 1 = bandaz
    std::function<void()>                    onSaveConfig;
    std::function<void(const std::string&)>  onSendChat;

    // Steamworks Lobby i zaproszenia znajomych
    std::function<void()>                    onSteamCreateLobby;
    std::function<void()>                    onSteamInviteOverlay;
    std::function<void(uint64_t)>            onSteamInviteFriend;
    std::function<void(uint64_t)>            onSteamJoinLobby;
    std::function<void()>                    onSteamRefreshFriends;
};

} // namespace o2coop
