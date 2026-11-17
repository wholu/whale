#include "physics_test_utils.h"
#include "whale/physics/DestructibleComponent.h"
#include "whale/physics/DestructionSystem.h"
#include "whale/physics/FractureAsset.h"
#include "whale/physics/FractureGenerator.h"
#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/SimulationLoop.h"
#include "whale/scene/systems/DestructionSyncSystem.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"

#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

std::string make_fracture_json(u32 chunk_count, f32 mass_per_chunk, f32 break_threshold = 10.0f) {
    std::string json = "{\n";
    json += "  \"format\": \"whale.fracture\",\n";
    json += "  \"version\": 1,\n";
    json += "  \"name\": \"test_prop\",\n";
    json += "  \"break_threshold\": " + std::to_string(break_threshold) + ",\n";
    json += "  \"chunks\": [\n";
    for (u32 index = 0; index < chunk_count; ++index) {
        const f32 x = (index & 1u) != 0u ? 0.25f : -0.25f;
        const f32 y = (index & 2u) != 0u ? 0.25f : -0.25f;
        const f32 z = (index & 4u) != 0u ? 0.25f : -0.25f;
        json += "    {\"position\": [" + std::to_string(x) + ", " + std::to_string(y) + ", " +
                std::to_string(z) +
                "], \"half_extents\": [0.25, 0.25, 0.25], \"mass\": " + std::to_string(mass_per_chunk) +
                ", \"break_threshold\": 0.0}";
        if (index + 1 < chunk_count) {
            json += ",";
        }
        json += "\n";
    }
    json += "  ],\n";
    json += "  \"total_mass\": " + std::to_string(mass_per_chunk * static_cast<f32>(chunk_count)) + "\n}\n";
    return json;
}

[[nodiscard]] FractureAsset load_asset(u32 chunk_count = 4, f32 mass_per_chunk = 2.0f) {
    FractureAsset asset;
    std::string error;
    const std::string json = make_fracture_json(chunk_count, mass_per_chunk);
    if (!load_fracture_asset(json, asset, &error)) {
        std::printf("    fracture load failed: %s\n", error.c_str());
    }
    return asset;
}

[[nodiscard]] std::unique_ptr<PhysicsWorld> make_zero_gravity_world() {
    PhysicsConfig config = fast_config();
    config.gravity = Vec3{0.0f, 0.0f, 0.0f};
    return make_world(config);
}

[[nodiscard]] BodyHandle add_velocity_box(PhysicsWorld& world, const Vec3& position, const Vec3& velocity) {
    BodyDesc desc;
    desc.shape = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Dynamic;
    desc.position = position;
    desc.linear_velocity = velocity;
    desc.mass = 8.0f;
    desc.user_data = 7;
    return world.create_body(desc);
}

[[nodiscard]] DestructibleSettings breakable_settings() {
    DestructibleSettings settings;
    settings.health = 10.0f;
    settings.impact_threshold = 2.0f;
    settings.damage_per_impulse = 1.0f;
    settings.break_impulse = 1.0f;
    settings.max_live_debris = 64;
    settings.debris_lifetime = 10.0f;
    settings.eviction_distance = 1000.0f;
    return settings;
}

[[nodiscard]] bool same_vec3(const Vec3& a, const Vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

struct ScenarioResult {
    std::vector<u64> serials;
    std::vector<Vec3> positions;
    std::vector<Vec3> velocities;
    std::vector<f32> masses;
    u32 break_events = 0;
};

[[nodiscard]] ScenarioResult run_replay_scenario() {
    auto world = make_world();
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);

    DestructibleSettings settings = breakable_settings();
    settings.health = 10.0f;
    settings.break_impulse = 2.0f;
    settings.eviction_distance = 0.0f;

    const BodyHandle intact = add_box(*world, Vec3{0.6f, 0.6f, 0.6f}, Vec3{0.0f, 4.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 11);
    const DestructibleHandle handle = destruction.create(intact, hash, settings, 11);
    if (!handle.valid()) {
        return {};
    }

    world->flush_before_step();
    for (int step = 0; step < 120; ++step) {
        if (step == 20) {
            (void)destruction.apply_impact(handle, Vec3{12.0f, 0.0f, 0.0f}, Vec3{0.2f, 4.0f, 0.0f});
        }
        world->update(1.0f / 60.0f);
        world->flush_after_step();
        world->flush_before_step();
        destruction.update(1.0f / 60.0f, Vec3{0.0f, 0.0f, 0.0f});
    }

    ScenarioResult result;
    result.break_events = static_cast<u32>(destruction.take_break_events().size());
    const Array<DebrisSnapshot> snapshots = destruction.snapshots();
    result.serials.reserve(snapshots.size());
    result.positions.reserve(snapshots.size());
    result.velocities.reserve(snapshots.size());
    result.masses.reserve(snapshots.size());
    for (const DebrisSnapshot& snapshot : snapshots) {
        result.serials.push_back(snapshot.serial);
        result.positions.push_back(snapshot.position);
        const BodyState state = world->get_body_state(snapshot.body);
        result.velocities.push_back(state.linear_velocity);
        result.masses.push_back(state.mass);
    }
    return result;
}

} // namespace

TEST_CASE(destruction_fracture_asset_json_and_hash) {
    FractureAsset asset;
    std::string error;
    REQUIRE(load_fracture_asset(make_fracture_json(4, 2.5f, 12.0f), asset, &error));
    CHECK(asset.name == "test_prop");
    CHECK(asset.chunks.size() == 4);
    CHECK_NEAR(asset.total_mass, 10.0f, 1.0e-5f);
    CHECK_NEAR(asset.break_threshold, 12.0f, 1.0e-5f);
    CHECK(asset.hash != 0);
    CHECK(fracture_asset_hash(asset) == asset.hash);

    // Formatting and key order do not affect the canonical hash.
    const std::string compact =
        "{\"chunks\":[{\"mass\":2.5,\"half_extents\":[0.25,0.25,0.25],\"position\":[-0.25,-0.25,"
        "-0.25],\"break_threshold\":0},{\"position\":[0.25,-0.25,-0.25],\"mass\":2.5,"
        "\"half_extents\":[0.25,0.25,0.25]},{\"position\":[-0.25,0.25,-0.25],\"mass\":2.5,"
        "\"half_extents\":[0.25,0.25,0.25]},{\"position\":[0.25,0.25,-0.25],\"mass\":2.5,"
        "\"half_extents\":[0.25,0.25,0.25]}],\"name\":\"test_prop\",\"version\":1,"
        "\"format\":\"whale.fracture\",\"break_threshold\":12,\"total_mass\":10}";
    FractureAsset compact_asset;
    REQUIRE(load_fracture_asset(compact, compact_asset, &error));
    CHECK(compact_asset.hash == asset.hash);

    FractureAsset rejected;
    CHECK(!load_fracture_asset("{\"chunks\": []}", rejected, &error));
    CHECK(!error.empty());
    CHECK(!load_fracture_asset(make_fracture_json(4, 0.0f), rejected, &error));
    CHECK(!load_fracture_asset("{\"chunks\":[{\"mass\":1,\"half_extents\":[0,1,1]}]}", rejected, &error));

    // A declared total that disagrees with the chunks is rejected instead of
    // being silently normalized.
    std::string mismatched = make_fracture_json(4, 2.0f);
    const std::string expected = "\"total_mass\": 8.000000";
    const usize position = mismatched.find(expected);
    REQUIRE(position != std::string::npos);
    mismatched.replace(position, expected.size(), "\"total_mass\": 9.0");
    CHECK(!load_fracture_asset(mismatched, rejected, &error));

    // Point clouds derive box extents when half_extents is omitted.
    const char* hull_json = "{\"chunks\":[{\"mass\":1,\"points\":[[-1,-2,-3],[1,2,3],[1,-1,0],[-1,1,0]]}]}";
    FractureAsset hull_asset;
    REQUIRE(load_fracture_asset(hull_json, hull_asset, &error));
    REQUIRE(hull_asset.chunks.size() == 1);
    CHECK_NEAR(hull_asset.chunks[0].half_extents.x, 1.0f, 1.0e-5f);
    CHECK_NEAR(hull_asset.chunks[0].half_extents.y, 2.0f, 1.0e-5f);
    CHECK_NEAR(hull_asset.chunks[0].half_extents.z, 3.0f, 1.0e-5f);
}

