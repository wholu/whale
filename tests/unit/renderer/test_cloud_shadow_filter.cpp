#include "whale/renderer/CloudShadow.h"
#include "whale/renderer/CloudShadowFilter.h"
#include "test_framework.h"

#include <cmath>
#include <vector>

using namespace whale;

namespace {

renderer::CloudLayerParams filter_layer() {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = 1.5f;
    layer.layer_height_km = 4.0f;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.0f;
    return layer;
}

renderer::CloudShadowSettings filter_settings() {
    renderer::CloudShadowSettings settings;
    settings.extent_km = 8.0f;
    settings.strength = 1.0f;
    settings.resolution = 16;
    settings.sample_count_scale = 1.0f;
    settings.horizon_sample_multiplier = 1.0f;
    settings.snap_km = 0.0f;
    settings.snap_to_pixel_grid = false;
    return settings;
}

renderer::CloudShadowFrame filter_frame() {
    return renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                              filter_layer(), filter_settings());
}

// A synthetic map so the gather math is checked exactly, independent of the density field.
std::vector<renderer::CloudShadowTexel> make_map(u32 resolution) {
    std::vector<renderer::CloudShadowTexel> map(static_cast<usize>(resolution) * resolution);
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            renderer::CloudShadowTexel texel;
            texel.front_depth_km = static_cast<f32>(x) * 0.25f;
            texel.mean_extinction = static_cast<f32>(y) * 0.01f;
            texel.max_optical_depth = 1.0f + static_cast<f32>(x + y) * 0.1f;
            map[static_cast<usize>(y) * resolution + x] = texel;
        }
    }
    return map;
}

// A 4-texel map whose single quad has distinct depths, so the shrink formula has one exact answer.
std::vector<renderer::CloudShadowTexel> make_quad_map() {
    std::vector<renderer::CloudShadowTexel> map(4);
    map[0].front_depth_km = 0.0f;
    map[1].front_depth_km = 0.25f;
    map[2].front_depth_km = 0.5f;
    map[3].front_depth_km = 1.0f;
    for (renderer::CloudShadowTexel& texel : map) {
        texel.mean_extinction = 0.0f;
        texel.max_optical_depth = 0.0f;
    }
    return map;
}

} // namespace

TEST_CASE(cloud_shadow_filter_halves_resolution_and_shrinks_depth) {
    const std::vector<renderer::CloudShadowTexel> quad = make_quad_map();
    const std::vector<renderer::CloudShadowTexel> filtered =
        renderer::filter_cloud_shadow_map(quad, 2);
    REQUIRE(filtered.size() == 1);

 // Depths {0, 0.25, 0.5, 1.0}: mean 0.4375, mean absolute deviation 0.3125, and the reference subtracts the
 // deviation instead of keeping the mean (VolumetricCloud.usf:2075-2076).
    CHECK_NEAR(filtered[0].front_depth_km, 0.125f, 1.0e-6);

 // Extinction and optical depth are plain averages, so a zeroed quad stays zero.
    CHECK_NEAR(filtered[0].mean_extinction, 0.0f, 1.0e-6);
    CHECK_NEAR(filtered[0].max_optical_depth, 0.0f, 1.0e-6);
}

TEST_CASE(cloud_shadow_filter_averages_extinction_and_optical_depth) {
    const u32 resolution = 8;
    const std::vector<renderer::CloudShadowTexel> source = make_map(resolution);
    const std::vector<renderer::CloudShadowTexel> filtered =
        renderer::filter_cloud_shadow_map(source, resolution);
    REQUIRE(filtered.size() == 16);

 // Quad (0,0): depths {0, 0.25, 0.25, 0} -> mean 0.125, mean absolute deviation 0.125, so the
 // shrunk front depth is 0.0: the two shallow texels dominate, which removes the shadow sooner.
    const renderer::CloudShadowTexel& texel = filtered[0];
    CHECK_NEAR(texel.front_depth_km, 0.0f, 1.0e-6);
 // Extinction: (0 + 0 + 0.01 + 0.01) / 4 = 0.005.
    CHECK_NEAR(texel.mean_extinction, 0.005f, 1.0e-6);
 // Optical depth: (1.0 + 1.1 + 1.1 + 1.2) / 4 = 1.1.
    CHECK_NEAR(texel.max_optical_depth, 1.1f, 1.0e-6);

 // The same quad read through the chain API must be identical: one iteration of the chain is
 // exactly one gather step.
    const std::vector<renderer::CloudShadowTexel> chained =
        renderer::filter_cloud_shadow_map_chain(source, resolution, 1);
    REQUIRE(chained.size() == 16);
    CHECK_NEAR(chained[7].front_depth_km, filtered[7].front_depth_km, 1.0e-7);
}

