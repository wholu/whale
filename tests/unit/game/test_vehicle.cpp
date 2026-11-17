#include "whale/game/GameWorld.h"
#include "whale/game/SceneSource.h"
#include "whale/game/VehicleCamera.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>

using namespace whale;
using namespace whale::game;

TEST_CASE(vehicle_camera_frames_behind_and_pulls_back_with_speed) {
    VehicleCameraConfig config;
    const Vec3 position{10.0f, 0.8f, -4.0f};

    const VehicleCameraView slow = vehicle_camera_view(config, position, 0.0f, 0.0f);
    CHECK_NEAR(slow.pivot.x, 10.0f, 1.0e-4f);
    CHECK_NEAR(slow.pivot.y, position.y + config.pivot_height, 1.0e-4f);
    CHECK_NEAR(slow.pivot.z, -4.0f, 1.0e-4f);
    CHECK_NEAR(slow.yaw, 0.0f, 1.0e-4f);
    CHECK_NEAR(slow.pitch, config.base_pitch, 1.0e-4f);
    CHECK_NEAR(slow.distance, config.distance, 1.0e-4f);
    CHECK_NEAR(length(slow.forward), 1.0f, 1.0e-4f);

    const VehicleCameraView fast = vehicle_camera_view(config, position, 0.0f, 30.0f);
    CHECK(fast.distance > slow.distance);
    CHECK_NEAR(fast.distance, config.distance + 30.0f * config.pull_back_per_speed, 1.0e-4f);
    // Look-ahead goes up the road (-Z) but is clamped.
    CHECK_NEAR(fast.pivot.z,
               position.z - std::min(30.0f * config.look_ahead_per_speed, config.max_look_ahead), 1.0e-4f);

    const VehicleCameraView offset = vehicle_camera_view(config, position, 0.0f, 0.0f, 0.5f, 0.1f);
    CHECK_NEAR(offset.yaw, 0.5f, 1.0e-4f);
    CHECK_NEAR(offset.pitch, config.base_pitch + 0.1f, 1.0e-4f);

    const VehicleCameraView clamped = vehicle_camera_view(config, position, 0.0f, 0.0f, 0.0f, 10.0f);
    CHECK_NEAR(clamped.pitch, config.max_pitch, 1.0e-4f);
}

TEST_CASE(game_vehicle_intent_reuses_move_and_toggle_bindings) {
    input::ActionMap map;
    install_gameplay_bindings(map);
    input::InputSystem system(&map);

    system.begin_frame();
    system.set_key(input::Key::W, true);
    system.set_key(input::Key::D, true);
    system.set_key(input::Key::Space, true);
    system.set_key(input::Key::V, true);
    system.update(1.0f / 60.0f);

    const VehicleIntent intent = read_vehicle_intent(system);
    // The Move action normalizes diagonals, so forward+right is ~0.707 each.
    CHECK(intent.throttle > 0.6f);
    CHECK(intent.steer > 0.6f);
    CHECK(intent.handbrake);
    CHECK(intent.toggle);
}

TEST_CASE(game_vehicle_spawns_and_drives_on_the_courtyard) {
    GameWorld world;
    const SceneDefinition scene = procedural_courtyard();
    std::string error;
    REQUIRE(world.initialize(scene, std::filesystem::path{"missing-assets"}, &error));
    REQUIRE(world.physics().body_count() > 0u);

    // East-west lane between the statue and the crates.
    REQUIRE(world.spawn_vehicle(Vec3{-16.0f, 0.95f, 10.0f}, kPi * 0.5f));
    REQUIRE(world.has_vehicle());

    const VehicleState settled = world.vehicle();
    CHECK(settled.active);
    CHECK(settled.wheel_count == 4u);
    CHECK(settled.on_ground);
    CHECK(settled.position.y > 0.3f);
    CHECK(settled.position.y < 1.6f);

    VehicleIntent intent;
    intent.throttle = 1.0f;
    f32 best_speed = 0.0f;
    for (int tick = 0; tick < 120; ++tick) {
        world.tick_vehicle(intent, 1.0f / 60.0f);
        best_speed = std::max(best_speed, world.vehicle().speed);
        const Vec3 up = world.vehicle().rotation.rotate(Vec3{0.0f, 1.0f, 0.0f});
        CHECK(up.y > 0.85f);
        CHECK(std::isfinite(world.vehicle().position.x));
        CHECK(std::isfinite(world.vehicle().position.y));
        CHECK(std::isfinite(world.vehicle().position.z));
    }

    // Facing +X across the courtyard: the car must have moved and held road
    // speed without rolling over or leaving the ground plane.
    CHECK(world.vehicle().position.x > -10.0f);
    CHECK(best_speed > 18.0f);
    CHECK(world.vehicle().on_ground);
    CHECK(world.vehicle().position.y > 0.3f);

    const VehicleCameraView view = world.vehicle_camera();
    const f32 hit = world.vehicle_camera_hit_distance(0.0f, 0.0f, view.distance);
    CHECK(std::isfinite(hit));
    CHECK(hit > 0.0f);
    CHECK(hit <= view.distance + 1.0e-3f);

    world.despawn_vehicle();
    CHECK(!world.has_vehicle());
    CHECK(world.physics().vehicle_count() == 0u);
}

TEST_CASE(game_vehicle_reverses_after_braking) {
    GameWorld world;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path{"missing-assets"}));
    REQUIRE(world.spawn_vehicle(Vec3{-14.0f, 0.95f, 10.0f}, kPi * 0.5f));

    VehicleIntent forward_intent;
    forward_intent.throttle = 1.0f;
    for (int tick = 0; tick < 90; ++tick) {
        world.tick_vehicle(forward_intent, 1.0f / 60.0f);
    }
    REQUIRE(world.vehicle().speed > 5.0f);
    const f32 forward_x = world.vehicle().position.x;

    // Opposite throttle brakes first; after the car stops it should reverse.
    VehicleIntent reverse_intent;
    reverse_intent.throttle = -1.0f;
    for (int tick = 0; tick < 120; ++tick) {
        world.tick_vehicle(reverse_intent, 1.0f / 60.0f);
    }
    CHECK(world.vehicle().speed < -0.5f);
    CHECK(world.vehicle().position.x < forward_x - 0.5f);
    CHECK(world.vehicle().on_ground);
}
