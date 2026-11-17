// CPU contract tests for planar reflections: plane math, the mirrored/oblique capture view,
// projective receiver lookup and the composite fades. No device is required.

#include "whale/renderer/PlanarReflection.h"
#include "test_framework.h"

#include <cmath>
#include <limits>

using namespace whale;
using namespace whale::renderer;

namespace {

constexpr f32 kTolerance = 1.0e-4f;

[[nodiscard]] f32 matrix_element(const Mat4& matrix, usize row, usize column) {
    return matrix.m[column * 4 + row];
}

void check_matrix_near_identity(const Mat4& matrix, f32 epsilon) {
    for (usize column = 0; column < 4; ++column) {
        for (usize row = 0; row < 4; ++row) {
            const f32 expected = row == column ? 1.0f : 0.0f;
            CHECK_NEAR(matrix_element(matrix, row, column), expected, epsilon);
        }
    }
}

[[nodiscard]] PlanarReflectionCamera make_camera(const Vec3& eye, const Vec3& target,
                                                 f32 aspect = 16.0f / 9.0f) {
    PlanarReflectionCamera camera;
    camera.position = eye;
    camera.view = Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    camera.projection = Mat4::perspective_rh_zo(60.0f * 3.14159265358979323846f / 180.0f, aspect,
                                                0.1f, 1000.0f);
    camera.forward = normalize(target - eye);
    camera.up = Vec3{0.0f, 1.0f, 0.0f};
    camera.near_plane = 0.1f;
    camera.far_plane = 1000.0f;
    return camera;
}

[[nodiscard]] PlanarReflectionProjection project_main(const PlanarReflectionCamera& camera,
                                                      const Vec3& world_position) {
    const Vec4 clip = camera.projection * camera.view * Vec4(world_position, 1.0f);
    PlanarReflectionProjection result;
    result.valid = clip.w > 1.0e-6f;
    if (!result.valid) {
        return result;
    }
    const f32 inverse_w = 1.0f / clip.w;
    result.uv = Vec2{clip.x * inverse_w * 0.5f + 0.5f, 0.5f - clip.y * inverse_w * 0.5f};
    result.depth = clip.z * inverse_w;
    return result;
}

} // namespace

TEST_CASE(planar_reflection_plane_from_point_normal_normalizes) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 2.0f, 0.0f}, Vec3{0.0f, 4.0f, 0.0f});
    REQUIRE(plane.valid());
    CHECK_NEAR(plane.normal.x, 0.0f, kTolerance);
    CHECK_NEAR(plane.normal.y, 1.0f, kTolerance);
    CHECK_NEAR(plane.normal.z, 0.0f, kTolerance);
    CHECK_NEAR(plane.distance, 2.0f, kTolerance);

    CHECK_NEAR(plane.signed_distance(Vec3{0.0f, 5.0f, 0.0f}), 3.0f, kTolerance);
    CHECK_NEAR(plane.signed_distance(Vec3{0.0f, -1.0f, 0.0f}), -3.0f, kTolerance);

    const Vec3 reflected = plane.reflect_point(Vec3{1.0f, 5.0f, 3.0f});
    CHECK_NEAR(reflected.x, 1.0f, kTolerance);
    CHECK_NEAR(reflected.y, -1.0f, kTolerance);
    CHECK_NEAR(reflected.z, 3.0f, kTolerance);

    const Vec3 direction = plane.reflect_direction(Vec3{0.0f, 1.0f, -1.0f});
    CHECK_NEAR(direction.x, 0.0f, kTolerance);
    CHECK_NEAR(direction.y, -1.0f, kTolerance);
    CHECK_NEAR(direction.z, -1.0f, kTolerance);
}

TEST_CASE(planar_reflection_plane_rejects_degenerate_state) {
    ReflectionPlane plane;
    plane.normal = Vec3{0.0f, 0.0f, 0.0f};
    CHECK(!plane.valid());

    plane.normal = Vec3{0.0f, 2.0f, 0.0f};
    CHECK(!plane.valid());

    plane.normal = Vec3{0.0f, 1.0f, 0.0f};
    plane.distance = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!plane.valid());
}

TEST_CASE(planar_reflection_mirror_matrix_is_an_involution) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 2.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 mirror = plane.mirror_matrix();
    check_matrix_near_identity(mirror * mirror, 1.0e-5f);

    const Vec3 mirrored = (mirror * Vec4(Vec3{1.0f, 0.0f, -3.0f}, 1.0f)).xyz();
    CHECK_NEAR(mirrored.x, 1.0f, kTolerance);
    CHECK_NEAR(mirrored.y, 4.0f, kTolerance);
    CHECK_NEAR(mirrored.z, -3.0f, kTolerance);

    // The tilted plane also mirrors about its own normal.
    const ReflectionPlane tilted =
        ReflectionPlane::from_point_normal(Vec3{1.0f, 1.0f, 0.0f}, Vec3{1.0f, 1.0f, 0.0f});
    check_matrix_near_identity(tilted.mirror_matrix() * tilted.mirror_matrix(), 1.0e-5f);
}

