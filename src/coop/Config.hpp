#pragma once
#include "../ue3/UE3Reflection.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace o2coop {

struct RecentHost {
    std::string name;
    std::string ip;
    uint16_t    port = 0;
};

struct CoopConfig {
    std::string language   = "auto"; // pl, en albo auto = jezyk Windowsa
    std::string playerName = "Blake";
    std::string hostIp     = "127.0.0.1";
    uint16_t    port       = 27788;

    bool autoSyncCheckpoint      = true;
    bool autoRespawnNearPartner  = true;
    bool syncDoors               = true;
    bool syncEnemies             = true;
    bool openDebugConsole        = false;

    // 3D Proximity Voice Chat (0 = Push-to-Talk [V], 1 = Otwarty mikrofon [VAD], 2 = Wyciszony)
    int   voiceMode              = 0;
    float voiceVolume            = 1.0f;  // 0.0 .. 2.0
    float voiceMaxDistMeters     = 28.0f; // Dystans pelnego wyciszenia w 3D (metry)

    // Kody VK_* (patrz KeyBinding.hpp), 0 = wylaczone
    int pingKey        = 'G';
    int giveBatteryKey = 'B';
    int giveBandageKey = 'N';

    std::vector<RecentHost> recentHosts; // od najnowszego

    ue3::DiscoveryOverrides overrides{};

    // Host, do ktorego udalo sie dolaczyc, trafia na poczatek listy
    void RememberHost(std::string name, const std::string& ip, uint16_t hostPort);

    bool Load(const std::string& iniPath);
    bool Save(const std::string& iniPath) const;
};

} // namespace o2coop
