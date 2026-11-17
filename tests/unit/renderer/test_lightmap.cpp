// CPU contract tests for the lightmap lane: atlas packing, stationary channel assignment, HQ/LQ
// encode/decode, the scene-data layout, the UV prepass material fields and the offline baker.
// No device is required.

#include "whale/renderer/Lightmap.h"
#include "whale/renderer/LightmapBake.h"
#include "whale/renderer/Material.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

constexpr f32 kTolerance = 1.0e-5f;

[[nodiscard]] bool rectangles_overlap(const LightmapAllocation& a, const LightmapAllocation& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
           b.y < a.y + a.height;
}

class EmptyTracer final : public LightmapRayTracer {
public:
    [[nodiscard]] std::optional<LightmapBakeHit>
    trace(const Vec3&, const Vec3&, f32) const override {
        return std::nullopt;
    }
};

class BlockingTracer final : public LightmapRayTracer {
public:
    [[nodiscard]] std::optional<LightmapBakeHit>
    trace(const Vec3& origin, const Vec3& direction, f32) const override {
        LightmapBakeHit hit;
        hit.position = origin + direction;
        hit.normal = Vec3{0.0f, 1.0f, 0.0f};
        return hit;
    }
};

// Full-quad UV coverage: two triangles from (0,0) to (1,1) in lightmap space, all vertices on
// the y = 0 plane facing +Y.
[[nodiscard]] std::vector<LightmapBakeTriangle> make_quad() {
    std::vector<LightmapBakeTriangle> triangles(2);
    const Vec3 p0{0.0f, 0.0f, 0.0f};
    const Vec3 p1{1.0f, 0.0f, 0.0f};
    const Vec3 p2{1.0f, 0.0f, 1.0f};
    const Vec3 p3{0.0f, 0.0f, 1.0f};
    const Vec3 n{0.0f, 1.0f, 0.0f};

    triangles[0].position[0] = p0;
    triangles[0].position[1] = p1;
    triangles[0].position[2] = p2;
    triangles[1].position[0] = p0;
    triangles[1].position[1] = p2;
    triangles[1].position[2] = p3;
    for (LightmapBakeTriangle& triangle : triangles) {
        triangle.normal[0] = n;
        triangle.normal[1] = n;
        triangle.normal[2] = n;
    }
    triangles[0].uv[0] = {0.0f, 0.0f};
    triangles[0].uv[1] = {1.0f, 0.0f};
    triangles[0].uv[2] = {1.0f, 1.0f};
    triangles[1].uv[0] = {0.0f, 0.0f};
    triangles[1].uv[1] = {1.0f, 1.0f};
    triangles[1].uv[2] = {0.0f, 1.0f};
    return triangles;
}

[[nodiscard]] LightmapBakeLight sun(LightmapMobility mobility) {
    LightmapBakeLight light;
    light.mobility = mobility;
    light.type = LightmapLightType::Directional;
    light.direction = Vec3{0.0f, -1.0f, 0.0f};
    light.color = Vec3{1.0f, 1.0f, 1.0f};
    light.intensity = 1.0f;
    return light;
}

} // namespace

