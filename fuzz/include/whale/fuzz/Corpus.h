#pragma once

#include "whale/core/Config.h"
#include "whale/fuzz/Rng.h"

#include <span>
#include <vector>

namespace whale::fuzz {

// A byte offset worth corrupting: format headers, section lengths, JSON
// values. Offsets are hints, not bounds, and are clamped by the mutator.
struct Site {
    usize offset = 0;
};

struct MutationRecord {
    u32 operations = 0;
};

// Header sites cover magic/version/count/length words at the start of a binary
// format. Kept deliberately dumb so a format change cannot make it overrun.
[[nodiscard]] std::vector<Site> header_sites(usize size, usize limit = 64);

// Mutates one corpus entry. `input` may be empty; `corpus` supplies slices for
// splice operations and may be empty. The result is never larger than
// `max_size`, and every operation is driven only by `rng`.
[[nodiscard]] std::vector<u8> mutate(Rng& rng, std::span<const u8> input, std::span<const Site> sites,
                                     std::span<const std::vector<u8>> corpus, usize max_size,
                                     MutationRecord* record = nullptr);

} // namespace whale::fuzz
