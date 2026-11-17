#include "whale/net/ForcedResimScheduler.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::net {

// ---------------------------------------------------------------------------
// Folded-resim self-feeding guard,
// ). All state below is file-local and process-wide:
// no ForcedResimScheduler object layout, wire, ABI or save format changes.
//
// A fired poll folds the frames (target, fire_frame). A later poll whose target
// lands inside an unfreshened fold is refused with kInvalidFrame so the host
// chain (NetPrediction.cpp:404 -> replay_pending/settle_replays) applies no
// extra replay. Only a restart whose target falls OUTSIDE every recorded fold
// is treated as a genuine fresh-authority restart and clears the latch; a bare
// restart at the same target stays refused and leaves the latch intact.
// ---------------------------------------------------------------------------
namespace {

constexpr f32 kMsPerSecond = 1000.0f;

struct FoldedSpan {
    u32 target = 0u;
    u32 fire_frame = 0u;
};

bool g_folded_guard = false;
FoldedSpan g_folded_spans[ForcedResimScheduler::kFoldedSpanCapacity]{};
u32 g_folded_count = 0u;
u32 g_folded_write = 0u; // next slot; ring is overwritten oldest-first
u64 g_folded_spans_recorded = 0u;
u64 g_blended_judge_reads = 0u;
u64 g_folded_refusals = 0u;
u64 g_folded_clears = 0u;

// Both operands are u32 modular distances. No signed frame comparison is used
// anywhere in the latch, so a span straddling 0xFFFFFFFF -> 0 behaves like any
// other span.
[[nodiscard]] bool folded_contains(const FoldedSpan& span, u32 frame) noexcept {
    return (frame - span.target) <= (span.fire_frame - span.target);
}

[[nodiscard]] u32 folded_oldest_index() noexcept {
    return (g_folded_write + ForcedResimScheduler::kFoldedSpanCapacity - g_folded_count) %
           ForcedResimScheduler::kFoldedSpanCapacity;
}

// Newest-first: a re-fire is judged against the most recent fold that contains
// it. Iteration order is arrival order with the ring's wrap accounted for.
[[nodiscard]] const FoldedSpan* folded_find(u32 frame) noexcept {
    const u32 oldest = folded_oldest_index();
    for (u32 n = g_folded_count; n > 0u; --n) {
        const u32 index = (oldest + n - 1u) % ForcedResimScheduler::kFoldedSpanCapacity;
        if (folded_contains(g_folded_spans[index], frame)) {
            return &g_folded_spans[index];
        }
    }
    return nullptr;
}

// A backwards delta whose magnitude straddles half the u32 range is a forward
// wrap (e.g. 0xFFFFFFF0 -> 0x10), not a rewind restart. We compare a 64-bit
// signed difference; the two u32 frame values are never compared as signed.
constexpr i64 kWrapHalfSpan = static_cast<i64>(1u) << 31;

[[nodiscard]] u32 clamp_to_u32(f32 value) {
    if (!std::isfinite(value) || value <= 0.0f) {
        return 0u;
    }
    const f32 max_value = static_cast<f32>(std::numeric_limits<u32>::max());
    if (value >= max_value) {
        return std::numeric_limits<u32>::max();
    }
    return static_cast<u32>(value);
}

// Single decision point for all three fire paths in poll(). With the gate OFF
// it is a pure pass-through and touches no state, keeping the legacy path
// byte-for-byte identical.
[[nodiscard]] u32 finalize_fire(u32 fire_frame, u32 target, bool from_restart) noexcept {
    if (!g_folded_guard || target == ForcedResimScheduler::kInvalidFrame) {
        return target;
    }
    if (folded_find(target) != nullptr) {
        // Use the blended judge rather than the stale fold start for the
        // refusal decision; the host chain sees kInvalidFrame and applies no
        // replay for this poll.
        (void)ForcedResimScheduler::judge_target(target);
        ++g_folded_refusals;
        return ForcedResimScheduler::kInvalidFrame;
    }
    if (from_restart && g_folded_count != 0u) {
        // Only a fresh-authority restart (explicit note_rewind_restart or a
        // detected new generation) whose target is outside every fold freshens
        // the latch. A bare restart at the same target was refused above and
        // deliberately leaves the folds intact.
        g_folded_count = 0u;
        g_folded_write = 0u;
        ++g_folded_clears;
    }
    ForcedResimScheduler::record_folded_span(target, fire_frame);
    return target;
}

} // namespace