TEST_CASE(lightmap_atlas_packing_is_padded_and_deterministic) {
    const LightmapChartSize charts[] = {{16, 16}, {16, 16}, {32, 8}};
    const LightmapAtlasLayout layout = pack_lightmap_charts(64, 64, 2, charts);

    REQUIRE(layout.valid);
    CHECK(layout.width == 64);
    CHECK(layout.height == 64);
    CHECK(layout.padding == 2);
    CHECK(layout.used_texels == 16u * 16u * 2u + 32u * 8u);
    REQUIRE(layout.allocations.size() == 3);

    CHECK(layout.allocations[0].valid);
    CHECK(layout.allocations[0].x == 2);
    CHECK(layout.allocations[0].y == 2);
    CHECK(layout.allocations[0].width == 16);
    CHECK(layout.allocations[0].height == 16);

    // Second chart stays on the shelf, separated by the requested padding.
    CHECK(layout.allocations[1].valid);
    CHECK(layout.allocations[1].x == 20);
    CHECK(layout.allocations[1].y == 2);

    // The 32-wide chart no longer fits beside the first two, so it starts a new shelf.
    CHECK(layout.allocations[2].valid);
    CHECK(layout.allocations[2].x == 2);
    CHECK(layout.allocations[2].y == 20);

    for (usize a = 0; a < layout.allocations.size(); ++a) {
        for (usize b = a + 1; b < layout.allocations.size(); ++b) {
            CHECK(!rectangles_overlap(layout.allocations[a], layout.allocations[b]));
        }
    }

    const Vec4 transform = layout.allocations[0].uv_transform(64, 64);
    CHECK_NEAR(transform.x, 2.0f / 64.0f, kTolerance);
    CHECK_NEAR(transform.y, 2.0f / 64.0f, kTolerance);
    CHECK_NEAR(transform.z, 16.0f / 64.0f, kTolerance);
    CHECK_NEAR(transform.w, 16.0f / 64.0f, kTolerance);

    // Re-running the same request yields the same placement.
    const LightmapAtlasLayout again = pack_lightmap_charts(64, 64, 2, charts);
    REQUIRE(again.allocations.size() == layout.allocations.size());
    for (usize index = 0; index < 3; ++index) {
        CHECK(again.allocations[index].x == layout.allocations[index].x);
        CHECK(again.allocations[index].y == layout.allocations[index].y);
    }
}

TEST_CASE(lightmap_atlas_packing_rejects_degenerate_charts) {
    const LightmapChartSize charts[] = {{32, 8}, {0, 4}, {8, 8}};
    const LightmapAtlasLayout layout = pack_lightmap_charts(16, 16, 1, charts);

    CHECK(!layout.valid);
    REQUIRE(layout.allocations.size() == 3);
    CHECK(!layout.allocations[0].valid); // wider than the atlas
    CHECK(!layout.allocations[1].valid); // zero width
    CHECK(layout.allocations[2].valid);  // still placed
    CHECK(layout.allocations[2].x == 1);
    CHECK(layout.allocations[2].y == 1);
    CHECK(layout.used_texels == 64u);

    const LightmapAtlasLayout empty = pack_lightmap_charts(0, 16, 1, charts);
    CHECK(!empty.valid);
    for (const LightmapAllocation& allocation : empty.allocations) {
        CHECK(!allocation.valid);
    }
}

TEST_CASE(lightmap_atlas_overflow_keeps_placed_charts) {
    const LightmapChartSize charts[] = {{8, 8}, {8, 8}, {8, 8}, {8, 8}, {8, 8}};
    const LightmapAtlasLayout layout = pack_lightmap_charts(16, 16, 0, charts);

    CHECK(!layout.valid);
    REQUIRE(layout.allocations.size() == 5);
    CHECK(layout.allocations[0].valid);
    CHECK(layout.allocations[0].x == 0);
    CHECK(layout.allocations[0].y == 0);
    CHECK(layout.allocations[1].valid);
    CHECK(layout.allocations[1].x == 8);
    CHECK(layout.allocations[1].y == 0);
    CHECK(layout.allocations[2].valid);
    CHECK(layout.allocations[2].x == 0);
    CHECK(layout.allocations[2].y == 8);
    CHECK(layout.allocations[3].valid);
    CHECK(layout.allocations[3].x == 8);
    CHECK(layout.allocations[3].y == 8);
    // The fifth chart cannot start another shelf; the four placed charts are untouched.
    CHECK(!layout.allocations[4].valid);
    CHECK(layout.allocations[4].width == 0);
    CHECK(layout.used_texels == 4u * 64u);
}

TEST_CASE(lightmap_stationary_channels_never_alias_overlapping_lights) {
    const StationaryLightBounds lights[] = {
        {1, Vec3{0.0f, 0.0f, 0.0f}, 5.0f, true},
        {2, Vec3{4.0f, 0.0f, 0.0f}, 5.0f, true},
        {3, Vec3{40.0f, 0.0f, 0.0f}, 5.0f, true},
        {4, Vec3{0.0f, 0.0f, 0.0f}, 5.0f, false},
    };
    const StationaryChannelAssignment assignment =
        assign_stationary_light_channels(lights);

    REQUIRE(assignment.channels.size() == 4);
    CHECK(assignment.channels[0] == 0);
    CHECK(assignment.channels[1] == 1);
    // No overlap with either sphere, so the cheapest channel is reused.
    CHECK(assignment.channels[2] == 0);
    CHECK(assignment.channels[3] == StationaryChannelAssignment::kUnassigned);
    CHECK(assignment.assigned_count == 3);
    CHECK(assignment.unassigned_count == 0);
    CHECK(assignment.overlap_pairs == 1);

    CHECK(stationary_lights_overlap(lights[0], lights[1]));
    CHECK(!stationary_lights_overlap(lights[0], lights[2]));
}

