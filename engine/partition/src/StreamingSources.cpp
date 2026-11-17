#include "whale/partition/Partition.h"

#include <algorithm>
#include <cmath>

namespace whale::partition {

namespace {

// The accumulator used to deduplicate by `coord_key` (now the shared
// legacy_cell_key). Its 64-bit packing is NOT exact: level bits overlap x bits,
// so the opt-in guard below switches identity to a 128-bit pair key.


bool same_position(const StreamingSource& a, const StreamingSource& b) {
    return a.position.x == b.position.x && a.position.y == b.position.y &&
           a.radius == b.radius && a.priority == b.priority &&
           a.target_state == b.target_state;
}

} // namespace

// The streaming schedule. Everything here is a pure function of the source set
// and the cells the service knows about: the same inputs give the same list in
// the same order (spec invariant 8).

void Partition::add_source(const StreamingSource& source) {
    if (!(source.radius > 0.0f) || !std::isfinite(source.radius)) {
        return;  // a degenerate source cannot include any cell
    }
    if (!std::isfinite(source.position.x) || !std::isfinite(source.position.y)) {
        return;
    }
    // Duplicates are idempotent: the same shape at the same place, priority and
    // target state does not change the in-range set.
    for (const StreamingSource& existing : sources_) {
        if (same_position(existing, source)) {
            return;
        }
    }
    sources_.push_back(source);
}

void Partition::clear_sources() {
    sources_.clear();
}

std::vector<Partition::CellRequest> Partition::compute_load_list() const {
    // Accumulate one entry per in-range cell: the highest-priority (lowest
    // value) source that touches a cell decides its requested state, and the
    // closest-point distance to that cell breaks ties.
    struct Accumulated {
        CellCoord coord{};
        CellState state = CellState::Unloaded;
        u32 priority = 0;
        f32 distance_squared = 0.0f;
    };

    std::vector<Accumulated> found;
    auto merge = [&found](const CellCoord& coord, CellState state, u32 priority,
                          f32 distance_squared) {
        if (!collision_guard_enabled()) {
            // Legacy path, byte-identical: dedup by the overlapping 64-bit
            // packing. A colliding coordinate can overwrite a slot's request
            // values while the slot keeps the FIRST coordinate.
            const u64 key = legacy_cell_key(coord);
            for (Accumulated& slot : found) {
                if (legacy_cell_key(slot.coord) != key) {
                    continue;
                }
                // Lower priority value wins; then the closer shape.
                if (priority < slot.priority ||
                    (priority == slot.priority && distance_squared < slot.distance_squared)) {
                    slot.state = state;
                    slot.priority = priority;
                    slot.distance_squared = distance_squared;
                }
                return;
            }
            Accumulated slot{};
            slot.coord = coord;
            slot.state = state;
            slot.priority = priority;
            slot.distance_squared = distance_squared;
            found.push_back(slot);
            return;
        }

        // Guarded path: exact identity is the 128-bit pair key, so two distinct
        // cells never share a slot. Priority/distance arbitration still applies
        // to repeated requests for the SAME cell.
        const CollisionSafeKey key = collision_safe_key(coord);
        for (Accumulated& slot : found) {
            if (!(collision_safe_key(slot.coord) == key)) {
                continue;
            }
            if (priority < slot.priority ||
                (priority == slot.priority && distance_squared < slot.distance_squared)) {
                slot.state = state;
                slot.priority = priority;
                slot.distance_squared = distance_squared;
            }
            return;
        }
        // Distinct cell but a shared legacy key: that request would have been
        // dropped by the legacy merge. Count it, then retain it below with its
        // own coordinate, state, priority and distance.
        const u64 legacy = legacy_cell_key(coord);
        for (const Accumulated& slot : found) {
            if (legacy_cell_key(slot.coord) == legacy) {
                CollisionGuardState& counters = collision_guard_state();
                counters.collisions_detected.fetch_add(1, std::memory_order_relaxed);
                counters.requests_retained.fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }
        Accumulated slot{};
        slot.coord = coord;
        slot.state = state;
        slot.priority = priority;
        slot.distance_squared = distance_squared;
        found.push_back(slot);
    };

    for (const StreamingSource& source : sources_) {
        grid_.for_each_intersecting_cell(
            0, source.position, source.radius, [&](const CellCoord& coord) {
                if (!grid_.shape_intersects_cell(0, coord, source.position, source.radius)) {
                    return true;  // the span visit is wider than the shape
                }
                const AABB bounds = grid_.bounds_of(0, coord);
                const f32 closest_x =
                    std::max(bounds.min.x, std::min(source.position.x, bounds.max.x));
                const f32 closest_y =
                    std::max(bounds.min.y, std::min(source.position.y, bounds.max.y));
                const f32 dx = closest_x - source.position.x;
                const f32 dy = closest_y - source.position.y;
                merge(coord, source.target_state, source.priority, dx * dx + dy * dy);
                return true;
            });
    }

    // The always-loaded cell is in range by definition, whatever the sources say.
    merge(grid_.always_loaded_cell(), CellState::Activated, 0u, 0.0f);

    // Order: priority, then distance, then cell identity - a pure, total order.
    std::vector<CellRequest> out;
    out.reserve(found.size());
    for (const Accumulated& slot : found) {
        CellRequest request{};
        request.id = grid_.cell_id(slot.coord);
        request.coord = slot.coord;
        request.state = slot.state;
        request.priority = slot.priority;
        request.distance_squared = slot.distance_squared;
        out.push_back(request);
    }
    std::sort(out.begin(), out.end(), [](const CellRequest& a, const CellRequest& b) {
        if (a.priority != b.priority) {
            return a.priority < b.priority;
        }
        if (a.distance_squared != b.distance_squared) {
            return a.distance_squared < b.distance_squared;
        }
        return a.id.value < b.id.value;
    });
    return out;
}

u32 Partition::apply_load_list() {
    const std::vector<CellRequest> requests = compute_load_list();
    u32 changed = 0;
    for (const CellRequest& request : requests) {
        // The schedule owns cell creation: a request for a cell the service has
        // not seen yet registers it first, otherwise set_cell_state() would
        // refuse every cell the streaming walk discovers for the first time.
        const CellId id = touch_cell(request.coord);
        if (cell_state(id) == request.state) {
            continue;
        }
        if (set_cell_state(id, request.state)) {
            ++changed;
        }
    }
    // Cells the sources no longer touch return to unloaded, in cell order, so
    // the outcome never depends on the internal storage order.
    for (std::size_t index = 0; index < cell_ids_.size(); ++index) {
        const CellCoord coord = cell_coords_[index];
        if (coord == grid_.always_loaded_cell()) {
            continue;
        }
        bool in_range = false;
        for (const CellRequest& request : requests) {
            if (request.coord == coord) {
                in_range = true;
                break;
            }
        }
        if (!in_range && cell_states_[index] != CellState::Unloaded) {
            cell_states_[index] = CellState::Unloaded;
            ++changed;
        }
    }
    return changed;
}

} // namespace whale::partition
