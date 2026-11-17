#pragma once

#include "whale/physics/DestructionSystem.h"

namespace whale {

// ECS view of a pre-fractured rigid body. The component is authored data plus
// runtime mirrors; it never owns Jolt state directly. DestructionSyncSystem
// creates the runtime wrapper once the RigidBodyComponent has a live body.
//
// Gameplay can either set `pending_damage` / `pending_impulse` and let the
// system drain them after physics, or call DestructionSystem directly using
// `destructible`. Runtime fields are reset on load.
struct DestructibleComponent {
    // Content hash returned by DestructionSystem::register_asset().
    u64 asset_hash = 0;

    f32 health = 100.0f;
    f32 max_health = 100.0f;

    // Minimum impulse magnitude that causes damage, and damage per N*s above it.
    f32 impact_threshold = 0.0f;
    f32 damage_per_impulse = 1.0f;

    // Separation speed added to inherited velocity per chunk.
    f32 break_impulse = 2.0f;

    u32 max_live_debris = 64;
    f32 debris_lifetime = 10.0f;
    f32 eviction_distance = 100.0f;
    physics::DebrisEvictionPolicy eviction_policy = physics::DebrisEvictionPolicy::OldestFirst;
    bool inherit_velocity = true;
    bool evict_when_asleep = true;
    bool allow_secondary_fracture = true;
    f32 chunk_health_per_kg = 40.0f;
    bool enabled = true;

    // ---- Runtime state (not serialized) ---------------------------------
    physics::DestructibleHandle destructible{};
    f32 pending_damage = 0.0f;
    Vec3 pending_impulse{};
    Vec3 pending_impact_point{};
    bool request_break = false;
    bool broken = false;
    u32 debris_count = 0;
    f32 live_debris_mass = 0.0f;
};

} // namespace whale
