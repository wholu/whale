#include "whale/scene/SimulationLoop.h"

#include "whale/core/Log.h"
#include "whale/scene/systems/BehaviorTreeSystem.h"

#include <cmath>

namespace whale {

namespace {
constexpr f32 kMaxFrameDelta = 0.25f;
}

SimulationLoop::SimulationLoop(physics::PhysicsWorld& world, PhysicsSyncSystem& sync,
                               const SimulationConfig& config)
    : world_(world),
      sync_(sync),
      fixed_dt_(config.fixed_dt > 0.0f ? config.fixed_dt : 1.0f / 60.0f),
      max_substeps_(config.max_substeps == 0 ? 1 : config.max_substeps) {}

void SimulationLoop::set_fixed_dt(f32 fixed_dt) {
    if (fixed_dt <= 0.0f) {
        return;
    }
    fixed_dt_ = fixed_dt;
    accumulator_ = 0.0f;
}

void SimulationLoop::simulate(Scene& scene) {
    // Navigation writes desired velocity for characters and kinematic bodies
    // before anything else consumes it. It never touches the renderer.
    if (navigation_ != nullptr) {
        navigation_->update(scene, fixed_dt_);
    }

    // Animation is conceptually PrePhysics: pose, state, IK, and root motion
    // are ready before sync_in, and character root motion becomes desired
    // velocity rather than a transform write after Jolt.
    if (animation_ != nullptr) {
        animation_->update(scene, fixed_dt_);
    }
    sync_.sync_in(scene, fixed_dt_);
    world_.flush_before_step();
    if (step_hooks_.before_characters) {
        step_hooks_.before_characters(scene, fixed_dt_);
    }
    world_.update_characters(fixed_dt_);
    if (step_hooks_.after_characters) {
        step_hooks_.after_characters(scene, fixed_dt_);
    }
    world_.update(fixed_dt_);
    sync_.sync_out(scene);
    world_.flush_after_step();
    // Destruction runs post-physics: break requests are accumulated during
    // gameplay or contacts, then the intact body is removed and chunk bodies
    // are queued for the next flush.
    if (destruction_ != nullptr) {
        destruction_->update(scene, fixed_dt_);
    }

    // Behavior trees observe the post-physics transform and request the next
    // navigation target. Running them here keeps gameplay out of the physics
    // step and gives EQS/visibility checks a coherent world.
    if (behavior_tree_ != nullptr) {
        behavior_tree_->update(scene, fixed_dt_);
    }
    ++substep_count_;
}

void SimulationLoop::tick(f32 frame_dt, Scene& scene) {
    f32 delta = frame_dt;
    if (!std::isfinite(delta) || delta < 0.0f) {
        delta = 0.0f;
    }
    if (delta > kMaxFrameDelta) {
        delta = kMaxFrameDelta;
    }

    if (paused_) {
        if (step_once_) {
            step_once_ = false;
            simulate(scene);
        }
        return;
    }

    accumulator_ += delta;

    u32 substeps = 0;
    while (accumulator_ >= fixed_dt_ && substeps < max_substeps_) {
        simulate(scene);
        accumulator_ -= fixed_dt_;
        ++substeps;
    }

    if (accumulator_ >= fixed_dt_) {
        if (!dropped_logged_) {
            WHALE_LOG_WARN("scene.simulation",
                         "dropped simulation time (frame {:.3f}s, max {} substeps); clamping",
                         delta, max_substeps_);
            dropped_logged_ = true;
        }
        accumulator_ = 0.0f;
        ++dropped_frames_;
    } else {
        dropped_logged_ = false;
    }

    if (accumulator_ < 0.0f) {
        accumulator_ = 0.0f;
    }
}

} // namespace whale
