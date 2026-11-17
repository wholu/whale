#include "physics_test_utils.h"
#include "whale/physics/PhysicsSnapshot.h"
#include "whale/physics/PhysicsWorld.h"

#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

BodyHandle add_floor(PhysicsWorld& world, u64 user_data = make_user(1)) {
    return add_box(world, Vec3{10.0f, 0.5f, 10.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
                   Layer::Static, user_data);
}

} // namespace

TEST_CASE(physics_layers_pair_matrix) {
    CHECK(!layers_collide(Layer::Static, Layer::Static));
    CHECK(layers_collide(Layer::Static, Layer::Dynamic));
    CHECK(layers_collide(Layer::Static, Layer::Character));
    CHECK(layers_collide(Layer::Static, Layer::Debris));
    CHECK(!layers_collide(Layer::Static, Layer::Sensor));
    CHECK(layers_collide(Layer::Dynamic, Layer::Dynamic));
    CHECK(layers_collide(Layer::Dynamic, Layer::Character));
    CHECK(layers_collide(Layer::Dynamic, Layer::Sensor));
    CHECK(layers_collide(Layer::Dynamic, Layer::Debris));
    CHECK(!layers_collide(Layer::Character, Layer::Character));
    CHECK(layers_collide(Layer::Character, Layer::Sensor));
    CHECK(!layers_collide(Layer::Sensor, Layer::Sensor));
    CHECK(!layers_collide(Layer::Debris, Layer::Debris));
    CHECK(!layers_collide(Layer::Sensor, Layer::Debris));
}

TEST_CASE(physics_snapshot_captures_and_restores_body_state) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);
    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 5.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(2));
    REQUIRE(box.valid());

    world->step(1.0f / 60.0f); // commit authored bodies into the physics system
    const BodyState captured = world->get_body_state(box);
    const PhysicsSnapshot snapshot = PhysicsSnapshot::capture(*world);
    std::printf("SNAPSHOT bodies=%u world_count=%u\n", static_cast<unsigned>(snapshot.bodies.size()), world->body_count());
    REQUIRE(snapshot.bodies.size() == 2u);
    // Ordered by user_data so a snapshot is deterministic across slot reuse.
    CHECK(snapshot.bodies[0].user_data < snapshot.bodies[1].user_data);

    world->set_body_position(box, Vec3{5.0f, 5.0f, 5.0f}, Quat::identity(), true);
    world->set_body_linear_velocity(box, Vec3{1.0f, 2.0f, 3.0f});
    world->set_body_angular_velocity(box, Vec3{0.5f, 0.0f, 0.0f});
    CHECK_NEAR(world->get_body_state(box).position.x, 5.0, 1.0e-4);

    CHECK(snapshot.restore(*world) == 2u);
    const BodyState restored = world->get_body_state(box);
    CHECK_NEAR(restored.position.x, captured.position.x, 1.0e-4);
    CHECK_NEAR(restored.position.y, captured.position.y, 1.0e-4);
    CHECK_NEAR(restored.rotation.w, captured.rotation.w, 1.0e-4);
    CHECK_NEAR(restored.linear_velocity.y, captured.linear_velocity.y, 1.0e-4);
    CHECK_NEAR(restored.angular_velocity.x, captured.angular_velocity.x, 1.0e-4);
}

