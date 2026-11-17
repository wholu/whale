#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/SimulationLoop.h"
#include "whale/scene/TransformSystem.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"
#include "physics_test_utils.h"

#include <algorithm>
#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

constexpr f32 kStep = 1.0f / 60.0f;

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
    body.linear_damping = 0.0f;
    body.angular_damping = 0.0f;
    scene.registry().emplace<RigidBodyComponent>(entity, body);
    return entity;
}

[[nodiscard]] BodyHandle add_anchor(PhysicsWorld& world, const Vec3& position, u64 user_data) {
    return add_box(world, Vec3{0.1f, 0.1f, 0.1f}, position, MotionType::Static, Layer::Static, user_data);
}

[[nodiscard]] BodyHandle add_bob(PhysicsWorld& world, const Vec3& position, u64 user_data, f32 mass = 1.0f) {
    BodyDesc desc;
    desc.shape = ShapeDesc::box(Vec3{0.1f, 0.1f, 0.1f});
    desc.position = position;
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Dynamic;
    desc.mass = mass;
    desc.linear_damping = 0.0f;
    desc.angular_damping = 0.0f;
    desc.allow_sleep = false;
    desc.user_data = user_data;
    return world.create_body(desc);
}

[[nodiscard]] JointDesc hinge_desc(BodyHandle anchor, BodyHandle bob, const Vec3& anchor_position,
                                   const Vec3& bob_position) {
    JointDesc desc;
    desc.type = JointType::Hinge;
    desc.body_a = anchor;
    desc.body_b = bob;
    desc.pivot_a = Vec3{};
    desc.pivot_b = anchor_position - bob_position;
    desc.axis_a = Vec3::unit_z();
    desc.axis_b = Vec3::unit_z();
    desc.normal_a = Vec3::unit_x();
    desc.normal_b = Vec3::unit_x();
    return desc;
}

} // namespace

TEST_CASE(physics_hinge_pendulum_swings_under_gravity) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 10.0f, 0.0f}, make_user(1));
    const BodyHandle bob = add_bob(*world, Vec3{1.0f, 10.0f, 0.0f}, make_user(2));
    REQUIRE(anchor.valid());
    REQUIRE(bob.valid());

    const JointHandle joint =
        world->create_joint(hinge_desc(anchor, bob, Vec3{0.0f, 10.0f, 0.0f}, Vec3{1.0f, 10.0f, 0.0f}));
    REQUIRE(joint.valid());

    for (int step = 0; step < 60; ++step) {
        world->step(kStep);
    }

    const BodyState state = world->get_body_state(bob);
    CHECK(state.position.y < 9.80f);
    CHECK(state.position.y > 8.80f);
    CHECK_NEAR(distance(state.position, Vec3{0.0f, 10.0f, 0.0f}), 1.0f, 0.05f);

    const JointState joint_state = world->get_joint_state(joint);
    CHECK(joint_state.alive);
    CHECK(joint_state.type == JointType::Hinge);
    CHECK(std::fabs(joint_state.value) > 0.05f);
    CHECK(joint_state.linear_impulse >= 0.0f);
    CHECK(world->joint_count() == 1);
}

TEST_CASE(physics_world_anchored_hinge_swings) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle bob = add_bob(*world, Vec3{1.0f, 5.0f, 0.0f}, make_user(19));
    REQUIRE(bob.valid());

    JointDesc desc;
    desc.type = JointType::Hinge;
    desc.body_a = bob;
    desc.body_b = kInvalidBody; // world anchor
    desc.pivot_a = Vec3{-1.0f, 0.0f, 0.0f};
    desc.pivot_b = Vec3{0.0f, 5.0f, 0.0f}; // world space when body_b is invalid
    desc.axis_a = desc.axis_b = Vec3::unit_z();
    desc.normal_a = desc.normal_b = Vec3::unit_x();
    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 60; ++step) {
        world->step(kStep);
    }

    const BodyState body = world->get_body_state(bob);
    CHECK(body.position.y < 4.9f);
    CHECK_NEAR(distance(body.position, Vec3{0.0f, 5.0f, 0.0f}), 1.0f, 0.06f);
    CHECK(world->get_joint_state(joint).alive);
}

