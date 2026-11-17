#include "whale/physics/PhysicsWorld.h"
#include "physics_test_utils.h"

#include <algorithm>
#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

BodyHandle add_long_ground(PhysicsWorld& world) {
    return add_box(world, Vec3{40.0f, 0.5f, 300.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
                   Layer::Static, make_user(900), false, 1.0f);
}

BodyHandle add_vehicle_body(PhysicsWorld& world, const Vec3& position, f32 yaw, u64 user_data) {
    BodyDesc body = default_vehicle_body();
    body.position = position;
    body.rotation = Quat::from_axis_angle(Vec3::unit_y(), yaw);
    body.user_data = user_data;
    return world.create_body(body);
}

VehicleHandle attach_vehicle(PhysicsWorld& world, BodyHandle body, u64 user_data) {
    world.flush_before_step();
    VehicleDesc desc = default_wheeled_vehicle();
    desc.body = body;
    desc.user_data = user_data;
    return world.create_vehicle(desc);
}

f32 forward_speed(PhysicsWorld& world, BodyHandle body) {
    const BodyState state = world.get_body_state(body);
    const Vec3 local = state.rotation.conjugate().rotate(state.linear_velocity);
    return dot(local, Vec3{0.0f, 0.0f, -1.0f});
}

} // namespace

TEST_CASE(physics_vehicle_settles_on_wheels) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.2f, 0.0f}, 0.0f, make_user(1));
    REQUIRE(body.valid());
    const VehicleHandle vehicle = attach_vehicle(*world, body, make_user(1));
    REQUIRE(vehicle.valid());

    for (int step = 0; step < 180; ++step) {
        world->step(1.0f / 60.0f);
    }

    REQUIRE(world->vehicle_alive(vehicle));
    CHECK(world->vehicle_count() == 1u);
    const VehicleState state = world->get_vehicle_state(vehicle);
    CHECK(state.alive);
    REQUIRE(state.wheel_count == 4u);

    u32 contacts = 0;
    for (u32 wheel = 0; wheel < state.wheel_count; ++wheel) {
        WheelState wheel_state;
        REQUIRE(world->get_wheel_state(vehicle, wheel, wheel_state));
        if (wheel_state.has_contact) {
            ++contacts;
            CHECK(wheel_state.contact_normal.y > 0.7f);
        }
        CHECK(std::isfinite(wheel_state.suspension_length));
        CHECK(wheel_state.suspension_length >= 0.0f);
    }
    CHECK(contacts == 4u);

    const BodyState body_state = world->get_body_state(body);
    CHECK(std::isfinite(body_state.position.y));
    CHECK(body_state.position.y > 0.35f);
    CHECK(body_state.position.y < 1.4f);
    CHECK(std::fabs(forward_speed(*world, body)) < 1.0f);
}

TEST_CASE(physics_vehicle_reaches_and_holds_30_mps) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.0f, 250.0f}, 0.0f, make_user(1));
    REQUIRE(body.valid());
    const VehicleHandle vehicle = attach_vehicle(*world, body, make_user(1));
    REQUIRE(vehicle.valid());

    for (int step = 0; step < 60; ++step) {
        world->step(1.0f / 60.0f);
    }

    VehicleInput throttle;
    throttle.forward = 1.0f;
    world->set_vehicle_input(vehicle, throttle);

    f32 best_speed = 0.0f;
    f32 speed_at_first_30 = -1.0f;
    f32 yaw_at_30 = 0.0f;
    int first_30_step = -1;
    for (int step = 0; step < 8 * 60; ++step) {
        world->step(1.0f / 60.0f);
        const VehicleState state = world->get_vehicle_state(vehicle);
        best_speed = std::max(best_speed, state.speed);
        if (first_30_step < 0 && state.speed >= 30.0f) {
            first_30_step = step;
            speed_at_first_30 = state.speed;
            const Vec3 forward = world->get_body_state(body).rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
            yaw_at_30 = std::atan2(forward.x, -forward.z);
        }
        CHECK(std::isfinite(state.speed));
        CHECK(std::isfinite(state.engine_rpm));
        CHECK(state.gear >= 0);
        // The car must never flip or sink while accelerating.
        const Vec3 up = world->get_body_state(body).rotation.rotate(Vec3{0.0f, 1.0f, 0.0f});
        CHECK(up.y > 0.85f);
        CHECK(world->get_body_state(body).position.y > 0.2f);
    }

    REQUIRE(first_30_step >= 0);
    CHECK(speed_at_first_30 >= 30.0f);
    CHECK(best_speed >= 30.0f);
    CHECK(best_speed < 75.0f); // no runaway acceleration

    // Steering was neutral: the car must track a straight line while holding
    // 30+ m/s, not weave or spin.
    const BodyState final_body = world->get_body_state(body);
    const Vec3 forward = final_body.rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
    const f32 final_yaw = std::atan2(forward.x, -forward.z);
    CHECK(std::fabs(final_yaw - yaw_at_30) < 0.06f);
    CHECK(std::fabs(final_body.position.x) < 0.6f);

    const VehicleState final_state = world->get_vehicle_state(vehicle);
    CHECK(final_state.gear > 0);
    CHECK(final_state.engine_rpm > 800.0f);
    CHECK(final_state.wheel_speed_at_clutch > 0.0f);

    // Brakes must bring the car to a stop without losing contact.
    VehicleInput brake;
    brake.brake = 1.0f;
    world->set_vehicle_input(vehicle, brake);
    for (int step = 0; step < 4 * 60; ++step) {
        world->step(1.0f / 60.0f);
    }
    CHECK(std::fabs(world->get_vehicle_state(vehicle).speed) < 1.0f);
    CHECK(world->get_body_state(body).position.y > 0.2f);
}

