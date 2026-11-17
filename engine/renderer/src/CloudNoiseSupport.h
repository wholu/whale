#pragma once

// Shared deterministic CPU noise lattice for the cloud lane.
//
// The view trace's CPU mirror (VolumetricCloud.cpp) and the flipbook bake
// (CloudNoiseVolume.cpp) must evaluate the exact same field, or the procedural path and the
// texture path would describe different clouds. The construction is the same hash/3D
// value-noise/fBm used by shaders/glsl/include/cloud_field.glsl and first introduced by
// shaders/glsl/volumetric_fog.comp, extended to three dimensions.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <cmath>

namespace whale::renderer::cloud_noise_detail {

inline f32 fract(f32 value) { return value - std::floor(value); }

// Matches cloud_hash13() in shaders/glsl/include/cloud_field.glsl.
inline f32 hash13(Vec3 p) {
    p = Vec3{fract(p.x * 0.1031f), fract(p.y * 0.1031f), fract(p.z * 0.1031f)};
    const f32 d = dot(p, Vec3{p.y + 33.33f, p.z + 33.33f, p.x + 33.33f});
    p += Vec3{d};
    return fract((p.x + p.y) * p.z);
}

// Matches cloud_value_noise() in shaders/glsl/include/cloud_field.glsl.
inline f32 value_noise(const Vec3& p) {
    const Vec3 cell{std::floor(p.x), std::floor(p.y), std::floor(p.z)};
    const Vec3 f{fract(p.x), fract(p.y), fract(p.z)};
    const Vec3 blend{f.x * f.x * (3.0f - 2.0f * f.x), f.y * f.y * (3.0f - 2.0f * f.y),
                     f.z * f.z * (3.0f - 2.0f * f.z)};
    const f32 c000 = hash13(cell + Vec3{0.0f, 0.0f, 0.0f});
    const f32 c100 = hash13(cell + Vec3{1.0f, 0.0f, 0.0f});
    const f32 c010 = hash13(cell + Vec3{0.0f, 1.0f, 0.0f});
    const f32 c110 = hash13(cell + Vec3{1.0f, 1.0f, 0.0f});
    const f32 c001 = hash13(cell + Vec3{0.0f, 0.0f, 1.0f});
    const f32 c101 = hash13(cell + Vec3{1.0f, 0.0f, 1.0f});
    const f32 c011 = hash13(cell + Vec3{0.0f, 1.0f, 1.0f});
    const f32 c111 = hash13(cell + Vec3{1.0f, 1.0f, 1.0f});
    const f32 x00 = c000 + (c100 - c000) * blend.x;
    const f32 x10 = c010 + (c110 - c010) * blend.x;
    const f32 x01 = c001 + (c101 - c001) * blend.x;
    const f32 x11 = c011 + (c111 - c011) * blend.x;
    const f32 y0 = x00 + (x10 - x00) * blend.y;
    const f32 y1 = x01 + (x11 - x01) * blend.y;
    return y0 + (y1 - y0) * blend.z;
}

// Matches cloud_shape_fbm() in shaders/glsl/include/cloud_field.glsl.
inline f32 shape_fbm(const Vec3& p) {
    f32 sum = 0.0f;
    f32 amplitude = 0.5f;
    Vec3 sample = p;
    for (u32 octave = 0; octave < 4; ++octave) {
        sum += value_noise(sample) * amplitude;
        sample = sample * 2.03f + Vec3{1.7f, 9.2f, 3.4f};
        amplitude *= 0.5f;
    }
    return sum;
}

} // namespace whale::renderer::cloud_noise_detail
