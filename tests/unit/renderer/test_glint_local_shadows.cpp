// Gates for the selective shadow rays that GIP-5 sends for local lights in the Glint radiosity solve.
// All device free: the module is the specification the shader mirrors.

#include "whale/renderer/GlintLocalLights.h"
#include "whale/renderer/GlintLocalShadows.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

namespace {

using whale::f32;
using whale::u32;
using whale::Vec3;
using namespace whale::renderer;

[[nodiscard]] GlintWorldLight make_point(const Vec3& position, f32 range, f32 intensity) {
    GlintWorldLight light;
    light.position = position;
    light.range = range;
    light.intensity = intensity;
    light.spot = false;
    return light;
}

[[nodiscard]] GlintWorldLight make_spot(const Vec3& position, const Vec3& axis, f32 range,
                                        f32 intensity) {
    GlintWorldLight light = make_point(position, range, intensity);
    light.spot = true;
    light.direction = axis;
    light.inner_cos = 0.9397f;  // 20 degrees
    light.outer_cos = 0.7071f;  // 45 degrees
    return light;
}

} // namespace

TEST_CASE(local_shadow_ray_is_shortened_at_both_ends) {
    // The ray must never enter the emitter's own proxy box, which is what used to extinguish every
    // emissive panel in the solve, and it must still cross the space in between so a wall blocks it.
    GlintLocalShadowConfig config;
    config.enabled = true;
    const Vec3 surface{0.0f, 0.0f, 0.0f};
    const Vec3 lamp{3.0f, 4.0f, 0.0f}; // 5 m away
    const GlintLocalShadowRay ray = glint_local_shadow_ray(surface, lamp, config, 1u, 1.0f, 1.0f);
    CHECK(ray.trace);
    // Starts one start-bias along the direction, stops one end-bias short of the light.
    const f32 expected_start = kGlintLocalShadowStartBias;
    CHECK_NEAR(length(ray.origin - surface), expected_start, 1.0e-5f);
    CHECK_NEAR(ray.distance, 5.0f - kGlintLocalShadowStartBias - kGlintLocalShadowEndBias, 1.0e-5f);
    CHECK_NEAR(length(ray.direction), 1.0f, 1.0e-5f);
    // The far end of the traced segment is short of the light by exactly the end bias.
    const Vec3 far_point{ray.origin.x + ray.direction.x * ray.distance,
                         ray.origin.y + ray.direction.y * ray.distance,
                         ray.origin.z + ray.direction.z * ray.distance};
    CHECK_NEAR(length(lamp - far_point), kGlintLocalShadowEndBias, 1.0e-4f);
}

TEST_CASE(local_shadow_ray_skips_degenerate_and_disabled_queries) {
    GlintLocalShadowConfig disabled; // defaults to off
    const Vec3 surface{1.0f, 2.0f, 3.0f};
    const Vec3 lamp{4.0f, 6.0f, 3.0f};
    CHECK(!glint_local_shadow_ray(surface, lamp, disabled, 8u, 1.0f, 1.0f).trace);

    GlintLocalShadowConfig config;
    config.enabled = true;
    // No budget left: the shader already spent its rays on stronger lights.
    CHECK(!glint_local_shadow_ray(surface, lamp, config, 0u, 1.0f, 1.0f).trace);
    // A light closer than the two biases leaves no segment to test.
    CHECK(!glint_local_shadow_ray(surface, Vec3{1.0f, 2.0f, 3.01f}, config, 8u, 1.0f, 1.0f).trace);
    // Coincident light and surface is degenerate rather than a zero-length ray.
    CHECK(!glint_local_shadow_ray(surface, surface, config, 8u, 1.0f, 1.0f).trace);
    // Non-finite input must not produce a trace with NaN direction.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!glint_local_shadow_ray(Vec3{nan, 0.0f, 0.0f}, lamp, config, 8u, 1.0f, 1.0f).trace);
    CHECK(!glint_local_shadow_ray(surface, Vec3{0.0f, nan, 0.0f}, config, 8u, 1.0f, 1.0f).trace);
    // Normalising a huge distance must stay finite.
    const GlintLocalShadowRay far_ray =
        glint_local_shadow_ray(surface, Vec3{1.0e6f, 0.0f, 0.0f}, config, 8u, 1.0f, 1.0f);
    CHECK(far_ray.trace);
    CHECK(std::isfinite(far_ray.distance));
    CHECK(std::isfinite(far_ray.direction.x));
}

TEST_CASE(local_shadow_relative_threshold_only_removes_traces) {
    GlintLocalShadowConfig config;
    config.enabled = true;
    config.relative_threshold = 0.25f;
    const Vec3 surface{0.0f, 0.0f, 0.0f};
    const Vec3 lamp{0.0f, 2.0f, 0.0f};
    // A light at a quarter of the texel's strongest light is worth one ray.
    CHECK(glint_local_shadow_ray(surface, lamp, config, 8u, 0.30f, 1.0f).trace);
    // Far below it is not: a ray that cannot change the result must not cost one.
    CHECK(!glint_local_shadow_ray(surface, lamp, config, 8u, 0.10f, 1.0f).trace);
    // A zero threshold traces everything that survives the geometric test, and a non-finite
    // irradiance is dropped rather than compared.
    config.relative_threshold = 0.0f;
    CHECK(glint_local_shadow_ray(surface, lamp, config, 8u, 0.0f, 1.0f).trace);
    config.relative_threshold = 0.25f;
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!glint_local_shadow_ray(surface, lamp, config, 8u, nan, 1.0f).trace);
}

