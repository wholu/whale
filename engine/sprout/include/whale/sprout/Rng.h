#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>

namespace whale::sprout {

// Deterministic, stream-addressable random numbers for procedural generation.
//
// Every draw derives from an explicit seed tuple (base seed, node id, stream,
// grid/cell coordinate, element index) instead of from a mutable global state.
// Two runs, two worker counts, or two cell orders therefore produce identical
// values for the same element. The constants below are this project's own; no
// engine constants or reference implementation values are reused.
inline constexpr u64 kSeedMixA = 0xB6E1F3A5C7D90821ull;
inline constexpr u64 kSeedMixB = 0x91C3D5E7F0A2B486ull;
inline constexpr u64 kSeedMixC = 0xE7F1A3B5C9D20486ull;

[[nodiscard]] inline u64 mix64(u64 value) {
    value ^= value >> 30u;
    value *= kSeedMixA;
    value ^= value >> 27u;
    value *= kSeedMixB;
    value ^= value >> 31u;
    return value;
}

[[nodiscard]] inline u32 mix32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7F9A1C3Du;
    value ^= value >> 13u;
    value *= 0xC2B7E51Fu;
    value ^= value >> 16u;
    return value;
}

// Folds a base seed and up to three coordinates into one stable stream seed.
[[nodiscard]] inline u64 combine_seed(u64 base, u64 a, u64 b = 0, u64 c = 0) {
    u64 state = mix64(base ^ kSeedMixC);
    state = mix64(state ^ (a * kSeedMixA));
    state = mix64(state ^ (b * kSeedMixB));
    state = mix64(state ^ (c * kSeedMixC));
    return state == 0 ? kSeedMixA : state;
}

[[nodiscard]] inline u64 stream_seed(u64 base, u32 node, u32 stream, i32 cell_x, i32 cell_z,
                                     u64 element = 0) {
    const u64 cell = (static_cast<u64>(static_cast<u32>(cell_x)) << 32u) |
                     static_cast<u32>(cell_z);
    return combine_seed(base, (static_cast<u64>(node) << 32u) | stream, cell, element);
}

[[nodiscard]] inline u64 cell_seed(u64 base, i32 cell_x, i32 cell_z) {
    return combine_seed(base, 0x43454C4C5F534545ull,
                        static_cast<u64>(static_cast<u32>(cell_x)) << 32u |
                            static_cast<u32>(cell_z));
}

// Small stateful generator. The transition is a 64-bit xorshift followed by a
// multiply; output bits are mixed before conversion. It is not cryptographic.
class Rng {
public:
    explicit Rng(u64 seed = kSeedMixA) : state_(seed == 0 ? kSeedMixA : seed) {}

    [[nodiscard]] u32 next_u32() {
        state_ ^= state_ >> 12u;
        state_ ^= state_ << 25u;
        state_ ^= state_ >> 27u;
        const u64 value = state_ * kSeedMixC;
        return static_cast<u32>(value >> 32u);
    }

    [[nodiscard]] u64 next_u64() {
        const u64 high = static_cast<u64>(next_u32()) << 32u;
        return high | next_u32();
    }

    [[nodiscard]] f32 next_f32() {
        // 24 significant bits keep the conversion exact in float.
        return static_cast<f32>(next_u32() >> 8u) * (1.0f / 16777216.0f);
    }

    [[nodiscard]] f32 range(f32 low, f32 high) { return low + (high - low) * next_f32(); }

    [[nodiscard]] i32 range_i(i32 low, i32 high) {
        if (high <= low) {
            return low;
        }
        const u32 span = static_cast<u32>(high - low + 1);
        return low + static_cast<i32>(next_u32() % span);
    }

    [[nodiscard]] Vec2 disk() {
        const f32 angle = next_f32() * 6.28318530718f;
        const f32 radius = std::sqrt(next_f32());
        return {std::cos(angle) * radius, std::sin(angle) * radius};
    }

    [[nodiscard]] Vec3 unit_vector() {
        const f32 z = range(-1.0f, 1.0f);
        const f32 angle = next_f32() * 6.28318530718f;
        const f32 radial = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return {std::cos(angle) * radial, z, std::sin(angle) * radial};
    }

    [[nodiscard]] u64 state() const { return state_; }

private:
    u64 state_ = kSeedMixA;
};

} // namespace whale::sprout