TEST_CASE(lightmap_stationary_channels_report_unbounded_overflow) {
    const StationaryLightBounds lights[] = {
        {1, Vec3{}, 0.0f, true},
        {2, Vec3{}, 0.0f, true},
        {3, Vec3{}, 0.0f, true},
        {4, Vec3{}, 0.0f, true},
        {5, Vec3{}, -1.0f, true},
    };
    const StationaryChannelAssignment assignment =
        assign_stationary_light_channels(lights);

    CHECK(assignment.channels[0] == 0);
    CHECK(assignment.channels[1] == 1);
    CHECK(assignment.channels[2] == 2);
    CHECK(assignment.channels[3] == 3);
    CHECK(assignment.channels[4] == StationaryChannelAssignment::kUnassigned);
    CHECK(assignment.assigned_count == 4);
    CHECK(assignment.unassigned_count == 1);
    CHECK(assignment.overlap_pairs == 10);
}

TEST_CASE(lightmap_stationary_masks_are_one_hot) {
    const Vec4 channel0 = stationary_shadow_mask(0);
    const Vec4 channel2 = stationary_shadow_mask(2);
    const Vec4 channel3 = stationary_shadow_mask(3);

    CHECK_NEAR(channel0.x, 1.0f, kTolerance);
    CHECK_NEAR(channel0.y, 0.0f, kTolerance);
    CHECK_NEAR(channel2.z, 1.0f, kTolerance);
    CHECK_NEAR(channel2.w, 0.0f, kTolerance);
    CHECK_NEAR(channel3.w, 1.0f, kTolerance);

    CHECK_NEAR(stationary_static_shadowing(channel2, 2), 1.0f, kTolerance);
    CHECK_NEAR(stationary_static_shadowing(channel2, 0), 0.0f, kTolerance);
    // The reference's invalid-channel path returns no static shadowing.
    CHECK_NEAR(stationary_static_shadowing(channel2, 7), 1.0f, kTolerance);
    CHECK_NEAR(stationary_static_shadowing(stationary_shadow_mask(7), 1), 0.0f, kTolerance);
}

TEST_CASE(lightmap_scene_data_matches_the_shader_layout) {
    CHECK(kLightmapSceneDataFloat4Stride == 15);
    CHECK(kLightmapSceneDataBytes == 240);
    CHECK(sizeof(LightmapSceneData) == kLightmapSceneDataBytes);
    CHECK(offsetof(LightmapSceneData, static_shadow_map_masks) == 0);
    CHECK(offsetof(LightmapSceneData, inv_uniform_penumbra_sizes) == 16);
    CHECK(offsetof(LightmapSceneData, lightmap_coordinate_scale_bias) == 32);
    CHECK(offsetof(LightmapSceneData, shadow_map_coordinate_scale_bias) == 48);
    CHECK(offsetof(LightmapSceneData, lightmap_scale) == 64);
    CHECK(offsetof(LightmapSceneData, lightmap_add) == 96);
    CHECK(offsetof(LightmapSceneData, vt_packed_page_table) == 128);
    CHECK(offsetof(LightmapSceneData, vt_packed_uniform) == 160);
}

