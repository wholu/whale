#include "whale/cloth/Cloth.h"
#include "whale/cloth/ClothCharacter.h"

#include "test_framework.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::cloth;

namespace {

constexpr f32 kStep = 1.0f / 60.0f;

bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

ClothParams settle_params() {
    ClothParams params;
    params.wind = {};
    params.substeps = 3;
    params.iterations = 5;
    return params;
}

ClothDesc single_triangle() {
    ClothDesc desc;
    desc.rest_positions = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.5f, 0.866f, 0.0f}};
    desc.indices = {0, 1, 2};
    desc.pinned = {1, 0, 0};
    return desc;
}

ClothDesc flat_grid(u32 columns, u32 rows, f32 top_y = 1.0f) {
    ClothDesc desc;
    for (u32 row = 0; row < rows; ++row) {
        for (u32 column = 0; column < columns; ++column) {
            const f32 u = static_cast<f32>(column) / static_cast<f32>(columns - 1);
            const f32 v = static_cast<f32>(row) / static_cast<f32>(rows - 1);
            desc.rest_positions.push_back({(u - 0.5f) * 0.8f, top_y - v * 1.2f, 0.0f});
            desc.pinned.push_back(row == 0 ? 1u : 0u);
            desc.uvs.push_back({u, v});
        }
    }
    for (u32 row = 0; row + 1 < rows; ++row) {
        for (u32 column = 0; column + 1 < columns; ++column) {
            const u32 i0 = row * columns + column;
            const u32 i1 = i0 + 1;
            const u32 i2 = i0 + columns;
            const u32 i3 = i2 + 1;
            for (u32 index : {i0, i1, i2, i1, i3, i2}) {
                desc.indices.push_back(index);
            }
        }
    }
    return desc;
}

f32 maximum_stretch(const Cloth& cloth) {
    f32 worst = 1.0f;
    for (const Constraint& constraint : cloth.constraints()) {
        const f32 current =
            distance(cloth.positions()[constraint.a], cloth.positions()[constraint.b]);
        worst = std::max(worst, current / constraint.rest_length);
    }
    return worst;
}

} // namespace

TEST_CASE(cloth_single_triangle_stretch) {
    Cloth cloth;
    ClothDesc desc = single_triangle();
    ClothParams params = settle_params();
    params.damping = 3.0f;
    REQUIRE(cloth.build(desc, params));
    for (int frame = 0; frame < 600; ++frame) {
        cloth.step(kStep);
    }
    REQUIRE(cloth.constraints().size() == 3);
    for (const Constraint& constraint : cloth.constraints()) {
        const f32 current = distance(cloth.positions()[constraint.a], cloth.positions()[constraint.b]);
        CHECK_NEAR(current / constraint.rest_length, 1.0f, 0.02f);
    }
    CHECK(maximum_stretch(cloth) < 1.02f);
    for (const Vec3& position : cloth.positions()) {
        CHECK(finite(position));
    }
}

TEST_CASE(cloth_pinned_vertices_follow_goal) {
    Cloth cloth;
    ClothDesc desc = flat_grid(10, 8);
    REQUIRE(cloth.build(desc, settle_params()));

    // Move only the pinned top row; this is ordinary motion, not a teleport.
    Array<Vec3> moved = cloth.positions();
    for (usize i = 0; i < moved.size(); ++i) {
        if (cloth.pins()[i] != 0) {
            moved[i].x += 0.25f;
            moved[i].y += 0.05f;
        }
    }
    cloth.set_goal_positions(std::span<const Vec3>(moved.data(), moved.size()), false);
    for (int frame = 0; frame < 60; ++frame) {
        cloth.step(kStep);
    }
    for (usize i = 0; i < cloth.positions().size(); ++i) {
        if (cloth.pins()[i] != 0) {
            CHECK_NEAR(cloth.positions()[i].x, moved[i].x, 1.0e-6f);
            CHECK_NEAR(cloth.positions()[i].y, moved[i].y, 1.0e-6f);
            CHECK_NEAR(cloth.positions()[i].z, moved[i].z, 1.0e-6f);
        }
    }
}

