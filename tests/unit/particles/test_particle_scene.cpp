#include "whale/math/Quat.h"
#include "whale/particles/ParticleComponents.h"
#include "whale/particles/ParticleSceneSystem.h"
#include "whale/scene/SceneSerialization.h"
#include "whale/scene/Serialization.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::particles;

namespace {

struct Fixture {
    Scene scene;
    ParticleSceneSystem system;

    Fixture() {
        register_particle_components(scene.components());
    }

    Entity add_emitter(u64 asset_id, u64 seed, Vec3 position = Vec3::zero()) {
        const Entity entity = scene.create_with_transform();
        scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
        ParticleEmitterComponent component;
        component.asset_id = asset_id;
        component.seed = seed;
        scene.registry().emplace<ParticleEmitterComponent>(entity, component);
        return entity;
    }
};

EmitterAsset scene_asset() {
    EmitterAsset asset = particle_test::point_emitter();
    asset.emission_rate = ScalarRange{60.0f, 60.0f};
    asset.direction = Vec3::unit_y();
    asset.initial_speed = ScalarRange{0.0f, 0.0f};
    return asset;
}

// Short finite clock + short finite lifetime: a cheap OneShot for completion
// and resolution-agreement checks. Authored mode stays Auto so decoded /
// normalized assets (which reset the in-memory mode) derive the same triple.
EmitterAsset gated_one_shot_asset() {
    EmitterAsset asset = particle_test::point_emitter();
    asset.name = "gated.one_shot";
    asset.duration = 0.1f;
    asset.looping = false;
    asset.emission_rate = ScalarRange{60.0f, 60.0f};
    asset.lifetime = ScalarRange{0.02f, 0.02f};
    asset.max_particles = 100u;
    return asset;
}

// Restores the process-wide gate and zeroes its diagnostics even on an early
// REQUIRE return, so no other test in this translation unit inherits the gate.
struct PublishGateGuard {
    explicit PublishGateGuard(bool enabled) {
        set_publish_rebuild_enabled(enabled);
        reset_publish_rebuild_stats();
    }
    PublishGateGuard(const PublishGateGuard&) = delete;
    PublishGateGuard& operator=(const PublishGateGuard&) = delete;
    ~PublishGateGuard() {
        set_publish_rebuild_enabled(false);
        reset_publish_rebuild_stats();
    }
};

} // namespace

TEST_CASE(particle_scene_system_advances_from_transforms) {
    Fixture fixture;
    const Entity entity = fixture.add_emitter(7u, 42u, Vec3{5.0f, 1.0f, -2.0f});
    fixture.system.set_asset(7u, scene_asset());

    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    const ParticleSystem* instance = fixture.system.instance(entity);
    REQUIRE(instance != nullptr);
    REQUIRE(instance->active_count() == 1u);
    const Particle& particle = instance->particles().front();
    CHECK_NEAR(particle.position.x, 5.0, 1.0e-4);
    CHECK_NEAR(particle.position.y, 1.0, 1.0e-4);
    CHECK_NEAR(particle.position.z, -2.0, 1.0e-4);

    const std::vector<Entity> entities = fixture.system.instance_entities();
    REQUIRE(entities.size() == 1u);
    CHECK(entities[0] == entity);
}

TEST_CASE(particle_scene_system_is_deterministic) {
    Fixture first;
    Fixture second;
    first.system.set_asset(7u, scene_asset());
    second.system.set_asset(7u, scene_asset());
    const Entity first_entity = first.add_emitter(7u, 123u, Vec3{1.0f, 2.0f, 3.0f});
    const Entity second_entity = second.add_emitter(7u, 123u, Vec3{1.0f, 2.0f, 3.0f});
    (void)second_entity;

    for (u32 frame = 0; frame < 20u; ++frame) {
        first.system.update(first.scene, 1.0f / 60.0f);
        second.system.update(second.scene, 1.0f / 60.0f);
    }

    const ParticleSystem* a = first.system.instance(first_entity);
    const ParticleSystem* b = second.system.instance(first_entity);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->particles() == b->particles());
}

