// Tests for the froxel lookup's filtering ladder: the trilinear default, the
// XY-only bicubic rung and the full tricubic rung, plus the wrong-depth-plane
// composition the fix removes.
//
// The volume is synthetic and the expectations are hand-written, so the tests check the
// filtering maths itself rather than agreement with another implementation of it.
#include "whale/renderer/VolumetricFog.h"
#include "whale/renderer/VolumetricFogFilter.h"
#include "test_framework.h"

#include <cmath>

namespace {

using namespace whale;
using whale::renderer::FogVolume;

constexpr u32 kTestWidth = 8;
constexpr u32 kTestHeight = 6;
constexpr u32 kTestSlices = 5;

FogVolume make_volume(u32 width, u32 height, u32 slices) {
    FogVolume volume;
    volume.width = width;
    volume.height = height;
    volume.slices = slices;
    volume.texels.assign(static_cast<usize>(width) * height * slices, Vec4{});
    return volume;
}

void fill(FogVolume& volume, f32 value) {
    for (Vec4& texel : volume.texels) {
        texel = Vec4(value, value, value, value);
    }
}

// One texel of one slice, clamped to the grid - written out here instead of calling the
// accessor under test, so the reference below is independent of it.
Vec4 clamped_texel(const FogVolume& volume, i32 x, i32 y, u32 slice) {
    const i32 width = static_cast<i32>(volume.width);
    const i32 height = static_cast<i32>(volume.height);
    const i32 clamped_x = x < 0 ? 0 : (x >= width ? width - 1 : x);
    const i32 clamped_y = y < 0 ? 0 : (y >= height ? height - 1 : y);
    const u32 clamped_slice = slice >= volume.slices ? volume.slices - 1u : slice;
    return volume.at(static_cast<u32>(clamped_x), static_cast<u32>(clamped_y), clamped_slice);
}

// Linear in the slice index only, constant across XY.
void fill_z_ramp(FogVolume& volume) {
    const f32 span = static_cast<f32>(volume.slices) - 1.0f;
    for (u32 slice = 0; slice < volume.slices; ++slice) {
        const f32 value = static_cast<f32>(slice) / span;
        for (u32 y = 0; y < volume.height; ++y) {
            for (u32 x = 0; x < volume.width; ++x) {
                volume.texels[(static_cast<usize>(slice) * volume.height + y) * volume.width + x] =
                    Vec4(value, value * 0.5f, value * 0.25f, value);
            }
        }
    }
}

// Linear in X only.
void fill_x_ramp(FogVolume& volume) {
    const f32 span = static_cast<f32>(volume.width) - 1.0f;
    for (u32 slice = 0; slice < volume.slices; ++slice) {
        for (u32 y = 0; y < volume.height; ++y) {
            for (u32 x = 0; x < volume.width; ++x) {
                const f32 value = static_cast<f32>(x) / span;
                volume.texels[(static_cast<usize>(slice) * volume.height + y) * volume.width + x] =
                    Vec4(value, value * 0.5f, value * 0.25f, value);
            }
        }
    }
}

// Bilinear in X and Z, constant in Y.
void fill_xz_ramp(FogVolume& volume) {
    const f32 x_span = static_cast<f32>(volume.width) - 1.0f;
    const f32 z_span = static_cast<f32>(volume.slices) - 1.0f;
    for (u32 slice = 0; slice < volume.slices; ++slice) {
        for (u32 y = 0; y < volume.height; ++y) {
            for (u32 x = 0; x < volume.width; ++x) {
                const f32 value = static_cast<f32>(x) / x_span * 0.75f +
                                  static_cast<f32>(slice) / z_span * 0.25f;
                volume.texels[(static_cast<usize>(slice) * volume.height + y) * volume.width + x] =
                    Vec4(value, value, value, value);
            }
        }
    }
}

// A smooth step across Z only, constant across XY. The step makes the two depth-axis
// treatments visibly different, which is the point of the ladder.
void fill_z_step(FogVolume& volume) {
    const f32 span = static_cast<f32>(volume.slices) - 1.0f;
    for (u32 slice = 0; slice < volume.slices; ++slice) {
        const f32 t = static_cast<f32>(slice) / span;
        const f32 value = t * t * (3.0f - 2.0f * t);  // smoothstep
        for (u32 y = 0; y < volume.height; ++y) {
            for (u32 x = 0; x < volume.width; ++x) {
                volume.texels[(static_cast<usize>(slice) * volume.height + y) * volume.width + x] =
                    Vec4(value, value, value, value);
            }
        }
    }
}

// A smooth step across X only, constant in Y and Z.
void fill_x_step(FogVolume& volume) {
    const f32 span = static_cast<f32>(volume.width) - 1.0f;
    for (u32 slice = 0; slice < volume.slices; ++slice) {
        for (u32 y = 0; y < volume.height; ++y) {
            for (u32 x = 0; x < volume.width; ++x) {
                const f32 t = static_cast<f32>(x) / span;
                const f32 value = t * t * (3.0f - 2.0f * t);
                volume.texels[(static_cast<usize>(slice) * volume.height + y) * volume.width + x] =
                    Vec4(value, value, value, value);
            }
        }
    }
}

// Hand-written reference for the original composite path: the bilinear XY tap at the two
// bracketing slices blended by the fraction, every fetch clamped. Written as explicit
// corner texels with manual weights rather than by calling the code under test.
Vec4 reference_trilinear(const FogVolume& volume, f32 grid_x, f32 grid_y, f32 slice_z) {
    const f32 max_slice = static_cast<f32>(volume.slices) - 1.0f;
    const f32 clamped_z = slice_z < 0.0f ? 0.0f : (slice_z > max_slice ? max_slice : slice_z);
    const f32 slice0 = std::floor(clamped_z);
    const f32 blend = clamped_z - slice0;
    const f32 slice1 = slice0 + 1.0f < static_cast<f32>(volume.slices)
                           ? slice0 + 1.0f
                           : static_cast<f32>(volume.slices) - 1.0f;
    const i32 base_x = static_cast<i32>(std::floor(grid_x));
    const i32 base_y = static_cast<i32>(std::floor(grid_y));
    const f32 fx = grid_x - static_cast<f32>(base_x);
    const f32 fy = grid_y - static_cast<f32>(base_y);
    const f32 weights_x[2] = {1.0f - fx, fx};
    const f32 weights_y[2] = {1.0f - fy, fy};

    Vec4 plane0{};
    Vec4 plane1{};
    for (u32 yi = 0; yi < 2; ++yi) {
        Vec4 row0{};
        Vec4 row1{};
        for (u32 xi = 0; xi < 2; ++xi) {
            row0 = row0 + clamped_texel(volume, base_x + static_cast<i32>(xi),
                                        base_y + static_cast<i32>(yi),
                                        static_cast<u32>(slice0)) *
                              weights_x[xi];
            row1 = row1 + clamped_texel(volume, base_x + static_cast<i32>(xi),
                                        base_y + static_cast<i32>(yi),
                                        static_cast<u32>(slice1)) *
                              weights_x[xi];
        }
        plane0 = plane0 + row0 * weights_y[yi];
        plane1 = plane1 + row1 * weights_y[yi];
    }
    return plane0 * (1.0f - blend) + plane1 * blend;
}

// The pre-fix composition: the same tricubic filter except the first depth plane is
// pinned to the raw depth coordinate while the second stays cubic. Written here so the
// wrong plane can be measured and rejected.
Vec4 wrong_depth_plane_tricubic(const FogVolume& volume, f32 grid_x, f32 grid_y, f32 slice_z) {
    const renderer::FogCubicTaps tx = renderer::fog_cubic_taps(grid_x);
    const renderer::FogCubicTaps ty = renderer::fog_cubic_taps(grid_y);
    const renderer::FogCubicTaps tz = renderer::fog_cubic_taps(slice_z);
    const Vec4 row00 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h0), slice_z);
    const Vec4 row10 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h0), slice_z);
    const Vec4 x0 = row00 * tx.g0 + row10 * tx.g1;
    const Vec4 row01 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h1), slice_z);
    const Vec4 row11 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h1), slice_z);
    const Vec4 x1 = row01 * tx.g0 + row11 * tx.g1;
    const Vec4 plane0 = x0 * ty.g0 + x1 * ty.g1;
    const Vec4 col00 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h0), tz.h1);
    const Vec4 col10 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h0), tz.h1);
    const Vec4 y0 = col00 * tx.g0 + col10 * tx.g1;
    const Vec4 col01 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h0, ty.h1), tz.h1);
    const Vec4 col11 = renderer::fog_sample_at_slice_z(volume, Vec2(tx.h1, ty.h1), tz.h1);
    const Vec4 y1 = col01 * tx.g0 + col11 * tx.g1;
    const Vec4 plane1 = y0 * ty.g0 + y1 * ty.g1;
    return plane0 * tz.g0 + plane1 * tz.g1;
}

} // namespace

