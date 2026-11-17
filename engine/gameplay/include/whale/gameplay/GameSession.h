#pragma once

// The rules of the sample game, with no renderer in sight.
//
// A demo game is a good engine test exactly because its rules are boring and testable: walk, fall, jump, pick
// things up, win or lose by a clock. Keeping that here means a capture can prove the renderer and a unit test
// can prove the rules, and neither has to trust the other.
//
// Two conventions are deliberate:
//   * `step` takes `dt` and is the only place time advances, so a test can run a hundred frames without a
//     window and a frame with a long `dt` behaves the same as several short ones in order.
//   * the player never writes to the world. `GameSession::update` reads the player and decides, so the rules
//     cannot depend on which of the two ran first.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <span>
#include <vector>

namespace whale::gameplay {

struct PlayerState {
    Vec3 position{0.0f, 1.0f, 0.0f};
    Vec3 velocity{};
    // Yaw around +Y, pitch clamped by the controller: a demo player that can look straight down finds the
    // camera inside the floor and blames the renderer.
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    bool grounded = false;
};

struct MoveInput {
    // -1..1, camera relative, already normalised by the caller (a diagonal must not be faster).
    f32 forward = 0.0f;
    f32 right = 0.0f;
    bool jump = false;
};

// The limits that make a demo feel like a game rather than a fly-through.
struct PlayerConfig {
    f32 walk_speed = 5.0f;
    f32 gravity = -18.0f;
    f32 jump_speed = 6.0f;
    f32 eye_height = 1.7f;
    f32 pitch_limit = 1.45f; // ~83 degrees, just short of straight up/down
};

// One fixed step. `ground_y` is the floor under the player; the controller does not query the world, because a
// controller that does is a physics engine and this is not one.
void step_player(PlayerState& player, const MoveInput& input, f32 dt, f32 ground_y,
                 const PlayerConfig& config = {});

struct Collectible {
    Vec3 position{};
    // Pickup radius; the horizontal distance is what counts, so a player under a floating pickup still gets it.
    f32 radius = 0.9f;
    bool taken = false;
};

enum class GameOutcome {
    Playing,
    Won,
    Lost,
};

[[nodiscard]] const char* game_outcome_name(GameOutcome outcome);

class GameSession {
public:
    // `time_limit` seconds to collect everything; 0 means untimed (the demo's free-look mode).
    explicit GameSession(f32 time_limit = 0.0f);

    void add_collectible(const Vec3& position, f32 radius = 0.9f);

    // Advances the clock, then picks up anything in reach. Returns the number collected this step, so a HUD or a
    // log can react without diffing counters.
    u32 update(f32 dt, const PlayerState& player);

    [[nodiscard]] u32 total() const { return static_cast<u32>(collectibles_.size()); }
    [[nodiscard]] u32 taken() const { return taken_; }
    [[nodiscard]] u32 remaining() const { return total() - taken_; }
    [[nodiscard]] f32 elapsed() const { return elapsed_; }
    [[nodiscard]] f32 time_left() const;
    [[nodiscard]] GameOutcome outcome() const { return outcome_; }
    [[nodiscard]] std::span<const Collectible> collectibles() const { return collectibles_; }

    // Restart keeps the collectible layout: the level is the level, only the run is new.
    void reset();

private:
    void settle_outcome();

    std::vector<Collectible> collectibles_;
    f32 time_limit_ = 0.0f;
    f32 elapsed_ = 0.0f;
    u32 taken_ = 0;
    GameOutcome outcome_ = GameOutcome::Playing;
};

} // namespace whale::gameplay
