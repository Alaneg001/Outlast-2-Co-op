// Automated verification suite for Outlast2Coop (Phase 0 & Phase 1)
#include "../src/common/CrashLog.hpp"
#include "../src/common/Detour64.hpp"
#include "../src/common/FnvHash.hpp"
#include "../src/common/PatternScan.hpp"
#include "../src/coop/Config.hpp"
#include "../src/coop/EnemyMotion.hpp"
#include "../src/coop/ObjectLedger.hpp"
#include "../src/coop/Packets.hpp"
#include "../src/coop/Footsteps.hpp"
#include "../src/coop/ItemSharing.hpp"
#include "../src/coop/KeyBinding.hpp"
#include "../src/coop/KeyCapture.hpp"
#include "../src/coop/LanDiscovery.hpp"
#include "../src/coop/RemoteMotion.hpp"
#include "../src/coop/PuppetAnim.hpp"
#include "../src/coop/SmartAIDirector.hpp"
#include "../src/coop/SyncPolicy.hpp"
#include "../src/coop/TextEntry.hpp"
#include "../src/coop/UdpTransport.hpp"
#include "../src/coop/VoiceChat.hpp"
#include "../src/dumper/SdkGenerator.hpp"
#include "../src/ue3/UE3Reflection.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace o2coop;

#define ASSERT_TRUE(cond)                                                                         \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #cond << "\n";     \
            return false;                                                                         \
        }                                                                                         \
    } while (0)

#define ASSERT_EQ(a, b)                                                                           \
    do {                                                                                          \
        auto _va = (a);                                                                           \
        auto _vb = (b);                                                                           \
        if (_va != _vb) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #a << " (" << _va  \
                      << ") != " << #b << " (" << _vb << ")\n";                                   \
            return false;                                                                         \
        }                                                                                         \
    } while (0)

// ============================================================================
// TEST 1: Hashowanie FNV-1a i interpolacja katow UE3 URU
// ============================================================================
bool TestHashAndMath() {
    uint64_t h1 = Fnv1a64("OLDoor Village.PersistentLevel.OLDoor_14");
    uint64_t h2 = Fnv1a64("OLDoor Village.PersistentLevel.OLDoor_14");
    uint64_t h3 = Fnv1a64("OLDoor Village.PersistentLevel.OLDoor_15");
    ASSERT_EQ(h1, h2);
    ASSERT_TRUE(h1 != h3);

    // Najkrotsza droga z 65000 do 500 (przekroczenie 65536 = +1036 URU -> polowa = 65518)
    uint16_t mid = ue3::LerpAngleURU(65000, 500, 0.5f);
    ASSERT_EQ(mid, static_cast<uint16_t>(65518));

    // Przejscie w druga strone: z 500 do 65000 (-1036 URU -> polowa = 65518)
    uint16_t midRev = ue3::LerpAngleURU(500, 65000, 0.5f);
    ASSERT_EQ(midRev, static_cast<uint16_t>(65518));

    std::cout << "[PASS] TestHashAndMath\n";
    return true;
}

// ============================================================================
// TEST 2: Skaner PE64 (ScanUE3PE64) na syntetycznym binarium x64
// ============================================================================
bool TestPE64Scanner() {
    // Tworzymy syntetyczny plik PE64 z sekcjami: .text (RVA 0x1000), .rdata (RVA 0x2000), .data (RVA 0x3000)
    std::vector<uint8_t> pe(0x4000, 0x00);

    // DOS Header
    pe[0] = 'M'; pe[1] = 'Z';
    uint32_t peOff = 0x80;
    std::memcpy(pe.data() + 0x3C, &peOff, 4);

    // PE Signature + FileHeader
    pe[peOff + 0] = 'P'; pe[peOff + 1] = 'E';
    uint16_t machine = 0x8664;
    uint16_t numSec  = 3;
    uint16_t optSize = 0xF0;
    std::memcpy(pe.data() + peOff + 4, &machine, 2);
    std::memcpy(pe.data() + peOff + 6, &numSec, 2);
    std::memcpy(pe.data() + peOff + 20, &optSize, 2);

    // OptionalHeader (PE32+)
    uint16_t optMagic = 0x20B;
    uint64_t imgBase  = 0x140000000ULL;
    uint32_t imgSize  = 0x4000;
    std::memcpy(pe.data() + peOff + 24, &optMagic, 2);
    std::memcpy(pe.data() + peOff + 24 + 24, &imgBase, 8);
    std::memcpy(pe.data() + peOff + 24 + 56, &imgSize, 4);

    auto writeSec = [&](int idx, const char* name, uint32_t vaddr, uint32_t rawAddr, uint32_t size, uint32_t chars) {
        size_t o = peOff + 24 + optSize + idx * 40;
        std::memcpy(pe.data() + o, name, std::strlen(name));
        std::memcpy(pe.data() + o + 8, &size, 4);
        std::memcpy(pe.data() + o + 12, &vaddr, 4);
        std::memcpy(pe.data() + o + 16, &size, 4);
        std::memcpy(pe.data() + o + 20, &rawAddr, 4);
        std::memcpy(pe.data() + o + 36, &chars, 4);
    };

    writeSec(0, ".text",  0x1000, 0x1000, 0x1000, 0x60000020U); // RX
    writeSec(1, ".rdata", 0x2000, 0x2000, 0x1000, 0x40000040U); // R
    writeSec(2, ".data",  0x3000, 0x3000, 0x1000, 0xC0000040U); // RW

    // Wpisujemy stringi UTF-16LE w .rdata
    auto putWide = [&](uint32_t rva, const wchar_t* ws) {
        size_t len = std::wcslen(ws) + 1;
        for (size_t i = 0; i < len; ++i) {
            pe[rva + i * 2]     = static_cast<uint8_t>(ws[i] & 0xFF);
            pe[rva + i * 2 + 1] = static_cast<uint8_t>((ws[i] >> 8) & 0xFF);
        }
    };
    const uint32_t strGNamesRva = 0x2020;
    const uint32_t strGObjRva   = 0x2080;
    const uint32_t strPERva     = 0x20E0;
    putWide(strGNamesRva, L"Hardcoded name");
    putWide(strGObjRva,   L"Core.Object");
    putWide(strPERva,     L"ProcessEvent");

    const uint32_t targetGNamesRva = 0x3100; // Data=0x3100, Count=0x3108
    const uint32_t targetGObjRva   = 0x3200; // Data=0x3200, Count=0x3208

    // Pomocniki do kodowania instrukcji x64 w .text
    auto emitLeaRcx = [&](uint32_t& pc, uint32_t targetRva) {
        pe[pc + 0] = 0x48; pe[pc + 1] = 0x8D; pe[pc + 2] = 0x0D;
        int32_t disp = static_cast<int32_t>(targetRva - (pc + 7));
        std::memcpy(pe.data() + pc + 3, &disp, 4);
        pc += 7;
    };
    auto emitMovEaxRip = [&](uint32_t& pc, uint32_t targetRva) {
        pe[pc + 0] = 0x8B; pe[pc + 1] = 0x05;
        int32_t disp = static_cast<int32_t>(targetRva - (pc + 6));
        std::memcpy(pe.data() + pc + 2, &disp, 4);
        pc += 6;
    };
    auto emitMovRcxRip = [&](uint32_t& pc, uint32_t targetRva) {
        pe[pc + 0] = 0x48; pe[pc + 1] = 0x8B; pe[pc + 2] = 0x0D;
        int32_t disp = static_cast<int32_t>(targetRva - (pc + 7));
        std::memcpy(pe.data() + pc + 3, &disp, 4);
        pc += 7;
    };

    // Funkcja 1 (GNames): LEA "Hardcoded name", odczyt Count + Data
    uint32_t pc = 0x1020;
    emitLeaRcx(pc, strGNamesRva);
    emitMovEaxRip(pc, targetGNamesRva + 8);
    emitMovRcxRip(pc, targetGNamesRva);
    emitMovEaxRip(pc, targetGNamesRva + 8);
    emitMovRcxRip(pc, targetGNamesRva);

    // Funkcja 2 (GObjects): daleko od Funkcji 1 (>0x400), LEA "Core.Object", odczyt Count + Data
    pc = 0x1500;
    emitLeaRcx(pc, strGObjRva);
    emitMovEaxRip(pc, targetGObjRva + 8);
    emitMovRcxRip(pc, targetGObjRva);

    // Funkcja 3 (ProcessEvent): padding 0xCC + prolog RedBarrels + LEA "ProcessEvent"
    const uint32_t targetPERva = 0x1900;
    pe[targetPERva - 2] = 0xCC;
    pe[targetPERva - 1] = 0xCC;
    const uint8_t rbProlog[] = {
        0x40, 0x55, 0x41, 0x55, 0x41, 0x56,
        0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00,
        0x48, 0x8D, 0x6C, 0x24, 0x20
    };
    std::memcpy(pe.data() + targetPERva, rbProlog, sizeof(rbProlog));
    pc = targetPERva + sizeof(rbProlog);
    emitLeaRcx(pc, strPERva);

    auto report = ScanUE3PE64(pe.data(), pe.size(), false);
    ASSERT_TRUE(report.validPE);
    ASSERT_EQ(report.bestGNamesRva, static_cast<uint64_t>(targetGNamesRva));
    ASSERT_EQ(report.bestGObjectsRva, static_cast<uint64_t>(targetGObjRva));
    ASSERT_EQ(report.bestProcessEventRva, static_cast<uint64_t>(targetPERva));

    std::cout << "[PASS] TestPE64Scanner (GNames=0x" << std::hex << report.bestGNamesRva
              << " GObj=0x" << report.bestGObjectsRva << " PE=0x" << report.bestProcessEventRva << std::dec << ")\n";
    return true;
}

// ============================================================================
// TEST 3: Auto-Layout Resolver UE3 x64 + Generator SDK na mocku obiektow UE3
// ============================================================================
namespace mock_ue3 {

struct MockNameEntry {
    uint64_t flags = 0;
    int32_t  index = 0;
    uint32_t pad   = 0;
    void*    next  = nullptr;
    char     text[64]{}; // Offset 0x18 (celowo inny niz 0x14, zeby sprawdzic auto-detekcje!)
};

struct MockUObject {
    void**    vftable = nullptr;          // 0x00
    uint64_t  flags   = 0;                // 0x08
    void*     hashNext = nullptr;         // 0x10
    void*     hashOuterNext = nullptr;    // 0x18
    void*     stateFrame = nullptr;       // 0x20
    void*     linker = nullptr;           // 0x28
    int64_t   linkerIdx = 0;              // 0x30
    int32_t   internalIndex = 0;          // 0x38
    int32_t   netIndex = 0;               // 0x3C
    MockUObject* outer = nullptr;         // 0x40
    ue3::FName   name{};                  // 0x48
    MockUObject* cls = nullptr;           // 0x50
    MockUObject* archetype = nullptr;     // 0x58
};

struct MockUField : MockUObject {
    MockUField* next = nullptr;           // 0x60
};

struct MockUStruct : MockUField {
    void*        scriptText = nullptr;    // 0x68
    void*        cppText = nullptr;       // 0x70
    MockUStruct* superField = nullptr;    // 0x78
    MockUField*  children = nullptr;      // 0x80
    int32_t      propertySize = 0;        // 0x88
    int32_t      minAlignment = 4;        // 0x8C
};

struct MockUProperty : MockUField {
    int32_t      arrayDim = 1;            // 0x68
    int32_t      elementSize = 0;         // 0x6C
    uint64_t     propertyFlags = 0;       // 0x70
    uint64_t     padA = 0;                // 0x78
    uint64_t     padB = 0;                // 0x80
    int32_t      offset = 0;              // 0x88
    uint32_t     bitMask = 0;             // 0x8C (UBoolProperty)
    MockUObject* targetRef = nullptr;     // 0x90 (PropertyClass / Struct / Inner)
};

struct MockUFunction : MockUStruct {
    uint32_t funcFlags = 0;               // 0x90
    uint16_t iNative   = 0;               // 0x94
    uint16_t repOffset = 0;               // 0x96
    uint16_t parmsSize = 0;               // 0x98
};

void DummyProcessEvent(ue3::UObject*, ue3::UObject*, void*, void*) {}

} // namespace mock_ue3

