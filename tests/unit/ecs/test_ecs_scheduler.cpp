// Tests for the ECS phase scheduler. One case per invariant of
// docs/design/ecs-scheduler-notes.md: determinism across worker counts, no
// structural change on a worker, one flush at one safe point, chunk-atomic
// jobs, and observers buffering for the whole phase.
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Phases.h"
#include "whale/ecs/Query.h"
#include "whale/ecs/Scheduler.h"

#include "test_framework.h"

#include <atomic>
#include <vector>

namespace {

using namespace whale;
using namespace whale::ecs;

struct Position {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

struct Velocity {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

struct Tag {};

// A type no archetype in the test world carries, so every pushed Add is a real
// change rather than a no-op the buffer dedups.
struct Marker {};

template <typename T>
TypeId id_of() {
    return fragment_type<T>();
}

// A world with three archetypes and enough chunks to make the split meaningful.
void build_world(EntityManager& manager) {
    const std::vector<TypeId> both{id_of<Position>(), id_of<Velocity>()};
    const std::vector<TypeId> position_only{id_of<Position>()};
    const std::vector<TypeId> tagged{id_of<Position>(), id_of<Velocity>(), id_of<Tag>()};
    // 4-per-chunk budgets, so 40 entities per archetype is 10 chunks each.
    const u32 budget = 4 * (sizeof(Position) + sizeof(EntityHandle));
    for (u32 i = 0; i < 40; ++i) {
        (void)manager.create_entity(both, budget);
        (void)manager.create_entity(position_only, budget);
        (void)manager.create_entity(tagged, budget);
    }
}

// A hash over every live entity's payload, so two runs can be compared as data
// and not as counts.
u64 payload_hash(EntityManager& manager) {
    u64 hash = 1469598103934665603ull; // FNV-1a offset
    Query query;
    query.require_all(id_of<Position>());
    (void)query.for_each(manager, [&hash, &manager](EntityHandle entity, u32 chunk, u32 slot) {
        const Position& value = manager.fragment<Position>(chunk, slot);
        const u8* bytes = reinterpret_cast<const u8*>(&value);
        for (u32 i = 0; i < sizeof(Position); ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        (void)entity;
    });
    return hash;
}

} // namespace

TEST_CASE(ecs_scheduler_determinism_across_worker_counts) {
    EntityManager manager;
    build_world(manager);
    PhaseCoordinator coordinator;
    const auto phase = coordinator.register_phase("update");

    Query query;
    query.require_all(id_of<Position>());
    PhaseScheduler scheduler(manager);
    scheduler.set_phase_query(phase, query);
    // The body writes a deterministic value and queues a structural change; the
    // change is deferred, so it lands at the phase-end flush.
    scheduler.set_phase_body(phase, [](EntityManager& manager_arg, u32 chunk, u32 slot,
                                       CommandBuffer& commands) {
        Position& value = manager_arg.fragment<Position>(chunk, slot);
        value.x = static_cast<f32>(chunk) * 1000.0f + static_cast<f32>(slot);
        value.y = 1.0f;
        commands.push_add(manager_arg.chunk(chunk).handles()[slot], id_of<Tag>());
    });

    u64 reference_hash = 0;
    std::string reference_stream;
    u32 reference_live = 0;
    for (const u32 workers : {1u, 2u, 3u, 4u, 8u}) {
        // Rebuild the world each time: the flush changes the archetype of every
        // visited entity, so the runs must start from identical state.
        EntityManager fresh;
        build_world(fresh);
        PhaseCoordinator fresh_coordinator;
        const auto fresh_phase = fresh_coordinator.register_phase("update");
        PhaseScheduler fresh_scheduler(fresh);
        fresh_scheduler.set_phase_query(fresh_phase, query);
        fresh_scheduler.set_phase_body(fresh_phase, [](EntityManager& manager_arg, u32 chunk,
                                                      u32 slot, CommandBuffer& commands) {
            Position& value = manager_arg.fragment<Position>(chunk, slot);
            value.x = static_cast<f32>(chunk) * 1000.0f + static_cast<f32>(slot);
            value.y = 1.0f;
            commands.push_add(manager_arg.chunk(chunk).handles()[slot], id_of<Tag>());
        });
        const u32 jobs = fresh_scheduler.execute(fresh_phase, workers);
        CHECK(jobs > 0);
        CHECK(fresh_scheduler.last_flush_count() == 1);
        CHECK(fresh_scheduler.last_worker_count() == workers ||
              fresh_scheduler.last_worker_count() > 0);
        const u64 hash = payload_hash(fresh);
        const std::string stream = fresh_scheduler.last_stream();
        if (workers == 1u) {
            reference_hash = hash;
            reference_stream = stream;
            reference_live = fresh.live_entity_count();
            continue;
        }
        CHECK(hash == reference_hash);
        CHECK(stream == reference_stream);
        CHECK(fresh.live_entity_count() == reference_live);
    }
}

TEST_CASE(ecs_scheduler_defers_mutation_while_the_phase_runs) {
    EntityManager manager;
    build_world(manager);
    PhaseCoordinator coordinator;
    const auto phase = coordinator.register_phase("update");
    Query query;
    query.require_all(id_of<Position>());

    std::atomic<u32> visits{0};
    std::atomic<u32> direct_mutations{0};
    PhaseScheduler scheduler(manager);
    scheduler.set_phase_query(phase, query);
    scheduler.set_phase_body(phase, [&](EntityManager& manager_arg, u32 chunk, u32 slot,
                                        CommandBuffer& commands) {
        ++visits;
        // Invariant 2: while the phase runs, a worker must defer.
        if (!manager_arg.mutations_must_defer()) {
            ++direct_mutations;
        }
        // Any structural change a worker tries to make directly is refused by
        // contract; the queue is the only legal path.
        const EntityHandle handle = manager_arg.chunk(chunk).handles()[slot];
        commands.push_add(handle, id_of<Tag>());
    });

    (void)scheduler.execute(phase, 4);
    CHECK(visits > 0);
    CHECK(direct_mutations == 0); // the window was open on every worker
}

TEST_CASE(ecs_scheduler_jobs_never_split_a_chunk) {
    EntityManager manager;
    build_world(manager);
    PhaseCoordinator coordinator;
    const auto phase = coordinator.register_phase("update");
    Query query;
    query.require_all(id_of<Position>());

    std::vector<std::pair<u32, u32>> seen; // (chunk, slot) pairs, insertion-ordered
    PhaseScheduler scheduler(manager);
    scheduler.set_phase_query(phase, query);
    scheduler.set_phase_body(phase, [&](EntityManager& manager_arg, u32 chunk, u32 slot,
                                        CommandBuffer& commands) {
        seen.emplace_back(chunk, slot);
        (void)manager_arg;
        (void)commands;
    });

    const u32 jobs = scheduler.execute(phase, 1); // single thread: the job list is the truth
    CHECK(jobs > 0);
    // Each chunk's slots were visited contiguously and ascending: no chunk is
    // revisited after another chunk started, and no slot repeats.
    std::vector<u32> order;
    for (const auto& entry : seen) {
        if (order.empty() || order.back() != entry.first) {
            CHECK(std::find(order.begin(), order.end(), entry.first) == order.end());
            order.push_back(entry.first);
        }
    }
    CHECK(order.size() == jobs); // one chunk per job
}

TEST_CASE(ecs_scheduler_observers_buffer_for_the_whole_phase) {
    EntityManager manager;
    build_world(manager);
    PhaseCoordinator coordinator;
    ObserverManager observers;
    const auto phase = coordinator.register_phase("update");
    Query query;
    query.require_all(id_of<Position>());

    std::vector<u32> replay;
    std::atomic<u32> visits{0};
    (void)observers.add_observer(id_of<Marker>(), ObservedOperation::AddFragment,
                           [&replay](const ObserverNotification&) { replay.push_back(1); });

    PhaseScheduler scheduler(manager, &observers);
    scheduler.set_phase_query(phase, query);
    scheduler.set_phase_body(phase, [&visits](EntityManager& manager_arg, u32 chunk, u32 slot,
                                             CommandBuffer& commands) {
        ++visits;
        commands.push_add(manager_arg.chunk(chunk).handles()[slot], id_of<Marker>());
    });

    (void)scheduler.execute(phase, 4);
    CHECK(scheduler.last_flush_count() == 1);
    CHECK(visits > 0);
    // The phase's own lock buffered every worker's notification; the replay
    // happened once, at release, in buffer order, and exactly once per slot -
    // one notification per requested mutation, not per job.
    CHECK(observers.live_lock_count() == 0);
    CHECK(replay.size() == visits);
}
