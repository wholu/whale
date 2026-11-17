#pragma once

#include "whale/physics/DestructionSystem.h"
#include "whale/scene/Scene.h"

namespace whale {

// Bridges DestructibleComponent to the physics DestructionSystem. Runs after
// the fixed physics step (sync_out + flush_after_step):
//
//   1. creates a runtime destructible once the intact body is live;
//   2. drains pending damage/impulse/break requests;
//   3. ages debris, applies budgets and fade events;
//   4. mirrors health/broken/debris counts back into the component;
//   5. removes wrappers whose entity disappeared.
//
// Debris bodies stay outside the ECS; PhysicsSyncSystem recognizes their
// tagged user data and leaves them alone.
class DestructionSyncSystem {
public:
    explicit DestructionSyncSystem(physics::DestructionSystem& destruction)
        : destruction_(destruction) {}

    DestructionSyncSystem(const DestructionSyncSystem&) = delete;
    DestructionSyncSystem& operator=(const DestructionSyncSystem&) = delete;

    void update(Scene& scene, f32 fixed_dt);

    // Debris distance eviction is measured from this point (usually the
    // camera/player). Defaults to the world origin.
    void set_focus(const Vec3& focus) noexcept { focus_ = focus; }
    [[nodiscard]] const Vec3& focus() const noexcept { return focus_; }

    [[nodiscard]] physics::DestructionSystem& destruction() noexcept { return destruction_; }
    [[nodiscard]] const physics::DestructionSystem& destruction() const noexcept {
        return destruction_;
    }

private:
    physics::DestructionSystem& destruction_;
    Vec3 focus_{};
};

} // namespace whale
