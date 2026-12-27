#pragma once
#include <cstdint>
#include <span>

namespace o2coop {
// Data remains mapped for the lifetime of the DLL. All three are RCDATA resources.
struct HeadAssets {
    std::span<const uint8_t> mesh, diffuse, normal;
};
HeadAssets GetHeadAssets();
} // namespace o2coop
