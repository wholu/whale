#pragma once

// Portable, allocation-free PRNG with an inspectable u64 state. Unlike
// std::mt19937 the stream is identical across standard libraries and platforms,
// which is what replay tapes and seeded world generation need. The whole state
// is one word, so a session can snapshot it at a checkpoint and restore it on
// replay (the "ReplayTape records inputs, not RNG state" gap).
//
// The core mixer is splitmix64 (the same stream already used by the particles,
// fracture and loopback modules), so this is a reusable home for it rather than
// a fifth private copy.

#include "whale/core/Config.h"

#include <cmath>
#include <limits>

namespace whale {

class DeterministicRng {
public:
    constexpr explicit DeterministicRng(u64 seed = 1u) noexcept : state_(seed == 0u ? 1u : seed) {}

    // Raw next value. The state advances even when the seed was zero (mapped to 1).
    [[nodiscard]] u64 next_u64() noexcept {
        state_ += 0x9E3779B97F4A7C15ull;
        u64 z = state_;
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31u);
    }

    [[nodiscard]] u32 next_u32() noexcept { return static_cast<u32>(next_u64() >> 32u); }

    // Uniform in [0, 1). Uses the top 53 bits so the value maps exactly onto a
    // double's significand with no rounding drift.
    [[nodiscard]] f64 next_f64() noexcept {
        constexpr f64 kInv = 1.0 / 9007199254740992.0; // 2^-53
        return static_cast<f64>(next_u64() >> 11u) * kInv;
    }

    [[nodiscard]] f32 next_f32() noexcept { return static_cast<f32>(next_f64()); }

    // Uniform integer in [low, high]. Returns low for an empty or inverted range.
    [[nodiscard]] u32 next_range(u32 low, u32 high) noexcept {
        if (high <= low) {
            return low;
        }
        const u64 span = static_cast<u64>(high) - low + 1u;
        return low + static_cast<u32>(next_u64() % span);
    }

    // Derives an independent sub-stream from the current state without consuming
    // the parent beyond the seed mix (useful for per-entity RNGs).
    [[nodiscard]] static DeterministicRng fork(u64 tag) noexcept {
        return DeterministicRng(0x9E3779B97F4A7C15ull ^ (tag + 0xBF58476D1CE4E5B9ull));
    }

    [[nodiscard]] u64 state() const noexcept { return state_; }
    void set_state(u64 state) noexcept { state_ = state; }

    // Checkpoint helpers used by replay/save.
    [[nodiscard]] u64 snapshot() const noexcept { return state_; }
    void restore(u64 saved) noexcept { state_ = saved; }

private:
    u64 state_;
};

} // namespace whale
