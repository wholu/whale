// test_destruction_field.cpp - part of tests/unit/physics/test_destruction_depth.cpp, split out by the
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
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

#include "unit/physics/test_destruction_shared.h"

TEST_CASE(destruction_damage_threshold_nan_guards_and_field_rule) {
    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);

    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 3;
    params.chunk_budget = 4;
    params.density = 100.0f;
    params.break_threshold = 100.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    const u64 hash = destruction.register_asset(generated.asset);

    DestructibleSettings settings = firm_settings();
    settings.health = 100.0f;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());

    CHECK_NEAR(destruction.apply_impact(handle, Vec3{1.9f, 0.0f, 0.0f}, Vec3{}), 0.0f, 1.0e-6f);
    CHECK_NEAR(destruction.apply_impact(handle, Vec3{2.0f, 0.0f, 0.0f}, Vec3{}), 0.0f, 1.0e-6f);
    CHECK_NEAR(
        destruction.apply_impact(handle, Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}, Vec3{}),
        0.0f, 1.0e-6f);
    CHECK_NEAR(
        destruction.apply_impact(handle, Vec3{std::numeric_limits<f32>::infinity(), 0.0f, 0.0f}, Vec3{}),
        0.0f, 1.0e-6f);
    CHECK_NEAR(destruction.apply_damage(handle, std::numeric_limits<f32>::quiet_NaN()), 0.0f, 1.0e-6f);
    CHECK_NEAR(destruction.apply_damage(handle, -5.0f), 0.0f, 1.0e-6f);
    CHECK_NEAR(destruction.health(handle), 100.0f, 1.0e-5f);

    // 6 N*s above a 2 N*s threshold at damage_per_impulse 1 applies 4 damage.
    CHECK_NEAR(destruction.apply_impact(handle, Vec3{6.0f, 0.0f, 0.0f}, Vec3{0.1f, 0.0f, 0.0f}), 4.0f,
               1.0e-5f);
    CHECK_NEAR(destruction.accumulated_damage(handle), 4.0f, 1.0e-5f);
    world->flush_before_step();

    // A field uses the same conversion after radius falloff.
    RadialField invalid;
    invalid.center = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    invalid.radius = 1.0f;
    invalid.impulse = 10.0f;
    const RadialFieldResult rejected = destruction.apply_radial_field(invalid);
    CHECK(rejected.intact_targets == 0);
    CHECK(rejected.total_impulse == 0.0f);
    CHECK_NEAR(destruction.accumulated_damage(handle), 4.0f, 1.0e-5f);

    RadialField field;
    field.center = Vec3{0.0f, 0.0f, 0.0f};
    field.radius = 2.0f;
    field.impulse = 8.0f;
    field.damage_scale = 1.0f;
    const RadialFieldResult result = destruction.apply_radial_field(field);
    CHECK(result.intact_targets == 1);
    CHECK(result.total_impulse > 0.0f);
    // Weight at the center is 1, so 8 - 2 threshold = 6 damage.
    CHECK_NEAR(destruction.accumulated_damage(handle), 10.0f, 1.0e-5f);

    const BodyState state = world->get_body_state(body);
    CHECK(length(state.linear_velocity) > 0.0f);
    CHECK(std::isfinite(state.linear_velocity.x));
    CHECK(std::isfinite(state.linear_velocity.y));
    CHECK(std::isfinite(state.linear_velocity.z));
}

