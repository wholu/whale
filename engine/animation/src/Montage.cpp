#include "whale/animation/Montage.h"

#include "whale/animation/Events.h"
#include "whale/animation/Sampler.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {

void MontageAsset::normalize() {
    std::stable_sort(sections.begin(), sections.end(), [](const MontageSection& a, const MontageSection& b) {
        return a.start_time < b.start_time;
    });
}

u16 MontageAsset::find_section(u32 name_hash) const {
    for (usize index = 0; index < sections.size(); ++index) {
        if (sections[index].name_hash == name_hash) {
            return static_cast<u16>(index);
        }
    }
    return kInvalidMontageSection;
}

void MontageSlot::bind(const Skeleton* skeleton, const std::vector<Clip>* clips) {
    skeleton_ = skeleton;
    clips_ = clips;
    reset();
}

const Clip* MontageSlot::clip_at(u16 index) const noexcept {
    if (clips_ == nullptr || index >= clips_->size()) {
        return nullptr;
    }
    return &(*clips_)[index];
}

f32 MontageSlot::apply_deficit(f32 requested_duration) {
    const f32 requested = std::max(requested_duration, 0.0f);
    // Dead-blend shaping owns its own duration; it neither uses nor perturbs
    // the interruption chain.
    if (!inertialization_deficit_enabled_ || dead_blend_) {
        last_applied_duration_ = requested;
        return requested;
    }
    // Chain reset is keyed on the absence of a running transition, not on a
    // wall-clock timer (see the note in).
    if (!running_transition()) {
        deficit_ = 0.0f;
        chain_count_ = 0;
        last_applied_duration_ = requested;
        return requested;
    }
    ++chain_count_;
    if (chain_count_ == 1) {
        // First interruption in a row: bank the time left on the fade we cut
        // short, but still honour the full requested duration.
        deficit_ = std::max(blend_out_ - stop_elapsed_, 0.0f);
        last_applied_duration_ = requested;
        return requested;
    }
    // Second and later interruptions pay the banked time. A deficit larger
    // than the request snaps the new fade to zero.
    last_applied_duration_ = std::max(requested - deficit_, 0.0f);
    return last_applied_duration_;
}

void MontageSlot::tick_deficit(f32 dt) {
    if (!inertialization_deficit_enabled_ || deficit_ <= 0.0f) {
        return;
    }
    if (!running_transition()) {
        deficit_ = 0.0f;
        chain_count_ = 0;
        return;
    }
    deficit_ = std::max(deficit_ - std::min(deficit_, std::abs(dt)), 0.0f);
}

bool MontageSlot::play(u16 clip, f32 blend_in, bool loop, f32 play_rate) {
    if (clip_at(clip) == nullptr || skeleton_ == nullptr) {
        return false;
    }
    clip_ = clip;
    time_ = 0.0f;
    previous_time_ = 0.0f;
    blend_in_ = std::max(blend_in, 0.0f);
    blend_elapsed_ = 0.0f;
    blend_out_ = 0.0f;
    stop_elapsed_ = 0.0f;
    stop_start_weight_ = 1.0f;
    weight_ = blend_in_ > 0.0f ? 0.0f : 1.0f;
    // A non-finite rate multiplies the clip clock into a non-finite time, and wrap_clip_time()
    // fails closed on that by returning 0 - so a NaN play rate did not speed the clip up, it
    // pinned the montage to frame 0 for as long as it played. Refuse it and keep the default.
    play_rate_ = std::isfinite(play_rate) ? play_rate : 1.0f;
    loop_ = loop;
    active_ = true;
    stopping_ = false;
    finished_ = false;
    asset_ = nullptr;
    section_ = kInvalidMontageSection;
    event_windows_.clear();
    section_changes_.clear();
    return true;
}

bool MontageSlot::play_asset(const MontageAsset& asset, u16 section_index, f32 blend_in,
                             f32 play_rate) {
    if (!asset.valid() || clip_at(asset.clip) == nullptr || skeleton_ == nullptr) {
        return false;
    }
    // Decide the fade-in while the outgoing stop fade is still visible to
    // apply_deficit(); play() below resets blend_out_ / stop_elapsed_.
    const f32 applied_blend_in = apply_deficit(blend_in);
    if (asset.sections.empty()) {
        return play(asset.clip, applied_blend_in, asset.loop, play_rate);
    }
    if (!play(asset.clip, applied_blend_in, false, play_rate)) {
        return false;
    }
    asset_ = &asset;
    u16 index = 0;
    if (static_cast<usize>(section_index) < asset.sections.size()) {
        index = section_index;
    }
    enter_section(index, true);
    event_windows_.clear();
    return true;
}

bool MontageSlot::jump_to_section(u32 name_hash) {
    if (asset_ == nullptr) {
        return false;
    }
    const u16 index = asset_->find_section(name_hash);
    if (index == kInvalidMontageSection) {
        return false;
    }
    return jump_to_section_index(index);
}

