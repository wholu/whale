#include "lux/LocalShadowAtlas.h"
#include "lux/Lux.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::lux;

namespace {

LocalShadowRequest spot_request(u32 index, const Vec3& position = {0.0f, 0.0f, 0.0f},
                                const Vec3& direction = {0.0f, 0.0f, -1.0f}) {
    LocalShadowRequest request;
    request.light_index = index;
    request.kind = LocalShadowKind::Spot;
    request.position = position;
    request.direction = direction;
    request.range = 10.0f;
    request.outer_angle = 0.5f;
    return request;
}

LocalShadowRequest point_request(u32 index, const Vec3& position = {0.0f, 2.0f, 0.0f}) {
    LocalShadowRequest request;
    request.light_index = index;
    request.kind = LocalShadowKind::Point;
    request.position = position;
    request.direction = {0.0f, 0.0f, -1.0f};
    request.range = 10.0f;
    request.outer_angle = 0.78539816339f;
    return request;
}

struct SyntheticAtlas {
    u32 page_size = kLocalShadowPageSize;
    u32 layers = 8;
    std::vector<f32> depth;

    explicit SyntheticAtlas(f32 value = 1.0f) {
        depth.assign(static_cast<usize>(page_size) * page_size * layers, value);
    }

    void fill(u32 layer, f32 value) {
        const usize offset = static_cast<usize>(layer) * page_size * page_size;
        std::fill(depth.begin() + static_cast<std::ptrdiff_t>(offset),
                  depth.begin() + static_cast<std::ptrdiff_t>(offset + page_size * page_size),
                  value);
    }

    void fill_rect(u32 layer, u32 x0, u32 y0, u32 x1, u32 y1, f32 value) {
        for (u32 y = y0; y <= y1 && y < page_size; ++y) {
            for (u32 x = x0; x <= x1 && x < page_size; ++x) {
                depth[static_cast<usize>(layer) * page_size * page_size + y * page_size + x] =
                    value;
            }
        }
    }

    [[nodiscard]] f32 at(u32 layer, f32 u, f32 v) const {
        const i32 x = std::clamp(static_cast<i32>(u * static_cast<f32>(page_size)), 0,
                                 static_cast<i32>(page_size) - 1);
        const i32 y = std::clamp(static_cast<i32>(v * static_cast<f32>(page_size)), 0,
                                 static_cast<i32>(page_size) - 1);
        return depth[static_cast<usize>(layer) * page_size * page_size +
                     static_cast<usize>(y) * page_size + static_cast<usize>(x)];
    }
};

struct SyntheticLookup {
    const SyntheticAtlas* atlas = nullptr;
};

f32 synthetic_depth(void* user, u32 layer, f32 u, f32 v) {
    const auto* lookup = static_cast<const SyntheticLookup*>(user);
    if (lookup == nullptr || lookup->atlas == nullptr || layer >= lookup->atlas->layers) {
        return 1.0f;
    }
    return lookup->atlas->at(layer, u, v);
}

// Full CPU query for the first spot page of a plan. `z` is along the light direction (negative).
LocalShadowCpuQuery spot_query(const LocalShadowPlan& plan, const Vec3& world,
                               bool pcss_enabled = false) {
    LocalShadowCpuQuery query;
    query.pages = plan.pages;
    query.lights = plan.lights;
    query.light_record = 0;
    query.atlas_layers = 8;
    query.world = world;
    query.normal = {0.0f, 1.0f, 0.0f};
    query.light_position = {0.0f, 0.0f, 0.0f};
    query.page_texels = kLocalShadowPageSize;
    query.normal_bias = 0.0f; // synthetic maps are pinned in page space; bias is tested elsewhere
    query.pcss.enabled = pcss_enabled;
    query.pcss.light_size = 1.0f;
    query.pcss.max_penumbra = 8.0f;
    query.pcss.blocker_samples = 8;
    query.pcss.filter_samples = 8;
    return query;
}

} // namespace

