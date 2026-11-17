#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <cmath>
#include <vector>

// CPU mirror of the froxel lookup in shaders/glsl/fog_composite.frag.
//
// The composite reads one (scatter.rgb, transmittance) value from the low-resolution

// `SampleVolumetricFogFiltered` (HeightFogCommon.ush) with a three-step quality ladder:
//
// 0 trilinear - bilinear in XY, linear in Z (the original Whale path)
// 1 bicubic - cubic in XY, Z still sampled at the depth coordinate
// 2 tricubic - cubic in XY and Z
//
// (-415604, "Fix volumetric fog tricubic
// filtering sampling the wrong depth"), in Whale
// style. No code or text was copied and no `resources/` file was read.
//
// The fix that commit carries is an *ordering* bug, and it is the whole reason the
// ladder needs the Z half spelled out separately: the shared prerequisite block used
// to overwrite the first Z sample position with the raw depth coordinate. That is
// harmless for bicubic (which is *defined* to sample Z at the raw coordinate), but
// for tricubic it pins one of the two Z planes to the un-filtered position while the
// other stays cubic, so the third axis samples a depth the filter never asked for.
// Here the two Z sample positions are computed once by the same tap reduction as X and
// Y and never overwritten, and the bicubic path is the only one that reads the raw
// coordinate. `fog_cubic_taps` returns both positions so the wrong-plane composition
// can be written - and rejected - in a test.
//
// Whale's atlas is 2D (slice s lives in tile (s % columns, s / columns)), so the XY
// and Z axes are filtered by different code: XY by the bilinear tap inside one slice
// (`fog_sample_slice`), Z by blending two slices (`fog_sample_at_slice_z`). Both are
// the trilinear base tap that the reference's 3D hardware sampler provides, so the two-tap
// reduction on top of them is the same maths.
//
// Units/conventions: `grid_position` is in units where a texel centre sits on an
// integer (the composite computes it as `uv * grid.xy - 0.5`), and `slice_z` is the
// continuous slice coordinate with the same convention (0 = near plane, slices - 1 =
// far plane). Out-of-range coordinates clamp to the edge, exactly as the shader's
// `fetch_froxel` does.
namespace whale::renderer {

// The three-rung ladder, matching the reference's PERMUTATION_VOLUMETRIC_FOG_FILTERING_QUALITY.
enum class VolumetricFogFiltering : u32 {
    Trilinear = 0,
    Bicubic = 1,
    Tricubic = 2,
};

// Highest rung the composite implements.
inline constexpr u32 kVolumetricFogFilteringMax = 2;

// Clamps a requested rung into the implemented ladder. A caller that asks for a
// higher quality than exists gets the highest one rather than undefined behaviour.
[[nodiscard]] inline u32 fog_filtering_quality(u32 requested) {
    return requested > kVolumetricFogFilteringMax ? kVolumetricFogFilteringMax : requested;
}

// The froxel volume: slices * width * height, slice-major, each texel the
// (scatter.rgb, transmittance.a) pair volumetric_fog.comp writes into the atlas.
struct FogVolume {
    u32 width = 0;
    u32 height = 0;
    u32 slices = 0;
    std::vector<Vec4> texels;