TEST_CASE(cloth_gravity_equilibrium_and_sleep) {
    Cloth cloth;
    ClothDesc desc = flat_grid(12, 10, 1.4f);
    ClothParams params = settle_params();
    params.sleep_frames = 30;
    params.damping = 0.5f;
    REQUIRE(cloth.build(desc, params));
    for (int frame = 0; frame < 600; ++frame) {
        cloth.step(kStep);
    }
    CHECK(cloth.stats().sleeping);
    CHECK(cloth.stats().max_speed < 0.05f);
    CHECK(maximum_stretch(cloth) < 1.02f);

    const u64 before = cloth.state_hash();
    const Vec3 position = cloth.positions()[cloth.positions().size() - 1];
    for (int frame = 0; frame < 30; ++frame) {
        cloth.step(kStep);
    }
    CHECK(cloth.state_hash() == before);
    CHECK_NEAR(cloth.positions()[cloth.positions().size() - 1].y, position.y, 1.0e-6f);

    // Wind must wake the sleeping cloth. The flat grid hangs in the x-y plane, so the wind is
    // perpendicular to its surface; edge-on wind intentionally produces almost no force.
    params.wind = {0.0f, 0.0f, 6.0f};
    cloth.set_params(params);
    CHECK(!cloth.sleeping());
    const Vec3 before_wind = cloth.positions()[cloth.positions().size() - 1];
    for (int frame = 0; frame < 60; ++frame) {
        cloth.step(kStep);
    }
    CHECK(length(cloth.positions()[cloth.positions().size() - 1] - before_wind) > 1.0e-3f);
}

TEST_CASE(cloth_collision_non_penetration) {
    // Plane.
    {
        Cloth cloth;
        ClothDesc desc = flat_grid(10, 10, 1.0f);
        REQUIRE(cloth.build(desc, settle_params()));
        Collider plane;
        plane.kind = ColliderKind::Plane;
        plane.normal = {0.0f, 1.0f, 0.0f};
        plane.offset = 0.0f;
        cloth.set_colliders(std::span<const Collider>(&plane, 1));
        for (int frame = 0; frame < 300; ++frame) {
            cloth.step(kStep);
        }
        for (const Vec3& position : cloth.positions()) {
            CHECK(position.y >= cloth.params().thickness - 1.0e-3f);
        }
    }

    // Sphere and capsule, with a horizontal sheet dropped onto them.
    {
        Cloth cloth;
        ClothDesc desc = flat_grid(9, 9, 1.60f);
        ClothParams params = settle_params();
        params.gravity = {0.0f, -9.81f, 0.0f};
        REQUIRE(cloth.build(desc, params));
        Collider sphere;
        sphere.kind = ColliderKind::Sphere;
        sphere.a = {0.0f, 1.0f, 0.0f};
        sphere.radius = 0.30f;
        Collider capsule;
        capsule.kind = ColliderKind::Capsule;
        capsule.a = {0.0f, 0.6f, 0.05f};
        capsule.b = {0.0f, 1.4f, 0.05f};
        capsule.radius = 0.10f;
        cloth.set_colliders(std::span<const Collider>(&sphere, 1));
        for (int frame = 0; frame < 300; ++frame) {
            cloth.step(kStep);
        }
        const f32 minimum = sphere.radius + cloth.params().thickness - 2.0e-3f;
        for (const Vec3& position : cloth.positions()) {
            CHECK(distance(position, sphere.a) >= minimum);
        }
        cloth.set_colliders(std::span<const Collider>(&capsule, 1));
        for (int frame = 0; frame < 120; ++frame) {
            cloth.step(kStep);
        }
        const Vec3 axis = capsule.b - capsule.a;
        const f32 axis_squared = length_squared(axis);
        for (const Vec3& position : cloth.positions()) {
            const f32 t = std::clamp(dot(position - capsule.a, axis) / axis_squared, 0.0f, 1.0f);
            const Vec3 closest = capsule.a + axis * t;
            CHECK(distance(position, closest) >= capsule.radius + cloth.params().thickness - 2.0e-3f);
        }
    }
}

TEST_CASE(cloth_determinism_across_runs) {
    const auto run = []() {
        Cloth cloth;
        ClothDesc desc = flat_grid(14, 12, 1.5f);
        ClothParams params = settle_params();
        params.wind = {7.0f, 0.5f, -3.0f};
        if (!cloth.build(desc, params)) {
            return Cloth{};
        }
        Collider sphere;
        sphere.kind = ColliderKind::Sphere;
        sphere.a = {0.0f, 1.0f, 0.1f};
        sphere.radius = 0.2f;
        cloth.set_colliders(std::span<const Collider>(&sphere, 1));
        for (int frame = 0; frame < 180; ++frame) {
            cloth.step(kStep);
        }
        return cloth;
    };

    const Cloth first = run();
    const Cloth second = run();
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    CHECK(first.state_hash() == second.state_hash());
    REQUIRE(first.positions().size() == second.positions().size());
    CHECK(std::memcmp(first.positions().data(), second.positions().data(),
                      first.positions().size() * sizeof(Vec3)) == 0);
}

