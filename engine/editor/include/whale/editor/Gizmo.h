#pragma once

// M13 transform gizmo. The math below is pure (no ImGui, no GPU) so unit tests can
// exercise axis/plane drags, rotation deltas, scale deltas and snapping. The
// interactive Gizmo class adds screen-space hit testing and an ImGui draw list; its
// implementation lives in Gizmo.cpp inside whale_editor_app.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Transform.h"
#include "whale/math/Vec.h"
#include "whale/scene/Entity.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace whale {
class Scene;
class Registry;
namespace renderer {
class Camera;
}
} // namespace whale

struct ImDrawList;

namespace whale::editor {

class UndoStack;

// A world-space ray. screen_ray() builds one from the inverse view-projection; the
// same type is shared by the gizmo and the picking code.
struct Ray {
    Vec3 origin{};
    Vec3 direction{0.0f, 0.0f, -1.0f};
};

[[nodiscard]] inline Ray make_ray(const Vec3& origin, const Vec3& direction) {
    return Ray{origin, normalize(direction)};
}

enum class GizmoMode : u8 { Translate, Rotate, Scale };
enum class GizmoSpace : u8 { World, Local };

enum class GizmoHandle : u8 {
    None,
    AxisX,
    AxisY,
    AxisZ,
    PlaneXY,
    PlaneYZ,
    PlaneXZ,
    Uniform,
};

// Screen-constant sizing: the gizmo is 110 logical pixels long at any distance.
// Pick tolerance is expressed in pixels, not world units, so distant handles stay
// clickable. Snapping matches the values exposed by the viewport toolbar.
inline constexpr f32 kGizmoScreenPixels = 110.0f;
inline constexpr f32 kGizmoPickPixels = 9.0f;
inline constexpr f32 kTranslateSnapStep = 0.25f;
inline constexpr f32 kRotateSnapDegrees = 15.0f;
inline constexpr f32 kScaleSnapStep = 0.1f;
inline constexpr f32 kMinScale = 0.01f;
inline constexpr u32 kRotateRingSegments = 48;

struct ScreenPoint {
    Vec2 position{};
    f32 depth = 0.0f;
};

struct ScreenSegment {
    Vec2 a{};
    Vec2 b{};
};

// Projects a world point into viewport-local pixels (origin top-left, y down).
// Returns nullopt behind the camera or outside the [0, 1] depth range.
[[nodiscard]] inline std::optional<ScreenPoint> project_to_screen(const Mat4& view_projection,
                                                                 const Vec3& world,
                                                                 const Vec2& viewport_size) {
    if (viewport_size.x <= 0.0f || viewport_size.y <= 0.0f) {
        return std::nullopt;
    }
    const Vec4 clip = view_projection * Vec4(world, 1.0f);
    if (clip.w <= 1.0e-6f) {
        return std::nullopt;
    }
    const f32 inverse_w = 1.0f / clip.w;
    const f32 ndc_x = clip.x * inverse_w;
    const f32 ndc_y = clip.y * inverse_w;
    const f32 ndc_z = clip.z * inverse_w;
    if (ndc_z < 0.0f || ndc_z > 1.0f) {
        return std::nullopt;
    }
    return ScreenPoint{
        Vec2{(ndc_x * 0.5f + 0.5f) * viewport_size.x, (0.5f - ndc_y * 0.5f) * viewport_size.y}, ndc_z};
}

// Mouse pixel -> world ray. `screen` is viewport-local with a top-left origin.
[[nodiscard]] inline Ray screen_ray(const Mat4& inverse_view_projection, const Vec2& screen,
                                    const Vec2& viewport_size) {
    const f32 ndc_x = 2.0f * screen.x / viewport_size.x - 1.0f;
    const f32 ndc_y = 1.0f - 2.0f * screen.y / viewport_size.y;

    const Vec4 near_clip = inverse_view_projection * Vec4(ndc_x, ndc_y, 0.0f, 1.0f);
    const Vec4 far_clip = inverse_view_projection * Vec4(ndc_x, ndc_y, 1.0f, 1.0f);
    if (std::fabs(near_clip.w) < 1.0e-6f || std::fabs(far_clip.w) < 1.0e-6f) {
        return Ray{};
    }
    const Vec3 near_point = near_clip.xyz() / near_clip.w;
    const Vec3 far_point = far_clip.xyz() / far_clip.w;
    return make_ray(near_point, far_point - near_point);
}

// Closest pair of points between a ray (t along `ray.direction`) and an infinite axis
// (`axis_t` along the normalized `axis_direction`). Parallel rays fall back to the
// axis origin so the result stays finite.
struct RayAxisClosest {
    f32 ray_t = 0.0f;
    f32 axis_t = 0.0f;
    f32 distance = 0.0f;
    Vec3 ray_point{};
    Vec3 axis_point{};
};

[[nodiscard]] inline RayAxisClosest closest_ray_axis(const Ray& ray, const Vec3& axis_origin,
                                                     const Vec3& axis_direction) {
    const Vec3 axis = normalize(axis_direction);
    const Vec3 offset = ray.origin - axis_origin;
    const f32 b = dot(ray.direction, axis);
    const f32 d = dot(ray.direction, offset);
    const f32 e = dot(axis, offset);
    const f32 denominator = 1.0f - b * b;

    RayAxisClosest result;
    if (denominator < 1.0e-6f) {
        result.ray_t = -d;
        result.axis_t = 0.0f;
    } else {
        result.ray_t = (b * e - d) / denominator;
        result.axis_t = b * result.ray_t + e;
    }
    result.ray_point = ray.origin + ray.direction * result.ray_t;
    result.axis_point = axis_origin + axis * result.axis_t;
    result.distance = length(result.ray_point - result.axis_point);
    return result;
}

// Ray/plane intersection distance along the ray (t >= 0), or nullopt when parallel or
// behind the ray origin.
[[nodiscard]] inline std::optional<f32> intersect_ray_plane(const Ray& ray, const Vec3& plane_point,
                                                            const Vec3& plane_normal) {
    const Vec3 normal = normalize(plane_normal);
    const f32 denominator = dot(ray.direction, normal);
    if (std::fabs(denominator) < 1.0e-6f) {
        return std::nullopt;
    }
    const f32 t = dot(plane_point - ray.origin, normal) / denominator;
    if (t < 0.0f) {
        return std::nullopt;
    }
    return t;
}

[[nodiscard]] inline std::optional<Vec3> intersect_ray_plane_point(const Ray& ray,
                                                                  const Vec3& plane_point,
                                                                  const Vec3& plane_normal) {
    const std::optional<f32> t = intersect_ray_plane(ray, plane_point, plane_normal);
    if (!t.has_value()) {
        return std::nullopt;
    }
    return ray.origin + ray.direction * *t;
}

// World units covered by one screen pixel at `world` for a vertical field of view.
// This is the perspective analogue of an orthographic pixel size and keeps the gizmo
// at a constant on-screen size.
[[nodiscard]] inline f32 world_per_pixel(const Vec3& world, const Vec3& camera_position,
                                         f32 field_of_view_y_radians, f32 viewport_height_pixels) {
    const f32 distance = std::max(length(camera_position - world), 1.0e-3f);
    const f32 height = std::max(viewport_height_pixels, 1.0f);
    return 2.0f * std::tan(field_of_view_y_radians * 0.5f) * distance / height;
}

[[nodiscard]] inline f32 screen_constant_scale(const Vec3& world, const Vec3& camera_position,
                                               f32 field_of_view_y_radians, f32 viewport_height_pixels,
                                               f32 pixels = kGizmoScreenPixels) {
    return world_per_pixel(world, camera_position, field_of_view_y_radians, viewport_height_pixels) *
           pixels;
}

[[nodiscard]] inline f32 snap_round(f32 value, f32 step) {
    if (step <= 0.0f) {
        return value;
    }
    return std::round(value / step) * step;
}

[[nodiscard]] inline Vec3 snap_round(const Vec3& value, f32 step) {
    return {snap_round(value.x, step), snap_round(value.y, step), snap_round(value.z, step)};
}

[[nodiscard]] inline Quat rotation_delta(const Vec3& axis, f32 angle_radians) {
    return Quat::from_axis_angle(axis, angle_radians);
}

// Translation delta along an axis from the axis parameters captured at drag start.
[[nodiscard]] inline f32 axis_drag_delta(f32 start_axis_t, f32 current_axis_t) {
    return current_axis_t - start_axis_t;
}

// Signed angle between two plane-space directions, wrapped to (-pi, pi].
[[nodiscard]] inline f32 signed_angle(const Vec2& from, const Vec2& to) {
    return std::atan2(from.x * to.y - from.y * to.x, dot(from, to));
}

// Scale factor for an axis drag: moving the pointer one gizmo length doubles the
// component. The caller applies max(kMinScale, factor).
[[nodiscard]] inline f32 scale_drag_factor(f32 start_axis_t, f32 current_axis_t, f32 gizmo_length) {
    if (gizmo_length <= 1.0e-5f) {
        return 1.0f;
    }
    return 1.0f + (current_axis_t - start_axis_t) / gizmo_length;
}

[[nodiscard]] inline f32 point_segment_distance(const Vec2& point, const Vec2& a, const Vec2& b) {
    const Vec2 ab = b - a;
    const f32 length_squared_ab = dot(ab, ab);
    if (length_squared_ab <= 1.0e-8f) {
        return length(point - a);
    }
    const f32 t = clamp(dot(point - a, ab) / length_squared_ab, 0.0f, 1.0f);
    return length(point - (a + ab * t));
}

[[nodiscard]] inline f32 point_circle_distance(const Vec2& point, const Vec2& center, f32 radius) {
    return std::fabs(length(point - center) - radius);
}

// The projected handles for the current frame. Filled by Gizmo::update(); draw() only
// replays it, so rendering never re-projects 3D points.
struct GizmoScreen {
    bool valid = false;
    Vec2 origin{};
    std::array<Vec2, 3> axis_tip{};
    std::array<Vec2, 3> axis_direction{};
    std::array<bool, 3> axis_visible{};
    std::array<std::array<Vec2, kRotateRingSegments>, 3> rings{};
    std::array<bool, 3> ring_visible{};
    std::array<Vec2, 3> plane_center{};
    std::array<std::array<Vec2, 4>, 3> plane_corner{};
    std::array<bool, 3> plane_visible{};
};

class Gizmo {
public:
    GizmoMode mode = GizmoMode::Translate;
    GizmoSpace space = GizmoSpace::World;
    bool snap_enabled = false;
    f32 screen_pixels = kGizmoScreenPixels;
    f32 pick_pixels = kGizmoPickPixels;

