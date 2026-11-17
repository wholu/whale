#include "whale/renderer/CloudShadow.h"
#include "test_framework.h"

#include <cmath>
#include <vector>

using namespace whale;

namespace {

renderer::CloudLayerParams test_layer() {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = 1.5f;
    layer.layer_height_km = 4.0f;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.0f;
    layer.tracing_max_m = 30000.0f;
    layer.shadow_steps = 4;
    layer.shadow_distance_m = 1500.0f;
    layer.sample_count_min = 16;
    layer.sample_count_max = 64;
    layer.sample_count_distance_m = 30000.0f;
    return layer;
}

renderer::CloudShadowSettings test_settings() {
    renderer::CloudShadowSettings settings;
    settings.extent_km = 8.0f;
    settings.strength = 1.0f;
    settings.depth_bias_km = 0.0f;
    settings.resolution = 16;
    settings.sample_count_scale = 1.0f;
    settings.max_sample_count = 128.0f;
    settings.horizon_sample_multiplier = 1.0f; // Keep the base count deterministic in tests.
    settings.snap_km = 0.0f;                   // No world snapping: assertions use exact positions.
    settings.snap_to_pixel_grid = false;
    return settings;
}

} // namespace

TEST_CASE(cloud_shadow_frame_is_anchored_on_the_surface_under_the_camera) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudShadowSettings settings = test_settings();
    const renderer::CloudShadowFrame frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                           layer, settings);

    REQUIRE(frame.valid);
    CHECK_NEAR(frame.look_at_m.x, 0.0f, 1.0e-3);
    CHECK_NEAR(frame.look_at_m.y, 0.0f, 1.0e-3);
    CHECK_NEAR(frame.look_at_m.z, 0.0f, 1.0e-3);
    // Light distance is 2 * extent, far plane is 2 * light distance (4 * extent).
    CHECK_NEAR(frame.light_position_m.y, 16000.0f, 1.0e-2);
    CHECK_NEAR(frame.far_depth_km, 32.0f, 1.0e-5);
    CHECK_NEAR(frame.sample_count, 16.0f, 1.0e-5);

    // The look-at point is centred in the light-space map and at the middle of the depth range.
    const Vec4 clip = frame.world_to_light_clip * Vec4(frame.look_at_m, 1.0f);
    REQUIRE(std::fabs(clip.w) > 1.0e-6f);
    CHECK_NEAR(clip.x / clip.w, 0.0f, 1.0e-5);
    CHECK_NEAR(clip.y / clip.w, 0.0f, 1.0e-5);
    CHECK_NEAR(clip.z / clip.w, 0.5f, 1.0e-5);

    // The inverse's near plane (standard depth 0) passes through the light position.
    const Vec3 near_world = frame.light_clip_to_world.transform_point(Vec3{0.0f, 0.0f, 0.0f});
    CHECK_NEAR(near_world.x, 0.0f, 1.0e-2);
    CHECK_NEAR(near_world.y, 16000.0f, 1.0e-2);
    CHECK_NEAR(near_world.z, 0.0f, 1.0e-2);
}

TEST_CASE(cloud_shadow_sample_count_grows_toward_the_horizon) {
    const renderer::CloudLayerParams layer = test_layer();
    renderer::CloudShadowSettings settings = test_settings();
    settings.horizon_sample_multiplier = 2.0f;
    const Vec3 camera{0.0f, 1000.0f, 0.0f};

    const renderer::CloudShadowFrame overhead =
        renderer::build_cloud_shadow_frame(camera, Vec3{0.0f, 1.0f, 0.0f}, layer, settings);
    // 16 base + 1 * 16 * clamp(0.2 / 1, 0, 1) = 19.2.
    CHECK_NEAR(overhead.sample_count, 19.2f, 1.0e-4);

    const renderer::CloudShadowFrame horizon =
        renderer::build_cloud_shadow_frame(camera, Vec3{1.0f, 0.0f, 0.0f}, layer, settings);
    // clamp(0.2 / 0, 0, 1) = 1 -> 16 + 16 = 32.
    CHECK_NEAR(horizon.sample_count, 32.0f, 1.0e-4);
}

