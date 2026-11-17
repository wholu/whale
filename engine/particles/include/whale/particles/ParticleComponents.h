#pragma once

#include "whale/core/Config.h"
#include "whale/scene/ComponentRegistry.h"

namespace whale {

// Per-entity particle emitter instance. The appearance and simulation
// parameters live in an EmitterAsset resolved by asset_id; this component only
// stores instance state so scene files stay small and assets can be hot
// reloaded.
struct ParticleEmitterComponent {
    u64 asset_id = 0;
    u64 seed = 1;
    bool playing = true;
    f32 time_scale = 1.0f;
    // Used by the global render budget; a non-zero value overrides the asset
    // priority.
    u32 priority = 0;
    // 0 uses the asset's max_particles. Values above it are clamped.
    u32 max_particles_override = 0;

    bool operator==(const ParticleEmitterComponent&) const = default;
};

// Registers ParticleEmitterComponent in a ComponentRegistry. Scene's built-in
// registration intentionally does not depend on this module, so hosts call this
// once after constructing a Scene (and before saving/loading a scene that
// contains emitters).
void register_particle_components(ComponentRegistry& registry);

} // namespace whale