TEST_CASE(lux_shadow_layout_contract) {
    CHECK(sizeof(LocalShadowPageGpu) == 80u);
    CHECK(sizeof(LocalShadowLightGpu) == 16u);
    CHECK(sizeof(LocalShadowUniformsGpu) == 64u);
    CHECK(kLocalShadowPageSize == 128u);
    CHECK(kLocalShadowFacesPerPoint == 6u);

    LocalShadowConfig config;
    CHECK(config.valid());
    CHECK(config.faces_for(LocalShadowKind::Spot) == 1u);
    CHECK(config.faces_for(LocalShadowKind::Point) == 6u);
    config.page_pool = 0;
    CHECK(!config.valid());
}

TEST_CASE(lux_shadow_page_allocation_and_eviction) {
    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 4;
    config.first_page = 16;
    LocalShadowAtlas atlas;
    atlas.configure(config);

    const LocalShadowRequest frame0[] = {spot_request(10), spot_request(11)};
    LocalShadowPlan plan = atlas.build_frame(frame0, 0);
    CHECK(plan.assignments[0].valid());
    CHECK(plan.assignments[1].valid());
    CHECK(plan.stats.pages_used == 2u);
    CHECK(plan.stats.shadowed_lights == 2u);
    CHECK(plan.stats.evictions == 0u);

    // Both page records use the shared atlas layer offset.
    const u32 layer0 = static_cast<u32>(plan.pages[0].record.x + 0.5f);
    const u32 layer1 = static_cast<u32>(plan.pages[1].record.x + 0.5f);
    CHECK(layer0 == 16u);
    CHECK(layer1 == 17u);

    // Light 10 is now the least recently requested, so light 12 evicts it.
    const LocalShadowRequest frame1[] = {spot_request(11), spot_request(12)};
    plan = atlas.build_frame(frame1, 1);
    CHECK(plan.assignments[0].valid()); // 11 stayed
    CHECK(plan.assignments[1].valid()); // 12 is resident
    CHECK(plan.stats.evictions == 1u);
    CHECK(plan.stats.pages_used == 2u);
    CHECK(atlas.resident_lights() == 2u);

    // A light requested again immediately keeps its pages.
    const LocalShadowRequest frame2[] = {spot_request(12)};
    plan = atlas.build_frame(frame2, 2);
    CHECK(plan.assignments[0].valid());
    CHECK(plan.stats.evictions == 0u);
}