TEST_CASE(planar_reflection_view_rejects_camera_on_or_below_plane) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionCamera on_plane =
        make_camera(Vec3{0.0f, 0.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});
    const PlanarReflectionCamera below_plane =
        make_camera(Vec3{0.0f, -2.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});
    const PlanarReflectionCamera above_plane =
        make_camera(Vec3{0.0f, 3.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});

    CHECK(!build_planar_reflection_view(on_plane, plane).valid);
    CHECK(!build_planar_reflection_view(below_plane, plane).valid);
    CHECK(build_planar_reflection_view(above_plane, plane).valid);

    ReflectionPlane degenerate;
    degenerate.normal = Vec3{0.0f, 0.0f, 0.0f};
    CHECK(!build_planar_reflection_view(above_plane, degenerate).valid);

    PlanarReflectionCamera bad_clip = above_plane;
    bad_clip.near_plane = 0.0f;
    CHECK(!build_planar_reflection_view(bad_clip, plane).valid);
}

TEST_CASE(planar_reflection_view_mirrors_the_camera) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionCamera camera =
        make_camera(Vec3{0.0f, 3.0f, 10.0f}, Vec3{0.0f, 3.0f, 0.0f});
    const PlanarReflectionView view = build_planar_reflection_view(camera, plane);
    REQUIRE(view.valid);

    CHECK_NEAR(view.position.x, 0.0f, kTolerance);
    CHECK_NEAR(view.position.y, -3.0f, kTolerance);
    CHECK_NEAR(view.position.z, 10.0f, kTolerance);
    CHECK(view.oblique_clip);

    // A horizontal forward vector is unchanged; the mirrored up vector flips.
    CHECK_NEAR(view.forward.x, 0.0f, kTolerance);
    CHECK_NEAR(view.forward.y, 0.0f, kTolerance);
    CHECK_NEAR(view.forward.z, -1.0f, kTolerance);
    CHECK_NEAR(view.up.x, 0.0f, kTolerance);
    CHECK_NEAR(view.up.y, -1.0f, kTolerance);
    CHECK_NEAR(view.up.z, 0.0f, kTolerance);

    CHECK_NEAR(length(view.up), 1.0f, kTolerance);
    CHECK(plane.signed_distance(view.position) < 0.0f);
    check_matrix_near_identity(view.projection.inverse() * view.projection, 1.0e-5f);
}

TEST_CASE(planar_reflection_on_plane_uv_matches_the_main_view) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionCamera camera =
        make_camera(Vec3{0.0f, 3.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});
    const PlanarReflectionView view = build_planar_reflection_view(camera, plane);
    REQUIRE(view.valid);

    const Vec3 on_plane{0.0f, 0.0f, 0.0f};
    const PlanarReflectionProjection main_projection = project_main(camera, on_plane);
    const PlanarReflectionProjection reflection_projection =
        project_into_reflection(view, on_plane);
    REQUIRE(main_projection.valid);
    REQUIRE(reflection_projection.valid);

    CHECK_NEAR(reflection_projection.uv.x, main_projection.uv.x, kTolerance);
    CHECK_NEAR(reflection_projection.uv.y, main_projection.uv.y, kTolerance);
    // The oblique row replaces the near plane with the mirror plane.
    CHECK_NEAR(reflection_projection.depth, 0.0f, 1.0e-3f);

    // A different on-plane point keeps the same screen position too.
    const Vec3 off_center{2.0f, 0.0f, 1.0f};
    const PlanarReflectionProjection main_off = project_main(camera, off_center);
    const PlanarReflectionProjection reflection_off =
        project_into_reflection(view, off_center);
    REQUIRE(main_off.valid);
    REQUIRE(reflection_off.valid);
    CHECK_NEAR(reflection_off.uv.x, main_off.uv.x, kTolerance);
    CHECK_NEAR(reflection_off.uv.y, main_off.uv.y, kTolerance);
}

TEST_CASE(planar_reflection_oblique_clip_keeps_the_scene_side) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionCamera camera =
        make_camera(Vec3{0.0f, 3.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});
    const PlanarReflectionView view = build_planar_reflection_view(camera, plane);
    REQUIRE(view.valid);

    const PlanarReflectionProjection above = project_into_reflection(view, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionProjection below = project_into_reflection(view, Vec3{0.0f, -1.0f, 0.0f});

    REQUIRE(above.valid);
    REQUIRE(below.valid);
    CHECK(above.depth > 0.0f);
    CHECK(above.depth <= 1.0f);
    CHECK(below.depth < 0.0f);
}