TEST_CASE(lightmap_hq_round_trip_preserves_irradiance) {
    const Vec3 irradiances[] = {
        {0.4f, 0.6f, 1.2f}, {2.0f, 1.0f, 0.5f}, {0.05f, 0.02f, 0.08f}, {10.0f, 8.0f, 6.0f}};
    const Vec3 directions[] = {
        {0.3f, 0.8f, -0.5f}, {-0.4f, 0.5f, 0.7f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.2f}};

    std::vector<LightmapHqTexel> texels;
    for (usize index = 0; index < 4; ++index) {
        texels.push_back(make_lightmap_hq_texel(irradiances[index], directions[index]));
    }
    const std::array<LightmapRange, 2> ranges = fit_lightmap_hq_ranges(texels);
    CHECK(ranges[0].scale.x > 0.0f);
    CHECK(ranges[0].scale.w > 0.0f);

    LightmapSceneData data;
    data.lightmap_scale[0] = ranges[0].scale;
    data.lightmap_add[0] = ranges[0].add;
    data.lightmap_scale[1] = ranges[1].scale;
    data.lightmap_add[1] = ranges[1].add;

    for (usize index = 0; index < texels.size(); ++index) {
        const LightmapEncodedTexel encoded = encode_lightmap_hq(texels[index], ranges);
        const Vec3 decoded =
            decode_lightmap_hq(encoded, data, normalize(directions[index]));
        for (u32 component = 0; component < 3; ++component) {
            const f32 expected = (&irradiances[index].x)[component];
            const f32 actual = (&decoded.x)[component];
            CHECK_NEAR(actual, expected, 0.02f * std::max(expected, 1.0f));
        }
    }
}

TEST_CASE(lightmap_lq_round_trip_preserves_irradiance) {
    const Vec3 irradiances[] = {
        {0.4f, 0.6f, 1.2f}, {2.0f, 1.0f, 0.5f}, {0.05f, 0.02f, 0.08f}, {10.0f, 8.0f, 6.0f}};
    const Vec3 directions[] = {
        {0.3f, 0.8f, -0.5f}, {-0.4f, 0.5f, 0.7f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.2f}};

    std::vector<LightmapLqTexel> texels;
    for (usize index = 0; index < 4; ++index) {
        texels.push_back(make_lightmap_lq_texel(irradiances[index], directions[index]));
    }
    const std::array<LightmapRange, 2> ranges = fit_lightmap_lq_ranges(texels);

    LightmapSceneData data;
    data.lightmap_scale[0] = ranges[0].scale;
    data.lightmap_add[0] = ranges[0].add;
    data.lightmap_scale[1] = ranges[1].scale;
    data.lightmap_add[1] = ranges[1].add;

    for (usize index = 0; index < texels.size(); ++index) {
        const LightmapEncodedTexel encoded = encode_lightmap_lq(texels[index], ranges);
        const Vec3 decoded =
            decode_lightmap_lq(encoded, data, normalize(directions[index]));
        for (u32 component = 0; component < 3; ++component) {
            const f32 expected = (&irradiances[index].x)[component];
            const f32 actual = (&decoded.x)[component];
            CHECK_NEAR(actual, expected, 0.05f * std::max(expected, 1.0f));
        }
    }
}

TEST_CASE(lightmap_directionality_matches_the_packed_sh) {
    const Vec3 incoming = normalize(Vec3{0.2f, 0.9f, -0.3f});
    const Vec4 sh = lightmap_sh_from_direction(incoming);
    CHECK_NEAR(sh.x, incoming.y * kLightmapDirectionalGain, kTolerance);
    CHECK_NEAR(sh.y, incoming.z * kLightmapDirectionalGain, kTolerance);
    CHECK_NEAR(sh.z, incoming.x * kLightmapDirectionalGain, kTolerance);
    CHECK_NEAR(sh.w, kLightmapDefaultDirectionality, kTolerance);

    // Facing the dominant direction: 0.4 + 0.6. Facing away: -0.4 + 0.6.
    CHECK_NEAR(lightmap_directionality(sh, incoming), 1.0f, 1.0e-4f);
    CHECK_NEAR(lightmap_directionality(sh, -incoming), 0.2f, 1.0e-4f);

    const Vec3 perpendicular = normalize(cross(incoming, Vec3{0.0f, 1.0f, 0.0f}));
    CHECK_NEAR(lightmap_directionality(sh, perpendicular), kLightmapDefaultDirectionality,
               1.0e-4f);
}