TEST_CASE(lux_shadow_budget_cap) {
    LocalShadowConfig config;
    config.page_pool = 7;
    config.max_lights = 8;
    LocalShadowAtlas atlas;
    atlas.configure(config);

    const LocalShadowRequest requests[] = {point_request(0), point_request(1)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    CHECK(plan.assignments[0].valid());
    CHECK(plan.assignments[0].face_count == 6u);
    CHECK(!plan.assignments[1].valid()); // only one page left, not a 6-page run
    CHECK(plan.stats.pages_used == 6u);
    CHECK(plan.stats.shadowed_lights == 1u);
    CHECK(plan.stats.rejected_lights == 1u);
    CHECK(plan.stats.pool_pages == 7u);

    // A pool smaller than one cube face count rejects point lights but still accepts spots.
    LocalShadowConfig tiny;
    tiny.page_pool = 4;
    LocalShadowAtlas tiny_atlas;
    tiny_atlas.configure(tiny);
    const LocalShadowRequest mixed[] = {point_request(0), spot_request(1)};
    const LocalShadowPlan mixed_plan = tiny_atlas.build_frame(mixed, 0);
    CHECK(!mixed_plan.assignments[0].valid());
    CHECK(mixed_plan.assignments[1].valid());
    CHECK(mixed_plan.stats.pages_used == 1u);
}

TEST_CASE(lux_shadow_point_face_selection) {
    CHECK(local_shadow_point_face({1.0f, 0.0f, 0.0f}) == 0u);
    CHECK(local_shadow_point_face({-1.0f, 0.0f, 0.0f}) == 1u);
    CHECK(local_shadow_point_face({0.0f, 1.0f, 0.0f}) == 2u);
    CHECK(local_shadow_point_face({0.0f, -1.0f, 0.0f}) == 3u);
    CHECK(local_shadow_point_face({0.0f, 0.0f, 1.0f}) == 4u);
    CHECK(local_shadow_point_face({0.0f, 0.0f, -1.0f}) == 5u);
    // Largest magnitude wins, ties resolve by axis order x then y then z.
    CHECK(local_shadow_point_face({0.4f, 0.8f, 0.2f}) == 2u);
    CHECK(local_shadow_point_face({0.7f, 0.7f, 0.1f}) == 0u);
    CHECK(local_shadow_point_face({0.1f, 0.2f, -0.9f}) == 5u);
    // A zero delta stays on the +X face instead of reading out of range.
    CHECK(local_shadow_point_face({0.0f, 0.0f, 0.0f}) == 0u);

    LocalShadowConfig config;
    config.page_pool = 12;
    config.max_lights = 2;
    config.first_page = 4;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {point_request(3, {0.0f, 2.0f, 0.0f})};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    CHECK(plan.assignments[0].valid());
    CHECK(plan.assignments[0].face_count == 6u);
    CHECK(plan.draws.size() == 6u);
    for (u32 face = 0; face < 6u; ++face) {
        CHECK(plan.draws[face].face == face);
        CHECK(plan.draws[face].layer == 4u + face);
        CHECK(static_cast<u32>(plan.pages[face].record.y + 0.5f) == face);
    }
}

// Every draw writes one layer and every receiver reads the same layer through the page record.
// A mismatch here would render into one atlas layer and sample another, which no view-type fix
// could hide.
TEST_CASE(lux_shadow_draw_layers_match_page_records) {
    LocalShadowConfig config;
    config.page_pool = 10;
    config.max_lights = 3;
    config.first_page = 7;
    LocalShadowAtlas atlas;
    atlas.configure(config);

    const LocalShadowRequest requests[] = {spot_request(20), point_request(21)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    REQUIRE(plan.assignments[0].valid());
    REQUIRE(plan.assignments[1].valid());
    REQUIRE(plan.draws.size() == 7u);

    u32 spot_draws = 0;
    u32 point_draws = 0;
    for (const LocalShadowDraw& draw : plan.draws) {
        REQUIRE(draw.page < plan.pages.size());
        const LocalShadowPageGpu& page = plan.pages[draw.page];
        CHECK(static_cast<u32>(page.record.x + 0.5f) == draw.layer);
        CHECK(static_cast<u32>(page.record.y + 0.5f) == draw.face);
        CHECK(draw.layer >= config.first_page);
        CHECK(draw.layer < config.first_page + config.page_pool);
        if (draw.face == 0u && draw.light_index == 20u) {
            ++spot_draws;
        } else {
            ++point_draws;
        }
    }
    CHECK(spot_draws == 1u);
    CHECK(point_draws == 6u);

    // The receiver's light record selects the same contiguous page run the depth pass writes.
    const u32 first_page = static_cast<u32>(plan.lights[0].pages.x + 0.5f);
    const u32 face_count = static_cast<u32>(plan.lights[0].pages.y + 0.5f);
    CHECK(first_page == 0u);
    CHECK(face_count == 1u);
    const u32 point_first_page = static_cast<u32>(plan.lights[1].pages.x + 0.5f);
    const u32 point_faces = static_cast<u32>(plan.lights[1].pages.y + 0.5f);
    CHECK(point_first_page == 1u);
    CHECK(point_faces == 6u);
    for (u32 face = 0; face < point_faces; ++face) {
        const u32 page_index = point_first_page + face;
        CHECK(static_cast<u32>(plan.pages[page_index].record.x + 0.5f) ==
              config.first_page + page_index);
    }
}

TEST_CASE(lux_shadow_spot_projection) {
    const Vec3 position{0.0f, 0.0f, 0.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    const Mat4 view_proj = local_shadow_spot_view_proj(position, direction, 0.5f, 0.5f, 10.0f);
    const Vec4 clip = view_proj * Vec4(0.0f, 0.0f, -2.0f, 1.0f);
    CHECK(clip.w > 0.0f);
    const Vec2 uv{clip.x / clip.w * 0.5f + 0.5f, clip.y / clip.w * 0.5f + 0.5f};
    CHECK(std::fabs(uv.x - 0.5f) < 1.0e-4f);
    CHECK(std::fabs(uv.y - 0.5f) < 1.0e-4f);
    CHECK(clip.z / clip.w > 0.0f);
    CHECK(clip.z / clip.w < 1.0f);

    // A point outside the cone projects outside the unit square.
    const Vec4 outside = view_proj * Vec4(0.0f, 2.5f, -2.0f, 1.0f);
    const f32 outside_u = outside.x / outside.w * 0.5f + 0.5f;
    const f32 outside_v = outside.y / outside.w * 0.5f + 0.5f;
    CHECK(outside_u > 1.0f || outside_v > 1.0f || outside_u < 0.0f || outside_v < 0.0f);

    // Before the near plane the clip depth is negative and the receiver is treated as lit.
    const Vec4 near = view_proj * Vec4(0.0f, 0.0f, -0.1f, 1.0f);
    CHECK(near.z / near.w < 0.0f);

    // Cone culling accepts a box on the axis and rejects one behind the light.
    AABB on_axis;
    on_axis.min = {-0.5f, -0.5f, -3.0f};
    on_axis.max = {0.5f, 0.5f, -2.0f};
    CHECK(local_shadow_cone_intersects_aabb(position, direction, std::cos(0.5f), 10.0f, on_axis));
    AABB behind;
    behind.min = {-0.5f, -0.5f, 2.0f};
    behind.max = {0.5f, 0.5f, 3.0f};
    CHECK(!local_shadow_cone_intersects_aabb(position, direction, std::cos(0.5f), 10.0f, behind));

    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 2;
    config.near_plane = 0.5f;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    CHECK(plan.draws.size() == 1u);
    CHECK(plan.draws[0].cone);
    CHECK(plan.draws[0].cone_range == 10.0f);
    CHECK(plan.draws[0].accepts(on_axis));
    CHECK(!plan.draws[0].accepts(behind));
}

TEST_CASE(lux_shadow_invalid_page_fallback) {
    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 2;
    config.near_plane = 0.5f;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);

    SyntheticAtlas synthetic;
    SyntheticLookup lookup{&synthetic};
    LocalShadowCpuQuery query = spot_query(plan, {0.0f, 0.0f, -2.0f});

    query.light_record = kLocalShadowInvalidRecord;
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) == 1.0f);

    // Record exists but has no faces (an evicted/rejected light).
    LocalShadowPlan empty = plan;
    empty.lights[0].pages = Vec4(0.0f, 0.0f, 10.0f, 1.0f);
    query.lights = empty.lights;
    query.light_record = 0;
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) == 1.0f);

    // Projection outside the page is lit.
    query.lights = plan.lights;
    query.world = {20.0f, 0.0f, -2.0f};
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) == 1.0f);

    // Behind the near plane is lit.
    query.world = {0.0f, 0.0f, -0.05f};
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) == 1.0f);

    // No atlas page at all is lit.
    query.world = {0.0f, 0.0f, -2.0f};
    query.pages = std::span<const LocalShadowPageGpu>{};
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) == 1.0f);
}

