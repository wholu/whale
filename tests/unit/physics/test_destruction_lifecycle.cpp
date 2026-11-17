// test_destruction_lifecycle.cpp - part of tests/unit/physics/test_destruction_depth.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_destruction_shared.h.

#include "whale/physics/DestructibleComponent.h"
#include "whale/physics/DestructionSystem.h"
#include "whale/physics/FractureAsset.h"
#include "whale/physics/FractureGenerator.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "physics_test_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

#include "unit/physics/test_destruction_shared.h"

TEST_CASE(destruction_generator_rejects_oversized_extents) {
    FractureGenerationParams params;
    params.half_extents = Vec3{1.0e13f, 1.0e13f, 1.0e13f};
    params.pattern = FracturePattern::Voronoi;
    const FractureGenerationResult result = generate_fracture(params);
    CHECK(!result.error.empty());
    CHECK(result.asset.empty());
}

TEST_CASE(destruction_create_owns_a_temporary_fracture_asset) {
    std::unique_ptr<PhysicsWorld> world = zero_gravity_world();
    DestructionSystem system(*world, 64);
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 10.0f, 0);
    REQUIRE(body.valid());

    DestructibleHandle handle{};
    {
        FractureGenerationParams params;
        params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
        params.chunk_budget = 4;
        const FractureGenerationResult generated = generate_fracture(params);
        REQUIRE(generated.error.empty());
        REQUIRE(!generated.asset.empty());
        // The caller's asset dies at the closing brace; the system must own a copy
        // because the slot keeps using it for break/split.
        handle = system.create(body, generated.asset, firm_settings());
        REQUIRE(handle.valid());
    }
    CHECK(system.alive(handle));
    CHECK(system.asset_count() == 1u);
    system.break_now(handle, Vec3{0.0f, 2.0f, 0.0f});
    CHECK(system.is_broken(handle));
}

TEST_CASE(destruction_global_smallest_first_picks_light_debris) {
    auto world = zero_gravity_world();
    DestructionSystem destruction(*world, 4);
    destruction.set_global_eviction_policy(DebrisEvictionPolicy::SmallestFirst);
    CHECK(destruction.global_eviction_policy() == DebrisEvictionPolicy::SmallestFirst);

    const auto make_asset = [](f32 density, u32 seed) {
        FractureGenerationParams params;
        params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
        params.seed = seed;
        params.chunk_budget = 4;
        params.density = density;
        params.break_threshold = 10.0f;
        return generate_fracture(params);
    };
    const FractureGenerationResult light = make_asset(1.0f, 61u);
    const FractureGenerationResult heavy = make_asset(100.0f, 62u);
    REQUIRE(light.ok);
    REQUIRE(heavy.ok);
    const u64 light_hash = destruction.register_asset(light.asset);
    const u64 heavy_hash = destruction.register_asset(heavy.asset);
    REQUIRE(light_hash != 0u);
    REQUIRE(heavy_hash != 0u);

    DestructibleSettings settings = firm_settings();
    settings.max_live_debris = 64;
    settings.debris_lifetime = 0.0f;
    settings.eviction_distance = 0.0f;
    settings.evict_when_asleep = false;

    const BodyHandle heavy_body = add_mass_box(*world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const BodyHandle light_body = add_mass_box(*world, Vec3{3.0f, 0.0f, 0.0f}, 8.0f, 2);
    const DestructibleHandle heavy_handle = destruction.create(heavy_body, heavy_hash, settings, 1);
    const DestructibleHandle light_handle = destruction.create(light_body, light_hash, settings, 2);
    REQUIRE(heavy_handle.valid());
    REQUIRE(light_handle.valid());
    REQUIRE(destruction.break_now(heavy_handle));
    REQUIRE(destruction.break_now(light_handle));

    const Array<DebrisSnapshot> live = destruction.snapshots();
    REQUIRE(live.size() == 4u);
    // The four heavy chunks were created first (serials 1..4). OldestFirst would
    // evict exactly those; SmallestFirst must evict the four light chunks that
    // arrived later instead, which makes the two policies distinguishable.
    for (const DebrisSnapshot& snapshot : live) {
        CHECK(snapshot.serial <= 4u);
    }
}