TEST_CASE(lightmap_bake_direct_respects_mobility) {
    const std::vector<LightmapBakeTriangle> triangles = make_quad();
    const EmptyTracer tracer;

    LightmapBakeSettings settings;
    settings.width = 2;
    settings.height = 2;
    settings.samples = 1;
    settings.bake_direct = true;
    settings.bake_indirect = false;
    settings.dilation = 0;

    const LightmapBakeLight static_light = sun(LightmapMobility::Static);
    const LightmapBakeOutput baked =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(&static_light, 1), tracer,
                      settings);
    for (const Vec3& texel : baked.irradiance) {
        CHECK_NEAR(texel.x, 1.0f, 1.0e-4f);
        CHECK_NEAR(texel.y, 1.0f, 1.0e-4f);
        CHECK_NEAR(texel.z, 1.0f, 1.0e-4f);
    }

    const LightmapBakeLight stationary = sun(LightmapMobility::Stationary);
    const LightmapBakeOutput indirect_only =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(&stationary, 1), tracer,
                      settings);
    for (const Vec3& texel : indirect_only.irradiance) {
        CHECK_NEAR(texel.x, 0.0f, 1.0e-4f);
    }

    const LightmapBakeLight movable = sun(LightmapMobility::Movable);
    const LightmapBakeOutput skipped =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(&movable, 1), tracer,
                      settings);
    for (const Vec3& texel : skipped.irradiance) {
        CHECK_NEAR(texel.x, 0.0f, 1.0e-4f);
    }

    // The indirect gather includes stationary direct lighting.
    CHECK_NEAR(evaluate_lightmap_direct(std::span<const LightmapBakeLight>(&stationary, 1),
                                        Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, tracer,
                                        0.0f, true)
                   .x,
               1.0f, 1.0e-4f);
    CHECK_NEAR(evaluate_lightmap_direct(std::span<const LightmapBakeLight>(&stationary, 1),
                                        Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, tracer,
                                        0.0f, false)
                   .x,
               0.0f, 1.0e-4f);
}

TEST_CASE(lightmap_bake_direct_is_occluded) {
    const std::vector<LightmapBakeTriangle> triangles = make_quad();
    const BlockingTracer blocker;

    LightmapBakeSettings settings;
    settings.width = 2;
    settings.height = 2;
    settings.samples = 1;
    settings.bake_direct = true;
    settings.bake_indirect = false;
    settings.dilation = 0;

    const LightmapBakeLight light = sun(LightmapMobility::Static);
    const LightmapBakeOutput baked =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(&light, 1), blocker,
                      settings);
    for (const Vec3& texel : baked.irradiance) {
        CHECK_NEAR(texel.x, 0.0f, 1.0e-4f);
    }
}

TEST_CASE(lightmap_bake_sky_only_indirect_returns_the_sky_irradiance) {
    const std::vector<LightmapBakeTriangle> triangles = make_quad();
    const EmptyTracer tracer;

    LightmapBakeSettings settings;
    settings.width = 2;
    settings.height = 2;
    settings.samples = 16;
    settings.bake_direct = false;
    settings.bake_indirect = true;
    settings.sky_irradiance = Vec3{1.0f, 2.0f, 3.0f};
    settings.dilation = 0;

    const LightmapBakeOutput baked =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(), tracer, settings);
    for (const Vec3& texel : baked.irradiance) {
        CHECK_NEAR(texel.x, 1.0f, 1.0e-4f);
        CHECK_NEAR(texel.y, 2.0f, 1.0e-4f);
        CHECK_NEAR(texel.z, 3.0f, 1.0e-4f);
    }
    CHECK(baked.sample_count == 16);
}

TEST_CASE(lightmap_bake_covers_and_dilates_the_chart) {
    // Two triangles covering the left half (u in [0, 0.5]) of an 8x2 lightmap.
    std::vector<LightmapBakeTriangle> triangles(2);
    const Vec3 positions[4] = {{0.0f, 0.0f, 0.0f},
                               {0.5f, 0.0f, 0.0f},
                               {0.5f, 0.0f, 1.0f},
                               {0.0f, 0.0f, 1.0f}};
    const Vec2 uvs[4] = {{0.0f, 0.0f}, {0.5f, 0.0f}, {0.5f, 1.0f}, {0.0f, 1.0f}};
    const u32 indices[6] = {0, 1, 2, 0, 2, 3};
    for (u32 triangle = 0; triangle < 2; ++triangle) {
        for (u32 corner = 0; corner < 3; ++corner) {
            const u32 source = indices[triangle * 3 + corner];
            triangles[triangle].position[corner] = positions[source];
            triangles[triangle].normal[corner] = Vec3{0.0f, 1.0f, 0.0f};
            triangles[triangle].uv[corner] = uvs[source];
        }
    }

    const EmptyTracer tracer;
    LightmapBakeSettings settings;
    settings.width = 8;
    settings.height = 2;
    settings.samples = 1;
    settings.bake_direct = false;
    settings.bake_indirect = false;
    settings.dilation = 1;

    const LightmapBakeOutput baked =
        bake_lightmap(triangles, std::span<const LightmapBakeLight>(), tracer, settings);
    REQUIRE(baked.coverage.size() == 16);
    CHECK(baked.width == 8);
    CHECK(baked.height == 2);

    for (u32 y = 0; y < 2; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const usize index = static_cast<usize>(y) * 8 + x;
            if (x <= 4) {
                // Covered texels plus the one-texel gutter pass at x = 4.
                CHECK(baked.coverage[index] == 1);
            } else {
                CHECK(baked.coverage[index] == 0);
            }
        }
    }
    CHECK(baked.triangle_index[0] != LightmapBakeOutput::kNoTriangle);
    CHECK(baked.triangle_index[7] == LightmapBakeOutput::kNoTriangle);
}