TEST_CASE(particle_scene_all_ones_seed_is_applied_once) {
    Fixture fixture;
    const u64 sentinel_seed = std::numeric_limits<u64>::max();
    const Entity entity = fixture.add_emitter(11u, sentinel_seed);
    fixture.system.set_asset(11u, scene_asset());

    const ParticleSystem* instance = fixture.system.instance(entity);
    CHECK(instance == nullptr);
    for (u32 frame = 0; frame < 3u; ++frame) {
        fixture.system.update(fixture.scene, 1.0f / 60.0f);
        instance = fixture.system.instance(entity);
        REQUIRE(instance != nullptr);
        // A sentinel seed must not force set_asset() every frame.
        CHECK(instance->seed() == sentinel_seed);
    }
    // Three fixed 1/60 updates advance the emitter three steps. Resetting the
    // asset each frame would pin this to a single step.
    CHECK_NEAR(instance->emitter_time(), 3.0f / 60.0f, 1.0e-5);
}

TEST_CASE(particle_scene_component_serialization) {
    Fixture fixture;
    const Entity entity = fixture.add_emitter(9u, 77u, Vec3{2.0f, 0.0f, 0.0f});
    auto& component = fixture.scene.registry().get<ParticleEmitterComponent>(entity);
    component.playing = false;
    component.time_scale = 0.25f;
    component.priority = 5u;
    component.max_particles_override = 12u;

    const std::vector<u8> bytes = save_scene(fixture.scene, fixture.scene.components());
    REQUIRE(!bytes.empty());

    Scene loaded;
    register_particle_components(loaded.components());
    REQUIRE(load_scene(loaded, loaded.components(), bytes));

    const ParticleEmitterComponent* found = nullptr;
    for (Entity loaded_entity : loaded.registry().entities()) {
        if (const auto* value = loaded.registry().try_get<ParticleEmitterComponent>(loaded_entity)) {
            found = value;
            break;
        }
    }
    REQUIRE(found != nullptr);
    CHECK(found->asset_id == 9u);
    CHECK(found->seed == 77u);
    CHECK(!found->playing);
    CHECK_NEAR(found->time_scale, 0.25, 1.0e-6);
    CHECK(found->priority == 5u);
    CHECK(found->max_particles_override == 12u);
}

TEST_CASE(particle_scene_pause_time_scale_and_capacity) {
    Fixture fixture;
    const Entity entity = fixture.add_emitter(3u, 1u);
    EmitterAsset asset = scene_asset();
    asset.emission_rate = ScalarRange{1000.0f, 1000.0f};
    asset.max_particles = 1000u;
    fixture.system.set_asset(3u, asset);

    auto& component = fixture.scene.registry().get<ParticleEmitterComponent>(entity);
    component.max_particles_override = 5u;
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    const ParticleSystem* instance = fixture.system.instance(entity);
    REQUIRE(instance != nullptr);
    CHECK(instance->active_count() == 5u);

    component.playing = false;
    const usize frozen = instance->active_count();
    const f32 time = instance->emitter_time();
    for (u32 frame = 0; frame < 10u; ++frame) {
        fixture.system.update(fixture.scene, 1.0f / 60.0f);
    }
    CHECK(instance->active_count() == frozen);
    CHECK_NEAR(instance->emitter_time(), time, 1.0e-6);

    component.playing = true;
    component.time_scale = 2.0f;
    fixture.system.restart(fixture.scene, entity);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    // Two fixed steps at 2x time scale, capped at five live particles.
    CHECK(instance->active_count() == 5u);
    CHECK(instance->time_scale() == 2.0f);
}

TEST_CASE(particle_scene_burst_and_hot_reload) {
    Fixture fixture;
    const Entity entity = fixture.add_emitter(4u, 8u);
    EmitterAsset asset = scene_asset();
    fixture.system.set_asset(4u, asset);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);

    fixture.system.burst(fixture.scene, entity, 7u);
    const ParticleSystem* instance = fixture.system.instance(entity);
    REQUIRE(instance != nullptr);
    CHECK(instance->stats().manual_bursts == 1u);
    CHECK(instance->active_count() >= 7u);

    EmitterAsset reloaded = scene_asset();
    reloaded.emission_rate = ScalarRange{0.0f, 0.0f};
    reloaded.name = "reloaded";
    fixture.system.set_asset(4u, reloaded);
    CHECK(fixture.system.has_asset(4u));
    REQUIRE(fixture.system.find_asset(4u) != nullptr);
    CHECK(fixture.system.find_asset(4u)->name == "reloaded");
    // Hot reload restarts the instance immediately.
    CHECK(instance->active_count() == 0u);
    CHECK(instance->asset().name == "reloaded");
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    CHECK(instance->active_count() == 0u);
}

