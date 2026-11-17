#include "physics_test_utils.h"

#include <cstdio>
#include <string>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {


// 44-47,81.

// the opt-in by-ref Update path resets the handle to the invalid sentinel.
struct StaleCapture {
    u32 calls = 0;
    u64 handle_bits = 0;
    u32 index = kNoRejectedHandleIndex;
    char diagnostic[128] = {};
};

void capture_stale_handle(void* user_data, u64 handle_bits, u32 index) {
    auto* capture = static_cast<StaleCapture*>(user_data);
    if (capture == nullptr) {
        return;
    }
    ++capture->calls;
    capture->handle_bits = handle_bits;
    capture->index = index;
    std::snprintf(capture->diagnostic, sizeof(capture->diagnostic), "Handle(%llu), Index(%u)",
                  static_cast<unsigned long long>(handle_bits), index);
}

} // namespace

TEST_CASE(physics_stale_handle_reports_index_and_resets_by_ref_update) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    StaleCapture capture;
    world->set_stale_handle_observer(&capture_stale_handle, &capture);

    // Pending-create bodies still resolve through the slot map, so a handle is
    // live immediately and goes stale as soon as destroy_body() is called.
    const BodyHandle body = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 1.0f, 0.0f},
                                    MotionType::Kinematic, Layer::Static, make_user(7));
    REQUIRE(body.valid());
    CHECK(world->body_alive(body));

    const u32 expected_index = body.index;
    const u64 expected_bits = encode_body_handle_bits(body);

    world->destroy_body(body);
    CHECK(!world->body_alive(body)); // stale lookup: observer must fire

    REQUIRE(capture.calls >= 1u);
    CHECK(capture.index == expected_index);
    CHECK(capture.handle_bits == expected_bits);
    CHECK(world->last_rejected_handle_index() == expected_index);

    // The diagnostic carries both the handle value and its slot index.
    const std::string diagnostic = format_stale_handle_diagnostic(expected_bits, expected_index);
    CHECK(diagnostic.find("Handle(") != std::string::npos);
    CHECK(diagnostic.find("Index(") != std::string::npos);
    CHECK(diagnostic.find(std::to_string(expected_bits)) != std::string::npos);
    CHECK(diagnostic.find(std::to_string(expected_index)) != std::string::npos);
    CHECK(std::string(capture.diagnostic).find(std::to_string(expected_index)) != std::string::npos);

    // By-ref Update on a stale handle writes the invalid sentinel and fails
    // without asserting.
    BodyHandle stale = body;
    CHECK(!world->move_kinematic_checked(stale, Vec3{2.0f, 0.0f, 0.0f}, Quat::identity(), 1.0f / 60.0f));
    CHECK(stale == kInvalidBody);
    CHECK(!stale.valid());

    // A live handle still updates and is left untouched.
    const BodyHandle valid = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{3.0f, 0.0f, 0.0f},
                                     MotionType::Kinematic, Layer::Static, make_user(8));
    REQUIRE(valid.valid());
    BodyHandle mutable_valid = valid;
    CHECK(world->move_kinematic_checked(mutable_valid, Vec3{4.0f, 0.0f, 0.0f}, Quat::identity(),
                                        1.0f / 60.0f));
    CHECK(mutable_valid == valid);
    CHECK(world->body_alive(valid));

    // Clearing the hook keeps stale lookups safe, and the original by-value
    // move_kinematic() path is unchanged.
    const u32 calls_before_clear = capture.calls;
    world->set_stale_handle_observer(nullptr, nullptr);
    CHECK(!world->body_alive(stale));
    CHECK(capture.calls == calls_before_clear);
    CHECK(world->body_alive(valid));
    world->move_kinematic(valid, Vec3{5.0f, 0.0f, 0.0f}, Quat::identity(), 1.0f / 60.0f);
    CHECK(world->body_alive(valid));
}

TEST_CASE(physics_vehicle_teardown_does_not_report_a_stale_handle) {
    // flush_after_step() read a vehicle slot's body before it checked whether the slot was
    // still alive, so a vehicle whose body was destroyed fired the stale-handle observer (and
    // a WARN) on every step afterwards, with a handle no caller ever looked up. The joint loop
    // right below it checks liveness first; the vehicle loop has to do the same.
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_box(*world, Vec3{40.0f, 0.5f, 300.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
            Layer::Static, make_user(900), false, 1.0f);

    BodyDesc body_desc = default_vehicle_body();
    body_desc.position = Vec3{0.0f, 1.2f, 0.0f};
    body_desc.user_data = make_user(1);
    const BodyHandle body = world->create_body(body_desc);
    REQUIRE(body.valid());
    world->flush_before_step();
    VehicleDesc vehicle_desc = default_wheeled_vehicle();
    vehicle_desc.body = body;
    vehicle_desc.user_data = make_user(1);
    const VehicleHandle vehicle = world->create_vehicle(vehicle_desc);
    REQUIRE(vehicle.valid());
    for (int step = 0; step < 30; ++step) {
        world->step(1.0f / 60.0f);
    }
    REQUIRE(world->vehicle_alive(vehicle));

    StaleCapture capture;
    world->set_stale_handle_observer(&capture_stale_handle, &capture);

    world->destroy_body(body);
    CHECK(!world->vehicle_alive(vehicle));
    for (int step = 0; step < 3; ++step) {
        world->step(1.0f / 60.0f);
    }
    CHECK(capture.calls == 0u);
    world->set_stale_handle_observer(nullptr, nullptr);
}