TEST_CASE(destruction_threshold_triggers_exactly_once) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    REQUIRE(asset.hash != 0);
    const u64 hash = destruction.register_asset(asset);
    REQUIRE(hash == asset.hash);

    const BodyHandle intact = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 5.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 1);
    const DestructibleHandle handle = destruction.create(intact, hash, breakable_settings(), 1);
    REQUIRE(handle.valid());
    CHECK(destruction.alive(handle));
    CHECK_NEAR(destruction.health(handle), 10.0f, 1.0e-5f);

    // Each 4 N*s impact does 2 damage above a 2 N*s threshold.
    for (int hit = 0; hit < 4; ++hit) {
        CHECK_NEAR(destruction.apply_impact(handle, Vec3{4.0f, 0.0f, 0.0f}, Vec3{0.0f, 5.0f, 0.0f}), 2.0f,
                   1.0e-5f);
        CHECK(!destruction.is_broken(handle));
    }
    CHECK_NEAR(destruction.health(handle), 2.0f, 1.0e-5f);

    CHECK_NEAR(destruction.apply_impact(handle, Vec3{4.0f, 0.0f, 0.0f}, Vec3{0.0f, 5.0f, 0.0f}), 2.0f,
               1.0e-5f);
    CHECK(destruction.is_broken(handle));
    CHECK_NEAR(destruction.health(handle), 0.0f, 1.0e-5f);

    // Further damage and breaks are no-ops; the break event is emitted once.
    CHECK_NEAR(destruction.apply_damage(handle, 100.0f), 0.0f, 1.0e-5f);
    CHECK_NEAR(destruction.apply_impact(handle, Vec3{100.0f, 0.0f, 0.0f}, Vec3{}), 0.0f, 1.0e-5f);
    CHECK(!destruction.break_now(handle));
    const Array<BreakEvent> events = destruction.take_break_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].chunk_count == 4);
    CHECK(events[0].user_data == 1);
    CHECK(destruction.take_break_events().empty());

    world->step(1.0f / 60.0f);
    CHECK(!world->body_alive(intact));
    CHECK(world->body_count() == 4);
    CHECK(destruction.debris_count(handle) == 4);
}

TEST_CASE(destruction_contact_routes_every_matching_user_data) {
    auto world = make_zero_gravity_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);
    REQUIRE(hash != 0);

    const BodyHandle first = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{-1.0f, 2.0f, 0.0f},
                                     MotionType::Dynamic, Layer::Dynamic, 42);
    const BodyHandle second = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{1.0f, 2.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 43);
    const DestructibleHandle a = destruction.create(first, hash, breakable_settings(), 42);
    const DestructibleHandle b = destruction.create(second, hash, breakable_settings(), 42);
    REQUIRE(a.valid());
    REQUIRE(b.valid());

    ContactEvent event;
    event.user_a = 42;
    event.user_b = 1;
    event.phase = ContactPhase::Added;
    event.point = Vec3{0.0f, 2.0f, 0.0f};
    event.normal = Vec3::unit_y();
    event.impulse = 4.0f;
    Array<ContactEvent> events;
    events.push_back(event);

    const ContactIngestionResult result = destruction.ingest_contact_events(events);
    CHECK(result.intact_hits == 2u);
    CHECK(result.events_routed == 1u);
    CHECK_NEAR(result.damage, 4.0f, 1.0e-5f);
    CHECK_NEAR(destruction.health(a), 8.0f, 1.0e-5f);
    CHECK_NEAR(destruction.health(b), 8.0f, 1.0e-5f);
}

TEST_CASE(destruction_chunk_count_and_mass_conservation) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);

    const BodyHandle intact = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 3.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 2);
    const DestructibleHandle handle = destruction.create(intact, hash, breakable_settings(), 2);
    REQUIRE(handle.valid());
    CHECK(destruction.chunk_count(handle) == 4);
    CHECK(destruction.break_now(handle, Vec3{0.0f, 3.0f, 0.0f}));

    CHECK(destruction.debris_count(handle) == asset.chunks.size());
    CHECK_NEAR(destruction.spawned_debris_mass(handle), asset.total_mass, 1.0e-5f);
    CHECK_NEAR(destruction.live_debris_mass(handle), asset.total_mass, 1.0e-5f);
    CHECK_NEAR(destruction.live_debris_mass_total(), asset.total_mass, 1.0e-5f);
    CHECK(destruction.live_debris_count() == asset.chunks.size());

    world->step(1.0f / 60.0f);
    f32 measured_mass = 0.0f;
    const Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == asset.chunks.size());
    for (const DebrisSnapshot& snapshot : snapshots) {
        CHECK(is_debris_user_data(world->body_user_data(snapshot.body)));
        const BodyState state = world->get_body_state(snapshot.body);
        measured_mass += state.mass;
    }
    CHECK_NEAR(measured_mass, asset.total_mass, 1.0e-3f);
    CHECK(world->body_count() == asset.chunks.size());
}

TEST_CASE(destruction_snapshots_can_reuse_a_caller_buffer) {
    auto world = make_zero_gravity_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);
    const BodyHandle intact = add_velocity_box(*world, Vec3{0.0f, 5.0f, 0.0f}, Vec3{2.0f, 0.0f, 0.0f});
    const DestructibleHandle handle = destruction.create(intact, hash, breakable_settings(), 3);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle, Vec3{0.0f, 5.0f, 0.0f}));

    Array<DebrisSnapshot> buffer;
    destruction.snapshots(buffer);
    REQUIRE(buffer.size() == 4u);
    const usize initial_capacity = buffer.capacity();
    REQUIRE(initial_capacity >= 4u);

    destruction.snapshots(buffer);
    CHECK(buffer.size() == 4u);
    CHECK(buffer.capacity() == initial_capacity); // refilled in place, no reallocation

    // The original by-value overload still produces the same content.
    const Array<DebrisSnapshot> by_value = destruction.snapshots();
    REQUIRE(by_value.size() == buffer.size());
    for (usize index = 0; index < by_value.size(); ++index) {
        CHECK(by_value[index].serial == buffer[index].serial);
        CHECK(by_value[index].body == buffer[index].body);
    }
}