TEST_CASE(destruction_radial_field_falloff_order_and_target_cap_are_deterministic) {
    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);

    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 11;
    params.chunk_budget = 4;
    params.density = 100.0f;
    params.break_threshold = 1000.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    const u64 hash = destruction.register_asset(generated.asset);

    DestructibleSettings settings = firm_settings();
    settings.health = 1000.0f;
    const BodyHandle near_body = add_mass_box(*world, Vec3{1.0f, 0.0f, 0.0f}, 8.0f, 1);
    const BodyHandle far_body = add_mass_box(*world, Vec3{3.0f, 0.0f, 0.0f}, 8.0f, 2);
    const DestructibleHandle near_handle = destruction.create(near_body, hash, settings, 1);
    const DestructibleHandle far_handle = destruction.create(far_body, hash, settings, 2);
    REQUIRE(near_handle.valid());
    REQUIRE(far_handle.valid());
    world->flush_before_step();

    RadialField field;
    field.center = Vec3{0.0f, 0.0f, 0.0f};
    field.radius = 4.0f;
    field.impulse = 10.0f;
    field.upward_bias = 0.0f;
    const RadialFieldResult result = destruction.apply_radial_field(field);
    CHECK(result.intact_targets == 2);
    CHECK_NEAR(result.total_impulse, 0.5625f * 10.0f + 0.0625f * 10.0f, 1.0e-4f);

    // falloff = (1 - d/r)^2: d=1 -> 0.5625, d=3 -> 0.0625.
    CHECK_NEAR(destruction.accumulated_damage(near_handle), 5.625f - 2.0f, 1.0e-4f);
    CHECK_NEAR(destruction.accumulated_damage(far_handle), 0.0f, 1.0e-4f);
    CHECK(destruction.accumulated_damage(near_handle) > destruction.accumulated_damage(far_handle));
    const BodyState near_state = world->get_body_state(near_body);
    const BodyState far_state = world->get_body_state(far_body);
    CHECK(length(near_state.linear_velocity) > length(far_state.linear_velocity) * 5.0f);
    const Vec3 first_near_velocity = near_state.linear_velocity;
    const f32 first_near_damage = destruction.accumulated_damage(near_handle);

    // Repeat is exact for the same world and field.
    (void)destruction.apply_radial_field(field);
    CHECK_NEAR(destruction.accumulated_damage(near_handle), first_near_damage * 2.0f, 1.0e-4f);

    // Replay from a fresh world produces the same damage and velocity.
    auto replay_world = zero_gravity_world();
    DestructionSystem replay(*replay_world);
    (void)replay.register_asset(generated.asset);
    const BodyHandle replay_near = add_mass_box(*replay_world, Vec3{1.0f, 0.0f, 0.0f}, 8.0f, 1);
    const BodyHandle replay_far = add_mass_box(*replay_world, Vec3{3.0f, 0.0f, 0.0f}, 8.0f, 2);
    const DestructibleHandle replay_near_handle = replay.create(replay_near, hash, settings, 1);
    const DestructibleHandle replay_far_handle = replay.create(replay_far, hash, settings, 2);
    REQUIRE(replay_near_handle.valid());
    REQUIRE(replay_far_handle.valid());
    replay_world->flush_before_step();
    (void)replay.apply_radial_field(field);
    CHECK(replay.accumulated_damage(replay_near_handle) == first_near_damage);
    CHECK(replay.accumulated_damage(replay_far_handle) == destruction.accumulated_damage(far_handle));
    CHECK(exact_vec(replay_world->get_body_state(replay_near).linear_velocity, first_near_velocity));

    // max_targets applies only the nearest candidate.
    auto capped_world = zero_gravity_world();
    DestructionSystem capped(*capped_world);
    (void)capped.register_asset(generated.asset);
    const BodyHandle capped_near = add_mass_box(*capped_world, Vec3{1.0f, 0.0f, 0.0f}, 8.0f, 1);
    const BodyHandle capped_far = add_mass_box(*capped_world, Vec3{3.0f, 0.0f, 0.0f}, 8.0f, 2);
    const DestructibleHandle capped_near_handle = capped.create(capped_near, hash, settings, 1);
    const DestructibleHandle capped_far_handle = capped.create(capped_far, hash, settings, 2);
    REQUIRE(capped_near_handle.valid());
    REQUIRE(capped_far_handle.valid());
    capped_world->flush_before_step();
    field.max_targets = 1;
    const RadialFieldResult capped_result = capped.apply_radial_field(field);
    CHECK(capped_result.intact_targets == 1);
    CHECK(capped.accumulated_damage(capped_near_handle) > 0.0f);
    CHECK_NEAR(capped.accumulated_damage(capped_far_handle), 0.0f, 1.0e-6f);
    CHECK_NEAR(length(capped_world->get_body_state(capped_far).linear_velocity), 0.0f, 1.0e-6f);
}

