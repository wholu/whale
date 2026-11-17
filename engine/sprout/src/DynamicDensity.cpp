#include "whale/sprout/DynamicDensity.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>

namespace whale::sprout {

f32 DynamicDensityScale::update(const Vec3& view_origin, f32 dt, bool camera_cut) {
    if (!tuning_.enabled()) {
        // Disabled: leave the scale at full so the host is byte-identical, and
        // drop the smoothing state so re-enabling starts from a clean frame.
        reset();
        return scale_;
    }

    const bool had_previous = has_previous_;
    const Vec3 previous_origin = last_origin_;
    last_origin_ = view_origin;
    has_previous_ = true;

    const f32 instant_speed = had_previous && std::isfinite(dt) && dt > 0.0f
                                  ? whale::distance(view_origin, previous_origin) / dt
                                  : 0.0f;

    // A new shot must not inherit thinning or speed from the previous camera
    // position, and neither must a teleport or a frame that carries no time.
    if (!had_previous || camera_cut || std::isnan(dt) || dt < 0.0f ||
        instant_speed > tuning_.teleport_speed_factor * tuning_.full_speed) {
        scale_ = 1.0f;
        smoothed_speed_ = 0.0f;
        return scale_;
    }
    if (!(dt > 0.0f)) {
        // No time has passed: hold the current scale rather than jumping.
        return scale_;
    }

    // Keep the acceleration smooth, but do not carry the old speed through
    // braking: the smoothed speed may never exceed the instantaneous one.
    const f32 previous_speed = smoothed_speed_;
    const f32 smoothing_alpha = 1.0f - std::exp(-dt / tuning_.speed_smoothing_seconds);
    smoothed_speed_ =
        std::min(instant_speed, previous_speed + (instant_speed - previous_speed) * smoothing_alpha);

    // Start restoring density ahead of the slowdown, while camera motion still
    // hides the change: the recovery reason about the speed the camera will have
    // by the time the ramp would finish, which is deceleration * ramp seconds
    // below the speed it has now.
    const f32 deceleration =
        std::max(previous_speed - smoothed_speed_, 0.0f) / dt;
    const f32 recovery_speed =
        std::max(smoothed_speed_ - deceleration * tuning_.ramp_up_seconds, 0.0f);
    const f32 target = density_for_speed(tuning_, recovery_speed);

    f32 recovery_seconds = tuning_.ramp_up_seconds;
    if (deceleration > 0.0f) {
        // Leave some moving frames for temporal AA to settle after the density
        // returns: never take longer than half the time the camera itself needs
        // to fall back to the start speed.
        const f32 seconds_to_start =
            std::max(instant_speed - tuning_.start_speed, 0.0f) / deceleration;
        recovery_seconds = std::min(recovery_seconds, 0.5f * seconds_to_start);
    }

    const f32 ramp_rate = (1.0f - tuning_.min_scale) /
                          (target < scale_ ? tuning_.ramp_down_seconds : recovery_seconds);
    scale_ = interp_constant_to(scale_, target, dt, ramp_rate);

    // Finish recovery by the start speed: the density may never be thinner than
    // what the instantaneous speed already warrants.
    scale_ = std::max(scale_, density_for_speed(tuning_, instant_speed));
    scale_ = std::clamp(scale_, tuning_.min_scale, 1.0f);
    return scale_;
}

} // namespace whale::sprout