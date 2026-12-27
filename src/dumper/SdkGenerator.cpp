#include "SdkGenerator.hpp"
#include "../common/Logger.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <vector>

namespace o2coop::dumper {

namespace {

std::string SanitizeIdentifier(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "Unnamed";
    if (out[0] >= '0' && out[0] <= '9') out.insert(out.begin(), '_');
    return out;
}

} // namespace

bool SdkGenerator::DumpAll(const std::string& outputDir, DumpStats& outStats) {
    outStats = {};
    if (!m_refl.IsReady()) {
        O2_LOG_ERROR("SdkGenerator: Reflection nie jest gotowe!");
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        O2_LOG_ERROR("SdkGenerator: nie mozna utworzyc katalogu '%s': %s", outputDir.c_str(), ec.message().c_str());
        return false;
    }

    bool ok1 = WriteOffsetsSummary(outputDir + "\\Summary_Offsets.txt");
    bool ok2 = WriteNamesDump(outputDir + "\\NamesDump.txt", outStats.namesDumped);
    bool ok3 = WriteObjectsDump(outputDir + "\\ObjectsDump.txt", outStats.objectsDumped);
    bool ok4 = WriteOLGameSdkHeader(outputDir + "\\OLGame_SDK.hpp", outStats.classesGenerated, outStats.functionsLogged);

    O2_LOG_INFO("SdkGenerator: zakonczono dump -> Names=%d, Objects=%d, SDKClasses=%d, Funcs=%d",
                outStats.namesDumped, outStats.objectsDumped, outStats.classesGenerated, outStats.functionsLogged);
    return ok1 && ok2 && ok3 && ok4;
}

bool SdkGenerator::WriteOffsetsSummary(const std::string& filePath) {
    std::ofstream f(filePath);
    if (!f.is_open()) return false;

    const auto& lay = m_refl.Layout();
    uintptr_t base  = m_refl.ModuleBase();

    auto fmtRva = [&](uintptr_t addr) -> std::string {
        std::ostringstream oss;
        if (base && addr >= base) {
            oss << "0x" << std::hex << std::uppercase << (addr - base)
                << " (VA: 0x" << addr << ")";
        } else {
            oss << "0x" << std::hex << std::uppercase << addr;
        }
        return oss.str();
    };

    f << "====================================================================\n";
    f << " Outlast 2 (UE3 x64) - Phase 0 Offset & Reflection Summary\n";
    f << "====================================================================\n\n";
    f << "ModuleBase      : 0x" << std::hex << std::uppercase << base << "\n";
    f << "GNames          : " << fmtRva(m_refl.GNamesAddr())
      << " [Count=" << std::dec << (m_refl.GNames() ? m_refl.GNames()->Count : 0) << "]\n";
    f << "GObjObjects     : " << fmtRva(m_refl.GObjectsAddr())
      << " [Count=" << std::dec << (m_refl.GObjects() ? m_refl.GObjects()->Count : 0) << "]\n";
    f << "ProcessEvent    : " << fmtRva(m_refl.ProcessEventAddr())
      << " [VTableIdx=" << std::dec << lay.processEventVtableIndex << "]\n\n";

    f << "[Resolved UE3 x64 Struct Layout]\n";
    f << std::hex << std::uppercase;
    f << "  FNameEntry::Name         = 0x" << lay.nameEntryTextOff
      << (lay.nameEntryIsWide ? " (UTF-16LE wchar_t)\n" : " (ANSI char)\n");
    f << "  UObject::InternalIndex   = 0x" << lay.objIndexOff << "\n";
    f << "  UObject::Outer           = 0x" << lay.objOuterOff << "\n";
    f << "  UObject::Name            = 0x" << lay.objNameOff << "\n";
    f << "  UObject::Class           = 0x" << lay.objClassOff << "\n";
    f << "  UField::Next             = 0x" << lay.fieldNextOff << "\n";
    f << "  UStruct::SuperField      = 0x" << lay.structSuperOff << "\n";
    f << "  UStruct::Children        = 0x" << lay.structChildOff << "\n";
    f << "  UStruct::PropertySize    = 0x" << lay.structSizeOff << "\n";
    f << "  UProperty::ArrayDim      = 0x" << lay.propArrayDimOff << "\n";
    f << "  UProperty::ElementSize   = 0x" << lay.propElemSizeOff << "\n";
    f << "  UProperty::PropertyFlags = 0x" << lay.propFlagsOff << "\n";
    f << "  UProperty::Offset        = 0x" << lay.propOffsetOff << "\n";
    f << "  UBoolProperty::BitMask   = 0x" << lay.boolBitMaskOff << "\n";
    f << "  UObjectProperty::Class   = 0x" << lay.objPropClassOff << "\n";
    f << "  UStructProperty::Struct  = 0x" << lay.structPropStructOff << "\n";
    f << "  UArrayProperty::Inner    = 0x" << lay.arrayPropInnerOff << "\n";
    f << "  UFunction::ParmsSize     = 0x" << lay.funcParmsSizeOff << "\n\n";

    // Zrzut slotow vtable UObject (50..85) do natychmiastowej weryfikacji ProcessEvent w IDA/Ghidrze
    if (auto* clsObj = m_refl.FindClass("Class Core.Object")) {
        void** vtbl = nullptr;
        if (m_refl.ReadAt(clsObj, 0, vtbl) && m_refl.IsReadablePtr(vtbl, sizeof(void*) * 86)) {
            f << "[UObject VTable Slots 50..85 (dla weryfikacji ProcessEvent w IDA/Ghidra)]\n";
            for (int idx = 50; idx <= 85; ++idx) {
                uintptr_t fn = reinterpret_cast<uintptr_t>(vtbl[idx]);
                f << "  vtable[" << std::dec << std::setw(2) << idx << "] = " << fmtRva(fn) << "\n";
            }
            f << "\n";
        }
    }

    // Wypisanie kluczowych offsetow z klas gry, jesli istnieja
    f << "[Szybki podglad kluczowych klas (Actor / Pawn / OLHero / OLDoor)]\n";
    const char* keyClasses[] = {
        "Class Engine.Actor",
        "Class Engine.Pawn",
        "Class Engine.PlayerController",
        "Class OLGame.OLHero",
        "Class OLGame.OLPlayerController",
        "Class OLGame.OLDoor",
        "Class OLGame.OLEnemyPawn",
        "Class OLGame.OLBot"
    };
    for (const char* cname : keyClasses) {
        ue3::UObject* cls = m_refl.FindClass(cname);
        if (!cls) {
            f << "  " << cname << " -> (nie znaleziono)\n";
            continue;
        }
        f << "  " << cname << " (Size=0x" << std::hex << std::uppercase << m_refl.GetStructSize(cls) << ")\n";
        for (const char* p : { "Location", "Rotation", "Velocity", "Pawn", "Health", "bIsCrouched" }) {
            int off = m_refl.FindPropertyOffset(cls, p);
            if (off >= 0) {
                f << "      ." << p << " = 0x" << std::hex << std::uppercase << off << "\n";
            }
        }
    }
    return true;
}

bool SdkGenerator::WriteNamesDump(const std::string& filePath, int& outCount) {
    outCount = 0;
    std::ofstream f(filePath);
    if (!f.is_open()) return false;

    auto* gNames = m_refl.GNames();
    if (!gNames || !gNames->Data) return false;

    for (int32_t i = 0; i < gNames->Count; ++i) {
        std::string name = m_refl.GetNameByIndex(i);
        if (name.empty()) continue;
        f << "[" << std::setw(6) << std::setfill('0') << i << "] " << name << "\n";
        outCount++;
    }
    return true;
}

bool SdkGenerator::WriteObjectsDump(const std::string& filePath, int& outCount) {
    outCount = 0;
    std::ofstream f(filePath);
    if (!f.is_open()) return false;

    auto* gObjects = m_refl.GObjects();
    if (!gObjects || !gObjects->Data) return false;

    for (int32_t i = 0; i < gObjects->Count; ++i) {
        ue3::UObject* obj = gObjects->Data[i];
        if (!obj) continue;
        f << "[" << std::setw(6) << std::setfill('0') << std::dec << i << "] 0x"
          << std::hex << std::uppercase << std::setw(16) << std::setfill('0')
          << reinterpret_cast<uintptr_t>(obj) << " "
          << m_refl.GetFullName(obj) << "\n";
        outCount++;
    }
    return true;
}

bool SdkGenerator::ShouldIncludeClassInSdk(ue3::UObject* clsObj) const {
    std::string full = m_refl.GetFullName(clsObj);
    // Caly pakiet Red Barrels OLGame + kluczowe klasy bazowe Engine/Core
    if (full.find(" OLGame.") != std::string::npos) return true;

    static const std::set<std::string> kCoreAllow = {
        "Class Core.Object",
        "ScriptStruct Core.Object.Vector",
        "ScriptStruct Core.Object.Rotator",
        "Class Engine.Actor",
        "Class Engine.Pawn",
        "Class Engine.Controller",
        "Class Engine.AIController",
        "Class Engine.PlayerController",
        "Class Engine.WorldInfo",
        "Class Engine.GameInfo",
        "Class Engine.GameViewportClient",
        "Class Engine.SequenceObject",
        "Class Engine.SequenceOp",
        "Class Engine.SequenceEvent",
        "Class Engine.SequenceAction",
        "Class Engine.SeqAct_Interp",
        "Class Engine.LevelStreaming"
    };
    return kCoreAllow.count(full) > 0;
}

std::string SdkGenerator::MapPropertyToCppType(ue3::UObject* prop, std::string& outComment) const {
    outComment.clear();
    std::string pcls = m_refl.GetObjectClassName(prop);

    if (pcls == "FloatProperty") return "float";
    if (pcls == "IntProperty")   return "int32_t";
    if (pcls == "ByteProperty")  return "uint8_t";
    if (pcls == "NameProperty")  return "FName";
    if (pcls == "StrProperty")   return "FString";
    if (pcls == "BoolProperty") {
        uint32_t mask = m_refl.GetBoolPropertyBitMask(prop);
        std::ostringstream oss;
        oss << "BoolProperty BitMask=0x" << std::hex << std::uppercase << mask;
        outComment = oss.str();
        return "uint32_t";
    }
    if (pcls == "ObjectProperty" || pcls == "ClassProperty" || pcls == "ComponentProperty") {
        ue3::UObject* targetCls = m_refl.GetObjectPropertyClass(prop);
        if (targetCls) outComment = m_refl.GetFullName(targetCls);
        return "UObject*";
    }
    if (pcls == "StructProperty") {
        ue3::UObject* st = m_refl.GetStructPropertyStruct(prop);
        if (st) {
            std::string sname = m_refl.GetObjectName(st);
            if (sname == "Vector")  return "FVector";
            if (sname == "Rotator") return "FRotator";
            outComment = m_refl.GetFullName(st);
        }
        int32_t sz = m_refl.GetPropertyElementSize(prop);
        return (sz > 0) ? ("uint8_t /* struct[" + std::to_string(sz) + "] */") : "uint8_t";
    }
    if (pcls == "ArrayProperty") {
        ue3::UObject* inner = m_refl.GetArrayPropertyInner(prop);
        if (inner) outComment = "TArray<" + m_refl.GetObjectClassName(inner) + ">";
        return "TArray<uint8_t>";
    }
    outComment = pcls;
    return "uint8_t";
}

bool SdkGenerator::WriteOLGameSdkHeader(const std::string& filePath, int& outClasses, int& outFuncs) {
    outClasses = 0;
    outFuncs   = 0;

    std::ofstream f(filePath);
    if (!f.is_open()) return false;

    auto* gObjects = m_refl.GObjects();
    if (!gObjects || !gObjects->Data) return false;

    f << "#pragma once\n";
    f << "// Auto-generated by Outlast2Dumper (Phase 0 UE3 x64 SDK Generator)\n";
    f << "#include <cstdint>\n";
    f << "#include \"../src/ue3/UE3Types.hpp\"\n\n";
    f << "namespace o2sdk {\n";
    f << "using namespace o2coop::ue3;\n\n";

    std::vector<ue3::UObject*> structsToDump;
    for (int32_t i = 0; i < gObjects->Count; ++i) {
        ue3::UObject* obj = gObjects->Data[i];
        if (!obj) continue;
        std::string clsName = m_refl.GetObjectClassName(obj);
        if (clsName != "Class" && clsName != "ScriptStruct") continue;
        if (!ShouldIncludeClassInSdk(obj)) continue;
        structsToDump.push_back(obj);
    }

    // Sortowanie po nazwie dla deterministycznych diffow
    std::sort(structsToDump.begin(), structsToDump.end(), [&](ue3::UObject* a, ue3::UObject* b) {
        return m_refl.GetFullName(a) < m_refl.GetFullName(b);
    });

    for (ue3::UObject* st : structsToDump) {
        std::string fullName = m_refl.GetFullName(st);
        std::string name     = SanitizeIdentifier(m_refl.GetObjectName(st));
        ue3::UObject* super  = m_refl.GetSuperField(st);
        int32_t totalSize    = m_refl.GetStructSize(st);
        int32_t superSize    = super ? m_refl.GetStructSize(super) : 0;

        struct PropEntry {
            ue3::UObject* obj;
            std::string   name;
            int32_t       offset;
            int32_t       elemSize;
            int32_t       arrayDim;
            std::string   clsName;
        };
        std::vector<PropEntry> props;
        std::vector<ue3::UObject*> funcs;

        for (ue3::UObject* c = m_refl.GetChildren(st); c; c = m_refl.GetFieldNext(c)) {
            std::string cCls = m_refl.GetObjectClassName(c);
            if (cCls == "Function") {
                funcs.push_back(c);
            } else if (cCls.find("Property") != std::string::npos) {
                int32_t pOff = m_refl.GetPropertyOffset(c);
                int32_t pSz  = m_refl.GetPropertyElementSize(c);
                int32_t pDim = std::max(1, m_refl.GetPropertyArrayDim(c));
                if (pOff >= 0) {
                    props.push_back({ c, SanitizeIdentifier(m_refl.GetObjectName(c)), pOff, pSz, pDim, cCls });
                }
            }
        }

        std::sort(props.begin(), props.end(), [](const PropEntry& a, const PropEntry& b) {
            if (a.offset != b.offset) return a.offset < b.offset;
            return a.name < b.name;
        });

        f << "// " << fullName << " (Size: 0x" << std::hex << std::uppercase << totalSize
          << ", SuperSize: 0x" << superSize << ")\n";
        f << "struct " << name;
        if (super) {
            f << " /* : public " << SanitizeIdentifier(m_refl.GetObjectName(super)) << " */";
        }
        f << " {\n";
        if (superSize > 0) {
            f << "    uint8_t _SuperData[0x" << std::hex << std::uppercase << superSize << "];\n";
        }

        int32_t cursor = superSize;
        int padIdx = 0;

        for (const auto& p : props) {
            if (p.offset < cursor) {
                // Wspoldzielony offset (np. kolejne BoolProperty w tym samym uint32_t bitfield)
                std::string comment;
                MapPropertyToCppType(p.obj, comment);
                f << "    // [0x" << std::hex << std::uppercase << p.offset << "] " << p.name
                  << " (" << p.clsName << (comment.empty() ? "" : (": " + comment)) << ")\n";
                continue;
            }
            if (p.offset > cursor) {
                int32_t gap = p.offset - cursor;
                f << "    uint8_t UnknownData_" << std::dec << padIdx++ << "[0x"
                  << std::hex << std::uppercase << gap << "]; // 0x" << cursor << "\n";
                cursor = p.offset;
            }

            std::string comment;
            std::string cppType = MapPropertyToCppType(p.obj, comment);
            int32_t fieldBytes = std::max(1, p.elemSize * p.arrayDim);

            f << "    ";
            if (cppType.rfind("uint8_t /* struct[", 0) == 0) {
                f << "uint8_t " << p.name << "[0x" << std::hex << std::uppercase << fieldBytes << "];";
            } else if (p.arrayDim > 1) {
                f << cppType << " " << p.name << "[" << std::dec << p.arrayDim << "];";
            } else {
                f << cppType << " " << p.name << ";";
            }
            f << " // 0x" << std::hex << std::uppercase << p.offset
              << " (size 0x" << fieldBytes << ")";
            if (!comment.empty()) f << " [" << comment << "]";
            f << "\n";

            cursor = p.offset + fieldBytes;
        }

        if (totalSize > cursor) {
            f << "    uint8_t UnknownTail[0x" << std::hex << std::uppercase << (totalSize - cursor)
              << "]; // 0x" << cursor << "\n";
        }

        if (!funcs.empty()) {
            f << "\n    // --- UFunctions (" << std::dec << funcs.size() << ") ---\n";
            for (ue3::UObject* fn : funcs) {
                outFuncs++;
                uint16_t parmsSz = m_refl.GetFunctionParmsSize(fn);
                f << "    // " << m_refl.GetFullName(fn) << " (ParmsSize=0x"
                  << std::hex << std::uppercase << parmsSz << ")\n";
                for (ue3::UObject* prm = m_refl.GetChildren(fn); prm; prm = m_refl.GetFieldNext(prm)) {
                    std::string prmCls = m_refl.GetObjectClassName(prm);
                    if (prmCls.find("Property") == std::string::npos) continue;
                    f << "    //    +0x" << std::hex << std::uppercase << m_refl.GetPropertyOffset(prm)
                      << " " << prmCls << " " << m_refl.GetObjectName(prm)
                      << " (sz=" << std::dec << m_refl.GetPropertyElementSize(prm) << ")\n";
                }
            }
        }

        f << "};\n\n";
        outClasses++;
    }

    f << "} // namespace o2sdk\n";
    return true;
}

} // namespace o2coop::dumper
