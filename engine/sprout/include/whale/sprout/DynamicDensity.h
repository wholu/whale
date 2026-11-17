#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Rng.h"

#include <cmath>

namespace whale::sprout {

// Camera-motion density thinning for scattered instances, mirroring the reference's
// GridSampleGrass dynamic density (Engine/Plugins/Experimental/GridSampleGrass,
// GridSampleGrassSceneProxy.cpp `UpdateDynamicDensityScale`).
//
// The problem the port answers: a submission rate driven by the *instantaneous*
// camera speed both thins the grass too eagerly for a short burst of motion and
// restores it too late once the camera slows, and a teleport or cut inherits the
// thinning of the previous shot, so the grass visibly pops. Whale's scattering
// writes scene entities per instance, so the same thinning applies there.
//
// This header is graphics-independent and deterministic: the same (origin, dt,
// cut) sequence gives the same scale on every host.

struct DynamicDensityTuning {
 // Speed (metres per second) below which the density stays full.
    f32 start_speed = 0.0f;
 // Speed at which the density reaches `min_scale`. Must exceed `start_speed`.
    f32 full_speed = 0.0f;
 // Floor the scale may fall to, in [0, 1].
    f32 min_scale = 0.0f;
 // Time constant of the exponential speed smoothing, in seconds.
    f32 speed_smoothing_seconds = 0.0f;
 // Seconds the density takes to reach the minimum at full speed (constant rate).
    f32 ramp_down_seconds = 0.0f;
 // Seconds the density takes to return to full, when the camera does not
 // accelerate the recovery (see the recovery rule below).
    f32 ramp_up_seconds = 0.0f;
 // An instantaneous speed above `teleport_speed_factor * full_speed` is a
 // teleport rather than motion: the frame's answer is full density and the
 // smoothed speed is cleared, so a jump cannot thin anything.
    f32 teleport_speed_factor = 4.0f;

 // All fields must be present and self-consistent for the feature to run.
 // Anything else leaves the scale at 1, which is the byte-identical default.
    [[nodiscard]] bool enabled() const noexcept {
        if (!std::isfinite(start_speed) || !std::isfinite(full_speed) ||
            !std::isfinite(min_scale) || !std::isfinite(speed_smoothing_seconds) ||
            !std::isfinite(ramp_down_seconds) || !std::isfinite(ramp_up_seconds) ||
            !std::isfinite(teleport_speed_factor)) {
            return false;
        }
        if (start_speed < 0.0f || full_speed <= start_speed || min_scale < 0.0f ||
            min_scale > 1.0f || speed_smoothing_seconds <= 0.0f || ramp_down_seconds <= 0.0f ||
            ramp_up_seconds <= 0.0f) {
            return false;
        }
        return teleport_speed_factor >= 1.0f;
    }
};

// Moves `current` toward `target` by at most `speed * dt`, in the direction of
// the target. Re-derived in Whale style from the reference's FMath::InterpConstantTo, whose
// step is compared by magnitude so a decreasing value ramps down at the same
// constant rate it ramps up.
[[nodiscard]] inline f32 interp_constant_to(f32 current, f32 target, f32 dt, f32 speed) {
    const f32 distance = target - current;
    if (distance * distance < 1.0e-12f) {
        return target;
    }
    if (!(speed > 0.0f) || !std::isfinite(speed)) {
        return target;
    }
    const f32 step = speed * dt;
    if (step * step >= distance * distance) {
        return target;
    }
    return current + (distance < 0.0f ? -step : step);
}

// The density a given (smoothed) speed selects, in [min_scale, 1]. The range
// guards the division the same way the reference does: with `full_speed == start_speed`
// the answer is a step at the start speed rather than a division by zero.
[[nodiscard]] inline f32 density_for_speed(const DynamicDensityTuning& tuning, f32 speed) {
    const f32 range = tuning.full_speed - tuning.start_speed;
    f32 alpha = 0.0f;
    if (range > 0.0f) {
        alpha = std::clamp((speed - tuning.start_speed) / range, 0.0f, 1.0f);
    } else {
        alpha = speed > tuning.start_speed ? 1.0f : 0.0f;
    }
    return tuning.min_scale + (1.0f - tuning.min_scale) * (1.0f - alpha);
}

// A stable per-instance position in [0, 1), derived only from the instance's own
// seed and mesh. A thinning scale keeps an instance when its position is below
// the scale, so the same instance is kept or dropped for the same scale on every
// frame and every host: two frames at the same scale never flicker an instance,
// and the set kept at scale s is a subset of the set kept at any larger scale.
[[nodiscard]] inline f32 instance_density_position(const Instance& instance) {
    const u64 mixed = combine_seed(0x44534E535F535052ull, instance.seed, instance.mesh, 0u);
    return static_cast<f32>(static_cast<u32>(mixed >> 40u)) * (1.0f / 16777216.0f);
}

// Whether an instance survives a density scale. A scale of 1 keeps everything,
// a scale of 0 keeps nothing (a host may author "no grass at speed"), and a scale
// the model can never produce - negative or non-finite - is refused rather than
// silently dropping every instance.
[[nodiscard]] inline bool instance_survives_density(const Instance& instance, f32 scale) {
    if (!std::isfinite(scale) || scale < 0.0f || scale >= 1.0f) {
        return true;
    }
    return instance_density_position(instance) < scale;
}

// Stateful one-frame step of the density decision. Every rule below is a port of
// a specific line of the reference's UpdateDynamicDensityScale.
class DynamicDensityScale {
public:
    void set_tuning(const DynamicDensityTuning& tuning) { tuning_ = tuning; }
    [[nodiscard]] const DynamicDensityTuning& tuning() const noexcept { return tuning_; }
    [[nodiscard]] bool enabled() const noexcept { return tuning_.enabled(); }

 // Clears the smoothing state. The next update() treats its camera as the
 // first one, so it neither thins nor inherits a previous shot's speed.
    void reset() noexcept {
        has_previous_ = false;
        last_origin_ = Vec3{};
        smoothed_speed_ = 0.0f;
        scale_ = 1.0f;
    }

    [[nodiscard]] f32 scale() const noexcept { return scale_; }
    [[nodiscard]] f32 smoothed_speed() const noexcept { return smoothed_speed_; }
    [[nodiscard]] bool has_previous() const noexcept { return has_previous_; }

 // One frame. `view_origin` is this frame's camera, `dt` the time since the
 // previous frame, and `camera_cut` whether the host already decided this
 // frame is a cut (see SproutStreamConfig's camera-cut fields).
 //
 // Returns the density scale for this frame, in [min_scale, 1].
    f32 update(const Vec3& view_origin, f32 dt, bool camera_cut);

private:
    DynamicDensityTuning tuning_;
    bool has_previous_ = false;
    Vec3 last_origin_{};
    f32 smoothed_speed_ = 0.0f;
    f32 scale_ = 1.0f;
};

} // namespace whale::sprout