TEST_CASE(cloud_shadow_filter_chain_matches_repeated_gathering) {
    const u32 resolution = 8;
    const std::vector<renderer::CloudShadowTexel> source = make_map(resolution);
    const std::vector<renderer::CloudShadowTexel> once =
        renderer::filter_cloud_shadow_map(source, resolution);
    const std::vector<renderer::CloudShadowTexel> twice =
        renderer::filter_cloud_shadow_map(once, resolution / 2);
    const std::vector<renderer::CloudShadowTexel> chained =
        renderer::filter_cloud_shadow_map_chain(source, resolution, 2);
    REQUIRE(chained.size() == 4);
    REQUIRE(twice.size() == 4);
    for (usize index = 0; index < twice.size(); ++index) {
        CHECK_NEAR(chained[index].front_depth_km, twice[index].front_depth_km, 1.0e-7);
        CHECK_NEAR(chained[index].mean_extinction, twice[index].mean_extinction, 1.0e-7);
        CHECK_NEAR(chained[index].max_optical_depth, twice[index].max_optical_depth, 1.0e-7);
    }

 // Zero iterations is a pass-through, mirroring the reference's SpatialFiltering == 0 branch.
    const std::vector<renderer::CloudShadowTexel> passthrough =
        renderer::filter_cloud_shadow_map_chain(source, resolution, 0);
    REQUIRE(passthrough.size() == source.size());
    for (usize index = 0; index < source.size(); ++index) {
        CHECK_NEAR(passthrough[index].front_depth_km, source[index].front_depth_km, 1.0e-7);
    }
}

TEST_CASE(cloud_shadow_temporal_blend_keeps_depth_and_converges) {
    const renderer::CloudShadowFrame frame = filter_frame();
    const u32 resolution = frame.resolution;
    const std::vector<renderer::CloudShadowTexel> history_source = make_map(resolution);

    renderer::CloudShadowTemporalState state;
    state.valid = false;

 // First frame seeds the history and returns the current trace untouched.
    const std::vector<renderer::CloudShadowTexel> seeded =
        renderer::blend_cloud_shadow_temporal(frame, history_source, state, 0.5f);
    REQUIRE(seeded.size() == history_source.size());
    for (usize index = 0; index < history_source.size(); ++index) {
        CHECK_NEAR(seeded[index].front_depth_km, history_source[index].front_depth_km, 1.0e-7);
    }
    REQUIRE(state.valid);

 // Second frame with an identical frame (an unmoved camera and an unmoved sun): the reprojection
 // is the identity, so a weight of 0.5 blends exactly halfway toward the current trace.
    std::vector<renderer::CloudShadowTexel> current = history_source;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.mean_extinction += 0.02f;
        texel.max_optical_depth += 0.2f;
        texel.front_depth_km += 1.0f; // The depth must survive untouched.
    }
    const std::vector<renderer::CloudShadowTexel> blended =
        renderer::blend_cloud_shadow_temporal(frame, current, state, 0.5f);
    REQUIRE(blended.size() == current.size());
    for (usize index = 0; index < current.size(); ++index) {
 // VolumetricCloud.usf:2209 - depth is never temporally filtered.
        CHECK_NEAR(blended[index].front_depth_km, current[index].front_depth_km, 1.0e-6);
        CHECK_NEAR(blended[index].mean_extinction,
                   history_source[index].mean_extinction +
                       0.5f * (current[index].mean_extinction -
                               history_source[index].mean_extinction),
                   1.0e-6);
    }

 // the reference's disabled default: weight 1.0 is exactly the current frame.
    const std::vector<renderer::CloudShadowTexel> unblended =
        renderer::blend_cloud_shadow_temporal(frame, current, state, 1.0f);
    for (usize index = 0; index < current.size(); ++index) {
        CHECK_NEAR(unblended[index].mean_extinction, current[index].mean_extinction, 1.0e-6);
        CHECK_NEAR(unblended[index].max_optical_depth, current[index].max_optical_depth, 1.0e-6);
    }
}

TEST_CASE(cloud_shadow_temporal_reprojects_when_the_frame_moves) {
    const renderer::CloudShadowFrame previous = filter_frame();
    const renderer::CloudShadowSettings shifted = filter_settings();
    const u32 resolution = previous.resolution;
    const std::vector<renderer::CloudShadowTexel> history_source = make_map(resolution);

    renderer::CloudShadowTemporalState state;
    state.valid = false;
    (void)renderer::blend_cloud_shadow_temporal(previous, history_source, state, 0.5f);

 // A frame whose look-at point moved by half the extent: the reprojected UVs must still land
 // inside the map, and the depth channel still comes from the current trace.
    const renderer::CloudShadowFrame moved = renderer::build_cloud_shadow_frame(
        Vec3{0.5f * shifted.extent_km * 1000.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
        filter_layer(), shifted);
    REQUIRE(moved.valid);

    std::vector<renderer::CloudShadowTexel> current = history_source;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.mean_extinction = 0.0f;
        texel.max_optical_depth = 0.0f;
        texel.front_depth_km = 2.0f;
    }
    const std::vector<renderer::CloudShadowTexel> blended =
        renderer::blend_cloud_shadow_temporal(moved, current, state, 0.5f);
    REQUIRE(blended.size() == current.size());
    f32 total_extinction = 0.0f;
    for (const renderer::CloudShadowTexel& texel : blended) {
        CHECK(std::isfinite(texel.mean_extinction));
        CHECK_NEAR(texel.front_depth_km, 2.0f, 1.0e-6);
        total_extinction += texel.mean_extinction;
    }
 // Half of the reprojected history survives in the blend, so the sum stays finite and below the
 // pure-history sum (the current frame is zero everywhere inside the gathered history).
    CHECK(total_extinction > 0.0f);
}
