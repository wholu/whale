#pragma once

#include <algorithm>
#include <cmath>

#include "whale/core/Config.h"

namespace whale {

inline constexpr f32 kPi = 3.14159265358979323846f;
inline constexpr f32 kTwoPi = 2.0f * kPi;
inline constexpr f32 kHalfPi = 0.5f * kPi;
inline constexpr f32 kEpsilon = 1.0e-6f;

[[nodiscard]] constexpr f32 radians(f32 degrees) { return degrees * (kPi / 180.0f); }
[[nodiscard]] constexpr f32 degrees(f32 radians_value) { return radians_value * (180.0f / kPi); }

// A NaN fails both ordered comparisons, so the naive `value < low ? low : value > high ? high :
// value` form let it straight through. Every module that clamps before narrowing a value into an
// index, a shader constant or a texture coordinate relies on the opposite: a non-finite input has
// to fail safe, and the low edge is the safe end (see the CPU ray tracer, the Glint volume
// sampler and the sprout height field). `!(value >= low)` is true for NaN as well as for a value
// below low, and is exactly `value < low` for the integral overloads.
template <typename T>
[[nodiscard]] constexpr T clamp(T value, T low, T high) {
    if (!(value >= low)) {
        return low;
    }
    return value > high ? high : value;
}

template <typename T>
[[nodiscard]] constexpr T min_value(T a, T b) { return a < b ? a : b; }

template <typename T>
[[nodiscard]] constexpr T max_value(T a, T b) { return a > b ? a : b; }

template <typename T>
[[nodiscard]] constexpr T lerp(T a, T b, f32 t) {
    return a + (b - a) * t;
}

[[nodiscard]] inline bool approx_equal(f32 a, f32 b, f32 epsilon = kEpsilon) {
    return std::fabs(a - b) <= epsilon;
}

} // namespace whale
