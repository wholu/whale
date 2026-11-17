#include "whale/asset/AssetId.h"

#include <charconv>

namespace whale::asset {

AssetId make_asset_id(std::string_view name) {
    Hasher hasher;
    hasher.update(std::string_view("whale-asset"));
    hasher.update_u64(name.size());
    hasher.update(name);
    const Hash128 value = hasher.finish();
    return AssetId{value.hi, value.lo};
}

std::string asset_id_to_string(const AssetId& id) {
    return to_hex(id.hi) + ":" + to_hex(id.lo);
}

bool parse_asset_id(std::string_view text, AssetId& id) {
    const usize separator = text.find(':');
    if (separator == std::string_view::npos || separator != 16 || text.size() != 33) {
        return false;
    }

    const auto parse_part = [](std::string_view part, u64& output) -> bool {
        if (part.size() != 16) {
            return false;
        }
        const char* begin = part.data();
        const char* end = part.data() + part.size();
        const auto result = std::from_chars(begin, end, output, 16);
        return result.ec == std::errc{} && result.ptr == end;
    };

    AssetId parsed;
    if (!parse_part(text.substr(0, 16), parsed.hi) || !parse_part(text.substr(17, 16), parsed.lo)) {
        return false;
    }
    id = parsed;
    return true;
}

} // namespace whale::asset
