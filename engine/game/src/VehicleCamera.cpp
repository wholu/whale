#include "whale/game/VehicleCamera.h"

#include "whale/game/SpringArm.h"

#include <algorithm>
#include <cmath>

namespace whale::game {

VehicleCameraView vehicle_camera_view(const VehicleCameraConfig& config, const Vec3& vehicle_position,
                                      f32 vehicle_yaw, f32 speed, f32 yaw_offset, f32 pitch_offset) {
    VehicleCameraView view;
    const f32 forward_speed = std::max(speed, 0.0f);
    const Vec3 forward{std::sin(vehicle_yaw), 0.0f, -std::cos(vehicle_yaw)};

    view.yaw = vehicle_yaw + yaw_offset;
    view.pitch = std::clamp(config.base_pitch + pitch_offset, config.min_pitch, config.max_pitch);
    view.distance = std::clamp(config.distance + forward_speed * config.pull_back_per_speed,
                               config.min_distance, std::max(config.min_distance, config.max_distance));
    view.pivot = vehicle_position + Vec3{0.0f, config.pivot_height, 0.0f} +
                 forward * std::min(forward_speed * config.look_ahead_per_speed, config.max_look_ahead);
    view.forward = orbit_forward(view.yaw, view.pitch);
    return view;
}

} // namespace whale::game
