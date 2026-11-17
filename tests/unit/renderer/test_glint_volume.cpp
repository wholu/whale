// test_glint_volume.cpp - part of tests/unit/renderer/test_glint.cpp, split out by the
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

TEST_CASE(glint_volume_layout_is_bijective) {
    using namespace renderer;
    GlintVolume volume;
    CHECK(volume.valid());
    CHECK(volume.dims[0] == 32 && volume.dims[1] == 16 && volume.dims[2] == 32);
    CHECK(volume.probe_count() == 32u * 16u * 32u);
    CHECK(volume.rays == 64u);
    CHECK(volume.update_budget == 256u);
    const Vec3 spacing = volume.spacing();
    CHECK_NEAR(spacing.x, volume.extent.x / static_cast<f32>(volume.dims[0]), 1.0e-6);
    CHECK_NEAR(spacing.y, volume.extent.y / static_cast<f32>(volume.dims[1]), 1.0e-6);
    CHECK_NEAR(spacing.z, volume.extent.z / static_cast<f32>(volume.dims[2]), 1.0e-6);

    std::vector<u32> seen(volume.probe_count(), 0u);
    for (u32 z = 0; z < volume.dims[2]; ++z) {
        for (u32 y = 0; y < volume.dims[1]; ++y) {
            for (u32 x = 0; x < volume.dims[0]; ++x) {
                const u32 index = volume.index(x, y, z);
                REQUIRE(index < seen.size());
                ++seen[index];
                const Vec3 position = volume.position(index);
                CHECK_NEAR(position.x, volume.origin.x + (static_cast<f32>(x) + 0.5f) * spacing.x,
                           1.0e-5);
                CHECK_NEAR(position.y, volume.origin.y + (static_cast<f32>(y) + 0.5f) * spacing.y,
                           1.0e-5);
                CHECK_NEAR(position.z, volume.origin.z + (static_cast<f32>(z) + 0.5f) * spacing.z,
                           1.0e-5);
            }
        }
    }
    for (const u32 count : seen) {
        CHECK(count == 1u);
    }
    // Both atlas dimensions stay inside the guaranteed 4096 limit.
    CHECK(volume.irradiance_width() <= 4096u);
    CHECK(volume.irradiance_height() <= 4096u);
    CHECK(volume.depth_width() <= 4096u);
    CHECK(volume.depth_height() <= 4096u);

    // 16k probes at 8x8 octahedral + border, two RGBA16F atlases: ~26.2 MB.
    const u64 bytes = static_cast<u64>(volume.probe_count()) *
                      (kGlintIrradianceStride * kGlintIrradianceStride +
                       kGlintDepthStride * kGlintDepthStride) *
                      8u;
    CHECK(bytes < 32ull * 1024ull * 1024ull);
}

TEST_CASE(glint_octahedral_roundtrip) {
    using namespace renderer;
    constexpr u32 kSamples = 4096;
    f32 worst_dot = 1.0f;
    for (u32 index = 0; index < kSamples; ++index) {
        const f32 z = 1.0f - 2.0f * (static_cast<f32>(index) + 0.5f) / kSamples;
        const f32 radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const f32 phi = 2.0f * kLocalPi * std::fmod(static_cast<f32>(index) * 0.61803398875f, 1.0f);
        const Vec3 direction{radius * std::cos(phi), radius * std::sin(phi), z};
        // The octahedral map has a discontinuity exactly at the negative pole; skip the caps.
        if (std::fabs(z) > 0.99f) {
            continue;
        }
        const Vec2 encoded = glint_octahedral_encode(direction);
        CHECK(encoded.x >= -1.0f && encoded.x <= 1.0f);
        CHECK(encoded.y >= -1.0f && encoded.y <= 1.0f);
        const Vec3 decoded = glint_octahedral_decode(encoded);
        worst_dot = std::min(worst_dot, dot(direction, decoded));
        const GlintTexelCoord texel = glint_octahedral_texel(direction, 8);
        CHECK(texel.x < 8 && texel.y < 8);
        const Vec3 texel_direction = glint_octahedral_texel_direction(texel.x, texel.y, 8);
        CHECK(dot(texel_direction, texel_direction) > 0.99f);
    }
    // Round-trip error is float precision only (< 0.5 degrees).
    CHECK(worst_dot > 0.9999f);

    const f32 solid_angle = glint_octahedral_texel_solid_angle(8);
    CHECK_NEAR(solid_angle * 64.0f, 4.0f * kLocalPi, 1.0e-4);
}

