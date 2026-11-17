// test_destruction_depth.cpp - part of tests/unit/physics/test_destruction_depth.cpp, split out by the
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

TEST_CASE(destruction_generator_slab_is_deterministic_bounded_and_mass_conserving) {
    FractureGenerationParams params;
    params.half_extents = Vec3{2.0f, 1.0f, 1.0f};
    params.seed = 1234;
    params.chunk_budget = 12;
    params.density = 50.0f;
    params.break_threshold = 250.0f;

    const FractureGenerationResult first = generate_fracture(params);
    REQUIRE(first.ok);
    REQUIRE(first.asset.chunks.size() == 12);
    CHECK(first.asset.root_count == 12);
    CHECK(first.asset.max_depth == 0);
    CHECK_NEAR(first.asset.total_mass, 16.0f * 50.0f, 1.0e-3f);
    CHECK(first.asset.break_threshold == 250.0f);
    CHECK(first.asset.hash != 0);

    for (usize index = 0; index < first.asset.chunks.size(); ++index) {
        const FractureChunk& chunk = first.asset.chunks[index];
        CHECK(chunk.id == static_cast<u32>(index));
        CHECK(chunk.parent == kNoChunkParent);
        CHECK(chunk.depth == 0);
        CHECK(chunk.volume > 0.0f);
        CHECK(chunk.mass > 0.0f);
        CHECK_NEAR(chunk.mass, chunk.volume * params.density, 1.0e-2f);
    }

    const FractureGenerationResult again = generate_fracture(params);
    REQUIRE(again.ok);
    CHECK(again.asset.hash == first.asset.hash);
    REQUIRE(again.asset.chunks.size() == first.asset.chunks.size());
    for (usize index = 0; index < first.asset.chunks.size(); ++index) {
        const FractureChunk& a = first.asset.chunks[index];
        const FractureChunk& b = again.asset.chunks[index];
        CHECK(a.id == b.id);
        CHECK(a.mass == b.mass);
        CHECK(a.volume == b.volume);
        CHECK(exact_vec(a.local_position, b.local_position));
        CHECK(exact_vec(a.half_extents, b.half_extents));
    }

    params.seed = 1235;
    const FractureGenerationResult different = generate_fracture(params);
    REQUIRE(different.ok);
    CHECK(different.asset.hash != first.asset.hash);
    // The hash also includes the asset name (which contains the seed), so compare the
    // actual chunk geometry: a constant RNG would still change the name/hash.
    bool geometry_differs = different.asset.chunks.size() != first.asset.chunks.size();
    const usize shared = std::min(different.asset.chunks.size(), first.asset.chunks.size());
    for (usize index = 0; index < shared; ++index) {
        const FractureChunk& a = first.asset.chunks[index];
        const FractureChunk& b = different.asset.chunks[index];
        if (!exact_vec(a.local_position, b.local_position) ||
            !exact_vec(a.half_extents, b.half_extents) || a.mass != b.mass) {
            geometry_differs = true;
        }
    }
    CHECK(geometry_differs);

    params.chunk_budget = 100000;
    const FractureGenerationResult capped = generate_fracture(params);
    REQUIRE(capped.ok);
    CHECK(capped.asset.chunks.size() <= kMaxFractureChunks);

    params.chunk_budget = 0;
    const FractureGenerationResult single = generate_fracture(params);
    REQUIRE(single.ok);
    CHECK(single.asset.chunks.size() == 1);

    FractureGenerationParams invalid = params;
    invalid.half_extents = Vec3{1.0f, 0.0f, 1.0f};
    CHECK(!generate_fracture(invalid).ok);
    invalid = params;
    invalid.density = 0.0f;
    CHECK(!generate_fracture(invalid).ok);
    invalid = params;
    invalid.break_threshold = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!generate_fracture(invalid).ok);
}

