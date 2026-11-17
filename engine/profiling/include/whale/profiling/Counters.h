#pragma once

#include "whale/core/Config.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>

namespace whale::profiling {

// Process-wide render counters sampled by the benchmark harness.
//
// The RHI is the only layer that sees every draw, allocation, and pipeline compile, so it feeds
// these counters. They are header-only and always present: the hot path is one relaxed atomic
// add per draw, and the harness resets them at the start of every measured frame. Keeping the
// counters out of the renderer means pass code and synchronization stay untouched.
struct FrameCounters {
    u64 draws = 0;
    u64 instances = 0;
    u64 triangles = 0;
    u64 pipes_created = 0;
    f64 pipe_compile_ms = 0.0;
    f64 pipe_compile_max_ms = 0.0;
    u64 tracked_bytes = 0;
};

struct Counters {
    std::atomic<u64> draws{0};
    std::atomic<u64> instances{0};
    std::atomic<u64> triangles{0};
    std::atomic<u64> pipes_created{0};
    std::atomic<u64> pipe_compile_ns{0};
    std::atomic<u64> pipe_compile_max_ns{0};
    std::atomic<u64> tracked_bytes{0};
};

inline Counters& counters() {
    // Function-local static: one instance across every translation unit that includes this
    // header, including the static RHI library and the sample executable.
    static Counters instance;
    return instance;
}

// -------------------------------------------------------------------------------------------------
// Opt-in counter-op journal.
//

// TraceServices: equal-time ops keep arrival order (upper-bound insertion), an op stamped exactly
// at a frame-start belongs to the PREVIOUS frame, and cleared-every-frame counter resets are lazy.
// The tree;. Whale has no TraceServices analyzer, timeline
// or Stats op stream, so the analogue here is a bounded paged journal of counter ops plus lazy
// frame attribution at snapshot time. No trace-analysis subsystem is faked: this is an API seam
// on the existing profiling counters, opt-in and default OFF.
//
// Gate OFF is byte-identical to the legacy implementation: note_draw()/note_pipeline_compile()
// do the same relaxed atomic bumps, reset_frame_counters() zeroes unconditionally, and
// snapshot_counters() returns the legacy values. The legacy snapshot is kept below as an
// internal oracle (`legacy_snapshot_counters`) for gate-off parity checks.
//
// Gate ON: every draw/compile is stamped with a monotonic timestamp and an atomic arrival
// sequence, then appended IN ARRIVAL ORDER to preallocated pages. Frame boundaries are recorded
// without clearing anything. Snapshots replay only the ops attributed to a frame by
// upper_bound-style attribution: an op whose timestamp equals a boundary is ordered before that
// boundary's synthesized zero reset, so it lands in the previous frame. Late batches are
// attributed by their own timestamp, not by when they were appended.
// -------------------------------------------------------------------------------------------------

inline constexpr u32 k_counter_journal_page_size = 256;
inline constexpr u32 k_counter_journal_page_count = 8;
inline constexpr u32 k_counter_journal_capacity =
    k_counter_journal_page_size * k_counter_journal_page_count;
inline constexpr u32 k_counter_journal_max_boundaries = 64;

inline constexpr u8 k_counter_op_draw = 0;
inline constexpr u8 k_counter_op_pipeline = 1;

struct CounterJournalStats {
    u64 journaled_ops = 0;           // ops accepted into bounded pages
    u64 pages_allocated = 0;         // pages allocated once at enable (bounded)
    u64 late_attributions = 0;       // ops appended after a boundary they belong before
    u64 boundary_equal_decisions = 0;// ops stamped exactly at the latest boundary
    u64 dropped_ops = 0;             // ops refused because the journal is full
    u64 empty_frame_snapshots = 0;   // snapshots of cleared-every-frame counters with no ops
};

// Diagnostic view of one journal slot, in arrival order. `kind` is k_counter_op_*; `a`/`b` are
// (primitives, instances) for draws and (nanoseconds, 0) for pipeline compiles.
struct CounterJournalOpView {
    u64 timestamp = 0;
    u64 sequence = 0;
    u8 kind = 0;
    u64 a = 0;
    u64 b = 0;
    bool committed = false;
};

namespace detail {

struct CounterJournalOp {
    std::atomic<bool> committed{false};
    u64 timestamp = 0;
    u64 sequence = 0;
    u8 kind = 0;
    u64 a = 0;
    u64 b = 0;
};

struct CounterJournal {
    std::atomic<bool> enabled{false};
    std::atomic<u64> test_timestamp{0}; // 0 = live monotonic clock; test seam otherwise
    std::atomic<u64> sequence{0};

