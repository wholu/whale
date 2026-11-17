// (playback
// type resolver) were read for concepts only. These tests re-derive Whale's
// CPU resolver behaviour; no the reference code is copied.

#include "whale/particles/ParticlePlaybackType.h"

#include "whale/math/Quat.h"
#include "whale/particles/EmitterAsset.h"
#include "whale/particles/ParticleComponents.h"
#include "whale/particles/ParticleRender.h"
#include "whale/particles/ParticleSceneSystem.h"
#include "whale/particles/ParticleSystem.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::particles;

namespace {

EmitterAsset one_shot_asset() {
    EmitterAsset asset = particle_test::point_emitter();
    asset.name = "playback.one_shot";
    asset.duration = 1.0f;
    asset.looping = false;
    asset.emission_rate = ScalarRange{60.0f, 60.0f};
    asset.lifetime = ScalarRange{0.2f, 0.2f};
    return asset;
}

EmitterAsset scene_one_shot_asset() {
    EmitterAsset asset = one_shot_asset();
    asset.duration = 0.1f;
    asset.lifetime = ScalarRange{0.02f, 0.02f};
    asset.max_particles = 100u;
    return asset;
}

EmitterAsset scene_continuous_asset() {
    EmitterAsset asset = particle_test::point_emitter();
    asset.name = "playback.continuous";
    asset.duration = 0.0f;
    asset.looping = true;
    asset.emission_rate = ScalarRange{60.0f, 60.0f};
    asset.lifetime = ScalarRange{1.0f, 1.0f};
    return asset;
}

EmitterAsset burst_only_asset() {
    EmitterAsset asset = one_shot_asset();
    asset.name = "playback.bursts_only";
    asset.emission_rate = ScalarRange{0.0f, 0.0f};
    asset.bursts = {ParticleBurst{0.2f, 3u, 3u, 1u, 1.0f}};
    return asset;
}

struct SceneFixture {
    Scene scene;
    ParticleSceneSystem system;

    SceneFixture() { register_particle_components(scene.components()); }

    Entity add_emitter(u64 asset_id, u64 seed) {
        const Entity entity = scene.create_with_transform();
        scene.transforms().set_local(entity, Vec3::zero(), Quat::identity(), Vec3::one());
        ParticleEmitterComponent component;
        component.asset_id = asset_id;
        component.seed = seed;
        scene.registry().emplace<ParticleEmitterComponent>(entity, component);
        return entity;
    }
};

ParticleRenderContext test_context() {
    ParticleRenderContext context;
    context.view = Mat4::identity();
    context.camera_position = Vec3::zero();
    context.cull_by_distance = false;
    return context;
}

} // namespace

TEST_CASE(particle_playback_finite_nonlooping_is_oneshot) {
    const EmitterAsset asset = one_shot_asset();
    const PlaybackResolution resolution = resolve_playback_type(asset);
    CHECK(resolution.type == ResolvedPlaybackType::OneShot);
    CHECK(resolution.reason == PlaybackReason::FiniteLifetime);
    CHECK(resolution.emitters.size() == 1u);
    CHECK(resolution.warning.empty());
    CHECK(resolution.valid);

    ParticleSystem system(asset, 7u);
    CHECK(system.playback_resolution().type == ResolvedPlaybackType::OneShot);
    system.step(2.0f);
    const u64 spawned = system.stats().spawned;
 // Parity with emit_for_interval(): the finite clock stops exactly at
 // duration and the emitting_ flag is flipped off there.
    CHECK_NEAR(system.emitter_time(), 1.0, 1.0e-5);
    CHECK(spawned == 60u);
    system.step(2.0f);
    CHECK(system.stats().spawned == spawned);
    CHECK_NEAR(system.emitter_time(), 1.0, 1.0e-5);
}

TEST_CASE(particle_playback_looping_and_infinite_duration_are_continuous) {
    EmitterAsset looping = one_shot_asset();
    looping.looping = true;
    const PlaybackResolution first = resolve_playback_type(looping);
    CHECK(first.type == ResolvedPlaybackType::Continuous);
    CHECK(first.reason == PlaybackReason::EmitterInfiniteLoop);

    EmitterAsset infinite = one_shot_asset();
    infinite.duration = 0.0f;
    const PlaybackResolution second = resolve_playback_type(infinite);
    CHECK(second.type == ResolvedPlaybackType::Continuous);
    CHECK(second.reason == PlaybackReason::EmitterInfiniteLoop);
}

TEST_CASE(particle_playback_repeating_burst_outlives_finite_clock) {
    EmitterAsset asset = one_shot_asset();
    asset.emission_rate = ScalarRange{0.0f, 0.0f};
    asset.bursts = {ParticleBurst{0.1f, 2u, 2u, 0u, 0.25f}};
    const PlaybackResolution resolution = resolve_playback_type(asset);
    CHECK(resolution.type == ResolvedPlaybackType::Continuous);
    CHECK(resolution.reason == PlaybackReason::EmitterOutlivesSystem);
}

