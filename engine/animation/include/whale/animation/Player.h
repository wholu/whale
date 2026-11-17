#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Montage.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <cmath>
#include <vector>

namespace whale::anim {

class ControlRig;

struct RootMotionDelta {
    Vec3 translation{};
    Quat rotation = Quat::identity();
    bool has_motion = false;
};

// Single-track player with one active clip and an optional linear cross-fade.
// Two clocks are kept so the outgoing clip keeps advancing during the fade;
// evaluation samples both sides and blends local TRS (never matrices).
class Player {
public:
    void bind(const Skeleton* skeleton, const std::vector<Clip>* clips);

    // Starts `clip`. A zero fade switches immediately. `restart` restarts the
    // same clip; otherwise playing the active clip is a no-op.
    void play(u16 clip, f32 fade_duration = 0.0f, bool restart = false);

    // Starts `clip` at `time` with an optional cross-fade. Motion matching uses
    // this to jump to a baked sample. When the same clip is already playing and
    // `time` is within half a sample of the current clock, this is a no-op so
    // the clock keeps running instead of restarting.
    void play_at(u16 clip, f32 time, f32 fade_duration = 0.2f);
    void stop();

    // Advances the active clocks and evaluates the blended pose. `dt` is
    // scaled by speed and time_scale; the fade itself uses unscaled time.
    void update(f32 dt);

    // Re-evaluates without advancing (used after bind/play or for paused poses).
    void evaluate();

    // Non-finite rates are refused and the previous value kept. A NaN or infinite rate makes
    // update()'s animation_dt non-finite, and wrap_clip_time() fails closed on a non-finite time
    // by returning 0, so the clip clock silently reset to the clip start every frame - measured
    // on set_speed(NaN): the clock went 0.25 -> 0 and stayed at 0 (a frozen pose, not a fast one).
    void set_speed(f32 speed) noexcept {
        if (std::isfinite(speed)) {
            speed_ = speed;
        }
    }
    void set_time_scale(f32 time_scale) noexcept {
        if (std::isfinite(time_scale)) {
            time_scale_ = time_scale;
        }
    }
    void set_paused(bool paused) noexcept { paused_ = paused; }
    void set_root_motion_enabled(bool enabled) noexcept { root_motion_enabled_ = enabled; }

    // Clip-clock rate, 1.0 by default. It scales the clip clock only and leaves
    // the cross-fade and the montage on unscaled time, like MontageSlot's
    // play_rate. Multiplying by exactly 1.0f is a no-op, so a player that never
    // sets it advances bit-for-bit as before.
    //

    // 0 when the motion matching search is throttled
    // MotionMatcher publishes
    // its wanted speed ratio through this setter.
    void set_play_rate(f32 rate) noexcept {
        if (std::isfinite(rate)) {
            play_rate_ = rate;
        }
    }
    [[nodiscard]] f32 play_rate() const noexcept { return play_rate_; }

    // Optional post-sample rig hook. When set, update() samples/blends, stores
    // the pre-IK pose, then runs the rig on the final pose before the caller
    // composes the skinning palette. MotionMatcher reads pre_rig_pose() so the
    // search query never sees IK corrections.
    void set_control_rig(ControlRig* rig) noexcept { control_rig_ = rig; }
    [[nodiscard]] ControlRig* control_rig() const noexcept { return control_rig_; }
    [[nodiscard]] const Pose& pre_rig_pose() const noexcept { return pre_rig_pose_; }
    bool apply_control_rig(f32 dt);

    // Slot-lite montage layered over the base pose. The slot owns its clock and
    // fade; combine it with set_upper_body_mask() for the usual upper-body use.
    bool play_montage(u16 clip, f32 blend_in = 0.1f, bool loop = false, f32 play_rate = 1.0f);
    bool play_montage_asset(const MontageAsset& asset, u16 section = 0, f32 blend_in = 0.1f,
                            f32 play_rate = 1.0f);
    bool jump_montage_section(u32 name_hash);
    void stop_montage(f32 blend_out = 0.1f);
    void set_montage_mask(std::vector<f32> mask);
    void set_upper_body_montage_mask(const Skeleton& skeleton, BoneIndex spine_root,
                                     bool include_root = true);
    [[nodiscard]] MontageSlot& montage() noexcept { return montage_; }
    [[nodiscard]] const MontageSlot& montage() const noexcept { return montage_; }
    [[nodiscard]] std::vector<u32> take_montage_section_changes() { return montage_.take_section_changes(); }

    [[nodiscard]] const Pose& pose() const noexcept { return current_pose_; }
    [[nodiscard]] const Pose& previous_pose() const noexcept { return previous_pose_; }
    [[nodiscard]] u16 current_clip() const noexcept { return current_clip_; }
    [[nodiscard]] f32 current_time() const noexcept { return current_time_; }
    [[nodiscard]] f32 speed() const noexcept { return speed_; }
    [[nodiscard]] f32 time_scale() const noexcept { return time_scale_; }
    [[nodiscard]] bool paused() const noexcept { return paused_; }
    [[nodiscard]] bool fading() const noexcept { return previous_clip_ != kInvalidClip; }
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<Clip>* clips() const noexcept { return clips_; }

    // Root delta accumulated by the last update (translation/rotation only).
    [[nodiscard]] RootMotionDelta take_root_motion() noexcept;

    // Events crossed by the last update, collected after the final layered
    // pose was composed. Sorted by (time, source order): active clip, outgoing
    // cross-fade clip, then montage. The caller dispatches these.
    [[nodiscard]] const std::vector<AnimEvent>& events() const noexcept { return events_; }
    [[nodiscard]] std::vector<AnimEvent> take_events();

private:
    // The advanced time before the clock wraps it. Root motion extraction needs
    // the raw endpoint: a frame that overshoots the duration crossed whole loops
    // the wrapped clock cannot report, and a negative speed runs the clock the
    // other way round.

    [[nodiscard]] f32 raw_advance(u16 clip, f32 time, f32 dt) const;
    void advance(u16 clip, f32& time, f32 dt);
    [[nodiscard]] const Clip* clip_at(u16 index) const noexcept;
    void accumulate_root_motion(u16 clip, f32 previous_time, f32 current_time);

    const Skeleton* skeleton_ = nullptr;
    const std::vector<Clip>* clips_ = nullptr;

    u16 current_clip_ = kInvalidClip;
    u16 previous_clip_ = kInvalidClip;
    f32 current_time_ = 0.0f;
    f32 previous_time_ = 0.0f;
    f32 fade_elapsed_ = 0.0f;
    f32 fade_duration_ = 0.0f;

    f32 speed_ = 1.0f;
    f32 time_scale_ = 1.0f;
    f32 play_rate_ = 1.0f;
    bool paused_ = false;
    bool root_motion_enabled_ = false;

    Pose current_pose_;
    Pose previous_pose_;
    Pose scratch_;
    Pose montage_pose_;
    Pose pre_rig_pose_;
    MontageSlot montage_;
    std::vector<AnimEvent> events_;
    RootMotionDelta root_delta_;
    ControlRig* control_rig_ = nullptr;
};

} // namespace whale::anim