TEST_CASE(physics_hinge_door_stops_at_limit) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(3));
    const BodyHandle door = add_bob(*world, Vec3{1.0f, 5.0f, 0.0f}, make_user(4));
    REQUIRE(anchor.valid());
    REQUIRE(door.valid());

    JointDesc desc = hinge_desc(anchor, door, Vec3{0.0f, 5.0f, 0.0f}, Vec3{1.0f, 5.0f, 0.0f});
    desc.limits = true;
    desc.limit_min = -0.6f;
    desc.limit_max = 0.6f;
    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 240; ++step) {
        world->step(kStep);
    }

    const JointState state = world->get_joint_state(joint);
    CHECK(state.alive);
    CHECK(state.value <= -0.50f);
    CHECK(state.value >= -0.66f);

    const BodyState body = world->get_body_state(door);
    CHECK(body.position.y < 4.70f);
    CHECK_NEAR(distance(body.position, Vec3{0.0f, 5.0f, 0.0f}), 1.0f, 0.08f);
}

TEST_CASE(physics_slider_motor_reaches_target) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3{0.0f, 0.0f, 0.0f});

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 0.0f, 0.0f}, make_user(5));
    const BodyHandle slider = add_bob(*world, Vec3{0.5f, 0.0f, 0.0f}, make_user(6));
    REQUIRE(anchor.valid());
    REQUIRE(slider.valid());

    JointDesc desc;
    desc.type = JointType::Slider;
    desc.body_a = anchor;
    desc.body_b = slider;
    desc.pivot_a = Vec3{};
    desc.pivot_b = Vec3{-0.5f, 0.0f, 0.0f};
    desc.axis_a = Vec3::unit_x();
    desc.axis_b = Vec3::unit_x();
    desc.normal_a = Vec3::unit_y();
    desc.normal_b = Vec3::unit_y();
    desc.limits = true;
    desc.limit_min = -2.0f;
    desc.limit_max = 2.0f;
    desc.motor.mode = JointMotorMode::Position;
    desc.motor.target_position = 1.0f;
    desc.motor.max_force = 200.0f;
    desc.motor.frequency = 2.0f;
    desc.motor.damping = 1.0f;

    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 180; ++step) {
        world->step(kStep);
    }

    const JointState state = world->get_joint_state(joint);
    CHECK(state.alive);
    CHECK_NEAR(state.value, 1.0f, 0.05f);

    const BodyState body = world->get_body_state(slider);
    CHECK_NEAR(body.position.x, 1.5f, 0.06f);
    CHECK_NEAR(body.position.y, 0.0f, 0.02f);
    CHECK_NEAR(body.position.z, 0.0f, 0.02f);
}

TEST_CASE(physics_hinge_velocity_motor_drives_angle) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3{0.0f, 0.0f, 0.0f});

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(17));
    const BodyHandle door = add_bob(*world, Vec3{1.0f, 5.0f, 0.0f}, make_user(18));
    REQUIRE(anchor.valid());
    REQUIRE(door.valid());

    JointDesc desc = hinge_desc(anchor, door, Vec3{0.0f, 5.0f, 0.0f}, Vec3{1.0f, 5.0f, 0.0f});
    desc.motor.mode = JointMotorMode::Velocity;
    desc.motor.target_velocity = 1.0f;
    desc.motor.max_torque = 50.0f;
    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 90; ++step) {
        world->step(kStep);
    }

    const JointState state = world->get_joint_state(joint);
    CHECK(state.alive);
    CHECK(state.value > 1.0f);
    CHECK(state.angular_impulse > 0.0f);
    CHECK_NEAR(distance(world->get_body_state(door).position, Vec3{0.0f, 5.0f, 0.0f}), 1.0f, 0.06f);
}