TEST_CASE(particle_playback_finite_clock_without_death_proof_is_undefined) {
    EmitterAsset asset = one_shot_asset();
 // Curve-driven lifetime samples are not bounded by validation, so there
 // is no Whale equivalent of the reference's death proof.
    asset.lifetime.curve_enabled = true;
    const PlaybackResolution resolution = resolve_playback_type(asset);
    CHECK(resolution.type == ResolvedPlaybackType::Undefined);
    CHECK(resolution.reason == PlaybackReason::WaitingOnSystem);
    REQUIRE(resolution.emitters.size() == 1u);
    CHECK(resolution.emitters[0].secondary_reason == PlaybackReason::ParticlesMayNeverDie);
 // Undefined degrades to Continuous for completion: never retire an
 // unproven emitter.
    CHECK(resolution.effective_type() == ResolvedPlaybackType::Continuous);
    CHECK(!resolution.warning.empty());
}

TEST_CASE(particle_playback_system_descriptor_cases) {
    const EmitterAsset finite = one_shot_asset();
    EmitterAsset other_finite = one_shot_asset();
    other_finite.name = "playback.one_shot_b";
    EmitterAsset looping = one_shot_asset();
    looping.looping = true;
    const EmitterAsset burst_only = burst_only_asset();

    PlaybackSystemDescriptor empty;
    const PlaybackResolution none = resolve_playback_type(finite, PlaybackMode::Auto, &empty);
    CHECK(none.type == ResolvedPlaybackType::Undefined);
    CHECK(none.reason == PlaybackReason::NoEnabledEmitters);

    PlaybackSystemDescriptor completion;
    completion.enabled_emitters = {&burst_only};
    const PlaybackResolution unused = resolve_playback_type(burst_only, PlaybackMode::Auto, &completion);
    CHECK(unused.type == ResolvedPlaybackType::Undefined);
    CHECK(unused.reason == PlaybackReason::CompleteIfUnused);
    CHECK(!unused.warning.empty());

    PlaybackSystemDescriptor all_finite;
    all_finite.enabled_emitters = {&finite, &other_finite};
    CHECK(resolve_playback_type(finite, PlaybackMode::Auto, &all_finite).type ==
          ResolvedPlaybackType::OneShot);
    CHECK(all_finite.enabled_emitters.size() == 2u);

    PlaybackSystemDescriptor mixed;
    mixed.enabled_emitters = {&finite, &looping};
    const PlaybackResolution any_endless = resolve_playback_type(finite, PlaybackMode::Auto, &mixed);
    CHECK(any_endless.type == ResolvedPlaybackType::Continuous);

    PlaybackSystemDescriptor with_unused;
    with_unused.enabled_emitters = {&finite, &burst_only};
    const PlaybackResolution stock_unused = resolve_playback_type(finite, PlaybackMode::Auto, &with_unused);
    CHECK(stock_unused.type == ResolvedPlaybackType::Undefined);
}

TEST_CASE(particle_playback_mode_override_and_reresolve) {
    const EmitterAsset asset = one_shot_asset();
    CHECK(resolve_asset_playback_type(asset).type == ResolvedPlaybackType::OneShot);

 // An explicit mode overrides Auto.
    const PlaybackResolution forced = resolve_playback_type(asset, PlaybackMode::Continuous);
    CHECK(forced.type == ResolvedPlaybackType::Continuous);
    CHECK(forced.reason == PlaybackReason::ModeOverride);
    REQUIRE(forced.emitters.size() == 1u);
    CHECK(forced.emitters[0].secondary_reason == PlaybackReason::FiniteLifetime);

 // Authored (in-memory) mode drives the convenience resolver.
    EmitterAsset authored = asset;
    authored.playback_mode = PlaybackMode::Continuous;
    CHECK(resolve_asset_playback_type(authored).type == ResolvedPlaybackType::Continuous);

    ParticleSystem system(authored, 1u);
    CHECK(system.playback_resolution().type == ResolvedPlaybackType::Continuous);
    system.set_playback_mode(PlaybackMode::OneShot);
    CHECK(system.playback_mode() == PlaybackMode::OneShot);
    CHECK(system.playback_resolution().type == ResolvedPlaybackType::OneShot);

 // normalize() and decode() are re-resolve points.
    EmitterAsset edited = one_shot_asset();
    edited.looping = true;
    normalize_emitter_asset(edited);
    CHECK(edited.resolved_playback_type == ResolvedPlaybackType::Continuous);
    CHECK(edited.playback_reason == PlaybackReason::EmitterInfiniteLoop);

    EmitterAsset authored_undefined = burst_only_asset();
    authored_undefined.playback_mode = PlaybackMode::Continuous;
    const std::vector<u8> bytes = encode_emitter_asset(authored_undefined);
    EmitterAsset decoded;
    std::string error;
    REQUIRE(decode_emitter_asset(bytes, decoded, &error));
 // Mode is in-memory only: decode resets it to Auto and re-resolves from
 // the binary fields. The Undefined result is a warning, not a failure.
    CHECK(decoded.playback_mode == PlaybackMode::Auto);
    CHECK(decoded.resolved_playback_type == ResolvedPlaybackType::Undefined);
    CHECK(decoded.playback_reason == PlaybackReason::CompleteIfUnused);
    CHECK(!decoded.playback_warning.empty());
}

