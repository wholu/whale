#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"

namespace whale::game {

// Pure third-person camera math. GameApp applies the result to renderer::Camera.
struct SpringArmConfig {
    f32 distance = 5.0f;
    f32 min_distance = 0.65f;
    f32 pivot_height = 1.45f;
    f32 collision_margin = 0.20f;
    f32 recovery_rate = 7.0f;
};

// Direction the camera looks. Engine yaw 0 looks down -Z, positive pitch looks up.
[[nodiscard]] Vec3 orbit_forward(f32 yaw_radians, f32 pitch_radians);

// Offset from the pivot to the camera for an unobstructed arm.
[[nodiscard]] Vec3 spring_arm_offset(f32 yaw_radians, f32 pitch_radians, f32 distance);

// Clamps an arm that hit an obstacle at `hit_distance` from the pivot. Pull-in
// is immediate; GameApp smooths the recovery outward with SpringArm::update().
[[nodiscard]] f32 resolve_arm_distance(f32 desired_distance, f32 hit_distance, f32 margin,
                                       f32 min_distance);

// Ray/AABB slab test. Returns true and writes the nearest positive hit distance
// when the ray enters the box.
[[nodiscard]] bool ray_aabb_distance(const Vec3& origin, const Vec3& direction, f32 max_distance,
                                     const AABB& box, f32& out_distance);

// Stateful arm. The resolved distance snaps inward and eases back out, which
// keeps the camera from popping through walls while still feeling springy.
class SpringArm {
public:
    void reset(const SpringArmConfig& config);
    [[nodiscard]] f32 update(f32 desired_distance, f32 hit_distance, f32 dt);
    [[nodiscard]] f32 distance() const noexcept { return distance_; }
    [[nodiscard]] const SpringArmConfig& config() const noexcept { return config_; }

    void set_config(const SpringArmConfig& config) { config_ = config; }
    [[nodiscard]] Vec3 camera_position(const Vec3& pivot, f32 yaw_radians, f32 pitch_radians) const;

private:
    SpringArmConfig config_{};
    f32 distance_ = 5.0f;
};

} // namespace whale::game
