#pragma once

#include "whale/core/Config.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/Scene.h"
#include "whale/scene/systems/AnimationSystem.h"
#include "whale/scene/systems/DestructionSyncSystem.h"
#include "whale/scene/systems/NavigationSystem.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"

#include <functional>
#include <utility>

namespace whale {

class BehaviorTreeSystem;

struct SimulationConfig {
    f32 fixed_dt = 1.0f / 60.0f;
    u32 max_substeps = 4;
};

// Optional net/gameplay seam around the character update. The server applies
// client commands in before_characters; both authority and prediction capture
// CharacterState in after_characters, so they execute the same character math.
// Hooks run inside the fixed step, on the simulation thread.
struct StepHooks {
    std::function<void(Scene&, f32)> before_characters{};
    std::function<void(Scene&, f32)> after_characters{};
};

// Fixed-timestep accumulator. Physics never sees a variable frame delta.
//
// Tick order per substep:
//   navigation.update -> animation.update -> sync_in -> flush creates
//   -> character updates -> PhysicsSystem::Update -> sync_out -> flush destroys
class SimulationLoop {
public:
    SimulationLoop(physics::PhysicsWorld& world, PhysicsSyncSystem& sync, const SimulationConfig& config = {});

    SimulationLoop(const SimulationLoop&) = delete;
    SimulationLoop& operator=(const SimulationLoop&) = delete;

    void tick(f32 frame_dt, Scene& scene);

    // Optional: when set, animation runs at the start of every fixed step,
    // before physics consumes character velocity and before render extraction.
    void set_animation_system(AnimationSystem* animation) noexcept { animation_ = animation; }
    [[nodiscard]] AnimationSystem* animation_system() const noexcept { return animation_; }

    // Optional: navigation runs before animation and physics, writing desired
    // velocities or transforms for the current fixed step.
    void set_navigation_system(NavigationSystem* navigation) noexcept { navigation_ = navigation; }
    [[nodiscard]] NavigationSystem* navigation_system() const noexcept { return navigation_; }

    // Optional: behavior trees run after physics has written post-step
    // transforms. A MoveTo target therefore reaches NavigationSystem on the
    // next fixed step.
    void set_behavior_tree_system(BehaviorTreeSystem* system) noexcept { behavior_tree_ = system; }
    [[nodiscard]] BehaviorTreeSystem* behavior_tree_system() const noexcept { return behavior_tree_; }

    // Optional: destruction maintenance runs after the physics step and after
    // stale bodies are flushed, so break requests see this step's contacts.
    void set_destruction_system(DestructionSyncSystem* destruction) noexcept {
        destruction_ = destruction;
    }
    [[nodiscard]] DestructionSyncSystem* destruction_system() const noexcept {
        return destruction_;
    }

    // Installed once by the net session. Empty hooks are skipped.
    void set_step_hooks(StepHooks hooks) noexcept { step_hooks_ = std::move(hooks); }
    [[nodiscard]] const StepHooks& step_hooks() const noexcept { return step_hooks_; }

    void pause() noexcept { paused_ = true; }
    void resume() noexcept { paused_ = false; }
    void request_single_step() noexcept { step_once_ = true; }

    [[nodiscard]] bool paused() const noexcept { return paused_; }
    [[nodiscard]] f32 alpha() const noexcept {
        return fixed_dt_ > 0.0f ? accumulator_ / fixed_dt_ : 0.0f;
    }
    [[nodiscard]] f32 accumulator() const noexcept { return accumulator_; }
    [[nodiscard]] f32 fixed_dt() const noexcept { return fixed_dt_; }
    [[nodiscard]] u32 max_substeps() const noexcept { return max_substeps_; }
    [[nodiscard]] u64 substep_count() const noexcept { return substep_count_; }
    [[nodiscard]] u64 dropped_frame_count() const noexcept { return dropped_frames_; }

    void set_fixed_dt(f32 fixed_dt);
    void set_max_substeps(u32 max_substeps) { max_substeps_ = max_substeps == 0 ? 1 : max_substeps; }
    void reset_accumulator() noexcept { accumulator_ = 0.0f; }

private:
    void simulate(Scene& scene);

    physics::PhysicsWorld& world_;
    PhysicsSyncSystem& sync_;
    AnimationSystem* animation_ = nullptr;
    NavigationSystem* navigation_ = nullptr;
    BehaviorTreeSystem* behavior_tree_ = nullptr;
    DestructionSyncSystem* destruction_ = nullptr;
    StepHooks step_hooks_{};
    f32 fixed_dt_ = 1.0f / 60.0f;
    f32 accumulator_ = 0.0f;
    u32 max_substeps_ = 4;
    bool paused_ = false;
    bool step_once_ = false;
    bool dropped_logged_ = false;
    u64 substep_count_ = 0;
    u64 dropped_frames_ = 0;
};

} // namespace whale
