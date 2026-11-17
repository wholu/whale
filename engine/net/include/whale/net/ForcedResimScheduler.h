#pragma once

#include "whale/core/Config.h"

#include <limits>

namespace whale::net {

// ---------------------------------------------------------------------------
// Opt-in forced-resimulation scheduling.
//


//
// Every field is inert until `simulate_corrections` is set. Latency alone must
// never enable the feature: a caller can leave latency_ms > 0 and still get no
// scheduling at all.
// ---------------------------------------------------------------------------
struct ForcedResimConfig {
    bool simulate_corrections = false;
    f32 latency_ms = 60.0f;
    f32 latency_gt_frames = 2.4f;
    f32 interval_ms = 1000.0f / 30.0f;
};

// Stateful decision helper. Given a monotonically advancing frame counter, a
// step duration, and a caller-measured dispatch gap, decides whether the
// current frame is a forced correction frame and, when it is, returns the
// rewind target frame.
//
// Frame counters are u32 and may wrap. The scheduler never compares two u32
// frames as if they were signed; wrap-safe unsigned deltas are used for
// elapsed time, and an explicit generation (epoch) is bumped on rewind restart
// so a backwards jump cannot be mistaken for elapsed time.
class ForcedResimScheduler {
public:
    // Sentinel returned by poll() when this frame is NOT a forced resim frame.
    // 0xFFFFFFFF is chosen so a legitimate target frame (including 0) is never
    // confused with "no schedule".
    static constexpr u32 kInvalidFrame = std::numeric_limits<u32>::max();

    // EMA weight applied to each new dispatch-gap sample (30-frame EMA).
    static constexpr f32 kEmaAlpha = 1.0f / 30.0f;

    // Enables with `config.simulate_corrections` as the ONLY switch, and resets
    // runtime state so re-enabling never charges time from the disabled period.
    void enable(const ForcedResimConfig& config);

    // Disables and resets runtime state. No accumulated gap survives disable.
    void disable() noexcept;

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    // Explicit rewind-restart signal ("epoch bump"). The next valid poll fires
    // once and re-bases timing. Normal u32 wrap-around is detected internally
    // and does not need this call.
    void note_rewind_restart() noexcept;

    // Returns the rewind target frame on a scheduled frame, otherwise
    // kInvalidFrame. Non-positive / non-finite step resets internal state.
    [[nodiscard]] u32 poll(u32 current_frame, f32 step_seconds, u32 dispatch_gap_steps);

    // Clears EMA, last frame, and interval while preserving the enable bit.
    void reset_runtime_state() noexcept;

    [[nodiscard]] u32 generation() const noexcept { return generation_; }
    [[nodiscard]] u32 interval_steps() const noexcept { return interval_steps_; }
    [[nodiscard]] f32 smoothed_dispatch_steps() const noexcept { return smoothed_dispatch_steps_; }
    [[nodiscard]] u32 last_frame() const noexcept { return last_frame_; }
    [[nodiscard]] bool seeded() const noexcept { return seeded_; }
    [[nodiscard]] const ForcedResimConfig& config() const noexcept { return config_; }

    // -----------------------------------------------------------------------
    // Opt-in "stop resims feeding themselves" guard,

    // every counter below are exactly the pre-feature path; no wire/ABI/save
    // change and no per-instance data is added.
    //
    // Whale has no Cadence capture objects or per-capture opaque-state folds.
    // The analogue here is a bounded ring of folded (target, fire_frame) spans
    // plus a blended frame judge. The literal per-capture opaque-state judge

    // is deliberately NOT faked.
    // -----------------------------------------------------------------------

    // Process-wide switch. Existing instances see the change on their next poll.
    static void set_folded_restart_guard(bool enabled) noexcept;
    [[nodiscard]] static bool folded_restart_guard() noexcept;

    // Clears the bounded span ring and all four counters. The switch survives.
    static void reset_folded_restart_state() noexcept;

    [[nodiscard]] static u64 folded_spans_recorded() noexcept;
    [[nodiscard]] static u64 blended_judge_reads() noexcept;
    [[nodiscard]] static u64 folded_refusals() noexcept;
    [[nodiscard]] static u64 folded_clears() noexcept;
    [[nodiscard]] static u32 active_folded_spans() noexcept;
    static constexpr u32 kFoldedSpanCapacity = 64u;

    // True when `frame` lies in any currently latched folded span (wrap-safe
    // unsigned modular distances, never signed frame comparisons).
    [[nodiscard]] static bool in_folded_span(u32 frame) noexcept;

    // Clamped blended target for a frame inside a folded span:
    //   alpha   = (frame - target) / (fire_frame - target)
    //   blended = target + alpha * (fire_frame - target)
    // computed in wrap-safe unsigned delta space, so the result is finite and
    // clamped to the span (in unwrapped coordinates). Outside the latch the
    // frame is returned unchanged. A read is counted only while the gate is on.
    [[nodiscard]] static f32 judge_target(u32 frame) noexcept;

    // Records one folded span in arrival order. Every fired poll calls this;
    // it is public so tests can model a u32-wrapped (target, fire_frame) pair
    // that compute_target()'s non-wrap clamp cannot emit today. No-op OFF.
    static void record_folded_span(u32 target, u32 fire_frame) noexcept;

private:
    [[nodiscard]] u32 compute_target(u32 current_frame, f32 step_ms) const;

    ForcedResimConfig config_{};
    bool enabled_ = false;
    bool seeded_ = false;
    bool have_last_ = false;
    bool restart_pending_ = false;
    f32 smoothed_dispatch_steps_ = 0.0f;
    u32 last_frame_ = 0;
    u32 generation_ = 0;
    u32 interval_steps_ = 0;
};

} // namespace whale::net