TEST_CASE(particle_scene_collect_and_budget) {
    Fixture fixture;
    fixture.system.set_asset(2u, scene_asset());
    const Entity near_entity = fixture.add_emitter(2u, 1u, Vec3{0.0f, 0.0f, 0.0f});
    const Entity far_entity = fixture.add_emitter(2u, 2u, Vec3{0.0f, 0.0f, -20.0f});
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);

    ParticleRenderContext context;
    context.view = Mat4::look_at_rh(Vec3::zero(), Vec3{0.0f, 0.0f, -1.0f}, Vec3::unit_y());
    context.camera_position = Vec3::zero();
    context.cull_by_distance = false;

    ParticleRenderPacket unlimited;
    fixture.system.collect_render_data(fixture.scene, context, unlimited,
                                       ParticleBudgetLimits{100u, 0u});
    const ParticleSystem* near_instance = fixture.system.instance(near_entity);
    const ParticleSystem* far_instance = fixture.system.instance(far_entity);
    REQUIRE(near_instance != nullptr);
    REQUIRE(far_instance != nullptr);
    CHECK(unlimited.source_particles ==
          near_instance->active_count() + far_instance->active_count());
    CHECK(unlimited.batches.size() == 2u);
    // Furthest emitter is submitted first for transparent blending.
    CHECK_NEAR(unlimited.billboard_vertices[0].position.z, -20.0, 2.0);

    ParticleRenderPacket budgeted;
    fixture.system.collect_render_data(fixture.scene, context, budgeted,
                                       ParticleBudgetLimits{1u, 0u});
    CHECK(budgeted.source_particles ==
          near_instance->active_count() + far_instance->active_count());
    CHECK(budgeted.budget_dropped > 0u);
    CHECK(budgeted.billboard_vertices.size() == 6u);
}

TEST_CASE(particle_scene_prunes_destroyed_entities) {
    Fixture fixture;
    const Entity entity = fixture.add_emitter(1u, 1u);
    fixture.system.set_asset(1u, scene_asset());
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    REQUIRE(fixture.system.instance(entity) != nullptr);

    fixture.scene.destroy(entity);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    CHECK(fixture.system.instance(entity) == nullptr);
    CHECK(fixture.system.instance_entities().empty());

    // A missing asset never creates an instance.
    const Entity missing = fixture.add_emitter(99u, 1u);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    CHECK(fixture.system.instance(missing) == nullptr);
}

// (1) Gate OFF keeps the v1 stale-cache behaviour byte-for-byte: a field edit
// made without a refresh leaves the stored triple stale, the binary payload is
// unchanged (playback fields are in-memory only), and no counter moves.
TEST_CASE(particle_scene_publish_rebuild_gate_off_parity) {
    PublishGateGuard guard(false);
    Fixture fixture;
    const u64 id = 20u;

    EmitterAsset stale = gated_one_shot_asset();
    refresh_playback_resolution(stale);
    REQUIRE(stale.resolved_playback_type == ResolvedPlaybackType::OneShot);
    stale.looping = true; // in-place edit, deliberately no refresh
    const std::vector<u8> before = encode_emitter_asset(stale);

    fixture.system.set_asset(id, stale);
    const EmitterAsset* stored = fixture.system.find_asset(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::OneShot);
    CHECK(stored->playback_reason == PlaybackReason::FiniteLifetime);
    CHECK(stored->playback_warning.empty());
    CHECK(encode_emitter_asset(*stored) == before);

    // The legacy set_playback_mode() pre-refresh is still there with the gate
    // off, so gate-off callers see exactly the old resolution behaviour.
    fixture.system.set_playback_mode(id, PlaybackMode::Continuous);
    stored = fixture.system.find_asset(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::Continuous);
    CHECK(stored->playback_reason == PlaybackReason::ModeOverride);

    const PublishRebuildStats stats = publish_rebuild_stats();
    CHECK(stats.derives == 0u);
    CHECK(stats.no_op_rederives == 0u);
    CHECK(stats.mismatches_healed == 0u);
    CHECK(!publish_rebuild_enabled());
}

