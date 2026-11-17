#pragma once

#include "whale/facet/Types.h"

#include <bitset>
#include <memory>
#include <string>
#include <vector>

namespace whale::facet {

enum class AnimProperty : u8 {
    Opacity = 0,
    TranslationX,
    TranslationY,
    Scale,
    Rotation,
    TintR,
    TintG,
    TintB,
    TintA,
    Count,
};

[[nodiscard]] const char* anim_property_name(AnimProperty property);
[[nodiscard]] bool anim_property_from_name(std::string_view name, AnimProperty& out);

struct Keyframe {
    f32 time = 0.0f;
    f32 value = 0.0f;
    // Easing applied on the segment arriving at this key.
    Easing easing = Easing::Linear;
};

struct AnimationTrack {
    AnimProperty property = AnimProperty::Opacity;
    std::vector<Keyframe> keys;

    [[nodiscard]] f32 sample(f32 time) const;
};

struct AnimationValues {
    f32 opacity = 1.0f;
    f32 translation_x = 0.0f;
    f32 translation_y = 0.0f;
    f32 scale = 1.0f;
    f32 rotation = 0.0f;
    f32 tint_r = 1.0f;
    f32 tint_g = 1.0f;
    f32 tint_b = 1.0f;
    f32 tint_a = 1.0f;

    std::bitset<static_cast<usize>(AnimProperty::Count)> present;

    [[nodiscard]] bool has(AnimProperty property) const {
        return present.test(static_cast<usize>(property));
    }
};

// A timeline is content, not runtime state. Widgets hold a shared pointer so a
// document can play the same authored reveal on several elements.
struct Timeline {
    std::string name;
    f32 duration = 0.25f;
    bool loop = false;
    std::vector<AnimationTrack> tracks;

    [[nodiscard]] bool empty() const { return tracks.empty() || duration <= 0.0f; }
    [[nodiscard]] AnimationTrack* find(AnimProperty property);
    [[nodiscard]] const AnimationTrack* find(AnimProperty property) const;
    [[nodiscard]] AnimationValues sample(f32 time) const;
};

// Runtime playback. Sample values, then the widget applies them to its paint
// transform. Layout is never invalidated by animation.
class AnimationState {
public:
    AnimationState() = default;
    AnimationState(std::shared_ptr<const Timeline> timeline, bool loop, f32 speed);

    void play(f32 from_time = 0.0f);
    void pause();
    void resume();
    void stop(bool restore = true);
    void seek(f32 time);
    void set_speed(f32 speed);

    // Advances the clock by dt. Returns true when the sampled values changed.
    bool update(f32 dt);
    [[nodiscard]] bool playing() const { return playing_; }
    [[nodiscard]] bool finished() const { return finished_; }
    [[nodiscard]] f32 time() const { return time_; }
    [[nodiscard]] f32 duration() const { return timeline_ != nullptr ? timeline_->duration : 0.0f; }
    [[nodiscard]] const AnimationValues& values() const { return values_; }
    [[nodiscard]] const std::shared_ptr<const Timeline>& timeline() const { return timeline_; }

private:
    void resample();

    std::shared_ptr<const Timeline> timeline_;
    AnimationValues values_{};
    f32 time_ = 0.0f;
    f32 speed_ = 1.0f;
    bool loop_ = false;
    bool playing_ = false;
    bool finished_ = false;
    bool restore_on_stop_ = true;
};

} // namespace whale::facet