TEST_CASE(planar_reflection_project_rejects_invalid_views_and_points_behind_the_camera) {
    PlanarReflectionView invalid;
    CHECK(!project_into_reflection(invalid, Vec3{0.0f, 0.0f, 0.0f}).valid);

    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const PlanarReflectionCamera camera =
        make_camera(Vec3{0.0f, 3.0f, 10.0f}, Vec3{0.0f, 0.0f, 0.0f});
    const PlanarReflectionView view = build_planar_reflection_view(camera, plane);
    REQUIRE(view.valid);

    // Far behind the mirrored camera along its forward axis.
    const PlanarReflectionProjection behind =
        project_into_reflection(view, Vec3{0.0f, -3.0f, 30.0f});
    CHECK(!behind.valid);
}

TEST_CASE(planar_reflection_fade_combines_distance_extent_angle_and_roughness) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});

    PlanarReflectionFadeSettings settings;
    settings.distance_start = 0.0f;
    settings.distance_end = 10.0f;
    settings.origin = Vec3{0.0f, 0.0f, 0.0f};
    settings.axis_x = Vec3{1.0f, 0.0f, 0.0f};
    settings.axis_y = Vec3{0.0f, 0.0f, 1.0f};
    settings.extent_x = 10.0f;
    settings.extent_y = 10.0f;
    settings.angle_start_degrees = 0.1f;
    settings.angle_end_degrees = 89.9f;
    settings.roughness_start = 0.2f;
    settings.roughness_rate = 10.0f;

    const Vec3 up_normal{0.0f, 1.0f, 0.0f};
    const PlanarReflectionFade center =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 0.0f, 0.0f}, up_normal, 0.2f, settings);
    CHECK_NEAR(center.distance, 1.0f, kTolerance);
    CHECK_NEAR(center.extent, 1.0f, kTolerance);
    CHECK_NEAR(center.angle, 1.0f, kTolerance);
    CHECK_NEAR(center.roughness, 1.0f, kTolerance);
    CHECK_NEAR(center.weight, 1.0f, kTolerance);

    const PlanarReflectionFade offset =
        evaluate_planar_reflection_fade(plane, Vec3{5.0f, 0.0f, 0.0f}, up_normal, 0.2f, settings);
    CHECK_NEAR(offset.extent, 0.5f, kTolerance);
    CHECK_NEAR(offset.weight, 0.5f, kTolerance);

    const PlanarReflectionFade outside =
        evaluate_planar_reflection_fade(plane, Vec3{60.0f, 0.0f, 0.0f}, up_normal, 0.2f, settings);
    CHECK_NEAR(outside.extent, 0.0f, kTolerance);
    CHECK_NEAR(outside.weight, 0.0f, kTolerance);

    const PlanarReflectionFade too_far =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 20.0f, 0.0f}, up_normal, 0.2f, settings);
    CHECK_NEAR(too_far.distance, 0.0f, kTolerance);
    CHECK_NEAR(too_far.weight, 0.0f, kTolerance);

    const PlanarReflectionFade facing_away = evaluate_planar_reflection_fade(
        plane, Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 0.2f, settings);
    CHECK_NEAR(facing_away.angle, 0.0f, kTolerance);
    CHECK_NEAR(facing_away.weight, 0.0f, kTolerance);

    const PlanarReflectionFade rough =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 0.0f, 0.0f}, up_normal, 0.3f, settings);
    CHECK_NEAR(rough.roughness, 0.0f, kTolerance);
    CHECK_NEAR(rough.weight, 0.0f, kTolerance);

    const PlanarReflectionFade smooth =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 0.0f, 0.0f}, up_normal, 0.1f, settings);
    CHECK_NEAR(smooth.roughness, 1.0f, kTolerance);
    CHECK_NEAR(smooth.weight, 1.0f, kTolerance);
}

TEST_CASE(planar_reflection_fade_uses_the_configured_distance_window) {
    const ReflectionPlane plane =
        ReflectionPlane::from_point_normal(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    PlanarReflectionFadeSettings settings;
    settings.distance_start = 2.0f;
    settings.distance_end = 6.0f;
    settings.extent_x = 1000.0f;
    settings.extent_y = 1000.0f;
    settings.angle_start_degrees = 0.1f;
    settings.angle_end_degrees = 89.9f;

    const Vec3 normal{0.0f, 1.0f, 0.0f};
    const PlanarReflectionFade at_start =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 2.0f, 0.0f}, normal, 0.2f, settings);
    const PlanarReflectionFade at_middle =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 4.0f, 0.0f}, normal, 0.2f, settings);
    const PlanarReflectionFade at_end =
        evaluate_planar_reflection_fade(plane, Vec3{0.0f, 6.0f, 0.0f}, normal, 0.2f, settings);

    CHECK_NEAR(at_start.distance, 1.0f, kTolerance);
    CHECK_NEAR(at_middle.distance, 0.5f, kTolerance);
    CHECK_NEAR(at_end.distance, 0.0f, kTolerance);
    CHECK(at_start.weight > at_middle.weight);
    CHECK(at_middle.weight > at_end.weight);
}
