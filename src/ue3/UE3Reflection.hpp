#pragma once
#include "UE3Types.hpp"
#include "../common/PatternScan.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace o2coop::ue3 {

struct DiscoveryOverrides {
    uint64_t gNamesRva       = 0; // Opcjonalny reczny RVA z pliku INI / IDA / Ghidra
    uint64_t gObjectsRva     = 0;
    uint64_t processEventRva = 0;
};

class Reflection {
public:
    static Reflection& Get();

    // Tryb live w procesie Outlast2.exe: automatycznie skanuje PE64, weryfikuje kandydatow GNames/GObjects w pamieci
    // i rozwiazuje wszystkie offsety refleksji UE3.
    bool InitializeLive(const DiscoveryOverrides& overrides = {});

    // Tryb testowy / manualny: pozwala podpiac zewnetrzne tablice GNames i GObjects (np. w testach jednostkowych)
    bool InitializeFromTables(TArray<void*>* gNames, TArray<UObject*>* gObjects,
                              uintptr_t processEventAddr = 0, uintptr_t moduleBase = 0);

    bool IsReady() const { return m_ready && m_layout.resolved; }
    const UE3Layout& Layout() const { return m_layout; }
    const UE3ScanReport& LastScanReport() const { return m_scanReport; }

    uintptr_t ModuleBase() const { return m_moduleBase; }
    uintptr_t GNamesAddr() const { return reinterpret_cast<uintptr_t>(m_gNames); }
    uintptr_t GObjectsAddr() const { return reinterpret_cast<uintptr_t>(m_gObjects); }
    uintptr_t ProcessEventAddr() const { return m_processEventAddr; }

    TArray<void*>*    GNames() const   { return m_gNames; }
    TArray<UObject*>* GObjects() const { return m_gObjects; }

    // Bezpieczny odczyt nazw i hierarchii UObject
    bool        IsReadablePtr(const void* ptr, size_t len = sizeof(void*)) const;
    std::string GetNameByIndex(int32_t nameIndex) const;
    int32_t     FindNameIndex(const std::string& name) const;

    int32_t     GetObjectIndex(UObject* obj) const;
    UObject*    GetOuter(UObject* obj) const;
    UObject*    GetClass(UObject* obj) const;
    FName       GetObjectFName(UObject* obj) const;
    std::string GetObjectName(UObject* obj) const;
    std::string GetObjectClassName(UObject* obj) const;
    std::string GetFullName(UObject* obj) const;

    // Nawigacja UField / UStruct / UProperty / UFunction
    UObject* GetFieldNext(UObject* fieldObj) const;
    UObject* GetSuperField(UObject* structObj) const;
    UObject* GetChildren(UObject* structObj) const;
    int32_t  GetStructSize(UObject* structObj) const;

    int32_t  GetPropertyArrayDim(UObject* prop) const;
    int32_t  GetPropertyElementSize(UObject* prop) const;
    uint64_t GetPropertyFlags(UObject* prop) const;
    int32_t  GetPropertyOffset(UObject* prop) const;
    uint32_t GetBoolPropertyBitMask(UObject* prop) const;
    UObject* GetObjectPropertyClass(UObject* prop) const;
    UObject* GetStructPropertyStruct(UObject* prop) const;
    UObject* GetArrayPropertyInner(UObject* prop) const;
    uint16_t GetFunctionParmsSize(UObject* fn) const;

    // Wyszukiwanie refleksyjne (z cache'em)
    void     ClearCache();
    UObject* FindObjectByFullName(const std::string& fullName);
    UObject* FindClass(const std::string& classFullName);
    UObject* FindFunction(const std::string& funcFullName);
    UObject* FindProperty(UObject* structOrClass, const std::string& propName);
    int      FindPropertyOffset(UObject* structOrClass, const std::string& propName);
    int      FindEnumValue(const std::string& enumFullName, const std::string& entryName, int defaultVal = -1);

    bool     IsA(UObject* obj, UObject* targetClass) const;
    std::vector<UObject*> FindInstancesOfClass(UObject* targetClass, bool excludeCDO = true) const;

    bool ReadBoolProperty(UObject* obj, UObject* boolProp, bool& outVal) const;
    bool WriteBoolProperty(UObject* obj, UObject* boolProp, bool val) const;
    std::string ReadFStringAt(UObject* obj, int offset) const;

    template <typename T>
    bool ReadAt(UObject* obj, int offset, T& outVal) const {
        if (!obj || offset < 0) return false;
        uintptr_t p = reinterpret_cast<uintptr_t>(obj) + static_cast<uintptr_t>(offset);
        if (p < 0x10000ULL || p > 0x00007FFFFFFFFFFFULL) return false;
        std::memcpy(&outVal, reinterpret_cast<const void*>(p), sizeof(T));
        return true;
    }

    template <typename T>
    bool WriteAt(UObject* obj, int offset, const T& val) const {
        if (!obj || offset < 0) return false;
        uintptr_t p = reinterpret_cast<uintptr_t>(obj) + static_cast<uintptr_t>(offset);
        if (p < 0x10000ULL || p > 0x00007FFFFFFFFFFFULL) return false;
        std::memcpy(reinterpret_cast<void*>(p), &val, sizeof(T));
        return true;
    }

private:
    bool ValidateGNamesCandidate(TArray<void*>* cand, int& outTextOff, bool& outIsWide) const;
    bool ValidateGObjectsCandidate(TArray<UObject*>* cand, int& outObjIndexOff,
                                   int& outObjOuterOff, int& outObjNameOff, int& outObjClassOff) const;
    bool ResolveFullLayout();
    void DetectProcessEventVtableIndex();

    uintptr_t         m_moduleBase       = 0;
    size_t            m_moduleSize       = 0;
    TArray<void*>*    m_gNames           = nullptr;
    TArray<UObject*>* m_gObjects         = nullptr;
    uintptr_t         m_processEventAddr = 0;
    UE3Layout         m_layout{};
    UE3ScanReport     m_scanReport{};
    bool              m_ready            = false;

    std::unordered_map<std::string, UObject*> m_objectCache;
};

// ProcessEvent odrzuca bez slowa kazda funkcje z niezerowym UFunction::iNative (Outlast2.exe+0x77079:
// cmp word ptr [Function+0DCh],0). Dotyczy to np. Actor.Destroy (279). Numer znika tylko na czas wywolania.
// Skompilowany UnrealScript wola te funkcje po numerze z bajtkodu, wiec nie zauwaza zmiany.
// expected chroni przed inna wersja gry: gdy pod offsetem nie ma tego numeru, nic nie jest zmieniane.
class ScopedNativeCall {
public:
    static constexpr int kINativeOff = 0xDC;

    ScopedNativeCall(const Reflection& refl, UObject* fn, uint16_t expected) : m_refl(refl), m_number(expected) {
        uint16_t current = 0;
        if (refl.IsReadablePtr(fn, kINativeOff + 2) && refl.ReadAt(fn, kINativeOff, current) && current == expected &&
            refl.WriteAt<uint16_t>(fn, kINativeOff, 0)) {
            m_fn = fn;
        }
    }
    ~ScopedNativeCall() { if (m_fn) m_refl.WriteAt<uint16_t>(m_fn, kINativeOff, m_number); }
    ScopedNativeCall(const ScopedNativeCall&) = delete;
    ScopedNativeCall& operator=(const ScopedNativeCall&) = delete;

    bool Active() const { return m_fn != nullptr; }

private:
    const Reflection& m_refl;
    UObject*          m_fn = nullptr;
    uint16_t          m_number;
};

} // namespace o2coop::ue3