TEST_CASE(destruction_inherits_velocity_and_adds_break_impulse) {
    auto world = make_zero_gravity_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);

    DestructibleSettings settings = breakable_settings();
    settings.break_impulse = 0.0f; // isolate inherited velocity
    settings.eviction_distance = 0.0f;

    const BodyHandle intact = add_velocity_box(*world, Vec3{0.0f, 5.0f, 0.0f}, Vec3{2.0f, 0.0f, 0.0f});
    const DestructibleHandle handle = destruction.create(intact, hash, settings, 3);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle, Vec3{0.0f, 5.0f, 0.0f}));

    const Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 4);
    for (const DebrisSnapshot& snapshot : snapshots) {
        const BodyState state = world->get_body_state(snapshot.body);
        CHECK(same_vec3(state.linear_velocity, Vec3{2.0f, 0.0f, 0.0f}));
    }

    // A non-zero break impulse spreads chunks away from the hit point while
    // preserving the inherited component.
    auto second_world = make_zero_gravity_world();
    REQUIRE(second_world != nullptr);
    DestructionSystem second(*second_world);
    const u64 second_hash = second.register_asset(load_asset(4, 2.0f));
    DestructibleSettings spread = settings;
    spread.break_impulse = 3.0f;
    const BodyHandle intact2 =
        add_velocity_box(*second_world, Vec3{0.0f, 5.0f, 0.0f}, Vec3{2.0f, 0.0f, 0.0f});
    const DestructibleHandle handle2 = second.create(intact2, second_hash, spread, 4);
    REQUIRE(handle2.valid());
    // Hit the left face; at least one chunk must move faster than inheritance.
    REQUIRE(second.break_now(handle2, Vec3{-0.5f, 5.0f, 0.0f}));
    bool separated = false;
    for (const DebrisSnapshot& snapshot : second.snapshots()) {
        const BodyState state = second_world->get_body_state(snapshot.body);
        if (length(state.linear_velocity) > 2.5f) {
            separated = true;
        }
        CHECK(state.linear_velocity.x >= 1.9f);
    }
    CHECK(separated);
}

TEST_CASE(destruction_budget_eviction_is_deterministic) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);

    DestructibleSettings settings = breakable_settings();
    settings.max_live_debris = 2;
    settings.eviction_distance = 0.0f;

    const BodyHandle intact = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 5.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 5);
    const DestructibleHandle handle = destruction.create(intact, hash, settings, 5);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));

    CHECK(destruction.debris_count(handle) == 2);
    CHECK(destruction.live_debris_count() == 2);
    CHECK_NEAR(destruction.spawned_debris_mass(handle), asset.total_mass, 1.0e-5f);
    CHECK_NEAR(destruction.live_debris_mass(handle), 4.0f, 1.0e-5f);

    // The two oldest serials are evicted, in order, before newer chunks.
    const Array<DebrisFadeEvent> budget_fades = destruction.take_fade_events();
    REQUIRE(budget_fades.size() == 2);
    CHECK(budget_fades[0].serial == 1);
    CHECK(budget_fades[0].reason == DebrisEvictionReason::Budget);
    CHECK(budget_fades[1].serial == 2);
    CHECK(budget_fades[1].reason == DebrisEvictionReason::Budget);

    world->step(1.0f / 60.0f);
    CHECK(world->body_count() == 2);
    const Array<DebrisSnapshot> live = destruction.snapshots();
    REQUIRE(live.size() == 2);
    CHECK(live[0].serial == 3);
    CHECK(live[1].serial == 4);

    // Time-based cleanup removes the rest in serial order.
    destruction.update(11.0f, Vec3{});
    CHECK(destruction.debris_count(handle) == 0);
    CHECK(destruction.live_debris_count() == 0);
    const Array<DebrisFadeEvent> lifetime_fades = destruction.take_fade_events();
    REQUIRE(lifetime_fades.size() == 2);
    CHECK(lifetime_fades[0].serial == 3);
    CHECK(lifetime_fades[0].reason == DebrisEvictionReason::Lifetime);
    CHECK(lifetime_fades[1].serial == 4);
    world->step(1.0f / 60.0f);
    CHECK(world->body_count() == 0);

    // Distance eviction uses the focus passed to update().
    const BodyHandle intact2 = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 5.0f, 0.0f},
                                       MotionType::Dynamic, Layer::Dynamic, 6);
    DestructibleSettings near = breakable_settings();
    near.max_live_debris = 8;
    near.eviction_distance = 2.0f;
    near.debris_lifetime = 0.0f;
    const DestructibleHandle handle2 = destruction.create(intact2, hash, near, 6);
    REQUIRE(handle2.valid());
    REQUIRE(destruction.break_now(handle2));
    destruction.update(1.0f / 60.0f, Vec3{100.0f, 0.0f, 0.0f});
    CHECK(destruction.debris_count(handle2) == 0);
    const Array<DebrisFadeEvent> distance_fades = destruction.take_fade_events();
    REQUIRE(distance_fades.size() == 4);
    for (const DebrisFadeEvent& fade : distance_fades) {
        CHECK(fade.reason == DebrisEvictionReason::Distance);
    }
}

TEST_CASE(destruction_replay_is_deterministic_for_a_fixed_step) {
    const ScenarioResult first = run_replay_scenario();
    REQUIRE(first.break_events == 1);
    REQUIRE(first.serials.size() == 4);

    for (int replay = 0; replay < 3; ++replay) {
        const ScenarioResult again = run_replay_scenario();
        REQUIRE(again.serials.size() == first.serials.size());
        CHECK(again.break_events == first.break_events);
        for (usize index = 0; index < first.serials.size(); ++index) {
            CHECK(again.serials[index] == first.serials[index]);
            CHECK(same_vec3(again.positions[index], first.positions[index]));
            CHECK(same_vec3(again.velocities[index], first.velocities[index]));
            CHECK(again.masses[index] == first.masses[index]);
        }
    }
}