TEST_CASE(physics_distance_constraint_keeps_distance) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(7));
    const BodyHandle bob = add_bob(*world, Vec3{1.0f, 4.0f, 0.0f}, make_user(8));
    REQUIRE(anchor.valid());
    REQUIRE(bob.valid());

    JointDesc desc;
    desc.type = JointType::Distance;
    desc.body_a = anchor;
    desc.body_b = bob;
    desc.pivot_a = Vec3{};
    desc.pivot_b = Vec3{};
    desc.limits = true;
    desc.min_distance = 1.41421356f;
    desc.max_distance = 1.41421356f;

    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 180; ++step) {
        world->step(kStep);
    }

    const JointState state = world->get_joint_state(joint);
    CHECK(state.alive);
    CHECK_NEAR(state.value, 1.41421356f, 0.03f);

    const BodyState body = world->get_body_state(bob);
    CHECK(body.position.y < 4.2f);
    CHECK_NEAR(distance(body.position, Vec3{0.0f, 5.0f, 0.0f}), 1.41421356f, 0.04f);
}

TEST_CASE(physics_joint_break_threshold_disables_constraint) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(9));
    const BodyHandle bob = add_bob(*world, Vec3{1.0f, 4.0f, 0.0f}, make_user(10));
    REQUIRE(anchor.valid());
    REQUIRE(bob.valid());

    JointDesc desc;
    desc.type = JointType::Distance;
    desc.body_a = anchor;
    desc.body_b = bob;
    desc.pivot_a = Vec3{};
    desc.pivot_b = Vec3{};
    desc.break_force = 2.0f; // Weight is 9.81 N, so the joint must break.
    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());

    for (int step = 0; step < 20; ++step) {
        world->step(kStep);
    }

    const JointState state = world->get_joint_state(joint);
    CHECK(state.alive);
    CHECK(state.broken);
    CHECK(!state.enabled);
    CHECK(state.force > 2.0f);
    CHECK(world->joint_count() == 1);

    const f32 y_before = world->get_body_state(bob).position.y;
    for (int step = 0; step < 30; ++step) {
        world->step(kStep);
    }
    CHECK(world->get_body_state(bob).position.y < y_before - 0.5f);

    // A high threshold keeps the same setup intact.
    const BodyHandle anchor2 = add_anchor(*world, Vec3{10.0f, 5.0f, 0.0f}, make_user(11));
    const BodyHandle bob2 = add_bob(*world, Vec3{11.0f, 4.0f, 0.0f}, make_user(12));
    REQUIRE(anchor2.valid());
    REQUIRE(bob2.valid());
    JointDesc strong = desc;
    strong.body_a = anchor2;
    strong.body_b = bob2;
    strong.break_force = 100.0f;
    const JointHandle strong_joint = world->create_joint(strong);
    REQUIRE(strong_joint.valid());

    for (int step = 0; step < 20; ++step) {
        world->step(kStep);
    }
    CHECK(!world->get_joint_state(strong_joint).broken);
    CHECK(world->get_joint_state(strong_joint).enabled);
}

TEST_CASE(physics_collide_connected_toggle_filters_contacts) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3{0.0f, 0.0f, 0.0f});

    const BodyHandle a = add_bob(*world, Vec3{0.0f, 0.0f, 0.0f}, make_user(30));
    const BodyHandle b = add_bob(*world, Vec3{0.1f, 0.0f, 0.0f}, make_user(31));
    REQUIRE(a.valid());
    REQUIRE(b.valid());

    JointDesc filtered;
    filtered.type = JointType::Fixed;
    filtered.body_a = a;
    filtered.body_b = b;
    filtered.pivot_a = Vec3{};
    filtered.pivot_b = Vec3{};
    filtered.collide_connected = false;
    const JointHandle filtered_joint = world->create_joint(filtered);
    REQUIRE(filtered_joint.valid());

    const BodyHandle c = add_bob(*world, Vec3{10.0f, 0.0f, 0.0f}, make_user(32));
    const BodyHandle d = add_bob(*world, Vec3{10.1f, 0.0f, 0.0f}, make_user(33));
    REQUIRE(c.valid());
    REQUIRE(d.valid());

    JointDesc colliding = filtered;
    colliding.body_a = c;
    colliding.body_b = d;
    colliding.collide_connected = true;
    const JointHandle colliding_joint = world->create_joint(colliding);
    REQUIRE(colliding_joint.valid());

    bool saw_filtered_pair = false;
    bool saw_colliding_pair = false;
    for (int step = 0; step < 10; ++step) {
        world->step(kStep);
        for (const ContactEvent& event : world->take_contact_events()) {
            const u64 low = std::min(event.user_a, event.user_b);
            const u64 high = std::max(event.user_a, event.user_b);
            if (low == make_user(30) && high == make_user(31)) {
                saw_filtered_pair = true;
            }
            if (low == make_user(32) && high == make_user(33)) {
                saw_colliding_pair = true;
            }
        }
    }

    CHECK(!saw_filtered_pair);
    CHECK(saw_colliding_pair);
    CHECK(!world->get_joint_state(filtered_joint).broken);
    CHECK(!world->get_joint_state(colliding_joint).broken);

    // Removing the joint re-enables the pair, so the overlap is resolved.
    world->destroy_joint(filtered_joint);
    bool saw_filtered_pair_after_removal = false;
    for (int step = 0; step < 20; ++step) {
        world->step(kStep);
        for (const ContactEvent& event : world->take_contact_events()) {
            const u64 low = std::min(event.user_a, event.user_b);
            const u64 high = std::max(event.user_a, event.user_b);
            if (low == make_user(30) && high == make_user(31)) {
                saw_filtered_pair_after_removal = true;
            }
        }
    }
    CHECK(saw_filtered_pair_after_removal);
}

