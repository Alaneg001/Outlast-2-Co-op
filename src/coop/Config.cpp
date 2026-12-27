#include "Config.hpp"
#include "KeyBinding.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

namespace o2coop {

void CoopConfig::RememberHost(std::string name, const std::string& ip, uint16_t hostPort) {
    constexpr size_t kMax = 8;
    if (ip.empty() || hostPort == 0) return;
    for (char& c : name) if (c == ';' || c == '|' || static_cast<unsigned char>(c) < 0x20) c = ' '; // znaki zapisu w INI
    std::erase_if(recentHosts, [&](const RecentHost& h) { return h.ip == ip && h.port == hostPort; });
    recentHosts.insert(recentHosts.begin(), { std::move(name), ip, hostPort });
    if (recentHosts.size() > kMax) recentHosts.resize(kMax);
}

bool CoopConfig::Load(const std::string& iniPath) {
    char buf[128]{};

    GetPrivateProfileStringA("Coop", "Language", "auto", buf, sizeof(buf), iniPath.c_str());
    language = buf;
    if (language != "pl" && language != "en") language = "auto";

    GetPrivateProfileStringA("Coop", "PlayerName", "Blake", buf, sizeof(buf), iniPath.c_str());
    playerName = buf[0] ? std::string(buf) : "Blake";

    GetPrivateProfileStringA("Network", "HostIP", "127.0.0.1", buf, sizeof(buf), iniPath.c_str());
    hostIp = buf[0] ? std::string(buf) : "127.0.0.1";

    int p = GetPrivateProfileIntA("Network", "Port", 27788, iniPath.c_str());
    port = (p > 0 && p <= 65535) ? static_cast<uint16_t>(p) : 27788;

    // ip:port|nick;ip:port|nick
    char recent[1024]{};
    GetPrivateProfileStringA("Network", "Recent", "", recent, sizeof(recent), iniPath.c_str());
    recentHosts.clear();
    std::istringstream list(recent);
    for (std::string item; std::getline(list, item, ';');) {
        const auto bar = item.find('|'), colon = item.find(':');
        if (bar == std::string::npos || colon == std::string::npos || colon == 0 || colon > bar) continue;
        const int hostPort = std::atoi(item.c_str() + colon + 1);
        if (hostPort > 0 && hostPort <= 65535)
            recentHosts.push_back({ item.substr(bar + 1), item.substr(0, colon), static_cast<uint16_t>(hostPort) });
    }

    autoSyncCheckpoint     = GetPrivateProfileIntA("Gameplay", "AutoSyncCheckpoint", 1, iniPath.c_str()) != 0;
    autoRespawnNearPartner = GetPrivateProfileIntA("Gameplay", "AutoRespawnNearPartner", 1, iniPath.c_str()) != 0;
    syncDoors              = GetPrivateProfileIntA("Gameplay", "SyncDoors", 1, iniPath.c_str()) != 0;
    syncEnemies            = GetPrivateProfileIntA("Gameplay", "SyncEnemies", 1, iniPath.c_str()) != 0;
    openDebugConsole       = GetPrivateProfileIntA("Debug", "OpenConsole", 0, iniPath.c_str()) != 0;

    // Older distributed INIs use VoiceVolume as a multiplier. Saved INIs
    // use VolumePercent. Prefer the saved keys if both are present.
    auto readVoice = [&](const char* key, const char* legacy, float scale,
                         float minValue, float maxValue, float fallback) {
        char value[64]{};
        auto n = GetPrivateProfileStringA("Voice", key, "", value, sizeof(value), iniPath.c_str());
        if (!n) {
            n = GetPrivateProfileStringA("Voice", legacy, "", value, sizeof(value), iniPath.c_str());
            scale = 1.f;
        }
        if (!n || n >= sizeof(value) - 1) return fallback;
        char* end = nullptr;
        const float v = std::strtof(value, &end) * scale;
        if (end == value || *end != '\0' || !std::isfinite(v) || v < minValue || v > maxValue) return fallback;
        return v;
    };
    const float mode = readVoice("Mode", "VoiceMode", 1.f, 0.f, 2.f, 0.f);
    voiceMode = mode == 1.f ? 1 : mode == 2.f ? 2 : 0;
    voiceVolume = readVoice("VolumePercent", "VoiceVolume", .01f, 0.f, 2.f, 1.f);
    voiceMaxDistMeters = readVoice("MaxDistanceMeters", "VoiceMaxDistMeters", 1.f, 5.f, 100.f, 28.f);

    auto readKey = [&](const char* key, int fallback) {
        GetPrivateProfileStringA("Keys", key, "", buf, sizeof(buf), iniPath.c_str());
        return keys::Parse(buf, fallback);
    };
    pingKey        = readKey("Ping", 'G');
    giveBatteryKey = readKey("GiveBattery", 'B');
    giveBandageKey = readKey("GiveBandage", 'N');

    auto readHex = [&](const char* key) -> uint64_t {
        char hbuf[64]{};
        GetPrivateProfileStringA("Offsets", key, "", hbuf, sizeof(hbuf), iniPath.c_str());
        return hbuf[0] ? std::strtoull(hbuf, nullptr, 16) : 0;
    };
    overrides.gNamesRva       = readHex("GNamesRVA");
    overrides.gObjectsRva     = readHex("GObjectsRVA");
    overrides.processEventRva = readHex("ProcessEventRVA");
    return true;
}

bool CoopConfig::Save(const std::string& iniPath) const {
    std::ofstream f(iniPath);
    if (!f.is_open()) return false;
    f << "; Outlast 2 Co-op Mod (2P) - settings\n\n";
    f << "[Coop]\n";
    f << "; auto = Windows language, en = English, pl = Polski\n";
    f << "Language=" << language << "\n";
    f << "PlayerName=" << playerName << "\n\n";
    f << "[Network]\n";
    f << "HostIP=" << hostIp << "\n";
    f << "Port=" << port << "\n";
    f << "Recent=";
    for (const auto& h : recentHosts) f << h.ip << ':' << h.port << '|' << h.name << ';';
    f << "\n\n";
    f << "[Gameplay]\n";
    f << "AutoSyncCheckpoint=" << (autoSyncCheckpoint ? 1 : 0) << "\n";
    f << "AutoRespawnNearPartner=" << (autoRespawnNearPartner ? 1 : 0) << "\n";
    f << "SyncDoors=" << (syncDoors ? 1 : 0) << "\n";
    f << "SyncEnemies=" << (syncEnemies ? 1 : 0) << "\n\n";
    f << "[Voice]\n";
    f << "; Mode: 0=push-to-talk (V key), 1=open mic, 2=muted\n";
    f << "Mode=" << voiceMode << "\n";
    f << "VolumePercent=" << static_cast<int>(voiceVolume * 100.0f + 0.5f) << "\n";
    f << "MaxDistanceMeters=" << voiceMaxDistMeters << "\n\n";
    f << "[Keys]\n";
    f << "; A-Z, 0-9, F2-F12, MOUSE3, MOUSE4, MOUSE5 or NONE. Used by the mod: F1, F6, F7, F8, T, V\n";
    f << "Ping=" << keys::Name(pingKey) << "\n";
    f << "GiveBattery=" << keys::Name(giveBatteryKey) << "\n";
    f << "GiveBandage=" << keys::Name(giveBandageKey) << "\n\n";
    f << "[Debug]\n";
    f << "OpenConsole=" << (openDebugConsole ? 1 : 0) << "\n\n";
    f << "[Offsets]\n";
    f << "; 0x0 = detected automatically\n";
    char hexBuf[32]{};
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%llX", static_cast<unsigned long long>(overrides.gNamesRva));
    f << "GNamesRVA=" << hexBuf << "\n";
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%llX", static_cast<unsigned long long>(overrides.gObjectsRva));
    f << "GObjectsRVA=" << hexBuf << "\n";
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%llX", static_cast<unsigned long long>(overrides.processEventRva));
    f << "ProcessEventRVA=" << hexBuf << "\n";
    f.close();
    return !f.fail();
}

} // namespace o2coop
