#include "whale/animation/Player.h"

#include "whale/animation/ControlRig.h"
#include "whale/animation/Events.h"
#include "whale/animation/Sampler.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::anim {
namespace {

// One quaternion applied `count` times, in order. Exponentiation by squaring
// composes the same rotations, so a frame that crosses a great many whole loops
// folds them without walking a segment list one loop at a time.
[[nodiscard]] Quat repeat_rotation(Quat base, u32 count) {
    Quat result = Quat::identity();
    while (count > 0u) {
        if ((count & 1u) != 0u) {
            result = (base * result).normalized();
        }
        base = (base * base).normalized();
        count >>= 1u;
    }
    return result;
}

} // namespace

void Player::bind(const Skeleton* skeleton, const std::vector<Clip>* clips) {
    skeleton_ = skeleton;
    clips_ = clips;
    if (skeleton_ != nullptr) {
        current_pose_.reset_to_bind(*skeleton_);
        previous_pose_.reset_to_bind(*skeleton_);
        scratch_.reset_to_bind(*skeleton_);
        montage_pose_.reset_to_bind(*skeleton_);
        pre_rig_pose_.reset_to_bind(*skeleton_);
    }
    current_clip_ = kInvalidClip;
    previous_clip_ = kInvalidClip;
    current_time_ = 0.0f;
    previous_time_ = 0.0f;
    fade_elapsed_ = 0.0f;
    fade_duration_ = 0.0f;
    root_delta_ = RootMotionDelta{};
    events_.clear();
    montage_.bind(skeleton_, clips_);
}

bool Player::play_montage(u16 clip, f32 blend_in, bool loop, f32 play_rate) {
    const bool playing = montage_.play(clip, blend_in, loop, play_rate);
    if (playing) {
        evaluate();
    }
    return playing;
}

bool Player::play_montage_asset(const MontageAsset& asset, u16 section, f32 blend_in,
                                f32 play_rate) {
    const bool playing = montage_.play_asset(asset, section, blend_in, play_rate);
    if (playing) {
        evaluate();
    }
    return playing;
}

bool Player::jump_montage_section(u32 name_hash) {
    const bool jumped = montage_.jump_to_section(name_hash);
    if (jumped) {
        evaluate();
    }
    return jumped;
}

void Player::stop_montage(f32 blend_out) {
    montage_.stop(blend_out);
    evaluate();
}

void Player::set_montage_mask(std::vector<f32> mask) {
    montage_.set_mask(std::move(mask));
    evaluate();
}

void Player::set_upper_body_montage_mask(const Skeleton& skeleton, BoneIndex spine_root, bool include_root) {
    montage_.set_upper_body_mask(skeleton, spine_root, include_root);
    evaluate();
}

const Clip* Player::clip_at(u16 index) const noexcept {
    if (clips_ == nullptr || index >= clips_->size()) {
        return nullptr;
    }
    return &(*clips_)[index];
}

void Player::play(u16 clip, f32 fade_duration, bool restart) {
    if (clip_at(clip) == nullptr) {
        return;
    }
    if (!restart && clip == current_clip_ && previous_clip_ == kInvalidClip) {
        return;
    }

    if (current_clip_ != kInvalidClip) {
        previous_clip_ = current_clip_;
        previous_time_ = current_time_;
        previous_pose_ = current_pose_;
    } else {
        previous_clip_ = kInvalidClip;
    }

    current_clip_ = clip;
    current_time_ = 0.0f;
    fade_duration_ = std::max(fade_duration, 0.0f);
    fade_elapsed_ = 0.0f;
    if (fade_duration_ <= 0.0f || previous_clip_ == kInvalidClip) {
        previous_clip_ = kInvalidClip;
    }
    evaluate();
}

void Player::play_at(u16 clip, f32 time, f32 fade_duration) {
    const Clip* target = clip_at(clip);
    if (target == nullptr) {
        return;
    }
    const f32 wrapped = wrap_clip_time(time, target->duration, target->loop);
    if (clip == current_clip_ && previous_clip_ == kInvalidClip) {
        if (std::fabs(wrapped - current_time_) <= 0.5f / 30.0f) {
            return;
        }
    }

    if (current_clip_ != kInvalidClip) {
        previous_clip_ = current_clip_;
        previous_time_ = current_time_;
        previous_pose_ = current_pose_;
    } else {
        previous_clip_ = kInvalidClip;
    }

    current_clip_ = clip;
    current_time_ = wrapped;
    fade_duration_ = std::max(fade_duration, 0.0f);
    fade_elapsed_ = 0.0f;
    if (fade_duration_ <= 0.0f || previous_clip_ == kInvalidClip) {
        previous_clip_ = kInvalidClip;
    }
    evaluate();
}