void ForcedResimScheduler::enable(const ForcedResimConfig& config) {
    config_ = config;
    // The enable switch is INDEPENDENT of latency. A non-zero latency alone
    // leaves the scheduler disabled.
    enabled_ = config_.simulate_corrections;
    reset_runtime_state();
}

void ForcedResimScheduler::disable() noexcept {
    enabled_ = false;
    reset_runtime_state();
}

void ForcedResimScheduler::reset_runtime_state() noexcept {
    seeded_ = false;
    have_last_ = false;
    restart_pending_ = false;
    smoothed_dispatch_steps_ = 0.0f;
    last_frame_ = 0;
    interval_steps_ = 0;
}

void ForcedResimScheduler::note_rewind_restart() noexcept {
    ++generation_;
    restart_pending_ = true;
}

u32 ForcedResimScheduler::poll(u32 current_frame, f32 step_seconds, u32 dispatch_gap_steps) {
    if (!enabled_ || !std::isfinite(step_seconds) || step_seconds <= 0.0f) {
        // Disable or an invalid step must not leave any state that could be
        // charged as elapsed time when the feature is re-enabled.
        reset_runtime_state();
        return kInvalidFrame;
    }

    const f32 step_ms = step_seconds * kMsPerSecond;
    if (!std::isfinite(step_ms) || step_ms <= 0.0f) {
        reset_runtime_state();
        return kInvalidFrame;
    }

    // Interval in steps is ROUNDED, not ceiled. Clamp to at least one step so a
    // very large interval_ms still fires periodically.
    const f32 interval_ratio = config_.interval_ms / step_ms;
    interval_steps_ = std::max(1u, clamp_to_u32(std::round(interval_ratio)));

    // 30-frame EMA of the dispatch gap, seeded on the first valid sample.
    const f32 sample = static_cast<f32>(dispatch_gap_steps);
    if (!seeded_) {
        smoothed_dispatch_steps_ = sample;
        seeded_ = true;
    } else {
        smoothed_dispatch_steps_ += (sample - smoothed_dispatch_steps_) * kEmaAlpha;
    }

    // Explicit restart signal wins over any numeric relationship between the
    // frames: fire once and re-base.
    if (restart_pending_) {
        restart_pending_ = false;
        last_frame_ = current_frame;
        have_last_ = true;
        return finalize_fire(current_frame, compute_target(current_frame, step_ms), true);
    }

    if (!have_last_) {
        // First valid poll after (re-)enable: seed the frame base. No elapsed
        // time from before enable is ever charged.
        last_frame_ = current_frame;
        have_last_ = true;
        return kInvalidFrame;
    }

    // Rewind-restart detection. A moderate backwards jump is a restart (new
    // epoch, fire once, re-base). A near-2^32 negative delta is a forward u32
    // wrap and is handled by the wrap-safe unsigned elapsed path below.
    const i64 delta = static_cast<i64>(current_frame) - static_cast<i64>(last_frame_);
    if (delta < 0 && delta > -kWrapHalfSpan) {
        ++generation_;
        last_frame_ = current_frame;
        return finalize_fire(current_frame, compute_target(current_frame, step_ms), true);
    }

    // Wrap-safe elapsed time within the current epoch.
    const u32 elapsed = current_frame - last_frame_;
    if (elapsed < interval_steps_) {
        return kInvalidFrame;
    }

    // Advance the last-forced frame: keep the periodic cadence with
    // `last + interval`, but re-base with `current - interval` so a long gap
    // releases at most one catch-up resim instead of a burst.
    const u32 stepped = last_frame_ + interval_steps_;
    const u32 rebased = current_frame - interval_steps_;
    last_frame_ = std::max(stepped, rebased);
    return finalize_fire(current_frame, compute_target(current_frame, step_ms), false);
}