    // Recomputes the projected handles, updates the hover highlight and advances an
    // active drag. `mouse` is viewport-local, `viewport_size` in logical points.
    // Input is only accepted while `viewport_hovered || viewport_focused`; a drag that
    // started inside keeps running until release. When `playing` is true the gizmo is
    // hidden and all input is ignored.
    void update(Scene& scene, const renderer::Camera& camera, Entity selected, const Vec2& mouse,
                const Vec2& viewport_size, bool viewport_hovered, bool viewport_focused,
                UndoStack& undo, bool playing);

    // Emits lines/triangles/quads into the foreground draw list, clipped to the
    // viewport rectangle. Coordinates are converted to absolute ImGui screen space.
    void draw(ImDrawList& draw_list, const Vec2& viewport_min, const Vec2& viewport_size) const;

    void cancel();

    [[nodiscard]] GizmoHandle hovered() const { return hovered_; }
    [[nodiscard]] GizmoHandle active() const { return active_; }
    [[nodiscard]] bool dragging() const { return dragging_; }
    // True when the viewport must not treat the click as a scene pick.
    [[nodiscard]] bool consumes_mouse() const { return dragging_ || hovered_ != GizmoHandle::None; }
    [[nodiscard]] bool visible() const { return screen_.valid; }
    [[nodiscard]] const GizmoScreen& screen() const { return screen_; }
    [[nodiscard]] f32 world_length() const { return world_length_; }
    [[nodiscard]] Vec3 world_origin() const { return origin_; }

