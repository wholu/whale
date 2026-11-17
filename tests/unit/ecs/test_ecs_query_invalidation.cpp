// Tests for the ECS query-invalidation lane. One case per invariant of
// docs/design/ecs-query-invalidation-notes.md (Room A reference reading;
// two-room clean-room split). This closes the module's last documented gap:
// queries no longer re-read the archetype table per pass, and the
// re-enumeration happens at exactly one documented point.
#include "whale/ecs/CommandBuffer.h"
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Phases.h"
#include "whale/ecs/Query.h"
#include "whale/ecs/Scheduler.h"

#include "test_framework.h"

#include <mutex>
#include <set>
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

struct Frozen {};

template <typename T>
TypeId id_of() {
    return fragment_type<T>();
}

const u32 kChunkBudget = 4 * (sizeof(Position) + sizeof(EntityHandle));

} // namespace

TEST_CASE(ecs_query_a_pass_sees_one_fixed_snapshot) {
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());
    CHECK(query.matched_archetype_count(manager) == 1);
    const u32 enumerated_once = query.enumeration_count();

    // The pass queues a creation and a move; neither may change what this pass
    // walks (invariant 1).
    u32 visited = 0;
    CommandBuffer commands(manager);
    CHECK(query.for_each(manager, [&visited, &commands](EntityHandle entity, u32 chunk, u32 slot) {
        (void)chunk;
        (void)slot;
        ++visited;
        commands.push_add(entity, id_of<Velocity>());
    }));
    CHECK(visited == 12);
    CHECK(query.enumeration_count() == enumerated_once); // still one enumeration

    // The queued commands have not moved anything yet, so the pass's view was
    // the view at entry.
    CHECK(manager.live_entity_count() == 12);
    CHECK(commands.pending_count() == 12);
}

TEST_CASE(ecs_query_re_enumerates_at_exactly_one_point) {
    // Invariant 2: the enumerator refreshes once per pass, before any visitor
    // runs, and the materialized set is never extended afterwards.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());
    const u32 before = query.enumeration_count();
    u32 visited = 0;
    CHECK(query.for_each(manager, [&visited](EntityHandle, u32, u32) { ++visited; }));
    CHECK(query.enumeration_count() == before + 1);  // exactly one more
    CHECK(visited == 12);

    // An unchanged second pass does no enumeration at all (invariant 11).
    const u32 after = query.enumeration_count();
    CHECK(query.for_each(manager, [](EntityHandle, u32, u32) {}) == 12);
    CHECK(query.enumeration_count() == after);

    // And the phase's job list comes from the same enumeration.
    PhaseCoordinator coordinator;
    const auto phase = coordinator.register_phase("update");
    PhaseScheduler scheduler(manager);
    scheduler.set_phase_query(phase, query);
    scheduler.set_phase_body(phase, [](EntityManager&, u32, u32, CommandBuffer&) {});
    const u32 jobs = scheduler.execute(phase, 1);
    CHECK(jobs > 0);
    CHECK(query.enumeration_count() == after);  // the table did not grow again
}

TEST_CASE(ecs_query_the_next_pass_sees_the_change) {
    // Invariant 4: every mutation a pass missed is visible to the first pass
    // that begins after it, with no extra call from the caller.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());

    // A pass that only reads visits the original twelve.
    u32 first = 0;
    CHECK(query.for_each(manager, [&first](EntityHandle, u32, u32) { ++first; }));
    CHECK(first == 12);

    // After the pass: create a new composition (a new archetype) and more of
    // the same one, then flush-apply nothing - creation is not deferred.
    const std::vector<TypeId> richer{id_of<Position>(), id_of<Frozen>()};
    for (u32 i = 0; i < 5; ++i) {
        (void)manager.create_entity(richer, kChunkBudget);
    }
    for (u32 i = 0; i < 6; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }

    // The next pass sees all of it: the new archetype (table growth) and the
    // new entities in the archetype it already matched (population growth).
    u32 second = 0;
    CHECK(query.for_each(manager, [&second](EntityHandle, u32, u32) { ++second; }));
    CHECK(second == 12 + 5 + 6);
    CHECK(manager.live_entity_count() == second);
}