u32 ForcedResimScheduler::compute_target(u32 current_frame, f32 step_ms) const {
    const f32 latency_steps = config_.latency_ms / step_ms;
    f32 depth = std::ceil(latency_steps + config_.latency_gt_frames * smoothed_dispatch_steps_);
    if (!std::isfinite(depth) || depth < 1.0f) {
        depth = 1.0f;
    }
    const u32 depth_steps = clamp_to_u32(depth);
    return current_frame >= depth_steps ? (current_frame - depth_steps) : 0u;
}

void ForcedResimScheduler::set_folded_restart_guard(bool enabled) noexcept {
    g_folded_guard = enabled;
    if (!enabled) {
        // Turning the guard off must leave no latent state for a later enable.
        reset_folded_restart_state();
    }
}

bool ForcedResimScheduler::folded_restart_guard() noexcept { return g_folded_guard; }

void ForcedResimScheduler::reset_folded_restart_state() noexcept {
    g_folded_spans_recorded = 0u;
    g_blended_judge_reads = 0u;
    g_folded_refusals = 0u;
    g_folded_clears = 0u;
    g_folded_count = 0u;
    g_folded_write = 0u;
    for (FoldedSpan& span : g_folded_spans) {
        span = FoldedSpan{};
    }
}

u64 ForcedResimScheduler::folded_spans_recorded() noexcept { return g_folded_spans_recorded; }

u64 ForcedResimScheduler::blended_judge_reads() noexcept { return g_blended_judge_reads; }

u64 ForcedResimScheduler::folded_refusals() noexcept { return g_folded_refusals; }

u64 ForcedResimScheduler::folded_clears() noexcept { return g_folded_clears; }

u32 ForcedResimScheduler::active_folded_spans() noexcept { return g_folded_count; }

bool ForcedResimScheduler::in_folded_span(u32 frame) noexcept {
    if (!g_folded_guard) {
        return false;
    }
    return folded_find(frame) != nullptr;
}

f32 ForcedResimScheduler::judge_target(u32 frame) noexcept {
    if (!g_folded_guard) {
        return static_cast<f32>(frame);
    }
    ++g_blended_judge_reads;
    const FoldedSpan* const span = folded_find(frame);
    if (span == nullptr) {
        return static_cast<f32>(frame);
    }
    const u32 span_length = span->fire_frame - span->target; // unsigned wrap-safe delta
    if (span_length == 0u) {
        return static_cast<f32>(span->target);
    }
    const u32 offset = frame - span->target; // <= span_length when contained
    const f32 alpha = std::clamp(static_cast<f32>(offset) / static_cast<f32>(span_length),
                                 0.0f, 1.0f);
    const f32 lower = static_cast<f32>(span->target);
    const f32 upper = lower + static_cast<f32>(span_length);
    const f32 blended = lower + alpha * static_cast<f32>(span_length);
    if (!std::isfinite(blended)) {
        return lower;
    }
    return std::clamp(blended, lower, upper);
}

void ForcedResimScheduler::record_folded_span(u32 target, u32 fire_frame) noexcept {
    if (!g_folded_guard || target == kInvalidFrame) {
        return;
    }
    g_folded_spans[g_folded_write] = FoldedSpan{target, fire_frame};
    g_folded_write = (g_folded_write + 1u) % kFoldedSpanCapacity;
    g_folded_count = std::min(g_folded_count + 1u, kFoldedSpanCapacity);
    ++g_folded_spans_recorded;
}

} // namespace whale::net