TEST_CASE(volumetric_fog_filtering_ladder_is_opt_in_and_clamped) {
    // The default is the original trilinear composite, so an existing caller that never
    // touches the knob is unchanged.
    renderer::FogFrameParams params;
    CHECK(params.filtering_quality == 0u);

    CHECK(renderer::fog_filtering_quality(0) == 0u);
    CHECK(renderer::fog_filtering_quality(1) == 1u);
    CHECK(renderer::fog_filtering_quality(2) == 2u);
    CHECK(renderer::fog_filtering_quality(3) == 2u);
    CHECK(renderer::fog_filtering_quality(0xffffffffu) == 2u);

    CHECK(static_cast<u32>(renderer::VolumetricFogFiltering::Trilinear) == 0u);
    CHECK(static_cast<u32>(renderer::VolumetricFogFiltering::Bicubic) == 1u);
    CHECK(static_cast<u32>(renderer::VolumetricFogFiltering::Tricubic) == 2u);
}

TEST_CASE(volumetric_fog_trilinear_rung_reproduces_the_original_composite) {
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_xz_ramp(volume);

    const f32 positions_x[] = {0.0f, 0.0f, 3.0f, 5.5f, 7.0f, 7.0f, 11.5f};
    const f32 positions_y[] = {0.0f, 4.0f, 1.25f, 5.0f, 0.0f, 5.0f, 2.5f};
    const f32 positions_z[] = {0.0f, 4.0f, 1.5f, 2.25f, 4.0f, -3.0f, 40.0f};
    for (u32 index = 0; index < 7; ++index) {
        const Vec2 grid_position(positions_x[index], positions_y[index]);
        const Vec4 expected =
            reference_trilinear(volume, positions_x[index], positions_y[index], positions_z[index]);
        const Vec4 actual =
            renderer::fog_sample_filtered(volume, grid_position, positions_z[index],
                                          renderer::fog_filtering_quality(0));
        CHECK_NEAR(actual.x, expected.x, 1.0e-6);
        CHECK_NEAR(actual.y, expected.y, 1.0e-6);
        CHECK_NEAR(actual.z, expected.z, 1.0e-6);
        CHECK_NEAR(actual.w, expected.w, 1.0e-6);
    }
}

