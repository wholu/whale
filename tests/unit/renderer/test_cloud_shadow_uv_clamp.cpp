
// indices and handles non-finite UVs.".
#include "whale/renderer/CloudShadow.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

// Test-only accessors defined in engine/renderer/src/CloudShadow.cpp. They are deliberately not in
// the public CloudShadow.h so the opt-in helpers stay internal to the renderer.
namespace whale::renderer::cloud_shadow_uv_test {
f32 nearest(f32 uv, u32 extent);
f32 wrap(f32 uv);
f32 clamp_uv(f32 uv);
bool coords_valid(f32 x, f32 y, f32 lo, f32 hi);
} // namespace whale::renderer::cloud_shadow_uv_test

namespace {

constexpr u32 kResolution = 4;

f32 nan_value() { return std::numeric_limits<f32>::quiet_NaN(); }
f32 inf_value() { return std::numeric_limits<f32>::infinity(); }

// Identity light-space transform: clip == world == ndc (w = 1), so a caller can choose u and v
// directly. ndc.x = 1 -> u = 1, ndc.y = 1 -> v = 0.
renderer::CloudShadowFrame identity_frame() {
    renderer::CloudShadowFrame frame;
    frame.valid = true;
    frame.resolution = kResolution;
    frame.far_depth_km = 4.0f;
    frame.strength = 1.0f;
    frame.world_to_light_clip = Mat4::identity();
    frame.light_clip_to_world = Mat4::identity();
    return frame;
}

// 4x4 map encoding its texel: front_depth_km = x + 0.1 * y. Extinction and maximum optical depth
// stay zero so the sampled front depth is the only value under test.
std::vector<renderer::CloudShadowTexel> make_map() {
    std::vector<renderer::CloudShadowTexel> map(kResolution * kResolution);
    for (u32 y = 0; y < kResolution; ++y) {
        for (u32 x = 0; x < kResolution; ++x) {
            map[y * kResolution + x].front_depth_km =
                static_cast<f32>(x) + 0.1f * static_cast<f32>(y);
        }
    }
    return map;
}

} // namespace

TEST_CASE(cloud_shadow_uv_clamp_uv_one_maps_to_last_texel) {
    const renderer::CloudShadowFrame frame = identity_frame();
    const std::vector<renderer::CloudShadowTexel> map = make_map();

    // u = 1, v = 0: the bottom-right texel (x = 3, y = 0); a row == height read would be invalid.
    const renderer::CloudShadowSample last =
        renderer::sample_cloud_shadow(frame, map, Vec3{1.0f, 1.0f, 0.5f});
    CHECK_NEAR(last.front_depth_km, 3.0f, 1.0e-5f);
    CHECK(std::isfinite(last.visibility));

    // u = 0, v = 1: the first texel of the last row (x = 0, y = 3).
    const renderer::CloudShadowSample first_row_end =
        renderer::sample_cloud_shadow(frame, map, Vec3{-1.0f, -1.0f, 0.5f});
    CHECK_NEAR(first_row_end.front_depth_km, 0.3f, 1.0e-5f);
    CHECK(std::isfinite(first_row_end.visibility));
}

TEST_CASE(cloud_shadow_uv_clamp_non_finite_uvs_return_finite_fallback) {
    const renderer::CloudShadowFrame frame = identity_frame();
    const std::vector<renderer::CloudShadowTexel> map = make_map();
    const f32 non_finite[] = {nan_value(), inf_value(), -inf_value()};

    for (f32 bad : non_finite) {
        // Bad U, bad V and a bad projected depth must all take the same documented finite path.
        const Vec3 samples[] = {Vec3{bad, 1.0f, 0.5f}, Vec3{1.0f, bad, 0.5f},
                                Vec3{1.0f, 1.0f, bad}};
        for (const Vec3& world_m : samples) {
            const renderer::CloudShadowSample sample =
                renderer::sample_cloud_shadow(frame, map, world_m);
            REQUIRE(std::isfinite(sample.visibility));
            REQUIRE(std::isfinite(sample.optical_depth));
            REQUIRE(std::isfinite(sample.sample_depth_km));
            REQUIRE(std::isfinite(sample.front_depth_km));
            REQUIRE(std::isfinite(sample.mean_extinction));
            REQUIRE(std::isfinite(sample.max_optical_depth));
            CHECK_NEAR(sample.visibility, 1.0f, 1.0e-6f);
            CHECK_NEAR(sample.optical_depth, 0.0f, 1.0e-6f);
        }
    }
}

TEST_CASE(cloud_shadow_uv_clamp_helpers_follow_rules) {
    using namespace whale::renderer::cloud_shadow_uv_test;

    // NearestSampleUV: clamp(UV * width, 0, width - 1); UV = 1 must be the last texel.
    CHECK_NEAR(nearest(0.0f, 4), 0.0f, 1.0e-6f);
    CHECK_NEAR(nearest(0.5f, 4), 2.0f, 1.0e-6f);
    CHECK_NEAR(nearest(1.0f, 4), 3.0f, 1.0e-6f);
    CHECK_NEAR(nearest(2.0f, 4), 3.0f, 1.0e-6f);
    CHECK_NEAR(nearest(nan_value(), 4), 0.0f, 1.0e-6f);
    CHECK_NEAR(nearest(inf_value(), 4), 0.0f, 1.0e-6f);

    // GetTiledUV Wrap: isfinite(UV) ? UV - floor(UV) : 0.
    CHECK_NEAR(wrap(0.25f), 0.25f, 1.0e-6f);
    CHECK_NEAR(wrap(1.0f), 0.0f, 1.0e-6f);
    CHECK_NEAR(wrap(1.25f), 0.25f, 1.0e-6f);
    CHECK_NEAR(wrap(-0.25f), 0.75f, 1.0e-6f);
    CHECK_NEAR(wrap(nan_value()), 0.0f, 1.0e-6f);
    CHECK_NEAR(wrap(inf_value()), 0.0f, 1.0e-6f);

    // GetTiledUV Clamp: NaN -> 0, +/-Inf -> the clamped edge.
    CHECK_NEAR(clamp_uv(nan_value()), 0.0f, 1.0e-6f);
    CHECK_NEAR(clamp_uv(inf_value()), 1.0f, 1.0e-6f);
    CHECK_NEAR(clamp_uv(-inf_value()), 0.0f, 1.0e-6f);
    CHECK_NEAR(clamp_uv(0.5f), 0.5f, 1.0e-6f);
    CHECK_NEAR(clamp_uv(2.0f), 1.0f, 1.0e-6f);
    CHECK_NEAR(clamp_uv(-1.0f), 0.0f, 1.0e-6f);

    // The negated range test must reject NaN, which a `x < lo || x > hi` check would accept.
    CHECK(coords_valid(0.0f, 3.0f, -0.5f, 3.5f));
    CHECK(!coords_valid(nan_value(), 0.0f, -0.5f, 3.5f));
    CHECK(!coords_valid(0.0f, inf_value(), -0.5f, 3.5f));
}