TEST_CASE(destruction_debris_budget_oldest_and_smallest_eviction) {
    FractureGenerationParams params;
    params.half_extents = Vec3{1.0f, 1.0f, 1.0f};
    params.seed = 21;
    params.chunk_budget = 6;
    params.density = 100.0f;
    params.break_threshold = 1000.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    REQUIRE(generated.asset.chunks.size() == 6);

    std::vector<u32> by_mass;
    for (const FractureChunk& chunk : generated.asset.chunks) {
        by_mass.push_back(chunk.id);
    }
    std::sort(by_mass.begin(), by_mass.end(), [&](u32 a, u32 b) {
        const f32 mass_a = generated.asset.chunks[a].mass;
        const f32 mass_b = generated.asset.chunks[b].mass;
        if (mass_a != mass_b) {
            return mass_a < mass_b;
        }
        return a < b;
    });

    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);
    const u64 hash = destruction.register_asset(generated.asset);
    DestructibleSettings settings = firm_settings();
    settings.max_live_debris = 3;
    settings.eviction_policy = DebrisEvictionPolicy::SmallestFirst;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));
    CHECK(destruction.debris_count(handle) == 3);

    const Array<DebrisFadeEvent> fades = destruction.take_fade_events();
    REQUIRE(fades.size() == 3);
    // The smallest-mass chunk is evicted first; ties resolve by lowest serial.
    for (usize index = 0; index < 3; ++index) {
        CHECK(fades[index].reason == DebrisEvictionReason::Budget);
        CHECK(fades[index].serial == static_cast<u64>(by_mass[index]) + 1u);
    }

    auto oldest_world = zero_gravity_world();
    DestructionSystem oldest(*oldest_world);
    (void)oldest.register_asset(generated.asset);
    DestructibleSettings oldest_settings = settings;
    oldest_settings.eviction_policy = DebrisEvictionPolicy::OldestFirst;
    const BodyHandle oldest_body = add_mass_box(*oldest_world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle oldest_handle = oldest.create(oldest_body, hash, oldest_settings, 1);
    REQUIRE(oldest_handle.valid());
    REQUIRE(oldest.break_now(oldest_handle));
    const Array<DebrisFadeEvent> oldest_fades = oldest.take_fade_events();
    REQUIRE(oldest_fades.size() == 3);
    CHECK(oldest_fades[0].serial == 1);
    CHECK(oldest_fades[1].serial == 2);
    CHECK(oldest_fades[2].serial == 3);
    const Array<DebrisSnapshot> oldest_live = oldest.snapshots();
    REQUIRE(oldest_live.size() == 3);
    CHECK(oldest_live[0].serial == 4);
    CHECK(oldest_live[2].serial == 6);
}

TEST_CASE(destruction_global_budget_and_long_run_stay_bounded) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    DestructionSystem destruction(*world, 10);

    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 31;
    params.chunk_budget = 8;
    params.density = 20.0f;
    params.break_threshold = 50.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    const u64 hash = destruction.register_asset(generated.asset);

    DestructibleSettings settings = firm_settings();
    settings.max_live_debris = 4;
    settings.debris_lifetime = 1.0f;
    settings.eviction_distance = 0.0f;
    settings.evict_when_asleep = false;

    u64 next_user = 1;
    u32 peak_live = 0;
    for (int cycle = 0; cycle < 120; ++cycle) {
        const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 5.0f, 0.0f}, 8.0f, next_user);
        const DestructibleHandle handle = destruction.create(body, hash, settings, next_user++);
        REQUIRE(handle.valid());
        REQUIRE(destruction.break_now(handle));
        for (int step = 0; step < 4; ++step) {
            world->flush_before_step();
            world->update(0.1f);
            world->flush_after_step();
            destruction.update(0.1f, Vec3{0.0f, 5.0f, 0.0f});
            peak_live = std::max(peak_live, destruction.live_debris_count());
            CHECK(destruction.live_debris_count() <= 10);
            CHECK(destruction.live_debris_count() <= destruction.global_debris_budget());
            for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
                CHECK(std::isfinite(snapshot.position.x));
                CHECK(std::isfinite(snapshot.position.y));
                CHECK(std::isfinite(snapshot.position.z));
                CHECK(std::isfinite(snapshot.age));
            }
        }
        // Drain queues so the long run also exercises queue turnover.
        (void)destruction.take_break_events();
        (void)destruction.take_fade_events();
        (void)destruction.take_fracture_events();
    }
    CHECK(peak_live > 0);
    CHECK(peak_live <= 10);

    destruction.update(100.0f, Vec3{});
    CHECK(destruction.live_debris_count() == 0);
    for (const DebrisFadeEvent& fade : destruction.take_fade_events()) {
        CHECK(fade.reason == DebrisEvictionReason::Lifetime);
    }
}