TEST_CASE(particle_playback_scene_completion_opt_in) {
 // (1) A finished OneShot is retired from render data when opted in.
    SceneFixture retired;
    retired.system.set_playback_completion_enabled(true);
    retired.system.set_asset(1u, scene_one_shot_asset());
    const Entity finished = retired.add_emitter(1u, 42u);
    for (u32 frame = 0; frame < 24u; ++frame) {
        retired.system.update(retired.scene, 1.0f / 60.0f);
    }
    const ParticleSystem* finished_instance = retired.system.instance(finished);
    REQUIRE(finished_instance != nullptr);
    CHECK(finished_instance->is_finished());
    CHECK(retired.system.is_completed(finished));

    ParticleRenderPacket retired_packet;
    retired.system.collect_render_data(retired.scene, test_context(), retired_packet);
    CHECK(retired_packet.billboard_vertices.empty());
    CHECK(retired_packet.batches.empty());
    CHECK(retired_packet.source_particles == 0u);

 // (2) A Continuous emitter keeps emitting and is never retired.
    SceneFixture running;
    running.system.set_playback_completion_enabled(true);
    running.system.set_asset(2u, scene_continuous_asset());
    const Entity continuous = running.add_emitter(2u, 42u);
    for (u32 frame = 0; frame < 24u; ++frame) {
        running.system.update(running.scene, 1.0f / 60.0f);
    }
    const ParticleSystem* running_instance = running.system.instance(continuous);
    REQUIRE(running_instance != nullptr);
    CHECK(running_instance->active_count() > 0u);
    CHECK(!running.system.is_completed(continuous));
    ParticleRenderPacket running_packet;
    running.system.collect_render_data(running.scene, test_context(), running_packet);
    CHECK(!running_packet.billboard_vertices.empty());

 // (3) Default off: no retirement, and emission bytes/hashes match an
 // identical run with the opt-in explicitly enabled before completion.
    SceneFixture off;
    off.system.set_asset(3u, scene_one_shot_asset());
    const Entity off_entity = off.add_emitter(3u, 99u);
    SceneFixture on;
    on.system.set_playback_completion_enabled(true);
    on.system.set_asset(3u, scene_one_shot_asset());
    const Entity on_entity = on.add_emitter(3u, 99u);
    for (u32 frame = 0; frame < 5u; ++frame) {
        off.system.update(off.scene, 1.0f / 60.0f);
        on.system.update(on.scene, 1.0f / 60.0f);
    }
    const ParticleSystem* off_instance = off.system.instance(off_entity);
    const ParticleSystem* on_instance = on.system.instance(on_entity);
    REQUIRE(off_instance != nullptr);
    REQUIRE(on_instance != nullptr);
    CHECK(particle_test::hash_particles(off_instance->particles()) ==
          particle_test::hash_particles(on_instance->particles()));
    CHECK(!off.system.is_completed(off_entity));
    for (u32 frame = 0; frame < 24u; ++frame) {
        off.system.update(off.scene, 1.0f / 60.0f);
    }
    CHECK(off.system.instance(off_entity) != nullptr);
    CHECK(!off.system.is_completed(off_entity));
}

TEST_CASE(particle_playback_degenerate_inputs) {
    EmitterAsset nan_duration = one_shot_asset();
    nan_duration.duration = std::numeric_limits<f32>::quiet_NaN();
    const PlaybackResolution duration = resolve_playback_type(nan_duration);
    CHECK(duration.type == ResolvedPlaybackType::Undefined);
    CHECK(duration.reason == PlaybackReason::NonFiniteDuration);
    CHECK(duration.effective_type() == ResolvedPlaybackType::Continuous);
    CHECK(!duration.warning.empty());

    EmitterAsset nan_lifetime = one_shot_asset();
    nan_lifetime.lifetime.min = std::numeric_limits<f32>::quiet_NaN();
    CHECK(resolve_playback_type(nan_lifetime).reason == PlaybackReason::NonFiniteLifetime);

    EmitterAsset empty_bursts = one_shot_asset();
    empty_bursts.bursts = {ParticleBurst{0.0f, 0u, 0u, 1u, 1.0f}};
    CHECK(resolve_playback_type(empty_bursts).reason == PlaybackReason::EmptyBursts);

    EmitterAsset invalid_priority = one_shot_asset();
    invalid_priority.priority = kInvalidPlaybackPriority;
    CHECK(resolve_playback_type(invalid_priority).reason == PlaybackReason::InvalidPriority);

    const EmitterAsset valid = one_shot_asset();
    PlaybackSystemDescriptor bad_system;
    bad_system.priority = kInvalidPlaybackPriority;
    bad_system.enabled_emitters = {&valid};
    CHECK(resolve_playback_type(valid, PlaybackMode::Auto, &bad_system).reason ==
          PlaybackReason::InvalidPriority);

 // Degenerate inputs resolve deterministically; no endless loop is entered.
    for (u32 attempt = 0; attempt < 4u; ++attempt) {
        CHECK(resolve_playback_type(nan_duration).reason == PlaybackReason::NonFiniteDuration);
    }
}
