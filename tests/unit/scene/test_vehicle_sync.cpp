#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/SimulationLoop.h"
#include "whale/scene/TransformSystem.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"
#include "physics_test_utils.h"

#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

void set_transform(Scene& scene, Entity entity, const Vec3& position, f32 yaw) {
    Transform local = scene.registry().get<TransformComponent>(entity).local;
    local.position = position;
    local.rotation = Quat::from_axis_angle(Vec3::unit_y(), yaw);
    scene.transforms().set_local(entity, local);
}

Entity add_floor(Scene& scene) {
    const Entity entity = scene.create_with_transform();
    set_transform(scene, entity, Vec3{0.0f, -0.5f, 0.0f}, 0.0f);
    RigidBodyComponent body;
    body.motion = MotionType::Static;
    body.layer = Layer::Static;
    body.shape = ShapeDesc::box(Vec3{150.0f, 0.5f, 150.0f});
    body.friction = 1.0f;
    scene.registry().emplace<RigidBodyComponent>(entity, body);
    return entity;
}

Entity add_vehicle(Scene& scene, const Vec3& position, f32 yaw) {
    const Entity entity = scene.create_with_transform();
    set_transform(scene, entity, position, yaw);

    const BodyDesc preset = default_vehicle_body();
    RigidBodyComponent body;
    body.motion = preset.motion;
    body.layer = preset.layer;
    body.shape = preset.shape;
    body.mass = preset.mass;
    body.center_of_mass_offset = preset.center_of_mass_offset;
    body.friction = preset.friction;
    body.allow_sleep = preset.allow_sleep;
    scene.registry().emplace<RigidBodyComponent>(entity, body);

    VehicleComponent vehicle;
    scene.registry().emplace<VehicleComponent>(entity, vehicle);
    return entity;
}

} // namespace

TEST_CASE(scene_vehicle_component_creates_a_jolt_vehicle) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;
    add_floor(scene);
    const Entity entity = add_vehicle(scene, Vec3{0.0f, 1.1f, 0.0f}, 0.0f);
    REQUIRE(entity != kInvalidEntity);

    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);

    for (int step = 0; step < 120; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }

    VehicleComponent& vehicle = scene.registry().get<VehicleComponent>(entity);
    REQUIRE(vehicle.vehicle.valid());
    CHECK(world->vehicle_alive(vehicle.vehicle));
    CHECK(world->vehicle_count() == 1u);
    CHECK(vehicle.settings.body == scene.registry().get<RigidBodyComponent>(entity).body);
    CHECK(vehicle.state.alive);
    CHECK(vehicle.state.wheel_count == 4u);
    CHECK(vehicle.wheel_count == 4u);
    CHECK(vehicle.state.speed > -0.5f);
    CHECK(vehicle.state.speed < 0.5f);

    u32 contacts = 0;
    for (u32 wheel = 0; wheel < vehicle.wheel_count; ++wheel) {
        if (vehicle.wheels[wheel].has_contact) {
            ++contacts;
        }
    }
    CHECK(contacts == 4u);
    CHECK(scene.registry().get<TransformComponent>(entity).local.position.y > 0.35f);
}

TEST_CASE(scene_vehicle_input_drives_transform_and_wheel_state) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;
    add_floor(scene);
    const Entity entity = add_vehicle(scene, Vec3{0.0f, 1.1f, 20.0f}, 0.0f);
    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);

    for (int step = 0; step < 60; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }
    VehicleComponent& vehicle = scene.registry().get<VehicleComponent>(entity);
    REQUIRE(vehicle.vehicle.valid());

    const f32 start_z = scene.registry().get<TransformComponent>(entity).local.position.z;
    vehicle.input.forward = 1.0f;
    for (int step = 0; step < 240; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }

    CHECK(vehicle.state.speed > 12.0f);
    CHECK(vehicle.state.gear > 0);
    const f32 end_z = scene.registry().get<TransformComponent>(entity).local.position.z;
    // -Z is forward.
    CHECK(end_z < start_z - 5.0f);
    CHECK(vehicle.wheels[2].angular_velocity > 1.0f); // rear-left is driven
}

TEST_CASE(scene_vehicle_survives_entity_destruction) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;
    add_floor(scene);
    const Entity entity = add_vehicle(scene, Vec3{0.0f, 1.1f, 0.0f}, 0.0f);
    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);

    for (int step = 0; step < 60; ++step) {
        loop.tick(1.0f / 60.0f, scene);
    }
    const VehicleHandle handle = scene.registry().get<VehicleComponent>(entity).vehicle;
    REQUIRE(handle.valid());
    REQUIRE(world->vehicle_count() == 1u);

    scene.destroy(entity);
    loop.tick(1.0f / 60.0f, scene);

    CHECK(!world->vehicle_alive(handle));
    CHECK(world->vehicle_count() == 0u);
    CHECK(world->body_count() == 1u); // only the static floor remains
}
