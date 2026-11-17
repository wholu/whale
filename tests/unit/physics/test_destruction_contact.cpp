// test_destruction_contact.cpp - part of tests/unit/physics/test_destruction_depth.cpp, split out by the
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

TEST_CASE(destruction_contact_ingestion_threshold_order_and_overflow) {
    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 71;
    params.chunk_budget = 4;
    params.density = 100.0f;
    params.break_threshold = 1000.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.health = 100.0f;
    settings.impact_threshold = 2.0f;
    settings.damage_per_impulse = 1.0f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());

    Array<ContactEvent> events;
    // At or below threshold, invalid, and overflow cases apply no damage.
    events.push_back(make_contact(1, 2, 2.0f));
    events.push_back(make_contact(1, 2, 1.5f));
    events.push_back(make_contact(1, 2, std::numeric_limits<f32>::quiet_NaN()));
    events.push_back(make_contact(1, 2, std::numeric_limits<f32>::infinity()));
    events.push_back(make_contact(1, 2, 6.0f, Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}));
    // A zero normal falls back to +Y; 6 N*s - 2 N*s threshold = 4 damage.
    events.push_back(make_contact(1, 2, 6.0f, Vec3{0.1f, 0.0f, 0.0f}, Vec3{}));

    const ContactIngestionResult first = destruction.ingest_contact_events(events);
    CHECK(first.events_scanned == events.size());
    CHECK(first.events_routed == 1);
    CHECK(first.intact_hits == 1);
    CHECK(first.rejected == 5);
    CHECK_NEAR(first.damage, 4.0f, 1.0e-5f);
    CHECK_NEAR(destruction.accumulated_damage(handle), 4.0f, 1.0e-5f);

    // The system gate rejects low-energy contacts before per-target conversion.
    destruction.set_contact_impulse_threshold(5.0f);
    CHECK_NEAR(destruction.contact_impulse_threshold(), 5.0f, 1.0e-6f);
    Array<ContactEvent> gated;
    gated.push_back(make_contact(1, 2, 4.0f));
    const ContactIngestionResult rejected = destruction.ingest_contact_events(gated);
    CHECK(rejected.events_routed == 0);
    CHECK(rejected.rejected == 1);
    CHECK_NEAR(destruction.accumulated_damage(handle), 4.0f, 1.0e-5f);

    gated.clear();
    gated.push_back(make_contact(1, 2, 6.0f));
    const ContactIngestionResult admitted = destruction.ingest_contact_events(gated);
    CHECK(admitted.events_routed == 1);
    CHECK_NEAR(destruction.accumulated_damage(handle), 8.0f, 1.0e-5f);

    // Removed events and debris user data without a live chunk are rejected.
    ContactEvent removed = make_contact(1, 2, 10.0f);
    removed.phase = ContactPhase::Removed;
    Array<ContactEvent> detached;
    detached.push_back(removed);
    detached.push_back(make_contact(make_debris_user_data(9999), 2, 10.0f));
    const ContactIngestionResult ignored = destruction.ingest_contact_events(detached);
    CHECK(ignored.events_routed == 0);
    CHECK(ignored.rejected == 2);

    // Overlapping pair order: both sides are canonicalized by user data, so the
    // same event routes to the same side regardless of the caller's array order.
    struct OrderedOutcome {
        std::vector<u64> serials;
        std::vector<Vec3> positions;
        std::vector<Vec3> velocities;
        u32 breaks = 0;
    };
    const auto run_ordered = [&](bool reverse) {
        OrderedOutcome outcome;
        auto run_world = zero_gravity_world();
        DestructionSystem run(*run_world);
        (void)run.register_asset(generated.asset);
        DestructibleSettings ordered_settings = firm_settings();
        ordered_settings.health = 100.0f;
        ordered_settings.impact_threshold = 0.0f;
        ordered_settings.damage_per_impulse = 1.0f;
        ordered_settings.break_impulse = 1.0f;
        const BodyHandle run_body = add_mass_box(*run_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
        const DestructibleHandle run_handle = run.create(run_body, hash, ordered_settings, 1);
        if (!run_handle.valid()) {
            return outcome;
        }

        Array<ContactEvent> batch;
        const ContactEvent at_origin = make_contact(1, 2, 60.0f, Vec3{0.0f, 0.0f, 0.0f});
        const ContactEvent at_one = make_contact(1, 2, 60.0f, Vec3{0.0f, 0.0f, 1.0f});
        if (reverse) {
            batch.push_back(at_one);
            batch.push_back(at_origin);
        } else {
            batch.push_back(at_origin);
            batch.push_back(at_one);
        }
        const ContactIngestionResult routed = run.ingest_contact_events(batch);
        outcome.breaks = routed.breaks;
        if (routed.breaks != 1 || routed.intact_hits != 2) {
            return outcome;
        }
        run_world->flush_before_step();

        for (const DebrisSnapshot& snapshot : run.snapshots()) {
            outcome.serials.push_back(snapshot.serial);
            outcome.positions.push_back(snapshot.position);
            outcome.velocities.push_back(run_world->get_body_state(snapshot.body).linear_velocity);
        }
        return outcome;
    };

    const OrderedOutcome forward = run_ordered(false);
    const OrderedOutcome backward = run_ordered(true);
    REQUIRE(!forward.serials.empty());
    REQUIRE(forward.serials.size() == backward.serials.size());
    CHECK(forward.breaks == backward.breaks);
    for (usize index = 0; index < forward.serials.size(); ++index) {
        CHECK(forward.serials[index] == backward.serials[index]);
        CHECK(exact_vec(forward.positions[index], backward.positions[index]));
        CHECK(exact_vec(forward.velocities[index], backward.velocities[index]));
    }

    // Same body pair, point and impulse, different normals: the normal orients the stored
    // impulse, so the comparator must include it or the debris velocities depend on array order.
    const auto run_normal_order = [&](bool reverse) {
        OrderedOutcome outcome;
        auto run_world = zero_gravity_world();
        DestructionSystem run(*run_world);
        (void)run.register_asset(generated.asset);
        DestructibleSettings ordered_settings = firm_settings();
        ordered_settings.health = 100.0f;
        ordered_settings.impact_threshold = 0.0f;
        ordered_settings.damage_per_impulse = 1.0f;
        ordered_settings.break_impulse = 1.0f;
        const BodyHandle run_body = add_mass_box(*run_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
        const DestructibleHandle run_handle = run.create(run_body, hash, ordered_settings, 1);
        if (!run_handle.valid()) {
            return outcome;
        }

        const ContactEvent upward =
            make_contact(1, 2, 60.0f, Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
        const ContactEvent sideways =
            make_contact(1, 2, 60.0f, Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f});
        Array<ContactEvent> batch;
        if (reverse) {
            batch.push_back(sideways);
            batch.push_back(upward);
        } else {
            batch.push_back(upward);
            batch.push_back(sideways);
        }
        const ContactIngestionResult routed = run.ingest_contact_events(batch);
        outcome.breaks = routed.breaks;
        if (routed.breaks != 1) {
            return outcome;
        }
        run_world->flush_before_step();
        for (const DebrisSnapshot& snapshot : run.snapshots()) {
            outcome.serials.push_back(snapshot.serial);
            outcome.positions.push_back(snapshot.position);
            outcome.velocities.push_back(run_world->get_body_state(snapshot.body).linear_velocity);
        }
        return outcome;
    };

    const OrderedOutcome normals_forward = run_normal_order(false);
    const OrderedOutcome normals_backward = run_normal_order(true);
    REQUIRE(!normals_forward.serials.empty());
    REQUIRE(normals_forward.serials.size() == normals_backward.serials.size());
    for (usize index = 0; index < normals_forward.serials.size(); ++index) {
        CHECK(normals_forward.serials[index] == normals_backward.serials[index]);
        CHECK(exact_vec(normals_forward.positions[index], normals_backward.positions[index]));
        CHECK(exact_vec(normals_forward.velocities[index], normals_backward.velocities[index]));
    }
}

TEST_CASE(destruction_recursive_fracture_generates_and_splits_to_authored_depth) {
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
    CHECK(generated.asset.root_count == 2);
    CHECK(generated.asset.chunks.size() == 30);
    CHECK(generated.asset.max_depth == 3);

    u32 depth_counts[4] = {0, 0, 0, 0};
    for (const FractureChunk& parent : generated.asset.chunks) {
        REQUIRE(parent.depth <= 3);
        ++depth_counts[parent.depth];
        f32 child_mass = 0.0f;
        u32 child_count = 0;
        for (const FractureChunk& child : generated.asset.chunks) {
            if (child.parent == parent.id) {
                child_mass += child.mass;
                ++child_count;
            }
        }
        if (child_count > 0) {
            CHECK(child_count == 2);
            CHECK_NEAR(child_mass, parent.mass, 1.0e-4f);
        }
    }
    CHECK(depth_counts[0] == 2);
    CHECK(depth_counts[1] == 4);
    CHECK(depth_counts[2] == 8);
    CHECK(depth_counts[3] == 16);

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.health = 1000.0f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f}));

    Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 2);
    CHECK(snapshots[0].depth == 0);
    CHECK(snapshots[1].depth == 0);
    const u64 root_serial = snapshots[0].serial;
    const f32 authored_mass = generated.asset.total_mass;

    // Level 1: root -> children.
    CHECK(destruction.damage_debris(root_serial, 1.0e9f, Vec3{0.0f, 2.0f, 0.0f}) > 0.0f);
    Array<ChunkFractureEvent> fractures = destruction.take_fracture_events();
    REQUIRE(fractures.size() == 1);
    CHECK(fractures[0].parent_serial == root_serial);
    CHECK(fractures[0].parent_depth == 0);
    CHECK(fractures[0].child_depth == 1);
    CHECK(fractures[0].depth_limit == kMaxFractureDepth);
    CHECK(fractures[0].child_count == 2);
    CHECK_NEAR(fractures[0].child_mass, generated.asset.chunks[0].mass, 1.0e-4f);
    snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 3);
    CHECK_NEAR(destruction.live_debris_mass(handle), authored_mass, 1.0e-4f);
    u64 child_serial = 0;
    for (const DebrisSnapshot& snapshot : snapshots) {
        if (snapshot.depth == 1 && snapshot.chunk_id == generated.asset.chunks[2].id) {
            child_serial = snapshot.serial;
        }
    }
    REQUIRE(child_serial != 0);

    // Level 2: child -> grandchildren.
    CHECK(destruction.damage_debris(child_serial, 1.0e9f, Vec3{0.0f, 2.0f, 0.0f}) > 0.0f);
    fractures = destruction.take_fracture_events();
    REQUIRE(fractures.size() == 1);
    CHECK(fractures[0].parent_depth == 1);
    CHECK(fractures[0].child_depth == 2);
    CHECK(fractures[0].child_count == 2);
    snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 4);
    CHECK_NEAR(destruction.live_debris_mass(handle), authored_mass, 1.0e-4f);
    u64 grandchild_serial = 0;
    for (const DebrisSnapshot& snapshot : snapshots) {
        if (snapshot.depth == 2) {
            grandchild_serial = snapshot.serial;
            break;
        }
    }
    REQUIRE(grandchild_serial != 0);

    // Level 3: grandchild -> authored great-grandchildren; then the leaf is a no-op.
    CHECK(destruction.damage_debris(grandchild_serial, 1.0e9f, Vec3{0.0f, 2.0f, 0.0f}) > 0.0f);
    fractures = destruction.take_fracture_events();
    REQUIRE(fractures.size() == 1);
    CHECK(fractures[0].parent_depth == 2);
    CHECK(fractures[0].child_depth == 3);
    CHECK(fractures[0].child_count == 2);
    snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 5);
    CHECK_NEAR(destruction.live_debris_mass(handle), authored_mass, 1.0e-4f);
    u64 leaf_serial = 0;
    for (const DebrisSnapshot& snapshot : snapshots) {
        if (snapshot.depth == 3) {
            leaf_serial = snapshot.serial;
            break;
        }
    }
    REQUIRE(leaf_serial != 0);
    CHECK(!destruction.fracture_debris(leaf_serial));
    CHECK(destruction.take_fracture_events().empty());

    // Runtime hard cap: a forged depth-16 root must not split into depth 17.
    FractureAsset forged;
    forged.break_threshold = 10.0f;
    forged.total_mass = 2.0f;
    forged.root_count = 1;
    forged.max_depth = static_cast<u8>(kMaxFractureDepth + 1u);
    FractureChunk deep_root;
    deep_root.id = 0;
    deep_root.depth = kMaxFractureDepth;
    deep_root.half_extents = Vec3{0.25f, 0.25f, 0.25f};
    deep_root.mass = 2.0f;
    deep_root.volume = 2.0f / 100.0f;
    forged.chunks.push_back(deep_root);
    FractureChunk over_deep_child;
    over_deep_child.id = 1;
    over_deep_child.parent = 0;
    over_deep_child.depth = static_cast<u8>(kMaxFractureDepth + 1u);
    over_deep_child.half_extents = Vec3{0.2f, 0.25f, 0.25f};
    over_deep_child.mass = 2.0f;
    forged.chunks.push_back(over_deep_child);

    auto deep_world = zero_gravity_world();
    DestructionSystem deep(*deep_world);
    const u64 deep_hash = deep.register_asset(forged);
    REQUIRE(deep_hash != 0);
    DestructibleSettings deep_settings = firm_settings();
    const BodyHandle deep_body = add_mass_box(*deep_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle deep_handle = deep.create(deep_body, deep_hash, deep_settings, 1);
    REQUIRE(deep_handle.valid());
    REQUIRE(deep.break_now(deep_handle));
    const Array<DebrisSnapshot> deep_live = deep.snapshots();
    REQUIRE(deep_live.size() == 1);
    CHECK(deep_live[0].depth == kMaxFractureDepth);
    CHECK(deep.damage_debris(deep_live[0].serial, 1.0e9f, Vec3{}) > 0.0f);
    CHECK(deep.take_fracture_events().empty());
    CHECK(deep.snapshots().size() == 1);
}

