#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <span>
#include <string>
#include <utility>
#include <vector>

namespace whale::anim {

inline constexpr u16 kInvalidMontageSection = 0xFFFFu;

// A named region of a montage clip. Sections are ordered by `start_time`; the
// section end is the next section's start (or the clip duration). A zero
// `next_section` stops at the end; `next_section == name_hash` loops the
// section. Names are hashes from hash_name().
struct MontageSection {
    u32 name_hash = 0;
    f32 start_time = 0.0f;
    u32 next_section = 0;
};

// Montage asset: one clip plus an optional section list. Sections are a view of
// the clip, not a separate timeline, so notify times stay clip-local. The asset
// must outlive any MontageSlot that plays it.
struct MontageAsset {
    std::string name;
    u16 clip = kInvalidClip;
    std::vector<MontageSection> sections;
    bool loop = false;

 // Stable sort by (start_time, declaration index). Call after authoring.
    void normalize();
    [[nodiscard]] u16 find_section(u32 name_hash) const;
    [[nodiscard]] bool valid() const noexcept { return clip != kInvalidClip; }
};

// Slot-lite montage player. At most one clip plays through the slot; it has an
// independent clock, a fade-in/fade-out weight, and a per-bone mask. The usual
// setup is an upper-body mask built with set_upper_body_mask(), which leaves the
// root at zero so a montage never applies root motion twice.
//
// A plain clip (play) has no sections. play_asset() adds section boundaries and
// follows each section's next_section link; jumps and loop-backs are recorded
// in take_section_changes(). Update-side advances the clock and weight.
// Evaluate-side samples a pose into the caller's buffer; combining it with the
// base pose is the owner's job so this class stays renderer- and
// runtime-independent.

// recorded. With history the source was recorded one update before the
// transition; without history it was recorded on the second update.
// has_history ? duration - remaining
// : duration - remaining - prev_dt - curr_dt
[[nodiscard]] inline f32 montage_dead_blend_extrapolation_time(
    f32 duration, f32 time_remaining, f32 prev_dt, f32 curr_dt,
    bool has_history) noexcept {
    const f32 base = duration - time_remaining;
    return has_history ? base : base - prev_dt - curr_dt;
}

// Snapshot of the opt-in inertialization-deficit state. `applied_duration` is
// the last blend duration returned by apply_deficit(), `deficit` is the
// outstanding time owed by interrupted fades, and `chain_count` is the number
// of consecutive interruptions in the current chain.
struct MontageInertializationStats {
    f32 applied_duration = 0.0f;
    f32 deficit = 0.0f;
    u32 chain_count = 0;
};


// rules below are from its observed behaviour, not copied source.
// the reference closes an interruption chain with a wall-clock timer. This port resets
// the chain on "no running transition" instead (blend_out_ > 0 &&
// stop_elapsed_ < blend_out_), so the slot's own clock stays authoritative and
// the behavior is deterministic for tests and simulation.

class MontageSlot {
public:
    void bind(const Skeleton* skeleton, const std::vector<Clip>* clips);

 // Starts `clip` from t=0. `blend_in` is unscaled seconds; zero switches
 // immediately. `play_rate` scales the clip clock only. Returns false for an
 // out-of-range clip or an unbound slot.
    bool play(u16 clip, f32 blend_in = 0.1f, bool loop = false, f32 play_rate = 1.0f);

 // Starts a montage asset at `section_index` (clamped to the first valid
 // section). The asset must remain alive while the slot plays it.
    bool play_asset(const MontageAsset& asset, u16 section_index = 0, f32 blend_in = 0.1f,
                    f32 play_rate = 1.0f);

 // Jumps to a section by name hash. Returns false when the section does not
 // exist or no asset is playing. The jump is recorded as a section change
 // and does not emit events that were skipped over.
    bool jump_to_section(u32 name_hash);
    bool jump_to_section_index(u16 section_index);

 // Fades the active montage out and deactivates it when the fade completes.
 // A zero blend_out drops it immediately.
    void stop(f32 blend_out = 0.1f);

 // v2 opt-in, UAF Montage dead blending). When enabled,

 // continue the source pose's motion briefly instead of snapping to the target.
 // `max_translation_velocity <= 0` keeps the plain linear fade (v1 behavior).
    void set_dead_blend(bool enabled, f32 max_translation_velocity = 1.0f) noexcept {
        dead_blend_ = enabled && max_translation_velocity > 0.0f;
        dead_blend_max_velocity_ = max_translation_velocity;
    }
    [[nodiscard]] bool dead_blend() const noexcept { return dead_blend_; }

