#include "whale/ecs/Query.h"

namespace whale::ecs {

Query& Query::require_all(TypeId type) {
    if (std::find(all_.begin(), all_.end(), type) == all_.end()) {
        all_.push_back(type);
    }
    requirements_dirty_ = true;
    return *this;
}

Query& Query::require_any(std::span<const TypeId> types) {
    for (const TypeId type : types) {
        if (std::find(any_.begin(), any_.end(), type) == any_.end()) {
            any_.push_back(type);
        }
    }
    requirements_dirty_ = true;
    return *this;
}

Query& Query::require_none(std::span<const TypeId> types) {
    for (const TypeId type : types) {
        if (std::find(none_.begin(), none_.end(), type) == none_.end()) {
            none_.push_back(type);
        }
    }
    requirements_dirty_ = true;
    return *this;
}

Query& Query::clear() {
    all_.clear();
    any_.clear();
    none_.clear();
    requirements_dirty_ = true;
    return *this;
}

bool Query::matches(const Archetype& layout) const {
    for (const TypeId type : all_) {
        if (!layout.has(type)) {
            return false;
        }
    }
    if (!any_.empty()) {
        bool any_present = false;
        for (const TypeId type : any_) {
            if (layout.has(type)) {
                any_present = true;
                break;
            }
        }
        if (!any_present) {
            return false;
        }
    }
    for (const TypeId type : none_) {
        if (layout.has(type)) {
            return false;
        }
    }
    return true;
}

// The single re-enumeration point (invariant 2). Every pass calls it exactly
// once, on the dispatching thread, before any visitor runs, and never inside a
// flush. The unchanged case is one counter compare (invariant 11); when the
// table did grow, only the archetypes newer than the recorded count are
// scanned, because ids are append-only.
void Query::refresh(EntityManager& manager) const {
    const u32 current_version = manager.archetype_table_version();
    if (!requirements_dirty_ && recorded_version_ == current_version) {
        return; // the O(1) fast path: no scan, no per-archetype work
    }

    const u32 current_count = manager.archetype_count();
    if (requirements_dirty_ || cached_archetypes_.empty()) {
        cached_archetypes_.clear();
        for (u32 id = 0; id < current_count; ++id) {
            if (matches(manager.archetype(id))) {
                cached_archetypes_.push_back(id);
            }
        }
    } else {
        // Incremental: the archetypes newer than the last enumeration, kept in
        // id order, appended behind the ones already cached.
        std::vector<u32> merged;
        merged.reserve(cached_archetypes_.size() + (current_count - recorded_count_));
        std::size_t cached_index = 0;
        for (u32 id = 0; id < current_count; ++id) {
            if (cached_index < cached_archetypes_.size() &&
                cached_archetypes_[cached_index] == id) {
                merged.push_back(id);
                ++cached_index;
                continue;
            }
            if (id >= recorded_count_ && matches(manager.archetype(id))) {
                merged.push_back(id);
            }
        }
        cached_archetypes_.swap(merged);
    }

    recorded_version_ = current_version;
    recorded_count_ = current_count;
    requirements_dirty_ = false;
    ++enumeration_count_;
}

const std::vector<u32>& Query::matching_archetypes(EntityManager& manager) const {
    refresh(manager);
    return cached_archetypes_;
}

bool Query::is_stale(EntityManager& manager) const {
    return requirements_dirty_ || recorded_version_ != manager.archetype_table_version();
}

u32 Query::stale_archetype_count(EntityManager& manager) const {
    if (requirements_dirty_) {
        return manager.archetype_count();
    }
    return manager.archetypes_newer_than(recorded_count_);
}

u32 Query::matched_archetype_count(EntityManager& manager) const {
    refresh(manager);
    return static_cast<u32>(cached_archetypes_.size());
}

u32 Query::for_each(EntityManager& manager, const EntityVisitor& visitor) const {
    // One enumeration per pass, then the pass walks that fixed list: it never
    // re-reads the manager's table (invariants 1 and 2).
    refresh(manager);
    u32 visited = 0;
    for (const u32 archetype_id : cached_archetypes_) {
        const Archetype& layout = manager.archetype(archetype_id);
        for (const u32 chunk_id : layout.chunks) {
            const Chunk& chunk = manager.chunk(chunk_id);
            for (u32 slot = 0; slot < chunk.count; ++slot) {
                visitor(chunk.handles()[slot], chunk_id, slot);
                ++visited;
            }
        }
    }
    return visited;
}

u32 Query::for_each_limited(EntityManager& manager, Limiter& limiter,
                           const EntityVisitor& visitor) const {
    refresh(manager);
    u32 visited = 0;
    // The running count BEFORE this pass is the resume index: entities an
    // earlier pass already consumed are skipped, while everything this pass
    // visits counts toward the chunk-atomic limit.
    const u32 already_consumed = limiter.consumed;
    u32 skipped = 0;
    for (const u32 archetype_id : cached_archetypes_) {
        const Archetype& layout = manager.archetype(archetype_id);
        for (const u32 chunk_id : layout.chunks) {
            const Chunk& chunk = manager.chunk(chunk_id);
            bool stop_after_chunk = false;
            for (u32 slot = 0; slot < chunk.count; ++slot) {
                if (skipped < already_consumed) {
                    ++skipped;
                    continue;
                }
                visitor(chunk.handles()[slot], chunk_id, slot);
                ++visited;
                ++limiter.consumed;
                if (limiter.consumed >= limiter.entity_limit) {
                    // The limit was reached: finish this chunk, then stop.
                    stop_after_chunk = true;
                }
            }
            if (stop_after_chunk) {
                return visited;
            }
        }
    }
    return visited;
}

} // namespace whale::ecs