TEST_CASE(destruction_component_serialization_roundtrip) {
    Scene original;
    const Entity entity = original.create_with_transform();
    DestructibleComponent component;
    component.asset_hash = 0x0123456789ABCDEFull;
    component.health = 37.5f;
    component.max_health = 80.0f;
    component.impact_threshold = 3.25f;
    component.damage_per_impulse = 0.75f;
    component.break_impulse = 1.5f;
    component.max_live_debris = 12;
    component.debris_lifetime = 6.0f;
    component.eviction_distance = 40.0f;
    component.inherit_velocity = false;
    component.evict_when_asleep = false;
    component.enabled = true;
    original.registry().emplace<DestructibleComponent>(entity, component);

    const std::vector<u8> bytes = save_scene(original, original.components());
    REQUIRE(!bytes.empty());

    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    REQUIRE(loaded.registry().valid(entity));
    const DestructibleComponent* restored = loaded.registry().try_get<DestructibleComponent>(entity);
    REQUIRE(restored != nullptr);

    CHECK(restored->asset_hash == component.asset_hash);
    CHECK_NEAR(restored->health, component.health, 1.0e-5f);
    CHECK_NEAR(restored->max_health, component.max_health, 1.0e-5f);
    CHECK_NEAR(restored->impact_threshold, component.impact_threshold, 1.0e-5f);
    CHECK_NEAR(restored->damage_per_impulse, component.damage_per_impulse, 1.0e-5f);
    CHECK_NEAR(restored->break_impulse, component.break_impulse, 1.0e-5f);
    CHECK(restored->max_live_debris == component.max_live_debris);
    CHECK_NEAR(restored->debris_lifetime, component.debris_lifetime, 1.0e-5f);
    CHECK_NEAR(restored->eviction_distance, component.eviction_distance, 1.0e-5f);
    CHECK(restored->inherit_velocity == component.inherit_velocity);
    CHECK(restored->evict_when_asleep == component.evict_when_asleep);
    CHECK(restored->enabled == component.enabled);

    // Runtime state is never restored.
    CHECK(!restored->destructible.valid());
    CHECK(!restored->broken);
    CHECK(restored->debris_count == 0);
    CHECK_NEAR(restored->pending_damage, 0.0f, 1.0e-6f);
}

TEST_CASE(destruction_handles_removed_bodies_without_crashing) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world);
    const FractureAsset asset = load_asset(4, 2.0f);
    const u64 hash = destruction.register_asset(asset);

    const BodyHandle intact = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 5.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 7);
    const DestructibleHandle handle = destruction.create(intact, hash, breakable_settings(), 7);
    REQUIRE(handle.valid());

    world->destroy_body(intact);
    destruction.update(1.0f / 60.0f, Vec3{});
    CHECK(destruction.alive(handle));
    CHECK(destruction.intact_body_missing(handle));
    CHECK_NEAR(destruction.apply_damage(handle, 100.0f), 0.0f, 1.0e-5f);
    CHECK_NEAR(destruction.apply_impact(handle, Vec3{100.0f, 0.0f, 0.0f}, Vec3{}), 0.0f, 1.0e-5f);
    CHECK(!destruction.break_now(handle));
    CHECK(destruction.debris_count(handle) == 0);

    world->step(1.0f / 60.0f);
    CHECK(destruction.remove(handle));
    CHECK(!destruction.remove(handle));
    CHECK(!destruction.alive(handle));
    CHECK(!destruction.is_broken(handle));

    // Stale handles are inert even after the slot is reused.
    const BodyHandle second = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{1.0f, 5.0f, 0.0f},
                                      MotionType::Dynamic, Layer::Dynamic, 8);
    const DestructibleHandle newer = destruction.create(second, hash, breakable_settings(), 8);
    REQUIRE(newer.valid());
    CHECK(newer.index == handle.index);
    CHECK(newer.generation != handle.generation);
    CHECK_NEAR(destruction.apply_damage(handle, 10.0f), 0.0f, 1.0e-5f);
    CHECK(!destruction.break_now(handle));
    CHECK(destruction.alive(newer));
}

TEST_CASE(destruction_ecs_sync_spawns_debris_and_skips_entity_cleanup) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    Scene scene;

    const Entity floor = scene.create_with_transform();
    {
        Transform local = scene.registry().get<TransformComponent>(floor).local;
        local.position = Vec3{0.0f, -0.5f, 0.0f};
        scene.transforms().set_local(floor, local);
        RigidBodyComponent body;
        body.motion = MotionType::Static;
        body.layer = Layer::Static;
        body.shape = ShapeDesc::box(Vec3{10.0f, 0.5f, 10.0f});
        body.mass = 0.0f;
        scene.registry().emplace<RigidBodyComponent>(floor, body);
    }

    const Entity prop = scene.create_with_transform();
    {
        Transform local = scene.registry().get<TransformComponent>(prop).local;
        local.position = Vec3{0.0f, 4.0f, 0.0f};
        scene.transforms().set_local(prop, local);
        RigidBodyComponent body;
        body.motion = MotionType::Dynamic;
        body.layer = Layer::Dynamic;
        body.shape = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});
        body.mass = 8.0f;
        scene.registry().emplace<RigidBodyComponent>(prop, body);
    }

    const FractureAsset asset = load_asset(4, 2.0f);
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(asset);
    REQUIRE(hash != 0);

    DestructibleComponent component;
    component.asset_hash = hash;
    component.health = 50.0f;
    component.max_health = 50.0f;
    component.max_live_debris = 64;
    component.debris_lifetime = 10.0f;
    component.eviction_distance = 1000.0f;
    scene.registry().emplace<DestructibleComponent>(prop, component);

    PhysicsSyncSystem sync(*world);
    DestructionSyncSystem destruction_sync(destruction);
    SimulationLoop loop(*world, sync);
    loop.set_destruction_system(&destruction_sync);

    loop.tick(1.0f / 60.0f, scene);
    DestructibleComponent& synced = scene.registry().get<DestructibleComponent>(prop);
    REQUIRE(synced.destructible.valid());
    CHECK(!synced.broken);
    CHECK_NEAR(synced.health, 50.0f, 1.0e-4f);

    synced.pending_damage = 500.0f;
    loop.tick(1.0f / 60.0f, scene);
    CHECK(synced.broken);
    CHECK_NEAR(synced.health, 0.0f, 1.0e-4f);
    CHECK(synced.debris_count == 4);
    CHECK_NEAR(synced.live_debris_mass, 8.0f, 1.0e-4f);

    // Debris must survive the stale-entity sweep; only the floor plus four
    // chunks remain, and the intact body is gone.
    loop.tick(1.0f / 60.0f, scene);
    loop.tick(1.0f / 60.0f, scene);
    CHECK(world->body_count() == 5);
    CHECK(destruction.live_debris_count() == 4);

    const Array<DebrisSnapshot> snapshots = destruction.snapshots();
    REQUIRE(snapshots.size() == 4);
    for (const DebrisSnapshot& snapshot : snapshots) {
        CHECK(world->body_alive(snapshot.body));
    }

    // Destroying the prop removes the wrapper and its debris. Destruction
    // removal is deferred like every other body mutation, so one extra flush
    // tick is required before the physical count drops.
    scene.destroy(prop);
    loop.tick(1.0f / 60.0f, scene);
    CHECK(destruction.live_debris_count() == 0);
    loop.tick(1.0f / 60.0f, scene);
    CHECK(world->body_count() == 1);
}

