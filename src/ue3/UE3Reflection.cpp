#include "UE3Reflection.hpp"
#include "../common/Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace o2coop::ue3 {

FStringView::FStringView(const std::string& utf8) {
    if (!utf8.empty()) {
        int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (needed > 0) {
            storage.resize(static_cast<size_t>(needed));
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), storage.data(), needed);
        }
    }
    ue.Data  = storage.empty() ? const_cast<wchar_t*>(L"") : storage.data();
    ue.Count = static_cast<int32_t>(storage.size()) + 1;
    ue.Max   = ue.Count;
}

namespace {

bool IsValidUserPtr(const void* p) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    return addr >= 0x10000ULL && addr <= 0x00007FFFFFFFFFFFULL;
}

bool CheckMemoryReadable(const void* ptr, size_t len) {
    if (!IsValidUserPtr(ptr)) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t end   = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + len) <= end;
}

std::string ReadEntryTextFast(const void* entry, int textOff, bool isWide) {
    if (!IsValidUserPtr(entry) || textOff < 0) return {};
    const uint8_t* p = reinterpret_cast<const uint8_t*>(entry) + textOff;

    std::string out;
    out.reserve(64);
    if (!isWide) {
        for (size_t i = 0; i < 256; ++i) {
            char c = static_cast<char>(p[i]);
            if (c == '\0') break;
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) return {};
            out.push_back(c);
        }
    } else {
        const auto* wp = reinterpret_cast<const wchar_t*>(p);
        for (size_t i = 0; i < 256; ++i) {
            wchar_t wc = wp[i];
            if (wc == L'\0') break;
            if (wc < 0x20 || wc > 0x7E) return {};
            out.push_back(static_cast<char>(wc));
        }
    }
    return out;
}

// Czy wpis z GNames moze byc ostatnim czlonem nazwy obiektu: "Foo" pasuje do "Foo" oraz do "Foo_12"
// (UE3 trzyma koncowke _12 osobno, w FName::Number). Porownuje w miejscu, bez tworzenia napisow.
bool EntryFitsLeaf(const void* entry, int textOff, bool isWide, std::string_view leaf) {
    if (!IsValidUserPtr(entry) || textOff < 0) return false;
    const auto* p  = reinterpret_cast<const uint8_t*>(entry) + textOff;
    const auto* wp = reinterpret_cast<const wchar_t*>(p);
    size_t len = 0;
    for (;; ++len) {
        const uint32_t c = isWide ? static_cast<uint32_t>(wp[len]) : p[len];
        if (c == 0) break;
        if (len >= leaf.size() || c != static_cast<unsigned char>(leaf[len])) return false;
    }
    if (len == leaf.size()) return len > 0;
    if (len == 0 || leaf[len] != '_' || len + 1 == leaf.size()) return false;
    return leaf.find_first_not_of("0123456789", len + 1) == std::string_view::npos;
}

std::string ReadEntryText(const void* entry, int textOff, bool isWide) {
    if (!entry || textOff < 0) return {};
    const uint8_t* p = reinterpret_cast<const uint8_t*>(entry) + textOff;
    if (!CheckMemoryReadable(p, isWide ? 4 : 2)) return {};
    return ReadEntryTextFast(entry, textOff, isWide);
}

} // namespace

Reflection& Reflection::Get() {
    static Reflection instance;
    return instance;
}

bool Reflection::IsReadablePtr(const void* ptr, size_t len) const {
    return CheckMemoryReadable(ptr, len);
}

bool Reflection::ValidateGNamesCandidate(TArray<void*>* cand, int& outTextOff, bool& outIsWide) const {
    if (!CheckMemoryReadable(cand, sizeof(TArray<void*>))) return false;
    if (!CheckMemoryReadable(cand->Data, sizeof(void*) * 4)) return false;
    if (cand->Count < 4 || cand->Count > 5000000 || cand->Max < cand->Count) return false;

    void* entry0 = cand->Data[0];
    if (!CheckMemoryReadable(entry0, 0x30)) return false;

    // W UE3 indeks 0 w GNames to ZAWSZE "None"
    for (int off = 0x08; off <= 0x28; off += 2) {
        if (ReadEntryText(entry0, off, false) == "None") {
            // Weryfikujemy co najmniej jeszcze jeden poprawny wpis
            int validExtra = 0;
            int lim = std::min(cand->Count, 64);
            for (int i = 1; i < lim; ++i) {
                if (!cand->Data[i]) continue;
                std::string s = ReadEntryText(cand->Data[i], off, false);
                if (!s.empty() && s.size() <= 128) validExtra++;
            }
            if (validExtra >= 2) {
                outTextOff = off;
                outIsWide  = false;
                return true;
            }
        }
        if (ReadEntryText(entry0, off, true) == "None") {
            int validExtra = 0;
            int lim = std::min(cand->Count, 64);
            for (int i = 1; i < lim; ++i) {
                if (!cand->Data[i]) continue;
                std::string s = ReadEntryText(cand->Data[i], off, true);
                if (!s.empty() && s.size() <= 128) validExtra++;
            }
            if (validExtra >= 2) {
                outTextOff = off;
                outIsWide  = true;
                return true;
            }
        }
    }
    return false;
}

