// test_destruction_evidence.cpp - part of tests/unit/physics/test_destruction_depth.cpp, split out by the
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

TEST_CASE(destruction_cpu_state_table_evidence) {
    FractureGenerationParams params;
    params.half_extents = Vec3{1.0f, 0.5f, 0.5f};
    params.seed = 99;
    params.chunk_budget = 12;
    params.density = 120.0f;
    params.hierarchy_children = 2;
    params.break_threshold = 500.0f;
    params.pattern = FracturePattern::Slab;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);

    std::printf("[destruction-table] fixture pattern=slab seed=99 budget=12 density=120 "
                "hierarchy_children=2\n");
    std::printf("[destruction-table] asset roots=%u chunks=%zu total_mass=%.6f hash=%llu\n",
                generated.asset.root_count, generated.asset.chunks.size(),
                static_cast<double>(generated.asset.total_mass),
                static_cast<unsigned long long>(generated.asset.hash));
    for (const FractureChunk& chunk : generated.asset.chunks) {
        if (chunk.parent != kNoChunkParent) {
            continue;
        }
        std::printf("[destruction-table] root id=%u mass=%.6f volume=%.6f pos=(%.4f,%.4f,%.4f)\n", chunk.id,
                    static_cast<double>(chunk.mass), static_cast<double>(chunk.volume),
                    static_cast<double>(chunk.local_position.x), static_cast<double>(chunk.local_position.y),
                    static_cast<double>(chunk.local_position.z));
    }

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world, 12);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.break_impulse = 1.5f;
    settings.max_live_debris = 12;
    settings.chunk_health_per_kg = 0.5f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 12.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f}));
    world->flush_before_step();
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        std::printf("[destruction-table] break serial=%llu chunk=%u depth=%u mass=%.6f\n",
                    static_cast<unsigned long long>(snapshot.serial), snapshot.chunk_id,
                    static_cast<unsigned>(snapshot.depth),
                    static_cast<double>(world->get_body_state(snapshot.body).mass));
    }

    RadialField field;
    field.center = Vec3{0.0f, 2.0f, 0.0f};
    field.radius = 4.0f;
    field.impulse = 90.0f;
    field.upward_bias = 0.15f;
    const RadialFieldResult field_result = destruction.apply_radial_field(field);
    std::printf("[destruction-table] field intact=%u debris=%u fractured=%u impulse=%.6f\n",
                field_result.intact_targets, field_result.debris_targets, field_result.debris_fractured,
                static_cast<double>(field_result.total_impulse));
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        std::printf("[destruction-table] live serial=%llu chunk=%u depth=%u age=%.3f pos=(%.4f,"
                    "%.4f,%.4f)\n",
                    static_cast<unsigned long long>(snapshot.serial), snapshot.chunk_id,
                    static_cast<unsigned>(snapshot.depth), static_cast<double>(snapshot.age),
                    static_cast<double>(snapshot.position.x), static_cast<double>(snapshot.position.y),
                    static_cast<double>(snapshot.position.z));
    }
    CHECK(destruction.live_debris_count() <= destruction.global_debris_budget());
}

