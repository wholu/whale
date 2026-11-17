#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

namespace whale::game {

// Chase-camera tuning for a wheeled vehicle. Pure math, no renderer or Jolt
// dependency, so headless tests can assert the framing directly.
struct VehicleCameraConfig {
    f32 distance = 6.4f;
    f32 min_distance = 2.2f;
    f32 max_distance = 10.5f;
    f32 pivot_height = 1.15f;

    // Look ahead of the car by a small fraction of speed so the road stays
    // centred at 30 m/s.
    f32 look_ahead_per_speed = 0.09f;
    f32 max_look_ahead = 3.0f;

    // Pull back as speed rises; clamped by max_distance.
    f32 pull_back_per_speed = 0.055f;

    f32 base_pitch = -0.16f;
    f32 min_pitch = -0.85f;
    f32 max_pitch = 0.25f;
};

// Camera yaw is `vehicle_yaw + yaw_offset` (engine convention, 0 looks -Z).
// Pitch is `base_pitch + pitch_offset`, clamped to the config.
struct VehicleCameraView {
    Vec3 pivot{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    f32 distance = 6.4f;
};

[[nodiscard]] VehicleCameraView vehicle_camera_view(const VehicleCameraConfig& config,
                                                    const Vec3& vehicle_position, f32 vehicle_yaw, f32 speed,
                                                    f32 yaw_offset = 0.0f, f32 pitch_offset = 0.0f);

} // namespace whale::game