TEST_CASE(destruction_generator_voronoi_cells_are_bounded_convex_and_conservative) {
    FractureGenerationParams params;
    params.half_extents = Vec3{1.5f, 1.0f, 0.75f};
    params.seed = 77;
    params.chunk_budget = 10;
    params.density = 200.0f;
    params.pattern = FracturePattern::Voronoi;

    const FractureGenerationResult first = generate_fracture(params);
    REQUIRE(first.ok);
    REQUIRE(first.asset.chunks.size() >= 8);
    CHECK(first.asset.chunks.size() <= 10);
    CHECK(first.asset.root_count == first.asset.chunks.size());

    const f32 source_volume = 8.0f * 1.5f * 1.0f * 0.75f;
    CHECK_NEAR(first.asset.total_mass, source_volume * params.density, 1.0e-2f);

    f32 measured_volume = 0.0f;
    for (const FractureChunk& chunk : first.asset.chunks) {
        CHECK(chunk.hull_points.size() >= 4);
        CHECK(chunk.volume > 0.0f);
        CHECK(chunk.half_extents.x > 0.0f);
        CHECK(chunk.half_extents.y > 0.0f);
        CHECK(chunk.half_extents.z > 0.0f);
        CHECK_NEAR(chunk.mass, chunk.volume * params.density, 1.0e-2f);
        measured_volume += chunk.volume;
        for (const Vec3& point : chunk.hull_points) {
            CHECK(std::fabs(point.x) <= chunk.half_extents.x + 1.0e-4f);
            CHECK(std::fabs(point.y) <= chunk.half_extents.y + 1.0e-4f);
            CHECK(std::fabs(point.z) <= chunk.half_extents.z + 1.0e-4f);
        }
    }
    CHECK_NEAR(measured_volume, source_volume, 1.0e-2f);

    const FractureGenerationResult again = generate_fracture(params);
    REQUIRE(again.ok);
    CHECK(again.asset.hash == first.asset.hash);

    params.seed = 78;
    const FractureGenerationResult different = generate_fracture(params);
    REQUIRE(different.ok);
    CHECK(different.asset.hash != first.asset.hash);

    params.chunk_budget = 500;
    const FractureGenerationResult capped = generate_fracture(params);
    REQUIRE(capped.ok);
    CHECK(capped.asset.chunks.size() <= kMaxVoronoiChunks);
}

TEST_CASE(destruction_chunk_hierarchy_conserves_mass_and_splits_once) {
    FractureGenerationParams params;
    params.half_extents = Vec3{2.0f, 1.0f, 1.0f};
    params.seed = 5;
    params.chunk_budget = 16;
    params.density = 100.0f;
    params.hierarchy_children = 3;
    params.break_threshold = 800.0f;

    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    REQUIRE(generated.asset.root_count == 4);
    REQUIRE(generated.asset.chunks.size() == 16);
    CHECK(generated.asset.max_depth == 1);

    f32 root_mass = 0.0f;
    f32 child_mass = 0.0f;
    for (const FractureChunk& root : generated.asset.chunks) {
        if (root.parent != kNoChunkParent) {
            continue;
        }
        root_mass += root.mass;
        f32 children = 0.0f;
        u32 child_count = 0;
        for (const FractureChunk& chunk : generated.asset.chunks) {
            if (chunk.parent == root.id) {
                CHECK(chunk.depth == 1);
                children += chunk.mass;
                ++child_count;
            }
        }
        CHECK(child_count == 3);
        CHECK_NEAR(children, root.mass, 1.0e-3f);
        child_mass += children;
    }
    CHECK_NEAR(root_mass, generated.asset.total_mass, 1.0e-3f);
    CHECK_NEAR(child_mass, root_mass, 1.0e-3f);

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.health = 800.0f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 16.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());
    CHECK(destruction.chunk_count(handle) == 4);
    REQUIRE(destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f}));

    Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 4);
    for (const DebrisSnapshot& snapshot : snapshots) {
        CHECK(snapshot.depth == 0);
    }
    CHECK_NEAR(destruction.spawned_debris_mass(handle), generated.asset.total_mass, 1.0e-3f);
    CHECK_NEAR(destruction.live_debris_mass(handle), generated.asset.total_mass, 1.0e-3f);

    const u64 parent_serial = snapshots[0].serial;
    const u32 parent_chunk = snapshots[0].chunk_id;

    const f32 applied = destruction.damage_debris(parent_serial, 1.0e6f, Vec3{0.0f, 2.0f, 0.0f});
    CHECK(applied > 0.0f);
    const Array<ChunkFractureEvent> fractures = destruction.take_fracture_events();
    REQUIRE(fractures.size() == 1);
    CHECK(fractures[0].parent_serial == parent_serial);
    CHECK(fractures[0].parent_chunk == parent_chunk);
    CHECK(fractures[0].child_count == 3);
    CHECK(fractures[0].child_mass > 0.0f);

    snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 6); // 4 roots - parent + 3 children

    // No live mass was created or lost by the split.
    CHECK_NEAR(destruction.live_debris_mass(handle), generated.asset.total_mass, 1.0e-3f);
    CHECK_NEAR(destruction.live_debris_mass_total(), generated.asset.total_mass, 1.0e-3f);

    u32 child_count = 0;
    for (const DebrisSnapshot& snapshot : snapshots) {
        if (snapshot.depth == 1) {
            ++child_count;
        }
    }
    CHECK(child_count == 3);

    // Leaf chunks have no authored children; an explicit fracture is a no-op.
    u64 leaf_serial = 0;
    for (const DebrisSnapshot& snapshot : snapshots) {
        if (snapshot.depth == 1) {
            leaf_serial = snapshot.serial;
            break;
        }
    }
    REQUIRE(leaf_serial != 0);
    CHECK(!destruction.fracture_debris(leaf_serial));
    CHECK(destruction.take_fracture_events().empty());
}