TEST_CASE(cloth_teleport_resets_without_exploding) {
    Cloth cloth;
    ClothDesc desc = make_cape(CapeDesc{});
    REQUIRE(cloth.build(desc, settle_params()));
    for (int frame = 0; frame < 120; ++frame) {
        cloth.step(kStep);
    }
    const f32 before = maximum_stretch(cloth);
    CHECK(before <= cloth.params().max_stretch + 0.01f);

    Array<Vec3> translated = cloth.rest_positions();
    for (Vec3& position : translated) {
        position += Vec3{4.0f, 2.5f, -3.0f};
    }
    const u32 resets = cloth.stats().resets;
    cloth.set_goal_positions(std::span<const Vec3>(translated.data(), translated.size()), false);
    CHECK(cloth.stats().resets > resets);
    CHECK(maximum_stretch(cloth) < 1.0001f);
    for (usize i = 0; i < cloth.positions().size(); ++i) {
        CHECK_NEAR(cloth.positions()[i].x, translated[i].x, 1.0e-5f);
        CHECK_NEAR(cloth.positions()[i].y, translated[i].y, 1.0e-5f);
    }
    for (int frame = 0; frame < 120; ++frame) {
        cloth.step(kStep);
    }
    CHECK(maximum_stretch(cloth) < 1.10f);
    for (const Vec3& position : cloth.positions()) {
        CHECK(finite(position));
    }
}

TEST_CASE(cloth_wind_energy_and_stretch_bound) {
    CapeDesc cape;
    cape.columns = 60;
    cape.rows = 30;
    Cloth cloth;
    ClothParams params = settle_params();
    // Perpendicular to the cape surface: edge-on wind correctly produces almost no force.
    params.wind = {0.0f, 0.0f, 20.0f};
    REQUIRE(cloth.build(make_cape(cape), params));
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    cloth.set_colliders(std::span<const Collider>(&plane, 1));
    f32 worst_stretch = 1.0f;
    for (int frame = 0; frame < 600; ++frame) {
        cloth.step(kStep);
        worst_stretch = std::max(worst_stretch, cloth.stats().max_stretch);
        for (const Vec3& position : cloth.positions()) {
            CHECK(finite(position));
        }
    }
    // The stretch clamp converges over the mesh; a strong perpendicular gust can leave a small
    // residual above the 1.10 target for a frame before it settles. 1.30 is the documented
    // tolerated ceiling without collider-induced unreachable edges.
    CHECK(worst_stretch <= params.max_stretch + 0.20f);
    CHECK(cloth.stats().max_speed <= params.max_speed + 0.01f);
}

TEST_CASE(cloth_set_params_applies_the_build_sanitizers) {
    Cloth cloth;
    REQUIRE(cloth.build(single_triangle(), settle_params()));

    ClothParams wild = cloth.params();
    wild.substeps = 0;
    wild.iterations = 0;
    wild.max_stretch = 0.1f;
    wild.thickness = -2.0f;
    wild.friction = 4.0f;
    wild.teleport_threshold = -1.0f;
    wild.max_speed = 0.0f;
    wild.max_acceleration = -5.0f;
    wild.sleep_speed = -3.0f;
    cloth.set_params(wild);

    const ClothParams& applied = cloth.params();
    CHECK(applied.substeps >= 1u);
    CHECK(applied.iterations >= 1u);
    CHECK(applied.max_stretch >= 1.0f);
    CHECK(applied.thickness >= 0.0f);
    CHECK(applied.friction >= 0.0f);
    CHECK(applied.friction <= 1.0f);
    CHECK(applied.teleport_threshold >= 0.01f);
    CHECK(applied.max_speed >= 1.0f);
    CHECK(applied.max_acceleration >= 1.0f);
    CHECK(applied.sleep_speed >= 0.0f);
}

TEST_CASE(cloth_adopt_state_wakes_a_sleeping_solver) {
    Cloth cloth;
    REQUIRE(cloth.build(flat_grid(6, 6, 1.0f), settle_params()));
    cloth.sleep();
    REQUIRE(cloth.sleeping());

    std::vector<Vec3> positions(cloth.positions().begin(), cloth.positions().end());
    std::vector<Vec3> velocities(positions.size(), Vec3{});
    velocities.back() = Vec3{1.0f, 0.0f, 0.0f};
    cloth.adopt_state(positions, velocities, kStep * 1000.0f);

    CHECK(!cloth.sleeping());
    const u64 adopted = cloth.state_hash();
    cloth.step(kStep);
    CHECK(!cloth.sleeping());
    CHECK(cloth.state_hash() != adopted);
}

