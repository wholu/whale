#include "physics_test_utils.h"

#include "whale/physics/PhysicsWorld.h"

#include <algorithm>
#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

BodyHandle add_floor(PhysicsWorld& world) {
    return add_box(world, Vec3{20.0f, 0.5f, 20.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
                   Layer::Static, make_user(1));
}

u64 add_ramp(PhysicsWorld& world) {
    // 30 degree ramp, normal pointing up, spanning x in [0, 8.66].
    const Vec3 vertices[] = {{0.0f, 0.0f, -2.0f},
                             {0.0f, 0.0f, 2.0f},
                             {8.660254f, 5.0f, 2.0f},
                             {8.660254f, 5.0f, -2.0f}};
    const u32 indices[] = {0, 1, 2, 0, 2, 3};
    return world.register_mesh(vertices, 4, indices, 2);
}

CharacterDesc make_character(u64 user_data) {
    CharacterDesc desc;
    desc.user_data = user_data;
    desc.max_slope_deg = 50.0f;
    desc.step_height = 0.4f;
    desc.jump_speed = 5.5f;
    desc.inner_body = true;
    return desc;
}

} // namespace

TEST_CASE(physics_character_walks_up_mesh_slope) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const u64 ramp_geometry = add_ramp(*world);
    REQUIRE(ramp_geometry != 0);
    BodyDesc ramp;
    ramp.shape = ShapeDesc::mesh(ramp_geometry);
    ramp.motion = MotionType::Static;
    ramp.layer = Layer::Static;
    ramp.user_data = make_user(2);
    REQUIRE(world->create_body(ramp).valid());

    const CharacterHandle character =
        world->create_character(make_character(make_user(3)), Vec3{0.5f, 0.55f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    for (int step = 0; step < 90; ++step) {
        world->set_character_input(character, Vec3{2.5f, 0.0f, 0.0f}, false);
        world->step(1.0f / 60.0f);
        if (step == 40) {
            const CharacterState state = world->get_character_state(character);
            CHECK(state.on_ground);
        }
    }

    const CharacterState state = world->get_character_state(character);
    CHECK(state.position.x > 1.5f);
    CHECK(state.position.y > 0.5f);
    CHECK(std::isfinite(state.position.y));
    // The mesh is single sided; the character must not fall through it.
    CHECK(state.position.y > 0.5f * state.position.x * 0.5f);

    RayHit hit;
    const Vec3 center = state.position + Vec3{0.0f, 0.9f, 0.0f};
    CHECK(world->raycast(center + Vec3{5.0f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, 10.0f, {}, hit));
    CHECK(hit.user_data == make_user(3));
}

TEST_CASE(physics_character_ground_jump_and_land) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const CharacterHandle character =
        world->create_character(make_character(make_user(10)), Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    for (int step = 0; step < 40; ++step) {
        world->step(1.0f / 60.0f);
    }
    const CharacterState grounded = world->get_character_state(character);
    REQUIRE(grounded.on_ground);
    const f32 ground_y = grounded.position.y;

    world->set_character_input(character, Vec3{}, true);
    world->step(1.0f / 60.0f);

    f32 peak = ground_y;
    for (int step = 0; step < 60; ++step) {
        world->step(1.0f / 60.0f);
        peak = std::max(peak, world->get_character_state(character).position.y);
    }
    CHECK(peak > ground_y + 0.5f);

    for (int step = 0; step < 90; ++step) {
        world->step(1.0f / 60.0f);
    }
    const CharacterState landed = world->get_character_state(character);
    CHECK(landed.on_ground);
    CHECK_NEAR(landed.position.y, ground_y, 0.1f);
}

TEST_CASE(physics_character_does_not_tunnel_through_wall) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    add_box(*world, Vec3{0.1f, 2.0f, 4.0f}, Vec3{2.0f, 2.0f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(20));

    const CharacterHandle character =
        world->create_character(make_character(make_user(21)), Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    for (int step = 0; step < 60; ++step) {
        world->set_character_input(character, Vec3{20.0f, 0.0f, 0.0f}, false);
        world->step(1.0f / 60.0f);
    }

    const CharacterState state = world->get_character_state(character);
    CHECK(state.position.x > 1.0f);
    CHECK(state.position.x < 1.85f);
    CHECK(std::isfinite(state.position.y));
}

TEST_CASE(physics_character_pushes_light_crate) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    BodyDesc crate_desc;
    crate_desc.shape = ShapeDesc::box(Vec3{0.4f, 0.5f, 0.4f});
    crate_desc.position = Vec3{1.4f, 0.5f, 0.0f};
    crate_desc.mass = 20.0f;
    crate_desc.friction = 0.5f;
    crate_desc.user_data = make_user(30);
    const BodyHandle crate = world->create_body(crate_desc);
    REQUIRE(crate.valid());

    const CharacterHandle character =
        world->create_character(make_character(make_user(31)), Vec3{0.4f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    world->step(1.0f / 60.0f);
    const f32 start_x = world->get_body_state(crate).position.x;

    for (int step = 0; step < 90; ++step) {
        world->set_character_input(character, Vec3{3.0f, 0.0f, 0.0f}, false);
        world->step(1.0f / 60.0f);
    }

    const f32 end_x = world->get_body_state(crate).position.x;
    CHECK(end_x > start_x + 0.1f);
    CHECK(std::isfinite(end_x));
}

// The game runs at 6 m/s (sprint) with a 0.35 m capsule. A courtyard wall is
// 0.4 m thick, but decorative props are thinner. Drive the character into a
// 6 cm wall at run speed, jumping on the way, and assert the capsule never
// enters the wall face on any tick.
TEST_CASE(physics_character_sprint_and_jump_stay_out_of_thin_wall) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const Vec3 wall_half_extents{0.03f, 2.0f, 4.0f};
    const Vec3 wall_position{2.0f, 2.0f, 0.0f};
    add_box(*world, wall_half_extents, wall_position, MotionType::Static, Layer::Static, make_user(40));

    const CharacterDesc desc = make_character(make_user(41));
    const CharacterHandle character =
        world->create_character(desc, Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    const f32 wall_face = wall_position.x - wall_half_extents.x;
    const f32 inside_allowed = wall_face + 0.02f; // never inside the wall itself
    f32 furthest = -10.0f;
    f32 highest = 0.0f;
    for (int step = 0; step < 240; ++step) {
        const bool jump = (step % 40) == 20;
        world->set_character_input(character, Vec3{6.0f, 0.0f, 0.0f}, jump);
        world->step(1.0f / 60.0f);
        const CharacterState state = world->get_character_state(character);
        furthest = std::max(furthest, state.position.x);
        highest = std::max(highest, state.position.y);
        CHECK(std::isfinite(state.position.x));
        CHECK(std::isfinite(state.position.y));
    }

    CHECK(furthest < inside_allowed);
    // The run must actually reach the wall (not stop early on the floor).
    CHECK(furthest > wall_face - desc.radius - 0.08f);
    // The jump must have lifted the character; it must still not pass through.
    CHECK(highest > 0.6f);
}

// A very thin prop plus a fast approach (well beyond the demo's 6 m/s) is the
// worst case for a single long sweep. Sub-stepping keeps each move short
// enough that the contact solve sees the wall.
TEST_CASE(physics_character_very_thin_wall_at_high_speed) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const Vec3 wall_half_extents{0.01f, 2.0f, 4.0f};
    const Vec3 wall_position{3.0f, 2.0f, 0.0f};
    add_box(*world, wall_half_extents, wall_position, MotionType::Static, Layer::Static, make_user(42));

    const CharacterHandle character =
        world->create_character(make_character(make_user(43)), Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    const f32 wall_face = wall_position.x - wall_half_extents.x;
    const u64 substeps_before = world->character_substep_count();
    f32 furthest = -10.0f;
    for (int step = 0; step < 120; ++step) {
        world->set_character_input(character, Vec3{20.0f, 0.0f, 0.0f}, false);
        world->step(1.0f / 60.0f);
        furthest = std::max(furthest, world->get_character_state(character).position.x);
    }
    CHECK(furthest < wall_face + 0.02f);
    CHECK(furthest > wall_face - 0.6f);
    // 20 m/s over 1/60 s is 0.33 m; with 0.08 m segments that is several
    // ExtendedUpdate calls per tick.
    CHECK(world->character_substep_count() - substeps_before >= 120 * 3);
}

TEST_CASE(physics_character_run_speed_is_substepped) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    add_floor(*world);

    const CharacterHandle character =
        world->create_character(make_character(make_user(44)), Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    REQUIRE(character.valid());

    const u64 before = world->character_substep_count();
    world->set_character_input(character, Vec3{6.0f, 0.0f, 0.0f}, false);
    world->step(1.0f / 60.0f);
    CHECK(world->character_substep_count() - before >= 2);
}
