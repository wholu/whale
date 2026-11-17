#include "whale/renderer/CloudSkyAO.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

namespace {

renderer::CloudLayerParams sky_ao_layer() {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = 1.5f;
    layer.layer_height_km = 4.0f;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.0f;
    return layer;
}

renderer::CloudSkyAOSettings sky_ao_settings() {
    renderer::CloudSkyAOSettings settings;
    settings.enabled = true;
    settings.extent_km = 8.0f;
    settings.strength = 1.0f;
    settings.aperture_scale = 0.05f;
    settings.resolution = 16;
    settings.snap_km = 0.0f;
    settings.trace_sample_count = 10.0f;
    return settings;
}

std::vector<renderer::CloudShadowTexel> uniform_map(u32 resolution,
                                                    const renderer::CloudShadowTexel& texel) {
    return std::vector<renderer::CloudShadowTexel>(static_cast<usize>(resolution) * resolution,
                                                   texel);
}

} // namespace

TEST_CASE(cloud_sky_ao_resolution_matches_ue_scale_and_cap) {
 // VolumetricCloudRendering.cpp:458-464: int(512 * resolution scale), clamped to the max
 // resolution cvar.
    CHECK(renderer::cloud_sky_ao_resolution(1.0f) == 512u);
    CHECK(renderer::cloud_sky_ao_resolution(0.5f) == 256u);
    CHECK(renderer::cloud_sky_ao_resolution(8.0f) == 2048u);
    CHECK(renderer::cloud_sky_ao_resolution(8.0f, 1024u) == 1024u);
    CHECK(renderer::cloud_sky_ao_resolution(0.0f) == 0u);
    CHECK(renderer::cloud_sky_ao_resolution(-1.0f) == 0u);
    CHECK(renderer::cloud_sky_ao_resolution(1.0f, 0u) == 0u);
}

TEST_CASE(cloud_sky_ao_frame_is_ground_anchored_and_reaches_the_shell) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    const renderer::CloudSkyAOSettings settings = sky_ao_settings();
    const renderer::CloudShadowFrame frame = renderer::build_cloud_sky_ao_frame(
        Vec3{0.0f, 1000.0f, 0.0f}, layer, settings);

    REQUIRE(frame.valid);
 // The look-at point is the planet surface under the camera, not under the sun.
    CHECK_NEAR(frame.look_at_m.x, 0.0f, 1.0e-3);
    CHECK_NEAR(frame.look_at_m.y, 0.0f, 1.0e-3);
    CHECK_NEAR(frame.look_at_m.z, 0.0f, 1.0e-3);
 // The trace points at the planet centre, so the light plane sits above the clouds.
    CHECK_NEAR(frame.light_direction.x, 0.0f, 1.0e-5);
    CHECK_NEAR(frame.light_direction.y, -1.0f, 1.0e-5);
    CHECK_NEAR(frame.light_direction.z, 0.0f, 1.0e-5);
 // Far plane = 2 * (bottom + height) * 1000 + snap.
    CHECK_NEAR(frame.far_depth_km, 11.0f, 1.0e-5);
    CHECK_NEAR(frame.light_position_m.y, 5500.0f, 1.0e-2);
    CHECK_NEAR(frame.sample_count, 10.0f, 1.0e-5);
    CHECK(frame.resolution == 16u);
    CHECK(frame.valid);

 // The look-at point is centred in the map and halfway through the depth range.
    const Vec4 clip = frame.world_to_light_clip * Vec4(frame.look_at_m, 1.0f);
    REQUIRE(std::fabs(clip.w) > 1.0e-6f);
    CHECK_NEAR(clip.x / clip.w, 0.0f, 1.0e-5);
    CHECK_NEAR(clip.y / clip.w, 0.0f, 1.0e-5);
    CHECK_NEAR(clip.z / clip.w, 0.5f, 1.0e-5);
}

TEST_CASE(cloud_sky_ao_frame_snaps_the_map_origin_to_the_world_grid) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.snap_km = 20.0f;
    settings.extent_km = 150.0f;
    settings.resolution = 512;

 // A 20 km offset on a 6360 km planet puts the un-snapped surface point at ~19.9968 km.
    const renderer::CloudShadowFrame frame =
        renderer::build_cloud_sky_ao_frame(Vec3{20000.0f, 1000.0f, 0.0f}, layer, settings);
    REQUIRE(frame.valid);
 // VolumetricCloudRendering.cpp:1833-1836: floor((v + 0.5 * grid) / grid) * grid.
    CHECK_NEAR(frame.look_at_m.x, 20000.0f, 1.0e-2);
    CHECK_NEAR(frame.look_at_m.z, 0.0f, 1.0e-3);
 // Far plane includes the snap offset: 2 * (5.5 km + 20 km).
    CHECK_NEAR(frame.far_depth_km, 51.0f, 1.0e-5);
}

