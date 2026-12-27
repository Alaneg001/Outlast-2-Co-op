#pragma once
#include "../ue3/UE3Reflection.hpp"

#include <string>

namespace o2coop::dumper {

struct DumpStats {
    int namesDumped     = 0;
    int objectsDumped   = 0;
    int classesGenerated = 0;
    int functionsLogged = 0;
};

class SdkGenerator {
public:
    explicit SdkGenerator(ue3::Reflection& refl) : m_refl(refl) {}

    // Generuje komplet plikow Fazy 0 do wskazanego katalogu:
    //   - Summary_Offsets.txt
    //   - NamesDump.txt
    //   - ObjectsDump.txt
    //   - OLGame_SDK.hpp
    bool DumpAll(const std::string& outputDir, DumpStats& outStats);

    bool WriteOffsetsSummary(const std::string& filePath);
    bool WriteNamesDump(const std::string& filePath, int& outCount);
    bool WriteObjectsDump(const std::string& filePath, int& outCount);
    bool WriteOLGameSdkHeader(const std::string& filePath, int& outClasses, int& outFuncs);

private:
    std::string MapPropertyToCppType(ue3::UObject* prop, std::string& outComment) const;
    bool        ShouldIncludeClassInSdk(ue3::UObject* clsObj) const;

    ue3::Reflection& m_refl;
};

} // namespace o2coop::dumper
