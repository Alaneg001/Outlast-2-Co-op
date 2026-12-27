#include "PatternScan.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>
#include <unordered_map>

namespace o2coop {

namespace {

uint32_t ReadU32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

int32_t ReadI32(const uint8_t* p) {
    int32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

uint16_t ReadU16(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}

uint64_t ReadU64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

// Konwersja RVA -> offset w buforze wejsciowym (pliku lub zmapowanego obrazu)
bool RvaToBufferOffset(const std::vector<PESectionInfo>& sections, bool isMapped, uint64_t rva, size_t dataSize, size_t& outOff) {
    if (isMapped) {
        if (rva < dataSize) {
            outOff = static_cast<size_t>(rva);
            return true;
        }
        return false;
    }
    for (const auto& s : sections) {
        uint64_t secEnd = static_cast<uint64_t>(s.virtualAddress) + std::max(s.virtualSize, s.rawSize);
        if (rva >= s.virtualAddress && rva < secEnd) {
            uint64_t off = static_cast<uint64_t>(s.rawAddress) + (rva - s.virtualAddress);
            if (off < dataSize) {
                outOff = static_cast<size_t>(off);
                return true;
            }
        }
    }
    return false;
}

bool IsDataSectionRva(const std::vector<PESectionInfo>& sections, uint64_t rva) {
    for (const auto& s : sections) {
        uint64_t secEnd = static_cast<uint64_t>(s.virtualAddress) + std::max(s.virtualSize, s.rawSize);
        if (rva >= s.virtualAddress && rva < secEnd) {
            // IMAGE_SCN_MEM_WRITE (0x80000000) oraz brak IMAGE_SCN_MEM_EXECUTE (0x20000000)
            bool writable   = (s.characteristics & 0x80000000U) != 0;
            bool executable = (s.characteristics & 0x20000000U) != 0;
            return writable && !executable;
        }
    }
    return false;
}

// Szuka UTF-16LE oraz ASCII stringow w sekcjach tylko-do-odczytu/danych i zwraca ich RVA
std::vector<uint64_t> FindStringRvas(const uint8_t* data, size_t size, const std::vector<PESectionInfo>& sections,
                                     bool isMapped, const std::string& asciiNeedle, bool wide) {
    std::vector<uint64_t> results;
    std::vector<uint8_t> needle;
    if (wide) {
        needle.reserve((asciiNeedle.size() + 1) * 2);
        for (char c : asciiNeedle) {
            needle.push_back(static_cast<uint8_t>(c));
            needle.push_back(0x00);
        }
        needle.push_back(0x00);
        needle.push_back(0x00);
    } else {
        needle.assign(asciiNeedle.begin(), asciiNeedle.end());
        needle.push_back(0x00);
    }

    for (const auto& s : sections) {
        // Pomijamy sekcje kodu (.text)
        if (s.characteristics & 0x20000000U) continue;
        size_t secOff = isMapped ? s.virtualAddress : s.rawAddress;
        size_t secLen = isMapped ? s.virtualSize : s.rawSize;
        if (secOff >= size) continue;
        if (secOff + secLen > size) secLen = size - secOff;
        if (secLen < needle.size()) continue;

        const uint8_t* p = data + secOff;
        for (size_t i = 0; i + needle.size() <= secLen; ++i) {
            if (std::memcmp(p + i, needle.data(), needle.size()) == 0) {
                // Sprawdz granice poczatku stringa (0x00 przed nim lub poczatek sekcji), zeby uniknac substringow
                if (i == 0 || (wide ? (i >= 2 && p[i - 2] == 0 && p[i - 1] == 0) : (p[i - 1] == 0))) {
                    results.push_back(static_cast<uint64_t>(s.virtualAddress) + i);
                }
            }
        }
    }
    return results;
}

struct RipAccess {
    uint64_t codeRva;
    uint64_t targetRva;
    uint8_t  width; // 4 = 32-bit load (Count), 8 = 64-bit load (Data ptr), 0 = LEA
};

// Wykrywa popularne instrukcje x64 z adresowaniem RIP-relative:
//   8B /r (mov r32, [rip+disp32])        -> width 4 (Count)
//   44 8B /r (mov r8d..r15d, [rip+disp]) -> width 4 (Count)
//   48 8B /r / 4C 8B /r (mov r64, [rip]) -> width 8 (Data*)
//   48 8D /r / 4C 8D /r (lea r64, [rip]) -> width 0 (LEA string lub TArray&)
//   48 3B /r / 39 /r / 3B /r (cmp [rip]) -> width 4/8
bool DecodeRipAccessAt(const uint8_t* code, size_t pos, size_t codeLen, uint64_t textVAddr, RipAccess& out) {
    if (pos + 6 > codeLen) return false;
    uint8_t b0 = code[pos];

    // 1) Bez REX: 8B modrm disp32 (mod=00, rm=101 -> (modrm & 0xC7) == 0x05)
    if (b0 == 0x8B && (code[pos + 1] & 0xC7) == 0x05) {
        int32_t disp = ReadI32(code + pos + 2);
        out.codeRva   = textVAddr + pos;
        out.targetRva = static_cast<uint64_t>(static_cast<int64_t>(textVAddr + pos + 6) + disp);
        out.width     = 4;
        return true;
    }

    if (pos + 7 > codeLen) return false;
    // 2) Z REX (40..4F):
    if ((b0 & 0xF0) == 0x40) {
        bool rexW = (b0 & 0x08) != 0;
        uint8_t op = code[pos + 1];
        uint8_t modrm = code[pos + 2];
        if ((modrm & 0xC7) == 0x05) {
            if (op == 0x8B) { // MOV reg, [rip+disp32]
                int32_t disp = ReadI32(code + pos + 3);
                out.codeRva   = textVAddr + pos;
                out.targetRva = static_cast<uint64_t>(static_cast<int64_t>(textVAddr + pos + 7) + disp);
                out.width     = rexW ? 8 : 4;
                return true;
            }
            if (op == 0x8D && rexW) { // LEA r64, [rip+disp32]
                int32_t disp = ReadI32(code + pos + 3);
                out.codeRva   = textVAddr + pos;
                out.targetRva = static_cast<uint64_t>(static_cast<int64_t>(textVAddr + pos + 7) + disp);
                out.width     = 0;
                return true;
            }
        }
    }
    return false;
}

// Znajduje przyblizony poczatek funkcji cofajac sie do paddingu CC/90 (int3/nop) lub typowego prologu MSVC x64
uint64_t FindFunctionStartNear(const uint8_t* code, size_t codeLen, uint64_t textVAddr, uint64_t codeRva, size_t maxBack = 0x500) {
    if (codeRva < textVAddr) return 0;
    size_t pos = static_cast<size_t>(codeRva - textVAddr);
    if (pos >= codeLen) return 0;

    size_t minPos = (pos > maxBack) ? (pos - maxBack) : 0;
    for (size_t i = pos; i > minPos + 2; --i) {
        // W MSVC x64 funkcje sa wyrownane do 16 bajtow i poprzedzone bajtami 0xCC (int3) lub 0xC3 (ret) + 0xCC
        if ((i & 0xF) == 0 && code[i - 1] == 0xCC && code[i - 2] == 0xCC) {
            return textVAddr + i;
        }
    }
    return 0;
}

} // namespace

uintptr_t PatternScanRange(const uint8_t* start, size_t len, const uint8_t* pattern, const char* mask) {
    if (!start || !pattern || !mask) return 0;
    size_t patLen = std::strlen(mask);
    if (patLen == 0 || len < patLen) return 0;

    for (size_t i = 0; i <= len - patLen; ++i) {
        bool match = true;
        for (size_t j = 0; j < patLen; ++j) {
            if (mask[j] != '?' && start[i + j] != pattern[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            return reinterpret_cast<uintptr_t>(start + i);
        }
    }
    return 0;
}

bool ParseIdaPattern(const std::string& idaPattern, std::vector<uint8_t>& outBytes, std::string& outMask) {
    outBytes.clear();
    outMask.clear();

    std::istringstream iss(idaPattern);
    std::string tok;
    while (iss >> tok) {
        if (tok == "?" || tok == "??") {
            outBytes.push_back(0x00);
            outMask.push_back('?');
        } else {
            char* endPtr = nullptr;
            unsigned long val = std::strtoul(tok.c_str(), &endPtr, 16);
            if (!endPtr || *endPtr != '\0' || val > 0xFF) {
                return false;
            }
            outBytes.push_back(static_cast<uint8_t>(val));
            outMask.push_back('x');
        }
    }
    return !outBytes.empty();
}

UE3ScanReport ScanUE3PE64(const uint8_t* data, size_t size, bool isMappedMemory) {
    UE3ScanReport report{};
    if (!data || size < 0x200) return report;

    // 1. Walidacja naglowka DOS + PE64
    if (data[0] != 'M' || data[1] != 'Z') return report;
    uint32_t peOff = ReadU32(data + 0x3C);
    if (peOff + 0x108 >= size) return report;
    if (data[peOff] != 'P' || data[peOff + 1] != 'E' || data[peOff + 2] != 0 || data[peOff + 3] != 0) return report;

    uint16_t machine = ReadU16(data + peOff + 4);
    if (machine != 0x8664) return report; // Wymagane x64 (AMD64)

    uint16_t numSections = ReadU16(data + peOff + 6);
    uint16_t optHdrSize  = ReadU16(data + peOff + 20);
    uint16_t optMagic    = ReadU16(data + peOff + 24);
    if (optMagic != 0x20B) return report; // PE32+

    report.validPE     = true;
    report.imageBase   = ReadU64(data + peOff + 24 + 24);
    report.sizeOfImage = ReadU32(data + peOff + 24 + 56);

    size_t secTableOff = peOff + 24 + optHdrSize;
    const PESectionInfo* textSec = nullptr;

    for (uint16_t i = 0; i < numSections; ++i) {
        size_t o = secTableOff + static_cast<size_t>(i) * 40;
        if (o + 40 > size) break;
        PESectionInfo sec{};
        char nameBuf[9]{};
        std::memcpy(nameBuf, data + o, 8);
        sec.name            = nameBuf;
        sec.virtualSize     = ReadU32(data + o + 8);
        sec.virtualAddress  = ReadU32(data + o + 12);
        sec.rawSize         = ReadU32(data + o + 16);
        sec.rawAddress      = ReadU32(data + o + 20);
        sec.characteristics = ReadU32(data + o + 36);
        report.sections.push_back(sec);
    }

    for (const auto& s : report.sections) {
        if (s.name == ".text" || (s.characteristics & 0x20000000U)) {
            textSec = &s;
            break;
        }
    }
    if (!textSec) return report;

    size_t textOff = isMappedMemory ? textSec->virtualAddress : textSec->rawAddress;
    size_t textLen = isMappedMemory ? textSec->virtualSize : textSec->rawSize;
    if (textOff >= size) return report;
    if (textOff + textLen > size) textLen = size - textOff;

    const uint8_t* code = data + textOff;
    uint64_t textVAddr  = textSec->virtualAddress;

    // 2. Wyszukanie charakterystycznych stringow UE3 (UTF-16LE oraz ASCII)
    auto gatherStrings = [&](const std::vector<std::string>& needles) {
        std::vector<uint64_t> rvas;
        for (const auto& s : needles) {
            auto w = FindStringRvas(data, size, report.sections, isMappedMemory, s, true);
            auto a = FindStringRvas(data, size, report.sections, isMappedMemory, s, false);
            rvas.insert(rvas.end(), w.begin(), w.end());
            rvas.insert(rvas.end(), a.begin(), a.end());
        }
        std::sort(rvas.begin(), rvas.end());
        rvas.erase(std::unique(rvas.begin(), rvas.end()), rvas.end());
        return rvas;
    };

    // Szukanie stringow po prefiksie dla komunikatow formatujacych UE3 (np. "Hardcoded name '%s'...")
    auto findWidePrefix = [&](const std::string& prefix) -> std::vector<uint64_t> {
        std::vector<uint64_t> out;
        std::vector<uint8_t> needle;
        needle.reserve(prefix.size() * 2);
        for (char c : prefix) { needle.push_back(static_cast<uint8_t>(c)); needle.push_back(0x00); }
        for (const auto& s : report.sections) {
            if (s.characteristics & 0x20000000U) continue;
            size_t secOff = isMappedMemory ? s.virtualAddress : s.rawAddress;
            size_t secLen = isMappedMemory ? s.virtualSize : s.rawSize;
            if (secOff >= size) continue;
            if (secOff + secLen > size) secLen = size - secOff;
            if (secLen < needle.size()) continue;
            const uint8_t* p = data + secOff;
            for (size_t i = 0; i + needle.size() <= secLen; ++i) {
                if (std::memcmp(p + i, needle.data(), needle.size()) == 0) {
                    out.push_back(static_cast<uint64_t>(s.virtualAddress) + i);
                }
            }
        }
        return out;
    };

    auto gNamesStrRvas  = gatherStrings({ "Hardcoded name", "ByteProperty", "IntProperty", "NameProperty" });
    for (uint64_t r : findWidePrefix("Hardcoded name")) gNamesStrRvas.push_back(r);
    std::sort(gNamesStrRvas.begin(), gNamesStrRvas.end());
    gNamesStrRvas.erase(std::unique(gNamesStrRvas.begin(), gNamesStrRvas.end()), gNamesStrRvas.end());

    const auto gObjStrRvas    = gatherStrings({ "StaticFindObject", "GObjObjects", "Core.Object", "Transient" });
    const auto peStrRvas      = gatherStrings({ "ProcessEvent", "Function %s.%s", "Accessed None" });

    auto containsRva = [](const std::vector<uint64_t>& sorted, uint64_t v) {
        return std::binary_search(sorted.begin(), sorted.end(), v);
    };

    // 3. Przeskanowanie .text w poszukiwaniu par RIP-relative do globalnych TArray<T*>
    //    (w UE3 x64 TArray ma layout: +0x00 T* Data, +0x08 int32 Count, +0x0C int32 Max)
    //    oraz odniesien LEA do znalezionych stringow diagnostycznych.
    std::vector<uint64_t> gNamesStringRefs;
    std::vector<uint64_t> gObjStringRefs;
    std::vector<uint64_t> peStringRefs;

    // Ostatnie dostepy RIP w malym oknie (32 bajty kodu)
    std::vector<RipAccess> window;
    window.reserve(16);

    std::unordered_map<uint64_t, TArrayCandidate> tarrayMap;

    for (size_t i = 0; i + 6 <= textLen; ++i) {
        RipAccess acc{};
        if (!DecodeRipAccessAt(code, i, textLen, textVAddr, acc)) continue;

        // Zbieranie XREF-ow do stringow
        if (acc.width == 0) {
            if (containsRva(gNamesStrRvas, acc.targetRva)) gNamesStringRefs.push_back(acc.codeRva);
            if (containsRva(gObjStrRvas, acc.targetRva))   gObjStringRefs.push_back(acc.codeRva);
            if (containsRva(peStrRvas, acc.targetRva))     peStringRefs.push_back(acc.codeRva);
        }

        // Tylko cele w sekcji danych (.data/.bss)
        if ((acc.width == 4 || acc.width == 8) && IsDataSectionRva(report.sections, acc.targetRva)) {
            // Usuwamy wpisy starsze niz 40 bajtow kodu
            while (!window.empty() && (acc.codeRva - window.front().codeRva) > 40) {
                window.erase(window.begin());
            }

            // Sprawdz czy w biezacym oknie jest para (Data @ X, Count @ X+8)
            for (const auto& prev : window) {
                uint64_t dataRva = 0, countRva = 0;
                if (prev.width == 4 && acc.width == 8 && prev.targetRva == acc.targetRva + 8) {
                    dataRva = acc.targetRva;
                    countRva = prev.targetRva;
                } else if (prev.width == 8 && acc.width == 4 && acc.targetRva == prev.targetRva + 8) {
                    dataRva = prev.targetRva;
                    countRva = acc.targetRva;
                }

                if (dataRva != 0 && (dataRva % 8 == 0)) {
                    auto& cand = tarrayMap[dataRva];
                    cand.dataRva  = dataRva;
                    cand.countRva = countRva;
                    cand.hitCount++;
                    if (cand.sampleCodeRva == 0) cand.sampleCodeRva = prev.codeRva;
                    break;
                }
            }

            window.push_back(acc);
        }
    }

    // 4. Oznaczanie kandydatow lezacych w poblizu XREF-ow do stringow UE3
    auto isNearAny = [](uint64_t codeRva, const std::vector<uint64_t>& refs, uint64_t maxDist) {
        for (uint64_t r : refs) {
            uint64_t d = (codeRva > r) ? (codeRva - r) : (r - codeRva);
            if (d <= maxDist) return true;
        }
        return false;
    };

    // Drugie szybkie przejscie: sprawdzamy wszystkie dostepy w poblizu XREF-ow stringow,
    // bo pierwsze wystapienie sampleCodeRva nie musi byc tym w funkcji Init!
    for (size_t i = 0; i + 6 <= textLen; ++i) {
        RipAccess acc{};
        if (!DecodeRipAccessAt(code, i, textLen, textVAddr, acc)) continue;
        if (acc.width != 8 && acc.width != 4) continue;

        uint64_t key = (acc.width == 8) ? acc.targetRva : (acc.targetRva - 8);
        auto it = tarrayMap.find(key);
        if (it == tarrayMap.end()) continue;

        if (!it->second.nearGNamesString && isNearAny(acc.codeRva, gNamesStringRefs, 0x350)) {
            it->second.nearGNamesString = true;
        }
        if (!it->second.nearGObjectsString && isNearAny(acc.codeRva, gObjStringRefs, 0x350)) {
            it->second.nearGObjectsString = true;
        }
    }

    report.tarrayCandidates.reserve(tarrayMap.size());
    for (const auto& kv : tarrayMap) {
        report.tarrayCandidates.push_back(kv.second);
    }

    // Sortowanie: najpierw najwyzsza liczba trafien (w UE3 GNames i GObjObjects sa w scislym TOP)
    std::sort(report.tarrayCandidates.begin(), report.tarrayCandidates.end(),
              [](const TArrayCandidate& a, const TArrayCandidate& b) {
                  uint64_t scoreA = a.hitCount + (a.nearGNamesString ? 50 : 0) + (a.nearGObjectsString ? 50 : 0);
                  uint64_t scoreB = b.hitCount + (b.nearGNamesString ? 50 : 0) + (b.nearGObjectsString ? 50 : 0);
                  if (scoreA != scoreB) return scoreA > scoreB;
                  return a.dataRva < b.dataRva;
              });

    // Wybor najlepszych wstepnych typow statycznych (do weryfikacji runtime w Dumperze)
    for (const auto& c : report.tarrayCandidates) {
        if (report.bestGNamesRva == 0 && c.nearGNamesString && !c.nearGObjectsString) {
            report.bestGNamesRva = c.dataRva;
        }
        if (report.bestGObjectsRva == 0 && c.nearGObjectsString && c.dataRva != report.bestGNamesRva) {
            report.bestGObjectsRva = c.dataRva;
        }
    }
    if (report.bestGNamesRva == 0 && !report.tarrayCandidates.empty()) {
        report.bestGNamesRva = report.tarrayCandidates[0].dataRva;
    }
    if (report.bestGObjectsRva == 0 && report.tarrayCandidates.size() >= 2) {
        for (const auto& c : report.tarrayCandidates) {
            if (c.dataRva != report.bestGNamesRva) {
                report.bestGObjectsRva = c.dataRva;
                break;
            }
        }
    }

    // 5. Kandydaci na UObject::ProcessEvent
    //    a) Dokladna unikalna sygnatura Outlast 2 (Red Barrels UE3 x64 / MSVC 2012, vtable[68]):
    //       40 55 41 54 41 55 41 56 41 57 48 81 EC C0 00 00 00 48 8D 6C 24 30 48 C7 85 80 00 00 00 FE FF FF FF
    static const uint8_t kO2PeSig[] = {
        0x40, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00,
        0x48, 0x8D, 0x6C, 0x24, 0x30,
        0x48, 0xC7, 0x85, 0x80, 0x00, 0x00, 0x00, 0xFE, 0xFF, 0xFF, 0xFF
    };
    const char* kO2PeMask = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    if (uintptr_t hit = PatternScanRange(code, textLen, kO2PeSig, kO2PeMask)) {
        uint64_t rva = textVAddr + static_cast<uint64_t>(hit - reinterpret_cast<uintptr_t>(code));
        report.processEventCandidates.push_back({ rva, "Dokladny prolog Outlast 2 UObject::ProcessEvent (vtable[68])" });
        report.bestProcessEventRva = rva;
    }

    //    b) Fallback ogolniejszy (inne buildy Outlast 2 / Outlast 1):
    static const uint8_t kRbPeSig[] = {
        0x40, 0x55, 0x41, 0x55, 0x41, 0x56,
        0x48, 0x81, 0xEC, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x8D, 0x6C, 0x24
    };
    const char* kRbPeMask = "xxxxxxxxx????xxxx";
    if (report.bestProcessEventRva == 0) {
        if (uintptr_t hit = PatternScanRange(code, textLen, kRbPeSig, kRbPeMask)) {
            uint64_t rva = textVAddr + static_cast<uint64_t>(hit - reinterpret_cast<uintptr_t>(code));
            report.processEventCandidates.push_back({ rva, "Prolog RedBarrels UE3 (fallback)" });
            report.bestProcessEventRva = rva;
        }
    }

    //    b) Funkcje zawierajace XREF do stringow ProcessEvent / Function %s.%s
    for (uint64_t ref : peStringRefs) {
        uint64_t fnStart = FindFunctionStartNear(code, textLen, textVAddr, ref);
        if (fnStart != 0) {
            bool dup = false;
            for (const auto& c : report.processEventCandidates) {
                if (c.funcRva == fnStart) { dup = true; break; }
            }
            if (!dup) {
                report.processEventCandidates.push_back({ fnStart, "XREF do stringa diagnostycznego ProcessEvent/Function" });
                if (report.bestProcessEventRva == 0) report.bestProcessEventRva = fnStart;
            }
        }
    }

    // Ograniczenie listy kandydatow TArray do TOP 25 dla czytelnosci raportu
    if (report.tarrayCandidates.size() > 25) {
        report.tarrayCandidates.resize(25);
    }

    (void)RvaToBufferOffset;
    return report;
}

} // namespace o2coop
