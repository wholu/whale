#include "whale/partition/Partition.h"

#include <algorithm>
#include <cmath>

namespace whale::partition {

// The entity registry. An entity's bounds are registered into every base-level
// cell they overlap, so the conservative visit in a query is guaranteed to see
// any entity that can intersect the query shape; the exact filter then removes
// the rest (spec invariant 9).

bool Partition::register_entity(EntityId entity, const AABB& bounds) {
    if (!std::isfinite(bounds.min.x) || !std::isfinite(bounds.min.y) ||
        !std::isfinite(bounds.max.x) || !std::isfinite(bounds.max.y)) {
        return false;
    }
    if (bounds.max.x < bounds.min.x || bounds.max.y < bounds.min.y) {
        return false;  // an inverted box is a caller error
    }

    // Idempotent: a second registration of the same id is a no-op.
    if (probe_index(entity_table_, entity_key(entity)) !=
        static_cast<u32>(kTableEmpty)) {
        return true;
    }

    EntityEntry entry{};
    entry.entity = entity;
    entry.bounds = bounds;
    entities_.push_back(std::move(entry));
    EntityEntry& stored = entities_.back();
    place_in_table(entity_table_, entity_key(entity),
                   static_cast<u32>(entities_.size()));

    // Every base-level cell the bounds overlap, in row-major order.
    const CellCoord first = grid_.coord_of(0, Vec2(bounds.min.x, bounds.min.y));
    const CellCoord last = grid_.coord_of(0, Vec2(bounds.max.x, bounds.max.y));
    for (i32 y = first.y; y <= last.y; ++y) {
        for (i32 x = first.x; x <= last.x; ++x) {
            CellCoord coord{};
            coord.x = x;
            coord.y = y;
            coord.level = 0;
            stored.coords.push_back(coord);
            insert_into_bucket(coord, entity);
        }
    }
    return true;
}

bool Partition::unregister_entity(EntityId entity) {
    const u32 found = probe_index(entity_table_, entity_key(entity));
    if (found == 0) {
        return false;
    }
    const std::size_t index = static_cast<std::size_t>(found - 1);
    // Remove it from every cell it occupied, so a lookup never returns a freed
    // entity (spec invariant 10).
    for (const CellCoord& coord : entities_[index].coords) {
        erase_from_bucket(coord, entity);
    }
    remove_from_table(entity_table_, entity_key(entity));
    // Closing the hole: the last entry moves into it and its table value follows,
    // so every other entity's stored index stays correct.
    if (index + 1 != entities_.size()) {
        const EntityId moved = entities_.back().entity;
        entities_[index] = std::move(entities_.back());
        place_in_table(entity_table_, entity_key(moved), static_cast<u32>(index + 1));
    }
    entities_.pop_back();
    return true;
}

u32 Partition::registered_entity_count() const {
    return static_cast<u32>(entities_.size());
}

std::vector<Partition::EntityId> Partition::query(const AABB& shape) const {
    last_query_visited_ = 0;
    std::vector<EntityId> out;
    if (!(std::isfinite(shape.min.x) && std::isfinite(shape.min.y) &&
          std::isfinite(shape.max.x) && std::isfinite(shape.max.y))) {
        return out;
    }
    if (shape.max.x < shape.min.x || shape.max.y < shape.min.y) {
        return out;
    }

    // Conservative visit: the coordinate span the shape covers at the base level.
    const CellCoord first = grid_.coord_of(0, Vec2(shape.min.x, shape.min.y));
    const CellCoord last = grid_.coord_of(0, Vec2(shape.max.x, shape.max.y));
    std::vector<EntityId> candidates;
    for (i32 y = first.y; y <= last.y; ++y) {
        for (i32 x = first.x; x <= last.x; ++x) {
            CellCoord coord{};
            coord.x = x;
            coord.y = y;
            coord.level = 0;
            const u32 found = probe_index(bucket_table_, bucket_key(coord));
            if (found == 0) {
                continue;
            }
            const Bucket& bucket = buckets_[static_cast<std::size_t>(found - 1)];
            for (const EntityId entity : bucket.entities) {
                if (std::find(candidates.begin(), candidates.end(), entity) == candidates.end()) {
                    candidates.push_back(entity);
                }
            }
        }
    }
    last_query_visited_ = static_cast<u32>(candidates.size());

    // Exact filter: the entity's bounds must really intersect the shape.
    for (const EntityId entity : candidates) {
        const u32 found = probe_index(entity_table_, entity_key(entity));
        if (found == 0) {
            continue;
        }
        const EntityEntry& entry = entities_[static_cast<std::size_t>(found - 1)];
        if (entry.bounds.intersects(shape)) {
            out.push_back(entity);
        }
    }
    return out;
}

} // namespace whale::partition
