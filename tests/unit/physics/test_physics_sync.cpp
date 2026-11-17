#include "physics_test_utils.h"

#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/SimulationLoop.h"
#include "whale/scene/TransformSystem.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"

#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

void set_transform(Scene& scene, Entity entity, const Vec3& position) {
    Transform local = scene.registry().get<TransformComponent>(entity).local;
    local.position = position;
    scene.transforms().set_local(entity, local);
}

Entity add_ecs_box(Scene& scene, const Vec3& position, MotionType motion, const Vec3& half_extents) {
    const Entity entity = scene.create_with_transform();
    set_transform(scene, entity, position);
    RigidBodyComponent body;
    body.motion = motion;
    body.layer = motion == MotionType::Static ? Layer::Static : Layer::Dynamic;
    body.shape = ShapeDesc::box(half_extents);
    body.mass = motion == MotionType::Dynamic ? 1.0f : 0.0f;
    scene.registry().emplace<RigidBodyComponent>(entity, body);
    return entity;
}

} // namespace

TEST_CASE(physics_fixed_step_accumulator_and_pause) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;
    PhysicsSyncSystem sync(*world);
    SimulationConfig config;
    config.fixed_dt = 1.0f / 60.0f;
    config.max_substeps = 4;
    SimulationLoop loop(*world, sync, config);

    loop.tick(0.5f, scene); // clamped to 0.25 s -> four substeps, then dropped.
    CHECK(loop.substep_count() == 4);
    CHECK(world->step_count() == 4);
    CHECK(loop.dropped_frame_count() == 1);
    CHECK_NEAR(loop.accumulator(), 0.0f, 1.0e-6f);

    loop.tick(1.0f / 120.0f, scene);
    CHECK(loop.substep_count() == 4);
    CHECK_NEAR(loop.alpha(), 0.5f, 1.0e-3f);

    loop.tick(1.0f / 120.0f, scene);
    CHECK(loop.substep_count() == 5);
    CHECK(world->step_count() == 5);

    loop.pause();
    loop.tick(1.0f, scene);
    CHECK(loop.substep_count() == 5);
    loop.request_single_step();
    loop.tick(0.0f, scene);
    CHECK(loop.substep_count() == 6);
    CHECK(loop.paused());

    loop.resume();
    loop.set_fixed_dt(0.1f);
    CHECK_NEAR(loop.accumulator(), 0.0f, 1.0e-6f);
    loop.tick(0.25f, scene);
    CHECK(loop.substep_count() == 8);
}

TEST_CASE(physics_ecs_body_falls_teleports_and_is_cleaned_up) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;

    const Entity floor = add_ecs_box(scene, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
                                     Vec3{10.0f, 0.5f, 10.0f});
    const Entity box = add_ecs_box(scene, Vec3{0.0f, 5.0f, 0.0f}, MotionType::Dynamic,
                                   Vec3{0.25f, 0.25f, 0.25f});
    CHECK(floor != kInvalidEntity);
    CHECK(box != kInvalidEntity);

    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);

    for (int step = 0; step < 180; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }

    RigidBodyComponent& body = scene.registry().get<RigidBodyComponent>(box);
    REQUIRE(body.body.valid());
    CHECK_NEAR(scene.registry().get<TransformComponent>(box).local.position.y, 0.25f, 0.04f);
    CHECK(world->body_count() == 2);

    set_transform(scene, box, Vec3{0.0f, 3.0f, 0.0f});
    body.teleport_requested = true;
    loop.tick(1.0f / 60.0f, scene);
    const f32 teleported_y = scene.registry().get<TransformComponent>(box).local.position.y;
    CHECK(teleported_y > 2.8f);
    CHECK(teleported_y < 3.1f);

    scene.destroy(box);
    loop.tick(1.0f / 60.0f, scene);
    CHECK(world->body_count() == 1);
}

TEST_CASE(physics_interpolation_helpers_are_monotonic) {
    RigidBodyComponent body;
    body.prev_position = Vec3{0.0f, 0.0f, 0.0f};
    body.curr_position = Vec3{10.0f, 0.0f, 0.0f};
    body.prev_rotation = Quat::identity();
    body.curr_rotation = Quat::from_axis_angle(Vec3::unit_y(), 1.0f);

    CHECK_NEAR(interpolated_position(body, 0.0f).x, 0.0f, 1.0e-5f);
    CHECK_NEAR(interpolated_position(body, 0.5f).x, 5.0f, 1.0e-5f);
    CHECK_NEAR(interpolated_position(body, 1.0f).x, 10.0f, 1.0e-5f);

    const Quat half = interpolated_rotation(body, 0.5f);
    const f32 angle = 2.0f * std::acos(std::fabs(half.w));
    CHECK_NEAR(angle, 0.5f, 1.0e-3f);
}

TEST_CASE(physics_ecs_character_moves) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;

    add_ecs_box(scene, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static, Vec3{10.0f, 0.5f, 10.0f});

    const Entity character_entity = scene.create_with_transform();
    set_transform(scene, character_entity, Vec3{0.0f, 0.05f, 0.0f});
    CharacterComponent character;
    character.desired_velocity = Vec3{2.0f, 0.0f, 0.0f};
    scene.registry().emplace<CharacterComponent>(character_entity, character);

    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);

    for (int step = 0; step < 90; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }

    CharacterComponent& state = scene.registry().get<CharacterComponent>(character_entity);
    REQUIRE(state.character.valid());
    CHECK(state.on_ground);
    CHECK(scene.registry().get<TransformComponent>(character_entity).local.position.x > 1.0f);

    scene.destroy(character_entity);
    loop.tick(1.0f / 60.0f, scene);
    CHECK(world->character_count() == 0);
}
