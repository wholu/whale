#include "whale/editor/Gizmo.h"

#include "whale/editor/UndoStack.h"
#include "whale/renderer/Camera.h"
#include "whale/scene/Components.h"
#include "whale/scene/Hierarchy.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

namespace whale::editor {
namespace {

constexpr f32 kPlaneInner = 0.32f;
constexpr f32 kPlaneOuter = 0.56f;
constexpr f32 kRingRadius = 0.90f;
constexpr f32 kArrowPixels = 11.0f;
constexpr f32 kSquarePixels = 5.0f;

constexpr ImU32 kAxisColor[3] = {
    IM_COL32(226, 78, 68, 255),
    IM_COL32(108, 214, 118, 255),
    IM_COL32(86, 148, 246, 255),
};
constexpr ImU32 kHoverColor = IM_COL32(255, 216, 92, 255);
constexpr ImU32 kCenterColor = IM_COL32(224, 226, 232, 255);

[[nodiscard]] ImVec2 to_im(const Vec2& point) { return ImVec2(point.x, point.y); }

[[nodiscard]] Vec2 absolute(const Vec2& viewport_min, const Vec2& point) {
    return {viewport_min.x + point.x, viewport_min.y + point.y};
}

[[nodiscard]] u32 axis_of(GizmoHandle handle) {
    switch (handle) {
    case GizmoHandle::AxisX:
    case GizmoHandle::PlaneYZ:
        return 0;
    case GizmoHandle::AxisY:
    case GizmoHandle::PlaneXZ:
        return 1;
    case GizmoHandle::AxisZ:
    case GizmoHandle::PlaneXY:
        return 2;
    default:
        return 0;
    }
}

// Plane handles are addressed by their normal axis. The two tangent axes are the
// remaining ones in cyclic order.
[[nodiscard]] std::pair<u32, u32> plane_tangents(GizmoHandle handle) {
    switch (handle) {
    case GizmoHandle::PlaneXY:
        return {0, 1};
    case GizmoHandle::PlaneYZ:
        return {1, 2};
    case GizmoHandle::PlaneXZ:
        return {0, 2};
    default:
        return {0, 1};
    }
}

[[nodiscard]] bool point_in_quad(const Vec2& point, const std::array<Vec2, 4>& quad) {
    f32 sign = 0.0f;
    for (u32 index = 0; index < 4; ++index) {
        const Vec2& a = quad[index];
        const Vec2& b = quad[(index + 1) % 4];
        const Vec2 edge = b - a;
        const Vec2 to_point = point - a;
        const f32 cross = edge.x * to_point.y - edge.y * to_point.x;
        if (std::fabs(cross) < 1.0e-5f) {
            continue;
        }
        if (sign == 0.0f) {
            sign = cross;
        } else if ((cross > 0.0f) != (sign > 0.0f)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] Vec3 world_translation(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] Vec3 parent_space_direction(Scene& scene, Entity entity, const Vec3& world_direction) {
    const Entity parent = scene.hierarchy().parent(entity);
    if (parent == kInvalidEntity) {
        return world_direction;
    }
    const Mat4 parent_world = scene.transforms().world_matrix(parent);
    const Vec3 local = parent_world.inverse().transform_direction(world_direction);
    const f32 magnitude = length(local);
    return magnitude > 1.0e-6f ? local / magnitude : world_direction;
}

[[nodiscard]] Transform current_transform(Scene& scene, Entity entity) {
    if (const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity)) {
        return transform->local;
    }
    return Transform{};
}

[[nodiscard]] bool transform_equal(const Transform& a, const Transform& b) {
    return a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z &&
           a.rotation.x == b.rotation.x && a.rotation.y == b.rotation.y && a.rotation.z == b.rotation.z &&
           a.rotation.w == b.rotation.w && a.scale.x == b.scale.x && a.scale.y == b.scale.y &&
           a.scale.z == b.scale.z;
}

} // namespace

const char* Gizmo::mode_name(GizmoMode value) {
    switch (value) {
    case GizmoMode::Translate:
        return "Translate";
    case GizmoMode::Rotate:
        return "Rotate";
    case GizmoMode::Scale:
        return "Scale";
    }
    return "Translate";
}

const char* Gizmo::space_name(GizmoSpace value) {
    return value == GizmoSpace::Local ? "Local" : "World";
}

void Gizmo::cancel() {
    dragging_ = false;
    active_ = GizmoHandle::None;
    hovered_ = GizmoHandle::None;
}

void Gizmo::update(Scene& scene, const renderer::Camera& camera, Entity selected, const Vec2& mouse,
                   const Vec2& viewport_size, bool viewport_hovered, bool viewport_focused,
                   UndoStack& undo, bool playing) {
    screen_.valid = false;
    hovered_ = GizmoHandle::None;

    if (playing) {
        cancel();
        return;
    }
    if (selected == kInvalidEntity || viewport_size.x <= 1.0f || viewport_size.y <= 1.0f) {
        cancel();
        return;
    }
    if (!scene.registry().valid(selected) ||
        !scene.registry().has<TransformComponent>(selected)) {
        cancel();
        return;
    }

    // The viewport resolves this again after the frame, but the gizmo must sit on the
    // values the inspector/gizmo just wrote, so resolve before projecting.
    scene.transforms().resolve_all();

    const Mat4 world = scene.transforms().world_matrix(selected);
    origin_ = world_translation(world);
    if (space == GizmoSpace::Local) {
        axes_[0] = normalize(Vec3{world.m[0], world.m[1], world.m[2]});
        axes_[1] = normalize(Vec3{world.m[4], world.m[5], world.m[6]});
        axes_[2] = normalize(Vec3{world.m[8], world.m[9], world.m[10]});
        if (length_squared(axes_[0]) < 0.5f || length_squared(axes_[1]) < 0.5f ||
            length_squared(axes_[2]) < 0.5f) {
            axes_ = {Vec3::unit_x(), Vec3::unit_y(), Vec3::unit_z()};
        }
    } else {
        axes_ = {Vec3::unit_x(), Vec3::unit_y(), Vec3::unit_z()};
    }

    world_length_ =
        screen_constant_scale(origin_, camera.position(), radians(camera.field_of_view_y_degrees()),
                              viewport_size.y, screen_pixels);
    if (world_length_ <= 0.0f) {
        return;
    }

    const f32 aspect = viewport_size.x / viewport_size.y;
    const Mat4 view_projection = camera.view_projection(aspect);
    rebuild_screen(view_projection, viewport_size);
    if (!screen_.valid) {
        return;
    }

    const Mat4 inverse_view_projection = view_projection.inverse();
    const Ray ray = screen_ray(inverse_view_projection, mouse, viewport_size);
    const ImGuiIO& io = ImGui::GetIO();
    const bool left_clicked = viewport_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    if (dragging_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            finish_drag(scene, undo, selected);
        } else {
            update_drag(scene, ray, mouse, selected);
            return;
        }
    }

