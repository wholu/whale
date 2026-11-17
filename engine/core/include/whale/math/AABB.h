#pragma once

#include <bit>
#include <limits>

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale {

// --- Conservative one-ULP outward bounds expansion -------------------------------------------------
// ExpandBounds.
// here. The default is left
// byte-for-byte unchanged; expansion is strictly opt-in via from_center_extents_rounded.
//
// The rule is pure bit math on f32: step the magnitude one representable value away from zero so the
// bound can never shrink, clamp near-zero/subnormal magnitudes to a small normal (a flush-to-zero
// pipeline would otherwise collapse the bound to zero), and pass non-finite inputs through untouched.
namespace detail {

inline constexpr u32 kAabbMagnitudeMask = 0x7fffffffu;
inline constexpr u32 kAabbSignShift = 31u;
inline constexpr u32 kAabbFtZThreshold = 0x00800000u; // smallest normal f32 magnitude
inline constexpr u32 kAabbNonFiniteMask = 0x7f800000u; // infinity / NaN exponent field
inline constexpr u32 kAabbMinFtZBits = 0x80800001u;    // outward min for any |x| <= threshold
inline constexpr u32 kAabbMaxFtZBits = 0x00800001u;    // outward max for any |x| <= threshold

} // namespace detail

// Expand a MINIMUM bound outward (toward -infinity) by exactly one representable f32 step.
[[nodiscard]] inline f32 expand_min_one_ulp(f32 value) noexcept {
    const u32 bits = std::bit_cast<u32>(value);
    const u32 magnitude = bits & detail::kAabbMagnitudeMask;
    if (magnitude >= detail::kAabbNonFiniteMask) {
        return value; // +/-inf or NaN: preserve bit-for-bit
    }
    if (magnitude <= detail::kAabbFtZThreshold) {
        return std::bit_cast<f32>(detail::kAabbMinFtZBits);
    }
    const u32 sign = bits >> detail::kAabbSignShift;
    const u32 shifted = magnitude + 2u * sign - 1u; // away from zero
    return std::bit_cast<f32>((sign << detail::kAabbSignShift) | shifted);
}

// Expand a MAXIMUM bound outward (toward +infinity) by exactly one representable f32 step.
[[nodiscard]] inline f32 expand_max_one_ulp(f32 value) noexcept {
    const u32 bits = std::bit_cast<u32>(value);
    const u32 magnitude = bits & detail::kAabbMagnitudeMask;
    if (magnitude >= detail::kAabbNonFiniteMask) {
        return value; // +/-inf or NaN: preserve bit-for-bit
    }
    if (magnitude <= detail::kAabbFtZThreshold) {
        return std::bit_cast<f32>(detail::kAabbMaxFtZBits);
    }
    const u32 sign = bits >> detail::kAabbSignShift;
    const u32 shifted = magnitude + 1u - 2u * sign; // away from zero
    return std::bit_cast<f32>((sign << detail::kAabbSignShift) | shifted);
}

struct AABB {
    Vec3 min{std::numeric_limits<f32>::max(),
             std::numeric_limits<f32>::max(),
             std::numeric_limits<f32>::max()};
    Vec3 max{std::numeric_limits<f32>::lowest(),
             std::numeric_limits<f32>::lowest(),
             std::numeric_limits<f32>::lowest()};

    [[nodiscard]] static AABB from_min_max(const Vec3& min_value, const Vec3& max_value) {
        return {min_value, max_value};
    }

    [[nodiscard]] static AABB from_center_extents(const Vec3& center, const Vec3& extents) {
        return {center - extents, center + extents};
    }

    // Opt-in conservative sibling of from_center_extents: compute the bounds the usual way, then
    // step every min/max outward by one ULP so rounding in the center-extents arithmetic cannot
    // let geometry fall outside its box. ExpandBounds.
    [[nodiscard]] static AABB from_center_extents_rounded(const Vec3& center, const Vec3& extents) {
        AABB result = from_center_extents(center, extents);
        result.min.x = expand_min_one_ulp(result.min.x);
        result.min.y = expand_min_one_ulp(result.min.y);
        result.min.z = expand_min_one_ulp(result.min.z);
        result.max.x = expand_max_one_ulp(result.max.x);
        result.max.y = expand_max_one_ulp(result.max.y);
        result.max.z = expand_max_one_ulp(result.max.z);
        return result;
    }

    [[nodiscard]] Vec3 center() const { return (min + max) * 0.5f; }
    [[nodiscard]] Vec3 extents() const { return (max - min) * 0.5f; }
    [[nodiscard]] Vec3 size() const { return max - min; }
    [[nodiscard]] bool is_valid() const { return min.x <= max.x && min.y <= max.y && min.z <= max.z; }

    void expand(const Vec3& point) {
        min.x = min_value(min.x, point.x);
        min.y = min_value(min.y, point.y);
        min.z = min_value(min.z, point.z);
        max.x = max_value(max.x, point.x);
        max.y = max_value(max.y, point.y);
        max.z = max_value(max.z, point.z);
    }

    void expand(const AABB& other) {
        expand(other.min);
        expand(other.max);
    }

    [[nodiscard]] bool contains(const Vec3& point) const {
        return point.x >= min.x && point.x <= max.x && point.y >= min.y && point.y <= max.y &&
               point.z >= min.z && point.z <= max.z;
    }

    [[nodiscard]] bool intersects(const AABB& other) const {
        return min.x <= other.max.x && max.x >= other.min.x && min.y <= other.max.y &&
               max.y >= other.min.y && min.z <= other.max.z && max.z >= other.min.z;
    }

    // Transforms all eight corners and rebuilds the bounds. Conservative, not exact.
    [[nodiscard]] AABB transformed(const Mat4& matrix) const {
        static constexpr Vec3 kCorners[8] = {
            {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f},
        };

        AABB result;
        for (const Vec3& unit_corner : kCorners) {
            const Vec3 corner{unit_corner.x > 0.5f ? max.x : min.x,
                              unit_corner.y > 0.5f ? max.y : min.y,
                              unit_corner.z > 0.5f ? max.z : min.z};
            result.expand(matrix.transform_point(corner));
        }
        return result;
    }
};

} // namespace whale