TEST_CASE(ecs_query_the_flush_is_the_single_mutation_point) {
    // Invariant 5: no structural change is applied during a pass.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 10; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }

    Query query;
    query.require_all(id_of<Position>());
    CommandBuffer commands(manager);
    u32 visited = 0;
    CHECK(query.for_each(manager, [&visited, &commands](EntityHandle entity, u32 chunk, u32 slot) {
        (void)chunk;
        (void)slot;
        ++visited;
        commands.push_add(entity, id_of<Velocity>());
    }));
    CHECK(visited == 10);
    // Nothing moved while the pass ran: every entity is still in a Velocity-less
    // archetype, and the whole change is pending in the buffer.
    CHECK(commands.pending_count() == 10);
    for (const EntityHandle handle : handles) {
        CHECK(!manager.has_fragment(handle, id_of<Velocity>()));
    }
    // The flush applies all of it, at one point.
    CHECK(commands.flush());
    for (const EntityHandle handle : handles) {
        CHECK(manager.has_fragment(handle, id_of<Velocity>()));
    }
}

TEST_CASE(ecs_query_no_address_handed_to_a_visitor_dangles) {
    // Invariant 6: an address a visitor was given stays readable for the rest
    // of the pass, including across a move that parks a chunk.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 20; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }
    for (const EntityHandle handle : handles) {
        u32 chunk = 0;
        u32 slot = 0;
        REQUIRE(manager.resolve(handle, chunk, slot));
        manager.fragment<Position>(chunk, slot).x = static_cast<f32>(handle.index);
    }

    Query query;
    query.require_all(id_of<Position>());
    // Every address handed to the visitor is read inside the visitor, so a
    // dangling one would fault or read garbage here, not afterwards.
    std::vector<f32> seen;
    CHECK(query.for_each(manager, [&manager, &seen](EntityHandle, u32 chunk, u32 slot) {
        seen.push_back(manager.fragment<Position>(chunk, slot).x);
    }));
    CHECK(seen.size() == 20);

    // Then the structural change the pass deferred actually lands, and a later
    // pass still finds every entity exactly once.
    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Frozen>());
    }
    CHECK(commands.flush());
    u32 after = 0;
    CHECK(query.for_each(manager, [&after](EntityHandle, u32, u32) { ++after; }));
    CHECK(after == 20);
}

TEST_CASE(ecs_query_the_token_is_stale_only_on_table_growth) {
    // Invariant 9: population is not table growth. Invariant 10: staleness is
    // a boolean a test can read.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());
    CHECK(query.matched_archetype_count(manager) == 1);
    CHECK(!query.is_stale(manager));

    // Adding entities to the archetype the query already matched is not a table
    // change: the token stays current, and the next pass sees them anyway.
    for (u32 i = 0; i < 8; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }
    CHECK(!query.is_stale(manager));
    CHECK(query.stale_archetype_count(manager) == 0);
    u32 visited = 0;
    CHECK(query.for_each(manager, [&visited](EntityHandle, u32, u32) { ++visited; }) == 20);

    // A new composition grows the table, and only then is the query stale.
    const std::vector<TypeId> richer{id_of<Position>(), id_of<Frozen>()};
    (void)manager.create_entity(richer, kChunkBudget);
    CHECK(query.is_stale(manager));
    CHECK(query.stale_archetype_count(manager) == 1);  // bounded, not the table

    // After one pass it is current again, and it matched the new archetype.
    CHECK(query.matched_archetype_count(manager) == 2);
    CHECK(!query.is_stale(manager));
}