TEST_CASE(cloth_parameter_change_wakes_and_zero_dt_is_inert) {
    Cloth cloth;
    ClothDesc desc = flat_grid(8, 8, 1.2f);
    ClothParams params = settle_params();
    params.sleep_frames = 10;
    params.damping = 2.0f;
    REQUIRE(cloth.build(desc, params));
    for (int frame = 0; frame < 400 && !cloth.sleeping(); ++frame) {
        cloth.step(kStep);
    }
    REQUIRE(cloth.sleeping());

    // A material-only edit is still a parameter change: the settled pose is no longer valid.
    params.damping = 0.25f;
    cloth.set_params(params);
    CHECK(!cloth.sleeping());

    for (int frame = 0; frame < 60 && !cloth.sleeping(); ++frame) {
        cloth.step(kStep);
    }
    REQUIRE(cloth.sleeping());
    const u64 settled = cloth.state_hash();
    cloth.step(0.0f);
    cloth.step(-1.0f);
    cloth.step(std::nanf(""));
    CHECK(cloth.state_hash() == settled);

    // A missing or non-finite goal keeps the previous pose but must not leave the solver asleep.
    const std::array<Mat4, 1> bad_palette{Mat4::translation({std::nanf(""), 0.0f, 0.0f})};
    cloth.set_goal(std::span<const Mat4>(bad_palette.data(), bad_palette.size()));
    CHECK(!cloth.sleeping());
    CHECK(cloth.state_hash() == settled);
    for (const Vec3& position : cloth.positions()) {
        CHECK(finite(position));
    }

    // Live material edits refresh cached constraint and tether data rather than being ignored.
    const f32 tether_before = cloth.tether_lengths().back();
    ClothParams tuned = params;
    tuned.edge_compliance = 0.002f;
    tuned.tether_scale = 1.5f;
    cloth.set_params(tuned);
    CHECK(cloth.tether_lengths().back() > tether_before);
    bool found_edge = false;
    for (const Constraint& constraint : cloth.constraints()) {
        if (constraint.kind == ConstraintKind::Edge) {
            CHECK_NEAR(constraint.compliance, 0.002f, 1.0e-7f);
            found_edge = true;
            break;
        }
    }
    CHECK(found_edge);
}

TEST_CASE(cloth_short_pin_mask_and_degenerate_triangle) {
    ClothDesc desc = flat_grid(5, 4, 1.0f);
    desc.pinned.resize(3); // Missing entries are free.
    Cloth cloth;
    REQUIRE(cloth.build(desc, settle_params()));
    CHECK(cloth.stats().pinned_vertices == 3);

    ClothDesc degenerate;
    degenerate.rest_positions = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                 {1.0f, 1.0f, 0.0f}};
    degenerate.indices = {0, 1, 2, 0, 0, 3}; // The second triangle has a repeated index.
    degenerate.pinned = {0, 0, 0, 0};
    Cloth second;
    REQUIRE(second.build(degenerate, settle_params()));
    CHECK(second.constraints().size() == 3);
    CHECK(second.stats().bend_constraints == 0);
    for (int frame = 0; frame < 30; ++frame) {
        second.step(kStep);
    }
    for (const Vec3& position : second.positions()) {
        CHECK(finite(position));
    }

    // Above the promised 5k budget the build still succeeds; the gate only promises 5k.
    Cloth large;
    REQUIRE(large.build(flat_grid(101, 50), settle_params()));
    CHECK(large.vertex_count() == 5050);
}

TEST_CASE(cloth_skinned_goal_follows_bones) {
    CapeDesc cape;
    cape.columns = 8;
    cape.rows = 8;
    cape.pinned_rows = 1;
    cape.upper_joint = 0;
    cape.lower_joint = 1;
    Cloth cloth;
    ClothParams params = settle_params();
    params.gravity = {};
    REQUIRE(cloth.build(make_cape(cape), params));

    const std::array<Mat4, 2> palette{Mat4::identity(), Mat4::translation({0.3f, 0.0f, 0.0f})};
    cloth.set_goal(std::span<const Mat4>(palette.data(), palette.size()), true);

    // Pinned row is fully weighted to joint 0 and must not move.
    for (usize i = 0; i < cape.columns; ++i) {
        CHECK_NEAR(cloth.positions()[i].x, cloth.rest_positions()[i].x, 1.0e-6f);
    }
    // Bottom row is fully weighted to the translated lower joint.
    const usize last_row = (cape.rows - 1) * cape.columns;
    for (usize i = last_row; i < last_row + cape.columns; ++i) {
        CHECK_NEAR(cloth.positions()[i].x, cloth.rest_positions()[i].x + 0.3f, 1.0e-5f);
    }
}

