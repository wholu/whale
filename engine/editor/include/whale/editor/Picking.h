#pragma once

// M13 viewport picking. The query is pure and header-only (unit-testable without a
// graphics device); the .cpp file adds the editor-facing camera framing helper.

#include "whale/editor/Gizmo.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/scene/Entity.h"
#include "whale/scene/Registry.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>

namespace whale::editor {

// Slab test. Returns the entry distance along the ray, or nullopt when the box is
// behind the origin or already behind the near plane. A ray starting inside the box
// reports t = 0, matching "the first surface you are inside of".
[[nodiscard]] inline std::optional<f32> intersect_ray_aabb(const Ray& ray, const AABB& bounds) {
    if (!bounds.is_valid()) {
        return std::nullopt;
    }

    f32 t_min = 0.0f;
    f32 t_max = std::numeric_limits<f32>::max();
    const f32 origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const f32 direction[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const f32 low[3] = {bounds.min.x, bounds.min.y, bounds.min.z};
    const f32 high[3] = {bounds.max.x, bounds.max.y, bounds.max.z};

    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(direction[axis]) < 1.0e-8f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return std::nullopt;
            }
            continue;
        }
        const f32 inverse = 1.0f / direction[axis];
        f32 near_t = (low[axis] - origin[axis]) * inverse;
        f32 far_t = (high[axis] - origin[axis]) * inverse;
        if (near_t > far_t) {
            const f32 swap = near_t;
            near_t = far_t;
            far_t = swap;
        }
        t_min = std::max(t_min, near_t);
        t_max = std::min(t_max, far_t);
        if (t_min > t_max) {
            return std::nullopt;
        }
    }

    if (t_max < 0.0f) {
        return std::nullopt;
    }
    return t_min;
}

// Detailed slab result for the opt-in query: the entry/exit ray parameters plus which
// slab face produced each. A ray that starts inside a box keeps entry_axis == 3, which
// is the "camera is inside this volume" signal the detailed query demotes to the exit
// surface. The legacy intersect_ray_aabb above is untouched and still returns t = 0.
struct PickRayAabbDetail {
    f32 entry_t = 0.0f;
    f32 exit_t = 0.0f;
    u32 entry_axis = 3; // 3 == no slab entered after the origin (ray starts inside).
    f32 entry_sign = 0.0f; // -1 = low face, +1 = high face.
    u32 exit_axis = 3;
    f32 exit_sign = 0.0f;

    [[nodiscard]] bool starts_inside() const noexcept { return entry_axis == 3; }
};

[[nodiscard]] inline std::optional<PickRayAabbDetail> intersect_ray_aabb_detail(const Ray& ray,
                                                                                const AABB& bounds) {
    if (!bounds.is_valid()) {
        return std::nullopt;
    }

    PickRayAabbDetail result;
    f32 t_min = 0.0f;
    f32 t_max = std::numeric_limits<f32>::max();
    const f32 origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const f32 direction[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const f32 low[3] = {bounds.min.x, bounds.min.y, bounds.min.z};
    const f32 high[3] = {bounds.max.x, bounds.max.y, bounds.max.z};

    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(direction[axis]) < 1.0e-8f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return std::nullopt;
            }
            continue;
        }
        const f32 inverse = 1.0f / direction[axis];
        f32 near_t = (low[axis] - origin[axis]) * inverse;
        f32 far_t = (high[axis] - origin[axis]) * inverse;
        f32 near_sign = -1.0f;
        f32 far_sign = 1.0f;
        if (near_t > far_t) {
            std::swap(near_t, far_t);
            std::swap(near_sign, far_sign);
        }
 // Strictly greater than t_min keeps the "inside" sentinel when near_t == 0,
 // matching the legacy t = 0 convention for a ray that starts on/inside a face.
        if (near_t > t_min) {
            t_min = near_t;
            result.entry_axis = axis;
            result.entry_sign = near_sign;
        }
        if (far_t < t_max) {
            t_max = far_t;
            result.exit_axis = axis;
            result.exit_sign = far_sign;
        }
        if (t_min > t_max) {
            return std::nullopt;
        }
    }

    if (t_max < 0.0f) {
        return std::nullopt;
    }
    result.entry_t = t_min;
    result.exit_t = t_max;
    return result;
}

struct PickHit {
    Entity entity = kInvalidEntity;
    f32 distance = 0.0f;

    [[nodiscard]] bool hit() const { return entity != kInvalidEntity; }

 // Additive detailed-query fields only. `entity` and `distance` keep their original
 // offsets and every legacy pick_nearest() result leaves these at their defaults.
    Vec3 point{};  // world hit point
    Vec3 normal{}; // world surface normal (outward; opposes the ray at an entry hit)