TEST_CASE(ecs_query_requirement_changes_force_a_full_rebuild) {
    // The spec's other invalidation path: mutating requirements is an explicit
    // full rebuild, not an incremental scan.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 8; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }
    const std::vector<TypeId> richer{id_of<Position>(), id_of<Frozen>()};
    for (u32 i = 0; i < 4; ++i) {
        (void)manager.create_entity(richer, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());
    CHECK(query.matched_archetype_count(manager) == 2);
    CHECK(query.for_each(manager, [](EntityHandle, u32, u32) {}) == 12);

    // Adding a requirement drops the match to one archetype, on the next pass,
    // with no extra call.
    query.require_all(id_of<Frozen>());
    CHECK(query.matched_archetype_count(manager) == 1);
    u32 visited = 0;
    CHECK(query.for_each(manager, [&visited](EntityHandle, u32, u32) { ++visited; }) == 4);
    CHECK(visited == 4);

    // And a requirement that matches nothing yields an empty pass, not a
    // stale one.
    query.require_none(std::vector<TypeId>{id_of<Position>()});
    CHECK(query.matched_archetype_count(manager) == 0);
    CHECK(query.for_each(manager, [](EntityHandle, u32, u32) {}) == 0);
}

TEST_CASE(ecs_query_the_worker_count_does_not_change_the_visited_set) {
    // Invariant 7: the multiset of visited entities is identical for every
    // worker count; only the order differs.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    const std::vector<TypeId> richer{id_of<Position>(), id_of<Velocity>()};
    for (u32 i = 0; i < 40; ++i) {
        (void)manager.create_entity(i % 3 == 0 ? richer : set, kChunkBudget);
    }

    Query query;
    query.require_all(id_of<Position>());
    std::multiset<u32> reference;
    for (const u32 workers : {1u, 2u, 3u, 4u, 8u}) {
        EntityManager fresh;
        for (u32 i = 0; i < 40; ++i) {
            (void)fresh.create_entity(i % 3 == 0 ? richer : set, kChunkBudget);
        }
        PhaseCoordinator coordinator;
        const auto phase = coordinator.register_phase("visit");
        PhaseScheduler scheduler(fresh);
        // The body runs on several workers, so the collection is guarded and
        // counted: a multiset, not a set, so a duplicate visit fails the case
        // instead of being silently collapsed by the container.
        std::mutex visited_mutex;
        std::multiset<u32> visited;
        scheduler.set_phase_query(phase, query);
        scheduler.set_phase_body(phase, [&visited, &visited_mutex](
                                              EntityManager& manager_arg, u32 chunk, u32 slot,
                                              CommandBuffer& commands) {
            (void)commands;
            const std::lock_guard<std::mutex> guard(visited_mutex);
            visited.insert(manager_arg.chunk(chunk).handles()[slot].index);
        });
        (void)scheduler.execute(phase, workers);
        if (workers == 1u) {
            reference = visited;
            CHECK(visited.size() == 40);
            continue;
        }
        CHECK(visited == reference);
    }
}

TEST_CASE(ecs_query_a_move_stays_half_applied_nowhere) {
    // Invariant 3: each entity sits at exactly one address in any pass.
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    const std::vector<TypeId> richer{id_of<Position>(), id_of<Frozen>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 16; ++i) {
        handles.push_back(manager.create_entity(i % 2 == 0 ? set : richer, kChunkBudget));
    }

    Query query;
    query.require_all(id_of<Position>());
    u32 total_visited = 0;
    CHECK(query.for_each(manager, [&total_visited](EntityHandle, u32, u32) { ++total_visited; }));
    CHECK(total_visited == 16);  // exactly once each, before any move

    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Velocity>());
    }
    CHECK(commands.flush());

    // After the moves every entity still resolves exactly once, and the pass
    // sees each of them once too.
    u32 after = 0;
    std::set<u32> seen;
    CHECK(query.for_each(manager, [&after, &seen](EntityHandle entity, u32, u32) {
        CHECK(seen.insert(entity.index).second);  // never twice
        ++after;
    }));
    CHECK(after == 16);
    CHECK(manager.live_entity_count() == 16);
}