TEST_CASE(glint_chebyshev_monotonic_and_weight_rules) {
    using namespace renderer;
    const f32 mean = 2.0f;
    const f32 mean_squared = 5.0f;
    CHECK(glint_chebyshev_visibility(mean, mean_squared, 1.0f) == 1.0f);
    CHECK(glint_chebyshev_visibility(mean, mean_squared, 2.0f) == 1.0f);
    f32 previous = 1.0f;
    for (f32 distance = 2.0f; distance < 30.0f; distance += 0.25f) {
        const f32 value = glint_chebyshev_visibility(mean, mean_squared, distance);
        CHECK(value <= previous + 1.0e-6f);
        CHECK(value >= 0.05f);
        previous = value;
    }
    CHECK(glint_chebyshev_visibility(0.0f, 0.0f, 100.0f) == 1.0f);

    const Vec3 normal{0.0f, 1.0f, 0.0f};
    CHECK(glint_probe_normal_weight(Vec3{0.0f, 2.0f, 0.0f}, normal) > 1.19f);
    CHECK(glint_probe_normal_weight(Vec3{0.0f, -2.0f, 0.0f}, normal) < 0.21f);
    CHECK_NEAR(glint_weight_crush(0.1f), 0.1f * 0.1f * 0.1f / 0.04f, 1.0e-6);
    CHECK_NEAR(glint_weight_crush(0.5f), 0.5f, 1.0e-6);
}

TEST_CASE(glint_relocation_invariants) {
    using namespace renderer;
    GlintVolume volume;
    volume.dims = {4, 4, 4};
    volume.extent = {4.0f, 4.0f, 4.0f};
    const f32 min_spacing = 1.0f;
    Vec3 offset{};
    for (u32 frame = 0; frame < 200; ++frame) {
        const Vec3 previous = offset;
        offset = glint_relocate_offset(volume, offset, Vec3{0.0f, 1.0f, 0.0f}, 0.1f, 1.0f);
        CHECK(length(offset) <= 0.5f * min_spacing + 1.0e-5f);
        CHECK(length(offset - previous) <= 0.5f * min_spacing + 1.0e-5f);
        const Vec3 repeat = glint_relocate_offset(volume, previous, Vec3{0.0f, 1.0f, 0.0f}, 0.1f,
                                                  1.0f);
        CHECK_NEAR(repeat.x, offset.x, 1.0e-6);
        CHECK_NEAR(repeat.y, offset.y, 1.0e-6);
        CHECK_NEAR(repeat.z, offset.z, 1.0e-6);
    }
    CHECK(length(offset) > 0.05f);

    // Without a backface-dominated hit the offset decays toward zero and never grows.
    for (u32 frame = 0; frame < 200; ++frame) {
        const Vec3 next = glint_relocate_offset(volume, offset, Vec3{0.0f, 1.0f, 0.0f}, 10.0f, 0.0f);
        CHECK(length(next) <= length(offset) + 1.0e-6f);
        offset = next;
    }
    CHECK(length(offset) < 0.01f);

    // A corrupted history is bounded on the next step.
    const Vec3 escaped = glint_relocate_offset(volume, Vec3{100.0f, 0.0f, 0.0f},
                                               Vec3{0.0f, 1.0f, 0.0f}, 0.1f, 1.0f);
    CHECK(length(escaped) <= 0.5f * min_spacing + 1.0e-5f);
}

TEST_CASE(glint_hysteresis_converges_and_reacts) {
    using namespace renderer;
    // A constant input converges monotonically from zero.
    f32 value = 0.0f;
    for (u32 frame = 0; frame < 64; ++frame) {
        const f32 alpha = glint_hysteresis_alpha(0.9f, value, 1.0f);
        CHECK(alpha > 0.0f && alpha <= 1.0f);
        const f32 next = value + (1.0f - value) * alpha;
        CHECK(next >= value - 1.0e-6f);
        CHECK(next <= 1.0f + 1.0e-6f);
        value = next;
    }
    CHECK(value > 0.99f);

    // A larger change gets a larger blend factor.
    const f32 small = glint_hysteresis_alpha(0.9f, 1.0f, 1.01f);
    const f32 large = glint_hysteresis_alpha(0.9f, 1.0f, 4.0f);
    CHECK(large > small);
    CHECK(glint_hysteresis_alpha(0.95f, 1.0f, 1.0f) >= 0.02f);
    CHECK(glint_hysteresis_alpha(0.0f, 1.0f, 1.0f) == 1.0f);
}

