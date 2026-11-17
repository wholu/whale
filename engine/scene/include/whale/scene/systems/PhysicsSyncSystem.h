#pragma once

#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Scene.h"

namespace whale {

// Copies gameplay state into Jolt before a fixed step and writes simulated
// transforms back afterwards. Root entities only in M9.
//
// Bodies are created on the first sync_in() that observes the component and
// then reused. Destroying an entity does not destroy its body immediately:
// sync_out() notices the stale entity and queues destruction at the next step
// boundary, which keeps Jolt mutation out of gameplay callbacks.
class PhysicsSyncSystem {
public:
    explicit PhysicsSyncSystem(physics::PhysicsWorld& world) : world_(world) {}

    PhysicsSyncSystem(const PhysicsSyncSystem&) = delete;
    PhysicsSyncSystem& operator=(const PhysicsSyncSystem&) = delete;

    void sync_in(Scene& scene, f32 fixed_dt);
    void sync_out(Scene& scene);

    [[nodiscard]] physics::PhysicsWorld& world() noexcept { return world_; }

private:
    physics::PhysicsWorld& world_;
};

} // namespace whale