TEST_CASE(lux_shadow_cpu_sampling_matches_depth) {
    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 2;
    config.near_plane = 0.5f;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    const u32 layer = static_cast<u32>(plan.pages[0].record.x + 0.5f);

    SyntheticAtlas synthetic;
    synthetic.fill(layer, 0.95f); // caster behind the receiver: lit
    SyntheticLookup lookup{&synthetic};
    const LocalShadowCpuQuery query = spot_query(plan, {0.0f, 0.0f, -2.0f});
    const f32 receiver_depth =
        (plan.pages[0].world_to_clip * Vec4(query.world, 1.0f)).z /
        (plan.pages[0].world_to_clip * Vec4(query.world, 1.0f)).w;
    CHECK(receiver_depth > 0.7f);
    CHECK(std::fabs(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) - 1.0f) <
          1.0e-6f);

    synthetic.fill(layer, 0.4f); // caster in front of the receiver: fully shadowed
    CHECK(std::fabs(local_shadow_visibility_cpu(query, synthetic_depth, &lookup)) < 1.0e-6f);

    // A shadow only over the receiver centre: the 3 x 3 kernel returns a fractional value at the
    // boundary, which is what the PCF path produces.
    synthetic.fill(layer, 0.95f);
    const f32 u = 0.5f;
    const f32 v = 0.5f;
    const u32 x = static_cast<u32>(u * kLocalShadowPageSize);
    const u32 y = static_cast<u32>(v * kLocalShadowPageSize);
    synthetic.fill_rect(layer, x - 1, y - 1, x, y, 0.4f);
    const f32 partial = local_shadow_visibility_cpu(query, synthetic_depth, &lookup);
    CHECK(partial > 0.0f);
    CHECK(partial < 1.0f);
}

