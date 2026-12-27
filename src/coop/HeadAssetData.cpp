#include "HeadAssetData.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace o2coop {
HeadAssets GetHeadAssets() {
    HMODULE module = nullptr;
    static const char moduleAnchor = 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            &moduleAnchor, &module)) return {};
    auto bytes = [module](WORD id) -> std::span<const uint8_t> {
        HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
        if (!res) return {};
        HGLOBAL data = LoadResource(module, res);
        if (!data) return {};
        auto* p = static_cast<const uint8_t*>(LockResource(data));
        return p ? std::span<const uint8_t>(p, SizeofResource(module, res)) : std::span<const uint8_t>{};
    };
    return {bytes(601), bytes(602), bytes(603)};
}
} // namespace o2coop