namespace {

[[nodiscard]] Array<Vec3> pyramid_hull_points() {
    return Array<Vec3>{Vec3{-0.5f, -0.25f, -0.5f}, Vec3{0.5f, -0.25f, -0.5f}, Vec3{0.5f, -0.25f, 0.5f},
                       Vec3{-0.5f, -0.25f, 0.5f}, Vec3{0.0f, 0.5f, 0.0f}};
}

[[nodiscard]] Array<Vec3> coplanar_hull_points() {
    return Array<Vec3>{Vec3{-0.5f, -0.5f, 0.0f}, Vec3{0.5f, -0.5f, 0.0f}, Vec3{0.5f, 0.5f, 0.0f},
                       Vec3{-0.5f, 0.5f, 0.0f}};
}

[[nodiscard]] Array<Vec3> too_many_hull_points() {
    Array<Vec3> points;
    for (i32 x = -3; x <= 3; ++x) {
        for (i32 y = -3; y <= 3; ++y) {
            for (i32 z = -3; z <= 3; ++z) {
                points.push_back(
                    Vec3{static_cast<f32>(x) * 0.1f, static_cast<f32>(y) * 0.1f, static_cast<f32>(z) * 0.1f});
            }
        }
    }
    return points;
}

[[nodiscard]] FractureAsset single_chunk_asset(const Array<Vec3>& hull_points, bool use_points) {
    FractureAsset asset;
    asset.name = use_points ? "hull_chunk" : "box_chunk";
    asset.break_threshold = 1.0f;
    asset.total_mass = 2.0f;
    asset.root_count = 1;
    asset.max_depth = 0;
    FractureChunk chunk;
    chunk.id = 0;
    chunk.parent = kNoChunkParent;
    chunk.depth = 0;
    chunk.local_position = Vec3{};
    chunk.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    chunk.mass = 2.0f;
    if (use_points) {
        chunk.hull_points = hull_points;
    }
    asset.chunks.push_back(std::move(chunk));
    return asset;
}

[[nodiscard]] DestructibleSettings drop_settings() {
    DestructibleSettings settings;
    settings.health = 1.0f;
    settings.impact_threshold = 0.0f;
    settings.damage_per_impulse = 1.0f;
    settings.break_impulse = 0.0f;
    settings.max_live_debris = 8;
    settings.debris_lifetime = 0.0f;
    settings.eviction_distance = 0.0f;
    settings.sleep_grace = 0.0f;
    settings.evict_when_asleep = false;
    settings.inherit_velocity = false;
    settings.allow_secondary_fracture = false;
    return settings;
}

struct DropOutcome {
    bool has_snapshot = false;
    bool has_contact = false;
    f32 rest_y = 0.0f;
    f32 max_contact_normal_y = 0.0f;
    f32 measured_mass = 0.0f;
    u64 hull_colliders = 0;
    u64 box_colliders = 0;
    u64 hull_fallbacks = 0;
};

[[nodiscard]] DropOutcome drop_single_chunk(const Array<Vec3>& hull_points, bool use_points) {
    auto world = make_world();
    BodyDesc floor;
    floor.shape = ShapeDesc::box(Vec3{6.0f, 0.5f, 6.0f});
    floor.motion = MotionType::Static;
    floor.layer = Layer::Static;
    floor.position = Vec3{0.0f, -0.5f, 0.0f};
    floor.user_data = 900;
    (void)world->create_body(floor);

    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(single_chunk_asset(hull_points, use_points));
    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 0.8f, 0.0f}, MotionType::Static, Layer::Static, 1);
    const DestructibleHandle handle = destruction.create(intact, hash, drop_settings(), 1);
    DropOutcome outcome;
    if (!handle.valid() || !destruction.break_now(handle, Vec3{0.0f, 0.8f, 0.0f})) {
        return outcome;
    }

    for (int step = 0; step < 240; ++step) {
        world->step(1.0f / 60.0f);
        for (const ContactEvent& event : world->take_contact_events()) {
            if (event.phase != ContactPhase::Added ||
                (!is_debris_user_data(event.user_a) && !is_debris_user_data(event.user_b))) {
                continue;
            }
            outcome.has_contact = true;
            if (event.normal.y > outcome.max_contact_normal_y) {
                outcome.max_contact_normal_y = event.normal.y;
            }
        }
        destruction.update(1.0f / 60.0f, Vec3{});
    }

    const Array<DebrisSnapshot> snapshots = destruction.snapshots();
    if (snapshots.size() == 1) {
        outcome.has_snapshot = true;
        outcome.rest_y = snapshots[0].position.y;
        outcome.measured_mass = world->get_body_state(snapshots[0].body).mass;
    }
    outcome.hull_colliders = destruction.hull_collider_stats().hull_colliders;
    outcome.box_colliders = destruction.hull_collider_stats().box_colliders;
    outcome.hull_fallbacks = destruction.hull_collider_stats().hull_fallbacks;
    return outcome;
}

struct InvalidHullRun {
    HullColliderStats stats{};
    u32 world_geometry = 0;
};

[[nodiscard]] InvalidHullRun run_invalid_hull(const Array<Vec3>& points) {
    auto world = make_zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(single_chunk_asset(points, true));
    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{}, MotionType::Static, Layer::Static, 1);
    const DestructibleHandle handle = destruction.create(intact, hash, drop_settings(), 1);
    InvalidHullRun run;
    if (!handle.valid() || !destruction.break_now(handle)) {
        return run;
    }
    run.stats = destruction.hull_collider_stats();
    run.world_geometry = world->geometry_count();
    return run;
}

struct SettleSample {
    u64 serial = 0;
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 velocity{};
    Vec3 half_extents{};
    f32 mass = 0.0f;
};

struct SettleOutcome {
    std::vector<SettleSample> samples;
    HullColliderStats stats{};
    f32 total_mass = 0.0f;
};

[[nodiscard]] SettleOutcome run_voronoi_settle(int steps) {
    auto world = make_world();
    BodyDesc floor;
    floor.shape = ShapeDesc::box(Vec3{10.0f, 0.5f, 10.0f});
    floor.motion = MotionType::Static;
    floor.layer = Layer::Static;
    floor.position = Vec3{0.0f, -0.5f, 0.0f};
    floor.user_data = 900;
    (void)world->create_body(floor);

    FractureGenerationParams params;
    params.half_extents = Vec3{0.75f, 0.5f, 0.5f};
    params.seed = 4242;
    params.chunk_budget = 8;
    params.density = 80.0f;
    params.break_threshold = 100.0f;
    params.pattern = FracturePattern::Voronoi;
    const FractureGenerationResult generated = generate_fracture(params);
    if (!generated.ok) {
        return {};
    }

    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 2.0f, 0.0f}, MotionType::Static, Layer::Static, 1);
    DestructibleSettings settings = drop_settings();
    settings.max_live_debris = 16;
    const DestructibleHandle handle = destruction.create(intact, hash, settings, 1);
    SettleOutcome outcome;
    if (!handle.valid() || !destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f})) {
        return outcome;
    }

    for (int step = 0; step < steps; ++step) {
        if (step == 3) {
            RadialField field;
            field.center = Vec3{0.0f, 2.0f, 0.0f};
            field.radius = 3.0f;
            field.impulse = 20.0f;
            field.upward_bias = 0.1f;
            (void)destruction.apply_radial_field(field);
        }
        world->step(1.0f / 60.0f);
        (void)world->take_contact_events();
        destruction.update(1.0f / 60.0f, Vec3{0.0f, 0.0f, 0.0f});
    }

    outcome.stats = destruction.hull_collider_stats();
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        SettleSample sample;
        sample.serial = snapshot.serial;
        sample.position = snapshot.position;
        sample.rotation = snapshot.rotation;
        sample.half_extents = snapshot.half_extents;
        const BodyState state = world->get_body_state(snapshot.body);
        sample.velocity = state.linear_velocity;
        sample.mass = state.mass;
        outcome.total_mass += state.mass;
        outcome.samples.push_back(sample);
    }
    return outcome;
}

} // namespace