    if (!viewport_hovered && !viewport_focused) {
        return;
    }
    if (io.WantTextInput) {
        return;
    }

    update_hover(mouse);
    if (left_clicked && hovered_ != GizmoHandle::None) {
        begin_drag(ray, mouse, current_transform(scene, selected));
        update_drag(scene, ray, mouse, selected);
    }
}

void Gizmo::rebuild_screen(const Mat4& view_projection, const Vec2& viewport_size) {
    screen_ = GizmoScreen{};
    const std::optional<ScreenPoint> origin = project_to_screen(view_projection, origin_, viewport_size);
    if (!origin.has_value()) {
        return;
    }
    screen_.origin = origin->position;

    for (u32 axis = 0; axis < 3; ++axis) {
        const Vec3 tip_world = origin_ + axes_[axis] * world_length_;
        const std::optional<ScreenPoint> tip = project_to_screen(view_projection, tip_world, viewport_size);
        screen_.axis_visible[axis] = tip.has_value();
        if (!tip.has_value()) {
            continue;
        }
        screen_.axis_tip[axis] = tip->position;
        const Vec2 direction = tip->position - screen_.origin;
        const f32 magnitude = length(direction);
        screen_.axis_direction[axis] =
            magnitude > 1.0e-4f ? direction / magnitude : Vec2{0.0f, -1.0f};
    }

    // Rotation rings are projected from 48 3D points per axis so they squash into the
    // correct ellipse instead of drawing a screen-space circle.
    for (u32 axis = 0; axis < 3; ++axis) {
        const u32 u_axis = (axis + 1) % 3;
        const u32 v_axis = (axis + 2) % 3;
        bool visible = true;
        for (u32 segment = 0; segment < kRotateRingSegments; ++segment) {
            const f32 t = kTwoPi * static_cast<f32>(segment) /
                          static_cast<f32>(kRotateRingSegments);
            const Vec3 world = origin_ +
                               (axes_[u_axis] * std::cos(t) + axes_[v_axis] * std::sin(t)) *
                                   (world_length_ * kRingRadius);
            const std::optional<ScreenPoint> point =
                project_to_screen(view_projection, world, viewport_size);
            if (!point.has_value()) {
                visible = false;
                break;
            }
            screen_.rings[axis][segment] = point->position;
        }
        screen_.ring_visible[axis] = visible;
    }

    // Translation plane quads (XY, YZ, XZ).
    for (u32 slot = 0; slot < 3; ++slot) {
        const u32 u_axis = slot == 0 ? 0u : (slot == 1 ? 1u : 0u);
        const u32 v_axis = slot == 0 ? 1u : 2u;
        const std::array<Vec3, 4> corners = {
            origin_ + axes_[u_axis] * (world_length_ * kPlaneInner) +
                axes_[v_axis] * (world_length_ * kPlaneInner),
            origin_ + axes_[u_axis] * (world_length_ * kPlaneOuter) +
                axes_[v_axis] * (world_length_ * kPlaneInner),
            origin_ + axes_[u_axis] * (world_length_ * kPlaneOuter) +
                axes_[v_axis] * (world_length_ * kPlaneOuter),
            origin_ + axes_[u_axis] * (world_length_ * kPlaneInner) +
                axes_[v_axis] * (world_length_ * kPlaneOuter),
        };
        bool visible = true;
        for (u32 corner = 0; corner < 4; ++corner) {
            const std::optional<ScreenPoint> point =
                project_to_screen(view_projection, corners[corner], viewport_size);
            if (!point.has_value()) {
                visible = false;
                break;
            }
            screen_.plane_corner[slot][corner] = point->position;
        }
        screen_.plane_visible[slot] = visible;
        if (visible) {
            screen_.plane_center[slot] =
                (screen_.plane_corner[slot][0] + screen_.plane_corner[slot][2]) * 0.5f;
        }
    }
    screen_.valid = true;
}

void Gizmo::update_hover(const Vec2& mouse) {
    hovered_ = GizmoHandle::None;
    if (!screen_.valid) {
        return;
    }

    if (mode == GizmoMode::Rotate) {
        f32 best = pick_pixels;
        for (u32 axis = 0; axis < 3; ++axis) {
            if (!screen_.ring_visible[axis]) {
                continue;
            }
            for (u32 segment = 0; segment < kRotateRingSegments; ++segment) {
                const f32 distance = point_segment_distance(
                    mouse, screen_.rings[axis][segment],
                    screen_.rings[axis][(segment + 1) % kRotateRingSegments]);
                if (distance < best) {
                    best = distance;
                    hovered_ = axis == 0 ? GizmoHandle::AxisX
                                         : (axis == 1 ? GizmoHandle::AxisY : GizmoHandle::AxisZ);
                }
            }
        }
        return;
    }

    if (mode == GizmoMode::Scale) {
        if (length(mouse - screen_.origin) <= pick_pixels + 1.0f) {
            hovered_ = GizmoHandle::Uniform;
            return;
        }
    }

    f32 best = pick_pixels;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (!screen_.axis_visible[axis]) {
            continue;
        }
        const f32 distance =
            point_segment_distance(mouse, screen_.origin, screen_.axis_tip[axis]);
        if (distance < best) {
            best = distance;
            hovered_ = axis == 0 ? GizmoHandle::AxisX
                                 : (axis == 1 ? GizmoHandle::AxisY : GizmoHandle::AxisZ);
        }
    }
    if (hovered_ != GizmoHandle::None || mode != GizmoMode::Translate) {
        return;
    }

