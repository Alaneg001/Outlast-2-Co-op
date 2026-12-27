#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace o2coop {

struct PESectionInfo {
    std::string name;
    uint32_t    virtualAddress = 0;
    uint32_t    virtualSize    = 0;
    uint32_t    rawAddress     = 0;
    uint32_t    rawSize        = 0;
    uint32_t    characteristics = 0;
};

struct TArrayCandidate {
    uint64_t dataRva  = 0;
    uint64_t countRva = 0; // Zawsze dataRva + 8 w UE3 x64 (T* Data [8B], int32 Count [4B], int32 Max [4B])
    uint32_t hitCount = 0; // Liczba referencji z sekcji .text
    uint64_t sampleCodeRva = 0;
    bool     nearGNamesString   = false;
    bool     nearGObjectsString = false;
};

struct ProcessEventCandidate {
    uint64_t funcRva = 0;
    std::string reason;
};

struct UE3ScanReport {
    bool     validPE = false;
    uint64_t imageBase = 0;
    uint32_t sizeOfImage = 0;
    std::vector<PESectionInfo>         sections;
    std::vector<TArrayCandidate>       tarrayCandidates;       // Posortowane malejaco po trafieniach / heurystyce
    std::vector<ProcessEventCandidate> processEventCandidates; // Kandydaci na UObject::ProcessEvent
    uint64_t bestGNamesRva       = 0;
    uint64_t bestGObjectsRva     = 0;
    uint64_t bestProcessEventRva = 0;
};

// Skanuje dowolny obraz PE64 (zarowno w pamieci procesu z isMappedMemory=true, jak i plik Outlast2.exe z dysku z false).
UE3ScanReport ScanUE3PE64(const uint8_t* data, size_t size, bool isMappedMemory);

// Klasyczny skaner AOB (wzorzec z maska 'x' / '?') w zakresie pamieci
uintptr_t PatternScanRange(const uint8_t* start, size_t len, const uint8_t* pattern, const char* mask);

// Rozwiazuje adres docelowy instrukcji RIP-relative (np. 48 8B 05 <disp32>)
inline uintptr_t ResolveRipRelative(uintptr_t instrAddr, size_t dispOffset, size_t instrLen) {
    int32_t disp = 0;
    const auto* ptr = reinterpret_cast<const uint8_t*>(instrAddr + dispOffset);
    disp = static_cast<int32_t>(
        static_cast<uint32_t>(ptr[0]) |
        (static_cast<uint32_t>(ptr[1]) << 8) |
        (static_cast<uint32_t>(ptr[2]) << 16) |
        (static_cast<uint32_t>(ptr[3]) << 24));
    return static_cast<uintptr_t>(static_cast<int64_t>(instrAddr + instrLen) + static_cast<int64_t>(disp));
}

// Parsuje wzorzec IDA-style np. "48 8B 05 ? ? ? ? 48 85 C0"
bool ParseIdaPattern(const std::string& idaPattern, std::vector<uint8_t>& outBytes, std::string& outMask);

} // namespace o2coop
