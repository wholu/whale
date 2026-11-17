#include "whale/math/ShadowCascade.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;

namespace {

ShadowCameraView test_camera() {
    ShadowCameraView camera;
    camera.position = {0.0f, 3.0f, 10.0f};
    camera.forward = normalize(Vec3{0.0f, -0.2f, -1.0f});
    camera.right = normalize(cross(camera.forward, Vec3::unit_y()));
    camera.up = cross(camera.right, camera.forward);
    camera.tan_half_fov_y = std::tan(radians(55.0f) * 0.5f);
    camera.aspect = 16.0f / 9.0f;
    camera.near_plane = 0.1f;
    camera.far_plane = 200.0f;
    return camera;
}

void corners_for(const ShadowCameraView& camera, f32 near_plane, f32 far_plane, Vec3 (&corners)[8]) {
    const Vec3 forward = normalize(camera.forward);
    const Vec3 right = normalize(camera.right);
    const Vec3 up = normalize(camera.up);
    usize index = 0;
    for (const f32 distance : {near_plane, far_plane}) {
        const f32 half_h = distance * camera.tan_half_fov_y;
        const f32 half_w = half_h * camera.aspect;
        const Vec3 center = camera.position + forward * distance;
        corners[index++] = center - right * half_w - up * half_h;
        corners[index++] = center + right * half_w - up * half_h;
        corners[index++] = center - right * half_w + up * half_h;
        corners[index++] = center + right * half_w + up * half_h;
    }
}

} // namespace

TEST_CASE(shadow_splits_increase_and_reach_far) {
    ShadowSettings settings;
    settings.cascade_count = 4;
    settings.max_distance = 120.0f;
    const std::vector<f32> splits = compute_cascade_splits(settings, 0.1f, 200.0f);
    REQUIRE(splits.size() == 5);
    CHECK_NEAR(splits.front(), 0.1f, 1.0e-5f);
    CHECK_NEAR(splits.back(), 120.0f, 1.0e-4f);
    for (usize index = 1; index < splits.size(); ++index) {
        CHECK(splits[index] > splits[index - 1]);
    }

    // The clamp to the camera far plane is honoured.
    const std::vector<f32> near_splits = compute_cascade_splits(settings, 0.1f, 40.0f);
    CHECK_NEAR(near_splits.back(), 40.0f, 1.0e-4f);

    // Degenerate camera ranges still produce a usable monotonic set.
    const std::vector<f32> tiny = compute_cascade_splits(settings, 2.0f, 2.0f);
    REQUIRE(tiny.size() == 5);
    CHECK(tiny.back() > tiny.front());
}

TEST_CASE(shadow_sphere_contains_cascade_corners) {
    const ShadowCameraView camera = test_camera();
    const Vec3 light = normalize(Vec3{0.35f, -0.8f, -0.45f});
    ShadowSettings settings;
    settings.cascade_count = 4;
    const std::vector<ShadowCascade> cascades = build_shadow_cascades(camera, light, settings);
    REQUIRE(cascades.size() == 4);

    for (usize index = 0; index < cascades.size(); ++index) {
        Vec3 corners[8];
        corners_for(camera, cascades[index].split_near, cascades[index].split_far, corners);
        for (const Vec3& corner : corners) {
            // The fitted sphere encloses the split frustum; allow a texel of numerical slack.
            CHECK(length(corner - cascades[index].center) <=
                  cascades[index].radius + cascades[index].texel_world_size);
        }
        CHECK(cascades[index].radius >= 1.0f);
        CHECK(cascades[index].depth_range > 0.0f);
    }
}

TEST_CASE(shadow_snapping_is_stable_within_a_texel) {
    ShadowCameraView camera = test_camera();
    const Vec3 light = normalize(Vec3{0.2f, -0.9f, -0.3f});
    ShadowSettings settings;
    settings.cascade_count = 3;

    const std::vector<ShadowCascade> reference = build_shadow_cascades(camera, light, settings);
    REQUIRE(reference.size() == 3);

    // Move the camera by a fraction of a texel in the cascade-0 light plane. The snapped light
    // origin, and therefore the light matrix, must not change.
    const f32 texel = reference[0].texel_world_size;
    camera.position += reference[0].view.transform_direction(Vec3{1.0f, 0.0f, 0.0f}) * texel * 0.2f;
    const std::vector<ShadowCascade> shifted = build_shadow_cascades(camera, light, settings);
    REQUIRE(shifted.size() == 3);

    for (usize index = 0; index < 3; ++index) {
        for (usize element = 0; element < 16; ++element) {
            CHECK_NEAR(reference[index].view_proj.m[element], shifted[index].view_proj.m[element],
                       static_cast<f32>(1.0e-4));
        }
    }
}

TEST_CASE(shadow_stable_up_is_perpendicular_and_consistent) {
    ShadowSettings settings;
    settings.cascade_count = 1;
    for (u32 latitude = 1; latitude < 90; latitude += 7) {
        for (u32 longitude = 0; longitude < 360; longitude += 23) {
            const f32 elevation = radians(45.0f + static_cast<f32>(latitude) * 0.5f);
            const f32 azimuth = radians(static_cast<f32>(longitude));
            const Vec3 direction{std::cos(elevation) * std::cos(azimuth), -std::sin(elevation),
                                 std::cos(elevation) * std::sin(azimuth)};
            const Vec3 up = stable_up(direction);
            CHECK(std::isfinite(up.x) && std::isfinite(up.y) && std::isfinite(up.z));
            CHECK_NEAR(length(up), 1.0f, 1.0e-4f);
            CHECK_NEAR(dot(up, normalize(direction)), 0.0f, 1.0e-4f);
            // Deterministic for identical input.
            const Vec3 again = stable_up(direction);
            CHECK_NEAR(dot(up, again), 1.0f, 1.0e-6f);
        }
    }

    // Straight down and straight up must not degenerate.
    const Vec3 down = stable_up(Vec3{0.0f, -1.0f, 0.0f});
    const Vec3 up = stable_up(Vec3{0.0f, 1.0f, 0.0f});
    CHECK_NEAR(length(down), 1.0f, 1.0e-4f);
    CHECK_NEAR(length(up), 1.0f, 1.0e-4f);
}

TEST_CASE(shadow_normal_offset_moves_reference_toward_light) {
    ShadowCameraView camera = test_camera();
    const Vec3 light = normalize(Vec3{0.0f, -1.0f, 0.0f});
    ShadowSettings settings;
    settings.cascade_count = 1;
    const std::vector<ShadowCascade> cascades = build_shadow_cascades(camera, light, settings);
    REQUIRE(cascades.size() == 1);

    const Vec3 point{0.0f, 0.0f, 8.0f};
    const Vec3 normal{0.0f, 1.0f, 0.0f};
    const Vec3 offset_point = point + normal * (cascades[0].texel_world_size * settings.normal_bias);
    CHECK(dot(offset_point - point, normal) > 0.0f);

    const f32 reference = (cascades[0].view_proj * Vec4(point, 1.0f)).z;
    const f32 offset_reference = (cascades[0].view_proj * Vec4(offset_point, 1.0f)).z;
    // The light travels down, so lifting the receiver along its normal moves it closer to the
    // light and decreases the [0, 1] non-reversed light-space depth.
    CHECK(offset_reference < reference);
}