bool MontageSlot::jump_to_section_index(u16 section_index) {
    if (asset_ == nullptr || static_cast<usize>(section_index) >= asset_->sections.size()) {
        return false;
    }
    if (!enter_section(section_index, true)) {
        return false;
    }
    // A jump skips the events between the old and new clip time.
    event_windows_.clear();
    previous_time_ = time_;
    return true;
}

void MontageSlot::stop(f32 blend_out) {
    if (!active_) {
        return;
    }
    blend_out_ = std::max(apply_deficit(blend_out), 0.0f);
    stop_elapsed_ = 0.0f;
    stop_start_weight_ = weight_;
    stopping_ = true;
    if (blend_out_ <= 0.0f) {
        reset();
    }
}

void MontageSlot::reset() {
    clip_ = kInvalidClip;
    time_ = 0.0f;
    previous_time_ = 0.0f;
    blend_in_ = 0.0f;
    blend_elapsed_ = 0.0f;
    blend_out_ = 0.0f;
    stop_elapsed_ = 0.0f;
    stop_start_weight_ = 1.0f;
    weight_ = 0.0f;
    play_rate_ = 1.0f;
    loop_ = false;
    active_ = false;
    stopping_ = false;
    finished_ = false;
    asset_ = nullptr;
    section_ = kInvalidMontageSection;
    event_windows_.clear();
    section_changes_.clear();
    last_delta_time_ = 0.0f;
}

void MontageSlot::advance_clock(f32 dt) {
    const Clip* clip = clip_at(clip_);
    if (clip == nullptr) {
        return;
    }
    previous_time_ = time_;
    if (!(clip->duration > 0.0f)) {
        time_ = 0.0f;
        finished_ = true;
    } else {
        time_ = wrap_clip_time(time_ + dt * play_rate_, clip->duration, loop_);
        if (!loop_ && time_ >= clip->duration) {
            finished_ = true;
        }
    }
    event_windows_.push_back({previous_time_, time_});
}

bool MontageSlot::enter_section(u16 index, bool record_change) {
    if (asset_ == nullptr || static_cast<usize>(index) >= asset_->sections.size()) {
        return false;
    }
    section_ = index;
    time_ = asset_->sections[index].start_time;
    previous_time_ = time_;
    finished_ = false;
    if (record_change) {
        push_section_change();
    }
    return true;
}

void MontageSlot::push_section_change() {
    const u32 name = section_name();
    section_changes_.push_back(name);
}

bool MontageSlot::advance_to_next_section() {
    if (asset_ == nullptr || section_ == kInvalidMontageSection ||
        static_cast<usize>(section_) >= asset_->sections.size()) {
        return false;
    }
    const u32 next = asset_->sections[section_].next_section;
    if (next == 0) {
        // Asset-level loop wraps only from the final authored section.
        if (!asset_->loop || static_cast<usize>(section_) + 1 != asset_->sections.size()) {
            return false;
        }
        return enter_section(0, true);
    }
    const u16 index = asset_->find_section(next);
    if (index == kInvalidMontageSection) {
        return false;
    }
    return enter_section(index, true);
}

void MontageSlot::advance_sections(f32 move) {
    const Clip* clip = clip_at(clip_);
    if (clip == nullptr || asset_ == nullptr || asset_->sections.empty()) {
        advance_clock(move);
        return;
    }
    if (finished_) {
        return;
    }
    if (!(clip->duration > 0.0f)) {
        finished_ = true;
        return;
    }

    previous_time_ = time_;
    f32 remaining = std::max(move, 0.0f);
    const usize max_steps = asset_->sections.size() * 2 + 8;
    usize steps = 0;
    while (remaining > 0.0f && steps < max_steps) {
        ++steps;
        if (section_ == kInvalidMontageSection) {
            break;
        }
        const f32 start = section_start();
        const f32 end = section_end();
        time_ = std::clamp(time_, start, end);
        if (!(end > start)) {
            if (!advance_to_next_section()) {
                finished_ = true;
                break;
            }
            continue;
        }
        const f32 room = end - time_;
        if (remaining < room) {
            const f32 from = time_;
            time_ += remaining;
            event_windows_.push_back({from, time_});
            remaining = 0.0f;
            break;
        }
        // Consume the rest of this section. An update that ends exactly on the
        // boundary still reports the outgoing section; the next update enters
        // the next one.
        if (end > time_) {
            event_windows_.push_back({time_, end});
        }
        time_ = end;
        remaining -= room;
        if (remaining <= 0.0f) {
            break;
        }
        if (!advance_to_next_section()) {
            finished_ = true;
            break;
        }
    }
    if (remaining > 0.0f) {
        // The cap was reached with time still owed: a zero-length section cycle cannot make
        // progress, so stop at the current boundary. Testing `steps >= max_steps` instead
        // also fired when the step was consumed exactly on the last allowed section - a
        // legitimate traversal - and marked a looping montage finished, freezing its clock.
        finished_ = true;
    }
}