// (2) A curve-key write through the non-const keys() accessor plus a
// reflection-style field write (by address, no field name involved) are both
// covered: the gated publish re-derives the stored triple from current fields,
// and the stored asset agrees with the live instance's resolution.
TEST_CASE(particle_scene_publish_rebuild_curve_key_and_reflection_edits) {
    PublishGateGuard guard(true);
    Fixture fixture;
    const u64 id = 21u;
    fixture.system.set_asset(id, gated_one_shot_asset());
    const Entity entity = fixture.add_emitter(id, 5u);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);
    REQUIRE(fixture.system.instance(entity) != nullptr);
    REQUIRE(fixture.system.find_asset(id) != nullptr);
    CHECK(fixture.system.find_asset(id)->resolved_playback_type == ResolvedPlaybackType::OneShot);

    EmitterAsset edited = *fixture.system.find_asset(id);
    edited.size_over_life.keys().front().value = 0.75f; // non-const keys() edit
    const bool looping = true;
    std::memcpy(&edited.looping, &looping, sizeof(bool)); // reflection-style write
    fixture.system.set_asset(id, edited);

    const EmitterAsset* stored = fixture.system.find_asset(id);
    const ParticleSystem* live = fixture.system.instance(entity);
    REQUIRE(stored != nullptr);
    REQUIRE(live != nullptr);
    CHECK(stored->resolved_playback_type == live->playback_resolution().type);
    CHECK(stored->playback_reason == live->playback_resolution().reason);
    CHECK(stored->playback_warning == live->playback_resolution().warning);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::Continuous);
    CHECK(stored->playback_reason == PlaybackReason::EmitterInfiniteLoop);
    CHECK(publish_rebuild_stats().mismatches_healed >= 1u);
}

// (3) Property coverage without any field-name special case: looping,
// duration, lifetime.min and a cycles==0 burst each cause exactly one derive
// and one healed mismatch on publish.
TEST_CASE(particle_scene_publish_rebuild_property_coverage) {
    PublishGateGuard guard(true);
    Fixture fixture;
    const u64 id = 22u;
    const EmitterAsset base = gated_one_shot_asset();
    fixture.system.set_asset(id, base);
    reset_publish_rebuild_stats();

    const auto expect_single_derive = [&](const EmitterAsset& edited, ResolvedPlaybackType type,
                                          PlaybackReason reason) {
        const PublishRebuildStats before = publish_rebuild_stats();
        fixture.system.set_asset(id, edited);
        const PublishRebuildStats after = publish_rebuild_stats();
        CHECK(after.derives - before.derives == 1u);
        CHECK(after.no_op_rederives - before.no_op_rederives == 0u);
        CHECK(after.mismatches_healed - before.mismatches_healed == 1u);
        const EmitterAsset* stored = fixture.system.find_asset(id);
        REQUIRE(stored != nullptr);
        CHECK(stored->resolved_playback_type == type);
        CHECK(stored->playback_reason == reason);
        reset_publish_rebuild_stats();
    };

    EmitterAsset looping = base;
    looping.looping = true;
    expect_single_derive(looping, ResolvedPlaybackType::Continuous,
                         PlaybackReason::EmitterInfiniteLoop);

    EmitterAsset duration = base;
    duration.duration = 0.0f;
    expect_single_derive(duration, ResolvedPlaybackType::Continuous,
                         PlaybackReason::EmitterInfiniteLoop);

    EmitterAsset lifetime = base;
    lifetime.lifetime.min = 0.0f;
    expect_single_derive(lifetime, ResolvedPlaybackType::Continuous,
                         PlaybackReason::ParticlesNeverDie);

    EmitterAsset burst = base;
    burst.bursts.push_back(ParticleBurst{0.0f, 1u, 1u, 0u, 1.0f});
    expect_single_derive(burst, ResolvedPlaybackType::Continuous,
                         PlaybackReason::EmitterOutlivesSystem);
}

// (4) Idempotence: under the gate set_playback_mode() no longer pre-refreshes,
// so the publish choke is the single derive point (one derive, no warning
// churn). Publishing an already-refreshed asset is a recorded no-op re-derive.
TEST_CASE(particle_scene_publish_rebuild_idempotent_mode_edit) {
    PublishGateGuard guard(true);
    Fixture fixture;
    const u64 id = 23u;
    fixture.system.set_asset(id, gated_one_shot_asset());
    reset_publish_rebuild_stats();

    REQUIRE(fixture.system.find_asset(id) != nullptr);
    const std::string warning_before = fixture.system.find_asset(id)->playback_warning;
    fixture.system.set_playback_mode(id, PlaybackMode::Continuous);
    const PublishRebuildStats stats = publish_rebuild_stats();
    CHECK(stats.derives == 1u);
    CHECK(stats.no_op_rederives == 0u);
    CHECK(stats.mismatches_healed == 1u);
    const EmitterAsset* stored = fixture.system.find_asset(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->playback_mode == PlaybackMode::Continuous);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::Continuous);
    CHECK(stored->playback_reason == PlaybackReason::ModeOverride);
    CHECK(stored->playback_warning == warning_before);

    fixture.system.set_asset(id, *stored);
    const PublishRebuildStats again = publish_rebuild_stats();
    CHECK(again.derives == 2u);
    CHECK(again.no_op_rederives == 1u);
    CHECK(again.mismatches_healed == 1u);
    REQUIRE(fixture.system.find_asset(id) != nullptr);
    CHECK(fixture.system.find_asset(id)->playback_warning == warning_before);
}