 // Observer diagnostics (detailed query only).
    [[nodiscard]] u32 containing_volume_demotions() const noexcept {
        return containing_volume_demotions_;
    }
    [[nodiscard]] u32 ignored_hits() const noexcept { return ignored_hits_; }

    void record_containing_volume_demotions(u32 count) noexcept {
        containing_volume_demotions_ += count;
    }
    void record_ignored_hits(u32 count) noexcept { ignored_hits_ += count; }

private:
    u32 containing_volume_demotions_ = 0;
    u32 ignored_hits_ = 0;
};

// Nearest entity whose world AABB intersects the ray. `world_bounds` returns the
// world-space bounds an entity should be picked by (a unit box fallback is fine).
// Gizmo handles are not entities, so they can never win this query.
[[nodiscard]] inline PickHit pick_nearest(const Registry& registry, const Ray& ray,
                                          const std::function<AABB(Entity)>& world_bounds,
                                          f32 max_distance = std::numeric_limits<f32>::max()) {
    PickHit best;
    f32 best_distance = max_distance;
    for (Entity entity : registry.entities()) {
        if (!world_bounds) {
            break;
        }
        const AABB bounds = world_bounds(entity);
        const std::optional<f32> t = intersect_ray_aabb(ray, bounds);
        if (!t.has_value() || *t >= best_distance) {
            continue;
        }
 // A hit at the ray origin means the camera is inside the box; still prefer the
 // next real surface if one is closer than max_distance.
        best_distance = *t;
        best.entity = entity;
        best.distance = *t;
    }
    return best;
}

// (`TraceWorld` returns the hit
// actor/component/location/normal and accepts actors to ignore

// no the reference Actor/Component split, so the ignore set is a span of entity ids. When
// bounds are rotated, the exit normal is in local space and carried
// back to world by the inverse-transpose of the world matrix; a normalized
// (point - center) is the fallback for degenerate slabs. The switch is
// process-wide and defaults OFF, so legacy picking stays byte-identical until a
// host opts in.
inline bool& detailed_pick_enabled_ref() noexcept {
    static bool enabled = false;
    return enabled;
}
[[nodiscard]] inline bool detailed_pick_enabled() noexcept { return detailed_pick_enabled_ref(); }
inline void set_detailed_pick_enabled(bool enabled) noexcept { detailed_pick_enabled_ref() = enabled; }

// Optional local frame for rotated bounds. With both providers the detailed query
// re-derives the face normal locally and transforms it by inverse-transpose;
// without them the world-AABB axis normal is exact for axis-aligned bounds.
struct DetailedPickFrame {
    const std::function<Mat4(Entity)>* world_matrix = nullptr;
    const std::function<AABB(Entity)>* local_bounds = nullptr;
};

namespace detail {

inline Vec3 pick_axis_normal(u32 axis, f32 sign) noexcept {
    Vec3 normal = Vec3::zero();
    if (axis == 0) {
        normal.x = sign;
    } else if (axis == 1) {
        normal.y = sign;
    } else if (axis == 2) {
        normal.z = sign;
    }
    return normal;
}

} // namespace detail

[[nodiscard]] inline Vec3 pick_surface_normal(const AABB& world_bounds, const Vec3& point,
                                              const PickRayAabbDetail& slab, bool exit_surface,
                                              const Mat4* world_matrix, const AABB* local_bounds) {
    Vec3 normal = detail::pick_axis_normal(exit_surface ? slab.exit_axis : slab.entry_axis,
                                           exit_surface ? slab.exit_sign : slab.entry_sign);
    if (world_matrix != nullptr && local_bounds != nullptr && local_bounds->is_valid()) {
        const Mat4 inverse = world_matrix->inverse();
        const Vec3 local_point = inverse.transform_point(point);
        const f32 low[3] = {local_bounds->min.x, local_bounds->min.y, local_bounds->min.z};
        const f32 high[3] = {local_bounds->max.x, local_bounds->max.y, local_bounds->max.z};
        const f32 local[3] = {local_point.x, local_point.y, local_point.z};
        f32 best = std::numeric_limits<f32>::max();
        u32 local_axis = 3;
        f32 local_sign = 0.0f;
        for (u32 axis = 0; axis < 3; ++axis) {
            const f32 to_low = std::fabs(local[axis] - low[axis]);
            if (to_low < best) {
                best = to_low;
                local_axis = axis;
                local_sign = -1.0f;
            }
            const f32 to_high = std::fabs(high[axis] - local[axis]);
            if (to_high < best) {
                best = to_high;
                local_axis = axis;
                local_sign = 1.0f;
            }
        }
        if (local_axis < 3) {
            const Vec3 local_normal = detail::pick_axis_normal(local_axis, local_sign);
            normal = inverse.transposed().transform_direction(local_normal);
        }
    }
    const Vec3 unit = normalize(normal);
    if (length_squared(unit) > 0.0f) {
        return unit;
    }
    return normalize(point - world_bounds.center()); // zero on a fully degenerate box
}