TEST_CASE(physics_joint_stale_handles_are_invalidated_with_bodies) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(13));
    const BodyHandle bob = add_bob(*world, Vec3{1.0f, 4.0f, 0.0f}, make_user(14));
    const JointHandle joint =
        world->create_joint(hinge_desc(anchor, bob, Vec3{0.0f, 5.0f, 0.0f}, Vec3{1.0f, 4.0f, 0.0f}));
    REQUIRE(joint.valid());

    world->step(kStep);
    CHECK(world->joint_alive(joint));
    CHECK(world->joint_count() == 1);

    world->destroy_body(bob);
    CHECK(!world->joint_alive(joint));
    world->step(kStep);
    CHECK(world->joint_count() == 0);
    CHECK(!world->get_joint_state(joint).alive);

    // The joint slot is reusable, but the old generation stays dead.
    const BodyHandle anchor2 = add_anchor(*world, Vec3{2.0f, 5.0f, 0.0f}, make_user(15));
    const BodyHandle bob2 = add_bob(*world, Vec3{3.0f, 4.0f, 0.0f}, make_user(16));
    const JointHandle replacement =
        world->create_joint(hinge_desc(anchor2, bob2, Vec3{2.0f, 5.0f, 0.0f}, Vec3{3.0f, 4.0f, 0.0f}));
    REQUIRE(replacement.valid());
    world->step(kStep);
    CHECK(replacement.index == joint.index);
    CHECK(replacement.generation != joint.generation);
    CHECK(world->joint_alive(replacement));
    CHECK(!world->joint_alive(joint));
}

TEST_CASE(physics_fixed_point_cone_sixdof_swingtwist_create) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3{0.0f, 0.0f, 0.0f});

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 5.0f, 0.0f}, make_user(40));
    REQUIRE(anchor.valid());

    constexpr int kTypes = 5;
    const JointType types[kTypes] = {JointType::Fixed, JointType::Point, JointType::Cone,
                                     JointType::SixDOF, JointType::SwingTwist};
    JointHandle joints[kTypes];
    for (int index = 0; index < kTypes; ++index) {
        const f32 x = static_cast<f32>(index) * 3.0f;
        const BodyHandle body = add_bob(*world, Vec3{x + 1.0f, 5.0f, 0.0f},
                                         make_user(41 + static_cast<u64>(index)));
        REQUIRE(body.valid());

        JointDesc desc;
        desc.type = types[index];
        desc.body_a = anchor;
        desc.body_b = body;
        desc.pivot_a = Vec3{x, 0.0f, 0.0f};
        desc.pivot_b = Vec3{-1.0f, 0.0f, 0.0f};
        desc.axis_a = desc.axis_b = Vec3::unit_z();
        desc.normal_a = desc.normal_b = Vec3::unit_x();
        desc.half_cone_angle = 0.3f;
        desc.swing_normal_half_angle = 0.3f;
        desc.swing_plane_half_angle = 0.3f;
        desc.twist_min = -0.3f;
        desc.twist_max = 0.3f;
        joints[index] = world->create_joint(desc);
        REQUIRE(joints[index].valid());
    }

    for (int step = 0; step < 30; ++step) {
        world->step(kStep);
    }

    CHECK(world->joint_count() == static_cast<u32>(kTypes));
    for (int index = 0; index < kTypes; ++index) {
        CHECK(world->joint_alive(joints[index]));
        CHECK(world->get_joint_state(joints[index]).type == types[index]);
        CHECK(!world->get_joint_state(joints[index]).broken);
    }
}

