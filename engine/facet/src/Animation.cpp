#include "whale/facet/Animation.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace whale::facet {

const char* anim_property_name(AnimProperty property) {
    switch (property) {
    case AnimProperty::Opacity:
        return "opacity";
    case AnimProperty::TranslationX:
        return "translation_x";
    case AnimProperty::TranslationY:
        return "translation_y";
    case AnimProperty::Scale:
        return "scale";
    case AnimProperty::Rotation:
        return "rotation";
    case AnimProperty::TintR:
        return "tint_r";
    case AnimProperty::TintG:
        return "tint_g";
    case AnimProperty::TintB:
        return "tint_b";
    case AnimProperty::TintA:
        return "tint_a";
    case AnimProperty::Count:
        break;
    }
    return "opacity";
}

bool anim_property_from_name(std::string_view name, AnimProperty& out) {
    for (u32 index = 0; index < static_cast<u32>(AnimProperty::Count); ++index) {
        const auto property = static_cast<AnimProperty>(index);
        if (name == anim_property_name(property)) {
            out = property;
            return true;
        }
    }
    return false;
}

f32 AnimationTrack::sample(f32 time) const {
    if (keys.empty()) {
        return 0.0f;
    }
    if (time <= keys.front().time) {
        return keys.front().value;
    }
    if (time >= keys.back().time) {
        return keys.back().value;
    }
    for (usize index = 1; index < keys.size(); ++index) {
        if (time > keys[index].time) {
            continue;
        }
        const Keyframe& from = keys[index - 1];
        const Keyframe& to = keys[index];
        const f32 span = to.time - from.time;
        if (span <= 0.0f) {
            return to.value;
        }
        const f32 t = apply_easing(to.easing, (time - from.time) / span);
        return lerp(from.value, to.value, t);
    }
    return keys.back().value;
}

AnimationTrack* Timeline::find(AnimProperty property) {
    for (AnimationTrack& track : tracks) {
        if (track.property == property) {
            return &track;
        }
    }
    return nullptr;
}

const AnimationTrack* Timeline::find(AnimProperty property) const {
    for (const AnimationTrack& track : tracks) {
        if (track.property == property) {
            return &track;
        }
    }
    return nullptr;
}

AnimationValues Timeline::sample(f32 time) const {
    AnimationValues values;
    for (const AnimationTrack& track : tracks) {
        const f32 value = track.sample(time);
        values.present.set(static_cast<usize>(track.property));
        switch (track.property) {
        case AnimProperty::Opacity:
            values.opacity = value;
            break;
        case AnimProperty::TranslationX:
            values.translation_x = value;
            break;
        case AnimProperty::TranslationY:
            values.translation_y = value;
            break;
        case AnimProperty::Scale:
            values.scale = value;
            break;
        case AnimProperty::Rotation:
            values.rotation = value;
            break;
        case AnimProperty::TintR:
            values.tint_r = value;
            break;
        case AnimProperty::TintG:
            values.tint_g = value;
            break;
        case AnimProperty::TintB:
            values.tint_b = value;
            break;
        case AnimProperty::TintA:
            values.tint_a = value;
            break;
        case AnimProperty::Count:
            break;
        }
    }
    return values;
}

AnimationState::AnimationState(std::shared_ptr<const Timeline> timeline, bool loop, f32 speed)
    : timeline_(std::move(timeline)), speed_(speed), loop_(loop) {
    if (timeline_ != nullptr) {
        values_ = timeline_->sample(0.0f);
    }
}

void AnimationState::play(f32 from_time) {
    time_ = std::clamp(from_time, 0.0f, duration());
    finished_ = false;
    playing_ = timeline_ != nullptr && !timeline_->empty();
    restore_on_stop_ = true;
    resample();
}

void AnimationState::pause() {
    playing_ = false;
}

void AnimationState::resume() {
    if (timeline_ != nullptr && !timeline_->empty() && !finished_) {
        playing_ = true;
    }
}

void AnimationState::stop(bool restore) {
    playing_ = false;
    restore_on_stop_ = restore;
    if (restore) {
        time_ = 0.0f;
        resample();
    }
    finished_ = true;
}

void AnimationState::seek(f32 time) {
    time_ = std::clamp(time, 0.0f, duration());
    finished_ = false;
    resample();
}

void AnimationState::set_speed(f32 speed) {
    speed_ = speed;
}

bool AnimationState::update(f32 dt) {
    if (!playing_ || timeline_ == nullptr) {
        return false;
    }
    const AnimationValues previous = values_;
    const f32 duration_value = timeline_->duration;
    time_ += dt * speed_;
    if (time_ >= duration_value) {
        if (loop_ && duration_value > 0.0f) {
            time_ = std::fmod(time_, duration_value);
        } else {
            time_ = duration_value;
            playing_ = false;
            finished_ = true;
        }
    }
    if (time_ < 0.0f) {
        time_ = 0.0f;
        playing_ = false;
    }
    resample();
    if (previous.opacity != values_.opacity || previous.translation_x != values_.translation_x ||
        previous.translation_y != values_.translation_y || previous.scale != values_.scale ||
        previous.rotation != values_.rotation || previous.tint_r != values_.tint_r ||
        previous.tint_g != values_.tint_g || previous.tint_b != values_.tint_b ||
        previous.tint_a != values_.tint_a || previous.present != values_.present) {
        return true;
    }
    return false;
}

void AnimationState::resample() {
    if (timeline_ == nullptr) {
        values_ = AnimationValues{};
        return;
    }
    values_ = timeline_->sample(time_);
}

} // namespace whale::facet