    // Display names used by the docs and the status line.
    [[nodiscard]] static const char* mode_name(GizmoMode value);
    [[nodiscard]] static const char* space_name(GizmoSpace value);

private:
    struct DragState {
        GizmoHandle handle = GizmoHandle::None;
        Transform start_transform{};
        Vec3 start_origin{};
        std::array<Vec3, 3> start_axes{};
        f32 start_axis_t = 0.0f;
        Vec3 start_plane_point{};
        f32 start_angle = 0.0f;
        Vec2 start_mouse{};
        f32 start_screen_radius = 1.0f;
    };

    void rebuild_screen(const Mat4& view_projection, const Vec2& viewport_size);
    void update_hover(const Vec2& mouse);
    void begin_drag(const Ray& ray, const Vec2& mouse, const Transform& start_transform);
    void update_drag(Scene& scene, const Ray& ray, const Vec2& mouse, Entity selected);
    void finish_drag(Scene& scene, UndoStack& undo, Entity selected);

    GizmoScreen screen_{};
    Vec3 origin_{};
    std::array<Vec3, 3> axes_{Vec3::unit_x(), Vec3::unit_y(), Vec3::unit_z()};
    f32 world_length_ = 1.0f;
    GizmoHandle hovered_ = GizmoHandle::None;
    GizmoHandle active_ = GizmoHandle::None;
    bool dragging_ = false;
    DragState drag_{};
};

} // namespace whale::editor
