#include "whale/gameplay/GameSession.h"

#include <algorithm>
#include <cmath>

namespace whale::gameplay {

const char* game_outcome_name(GameOutcome outcome) {
    switch (outcome) {
    case GameOutcome::Playing:
        return "playing";
    case GameOutcome::Won:
        return "won";
    case GameOutcome::Lost:
        return "lost";
    }
    return "playing";
}

void step_player(PlayerState& player, const MoveInput& input, f32 dt, f32 ground_y,
                 const PlayerConfig& config) {
    if (!(dt > 0.0f)) {
        return;
    }
    // Camera-relative movement on the ground plane: forward is where the player looks, flattened, so looking up
    // does not make the player fly.
    const f32 sin_yaw = std::sin(player.yaw);
    const f32 cos_yaw = std::cos(player.yaw);
    const Vec3 forward{-sin_yaw, 0.0f, -cos_yaw};
    const Vec3 right{cos_yaw, 0.0f, -sin_yaw};

    Vec3 wish = forward * input.forward + right * input.right;
    const f32 length = std::sqrt(wish.x * wish.x + wish.z * wish.z);
    if (length > 1.0f) {
        // Normalise rather than clamp the components: diagonal input is otherwise faster than a straight line.
        wish.x /= length;
        wish.z /= length;
    }
    player.velocity.x = wish.x * config.walk_speed;
    player.velocity.z = wish.z * config.walk_speed;

    if (input.jump && player.grounded) {
        player.velocity.y = config.jump_speed;
        player.grounded = false;
    }
    player.velocity.y += config.gravity * dt;
    player.position += player.velocity * dt;

    if (player.position.y <= ground_y) {
        player.position.y = ground_y;
        player.velocity.y = 0.0f;
        player.grounded = true;
    } else {
        player.grounded = false;
    }
    player.pitch = std::clamp(player.pitch, -config.pitch_limit, config.pitch_limit);
}

GameSession::GameSession(f32 time_limit) : time_limit_(std::max(time_limit, 0.0f)) {}

void GameSession::add_collectible(const Vec3& position, f32 radius) {
    Collectible collectible;
    collectible.position = position;
    collectible.radius = radius;
    collectibles_.push_back(collectible);
}

u32 GameSession::update(f32 dt, const PlayerState& player) {
    if (outcome_ != GameOutcome::Playing || !(dt > 0.0f)) {
        return 0u;
    }
    elapsed_ += dt;
    u32 collected = 0;
    for (Collectible& collectible : collectibles_) {
        if (collectible.taken) {
            continue;
        }
        const f32 dx = collectible.position.x - player.position.x;
        const f32 dz = collectible.position.z - player.position.z;
        // Horizontal distance only: a pickup floating above head height must still be reachable.
        if (std::sqrt(dx * dx + dz * dz) <= collectible.radius) {
            collectible.taken = true;
            ++collected;
            ++taken_;
        }
    }
    settle_outcome();
    return collected;
}

f32 GameSession::time_left() const {
    if (!(time_limit_ > 0.0f)) {
        return 0.0f;
    }
    return std::max(time_limit_ - elapsed_, 0.0f);
}

void GameSession::settle_outcome() {
    if (!collectibles_.empty() && taken_ == collectibles_.size()) {
        outcome_ = GameOutcome::Won;
        return;
    }
    if (time_limit_ > 0.0f && elapsed_ >= time_limit_) {
        outcome_ = GameOutcome::Lost;
    }
}

void GameSession::reset() {
    for (Collectible& collectible : collectibles_) {
        collectible.taken = false;
    }
    taken_ = 0;
    elapsed_ = 0.0f;
    outcome_ = GameOutcome::Playing;
}

} // namespace whale::gameplay
