#pragma once

#include "whale/math/Vec.h"

#include <cmath>

namespace whale::renderer {

// Host-side light-direction contract.
//
// Scene lighting reaches the renderer as a surface-to-light vector. Zero, near-zero, NaN and
// infinite vectors cannot be normalised into a usable direction: normalize() returns zero for a
// zero vector and NaN/Inf for a non-finite one. Uploading either into a std140 block produces a
// black or NaN term in every consumer (Glint probes, Glint surfaces, volumetric fog, Ember).
//
// `safe_light_direction()` is the single guard used by those host upload paths. A valid vector
// keeps its direction (normalised). Anything else uses the documented fallback, +Y by default:
// a physically valid overhead sun rather than an undefined direction or a disabled term. The
// result is always finite and unit length, and the caller can therefore upload it unconditionally.
inline constexpr f32 kMinLightDirectionLength = 1.0e-6f;

[[nodiscard]] inline bool light_direction_valid(const Vec3& direction) {
    if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z)) {
        return false;
    }
    const f32 squared = length_squared(direction);
    return std::isfinite(squared) && squared > kMinLightDirectionLength * kMinLightDirectionLength;
}

[[nodiscard]] inline Vec3 safe_light_direction(const Vec3& direction, const Vec3& fallback = Vec3::unit_y()) {
    if (light_direction_valid(direction)) {
        return normalize(direction);
    }
    return light_direction_valid(fallback) ? normalize(fallback) : Vec3::unit_y();
}

} // namespace whale::renderer