TEST_CASE(destruction_contact_depth_state_table_evidence) {
    FractureGenerationParams params;
    params.half_extents = Vec3{1.0f, 1.0f, 1.0f};
    params.seed = 137;
    params.chunk_budget = 30;
    params.density = 100.0f;
    params.hierarchy_children = 2;
    params.hierarchy_levels = 3;
    params.break_threshold = 1000.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    std::printf("[destruction-depth-table] asset seed=137 budget=30 children=2 levels=3 roots=%u "
                "chunks=%zu max_depth=%u total_mass=%.6f hash=%llu\n",
                generated.asset.root_count, generated.asset.chunks.size(),
                static_cast<unsigned>(generated.asset.max_depth),
                static_cast<double>(generated.asset.total_mass),
                static_cast<unsigned long long>(generated.asset.hash));

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.health = 100.0f;
    settings.impact_threshold = 2.0f;
    settings.damage_per_impulse = 1.0f;
    settings.break_impulse = 0.0f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());

    Array<ContactEvent> contacts;
    contacts.push_back(make_contact(1, 2, 60.0f, Vec3{0.0f, 2.0f, 1.0f}));
    contacts.push_back(make_contact(1, 2, 60.0f, Vec3{0.0f, 2.0f, 0.0f}));
    const ContactIngestionResult contact_result = destruction.ingest_contact_events(contacts);
    std::printf("[destruction-depth-table] contact scanned=%u routed=%u intact=%u breaks=%u damage=%.6f "
                "impulse=%.6f rejected=%u\n",
                contact_result.events_scanned, contact_result.events_routed, contact_result.intact_hits,
                contact_result.breaks, static_cast<double>(contact_result.damage),
                static_cast<double>(contact_result.impulse), contact_result.rejected);

    RadialField field;
    field.center = Vec3{0.0f, 2.0f, 0.0f};
    field.radius = 4.0f;
    field.impulse = 90.0f;
    field.upward_bias = 0.15f;
    const RadialFieldResult field_result = destruction.apply_radial_field(field);
    world->flush_before_step();
    std::printf("[destruction-depth-table] field intact=%u debris=%u fractured=%u impulse=%.6f\n",
                field_result.intact_targets, field_result.debris_targets, field_result.debris_fractured,
                static_cast<double>(field_result.total_impulse));
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        const BodyState state = world->get_body_state(snapshot.body);
        std::printf("[destruction-depth-table] kick serial=%llu chunk=%u depth=%u vel=(%.6f,%.6f,%.6f)\n",
                    static_cast<unsigned long long>(snapshot.serial), snapshot.chunk_id,
                    static_cast<unsigned>(snapshot.depth), static_cast<double>(state.linear_velocity.x),
                    static_cast<double>(state.linear_velocity.y),
                    static_cast<double>(state.linear_velocity.z));
    }

    Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 2);
    u64 parent_serial = snapshots[0].serial;
    for (u32 level = 1; level <= 3; ++level) {
        (void)destruction.damage_debris(parent_serial, 1.0e9f, Vec3{0.0f, 2.0f, 0.0f});
        const Array<ChunkFractureEvent> events = destruction.take_fracture_events();
        REQUIRE(events.size() == 1);
        std::printf("[destruction-depth-table] fracture level=%u parent_serial=%llu parent_chunk=%u "
                    "parent_depth=%u child_depth=%u children=%u child_mass=%.6f\n",
                    level, static_cast<unsigned long long>(events[0].parent_serial),
                    events[0].parent_chunk, static_cast<unsigned>(events[0].parent_depth),
                    static_cast<unsigned>(events[0].child_depth), events[0].child_count,
                    static_cast<double>(events[0].child_mass));
        snapshots = destruction.snapshots();
        parent_serial = 0;
        for (const DebrisSnapshot& snapshot : snapshots) {
            if (snapshot.depth == level) {
                parent_serial = snapshot.serial;
                break;
            }
        }
        REQUIRE(parent_serial != 0);
    }
    std::printf("[destruction-depth-table] live debris=%u mass=%.6f\n", destruction.live_debris_count(),
                static_cast<double>(destruction.live_debris_mass_total()));
    CHECK_NEAR(destruction.live_debris_mass(handle), generated.asset.total_mass, 1.0e-4f);
}

TEST_CASE(destruction_hierarchy_json_validation_and_component_roundtrip) {
    FractureAsset asset;
    std::string error;
    const char* duplicate_ids = "{\"chunks\":[{\"id\":7,\"mass\":1},{\"id\":7,\"mass\":1}]}";
    CHECK(!load_fracture_asset(duplicate_ids, asset, &error));
    CHECK(!error.empty());

    const char* missing_parent = "{\"chunks\":[{\"id\":1,\"mass\":1},{\"id\":2,\"parent\":99,\"mass\":1}]}";
    CHECK(!load_fracture_asset(missing_parent, asset, &error));

    const char* bad_depth =
        "{\"chunks\":[{\"id\":1,\"mass\":1},{\"id\":2,\"parent\":1,\"depth\":3,\"mass\":1}]}";
    CHECK(!load_fracture_asset(bad_depth, asset, &error));

    const char* bad_child_mass = "{\"chunks\":[{\"id\":1,\"mass\":2},{\"id\":2,\"parent\":1,\"mass\":1}]}";
    CHECK(!load_fracture_asset(bad_child_mass, asset, &error));

    const char* good = "{\"chunks\":[{\"id\":10,\"mass\":2},{\"id\":11,\"parent\":10,\"mass\":2}]}";
    REQUIRE(load_fracture_asset(good, asset, &error));
    CHECK(asset.root_count == 1);
    CHECK(asset.max_depth == 1);
    REQUIRE(asset.chunks.size() == 2);
    CHECK(asset.chunks[1].parent == 10);
    CHECK(asset.chunks[1].depth == 1);

    Scene scene;
    const Entity entity = scene.create_with_transform();
    DestructibleComponent component;
    component.asset_hash = 0xABCDEF0123456789ull;
    component.health = 12.0f;
    component.max_health = 40.0f;
    component.impact_threshold = 1.5f;
    component.damage_per_impulse = 2.0f;
    component.break_impulse = 3.0f;
    component.max_live_debris = 7;
    component.debris_lifetime = 4.0f;
    component.eviction_distance = 30.0f;
    component.eviction_policy = DebrisEvictionPolicy::SmallestFirst;
    component.inherit_velocity = false;
    component.evict_when_asleep = false;
    component.allow_secondary_fracture = false;
    component.chunk_health_per_kg = 77.0f;
    component.enabled = true;
    scene.registry().emplace<DestructibleComponent>(entity, component);

    const std::vector<u8> bytes = save_scene(scene, scene.components());
    REQUIRE(!bytes.empty());
    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    const DestructibleComponent* restored = loaded.registry().try_get<DestructibleComponent>(entity);
    REQUIRE(restored != nullptr);
    CHECK(restored->eviction_policy == DebrisEvictionPolicy::SmallestFirst);
    CHECK(restored->allow_secondary_fracture == false);
    CHECK_NEAR(restored->chunk_health_per_kg, 77.0f, 1.0e-5f);
    CHECK(restored->inherit_velocity == false);
    CHECK(restored->evict_when_asleep == false);
}

