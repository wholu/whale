#include "whale/game/SpringArm.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::game {




//
// eps = max(user_tolerance, 16 * epsilon * (max_abs(origin) + max_box_coord))
// with max_box_coord = max over axes of (|center[axis]| + extent[axis]).
// A negative user tolerance is clamped to zero before the floor is applied.
// maybe_unused: the spring arm still derives eps inline; this is the documented
// reference form kept for the closure that follows.
[[maybe_unused]] static inline f32 spring_arm_ray_box_padding(const Vec3& origin, const Vec3& box_center,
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

Vec3 orbit_forward(f32 yaw_radians, f32 pitch_radians) {
    const f32 cos_pitch = std::cos(pitch_radians);
    return {std::sin(yaw_radians) * cos_pitch, std::sin(pitch_radians),
            -std::cos(yaw_radians) * cos_pitch};
}

Vec3 spring_arm_offset(f32 yaw_radians, f32 pitch_radians, f32 distance) {
    return orbit_forward(yaw_radians, pitch_radians) * -distance;
}

f32 resolve_arm_distance(f32 desired_distance, f32 hit_distance, f32 margin, f32 min_distance) {
    const f32 floor = std::max(0.01f, min_distance);
    // The clamp bounds must stay ordered even when the caller asks for a
    // distance below min_distance; std::clamp has a lo <= hi precondition.
    const f32 ceiling = std::max(floor, desired_distance);
    if (!std::isfinite(hit_distance) || hit_distance >= desired_distance) {
        return ceiling;
    }
    return std::clamp(hit_distance - std::max(0.0f, margin), floor, ceiling);
}

bool ray_aabb_distance(const Vec3& origin, const Vec3& direction, f32 max_distance, const AABB& box,
                       f32& out_distance) {
    if (!box.is_valid()) {
        return false;
    }
    f32 t_min = 0.0f;
    f32 t_max = max_distance;
    const f32 origins[3] = {origin.x, origin.y, origin.z};
    const f32 directions[3] = {direction.x, direction.y, direction.z};
    const f32 mins[3] = {box.min.x, box.min.y, box.min.z};
    const f32 maxs[3] = {box.max.x, box.max.y, box.max.z};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(directions[axis]) < 1.0e-8f) {
            if (origins[axis] < mins[axis] || origins[axis] > maxs[axis]) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / directions[axis];
        f32 near_t = (mins[axis] - origins[axis]) * inverse;
        f32 far_t = (maxs[axis] - origins[axis]) * inverse;
        if (near_t > far_t) {
            std::swap(near_t, far_t);
        }
        t_min = std::max(t_min, near_t);
        t_max = std::min(t_max, far_t);
        if (t_min > t_max) {
            return false;
        }
    }
    if (t_max < 0.0f) {
        return false;
    }
    out_distance = t_min;
    return true;
}

// Opt-in sibling of the five-argument slab test. `padding` is an absolute
// expansion applied to every AABB face (compute it with
// spring_arm_ray_box_padding). The original zero-padding path above is left
// byte-identical; existing call sites keep using it unchanged.
bool ray_aabb_distance(const Vec3& origin, const Vec3& direction, f32 max_distance, const AABB& box,
                       f32& out_distance, f32 padding) {
    AABB padded = box;
    padded.min.x -= padding;
    padded.min.y -= padding;
    padded.min.z -= padding;
    padded.max.x += padding;
    padded.max.y += padding;
    padded.max.z += padding;
    return ray_aabb_distance(origin, direction, max_distance, padded, out_distance);
}

void SpringArm::reset(const SpringArmConfig& config) {
    config_ = config;
    distance_ = config.distance;
}

f32 SpringArm::update(f32 desired_distance, f32 hit_distance, f32 dt) {
    const f32 target = resolve_arm_distance(desired_distance, hit_distance, config_.collision_margin,
                                             config_.min_distance);
    if (target < distance_) {
        // Obstacle pull-in is immediate; a spring here would clip the wall.
        distance_ = target;
    } else if (config_.recovery_rate <= 0.0f || dt <= 0.0f) {
        distance_ = target;
    } else {
        const f32 alpha = 1.0f - std::exp(-config_.recovery_rate * dt);
        distance_ += (target - distance_) * std::clamp(alpha, 0.0f, 1.0f);
    }
    distance_ = std::clamp(distance_, std::max(0.01f, config_.min_distance),
                           std::max(config_.min_distance, config_.distance));
    return distance_;
}

Vec3 SpringArm::camera_position(const Vec3& pivot, f32 yaw_radians, f32 pitch_radians) const {
    return pivot + spring_arm_offset(yaw_radians, pitch_radians, distance_);
}

} // namespace whale::game