TEST_CASE(volumetric_fog_cubic_rungs_reproduce_a_linear_ramp_exactly) {
    // A linear ramp is the identity for every rung: weights that sum to one and whose
    // first moment is the sample position cannot move a linear function. This is the
    // property a half-texel tap shift - the shape of the wrong-depth-plane bug - breaks.
    //
    // The positions are kept at least one texel inside the volume on purpose: a cubic
    // tap pair reaches about one texel past the sample, so within a texel of the
    // boundary the taps clamp to the edge and the answer is bounded but is no longer
    // the exact ramp. The trilinear rung never leaves the volume at all, which is why
    // the rung-0 comparison in the case above covers the boundary and this one does not.
    FogVolume z_ramp = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_z_ramp(z_ramp);
    FogVolume x_ramp = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_x_ramp(x_ramp);
    FogVolume xz_ramp = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_xz_ramp(xz_ramp);

    const f32 xs[] = {1.0f, 1.5f, 3.3f, 4.5f, 5.5f, 2.0f, 4.0f};
    const f32 ys[] = {1.0f, 2.5f, 1.0f, 4.0f, 2.5f, 4.5f, 3.5f};
    const f32 zs[] = {1.0f, 1.5f, 2.0f, 2.75f, 3.0f, 1.25f, 2.5f};
    const f32 x_span = static_cast<f32>(kTestWidth) - 1.0f;
    const f32 z_span = static_cast<f32>(kTestSlices) - 1.0f;
    for (u32 index = 0; index < 7; ++index) {
        const Vec2 grid_position(xs[index], ys[index]);
        const f32 slice_z = zs[index];
        const f32 x_value = xs[index] / x_span;
        const f32 z_value = slice_z / z_span;
        const Vec4 ramp_z(z_value, z_value * 0.5f, z_value * 0.25f, z_value);
        const Vec4 ramp_x(x_value, x_value * 0.5f, x_value * 0.25f, x_value);
        const f32 ramp_xz_value = x_value * 0.75f + z_value * 0.25f;

        for (u32 quality = 0; quality <= renderer::kVolumetricFogFilteringMax; ++quality) {
            const Vec4 z_answer = renderer::fog_sample_filtered(z_ramp, grid_position, slice_z, quality);
            CHECK_NEAR(z_answer.x, ramp_z.x, 2.0e-5);
            CHECK_NEAR(z_answer.y, ramp_z.y, 2.0e-5);
            CHECK_NEAR(z_answer.z, ramp_z.z, 2.0e-5);

            const Vec4 x_answer = renderer::fog_sample_filtered(x_ramp, grid_position, slice_z, quality);
            CHECK_NEAR(x_answer.x, ramp_x.x, 2.0e-5);
            CHECK_NEAR(x_answer.y, ramp_x.y, 2.0e-5);
            CHECK_NEAR(x_answer.z, ramp_x.z, 2.0e-5);

            const Vec4 xz_answer =
                renderer::fog_sample_filtered(xz_ramp, grid_position, slice_z, quality);
            CHECK_NEAR(xz_answer.x, ramp_xz_value, 2.0e-5);
            CHECK_NEAR(xz_answer.w, ramp_xz_value, 2.0e-5);
        }
    }
}