void MontageSlot::update(f32 dt) {
    if (!active_) {
        return;
    }
    const f32 step = std::max(dt, 0.0f);
    // dead-blend needs the two deltas around the transition to extrapolate
    // the source pose; capture them unconditionally (only read when opt-in).
    const f32 prev_delta = last_delta_time_;
    last_delta_time_ = step;
    tick_deficit(dt);
    if (asset_ != nullptr && !asset_->sections.empty()) {
        advance_sections(step * play_rate_);
    } else {
        advance_clock(step);
    }

    if (stopping_) {
        // Snapshot the elapsed time before this update: "no history" means the source pose
        // was recorded on the second update, i.e. this is the first faded update.
        const f32 prior_elapsed = stop_elapsed_;
        stop_elapsed_ += step;
        if (blend_out_ > 0.0f) {
            const f32 t = std::clamp(stop_elapsed_ / blend_out_, 0.0f, 1.0f);
            if (dead_blend_) {
                // dead blending: the weight follows the extrapolation time
                // of the source pose rather than a plain linear ramp, so the
                // source's motion is carried briefly into the first faded frames.
                // The helper returns how long the source has been extrapolated, so the
                // weight that remains is one minus that fraction. Using the fraction
                // directly ran the fade backwards - measured on a stop(0.2) with dt 0.05:
                // 0.250, 0.500, 0.750, then a snap to zero, where a fade-out must decay.
                const f32 remaining = blend_out_ * (1.0f - t);
                const f32 extrapolated = montage_dead_blend_extrapolation_time(
                    blend_out_, remaining, prev_delta, step,
                    /*has_history=*/prior_elapsed > 0.0f);
                const f32 shaped = std::clamp(extrapolated / blend_out_, 0.0f, 1.0f);
                weight_ = stop_start_weight_ * (1.0f - shaped);
            } else {
                weight_ = stop_start_weight_ * (1.0f - t);
            }
        } else {
            weight_ = 0.0f;
        }
        if (blend_out_ <= 0.0f || stop_elapsed_ >= blend_out_) {
            // Keep clip/times alive through collect_events(); the next play or
            // explicit reset clears them.
            active_ = false;
            stopping_ = false;
            weight_ = 0.0f;
            finished_ = true;
        }
        return;
    }

    if (blend_in_ > 0.0f) {
        blend_elapsed_ += step;
        weight_ = std::clamp(blend_elapsed_ / blend_in_, 0.0f, 1.0f);
    } else {
        weight_ = 1.0f;
    }
}

bool MontageSlot::sample(Pose& out) const {
    if (skeleton_ == nullptr) {
        return false;
    }
    out.reset_to_bind(*skeleton_);
    const Clip* clip = clip_at(clip_);
    if (!active_ || clip == nullptr) {
        return false;
    }
    sample_clip(*clip, time_, out);
    return true;
}

void MontageSlot::set_upper_body_mask(const Skeleton& skeleton, BoneIndex spine_root, bool include_root) {
    mask_.assign(skeleton.bone_count(), 0.0f);
    set_subtree_mask(skeleton, spine_root, 1.0f, std::span<f32>(mask_.data(), mask_.size()),
                     include_root);
    // Upper-body layers never own root motion, even when the spine is the root.
    if (skeleton.root() < mask_.size()) {
        mask_[skeleton.root()] = 0.0f;
    }
}

u32 MontageSlot::section_name() const noexcept {
    if (asset_ == nullptr || section_ == kInvalidMontageSection ||
        static_cast<usize>(section_) >= asset_->sections.size()) {
        return 0;
    }
    return asset_->sections[section_].name_hash;
}

f32 MontageSlot::section_start() const noexcept {
    if (asset_ == nullptr || section_ == kInvalidMontageSection ||
        static_cast<usize>(section_) >= asset_->sections.size()) {
        return 0.0f;
    }
    return asset_->sections[section_].start_time;
}

f32 MontageSlot::section_end() const noexcept {
    if (asset_ == nullptr || section_ == kInvalidMontageSection ||
        static_cast<usize>(section_) >= asset_->sections.size()) {
        const Clip* clip = clip_at(clip_);
        return clip != nullptr && clip->duration > 0.0f ? clip->duration : 0.0f;
    }
    const f32 start = asset_->sections[section_].start_time;
    f32 end = 0.0f;
    if (static_cast<usize>(section_) + 1 < asset_->sections.size()) {
        end = asset_->sections[section_ + 1].start_time;
    } else {
        const Clip* clip = clip_at(clip_);
        end = clip != nullptr && clip->duration > 0.0f ? clip->duration : start;
    }
    return std::max(end, start);
}

std::vector<u32> MontageSlot::take_section_changes() {
    std::vector<u32> result = std::move(section_changes_);
    section_changes_.clear();
    return result;
}

void MontageSlot::collect_events(std::vector<AnimEvent>& out) const {
    const Clip* clip = clip_at(clip_);
    if (clip == nullptr || event_windows_.empty()) {
        return;
    }
    for (const EventWindow& window : event_windows_) {
        append_events(*clip, window.from, window.to, out);
    }
    event_windows_.clear();
    sort_events(out);
}

} // namespace whale::anim
