#pragma once

// Mid-flight physics body snapshot. SaveGame is a progress document, not a
// simulator snapshot; this is the body-state piece of a future full simulator
// snapshot. It captures every live body keyed by its stable user_data so a
// snapshot can be restored into a freshly built world (handles are not stable
// across a scene rebuild, user_data is).
//
// Bodies and joint runtime state are captured. Solver-internal caches and
// constraint impulses (reported by JointState but not settable) remain owned by
// the physics implementation and are not restored.

#include "whale/physics/PhysicsWorld.h"

#include <algorithm>
#include <span>
#include <vector>

namespace whale::physics {

struct BodySnapshot {
    u64 user_data = 0;
    BodyState state{};
};

struct JointSnapshot {
    u64 user_data = 0;
    JointState state{};
};

struct PhysicsSnapshot {
    std::vector<BodySnapshot> bodies;
    std::vector<JointSnapshot> joints;

    // Captures all currently live bodies, ordered by user_data for determinism.
    [[nodiscard]] static PhysicsSnapshot capture(const PhysicsWorld& world) {
        PhysicsSnapshot result;
        const u32 count = world.body_count();
        result.bodies.reserve(count);
        for (u32 slot = 0; slot < count; ++slot) {
            const BodyHandle handle = world.body_handle_at(slot);
            if (!handle.valid() || !world.body_alive(handle)) {
                continue;
            }
            result.bodies.push_back(BodySnapshot{world.body_user_data(handle), world.get_body_state(handle)});
        }
        std::sort(result.bodies.begin(), result.bodies.end(),
                  [](const BodySnapshot& a, const BodySnapshot& b) { return a.user_data < b.user_data; });

        const u32 joint_count = world.joint_count();
        result.joints.reserve(joint_count);
        for (u32 slot = 0; slot < joint_count; ++slot) {
            const JointHandle handle = world.joint_handle_at(slot);
            if (!handle.valid() || !world.joint_alive(handle)) {
                continue;
            }
            result.joints.push_back(JointSnapshot{world.joint_user_data(handle),
                                                  world.get_joint_state(handle)});
        }
        std::sort(result.joints.begin(), result.joints.end(),
                  [](const JointSnapshot& a, const JointSnapshot& b) { return a.user_data < b.user_data; });
        return result;
    }

    // Restores the captured transform, velocities and activation for every
    // snapshot body still present in `world`. Returns the number restored.
    // Bodies missing from the current world are skipped, never recreated.
    u32 restore(PhysicsWorld& world) const {
        u32 restored = 0;
        const u32 count = world.body_count();
        for (const BodySnapshot& record : bodies) {
            for (u32 slot = 0; slot < count; ++slot) {
                const BodyHandle handle = world.body_handle_at(slot);
                if (!handle.valid() || !world.body_alive(handle) ||
                    world.body_user_data(handle) != record.user_data) {
                    continue;
                }
                world.set_body_position(handle, record.state.position, record.state.rotation, true);
                world.set_body_linear_velocity(handle, record.state.linear_velocity);
                world.set_body_angular_velocity(handle, record.state.angular_velocity);
                world.set_body_motion_type(handle, record.state.motion);
                if (record.state.active) {
                    world.activate_body(handle);
                } else {
                    world.deactivate_body(handle);
                }
                ++restored;
                break;
            }
        }
        // Joints: restore the settable runtime flag (enabled). Broken state and
        // constraint impulses are reported but have no public setter, so they
        // are captured for auditing only.
        const u32 joint_count = world.joint_count();
        for (const JointSnapshot& record : joints) {
            for (u32 slot = 0; slot < joint_count; ++slot) {
                const JointHandle handle = world.joint_handle_at(slot);
                if (!handle.valid() || !world.joint_alive(handle) ||
                    world.joint_user_data(handle) != record.user_data) {
                    continue;
                }
                world.set_joint_enabled(handle, record.state.enabled);
                break;
            }
        }
        return restored;
    }

    [[nodiscard]] bool empty() const noexcept { return bodies.empty() && joints.empty(); }
    [[nodiscard]] u32 joint_count() const noexcept { return static_cast<u32>(joints.size()); }
};

} // namespace whale::physics
