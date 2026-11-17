// test_water_waves.cpp - CPU mirror of shaders/glsl/include/water.glsl.
//
// The Gerstner wave model is pure math over (position, time, wave words); this file
// mirrors it statement for statement in double precision (shared header
// noise_water_mirror.h), so a change on either side
// fails here. The cases pin the properties the doc spec relies on: dispersion and
// phase, the single-wave displacement/slope contract, the steepness saturate, the
// depth attenuation curve, the flat-sea normal, band linearity and the two-vec4 word
// stride.
//
//   .\build\windows-x64\bin\whale_tests.exe --filter water_waves

#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "noise_water_mirror.h"


namespace {

// A unit XZ direction.
water_mirror::Vec2 dir(double radians) {
    return {std::cos(radians), std::sin(radians)};
}

} // namespace

TEST_CASE(water_waves_dispersion_and_phase) {
    // Wave number k = 2*pi/lambda and deep-water phase speed omega = sqrt(k*g).
    const water_mirror::Vec2 d = water_mirror::dispersion(6.0, water_mirror::kGravity);
    const double k = 2.0 * water_mirror::kPi / 6.0;
    CHECK_NEAR(d.x, k, 1.0e-9);
    CHECK_NEAR(d.y, std::sqrt(k * water_mirror::kGravity), 1.0e-9);

    // Phase = k * dot(D, P) - omega * t: stationary in space at t=0, moving along D
    // as time advances.
    const water_mirror::Vec2 direction = dir(0.7);
    const double phase = d.x * (direction.x * 3.0 + direction.y * 1.0);
    CHECK_NEAR(phase, k * (std::cos(0.7) * 3.0 + std::sin(0.7) * 1.0), 1.0e-9);
    // Longer wavelength -> smaller wave number -> slower phase speed.
    const water_mirror::Vec2 long_wave = water_mirror::dispersion(24.0, water_mirror::kGravity);
    CHECK(long_wave.y < d.y);
}

TEST_CASE(water_waves_single_wave_contract) {
    // At phase 0 (P = 0, t = 0): vertical WPO is A, horizontal WPO is 0, the
    // horizontal slope is 0 and the crest proxy equals the steepness.
    water_mirror::WaveSample sample;
    const double amplitude = 0.4;
    const double wavelength = 5.0;
    const double steepness = 0.7;
    water_mirror::add_wave(sample, dir(0.0), wavelength, amplitude, steepness, {0.0, 0.0}, 0.0,
                           water_mirror::kGravity);
    CHECK_NEAR(sample.wpo.y, amplitude, 1.0e-9);
    CHECK_NEAR(sample.wpo.x, 0.0, 1.0e-9);
    CHECK_NEAR(sample.wpo.z, 0.0, 1.0e-9);
    CHECK_NEAR(sample.slope_xz.x, 0.0, 1.0e-9);
    CHECK_NEAR(sample.slope_xz.y, 0.0, 1.0e-9);
    // saturate(A * threshold / wavelength) with A*50/5 = 4 clamps to 1.
    CHECK_NEAR(sample.slope_up, steepness, 1.0e-9);
    CHECK_NEAR(sample.crest, steepness, 1.0e-9);

    // At phase -pi/2 (t = (pi/2)/omega): sin = -1, cos = 0. Horizontal WPO is
    // +q*A*D with q = S/(k*A), so the magnitude is S/k; vertical WPO is 0.
    water_mirror::WaveSample trough;
    const double omega = water_mirror::dispersion(wavelength, water_mirror::kGravity).y;
    const double t_quarter = (water_mirror::kPi / 2.0) / omega;
    water_mirror::add_wave(trough, dir(0.0), wavelength, amplitude, steepness, {0.0, 0.0},
                           t_quarter, water_mirror::kGravity);
    const double k = water_mirror::dispersion(wavelength, water_mirror::kGravity).x;
    const double q = steepness / (amplitude * k);
    CHECK_NEAR(trough.wpo.y, 0.0, 1.0e-9);
    CHECK_NEAR(trough.wpo.x, q * amplitude, 1.0e-9);
    CHECK_NEAR(trough.wpo.z, 0.0, 1.0e-9);
    CHECK_NEAR(trough.slope_xz.x, -k * amplitude, 1.0e-9);
    CHECK_NEAR(trough.slope_xz.y, 0.0, 1.0e-9);
    CHECK_NEAR(trough.slope_up, 0.0, 1.0e-9);
    CHECK_NEAR(trough.crest, 0.0, 1.0e-9);
}

