#pragma once

// Full mid-flight simulator snapshot: the aggregate that composes the per-subsystem
// snapshots (physics bodies + joints, animation clocks, navigation state and the
// deterministic RNG stream) into one capturable / restorable document.
//
// SaveGame is a progress document (tick, transform, seed, content id) and a replay
// tape is an intent stream; neither resumes a simulation already in motion. The
// individual pieces already exist (PhysicsSnapshot, AnimationSnapshot, NavAgentState,
// DeterministicRng::snapshot) but a caller previously had to capture and restore
// each one by hand, easy to get wrong or forget. This header is the single aggregate.
//
// Every subsystem is opt-in via a nullable pointer. A snapshot taken without a
// subsystem marks it absent, so restoring into a context that does have it leaves
// that subsystem untouched. capture()/restore() never allocate beyond what the
// contained snapshots already own.

#include "whale/animation/AnimationSnapshot.h"
#include "whale/core/DeterministicRng.h"
#include "whale/navigation/NavAgent.h"
#include "whale/physics/PhysicsSnapshot.h"

namespace whale::game {

struct SimulatorSnapshot {
    physics::PhysicsSnapshot physics{};
    bool has_physics = false;

    anim::AnimationSnapshot animation{};
    bool has_animation = false;

    navigation::NavAgentState navigation{};
    bool has_navigation = false;

    u64 rng_state = 0;
    bool has_rng = false;

    // Captures whichever subsystems are supplied. A null pointer leaves the
    // corresponding `has_*` flag false, so an absent subsystem is not restored.
    [[nodiscard]] static SimulatorSnapshot capture(const physics::PhysicsWorld* world,
                                                   const anim::Player* player,
                                                   const anim::StateMachineRuntime* runtime,
                                                   const navigation::NavAgent* agent,
                                                   const DeterministicRng* rng) {
        SimulatorSnapshot result;
        if (world != nullptr) {
            result.physics = physics::PhysicsSnapshot::capture(*world);
            result.has_physics = true;
        }
        if (player != nullptr) {
            result.animation = anim::AnimationSnapshot::capture(*player, runtime);
            result.has_animation = true;
        }
        if (agent != nullptr) {
            result.navigation = agent->snapshot();
            result.has_navigation = true;
        }
        if (rng != nullptr) {
            result.rng_state = rng->snapshot();
            result.has_rng = true;
        }
        return result;
    }

    // Restores whichever subsystems are both present in the snapshot and
    // supplied by the caller. Returns the number of subsystems restored (0..4),
    // which makes it easy for a caller to assert a complete rewind in tests.
    u32 restore(physics::PhysicsWorld* world, anim::Player* player,
                anim::StateMachineRuntime* runtime, navigation::NavAgent* agent,
                DeterministicRng* rng) const {
        u32 restored = 0;
        if (has_physics && world != nullptr) {
            physics.restore(*world);
            ++restored;
        }
        if (has_animation && player != nullptr) {
            if (animation.restore(*player, runtime)) {
                ++restored;
            }
        }
        if (has_navigation && agent != nullptr) {
            agent->restore(navigation);
            ++restored;
        }
        if (has_rng && rng != nullptr) {
            rng->restore(rng_state);
            ++restored;
        }
        return restored;
    }

    [[nodiscard]] bool empty() const noexcept {
        return !has_physics && !has_animation && !has_navigation && !has_rng;
    }

    [[nodiscard]] u32 subsystem_count() const noexcept {
        return (has_physics ? 1u : 0u) + (has_animation ? 1u : 0u) +
               (has_navigation ? 1u : 0u) + (has_rng ? 1u : 0u);
    }
};

} // namespace whale::game