bool TestUE3ReflectionAndSdkDumper() {
    using namespace mock_ue3;

    // VTable z ProcessEvent pod indeksem 66
    static void* mockVtable[90]{};
    mockVtable[66] = reinterpret_cast<void*>(&DummyProcessEvent);

    // 1. Budowa GNames
    std::vector<std::unique_ptr<MockNameEntry>> nameStorage;
    std::vector<void*> namePtrs;
    auto addName = [&](const char* s) -> int32_t {
        auto e = std::make_unique<MockNameEntry>();
        e->index = static_cast<int32_t>(namePtrs.size());
        std::strncpy(e->text, s, sizeof(e->text) - 1);
        namePtrs.push_back(e.get());
        nameStorage.push_back(std::move(e));
        return static_cast<int32_t>(namePtrs.size() - 1);
    };

    const int32_t nNone           = addName("None"); (void)nNone;
    const int32_t nCore           = addName("Core");
    const int32_t nPackage        = addName("Package");
    const int32_t nObject         = addName("Object");
    const int32_t nField          = addName("Field");
    const int32_t nStruct         = addName("Struct");
    const int32_t nClass          = addName("Class");
    const int32_t nScriptStruct   = addName("ScriptStruct");
    const int32_t nFloatProp      = addName("FloatProperty");
    const int32_t nBoolProp       = addName("BoolProperty");
    const int32_t nStructProp     = addName("StructProperty");
    const int32_t nFunction       = addName("Function");
    const int32_t nVector         = addName("Vector");
    const int32_t nX              = addName("X");
    const int32_t nY              = addName("Y");
    const int32_t nZ              = addName("Z");
    const int32_t nOLGame         = addName("OLGame");
    const int32_t nOLHero         = addName("OLHero");
    const int32_t nLocation       = addName("Location");
    const int32_t nBatteryCharge  = addName("BatteryCharge");
    const int32_t nNightVision    = addName("bNightVisionActive");
    const int32_t nToggleCam      = addName("ToggleCamcorder");
    const int32_t nDeltaTime      = addName("DeltaTime");
    const int32_t nSetLoc         = addName("SetLocation");
    const int32_t nNewLoc         = addName("NewLocation");

    // 2. Budowa GObjects
    std::vector<std::unique_ptr<MockUObject>> objStorage;
    std::vector<ue3::UObject*> objPtrs;
    auto regObj = [&](std::unique_ptr<MockUObject> o, MockUObject* cls, MockUObject* outer, int32_t nameIdx) -> MockUObject* {
        o->vftable       = mockVtable;
        o->internalIndex = static_cast<int32_t>(objPtrs.size());
        o->cls           = cls;
        o->outer         = outer;
        o->name          = { nameIdx, 0 };
        MockUObject* raw = o.get();
        objPtrs.push_back(reinterpret_cast<ue3::UObject*>(raw));
        objStorage.push_back(std::move(o));
        return raw;
    };

    auto* pkgCore      = regObj(std::make_unique<MockUObject>(), nullptr, nullptr, nCore);
    auto* clsClass     = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), nullptr, pkgCore, nClass));
    auto* clsPackage   = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nPackage));
    clsClass->cls      = clsClass;
    pkgCore->cls       = clsPackage;

    auto* clsObject    = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nObject));
    auto* clsField     = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nField));
    auto* clsStruct    = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nStruct));
    auto* clsScriptSt  = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nScriptStruct));
    auto* clsFloatProp = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nFloatProp));
    auto* clsBoolProp  = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nBoolProp));
    auto* clsStructPrp = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nStructProp));
    auto* clsFunction  = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgCore, nFunction));

    clsObject->superField   = nullptr;   clsObject->propertySize = 0x60;
    clsField->superField    = clsObject; clsField->propertySize  = 0x68;
    clsStruct->superField   = clsField;  clsStruct->propertySize = 0x90;
    clsClass->superField    = clsStruct; clsClass->propertySize  = 0x100;

    // ScriptStruct Core.Object.Vector (X=0, Y=4, Z=8)
    auto* stVector = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsScriptSt, clsObject, nVector));
    stVector->propertySize = 12;
    auto* pX = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsFloatProp, stVector, nX));
    auto* pY = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsFloatProp, stVector, nY));
    auto* pZ = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsFloatProp, stVector, nZ));
    pX->elementSize = 4; pX->offset = 0; pX->next = pY;
    pY->elementSize = 4; pY->offset = 4; pY->next = pZ;
    pZ->elementSize = 4; pZ->offset = 8; pZ->next = nullptr;
    stVector->children = pX;

    // Package OLGame + Class OLGame.OLHero
    auto* pkgOLGame = regObj(std::make_unique<MockUObject>(), clsPackage, nullptr, nOLGame);
    auto* clsOLHero = static_cast<MockUStruct*>(regObj(std::make_unique<MockUStruct>(), clsClass, pkgOLGame, nOLHero));
    clsOLHero->superField   = clsObject;
    clsOLHero->propertySize = 0x90;

    auto* pLoc = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsStructPrp, clsOLHero, nLocation));
    pLoc->elementSize = 12; pLoc->offset = 0x68; pLoc->targetRef = stVector;

    auto* pBat = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsFloatProp, clsOLHero, nBatteryCharge));
    pBat->elementSize = 4; pBat->offset = 0x74;

    auto* pNV  = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsBoolProp, clsOLHero, nNightVision));
    pNV->elementSize = 4; pNV->offset = 0x78; pNV->bitMask = 0x4;

    auto* fnToggle = static_cast<MockUFunction*>(regObj(std::make_unique<MockUFunction>(), clsFunction, clsOLHero, nToggleCam));
    fnToggle->parmsSize = 4;
    auto* pDt = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsFloatProp, fnToggle, nDeltaTime));
    pDt->elementSize = 4; pDt->offset = 0;
    fnToggle->children = pDt;

    auto* fnSetLoc = static_cast<MockUFunction*>(regObj(std::make_unique<MockUFunction>(), clsFunction, clsOLHero, nSetLoc));
    fnSetLoc->parmsSize = 12;
    auto* pNewLoc = static_cast<MockUProperty*>(regObj(std::make_unique<MockUProperty>(), clsStructPrp, fnSetLoc, nNewLoc));
    pNewLoc->elementSize = 12; pNewLoc->offset = 0; pNewLoc->targetRef = stVector;
    fnSetLoc->children = pNewLoc;

    pLoc->next = pBat; pBat->next = pNV; pNV->next = fnToggle; fnToggle->next = fnSetLoc;
    clsOLHero->children = pLoc;

    ue3::TArray<void*> gNamesArr{ namePtrs.data(), static_cast<int32_t>(namePtrs.size()), static_cast<int32_t>(namePtrs.size()) };
    ue3::TArray<ue3::UObject*> gObjArr{ objPtrs.data(), static_cast<int32_t>(objPtrs.size()), static_cast<int32_t>(objPtrs.size()) };

    // 3. Test auto-detekcji BEZ podawania zadnych offsetow!
    auto& refl = ue3::Reflection::Get();
    bool ok = refl.InitializeFromTables(&gNamesArr, &gObjArr, reinterpret_cast<uintptr_t>(&DummyProcessEvent), 0);
    ASSERT_TRUE(ok);
    ASSERT_TRUE(refl.IsReady());

    const auto& lay = refl.Layout();
    ASSERT_EQ(lay.nameEntryTextOff, 0x18);
    ASSERT_EQ(lay.nameEntryIsWide, false);
    ASSERT_EQ(lay.objIndexOff, 0x38);
    ASSERT_EQ(lay.objOuterOff, 0x40);
    ASSERT_EQ(lay.objNameOff,  0x48);
    ASSERT_EQ(lay.objClassOff, 0x50);
    ASSERT_EQ(lay.fieldNextOff, 0x60);
    ASSERT_EQ(lay.structSuperOff, 0x78);
    ASSERT_EQ(lay.structChildOff, 0x80);
    ASSERT_EQ(lay.structSizeOff,  0x88);
    ASSERT_EQ(lay.propOffsetOff,  0x88);
    ASSERT_EQ(lay.boolBitMaskOff, 0x8C);
    ASSERT_EQ(lay.funcParmsSizeOff, 0x98);
    ASSERT_EQ(lay.processEventVtableIndex, 66);

    // 4. Test zrzutu SDK
    std::string dumpDir = "build\\test_sdk_dump";
    dumper::SdkGenerator gen(refl);
    dumper::DumpStats stats{};
    ASSERT_TRUE(gen.DumpAll(dumpDir, stats));
    ASSERT_TRUE(stats.namesDumped >= 20);
    ASSERT_TRUE(stats.objectsDumped >= 15);
    ASSERT_TRUE(stats.classesGenerated >= 2);
    ASSERT_TRUE(stats.functionsLogged >= 1);

    std::ifstream sdkFile(dumpDir + "\\OLGame_SDK.hpp");
    ASSERT_TRUE(sdkFile.is_open());
    std::stringstream ss;
    ss << sdkFile.rdbuf();
    std::string content = ss.str();
    ASSERT_TRUE(content.find("struct OLHero") != std::string::npos);
    ASSERT_TRUE(content.find("FVector Location;") != std::string::npos);
    ASSERT_TRUE(content.find("float BatteryCharge;") != std::string::npos);
    ASSERT_TRUE(content.find("BitMask=0x4") != std::string::npos);
    ASSERT_TRUE(content.find("Function OLGame.OLHero.ToggleCamcorder") != std::string::npos);

    std::cout << "[PASS] TestUE3ReflectionAndSdkDumper (auto-resolved all 14 offsets + vtable[66] + SDK generated)\n";
    return true;
}

// ============================================================================
// TEST 4: Detour64 (instalacja hooka, wywolanie trampoliny, odinstalowanie)
// ============================================================================
static volatile int g_hookHits = 0;
using AddFn = int(__fastcall*)(int, int);
static AddFn g_origAdd = nullptr;

#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int __fastcall TargetAddFunc(int a, int b) {
    volatile int x = a + b;
    volatile int y = x * 2;
    volatile int z = y - x;
    return z + 1;
}

int __fastcall HookedAddFunc(int a, int b) {
    g_hookHits = g_hookHits + 1;
    return g_origAdd(a, b) + 100;
}

bool TestDetour64() {
    ASSERT_EQ(TargetAddFunc(3, 4), 8);

    Detour64 detour;
    bool installed = detour.Install(reinterpret_cast<void*>(&TargetAddFunc),
                                    reinterpret_cast<void*>(&HookedAddFunc),
                                    [](void* tramp) { g_origAdd = reinterpret_cast<AddFn>(tramp); });
    ASSERT_TRUE(installed);
    ASSERT_EQ(TargetAddFunc(3, 4), 108);
    ASSERT_EQ(g_hookHits, 1);

    detour.Uninstall();
    ASSERT_EQ(TargetAddFunc(3, 4), 8);
    ASSERT_EQ(g_hookHits, 1);

    std::cout << "[PASS] TestDetour64\n";
    return true;
}