TEST_CASE(physics_vehicle_steering_turns_and_stays_upright) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.0f, 60.0f}, 0.0f, make_user(2));
    REQUIRE(body.valid());
    const VehicleHandle vehicle = attach_vehicle(*world, body, make_user(2));
    REQUIRE(vehicle.valid());

    for (int step = 0; step < 60; ++step) {
        world->step(1.0f / 60.0f);
    }

    VehicleInput input;
    input.forward = 0.7f;
    world->set_vehicle_input(vehicle, input);
    for (int step = 0; step < 150; ++step) {
        world->step(1.0f / 60.0f);
    }

    const Vec3 forward_before = world->get_body_state(body).rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
    const f32 yaw_before = std::atan2(forward_before.x, -forward_before.z);
    const f32 speed_before = world->get_vehicle_state(vehicle).speed;
    REQUIRE(speed_before > 8.0f);

    input.right = 0.6f;
    world->set_vehicle_input(vehicle, input);
    for (int step = 0; step < 90; ++step) {
        world->step(1.0f / 60.0f);
        const Vec3 up = world->get_body_state(body).rotation.rotate(Vec3{0.0f, 1.0f, 0.0f});
        CHECK(up.y > 0.85f);
    }

    const Vec3 forward_after = world->get_body_state(body).rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
    const f32 yaw_after = std::atan2(forward_after.x, -forward_after.z);
    CHECK(std::fabs(yaw_after - yaw_before) > 0.15f);
    CHECK(world->get_body_state(body).position.y > 0.2f);

    WheelState front_left;
    REQUIRE(world->get_wheel_state(vehicle, 0, front_left));
    CHECK(std::fabs(front_left.steer_angle) > 0.05f);
}

TEST_CASE(physics_vehicle_dies_with_its_body) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.0f, 0.0f}, 0.0f, make_user(3));
    const VehicleHandle vehicle = attach_vehicle(*world, body, make_user(3));
    REQUIRE(vehicle.valid());
    world->step(1.0f / 60.0f);
    REQUIRE(world->vehicle_count() == 1u);

    world->destroy_body(body);
    CHECK(!world->vehicle_alive(vehicle));
    world->step(1.0f / 60.0f);
    CHECK(world->vehicle_count() == 0u);
    CHECK(world->vehicle_slot_count() == 1u);
    CHECK(!world->vehicle_handle_at(0).valid());
    CHECK(world->body_count() == 1u); // the static ground remains
}

TEST_CASE(physics_vehicle_zero_forward_does_not_produce_nan_speed) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.0f, 0.0f}, 0.0f, make_user(7));
    REQUIRE(body.valid());
    world->flush_before_step();
    VehicleDesc desc = default_wheeled_vehicle();
    desc.body = body;
    desc.user_data = make_user(7);
    desc.forward = Vec3{0.0f, 0.0f, 0.0f};
    const VehicleHandle vehicle = world->create_vehicle(desc);
    REQUIRE(vehicle.valid());

    for (int step = 0; step < 60; ++step) {
        world->step(1.0f / 60.0f);
    }
    const VehicleState state = world->get_vehicle_state(vehicle);
    CHECK(state.alive);
    CHECK(std::isfinite(state.speed));
    CHECK(std::fabs(state.speed) < 1.0f);
}

TEST_CASE(physics_vehicle_rejects_missing_body) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    VehicleDesc desc = default_wheeled_vehicle();
    desc.body = kInvalidBody;
    CHECK(!world->create_vehicle(desc).valid());

    desc.body = BodyHandle{7, 1};
    CHECK(!world->create_vehicle(desc).valid());
}

TEST_CASE(physics_vehicle_ignores_differential_wheels_out_of_range) {
    // Jolt indexes its wheel list with the differential's wheel indices without a bounds check
    // (WheeledVehicleController: `mLeftWheel != -1 ? wheels[mLeftWheel] : nullptr`), so a
    // descriptor that names wheel 9 of a four-wheel car read past the array on every step.
    // -1 is Jolt's "no wheel on this side" sentinel and stays legal.
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_long_ground(*world);

    const BodyHandle body = add_vehicle_body(*world, Vec3{0.0f, 1.2f, 0.0f}, 0.0f, make_user(1));
    REQUIRE(body.valid());
    world->flush_before_step();
    VehicleDesc desc = default_wheeled_vehicle();
    desc.body = body;
    desc.user_data = make_user(1);
    REQUIRE(desc.differentials.size() == 2u);
    desc.differentials[0].left_wheel = 9;   // four wheels: past the end
    desc.differentials[1].right_wheel = -7; // neither a wheel nor the -1 sentinel

    const VehicleHandle vehicle = world->create_vehicle(desc);
    REQUIRE(vehicle.valid());
    for (int step = 0; step < 60; ++step) {
        world->step(1.0f / 60.0f);
    }
    // The vehicle survives and keeps a live constraint; only the bogus differentials are gone.
    CHECK(world->vehicle_alive(vehicle));
    const VehicleState state = world->get_vehicle_state(vehicle);
    CHECK(state.alive);
    CHECK(state.wheel_count == 4u);
}