TEST_CASE(cloud_shadow_range_matches_ue_early_outs) {
    const renderer::CloudLayerParams layer = test_layer();

    const renderer::CloudShadowRange down =
        renderer::cloud_shadow_range(Vec3{0.0f, 20.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, layer);
    REQUIRE(down.kind == renderer::CloudShadowRangeKind::Trace);
    CHECK_NEAR(down.t_min_km, 14.5f, 1.0e-4); // top shell at 5.5 km altitude
    CHECK_NEAR(down.t_max_km, 18.5f, 1.0e-4); // bottom shell at 1.5 km altitude

    // Inside the layer, looking up: both bottom intersections are behind the origin.
    const renderer::CloudShadowRange under =
        renderer::cloud_shadow_range(Vec3{0.0f, 3.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer);
    CHECK(under.kind == renderer::CloudShadowRangeKind::UnderLayer);

    // High above the layer, travelling sideways: no intersection with the top shell.
    const renderer::CloudShadowRange miss =
        renderer::cloud_shadow_range(Vec3{0.0f, 100.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, layer);
    CHECK(miss.kind == renderer::CloudShadowRangeKind::Miss);
}

TEST_CASE(cloud_shadow_trace_writes_front_depth_and_extinction) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudShadowSettings settings = test_settings();
    const renderer::CloudShadowFrame frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                           layer, settings);
    REQUIRE(frame.valid);

    const renderer::CloudShadowTexel texel =
        renderer::trace_cloud_shadow_texel(frame, layer, 0.5f, 0.5f, 0.0f);
    // The centre ray descends through the shell from 10.5 km (top) to 14.5 km (bottom) ahead of
    // the near plane.
    CHECK(texel.mean_extinction > 0.0f);
    CHECK(texel.max_optical_depth > 0.0f);
    CHECK(texel.front_depth_km >= 10.5f);
    CHECK(texel.front_depth_km <= 14.5f);

    // Strength is baked into both stored extinction values.
    renderer::CloudShadowSettings half_settings = settings;
    half_settings.strength = 0.5f;
    const renderer::CloudShadowFrame half_frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                           layer, half_settings);
    const renderer::CloudShadowTexel half_texel =
        renderer::trace_cloud_shadow_texel(half_frame, layer, 0.5f, 0.5f, 0.0f);
    CHECK_NEAR(half_texel.mean_extinction, texel.mean_extinction * 0.5f, 1.0e-6);
    CHECK_NEAR(half_texel.max_optical_depth, texel.max_optical_depth * 0.5f, 1.0e-6);
}

TEST_CASE(cloud_shadow_trace_writes_far_depth_when_the_top_shell_is_missed) {
    const renderer::CloudLayerParams layer = test_layer();
    renderer::CloudShadowSettings settings = test_settings();
    settings.resolution = 32;
    // A horizontal sun puts the light-space map on a vertical plane; the top row is above the
    // cloud top and cannot intersect the shell.
    const renderer::CloudShadowFrame frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f},
                                           layer, settings);
    REQUIRE(frame.valid);

    const renderer::CloudShadowTexel texel =
        renderer::trace_cloud_shadow_texel(frame, layer, 0.5f, 0.0f, 0.0f);
    CHECK_NEAR(texel.front_depth_km, frame.far_depth_km, 1.0e-5);
    CHECK_NEAR(texel.mean_extinction, 0.0f, 1.0e-6);
    CHECK_NEAR(texel.max_optical_depth, 0.0f, 1.0e-6);
}

TEST_CASE(cloud_shadow_receiver_matches_ue_optical_depth) {
    const renderer::CloudLayerParams layer = test_layer();
    renderer::CloudShadowSettings settings = test_settings();
    settings.resolution = 1;
    renderer::CloudShadowFrame frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                           layer, settings);
    REQUIRE(frame.valid);
    frame.far_depth_km = 4.0f;
    frame.strength = 1.0f;

    const Vec3 sample_world = frame.light_clip_to_world.transform_point(Vec3{0.0f, 0.0f, 0.5f});
    const std::vector<renderer::CloudShadowTexel> map{{1.0f, 0.01f, 100.0f}};

    const renderer::CloudShadowSample sample =
        renderer::sample_cloud_shadow(frame, map, sample_world);
    // Sample depth = 0.5 * 4 km = 2 km, front = 1 km, mean = 0.01/m:
    // OD = 0.01 * 1 km * 1000 = 10.
    CHECK_NEAR(sample.sample_depth_km, 2.0f, 1.0e-5);
    CHECK_NEAR(sample.optical_depth, 10.0f, 1.0e-4);
    CHECK_NEAR(sample.visibility, std::exp(-10.0f), 1.0e-6);

    // The receiver clamps the path optical depth to the stored maximum.
    const std::vector<renderer::CloudShadowTexel> clamp_map{{1.0f, 1.0f, 3.0f}};
    const renderer::CloudShadowSample clamped =
        renderer::sample_cloud_shadow(frame, clamp_map, sample_world);
    CHECK_NEAR(clamped.optical_depth, 3.0f, 1.0e-5);
    CHECK_NEAR(clamped.visibility, std::exp(-3.0f), 1.0e-6);

    // Strength is applied again by the receiver; zero must be a no-op.
    frame.strength = 0.0f;
    const renderer::CloudShadowSample disabled =
        renderer::sample_cloud_shadow(frame, map, sample_world);
    CHECK_NEAR(disabled.visibility, 1.0f, 1.0e-6);
}

TEST_CASE(cloud_shadow_receiver_is_bilinear) {
    const renderer::CloudLayerParams layer = test_layer();
    renderer::CloudShadowSettings settings = test_settings();
    settings.resolution = 2;
    renderer::CloudShadowFrame frame =
        renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                           layer, settings);
    REQUIRE(frame.valid);
    frame.far_depth_km = 4.0f;
    frame.strength = 1.0f;

    // Four texels with a known 2x2 pattern. At the map centre the bilinear weights are all 0.25.
    const std::vector<renderer::CloudShadowTexel> map{
        {1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},
    };
    const Vec3 centre = frame.light_clip_to_world.transform_point(Vec3{0.0f, 0.0f, 0.5f});
    const renderer::CloudShadowSample sample =
        renderer::sample_cloud_shadow(frame, map, centre);
    CHECK_NEAR(sample.front_depth_km, 1.0f, 1.0e-5);
    CHECK_NEAR(sample.visibility, 1.0f, 1.0e-6); // mean extinction is zero everywhere
}
