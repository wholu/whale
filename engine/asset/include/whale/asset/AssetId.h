#pragma once

#include "whale/asset/Hash.h"

#include <string>
#include <string_view>

namespace whale::asset {

// Stable 128-bit asset identity. M16a derives it from the logical asset name
// (FNV-1a 128 over the "whale-asset" namespace and the name), as required by the
// milestone. A committed sidecar with explicit IDs and rename survival arrives
// with the full project manifest; the on-disk representation is already a
// 128-bit pair so that migration does not change product identity.
struct AssetId {
    u64 hi = 0;
    u64 lo = 0;

    [[nodiscard]] constexpr bool operator==(const AssetId&) const = default;
    [[nodiscard]] constexpr bool operator<(const AssetId& other) const {
        return hi != other.hi ? hi < other.hi : lo < other.lo;
    }
    [[nodiscard]] constexpr bool valid() const { return hi != 0 || lo != 0; }
};

[[nodiscard]] AssetId make_asset_id(std::string_view name);

// "0123456789abcdef:0123456789abcdef"
[[nodiscard]] std::string asset_id_to_string(const AssetId& id);
[[nodiscard]] bool parse_asset_id(std::string_view text, AssetId& id);

} // namespace whale::asset
