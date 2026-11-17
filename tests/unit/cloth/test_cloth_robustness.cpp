// Robustness cases for the cloth solver: params, colliders and dt values a gameplay caller can feed it.
//
// A cloth is a physics integrator, so the worst input is not a crash but a NaN: one non-finite
// compliance or damping value spreads through every constraint solve and the whole mesh disappears a
// frame later, on the GPU, where it cannot be bisected. These tests pin that the solver stays finite
// no matter how poisoned the parameters are.

#include "whale/cloth/Cloth.h"

#include "test_framework.h"

#include <cmath>
#include <limits>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::cloth;

namespace {

constexpr f32 kStep = 1.0f / 60.0f;

bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool all_positions_finite(const Cloth& cloth) {
    for (const Vec3& position : cloth.positions()) {
        if (!finite(position)) {
            return false;
        }
    }
    for (const Vec3& velocity : cloth.velocities()) {
        if (!finite(velocity)) {
            return false;
        }
    }
    return true;
}

ClothParams settled_params() {
    ClothParams params;
    params.wind = {};
    params.substeps = 3;
    params.iterations = 5;
    return params;
}

Cloth build_grid() {
    ClothDesc desc;
    constexpr u32 columns = 5;
    constexpr u32 rows = 6;
    for (u32 row = 0; row < rows; ++row) {
        for (u32 column = 0; column < columns; ++column) {
            const f32 u = static_cast<f32>(column) / static_cast<f32>(columns - 1);
            const f32 v = static_cast<f32>(row) / static_cast<f32>(rows - 1);
            desc.rest_positions.push_back({(u - 0.5f) * 0.8f, 1.0f - v * 1.2f, 0.0f});
            desc.pinned.push_back(row == 0 ? 1u : 0u);
        }
    }
    for (u32 row = 0; row + 1 < rows; ++row) {
        for (u32 column = 0; column + 1 < columns; ++column) {
            const u32 i0 = row * columns + column;
            const u32 i1 = i0 + 1;
            const u32 i2 = i0 + columns;
            const u32 i3 = i2 + 1;
            for (const u32 index : {i0, i1, i2, i1, i3, i2}) {
                desc.indices.push_back(index);
            }
        }
    }
    Cloth cloth;
    CHECK(cloth.build(desc, settled_params()));
    return cloth;
}

} // namespace

TEST_CASE(cloth_poisoned_params_never_produce_non_finite_state) {
    constexpr f32 nan = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 inf = std::numeric_limits<f32>::infinity();

    // Every scalar field that the solver reads, given a non-finite value one at a time. The build-time
    // sanitizer must not let any of them reach the constraint solve.
    ClothParams poison = settled_params();
    const std::vector<ClothParams> variants = [&] {
        std::vector<ClothParams> out;
        out.push_back([&] { ClothParams p = poison; p.gravity.y = nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.damping = nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.max_stretch = nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.max_speed = inf; return p; }());
        out.push_back([&] { ClothParams p = poison; p.max_acceleration = -inf; return p; }());
        out.push_back([&] { ClothParams p = poison; p.edge_compliance = nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.bend_compliance = -nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.thickness = inf; return p; }());
        out.push_back([&] { ClothParams p = poison; p.wind_drag = nan; return p; }());
        out.push_back([&] { ClothParams p = poison; p.anim_drive_stiffness = inf; return p; }());
        return out;
    }();

    for (usize index = 0; index < variants.size(); ++index) {
        Cloth cloth = build_grid();
        cloth.set_params(variants[index]);
        for (u32 frame = 0; frame < 60; ++frame) {
            cloth.step(kStep);
            if (!all_positions_finite(cloth)) {
                std::printf("    poisoned variant %llu produced a non-finite vertex at frame %u\n",
                            static_cast<unsigned long long>(index), frame);
                break;
            }
        }
        CHECK(all_positions_finite(cloth));
    }
}

TEST_CASE(cloth_degenerate_dt_is_inert_and_large_dt_is_clamped) {
    Cloth cloth = build_grid();
    const u64 baseline = cloth.state_hash();

    // Zero, negative, NaN and infinite dt must leave the state untouched.
    cloth.step(0.0f);
    cloth.step(-1.0f);
    cloth.step(std::numeric_limits<f32>::quiet_NaN());
    cloth.step(std::numeric_limits<f32>::infinity());
    CHECK(cloth.state_hash() == baseline);
    CHECK(cloth.stats().sub_steps_used == 0);

    // A huge dt is clamped to 1/30 s, so the cloth cannot tunnel or explode.
    for (u32 frame = 0; frame < 30; ++frame) {
        cloth.step(10.0f);
    }
    CHECK(all_positions_finite(cloth));
    CHECK(cloth.state_hash() != baseline); // it did move
}

TEST_CASE(cloth_poisoned_colliders_do_not_poison_the_cloth) {
    constexpr f32 nan = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 inf = std::numeric_limits<f32>::infinity();
    Cloth cloth = build_grid();

    const std::vector<Collider> colliders = {
        {.kind = ColliderKind::Sphere, .a = {0.0f, -1.0f, 0.0f}, .radius = nan},
        {.kind = ColliderKind::Capsule, .a = {-1.0f, -1.0f, 0.0f}, .b = {1.0f, -1.0f, 0.0f},
         .radius = inf},
    };
    cloth.set_colliders(colliders);

    for (u32 frame = 0; frame < 30; ++frame) {
        cloth.step(kStep);
        CHECK(all_positions_finite(cloth));
    }
}

TEST_CASE(cloth_adopt_state_rejects_wrong_sizes_and_non_finite_vertices) {
    constexpr f32 nan = std::numeric_limits<f32>::quiet_NaN();
    Cloth cloth = build_grid();
    const u32 count = cloth.vertex_count();
    REQUIRE(count > 3u);
    const u64 baseline = cloth.state_hash();

    std::vector<Vec3> short_positions(count - 1u, {0.0f, 0.0f, 0.0f});
    std::vector<Vec3> velocities(count, {0.0f, 0.0f, 0.0f});
    cloth.adopt_state(short_positions, velocities);
    CHECK(cloth.state_hash() == baseline); // rejected, state untouched

    std::vector<Vec3> nan_positions(count, {0.0f, 0.0f, 0.0f});
    nan_positions[count / 2u] = {nan, 0.0f, 0.0f};
    cloth.adopt_state(nan_positions, velocities);
    CHECK(cloth.state_hash() == baseline); // rejected, state untouched

    // A correct, finite adopt actually changes the state.
    std::vector<Vec3> valid_positions(count, {0.5f, -0.1f, 0.3f});
    cloth.adopt_state(valid_positions, velocities);
    CHECK(cloth.state_hash() != baseline);
    CHECK(all_positions_finite(cloth));
}

TEST_CASE(cloth_state_hash_is_stable_for_identical_replays) {
    Cloth first = build_grid();
    Cloth second = build_grid();
    for (u32 frame = 0; frame < 30; ++frame) {
        first.step(kStep);
        second.step(kStep);
        CHECK(first.state_hash() == second.state_hash());
    }
}