TEST_CASE(lightmap_material_uniforms_append_preserves_offsets) {
    CHECK(sizeof(MaterialUniforms) == 464);
    CHECK(offsetof(MaterialUniforms, uv_transform) == 256);
    CHECK(offsetof(MaterialUniforms, bindless_params) == 416);
    CHECK(offsetof(MaterialUniforms, lightmap_uv_transform) == 432);
    CHECK(offsetof(MaterialUniforms, lightmap_params) == 448);

    MaterialUniforms uniforms;
    set_material_lightmap(uniforms, Vec4{0.25f, 0.5f, 0.5f, 0.25f}, 7, true, true);
    CHECK_NEAR(uniforms.lightmap_uv_transform.x, 0.25f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_uv_transform.y, 0.5f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_uv_transform.z, 0.5f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_uv_transform.w, 0.25f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_params.x, 8.0f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_params.y, 1.0f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_params.w, 1.0f, kTolerance);

    set_material_lightmap(uniforms, Vec4{0.0f, 0.0f, 1.0f, 1.0f}, 0, false, false);
    CHECK_NEAR(uniforms.lightmap_params.x, 1.0f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_params.y, 0.0f, kTolerance);
    CHECK_NEAR(uniforms.lightmap_params.w, 0.0f, kTolerance);
}

TEST_CASE(lightmap_encoding_handles_zero_irradiance) {
    const std::vector<LightmapHqTexel> hq = {
        make_lightmap_hq_texel(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}),
        make_lightmap_hq_texel(Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f})};
    const std::array<LightmapRange, 2> hq_ranges = fit_lightmap_hq_ranges(hq);
    LightmapSceneData data;
    data.lightmap_scale[0] = hq_ranges[0].scale;
    data.lightmap_add[0] = hq_ranges[0].add;
    data.lightmap_scale[1] = hq_ranges[1].scale;
    data.lightmap_add[1] = hq_ranges[1].add;
    const Vec3 hq_decoded = decode_lightmap_hq(encode_lightmap_hq(hq[0], hq_ranges), data,
                                               Vec3{0.0f, 1.0f, 0.0f});
    CHECK_NEAR(hq_decoded.x, 0.0f, 0.01f);
    CHECK_NEAR(hq_decoded.y, 0.0f, 0.01f);
    CHECK_NEAR(hq_decoded.z, 0.0f, 0.01f);

    const std::vector<LightmapLqTexel> lq = {
        make_lightmap_lq_texel(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}),
        make_lightmap_lq_texel(Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f})};
    const std::array<LightmapRange, 2> lq_ranges = fit_lightmap_lq_ranges(lq);
    data.lightmap_scale[0] = lq_ranges[0].scale;
    data.lightmap_add[0] = lq_ranges[0].add;
    data.lightmap_scale[1] = lq_ranges[1].scale;
    data.lightmap_add[1] = lq_ranges[1].add;
    const Vec3 lq_decoded = decode_lightmap_lq(encode_lightmap_lq(lq[0], lq_ranges), data,
                                               Vec3{0.0f, 1.0f, 0.0f});
    CHECK_NEAR(lq_decoded.x, 0.0f, 0.01f);
    CHECK_NEAR(lq_decoded.y, 0.0f, 0.01f);
    CHECK_NEAR(lq_decoded.z, 0.0f, 0.01f);
}
