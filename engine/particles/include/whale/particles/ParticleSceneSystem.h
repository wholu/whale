#pragma once

#include <map>
#include <vector>

#include "whale/core/Config.h"
#include "whale/particles/ParticleBudget.h"
#include "whale/particles/ParticleComponents.h"
#include "whale/particles/ParticleRender.h"
#include "whale/particles/ParticleSystem.h"
#include "whale/scene/Scene.h"

namespace whale::particles {

// --- Opt-in publish-time playback-resolution rebuild ------------------------
// Process-wide switch, default OFF. When ON, ParticleSceneSystem::set_asset()
// re-derives the asset's in-memory playback-resolution triple from its CURRENT
// fields before storing it, so an in-place edit (including a non-const curve
// keys() write or a reflection-style field write) cannot leave a stale cache.
// With it OFF the v1 stale-cache behaviour stays byte-identical.
struct PublishRebuildStats {
    u64 derives = 0;           // gated publish calls that re-derived the triple
    u64 no_op_rederives = 0;   // re-derived, but the cached triple already matched
    u64 mismatches_healed = 0; // re-derived, and a stale cache was corrected
};

void set_publish_rebuild_enabled(bool enabled) noexcept;
[[nodiscard]] bool publish_rebuild_enabled() noexcept;
[[nodiscard]] PublishRebuildStats publish_rebuild_stats() noexcept;
void reset_publish_rebuild_stats() noexcept;

// Bridges ParticleEmitterComponent/TransformComponent to CPU ParticleSystem
// instances. Entities are iterated in ascending order, so instance creation,
// stepping, and draw submission are deterministic.
//
// The system does not own the asset database: the host registers assets with
// set_asset(). Hot-reloading an asset id restarts existing instances with the
// new description and keeps their seed.
class ParticleSceneSystem {
public:
    ParticleSceneSystem() = default;

    void set_asset(u64 asset_id, EmitterAsset asset);
    void remove_asset(u64 asset_id);

    // Opt-in completion. Off by default; when on, retired OneShot instances
    // are omitted from collect_render_data() and from the render budget.
    void set_playback_completion_enabled(bool enabled);
    [[nodiscard]] bool playback_completion_enabled() const noexcept { return completion_enabled_; }
    [[nodiscard]] bool is_completed(Entity entity) const;
    // Edits the in-memory authored mode and re-resolves matching instances.
    void set_playback_mode(u64 asset_id, PlaybackMode mode);
    [[nodiscard]] bool has_asset(u64 asset_id) const;
    [[nodiscard]] const EmitterAsset* find_asset(u64 asset_id) const;

    // Advances every live emitter by `fixed_dt` using ParticleSystem::advance,
    // so component time_scale and fixed-step determinism are preserved.
    void update(Scene& scene, f32 fixed_dt);

    void restart(Scene& scene, Entity entity);
    void burst(Scene& scene, Entity entity, u32 count);
    void clear();

    [[nodiscard]] const ParticleSystem* instance(Entity entity) const;
    [[nodiscard]] ParticleSystem* instance(Entity entity);
    [[nodiscard]] std::vector<Entity> instance_entities() const;

    // Clears `out`, applies the global render budget, then appends one packet
    // per visible emitter. Emitters are ordered furthest-first for coarse
    // transparent blending; equal distances break on entity id.
    void collect_render_data(Scene& scene, const ParticleRenderContext& context,
                             ParticleRenderPacket& out, ParticleBudgetLimits limits = {}) const;

private:
    struct Entry {
        ParticleSystem system;
        u64 asset_id = 0;
        u64 applied_seed = 0;
        bool asset_applied = false;
        bool seed_applied = false;
        bool applied_playing = true;
        f32 applied_time_scale = 1.0f;
        u32 applied_max_particles = 0;
    };

    void prune(Scene& scene);
    void sync_entity(Scene& scene, Entity entity, const ParticleEmitterComponent& component,
                     const Mat4& world, f32 fixed_dt);

    std::map<Entity, Entry> entries_;
    std::map<u64, EmitterAsset> assets_;
    bool completion_enabled_ = false;
};

} // namespace whale::particles