TEST_CASE(physics_snapshot_captures_and_restores_joint_state) {
    auto world = make_world();
    const BodyHandle anchor = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 2.0f, 0.0f},
                                      MotionType::Static, Layer::Static, 400);
    const BodyHandle bob = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{1.0f, 2.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, 401);
    REQUIRE(anchor.valid());
    REQUIRE(bob.valid());

    JointDesc desc;
    desc.type = JointType::Hinge;
    desc.body_a = anchor;
    desc.body_b = bob;
    desc.axis_a = Vec3::unit_z();
    desc.axis_b = Vec3::unit_z();
    desc.normal_a = Vec3::unit_x();
    desc.normal_b = Vec3::unit_x();
    const JointHandle joint = world->create_joint(desc);
    REQUIRE(joint.valid());
    world->flush_before_step();

    const JointState live = world->get_joint_state(joint);
    const PhysicsSnapshot snapshot = PhysicsSnapshot::capture(*world);
    CHECK(snapshot.joint_count() == 1u);
    REQUIRE(!snapshot.joints.empty());
    CHECK(snapshot.joints[0].user_data == world->joint_user_data(joint));
    CHECK(snapshot.joints[0].state.type == live.type);
    CHECK(snapshot.joints[0].state.enabled == live.enabled);
    CHECK_NEAR(snapshot.joints[0].state.value, live.value, 1.0e-6);

    // Restoring a snapshot with live joints is safe and keeps them alive.
    CHECK(snapshot.restore(*world) == 2u);
    CHECK(world->joint_alive(joint));
    CHECK(world->get_joint_state(joint).enabled == live.enabled);
}

TEST_CASE(physics_falling_box_lands_and_sleeps) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 5.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(2));
    REQUIRE(box.valid());

    for (int step = 0; step < 180; ++step) {
        world->step(1.0f / 60.0f);
    }

    const BodyState state = world->get_body_state(box);
    CHECK_NEAR(state.position.y, 0.25f, 0.03f);
    CHECK(std::fabs(state.linear_velocity.y) < 0.05f);
    CHECK_NEAR(state.position.x, 0.0f, 0.02f);
    CHECK_NEAR(state.position.z, 0.0f, 0.02f);
    CHECK(!state.active);
}

TEST_CASE(physics_stack_is_stable) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    constexpr int kRows = 3;
    constexpr int kColumns = 2;
    BodyHandle boxes[kRows * kColumns];
    Vec3 initial[kRows * kColumns];

    for (int row = 0; row < kRows; ++row) {
        for (int column = 0; column < kColumns; ++column) {
            const int index = row * kColumns + column;
            initial[index] =
                Vec3{static_cast<f32>(column) * 0.55f, 0.25f + static_cast<f32>(row) * 0.5f, 0.0f};
            boxes[index] = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, initial[index], MotionType::Dynamic,
                                   Layer::Dynamic, make_user(10 + static_cast<u64>(index)), false, 0.8f);
            REQUIRE(boxes[index].valid());
        }
    }

    for (int step = 0; step < 240; ++step) {
        world->step(1.0f / 60.0f);
    }

    for (int index = 0; index < kRows * kColumns; ++index) {
        const BodyState state = world->get_body_state(boxes[index]);
        CHECK_NEAR(state.position.x, initial[index].x, 0.02f);
        CHECK_NEAR(state.position.y, initial[index].y, 0.02f);
        CHECK_NEAR(state.position.z, initial[index].z, 0.02f);
    }
    CHECK(!world->get_body_state(boxes[kRows * kColumns - 1]).active);
}

TEST_CASE(physics_sensor_does_not_push) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    // A large static trigger volume overlaps the fall path.
    add_box(*world, Vec3{1.5f, 1.5f, 1.5f}, Vec3{0.0f, 1.5f, 0.0f}, MotionType::Static, Layer::Sensor,
            make_user(20), true);

    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 4.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(21));
    REQUIRE(box.valid());

    bool saw_sensor_contact = false;
    for (int step = 0; step < 180; ++step) {
        world->step(1.0f / 60.0f);
        const Array<ContactEvent> events = world->take_contact_events();
        for (const ContactEvent& event : events) {
            if ((event.user_a == make_user(20) && event.user_b == make_user(21)) ||
                (event.user_a == make_user(21) && event.user_b == make_user(20))) {
                saw_sensor_contact = true;
            }
        }
    }

    CHECK_NEAR(world->get_body_state(box).position.y, 0.25f, 0.03f);
    CHECK(saw_sensor_contact);
}

