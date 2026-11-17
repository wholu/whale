#pragma once

#include <bit>
#include <cstring>
#include <string_view>

#include "whale/core/Config.h"

namespace whale::material {

// Stable FNV-1a hashing used for graph/source/artifact keys. Hashing never depends on the
// platform, pointer values, or insertion order of containers: callers serialize in a fixed order.
inline constexpr u64 kMaterialHashOffset = 14695981039346656037ull;
inline constexpr u64 kMaterialHashPrime = 1099511628211ull;

[[nodiscard]] inline u64 hash_bytes(u64 seed, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    u64 hash = seed;
    for (usize index = 0; index < size; ++index) {
        hash ^= static_cast<u64>(bytes[index]);
        hash *= kMaterialHashPrime;
    }
    return hash;
}

[[nodiscard]] inline u64 hash_u64(u64 seed, u64 value) {
    return hash_bytes(seed, &value, sizeof(value));
}

[[nodiscard]] inline u64 hash_u32(u64 seed, u32 value) {
    return hash_bytes(seed, &value, sizeof(value));
}

[[nodiscard]] inline u64 hash_f32(u64 seed, f32 value) {
    const u32 bits = std::bit_cast<u32>(value);
    return hash_u32(seed, bits);
}

[[nodiscard]] inline u64 hash_string(u64 seed, std::string_view text) {
    u64 hash = hash_u64(seed, static_cast<u64>(text.size()));
    return hash_bytes(hash, text.data(), text.size());
}

[[nodiscard]] inline u64 hash_bool(u64 seed, bool value) {
    return hash_u32(seed, value ? 1u : 0u);
}

} // namespace whale::material