TEST_CASE(destruction_sleep_grace_removes_settled_debris) {
    auto world = zero_gravity_world();
    DestructionSystem destruction(*world);

    FractureGenerationParams params;
    params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
    params.seed = 41;
    params.chunk_budget = 4;
    params.density = 20.0f;
    params.break_threshold = 100.0f;
    const FractureGenerationResult generated = generate_fracture(params);
    REQUIRE(generated.ok);
    const u64 hash = destruction.register_asset(generated.asset);

    DestructibleSettings settings = firm_settings();
    settings.debris_lifetime = 0.0f;
    settings.eviction_distance = 0.0f;
    settings.sleep_grace = 0.5f;
    settings.evict_when_asleep = true;
    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 0.0f, 0.0f}, 8.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    REQUIRE(handle.valid());
    REQUIRE(destruction.break_now(handle));

    world->flush_before_step();
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        world->deactivate_body(snapshot.body);
    }
    destruction.update(0.75f, Vec3{});
    CHECK(destruction.live_debris_count() == 0);
    const Array<DebrisFadeEvent> fades = destruction.take_fade_events();
    REQUIRE(fades.size() == 4);
    for (const DebrisFadeEvent& fade : fades) {
        CHECK(fade.reason == DebrisEvictionReason::Sleep);
    }
}

TEST_CASE(destruction_replay_matches_for_generator_fields_and_secondary_fracture) {
    const ReplayState first = run_field_replay();
    REQUIRE(first.break_events == 1);
    REQUIRE(first.fracture_events > 0);
    REQUIRE(!first.serials.empty());
    CHECK(first.total_live_mass > 0.0f);

    for (int replay = 0; replay < 3; ++replay) {
        const ReplayState again = run_field_replay();
        REQUIRE(again.serials.size() == first.serials.size());
        CHECK(again.break_events == first.break_events);
        CHECK(again.fracture_events == first.fracture_events);
        CHECK(again.total_live_mass == first.total_live_mass);
        for (usize index = 0; index < first.serials.size(); ++index) {
            CHECK(again.serials[index] == first.serials[index]);
            CHECK(again.chunk_ids[index] == first.chunk_ids[index]);
            CHECK(again.depths[index] == first.depths[index]);
            CHECK(exact_vec(again.positions[index], first.positions[index]));
            CHECK(exact_quat(again.rotations[index], first.rotations[index]));
            CHECK(exact_vec(again.velocities[index], first.velocities[index]));
            CHECK(again.masses[index] == first.masses[index]);
        }
    }
}

// ----: opt-in wake-before-force guard -------------------
// Tests below exercise the shared PhysicsWorld impulse/force boundary through
// DestructionSystem::apply_radial_field() and through direct world calls. In
// this checkout the field's own callers are tests/docs; the live gameplay
// caller of the guarded boundary is the ragdoll impulse path. All guard state
// is process-wide, so each case uses an RAII switch/counter guard.

namespace {

struct WakeGuard {
    explicit WakeGuard(bool enabled) noexcept {
        PhysicsWorld::reset_wake_before_force_stats();
        PhysicsWorld::set_wake_before_force_enabled(enabled);
    }
    ~WakeGuard() {
        PhysicsWorld::set_wake_before_force_enabled(false);
        PhysicsWorld::reset_wake_before_force_stats();
    }
    WakeGuard(const WakeGuard&) = delete;
    WakeGuard& operator=(const WakeGuard&) = delete;
};

[[nodiscard]] bool wake_stats_zero(const PhysicsWorld::WakeBeforeForceStats& stats) noexcept {
    return stats.wake_before_force == 0 && stats.zero_force_skipped == 0 &&
           stats.non_dynamic_skipped == 0;
}

struct DebrisFixture {
    std::unique_ptr<PhysicsWorld> world;
    DestructionSystem destruction;
    BodyHandle body{};