TEST_CASE(destruction_convex_hull_and_box_rest_with_expected_contact_normals) {
    const DropOutcome hull = drop_single_chunk(pyramid_hull_points(), true);
    REQUIRE(hull.has_snapshot);
    CHECK(hull.hull_colliders == 1u);
    CHECK(hull.box_colliders == 0u);
    CHECK(hull.hull_fallbacks == 0u);
    CHECK(hull.has_contact);
    // The pyramid's flat base is at y=-0.25, so its body origin rests at 0.25.
    CHECK(hull.rest_y > 0.15f);
    CHECK(hull.rest_y < 0.35f);
    CHECK(hull.max_contact_normal_y > 0.9f);
    CHECK_NEAR(hull.measured_mass, 2.0f, 1.0e-4f);

    const DropOutcome box = drop_single_chunk(Array<Vec3>{}, false);
    REQUIRE(box.has_snapshot);
    CHECK(box.hull_colliders == 0u);
    CHECK(box.box_colliders == 1u);
    CHECK(box.hull_fallbacks == 0u); // A plain box is not a fallback.
    CHECK(box.has_contact);
    CHECK(box.rest_y > 0.45f);
    CHECK(box.rest_y < 0.55f);
    CHECK(box.max_contact_normal_y > 0.9f);
    // The hull's base is 0.25 m higher than the same-AABB box bottom.
    CHECK(hull.rest_y < box.rest_y - 0.15f);
}

TEST_CASE(destruction_hull_invalid_point_sets_use_the_box_fallback) {
    const Array<Vec3> too_few{Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}};
    const InvalidHullRun few = run_invalid_hull(too_few);
    CHECK(few.stats.hull_colliders == 0u);
    CHECK(few.stats.box_colliders == 1u);
    CHECK(few.stats.hull_fallbacks == 1u);
    CHECK(few.stats.degenerate_fallbacks == 1u);
    CHECK(few.world_geometry == 0u);

    const InvalidHullRun coplanar = run_invalid_hull(coplanar_hull_points());
    CHECK(coplanar.stats.hull_fallbacks == 1u);
    CHECK(coplanar.stats.degenerate_fallbacks == 1u);
    CHECK(coplanar.world_geometry == 0u);

    const Array<Vec3> duplicate{Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f},
                                Vec3{0.5f, 0.5f, 0.5f}};
    const InvalidHullRun duplicates = run_invalid_hull(duplicate);
    CHECK(duplicates.stats.hull_fallbacks == 1u);
    CHECK(duplicates.stats.degenerate_fallbacks == 1u);
    CHECK(duplicates.world_geometry == 0u);

    const InvalidHullRun too_many = run_invalid_hull(too_many_hull_points());
    CHECK(too_many.stats.hull_fallbacks == 1u);
    CHECK(too_many.stats.overflow_fallbacks == 1u);
    CHECK(too_many.world_geometry == 0u);

    Array<Vec3> non_finite = pyramid_hull_points();
    non_finite[2].z = std::numeric_limits<f32>::quiet_NaN();
    const InvalidHullRun bad = run_invalid_hull(non_finite);
    CHECK(bad.stats.hull_fallbacks == 1u);
    CHECK(bad.stats.non_finite_fallbacks == 1u);
    CHECK(bad.world_geometry == 0u);

    // A plain box chunk does not count as a rejected point set.
    auto world = make_zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(single_chunk_asset(Array<Vec3>{}, false));
    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{}, MotionType::Static, Layer::Static, 1);
    const DestructibleHandle handle = destruction.create(intact, hash, drop_settings(), 1);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));
    CHECK(destruction.hull_collider_stats().box_colliders == 1u);
    CHECK(destruction.hull_collider_stats().hull_fallbacks == 0u);
    CHECK(world->geometry_count() == 0u);
}

TEST_CASE(destruction_hull_points_keep_the_authored_local_frame) {
    const char* json = "{\"chunks\":[{\"position\":[10,20,30],\"mass\":1,\"points\":"
                       "[[9,19,29],[11,21,31],[11,19,29],[9,21,29],[10,20,32]]}]}";
    FractureAsset asset;
    std::string error;
    REQUIRE(load_fracture_asset(json, asset, &error));
    REQUIRE(asset.chunks.size() == 1);
    const FractureChunk& chunk = asset.chunks[0];
    CHECK_NEAR(chunk.local_position.x, 10.0f, 1.0e-5f);
    CHECK_NEAR(chunk.local_position.y, 20.0f, 1.0e-5f);
    CHECK_NEAR(chunk.local_position.z, 30.0f, 1.0e-5f);
    CHECK_NEAR(chunk.box_offset.x, 10.0f, 1.0e-5f);
    CHECK_NEAR(chunk.box_offset.y, 20.0f, 1.0e-5f);
    CHECK_NEAR(chunk.box_offset.z, 30.5f, 1.0e-5f);
    CHECK_NEAR(chunk.half_extents.x, 1.0f, 1.0e-5f);
    CHECK_NEAR(chunk.half_extents.y, 1.0f, 1.0e-5f);
    CHECK_NEAR(chunk.half_extents.z, 1.5f, 1.0e-5f);
    // The authored point coordinates remain untouched; only the box fallback
    // carries the AABB-centre offset.
    CHECK_NEAR(chunk.hull_points[0].x, 9.0f, 1.0e-5f);
    CHECK_NEAR(chunk.hull_points[4].z, 32.0f, 1.0e-5f);

    // A too-small point set loads and defers the fallback decision to runtime.
    const char* three_points = "{\"chunks\":[{\"mass\":1,\"points\":[[0,0,0],[1,0,0],[0,1,0]]}]}";
    FractureAsset degenerate;
    REQUIRE(load_fracture_asset(three_points, degenerate, &error));
    REQUIRE(degenerate.chunks.size() == 1);
    CHECK(degenerate.chunks[0].hull_points.size() == 3);
}

