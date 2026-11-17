#include "whale/ecs/Scheduler.h"

#include "whale/core/Log.h"

#include <memory>
#include <thread>
#include <vector>

namespace whale::ecs {

PhaseScheduler::PhaseScheduler(EntityManager& manager, ObserverManager* observers)
    : manager_(manager), observers_(observers) {}

void PhaseScheduler::set_phase_query(PhaseCoordinator::PhaseId phase, Query query) {
    if (phases_.size() <= static_cast<std::size_t>(phase)) {
        phases_.resize(static_cast<std::size_t>(phase) + 1);
    }
    phases_[static_cast<std::size_t>(phase)].query = query;
}

void PhaseScheduler::set_phase_body(PhaseCoordinator::PhaseId phase, PhaseSlotFn body) {
    if (phases_.size() <= static_cast<std::size_t>(phase)) {
        phases_.resize(static_cast<std::size_t>(phase) + 1);
    }
    phases_[static_cast<std::size_t>(phase)].body = std::move(body);
}

std::vector<PhaseJob> PhaseScheduler::build_jobs(PhaseCoordinator::PhaseId phase) const {
    std::vector<PhaseJob> jobs;
    if (static_cast<std::size_t>(phase) >= phases_.size()) {
        return jobs;
    }
    const PhaseEntry& entry = phases_[static_cast<std::size_t>(phase)];
    if (!entry.body) {
        return jobs;
    }
    // One job per chunk of every matching archetype, in archetype order: a job
    // never spans two chunks, so a worker cannot split one. The matching set is
    // the query's own enumeration, so the whole phase re-enumerates exactly once
    // (docs/design/ecs-query-invalidation-notes.md invariant 2).
    const std::vector<u32> matching = entry.query.matching_archetypes(manager_);
    for (const u32 archetype_id : matching) {
        for (const u32 chunk_id : manager_.archetype(archetype_id).chunks) {
            const u32 count = manager_.chunk(chunk_id).count;
            if (count == 0) {
                continue; // an empty chunk has nothing to visit
            }
            PhaseJob job;
            job.archetype_id = archetype_id;
            job.chunk_id = chunk_id;
            job.first_slot = 0;
            job.slot_count = count;
            jobs.push_back(job);
        }
    }
    return jobs;
}

u32 PhaseScheduler::resolve_workers(u32 requested, u32 job_count) const {
    const u32 hardware = std::max(1u, std::thread::hardware_concurrency());
    const u32 available = hardware > 1 ? hardware - 1 : 1; // one core reserved for the caller
    const u32 wanted = requested == 0 ? available : requested;
    return std::max(1u, std::min(std::min(wanted, available), std::max(1u, job_count)));
}

// The slot walk is the scheduler's, not the body's: slots ascending, one chunk
// per job. Every worker runs exactly this loop over its own contiguous share.
void PhaseScheduler::run_share(EntityManager& manager, const std::vector<PhaseJob>& jobs,
                               u32 first, u32 last, const PhaseSlotFn& body,
                               CommandBuffer& commands) {
    for (u32 index = first; index < last; ++index) {
        const PhaseJob& job = jobs[static_cast<std::size_t>(index)];
        for (u32 slot = job.first_slot; slot < job.first_slot + job.slot_count; ++slot) {
            body(manager, job.chunk_id, slot, commands);
        }
    }
}

u32 PhaseScheduler::execute(PhaseCoordinator::PhaseId phase, u32 worker_count) {
    last_worker_count_ = 0;
    last_job_count_ = 0;
    last_flush_count_ = 0;
    last_flush_executed_ = 0;
    last_stream_.clear();

    const std::vector<PhaseJob> jobs = build_jobs(phase);
    if (jobs.empty()) {
        return 0;
    }
    PhaseEntry& entry = phases_[static_cast<std::size_t>(phase)];
    last_job_count_ = static_cast<u32>(jobs.size());
    const u32 workers = resolve_workers(worker_count, last_job_count_);
    last_worker_count_ = workers;

    CommandBuffer merged(manager_, observers_);
    {
        // The observer lock spans the whole phase; workers only append to their
        // own buffers, they never run a delivery path.
        std::unique_ptr<ObserverManager::Lock> lock;
        if (observers_ != nullptr) {
            lock = std::make_unique<ObserverManager::Lock>(*observers_);
        }
        // The processing window spans the phase too, so every worker defers its
        // structural change and pushes into its own buffer instead.
        manager_.begin_processing();

        if (workers <= 1) {
            run_share(manager_, jobs, 0, static_cast<u32>(jobs.size()), entry.body, merged);
        } else {
            const u32 total = static_cast<u32>(jobs.size());
            const u32 base = total / workers;
            const u32 remainder = total % workers;
            // One buffer per worker, created ON that worker: the buffer's
            // creating-thread gate then accepts the worker's own pushes, which
            // is the thread-safety requirement (invariant 8).
            std::vector<std::vector<CommandBuffer::Command>> worker_commands(static_cast<std::size_t>(workers));
            std::vector<std::thread> threads;
            u32 cursor = 0;
            for (u32 worker = 0; worker < workers; ++worker) {
                const u32 span = base + (worker < remainder ? 1u : 0u);
                const u32 first = cursor;
                const u32 last = cursor + span;
                cursor = last;
                std::vector<CommandBuffer::Command>& sink = worker_commands[static_cast<std::size_t>(worker)];
                if (worker == 0) {
                    // The calling thread takes the first share, so the
                    // single-worker case runs exactly the single-threaded path.
                    run_share(manager_, jobs, first, last, entry.body, merged);
                    continue;
                }
                threads.emplace_back([this, &jobs, &entry, first, last, &sink]() {
                    CommandBuffer local(manager_, observers_);
                    run_share(manager_, jobs, first, last, entry.body, local);
                    sink = local.take_commands();
                });
            }
            for (std::thread& thread : threads) {
                thread.join();
            }
            // Merge in worker order, which is job order, so the flushed stream
            // equals the single-threaded stream.
            for (std::vector<CommandBuffer::Command>& commands : worker_commands) {
                if (!commands.empty()) {
                    merged.adopt_commands(std::move(commands));
                }
            }
        }
        last_stream_ = merged.stream_fingerprint();

        // The window closes before the flush; the lock drops just before it, so
        // the buffered notifications replay in buffer order ahead of the merge
        // being applied - the reference's own order (PhaseCoordinator.cpp
        // OnPreCommandFlush dropping the lock, then the flush).
        manager_.end_processing();
        lock.reset();
    }

    // One flush, at one safe point, after every worker is done.
    (void)merged.flush();
    last_flush_count_ = 1;
    last_flush_executed_ = merged.last_flush_executed();
    return last_job_count_;
}

} // namespace whale::ecs