TEST_CASE(destruction_same_tick_field_kicks_pending_debris_and_counts_splits) {
    FractureGenerationParams flat_params;
    flat_params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    flat_params.seed = 91;
    flat_params.chunk_budget = 4;
    flat_params.density = 100.0f;
    flat_params.break_threshold = 1000.0f;
    const FractureGenerationResult flat = generate_fracture(flat_params);
    REQUIRE(flat.ok);

    const auto run_kick = [](const FractureAsset& asset) {
        auto world = zero_gravity_world();
        DestructionSystem destruction(*world);
        const u64 hash = destruction.register_asset(asset);
        DestructibleSettings settings = firm_settings();
        settings.health = 1000.0f;
        settings.break_impulse = 0.0f;
        settings.chunk_health_per_kg = 1000.0f;
        const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 8.0f, 1);
        const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
        std::vector<u64> serials;
        std::vector<Vec3> velocities;
        if (!handle.valid() || !destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f})) {
            return std::make_pair(serials, velocities);
        }

        RadialField field;
        field.center = Vec3{0.0f, 2.0f, 0.0f};
        field.radius = 10.0f;
        field.impulse = 10.0f;
        field.damage_scale = 1.0f;
        field.upward_bias = 0.0f;
        const RadialFieldResult result = destruction.apply_radial_field(field);
        CHECK(result.debris_targets == 4);
        CHECK(result.debris_fractured == 0);

        // Bodies are still pending here; the kick is replayed by the flush.
        for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
            CHECK_NEAR(length(world->get_body_state(snapshot.body).linear_velocity), 0.0f, 1.0e-6f);
        }
        world->flush_before_step();

        for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
            const Vec3 velocity = world->get_body_state(snapshot.body).linear_velocity;
            CHECK(length(velocity) > 0.0f);
            serials.push_back(snapshot.serial);
            velocities.push_back(velocity);
        }
        return std::make_pair(serials, velocities);
    };

    const auto first = run_kick(flat.asset);
    const auto again = run_kick(flat.asset);
    REQUIRE(first.first.size() == 4);
    REQUIRE(again.first.size() == first.first.size());
    for (usize index = 0; index < first.first.size(); ++index) {
        CHECK(first.first[index] == again.first[index]);
        CHECK(exact_vec(first.second[index], again.second[index]));
    }

    // A field that fractures a live chunk reports exactly one split, not a
    // disappearance inferred by a second lookup.
    FractureGenerationParams tree_params;
    tree_params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    tree_params.seed = 92;
    tree_params.chunk_budget = 4;
    tree_params.density = 10.0f;
    tree_params.hierarchy_children = 3;
    tree_params.break_threshold = 1000.0f;
    const FractureGenerationResult tree = generate_fracture(tree_params);
    REQUIRE(tree.ok);
    REQUIRE(tree.asset.root_count == 1);

    auto split_world = zero_gravity_world();
    DestructionSystem split(*split_world);
    const u64 split_hash = split.register_asset(tree.asset);
    DestructibleSettings split_settings = firm_settings();
    split_settings.health = 1000.0f;
    split_settings.chunk_health_per_kg = 0.5f;
    const BodyHandle split_body = add_mass_box(*split_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle split_handle = split.create(split_body, split_hash, split_settings, 1);
    REQUIRE(split_handle.valid());
    REQUIRE(split.break_now(split_handle));
    RadialField split_field;
    split_field.center = Vec3{0.0f, 0.0f, 0.0f};
    split_field.radius = 10.0f;
    split_field.impulse = 100.0f;
    split_field.upward_bias = 0.0f;
    const RadialFieldResult split_result = split.apply_radial_field(split_field);
    CHECK(split_result.debris_targets == 1);
    CHECK(split_result.debris_fractured == 1);
    const Array<ChunkFractureEvent> split_events = split.take_fracture_events();
    REQUIRE(split_events.size() == 1);
    CHECK(split_events[0].child_count == 3);
    CHECK(split_events[0].child_depth == 1);

    // A flat leaf reaches zero health but has no authored children: the count
    // must stay zero.
    auto leaf_world = zero_gravity_world();
    DestructionSystem leaf(*leaf_world);
    const u64 leaf_hash = leaf.register_asset(flat.asset);
    DestructibleSettings leaf_settings = firm_settings();
    leaf_settings.health = 1000.0f;
    leaf_settings.chunk_health_per_kg = 0.01f;
    const BodyHandle leaf_body = add_mass_box(*leaf_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle leaf_handle = leaf.create(leaf_body, leaf_hash, leaf_settings, 1);
    REQUIRE(leaf_handle.valid());
    REQUIRE(leaf.break_now(leaf_handle));
    RadialField leaf_field;
    leaf_field.center = Vec3{0.0f, 0.0f, 0.0f};
    leaf_field.radius = 10.0f;
    leaf_field.impulse = 1000.0f;
    const RadialFieldResult leaf_result = leaf.apply_radial_field(leaf_field);
    CHECK(leaf_result.debris_targets == 4);
    CHECK(leaf_result.debris_fractured == 0);
    CHECK(leaf.take_fracture_events().empty());
}

TEST_CASE(destruction_event_queues_are_hard_capped) {
    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 111;
    params.chunk_budget = 16;
    params.density = 10.0f;
    params.break_threshold = 1000.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    REQUIRE(generated.asset.chunks.size() == 16);

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.max_live_debris = 1;
    settings.debris_lifetime = 0.0f;
    settings.eviction_distance = 0.0f;
    settings.evict_when_asleep = false;

    constexpr u32 kCycles = 300;
    for (u32 cycle = 0; cycle < kCycles; ++cycle) {
        const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 8.0f, cycle + 1u);
        const DestructibleHandle handle = destruction.create(body, hash, settings, cycle + 1u);
        REQUIRE(handle.valid());
        REQUIRE(destruction.break_now(handle));
        REQUIRE(destruction.remove(handle));
    }

    // 15 budget evictions plus the removal of the last live chunk per cycle.
    constexpr u64 kTotalFades = static_cast<u64>(kCycles) * 16u;
    const Array<DebrisFadeEvent> fades = destruction.take_fade_events();
    CHECK(fades.size() == kMaxPendingDestructionEvents);
    CHECK(destruction.dropped_events() == kTotalFades - kMaxPendingDestructionEvents);
    CHECK(destruction.take_break_events().size() == kCycles);
    CHECK(destruction.take_fracture_events().empty());
}

