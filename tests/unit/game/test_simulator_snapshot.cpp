// Full simulator snapshot: the aggregate rewind of physics bodies + joints,
// animation clocks, navigation state and the deterministic RNG stream.
//
// The interesting assertion is completeness: a capture must resume ALL supplied
// subsystems, and a subsystem that was absent at capture time must be left alone
// on restore (so a partially-featured game does not get a bogus nav/anim rewind).

#include "test_framework.h"
#include "whale/core/DeterministicRng.h"
#include "whale/game/GameWorld.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SceneSource.h"
#include "whale/game/SimulatorSnapshot.h"

#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

using namespace whale;
using namespace whale::anim;
using namespace whale::game;

namespace {

Skeleton make_skeleton() {
    std::vector<BoneDesc> descriptions(2);
    descriptions[0].name_hash = hash_name("root");
    descriptions[1].name_hash = hash_name("tip");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 1.0f, 0.0f};
    Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

Clip make_clip() {
    Clip clip;
    clip.name = "slide";
    clip.duration = 1.0f;
    clip.loop = true;
    clip.root_bone = 0;
    Track track;
    track.bone = 1;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, 1.0f};
    track.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

navigation::NavAgent make_mid_flight_agent() {
    navigation::NavPath path;
    path.points.push_back({0.0f, 0.0f, 0.0f});
    path.points.push_back({2.0f, 0.0f, 0.0f});
    path.points.push_back({4.0f, 0.0f, 0.0f});
    path.status = navigation::NavPathStatus::Success;
    navigation::NavAgent agent;
    agent.set_path(path);
    Vec3 position{};
    for (int step = 0; step < 12; ++step) {
        position += agent.update(position, 2.0f, 10.0f, 0.1f, 1.0f / 60.0f) * (1.0f / 60.0f);
    }
    return agent;
}

} // namespace

TEST_CASE(simulator_snapshot_captures_and_restores_all_subsystems) {
    // --- Build one live world with all four subsystems advanced mid-flight ---
    auto world = physics::PhysicsWorld::create();
    physics::BodyDesc body_desc;
    body_desc.shape = physics::ShapeDesc::box({0.5f, 0.5f, 0.5f});
    body_desc.position = {1.0f, 2.0f, 3.0f};
    body_desc.linear_velocity = {4.0f, 5.0f, 6.0f};
    body_desc.user_data = 700;
    const physics::BodyHandle body = world->create_body(body_desc);
    REQUIRE(body.valid());
    world->flush_before_step();

    const Skeleton skeleton = make_skeleton();
    const std::vector<Clip> clips = {make_clip()};
    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f);
    player.set_speed(1.5f);
    player.set_time_scale(0.8f);
    player.set_paused(true);
    for (int step = 0; step < 9; ++step) {
        player.update(1.0f / 60.0f);
    }
    StateMachineRuntime runtime;
    runtime.current = 1;
    runtime.elapsed = 0.3f;
    runtime.initialized = true;

    navigation::NavAgent agent = make_mid_flight_agent();
    DeterministicRng rng(12345u);
    for (int step = 0; step < 7; ++step) {
        (void)rng.next_u64();
    }

    const game::SimulatorSnapshot snapshot =
        game::SimulatorSnapshot::capture(world.get(), &player, &runtime, &agent, &rng);
    CHECK(snapshot.subsystem_count() == 4u);
    CHECK(!snapshot.empty());
    CHECK(snapshot.has_physics);
    CHECK(snapshot.has_animation);
    CHECK(snapshot.has_navigation);
    CHECK(snapshot.has_rng);
    CHECK(snapshot.physics.bodies.size() == 1u);

    const u64 saved_rng = rng.snapshot();
    const f32 saved_clip_time = player.current_time();
    const navigation::NavAgentState saved_nav = agent.snapshot();

    // --- Perturb every subsystem ---
    world->set_body_position(body, Vec3{-9.0f, -8.0f, -7.0f}, Quat::identity(), true);
    world->set_body_linear_velocity(body, Vec3{});
    player.play(0, 0.9f);
    player.set_speed(0.25f);
    runtime.current = 0;
    navigation::NavPath empty_path;
    agent.set_path(empty_path);
    for (int step = 0; step < 5; ++step) {
        (void)rng.next_u64();
    }
    CHECK(rng.snapshot() != saved_rng);

    // --- One restore rewinds all four ---
    CHECK(snapshot.restore(world.get(), &player, &runtime, &agent, &rng) == 4u);
    CHECK_NEAR(world->get_body_state(body).position.x, 1.0, 1.0e-4);
    CHECK_NEAR(world->get_body_state(body).linear_velocity.x, 4.0, 1.0e-4);
    CHECK_NEAR(player.current_time(), saved_clip_time, 1.0e-4);
    CHECK_NEAR(player.speed(), 1.5, 1.0e-6);
    CHECK(runtime.current == 1u);
    CHECK_NEAR(runtime.elapsed, 0.3, 1.0e-6);
    CHECK(agent.snapshot().status == saved_nav.status);
    CHECK(agent.snapshot().waypoint == saved_nav.waypoint);
    CHECK(rng.snapshot() == saved_rng);
}

