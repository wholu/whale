// test_glint_field.cpp - part of tests/unit/renderer/test_glint.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_glint_shared.h.

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;

#include "unit/renderer/test_glint_shared.h"

TEST_CASE(glint_probe_ambient_replaces_ibl_without_double_count) {
    using namespace renderer;
    const Vec3 albedo{0.8f, 0.8f, 0.8f};
    const Vec3 kd{0.9f, 0.9f, 0.9f};
    const f32 ao = 1.0f;
    const Vec3 ibl_diffuse{0.4f, 0.5f, 0.6f};
    // Choose the probe E/pi so the probe diffuse term is exactly twice the IBL term.
    const Vec3 probe_irradiance{2.0f * ibl_diffuse.x / (albedo.x * kd.x * ao),
                                2.0f * ibl_diffuse.y / (albedo.y * kd.y * ao),
                                2.0f * ibl_diffuse.z / (albedo.z * kd.z * ao)};

    const GlintAmbientBlend full = glint_blend_diffuse_ambient(
        true, 1.0f, probe_irradiance, 1.0f, ibl_diffuse, albedo, kd, ao);
    // Replacement: 2x the IBL, never 3x (which is what adding the two terms produces).
    CHECK_NEAR(full.diffuse.x, 2.0f * ibl_diffuse.x, 1.0e-5);
    CHECK_NEAR(full.diffuse.y, 2.0f * ibl_diffuse.y, 1.0e-5);
    CHECK_NEAR(full.diffuse.z, 2.0f * ibl_diffuse.z, 1.0e-5);
    CHECK_NEAR(full.coverage, 1.0f, 1.0e-6);

    const GlintAmbientBlend half = glint_blend_diffuse_ambient(
        true, 1.0f, probe_irradiance, 0.5f, ibl_diffuse, albedo, kd, ao);
    CHECK_NEAR(half.diffuse.x, 1.5f * ibl_diffuse.x, 1.0e-5);

    // The intensity knob scales only the probe term.
    const GlintAmbientBlend doubled = glint_blend_diffuse_ambient(
        true, 2.0f, probe_irradiance, 1.0f, ibl_diffuse, albedo, kd, ao);
    CHECK_NEAR(doubled.diffuse.x, 4.0f * ibl_diffuse.x, 1.0e-4);

    // Dark probes are still valid probes: coverage must not treat darkness as a failure.
    const GlintAmbientBlend dark = glint_blend_diffuse_ambient(
        true, 1.0f, Vec3::zero(), 1.0f, ibl_diffuse, albedo, kd, ao);
    CHECK_NEAR(dark.diffuse.x, 0.0f, 1.0e-6);
    CHECK_NEAR(dark.coverage, 1.0f, 1.0e-6);
}

TEST_CASE(glint_off_path_is_bit_exact_and_nan_safe) {
    using namespace renderer;
    const Vec3 albedo{0.6f, 0.55f, 0.5f};
    const Vec3 kd{0.95f, 0.95f, 0.95f};
    const f32 ao = 0.8f;
    const Vec3 probe_irradiance{3.0f, 2.0f, 1.0f};
    u32 identical = 0;
    for (u32 index = 0; index < 256; ++index) {
        const f32 t = static_cast<f32>(index) / 255.0f;
        const Vec3 ibl_diffuse{0.1f + t, 0.2f + 0.5f * t, 0.05f + 0.25f * t};
        // --glint absent: glint.tracing.w == 0, so the shader never enters the probe branch.
        const GlintAmbientBlend disabled = glint_blend_diffuse_ambient(
            false, 1.0f, probe_irradiance, 1.0f, ibl_diffuse, albedo, kd, ao);
        CHECK(disabled.coverage == 0.0f);
        identical += std::memcmp(&disabled.diffuse, &ibl_diffuse, sizeof(Vec3)) == 0 ? 1u : 0u;

        // Zero coverage (outside the volume / no valid probe) is the same identity.
        const GlintAmbientBlend uncovered = glint_blend_diffuse_ambient(
            true, 1.0f, probe_irradiance, 0.0f, ibl_diffuse, albedo, kd, ao);
        identical += std::memcmp(&uncovered.diffuse, &ibl_diffuse, sizeof(Vec3)) == 0 ? 1u : 0u;
    }
    CHECK(identical == 512u);

    // A corrupt probe sample must fall back to the IBL, not poison the pixel.
    const Vec3 ibl_diffuse{0.3f, 0.35f, 0.4f};
    for (const Vec3 bad : {Vec3{std::nanf(""), 0.0f, 0.0f}, Vec3{INFINITY, 0.0f, 0.0f},
                           Vec3{0.0f, -INFINITY, 0.0f}}) {
        const GlintAmbientBlend blend = glint_blend_diffuse_ambient(true, 1.0f, bad, 1.0f,
                                                                   ibl_diffuse, albedo, kd, ao);
        CHECK(blend.coverage == 0.0f);
        CHECK(std::memcmp(&blend.diffuse, &ibl_diffuse, sizeof(Vec3)) == 0);
    }
}