TEST_CASE(destruction_hull_geometry_is_released_over_break_fade_cycles) {
    auto world = make_world();
    const u32 baseline = world->geometry_count();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(single_chunk_asset(pyramid_hull_points(), true));
    DestructibleSettings settings = drop_settings();
    settings.debris_lifetime = 0.05f;

    for (int cycle = 0; cycle < 8; ++cycle) {
        const BodyHandle intact = add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 2.0f, 0.0f},
                                          MotionType::Static, Layer::Static, static_cast<u64>(200 + cycle));
        const DestructibleHandle handle =
            destruction.create(intact, hash, settings, static_cast<u64>(200 + cycle));
        REQUIRE(handle.valid());
        REQUIRE(destruction.break_now(handle));
        world->flush_before_step();
        CHECK(world->geometry_count() == baseline + 1u);
        CHECK(destruction.hull_collider_stats().live_geometry == 1u);

        destruction.update(0.2f, Vec3{});
        CHECK(destruction.debris_count(handle) == 0u);
        CHECK(world->geometry_count() == baseline);
        CHECK(destruction.hull_collider_stats().live_geometry == 0u);
        CHECK(destruction.remove(handle));
    }

    const HullColliderStats& stats = destruction.hull_collider_stats();
    CHECK(stats.geometry_registered == 8u);
    CHECK(stats.geometry_released == 8u);
    CHECK(stats.peak_live_geometry == 1u);
    CHECK(world->geometry_count() == baseline);
}

TEST_CASE(destruction_hull_geometry_cache_reuses_identical_point_sets) {
    auto world = make_world();
    const u32 baseline = world->geometry_count();
    DestructionSystem destruction(*world);
    destruction.set_hull_cache_enabled(true);
    REQUIRE(destruction.hull_cache_enabled());
    const u64 hash = destruction.register_asset(single_chunk_asset(pyramid_hull_points(), true));

    // Two overlapping lifetimes must share one registered geometry.
    BodyHandle intact_a = add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{-1.0f, 2.0f, 0.0f}, MotionType::Static,
                                  Layer::Static, 301);
    BodyHandle intact_b = add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{1.0f, 2.0f, 0.0f}, MotionType::Static,
                                  Layer::Static, 302);
    const DestructibleHandle a = destruction.create(intact_a, hash, drop_settings(), 301);
    const DestructibleHandle b = destruction.create(intact_b, hash, drop_settings(), 302);
    REQUIRE(a.valid());
    REQUIRE(b.valid());
    REQUIRE(destruction.break_now(a));
    REQUIRE(destruction.break_now(b));
    world->flush_before_step();

    CHECK(destruction.hull_collider_stats().geometry_registered == 1u);
    CHECK(world->geometry_count() == baseline + 1u);
    const HullCacheStats& cache = destruction.hull_cache_stats();
    CHECK(cache.misses == 1u);
    CHECK(cache.hits == 1u);
    CHECK(cache.entries == 1u);

    // Removing one owner keeps the geometry alive for the other.
    REQUIRE(destruction.remove(a));
    CHECK(world->geometry_count() == baseline + 1u);
    CHECK(destruction.hull_cache_stats().entries == 1u);
    REQUIRE(destruction.remove(b));
    CHECK(world->geometry_count() == baseline);
    CHECK(destruction.hull_cache_stats().entries == 0u);
    // The shared geometry is released when the last owner goes away; the
    // world count is the authoritative signal.
    CHECK(destruction.hull_cache_stats().entries == 0u);
}

TEST_CASE(destruction_hull_geometry_is_released_on_destructible_remove) {
    auto world = make_world();
    const u32 baseline = world->geometry_count();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(single_chunk_asset(pyramid_hull_points(), true));
    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 2.0f, 0.0f}, MotionType::Static, Layer::Static, 7);
    const DestructibleHandle handle = destruction.create(intact, hash, drop_settings(), 7);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));
    world->flush_before_step();
    CHECK(world->geometry_count() == baseline + 1u);
    CHECK(destruction.hull_collider_stats().live_geometry == 1u);

    REQUIRE(destruction.remove(handle));
    CHECK(world->geometry_count() == baseline);
    CHECK(destruction.hull_collider_stats().live_geometry == 0u);
    CHECK(destruction.hull_collider_stats().geometry_released == 1u);
}

TEST_CASE(destruction_voronoi_hull_settle_is_finite_and_penetration_bounded) {
    const SettleOutcome outcome = run_voronoi_settle(240);
    REQUIRE(!outcome.samples.empty());
    CHECK(outcome.stats.hull_colliders == outcome.samples.size());
    CHECK(outcome.stats.box_colliders == 0u);
    CHECK(outcome.stats.hull_fallbacks == 0u);
    CHECK(outcome.stats.live_geometry == outcome.samples.size());
    CHECK(outcome.total_mass > 0.0f);

    for (const SettleSample& sample : outcome.samples) {
        CHECK(std::isfinite(sample.position.x));
        CHECK(std::isfinite(sample.position.y));
        CHECK(std::isfinite(sample.position.z));
        CHECK(std::isfinite(sample.velocity.x));
        CHECK(std::isfinite(sample.velocity.y));
        CHECK(std::isfinite(sample.velocity.z));
        CHECK(std::isfinite(sample.mass));
        CHECK(sample.mass > 0.0f);
        // Body origin is the chunk centroid; the lowest authored point is at
        // -half_extents.y. Allow a small solver penetration margin.
        CHECK(sample.position.y >= -sample.half_extents.y - 0.05f);
    }
}

TEST_CASE(destruction_hull_replay_matches_exactly_across_two_runs) {
    const SettleOutcome first = run_voronoi_settle(120);
    const SettleOutcome second = run_voronoi_settle(120);
    REQUIRE(!first.samples.empty());
    REQUIRE(first.samples.size() == second.samples.size());
    CHECK(first.stats.hull_colliders == second.stats.hull_colliders);
    CHECK(first.stats.hull_fallbacks == second.stats.hull_fallbacks);
    CHECK(first.total_mass == second.total_mass);
    for (usize index = 0; index < first.samples.size(); ++index) {
        const SettleSample& a = first.samples[index];
        const SettleSample& b = second.samples[index];
        CHECK(a.serial == b.serial);
        CHECK(a.position.x == b.position.x);
        CHECK(a.position.y == b.position.y);
        CHECK(a.position.z == b.position.z);
        CHECK(a.rotation.x == b.rotation.x);
        CHECK(a.rotation.y == b.rotation.y);
        CHECK(a.rotation.z == b.rotation.z);
        CHECK(a.rotation.w == b.rotation.w);
        CHECK(a.velocity.x == b.velocity.x);
        CHECK(a.velocity.y == b.velocity.y);
        CHECK(a.velocity.z == b.velocity.z);
        CHECK(a.mass == b.mass);
    }
}

