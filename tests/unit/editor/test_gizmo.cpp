#include "whale/editor/Gizmo.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "test_framework.h"

#include <cmath>
#include <optional>

using namespace whale;
using namespace whale::editor;

namespace {

constexpr f32 kTolerance = 1.0e-4f;

Mat4 test_view_projection() {
    const Mat4 view = Mat4::look_at_rh({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    const Mat4 projection = Mat4::perspective_rh_zo(radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
    return projection * view;
}

} // namespace

TEST_CASE(gizmo_project_and_unproject_roundtrip) {
    const Mat4 view_projection = test_view_projection();
    const Vec2 viewport{1600.0f, 900.0f};

    const std::optional<ScreenPoint> center = project_to_screen(view_projection, Vec3::zero(), viewport);
    REQUIRE(center.has_value());
    CHECK_NEAR(center->position.x, 800.0f, kTolerance);
    CHECK_NEAR(center->position.y, 450.0f, kTolerance);
    CHECK(center->depth > 0.0f);
    CHECK(center->depth < 1.0f);

    const std::optional<ScreenPoint> right =
        project_to_screen(view_projection, Vec3{1.0f, 0.0f, 0.0f}, viewport);
    REQUIRE(right.has_value());
    CHECK(right->position.x > center->position.x);
    CHECK_NEAR(right->position.y, center->position.y, kTolerance);

    const Ray ray = screen_ray(view_projection.inverse(), center->position, viewport);
    CHECK_NEAR(length(ray.direction), 1.0f, kTolerance);
    CHECK_NEAR(ray.direction.x, 0.0f, 0.01f);
    CHECK_NEAR(ray.direction.y, 0.0f, 0.01f);
    CHECK(ray.direction.z < -0.9f);
}

TEST_CASE(gizmo_closest_ray_axis) {
    // A ray that passes above the X axis and points down -Z.
    const Ray ray = make_ray({1.0f, 1.0f, 5.0f}, {0.0f, 0.0f, -1.0f});
    const RayAxisClosest closest = closest_ray_axis(ray, Vec3::zero(), Vec3::unit_x());
    CHECK_NEAR(closest.axis_t, 1.0f, kTolerance);
    CHECK_NEAR(closest.ray_t, 5.0f, kTolerance);
    CHECK_NEAR(closest.distance, 1.0f, kTolerance);
    CHECK_NEAR(closest.axis_point.x, 1.0f, kTolerance);
    CHECK_NEAR(closest.axis_point.y, 0.0f, kTolerance);

    // A parallel ray degrades to the axis origin instead of dividing by zero.
    const Ray parallel = make_ray({0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
    const RayAxisClosest degenerate = closest_ray_axis(parallel, Vec3::zero(), Vec3::unit_x());
    CHECK(degenerate.axis_t == 0.0f);
    CHECK_NEAR(degenerate.distance, 1.0f, kTolerance);
}

TEST_CASE(gizmo_ray_plane_and_axis_drag) {
    const Ray ray = make_ray({0.0f, 4.0f, 0.0f}, {0.0f, -1.0f, 0.0f});
    const std::optional<f32> t = intersect_ray_plane(ray, Vec3::zero(), Vec3::unit_y());
    REQUIRE(t.has_value());
    CHECK_NEAR(*t, 4.0f, kTolerance);
    const std::optional<Vec3> point = intersect_ray_plane_point(ray, Vec3::zero(), Vec3::unit_y());
    REQUIRE(point.has_value());
    CHECK_NEAR(point->x, 0.0f, kTolerance);
    CHECK_NEAR(point->y, 0.0f, kTolerance);

    // A parallel ray never reaches the plane.
    const Ray parallel = make_ray({0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
    CHECK(!intersect_ray_plane(parallel, Vec3::zero(), Vec3::unit_y()).has_value());

    // Axis translate: the axis parameter difference is the world delta on that axis.
    const f32 delta = axis_drag_delta(0.5f, 2.25f);
    CHECK_NEAR(delta, 1.75f, kTolerance);
    CHECK_NEAR(snap_round(delta, kTranslateSnapStep), 1.75f, kTolerance);
    CHECK_NEAR(snap_round(0.37f, kTranslateSnapStep), 0.25f, kTolerance);
    CHECK_NEAR(snap_round(0.63f, kTranslateSnapStep), 0.75f, kTolerance);
    CHECK_NEAR(snap_round(1.2f, 0.0f), 1.2f, kTolerance);
}

TEST_CASE(gizmo_plane_drag_uses_plane_basis) {
    // Drag on the XZ plane (normal +Y) from (1, 0, 1) to (3, 0, -2).
    const Vec3 start{1.0f, 0.0f, 1.0f};
    const Vec3 end{3.0f, 0.0f, -2.0f};
    const Vec3 delta = end - start;
    const f32 u = dot(delta, Vec3::unit_x());
    const f32 v = dot(delta, Vec3::unit_z());
    CHECK_NEAR(u, 2.0f, kTolerance);
    CHECK_NEAR(v, -3.0f, kTolerance);
    CHECK_NEAR(dot(delta, Vec3::unit_y()), 0.0f, kTolerance);

    const Vec3 snapped{snap_round(u, kTranslateSnapStep), 0.0f,
                       snap_round(v, kTranslateSnapStep)};
    CHECK_NEAR(snapped.x, 2.0f, kTolerance);
    CHECK_NEAR(snapped.z, -3.0f, kTolerance);
}

TEST_CASE(gizmo_rotation_delta_and_snapping) {
    const Quat delta = rotation_delta(Vec3::unit_y(), radians(90.0f));
    const Vec3 rotated = delta.rotate(Vec3::unit_x());
    CHECK_NEAR(rotated.x, 0.0f, 1.0e-3f);
    CHECK_NEAR(rotated.y, 0.0f, 1.0e-3f);
    CHECK_NEAR(rotated.z, -1.0f, 1.0e-3f);
    CHECK_NEAR(delta.length(), 1.0f, kTolerance);

    // Signed angle wraps to (-pi, pi], so a drag past the seam stays continuous.
    CHECK_NEAR(degrees(signed_angle({1.0f, 0.0f}, {0.0f, 1.0f})), 90.0f, 0.01f);
    CHECK_NEAR(degrees(signed_angle({0.0f, 1.0f}, {1.0f, 0.0f})), -90.0f, 0.01f);
    CHECK_NEAR(snap_round(37.0f, kRotateSnapDegrees), 30.0f, kTolerance);
    CHECK_NEAR(snap_round(38.0f, kRotateSnapDegrees), 45.0f, kTolerance);
}

TEST_CASE(gizmo_scale_delta_and_snapping) {
    CHECK_NEAR(scale_drag_factor(0.0f, 2.0f, 2.0f), 2.0f, kTolerance);
    CHECK_NEAR(scale_drag_factor(0.5f, 0.5f, 2.0f), 1.0f, kTolerance);
    CHECK_NEAR(scale_drag_factor(0.0f, -2.0f, 2.0f), 0.0f, kTolerance);
    CHECK_NEAR(scale_drag_factor(0.0f, 1.0f, 0.0f), 1.0f, kTolerance);

    const f32 snapped = std::max(kMinScale, snap_round(1.26f, kScaleSnapStep));
    CHECK_NEAR(snapped, 1.3f, kTolerance);
    CHECK(std::max(kMinScale, snap_round(0.01f, kScaleSnapStep)) >= kMinScale);
}

TEST_CASE(gizmo_screen_constant_size) {
    const Vec3 camera_position{0.0f, 0.0f, 0.0f};
    const f32 fov = radians(60.0f);
    const f32 near_scale =
        screen_constant_scale({0.0f, 0.0f, -10.0f}, camera_position, fov, 720.0f, 100.0f);
    const f32 far_scale =
        screen_constant_scale({0.0f, 0.0f, -20.0f}, camera_position, fov, 720.0f, 100.0f);
    CHECK_NEAR(far_scale, near_scale * 2.0f, 1.0e-3f);

    const f32 pixels = screen_constant_scale({0.0f, 0.0f, -10.0f}, camera_position, fov, 720.0f,
                                             kGizmoScreenPixels);
    CHECK_NEAR(pixels / near_scale, kGizmoScreenPixels / 100.0f, kTolerance);

    // At 10 m with a 60 degree vertical FOV and a 720 px target, one pixel is ~1.6 cm
    // and the 110 px gizmo is ~1.76 m long.
    CHECK_NEAR(world_per_pixel({0.0f, 0.0f, -10.0f}, camera_position, fov, 720.0f), 0.016037f,
               1.0e-4f);
}

TEST_CASE(gizmo_pick_distances) {
    CHECK_NEAR(point_segment_distance({0.0f, 5.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}), 5.0f, kTolerance);
    CHECK_NEAR(point_segment_distance({-3.0f, 0.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}), 3.0f, kTolerance);
    CHECK_NEAR(point_segment_distance({13.0f, 4.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}), 5.0f, kTolerance);
    CHECK_NEAR(point_circle_distance({0.0f, 100.0f}, {0.0f, 0.0f}, 90.0f), 10.0f, kTolerance);
}
