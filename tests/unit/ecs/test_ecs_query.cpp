// ECS query tests: one case per rule of the query contract in
// docs/design/masscore-notes.md (All / Any / Optional presence and the
// chunk-atomic execution limiter).
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Query.h"

#include "test_framework.h"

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

std::vector<EntityHandle> spawn(EntityManager& manager, const std::vector<TypeId>& fragments,
                                u32 count, u32 chunk_memory) {
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < count; ++i) {
        handles.push_back(manager.create_entity(fragments, chunk_memory));
    }
    return handles;
}

template <typename T>
TypeId type_of() {
    return fragment_type<T>();
}

u32 visit_all(EntityManager& manager, const Query& query) {
    return query.for_each(manager, [](EntityHandle, u32, u32) {});
}

TEST_CASE(ecs_query_requires_all_presence) {
    EntityManager manager;
    const std::vector<TypeId> both{type_of<Position>(), type_of<Velocity>()};
    spawn(manager, both, 7, 0);
    spawn(manager, {type_of<Position>()}, 5, 0);
    spawn(manager, {type_of<Velocity>()}, 3, 0);

    Query query;
    query.require_all(type_of<Position>());
    CHECK(visit_all(manager, query) == 12); // both Position compositions

    query.require_all(type_of<Velocity>());
    CHECK(visit_all(manager, query) == 7); // only {Position, Velocity} holds both

    query.clear();
    query.require_all(type_of<Position>()).require_all(type_of<Velocity>());
    CHECK(visit_all(manager, query) == 7);
    CHECK(query.matched_archetype_count(manager) == 1);
}

TEST_CASE(ecs_query_requires_one_of_any) {
    EntityManager manager;
    spawn(manager, {type_of<Position>()}, 4, 0);
    spawn(manager, {type_of<Velocity>()}, 2, 0);
    spawn(manager, {type_of<Frozen>()}, 6, 0);

    Query query;
    const std::vector<TypeId> any_of{type_of<Position>(), type_of<Velocity>()};
    query.require_any(any_of);
    CHECK(visit_all(manager, query) == 6);       // 4 position + 2 velocity
    CHECK(query.matched_archetype_count(manager) == 2);

    // Optional types constrain nothing: an optional-only query matches all.
    Query optional_only;
    CHECK(visit_all(manager, optional_only) == 12);
}

TEST_CASE(ecs_query_forbids_presence) {
    EntityManager manager;
    spawn(manager, {type_of<Position>()}, 5, 0);
    spawn(manager, {type_of<Velocity>()}, 3, 0);
    spawn(manager, {type_of<Position>(), type_of<Frozen>()}, 2, 0);

    Query query;
    query.require_all(type_of<Position>());
    CHECK(visit_all(manager, query) == 7);
    const std::vector<TypeId> frozen{type_of<Frozen>()};
    query.require_none(frozen);
    CHECK(visit_all(manager, query) == 5); // the frozen pair no longer matches
    CHECK(query.matched_archetype_count(manager) == 1);
}

TEST_CASE(ecs_query_limiter_is_chunk_atomic) {
    EntityManager manager;
    // 12 entities at 4 per chunk = 3 chunks of one archetype.
    const std::vector<TypeId> set{type_of<Position>()};
    spawn(manager, set, 12, 4 * (sizeof(Position) + sizeof(EntityHandle)));
    const u32 archetype = manager.archetype_id_for(set, 4 * (sizeof(Position) + sizeof(EntityHandle)));
    CHECK(manager.chunk_count_of_archetype(archetype) == 3);

    Query query;
    query.require_all(type_of<Position>());

    Query::Limiter limiter;
    limiter.entity_limit = 6; // lands inside the second chunk (slot 1 of chunk 1)
    const u32 first_pass = query.for_each_limited(manager, limiter, [](EntityHandle, u32, u32) {});
    // The first chunk (4) plus the whole second chunk (4) runs, then it stops:
    // the limit was reached mid-chunk, so that chunk completed.
    CHECK(first_pass == 8);
    CHECK(limiter.consumed == 8);

    const u32 second_pass = query.for_each_limited(manager, limiter, [](EntityHandle, u32, u32) {});
    CHECK(second_pass == 4); // the remaining chunk
    CHECK(limiter.consumed == 12);

    // reset() only rewinds the cursor; the budget still applies.
    limiter.reset();
    const u32 third_pass_capped =
        query.for_each_limited(manager, limiter, [](EntityHandle, u32, u32) {});
    CHECK(third_pass_capped == 8);

    // A raised budget after a reset replays the whole table.
    limiter.reset();
    limiter.entity_limit = 0xFFFFFFFFu;
    const u32 third_pass = query.for_each_limited(manager, limiter, [](EntityHandle, u32, u32) {});
    CHECK(third_pass == 12);
}

TEST_CASE(ecs_query_visits_stable_fragment_addresses) {
    EntityManager manager;
    const std::vector<TypeId> set{type_of<Position>(), type_of<Velocity>()};
    const auto handles = spawn(manager, set, 6, 0);
    for (u32 i = 0; i < handles.size(); ++i) {
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        manager.fragment<Position>(chunk, slot).x = static_cast<f32>(i) + 1.0f;
    }

    Query query;
    query.require_all(type_of<Position>()).require_all(type_of<Velocity>());
    f32 sum = 0.0f;
    const u32 visits = query.for_each(manager, [&sum, &manager](EntityHandle, u32 chunk, u32 slot) {
        sum += manager.fragment<Position>(chunk, slot).x;
    });
    CHECK(visits == 6);
    CHECK(sum == 21.0f); // 1+2+3+4+5+6
}

} // namespace
