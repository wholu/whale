#pragma once

#include "whale/renderer/LocalFogVolume.h"

#include <bit>

namespace whale::renderer::local_fog::detail {

// One sort key: priority in the high 16 bits, the fp32 view-distance bit pattern in the middle,
// the packed input index in the low 16 bits. A descending sort matches the reference comparator.
[[nodiscard]] inline u64 make_sort_key(const Volume& volume, Vec3 view_origin, usize index) {
    const u32 distance_bits = std::bit_cast<u32>(length(volume.center - view_origin));
    return (static_cast<u64>(volume.sort_priority) << 48) |
           (static_cast<u64>(distance_bits) << 16) | static_cast<u64>(index & 0xFFFFu);
}

struct SortEntry {
    u64 key = 0;
    usize index = 0;
};

} // namespace whale::renderer::local_fog::detail
