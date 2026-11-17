#pragma once

// ECS queries: requirement matching and chunk-atomic execution.
//
// A query selects the archetypes that satisfy its requirements, then visits
// every matching entity. Execution is never chunk-split: when a limit is
// reached mid-chunk the rest of that chunk still runs, and the limiter resumes
// from the index it last set (spec invariant 9). The iteration does not account
// for structural changes made between passes - a documented caveat of the same
// contract, reproduced here rather than hidden.

#include "whale/ecs/Ecs.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace whale::ecs {

// A visitor receives the entity handle plus its archetype address, so fragment
// reads need no second lookup.
using EntityVisitor = std::function<void(EntityHandle entity, u32 chunk, u32 slot)>;

class Query {
public:
    // Requirement presence vocabulary (All / Any / Optional / None).
    Query& require_all(TypeId type);
    Query& require_any(std::span<const TypeId> types);
    Query& require_none(std::span<const TypeId> types);
    Query& clear();

    // Whether an archetype satisfies every requirement.
    [[nodiscard]] bool matches(const Archetype& layout) const;

    // Visits every matching entity in one pass; returns the visit count.
    [[nodiscard]] u32 for_each(EntityManager& manager, const EntityVisitor& visitor) const;

    // A chunk-atomic execution budget shared across passes.
    struct Limiter {
        u32 entity_limit = 0xFFFFFFFFu; // unlimited
        u32 consumed = 0;              // running total across passes

        void reset() { consumed = 0; }
    };

    // Same as for_each, but stops only after finishing the chunk in which the
    // limit is reached, and leaves the limiter positioned for the next pass.
    [[nodiscard]] u32 for_each_limited(EntityManager& manager, Limiter& limiter,
                                      const EntityVisitor& visitor) const;

    [[nodiscard]] u32 matched_archetype_count(EntityManager& manager) const;

    // --- the invalidation lane (docs/design/ecs-query-invalidation-notes.md) --
    // True when this query's recorded enumeration is behind the manager's
    // archetype table: the next pass will re-enumerate (invariant 10). A test
    // asserts on this instead of on an internal counter.
    [[nodiscard]] bool is_stale(EntityManager& manager) const;
    // How many archetypes a re-enumeration would scan: bounded by the
    // archetypes created since the last one, never the whole table.
    [[nodiscard]] u32 stale_archetype_count(EntityManager& manager) const;
    // How many times this query has enumerated. A pass that changes nothing
    // must not add to it (invariant 11).
    [[nodiscard]] u32 enumeration_count() const { return enumeration_count_; }
    // The matching archetype ids this query last enumerated, in id order. The
    // scheduler builds its job list from this (invariant 2).
    [[nodiscard]] const std::vector<u32>& matching_archetypes(EntityManager& manager) const;

private:
    // The single re-enumeration point: called once per pass, before any
    // visitor runs, and never inside a flush.
    void refresh(EntityManager& manager) const;

    std::vector<TypeId> all_;
    std::vector<TypeId> any_;
    std::vector<TypeId> none_;

    // The enumeration cache. `mutable` because a query is a description that
    // can be shared, while the cache is per-query execution state.
    mutable std::vector<u32> cached_archetypes_;
    mutable u32 recorded_version_ = 0;
    mutable u32 recorded_count_ = 0;
    mutable bool requirements_dirty_ = true;
    mutable u32 enumeration_count_ = 0;
};

} // namespace whale::ecs