TEST_CASE(physics_ecs_joint_serialization_remaps_entities) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    Scene scene;
    const Entity anchor = add_ecs_box(scene, Vec3{0.0f, 5.0f, 0.0f}, MotionType::Static,
                                      Vec3{0.1f, 0.1f, 0.1f});
    const Entity bob = add_ecs_box(scene, Vec3{1.0f, 4.0f, 0.0f}, MotionType::Dynamic,
                                   Vec3{0.1f, 0.1f, 0.1f});
    const Entity joint_entity = scene.create();

    JointComponent authored;
    authored.body_a = anchor;
    authored.body_b = bob;
    authored.settings.type = JointType::Hinge;
    authored.settings.pivot_a = Vec3{};
    authored.settings.pivot_b = Vec3{-1.0f, 1.0f, 0.0f};
    authored.settings.axis_a = authored.settings.axis_b = Vec3::unit_z();
    authored.settings.normal_a = authored.settings.normal_b = Vec3::unit_x();
    scene.registry().emplace<JointComponent>(joint_entity, authored);

    const std::vector<u8> bytes = save_scene(scene, scene.components());
    REQUIRE(!bytes.empty());

    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));

    Entity loaded_joint = kInvalidEntity;
    loaded.registry().each_entity([&](Entity entity) {
        if (loaded.registry().has<JointComponent>(entity)) {
            loaded_joint = entity;
        }
    });
    REQUIRE(loaded_joint != kInvalidEntity);

    JointComponent& remapped = loaded.registry().get<JointComponent>(loaded_joint);
    CHECK(loaded.registry().valid(remapped.body_a));
    CHECK(loaded.registry().valid(remapped.body_b));
    CHECK(remapped.settings.type == JointType::Hinge);
    CHECK_NEAR(remapped.settings.pivot_b.x, -1.0f, 1.0e-6f);
    CHECK_NEAR(remapped.settings.pivot_b.y, 1.0f, 1.0e-6f);
    CHECK(!remapped.settings.body_a.valid());
    CHECK(!remapped.settings.body_b.valid());

    // Recreate rigid bodies from the loaded transforms and let the sync
    // system rebuild the joint from the remapped entity links.
    const auto restore_body = [&loaded](Entity entity, MotionType motion) {
        const Transform& local = loaded.registry().get<TransformComponent>(entity).local;
        RigidBodyComponent body;
        body.motion = motion;
        body.layer = motion == MotionType::Static ? Layer::Static : Layer::Dynamic;
        body.shape = ShapeDesc::box(Vec3{0.1f, 0.1f, 0.1f});
        body.mass = motion == MotionType::Dynamic ? 1.0f : 0.0f;
        body.body = kInvalidBody;
        body.prev_position = local.position;
        body.curr_position = local.position;
        body.prev_rotation = local.rotation;
        body.curr_rotation = local.rotation;
        loaded.registry().emplace<RigidBodyComponent>(entity, body);
    };
    restore_body(remapped.body_a, MotionType::Static);
    restore_body(remapped.body_b, MotionType::Dynamic);

    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);
    for (int step = 0; step < 3; ++step) {
        loop.tick(kStep, loaded);
    }

    CHECK(world->joint_count() == 1);
    CHECK(remapped.joint.valid());
    CHECK(remapped.settings.body_a.valid());
    CHECK(remapped.settings.body_b.valid());
}