TEST_CASE(physics_contact_pairs_survive_drain_and_subshape_contacts) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const Vec3 vertices[] = {
        {-2.0f, 0.0f, -2.0f}, {-2.0f, 0.0f, 2.0f}, {2.0f, 0.0f, 2.0f}, {2.0f, 0.0f, -2.0f}};
    const u32 indices[] = {0, 1, 2, 0, 2, 3};
    const u64 mesh_id = world->register_mesh(vertices, 4, indices, 2);
    REQUIRE(mesh_id != 0);

    BodyDesc ground;
    ground.shape = ShapeDesc::mesh(mesh_id);
    ground.motion = MotionType::Static;
    ground.layer = Layer::Static;
    ground.user_data = make_user(77);
    REQUIRE(world->create_body(ground).valid());
    BodyDesc box_desc;
    box_desc.shape = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});
    box_desc.position = Vec3{0.0f, 2.0f, 0.0f};
    box_desc.motion = MotionType::Dynamic;
    box_desc.layer = Layer::Dynamic;
    box_desc.user_data = make_user(88);
    // Keep the contact alive until the explicit removal below; Jolt emits
    // OnContactRemoved when a body falls asleep.
    box_desc.allow_sleep = false;
    const BodyHandle box = world->create_body(box_desc);
    REQUIRE(box.valid());

    bool saw_added = false;
    for (int step = 0; step < 120; ++step) {
        world->step(1.0f / 60.0f);
        for (const ContactEvent& event : world->take_contact_events()) {
            if (event.phase == ContactPhase::Added && event.user_a == make_user(77) &&
                event.user_b == make_user(88)) {
                saw_added = true;
            }
        }
    }
    CHECK(saw_added);

    // Contacts were drained every step. Removing the body must still produce a
    // matching Removed event from the cached sub-shape pair state.
    world->destroy_body(box);
    bool saw_removed = false;
    for (int step = 0; step < 5; ++step) {
        world->step(1.0f / 60.0f);
        for (const ContactEvent& event : world->take_contact_events()) {
            if (event.phase == ContactPhase::Removed && event.user_a == make_user(77) &&
                event.user_b == make_user(88)) {
                saw_removed = true;
            }
        }
    }
    CHECK(saw_removed);
}

TEST_CASE(physics_contact_events_carry_point_normal_and_impulse) {
    PhysicsConfig config = fast_config();
    auto world = make_world(config);
    REQUIRE(world != nullptr);
    add_floor(*world);

    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 2.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(21));
    REQUIRE(box.valid());

    bool found = false;
    ContactEvent impact;
    for (int step = 0; step < 180 && !found; ++step) {
        world->step(1.0f / 60.0f);
        for (const ContactEvent& event : world->take_contact_events()) {
            if (event.phase != ContactPhase::Added) {
                continue;
            }
            const bool floor_pair = (event.user_a == make_user(1) && event.user_b == make_user(21)) ||
                                    (event.user_a == make_user(21) && event.user_b == make_user(1));
            if (floor_pair && event.impulse > 0.0f) {
                impact = event;
                found = true;
                break;
            }
        }
    }

    REQUIRE(found);
    // The pair is canonical: user_a <= user_b, normal points from A to B.
    CHECK(impact.user_a == make_user(1));
    CHECK(impact.user_b == make_user(21));
    CHECK(impact.impulse > 0.0f);
    CHECK(impact.contact_points > 0);
    CHECK(std::isfinite(impact.point.x));
    CHECK(std::isfinite(impact.point.y));
    CHECK(std::isfinite(impact.point.z));
    CHECK(std::isfinite(impact.normal.x));
    CHECK(std::isfinite(impact.normal.y));
    CHECK(std::isfinite(impact.normal.z));
    CHECK_NEAR(length(impact.normal), 1.0f, 1.0e-3f);
}

