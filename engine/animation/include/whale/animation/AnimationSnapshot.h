#pragma once

// Mid-flight animation state for the simulator snapshot. Captures the clocks a
// Player and StateMachineRuntime advance every tick; the resulting Pose is a
// pure function of the clip, time and skeleton, so it is not stored.
//
// A cross-fade in progress is collapsed to the incoming clip at its current
// time (play_at with zero fade), which is the deterministic resume point.

#include "whale/animation/Player.h"
#include "whale/animation/StateMachine.h"

namespace whale::anim {

struct AnimationSnapshot {
    u16 clip = kInvalidClip;
    f32 clip_time = 0.0f;
    f32 speed = 1.0f;
    f32 time_scale = 1.0f;
    bool paused = false;
    bool has_state_machine = false;
    u16 state = 0;
    f32 state_elapsed = 0.0f;
    bool state_initialized = false;

    [[nodiscard]] static AnimationSnapshot capture(const Player& player,
                                                   const StateMachineRuntime* runtime = nullptr) {
        AnimationSnapshot result;
        result.clip = player.current_clip();
        result.clip_time = player.current_time();
        result.speed = player.speed();
        result.time_scale = player.time_scale();
        result.paused = player.paused();
        result.has_state_machine = runtime != nullptr;
        if (runtime != nullptr) {
            result.state = runtime->current;
            result.state_elapsed = runtime->elapsed;
            result.state_initialized = runtime->initialized;
        }
        return result;
    }

    // Restores into a Player bound to the same clips. Returns false when the
    // captured clip is invalid, which leaves the player untouched.
    [[nodiscard]] bool restore(Player& player, StateMachineRuntime* runtime = nullptr) const {
        if (clip == kInvalidClip) {
            return false;
        }
        player.play_at(clip, clip_time, 0.0f);
        player.set_speed(speed);
        player.set_time_scale(time_scale);
        player.set_paused(paused);
        if (runtime != nullptr && has_state_machine) {
            runtime->current = state;
            runtime->elapsed = state_elapsed;
            runtime->initialized = state_initialized;
        }
        return true;
    }
};

} // namespace whale::anim