TEST_CASE(water_waves_steepness_threshold_saturates) {
    // A * threshold / wavelength <= 1 scales the vertical slope term linearly;
    // above 1 it saturates.
    water_mirror::WaveSample gentle;
    water_mirror::add_wave(gentle, dir(0.0), 10.0, 0.1, 0.5, {0.0, 0.0}, 0.0, water_mirror::kGravity);
    CHECK_NEAR(gentle.slope_up, 0.5 * (0.1 * 50.0 / 10.0), 1.0e-9);

    water_mirror::WaveSample sharp;
    water_mirror::add_wave(sharp, dir(0.0), 2.0, 0.5, 0.5, {0.0, 0.0}, 0.0, water_mirror::kGravity);
    // 0.5 * 50 / 2 = 12.5 clamps to 1.
    CHECK_NEAR(sharp.slope_up, 0.5, 1.0e-9);
}

TEST_CASE(water_waves_depth_attenuation_curve) {
    // Zero water column depth erases the waves; the mask scale is the reference's
    // halved mask; deep water approaches 1.
    CHECK_NEAR(water_mirror::depth_attenuation(0.0, 2.0, 8.0), 0.0, 1.0e-9);
    CHECK_NEAR(water_mirror::depth_attenuation(2.0, 2.0, 8.0), 1.0 - std::exp(-2.0), 1.0e-9);
    CHECK(water_mirror::depth_attenuation(50.0, 2.0, 8.0) > 0.999);
    CHECK(water_mirror::depth_attenuation(50.0, 2.0, 8.0) <= 1.0);
    // A body with no waves erases everything (a flat pool).
    CHECK_NEAR(water_mirror::depth_attenuation(50.0, 2.0, 0.0), 0.0, 1.0e-9);
    // Negative depth clamps to the zero-depth value.
    CHECK_NEAR(water_mirror::depth_attenuation(-3.0, 2.0, 8.0), 0.0, 1.0e-9);
}

TEST_CASE(water_waves_flat_sea_normal_is_up) {
    // No waves: the reconstructed normal is (0, 1, 0) exactly.
    const water_mirror::WaveSample flat;
    const water_mirror::Vec3 normal = water_mirror::reconstruct_normal(flat);
    CHECK_NEAR(normal.x, 0.0, 1.0e-12);
    CHECK_NEAR(normal.y, 1.0, 1.0e-12);
    CHECK_NEAR(normal.z, 0.0, 1.0e-12);

    // A sloped sea reconstructs a unit-length normal whose up slot is the
    // normalized 1 - slope_up.
    water_mirror::WaveSample sloped;
    water_mirror::add_wave(sloped, dir(0.9), 4.0, 0.3, 0.8, {1.0, 2.0}, 0.37, water_mirror::kGravity);
    const water_mirror::Vec3 tilted = water_mirror::reconstruct_normal(sloped);
    const double length = std::sqrt(tilted.x * tilted.x + tilted.y * tilted.y + tilted.z * tilted.z);
    CHECK_NEAR(length, 1.0, 1.0e-9);
    const double up = 1.0 - sloped.slope_up;
    const double raw_length = std::sqrt(sloped.slope_xz.x * sloped.slope_xz.x + up * up +
                                        sloped.slope_xz.y * sloped.slope_xz.y);
    CHECK_NEAR(tilted.y, up / raw_length, 1.0e-9);
    CHECK_NEAR(tilted.x, sloped.slope_xz.x / raw_length, 1.0e-9);
    CHECK_NEAR(tilted.z, sloped.slope_xz.y / raw_length, 1.0e-9);
}

TEST_CASE(water_waves_band_linearity) {
    // Three bands, eight waves total. Summing the three band folds reproduces the
    // unfiltered fold: the body-level attenuation is band-independent.
    const std::vector<std::array<double, 8>> waves = {
        {1.0, 0.0, 12.0, 0.5, 0.6, 0.0, 0.0, 0.0},
        {0.0, 1.0, 9.0, 0.35, 0.5, 0.0, 0.0, 0.0},
        {-0.7, 0.7, 7.0, 0.25, 0.4, 1.0, 0.0, 0.0},
        {0.6, -0.8, 5.0, 0.2, 0.5, 1.0, 0.0, 0.0},
        {1.0, 1.0, 3.5, 0.12, 0.3, 2.0, 0.0, 0.0},
        {-1.0, 0.3, 2.6, 0.1, 0.4, 2.0, 0.0, 0.0},
        {0.2, -1.0, 2.1, 0.08, 0.5, 2.0, 0.0, 0.0},
        {0.9, 0.44, 1.8, 0.06, 0.6, 2.0, 0.0, 0.0},
    };
    const std::vector<std::array<double, 4>> packed = water_mirror::pack_waves(waves);

    const water_mirror::Vec2 p = {2.5, -1.25};
    const double time = 1.37;
    const double depth = 4.0;
    const double mask = 3.0;

    const water_mirror::WaveSample full = water_mirror::gerstner_waves(packed, 0, 8, -1, p, time,
                                                                       depth, mask,
                                                                       water_mirror::kGravity);
    const water_mirror::WaveSample low = water_mirror::gerstner_waves(packed, 0, 8, 0, p, time,
                                                                      depth, mask,
                                                                      water_mirror::kGravity);
    const water_mirror::WaveSample middle = water_mirror::gerstner_waves(packed, 0, 8, 1, p, time,
                                                                         depth, mask,
                                                                         water_mirror::kGravity);
    const water_mirror::WaveSample high = water_mirror::gerstner_waves(packed, 0, 8, 2, p, time,
                                                                       depth, mask,
                                                                       water_mirror::kGravity);

    CHECK_NEAR(low.wpo.x + middle.wpo.x + high.wpo.x, full.wpo.x, 1.0e-9);
    CHECK_NEAR(low.wpo.y + middle.wpo.y + high.wpo.y, full.wpo.y, 1.0e-9);
    CHECK_NEAR(low.wpo.z + middle.wpo.z + high.wpo.z, full.wpo.z, 1.0e-9);
    CHECK_NEAR(low.slope_xz.x + middle.slope_xz.x + high.slope_xz.x, full.slope_xz.x, 1.0e-9);
    CHECK_NEAR(low.crest + middle.crest + high.crest, full.crest, 1.0e-9);
}

