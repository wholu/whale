#pragma once

#include "whale/navigation/NavMesh.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/Scene.h"

namespace whale {

struct NavDebugDrawOptions {
    bool paths = true;
    bool targets = true;
    bool navmesh_edges = false;
};

// Bridges navigation::NavMesh/NavAgent to the ECS. Runs before the animation
// and physics stages of SimulationLoop so character input is ready before
// sync_in() and the physics step.
//
// The system owns one navmesh. Agents are created implicitly by adding a
// NavAgentComponent; their path is rebuilt when the target changes or when a
// new navmesh is installed.
class NavigationSystem {
public:
    NavigationSystem() = default;
    explicit NavigationSystem(physics::PhysicsWorld* world) : world_(world) {}

    void set_physics_world(physics::PhysicsWorld* world) noexcept { world_ = world; }

    void set_navmesh(navigation::NavMesh mesh);
    void clear_navmesh();
    [[nodiscard]] bool has_navmesh() const noexcept { return has_navmesh_; }
    [[nodiscard]] const navigation::NavMesh* navmesh() const noexcept {
        return has_navmesh_ ? &navmesh_ : nullptr;
    }

    void update(Scene& scene, f32 fixed_dt);

    // Fills a neutral line list; no renderer or RHI type is involved.
    void debug_draw(const Scene& scene, physics::DebugLineList& out_lines,
                    const NavDebugDrawOptions& options = {}) const;

private:
    navigation::NavMesh navmesh_;
    bool has_navmesh_ = false;
    u32 generation_ = 1;
    physics::PhysicsWorld* world_ = nullptr;
};

} // namespace whale