TEST_CASE(volumetric_fog_constant_volume_is_fixed_by_every_rung) {
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill(volume, 0.375f);

    for (u32 quality = 0; quality <= renderer::kVolumetricFogFilteringMax; ++quality) {
        const Vec4 answer = renderer::fog_sample_filtered(volume, Vec2(3.5f, 2.5f), 2.5f, quality);
        CHECK_NEAR(answer.x, 0.375f, 1.0e-6);
        CHECK_NEAR(answer.y, 0.375f, 1.0e-6);
        CHECK_NEAR(answer.z, 0.375f, 1.0e-6);
        CHECK_NEAR(answer.w, 0.375f, 1.0e-6);
    }
    // Out-of-range coordinates clamp to the edge, which holds the same constant.
    for (u32 quality = 0; quality <= renderer::kVolumetricFogFilteringMax; ++quality) {
        const Vec4 answer = renderer::fog_sample_filtered(volume, Vec2(-8.0f, 40.0f), -1.0f, quality);
        CHECK_NEAR(answer.x, 0.375f, 1.0e-6);
        CHECK_NEAR(answer.w, 0.375f, 1.0e-6);
    }
}

TEST_CASE(volumetric_fog_bicubic_keeps_the_depth_axis_at_the_original_coordinate) {
    // A volume that varies only in Z: the XY filter is the identity on a constant plane,
    // so the bicubic rung answers exactly what the trilinear rung answers - it must not
    // filter depth. The tricubic rung does, and its answer is different.
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_z_step(volume);

    const f32 xs[] = {0.0f, 2.5f, 5.5f, 7.0f, 3.25f};
    const f32 ys[] = {2.5f, 1.0f, 4.0f, 0.0f, 5.0f};
    const f32 zs[] = {0.5f, 1.5f, 2.5f, 3.5f, 2.0f};
    u32 differing = 0;
    for (u32 index = 0; index < 5; ++index) {
        const Vec2 grid_position(xs[index], ys[index]);
        const f32 slice_z = zs[index];
        const Vec4 trilinear = renderer::fog_sample_filtered(volume, grid_position, slice_z, 0u);
        const Vec4 bicubic = renderer::fog_sample_filtered(volume, grid_position, slice_z, 1u);
        const Vec4 tricubic = renderer::fog_sample_filtered(volume, grid_position, slice_z, 2u);

        CHECK_NEAR(bicubic.x, trilinear.x, 1.0e-6);
        CHECK_NEAR(bicubic.w, trilinear.w, 1.0e-6);
        if (std::fabs(tricubic.x - trilinear.x) > 1.0e-3f) {
            ++differing;
        }
    }
    CHECK(differing > 0u);
}