TEST_CASE(water_waves_word_stride_and_offset_contract) {
    // Wave w occupies words w*2 and w*2+1: the packing both stages and the GPU
    // wrapper rely on. Wave 0's drive word must sit at word 1, wave 3's shape word
    // at word 6.
    const std::vector<std::array<double, 8>> waves = {
        {1.0, 0.0, 12.0, 0.5, 0.6, 0.0, 0.0, 0.0},
        {0.0, 1.0, 9.0, 0.35, 0.5, 0.0, 0.0, 0.0},
        {-0.7, 0.7, 7.0, 0.25, 0.4, 1.0, 0.0, 0.0},
        {0.6, -0.8, 5.0, 0.2, 0.5, 1.0, 0.0, 0.0},
    };
    const std::vector<std::array<double, 4>> packed = water_mirror::pack_waves(waves);
    CHECK(packed.size() == 8u);

    CHECK_NEAR(packed[0][0], 1.0, 1.0e-12);
    CHECK_NEAR(packed[0][2], 12.0, 1.0e-12);
    CHECK_NEAR(packed[1][0], 0.6, 1.0e-12); // wave 0 drive word at base+1
    CHECK_NEAR(packed[6][0], 0.6, 1.0e-12); // wave 3 shape word at 3*2
    CHECK_NEAR(packed[7][0], 0.5, 1.0e-12); // wave 3 drive word at 3*2+1
    CHECK_NEAR(packed[7][1], 1.0, 1.0e-12); // wave 3 band id

    // A fold starting at `first` reads the same waves the packing puts there: the
    // second half of the list folded alone equals a full fold over just those
    // waves.
    const water_mirror::Vec2 p = {0.4, 0.9};
    const water_mirror::WaveSample tail = water_mirror::gerstner_waves(packed, 2, 2, -1, p, 0.21,
                                                                       10.0, 2.0,
                                                                       water_mirror::kGravity);
    const std::vector<std::array<double, 4>> tail_only(packed.begin() + 4, packed.end());
    const water_mirror::WaveSample tail_direct = water_mirror::gerstner_waves(tail_only, 0, 2, -1, p,
                                                                              0.21, 10.0, 2.0,
                                                                              water_mirror::kGravity);
    CHECK_NEAR(tail.wpo.x, tail_direct.wpo.x, 1.0e-9);
    CHECK_NEAR(tail.wpo.y, tail_direct.wpo.y, 1.0e-9);
    CHECK_NEAR(tail.wpo.z, tail_direct.wpo.z, 1.0e-9);
}

TEST_CASE(water_waves_empty_list_is_flat) {
    // A body with no waves: every field stays zero and the normal reconstructs up,
    // regardless of depth.
    const std::vector<std::array<double, 4>> none;
    const water_mirror::WaveSample sample = water_mirror::gerstner_waves(none, 0, 0, -1, {1.0, 1.0},
                                                                         1.0, 5.0, 2.0,
                                                                         water_mirror::kGravity);
    CHECK_NEAR(sample.wpo.x, 0.0, 1.0e-12);
    CHECK_NEAR(sample.wpo.y, 0.0, 1.0e-12);
    CHECK_NEAR(sample.wpo.z, 0.0, 1.0e-12);
    CHECK_NEAR(sample.slope_up, 0.0, 1.0e-12);
    const water_mirror::Vec3 normal = water_mirror::reconstruct_normal(sample);
    CHECK_NEAR(normal.y, 1.0, 1.0e-12);
}