    // Translation planes: XY (slot 0), YZ (slot 1), XZ (slot 2).
    const GizmoHandle planes[3] = {GizmoHandle::PlaneXY, GizmoHandle::PlaneYZ, GizmoHandle::PlaneXZ};
    for (u32 slot = 0; slot < 3; ++slot) {
        if (screen_.plane_visible[slot] && point_in_quad(mouse, screen_.plane_corner[slot])) {
            hovered_ = planes[slot];
            return;
        }
    }
}

void Gizmo::begin_drag(const Ray& ray, const Vec2& mouse, const Transform& start_transform) {
    const GizmoHandle handle = hovered_;
    if (handle == GizmoHandle::None) {
        return;
    }
    drag_ = DragState{};
    drag_.handle = handle;
    drag_.start_transform = start_transform;
    drag_.start_mouse = mouse;
    drag_.start_origin = origin_;
    drag_.start_axes = axes_;
    drag_.start_screen_radius = std::max(length(mouse - screen_.origin), 1.0f);

    switch (handle) {
    case GizmoHandle::AxisX:
    case GizmoHandle::AxisY:
    case GizmoHandle::AxisZ: {
        const u32 axis = axis_of(handle);
        drag_.start_axis_t = closest_ray_axis(ray, origin_, axes_[axis]).axis_t;
        if (mode == GizmoMode::Rotate) {
            const std::optional<Vec3> point = intersect_ray_plane_point(ray, origin_, axes_[axis]);
            if (!point.has_value()) {
                return;
            }
            const u32 first = (axis + 1) % 3;
            const u32 second = (axis + 2) % 3;
            const Vec3 offset = *point - origin_;
            drag_.start_angle =
                std::atan2(dot(offset, axes_[second]), dot(offset, axes_[first]));
        }
        break;
    }
    case GizmoHandle::PlaneXY:
    case GizmoHandle::PlaneYZ:
    case GizmoHandle::PlaneXZ: {
        const u32 normal_axis = axis_of(handle);
        const std::optional<Vec3> point =
            intersect_ray_plane_point(ray, origin_, axes_[normal_axis]);
        if (!point.has_value()) {
            return;
        }
        drag_.start_plane_point = *point;
        break;
    }
    case GizmoHandle::Uniform:
        break;
    case GizmoHandle::None:
        return;
    }

    dragging_ = true;
    active_ = handle;
    hovered_ = handle;
}