TEST_CASE(lux_sampled_light_preserves_shadow_visibility) {
    // A page with a blocker in front of the receiver gives visibility 0; an empty page gives 1.
    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 2;
    config.near_plane = 0.5f;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    const u32 layer = static_cast<u32>(plan.pages[0].record.x + 0.5f);

    SyntheticAtlas synthetic;
    SyntheticLookup lookup{&synthetic};
    LocalShadowCpuQuery query = spot_query(plan, {0.0f, 0.0f, -2.0f});
    query.normal = {0.0f, 0.0f, 1.0f};

    synthetic.fill(layer, 0.4f); // blocker in front of the receiver
    const f32 shadowed_visibility = local_shadow_visibility_cpu(query, synthetic_depth, &lookup);
    CHECK(shadowed_visibility < 1.0e-6f);
    synthetic.fill(layer, 0.95f); // caster behind the receiver
    const f32 lit_visibility = local_shadow_visibility_cpu(query, synthetic_depth, &lookup);
    CHECK(std::fabs(lit_visibility - 1.0f) < 1.0e-6f);

    Light light;
    light.position = {0.0f, 0.0f, 0.0f};
    light.color = {1.0f, 1.0f, 1.0f};
    light.intensity = 10.0f;
    light.range = 10.0f;
    Light shadowed = light;
    shadowed.type = static_cast<u32>(LightType::Spot);
    shadowed.direction = {0.0f, 0.0f, -1.0f};
    shadowed.inner_cos = std::cos(0.2f);
    shadowed.outer_cos = std::cos(0.5f);
    Light unshadowed = shadowed;
    // Make the two records distinct so the canonical order cannot collapse them into one key.
    shadowed.position.x = -0.01f;
    unshadowed.position.x = 0.01f;

    const std::array<Light, 2> lights = {shadowed, unshadowed};
    const std::array<u32, 2> candidates = {0u, 1u};
    const std::array<f32, 2> visibility = {shadowed_visibility, lit_visibility};
    Surface surface;
    surface.position = {0.0f, 0.0f, -2.0f};
    surface.normal = {0.0f, 0.0f, 1.0f};
    surface.view = {0.0f, 0.0f, 1.0f};
    surface.albedo = {0.6f, 0.6f, 0.6f};
    surface.metallic = 0.0f;
    surface.roughness = 0.5f;

    bool sampled_shadowed = false;
    bool sampled_lit = false;
    for (u32 frame = 0; frame < 256; ++frame) {
        const std::vector<SampleSelection> selection =
            select_importance_samples(lights, candidates, surface, 1u, 0x51ED2701u, frame, 11u);
        REQUIRE(selection.size() == 1u);
        const u32 selected = selection.front().light_index;
        sampled_shadowed = sampled_shadowed || selected == 0u;
        sampled_lit = sampled_lit || selected == 1u;

        Vec3 expected = evaluate_light(lights[selected], surface) * selection.front().scale;
        expected *= visibility[selected];
        const Vec3 estimate = estimate_stochastic(lights, candidates, surface, 1u, 0x51ED2701u,
                                                  frame, 11u, kDefaultFireflyClamp, nullptr,
                                                  visibility);
        CHECK(std::fabs(estimate.x - expected.x) < 1.0e-5f);
        CHECK(std::fabs(estimate.y - expected.y) < 1.0e-5f);
        CHECK(std::fabs(estimate.z - expected.z) < 1.0e-5f);
        if (selected == 0u) {
            // The fully blocked light contributes exactly zero: no shadow leak through sampling.
            CHECK(luminance(estimate) < 1.0e-7f);
        }
    }
    CHECK(sampled_shadowed);
    CHECK(sampled_lit);
}