TEST_CASE(glint_intensity_and_ray_radiance_clamp) {
    using namespace renderer;
    CHECK(glint_clamp_intensity(-1.0f) == kGlintMinIntensity);
    CHECK(glint_clamp_intensity(0.5f) == 0.5f);
    CHECK(glint_clamp_intensity(1.0f) == 1.0f);
    CHECK(glint_clamp_intensity(1000.0f) == kGlintMaxIntensity);
    CHECK(glint_clamp_intensity(std::nanf("")) == kGlintDefaultIntensity);

    GlintVolume volume;
    CHECK(volume.valid());
    volume.intensity = kGlintMaxIntensity + 0.001f;
    CHECK(!volume.valid());
    volume.intensity = kGlintMaxIntensity;
    CHECK(volume.valid());
    volume.intensity = std::nanf("");
    CHECK(!volume.valid());

    // Firefly clamp: the analytic sun disk in the sky cube can be thousands of times the sky.
    const Vec3 clamped = glint_clamp_ray_radiance(Vec3{100.0f, -3.0f, 1.0f}, 32.0f);
    CHECK_NEAR(clamped.x, 32.0f, 1.0e-6);
    CHECK_NEAR(clamped.y, 0.0f, 1.0e-6);
    CHECK_NEAR(clamped.z, 1.0f, 1.0e-6);
    const Vec3 small = glint_clamp_ray_radiance(Vec3{0.5f, 1.5f, 2.5f}, kGlintMaxRayRadiance);
    CHECK_NEAR(small.x, 0.5f, 1.0e-6);
    CHECK_NEAR(small.y, 1.5f, 1.0e-6);
    CHECK_NEAR(small.z, 2.5f, 1.0e-6);
    CHECK(glint_clamp_ray_radiance(0.0f) == kGlintMaxRayRadiance);
}

TEST_CASE(glint_fallback_coverage_matrix) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 Vec3{0.5f, 0.4f, 0.3f});
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels, Vec2{10.0f, 110.0f});
    const Vec3 up{0, 1, 0};
    const Vec3 centre{0, 0, 0};

    const GlintFieldSample all_valid =
        glint_sample_field_cpu(volume, centre, up, irradiance, moments);
    CHECK(all_valid.coverage > 0.99f);
    CHECK_NEAR(all_valid.valid_fraction, 1.0f, 1.0e-6);

    // Outside the volume: hard IBL fallback.
    const GlintFieldSample outside =
        glint_sample_field_cpu(volume, Vec3{5, 0, 0}, up, irradiance, moments);
    CHECK(outside.coverage == 0.0f);
    CHECK(outside.valid_fraction == 0.0f);
    CHECK(outside.weight == 0.0f);

    // No traced probe: hard IBL fallback even though the point is inside the volume.
    std::vector<u8> none_valid(probes, 0u);
    const GlintFieldSample untraced =
        glint_sample_field_cpu(volume, centre, up, irradiance, moments, {}, none_valid);
    CHECK(untraced.coverage == 0.0f);
    CHECK(untraced.weight == 0.0f);
    CHECK(untraced.probes_used == 0u);

    // Half the stencil traced: the valid probes are renormalised and coverage drops to ~0.5.
    std::vector<u8> half_valid(probes, 0u);
    for (u32 probe = 0; probe < probes; probe += 2) {
        half_valid[probe] = 1u;
    }
    const GlintFieldSample half =
        glint_sample_field_cpu(volume, centre, up, irradiance, moments, {}, half_valid);
    CHECK(half.coverage > 0.35f);
    CHECK(half.coverage < 0.65f);
    CHECK(half.probes_used > 0u);
    CHECK_NEAR(half.irradiance.x, 0.5f, 1.0e-4);

    // A stale resident tag is skipped exactly like an untraced probe: the deferred sampler must
    // not show the evicted cell's irradiance for the frame before the tile is retraced.
    std::vector<u8> all_stale(probes, 1u);
    const GlintFieldSample stale = glint_sample_field_cpu(volume, centre, up, irradiance, moments,
                                                          {}, {}, all_stale);
    CHECK(stale.coverage == 0.0f);
    CHECK(stale.weight == 0.0f);
    CHECK(stale.probes_used == 0u);

    // Marking the odd probes stale leaves exactly the `half_valid` set (even probes).
    std::vector<u8> half_stale(probes, 0u);
    for (u32 probe = 1; probe < probes; probe += 2) {
        half_stale[probe] = 1u;
    }
    const GlintFieldSample stale_half = glint_sample_field_cpu(
        volume, centre, up, irradiance, moments, {}, {}, half_stale);
    CHECK_NEAR(stale_half.coverage, half.coverage, 1.0e-6f);
    CHECK(stale_half.probes_used == half.probes_used);

    // Near the side face the edge fade pulls coverage down so the boundary has no ambient step.
    const GlintFieldSample edge =
        glint_sample_field_cpu(volume, Vec3{-0.99f, 0.0f, 0.0f}, up, irradiance, moments);
    CHECK(edge.edge_fade < 0.5f);
    CHECK(edge.coverage < 0.5f);

    // The bottom face is the ground plane and is not faded.
    const GlintFieldSample floor_sample =
        glint_sample_field_cpu(volume, Vec3{0.0f, -0.99f, 0.0f}, up, irradiance, moments);
    CHECK(floor_sample.edge_fade > 0.99f);

    // Fully occluded moments: every interpolation weight is crushed, so there is no usable
    // average and the pixel falls back to the IBL exactly.
    std::vector<Vec2> occluded(moments.size(), Vec2{0.01f, 0.0001f});
    const GlintFieldSample blocked =
        glint_sample_field_cpu(volume, centre, up, irradiance, occluded);
    CHECK(blocked.coverage == 0.0f);
    CHECK(blocked.weight == 0.0f);
    CHECK(blocked.probes_used == 0u);
}

