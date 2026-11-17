#include "whale/asset/CookedProductHeader.h"

#include <string>

namespace whale::asset {

bool validate_cooked_header(std::span<const u8> bytes, const CookedHeaderRule& rule,
                            const CookedHeaderValues& values, std::string& error) {
    const std::string name = rule.name != nullptr ? rule.name : "product";

    if (static_cast<u64>(bytes.size()) < rule.header_size) {
        error = name + " is smaller than its header";
        return false;
    }

    if (rule.max_bytes != 0u && static_cast<u64>(bytes.size()) > rule.max_bytes) {
        error = name + " exceeds the size budget";
        return false;
    }

    if (!rule.magic_bytes.empty()) {
        if (rule.magic_bytes.size() > bytes.size() ||
            std::equal(rule.magic_bytes.begin(), rule.magic_bytes.end(), bytes.begin()) == false) {
            error = name + " magic mismatch";
            return false;
        }
    } else if (values.magic != rule.magic) {
        error = name + " magic mismatch";
        return false;
    }

    if (values.major != rule.major) {
        error = "unsupported " + name + " major version " + std::to_string(values.major);
        return false;
    }

    if (values.minor > rule.minor) {
        error = "unsupported " + name + " minor version " + std::to_string(values.minor);
        return false;
    }

    if (values.header_size != rule.header_size) {
        error = name + " header size mismatch";
        return false;
    }

    return true;
}

} // namespace whale::asset