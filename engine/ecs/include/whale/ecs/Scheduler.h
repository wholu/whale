#pragma once

// The ECS phase scheduler: runs a phase's processors over the archetype storage
// across worker threads while keeping what a run produces identical to a
// single-threaded run.
//
// Behavior contract: docs/design/ecs-scheduler-notes.md (Room A reference
// reading; two-room clean-room split). The scheduler is a dispatch layer, not a
// new owner: structural mutation stays behind `mutations_must_defer()` and the
// command buffer, observers keep their own delivery path, and the driver still
// decides when a phase runs.
//
// Determinism comes from three rules, all enforced in code rather than promised
// in a comment: a job is one chunk (never split, slots visited ascending), the
// worker count is a contiguous static split over job index, and the merge walks
// the per-worker buffers in job order so the flushed stream is the same stream
// a single-threaded run would produce.

#include "whale/ecs/CommandBuffer.h"
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Phases.h"
#include "whale/ecs/Query.h"

#include <functional>
#include <string>
#include <vector>

namespace whale::ecs {

// One unit of work: an archetype's chunk. A chunk is never split, and a worker
// visits its slots ascending.
struct PhaseJob {
    u32 archetype_id = kInvalidIndex;
    u32 chunk_id = kInvalidIndex;
    u32 first_slot = 0;
    u32 slot_count = 0;
};

// What a processor does with one slot. The scheduler walks a job's slots
// ascending and never splits a chunk; reads take (chunk, slot) addresses, and
// structural change goes through the job's command buffer.
using PhaseSlotFn = std::function<void(EntityManager& manager, u32 chunk, u32 slot,
                                       CommandBuffer& commands)>;

class PhaseScheduler {
public:
    PhaseScheduler(EntityManager& manager, ObserverManager* observers = nullptr);

    // Registers the query that builds a phase's job list, and the body that
    // runs per slot. An unregistered phase has no jobs and runs nothing.
    void set_phase_query(PhaseCoordinator::PhaseId phase, Query query);
    void set_phase_body(PhaseCoordinator::PhaseId phase, PhaseSlotFn body);

    // Runs the phase:
    //   * builds the job list once on this thread,
    //   * opens the processing window (so every worker defers mutation),
    //   * takes one observer lock for the whole phase,
    //   * dispatches the jobs to `worker_count` threads (1 = this thread),
    //   * merges the per-worker buffers in job order,
    //   * releases the lock, then flushes once.
    // Returns the number of jobs dispatched.
    u32 execute(PhaseCoordinator::PhaseId phase, u32 worker_count = 0);

    [[nodiscard]] u32 last_worker_count() const { return last_worker_count_; }
    [[nodiscard]] u32 last_job_count() const { return last_job_count_; }
    [[nodiscard]] u32 last_flush_count() const { return last_flush_count_; }
    [[nodiscard]] u32 last_flush_executed() const { return last_flush_executed_; }
    [[nodiscard]] bool last_deferred_mutation() const { return last_deferred_mutation_; }
    // The stream the phase flushed, as a deterministic fingerprint. Two runs
    // that produced the same fingerprint applied the same commands.
    [[nodiscard]] const std::string& last_stream() const { return last_stream_; }

private:
    struct PhaseEntry {
        Query query;
        PhaseSlotFn body;
    };

    [[nodiscard]] std::vector<PhaseJob> build_jobs(PhaseCoordinator::PhaseId phase) const;
    [[nodiscard]] u32 resolve_workers(u32 requested, u32 job_count) const;
    static void run_share(EntityManager& manager, const std::vector<PhaseJob>& jobs, u32 first,
                           u32 last, const PhaseSlotFn& body, CommandBuffer& commands);

    EntityManager& manager_;
    // The coordinator owns registration order and the trigger; the scheduler runs a
    // phase the coordinator handed it, so it keeps no coordinator state.
    ObserverManager* observers_;
    std::vector<PhaseEntry> phases_;
    u32 last_worker_count_ = 0;
    u32 last_job_count_ = 0;
    u32 last_flush_count_ = 0;
    u32 last_flush_executed_ = 0;
    bool last_deferred_mutation_ = false;
    std::string last_stream_;
};

} // namespace whale::ecs