TEST_CASE(destruction_register_asset_validates_hand_built_structure) {
    std::unique_ptr<PhysicsWorld> world = make_zero_gravity_world();
    DestructionSystem destruction(*world, 64);

    // A well-formed hand-built asset registers, and its derived aggregates are
    // recomputed from the chunks rather than trusted from the caller.
    FractureAsset good;
    good.name = "hand_built";
    good.break_threshold = 5.0f;
    {
        FractureChunk root;
        root.id = 0;
        root.mass = 4.0f;
        root.half_extents = Vec3{0.5f, 0.5f, 0.5f};
        good.chunks.push_back(root);
        FractureChunk left;
        left.id = 1;
        left.parent = 0;
        left.depth = 1;
        left.mass = 1.5f;
        left.half_extents = Vec3{0.25f, 0.5f, 0.5f};
        good.chunks.push_back(left);
        FractureChunk right;
        right.id = 2;
        right.parent = 0;
        right.depth = 1;
        right.mass = 2.5f;
        right.half_extents = Vec3{0.25f, 0.5f, 0.5f};
        good.chunks.push_back(right);
    }
    std::string error;
    FractureAsset probe = good;
    REQUIRE(validate_fracture_structure(probe, &error));
    CHECK(error.empty());
    CHECK_NEAR(probe.total_mass, 4.0f, 1.0e-5f);
    CHECK(probe.root_count == 1u);
    CHECK(probe.max_depth == 1u);

    const u64 good_hash = destruction.register_asset(good);
    CHECK(good_hash != 0);
    CHECK(destruction.asset_count() == 1u);

    // Every malformed variant is refused before it can reach the runtime.
    FractureAsset negative = good;
    negative.chunks[1].mass = -1.5f;
    CHECK(!validate_fracture_structure(negative, &error));
    CHECK(error.find("mass must be a positive number") != std::string::npos);
    CHECK(destruction.register_asset(negative) == 0);

    FractureAsset unbalanced = good;
    unbalanced.chunks[1].mass = 1.0f;
    CHECK(!validate_fracture_structure(unbalanced, &error));
    CHECK(error.find("do not sum to the parent mass") != std::string::npos);
    CHECK(destruction.register_asset(unbalanced) == 0);

    FractureAsset forward = good;
    forward.chunks[0].parent = 2;
    CHECK(!validate_fracture_structure(forward, &error));
    CHECK(error.find("parent must reference an earlier chunk") != std::string::npos);
    CHECK(destruction.register_asset(forward) == 0);

    FractureAsset duplicate = good;
    duplicate.chunks[2].id = 1;
    CHECK(!validate_fracture_structure(duplicate, &error));
    CHECK(error.find("duplicated") != std::string::npos);
    CHECK(destruction.register_asset(duplicate) == 0);

    FractureAsset flat = good;
    flat.chunks[0].half_extents = Vec3{0.5f, 0.0f, 0.5f};
    CHECK(!validate_fracture_structure(flat, &error));
    CHECK(error.find("half_extents must be positive and finite") != std::string::npos);
    CHECK(destruction.register_asset(flat) == 0);

    FractureAsset nan_rotation = good;
    nan_rotation.chunks[0].local_rotation = Quat{std::nanf(""), 0.0f, 0.0f, 1.0f};
    CHECK(!validate_fracture_structure(nan_rotation, &error));
    CHECK(error.find("rotation") != std::string::npos);
    CHECK(destruction.register_asset(nan_rotation) == 0);

    CHECK(destruction.asset_count() == 1u);
}

TEST_CASE(destruction_lowest_free_slot_reuse_keeps_handles_stable) {
    // StateStream commit: a LIFO free list reuses the last-freed
    // id, so two destructibles removed and recreated in the same order swap
    // their slot indices. The opt-in lowest-first policy restores stability.
    const FractureAsset asset = load_asset(2, 1.0f);
    struct Outcome {
        u32 first = 0xFFFFFFFFu;
        u32 second = 0xFFFFFFFFu;
    };
    const auto run = [&](bool lowest_first) -> Outcome {
        Outcome outcome;
        auto world = make_world();
        DestructionSystem destruction(*world);
        destruction.set_lowest_free_slot_first(lowest_first);
        if (destruction.lowest_free_slot_first() != lowest_first) {
            return outcome;
        }
        const u64 hash = destruction.register_asset(asset);
        const DestructibleSettings settings = breakable_settings();

        const BodyHandle a1 = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 2.0f, 0.0f},
                                      MotionType::Static, Layer::Static, 301);
        const BodyHandle b1 = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{2.0f, 2.0f, 0.0f},
                                      MotionType::Static, Layer::Static, 302);
        const DestructibleHandle a = destruction.create(a1, hash, settings, 301);
        const DestructibleHandle b = destruction.create(b1, hash, settings, 302);
        if (!a.valid() || !b.valid()) {
            return outcome;
        }
        // Free in creation order -> LIFO pool is [0, 1].
        if (!destruction.remove(a) || !destruction.remove(b)) {
            return outcome;
        }

        const BodyHandle a2 = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{0.0f, 3.0f, 0.0f},
                                      MotionType::Static, Layer::Static, 301);
        const BodyHandle b2 = add_box(*world, Vec3{0.25f, 0.25f, 0.25f}, Vec3{2.0f, 3.0f, 0.0f},
                                      MotionType::Static, Layer::Static, 302);
        const DestructibleHandle recreated_a = destruction.create(a2, hash, settings, 301);
        const DestructibleHandle recreated_b = destruction.create(b2, hash, settings, 302);
        outcome.first = recreated_a.index;
        outcome.second = recreated_b.index;
        return outcome;
    };

    const auto v1 = run(false);
    const auto enabled = run(true);
    CHECK(v1.first == 1u);   // last freed (B) handed to A -> swap
    CHECK(v1.second == 0u);
    CHECK(enabled.first == 0u);  // lowest free -> A keeps slot 0
    CHECK(enabled.second == 1u);
}

TEST_CASE(destruction_hull_stats_survive_the_geometry_cache) {
    // Releasing a cached hull returned before it touched live_geometry / geometry_released, so a
    // world with the cache enabled reported a geometry that stayed "live" forever and a release
    // count stuck at zero - the numbers a leak report would read.
    auto world = make_world();
    const u32 baseline = world->geometry_count();
    DestructionSystem destruction(*world);
    destruction.set_hull_cache_enabled(true);
    const u64 hash = destruction.register_asset(single_chunk_asset(pyramid_hull_points(), true));

    const BodyHandle intact =
        add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 2.0f, 0.0f}, MotionType::Static,
                Layer::Static, 411);
    const DestructibleHandle handle = destruction.create(intact, hash, drop_settings(), 411);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));
    world->flush_before_step();
    CHECK(destruction.hull_collider_stats().live_geometry == 1u);

    REQUIRE(destruction.remove(handle));
    CHECK(world->geometry_count() == baseline);
    CHECK(destruction.hull_collider_stats().live_geometry == 0u);
    CHECK(destruction.hull_collider_stats().geometry_released == 1u);
    CHECK(destruction.hull_collider_stats().peak_live_geometry == 1u);
}