 // v3 opt-in. When inertialization
 // fades keep interrupting each other, shorten the later fades by the time
 // left on the fade they cut short. Default OFF: the plain linear and
 // dead-blend fades are byte-identical to v2.
    void set_inertialization_deficit(bool enabled) noexcept {
        inertialization_deficit_enabled_ = enabled;
    }
    [[nodiscard]] bool inertialization_deficit_enabled() const noexcept {
        return inertialization_deficit_enabled_;
    }
    [[nodiscard]] MontageInertializationStats inertialization_stats() const noexcept {
        return {last_applied_duration_, deficit_, chain_count_};
    }

 // Drops the active montage without a fade.
    void reset();

    void update(f32 dt);

 // Samples the active clip (bind pose when inactive) into `out`.
    [[nodiscard]] bool sample(Pose& out) const;

    void set_mask(std::vector<f32> mask) { mask_ = std::move(mask); }
    [[nodiscard]] const std::vector<f32>& mask() const noexcept { return mask_; }

 // Builds an upper-body mask: 0 everywhere, 1 in the subtree rooted at
 // `spine_root`, and always 0 on the skeleton root. `include_root` controls
 // whether the spine bone itself receives weight.
    void set_upper_body_mask(const Skeleton& skeleton, BoneIndex spine_root, bool include_root = true);

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] bool stopping() const noexcept { return stopping_; }
    [[nodiscard]] bool finished() const noexcept { return finished_; }
    [[nodiscard]] u16 clip() const noexcept { return clip_; }
    [[nodiscard]] f32 time() const noexcept { return time_; }
    [[nodiscard]] f32 weight() const noexcept { return weight_; }
    [[nodiscard]] f32 play_rate() const noexcept { return play_rate_; }
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<Clip>* clips() const noexcept { return clips_; }

 // Section accessors. `section_index()` is kInvalidMontageSection for a
 // plain clip. `section_name()` returns 0 when there is no section.
    [[nodiscard]] const MontageAsset* asset() const noexcept { return asset_; }
    [[nodiscard]] u16 section_index() const noexcept { return section_; }
    [[nodiscard]] u32 section_name() const noexcept;
    [[nodiscard]] f32 section_start() const noexcept;
    [[nodiscard]] f32 section_end() const noexcept;

 // Section names entered since the previous call, in transition order.
 // Includes the initial section and loop-backs to the same section.
    [[nodiscard]] std::vector<u32> take_section_changes();

 // Appends events crossed since the previous update to `out`. The caller
 // dispatches after the final pose is composed. Editor-only / skipped-over
 // events are not emitted after a section jump.
    void collect_events(std::vector<AnimEvent>& out) const;

private:
    struct EventWindow {
        f32 from = 0.0f;
        f32 to = 0.0f;
    };

    [[nodiscard]] const Clip* clip_at(u16 index) const noexcept;
 // A stop fade is "running" until its blend-out elapses. Chain resets key
 // off this predicate rather than a wall-clock timer (see note).
    [[nodiscard]] bool running_transition() const noexcept {
        return blend_out_ > 0.0f && stop_elapsed_ < blend_out_;
    }
 // Chosen blend duration after applying the interruption deficit.
    f32 apply_deficit(f32 requested_duration);
    void tick_deficit(f32 dt);
    void advance_clock(f32 dt);
    void advance_sections(f32 move);
    bool enter_section(u16 index, bool record_change);
    bool advance_to_next_section();
    void push_section_change();

    const Skeleton* skeleton_ = nullptr;
    const std::vector<Clip>* clips_ = nullptr;
    const MontageAsset* asset_ = nullptr;
    u16 section_ = kInvalidMontageSection;

    u16 clip_ = kInvalidClip;
    f32 time_ = 0.0f;
    f32 previous_time_ = 0.0f;
    f32 blend_in_ = 0.0f;
    f32 blend_elapsed_ = 0.0f;
    f32 blend_out_ = 0.0f;
    f32 stop_elapsed_ = 0.0f;
    f32 stop_start_weight_ = 1.0f;
    bool dead_blend_ = false;
    f32 dead_blend_max_velocity_ = 0.0f;
    f32 last_delta_time_ = 0.0f;

 // Additive opt-in state: never consulted by the default-off fade paths.
    bool inertialization_deficit_enabled_ = false;
    f32 deficit_ = 0.0f;
    u32 chain_count_ = 0;
    f32 last_applied_duration_ = 0.0f;
    f32 weight_ = 0.0f;
    f32 play_rate_ = 1.0f;
    bool loop_ = false;
    bool active_ = false;
    bool stopping_ = false;
    bool finished_ = false;

 // Event windows survive the fade-out deactivation so the update that
 // finishes the slot still dispatches its final events once.
    mutable std::vector<EventWindow> event_windows_;
    mutable std::vector<u32> section_changes_;

    std::vector<f32> mask_;
};

} // namespace whale::anim