void Gizmo::update_drag(Scene& scene, const Ray& ray, const Vec2& mouse, Entity selected) {
    if (!dragging_) {
        return;
    }

    Transform updated = drag_.start_transform;
    switch (mode) {
    case GizmoMode::Translate: {
        if (drag_.handle == GizmoHandle::AxisX || drag_.handle == GizmoHandle::AxisY ||
            drag_.handle == GizmoHandle::AxisZ) {
            const u32 axis = axis_of(drag_.handle);
            const f32 current =
                closest_ray_axis(ray, drag_.start_origin, drag_.start_axes[axis]).axis_t;
            f32 delta = axis_drag_delta(drag_.start_axis_t, current);
            if (snap_enabled) {
                delta = snap_round(delta, kTranslateSnapStep);
            }
            const Vec3 direction = parent_space_direction(scene, selected, drag_.start_axes[axis]);
            updated.position = drag_.start_transform.position + direction * delta;
        } else if (drag_.handle == GizmoHandle::PlaneXY || drag_.handle == GizmoHandle::PlaneYZ ||
                   drag_.handle == GizmoHandle::PlaneXZ) {
            const u32 normal_axis = axis_of(drag_.handle);
            const std::optional<Vec3> point =
                intersect_ray_plane_point(ray, origin_, axes_[normal_axis]);
            if (!point.has_value()) {
                return;
            }
            const auto [u_axis, v_axis] = plane_tangents(drag_.handle);
            const Vec3 delta = *point - drag_.start_plane_point;
            f32 u = dot(delta, drag_.start_axes[u_axis]);
            f32 v = dot(delta, drag_.start_axes[v_axis]);
            if (snap_enabled) {
                u = snap_round(u, kTranslateSnapStep);
                v = snap_round(v, kTranslateSnapStep);
            }
            const Vec3 u_direction = parent_space_direction(scene, selected, drag_.start_axes[u_axis]);
            const Vec3 v_direction = parent_space_direction(scene, selected, drag_.start_axes[v_axis]);
            updated.position = drag_.start_transform.position + u_direction * u + v_direction * v;
        }
        break;
    }
    case GizmoMode::Rotate: {
        if (drag_.handle != GizmoHandle::AxisX && drag_.handle != GizmoHandle::AxisY &&
            drag_.handle != GizmoHandle::AxisZ) {
            return;
        }
        const u32 axis = axis_of(drag_.handle);
        const std::optional<Vec3> point = intersect_ray_plane_point(ray, origin_, axes_[axis]);
        if (!point.has_value()) {
            return;
        }
        const u32 first = (axis + 1) % 3;
        const u32 second = (axis + 2) % 3;
        const Vec3 offset = *point - origin_;
        const f32 angle = std::atan2(dot(offset, axes_[second]), dot(offset, axes_[first]));
        f32 delta = std::remainder(angle - drag_.start_angle, kTwoPi);
        if (snap_enabled) {
            delta = radians(snap_round(degrees(delta), kRotateSnapDegrees));
        }
        // Pre-multiplying also gives local-space rotation because the local axes are
        // already the world-space image of the object's basis.
        updated.rotation =
            rotation_delta(drag_.start_axes[axis], delta) * drag_.start_transform.rotation;
        break;
    }
    case GizmoMode::Scale: {
        if (drag_.handle == GizmoHandle::Uniform) {
            const f32 factor =
                std::max(length(mouse - screen_.origin) / drag_.start_screen_radius, kMinScale);
            updated.scale = drag_.start_transform.scale * factor;
            if (snap_enabled) {
                updated.scale.x = std::max(kMinScale, snap_round(updated.scale.x, kScaleSnapStep));
                updated.scale.y = std::max(kMinScale, snap_round(updated.scale.y, kScaleSnapStep));
                updated.scale.z = std::max(kMinScale, snap_round(updated.scale.z, kScaleSnapStep));
            }
            break;
        }
        if (drag_.handle != GizmoHandle::AxisX && drag_.handle != GizmoHandle::AxisY &&
            drag_.handle != GizmoHandle::AxisZ) {
            return;
        }
        const u32 axis = axis_of(drag_.handle);
        const f32 current =
            closest_ray_axis(ray, drag_.start_origin, drag_.start_axes[axis]).axis_t;
        const f32 factor =
            std::max(scale_drag_factor(drag_.start_axis_t, current, world_length_), kMinScale);
        f32* components[3] = {&updated.scale.x, &updated.scale.y, &updated.scale.z};
        *components[axis] = std::max(kMinScale, *components[axis] * factor);
        if (snap_enabled) {
            *components[axis] = std::max(kMinScale, snap_round(*components[axis], kScaleSnapStep));
        }
        break;
    }
    }
    scene.transforms().set_local(selected, updated);
}