TEST_CASE(cloud_sky_ao_frame_rejects_invalid_inputs) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.resolution = 0;
    CHECK(!renderer::build_cloud_sky_ao_frame(Vec3{0.0f, 1000.0f, 0.0f}, layer, settings).valid);

    settings = sky_ao_settings();
    settings.extent_km = 0.0f;
    CHECK(!renderer::build_cloud_sky_ao_frame(Vec3{0.0f, 1000.0f, 0.0f}, layer, settings).valid);
}

TEST_CASE(cloud_sky_ao_hemisphere_samples_cover_the_zenith_to_horizon_arc) {
    const Vec3 zenith = renderer::uniform_sample_hemisphere(0.0f, 1.0f);
    CHECK_NEAR(zenith.x, 0.0f, 1.0e-5);
    CHECK_NEAR(zenith.y, 0.0f, 1.0e-5);
    CHECK_NEAR(zenith.z, 1.0f, 1.0e-5);

    const Vec3 sample = renderer::uniform_sample_hemisphere(0.25f, 0.36f);
    CHECK_NEAR(length(sample), 1.0f, 1.0e-5);
    CHECK_NEAR(sample.z, 0.36f, 1.0e-5);
    CHECK(sample.z > 0.0f);
}

TEST_CASE(cloud_sky_ao_filter_constants_match_the_aperture_mapping) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.resolution = 32;
    settings.extent_km = 150.0f;
    settings.aperture_scale = 0.05f;

    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);
    CHECK(constants.resolution == 32u);
    CHECK_NEAR(constants.extent_km, 150.0f, 1.0e-6);
    CHECK_NEAR(constants.layer_start_height_km, 1.5f, 1.0e-6);
 // VolumetricCloud.usf:2044: zeta_v = (1 - aperture) + aperture * v.
    CHECK_NEAR(constants.aperture_scale_mul, 0.05f, 1.0e-6);
    CHECK_NEAR(constants.aperture_scale_add, 0.95f, 1.0e-6);

 // The aperture is clamped so a negative option cannot invert the hemisphere.
    settings.aperture_scale = -2.0f;
    const renderer::CloudSkyAOFilterConstants clamped =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);
    CHECK_NEAR(clamped.aperture_scale_mul, 0.0f, 1.0e-6);
    CHECK_NEAR(clamped.aperture_scale_add, 1.0f, 1.0e-6);
}

TEST_CASE(cloud_sky_ao_filter_keeps_a_uniform_map_unchanged) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.resolution = 4;
    settings.aperture_scale = 1.0f;
    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);

    const renderer::CloudShadowTexel texel{1.25f, 0.5f, 2.0f};
    const std::vector<renderer::CloudShadowTexel> source = uniform_map(4, texel);
    const std::vector<renderer::CloudShadowTexel> filtered =
        renderer::filter_cloud_sky_ao(source, 4, constants);

    REQUIRE(filtered.size() == 16);
    for (const renderer::CloudShadowTexel& value : filtered) {
        CHECK_NEAR(value.front_depth_km, 1.25f, 1.0e-6);
        CHECK_NEAR(value.mean_extinction, 0.5f, 1.0e-6);
 // The optical depth is rebuilt from the average transmittance:
 // -log(mean(exp(-2))) = 2.
        CHECK_NEAR(value.max_optical_depth, 2.0f, 1.0e-5);
    }
}

TEST_CASE(cloud_sky_ao_filter_saturates_a_fully_opaque_hemisphere) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    const renderer::CloudSkyAOSettings settings = sky_ao_settings();
    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);

    const renderer::CloudShadowTexel opaque{
        0.0f, 1.0f, std::numeric_limits<f32>::infinity()};
    const std::vector<renderer::CloudShadowTexel> source = uniform_map(16, opaque);
    const std::vector<renderer::CloudShadowTexel> filtered =
        renderer::filter_cloud_sky_ao(source, 16, constants);

    REQUIRE(filtered.size() == 256);
    for (const renderer::CloudShadowTexel& value : filtered) {
 // VolumetricCloud.usf:2062-2063: exp(-inf) sums to zero, so the reference stores 100 rather than
 // taking -log(0).
        CHECK_NEAR(value.max_optical_depth, 100.0f, 1.0e-6);
    }
}