bool Reflection::ValidateGObjectsCandidate(TArray<UObject*>* cand, int& outObjIndexOff,
                                           int& outObjOuterOff, int& outObjNameOff, int& outObjClassOff) const {
    if (!m_gNames || m_layout.nameEntryTextOff < 0) return false;
    if (!CheckMemoryReadable(cand, sizeof(TArray<UObject*>))) return false;
    if (!CheckMemoryReadable(cand->Data, sizeof(UObject*) * 4)) return false;
    if (cand->Count < 4 || cand->Count > 10000000 || cand->Max < cand->Count) return false;

    int32_t idxObject = FindNameIndex("Object");
    int32_t idxClass  = FindNameIndex("Class");
    int32_t idxCore   = FindNameIndex("Core");
    if (idxObject < 0 || idxClass < 0 || idxCore < 0) return false;

    const int scanLimit = std::min(cand->Count, 6000);

    // Szybki pre-filtr: zbieramy poprawne wskazniki UObject* RAZ (zamiast wywolywac VirtualQuery w potrojnej petli!).
    // W zywej pamieci Outlast2.exe kazdy UObject ma na +0x00 vtable w module gry (jesli m_moduleBase != 0).
    std::vector<std::pair<int, UObject*>> validObjs;
    validObjs.reserve(static_cast<size_t>(scanLimit));
    int vtableChecked = 0;
    int vtableInModule = 0;

    for (int i = 0; i < scanLimit; ++i) {
        UObject* obj = cand->Data[i];
        if (!obj) continue;
        if (!CheckMemoryReadable(obj, 0x80)) {
            // Jesli pierwsze kilka niepustych wpisow nie jest czytelnymi wskaznikami obiektow, odrzucamy tablice natychmiast
            if (validObjs.empty() && i > 16) return false;
            continue;
        }
        if (m_moduleBase != 0 && vtableChecked < 32) {
            uintptr_t vt = 0;
            std::memcpy(&vt, obj, sizeof(uintptr_t));
            vtableChecked++;
            if (vt >= m_moduleBase && vt < m_moduleBase + m_moduleSize) {
                vtableInModule++;
            }
            if (vtableChecked == 16 && vtableInModule < 8) {
                return false; // To nie jest tablica obiektow z vtable (odrzucenie w <0.1 ms)
            }
        }
        validObjs.emplace_back(i, obj);
    }

    if (validObjs.size() < 4) return false;

    // Szukamy offsetu FName (Name) oraz UClass* (Class) i UObject* (Outer) korzystajac z niezmiennika UE3:
    // Class Core.Class -> Name == "Class", Class == self (Class->Class == Class), Outer->Name == "Core".
    for (int nameOff = 0x20; nameOff <= 0x70; nameOff += 4) {
        const int outerCandidates[] = { nameOff - 8, nameOff - 16, nameOff + 16 };
        const int classCandidates[] = { nameOff + 8, nameOff + 16, nameOff - 8 };

        for (int outerOff : outerCandidates) {
            if (outerOff < 0x08) continue;
            for (int classOff : classCandidates) {
                if (classOff < 0x08 || classOff == outerOff || classOff == nameOff) continue;

                UObject* foundClassClass  = nullptr;
                UObject* foundClassObject = nullptr;

                for (const auto& [idx, obj] : validObjs) {
                    (void)idx;
                    FName fn{};
                    std::memcpy(&fn, reinterpret_cast<const uint8_t*>(obj) + nameOff, sizeof(FName));
                    if (fn.Number != 0) continue;

                    if (fn.Index == idxClass) {
                        UObject* clsPtr = nullptr;
                        UObject* outPtr = nullptr;
                        std::memcpy(&clsPtr, reinterpret_cast<const uint8_t*>(obj) + classOff, sizeof(UObject*));
                        std::memcpy(&outPtr, reinterpret_cast<const uint8_t*>(obj) + outerOff, sizeof(UObject*));

                        if (clsPtr == obj && IsValidUserPtr(outPtr) && CheckMemoryReadable(outPtr, static_cast<size_t>(nameOff + 8))) {
                            FName outFn{};
                            std::memcpy(&outFn, reinterpret_cast<const uint8_t*>(outPtr) + nameOff, sizeof(FName));
                            if (outFn.Index == idxCore) {
                                foundClassClass = obj;
                                break;
                            }
                        }
                    }
                }

                if (!foundClassClass) continue;

                for (const auto& [idx, obj] : validObjs) {
                    (void)idx;
                    FName fn{};
                    std::memcpy(&fn, reinterpret_cast<const uint8_t*>(obj) + nameOff, sizeof(FName));
                    if (fn.Index == idxObject && fn.Number == 0) {
                        UObject* clsPtr = nullptr;
                        UObject* outPtr = nullptr;
                        std::memcpy(&clsPtr, reinterpret_cast<const uint8_t*>(obj) + classOff, sizeof(UObject*));
                        std::memcpy(&outPtr, reinterpret_cast<const uint8_t*>(obj) + outerOff, sizeof(UObject*));
                        if (clsPtr == foundClassClass && IsValidUserPtr(outPtr) && CheckMemoryReadable(outPtr, static_cast<size_t>(nameOff + 8))) {
                            FName outFn{};
                            std::memcpy(&outFn, reinterpret_cast<const uint8_t*>(outPtr) + nameOff, sizeof(FName));
                            if (outFn.Index == idxCore) {
                                foundClassObject = obj;
                                break;
                            }
                        }
                    }
                }

                if (foundClassClass && foundClassObject) {
                    outObjNameOff  = nameOff;
                    outObjOuterOff = outerOff;
                    outObjClassOff = classOff;

                    outObjIndexOff = -1;
                    for (int idxOff = 0x08; idxOff <= 0x60; idxOff += 4) {
                        if (idxOff == nameOff || idxOff == outerOff || idxOff == classOff) continue;
                        int matched = 0, tested = 0;
                        for (const auto& [origIdx, obj] : validObjs) {
                            if (tested >= 25) break;
                            int32_t v = -1;
                            std::memcpy(&v, reinterpret_cast<const uint8_t*>(obj) + idxOff, 4);
                            tested++;
                            if (v == origIdx) matched++;
                        }
                        if (tested >= 4 && matched == tested) {
                            outObjIndexOff = idxOff;
                            break;
                        }
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

bool Reflection::InitializeLive(const DiscoveryOverrides& overrides) {
    m_ready = false;
    m_layout = {};
    ClearCache();

    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    MODULEINFO mi{};
    if (!GetModuleInformation(GetCurrentProcess(), mod, &mi, sizeof(mi))) return false;

    m_moduleBase = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
    m_moduleSize = mi.SizeOfImage;

    O2_LOG_INFO("UE3Reflection: skanowanie PE64 modulu bazowego 0x%llX (rozmiar 0x%zX)...",
                static_cast<unsigned long long>(m_moduleBase), m_moduleSize);

    m_scanReport = ScanUE3PE64(reinterpret_cast<const uint8_t*>(m_moduleBase), m_moduleSize, true);
    if (!m_scanReport.validPE) {
        O2_LOG_ERROR("UE3Reflection: nieprawidlowy naglowek PE64!");
        return false;
    }

    // Budujemy liste kandydatow (reczne override'y maja najwyzszy priorytet)
    std::vector<uint64_t> gNamesCandidates;
    if (overrides.gNamesRva) gNamesCandidates.push_back(overrides.gNamesRva);
    if (m_scanReport.bestGNamesRva) gNamesCandidates.push_back(m_scanReport.bestGNamesRva);
    for (const auto& c : m_scanReport.tarrayCandidates) gNamesCandidates.push_back(c.dataRva);

    std::vector<uint64_t> gObjCandidates;
    if (overrides.gObjectsRva) gObjCandidates.push_back(overrides.gObjectsRva);
    if (m_scanReport.bestGObjectsRva) gObjCandidates.push_back(m_scanReport.bestGObjectsRva);
    for (const auto& c : m_scanReport.tarrayCandidates) gObjCandidates.push_back(c.dataRva);

    // 1. Walidacja GNames w zywej pamieci (czekamy max 15s jesli gra jeszcze startuje)
    for (int waitAttempt = 0; waitAttempt < 150 && !m_gNames; ++waitAttempt) {
        for (uint64_t rva : gNamesCandidates) {
            auto* ptr = reinterpret_cast<TArray<void*>*>(m_moduleBase + rva);
            int textOff = -1;
            bool isWide = false;
            if (ValidateGNamesCandidate(ptr, textOff, isWide)) {
                m_gNames = ptr;
                m_layout.nameEntryTextOff = textOff;
                m_layout.nameEntryIsWide  = isWide;
                O2_LOG_INFO("UE3Reflection: ZWALIDOWANO GNames @ exe+0x%llX (Count=%d, textOff=0x%X, wide=%d)",
                            static_cast<unsigned long long>(rva), ptr->Count, textOff, isWide ? 1 : 0);
                break;
            }
        }
        if (!m_gNames) Sleep(100);
    }

    if (!m_gNames) {
        O2_LOG_ERROR("UE3Reflection: nie znaleziono poprawnej tablicy GNames wsrod %zu kandydatow!",
                     gNamesCandidates.size());
        return false;
    }

    // 2. Walidacja GObjObjects w zywej pamieci
    for (int waitAttempt = 0; waitAttempt < 150 && !m_gObjects; ++waitAttempt) {
        for (uint64_t rva : gObjCandidates) {
            auto* ptr = reinterpret_cast<TArray<UObject*>*>(m_moduleBase + rva);
            if (reinterpret_cast<uintptr_t>(ptr) == reinterpret_cast<uintptr_t>(m_gNames)) continue;

            int idxOff = -1, outerOff = -1, nameOff = -1, classOff = -1;
            if (ValidateGObjectsCandidate(ptr, idxOff, outerOff, nameOff, classOff)) {
                m_gObjects           = ptr;
                m_layout.objIndexOff = idxOff;
                m_layout.objOuterOff = outerOff;
                m_layout.objNameOff  = nameOff;
                m_layout.objClassOff = classOff;
                O2_LOG_INFO("UE3Reflection: ZWALIDOWANO GObjects @ exe+0x%llX (Count=%d, Idx=0x%X, Outer=0x%X, Name=0x%X, Class=0x%X)",
                            static_cast<unsigned long long>(rva), ptr->Count, idxOff, outerOff, nameOff, classOff);
                break;
            }
        }
        if (!m_gObjects) Sleep(100);
    }

    if (!m_gObjects) {
        O2_LOG_ERROR("UE3Reflection: nie znaleziono poprawnej tablicy GObjObjects!");
        return false;
    }

    // 3. ProcessEvent (override albo skaner)
    if (overrides.processEventRva) {
        m_processEventAddr = m_moduleBase + overrides.processEventRva;
    } else if (m_scanReport.bestProcessEventRva) {
        m_processEventAddr = m_moduleBase + m_scanReport.bestProcessEventRva;
    }

    if (!ResolveFullLayout()) {
        O2_LOG_WARN("UE3Reflection: czesciowe rozwiazanie layoutu (sprawdz Summary_Offsets.txt)");
    }

    DetectProcessEventVtableIndex();
    m_ready = true;
    return m_layout.resolved;
}

bool Reflection::InitializeFromTables(TArray<void*>* gNames, TArray<UObject*>* gObjects,
                                      uintptr_t processEventAddr, uintptr_t moduleBase) {
    m_ready            = false;
    m_layout           = {};
    m_moduleBase       = moduleBase;
    m_processEventAddr = processEventAddr;
    m_gNames           = nullptr;
    m_gObjects         = nullptr;
    ClearCache();

    int textOff = -1;
    bool isWide = false;
    if (!ValidateGNamesCandidate(gNames, textOff, isWide)) return false;
    m_gNames                  = gNames;
    m_layout.nameEntryTextOff = textOff;
    m_layout.nameEntryIsWide  = isWide;

    int idxOff = -1, outerOff = -1, nameOff = -1, classOff = -1;
    if (!ValidateGObjectsCandidate(gObjects, idxOff, outerOff, nameOff, classOff)) return false;
    m_gObjects           = gObjects;
    m_layout.objIndexOff = idxOff;
    m_layout.objOuterOff = outerOff;
    m_layout.objNameOff  = nameOff;
    m_layout.objClassOff = classOff;

    bool ok = ResolveFullLayout();
    DetectProcessEventVtableIndex();
    m_ready = true;
    return ok;
}

bool Reflection::ResolveFullLayout() {
    UObject* clsObject = FindClass("Class Core.Object");
    UObject* clsField  = FindClass("Class Core.Field");
    UObject* clsStruct = FindClass("Class Core.Struct");
    UObject* clsClass  = FindClass("Class Core.Class");

    if (!clsObject || !clsField || !clsStruct || !clsClass) {
        O2_LOG_ERROR("UE3Reflection: brak bazowych klas Core (Object=%p Field=%p Struct=%p Class=%p)",
                     clsObject, clsField, clsStruct, clsClass);
        return false;
    }

    // 1. UStruct::SuperField (Field->SuperField == Object, Struct->SuperField == Field, Object->SuperField == nullptr)
    for (int off = m_layout.objClassOff + 8; off <= 0xB8; off += 8) {
        UObject* supField  = nullptr;
        UObject* supStruct = nullptr;
        UObject* supObject = nullptr;
        if (!ReadAt(clsField, off, supField) || !ReadAt(clsStruct, off, supStruct) || !ReadAt(clsObject, off, supObject)) {
            continue;
        }
        if (supField == clsObject && supStruct == clsField && supObject == nullptr) {
            m_layout.structSuperOff = off;
            break;
        }
    }

    if (m_layout.structSuperOff < 0) {
        O2_LOG_ERROR("UE3Reflection: nie udalo sie wykryc UStruct::SuperField");
        return false;
    }

    // 2. UStruct::Children oraz UField::Next
    //    Sprawdzamy obiekt o znanych polach: ScriptStruct Core.Object.Vector lub Class Core.Object
    UObject* vecStruct = FindObjectByFullName("ScriptStruct Core.Object.Vector");
    UObject* probeStruct = vecStruct ? vecStruct : clsObject;

    for (int childOff = m_layout.structSuperOff + 8; childOff <= 0xC8; childOff += 8) {
        UObject* firstChild = nullptr;
        if (!ReadAt(probeStruct, childOff, firstChild) || !IsReadablePtr(firstChild, 0x70)) continue;
        if (GetOuter(firstChild) != probeStruct) continue;

        for (int nextOff = m_layout.objClassOff + 8; nextOff <= 0x90; nextOff += 8) {
            if (nextOff == m_layout.structSuperOff) continue;
            int chainLen = 0;
            UObject* cur = firstChild;
            while (cur && chainLen < 64 && IsReadablePtr(cur, static_cast<size_t>(nextOff + 8))) {
                if (GetOuter(cur) != probeStruct) { chainLen = -1; break; }
                chainLen++;
                UObject* nxt = nullptr;
                if (!ReadAt(cur, nextOff, nxt)) break;
                if (nxt == cur) { chainLen = -1; break; } // petla
                cur = nxt;
            }
            if (chainLen >= 3) {
                m_layout.structChildOff = childOff;
                m_layout.fieldNextOff   = nextOff;
                break;
            }
        }
        if (m_layout.structChildOff >= 0) break;
    }

    // 3. UStruct::PropertySize (rozmiar obiektu: Object < Struct, oraz dla Vector == 12)
    for (int szOff = m_layout.structChildOff + 4; szOff <= 0xD8; szOff += 4) {
        int32_t szObj = 0, szField = 0, szStruct = 0;
        if (!ReadAt(clsObject, szOff, szObj) || !ReadAt(clsField, szOff, szField) || !ReadAt(clsStruct, szOff, szStruct)) {
            continue;
        }
        bool sizesPlausible = (szObj >= 0x40 && szObj <= 0x90 && szField >= szObj && szField <= szObj + 0x20 && szStruct > szField);
        if (!sizesPlausible) continue;

        if (vecStruct) {
            int32_t szVec = 0;
            if (!ReadAt(vecStruct, szOff, szVec) || szVec != 12) continue;
        }
        m_layout.structSizeOff = szOff;
        break;
    }

    // 4. UProperty: ArrayDim, ElementSize, PropertyFlags, Offset
    //    Najczystsza sonda w UE3: ScriptStruct Core.Object.Vector -> X (off=0), Y (off=4), Z (off=8)
    if (vecStruct && m_layout.structChildOff >= 0 && m_layout.fieldNextOff >= 0) {
        UObject* propX = FindProperty(vecStruct, "X");
        UObject* propY = FindProperty(vecStruct, "Y");
        UObject* propZ = FindProperty(vecStruct, "Z");

        if (propX && propY && propZ) {
            // Offset w strukturze: X=0, Y=4, Z=8
            for (int off = m_layout.fieldNextOff + 8; off <= 0xD0; off += 4) {
                int32_t vx = -1, vy = -1, vz = -1;
                if (ReadAt(propX, off, vx) && ReadAt(propY, off, vy) && ReadAt(propZ, off, vz)) {
                    if (vx == 0 && vy == 4 && vz == 8) {
                        m_layout.propOffsetOff = off;
                        break;
                    }
                }
            }
            // ArrayDim (1) i ElementSize (4 dla FloatProperty) leza obok siebie przed PropertyFlags
            for (int off = m_layout.fieldNextOff + 8; off <= 0xB0; off += 4) {
                int32_t dX = 0, eX = 0, dY = 0, eY = 0;
                if (ReadAt(propX, off, dX) && ReadAt(propX, off + 4, eX) &&
                    ReadAt(propY, off, dY) && ReadAt(propY, off + 4, eY)) {
                    if (dX == 1 && eX == 4 && dY == 1 && eY == 4) {
                        m_layout.propArrayDimOff = off;
                        m_layout.propElemSizeOff = off + 4;
                        m_layout.propFlagsOff    = off + 8;
                        break;
                    }
                }
            }
        }
    }

    // 5. UBoolProperty::BitMask, UObjectProperty::PropertyClass, UStructProperty::Struct, UArrayProperty::Inner
    if (m_layout.propOffsetOff >= 0) {
        // Skanujemy GObjects w poszukiwaniu przykladowych wlasciwosci kazdego typu
        int limit = std::min(m_gObjects->Count, 60000);
        UObject* sampleBool   = nullptr;
        UObject* sampleObjP   = nullptr;
        UObject* sampleStruct = nullptr;
        UObject* sampleArr    = nullptr;

        for (int i = 0; i < limit; ++i) {
            UObject* o = m_gObjects->Data[i];
            if (!IsReadablePtr(o, 0xD0)) continue;
            std::string cn = GetObjectClassName(o);
            if (!sampleBool   && cn == "BoolProperty")   sampleBool = o;
            if (!sampleObjP   && cn == "ObjectProperty") sampleObjP = o;
            if (!sampleStruct && cn == "StructProperty") sampleStruct = o;
            if (!sampleArr    && cn == "ArrayProperty")  sampleArr = o;
            if (sampleBool && sampleObjP && sampleStruct && sampleArr) break;
        }

        if (sampleBool) {
            // Szukamy pola o wartosci potegi dwojki (BitMask: 1, 2, 4, ..., 0x80000000) po propOffsetOff
            for (int off = m_layout.propOffsetOff + 4; off <= 0xE0; off += 4) {
                uint32_t v = 0;
                if (ReadAt(sampleBool, off, v) && v != 0 && (v & (v - 1)) == 0) {
                    // Wykluczamy pola mogace byc 1 (np. ArrayDim) - szukamy za propOffsetOff
                    m_layout.boolBitMaskOff = off;
                    break;
                }
            }
        }

        if (sampleObjP) {
            for (int off = ((m_layout.propOffsetOff + 7) & ~7); off <= 0xE0; off += 8) {
                UObject* ptr = nullptr;
                if (ReadAt(sampleObjP, off, ptr) && IsReadablePtr(ptr, 0x70) && GetObjectClassName(ptr) == "Class") {
                    m_layout.objPropClassOff = off;
                    break;
                }
            }
        }

        if (sampleStruct) {
            for (int off = ((m_layout.propOffsetOff + 7) & ~7); off <= 0xE0; off += 8) {
                UObject* ptr = nullptr;
                if (ReadAt(sampleStruct, off, ptr) && IsReadablePtr(ptr, 0x70) && GetObjectClassName(ptr) == "ScriptStruct") {
                    m_layout.structPropStructOff = off;
                    break;
                }
            }
        }

        if (sampleArr) {
            for (int off = ((m_layout.propOffsetOff + 7) & ~7); off <= 0xE0; off += 8) {
                UObject* ptr = nullptr;
                if (ReadAt(sampleArr, off, ptr) && IsReadablePtr(ptr, 0x70) && GetOuter(ptr) == sampleArr) {
                    m_layout.arrayPropInnerOff = off;
                    break;
                }
            }
        }
    }

    // 6. UFunction::ParmsSize (porownanie sumarycznego rozmiaru parametrow UFunction)
    if (m_layout.structSizeOff >= 0 && m_layout.propOffsetOff >= 0 && m_layout.propElemSizeOff >= 0) {
        struct FnProbe { UObject* fn; uint16_t expectedSize; };
        std::vector<FnProbe> probes;
        int limit = std::min(m_gObjects->Count, 50000);
        for (int i = 0; i < limit && probes.size() < 12; ++i) {
            UObject* o = m_gObjects->Data[i];
            if (!IsReadablePtr(o, 0x110)) continue;
            if (GetObjectClassName(o) != "Function") continue;
            uint16_t maxEnd = 0;
            for (UObject* c = GetChildren(o); c; c = GetFieldNext(c)) {
                int32_t pOff = GetPropertyOffset(c);
                int32_t pSz  = GetPropertyElementSize(c);
                int32_t pDim = std::max(1, GetPropertyArrayDim(c));
                if (pOff >= 0 && pSz > 0 && pOff < 1024) {
                    uint16_t end = static_cast<uint16_t>(pOff + pSz * pDim);
                    if (end > maxEnd) maxEnd = end;
                }
            }
            if (maxEnd >= 4) probes.push_back({ o, maxEnd });
        }

        if (!probes.empty()) {
            // Zaczynamy po UStruct::MinAlignment (structSizeOff + 4), aby uniknac kolizji z MinAlignment == 4
            for (int off = m_layout.structSizeOff + 8; off <= 0x120; off += 2) {
                int matches = 0;
                for (const auto& pr : probes) {
                    uint16_t val = 0;
                    if (ReadAt(pr.fn, off, val) && val == pr.expectedSize) matches++;
                }
                if (matches == static_cast<int>(probes.size())) {
                    m_layout.funcParmsSizeOff = off;
                    break;
                }
            }
        }
    }

    m_layout.resolved = (m_layout.objNameOff >= 0 &&
                         m_layout.objClassOff >= 0 &&
                         m_layout.objOuterOff >= 0 &&
                         m_layout.structSuperOff >= 0 &&
                         m_layout.structChildOff >= 0 &&
                         m_layout.fieldNextOff >= 0 &&
                         m_layout.propOffsetOff >= 0);

    O2_LOG_INFO("UE3Reflection: layout resolved=%d | Super=0x%X Child=0x%X Next=0x%X Size=0x%X PropOff=0x%X ElemSz=0x%X BoolMask=0x%X ParmsSz=0x%X",
                m_layout.resolved ? 1 : 0,
                m_layout.structSuperOff, m_layout.structChildOff, m_layout.fieldNextOff,
                m_layout.structSizeOff, m_layout.propOffsetOff, m_layout.propElemSizeOff,
                m_layout.boolBitMaskOff, m_layout.funcParmsSizeOff);

    return m_layout.resolved;
}

void Reflection::DetectProcessEventVtableIndex() {
    UObject* clsObject = FindClass("Class Core.Object");
    if (!clsObject || !IsReadablePtr(clsObject, sizeof(void*))) return;

    void** vtbl = nullptr;
    std::memcpy(&vtbl, clsObject, sizeof(void*));
    if (!IsReadablePtr(vtbl, sizeof(void*) * 90)) return;

    // Jesli znamy ProcessEventAddr ze skanera/override, znajdzmy jego dokladny indeks w vtable
    if (m_processEventAddr != 0) {
        for (int idx = 0; idx < 110; ++idx) {
            if (reinterpret_cast<uintptr_t>(vtbl[idx]) == m_processEventAddr) {
                m_layout.processEventVtableIndex = idx;
                O2_LOG_INFO("UE3Reflection: potwierdzono ProcessEvent w vtable UObject[%d] = 0x%llX",
                            idx, static_cast<unsigned long long>(m_processEventAddr));
                return;
            }
        }
    }

    // Fallback 1: sprawdzenie wzorca UE3 ProcessDelegate -> call [reg + slot*8]
    // W kazdym buildzie UE3 vtable[PE+1] (ProcessDelegate) wywoluje bezposrednio vtable[PE] (ProcessEvent)!
    if (m_processEventAddr == 0) {
        for (int idx = 58; idx <= 75; ++idx) {
            const auto* nextFn = reinterpret_cast<const uint8_t*>(vtbl[idx + 1]);
            if (!IsReadablePtr(nextFn, 0xC0)) continue;
            uint32_t targetDisp = static_cast<uint32_t>(idx * 8);
            for (size_t i = 0; i + 6 <= 0xB0; ++i) {
                if (nextFn[i] == 0xFF && (nextFn[i + 1] >= 0x90 && nextFn[i + 1] <= 0x97)) {
                    uint32_t disp = 0;
                    std::memcpy(&disp, nextFn + i + 2, 4);
                    if (disp == targetDisp) {
                        m_processEventAddr = reinterpret_cast<uintptr_t>(vtbl[idx]);
                        m_layout.processEventVtableIndex = idx;
                        O2_LOG_INFO("UE3Reflection: wykryto ProcessEvent przez ProcessDelegate->vtable[%d] = 0x%llX",
                                    idx, static_cast<unsigned long long>(m_processEventAddr));
                        return;
                    }
                }
            }
        }
    }

    // Fallback 2: dopasowanie z listy kandydatow skanera
    for (int idx = 50; idx <= 80; ++idx) {
        uintptr_t fnAddr = reinterpret_cast<uintptr_t>(vtbl[idx]);
        if (m_moduleBase && fnAddr > m_moduleBase) {
            uint64_t rva = fnAddr - m_moduleBase;
            for (const auto& c : m_scanReport.processEventCandidates) {
                if (c.funcRva == rva) {
                    m_processEventAddr = fnAddr;
                    m_layout.processEventVtableIndex = idx;
                    O2_LOG_INFO("UE3Reflection: dopasowano ProcessEvent przez vtable[%d] = exe+0x%llX",
                                idx, static_cast<unsigned long long>(rva));
                    return;
                }
            }
        }
    }
}

std::string Reflection::GetNameByIndex(int32_t nameIndex) const {
    if (!m_gNames || !m_gNames->Data || nameIndex < 0 || nameIndex >= m_gNames->Count) return {};
    void* entry = m_gNames->Data[nameIndex];
    if (!entry) return {};
    return ReadEntryTextFast(entry, m_layout.nameEntryTextOff, m_layout.nameEntryIsWide);
}

int32_t Reflection::FindNameIndex(const std::string& name) const {
    if (!m_gNames || !m_gNames->Data) return -1;
    for (int32_t i = 0; i < m_gNames->Count; ++i) {
        if (!m_gNames->Data[i]) continue;
        if (ReadEntryTextFast(m_gNames->Data[i], m_layout.nameEntryTextOff, m_layout.nameEntryIsWide) == name) {
            return i;
        }
    }
    return -1;
}

int32_t Reflection::GetObjectIndex(UObject* obj) const {
    int32_t v = -1;
    ReadAt(obj, m_layout.objIndexOff, v);
    return v;
}

UObject* Reflection::GetOuter(UObject* obj) const {
    UObject* out = nullptr;
    ReadAt(obj, m_layout.objOuterOff, out);
    return out;
}

UObject* Reflection::GetClass(UObject* obj) const {
    UObject* cls = nullptr;
    ReadAt(obj, m_layout.objClassOff, cls);
    return cls;
}

FName Reflection::GetObjectFName(UObject* obj) const {
    FName fn{};
    ReadAt(obj, m_layout.objNameOff, fn);
    return fn;
}

std::string Reflection::GetObjectName(UObject* obj) const {
    FName fn = GetObjectFName(obj);
    std::string base = GetNameByIndex(fn.Index);
    if (fn.Number > 0) {
        base += "_" + std::to_string(fn.Number - 1);
    }
    return base;
}

std::string Reflection::GetObjectClassName(UObject* obj) const {
    UObject* cls = GetClass(obj);
    if (!cls) return {};
    return GetObjectName(cls);
}

std::string Reflection::GetFullName(UObject* obj) const {
    if (!obj) return "None";
    std::string clsName = GetObjectClassName(obj);
    std::string path    = GetObjectName(obj);

    int depth = 0;
    for (UObject* outer = GetOuter(obj); outer && depth < 16; outer = GetOuter(outer), ++depth) {
        path = GetObjectName(outer) + "." + path;
    }
    return clsName.empty() ? path : (clsName + " " + path);
}

UObject* Reflection::GetFieldNext(UObject* fieldObj) const {
    UObject* nxt = nullptr;
    ReadAt(fieldObj, m_layout.fieldNextOff, nxt);
    return nxt;
}

UObject* Reflection::GetSuperField(UObject* structObj) const {
    UObject* sup = nullptr;
    ReadAt(structObj, m_layout.structSuperOff, sup);
    return sup;
}

UObject* Reflection::GetChildren(UObject* structObj) const {
    UObject* ch = nullptr;
    ReadAt(structObj, m_layout.structChildOff, ch);
    return ch;
}

int32_t Reflection::GetStructSize(UObject* structObj) const {
    int32_t sz = 0;
    ReadAt(structObj, m_layout.structSizeOff, sz);
    return sz;
}

int32_t Reflection::GetPropertyArrayDim(UObject* prop) const {
    int32_t v = 1;
    ReadAt(prop, m_layout.propArrayDimOff, v);
    return v;
}

int32_t Reflection::GetPropertyElementSize(UObject* prop) const {
    int32_t v = 0;
    ReadAt(prop, m_layout.propElemSizeOff, v);
    return v;
}

uint64_t Reflection::GetPropertyFlags(UObject* prop) const {
    uint64_t v = 0;
    ReadAt(prop, m_layout.propFlagsOff, v);
    return v;
}

int32_t Reflection::GetPropertyOffset(UObject* prop) const {
    int32_t v = -1;
    ReadAt(prop, m_layout.propOffsetOff, v);
    return v;
}

uint32_t Reflection::GetBoolPropertyBitMask(UObject* prop) const {
    uint32_t v = 0;
    ReadAt(prop, m_layout.boolBitMaskOff, v);
    return v;
}

UObject* Reflection::GetObjectPropertyClass(UObject* prop) const {
    UObject* v = nullptr;
    ReadAt(prop, m_layout.objPropClassOff, v);
    return v;
}

UObject* Reflection::GetStructPropertyStruct(UObject* prop) const {
    UObject* v = nullptr;
    ReadAt(prop, m_layout.structPropStructOff, v);
    return v;
}

UObject* Reflection::GetArrayPropertyInner(UObject* prop) const {
    UObject* v = nullptr;
    ReadAt(prop, m_layout.arrayPropInnerOff, v);
    return v;
}

uint16_t Reflection::GetFunctionParmsSize(UObject* fn) const {
    if (m_layout.funcParmsSizeOff >= 0) {
        uint16_t v = 0;
        if (ReadAt(fn, m_layout.funcParmsSizeOff, v) && v > 0) return v;
    }
    // Dynamiczne wyliczenie z parametrow UProperty (100% niezalezne od offsetu ParmsSize!)
    uint16_t maxEnd = 0;
    for (UObject* c = GetChildren(fn); c; c = GetFieldNext(c)) {
        std::string cls = GetObjectClassName(c);
        if (cls.find("Property") == std::string::npos) continue;
        int32_t off = GetPropertyOffset(c);
        int32_t sz  = GetPropertyElementSize(c);
        int32_t dim = std::max(1, GetPropertyArrayDim(c));
        if (off >= 0 && sz > 0 && off < 2048) {
            uint16_t end = static_cast<uint16_t>(off + sz * dim);
            if (end > maxEnd) maxEnd = end;
        }
    }
    return static_cast<uint16_t>((maxEnd + 7) & ~7);
}

bool Reflection::ReadBoolProperty(UObject* obj, UObject* boolProp, bool& outVal) const {
    if (!obj || !boolProp) return false;
    int32_t  off  = GetPropertyOffset(boolProp);
    uint32_t mask = GetBoolPropertyBitMask(boolProp);
    if (off < 0 || mask == 0) return false;
    uint32_t word = 0;
    if (!ReadAt(obj, off, word)) return false;
    outVal = (word & mask) != 0;
    return true;
}

bool Reflection::WriteBoolProperty(UObject* obj, UObject* boolProp, bool val) const {
    if (!obj || !boolProp) return false;
    int32_t  off  = GetPropertyOffset(boolProp);
    uint32_t mask = GetBoolPropertyBitMask(boolProp);
    if (off < 0 || mask == 0) return false;
    uint32_t word = 0;
    if (!ReadAt(obj, off, word)) return false;
    if (val) word |= mask;
    else     word &= ~mask;
    return WriteAt(obj, off, word);
}

std::string Reflection::ReadFStringAt(UObject* obj, int offset) const {
    FString fs{};
    if (!ReadAt(obj, offset, fs) || !fs.Data || fs.Count <= 1 || fs.Count > 1024) return {};
    if (!IsReadablePtr(fs.Data, static_cast<size_t>(fs.Count) * sizeof(wchar_t))) return {};
    int wlen = fs.Count - 1;
    while (wlen > 0 && fs.Data[wlen - 1] == L'\0') wlen--;
    if (wlen <= 0) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, fs.Data, wlen, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, fs.Data, wlen, out.data(), needed, nullptr, nullptr);
    return out;
}

void Reflection::ClearCache() {
    m_objectCache.clear();
}

UObject* Reflection::FindObjectByFullName(const std::string& fullName) {
    if (!m_gObjects || !m_gObjects->Data) return nullptr;
    auto it = m_objectCache.find(fullName);
    if (it != m_objectCache.end()) {
        // Zasob poziomu mogl zostac zwolniony razem z mapa i wrocic pod innym adresem.
        UObject* hit = it->second;
        if (m_layout.objIndexOff < 0) return hit;
        if (CheckMemoryReadable(hit, 0x60)) {
            const int32_t idx = GetObjectIndex(hit);
            if (idx >= 0 && idx < m_gObjects->Count && m_gObjects->Data[idx] == hit && GetFullName(hit) == fullName) return hit;
        }
        m_objectCache.erase(it);
    }
    if (!m_gNames || !m_gNames->Data) return nullptr;

    // Pelna nazwa kazdego z ponad 130 tys. obiektow to setki tysiecy napisow. Najpierw odsiewamy po ostatnim czlonie.
    std::string_view leaf(fullName);
    if (const auto cut = leaf.find_last_of('.'); cut != std::string_view::npos) leaf.remove_prefix(cut + 1);
    else if (const auto sp = leaf.find(' '); sp != std::string_view::npos)      leaf.remove_prefix(sp + 1);

    const int32_t nameCount = m_gNames->Count;
    std::vector<uint8_t> fits(static_cast<size_t>(std::max(nameCount, 0)), 0); // 0 = nieznane, 1 = nie, 2 = tak
    for (int32_t i = 0; i < m_gObjects->Count; ++i) {
        UObject* obj = m_gObjects->Data[i];
        if (!obj) continue;
        const int32_t name = GetObjectFName(obj).Index;
        if (name < 0 || name >= nameCount) continue;
        auto& state = fits[static_cast<size_t>(name)];
        if (state == 0)
            state = EntryFitsLeaf(m_gNames->Data[name], m_layout.nameEntryTextOff, m_layout.nameEntryIsWide, leaf) ? 2 : 1;
        if (state == 1) continue;
        if (GetFullName(obj) == fullName) {
            m_objectCache[fullName] = obj;
            return obj;
        }
    }
    return nullptr;
}

UObject* Reflection::FindClass(const std::string& classFullName) {
    return FindObjectByFullName(classFullName);
}

UObject* Reflection::FindFunction(const std::string& funcFullName) {
    return FindObjectByFullName(funcFullName);
}

UObject* Reflection::FindProperty(UObject* structOrClass, const std::string& propName) {
    for (UObject* cur = structOrClass; cur; cur = GetSuperField(cur)) {
        for (UObject* child = GetChildren(cur); child; child = GetFieldNext(child)) {
            if (GetObjectName(child) == propName) {
                return child;
            }
        }
    }
    return nullptr;
}

int Reflection::FindPropertyOffset(UObject* structOrClass, const std::string& propName) {
    UObject* prop = FindProperty(structOrClass, propName);
    if (!prop) return -1;
    return GetPropertyOffset(prop);
}

int Reflection::FindEnumValue(const std::string& enumFullName, const std::string& entryName, int defaultVal) {
    if (!m_layout.resolved || m_layout.fieldNextOff < 0) return defaultVal;
    UObject* enumObj = FindObjectByFullName(enumFullName);
    if (!enumObj || !IsReadablePtr(enumObj, static_cast<size_t>(m_layout.fieldNextOff) + 32)) return defaultVal;

    // W UE3 x64 UEnum dziedziczy po UField i trzyma TArray<FName> Names bezposrednio za UField::Next (+8 bajtow)
    const int candidateOffs[2] = { m_layout.fieldNextOff + 8, m_layout.fieldNextOff + 16 };
    for (int off : candidateOffs) {
        TArray<FName> arr{};
        if (!ReadAt(enumObj, off, arr)) continue;
        if (!arr.Data || arr.Count <= 0 || arr.Count > 256 || arr.Max < arr.Count || arr.Max > 1024) continue;
        if (!IsReadablePtr(arr.Data, static_cast<size_t>(arr.Count) * sizeof(FName))) continue;
        for (int32_t i = 0; i < arr.Count; ++i) {
            std::string n = GetNameByIndex(arr.Data[i].Index);
            if (n == entryName) return i;
        }
    }
    return defaultVal;
}

bool Reflection::IsA(UObject* obj, UObject* targetClass) const {
    if (!obj || !targetClass) return false;
    int guard = 0;
    for (UObject* cls = GetClass(obj); cls && guard < 64; cls = GetSuperField(cls), ++guard) {
        if (cls == targetClass) return true;
    }
    return false;
}

std::vector<UObject*> Reflection::FindInstancesOfClass(UObject* targetClass, bool excludeCDO) const {
    std::vector<UObject*> out;
    if (!m_gObjects || !m_gObjects->Data || !targetClass) return out;

    for (int32_t i = 0; i < m_gObjects->Count; ++i) {
        UObject* obj = m_gObjects->Data[i];
        if (!obj) continue;
        if (!IsA(obj, targetClass)) continue;
        if (excludeCDO) {
            std::string name = GetObjectName(obj);
            if (name.rfind("Default__", 0) == 0) continue;
        }
        out.push_back(obj);
    }
    return out;
}

} // namespace o2coop::ue3