void Player::stop() {
    current_clip_ = kInvalidClip;
    previous_clip_ = kInvalidClip;
    if (skeleton_ != nullptr) {
        current_pose_.reset_to_bind(*skeleton_);
        pre_rig_pose_ = current_pose_;
    }
}

// ("Fix issue in root motion
// extraction methods where a start position that's greater than the length of
// the sequence will cause us to hang indefinitely. Root motion extraction


//
// the reference advances by the delta rather than treating the delta as the end position,
// and wraps at the ends while looping, so every extracted range stays inside the
// track. Whale's analogue is this: the raw endpoint (not the wrapped clock) is
// handed to the extraction, one segment is walked per range inside the track,
// and the whole loops a frame crosses are applied as repeats of one loop instead
// of being dropped. The start position is wrapped into the track first, so a
// caller that hands in a time past the end gets the same motion the wrapped
// clock names, and no loop walks forever.
void Player::accumulate_root_motion(u16 clip_index, f32 previous_time, f32 current_time) {
    if (!root_motion_enabled_ || skeleton_ == nullptr) {
        return;
    }
    const Clip* clip = clip_at(clip_index);
    if (clip == nullptr || clip->root_bone == kInvalidBone) {
        return;
    }
    const f32 duration = clip->duration;
    if (!(duration > 0.0f) || !std::isfinite(previous_time) || !std::isfinite(current_time)) {
        return;
    }

    root_delta_.has_motion = true;

    const f32 total = current_time - previous_time;
    if (total == 0.0f) {
        return;
    }
    const bool backwards = total < 0.0f;
    const bool loop = clip->loop;
    const f32 magnitude = std::fabs(total);

    const Transform start = sample_root(*clip, *skeleton_, 0.0f);
    const Transform end = sample_root(*clip, *skeleton_, duration);

    const auto add_segment = [&](f32 from_time, f32 to_time) {
        const Transform from = sample_root(*clip, *skeleton_, from_time);
        const Transform to = sample_root(*clip, *skeleton_, to_time);
        root_delta_.translation += to.position - from.position;
        const Quat delta = (to.rotation * from.rotation.conjugate()).normalized();
        root_delta_.rotation = (delta * root_delta_.rotation).normalized();
    };

    const f32 position = wrap_clip_time(previous_time, duration, loop);
    const f32 reachable = backwards ? position : (duration - position);

    if (!loop || magnitude <= reachable) {
 // A single range inside the track, or a clip that does not loop: the far
 // end is clamped, so the motion the frame asks for past it is not travelled.
        const f32 to = backwards ? std::max(position - magnitude, 0.0f)
                                 : std::min(position + magnitude, duration);
        add_segment(position, to);
        return;
    }

 // Past the near end of a looping track: walk to that end, repeat the whole
 // loop as many times as remains, then walk the leftover fraction.
    const f32 remainder = magnitude - reachable;
    const f64 loops = static_cast<f64>(remainder) / static_cast<f64>(duration);
    if (!(loops >= 0.0) || loops > 1.0e9) {
 // A magnitude that cannot name a bounded number of loops is refused
 // rather than walked forever: the frame reports no motion instead of a
 // half-travelled root.
        root_delta_.has_motion = false;
        return;
    }
    const u32 whole_loops = static_cast<u32>(loops);
    const f32 partial = remainder - static_cast<f32>(whole_loops) * duration;

    if (backwards) {
        add_segment(position, 0.0f);
    } else {
        add_segment(position, duration);
    }
    if (whole_loops > 0u) {
        root_delta_.translation += (end.position - start.position) * static_cast<f32>(whole_loops);
        const Quat loop_rotation = (end.rotation * start.rotation.conjugate()).normalized();
        root_delta_.rotation =
            (repeat_rotation(loop_rotation, whole_loops) * root_delta_.rotation).normalized();
    }
    if (partial > 0.0f) {
        if (backwards) {
            add_segment(duration, duration - partial);
        } else {
            add_segment(0.0f, partial);
        }
    }
}

