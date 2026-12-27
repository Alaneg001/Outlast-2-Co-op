#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace o2coop::ue3 {

struct FVector {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;

    static FVector Lerp(const FVector& a, const FVector& b, float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return {
            a.X + (b.X - a.X) * t,
            a.Y + (b.Y - a.Y) * t,
            a.Z + (b.Z - a.Z) * t
        };
    }

    float DistSq(const FVector& other) const {
        float dx = X - other.X;
        float dy = Y - other.Y;
        float dz = Z - other.Z;
        return dx * dx + dy * dy + dz * dz;
    }

    float Dist(const FVector& other) const {
        return std::sqrt(DistSq(other));
    }
};

// W UE3 katy rotacji przechowywane sa w jednostkach URU (Unreal Rotation Units): 65536 = 360 stopni.
struct FRotator {
    int32_t Pitch = 0;
    int32_t Yaw   = 0;
    int32_t Roll  = 0;
};

inline uint16_t PackAngleURU(int32_t uru) {
    return static_cast<uint16_t>(uru & 0xFFFF);
}

// Najkrotsza interpolacja kata w jednostkach 16-bitowych URU (bez problemu przeskoku 359° -> 0°)
inline uint16_t LerpAngleURU(uint16_t current, uint16_t target, float alpha) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    int16_t delta = static_cast<int16_t>(target - current);
    if (delta == 0) return current;
    int32_t step = static_cast<int32_t>(std::lround(static_cast<float>(delta) * alpha));
    if (step == 0) return target;
    return static_cast<uint16_t>(static_cast<int32_t>(current) + step);
}

struct FName {
    int32_t Index  = 0;
    int32_t Number = 0;
};

template <typename T>
struct TArray {
    T*      Data  = nullptr;
    int32_t Count = 0;
    int32_t Max   = 0;
};

struct FString {
    wchar_t* Data  = nullptr;
    int32_t  Count = 0;
    int32_t  Max   = 0;
};

// Stosowy bufor FString (UTF-16LE) do bezpiecznego przekazywania parametrow 'in' do ProcessEvent bez alokacji UE3
struct FStringView {
    std::wstring storage;
    FString      ue{};

    explicit FStringView(const std::wstring& ws) : storage(ws) {
        ue.Data  = storage.empty() ? const_cast<wchar_t*>(L"") : storage.data();
        ue.Count = static_cast<int32_t>(storage.size()) + 1;
        ue.Max   = ue.Count;
    }

    explicit FStringView(const std::string& asciiOrUtf8);
};

struct FColor {
    uint8_t B = 255;
    uint8_t G = 255;
    uint8_t R = 255;
    uint8_t A = 255;
};

// Nieprzezroczysty wskaznik bazowy UE3 UObject (pola czytane dynamicznie przez UE3Layout)
struct UObject {};

// Sygnatura UObject::ProcessEvent w MSVC x64 (RCX=this, RDX=pFunction, R8=pParms, R9=pResult)
using ProcessEventFn = void(__fastcall*)(UObject* pObject, UObject* pFunction, void* pParms, void* pResult);

// Dynamicznie rozpoznany uklad pol struktur refleksji UE3 x64 dla Outlast2.exe
struct UE3Layout {
    // FNameEntry
    int  nameEntryTextOff = -1;
    bool nameEntryIsWide  = false;

    // UObject
    int objIndexOff = -1;
    int objOuterOff = -1;
    int objNameOff  = -1;
    int objClassOff = -1;

    // UField / UStruct
    int fieldNextOff    = -1;
    int structSuperOff  = -1;
    int structChildOff  = -1;
    int structSizeOff   = -1;

    // UProperty i podklasy
    int propArrayDimOff     = -1;
    int propElemSizeOff     = -1;
    int propFlagsOff        = -1;
    int propOffsetOff       = -1;
    int boolBitMaskOff      = -1;
    int objPropClassOff     = -1;
    int structPropStructOff = -1;
    int arrayPropInnerOff   = -1;

    // UFunction
    int funcParmsSizeOff = -1;

    // ProcessEvent
    int processEventVtableIndex = -1;

    bool resolved = false;
};

} // namespace o2coop::ue3
