#pragma once

#include "whale/core/Config.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/Scene.h"

namespace whale {

class NavigationSystem;

// Runs every fixed step after navigation and physics. It reads the post-step
// transform and writes the next navigation target, so a MoveTo issued by the
// tree takes effect on the following navigation update (one fixed-step
// latency).
//
// The system only uses public scene/navigation/physics APIs:
//   * request_move sets NavAgentComponent::target when the agent has one;
//   * cancel_move clears it;
//   * play_animation records BehaviorTreeComponent::requested_animation;
//   * visibility uses PhysicsWorld::raycast when a world is bound.
class BehaviorTreeSystem {
public:
    BehaviorTreeSystem() = default;
    explicit BehaviorTreeSystem(physics::PhysicsWorld* world) : world_(world) {}

    void set_navigation_system(const NavigationSystem* navigation) noexcept {
        navigation_ = navigation;
    }
    [[nodiscard]] const NavigationSystem* navigation_system() const noexcept { return navigation_; }

    void set_physics_world(physics::PhysicsWorld* world) noexcept { world_ = world; }
    [[nodiscard]] physics::PhysicsWorld* physics_world() const noexcept { return world_; }

    void update(Scene& scene, f32 fixed_dt);

    [[nodiscard]] u32 last_agent_count() const noexcept { return last_agent_count_; }

private:
    const NavigationSystem* navigation_ = nullptr;
    physics::PhysicsWorld* world_ = nullptr;
    u32 last_agent_count_ = 0;
};

} // namespace whale