    // All pages are allocated once by set_counter_journal_enabled(true) (or by an explicit
    // reset/snapshot helper), never by note_draw(). Slots are claimed by an atomic index and
    // published with a release store to `committed`; an index is written by exactly one caller.
    std::unique_ptr<CounterJournalOp[]> pages;
    std::atomic<u32> count{0};

    std::atomic<u32> boundary_count{0};
    std::atomic<u64> boundaries[k_counter_journal_max_boundaries];
    std::atomic<bool> boundary_committed[k_counter_journal_max_boundaries];
    std::atomic<u64> last_boundary_ts{0};

    std::atomic<u64> journaled_ops{0};
    std::atomic<u64> pages_allocated{0};
    std::atomic<u64> late_attributions{0};
    std::atomic<u64> boundary_equal_decisions{0};
    std::atomic<u64> dropped_ops{0};
    std::atomic<u64> empty_frame_snapshots{0};
};

inline CounterJournal& counter_journal() {
    static CounterJournal instance;
    return instance;
}

inline void ensure_counter_journal_pages() {
    CounterJournal& journal = counter_journal();
    if (!journal.pages) {
        journal.pages.reset(new CounterJournalOp[k_counter_journal_capacity]);
        journal.pages_allocated.fetch_add(k_counter_journal_page_count, std::memory_order_relaxed);
        // std::atomic's default constructor does not guarantee a value in every language mode.
        for (u32 index = 0; index < k_counter_journal_max_boundaries; ++index) {
            journal.boundaries[index].store(0, std::memory_order_relaxed);
            journal.boundary_committed[index].store(false, std::memory_order_relaxed);
        }
    }
}

inline u64 counter_timestamp() {
    CounterJournal& journal = counter_journal();
    const u64 override = journal.test_timestamp.load(std::memory_order_relaxed);
    if (override != 0) {
        return override;
    }
    return static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
}

inline void append_counter_op(u8 kind, u64 timestamp, u64 a, u64 b) {
    CounterJournal& journal = counter_journal();
    const u64 sequence = journal.sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    const u64 last_boundary = journal.last_boundary_ts.load(std::memory_order_relaxed);
    if (journal.boundary_count.load(std::memory_order_relaxed) != 0) {
        if (timestamp == last_boundary) {
            journal.boundary_equal_decisions.fetch_add(1, std::memory_order_relaxed);
        }
        if (timestamp <= last_boundary) {
            journal.late_attributions.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const u32 index = journal.count.fetch_add(1, std::memory_order_relaxed);
    if (index >= k_counter_journal_capacity) {
        journal.dropped_ops.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    CounterJournalOp& slot = journal.pages[index];
    slot.timestamp = timestamp;
    slot.sequence = sequence;
    slot.kind = kind;
    slot.a = a;
    slot.b = b;
    slot.committed.store(true, std::memory_order_release);
    journal.journaled_ops.fetch_add(1, std::memory_order_relaxed);
}

inline void append_counter_boundary(u64 timestamp) {
    CounterJournal& journal = counter_journal();
    const u32 index = journal.boundary_count.fetch_add(1, std::memory_order_relaxed);
    if (index >= k_counter_journal_max_boundaries) {
        journal.dropped_ops.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    journal.boundaries[index].store(timestamp, std::memory_order_relaxed);
    journal.boundary_committed[index].store(true, std::memory_order_release);
    // Late detection uses the newest boundary. Boundaries normally arrive monotonically; max
    // keeps the diagnostic well-defined if a test drives a non-monotonic sequence.
    u64 observed = journal.last_boundary_ts.load(std::memory_order_relaxed);
    while (timestamp > observed &&
           !journal.last_boundary_ts.compare_exchange_weak(observed, timestamp,
                                                           std::memory_order_relaxed)) {
    }
}

// Frame index of an op: the number of boundaries STRICTLY less than its timestamp. An op
// stamped exactly at a boundary therefore belongs to the frame before it; the synthesized zero
// reset for that boundary follows the op. This is the upper-bound/arrival-order rule.
inline u32 counter_frame_for_timestamp(u64 timestamp) {
    CounterJournal& journal = counter_journal();
    const u32 count = std::min(journal.boundary_count.load(std::memory_order_acquire),
                               k_counter_journal_max_boundaries);
    u32 frame = 0;
    for (u32 index = 0; index < count; ++index) {
        // A boundary whose slot is not published yet cannot move an op to the next frame.
        if (!journal.boundary_committed[index].load(std::memory_order_acquire)) {
            continue;
        }
        if (journal.boundaries[index].load(std::memory_order_relaxed) < timestamp) {
            ++frame;
        }
    }
    return frame;
}

} // namespace detail

inline void set_counter_journal_enabled(bool enabled) {
    detail::CounterJournal& journal = detail::counter_journal();
    if (enabled) {
        // Allocate before publishing the gate so the hot path never allocates.
        detail::ensure_counter_journal_pages();
    }
    journal.enabled.store(enabled, std::memory_order_release);
}

[[nodiscard]] inline bool counter_journal_enabled() {
    return detail::counter_journal().enabled.load(std::memory_order_acquire);
}

// Test/diagnostic seam: a nonzero value pins the timestamp used by the next ops and boundaries
// (0 restores the live steady clock). Production callers leave this at 0.
inline void set_counter_test_timestamp(u64 timestamp) {
    detail::counter_journal().test_timestamp.store(timestamp, std::memory_order_relaxed);
}

[[nodiscard]] inline u64 counter_test_timestamp() {
    return detail::counter_journal().test_timestamp.load(std::memory_order_relaxed);
}

// Clears journal slots, boundaries and sequence. Requires quiescence (no concurrent draw or
// reset); it is a test/setup seam, not a per-frame operation.
inline void reset_counter_journal() {
    detail::CounterJournal& journal = detail::counter_journal();
    if (journal.pages) {
        for (u32 index = 0; index < k_counter_journal_capacity; ++index) {
            journal.pages[index].committed.store(false, std::memory_order_relaxed);
        }
    }
    journal.count.store(0, std::memory_order_release);
    journal.boundary_count.store(0, std::memory_order_release);
    journal.last_boundary_ts.store(0, std::memory_order_release);
    journal.sequence.store(0, std::memory_order_release);
    for (u32 index = 0; index < k_counter_journal_max_boundaries; ++index) {
        journal.boundaries[index].store(0, std::memory_order_relaxed);
        journal.boundary_committed[index].store(false, std::memory_order_relaxed);
    }
}

inline void reset_counter_journal_stats() {
    detail::CounterJournal& journal = detail::counter_journal();
    journal.journaled_ops.store(0, std::memory_order_relaxed);
    journal.pages_allocated.store(0, std::memory_order_relaxed);
    journal.late_attributions.store(0, std::memory_order_relaxed);
    journal.boundary_equal_decisions.store(0, std::memory_order_relaxed);
    journal.dropped_ops.store(0, std::memory_order_relaxed);
    journal.empty_frame_snapshots.store(0, std::memory_order_relaxed);
}

// Unconditionally zeroes every live atomic counter, including tracked_bytes, without recording
// a frame boundary. Test/setup seam only: production resets go through reset_frame_counters().
inline void reset_counter_values_for_test() {
    Counters& state = counters();
    state.draws.store(0, std::memory_order_relaxed);
    state.instances.store(0, std::memory_order_relaxed);
    state.triangles.store(0, std::memory_order_relaxed);
    state.pipes_created.store(0, std::memory_order_relaxed);
    state.pipe_compile_ns.store(0, std::memory_order_relaxed);
    state.pipe_compile_max_ns.store(0, std::memory_order_relaxed);
    state.tracked_bytes.store(0, std::memory_order_relaxed);
}

[[nodiscard]] inline CounterJournalStats counter_journal_stats() {
    detail::CounterJournal& journal = detail::counter_journal();
    CounterJournalStats stats;
    stats.journaled_ops = journal.journaled_ops.load(std::memory_order_relaxed);
    stats.pages_allocated = journal.pages_allocated.load(std::memory_order_relaxed);
    stats.late_attributions = journal.late_attributions.load(std::memory_order_relaxed);
    stats.boundary_equal_decisions =
        journal.boundary_equal_decisions.load(std::memory_order_relaxed);
    stats.dropped_ops = journal.dropped_ops.load(std::memory_order_relaxed);
    stats.empty_frame_snapshots = journal.empty_frame_snapshots.load(std::memory_order_relaxed);
    return stats;
}

[[nodiscard]] inline u32 counter_journal_op_count() {
    return std::min(detail::counter_journal().count.load(std::memory_order_acquire),
                    k_counter_journal_capacity);
}

[[nodiscard]] inline CounterJournalOpView counter_journal_op(u32 index) {
    CounterJournalOpView view;
    detail::CounterJournal& journal = detail::counter_journal();
    if (!journal.pages || index >= counter_journal_op_count()) {
        return view;
    }
    const detail::CounterJournalOp& slot = journal.pages[index];
    if (!slot.committed.load(std::memory_order_acquire)) {
        return view;
    }
    view.timestamp = slot.timestamp;
    view.sequence = slot.sequence;
    view.kind = slot.kind;
    view.a = slot.a;
    view.b = slot.b;
    view.committed = true;
    return view;
}

[[nodiscard]] inline u32 counter_frame_boundary_count() {
    return std::min(detail::counter_journal().boundary_count.load(std::memory_order_acquire),
                    k_counter_journal_max_boundaries);
}

[[nodiscard]] inline u64 counter_frame_boundary(u32 index) {
    detail::CounterJournal& journal = detail::counter_journal();
    if (index >= counter_frame_boundary_count() ||
        !journal.boundary_committed[index].load(std::memory_order_acquire)) {
        return 0;
    }
    return journal.boundaries[index].load(std::memory_order_relaxed);
}

// Internal oracle for gate-off parity: exactly the legacy atomic snapshot.
[[nodiscard]] inline FrameCounters legacy_snapshot_counters() {
    Counters& state = counters();
    FrameCounters snapshot;
    snapshot.draws = state.draws.load(std::memory_order_relaxed);
    snapshot.instances = state.instances.load(std::memory_order_relaxed);
    snapshot.triangles = state.triangles.load(std::memory_order_relaxed);
    snapshot.pipes_created = state.pipes_created.load(std::memory_order_relaxed);
    snapshot.pipe_compile_ms =
        static_cast<f64>(state.pipe_compile_ns.load(std::memory_order_relaxed)) / 1.0e6;
    snapshot.pipe_compile_max_ms =
        static_cast<f64>(state.pipe_compile_max_ns.load(std::memory_order_relaxed)) / 1.0e6;
    snapshot.tracked_bytes = state.tracked_bytes.load(std::memory_order_relaxed);
    return snapshot;
}

// Lazily computes the value of the cleared-every-frame counters for one journal frame. Frame 0
// covers ops up to the first boundary; frame N (N > 0) covers (boundary[N-1], boundary[N]];
// the in-progress frame (N == boundary count) covers everything after the last boundary.
// With no ops there are no value entries: every cleared counter simply reads zero.
[[nodiscard]] inline FrameCounters snapshot_counters_for_frame(u32 frame_index) {
    FrameCounters out;
    detail::CounterJournal& journal = detail::counter_journal();
    u64 compile_ns = 0;
    u64 compile_max_ns = 0;
    u32 selected = 0;
    const u32 total = counter_journal_op_count();
    for (u32 index = 0; index < total; ++index) {
        const CounterJournalOpView op = counter_journal_op(index);
        if (!op.committed || detail::counter_frame_for_timestamp(op.timestamp) != frame_index) {
            continue;
        }
        ++selected;
        if (op.kind == k_counter_op_draw) {
            out.draws += 1;
            out.instances += op.b;
            out.triangles += (op.a / 3) * op.b;
        } else if (op.kind == k_counter_op_pipeline) {
            out.pipes_created += 1;
            compile_ns += op.a;
            compile_max_ns = std::max(compile_max_ns, op.a);
        }
    }
    out.pipe_compile_ms = static_cast<f64>(compile_ns) / 1.0e6;
    out.pipe_compile_max_ms = static_cast<f64>(compile_max_ns) / 1.0e6;
    // tracked_bytes is not a cleared-every-frame counter: it stays live under the gate.
    out.tracked_bytes = counters().tracked_bytes.load(std::memory_order_relaxed);
    if (selected == 0) {
        journal.empty_frame_snapshots.fetch_add(1, std::memory_order_relaxed);
    }
    return out;
}

inline void reset_frame_counters() {
    if (counter_journal_enabled()) {
        // Lazy reset: record a boundary only; values are recomputed at snapshot time.
        detail::append_counter_boundary(detail::counter_timestamp());
        return;
    }
    Counters& state = counters();
    state.draws.store(0, std::memory_order_relaxed);
    state.instances.store(0, std::memory_order_relaxed);
    state.triangles.store(0, std::memory_order_relaxed);
    state.pipes_created.store(0, std::memory_order_relaxed);
    state.pipe_compile_ns.store(0, std::memory_order_relaxed);
    state.pipe_compile_max_ns.store(0, std::memory_order_relaxed);
}

inline void note_draw(u64 primitive_vertices_or_indices, u64 instance_count, bool indexed) {
    if (instance_count == 0) {
        return;
    }
    if (counter_journal_enabled()) {
        detail::append_counter_op(k_counter_op_draw, detail::counter_timestamp(),
                                  primitive_vertices_or_indices, instance_count);
        return;
    }
    Counters& state = counters();
    state.draws.fetch_add(1, std::memory_order_relaxed);
    state.instances.fetch_add(instance_count, std::memory_order_relaxed);
    state.triangles.fetch_add((primitive_vertices_or_indices / 3) * instance_count,
                              std::memory_order_relaxed);
    (void)indexed;
}

inline void note_pipeline_compile(f64 milliseconds) {
    const u64 nanos = static_cast<u64>(milliseconds * 1.0e6);
    if (counter_journal_enabled()) {
        detail::append_counter_op(k_counter_op_pipeline, detail::counter_timestamp(), nanos, 0);
        return;
    }
    Counters& state = counters();
    state.pipes_created.fetch_add(1, std::memory_order_relaxed);
    state.pipe_compile_ns.fetch_add(nanos, std::memory_order_relaxed);

    u64 previous = state.pipe_compile_max_ns.load(std::memory_order_relaxed);
    while (nanos > previous &&
           !state.pipe_compile_max_ns.compare_exchange_weak(previous, nanos, std::memory_order_relaxed)) {
    }
}

inline void note_allocation(u64 bytes) {
    if (bytes != 0) {
        counters().tracked_bytes.fetch_add(bytes, std::memory_order_relaxed);
    }
}

inline void note_deallocation(u64 bytes) {
    if (bytes != 0) {
        counters().tracked_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    }
}

[[nodiscard]] inline u64 tracked_bytes() {
    return counters().tracked_bytes.load(std::memory_order_relaxed);
}

[[nodiscard]] inline FrameCounters snapshot_counters() {
    if (counter_journal_enabled()) {
        detail::ensure_counter_journal_pages();
        return snapshot_counters_for_frame(counter_frame_boundary_count());
    }
    return legacy_snapshot_counters();
}

// RAII timer installed by RHI::Device::create_pipeline so the harness can attribute shader
// compilation hitches to the frame that caused them.
struct PipelineTimer {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    PipelineTimer() = default;
    PipelineTimer(const PipelineTimer&) = delete;
    PipelineTimer& operator=(const PipelineTimer&) = delete;
    ~PipelineTimer() {
        const f64 milliseconds =
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
        note_pipeline_compile(milliseconds);
    }
};

} // namespace whale::profiling