TEST_CASE(cloud_sky_ao_filter_gathers_neighbouring_occluders) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    const renderer::CloudSkyAOSettings settings = sky_ao_settings();
    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);

 // One opaque texel in an otherwise clear 4x4 map. The default 0.05 aperture samples a narrow
 // cone around the zenith, so neighbouring output texels still gather this occluder but the
 // map itself is not blurred into a full-screen constant.
    std::vector<renderer::CloudShadowTexel> source = uniform_map(4, {0.0f, 0.0f, 0.0f});
    source[2 * 4 + 2] = {1.0f, 1.0f, 50.0f};
    const std::vector<renderer::CloudShadowTexel> filtered =
        renderer::filter_cloud_sky_ao(source, 4, constants);

    REQUIRE(filtered.size() == 16);
    const renderer::CloudShadowTexel& centre = filtered[2 * 4 + 2];
    CHECK(centre.mean_extinction > 0.0f);
    CHECK(centre.max_optical_depth > 10.0f);
 // Bilinear fetches at the texel centre still blend the neighbouring clear texels for the
 // larger horizon offsets, so the averaged depth lies strictly between clear (0) and opaque
 // (1) rather than being exactly 1.
    CHECK(centre.front_depth_km > 0.5f);
    CHECK(centre.front_depth_km <= 1.0f);
}

TEST_CASE(cloud_sky_ao_filter_rejects_invalid_inputs) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.aperture_scale = 1.0f;
    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(layer, settings);
    const std::vector<renderer::CloudShadowTexel> source = uniform_map(16, {0.0f, 0.0f, 0.0f});

    CHECK(renderer::filter_cloud_sky_ao(source, 0, constants).empty());
    CHECK(renderer::filter_cloud_sky_ao({}, 16, constants).empty());

    renderer::CloudSkyAOFilterConstants no_extent = constants;
    no_extent.extent_km = 0.0f;
    CHECK(renderer::filter_cloud_sky_ao(source, 16, no_extent).empty());
}

TEST_CASE(cloud_sky_ao_receiver_matches_ue_optical_depth_without_strength_lerp) {
    const renderer::CloudLayerParams layer = sky_ao_layer();
    renderer::CloudSkyAOSettings settings = sky_ao_settings();
    settings.resolution = 1;
    renderer::CloudShadowFrame frame = renderer::build_cloud_sky_ao_frame(
        Vec3{0.0f, 1000.0f, 0.0f}, layer, settings);
    REQUIRE(frame.valid);
    frame.far_depth_km = 11.0f;

    const Vec3 sample_world = frame.light_clip_to_world.transform_point(Vec3{0.0f, 0.0f, 0.5f});
    const std::vector<renderer::CloudShadowTexel> map{{1.0f, 0.01f, 100.0f}};

    const renderer::CloudShadowSample sample =
        renderer::sample_cloud_sky_ao(frame, map, sample_world);
 // Sample depth = 0.5 * 11 km = 5.5 km, front = 1 km, mean = 0.01/m:
 // OD = 0.01 * 4.5 km * 1000 = 45.
    CHECK_NEAR(sample.sample_depth_km, 5.5f, 1.0e-5);
    CHECK_NEAR(sample.optical_depth, 45.0f, 1.0e-3);
    CHECK_NEAR(sample.visibility, std::exp(-45.0f), 1.0e-6);

 // Strength is baked into the trace (VolumetricCloud.usf:1950-1951); the SkyAO receiver has no
 // second strength lerp, so changing frame.strength must not change visibility.
    frame.strength = 0.0f;
    CHECK_NEAR(renderer::cloud_sky_ao_visibility(frame, map, sample_world),
               std::exp(-45.0f), 1.0e-6);

 // The path optical depth is clamped to the stored maximum.
    const std::vector<renderer::CloudShadowTexel> clamped_map{{1.0f, 1.0f, 3.0f}};
    const renderer::CloudShadowSample clamped =
        renderer::sample_cloud_sky_ao(frame, clamped_map, sample_world);
    CHECK_NEAR(clamped.optical_depth, 3.0f, 1.0e-5);
    CHECK_NEAR(clamped.visibility, std::exp(-3.0f), 1.0e-6);
}

TEST_CASE(cloud_sky_ao_disabled_path_is_full_visibility) {
    renderer::CloudShadowFrame invalid;
    const std::vector<renderer::CloudShadowTexel> map{{1.0f, 1.0f, 50.0f}};
    const renderer::CloudShadowSample disabled =
        renderer::sample_cloud_sky_ao(invalid, map, Vec3{0.0f, 0.0f, 0.0f});
    CHECK_NEAR(disabled.visibility, 1.0f, 0.0f);
    CHECK_NEAR(disabled.optical_depth, 0.0f, 0.0f);
    CHECK_NEAR(renderer::cloud_sky_ao_visibility(invalid, map, Vec3{}), 1.0f, 0.0f);

    const renderer::CloudLayerParams layer = sky_ao_layer();
    const renderer::CloudSkyAOSettings settings = sky_ao_settings();
    const renderer::CloudShadowFrame valid = renderer::build_cloud_sky_ao_frame(
        Vec3{0.0f, 1000.0f, 0.0f}, layer, settings);
    REQUIRE(valid.valid);
    CHECK_NEAR(renderer::cloud_sky_ao_visibility(valid, {}, Vec3{}), 1.0f, 0.0f);
}