TEST_CASE(glint_field_sampling_clamps_at_volume_bounds) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels);
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{100.0f, 10000.0f});
    for (u32 probe = 0; probe < probes; ++probe) {
        const f32 value = static_cast<f32>(probe) + 1.0f;
        for (u32 texel = 0; texel < kGlintIrradianceTexels * kGlintIrradianceTexels; ++texel) {
            irradiance[static_cast<usize>(probe) * 64u + texel] = Vec3{value, value, value};
        }
    }
    // At the exact min/max corner the sampler must use the border probe, not interpolate from an
    // off-by-one corner with a stale 0.5 fraction.
    const Vec3 up{0.0f, 1.0f, 0.0f};
    const GlintFieldSample low =
        glint_sample_field_cpu(volume, Vec3{-1.0f, -1.0f, -1.0f}, up, irradiance, moments);
    const GlintFieldSample high =
        glint_sample_field_cpu(volume, Vec3{1.0f, 1.0f, 1.0f}, up, irradiance, moments);
    CHECK_NEAR(low.irradiance.x, 1.0f, 1.0e-4f);
    CHECK_NEAR(high.irradiance.x, 8.0f, 1.0e-4f);
}

TEST_CASE(glint_field_sampling_is_deterministic) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels);
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels);
    for (u32 probe = 0; probe < probes; ++probe) {
        for (u32 texel = 0; texel < kGlintIrradianceTexels * kGlintIrradianceTexels; ++texel) {
            const f32 t = static_cast<f32>(texel) / 63.0f;
            irradiance[static_cast<usize>(probe) * 64u + texel] = Vec3{0.2f + t, 0.3f, 0.4f - 0.2f * t};
        }
        for (u32 texel = 0; texel < kGlintDepthTexels * kGlintDepthTexels; ++texel) {
            moments[static_cast<usize>(probe) * 64u + texel] = Vec2{3.0f, 10.0f};
        }
    }
    const Vec3 position{0.11f, -0.27f, 0.43f};
    const Vec3 normal = normalize(Vec3{0.3f, 1.0f, -0.2f});
    const GlintFieldSample first =
        glint_sample_field_cpu(volume, position, normal, irradiance, moments);
    for (u32 repeat = 0; repeat < 4; ++repeat) {
        const GlintFieldSample again =
            glint_sample_field_cpu(volume, position, normal, irradiance, moments);
        CHECK(std::memcmp(&again.irradiance, &first.irradiance, sizeof(Vec3)) == 0);
        CHECK(again.coverage == first.coverage);
        CHECK(again.weight == first.weight);
        CHECK(again.probes_used == first.probes_used);
    }
    CHECK(first.probes_used > 0u);
    CHECK(first.coverage > 0.0f);
}