void Gizmo::finish_drag(Scene& scene, UndoStack& undo, Entity selected) {
    if (!dragging_) {
        return;
    }
    const Transform before = drag_.start_transform;
    const Transform after = current_transform(scene, selected);
    const GizmoMode finished_mode = mode;
    dragging_ = false;
    active_ = GizmoHandle::None;
    hovered_ = GizmoHandle::None;

    if (!scene.registry().valid(selected) || transform_equal(before, after)) {
        return;
    }

    Scene* scene_pointer = &scene;
    const auto apply = [scene_pointer, selected](const Transform& value) {
        scene_pointer->transforms().set_local(selected, value);
    };
    const char* label = finished_mode == GizmoMode::Translate
                            ? "Move"
                            : (finished_mode == GizmoMode::Rotate ? "Rotate" : "Scale");
    undo.record(label, [apply, before]() { apply(before); }, [apply, after]() { apply(after); });
}

void Gizmo::draw(ImDrawList& draw_list, const Vec2& viewport_min, const Vec2& viewport_size) const {
    if (!screen_.valid) {
        return;
    }
    draw_list.PushClipRect(ImVec2(viewport_min.x, viewport_min.y),
                           ImVec2(viewport_min.x + viewport_size.x, viewport_min.y + viewport_size.y),
                           true);

    const auto highlight = [this](GizmoHandle handle) {
        return handle == hovered_ || handle == active_;
    };
    const auto axis_handle = [](u32 axis) {
        return axis == 0 ? GizmoHandle::AxisX
                         : (axis == 1 ? GizmoHandle::AxisY : GizmoHandle::AxisZ);
    };

    const ImVec2 center = to_im(absolute(viewport_min, screen_.origin));
    if (mode == GizmoMode::Rotate) {
        for (u32 axis = 0; axis < 3; ++axis) {
            if (!screen_.ring_visible[axis]) {
                continue;
            }
            const ImU32 color = highlight(axis_handle(axis)) ? kHoverColor : kAxisColor[axis];
            const f32 thickness = highlight(axis_handle(axis)) ? 3.5f : 1.8f;
            for (u32 segment = 0; segment < kRotateRingSegments; ++segment) {
                draw_list.AddLine(
                    to_im(absolute(viewport_min, screen_.rings[axis][segment])),
                    to_im(absolute(viewport_min,
                                   screen_.rings[axis][(segment + 1) % kRotateRingSegments])),
                    color, thickness);
            }
        }
        draw_list.AddCircleFilled(center, 2.5f, kCenterColor);
        draw_list.PopClipRect();
        return;
    }

    // Plane handles sit in front of the axes at the origin, so draw them first.
    if (mode == GizmoMode::Translate) {
        const GizmoHandle planes[3] = {GizmoHandle::PlaneXY, GizmoHandle::PlaneYZ,
                                       GizmoHandle::PlaneXZ};
        for (u32 slot = 0; slot < 3; ++slot) {
            if (!screen_.plane_visible[slot]) {
                continue;
            }
            const bool hot = highlight(planes[slot]);
            const ImU32 fill = hot ? IM_COL32(255, 216, 92, 110) : IM_COL32(210, 214, 224, 60);
            const ImU32 edge = hot ? kHoverColor : IM_COL32(210, 214, 224, 170);
            draw_list.AddQuadFilled(to_im(absolute(viewport_min, screen_.plane_corner[slot][0])),
                                    to_im(absolute(viewport_min, screen_.plane_corner[slot][1])),
                                    to_im(absolute(viewport_min, screen_.plane_corner[slot][2])),
                                    to_im(absolute(viewport_min, screen_.plane_corner[slot][3])),
                                    fill);
            draw_list.AddQuad(to_im(absolute(viewport_min, screen_.plane_corner[slot][0])),
                              to_im(absolute(viewport_min, screen_.plane_corner[slot][1])),
                              to_im(absolute(viewport_min, screen_.plane_corner[slot][2])),
                              to_im(absolute(viewport_min, screen_.plane_corner[slot][3])),
                              edge, 1.0f);
        }
    }

    for (u32 axis = 0; axis < 3; ++axis) {
        if (!screen_.axis_visible[axis]) {
            continue;
        }
        const bool hot = highlight(axis_handle(axis));
        const ImU32 color = hot ? kHoverColor : kAxisColor[axis];
        const f32 thickness = hot ? 3.5f : 2.2f;
        const ImVec2 tip = to_im(absolute(viewport_min, screen_.axis_tip[axis]));
        draw_list.AddLine(center, tip, color, thickness);

        const Vec2 direction = screen_.axis_direction[axis];
        const Vec2 perpendicular{-direction.y, direction.x};
        if (mode == GizmoMode::Translate) {
            const Vec2 base = screen_.axis_tip[axis] - direction * kArrowPixels;
            const Vec2 left = base + perpendicular * (kArrowPixels * 0.42f);
            const Vec2 right = base - perpendicular * (kArrowPixels * 0.42f);
            draw_list.AddTriangleFilled(to_im(absolute(viewport_min, screen_.axis_tip[axis])),
                                        to_im(absolute(viewport_min, left)),
                                        to_im(absolute(viewport_min, right)), color);
        } else {
            const f32 half = hot ? kSquarePixels + 1.5f : kSquarePixels;
            draw_list.AddRectFilled(ImVec2(tip.x - half, tip.y - half),
                                    ImVec2(tip.x + half, tip.y + half), color);
        }

        const char* label = axis == 0 ? "X" : (axis == 1 ? "Y" : "Z");
        draw_list.AddText(ImVec2(tip.x + 6.0f, tip.y - 7.0f), color, label);
    }

    draw_list.AddRectFilled(ImVec2(center.x - 3.0f, center.y - 3.0f),
                            ImVec2(center.x + 3.0f, center.y + 3.0f),
                            highlight(GizmoHandle::Uniform) ? kHoverColor : kCenterColor);
    draw_list.PopClipRect();
}

} // namespace whale::editor