    [[nodiscard]] bool empty() const { return texels.empty(); }
    [[nodiscard]] usize texel_count() const { return texels.size(); }
    [[nodiscard]] Vec4 at(u32 x, u32 y, u32 slice) const {
        return texels[(static_cast<usize>(slice) * height + y) * width + x];
    }
};

// Two-tap reduction of the cubic B-spline weights along one axis.
//
// The cubic B-spline weights on the four texels (floor(pos) - 1, floor(pos),
// floor(pos) + 1, floor(pos) + 2) are
// w0 = (1-f)^3/6, w1 = 2/3 - f^2(2-f)/2, w2 = 2/3 - (1-f)^2(1+f)/2, w3 = f^3/6
// with f = frac(position). Pairing the outer weight with its neighbour gives one tap
// at `h0` carrying `g0 = w0 + w1` and one at `h1` carrying `g1 = w2 + w3`, with
// h0 = floor - w0/g0, h1 = floor + 1 + w3/g1.
// The pair is exact for anything linear (g0 + g1 == 1 and g0*h0 + g1*h1 == position,
// which holds because w2 - w0 + 2*w3 == f), so a linear ramp is filtered to itself by
// every rung of the ladder. That identity is what the unit tests check, and a tap pair
// shifted by half a texel - the shape of a wrong-depth-plane composition - breaks it.
struct FogCubicTaps {
    f32 g0 = 0.0f;  // weight of the h0 tap (= w0 + w1)
    f32 g1 = 0.0f;  // weight of the h1 tap (= w2 + w3)
    f32 h0 = 0.0f;  // position of the first tap
    f32 h1 = 0.0f;  // position of the second tap
};

[[nodiscard]] inline FogCubicTaps fog_cubic_taps(f32 position) {
    const f32 floor_position = std::floor(position);
    const f32 f = position - floor_position;
    const f32 one_minus = 1.0f - f;
    const f32 w0 = one_minus * one_minus * one_minus * (1.0f / 6.0f);
    const f32 w1 = 2.0f / 3.0f - 0.5f * f * f * (2.0f - f);
    const f32 w2 = 2.0f / 3.0f - 0.5f * one_minus * one_minus * (1.0f + f);
    const f32 w3 = f * f * f * (1.0f / 6.0f);
    const f32 g0 = w0 + w1;
    const f32 g1 = w2 + w3;
    FogCubicTaps taps{};
    if (!(g0 > 1.0e-6f) || !(g1 > 1.0e-6f)) {
 // Unreachable for f in [0, 1), but a NaN position must not poison the volume.
        taps.g0 = 1.0f;
        taps.g1 = 0.0f;
        taps.h0 = position;
        taps.h1 = position;
        return taps;
    }
    taps.g0 = g0;
    taps.g1 = g1;
    taps.h0 = floor_position - w0 / g0;
    taps.h1 = floor_position + 1.0f + w3 / g1;
    return taps;
}

// Mirrors fetch_froxel: one texel of one slice, clamped to the grid.
[[nodiscard]] inline Vec4 fog_fetch_clamped(const FogVolume& volume, i32 x, i32 y, u32 slice) {
    const i32 width = static_cast<i32>(volume.width);
    const i32 height = static_cast<i32>(volume.height);
    const i32 clamped_x = x < 0 ? 0 : (x >= width ? width - 1 : x);
    const i32 clamped_y = y < 0 ? 0 : (y >= height ? height - 1 : y);
    const u32 clamped_slice = slice >= volume.slices ? volume.slices - 1 : slice;
    return volume.at(static_cast<u32>(clamped_x), static_cast<u32>(clamped_y), clamped_slice);
}

// Mirrors sample_slice: the bilinear tap inside one slice.
[[nodiscard]] inline Vec4 fog_sample_slice(const FogVolume& volume, Vec2 grid_position, u32 slice) {
    const f32 base_x = std::floor(grid_position.x);
    const f32 base_y = std::floor(grid_position.y);
    const f32 fraction_x = grid_position.x - base_x;
    const f32 fraction_y = grid_position.y - base_y;
    const i32 base_xi = static_cast<i32>(base_x);
    const i32 base_yi = static_cast<i32>(base_y);
    const Vec4 c00 = fog_fetch_clamped(volume, base_xi, base_yi, slice);
    const Vec4 c10 = fog_fetch_clamped(volume, base_xi + 1, base_yi, slice);
    const Vec4 c01 = fog_fetch_clamped(volume, base_xi, base_yi + 1, slice);
    const Vec4 c11 = fog_fetch_clamped(volume, base_xi + 1, base_yi + 1, slice);
    const Vec4 x0 = c00 * (1.0f - fraction_x) + c10 * fraction_x;
    const Vec4 x1 = c01 * (1.0f - fraction_x) + c11 * fraction_x;
    return x0 * (1.0f - fraction_y) + x1 * fraction_y;
}

// Mirrors sample_slice_z: the reference's hardware trilinear lookup at a fractional slice
// coordinate - two bilinear slice taps blended by the fraction, clamped to the volume.
[[nodiscard]] inline Vec4 fog_sample_at_slice_z(const FogVolume& volume, Vec2 grid_position,
                                                f32 slice_z) {
    if (volume.empty()) {
        return Vec4{};
    }
    const f32 max_slice = static_cast<f32>(volume.slices) - 1.0f;
    const f32 clamped = slice_z < 0.0f ? 0.0f : (slice_z > max_slice ? max_slice : slice_z);
    const f32 slice0 = std::floor(clamped);
    const u32 slice0_index = static_cast<u32>(slice0);
    const u32 slice1_index = slice0_index + 1u < volume.slices ? slice0_index + 1u : volume.slices - 1u;
    const f32 blend = clamped - slice0;
    const Vec4 a = fog_sample_slice(volume, grid_position, slice0_index);
    const Vec4 b = fog_sample_slice(volume, grid_position, slice1_index);
    return a * (1.0f - blend) + b * blend;
}

// The full ladder. rung 0 reproduces the original composite path exactly; rungs 1 and
// 2 are the cubic filters. Every rung answers for an out-of-range coordinate by
// clamping, so no composition can read outside the volume.
[[nodiscard]] inline Vec4 fog_sample_filtered(const FogVolume& volume, Vec2 grid_position,
                                             f32 slice_z, u32 quality) {
    if (volume.empty()) {
        return Vec4{};
    }
    if (quality >= static_cast<u32>(VolumetricFogFiltering::Tricubic)) {
 // All three axes use the same tap reduction; nothing overwrites a Z position.
        const FogCubicTaps tx = fog_cubic_taps(grid_position.x);
        const FogCubicTaps ty = fog_cubic_taps(grid_position.y);
        const FogCubicTaps tz = fog_cubic_taps(slice_z);
        const Vec4 row00 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h0), tz.h0);
        const Vec4 row10 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h0), tz.h0);
        const Vec4 x0 = row00 * tx.g0 + row10 * tx.g1;
        const Vec4 row01 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h1), tz.h0);
        const Vec4 row11 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h1), tz.h0);
        const Vec4 x1 = row01 * tx.g0 + row11 * tx.g1;
        const Vec4 plane0 = x0 * ty.g0 + x1 * ty.g1;
        const Vec4 col00 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h0), tz.h1);
        const Vec4 col10 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h0), tz.h1);
        const Vec4 y0 = col00 * tx.g0 + col10 * tx.g1;
        const Vec4 col01 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h1), tz.h1);
        const Vec4 col11 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h1), tz.h1);
        const Vec4 y1 = col01 * tx.g0 + col11 * tx.g1;
        const Vec4 plane1 = y0 * ty.g0 + y1 * ty.g1;
        return plane0 * tz.g0 + plane1 * tz.g1;
    }
    if (quality >= static_cast<u32>(VolumetricFogFiltering::Bicubic)) {
 // Cubic in XY only; Z stays at the original depth coordinate.
        const FogCubicTaps tx = fog_cubic_taps(grid_position.x);
        const FogCubicTaps ty = fog_cubic_taps(grid_position.y);
        const Vec4 row00 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h0), slice_z);
        const Vec4 row10 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h0), slice_z);
        const Vec4 x0 = row00 * tx.g0 + row10 * tx.g1;
        const Vec4 row01 = fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h1), slice_z);
        const Vec4 row11 = fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h1), slice_z);
        const Vec4 x1 = row01 * tx.g0 + row11 * tx.g1;
        return x0 * ty.g0 + x1 * ty.g1;
    }
    return fog_sample_at_slice_z(volume, grid_position, slice_z);
}

} // namespace whale::renderer