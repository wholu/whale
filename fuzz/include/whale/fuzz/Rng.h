#pragma once

#include "whale/core/Config.h"

namespace whale::fuzz {

// Deterministic SplitMix64 generator. Every case is derived from (seed,
// iteration) and never from wall-clock time, addresses, or the system RNG, so a
// failing run is reproducible with --seed and --iterations.
class Rng {
public:
    explicit Rng(u64 seed) noexcept : state_(seed) {}

    [[nodiscard]] u64 next() noexcept {
        state_ += 0x9E3779B97F4A7C15ull;
        u64 value = state_;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return value ^ (value >> 31);
    }

    // Bound is exclusive. The modulo bias is irrelevant for corpus decisions.
    [[nodiscard]] u32 below(u32 bound) noexcept {
        if (bound == 0) {
            return 0;
        }
        return static_cast<u32>(next() >> 32) % bound;
    }

    [[nodiscard]] bool chance(u32 numerator, u32 denominator) noexcept {
        return denominator != 0 && below(denominator) < numerator;
    }

    [[nodiscard]] u8 byte() noexcept { return static_cast<u8>(next() >> 56); }

    [[nodiscard]] u64 state() const noexcept { return state_; }

    static u64 mix(u64 first, u64 second) noexcept {
        u64 value = first + 0x9E3779B97F4A7C15ull + (second << 6) + (second >> 2);
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return value ^ (value >> 31);
    }

private:
    u64 state_ = 0;
};

} // namespace whale::fuzz