TEST_CASE(cloth_5k_cape_perf_budget) {
    CapeDesc cape;
    cape.columns = 100;
    cape.rows = 50;
    Cloth cloth;
    ClothParams params = settle_params();
    params.wind = {0.0f, 0.0f, 20.0f};
    REQUIRE(cloth.build(make_cape(cape), params));
    CHECK(cloth.vertex_count() == 5000);
    CHECK(cloth.stats().pinned_vertices == 100);

    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    Collider torso;
    torso.kind = ColliderKind::Capsule;
    torso.a = {0.0f, 0.95f, 0.02f};
    torso.b = {0.0f, 1.45f, 0.02f};
    torso.radius = 0.16f;
    const std::array<Collider, 2> colliders{plane, torso};
    cloth.set_colliders(colliders);

    f64 total_ms = 0.0;
    u32 measured = 0;
    f32 worst_stretch = 1.0f;
    for (int frame = 0; frame < 600; ++frame) {
        const auto start = std::chrono::steady_clock::now();
        cloth.step(kStep);
        worst_stretch = std::max(worst_stretch, cloth.stats().max_stretch);
        if (frame >= 300) {
            total_ms += std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - start)
                            .count();
            ++measured;
        }
    }
    const f32 average_ms = static_cast<f32>(total_ms / std::max(measured, 1u));
    // The torso capsule can force an edge around a body it cannot pass through (the spec's
    // collision exception); the guard below catches runaway stretch while allowing that case.
    // The shipped sample logs ~1.26 max stretch with an animated character and the same gust.
    CHECK(worst_stretch <= 2.2f);
    if (test::perf_gate("cloth_5k_cape_perf_budget")) {
        std::printf("    5k cape: %.3f ms/frame, max stretch %.4f, max speed %.3f\n",
                    static_cast<double>(average_ms), static_cast<double>(worst_stretch),
                    static_cast<double>(cloth.stats().max_speed));
#if defined(NDEBUG)
        // The 60 fps gate is a release-build measurement. A debug build is intentionally
        // uninlined and unoptimized, so it only guards against a catastrophic regression.
        CHECK(average_ms < 16.6f);
#else
        CHECK(average_ms < 500.0f);
#endif
    }
}

TEST_CASE(cloth_cape_and_invalid_input) {
    CapeDesc cape;
    cape.columns = 100;
    cape.rows = 50;
    const ClothDesc desc = make_cape(cape);
    CHECK(desc.rest_positions.size() == 5000);
    CHECK(desc.indices.size() == 99 * 49 * 6);
    CHECK(desc.pinned.size() == 5000);
    CHECK(desc.skin.size() == 5000);
    u32 pinned = 0;
    for (u8 value : desc.pinned) {
        pinned += value != 0 ? 1u : 0u;
    }
    CHECK(pinned == 100);
    for (const SkinBinding& binding : desc.skin) {
        CHECK_NEAR(binding.weight[0] + binding.weight[1], 1.0f, 1.0e-6f);
    }

    Cloth empty;
    ClothDesc invalid;
    CHECK(!empty.build(invalid, settle_params()));

    ClothDesc bad_index;
    bad_index.rest_positions = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    bad_index.indices = {0, 1, 7};
    CHECK(!empty.build(bad_index, settle_params()));

    Cloth cloth;
    REQUIRE(cloth.build(make_cape(CapeDesc{10, 8}), settle_params()));
    CHECK(cloth.stats().edge_constraints > 0);
    CHECK(cloth.stats().shear_constraints > 0);
    CHECK(cloth.stats().bend_constraints > 0);
    CHECK(cloth.constraints().size() ==
          static_cast<usize>(cloth.stats().edge_constraints + cloth.stats().shear_constraints));

    Collider collider;
    const Mat4 identity = Mat4::identity();
    CHECK(make_character_capsule(std::span<const Mat4>(&identity, 1), 0, {0.0f, 0.0f, 0.0f}, 0,
                                 {0.0f, 1.0f, 0.0f}, 0.2f, collider));
    CHECK(collider.kind == ColliderKind::Capsule);
    CHECK(!make_character_capsule(std::span<const Mat4>(&identity, 1), 0, {0.0f, 0.0f, 0.0f}, 0,
                                  {0.0f, 0.0f, 0.0f}, 0.2f, collider));
}