f32 Player::raw_advance(u16 clip_index, f32 time, f32 dt) const {
    const Clip* clip = clip_at(clip_index);
    if (clip == nullptr || !(clip->duration > 0.0f)) {
        return 0.0f;
    }
    return time + dt;
}

void Player::advance(u16 clip_index, f32& time, f32 dt) {
    const Clip* clip = clip_at(clip_index);
    if (clip == nullptr || !(clip->duration > 0.0f)) {
        time = 0.0f;
        return;
    }
    time = wrap_clip_time(raw_advance(clip_index, time, dt), clip->duration, clip->loop);
}

void Player::update(f32 dt) {
    if (skeleton_ == nullptr) {
        return;
    }

    events_.clear();
    const f32 step = std::max(dt, 0.0f);
 // play_rate_ scales the clip clock only; the fade advances on unscaled time.
    const f32 animation_dt = step * speed_ * time_scale_ * play_rate_;
    const f32 old_current_time = current_time_;
    const f32 old_previous_time = previous_time_;
    const u16 event_current_clip = current_clip_;
    const u16 event_previous_clip = previous_clip_;

    if (!paused_) {
        if (current_clip_ != kInvalidClip && clip_at(current_clip_) != nullptr) {
 // Root motion extraction takes the raw advanced time, not the wrapped
 // clock: a frame that overshoots the clip duration crossed whole loops
 // the wrapped clock cannot report.
            const f32 raw_time = raw_advance(current_clip_, old_current_time, animation_dt);
            advance(current_clip_, current_time_, animation_dt);
            accumulate_root_motion(current_clip_, old_current_time, raw_time);
        }
        if (previous_clip_ != kInvalidClip) {
            advance(previous_clip_, previous_time_, animation_dt);
            fade_elapsed_ += step;
        }
        montage_.update(step);
    }

 // Layer after both base clocks have advanced; events are gathered only
 // after this final pose is composed.
    evaluate();

    if (control_rig_ != nullptr) {
        control_rig_->apply(current_pose_, step);
    }

    if (paused_) {
        return;
    }

    if (const Clip* current = clip_at(event_current_clip); current != nullptr) {
        append_events(*current, old_current_time, current_time_, events_);
    }
    if (const Clip* previous = clip_at(event_previous_clip); previous != nullptr) {
        append_events(*previous, old_previous_time, previous_time_, events_);
    }
    montage_.collect_events(events_);
    sort_events(events_);
}

void Player::evaluate() {
    if (skeleton_ == nullptr) {
        return;
    }

    current_pose_.reset_to_bind(*skeleton_);
    const Clip* current = clip_at(current_clip_);
    if (current != nullptr) {
        sample_clip(*current, current_time_, current_pose_);
    }

    if (previous_clip_ != kInvalidClip) {
        previous_pose_.reset_to_bind(*skeleton_);
        const Clip* previous = clip_at(previous_clip_);
        if (previous != nullptr) {
            sample_clip(*previous, previous_time_, previous_pose_);
        }

        const f32 alpha =
            fade_duration_ > 0.0f ? std::clamp(fade_elapsed_ / fade_duration_, 0.0f, 1.0f) : 1.0f;
        blend_pose(previous_pose_, current_pose_, alpha, scratch_);
        current_pose_ = scratch_;
        if (alpha >= 1.0f) {
            previous_clip_ = kInvalidClip;
        }
    }

    if (montage_.active() && montage_.weight() > 0.0f && montage_.sample(montage_pose_)) {
        blend_pose_masked(current_pose_, montage_pose_, montage_.weight(), montage_.mask(), current_pose_);
    }

 // Pre-rig snapshot: the search query and any gameplay reader see the
 // sampled/blended pose, never the IK result.
    pre_rig_pose_ = current_pose_;
}

bool Player::apply_control_rig(f32 dt) {
    if (control_rig_ == nullptr) {
        return false;
    }
    return control_rig_->apply(current_pose_, dt);
}

RootMotionDelta Player::take_root_motion() noexcept {
    RootMotionDelta result = root_delta_;
    root_delta_ = RootMotionDelta{};
    return result;
}

std::vector<AnimEvent> Player::take_events() {
    std::vector<AnimEvent> result = std::move(events_);
    events_.clear();
    return result;
}

} // namespace whale::anim