TEST_CASE(local_shadow_config_clamps_and_the_packed_block_carries_the_flag) {
    // The flag lands in the packed block's unused cone lanes, so enabling the rays costs no bytes and
    // a disabled policy writes the zeros the pre-shadow build wrote.
    GlintLocalShadowConfig clamped = glint_local_shadow_clamp({true, 0u, 5.0f});
    CHECK(clamped.max_traced == 1u);
    CHECK_NEAR(clamped.relative_threshold, 1.0f, 0.0f);
    clamped = glint_local_shadow_clamp({true, 1000u, -1.0f});
    CHECK(clamped.max_traced == kGlintLocalShadowMaxTraced);
    CHECK_NEAR(clamped.relative_threshold, 0.0f, 0.0f);
    clamped = glint_local_shadow_clamp({true, 4u, std::numeric_limits<f32>::quiet_NaN()});
    CHECK(clamped.max_traced == 4u);
    CHECK_NEAR(clamped.relative_threshold, 0.0f, 0.0f);
    // Disabled normalises to no budget, so no caller can trace by accident.
    const GlintLocalShadowConfig off = glint_local_shadow_clamp({false, 8u, 0.5f});
    CHECK(off.max_traced == 0u);
    CHECK_NEAR(off.relative_threshold, 0.0f, 0.0f);
    CHECK_NEAR(glint_local_shadow_flag(off), 0.0f, 0.0f);
    CHECK_NEAR(glint_local_shadow_flag({true, 8u, 0.0f}), 1.0f, 0.0f);

    std::vector<GlintWorldLight> lights{make_point(Vec3{0.0f, 1.0f, 0.0f}, 4.0f, 2.0f),
                                       make_spot(Vec3{2.0f, 1.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f},
                                                 4.0f, 3.0f)};
    GlintLocalLightsGpu block;
    REQUIRE(glint_pack_local_lights(lights, block) == 2u);
    for (u32 slot = 0; slot < 2u; ++slot) {
        CHECK_NEAR(block.lights[slot].cone[2], 0.0f, 0.0f);
        CHECK_NEAR(block.lights[slot].cone[3], 0.0f, 0.0f);
    }
    // Disabled must be byte-identical to the pre-shadow pack, which is what protects existing captures.
    GlintLocalLightsGpu baseline;
    REQUIRE(glint_pack_local_lights(lights, baseline, 0u, GlintLocalShadowConfig{}) == 2u);
    for (u32 slot = 0; slot < 2u; ++slot) {
        for (u32 lane = 0; lane < 4u; ++lane) {
            CHECK(baseline.lights[slot].cone[lane] == block.lights[slot].cone[lane]);
        }
    }

    GlintLocalShadowConfig enabled;
    enabled.enabled = true;
    GlintLocalLightsGpu shadowed;
    REQUIRE(glint_pack_local_lights(lights, shadowed, 0u, enabled) == 2u);
    for (u32 slot = 0; slot < 2u; ++slot) {
        CHECK_NEAR(shadowed.lights[slot].cone[2], 1.0f, 0.0f);
        CHECK_NEAR(shadowed.lights[slot].cone[3], kGlintLocalShadowEndBias, 1.0e-6f);
        // The cone pair and the colour are untouched by the shadow policy.
        CHECK(shadowed.lights[slot].cone[0] == baseline.lights[slot].cone[0]);
        CHECK(shadowed.lights[slot].cone[1] == baseline.lights[slot].cone[1]);
        CHECK(shadowed.lights[slot].color_intensity[3] == baseline.lights[slot].color_intensity[3]);
    }
    // A spot keeps its axis and kind; the shadow flag does not disturb the cone test. The rank order
    // is by reach power (the spot is the brighter light), so the spot is found by kind, not by slot.
    u32 spot_slot = 2u;
    for (u32 slot = 0; slot < 2u; ++slot) {
        if (shadowed.lights[slot].direction_kind[3] == 1.0f) {
            spot_slot = slot;
        }
    }
    REQUIRE(spot_slot < 2u);
    CHECK(shadowed.lights[spot_slot].direction_kind[0] < 0.0f);
    CHECK(shadowed.lights[spot_slot].cone[0] > shadowed.lights[spot_slot].cone[1]);
}

TEST_CASE(local_shadow_queries_are_deterministic) {
    GlintLocalShadowConfig config;
    config.enabled = true;
    const Vec3 surface{0.25f, 1.5f, -2.0f};
    const Vec3 lamp{-3.5f, 4.0f, 1.25f};
    const GlintLocalShadowRay first = glint_local_shadow_ray(surface, lamp, config, 3u, 0.5f, 1.0f);
    for (u32 repeat = 0; repeat < 4u; ++repeat) {
        const GlintLocalShadowRay other =
            glint_local_shadow_ray(surface, lamp, config, 3u, 0.5f, 1.0f);
        CHECK(other.trace == first.trace);
        CHECK(other.origin.x == first.origin.x);
        CHECK(other.origin.y == first.origin.y);
        CHECK(other.origin.z == first.origin.z);
        CHECK(other.direction.x == first.direction.x);
        CHECK(other.distance == first.distance);
    }
}