// (5) Stored classification and the live instance agree on completion; an
// Auto-mode asset derives the same triple through encode/decode and normalize
// (neither path serializes the playback fields).
TEST_CASE(particle_scene_publish_rebuild_completion_agreement) {
    PublishGateGuard guard(true);
    Fixture fixture;
    fixture.system.set_playback_completion_enabled(true);
    const u64 id = 24u;
    fixture.system.set_asset(id, gated_one_shot_asset());
    const Entity entity = fixture.add_emitter(id, 77u);
    for (u32 frame = 0; frame < 24u; ++frame) {
        fixture.system.update(fixture.scene, 1.0f / 60.0f);
    }

    const EmitterAsset* stored = fixture.system.find_asset(id);
    REQUIRE(stored != nullptr);
    REQUIRE(fixture.system.instance(entity) != nullptr);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::OneShot);
    CHECK(fixture.system.is_completed(entity) ==
          (stored->resolved_playback_type == ResolvedPlaybackType::OneShot));
    CHECK(fixture.system.is_completed(entity));

    const std::vector<u8> bytes = encode_emitter_asset(*stored);
    EmitterAsset decoded;
    std::string error;
    REQUIRE(decode_emitter_asset(bytes, decoded, &error));
    CHECK(decoded.playback_mode == PlaybackMode::Auto);
    CHECK(decoded.resolved_playback_type == stored->resolved_playback_type);
    CHECK(decoded.playback_reason == stored->playback_reason);
    CHECK(decoded.playback_warning == stored->playback_warning);
    EmitterAsset normalized = *stored;
    normalize_emitter_asset(normalized);
    CHECK(normalized.resolved_playback_type == stored->resolved_playback_type);
    CHECK(normalized.playback_reason == stored->playback_reason);
    CHECK(normalized.playback_warning == stored->playback_warning);

    // A Continuous publish never completes, even though the emitter ran.
    EmitterAsset continuous = particle_test::point_emitter();
    continuous.name = "gated.continuous";
    continuous.duration = 0.0f;
    continuous.looping = true;
    fixture.system.set_asset(id, continuous);
    for (u32 frame = 0; frame < 24u; ++frame) {
        fixture.system.update(fixture.scene, 1.0f / 60.0f);
    }
    stored = fixture.system.find_asset(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::Continuous);
    CHECK(fixture.system.is_completed(entity) ==
          (stored->resolved_playback_type == ResolvedPlaybackType::OneShot));
    CHECK(!fixture.system.is_completed(entity));
}

// (6) A malformed lifetime range (max < min) heals to Undefined/InvalidRange
// in both the stored asset and the live instance; counters reset cleanly.
TEST_CASE(particle_scene_publish_rebuild_malformed_range_and_reset) {
    PublishGateGuard guard(true);
    Fixture fixture;
    const u64 id = 25u;
    EmitterAsset bad = gated_one_shot_asset();
    bad.lifetime = ScalarRange{1.0f, 0.5f};
    fixture.system.set_asset(id, bad);
    const Entity entity = fixture.add_emitter(id, 9u);
    fixture.system.update(fixture.scene, 1.0f / 60.0f);

    const EmitterAsset* stored = fixture.system.find_asset(id);
    const ParticleSystem* live = fixture.system.instance(entity);
    REQUIRE(stored != nullptr);
    REQUIRE(live != nullptr);
    CHECK(stored->resolved_playback_type == ResolvedPlaybackType::Undefined);
    CHECK(stored->playback_reason == PlaybackReason::InvalidRange);
    CHECK(!stored->playback_warning.empty());
    CHECK(live->playback_resolution().type == ResolvedPlaybackType::Undefined);
    CHECK(live->playback_resolution().reason == PlaybackReason::InvalidRange);
    CHECK(live->playback_resolution().warning == stored->playback_warning);

    const PublishRebuildStats before = publish_rebuild_stats();
    CHECK(before.derives >= 1u);
    CHECK(before.mismatches_healed >= 1u);
    reset_publish_rebuild_stats();
    const PublishRebuildStats after = publish_rebuild_stats();
    CHECK(after.derives == 0u);
    CHECK(after.no_op_rederives == 0u);
    CHECK(after.mismatches_healed == 0u);
}
