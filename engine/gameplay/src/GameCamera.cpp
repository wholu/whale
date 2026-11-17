#include "whale/gameplay/GameCamera.h"

#include <algorithm>
#include <cmath>

namespace whale::gameplay {

CameraBasis camera_for(const PlayerState& player, const PlayerConfig& config) {
    const f32 yaw = player.yaw;
    const f32 pitch = std::clamp(player.pitch, -config.pitch_limit, config.pitch_limit);
    const f32 cos_pitch = std::cos(pitch);

    CameraBasis basis;
    basis.eye = player.position + Vec3{0.0f, config.eye_height, 0.0f};
    // Yaw 0 looks down -Z, which is the convention the rest of the sample uses for its view matrix.
    basis.forward = Vec3{-std::sin(yaw) * cos_pitch, std::sin(pitch), -std::cos(yaw) * cos_pitch};
    basis.right = Vec3{std::cos(yaw), 0.0f, -std::sin(yaw)};
    basis.flat_forward = Vec3{-std::sin(yaw), 0.0f, -std::cos(yaw)};
    return basis;
}

void apply_look(PlayerState& player, f32 delta_yaw, f32 delta_pitch, const PlayerConfig& config) {
    player.yaw += delta_yaw;
    // Keep yaw in one turn so a long session does not lose precision in sin/cos.
    constexpr f32 kTwoPi = 6.28318530718f;
    while (player.yaw > kTwoPi) {
        player.yaw -= kTwoPi;
    }
    while (player.yaw < -kTwoPi) {
        player.yaw += kTwoPi;
    }
    player.pitch = std::clamp(player.pitch + delta_pitch, -config.pitch_limit, config.pitch_limit);
}

} // namespace whale::gameplay
