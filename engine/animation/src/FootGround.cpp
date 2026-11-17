#include "whale/animation/FootGround.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::anim {
namespace {

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(f32 value) {
    return std::isfinite(value);
}

[[nodiscard]] Vec3 safe_normal(const Vec3& value) {
    if (!finite(value)) {
        return Vec3::unit_y();
    }
    const f32 magnitude = length(value);
    if (magnitude < 1.0e-6f) {
        return Vec3::unit_y();
    }
    return value / magnitude;
}




//
// eps = max(user_tolerance, 16 * epsilon * (max_abs(origin) + max_box_coord))
// with max_box_coord = max over axes of (|center[axis]| + extent[axis]).
// A negative user tolerance is clamped to zero before the floor is applied.
// absolute expansion of every box face (compute it with foot_ray_box_padding).
// Marked maybe_unused: the slab path still derives its own eps inline, so this
// helper is the reference form that the closure below documents.
[[maybe_unused]] [[nodiscard]] f32 foot_ray_box_padding(const Vec3& origin, const Vec3& box_center,
                                                       const Vec3& box_extent, f32 tolerance) {
    const f32 max_abs_origin =
        std::max(std::fabs(origin.x), std::max(std::fabs(origin.y), std::fabs(origin.z)));
    const f32 max_box_coord =
        std::max(std::fabs(box_center.x) + box_extent.x,
                 std::max(std::fabs(box_center.y) + box_extent.y,
                          std::fabs(box_center.z) + box_extent.z));
    const f32 rounding_floor =
        16.0f * std::numeric_limits<f32>::epsilon() * (max_abs_origin + max_box_coord);
    return std::max(std::max(tolerance, 0.0f), rounding_floor);
}

// Closest forward hit of a sphere. Returns false when the ray misses or the
// hit is behind the origin or past `max_distance`.
[[nodiscard]] bool ray_sphere(const Vec3& origin, const Vec3& direction, const Vec3& center, f32 radius,
                              f32 max_distance, f32& out_t, Vec3& out_normal) {
    if (!finite(radius) || radius <= 0.0f) {
        return false;
    }
    const Vec3 offset = origin - center;
    const f32 b = dot(offset, direction);
    const f32 c = dot(offset, offset) - radius * radius;
    const f32 discriminant = b * b - c;
    if (!finite(discriminant) || discriminant < 0.0f) {
        return false;
    }
    const f32 root = std::sqrt(discriminant);
    f32 t = -b - root;
    if (t < 0.0f) {
        t = -b + root;
    }
    if (!finite(t) || t < 0.0f || t > max_distance) {
        return false;
    }
    const Vec3 hit = origin + direction * t;
    const Vec3 normal = safe_normal(hit - center);
    out_t = t;
    out_normal = normal;
    return true;
}

// Slab test against an axis-aligned box. The entry face provides the normal.
[[nodiscard]] bool ray_box(const Vec3& origin, const Vec3& direction, const Vec3& center,
                           const Vec3& half_extents, f32 max_distance, f32& out_t, Vec3& out_normal) {
    const Vec3 minimum = center - half_extents;
    const Vec3 maximum = center + half_extents;
    f32 near_t = 0.0f;
    f32 far_t = max_distance;
    u32 near_axis = 0u;
    bool near_axis_set = false;
    const f32 origin_axis[3] = {origin.x, origin.y, origin.z};
    const f32 direction_axis[3] = {direction.x, direction.y, direction.z};
    const f32 minimum_axis[3] = {minimum.x, minimum.y, minimum.z};
    const f32 maximum_axis[3] = {maximum.x, maximum.y, maximum.z};
    for (u32 axis = 0; axis < 3u; ++axis) {
        const f32 d = direction_axis[axis];
        if (std::fabs(d) < 1.0e-8f) {
            if (origin_axis[axis] < minimum_axis[axis] || origin_axis[axis] > maximum_axis[axis]) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / d;
        f32 t0 = (minimum_axis[axis] - origin_axis[axis]) * inverse;
        f32 t1 = (maximum_axis[axis] - origin_axis[axis]) * inverse;
        u32 entry_axis = axis;
        if (t0 > t1) {
            const f32 swap = t0;
            t0 = t1;
            t1 = swap;
            entry_axis = axis;
        }
        if (t0 > near_t) {
            near_t = t0;
            near_axis = entry_axis;
            near_axis_set = true;
        }
        far_t = std::min(far_t, t1);
        if (near_t > far_t) {
            return false;
        }
    }
    f32 t = near_t;
    if (t < 0.0f) {
        t = far_t;
        near_axis_set = false;
    }
    if (!finite(t) || t < 0.0f || t > max_distance) {
        return false;
    }
    const Vec3 hit = origin + direction * t;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    if (near_axis_set) {
        const f32 hit_axis = near_axis == 0u ? hit.x : (near_axis == 1u ? hit.y : hit.z);
        const f32 center_axis = near_axis == 0u ? center.x : (near_axis == 1u ? center.y : center.z);
        const f32 sign = hit_axis >= center_axis ? 1.0f : -1.0f;
        normal = near_axis == 0u ? Vec3{sign, 0.0f, 0.0f}
                                 : (near_axis == 1u ? Vec3{0.0f, sign, 0.0f} : Vec3{0.0f, 0.0f, sign});
    } else {
        normal = safe_normal(-direction);
    }
    out_t = t;
    out_normal = normal;
    return true;
}

// Plane through `point_on_plane` with the given normal. The normal faces the
// ray so a ground plane always reports an upward normal.
[[nodiscard]] bool ray_plane(const Vec3& origin, const Vec3& direction, const Vec3& point_on_plane,
                             const Vec3& plane_normal, f32 max_distance, f32& out_t, Vec3& out_normal) {
    const f32 denominator = dot(direction, plane_normal);
    if (!finite(denominator) || std::fabs(denominator) < 1.0e-8f) {
        return false;
    }
    const f32 t = dot(point_on_plane - origin, plane_normal) / denominator;
    if (!finite(t) || t < 0.0f || t > max_distance) {
        return false;
    }
    out_t = t;
    out_normal = denominator < 0.0f ? plane_normal : -plane_normal;
    return true;
}

} // namespace

// Opt-in sibling of the internal ray_box slab test above. `padding` is an
// absolute expansion of every box face (compute it with foot_ray_box_padding).
// The internal ray_box and all existing call sites stay byte-identical;

[[nodiscard]] bool ray_box(const Vec3& origin, const Vec3& direction, const Vec3& center,
                           const Vec3& half_extents, f32 max_distance, f32& out_t, Vec3& out_normal,
                           f32 padding) {
    const Vec3 expanded = half_extents + Vec3{padding, padding, padding};
    return ray_box(origin, direction, center, expanded, max_distance, out_t, out_normal);
}

// Closest forward hit of a vertical (world Y) finite cylinder: the side wall
// is a circle in XZ and the two caps are discs at center.y +/- half_height.
[[nodiscard]] bool ray_cylinder(const Vec3& origin, const Vec3& direction, const Vec3& center, f32 radius,
                                f32 half_height, f32 max_distance, f32& out_t, Vec3& out_normal) {
    if (!finite(radius) || radius <= 0.0f || !finite(half_height) || half_height < 0.0f) {
        return false;
    }
    const f32 low = center.y - half_height;
    const f32 high = center.y + half_height;
    f32 best = max_distance;
    bool found = false;
    const auto accept = [&](f32 t, const Vec3& normal) {
        if (t > 1.0e-6f && t < best) {
            best = t;
            out_t = t;
            out_normal = normal;
            found = true;
        }
    };
    const f32 dx = origin.x - center.x;
    const f32 dz = origin.z - center.z;
    const f32 a = direction.x * direction.x + direction.z * direction.z;
    if (a > 1.0e-12f) {
        const f32 b = 2.0f * (dx * direction.x + dz * direction.z);
        const f32 c = dx * dx + dz * dz - radius * radius;
        const f32 discriminant = b * b - 4.0f * a * c;
        if (discriminant >= 0.0f) {
            const f32 root = std::sqrt(discriminant);
            for (f32 t : {(-b - root) / (2.0f * a), (-b + root) / (2.0f * a)}) {
                const f32 y = origin.y + t * direction.y;
                if (t <= 1.0e-6f || t >= best || y < low || y > high) {
                    continue;
                }
                const Vec3 point{origin.x + t * direction.x - center.x, 0.0f,
                                 origin.z + t * direction.z - center.z};
                accept(t, safe_normal(point));
            }
        }
    }
    if (std::fabs(direction.y) > 1.0e-12f) {
        for (f32 cap : {low, high}) {
            const f32 t = (cap - origin.y) / direction.y;
            if (t <= 1.0e-6f || t >= best) {
                continue;
            }
            const f32 px = origin.x + t * direction.x - center.x;
            const f32 pz = origin.z + t * direction.z - center.z;
            if (px * px + pz * pz <= radius * radius) {
                accept(t, Vec3{0.0f, cap == high ? 1.0f : -1.0f, 0.0f});
            }
        }
    }
    return found;
}

bool FootGroundField::add_sphere(const Vec3& center, f32 radius, u32 collision_mask) noexcept {
    if (count_ >= kMaxPrimitives || !finite(center) || !finite(radius) || radius <= 0.0f) {
        return false;
    }
    FootGroundPrimitive& primitive = primitives_[count_];
    primitive = FootGroundPrimitive{};
    primitive.kind = FootGroundPrimitive::Kind::Sphere;
    primitive.center = center;
    primitive.radius = radius;
    primitive.collision_mask = collision_mask;
    ++count_;
    return true;
}

bool FootGroundField::add_box(const Vec3& center, const Vec3& half_extents, u32 collision_mask) noexcept {
    if (count_ >= kMaxPrimitives || !finite(center) || !finite(half_extents)) {
        return false;
    }
    FootGroundPrimitive& primitive = primitives_[count_];
    primitive = FootGroundPrimitive{};
    primitive.kind = FootGroundPrimitive::Kind::Box;
    primitive.center = center;
    primitive.half_extents = {std::fabs(half_extents.x), std::fabs(half_extents.y),
                              std::fabs(half_extents.z)};
    primitive.collision_mask = collision_mask;
    ++count_;
    return true;
}

bool FootGroundField::add_plane(const Vec3& point_on_plane, const Vec3& normal, u32 collision_mask) noexcept {
    if (count_ >= kMaxPrimitives || !finite(point_on_plane) || !finite(normal)) {
        return false;
    }
    const f32 magnitude = length(normal);
    if (magnitude < 1.0e-6f) {
        return false;
    }
    FootGroundPrimitive& primitive = primitives_[count_];
    primitive = FootGroundPrimitive{};
    primitive.kind = FootGroundPrimitive::Kind::Plane;
    primitive.center = point_on_plane;
    primitive.normal = normal / magnitude;
    primitive.collision_mask = collision_mask;
    ++count_;
    return true;
}

bool FootGroundField::add_cylinder(const Vec3& center, f32 radius, f32 half_height,
                                   u32 collision_mask) noexcept {
    if (count_ >= kMaxPrimitives || !finite(center) || !finite(radius) || radius <= 0.0f ||
        !finite(half_height) || half_height < 0.0f || collision_mask == 0u) {
        return false;
    }
    FootGroundPrimitive& primitive = primitives_[count_++];
    primitive = FootGroundPrimitive{};
    primitive.kind = FootGroundPrimitive::Kind::Cylinder;
    primitive.center = center;
    primitive.radius = radius;
    primitive.half_extents.y = half_height;
    primitive.collision_mask = collision_mask;
    return true;
}

bool FootGroundField::trace(const Vec3& origin, const Vec3& direction, f32 max_distance, u32 collision_mask,
                            FootGroundSample& out_sample) const noexcept {
    out_sample = FootGroundSample{};
    if (!finite(origin) || !finite(direction) || !finite(max_distance) || max_distance <= 0.0f ||
        collision_mask == 0u) {
        return false;
    }
    const f32 direction_length = length(direction);
    if (direction_length < 1.0e-6f) {
        return false;
    }
    const Vec3 ray_direction = direction / direction_length;

    f32 best_t = max_distance;
    Vec3 best_normal{0.0f, 1.0f, 0.0f};
    bool found = false;
    for (u32 index = 0; index < count_; ++index) {
        const FootGroundPrimitive& primitive = primitives_[index];
        if ((primitive.collision_mask & collision_mask) == 0u) {
            continue;
        }
        f32 t = 0.0f;
        Vec3 normal{0.0f, 1.0f, 0.0f};
        bool hit = false;
        switch (primitive.kind) {
        case FootGroundPrimitive::Kind::Sphere:
            hit = ray_sphere(origin, ray_direction, primitive.center, primitive.radius, best_t, t, normal);
            break;
        case FootGroundPrimitive::Kind::Box:
            hit = ray_box(origin, ray_direction, primitive.center, primitive.half_extents, best_t, t, normal);
            break;
        case FootGroundPrimitive::Kind::Plane:
            hit = ray_plane(origin, ray_direction, primitive.center, primitive.normal, best_t, t, normal);
            break;
        case FootGroundPrimitive::Kind::Cylinder:
            hit = ray_cylinder(origin, ray_direction, primitive.center, primitive.radius,
                               primitive.half_extents.y, best_t, t, normal);
            break;
        }
        if (!hit) {
            continue;
        }
        // The closest hit wins; a tie keeps the lower primitive index because
        // the loop never accepts an equal distance.
        if (found && t >= best_t) {
            continue;
        }
        found = true;
        best_t = t;
        best_normal = normal;
    }
    if (!found) {
        return false;
    }
    out_sample.hit = true;
    out_sample.point = origin + ray_direction * best_t;
    out_sample.normal = safe_normal(best_normal);
    return true;
}

bool FootGroundField::trace_field(const void* user, const Vec3& origin, const Vec3& direction,
                                  f32 max_distance, u32 collision_mask,
                                  FootGroundSample& out_sample) noexcept {
    if (user == nullptr) {
        out_sample = FootGroundSample{};
        return false;
    }
    return static_cast<const FootGroundField*>(user)->trace(origin, direction, max_distance, collision_mask,
                                                            out_sample);
}

} // namespace whale::anim
