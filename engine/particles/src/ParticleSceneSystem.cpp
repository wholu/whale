#include "whale/particles/ParticleSceneSystem.h"

#include "whale/math/Math.h"
#include "whale/scene/View.h"

#include <algorithm>
#include <cmath>

namespace whale::particles {

namespace {

struct PublishRebuildState {
    bool enabled = false;
    PublishRebuildStats stats{};
};

PublishRebuildState& publish_rebuild_state() noexcept {
    static PublishRebuildState state;
    return state;
}

} // namespace

void set_publish_rebuild_enabled(bool enabled) noexcept { publish_rebuild_state().enabled = enabled; }

bool publish_rebuild_enabled() noexcept { return publish_rebuild_state().enabled; }

PublishRebuildStats publish_rebuild_stats() noexcept { return publish_rebuild_state().stats; }

void reset_publish_rebuild_stats() noexcept { publish_rebuild_state().stats = PublishRebuildStats{}; }

// (curve data interfaces rebuild
// their derived LUT on every property edit at one choke point) was read
// Whale
// has no curve LUT/texture, so the derived playback-resolution triple
// (resolved_playback_type / playback_reason / playback_warning) is the
// analogue. The the reference "remove panel-side pre-notify rebuilds" rule maps to making
// set_asset() the single derive point: set_playback_mode() drops its
// pre-refresh while the gate is on. No the reference subsystem is faked.
void ParticleSceneSystem::set_asset(u64 asset_id, EmitterAsset asset) {
    if (publish_rebuild_enabled()) {
        ++publish_rebuild_state().stats.derives;
        const ResolvedPlaybackType previous_type = asset.resolved_playback_type;
        const PlaybackReason previous_reason = asset.playback_reason;
 // Re-derive from the CURRENT fields using the existing resolver. The
 // warning is a pure function of (type, reason), so a matching pair means
 // the cached triple was already fresh: skip re-assignment/warning churn
 // and record a no-op re-derive instead of healing a non-existent miss.
        refresh_playback_resolution(asset);
        if (previous_type == asset.resolved_playback_type &&
            previous_reason == asset.playback_reason) {
            ++publish_rebuild_state().stats.no_op_rederives;
        } else {
            ++publish_rebuild_state().stats.mismatches_healed;
        }
    }
    assets_.insert_or_assign(asset_id, std::move(asset));
 // Hot reload: restart matching instances with the new description. Seeds
 // survive so replays keep the same random stream.
    for (auto& [entity, entry] : entries_) {
        (void)entity;
        if (entry.asset_id != asset_id) {
            continue;
        }
        const auto found = assets_.find(asset_id);
        if (found == assets_.end()) {
            continue;
        }
        entry.system.set_asset(found->second);
        entry.system.set_playback_completion_enabled(completion_enabled_);
        entry.seed_applied = false;
        entry.applied_max_particles = 0u;
    }
}

void ParticleSceneSystem::remove_asset(u64 asset_id) {
    assets_.erase(asset_id);
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.asset_id == asset_id) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

void ParticleSceneSystem::set_playback_completion_enabled(bool enabled) {
    completion_enabled_ = enabled;
    for (auto& [entity, entry] : entries_) {
        (void)entity;
        entry.system.set_playback_completion_enabled(enabled);
    }
}

bool ParticleSceneSystem::is_completed(Entity entity) const {
    const auto found = entries_.find(entity);
    return found != entries_.end() && found->second.system.is_completed();
}

void ParticleSceneSystem::set_playback_mode(u64 asset_id, PlaybackMode mode) {
    const auto found = assets_.find(asset_id);
    if (found == assets_.end()) {
        return;
    }
    EmitterAsset updated = found->second;
    updated.playback_mode = mode;
    if (!publish_rebuild_enabled()) {
 // v1 path: keep the panel-side pre-refresh byte-identical when OFF.
        refresh_playback_resolution(updated);
    }
 // Gate ON: set_asset() is the single derive point, so no pre-refresh here.
 // Reuse the hot-reload path so every matching instance re-resolves.
    set_asset(asset_id, std::move(updated));
}

bool ParticleSceneSystem::has_asset(u64 asset_id) const {
    return assets_.find(asset_id) != assets_.end();
}

const EmitterAsset* ParticleSceneSystem::find_asset(u64 asset_id) const {
    const auto found = assets_.find(asset_id);
    return found == assets_.end() ? nullptr : &found->second;
}

void ParticleSceneSystem::update(Scene& scene, f32 fixed_dt) {
    if (!(fixed_dt > 0.0f) || !std::isfinite(fixed_dt)) {
        return;
    }
    prune(scene);
    scene.transforms().resolve_all();

    for (Entity entity : scene.registry().view<ParticleEmitterComponent, TransformComponent>()) {
        const ParticleEmitterComponent& component = scene.registry().get<ParticleEmitterComponent>(entity);
        const Mat4 world = scene.transforms().world_matrix(entity);
        sync_entity(scene, entity, component, world, fixed_dt);
    }
}

void ParticleSceneSystem::sync_entity(Scene& scene, Entity entity,
                                      const ParticleEmitterComponent& component,
                                      const Mat4& world, f32 fixed_dt) {
    (void)scene;
    const auto asset = assets_.find(component.asset_id);
    if (asset == assets_.end()) {
        entries_.erase(entity);
        return;
    }

    Entry& entry = entries_[entity];
    if (!entry.asset_applied || entry.asset_id != component.asset_id) {
        entry.system.set_asset(asset->second);
        entry.system.set_playback_completion_enabled(completion_enabled_);
        entry.asset_id = component.asset_id;
        entry.asset_applied = true;
 // A new asset restarts the emitter; re-apply the seed afterwards so the
 // component's chosen seed (any u64, including the all-ones sentinel)
 // still drives the new stream.
        entry.seed_applied = false;
        entry.applied_max_particles = 0u;
    }

    if (!entry.seed_applied || entry.applied_seed != component.seed) {
        entry.system.set_seed(component.seed);
        entry.applied_seed = component.seed;
        entry.seed_applied = true;
    }
    if (entry.applied_playing != component.playing) {
        entry.system.set_playing(component.playing);
        entry.applied_playing = component.playing;
    }
    if (entry.applied_time_scale != component.time_scale) {
        entry.system.set_time_scale(component.time_scale);
        entry.applied_time_scale = component.time_scale;
    }
    if (entry.applied_max_particles != component.max_particles_override) {
        entry.system.set_max_particles_override(component.max_particles_override);
        entry.applied_max_particles = component.max_particles_override;
    }

    entry.system.set_transform(world);
    entry.system.advance(fixed_dt);
}

void ParticleSceneSystem::prune(Scene& scene) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        const Entity entity = it->first;
        if (!scene.registry().valid(entity) ||
            !scene.registry().has<ParticleEmitterComponent>(entity) ||
            !scene.registry().has<TransformComponent>(entity)) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

void ParticleSceneSystem::restart(Scene& scene, Entity entity) {
    (void)scene;
    const auto found = entries_.find(entity);
    if (found != entries_.end()) {
        found->second.system.restart(true);
    }
}

void ParticleSceneSystem::burst(Scene& scene, Entity entity, u32 count) {
    (void)scene;
    const auto found = entries_.find(entity);
    if (found != entries_.end()) {
        found->second.system.burst(count);
    }
}

void ParticleSceneSystem::clear() {
    entries_.clear();
    assets_.clear();
}

const ParticleSystem* ParticleSceneSystem::instance(Entity entity) const {
    const auto found = entries_.find(entity);
    return found == entries_.end() ? nullptr : &found->second.system;
}

ParticleSystem* ParticleSceneSystem::instance(Entity entity) {
    const auto found = entries_.find(entity);
    return found == entries_.end() ? nullptr : &found->second.system;
}

std::vector<Entity> ParticleSceneSystem::instance_entities() const {
    std::vector<Entity> entities;
    entities.reserve(entries_.size());
    for (const auto& [entity, entry] : entries_) {
        (void)entry;
        entities.push_back(entity);
    }
    return entities;
}

void ParticleSceneSystem::collect_render_data(Scene& scene, const ParticleRenderContext& context,
                                              ParticleRenderPacket& out,
                                              ParticleBudgetLimits limits) const {
    out.clear();

    struct Candidate {
        Entity entity = kInvalidEntity;
        f32 distance_squared = 0.0f;
        const Entry* entry = nullptr;
        u32 priority = 0;
        u32 allocation = 0;
    };

    std::vector<Candidate> candidates;
    candidates.reserve(entries_.size());
    for (const auto& [entity, entry] : entries_) {
        if (!scene.registry().valid(entity)) {
            continue;
        }
        if (!scene.registry().has<TransformComponent>(entity)) {
            continue;
        }
        const ParticleEmitterComponent* component =
            scene.registry().try_get<ParticleEmitterComponent>(entity);
        if (component == nullptr) {
            continue;
        }
 // Opt-in completion: a finished OneShot is retired from rendering and
 // from budget accounting. With the flag off, is_completed() is always
 // false and this branch is inert (byte-for-byte parity).
        if (entry.system.is_completed()) {
            continue;
        }
        const AABB& bounds = entry.system.bounds();
        const f32 distance_squared =
            entry.system.bounds_valid()
                ? length_squared(bounds.center() - context.camera_position)
                : 0.0f;
        const u32 priority = component->priority != 0u ? component->priority
                                                      : entry.system.asset().priority;
        candidates.push_back(Candidate{entity, distance_squared, &entry, priority, 0u});
    }

    std::vector<ParticleBudgetRequest> requests;
    requests.reserve(candidates.size());
    for (const Candidate& candidate : candidates) {
        ParticleBudgetRequest request;
        request.requested = static_cast<u32>(candidate.entry->system.active_count());
        request.minimum = 0u;
        request.priority = candidate.priority;
        request.max_per_emitter = 0u;
        requests.push_back(request);
    }
    const std::vector<u32> allocations = ParticleBudget(limits).allocate(requests);
    for (usize index = 0; index < candidates.size(); ++index) {
        candidates[index].allocation = allocations[index];
    }

 // Coarse transparent ordering across emitters: furthest first. Within an
 // emitter the asset's own sort mode already ordered particles. Entity id
 // breaks ties so equal distances stay deterministic.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) {
                         if (a.distance_squared != b.distance_squared) {
                             return a.distance_squared > b.distance_squared;
                         }
                         return a.entity < b.entity;
                     });

    for (const Candidate& candidate : candidates) {
        if (candidate.allocation == 0u) {
            out.source_particles += static_cast<u32>(candidate.entry->system.active_count());
            out.budget_dropped += static_cast<u32>(candidate.entry->system.active_count());
            continue;
        }
        ParticleRenderContext local_context = context;
        local_context.budget = candidate.allocation;
        ParticleRenderPacket packet;
        build_particle_render_data(candidate.entry->system.particles(),
                                   candidate.entry->system.asset(), local_context, packet);
        append_particle_render_packet(out, std::move(packet));
    }
}

} // namespace whale::particles