    explicit DebrisFixture(bool put_to_sleep) : world(zero_gravity_world()), destruction(*world) {
        FractureGenerationParams params;
        params.half_extents = Vec3{0.5f, 0.5f, 0.5f};
        params.seed = 7;
        params.chunk_budget = 4;
        params.density = 20.0f;
        // Small ejection speed keeps debris velocities close to zero so the
        // wake assertions below measure only the field's kick.
        params.break_threshold = 0.01f;
        const FractureGenerationResult generated = generate_fracture(params);
        REQUIRE(generated.ok);
        const u64 hash = destruction.register_asset(generated.asset);
        const DestructibleHandle handle =
            destruction.create(add_mass_box(*world, Vec3{}, 8.0f, 1), hash, firm_settings(), 1);
        REQUIRE(handle.valid());
        REQUIRE(destruction.break_now(handle));
        world->flush_before_step();
        const Array<DebrisSnapshot> debris = destruction.snapshots();
        REQUIRE(!debris.empty());
        body = debris[0].body;
        REQUIRE(world->body_alive(body));
        if (put_to_sleep) {
            world->deactivate_body(body);
            REQUIRE(!world->get_body_state(body).active);
        }
    }

    [[nodiscard]] RadialField field() const {
        RadialField field;
        field.center = Vec3{};
        field.radius = 4.0f;
        field.impulse = 6.0f;
        // Isolate the wake/kick rule: no damage means the chunk survives every
        // repeated application below.
        field.damage_scale = 0.0f;
        field.upward_bias = 0.0f;
        return field;
    }
};

} // namespace

TEST_CASE(destruction_wake_guard_gate_off_legacy_parity) {
    WakeGuard guard(false);
    REQUIRE(!PhysicsWorld::wake_before_force_enabled());

    DebrisFixture sleeping(true);
    DebrisFixture awake(false);
    REQUIRE(!sleeping.world->get_body_state(sleeping.body).active);
    REQUIRE(awake.world->get_body_state(awake.body).active);

    const RadialField field = sleeping.field();
    const RadialFieldResult slept_result = sleeping.destruction.apply_radial_field(field);
    const RadialFieldResult awake_result = awake.destruction.apply_radial_field(field);
    CHECK(slept_result.debris_targets == awake_result.debris_targets);
    CHECK_NEAR(slept_result.total_impulse, awake_result.total_impulse, 1.0e-6f);
    CHECK(wake_stats_zero(PhysicsWorld::wake_before_force_stats()));

    // Gate OFF leaves Jolt's own activation in charge: a sleeping body gets
    // exactly the same kick as an awake one, with no new wake bookkeeping.
    CHECK(exact_vec(sleeping.world->get_body_state(sleeping.body).linear_velocity,
                    awake.world->get_body_state(awake.body).linear_velocity));

    // A field with no impulse leaves the sleeping velocity unchanged.
    DebrisFixture zero_sleep(true);
    const Vec3 before = zero_sleep.world->get_body_state(zero_sleep.body).linear_velocity;
    RadialField empty_field = zero_sleep.field();
    empty_field.impulse = 0.0f;
    (void)zero_sleep.destruction.apply_radial_field(empty_field);
    CHECK(exact_vec(zero_sleep.world->get_body_state(zero_sleep.body).linear_velocity, before));
    CHECK(wake_stats_zero(PhysicsWorld::wake_before_force_stats()));
}

TEST_CASE(destruction_wake_guard_activates_before_nonzero_force) {
    WakeGuard guard(true);
    REQUIRE(PhysicsWorld::wake_before_force_enabled());
    DebrisFixture fixture(true);
    REQUIRE(!fixture.world->get_body_state(fixture.body).active);

    const RadialFieldResult result = fixture.destruction.apply_radial_field(fixture.field());
    CHECK(result.debris_targets > 0);
    CHECK(result.total_impulse > 0.0f);

    const PhysicsWorld::WakeBeforeForceStats stats = PhysicsWorld::wake_before_force_stats();
    CHECK(stats.wake_before_force == 1);
    CHECK(stats.zero_force_skipped == 0);
    CHECK(stats.non_dynamic_skipped == 0);

    const BodyState after = fixture.world->get_body_state(fixture.body);
    CHECK(after.active);
    CHECK(length(after.linear_velocity) > 0.0f);

    // The dedicated linear-impulse entry point obeys the same rule.
    fixture.world->deactivate_body(fixture.body);
    REQUIRE(!fixture.world->get_body_state(fixture.body).active);
    fixture.world->add_linear_impulse(fixture.body, Vec3{4.0f, 0.0f, 0.0f});
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 2);
    CHECK(fixture.world->get_body_state(fixture.body).active);
}