TEST_CASE(volumetric_fog_tricubic_equals_bicubic_when_only_xy_varies) {
    // The mirror image of the previous case: a volume that varies only in X exercises
    // the XY filter, where both cubic rungs must agree because the depth filter is the
    // identity on a volume that is constant in Z. The bilinear rung does not.
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_x_step(volume);

    const f32 xs[] = {1.5f, 2.5f, 3.5f, 4.25f, 5.25f};
    const f32 zs[] = {0.5f, 2.5f, 4.0f, 1.75f, 3.25f};
    u32 differing = 0;
    for (u32 index = 0; index < 5; ++index) {
        const Vec2 grid_position(xs[index], 2.5f);
        const Vec4 bicubic = renderer::fog_sample_filtered(volume, grid_position, zs[index], 1u);
        const Vec4 tricubic = renderer::fog_sample_filtered(volume, grid_position, zs[index], 2u);
        const Vec4 trilinear = renderer::fog_sample_filtered(volume, grid_position, zs[index], 0u);
        CHECK_NEAR(tricubic.x, bicubic.x, 1.0e-6);
        CHECK_NEAR(tricubic.w, bicubic.w, 1.0e-6);
        if (std::fabs(bicubic.x - trilinear.x) > 1.0e-3f) {
            ++differing;
        }
    }
    CHECK(differing > 0u);
}

TEST_CASE(volumetric_fog_tricubic_does_not_sample_the_wrong_depth_plane) {
    // The bug itself. Pinning the first depth plane to the raw depth coordinate while
    // the second stays cubic moves the filtered value, and it moves a linear ramp to
    // something that is not the ramp. The correct composition reproduces the ramp, so
    // the two are distinguishable and only one of them is right.
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_z_ramp(volume);

    const f32 xs[] = {1.5f, 3.25f, 5.5f, 2.75f};
    const f32 ys[] = {1.5f, 2.5f, 3.5f, 3.0f};
    const f32 zs[] = {1.25f, 1.5f, 2.75f, 2.5f};
    const f32 z_span = static_cast<f32>(kTestSlices) - 1.0f;
    u32 wrong_plane_visible = 0;
    for (u32 index = 0; index < 4; ++index) {
        const Vec2 grid_position(xs[index], ys[index]);
        const f32 slice_z = zs[index];
        const Vec4 correct = renderer::fog_sample_filtered(volume, grid_position, slice_z, 2u);
        const Vec4 wrong = wrong_depth_plane_tricubic(volume, xs[index], ys[index], slice_z);

        // The correct answer is the ramp itself, to filtering precision.
        CHECK_NEAR(correct.x, slice_z / z_span, 2.0e-5);
        CHECK_NEAR(correct.w, slice_z / z_span, 2.0e-5);

        // The wrong-plane composition drifts away from it by more than that precision.
        if (std::fabs(wrong.x - correct.x) > 1.0e-3f || std::fabs(wrong.w - correct.w) > 1.0e-3f) {
            ++wrong_plane_visible;
        }
    }
    CHECK(wrong_plane_visible > 0u);
}

TEST_CASE(volumetric_fog_cubic_rungs_never_read_outside_the_volume) {
    FogVolume volume = make_volume(kTestWidth, kTestHeight, kTestSlices);
    fill_x_step(volume);

    // Arbitrary out-of-range coordinates must answer with a clamped texel, not read past
    // the volume or produce a NaN.
    const f32 xs[] = {-20.0f, 40.0f, 1000.0f, -0.5f, 7.5f};
    const f32 ys[] = {-3.0f, 99.0f, 12.0f, 0.5f, 5.5f};
    const f32 zs[] = {-1.0f, 9.0f, 100.0f, 2.5f, 0.25f};
    for (u32 index = 0; index < 5; ++index) {
        for (u32 quality = 0; quality <= renderer::kVolumetricFogFilteringMax; ++quality) {
            const Vec4 answer =
                renderer::fog_sample_filtered(volume, Vec2(xs[index], ys[index]), zs[index], quality);
            CHECK(std::isfinite(answer.x));
            CHECK(std::isfinite(answer.y));
            CHECK(std::isfinite(answer.z));
            CHECK(std::isfinite(answer.w));
            CHECK(answer.x >= -1.0e-6f);
            CHECK(answer.x <= 1.0f + 1.0e-6f);
            CHECK(answer.w >= -1.0e-6f);
            CHECK(answer.w <= 1.0f + 1.0e-6f);
        }
    }

    // An empty volume answers with zero rather than reading nothing.
    const FogVolume empty{};
    const Vec4 answer = renderer::fog_sample_filtered(empty, Vec2(1.0f, 1.0f), 1.0f, 2u);
    CHECK_NEAR(answer.x, 0.0f, 1.0e-6);
    CHECK_NEAR(answer.w, 0.0f, 1.0e-6);
}