TEST_CASE(lux_shadow_pcss_path_reuse) {
    LocalShadowConfig config;
    config.page_pool = 2;
    config.max_lights = 2;
    config.near_plane = 0.5f;
    config.pcss = true;
    config.pcss_light_size = 1.0f;
    config.pcss_max_penumbra = 8.0f;
    config.pcss_blocker_samples = 8;
    config.pcss_filter_samples = 8;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0)};
    const LocalShadowPlan plan = atlas.build_frame(requests, 0);
    const u32 layer = static_cast<u32>(plan.pages[0].record.x + 0.5f);

    SyntheticAtlas synthetic;
    synthetic.fill(layer, 1.0f);
    // Left half blocks, right half is open. A receiver on the boundary gets a soft transition.
    synthetic.fill_rect(layer, 0, 0, 63, 127, 0.4f);
    SyntheticLookup lookup{&synthetic};
    const LocalShadowCpuQuery query = spot_query(plan, {0.0f, 0.0f, -2.0f}, true);
    const f32 visibility = local_shadow_visibility_cpu(query, synthetic_depth, &lookup);
    CHECK(visibility >= 0.0f);
    CHECK(visibility <= 1.0f);

    // The same query with a fully open map is lit and a fully blocked map is dark.
    synthetic.fill(layer, 1.0f);
    CHECK(std::fabs(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) - 1.0f) <
          1.0e-6f);
    synthetic.fill(layer, 0.4f);
    CHECK(local_shadow_visibility_cpu(query, synthetic_depth, &lookup) < 0.1f);

    // The shared PCSS reference is the direct oracle for the same page and tap sequence.
    synthetic.fill(layer, 1.0f);
    synthetic.fill_rect(layer, 0, 0, 63, 127, 0.4f);
    const Vec3 biased = query.world + query.normal * (plan.pages[0].record.z * query.normal_bias);
    const Vec4 clip = plan.pages[0].world_to_clip * Vec4(biased, 1.0f);
    const f32 depth_range = plan.pages[0].record.w;
    const f32 reference = std::clamp(clip.z / clip.w - query.constant_bias / depth_range, 0.0f, 1.0f);
    PcssQuery pcss_query;
    pcss_query.receiver_depth = reference;
    pcss_query.texel_world_size = plan.pages[0].record.z;
    pcss_query.depth_range = depth_range;
    pcss_query.mapped = true;
    pcss_query.n_dot_l =
        std::clamp(dot(query.normal, normalize(query.light_position - query.world)), 0.0f, 1.0f);
    PcssSettings pcss;
    pcss.enabled = true;
    pcss.light_size = 1.0f;
    pcss.max_penumbra = 8.0f;
    pcss.blocker_samples = 8;
    pcss.filter_samples = 8;
    struct Adapter {
        const SyntheticAtlas* atlas = nullptr;
        u32 layer = 0;
        Vec2 uv{};
    } adapter{&synthetic, layer, {0.5f, 0.5f}};
    const auto pcss_lookup = [](void* user, f32 ox, f32 oy) -> f32 {
        const auto* state = static_cast<const Adapter*>(user);
        const f32 texel = 1.0f / static_cast<f32>(kLocalShadowPageSize);
        return state->atlas->at(state->layer, state->uv.x + ox * texel,
                                state->uv.y + oy * texel);
    };
    const f32 oracle = pcss_shadow_cpu(pcss_query, pcss, pcss_lookup, &adapter).visibility;
    CHECK(std::fabs(visibility - oracle) < 1.0e-4f);
}

TEST_CASE(lux_shadow_lru_is_deterministic) {
    LocalShadowConfig config;
    config.page_pool = 3;
    config.max_lights = 4;
    LocalShadowAtlas atlas;
    atlas.configure(config);
    const LocalShadowRequest requests[] = {spot_request(0), spot_request(1), spot_request(2)};
    const LocalShadowPlan a = atlas.build_frame(requests, 5);
    LocalShadowAtlas other;
    other.configure(config);
    const LocalShadowPlan b = other.build_frame(requests, 5);
    CHECK(a.assignments.size() == b.assignments.size());
    for (usize index = 0; index < a.assignments.size(); ++index) {
        CHECK(a.assignments[index].record == b.assignments[index].record);
        CHECK(a.assignments[index].face_count == b.assignments[index].face_count);
    }
    for (usize page = 0; page < a.pages.size(); ++page) {
        CHECK(a.pages[page].record.x == b.pages[page].record.x);
        CHECK(a.pages[page].record.y == b.pages[page].record.y);
        CHECK(a.pages[page].world_to_clip.m[0] == b.pages[page].world_to_clip.m[0]);
    }
}