TEST_CASE(physics_one_hundred_joint_chain_smoke) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle anchor = add_anchor(*world, Vec3{0.0f, 10.0f, 0.0f}, make_user(20));
    REQUIRE(anchor.valid());

    constexpr int kLinks = 100;
    BodyHandle previous = anchor;
    for (int index = 0; index < kLinks; ++index) {
        const Vec3 position{static_cast<f32>(index + 1), 10.0f, 0.0f};
        const BodyHandle body = add_bob(*world, position, make_user(21 + static_cast<u64>(index)));
        REQUIRE(body.valid());

        JointDesc desc;
        desc.type = JointType::Point;
        desc.body_a = previous;
        desc.body_b = body;
        desc.pivot_a = Vec3{0.5f, 0.0f, 0.0f};
        desc.pivot_b = Vec3{-0.5f, 0.0f, 0.0f};
        const JointHandle joint = world->create_joint(desc);
        REQUIRE(joint.valid());
        previous = body;
    }

    for (int step = 0; step < 60; ++step) {
        world->step(kStep);
    }

    CHECK(world->joint_count() == static_cast<u32>(kLinks));
    for (u32 slot = 0; slot < world->joint_slot_count(); ++slot) {
        CHECK(world->joint_handle_at(slot).valid());
    }
    for (u32 slot = 0; slot < world->body_slot_count(); ++slot) {
        const BodyHandle handle = world->body_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }
        const BodyState state = world->get_body_state(handle);
        CHECK(std::isfinite(state.position.x));
        CHECK(std::isfinite(state.position.y));
        CHECK(std::isfinite(state.position.z));
    }
}

TEST_CASE(physics_ecs_joint_lifecycle_and_remap) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;

    const Entity anchor =
        add_ecs_box(scene, Vec3{0.0f, 5.0f, 0.0f}, MotionType::Static, Vec3{0.1f, 0.1f, 0.1f});
    const Entity bob =
        add_ecs_box(scene, Vec3{1.0f, 4.0f, 0.0f}, MotionType::Dynamic, Vec3{0.1f, 0.1f, 0.1f});
    const Entity joint_entity = scene.create();

    JointComponent component;
    component.body_a = anchor;
    component.body_b = bob;
    component.settings.type = JointType::Distance;
    component.settings.min_distance = 1.41421356f;
    component.settings.max_distance = 1.41421356f;
    component.settings.limits = true;
    scene.registry().emplace<JointComponent>(joint_entity, component);

    PhysicsSyncSystem sync(*world);
    SimulationLoop loop(*world, sync);
    loop.tick(kStep, scene);
    loop.tick(kStep, scene);

    JointComponent& live = scene.registry().get<JointComponent>(joint_entity);
    REQUIRE(live.joint.valid());
    CHECK(world->joint_count() == 1);
    CHECK(live.settings.body_a.valid());
    CHECK(live.settings.body_b.valid());

    // Simulate a load: runtime handles are gone, authored entity links remain.
    const JointHandle old_joint = live.joint;
    live.joint = kInvalidJoint;
    live.settings.body_a = kInvalidBody;
    live.settings.body_b = kInvalidBody;
    loop.tick(kStep, scene);
    CHECK(live.joint.valid());
    CHECK(live.joint != old_joint);
    CHECK(!world->joint_alive(old_joint));
    CHECK(world->joint_count() == 1);

    // Destroying the joint entity removes the constraint on the next tick.
    scene.destroy(joint_entity);
    loop.tick(kStep, scene);
    CHECK(world->joint_count() == 0);

    // Destroying a body removes the joint through the physics flush.
    const Entity joint_entity2 = scene.create();
    JointComponent second;
    second.body_a = anchor;
    second.body_b = bob;
    second.settings.type = JointType::Hinge;
    second.settings.axis_a = Vec3::unit_z();
    second.settings.axis_b = Vec3::unit_z();
    second.settings.pivot_a = Vec3{0.0f, 0.0f, 0.0f};
    second.settings.pivot_b = Vec3{-1.0f, 1.0f, 0.0f};
    scene.registry().emplace<JointComponent>(joint_entity2, second);
    loop.tick(kStep, scene);
    REQUIRE(world->joint_count() == 1);

    scene.destroy(bob);
    loop.tick(kStep, scene);
    CHECK(world->joint_count() == 0);
    CHECK(!scene.registry().get<JointComponent>(joint_entity2).joint.valid());
}