// ============================================================================
// TEST 5: UdpTransport Loopback (Channel 0 Unreliable + Channel 1 Reliable Ordered)
// ============================================================================
bool TestUdpTransportLoopback() {
    net::UdpTransport host;
    net::UdpTransport client;

    ASSERT_TRUE(host.StartHost(0)); // Ephemeral port
    uint16_t port = host.BoundPort();
    ASSERT_TRUE(port != 0);
    ASSERT_TRUE(client.StartClient("127.0.0.1", port));

    net::PacketHandshake hs{};
    std::strncpy(hs.playerName, "Lynn", sizeof(hs.playerName) - 1);
    client.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));

    // Czekamy na polaczenie (max 2 sekundy)
    for (int i = 0; i < 100 && !(host.IsConnected() && client.IsConnected()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(host.IsConnected());
    ASSERT_TRUE(client.IsConnected());

    // 1. Wysylka PlayerState (Klient -> Host, Channel 0)
    net::PacketPlayerState txState{};
    txState.timestampMs    = 12345;
    txState.moveFlags = net::MF_Sprinting | net::MF_WoodStep | net::MF_RunningStep |
                        net::MF_HollowWood | net::MF_StepIdMask;
    txState.posX           = 1234.5f;
    txState.posY           = -567.25f;
    txState.posZ           = 88.0f;
    txState.yawURU         = 32768;
    txState.camFlags       = net::CF_Raised | net::CF_NightVision;
    txState.batteryPercent = 77;
    txState.health         = 85;
    client.QueueLocalPlayerState(txState);

    net::PacketPlayerState rxState{};
    bool gotState = false;
    for (int i = 0; i < 50; ++i) {
        if (host.TryGetRemotePlayerState(rxState)) {
            gotState = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotState);
    ASSERT_TRUE(std::fabs(rxState.posX - 1234.5f) < 0.01f);
    ASSERT_EQ(rxState.yawURU, static_cast<uint16_t>(32768));
    ASSERT_EQ(rxState.moveFlags, txState.moveFlags);
    ASSERT_EQ(rxState.batteryPercent, static_cast<uint8_t>(77));
    ASSERT_EQ(rxState.health, static_cast<int16_t>(85));

    // 2. Wysylka pakietow Reliable Ordered (Host -> Klient, Channel 1: drzwi+zamki, okno, wozek, GameState)
    for (uint8_t idx = 0; idx < 3; ++idx) {
        net::PacketDoorEvent door{};
        door.actorHash         = Fnv1a64("OLDoor TestDoor") + idx;
        door.doorState         = idx + 1;
        door.flags             = (idx == 1) ? (net::DF_Locked | net::DF_AnimatingLock | net::DF_HasDoorMesh) : net::DF_HasDoorMesh;
        door.openRatio         = 0.25f * (idx + 1);
        door.targetOpenRatio   = door.openRatio;
        door.lockedRatio       = (idx == 1) ? 1.0f : 0.0f;
        door.targetLockedRatio = door.lockedRatio;
        door.doorMeshYaw       = 16384 * (idx + 1);
        host.QueueReliable(net::PacketType::DoorEvent, &door, sizeof(door));
    }

    net::PacketWindowEvent win{};
    win.actorHash       = Fnv1a64("OLWindow TestWin");
    win.windowState     = 2;
    win.flags           = net::WDF_OpenedByPlayer | net::WDF_Broken;
    win.openRatio       = 0.95f;
    win.targetOpenRatio = 1.0f;
    host.QueueReliable(net::PacketType::WindowEvent, &win, sizeof(win));

    net::PacketWorldObjectEvent gs{};
    gs.actorHash = Fnv1a64("PowerRestored");
    gs.kind      = net::WorldObjectKind::GameState;
    gs.intState  = 1;
    std::strncpy(gs.stateName, "PowerRestored", sizeof(gs.stateName) - 1);
    host.QueueReliable(net::PacketType::WorldObjectEvent, &gs, sizeof(gs));

    std::vector<net::ReliableMessage> receivedDoors;
    bool gotWindow = false, gotGameState = false;
    for (int i = 0; i < 80 && (receivedDoors.size() < 3 || !gotWindow || !gotGameState); ++i) {
        auto batch = client.DrainIncomingReliable();
        for (auto& m : batch) {
            if (m.type == net::PacketType::DoorEvent) receivedDoors.push_back(std::move(m));
            else if (m.type == net::PacketType::WindowEvent && m.payload.size() == sizeof(net::PacketWindowEvent)) {
                net::PacketWindowEvent rw{};
                std::memcpy(&rw, m.payload.data(), sizeof(rw));
                ASSERT_EQ(rw.actorHash, win.actorHash);
                ASSERT_EQ(rw.flags, win.flags);
                gotWindow = true;
            } else if (m.type == net::PacketType::WorldObjectEvent && m.payload.size() == sizeof(net::PacketWorldObjectEvent)) {
                net::PacketWorldObjectEvent rg{};
                std::memcpy(&rg, m.payload.data(), sizeof(rg));
                ASSERT_EQ(static_cast<int>(rg.kind), static_cast<int>(net::WorldObjectKind::GameState));
                ASSERT_EQ(std::string(rg.stateName), std::string("PowerRestored"));
                gotGameState = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_EQ(receivedDoors.size(), size_t(3));
    ASSERT_TRUE(gotWindow);
    ASSERT_TRUE(gotGameState);
    for (uint8_t idx = 0; idx < 3; ++idx) {
        net::PacketDoorEvent d{};
        std::memcpy(&d, receivedDoors[idx].payload.data(), sizeof(d));
        ASSERT_EQ(d.doorState, static_cast<uint8_t>(idx + 1));
        ASSERT_EQ(d.actorHash, Fnv1a64("OLDoor TestDoor") + idx);
        if (idx == 1) {
            ASSERT_TRUE((d.flags & net::DF_Locked) != 0);
            ASSERT_TRUE(std::fabs(d.lockedRatio - 1.0f) < 0.01f);
        }
    }

    // 3. Wysylka AISnapshot (Host -> Klient, Channel 2: hostId + spawnerHash + pozycja + predkosc + lokomocja + animStyle)
    net::PacketAISnapshot txAi{};
    txAi.count = 1;
    txAi.entries[0].hostId         = 7;
    txAi.entries[0].spawnerHash    = Fnv1a64("OLSeqAct_AISpawn PersistentLevel.Main_Sequence.OLSeqAct_AISpawn_0");
    txAi.entries[0].actorHash      = Fnv1a64("OLEnemyMarta PersistentLevel.OLEnemyMarta_0");
    txAi.entries[0].classHash      = Fnv1a32("OLEnemyMarta");
    txAi.entries[0].meshHash       = Fnv1a32("Marta_Mesh");
    txAi.entries[0].posX           = 420.0f;
    txAi.entries[0].velX           = 310.0f;
    txAi.entries[0].yawURU         = 16384;
    txAi.entries[0].locomotionMode = 0x21;
    txAi.entries[0].animStyle      = 2;
    txAi.entries[0].flags          = net::AIF_Active | net::AIF_WeaponVisible | net::AIF_HasSpawner;
    host.QueueAISnapshot(txAi);

    net::PacketAISnapshot rxAi{};
    bool gotAi = false;
    for (int i = 0; i < 50; ++i) {
        if (client.TryGetAISnapshot(rxAi)) { gotAi = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotAi);
    ASSERT_EQ(rxAi.count, static_cast<uint8_t>(1));
    ASSERT_EQ(rxAi.entries[0].hostId, static_cast<uint32_t>(7));
    ASSERT_EQ(rxAi.entries[0].spawnerHash, txAi.entries[0].spawnerHash);
    ASSERT_EQ(rxAi.entries[0].classHash, Fnv1a32("OLEnemyMarta"));
    ASSERT_TRUE(std::fabs(rxAi.entries[0].velX - 310.0f) < 0.01f);
    ASSERT_EQ(rxAi.entries[0].locomotionMode, static_cast<uint8_t>(0x21));
    ASSERT_EQ(rxAi.entries[0].animStyle, static_cast<uint8_t>(2));

    // 3b. Wysylka pustego AISnapshot (count=0) + PacketAIEvent (PlayFullBodyAnim / ClientSpawnerNotice)
    net::PacketAISnapshot txAiEmpty{};
    txAiEmpty.count = 0;
    host.QueueAISnapshot(txAiEmpty);
    bool gotEmptyAi = false;
    for (int i = 0; i < 50; ++i) {
        if (client.TryGetAISnapshot(rxAi) && rxAi.count == 0) { gotEmptyAi = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotEmptyAi);

    net::PacketAIEvent txAnimEv{};
    txAnimEv.kind   = net::AIEventKind::PlayFullBodyAnim;
    txAnimEv.hostId = 7;
    txAnimEv.paramA = 1.0f;
    std::strncpy(txAnimEv.animName, "Attack_Front_01", sizeof(txAnimEv.animName) - 1);
    host.QueueReliable(net::PacketType::AIEvent, &txAnimEv, sizeof(txAnimEv));

    bool gotAiEv = false;
    for (int i = 0; i < 50 && !gotAiEv; ++i) {
        auto batch = client.DrainIncomingReliable();
        for (const auto& m : batch) {
            if (m.type == net::PacketType::AIEvent && m.payload.size() == sizeof(net::PacketAIEvent)) {
                net::PacketAIEvent rxEv{};
                std::memcpy(&rxEv, m.payload.data(), sizeof(rxEv));
                ASSERT_EQ(static_cast<int>(rxEv.kind), static_cast<int>(net::AIEventKind::PlayFullBodyAnim));
                ASSERT_EQ(rxEv.hostId, static_cast<uint32_t>(7));
                ASSERT_EQ(std::string(rxEv.animName), std::string("Attack_Front_01"));
                gotAiEv = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotAiEv);

    // 3c. Wysylka PacketCutsceneSync (auto-dociaganie drugiego gracza do cutscenki / Matinee)
    net::PacketCutsceneSync txCine{};
    txCine.cineActionHash = Fnv1a64("SeqAct_ToggleCinematicMode PersistentLevel.Main_Sequence.SeqAct_ToggleCinematicMode_0");
    txCine.rootEventHash  = Fnv1a64("SeqEvent_Touch PersistentLevel.Main_Sequence.SeqEvent_Touch_4");
    txCine.matineeHash    = Fnv1a64("SeqAct_Interp PersistentLevel.Main_Sequence.SeqAct_Interp_2");
    txCine.posX           = -1050.0f;
    txCine.posY           = 2340.0f;
    txCine.posZ           = 120.0f;
    txCine.flags          = 1;
    std::strncpy(txCine.checkpointName, "CP_Crash_Ceremony", sizeof(txCine.checkpointName) - 1);
    client.QueueReliable(net::PacketType::CutsceneSync, &txCine, sizeof(txCine));

    bool gotCine = false;
    for (int i = 0; i < 50 && !gotCine; ++i) {
        auto batch = host.DrainIncomingReliable();
        for (const auto& m : batch) {
            if (m.type == net::PacketType::CutsceneSync && m.payload.size() == sizeof(net::PacketCutsceneSync)) {
                net::PacketCutsceneSync rxC{};
                std::memcpy(&rxC, m.payload.data(), sizeof(rxC));
                ASSERT_EQ(rxC.cineActionHash, txCine.cineActionHash);
                ASSERT_EQ(rxC.rootEventHash, txCine.rootEventHash);
                ASSERT_EQ(rxC.matineeHash, txCine.matineeHash);
                ASSERT_EQ(std::string(rxC.checkpointName), std::string("CP_Crash_Ceremony"));
                gotCine = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotCine);

    // 3d. Wysylka PacketSubtitleSync (napisy dialogowe z polskimi znakami UTF-8)
    net::PacketSubtitleSync txSub{};
    txSub.kind     = static_cast<uint8_t>(net::SubtitleSyncKind::Subtitle);
    txSub.action   = 1;
    txSub.duration = 6.5f;
    const std::string subMsg = "Lynn: Gdzie jeste\xC5\x9B, Blake? Znajd\xC5\xBA mnie w kaplicy!";
    txSub.textHash = Fnv1a32(subMsg);
    std::strncpy(txSub.textUtf8, subMsg.c_str(), sizeof(txSub.textUtf8) - 1);
    host.QueueReliable(net::PacketType::SubtitleSync, &txSub, sizeof(txSub));

    bool gotSub = false;
    for (int i = 0; i < 50 && !gotSub; ++i) {
        auto batch = client.DrainIncomingReliable();
        for (const auto& m : batch) {
            if (m.type == net::PacketType::SubtitleSync && m.payload.size() == sizeof(net::PacketSubtitleSync)) {
                net::PacketSubtitleSync rxS{};
                std::memcpy(&rxS, m.payload.data(), sizeof(rxS));
                ASSERT_EQ(rxS.kind, static_cast<uint8_t>(net::SubtitleSyncKind::Subtitle));
                ASSERT_EQ(rxS.action, static_cast<uint8_t>(1));
                ASSERT_EQ(rxS.textHash, txSub.textHash);
                ASSERT_EQ(std::string(rxS.textUtf8), subMsg);
                gotSub = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ASSERT_TRUE(gotSub);

    // 4. Test zapisu i odczytu CoopConfig (z sekcja [Voice])
    CoopConfig cfgOut{};
    cfgOut.playerName         = "BlakeTest";
    cfgOut.hostIp             = "26.10.20.30";
    cfgOut.port               = 27777;
    cfgOut.voiceMode          = 1;
    cfgOut.voiceVolume        = 1.4f;
    cfgOut.voiceMaxDistMeters = 36.0f;
    cfgOut.pingKey            = 0x05;
    cfgOut.giveBandageKey     = 0;
    ASSERT_TRUE(cfgOut.Save("build\\test_coop.ini"));
    for (int i = 0; i < 10; ++i) cfgOut.RememberHost("Gracz" + std::to_string(i), "10.0.0." + std::to_string(i + 1), 27788);
    cfgOut.RememberHost("Ola|;x", "10.0.0.5", 27788);
    cfgOut.language = "en";
    ASSERT_TRUE(cfgOut.Save("build\\test_recent.ini"));
    CoopConfig recent{};
    ASSERT_TRUE(recent.Load("build\\test_recent.ini"));
    ASSERT_EQ(recent.language, std::string("en"));
    std::remove("build\\test_recent.ini");
    ASSERT_EQ(recent.recentHosts.size(), size_t(8));
    ASSERT_EQ(recent.recentHosts[0].name, std::string("Ola  x")); // znaki zapisu INI nie psuja listy
    ASSERT_EQ(recent.recentHosts[0].ip, std::string("10.0.0.5"));
    ASSERT_EQ(recent.recentHosts[1].ip, std::string("10.0.0.10"));

    CoopConfig cfgIn{};
    ASSERT_TRUE(cfgIn.Load("build\\test_coop.ini"));
    ASSERT_EQ(cfgIn.playerName, std::string("BlakeTest"));
    ASSERT_EQ(cfgIn.hostIp, std::string("26.10.20.30"));
    ASSERT_EQ(cfgIn.port, static_cast<uint16_t>(27777));
    ASSERT_EQ(cfgIn.voiceMode, 1);
    ASSERT_EQ(cfgIn.pingKey, 0x05);
    ASSERT_EQ(cfgIn.giveBandageKey, 0);
    ASSERT_EQ(cfgIn.giveBatteryKey, int('B'));
    ASSERT_TRUE(std::fabs(cfgIn.voiceVolume - 1.4f) < 0.05f);
    ASSERT_TRUE(std::fabs(cfgIn.voiceMaxDistMeters - 36.0f) < 0.1f);

    const char* oldIni = "build\\test_old_voice.ini";
    std::ofstream(oldIni) << "[Voice]\nVoiceMode=2\nVoiceVolume=0.75\nVoiceMaxDistMeters=18.5\n";
    ASSERT_TRUE(cfgIn.Load(oldIni));
    ASSERT_EQ(cfgIn.voiceMode, 2);
    ASSERT_EQ(cfgIn.voiceVolume, .75f);
    ASSERT_EQ(cfgIn.voiceMaxDistMeters, 18.5f);
    ASSERT_TRUE(cfgIn.Save(oldIni));
    ASSERT_TRUE(cfgIn.Load(oldIni));
    ASSERT_EQ(cfgIn.voiceMaxDistMeters, 18.5f);
    std::ofstream(oldIni) << "[Voice]\nMode=2\nVoiceMode=1\nVolumePercent=0\nVoiceVolume=1.5\nMaxDistanceMeters=nan\n";
    ASSERT_TRUE(cfgIn.Load(oldIni));
    ASSERT_EQ(cfgIn.voiceMode, 2);
    ASSERT_EQ(cfgIn.voiceVolume, 0.f);
    ASSERT_EQ(cfgIn.voiceMaxDistMeters, 28.f);
    std::ofstream(oldIni) << "[Voice]\nVoiceMode=1bad\nVoiceVolume=inf\nVoiceMaxDistMeters=3.0\n";
    ASSERT_TRUE(cfgIn.Load(oldIni));
    ASSERT_EQ(cfgIn.voiceMode, 0);
    ASSERT_EQ(cfgIn.voiceVolume, 1.f);
    ASSERT_EQ(cfgIn.voiceMaxDistMeters, 28.f);

    client.Stop();
    host.Stop();
    std::cout << "[PASS] TestUdpTransportLoopback (Ch0+Ch1+Ch2+Config, port " << port << ")\n";
    return true;
}

// ============================================================================
// TEST 6: 3D Proximity Voice Chat (IMA-ADPCM + 3D Panning) + Steam P2P Loopback
// ============================================================================
bool TestVoiceAndSteamP2P() {
    // Native step contact, packet loss, repeated snapshots, counter wrap, other surfaces.
    {
        steps::Sender sender;
        steps::Receiver receiver;
        net::PacketPlayerState state{};
        auto sample = [&](float dx, float contact, steps::Surface floor, uint16_t flags = 0) {
            state.timestampMs += 50;
            state.posX += dx;
            state.moveFlags = flags;
            state.moveFlags |= sender.Sample(state, floor, contact);
            return receiver.Consume(state);
        };
        ASSERT_TRUE(!sample(0, 0, steps::Surface::Wood));
        ASSERT_TRUE(sample(6, 1, steps::Surface::HollowWood));
        ASSERT_TRUE(state.moveFlags & net::MF_HollowWood);
        ASSERT_TRUE(!sample(5, 1, steps::Surface::HollowWood));
        steps::Receiver missedFirst;
        ASSERT_TRUE(missedFirst.Consume(state));
        ASSERT_TRUE(!missedFirst.Consume(state));
        ASSERT_TRUE(!sample(5, 2, steps::Surface::Other));
        ASSERT_TRUE(!sample(10, 3, steps::Surface::Wood, net::MF_InAir));
        ASSERT_TRUE(!sample(10, 4, steps::Surface::Wood, net::MF_Dead));
        ASSERT_TRUE(!sample(10, 5, steps::Surface::Wood, net::MF_Hiding));
        ASSERT_TRUE(!sample(1000, 6, steps::Surface::Wood));
        for (int i = 0; i < 10; ++i) {
            state.timestampMs += 160;
            ASSERT_TRUE(sample(25, 7.f+i, steps::Surface::Wood, net::MF_Sprinting));
            ASSERT_TRUE(state.moveFlags & net::MF_RunningStep);
        }
        for (int i = 0; i < 20; ++i) ASSERT_TRUE(!sample(0, 16, steps::Surface::Wood));
        for (int i = 0; i < 8; ++i) ASSERT_TRUE(!sample(10, 16, steps::Surface::Wood));
        ASSERT_TRUE(sample(10, 16, steps::Surface::Wood));
        ASSERT_TRUE(!(state.moveFlags & net::MF_RunningStep));
        sender = {};
        receiver = {};
        ASSERT_TRUE(!sample(0, -1, steps::Surface::Beam));
        for (int i = 0; i < 5; ++i) ASSERT_TRUE(!sample(9, -1, steps::Surface::Beam));
        ASSERT_TRUE(sample(9, -1, steps::Surface::Beam));
        ASSERT_TRUE(state.moveFlags & net::MF_HollowWood);
        for (int i = 0; i < 15; ++i) ASSERT_TRUE(!sample(0, -1, steps::Surface::Beam));
    }
    using namespace sync_policy;
    const Music chase{3, 240.f}, silence{0, 9000.f};
    ASSERT_TRUE(ResolveMusic(chase, silence, true, false).state == 0);
    ASSERT_TRUE(ResolveMusic(chase, silence, true, true).distance == 240.f);
    ASSERT_TRUE(ResolveMusic(silence, chase, false, false).state == 0);
    ASSERT_TRUE(ResolveMusic(silence, chase, true, true).state == 3);
    ASSERT_TRUE(ResolveMusic(chase, {3, 80.f}, true, true).distance == 80.f);
    ASSERT_TRUE(SendMusic(silence, {255, 0.f}, 0.f));
    ASSERT_TRUE(SendMusic(silence, silence, .81f));
    ASSERT_TRUE(!SendMusic(silence, silence, .1f));
    ASSERT_TRUE(SendMusic(chase, {3, 350.f}, .1f));
    ASSERT_TRUE(!ValidMusic({4, 0.f}) && !ValidMusic({1, NAN}));
    ASSERT_TRUE(IsMusicCue("AkEvent OL2_MU_Test.MU_Intro"));
    ASSERT_TRUE(!IsMusicCue("AkEvent OL2_MU_Test.MU_HOME_MENU"));
    ASSERT_TRUE(!IsMusicCue("AkEvent OL2_FX.Footstep"));
    ASSERT_TRUE(!IsMusicCue("Object OL2_MU_Test.MU_Intro"));
    CueHistory cues;
    cues.Remember("intro", true, 1.f);
    ASSERT_TRUE(cues.ConsumeDuplicate("intro", false, 1.1f));
    ASSERT_TRUE(!cues.ConsumeDuplicate("intro", false, 1.2f));
    cues.Remember("intro", false, 2.f);
    ASSERT_TRUE(!cues.ConsumeDuplicate("intro", false, 2.1f));
    ASSERT_TRUE(cues.ConsumeDuplicate("intro", true, 2.2f));
    cues.Remember("intro", true, 3.f);
    ASSERT_TRUE(!cues.ConsumeDuplicate("intro", false, 5.f));
    // 1. Test kodeka IMA-ADPCM 4:1 (320 probek 16 kHz -> 160 B -> dekodowanie, SNR > 20 dB)
    int16_t origPcm[VoiceChat::kFrameSamples]{};
    int16_t decPcm[VoiceChat::kFrameSamples]{};
    constexpr double kPi = 3.14159265358979323846;
    for (size_t i = 0; i < VoiceChat::kFrameSamples; ++i) {
        double t = static_cast<double>(i) / static_cast<double>(VoiceChat::kSampleRate);
        double s = 14000.0 * std::sin(2.0 * kPi * 440.0 * t) + 5000.0 * std::sin(2.0 * kPi * 880.0 * t);
        origPcm[i] = static_cast<int16_t>(s);
    }
    int32_t pred = 0, step = 0;
    net::PacketVoiceData vpkt{};
    vpkt.seq   = 42;
    vpkt.flags = 1;
    VoiceChat::EncodeFrame(origPcm, VoiceChat::kFrameSamples, pred, step, vpkt);
    ASSERT_EQ(vpkt.sampleCount, static_cast<uint16_t>(320));
    ASSERT_EQ(vpkt.encodedBytes, static_cast<uint16_t>(160));

    size_t decodedN = VoiceChat::DecodeFrame(vpkt, decPcm, VoiceChat::kFrameSamples);
    ASSERT_EQ(decodedN, VoiceChat::kFrameSamples);

    double sigPow = 0.0, errPow = 0.0;
    for (size_t i = 0; i < VoiceChat::kFrameSamples; ++i) {
        double a = static_cast<double>(origPcm[i]);
        double e = a - static_cast<double>(decPcm[i]);
        sigPow += a * a;
        errPow += e * e;
    }
    double snrDb = 10.0 * std::log10(sigPow / std::max(1.0, errPow));
    ASSERT_TRUE(snrDb > 20.0);

    // 2. Test panoramowania 3D stereo + tlumienia dystansu UE3 (X=Fwd, Y=Right, Z=Up)
    ue3::FVector  camLoc{ 0.0f, 0.0f, 160.0f };
    ue3::FRotator camRot{ 0, 0, 0 }; // Patrzy wzdluz +X, prawe ucho w strone +Y
    float gL = 0.0f, gR = 0.0f;

    // Przed graczem (1.5m) -> symetrycznie L == R
    VoiceChat::ComputeSpatialGains(camLoc, camRot, { 150.0f, 0.0f, 160.0f }, 28.0f, 1.0f, gL, gR);
    ASSERT_TRUE(std::fabs(gL - gR) < 0.05f && gL > 0.85f);

    // Po prawej stronie (+Y = 400 cm = 4m) -> prawy kanal znacznie glosniejszy od lewego
    VoiceChat::ComputeSpatialGains(camLoc, camRot, { 0.0f, 400.0f, 160.0f }, 28.0f, 1.0f, gL, gR);
    ASSERT_TRUE(gR > gL * 3.0f && gR > 0.5f);

    // Po lewej stronie (-Y = -400 cm = 4m) -> lewy kanal znacznie glosniejszy od prawego
    VoiceChat::ComputeSpatialGains(camLoc, camRot, { 0.0f, -400.0f, 160.0f }, 28.0f, 1.0f, gL, gR);
    ASSERT_TRUE(gL > gR * 3.0f && gL > 0.5f);

    // Poza zasiegiem (35m > 28m) -> pelna cisza
    VoiceChat::ComputeSpatialGains(camLoc, camRot, { 3500.0f, 0.0f, 160.0f }, 28.0f, 1.0f, gL, gR);
    ASSERT_TRUE(gL == 0.0f && gR == 0.0f);

    // 3. Test transportu Steam P2P (StartSteamP2P + Handshake.steamId + Channel::Voice)
    struct FakeP2PFrame {
        uint64_t             from = 0;
        std::vector<uint8_t> data;
    };
    const uint64_t kHostSteamId   = 76561198011111111ULL;
    const uint64_t kClientSteamId = 76561198022222222ULL;
    std::deque<FakeP2PFrame> toHostQ, toClientQ;

    uint32_t clientSession = 0; // sesja z ostatniej ramki klienta, potrzebna do recznie budowanych pakietow
    net::UdpTransport p2pHost, p2pClient;
    ASSERT_TRUE(p2pHost.StartSteamP2P(
        true, 0,
        [&](uint64_t peer, const uint8_t* d, size_t l, bool) {
            if (peer == kClientSteamId) toClientQ.push_back({ kHostSteamId, std::vector<uint8_t>(d, d + l) });
            return true;
        },
        [&](uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender) {
            if (toHostQ.empty()) return false;
            auto f = std::move(toHostQ.front());
            toHostQ.pop_front();
            outLen = std::min(cap, f.data.size());
            std::memcpy(buf, f.data.data(), outLen);
            outSender = f.from;
            return true;
        }));
    ASSERT_TRUE(p2pClient.StartSteamP2P(
        false, kHostSteamId,
        [&](uint64_t peer, const uint8_t* d, size_t l, bool) {
            net::WireHeader sent{};
            std::memcpy(&sent, d, sizeof(sent));
            clientSession = sent.session;
            if (peer == kHostSteamId) toHostQ.push_back({ kClientSteamId, std::vector<uint8_t>(d, d + l) });
            return true;
        },
        [&](uint8_t* buf, size_t cap, size_t& outLen, uint64_t& outSender) {
            if (toClientQ.empty()) return false;
            auto f = std::move(toClientQ.front());
            toClientQ.pop_front();
            outLen = std::min(cap, f.data.size());
            std::memcpy(buf, f.data.data(), outLen);
            outSender = f.from;
            return true;
        }));

    net::PacketHandshake hs{};
    hs.steamId = kClientSteamId;
    std::strncpy(hs.playerName, "SteamKolega", sizeof(hs.playerName) - 1);
    p2pClient.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));
    p2pClient.QueueVoice(vpkt);

    net::PacketMusicSync mus{};
    mus.kind       = 0;
    mus.musicState = 3; // Chase
    mus.aiDistance = 420.0f;
    p2pHost.QueueReliable(net::PacketType::MusicSync, &mus, sizeof(mus));

    net::PacketKismetSync kis{};
    kis.objHash = Fnv1a64("OLSeqEvent_Door PersistentLevel.Main_Sequence.OLSeqEvent_Door_10");
    kis.kind    = net::KismetSyncKind::SeqEventOutput;
    kis.linkIdx = 0;
    p2pClient.QueueReliable(net::PacketType::KismetSync, &kis, sizeof(kis));

    net::PacketArrowSync arr{};
    arr.action      = net::ArrowSyncAction::Launch;
    arr.hostEnemyId = 1;
    arr.flags       = 3;
    arr.targetX     = -93050.0f;
    arr.targetY     = 70219.0f;
    arr.targetZ     = -7073.0f;
    p2pHost.QueueReliable(net::PacketType::ArrowSync, &arr, sizeof(arr));

    for (int i = 0; i < 8; ++i) {
        p2pClient.PumpExternalIO();
        p2pHost.PumpExternalIO();
    }
    ASSERT_TRUE(p2pHost.IsConnected());
    ASSERT_TRUE(p2pClient.IsConnected());

    auto rels = p2pHost.DrainIncomingReliable();
    bool gotSteamHs = false, gotKismet = false;
    for (const auto& m : rels) {
        if (m.type == net::PacketType::Handshake && m.payload.size() == sizeof(net::PacketHandshake)) {
            net::PacketHandshake rxHs{};
            std::memcpy(&rxHs, m.payload.data(), sizeof(rxHs));
            ASSERT_EQ(rxHs.steamId, kClientSteamId);
            ASSERT_EQ(std::string(rxHs.playerName), std::string("SteamKolega"));
            gotSteamHs = true;
        } else if (m.type == net::PacketType::KismetSync && m.payload.size() == sizeof(net::PacketKismetSync)) {
            net::PacketKismetSync rxK{};
            std::memcpy(&rxK, m.payload.data(), sizeof(rxK));
            ASSERT_EQ(rxK.objHash, kis.objHash);
            ASSERT_EQ(static_cast<int>(rxK.kind), static_cast<int>(net::KismetSyncKind::SeqEventOutput));
            gotKismet = true;
        }
    }
    ASSERT_TRUE(gotSteamHs);
    ASSERT_TRUE(gotKismet);

    auto cliRels = p2pClient.DrainIncomingReliable();
    bool gotMusic = false, gotArrow = false;
    for (const auto& m : cliRels) {
        if (m.type == net::PacketType::MusicSync && m.payload.size() == sizeof(net::PacketMusicSync)) {
            net::PacketMusicSync rxM{};
            std::memcpy(&rxM, m.payload.data(), sizeof(rxM));
            ASSERT_EQ(rxM.musicState, static_cast<uint8_t>(3));
            ASSERT_TRUE(std::fabs(rxM.aiDistance - 420.0f) < 0.1f);
            gotMusic = true;
        } else if (m.type == net::PacketType::ArrowSync && m.payload.size() == sizeof(net::PacketArrowSync)) {
            net::PacketArrowSync rxA{};
            std::memcpy(&rxA, m.payload.data(), sizeof(rxA));
            ASSERT_EQ(rxA.hostEnemyId, static_cast<uint32_t>(1));
            ASSERT_EQ(rxA.flags, static_cast<uint8_t>(3));
            gotArrow = true;
        }
    }
    ASSERT_TRUE(gotMusic);
    ASSERT_TRUE(gotArrow);

    auto voices = p2pHost.DrainIncomingVoice();
    ASSERT_EQ(voices.size(), size_t(1));
    ASSERT_EQ(voices[0].seq, static_cast<uint16_t>(42));
    ASSERT_EQ(voices[0].encodedBytes, static_cast<uint16_t>(160));

    // Delay the first packet of a burst larger than the reorder buffer.
    // Later ACKs alone must not advance the send window past the gap.
    toHostQ.clear();
    toClientQ.clear();
    for (int i = 0; i < 145; ++i) {
        net::PacketChatMessage chat{};
        std::snprintf(chat.text, sizeof(chat.text), "chat-%d", i);
        p2pClient.QueueReliable(net::PacketType::ChatMessage, &chat, sizeof(chat));
    }
    p2pClient.PumpExternalIO();
    ASSERT_TRUE(toHostQ.size() >= 2 && toHostQ.size() <= 65);
    auto delayed = std::move(toHostQ.front());
    toHostQ.pop_front();
    toHostQ.push_back(toHostQ.front());
    p2pHost.PumpExternalIO();
    p2pHost.PumpExternalIO();
    ASSERT_TRUE(p2pHost.DrainIncomingReliable().empty());
    p2pClient.PumpExternalIO();
    p2pClient.PumpExternalIO();
    toHostQ.push_front(delayed);
    toHostQ.push_front(delayed);
    for (int i = 0; i < 12; ++i) {
        p2pHost.PumpExternalIO();
        p2pClient.PumpExternalIO();
    }
    auto ordered = p2pHost.DrainIncomingReliable();
    ASSERT_EQ(ordered.size(), size_t(145));
    for (size_t i = 0; i < ordered.size(); ++i) {
        net::PacketChatMessage chat{};
        ASSERT_EQ(ordered[i].payload.size(), sizeof(chat));
        std::memcpy(&chat, ordered[i].payload.data(), sizeof(chat));
        ASSERT_EQ(std::string(chat.text), "chat-" + std::to_string(i));
    }

    auto enqueue = [&](uint64_t from, net::Channel ch, net::PacketType type, uint16_t seq,
                       const void* data, size_t n) {
        net::WireHeader hdr{};
        hdr.channel = ch;
        hdr.type = type;
        hdr.seq = seq;
        hdr.session = clientSession;
        std::vector<uint8_t> bytes(sizeof(hdr) + n);
        std::memcpy(bytes.data(), &hdr, sizeof(hdr));
        std::memcpy(bytes.data() + sizeof(hdr), data, n);
        toHostQ.push_back({from, std::move(bytes)});
    };
    net::PacketPlayerState state{};
    state.timestampMs = 99;
    net::PacketAISnapshot snap{};
    snap.count = 1;
    enqueue(kClientSteamId, net::Channel::Voice, net::PacketType::VoiceData, 42, &vpkt, sizeof(vpkt)-1);
    enqueue(kClientSteamId, net::Channel::AISnapshot, net::PacketType::AISnapshot, 23, &snap, 1);
    enqueue(kClientSteamId, net::Channel::UnreliableSeq, net::PacketType::PlayerState, 99, &state, sizeof(state)-1);
    enqueue(kClientSteamId+1, net::Channel::UnreliableSeq, net::PacketType::PlayerState, 99, &state, sizeof(state));
    p2pHost.PumpExternalIO();
    ASSERT_TRUE(p2pHost.DrainIncomingVoice().empty());
    ASSERT_TRUE(!p2pHost.TryGetAISnapshot(snap));
    ASSERT_TRUE(!p2pHost.TryGetRemotePlayerState(state));
    enqueue(kClientSteamId, net::Channel::UnreliableSeq, net::PacketType::PlayerState, 5, &state, sizeof(state));
    p2pHost.PumpExternalIO();
    ASSERT_TRUE(p2pHost.TryGetRemotePlayerState(state));
    ASSERT_EQ(state.timestampMs, 99u);

    // Rejoining must start a fresh sequence space, even with packets still queued.
    p2pHost.QueueVoice(vpkt);
    p2pHost.QueueReliable(net::PacketType::MusicSync, &mus, sizeof(mus));
    p2pHost.SetSteamPeer(0);
    ASSERT_TRUE(!p2pHost.IsConnected() && !p2pHost.TryGetRemotePlayerState(state));
    toClientQ.clear();
    p2pHost.SetSteamPeer(kClientSteamId);
    clientSession ^= 0x5A5A5A5Au;
    std::memset(hs.playerName, 'x', sizeof(hs.playerName));
    enqueue(kClientSteamId, net::Channel::ReliableOrd, net::PacketType::Handshake, 1, &hs, sizeof(hs));
    p2pHost.PumpExternalIO();
    ASSERT_TRUE(p2pHost.IsConnected());
    ASSERT_TRUE(p2pHost.DrainIncomingReliable(net::DrainMode::DuringTravel).empty());
    ASSERT_TRUE(p2pHost.DrainIncomingReliable(net::DrainMode::DuringTravel).empty());
    auto fresh = p2pHost.DrainIncomingReliable();
    ASSERT_EQ(fresh.size(), size_t(1));
    std::memcpy(&hs, fresh.front().payload.data(), sizeof(hs));
    ASSERT_TRUE(hs.playerName[sizeof(hs.playerName) - 1] == '\0');
    for (const auto& frame : toClientQ) {
        net::WireHeader hdr{};
        std::memcpy(&hdr, frame.data.data(), sizeof(hdr));
        ASSERT_TRUE(hdr.flags != net::WF_None); // tylko ACK i ping, zadnych danych poprzedniego lacza
    }

    // Out-of-window packets must not be ACKed. Retry once the gap closes.
    toClientQ.clear();
    enqueue(kClientSteamId, net::Channel::ReliableOrd, net::PacketType::MusicSync, 66, &mus, sizeof(mus));
    p2pHost.PumpExternalIO();
    for (const auto& frame : toClientQ) {
        net::WireHeader hdr{};
        std::memcpy(&hdr, frame.data.data(), sizeof(hdr));
        ASSERT_TRUE(!(hdr.flags & net::WF_Ack) || hdr.ackSeq != 66);
    }
    for (int seq = 2; seq <= 66; ++seq)
        enqueue(kClientSteamId, net::Channel::ReliableOrd, net::PacketType::MusicSync, seq, &mus, sizeof(mus));
    p2pHost.PumpExternalIO();
    p2pHost.PumpExternalIO();
    ASSERT_EQ(p2pHost.DrainIncomingReliable().size(), size_t(65));

    // A sequence number of zero is valid after wrap-around.
    for (uint16_t seq : {65534, 65535, 0, 1, 65535}) {
        state.timestampMs = seq;
        enqueue(kClientSteamId, net::Channel::UnreliableSeq, net::PacketType::PlayerState, seq, &state, sizeof(state));
    }
    p2pHost.PumpExternalIO();
    ASSERT_TRUE(p2pHost.TryGetRemotePlayerState(state));
    ASSERT_EQ(state.timestampMs, 1u);

    p2pClient.Stop();
    p2pHost.Stop();
    std::cout << "[PASS] TestVoiceAndSteamP2P (IMA-ADPCM SNR=" << snrDb << " dB, 3D Pan L/R + Steam P2P Voice/Music/Kismet/Arrow)\n";
    return true;
}

// ============================================================================
// TEST 7: Smart 2P AI Director (Aggro, Pack Split, Hiding/LKP, Hysteresis) + Damage Isolation + Protocol v10
// ============================================================================
bool TestSmartAIDirectorAndDamageIsolation() {
    using sync_policy::CanRedirect;
    ASSERT_TRUE(CanRedirect(3, 3, true, 2500.f, 1.f));
    ASSERT_TRUE(!CanRedirect(9, 3, true, 2500.f, 1.f));
    ASSERT_TRUE(!CanRedirect(-1, -1, true, 2500.f, 1.f));
    ASSERT_TRUE(!CanRedirect(3, 3, false, 2500.f, 1.f));
    ASSERT_TRUE(!CanRedirect(3, 3, true, 2500.f, -200.f));
    ASSERT_TRUE(!CanRedirect(3, 3, true, 1300.f * 1300.f, 0.f));
    ASSERT_TRUE(!CanRedirect(3, 3, true, NAN, 0.f));
    // 1. Pakowanie aktywnosci bota i celu Smart AI w 1 bajcie AIActorState::botActivity (rozmiar 72B bez zmian)
    for (uint8_t act = 0; act <= 12; ++act) {
        for (uint8_t tgt = 0; tgt <= 2; ++tgt) {
            uint8_t packed = net::PackBotActivityAndTarget(act, tgt);
            ASSERT_EQ(net::UnpackBotActivity(packed), act);
            ASSERT_EQ(net::UnpackBotTargetPlayer(packed), tgt);
        }
    }

    // 2. Klient sprintujacy blizej wroga przebija kucajacego Hosta
    SmartEnemyBrain brainA{};
    ue3::FVector enemyPos{ 0.0f, 0.0f, 0.0f };
    AIPlayerSensor hostCrouch{};
    hostCrouch.valid     = true;
    hostCrouch.pos       = { 480.0f, 0.0f, 0.0f };
    hostCrouch.speed2D   = 0.0f;
    hostCrouch.moveFlags = net::MF_Crouching;

    AIPlayerSensor clientSprint{};
    clientSprint.valid     = true;
    clientSprint.pos       = { 650.0f, 50.0f, 0.0f };
    clientSprint.speed2D   = 520.0f;
    clientSprint.moveFlags = net::MF_Sprinting;

    auto d1 = SmartAIDirector::EvaluateEnemy(brainA, enemyPos, 0.0f, hostCrouch, clientSprint, 0, 0, 10.0f);
    ASSERT_EQ(d1.targetPlayer, static_cast<uint8_t>(AI_TARGET_CLIENT));
    ASSERT_EQ(d1.mode, static_cast<uint8_t>(AI_MODE_CHASE_CLIENT));
    ASSERT_TRUE(d1.urgentChase);

    // 3. Histereza (brak ping-ponga w ciagu 2.5s), gdy Host podejdzie lekko blizej na 450cm
    AIPlayerSensor hostWalk = hostCrouch;
    hostWalk.pos       = { 450.0f, 0.0f, 0.0f };
    hostWalk.speed2D   = 180.0f;
    hostWalk.moveFlags = net::MF_None;
    auto d2 = SmartAIDirector::EvaluateEnemy(brainA, enemyPos, 0.0f, hostWalk, clientSprint, 0, 0, 10.8f);
    ASSERT_EQ(d2.targetPlayer, static_cast<uint8_t>(AI_TARGET_CLIENT));

    // 4. Przelaczenie awaryjne: Host wbiega prosto przed wroga (<2.6m) gdy Klient uciekl na 9m!
    AIPlayerSensor hostInFace = hostWalk;
    hostInFace.pos       = { 190.0f, 0.0f, 0.0f };
    hostInFace.speed2D   = 500.0f;
    hostInFace.moveFlags = net::MF_Sprinting;
    AIPlayerSensor clientFar = clientSprint;
    clientFar.pos        = { 900.0f, 0.0f, 0.0f };
    auto d3 = SmartAIDirector::EvaluateEnemy(brainA, enemyPos, 0.0f, hostInFace, clientFar, 0, 0, 11.2f);
    ASSERT_EQ(d3.targetPlayer, static_cast<uint8_t>(AI_TARGET_HOST));
    ASSERT_TRUE(d3.targetSwitched);

    // 5. Koordynacja watahy (Pack Split): wrog B widzi ze wrog A juz goni Hosta -> oskrzydla i goni Klienta!
    SmartEnemyBrain brainB{};
    AIPlayerSensor hostMid{};
    hostMid.valid     = true;
    hostMid.pos       = { 500.0f, 0.0f, 0.0f };
    hostMid.speed2D   = 250.0f;
    AIPlayerSensor clientMid{};
    clientMid.valid   = true;
    clientMid.pos     = { 580.0f, 40.0f, 0.0f };
    clientMid.speed2D = 250.0f;
    auto dSplit = SmartAIDirector::EvaluateEnemy(brainB, enemyPos, 0.0f, hostMid, clientMid, 1, 0, 20.0f);
    ASSERT_EQ(dSplit.targetPlayer, static_cast<uint8_t>(AI_TARGET_CLIENT));

    // 6. Ukrywanie sie + pamiec LKP Klienta: Klient zniknal daleko za rogiem -> wrog szuka go przez <5s (INVESTIGATE_LKP)!
    SmartEnemyBrain brainC{};
    AIPlayerSensor noHost{};
    auto dSee = SmartAIDirector::EvaluateEnemy(brainC, enemyPos, 0.0f, noHost, clientMid, 0, 0, 30.0f);
    ASSERT_EQ(dSee.targetPlayer, static_cast<uint8_t>(AI_TARGET_CLIENT));
    AIPlayerSensor clientHiddenFar{};
    clientHiddenFar.valid     = true;
    clientHiddenFar.pos       = { 1200.0f, 0.0f, 0.0f };
    clientHiddenFar.moveFlags = net::MF_Hiding;
    auto dLkp = SmartAIDirector::EvaluateEnemy(brainC, enemyPos, 0.0f, noHost, clientHiddenFar, 0, 0, 33.0f);
    ASSERT_EQ(dLkp.mode, static_cast<uint8_t>(AI_MODE_INVESTIGATE_LKP));
    ASSERT_TRUE(dLkp.hasMoveGoal);

    // 7. 100% Izolacja obrazen (gdy Gracz 1 dostaje cios, Gracz 2 NIE dostaje, i odwrotnie!)
    // - Klient blokuje kazdy lokalny cios wroga, dopoki applyingRemoteEnemyDamage == false
    ASSERT_TRUE(SmartAIDirector::ShouldBlockEnemyDamage(false, AI_TARGET_HOST, false));
    ASSERT_TRUE(SmartAIDirector::ShouldBlockEnemyDamage(false, AI_TARGET_CLIENT, false));
    ASSERT_TRUE(!SmartAIDirector::ShouldBlockEnemyDamage(false, AI_TARGET_CLIENT, true));
    // - Host przepuszcza cios wroga celujacego w Hosta, a blokuje cios wroga atakujacego Klienta!
    ASSERT_TRUE(!SmartAIDirector::ShouldBlockEnemyDamage(true, AI_TARGET_HOST, false));
    ASSERT_TRUE(!SmartAIDirector::ShouldBlockEnemyDamage(true, AI_TARGET_NONE, false));
    ASSERT_TRUE(SmartAIDirector::ShouldBlockEnemyDamage(true, AI_TARGET_CLIENT, false));

    // 8. Flagi 3-czesciowego zamka drzwi (LockPartA/B/C + bKnownLocked)
    net::PacketDoorEvent de{};
    de.flags = net::DF_Locked | net::DF_HasLockA | net::DF_HasLockB | net::DF_HasLockC | net::DF_KnownLocked;
    ASSERT_TRUE((de.flags & net::DF_HasLockB) != 0);
    ASSERT_TRUE((de.flags & net::DF_HasLockC) != 0);
    ASSERT_TRUE((de.flags & net::DF_KnownLocked) != 0);

    std::cout << "[PASS] TestSmartAIDirectorAndDamageIsolation (Threat, Hysteresis, PackSplit, LKP, DamageIsolation, DoorLocks)\n";
    return true;
}

// Dwa transporty polaczone kolejkami w pamieci. Ramki mozna podgladac, gubic i opozniac.
struct FakeLink {
    struct Frame { uint64_t from; std::vector<uint8_t> data; };
    std::deque<Frame> toHost, toClient;
    net::UdpTransport host, client;
    std::function<bool(bool toHostDir)> drop;
    static constexpr uint64_t kHost = 76561198000000001ULL, kClient = 76561198000000002ULL;

    auto Sender(std::deque<Frame>& queue, uint64_t self, bool toHostDir) {
        return [this, &queue, self, toHostDir](uint64_t, const uint8_t* d, size_t n, bool) {
            if (!drop || !drop(toHostDir)) queue.push_back({ self, std::vector<uint8_t>(d, d + n) });
            return true;
        };
    }
    static auto Receiver(std::deque<Frame>& queue) {
        return [&queue](uint8_t* buf, size_t cap, size_t& n, uint64_t& from) {
            if (queue.empty()) return false;
            n = std::min(cap, queue.front().data.size());
            std::memcpy(buf, queue.front().data.data(), n);
            from = queue.front().from;
            queue.pop_front();
            return true;
        };
    }
    void StartHost()   { host.StartSteamP2P(true, 0, Sender(toClient, kHost, false), Receiver(toHost)); }
    void StartClient() {
        client.StartSteamP2P(false, kHost, Sender(toHost, kClient, true), Receiver(toClient));
        net::PacketHandshake hs{};
        std::strcpy(hs.playerName, "Klient");
        client.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));
    }
    void Pump(int n = 8) {
        for (int i = 0; i < n; ++i) { client.PumpExternalIO(); host.PumpExternalIO(); }
    }
    bool Up() const { return host.IsConnected() && client.IsConnected(); }
};

bool SendAndExpectChat(net::UdpTransport& from, net::UdpTransport& to, const std::function<void()>& pump, const char* text) {
    to.DrainIncomingReliable();
    net::PacketChatMessage chat{};
    std::strncpy(chat.text, text, sizeof(chat.text) - 1);
    from.QueueReliable(net::PacketType::ChatMessage, &chat, sizeof(chat));
    pump();
    int hits = 0;
    for (const auto& m : to.DrainIncomingReliable()) {
        if (m.type != net::PacketType::ChatMessage) continue;
        std::memcpy(&chat, m.payload.data(), sizeof(chat));
        hits += std::string(chat.text) == text;
    }
    return hits == 1;
}

// ============================================================================
// TEST 8: sesje, Bye, restart jednej ze stron, zla wersja, laczenie nadmiarowych stanow
// ============================================================================
bool TestLinkLifecycle() {
    FakeLink link;
    auto pump = [&] { link.Pump(); };
    link.StartHost();
    link.StartClient();
    link.Pump();
    ASSERT_TRUE(link.Up());
    ASSERT_EQ(link.host.LinkEpoch(), 1u);
    ASSERT_TRUE(link.host.RttMs() >= 0 && link.client.RttMs() >= 0);

    // Pozegnanie: druga strona wie od razu, bez czekania na timeout.
    link.client.Stop();
    link.host.PumpExternalIO();
    ASSERT_TRUE(!link.host.IsConnected());
    ASSERT_TRUE(link.host.TakeNotice() == net::LinkNotice::PeerLeft);
    ASSERT_TRUE(link.host.TakeNotice() == net::LinkNotice::None);

    // Ten sam gracz wraca. Nowe lacze musi dzialac w obie strony.
    link.toClient.clear();
    link.StartClient();
    link.Pump();
    ASSERT_TRUE(link.Up());
    ASSERT_TRUE(SendAndExpectChat(link.client, link.host, pump, "po powrocie"));
    ASSERT_TRUE(SendAndExpectChat(link.host, link.client, pump, "odpowiedz"));

    // Awaria klienta (brak Bye): host przyjmuje nowa sesje tego samego gracza.
    link.drop = [](bool) { return true; };
    link.client.Stop();
    link.drop = nullptr;
    link.toClient.clear();
    const uint32_t before = link.host.LinkEpoch();
    link.StartClient();
    link.Pump();
    ASSERT_TRUE(link.Up());
    ASSERT_EQ(link.host.LinkEpoch(), before + 1);
    ASSERT_TRUE(link.host.TakeNotice() == net::LinkNotice::PeerRestarted);
    ASSERT_TRUE(SendAndExpectChat(link.client, link.host, pump, "po awarii klienta"));

    // Awaria hosta: klient sam zaczyna nowe lacze, gdy host nie zna jego sesji.
    link.drop = [](bool) { return true; };
    link.host.Stop();
    link.drop = nullptr;
    link.toHost.clear();
    link.toClient.clear();
    link.StartHost();
    net::PacketPlayerState state{};
    for (int i = 0; i < 6; ++i) { link.client.QueueLocalPlayerState(state); link.Pump(2); }
    ASSERT_TRUE(link.Up());
    ASSERT_TRUE(SendAndExpectChat(link.client, link.host, pump, "po awarii hosta"));
    ASSERT_TRUE(SendAndExpectChat(link.host, link.client, pump, "host znow dziala"));

    // Spozniony handshake starej sesji i ramki obcej sesji nie zrywaja lacza.
    net::WireHeader stray{};
    stray.flags   = net::WF_Bye;
    stray.session = 0x01020304;
    link.toHost.push_back({ FakeLink::kClient, std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&stray),
                                                                    reinterpret_cast<uint8_t*>(&stray) + sizeof(stray)) });
    link.Pump();
    ASSERT_TRUE(link.Up());

    // Kolejka przed wyslaniem: jeden stan na drzwi, ostatni wygrywa, inne pakiety nietkniete.
    link.host.DrainIncomingReliable();
    net::PacketDoorEvent door{};
    for (int i = 0; i < 100; ++i) {
        door.actorHash = 1 + i % 2;
        door.openRatio = static_cast<float>(i);
        link.client.QueueReliable(net::PacketType::DoorEvent, &door, sizeof(door));
    }
    net::PacketKismetSync kismet{};
    for (int i = 0; i < 3; ++i) link.client.QueueReliable(net::PacketType::KismetSync, &kismet, sizeof(kismet));
    link.Pump();
    std::vector<float> ratios;
    int kismets = 0;
    for (const auto& m : link.host.DrainIncomingReliable()) {
        if (m.type == net::PacketType::DoorEvent) {
            std::memcpy(&door, m.payload.data(), sizeof(door));
            ratios.push_back(door.openRatio);
        }
        kismets += m.type == net::PacketType::KismetSync;
    }
    ASSERT_EQ(ratios.size(), size_t(2));
    ASSERT_TRUE(ratios[0] == 98.0f && ratios[1] == 99.0f);
    ASSERT_EQ(kismets, 3);

    // Inna wersja moda: czytelny powod zamiast wiecznego "laczenia".
    FakeLink old;
    old.StartHost();
    net::WireHeader v10{};
    v10.version = 10;
    old.toHost.push_back({ FakeLink::kClient, std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&v10),
                                                                   reinterpret_cast<uint8_t*>(&v10) + 10) });
    old.host.PumpExternalIO();
    ASSERT_TRUE(!old.host.IsConnected());
    ASSERT_TRUE(old.host.TakeNotice() == net::LinkNotice::VersionMismatch);
    ASSERT_EQ(old.host.PeerVersion(), 10);

    std::cout << "[PASS] TestLinkLifecycle (Bye, restart klienta i hosta, obce sesje, koalescencja, wersja)\n";
    return true;
}

// ============================================================================
// TEST 9: 30 % strat w obie strony - kolejnosc i kompletnosc kanalu niezawodnego
// ============================================================================
bool TestLossyLink() {
    FakeLink link;
    uint32_t rng = 12345;
    link.drop = [&](bool) {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 16) % 100 < 30;
    };
    link.StartHost();
    link.StartClient();
    const auto start = std::chrono::steady_clock::now();
    auto expired = [&] { return std::chrono::steady_clock::now() - start > std::chrono::seconds(15); };
    auto step = [&] {
        link.Pump(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    while (!link.Up() && !expired()) step();
    ASSERT_TRUE(link.Up());

    constexpr int kCount = 200;
    for (int i = 0; i < kCount; ++i) {
        net::PacketChatMessage chat{};
        std::snprintf(chat.text, sizeof(chat.text), "%d", i);
        link.client.QueueReliable(net::PacketType::ChatMessage, &chat, sizeof(chat));
        link.host.QueueReliable(net::PacketType::ChatMessage, &chat, sizeof(chat));
    }
    int nextHost = 0, nextClient = 0;
    bool inOrder = true;
    auto check = [&](net::UdpTransport& t, int& next) {
        for (const auto& m : t.DrainIncomingReliable()) {
            if (m.type != net::PacketType::ChatMessage) continue;
            net::PacketChatMessage chat{};
            std::memcpy(&chat, m.payload.data(), sizeof(chat));
            inOrder &= std::atoi(chat.text) == next++;
        }
    };
    while ((nextHost < kCount || nextClient < kCount) && !expired()) {
        step();
        check(link.host, nextHost);
        check(link.client, nextClient);
    }
    ASSERT_TRUE(inOrder);
    ASSERT_EQ(nextHost, kCount);
    ASSERT_EQ(nextClient, kCount);

    // Pomiar strat na kanale stanu gracza
    net::PacketPlayerState state{};
    for (int i = 0; i < 400; ++i) { link.client.QueueLocalPlayerState(state); link.Pump(1); }
    ASSERT_TRUE(link.host.LossPercent() >= 15 && link.host.LossPercent() <= 45);
    std::cout << "[PASS] TestLossyLink (" << 2 * kCount << " pakietow w kolejnosci przy 30% strat, pomiar "
              << link.host.LossPercent() << "%)\n";
    return true;
}

// ============================================================================
// TEST 10: prawdziwe gniazda UDP - wyszukiwanie w LAN, zajety host, restart hosta
// ============================================================================
bool TestUdpReconnectAndDiscovery() {
    auto waitFor = [](const std::function<bool()>& ready, int ms) {
        for (int i = 0; i < ms / 10; ++i) {
            if (ready()) return true; // dokladnie raz: warunek moze zuzywac wynik
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    net::UdpTransport host, client, third;
    ASSERT_TRUE(host.StartHost(0));
    const uint16_t port = host.BoundPort();
    net::PacketHandshake hs{};
    std::strcpy(hs.playerName, "Gospodarz");
    std::strcpy(hs.checkpointName, "School_Start");
    host.SetHandshake(hs);

    net::LanDiscovery discovery;
    std::vector<net::LanHost> found;
    ASSERT_TRUE(discovery.Start(port, 500));
    ASSERT_TRUE(waitFor([&] { return discovery.TakeResults(found); }, 3000));
    ASSERT_EQ(found.size(), size_t(1)); // jeden wpis, mimo wielu kart sieciowych
    ASSERT_EQ(found[0].playerName, std::string("Gospodarz"));
    ASSERT_EQ(found[0].checkpointName, std::string("School_Start"));
    ASSERT_EQ(found[0].port, port);
    ASSERT_TRUE(!found[0].busy);

    std::strcpy(hs.playerName, "Klient");
    ASSERT_TRUE(client.StartClient("127.0.0.1", port));
    client.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));
    ASSERT_TRUE(waitFor([&] { return host.IsConnected() && client.IsConnected(); }, 2000));

    // Trzeci gracz dostaje odmowe, a trwajaca sesja zostaje nienaruszona.
    ASSERT_TRUE(third.StartClient("127.0.0.1", port));
    third.QueueReliable(net::PacketType::Handshake, &hs, sizeof(hs));
    ASSERT_TRUE(waitFor([&] { return third.TakeNotice() == net::LinkNotice::HostFull; }, 1500));
    ASSERT_TRUE(!third.IsConnected() && host.IsConnected() && client.IsConnected());
    ASSERT_EQ(host.LinkEpoch(), 1u);
    third.Stop();

    // Host zamyka sesje i otwiera ja ponownie na tym samym porcie. Klient wraca bez udzialu gracza.
    host.Stop();
    ASSERT_TRUE(waitFor([&] { return !client.IsConnected(); }, 1000));
    ASSERT_TRUE(client.TakeNotice() == net::LinkNotice::PeerLeft);
    ASSERT_TRUE(host.StartHost(port));
    ASSERT_TRUE(waitFor([&] { return host.IsConnected() && client.IsConnected(); }, 4000));
    ASSERT_TRUE(SendAndExpectChat(host, client, [] { std::this_thread::sleep_for(std::chrono::milliseconds(200)); }, "witaj ponownie"));
    client.Stop();
    ASSERT_TRUE(waitFor([&] { return !host.IsConnected(); }, 1000));
    host.Stop();
    std::cout << "[PASS] TestUdpReconnectAndDiscovery (LAN, zajety host, automatyczny powrot)\n";
    return true;
}

// ============================================================================
// TEST 11: plynnosc ruchu partnera przy nierownych, zgubionych pakietach
// ============================================================================
bool TestRemoteMotion() {
    // Gracz biegnie po okregu 450 cm/s. Pakiety 45 Hz, opoznienie 40-80 ms, 10 % strat.
    constexpr float kRadius = 300.0f, kSpeed = 450.0f;
    auto truth = [&](double ms) {
        const float a = static_cast<float>(ms * 0.001) * kSpeed / kRadius;
        net::PacketPlayerState s{};
        s.timestampMs = static_cast<uint32_t>(ms) + 4294967000u; // zegar nadawcy przekreca sie w trakcie
        s.posX = kRadius * std::cos(a);
        s.posY = kRadius * std::sin(a);
        s.velX = -kSpeed * std::sin(a);
        s.velY = kSpeed * std::cos(a);
        s.yawURU = static_cast<uint16_t>(static_cast<int>(a * 10430.378f));
        return s;
    };
    struct Arrival { double at; net::PacketPlayerState s; };
    std::vector<Arrival> packets;
    uint32_t rng = 7;
    auto roll = [&](uint32_t n) { rng = rng * 1664525u + 1013904223u; return (rng >> 16) % n; };
    for (double t = 0; t < 6000; t += 1000.0 / 45.0) {
        if (roll(100) >= 10) packets.push_back({ t + 40 + roll(41), truth(std::floor(t)) });
    }
    std::stable_sort(packets.begin(), packets.end(), [](const auto& a, const auto& b) { return a.at < b.at; });

    RemoteMotion motion;
    net::PacketPlayerState cur{}, prev{};
    size_t next = 0;
    bool hasPrev = false;
    float worstStep = 0.0f, bestStep = 1e9f, worstRadius = 0.0f;
    uint32_t lastStamp = 0;
    for (double now = 0; now < 5900; now += 1000.0 / 60.0) {
        while (next < packets.size() && packets[next].at <= now) {
            // Transport odrzuca stany starsze od juz odebranego.
            if (!lastStamp || static_cast<int32_t>(packets[next].s.timestampMs - lastStamp) > 0) {
                lastStamp = packets[next].s.timestampMs;
                motion.Push(packets[next].s, static_cast<uint64_t>(packets[next].at));
            }
            ++next;
        }
        if (!motion.Evaluate(now, cur)) continue;
        if (hasPrev && now > 1500) {
            const float step = std::hypot(cur.posX - prev.posX, cur.posY - prev.posY);
            worstStep = std::max(worstStep, step);
            bestStep  = std::min(bestStep, step);
            worstRadius = std::max(worstRadius, std::fabs(std::hypot(cur.posX, cur.posY) - kRadius));
        }
        prev = cur;
        hasPrev = true;
    }
    // Idealny krok to 7.5 cm na klatke.
    ASSERT_TRUE(worstStep < 11.0f);
    ASSERT_TRUE(bestStep > 4.5f);
    ASSERT_TRUE(worstRadius < 2.5f);
    ASSERT_TRUE(motion.DelayMs() >= RemoteMotion::kMinDelayMs && motion.DelayMs() <= 110.0f);

    // Cisza w sieci: partner zwalnia i staje, nie odlatuje.
    const auto last = cur;
    for (double now = 6000; now < 9000; now += 16) motion.Evaluate(now, cur);
    ASSERT_TRUE(std::hypot(cur.posX - last.posX, cur.posY - last.posY) < kSpeed * 0.25f);

    // Powrot po dziurze w pakietach: gracz skrecil o 90 stopni w czasie ciszy, a partner nie moze przeskoczyc w jednej klatce.
    motion.Reset();
    {
        auto corner = [](double ms) {
            net::PacketPlayerState s{};
            s.timestampMs = static_cast<uint32_t>(ms);
            const float before = std::min(static_cast<float>(ms), 1000.0f) * 0.45f;
            const float after  = std::max(static_cast<float>(ms) - 1000.0f, 0.0f) * 0.45f;
            s.posX = before;
            s.posY = after;
            (ms < 1000.0 ? s.velX : s.velY) = 450.0f;
            return s;
        };
        double nextSend = 0.0;
        net::PacketPlayerState shown{}, before{};
        float jump = 0.0f, finalError = 0.0f;
        bool has = false;
        for (double now = 0; now < 2000; now += 1000.0 / 60.0) {
            while (nextSend <= now) {
                if (nextSend < 990.0 || nextSend > 1180.0) motion.Push(corner(nextSend), static_cast<uint64_t>(nextSend));
                nextSend += 22.0;
            }
            ASSERT_TRUE(motion.Evaluate(now, shown));
            if (has) jump = std::max(jump, std::hypot(shown.posX - before.posX, shown.posY - before.posY));
            before = shown;
            has = true;
            const auto want = corner(now - motion.DelayMs());
            finalError = std::hypot(shown.posX - want.posX, shown.posY - want.posY);
        }
        ASSERT_TRUE(jump < 25.0f);       // bez wygladzania 82 cm
        ASSERT_TRUE(finalError < 4.0f);  // blad znika calkowicie
    }

    // Teleport nie jest rozciagany na lot przez mape.
    motion.Reset();
    net::PacketPlayerState a{}, b{};
    a.timestampMs = 1000;
    b.timestampMs = 1022;
    b.posX = 9000.0f;
    motion.Push(a, 5000);
    motion.Push(b, 5022);
    for (double now = 5022; now < 5200; now += 4) {
        ASSERT_TRUE(motion.Evaluate(now, cur));
        ASSERT_TRUE(cur.posX == 0.0f || cur.posX == 9000.0f);
    }
    ASSERT_EQ(cur.posX, 9000.0f);

    // Obrot przez zero idzie krotsza droga.
    motion.Reset();
    a = b = {};
    a.timestampMs = 0;
    b.timestampMs = 100;
    a.yawURU = 65000;
    b.yawURU = 500;
    motion.Push(a, 100);
    motion.Push(b, 200);
    for (double now = 200; now < 400; now += 5) {
        motion.Evaluate(now, cur);
        ASSERT_TRUE(cur.yawURU >= 65000 || cur.yawURU <= 500);
    }
    std::cout << "[PASS] TestRemoteMotion (krok klatki " << bestStep << "-" << worstStep << " cm przy idealnym 7.5, blad toru "
              << worstRadius << " cm)\n";
    return true;
}

// ============================================================================
// TEST 12: tekst UTF-8 w czacie
// ============================================================================
bool TestTextEntry() {
    std::string s;
    for (uint32_t cp : { 0x17Cu, 0xF3u, 0x142u, uint32_t('?') }) ASSERT_TRUE(text::AppendCodepoint(s, cp, 16));
    ASSERT_EQ(s, std::string("\xC5\xBC\xC3\xB3\xC5\x82?"));
    text::Utf8PopBack(s);
    text::Utf8PopBack(s);
    ASSERT_EQ(s, std::string("\xC5\xBC\xC3\xB3"));
    ASSERT_TRUE(!text::AppendCodepoint(s, 0x142, 5)); // nie zmiesci sie caly znak
    ASSERT_TRUE(!text::AppendCodepoint(s, 0x1B, 16)); // Esc
    ASSERT_TRUE(!text::AppendCodepoint(s, 0xD800, 16));
    char small[4];
    text::CopyUtf8(small, s);
    ASSERT_EQ(std::string(small), std::string("\xC5\xBC"));
    ASSERT_EQ(text::Utf8First(s), size_t(2));
    ASSERT_EQ(text::Utf8First(""), size_t(0));
    std::cout << "[PASS] TestTextEntry (polskie znaki, backspace, limit bajtow)\n";
    return true;
}


// ============================================================================
// TEST 13: scalanie zrzutu stanu swiata
// ============================================================================
bool TestWorldMerge() {
    using namespace sync_policy;
    net::PacketDoorEvent closed{}, open{}, broken{};
    open.openRatio = open.targetOpenRatio = 1.0f;
    open.doorMeshYaw = 16384;
    broken.doorBreakState = 2;
    ASSERT_TRUE(MergeDoor(closed, closed) == Merge::Skip);
    ASSERT_TRUE(MergeDoor(closed, open) == Merge::Apply);
    ASSERT_TRUE(MergeDoor(closed, broken) == Merge::Apply);
    ASSERT_TRUE(MergeDoor(broken, open) == Merge::SendBack); // proszacy byl dalej: partner musi sie dowiedziec
    auto turned = closed;
    turned.doorMeshYaw = 65530; // ten sam kat po drugiej stronie zera
    ASSERT_TRUE(MergeDoor(closed, turned) == Merge::Skip);

    net::PacketWindowEvent window{}, shattered{};
    shattered.flags = net::WDF_Broken;
    ASSERT_TRUE(MergeWindow(window, shattered) == Merge::Apply);
    ASSERT_TRUE(MergeWindow(shattered, window) == Merge::SendBack);

    net::PacketWorldObjectEvent whole{}, smashed{};
    smashed.intState = 2;
    ASSERT_TRUE(MergeWorldObject(whole, smashed) == Merge::Apply);
    ASSERT_TRUE(MergeWorldObject(smashed, whole) == Merge::SendBack);
    whole.kind = smashed.kind = net::WorldObjectKind::Blocking; // sciane mozna wlaczyc i wylaczyc
    ASSERT_TRUE(MergeWorldObject(smashed, whole) == Merge::Apply);
    // Host ginie i wczytuje gre: zebrany wczesniej klucz musi zostac do ponownego podniesienia
    ASSERT_TRUE(!InSnapshot(net::WorldObjectKind::StoryPickup) && !InSnapshot(net::WorldObjectKind::CSA) &&
                !InSnapshot(net::WorldObjectKind::GameState));

    net::PacketPushableEvent box{}, moved{};
    moved.posX = 80.0f;
    ASSERT_TRUE(MergePushable(box, moved) == Merge::Apply);
    moved.posX = 0.5f;
    ASSERT_TRUE(MergePushable(box, moved) == Merge::Skip);

    // Obaj gracze gubia rozne zdarzenia. Po jednym zrzucie musza miec ten sam swiat.
    std::vector<net::PacketDoorEvent> host, client;
    uint32_t seed = 7;
    auto roll = [&] { return (seed = seed * 1103515245u + 12345u) >> 16; };
    for (int i = 0; i < 200; ++i) {
        for (auto* side : { &host, &client }) {
            net::PacketDoorEvent d{};
            d.doorBreakState = roll() % 4 == 0 ? 2 : 0;
            d.openRatio = d.targetOpenRatio = static_cast<float>(roll() % 3) * 0.5f;
            side->push_back(d);
        }
    }
    for (size_t i = 0; i < host.size(); ++i) {
        const auto merge = MergeDoor(client[i], host[i]);
        if (merge == Merge::Apply) client[i] = host[i];
        if (merge == Merge::SendBack) host[i] = client[i];
        ASSERT_TRUE(MergeDoor(client[i], host[i]) == Merge::Skip);
    }
    std::cout << "[PASS] TestWorldMerge (postep sie nie cofa, 200 rozjechanych drzwi zgodnych po zrzucie)\n";
    return true;
}

// ============================================================================
// TEST 14: wymiana przedmiotow i skroty klawiszowe
// ============================================================================
bool TestItemsAndKeys() {
    ItemSharing items;
    const auto battery = items.Send(0);
    auto bandage = items.Send(1);
    ASSERT_TRUE(battery.giftId != bandage.giftId);
    bandage.action = net::ItemGiftAction::Refuse;
    ASSERT_EQ(items.OnReply(bandage), 1);
    ASSERT_EQ(items.OnReply(bandage), -1); // powtorzona odpowiedz nie mnozy przedmiotow
    ASSERT_EQ(items.PendingRefund(1), 1);
    items.OnLinkLost();
    items.OnLinkLost();
    ASSERT_EQ(items.PendingRefund(0), 1);
    auto accepted = items.Send(0);
    accepted.action = net::ItemGiftAction::Accept;
    ASSERT_EQ(items.OnReply(accepted), 0);
    ASSERT_EQ(items.PendingRefund(0), 1);

    ASSERT_EQ(keys::Parse(" g ", 'X'), int('G'));
    ASSERT_EQ(keys::Parse("mouse4", 'X'), 5);
    ASSERT_EQ(keys::Parse("F12", 'X'), 0x7B);
    ASSERT_EQ(keys::Parse("NONE", 'X'), 0);
    ASSERT_EQ(keys::Parse("T", 'X'), int('X')); // zajety przez czat
    ASSERT_EQ(keys::Parse("F99", 'X'), int('X'));
    for (int vk : { int('G'), 0x71, 0x04, 0 }) ASSERT_EQ(keys::Parse(keys::Name(vk), 'X'), vk);

    // Przechwytywanie klawiatury podczas pisania
    KeyCapture capture;
    auto send = [&](UINT msg, int vk, bool repeat = false) {
        return capture.Filter(msg, vk, LPARAM(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16 | (repeat ? 1 << 30 : 0));
    };
    ASSERT_TRUE(!send(WM_KEYDOWN, 'W'));
    capture.typing = true;
    capture.Hold('T');
    ASSERT_TRUE(send(WM_KEYDOWN, 'T') && send(WM_KEYDOWN, 'T', true)); // T otwierajace czat nie jest litera
    ASSERT_TRUE(capture.queue.empty());
    ASSERT_TRUE(!send(WM_KEYUP, 'T') && !send(WM_KEYUP, 'W')); // gra widzi puszczenie W, wiec postac staje
    ASSERT_TRUE(send(WM_KEYDOWN, 'T') && send(WM_CHAR, 't'));
    ASSERT_EQ(capture.queue.size(), size_t(1));
    ASSERT_TRUE(!send(WM_SYSKEYDOWN, VK_F4));
    capture.typing = false;
    capture.menu = true;
    ASSERT_TRUE(send(WM_KEYDOWN, VK_ESCAPE) && send(WM_KEYDOWN, 'W') && !send(WM_KEYUP, 'W'));
    capture.menu = false;
    ASSERT_TRUE(send(WM_KEYDOWN, VK_ESCAPE, true)); // przytrzymany Esc po zamknieciu menu
    ASSERT_TRUE(!send(WM_KEYUP, VK_ESCAPE) && !send(WM_KEYDOWN, VK_ESCAPE));
    std::cout << "[PASS] TestItemsAndKeys (zwrot przedmiotow, nazwy klawiszy, klawiatura podczas pisania)\n";
    return true;
}

// ============================================================================
// TEST 15: animacje partnera (schody, skok, przejscia) i doganianie cutscenki
// ============================================================================
bool TestPuppetAnim() {
    using namespace puppet_anim;
    constexpr float dt = 1.0f / 60.0f;

    // Schody: gra zglasza spadanie przez kilka klatek. Partner nie moze podskakiwac.
    AirState air;
    for (int step = 0; step < 10; ++step) {
        for (int i = 0; i < 5; ++i) {
            const auto r = air.Update(false, true, -80.0f, dt);
            ASSERT_TRUE(!r.inAir && !r.tookOff);
        }
        const auto ground = air.Update(false, false, 0.0f, dt);
        ASSERT_TRUE(!ground.inAir && !ground.landed);
    }
    // Skok: start dokladnie raz, potem ladowanie.
    int takeoffs = 0;
    for (int i = 0; i < 30; ++i) {
        const auto r = air.Update(i < 5, true, 400.0f - 30.0f * static_cast<float>(i), dt);
        ASSERT_TRUE(r.inAir);
        takeoffs += r.tookOff;
    }
    ASSERT_EQ(takeoffs, 1);
    ASSERT_TRUE(air.Update(false, false, 0.0f, dt).landed);
    ASSERT_TRUE(!air.Update(false, false, 0.0f, dt).landed);
    // Zejscie z krawedzi: lot bez animacji wybicia, twarde ladowanie zna predkosc upadku.
    bool fell = false;
    for (int i = 0; i < 60; ++i) {
        const auto r = air.Update(false, true, -16.0f * static_cast<float>(i), dt);
        ASSERT_TRUE(!r.tookOff);
        fell |= r.inAir;
    }
    const auto hard = air.Update(false, false, 0.0f, dt);
    ASSERT_TRUE(fell && hard.landed && hard.peakFallVelZ < -500.0f);

    // Trzecia animacja w trakcie przejscia: podmiana dopiero, gdy stara jest prawie niewidoczna.
    Crossfade fade;
    ASSERT_TRUE(fade.MayReplace());
    ASSERT_EQ(fade.ActiveWeight(), 1.0f);
    fade.Start(0.2f);
    float waited = 0.0f, last = 0.0f;
    while (!fade.MayReplace()) {
        fade.waiting = true;
        fade.Step(dt);
        ASSERT_TRUE(fade.ActiveWeight() >= last);
        last = fade.ActiveWeight();
        waited += dt;
    }
    ASSERT_TRUE(last > 0.93f && waited < 0.09f);
    // Odwrocenie przejscia zachowuje poze.
    fade.Start(0.2f);
    fade.Step(0.06f);
    const float old = 1.0f - fade.ActiveWeight();
    fade.Reverse(0.2f);
    ASSERT_TRUE(std::fabs(fade.ActiveWeight() - old) < 0.001f);

    ASSERT_TRUE(OneShotTime(0.5f, 0.4f, 1.0f) < 0.4f);
    ASSERT_EQ(OneShotTime(0.3f, 2.0f, 1.0f), 0.3f);

    // Cutscenka: tylko do przodu i tylko o maly odcinek.
    ASSERT_TRUE(sync_policy::ShouldCatchUpCutscene(0.1f, 0.9f));
    ASSERT_TRUE(!sync_policy::ShouldCatchUpCutscene(2.0f, 1.0f));
    ASSERT_TRUE(!sync_policy::ShouldCatchUpCutscene(1.0f, 1.1f));
    ASSERT_TRUE(!sync_policy::ShouldCatchUpCutscene(1.0f, 30.0f));
    ASSERT_TRUE(!sync_policy::ShouldCatchUpCutscene(1.0f, std::nanf("")));
    // Akcje sciagane z gry po nazwie
    ASSERT_TRUE(ActionHash("player_bandage", 0) != ActionHash("player_bandage", 2));
    ASSERT_TRUE(ClassifyAction(LowerName("Player_fatality_Heretic_front"), false) == ActionBody::Full);
    ASSERT_TRUE(ClassifyAction("player_jump_over_from_run", false) == ActionBody::Full);
    ASSERT_TRUE(ClassifyAction("player_camcorder_reload", true) == ActionBody::Arms);
    ASSERT_TRUE(ClassifyAction("player_stand_idle", true) == ActionBody::Skip);
    ASSERT_TRUE(ClassifyAction("player_camcorder_raise", false) == ActionBody::Skip);
    ASSERT_TRUE(ClassifyAction(LowerName("ADD_player_barrel_peek"), false) == ActionBody::Skip);
    ASSERT_TRUE(ClassifyAction("player_bandage", true) == ActionBody::Arms);
    ASSERT_TRUE(ReloadClip(HidePlace::Bed, false, true, true) == "player_bed_camcorder_reload_inactive");
    ASSERT_TRUE(ReloadClip(HidePlace::None, false, true, false) == "player_crouch_camcorder_reload");
    ASSERT_TRUE(HideIdleClip(HidePlace::None) == nullptr && HideIdleClip(HidePlace::WardrobeLeft) != nullptr);
    ASSERT_TRUE(NeedsActionSeek(1.5f, 0.1f, 2.0f, false) && !NeedsActionSeek(1.0f, 1.1f, 2.0f, false));
    ASSERT_TRUE(!NeedsActionSeek(1.5f, 0.1f, 2.0f, true));

    std::cout << "[PASS] TestPuppetAnim (schody, skok, ladowanie, przejscia, doganianie cutscenki)\n";
    return true;
}

// ============================================================================
// TEST 16: patrzenie gora-dol, wychylanie i ranny chod partnera
// ============================================================================
bool TestPartnerPose() {
    using namespace puppet_anim;
    // Kat w URU owija sie przez zero: patrzenie w dol to wartosci tuz ponizej 65536.
    ASSERT_EQ(HeadPitch(0, false, false), 0.0f);
    const float up = HeadPitch(3641, false, false), down = HeadPitch(65536 - 3641, false, false); // 20 stopni
    ASSERT_TRUE(up > 0.20f && up < 0.25f && std::fabs(up + down) < 0.0001f);
    ASSERT_TRUE(HeadPitch(16000, false, false) <= 0.45f && HeadPitch(65536 - 16000, false, false) >= -0.45f);
    ASSERT_TRUE(HeadPitch(3641, true, false) < up && HeadPitch(3641, false, true) < up);

    // Strona wychylenia wynika z klawisza, niezaleznie od znaku w grze.
    for (float gameSign : { 1.0f, -1.0f }) {
        LeanInput lean;
        ASSERT_EQ(lean.Update(0.5f * gameSign, false, false), 0.0f); // nieznana strona = brak wychylenia
        lean = {};
        float out = 0.0f;
        for (float a = 0.0f; a <= 1.0f; a += 0.1f) out = lean.Update(a * gameSign, false, true);
        ASSERT_TRUE(out > 0.9f);
        // Szybka zmiana strony: gra wraca z prawej, a gracz trzyma juz lewy klawisz.
        for (float a = 0.9f; a >= -1.0f; a -= 0.1f) {
            out = lean.Update(a * gameSign, true, false);
            ASSERT_TRUE(std::fabs(out - a) < 0.001f);
        }
        ASSERT_TRUE(out < -0.8f);
        ASSERT_TRUE(lean.Update(-0.6f * gameSign, false, false) < 0.0f); // powrot po puszczeniu klawisza
    }
    LeanInput broken;
    ASSERT_EQ(broken.Update(std::nanf(""), true, false), 0.0f);

    ASSERT_EQ(LeanSide(0, 40), 0);
    ASSERT_EQ(LeanSide(0, 80), 1);
    ASSERT_EQ(LeanSide(1, 40), 1);   // histereza
    ASSERT_EQ(LeanSide(1, 20), 0);
    ASSERT_EQ(LeanSide(1, -90), -1);
    ASSERT_EQ(LeanSide(0, -127), -1);

    ASSERT_TRUE(ChooseGait(false, false, true, false) == Gait::Hurt);
    ASSERT_TRUE(ChooseGait(false, false, true, true) == Gait::Normal);
    ASSERT_TRUE(ChooseGait(true, false, false, true) == Gait::Hurt);
    ASSERT_TRUE(ChooseGait(true, true, false, true) == Gait::Hobble);
    ASSERT_TRUE(ChooseGait(false, false, false, false) == Gait::Normal);

    float roll = 0.0f;
    for (int i = 0; i < 60; ++i) {
        const float next = Approach(roll, 0.17f, 11.0f, 1.0f / 60.0f);
        ASSERT_TRUE(next >= roll && next - roll < 0.035f);
        roll = next;
    }
    ASSERT_EQ(roll, 0.17f);
    std::cout << "[PASS] TestPartnerPose (patrzenie gora-dol, strona wychylenia, ranny chod)\n";
    return true;
}

// ============================================================================
// TEST 17: wczytywanie zapisu we dwoje
// ============================================================================
bool TestSaveLoading() {
    using namespace sync_policy;
    ASSERT_TRUE(ForcesReload(net::CM_ForceSync) && ForcesReload(net::CM_SaveLoaded));
    ASSERT_TRUE(!ForcesReload(net::CM_Progress) && !ForcesReload(net::CM_LeaveMenu));
    // Klient nie moze przestawic Hosta zwyklym postepem ani F7, ale wczytanym zapisem juz tak
    ASSERT_TRUE(HostAccepts(net::CM_SaveLoaded) && HostAccepts(net::CM_LeaveMenu));
    ASSERT_TRUE(!HostAccepts(net::CM_Progress) && !HostAccepts(net::CM_ForceSync));

    ASSERT_TRUE(IsOwnLoad(false, true, false, 1e9));   // z Menu Glownego
    ASSERT_TRUE(IsOwnLoad(false, false, false, 0.5));  // z menu pauzy
    ASSERT_TRUE(!IsOwnLoad(false, false, false, 60.0)); // przejscie fabularne
    ASSERT_TRUE(!IsOwnLoad(false, false, true, 0.5));  // smierc nie cofa partnera
    ASSERT_TRUE(!IsOwnLoad(true, true, false, 0.0));   // ladowanie za partnerem nie wraca do niego

    LoadContext c{};
    ASSERT_TRUE(AnswerSaveLoad(c) == LoadReply::Follow);
    c.dead = true;
    ASSERT_TRUE(AnswerSaveLoad(c) == LoadReply::Wait);
    c = {};
    c.sameAsFollowed = true;
    c.secondsSinceFollow = 3.0;
    ASSERT_TRUE(AnswerSaveLoad(c) == LoadReply::Ignore); // echo tego samego ladowania
    c.secondsSinceFollow = 30.0;
    ASSERT_TRUE(AnswerSaveLoad(c) == LoadReply::Follow); // ten sam zapis wczytany drugi raz

    // Obaj wczytuja naraz: dokladnie jeden ustepuje, zawsze Klient
    LoadContext host{}, client{};
    host.isHost = true;
    host.ownLoadPending = client.ownLoadPending = true;
    ASSERT_TRUE(AnswerSaveLoad(host) == LoadReply::Ignore && AnswerSaveLoad(client) == LoadReply::Follow);
    host.ownLoadPending = client.ownLoadPending = false;
    host.secondsSinceOwn = client.secondsSinceOwn = 2.0;
    ASSERT_TRUE(AnswerSaveLoad(host) == LoadReply::Ignore && AnswerSaveLoad(client) == LoadReply::Follow);

    ASSERT_TRUE(!ReplacesQueued(net::CM_SaveLoaded, net::CM_Progress, true));
    ASSERT_TRUE(ReplacesQueued(net::CM_SaveLoaded, net::CM_Progress, false));
    ASSERT_TRUE(ReplacesQueued(net::CM_Progress, net::CM_SaveLoaded, true));

    // Partner, ktory zostal z tylu, nie cofa gracza bedacego dalej; nieznany etap nie blokuje synchronizacji
    const std::vector<std::string> order{ "Start", "Wioska", "Kopalnia" };
    ASSERT_TRUE(IsLaterCheckpoint(order, "Kopalnia", "Wioska"));
    ASSERT_TRUE(!IsLaterCheckpoint(order, "Wioska", "Kopalnia") && !IsLaterCheckpoint(order, "Wioska", "Wioska"));
    ASSERT_TRUE(!IsLaterCheckpoint(order, "Nieznany", "Start") && !IsLaterCheckpoint(order, "Kopalnia", "Nieznany"));
    ASSERT_TRUE(!IsLaterCheckpoint({}, "Kopalnia", "Start"));

    // Slad crasha: wpis z kodem, etapem i stosem (wyjatek spreparowany, bez __try, ktorego nie ma w kazdym kompilatorze)
    char dir[MAX_PATH]{}, file[MAX_PATH]{};
    GetTempPathA(MAX_PATH, dir);
    ASSERT_TRUE(GetTempFileNameA(dir, "o2c", 0, file) != 0);
    void* handler = crashlog::Install(file);
    crashlog::Phase("test");
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    rec.ExceptionAddress = reinterpret_cast<void*>(&TestWorldMerge);
    rec.NumberParameters = 2;
    rec.ExceptionInformation[1] = 0x10;
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    EXCEPTION_POINTERS ep{ &rec, &ctx };
    ASSERT_TRUE(handler && crashlog::Handler(&ep) == EXCEPTION_CONTINUE_SEARCH);
    RemoveVectoredExceptionHandler(handler);
    std::ifstream in(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    DeleteFileA(file);
    ASSERT_TRUE(text.find("etap=test") != std::string::npos);
    ASSERT_TRUE(text.find("0xC0000005") != std::string::npos);
    ASSERT_TRUE(text.find("test_suite.exe+0x") != std::string::npos);
    ASSERT_TRUE(text.find("\\") == std::string::npos); // bez sciezek uzytkownika

    // ScopedNativeCall zeruje numer tylko na czas wywolania i nie rusza obcej funkcji
    alignas(16) uint8_t fn[0x200]{};
    auto* obj = reinterpret_cast<ue3::UObject*>(fn);
    auto number = [&] { uint16_t v; std::memcpy(&v, fn + ue3::ScopedNativeCall::kINativeOff, 2); return v; };
    const uint16_t destroy = 279;
    std::memcpy(fn + ue3::ScopedNativeCall::kINativeOff, &destroy, 2);
    {
        ue3::ScopedNativeCall call(ue3::Reflection::Get(), obj, 279);
        ASSERT_TRUE(call.Active() && number() == 0);
    }
    ASSERT_EQ(number(), destroy);
    {
        ue3::ScopedNativeCall call(ue3::Reflection::Get(), obj, 267);
        ASSERT_TRUE(!call.Active() && number() == destroy);
    }

    std::cout << "[PASS] TestSaveLoading (kto za kim wczytuje, konflikt, smierc, slad crasha, iNative)\n";
    return true;
}

bool TestWorldAuthority() {
    using Verdict = ObjectLedger::Verdict;
    constexpr uint64_t kDoor = 0xD00;
    {   // Obaj ruszaja te same drzwi naraz: po obu stronach zostaje stan Hosta
        ObjectLedger host, client;
        const uint16_t h = host.Bump(kDoor, 10.0f);
        const uint16_t c = client.Bump(kDoor, 10.0f);
        ASSERT_TRUE(host.OnRemote(kDoor, c, true, false, 10.1f) == Verdict::Reject);
        ASSERT_TRUE(client.OnRemote(kDoor, h, false, false, 10.1f) == Verdict::Apply);
        const uint16_t again = host.Bump(kDoor, 10.1f);
        ASSERT_TRUE(client.OnRemote(kDoor, again, false, false, 10.2f) == Verdict::Apply);
        ASSERT_EQ(client.Rev(kDoor), host.Rev(kDoor));
    }
    {   // Zwykla kolejnosc i trzymanie klamki przez partnera
        ObjectLedger host;
        host.Bump(kDoor, 1.0f);
        ASSERT_TRUE(host.OnRemote(kDoor, 1, true, true, 1.1f) == Verdict::Apply);
        ASSERT_TRUE(host.OnRemote(kDoor, 5, true, false, 1.2f) == Verdict::Apply);
        ASSERT_EQ(host.Rev(kDoor), uint16_t(5));
        // Drzwi domykaja sie same po zmianie partnera: nie odsylamy mu tego jako swojej zmiany
        ASSERT_TRUE(!host.ShouldSend(kDoor, true, false, 1.5f));
        ASSERT_TRUE(!host.Quiet(kDoor, 2.0f));
        ASSERT_TRUE(host.ShouldSend(kDoor, true, true, 1.6f));
        ASSERT_TRUE(host.Quiet(kDoor, 5.0f));
        int fixes = 0;
        while (host.AllowFix(kDoor) && fixes < 100) ++fixes;
        ASSERT_EQ(fixes, ObjectLedger::kMaxFixes);
    }
    {   // Wrog idzie 200 cm/s, stany co 50 ms z nierownym opoznieniem. Obraz ma isc rowno, bez cofania.
        SnapshotClock clock;
        EnemyTrack track;
        float lastX = -1.0f, maxStep = 0.0f;
        int next = 0;
        for (int now = 0; now <= 3000; now += 10) {
            while (next * 50 + 20 + (next % 3) * 12 <= now) {
                net::AIActorState s{};
                s.posX = 200.0f * 0.05f * next;
                s.velX = 200.0f;
                bool restarted = false;
                track.Push(s, clock.Push(1000U + next * 50U, now, true, restarted));
                ASSERT_TRUE(!restarted);
                ++next;
            }
            if (!clock.Started()) continue;
            net::AIActorState shown{};
            ASSERT_TRUE(track.Evaluate(clock.Advance(now), shown));
            if (now > 1000) {
                ASSERT_TRUE(shown.posX >= lastX);
                maxStep = std::max(maxStep, shown.posX - lastX);
            }
            lastX = shown.posX;
        }
        ASSERT_TRUE(maxStep < 4.0f); // rowny krok to 2 cm na klatke
        ASSERT_TRUE(lastX > 550.0f);
        bool restarted = false;
        clock.Push(5U, 3100.0, true, restarted); // Host uruchomil gre ponownie
        ASSERT_TRUE(restarted);
    }
    {   // Teleport u Hosta nie zamienia sie w szybki przejazd przez pol mapy
        EnemyTrack track;
        net::AIActorState a{}, b{}, out{};
        b.posX = 5000.0f;
        track.Push(a, 0.0);
        track.Push(b, 50.0);
        ASSERT_TRUE(track.Evaluate(25.0, out) && out.posX == 0.0f);
        ASSERT_TRUE(track.Evaluate(50.0, out) && out.posX == 5000.0f);
    }
    {   // Wrog zauwaza Klienta dopiero po chwili i nie powtarza alarmu co klatke
        SmartEnemyBrain brain;
        int alerts = 0;
        for (int i = 0; i < 40; ++i) alerts += SmartAIDirector::ShouldAlert(brain, 0.6f, true, 0.05f, 100.0f + i * 0.05f);
        ASSERT_EQ(alerts, 1);
        const float at = brain.lastDisturbAt;
        brain.DropTarget();
        ASSERT_TRUE(brain.lastDisturbAt == at && at > 100.3f);
        ASSERT_TRUE(!SmartAIDirector::ShouldAlert(brain, 0.6f, false, 0.05f, 200.0f));
    }
    {   // Beczka zajeta przez jednego gracza to nie rozjazd, ale przesuniete wieko juz tak
        net::PacketHidePropEvent mine{}, theirs{};
        mine.propType = theirs.propType = 1;
        const auto idle = sync_policy::MergeHideProp(mine, theirs);
        theirs.flags = net::HPF_Interacting;
        ASSERT_TRUE(sync_policy::MergeHideProp(mine, theirs) == idle);
        theirs.flags = 1;
        ASSERT_TRUE(sync_policy::MergeHideProp(mine, theirs) != idle);
    }
    std::cout << "[PASS] TestWorldAuthority (wersje obiektow, ruch wrogow, zauwazenie Klienta)\n";
    return true;
}

int main() {
    std::cout << "=== Outlast2Coop Automated Test Suite ===\n";
    bool allOk = true;
    allOk &= TestHashAndMath();
    allOk &= TestPE64Scanner();
    allOk &= TestUE3ReflectionAndSdkDumper();
    allOk &= TestDetour64();
    allOk &= TestUdpTransportLoopback();
    allOk &= TestVoiceAndSteamP2P();
    allOk &= TestSmartAIDirectorAndDamageIsolation();
    allOk &= TestLinkLifecycle();
    allOk &= TestLossyLink();
    allOk &= TestUdpReconnectAndDiscovery();
    allOk &= TestRemoteMotion();
    allOk &= TestTextEntry();
    allOk &= TestWorldMerge();
    allOk &= TestItemsAndKeys();
    allOk &= TestPuppetAnim();
    allOk &= TestPartnerPose();
    allOk &= TestSaveLoading();
    allOk &= TestWorldAuthority();

    if (!allOk) {
        std::cerr << "\n[FAIL] Co najmniej jeden test nie przeszedl!\n";
        return 1;
    }
    std::cout << "\n[ALL PASSED] Wszystkie 18 testow zakonczone sukcesem!\n";
    return 0;
}