TEST_CASE(physics_pending_impulses_replay_at_the_next_flush) {
    PhysicsConfig config = fast_config();
    config.gravity = Vec3{0.0f, 0.0f, 0.0f};
    auto world = make_world(config);
    REQUIRE(world != nullptr);

    BodyDesc desc;
    desc.shape = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Dynamic;
    desc.mass = 2.0f;
    desc.user_data = make_user(1);
    const BodyHandle linear = world->create_body(desc);
    REQUIRE(linear.valid());
    world->add_linear_impulse(linear, Vec3{2.0f, 0.0f, 0.0f});
    CHECK_NEAR(length(world->get_body_state(linear).linear_velocity), 0.0f, 1.0e-6f);
    world->flush_before_step();
    CHECK_NEAR(world->get_body_state(linear).linear_velocity.x, 1.0f, 1.0e-5f);

    desc.user_data = make_user(2);
    const BodyHandle lever = world->create_body(desc);
    REQUIRE(lever.valid());
    world->add_impulse_at_point(lever, Vec3{0.0f, 0.0f, 2.0f}, Vec3{0.5f, 0.0f, 0.0f});
    world->flush_before_step();
    const BodyState state = world->get_body_state(lever);
    CHECK_NEAR(state.linear_velocity.z, 1.0f, 1.0e-5f);
    CHECK(length(state.angular_velocity) > 0.0f);
    CHECK(std::isfinite(state.angular_velocity.x));
    CHECK(std::isfinite(state.angular_velocity.y));
    CHECK(std::isfinite(state.angular_velocity.z));
}

TEST_CASE(physics_stale_handles_are_rejected) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const BodyHandle first = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 0.5f, 0.0f},
                                     MotionType::Static, Layer::Static, make_user(30));
    REQUIRE(first.valid());
    world->step(1.0f / 60.0f);
    CHECK(world->body_alive(first));

    world->destroy_body(first);
    CHECK(!world->body_alive(first));
    world->step(1.0f / 60.0f);
    CHECK(world->body_count() == 0);

    const BodyHandle second = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{1.0f, 0.5f, 0.0f},
                                      MotionType::Static, Layer::Static, make_user(31));
    REQUIRE(second.valid());
    CHECK(second.index == first.index);
    CHECK(second.generation != first.generation);
    CHECK(!world->body_alive(first));
    CHECK(world->body_alive(second));
}

TEST_CASE(physics_all_shape_types_create) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{-2.0f, 2.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(40));
    BodyDesc sphere_desc;
    sphere_desc.shape = ShapeDesc::sphere(0.3f);
    sphere_desc.position = Vec3{-1.0f, 2.0f, 0.0f};
    sphere_desc.user_data = make_user(41);
    const BodyHandle sphere = world->create_body(sphere_desc);

    BodyDesc capsule_desc;
    capsule_desc.shape = ShapeDesc::capsule(0.4f, 0.2f);
    capsule_desc.position = Vec3{0.0f, 2.0f, 0.0f};
    capsule_desc.user_data = make_user(42);
    const BodyHandle capsule = world->create_body(capsule_desc);

    const Vec3 points[] = {{0.0f, 0.0f, 0.0f}, {0.5f, 0.0f, 0.0f}, {0.0f, 0.5f, 0.0f}, {0.0f, 0.0f, 0.5f}};
    const u64 convex_id = world->register_convex_hull(points, 4);
    REQUIRE(convex_id != 0);
    BodyDesc convex_desc;
    convex_desc.shape = ShapeDesc::convex(convex_id);
    convex_desc.position = Vec3{1.0f, 2.0f, 0.0f};
    convex_desc.mass = 5.0f;
    convex_desc.user_data = make_user(43);
    const BodyHandle convex = world->create_body(convex_desc);

    const Vec3 vertices[] = {
        {-1.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, -1.0f}};
    const u32 indices[] = {0, 1, 2, 0, 2, 3};
    const u64 mesh_id = world->register_mesh(vertices, 4, indices, 2);
    REQUIRE(mesh_id != 0);
    BodyDesc mesh_desc;
    mesh_desc.shape = ShapeDesc::mesh(mesh_id);
    mesh_desc.motion = MotionType::Static;
    mesh_desc.layer = Layer::Static;
    mesh_desc.position = Vec3{3.0f, 0.0f, 0.0f};
    mesh_desc.user_data = make_user(44);
    const BodyHandle mesh = world->create_body(mesh_desc);

    CHECK(box.valid());
    CHECK(sphere.valid());
    CHECK(capsule.valid());
    CHECK(convex.valid());
    CHECK(mesh.valid());

    for (int step = 0; step < 90; ++step) {
        world->step(1.0f / 60.0f);
    }

    CHECK(world->body_alive(box));
    CHECK(world->body_alive(sphere));
    CHECK(world->body_alive(capsule));
    CHECK(world->body_alive(convex));
    CHECK(world->body_alive(mesh));
    CHECK_NEAR(world->get_body_state(box).position.y, 0.25f, 0.05f);
    CHECK(world->get_body_state(sphere).position.y < 1.0f);
    CHECK(world->get_body_state(capsule).position.y < 1.0f);
    CHECK(world->get_body_state(convex).position.y < 1.0f);
}