TEST_CASE(glint_irradiance_is_sampled_along_the_shading_normal) {
    using namespace renderer;
    // Build a probe field whose irradiance map has a hard hemisphere split: +Y is 1.0, -Y is 0.
    // The point sits at the bottom of the volume, so every surrounding probe is ABOVE it and the
    // probe-to-pixel direction points down. Sampling the irradiance octahedron along the probe
    // direction (the pre-fix bug) returns the dark lower hemisphere; sampling along the shading
    // normal returns the bright upper hemisphere. This is the difference between "the field
    // returns incident irradiance" and "the field returns the surface's own outgoing radiance".
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels);
    for (u32 probe = 0; probe < probes; ++probe) {
        for (u32 y = 0; y < kGlintIrradianceTexels; ++y) {
            for (u32 x = 0; x < kGlintIrradianceTexels; ++x) {
                const Vec3 dir =
                    glint_octahedral_texel_direction(x, y, kGlintIrradianceTexels);
                const f32 value = dir.y > 0.0f ? 1.0f : 0.0f;
                irradiance[static_cast<usize>(probe) * 64u +
                           static_cast<usize>(y) * kGlintIrradianceTexels + x] =
                    Vec3{value, value, value};
            }
        }
    }
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{1000.0f, 1000.0f * 1000.0f});

    const GlintFieldSample up = glint_sample_field_cpu(volume, Vec3{0.0f, -0.95f, 0.0f},
                                                       Vec3{0.0f, 1.0f, 0.0f}, irradiance, moments);
    CHECK(up.probes_used > 0u);
    CHECK(up.irradiance.x > 0.9f);

    const GlintFieldSample down = glint_sample_field_cpu(volume, Vec3{0.0f, 0.95f, 0.0f},
                                                         Vec3{0.0f, -1.0f, 0.0f}, irradiance,
                                                         moments);
    CHECK(down.probes_used > 0u);
    CHECK(down.irradiance.x < 0.1f);
}

TEST_CASE(glint_update_stores_normal_indexed_irradiance) {
    using namespace renderer;
    // End-to-end sign check for the atlas convention: a ray fired toward +Y sees the bright upper
    // hemisphere, so the +Y texel must hold E(+Y). glint_update_probe_cpu splats along the ray
    // direction (which points at the radiance source), so an up-facing surface samples the sky and
    // a down-facing surface samples the ground. Flipping either half of the contract (the update
    // splat or the shading-normal fetch) makes this test fail, unlike the uniform-sky test.
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 64;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    const Vec3 sky{3.0f, 3.0f, 3.0f};
    const Vec3 ground{0.25f, 0.25f, 0.25f};
    std::vector<GlintRaySample> rays(volume.rays);
    for (u32 ray = 0; ray < volume.rays; ++ray) {
        rays[ray].direction = glint_ray_direction(0u, ray, 0u, volume.seed);
        rays[ray].radiance = rays[ray].direction.y > 0.0f ? sky : ground;
        rays[ray].distance = 100.0f;
        rays[ray].hit = false;
    }
    const GlintProbeUpdate update = glint_update_probe_cpu(volume, rays, {}, {}, Vec3{}, 0u);

    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels);
    for (u32 probe = 0; probe < probes; ++probe) {
        std::copy(update.irradiance.begin(), update.irradiance.end(),
                  irradiance.begin() + static_cast<usize>(probe) * 64u);
    }
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{1000.0f, 1000.0f * 1000.0f});
    const Vec3 centre{0.0f, 0.0f, 0.0f};
    const GlintFieldSample up =
        glint_sample_field_cpu(volume, centre, Vec3{0.0f, 1.0f, 0.0f}, irradiance, moments);
    const GlintFieldSample down =
        glint_sample_field_cpu(volume, centre, Vec3{0.0f, -1.0f, 0.0f}, irradiance, moments);
    CHECK(up.probes_used > 0u);
    CHECK(down.probes_used > 0u);
    CHECK_NEAR(up.irradiance.x, sky.x, 0.1f);
    CHECK_NEAR(down.irradiance.x, ground.x, 0.1f);
}


TEST_CASE(glint_field_sample_rejects_a_non_finite_position) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    REQUIRE(volume.valid());
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 Vec3{0.5f, 0.4f, 0.3f});
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels, Vec2{10.0f, 110.0f});
    const Vec3 up{0, 1, 0};

    // The bounds test is two ordered comparisons, and a NaN fails both, so a NaN position slipped
    // past the "outside the volume" guard: the coordinate then reached an f32->i32 conversion
    // (undefined) and the sample came back full of NaN instead of the documented fallback.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    for (const Vec3 position :
         {Vec3{nan, 0.0f, 0.0f}, Vec3{0.0f, nan, 0.0f}, Vec3{0.0f, 0.0f, nan},
          Vec3{nan, nan, nan}}) {
        const GlintFieldSample sample =
            glint_sample_field_cpu(volume, position, up, irradiance, moments);
        CHECK(sample.weight == 0.0f);
        CHECK(sample.coverage == 0.0f);
        CHECK(sample.probes_used == 0u);
        CHECK(std::isfinite(sample.irradiance.x));
        CHECK(std::isfinite(sample.irradiance.y));
        CHECK(std::isfinite(sample.irradiance.z));
    }
}
