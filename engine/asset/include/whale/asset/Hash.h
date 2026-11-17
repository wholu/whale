#pragma once

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

// 128-bit content hash used for stable asset IDs, source stamps, product
// integrity, and manifest digests. This is a portable FNV-1a 128 construction;
// it is deterministic and collision-resistant enough for build caching, but it
// is not a cryptographic signature. BLAKE3 can replace the implementation
// without changing the on-disk layout (M16b).
struct Hash128 {
    u64 hi = 0;
    u64 lo = 0;

    [[nodiscard]] constexpr bool operator==(const Hash128&) const = default;

    [[nodiscard]] std::string hex() const;
};

class Hasher {
public:
    Hasher();

    void update(std::span<const u8> bytes);
    void update(std::string_view text);
    void update_u32(u32 value);
    void update_u64(u64 value);
    void update_hash(const Hash128& value);

    [[nodiscard]] Hash128 finish() const;

private:
    void multiply_prime();
    u64 hi_;
    u64 lo_;
};

[[nodiscard]] Hash128 hash128(std::span<const u8> bytes);
[[nodiscard]] Hash128 hash128(std::string_view text);
[[nodiscard]] Hash128 hash_combine(const Hash128& basis, const Hash128& value);

[[nodiscard]] std::string to_hex(u64 value);

} // namespace whale::asset