TEST_CASE(glint_ray_sequence_is_deterministic) {
    using namespace renderer;
    for (u32 probe = 0; probe < 8; ++probe) {
        for (u32 ray = 0; ray < 64; ++ray) {
            const Vec3 a = glint_ray_direction(probe, ray, 0u, 0x9E3779B9u);
            const Vec3 b = glint_ray_direction(probe, ray, 0u, 0x9E3779B9u);
            CHECK(a.x == b.x && a.y == b.y && a.z == b.z);
            CHECK_NEAR(length(a), 1.0f, 1.0e-5);
            CHECK(glint_ray_seed(probe, ray, 0u, 0x9E3779B9u) ==
                  glint_ray_seed(probe, ray, 0u, 0x9E3779B9u));
        }
    }
    // Different frames rotate the sequence, seeds change it.
    CHECK(glint_ray_direction(0, 0, 0, 1) .z != glint_ray_direction(0, 0, 1, 1).z ||
          glint_ray_direction(0, 0, 0, 1).x != glint_ray_direction(0, 0, 1, 1).x);
}

TEST_CASE(glint_sample_field_fallback_path) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    std::vector<Vec3> irradiance(8u * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 Vec3{0.5f, 0.4f, 0.3f});
    std::vector<Vec2> moments(8u * kGlintDepthTexels * kGlintDepthTexels, Vec2{10.0f, 110.0f});
    const GlintFieldSample inside = glint_sample_field_cpu(volume, Vec3{0, 0, 0}, Vec3{0, 1, 0},
                                                            irradiance, moments);
    CHECK(inside.weight > 0.0f);
    CHECK(inside.probes_used > 0);
    CHECK(inside.irradiance.x > 0.0f);

    // Outside the volume: no probe data, caller must use the IBL fallback.
    const GlintFieldSample outside = glint_sample_field_cpu(volume, Vec3{50, 0, 0}, Vec3{0, 1, 0},
                                                             irradiance, moments);
    CHECK(outside.weight == 0.0f);
    CHECK(outside.irradiance.x == 0.0f);

    // A probe entirely behind the surface (mean depth far in front) is crushed by Chebyshev.
    std::vector<Vec2> occluded(moments.size(), Vec2{0.01f, 0.0001f});
    const GlintFieldSample blocked = glint_sample_field_cpu(volume, Vec3{0, 0, 0}, Vec3{0, 1, 0},
                                                             irradiance, occluded);
    CHECK(blocked.weight <= inside.weight);
}

TEST_CASE(glint_radiometric_units_match_ibl) {
    using namespace renderer;
    // A uniform environment of radiance A. The R1 IBL irradiance cube stores E/pi = A for every
    // normal, and a probe in free space traces only misses, so it must store exactly the same
    // value. Replacing the IBL diffuse with the probe diffuse is then a no-op.
    const Vec3 environment{1.7f, 1.9f, 2.4f};
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 environment);
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{1000.0f, 1000.0f * 1000.0f});
    std::vector<u8> validity(probes, 1u);

    const Vec3 albedo{0.82f, 0.74f, 0.61f};
    const Vec3 kd{0.96f, 0.96f, 0.96f};
    const f32 ao = 0.9f;
    const Vec3 ibl_diffuse = albedo * kd * environment * ao; // evaluate_ibl_diffuse
    for (const Vec3 normal : {Vec3{0, 1, 0}, Vec3{1, 0, 0}, normalize(Vec3{1, 1, 1})}) {
        const GlintFieldSample sample =
            glint_sample_field_cpu(volume, Vec3{0, 0, 0}, normal, irradiance, moments, {}, validity);
        CHECK(sample.probes_used == 8u);
        CHECK_NEAR(sample.irradiance.x, environment.x, 1.0e-4);
        CHECK_NEAR(sample.irradiance.y, environment.y, 1.0e-4);
        CHECK_NEAR(sample.irradiance.z, environment.z, 1.0e-4);
        CHECK(sample.coverage > 0.99f);

        const GlintAmbientBlend blend = glint_blend_diffuse_ambient(
            true, kGlintDefaultIntensity, sample.irradiance, sample.coverage, ibl_diffuse, albedo,
            kd, ao);
        // Probe-only and IBL-only are the same radiometric quantity: <= 0.01% apart.
        CHECK_NEAR(blend.diffuse.x, ibl_diffuse.x, ibl_diffuse.x * 1.0e-4f);
        CHECK_NEAR(blend.diffuse.y, ibl_diffuse.y, ibl_diffuse.y * 1.0e-4f);
        CHECK_NEAR(blend.diffuse.z, ibl_diffuse.z, ibl_diffuse.z * 1.0e-4f);
    }
}