TEST_CASE(destruction_wake_guard_skips_exactly_zero_result) {
    WakeGuard guard(true);
    DebrisFixture fixture(true);
    const BodyState before = fixture.world->get_body_state(fixture.body);
    REQUIRE(!before.active);

    fixture.world->add_impulse_at_point(fixture.body, Vec3{}, Vec3{});

    const PhysicsWorld::WakeBeforeForceStats stats = PhysicsWorld::wake_before_force_stats();
    CHECK(stats.zero_force_skipped == 1);
    CHECK(stats.wake_before_force == 0);
    CHECK(stats.non_dynamic_skipped == 0);
    const BodyState after = fixture.world->get_body_state(fixture.body);
    CHECK(!after.active);
    CHECK(exact_vec(after.linear_velocity, before.linear_velocity));

    // A falloff-edge/outside-radius sample carries no candidate impulse, so it
    // never reaches the world boundary or wakes this body either. Counters are
    // reset so this assertion measures only the field's own effect.
    PhysicsWorld::reset_wake_before_force_stats();
    RadialField edge = fixture.field();
    edge.center = before.position + Vec3{edge.radius * 2.0f, 0.0f, 0.0f};
    (void)fixture.destruction.apply_radial_field(edge);
    CHECK(wake_stats_zero(PhysicsWorld::wake_before_force_stats()));
    CHECK(!fixture.world->get_body_state(fixture.body).active);
}

TEST_CASE(destruction_wake_guard_refuses_non_dynamic_and_stale_handles) {
    WakeGuard guard(true);
    auto world = zero_gravity_world();

    const BodyHandle static_body =
        add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{}, MotionType::Static, Layer::Static, 11);
    world->flush_before_step();
    REQUIRE(world->body_alive(static_body));
    world->add_impulse_at_point(static_body, Vec3{2.0f, 0.0f, 0.0f}, Vec3{});
    CHECK(PhysicsWorld::wake_before_force_stats().non_dynamic_skipped == 1);
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 0);

    PhysicsWorld::reset_wake_before_force_stats();
    const BodyHandle doomed = add_mass_box(*world, Vec3{2.0f, 0.0f, 0.0f}, 8.0f, 12);
    world->flush_before_step();
    REQUIRE(world->body_alive(doomed));
    world->destroy_body(doomed);
    REQUIRE(!world->body_alive(doomed));
    // A stale handle must be refused without dereferencing a dead Jolt body.
    world->add_force(doomed, Vec3{2.0f, 0.0f, 0.0f});
    CHECK(PhysicsWorld::wake_before_force_stats().non_dynamic_skipped == 1);
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 0);
}

TEST_CASE(destruction_wake_guard_deferred_impulse_replays_once) {
    WakeGuard guard(true);
    auto world = zero_gravity_world();
    const BodyHandle body = add_mass_box(*world, Vec3{}, 8.0f, 21);
    REQUIRE(world->body_alive(body));

    // Queued before CreateBody() is flushed: the wake guard must not drop it
    // and the deferred replay must apply it exactly once.
    world->add_impulse_at_point(body, Vec3{8.0f, 0.0f, 0.0f}, Vec3{});
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 0);

    world->flush_before_step();
    const BodyState after = world->get_body_state(body);
    CHECK(after.active);
    CHECK_NEAR(after.linear_velocity.x, 1.0f, 1.0e-5f);
    CHECK_NEAR(after.linear_velocity.y, 0.0f, 1.0e-5f);
    CHECK_NEAR(after.linear_velocity.z, 0.0f, 1.0e-5f);

    world->flush_before_step();
    CHECK(exact_vec(world->get_body_state(body).linear_velocity, after.linear_velocity));
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 0);
}

TEST_CASE(destruction_wake_guard_counter_reset_and_repeat) {
    WakeGuard guard(true);
    DebrisFixture fixture(true);
    const RadialField field = fixture.field();

    const RadialFieldResult first = fixture.destruction.apply_radial_field(field);
    CHECK(first.debris_targets > 0);
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 1);

    fixture.world->deactivate_body(fixture.body);
    REQUIRE(!fixture.world->get_body_state(fixture.body).active);
    (void)fixture.destruction.apply_radial_field(field);
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 2);

    PhysicsWorld::reset_wake_before_force_stats();
    CHECK(wake_stats_zero(PhysicsWorld::wake_before_force_stats()));

    fixture.world->deactivate_body(fixture.body);
    (void)fixture.destruction.apply_radial_field(field);
    CHECK(PhysicsWorld::wake_before_force_stats().wake_before_force == 1);
    CHECK(fixture.world->get_body_state(fixture.body).active);
}