// Opt-in detailed query: first blocking hit with world point, outward surface normal
// and observer counters. The ignore span is pass-through (entity ids only). A ray
// starting inside a containing volume is demoted from t = 0 to its exit surface so
// a real surface ahead can win; that demotion is the only case counted.
[[nodiscard]] inline PickHit pick_nearest_detailed(
    const Registry& registry, const Ray& ray,
    const std::function<AABB(Entity)>& world_bounds, std::span<const Entity> ignore_entities,
    const DetailedPickFrame* frame,
    f32 max_distance = std::numeric_limits<f32>::max()) {
    PickHit best;
    f32 best_distance = max_distance;
    for (Entity entity : registry.entities()) {
        if (!world_bounds) {
            break;
        }
        const AABB bounds = world_bounds(entity);
        const std::optional<PickRayAabbDetail> slab = intersect_ray_aabb_detail(ray, bounds);
        if (!slab.has_value()) {
            continue;
        }
 // Ignored hits are skipped before any distance comparison.
        bool ignored = false;
        for (Entity skip : ignore_entities) {
            if (skip == entity) {
                ignored = true;
                break;
            }
        }
        if (ignored) {
            best.record_ignored_hits(1);
            continue;
        }
        const bool exit_surface = slab->starts_inside();
        if (exit_surface) {
            best.record_containing_volume_demotions(1);
        }
        const f32 t = exit_surface ? slab->exit_t : slab->entry_t;
        const Vec3 point = ray.origin + ray.direction * t;
        const f32 distance = length(point - ray.origin); // legacy distance readers stay correct
        if (!std::isfinite(distance) || !(distance < best_distance)) {
            continue;
        }
        Mat4 matrix_storage{};
        const Mat4* matrix = nullptr;
        if (frame != nullptr && frame->world_matrix != nullptr) {
            matrix_storage = (*frame->world_matrix)(entity);
            matrix = &matrix_storage;
        }
        AABB local_storage{};
        const AABB* local = nullptr;
        if (frame != nullptr && frame->local_bounds != nullptr) {
            local_storage = (*frame->local_bounds)(entity);
            local = &local_storage;
        }
        best.entity = entity;
        best.distance = distance;
        best.point = point;
        best.normal = pick_surface_normal(bounds, point, *slab, exit_surface, matrix, local);
        best_distance = distance;
    }
    return best;
}

[[nodiscard]] inline PickHit pick_nearest_detailed(
    const Registry& registry, const Ray& ray,
    const std::function<AABB(Entity)>& world_bounds,
    std::span<const Entity> ignore_entities = {},
    f32 max_distance = std::numeric_limits<f32>::max()) {
    return pick_nearest_detailed(registry, ray, world_bounds, ignore_entities, nullptr, max_distance);
}

// Conservative world AABB from a mesh-local AABB and the entity's world matrix.
// `transform` rebuilds all eight corners; an invalid source falls back to a unit box.
[[nodiscard]] inline AABB world_pick_bounds(const AABB& local_bounds, const Mat4& world_matrix) {
    AABB local = local_bounds;
    if (!local.is_valid()) {
        local = AABB::from_center_extents(Vec3::zero(), {0.5f, 0.5f, 0.5f});
    }
    return local.transformed(world_matrix);
}

// Distance at which a bounding sphere of `radius` fits the vertical field of view.
[[nodiscard]] inline f32 frame_distance(f32 radius, f32 field_of_view_y_radians, f32 padding = 1.2f) {
    const f32 safe_radius = std::max(radius, 0.25f);
    const f32 half_fov = std::max(field_of_view_y_radians * 0.5f, 0.05f);
    return safe_radius / std::sin(half_fov) * padding;
}

// Camera framing request: recenter the view on `target` while keeping the current
// yaw/pitch. The renderer camera has no orbit pivot yet, so the pivot and distance are
// stored by the caller (Picking) for a future orbit control.
struct FrameRequest {
    Vec3 target{};
    f32 distance = 1.0f;
};

[[nodiscard]] inline FrameRequest frame_bounds(const AABB& bounds, f32 field_of_view_y_radians) {
    const Vec3 center = bounds.is_valid() ? bounds.center() : Vec3::zero();
    const f32 radius = bounds.is_valid() ? length(bounds.extents()) : 0.5f;
    return FrameRequest{center, frame_distance(radius, field_of_view_y_radians)};
}

// Builds the world ray for a viewport-local point using the editor camera.
[[nodiscard]] Ray camera_ray(const renderer::Camera& camera, const Vec2& viewport_point,
                             const Vec2& viewport_size);

// Recenters the camera on `bounds` along its current view direction. Framing is
// non-destructive: yaw and pitch are kept, only the position changes.
void frame_camera(renderer::Camera& camera, const AABB& bounds);

} // namespace whale::editor