TEST_CASE(simulator_snapshot_respects_absent_subsystems) {
    // Capture with only the RNG supplied.
    DeterministicRng rng(99u);
    (void)rng.next_u64();
    const u64 saved = rng.snapshot();
    const game::SimulatorSnapshot snapshot =
        game::SimulatorSnapshot::capture(nullptr, nullptr, nullptr, nullptr, &rng);
    CHECK(snapshot.subsystem_count() == 1u);
    CHECK(!snapshot.has_physics);
    CHECK(!snapshot.has_animation);
    CHECK(!snapshot.has_navigation);

    // Restoring into a full context must not touch the subsystems that were
    // absent at capture time.
    auto world = physics::PhysicsWorld::create();
    const Skeleton skeleton = make_skeleton();
    const std::vector<Clip> clips = {make_clip()};
    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.5f);
    const f32 clip_time_before = player.current_time();
    navigation::NavAgent agent = make_mid_flight_agent();
    const navigation::NavAgentState nav_before = agent.snapshot();

    for (int step = 0; step < 3; ++step) {
        (void)rng.next_u64();
    }
    CHECK(snapshot.restore(world.get(), &player, nullptr, &agent, &rng) == 1u);
    CHECK(rng.snapshot() == saved);
    CHECK_NEAR(player.current_time(), clip_time_before, 0.0f);
    CHECK(agent.snapshot().waypoint == nav_before.waypoint);
    CHECK(agent.snapshot().status == nav_before.status);
}

TEST_CASE(simulator_snapshot_empty_when_nothing_supplied) {
    const game::SimulatorSnapshot snapshot =
        game::SimulatorSnapshot::capture(nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK(snapshot.empty());
    CHECK(snapshot.subsystem_count() == 0u);
    CHECK(snapshot.restore(nullptr, nullptr, nullptr, nullptr, nullptr) == 0u);
}

TEST_CASE(game_world_capture_integrates_with_save_game) {
    // GameApp::save_game now embeds this snapshot in v5 documents. Verify the
    // world-side capture produces physics + animation + navigation (no RNG) and
    // that the codec round-trips it through SaveGame.
    whale::game::GameWorld world;
    std::string error;
    REQUIRE(world.initialize(whale::game::procedural_courtyard(),
                             std::filesystem::path("missing-assets"), &error));

    const auto snapshot = world.capture_simulator_snapshot();
    CHECK(snapshot.subsystem_count() == 3u);
    CHECK(snapshot.has_physics);
    CHECK(snapshot.has_animation);
    CHECK(snapshot.has_navigation);
    CHECK(!snapshot.has_rng);
    CHECK(!snapshot.physics.bodies.empty());

    SaveGame save;
    REQUIRE(save.attach_simulator_snapshot(snapshot));
    const auto text = save.to_json();
    SaveGame loaded;
    REQUIRE(loaded.load_text(text, &error));
    const auto extracted = loaded.extract_simulator_snapshot();
    REQUIRE(extracted.has_value());
    CHECK(extracted->has_physics);
    CHECK(extracted->has_animation);
    CHECK(extracted->has_navigation);
    CHECK(extracted->physics.bodies.size() == snapshot.physics.bodies.size());

    // Full loop: perturb the live world, then restore from the decoded v5
    // document. Physics bodies are matched by stable user_data, so the rewind
    // must put them back without recreating the world.
    const auto& saved_body = snapshot.physics.bodies[0];
    const auto handle = world.physics().body_handle_at(0u);
    REQUIRE(handle.valid());
    world.physics().set_body_position(handle, Vec3{-50.0f, -40.0f, -30.0f},
                                      Quat::identity(), true);
    const u32 restored = world.restore_simulator_snapshot(*extracted);
    // The character asset may be unavailable in this test environment, in which case
    // the captured clip is kInvalidClip and AnimationSnapshot::restore declines;
    // physics and navigation still rewind.
    const u32 expected = extracted->animation.clip == kInvalidClip ? 2u : 3u;
    CHECK(restored == expected);
    CHECK_NEAR(world.physics().get_body_state(handle).position.x,
               saved_body.state.position.x, 1.0e-3);
    CHECK_NEAR(world.physics().get_body_state(handle).position.y,
               saved_body.state.position.y, 1.0e-3);
}
