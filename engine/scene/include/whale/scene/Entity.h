#pragma once

#include "whale/core/Config.h"

namespace whale {

// Entity handle: 20-bit index plus 12-bit generation packed into 32 bits.
//
// Layout (little-endian integer):
//   bits  0..19 : index, 0..0xFFFFE
//   bits 20..31 : generation, 1..0xFFE
//
// The all-zero value is the null/invalid handle. It is never produced by
// Registry::create(), because generation 0 is reserved for "never lived".
// Sentinels are permanent: do not reuse index 0xFFFFF, generation 0, or
// generation 0xFFF for a live handle.
using Entity = u32;

inline constexpr Entity kInvalidEntity = 0;
inline constexpr u32 kEntityIndexBits = 20;
inline constexpr u32 kEntityIndexMask = (1u << kEntityIndexBits) - 1u;
inline constexpr u32 kEntityVersionBits = 12;
inline constexpr u32 kEntityVersionMask = (1u << kEntityVersionBits) - 1u;
inline constexpr u32 kEntityMaxIndex = kEntityIndexMask - 1u;
inline constexpr u32 kEntityFirstVersion = 1;
inline constexpr u32 kEntityLastVersion = kEntityVersionMask - 1u;
inline constexpr u32 kEntityNoIndex = 0xFFFFFFFFu;

[[nodiscard]] constexpr Entity pack_entity(u32 index, u32 version) noexcept {
    return (version << kEntityIndexBits) | (index & kEntityIndexMask);
}

[[nodiscard]] constexpr u32 entity_index(Entity entity) noexcept {
    return entity & kEntityIndexMask;
}

[[nodiscard]] constexpr u32 entity_version(Entity entity) noexcept {
    return (entity >> kEntityIndexBits) & kEntityVersionMask;
}

[[nodiscard]] constexpr bool entity_is_null(Entity entity) noexcept {
    return entity == kInvalidEntity;
}

// Advances the generation, skipping the reserved 0 and 0xFFF values.
// After 0xFFE recycles of one index a stale handle can alias; the registry
// only asserts this in debug builds.
[[nodiscard]] constexpr u32 next_entity_version(u32 version) noexcept {
    u32 next = (version + 1u) & kEntityVersionMask;
    if (next == 0u || next == kEntityVersionMask) {
        next = kEntityFirstVersion;
    }
    return next;
}

static_assert(kEntityIndexBits + kEntityVersionBits == 32);
static_assert(entity_index(pack_entity(0x12345u, 0xABC)) == 0x12345u);
static_assert(entity_version(pack_entity(0x12345u, 0xABC)) == 0xABCu);
static_assert(pack_entity(0u, kEntityFirstVersion) != kInvalidEntity);
static_assert(next_entity_version(kEntityLastVersion) == kEntityFirstVersion);
static_assert(next_entity_version(kEntityVersionMask) == kEntityFirstVersion);

} // namespace whale
