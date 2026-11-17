#pragma once

#include "whale/core/Config.h"
#include "whale/navigation/NavAgent.h"
#include "whale/navigation/NavMeshTypes.h"

namespace whale {

// Marks a scene entity as the owner of a navmesh asset id. The mesh itself is
// owned by NavigationSystem; M19 has no asset registry, so games set the mesh
// on the system directly and keep the id for future cooked-asset lookup.
struct NavMeshComponent {
    u64 asset_id = 0;
    bool active = true;
};

// Per-entity path-following request. Authored fields are serialized; the
// NavAgent controller and desired velocity are runtime state reset on load.
// The system drives CharacterComponent::desired_velocity when present, a
// dynamic RigidBodyComponent when a PhysicsWorld is bound, and otherwise
// integrates the local transform directly.
struct NavAgentComponent {
    f32 radius = 0.4f;
    f32 height = 1.8f;
    f32 speed = 3.0f;
    f32 acceleration = 12.0f;
    f32 target_tolerance = 0.2f;

    u32 max_path_nodes = 512;
    f32 max_path_length = 0.0f;

    // Query filter for this agent. Off-mesh links default to the jump flag, so
    // excluding it keeps an agent on ground polygons.
    u16 path_include_flags = navigation::kNavAllFlags;
    u16 path_exclude_flags = 0;

    Vec3 target{};
    bool has_target = false;
    bool enabled = true;

    // Runtime state.
    Vec3 desired_velocity{};
    navigation::AgentStatus status = navigation::AgentStatus::Idle;
    navigation::NavAgent agent;
    Vec3 path_target{};
    u32 path_generation = 0;
};

} // namespace whale
