#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace o2coop {

// Deterministyczny hash FNV-1a 64-bit do identyfikacji statycznych aktorow mapy (OLDoor, Kismet, AI)
// oraz nazw obiektow miedzy Hostem a Klientem.
inline constexpr uint64_t kFnv1aOffsetBasis64 = 14695981039346656037ULL;
inline constexpr uint64_t kFnv1aPrime64       = 1099511628211ULL;

inline constexpr uint64_t Fnv1a64(std::string_view text, uint64_t seed = kFnv1aOffsetBasis64) noexcept {
    uint64_t h = seed;
    for (unsigned char c : text) {
        h ^= static_cast<uint64_t>(c);
        h *= kFnv1aPrime64;
    }
    return h;
}

inline constexpr uint32_t Fnv1a32(std::string_view text) noexcept {
    uint32_t h = 2166136261U;
    for (unsigned char c : text) {
        h ^= static_cast<uint32_t>(c);
        h *= 16777619U;
    }
    return h;
}

} // namespace o2coop
