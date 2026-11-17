#pragma once

#include "whale/core/Config.h"

#include <cstdint>
#include <map>
#include <queue>
#include <vector>

namespace whale {

// Backend-agnostic policy for "which GPU uploads may start this frame".
// It emits keys, never performs a GPU call: the asset/render layer executes the
// plan and calls complete() when the upload has actually finished.
//
// Behavior spec:
// * submit() deduplicates by key. A strictly older generation is dropped;
// an equal or newer one replaces the payload estimate and priority while
// keeping the original FIFO sequence, so a hot cell cannot starve others.
// * plan() orders by priority descending, then FIFO sequence ascending, and
// stops at max_items or when the next upload would exceed byte_budget.
// * Oversized requests are skipped while anything else fits, so they cannot
// block small uploads. If nothing fits at all, the top-priority item is
// emitted once so an oversized resource still makes progress.
// * plan() reuses the caller's vector capacity and does not mutate the queue;
// items stay pending until complete() or cancel().
//
// Generation-safe completion (opt-in, process-wide, default OFF):
// (do not stamp a compile result
// with a live compile id when its source changed in flight),
// Whale has no compile-id system, so the `generation
// already carried by UploadRequest is the analogue; there is no listener or
// transaction system either, so a small observer callback replaces the the reference
// watcher notification.
// With the gate ON, complete(key, generation) retires a pending upload only
// when the entry still holds that generation. A stale (older) or future
// (newer) mismatch leaves the entry intact and counts one stale completion;
// the observer, if installed, fires only then. With the gate OFF the legacy
// complete(key) path is byte-identical and the new counters stay at zero.
// Equal-generation refresh is intentionally allowed: two submits with the
// same generation but a newer payload/priority replace the entry, so one
// completion with that unchanged generation still succeeds (the reference "id unchanged"
// parity). Strictly older submissions are still rejected by submit().
struct UploadRequest {
    u64 key = 0;
    usize bytes = 0;
    i32 priority = 0;
    u64 generation = 0;
};

struct UploadPlanItem {
    u64 key = 0;
    usize bytes = 0;
    i32 priority = 0;
    u64 generation = 0;
};

struct UploadSchedulerStats {
    u64 submitted = 0;
    u64 superseded = 0;
    u64 cancelled = 0;
    u64 completed = 0;
    u64 planned = 0;
    u64 planned_bytes = 0;
    usize deferred_bytes = 0;
    u32 pending_items = 0;
    u32 last_plan_items = 0;
 // Generation-aware completion diagnostics; both stay zero on the legacy path.
    u64 accepted_completions = 0;
    u64 stale_completions = 0;
};

// Process-wide opt-in guard for generation-aware completion. Default OFF so
// existing hosts keep calling the legacy complete(key) with v1 behavior.
void set_generation_completion_enabled(bool enabled) noexcept;
[[nodiscard]] bool generation_completion_enabled() noexcept;

class UploadScheduler {
public:
 // Called with (key, pending_generation, completion_generation) on a real
 // stale rejection only: the key must still be pending and the gate ON.
    using StaleCompletionObserver = void (*)(u64 key, u64 pending_generation, u64 completion_generation);
    void set_byte_budget(usize bytes) noexcept { byte_budget_ = bytes; }
    [[nodiscard]] usize byte_budget() const noexcept { return byte_budget_; }
    void set_max_items(u32 max_items) noexcept { max_items_ = max_items; }
    [[nodiscard]] u32 max_items() const noexcept { return max_items_; }

    void submit(const UploadRequest& request);
    void cancel(u64 key);
    void complete(u64 key);
 // Gate ON: retire only when the pending generation still matches; otherwise
 // count a stale completion and notify the observer. Gate OFF: same as complete(key).
    void complete(u64 key, u64 generation);
    void clear();

 // Returns the number of items written to `out` (cleared first).
    u32 plan(std::vector<UploadPlanItem>& out);

    void set_stale_completion_observer(StaleCompletionObserver observer) noexcept {
        stale_observer_ = observer;
    }
    void reset_completion_counters() noexcept;

    [[nodiscard]] bool pending(u64 key) const;
    [[nodiscard]] const UploadSchedulerStats& stats() const noexcept { return stats_; }

private:
    struct Entry {
        UploadRequest request;
        u64 sequence = 0;
        u64 version = 0;
    };

    struct QueueItem {
        u64 key = 0;
        i32 priority = 0;
        u64 sequence = 0;
        u64 generation = 0;
        u64 version = 0; // bumped on every replacement to invalidate old heap entries
    };
    struct QueueLess {
        [[nodiscard]] bool operator()(const QueueItem& a, const QueueItem& b) const noexcept {
            if (a.priority != b.priority) {
                return a.priority < b.priority;
            }
            return a.sequence > b.sequence; // smaller sequence (older) wins ties
        }
    };

    std::map<u64, Entry> pending_;
    std::priority_queue<QueueItem, std::vector<QueueItem>, QueueLess> order_;
    u64 next_sequence_ = 0;
    u64 next_version_ = 0;
    usize deferred_bytes_ = 0;
    usize byte_budget_ = 0;
    u32 max_items_ = 0;
    UploadSchedulerStats stats_{};
    StaleCompletionObserver stale_observer_ = nullptr;

    void refresh_pending_stats() noexcept;
    void rebuild_order();
};

} // namespace whale