TEST_CASE(physics_debug_draw_produces_lines) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);
    world->step(1.0f / 60.0f);

    DebugLineList lines;
    world->debug_draw(lines);
    CHECK(!lines.empty());
    for (usize index = 0; index < lines.size(); ++index) {
        CHECK(lines[index].rgba != 0);
    }
}

TEST_CASE(physics_same_binary_is_deterministic_across_thread_counts) {
    const auto run = [](i32 worker_threads, BodyState(&out)[4]) {
        PhysicsConfig config = fast_config();
        config.worker_threads = worker_threads;
        auto world = make_world(config);
        add_box(*world, Vec3{10.0f, 0.5f, 10.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static, Layer::Static,
                make_user(1));
        for (int index = 0; index < 4; ++index) {
            const f32 x = static_cast<f32>(index) * 0.55f;
            const f32 y = 0.25f + static_cast<f32>(index) * 0.52f;
            add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{x, y, 0.0f}, MotionType::Dynamic, Layer::Dynamic,
                    make_user(100 + static_cast<u64>(index)));
        }
        for (int step = 0; step < 80; ++step) {
            world->step(1.0f / 60.0f);
        }
        for (int index = 0; index < 4; ++index) {
            out[index] = world->get_body_state(BodyHandle{static_cast<u32>(index + 1), 1});
        }
    };

    BodyState single[4];
    BodyState multi[4];
    run(1, single);
    run(4, multi);

    for (int index = 0; index < 4; ++index) {
        CHECK_NEAR(single[index].position.x, multi[index].position.x, 1.0e-4f);
        CHECK_NEAR(single[index].position.y, multi[index].position.y, 1.0e-4f);
        CHECK_NEAR(single[index].position.z, multi[index].position.z, 1.0e-4f);
    }
}

TEST_CASE(physics_step_refuses_a_non_finite_delta_time) {
    // Jolt integrates with whatever delta it is handed, so one NaN step writes NaN into every
    // dynamic body's transform and velocity - and nothing in the engine repairs that afterwards.
    // The destruction system and the character simulator already refuse a non-finite delta;
    // step() did not.
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);
    const BodyHandle box = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 3.0f, 0.0f},
                                   MotionType::Dynamic, Layer::Dynamic, make_user(5));
    REQUIRE(box.valid());

    world->step(std::nanf(""));
    const BodyState broken = world->get_body_state(box);
    CHECK(std::isfinite(broken.position.x));
    CHECK(std::isfinite(broken.position.y));
    CHECK(std::isfinite(broken.position.z));
    CHECK(std::isfinite(broken.linear_velocity.y));

    // A negative delta is just as wrong and must not run the simulation backwards either.
    world->step(-1.0f / 60.0f);
    const BodyState backwards = world->get_body_state(box);
    CHECK(backwards.position.y >= 3.0f - 1.0e-3f);
}
