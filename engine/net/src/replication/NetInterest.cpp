#include "whale/net/NetInterest.h"

#include <algorithm>
#include <cmath>

namespace whale::net {

namespace {

[[nodiscard]] f32 xz_distance_squared(Vec3 lhs, Vec3 rhs) {
    const f32 dx = lhs.x - rhs.x;
    const f32 dz = lhs.z - rhs.z;
    return dx * dx + dz * dz;
}

[[nodiscard]] Vec3 xz_forward(Vec3 forward) {
    forward.y = 0.0f;
    const f32 forward_squared = length_squared(forward);
    if (forward_squared <= 1.0e-12f) {
        return Vec3(0.0f, 0.0f, 1.0f);
    }
    return normalize(forward);
}

// Distance and view-cone only. Every entry point shares this one function so the
// cheap test cannot drift between the grid and the brute-force reference.
[[nodiscard]] bool cheap_relevant(const InterestEntity& entity, const InterestView& view,
                                  const InterestSettings& settings, f32 limit) {
    const f32 distance_squared = xz_distance_squared(entity.position, view.position);
    if (distance_squared > limit * limit) {
        return false;
    }
    if (settings.view_cone_cos > -1.0f &&
        distance_squared > settings.view_cone_near_radius * settings.view_cone_near_radius) {
        Vec3 to_entity(entity.position.x - view.position.x, 0.0f,
                       entity.position.z - view.position.z);
        const f32 entity_squared = length_squared(to_entity);
        if (entity_squared > 1.0e-12f) {
            to_entity = to_entity / std::sqrt(entity_squared);
            const Vec3 forward = xz_forward(view.forward);
            if (to_entity.x * forward.x + to_entity.z * forward.z < settings.view_cone_cos) {
                return false;
            }
        }
    }
    return true;
}

// Line-of-sight, budgeted. When the budget is exhausted the entity is *accepted*
// (the cheap test is all the session pays that tick); the budget behaves the same
// on every machine for the same inputs because the grid traversal is
// deterministic. A null probe never counts a trace.
[[nodiscard]] bool trace_visible(const InterestEntity& entity, const InterestView& view,
                                 const InterestSettings& settings, const InterestOcclusion& occlusion,
                                 u32* traces) {
    if (!occlusion) {
        return true;
    }
    // v2: sample several heights and accept when any ray is clear. The default
    // of one sample reproduces the v1 single-height trace exactly; the budget is
    // charged per sample so a multi-sample session cannot silently do more work
    // than it declared. Exhausting it accepts the entity, as before.
    const u32 samples = settings.line_of_sight_samples == 0u ? 1u : settings.line_of_sight_samples;
    for (u32 sample = 0u; sample < samples; ++sample) {
        if (traces != nullptr && *traces >= settings.max_line_of_sight_traces) {
            return true;
        }
        if (traces != nullptr) {
            ++*traces;
        }
        const f32 height =
            settings.line_of_sight_height * static_cast<f32>(sample + 1u) / static_cast<f32>(samples);
        const Vec3 from(view.position.x, view.position.y + height, view.position.z);
        const Vec3 to(entity.position.x, entity.position.y + height, entity.position.z);
        if (!occlusion(from, to)) {
            return true;
        }
    }
    return false;
}

} // namespace

// ---- Spatial cache invalidation -------------------------------------------
//
// CacheOverlappingLeaves): a cache
// built from leaf bounds and the node hierarchy remains valid while neither
// changed, so the rebuild is skipped while the cache is clean.
// reference, for the XZ interest grid.
//
// There is no add/remove/move API on InterestGrid - the whole span arrives on
// each rebuild - so invalidation is computed by comparing the incoming span
// against the keys captured at the last full rebuild: count, stable NetIds and
// per-entity cell assignment. Geometry (cell size / world extent) is part of
// the key too, because it changes every cell assignment.

void InterestGrid::clear() {
    cell_start_.clear();
    sorted_.clear();
    sorted_positions_.clear();
    dim_x_ = 0;
    dim_z_ = 0;
    // A cleared grid has no valid cache. The next rebuild must do the real work
    // even if the incoming span happens to equal the one cached before clear.
    cached_ids_.clear();
    cached_cells_.clear();
    sorted_input_order_.clear();
    dirty_ = true;
}

bool InterestGrid::span_changed(std::span<const InterestEntity> entities) const {
    if (entities.size() != cached_ids_.size() || entities.size() != cached_cells_.size()) {
        return true;
    }
    for (usize index = 0; index < entities.size(); ++index) {
        if (entities[index].id != cached_ids_[index]) {
            return true;
        }
        u32 cx = 0;
        u32 cz = 0;
        cell_coords(entities[index].position, cx, cz);
        if (cell_index(cx, cz) != cached_cells_[index]) {
            return true;
        }
    }
    return false;
}

void InterestGrid::refresh_positions(std::span<const InterestEntity> entities) {
    // cell_start_ / sorted_ / sorted_input_order_ are still valid; only exact
    // positions can have changed inside a cell. query() does an exact distance
    // test on sorted_positions_, so refresh it in place without charging a
    // rebuild or re-running the counting sort.
    const usize count = std::min({sorted_input_order_.size(), sorted_positions_.size(),
                                  entities.size()});
    for (usize sorted_index = 0; sorted_index < count; ++sorted_index) {
        sorted_positions_[sorted_index] = entities[sorted_input_order_[sorted_index]].position;
    }
}

void InterestGrid::rebuild(std::span<const InterestEntity> entities,
                           const InterestSettings& settings) {
    const f32 previous_cell_size = settings_.cell_size;
    const f32 previous_half_extent = settings_.world_half_extent;
    settings_ = settings;
    const f32 cell = settings.cell_size > 0.5f ? settings.cell_size : 0.5f;
    const f32 half = settings.world_half_extent > cell ? settings.world_half_extent : cell;
    origin_x_ = -half;
    origin_z_ = -half;
    const f32 span = half * 2.0f;
    dim_x_ = static_cast<u32>(std::ceil(span / cell));
    dim_z_ = dim_x_;

    // A geometry change invalidates every cell assignment even if no entity
    // moved, so it forces a rebuild.
    if (settings.cell_size != previous_cell_size ||
        settings.world_half_extent != previous_half_extent) {
        dirty_ = true;
    }

    // Early exit: clean cache and the opt-in is enabled. The counter is left
    // untouched so callers can see that no counting sort ran this frame.
    if (settings.skip_unchanged_rebuild && !dirty_ && dim_x_ != 0u && !span_changed(entities)) {
        refresh_positions(entities);
        return;
    }

    ++rebuild_count_;
    if (dim_x_ == 0u) {
        clear();
        dirty_ = false; // the empty cache is consistent with the degenerate geometry
        return;
    }

    const usize cell_count = static_cast<usize>(dim_x_) * static_cast<usize>(dim_z_);
    cell_start_.assign(cell_count + 1u, 0u);
    sorted_.resize(entities.size());
    sorted_positions_.resize(entities.size());
    sorted_input_order_.resize(entities.size());
    cached_ids_.resize(entities.size());
    cached_cells_.resize(entities.size());

    for (usize index = 0; index < entities.size(); ++index) {
        const InterestEntity& entity = entities[index];
        u32 cx = 0;
        u32 cz = 0;
        cell_coords(entity.position, cx, cz);
        const u32 assigned = cell_index(cx, cz);
        ++cell_start_[assigned + 1u];
        cached_ids_[index] = entity.id;
        cached_cells_[index] = assigned;
    }
    for (usize index = 0; index < cell_count; ++index) {
        cell_start_[index + 1u] += cell_start_[index];
    }

    std::vector<u32> cursor(cell_count, 0u);
    for (usize index = 0; index < cell_count; ++index) {
        cursor[index] = cell_start_[index];
    }
    for (usize index = 0; index < entities.size(); ++index) {
        const InterestEntity& entity = entities[index];
        u32 cx = 0;
        u32 cz = 0;
        cell_coords(entity.position, cx, cz);
        const u32 destination = cursor[cell_index(cx, cz)]++;
        sorted_[destination] = entity.id;
        sorted_positions_[destination] = entity.position;
        sorted_input_order_[destination] = index;
    }
    dirty_ = false;
}

void InterestGrid::cell_coords(Vec3 position, u32& cx, u32& cz) const {
    const f32 cell = settings_.cell_size > 0.5f ? settings_.cell_size : 0.5f;
    const f32 raw_x = (position.x - origin_x_) / cell;
    const f32 raw_z = (position.z - origin_z_) / cell;
    // Clamp so out-of-world entities still occupy a deterministic border cell.
    const auto clamp_coord = [](f32 raw, u32 dimension) {
        if (!(raw > 0.0f)) {
            return 0u;
        }
        const u32 value = static_cast<u32>(raw);
        return value >= dimension ? dimension - 1u : value;
    };
    cx = clamp_coord(raw_x, dim_x_);
    cz = clamp_coord(raw_z, dim_z_);
}

void InterestGrid::query(const InterestView& view, const InterestSettings& settings,
                         std::vector<NetId>& out) const {
    query(view, settings, out, InterestOcclusion{});
}

void InterestGrid::query(const InterestView& view, const InterestSettings& settings,
                         std::vector<NetId>& out, const InterestOcclusion& occlusion,
                         u32* traces) const {
    if (dim_x_ == 0u || dim_z_ == 0u || sorted_.empty()) {
        return;
    }

    const f32 radius = settings.radius > 0.0f ? settings.radius : 0.0f;
    if (!view.has_viewpoint) {
        for (const NetId id : sorted_) {
            out.push_back(id);
        }
        std::sort(out.begin(), out.end());
        return;
    }

    const f32 cell = settings_.cell_size > 0.5f ? settings_.cell_size : 0.5f;
    const f32 min_x = view.position.x - radius;
    const f32 max_x = view.position.x + radius;
    const f32 min_z = view.position.z - radius;
    const f32 max_z = view.position.z + radius;

    const auto coord_for = [cell](f32 value, f32 origin) {
        const f32 raw = (value - origin) / cell;
        return raw <= 0.0f ? 0u : static_cast<u32>(raw);
    };

    const u32 min_cx = std::min(coord_for(min_x, origin_x_), dim_x_ - 1u);
    const u32 max_cx = std::min(coord_for(max_x, origin_x_), dim_x_ - 1u);
    const u32 min_cz = std::min(coord_for(min_z, origin_z_), dim_z_ - 1u);
    const u32 max_cz = std::min(coord_for(max_z, origin_z_), dim_z_ - 1u);

    for (u32 cz = min_cz; cz <= max_cz; ++cz) {
        for (u32 cx = min_cx; cx <= max_cx; ++cx) {
            const u32 index = cell_index(cx, cz);
            const u32 begin = cell_start_[index];
            const u32 end = cell_start_[index + 1u];
            for (u32 sorted_index = begin; sorted_index < end; ++sorted_index) {
                const Vec3 position = sorted_positions_[sorted_index];
                const InterestEntity entity{sorted_[sorted_index], position};
                if (!cheap_relevant(entity, view, settings, radius)) {
                    continue;
                }
                if (!settings.require_line_of_sight ||
                    trace_visible(entity, view, settings, occlusion, traces)) {
                    out.push_back(sorted_[sorted_index]);
                }
            }
        }
    }
    std::sort(out.begin(), out.end());
}

bool interest_relevant(const InterestEntity& entity,
                       const InterestView& view,
                       const InterestSettings& settings,
                       bool known,
                       bool always_relevant,
                       bool owned) {
    return interest_relevant(entity, view, settings, known, always_relevant, owned,
                             InterestOcclusion{});
}

bool interest_relevant(const InterestEntity& entity, const InterestView& view,
                       const InterestSettings& settings, bool known, bool always_relevant,
                       bool owned, const InterestOcclusion& occlusion) {
    if (always_relevant || owned || !view.has_viewpoint) {
        return true;
    }
    const f32 limit = known ? std::max(settings.leave_radius, settings.radius) : settings.radius;
    // Distance uses the leave radius for a known entity; the view cone does not -
    // a known entity behind the player stays relevant, exactly as before.
    if (!cheap_relevant(entity, view, settings, limit)) {
        return false;
    }
    if (!settings.require_line_of_sight || known) {
        return true;
    }
    return trace_visible(entity, view, settings, occlusion, nullptr);
}

// ---- Per-connection cull countdown ----------------------------------------
//
// Iris NetObjectGridFilter
// holds an object for FrameCountBeforeCulling frames after it leaves the cull

// State is keyed by stable NetId, so a destroyed object can never
// lend its countdown to a new object that reuses the same dense slot.

void InterestCullTracker::set_frames_before_cull(u32 frames) {
    frames_before_cull_ = frames;
    if (frames == 0u) {
        // Disabling must not leave holdover state behind: the next call has to
        // reproduce the v1 spatial result exactly.
        clear();
    }
}

void InterestCullTracker::clear() {
    countdowns_.clear();
    present_.clear();
    previous_present_.clear();
    frame_token_ = 0;
}

void InterestCullTracker::forget(NetId id) {
    const u32 key = pack_net_id(id);
    countdowns_.erase(key);
    present_.erase(key);
    previous_present_.erase(key);
}

void InterestCullTracker::advance(Countdown& state) const {
    // One decrement per frame token. note_tick() and relevant() both call this;
    // the token check makes that idempotent within a frame.
    if (state.token != frame_token_) {
        state.remaining = state.remaining > 0u ? state.remaining - 1u : 0u;
        state.token = frame_token_;
    }
}

void InterestCullTracker::note_tick() {
    ++frame_token_;
    for (auto it = countdowns_.begin(); it != countdowns_.end();) {
        advance(it->second);
        if (it->second.remaining == 0u) {
            it = countdowns_.erase(it);
        } else {
            ++it;
        }
    }
    // Presence is a rolling two-frame window; it is diagnostic bookkeeping and
    // is never what grants relevancy (the countdown does that).
    previous_present_.swap(present_);
    present_.clear();
}

bool InterestCullTracker::relevant(const InterestEntity& entity, const InterestView& view,
                                   const InterestSettings& settings, bool known,
                                   bool always_relevant, bool owned,
                                   const InterestOcclusion& occlusion) {
    // Geometry has a single source of truth: the v1 predicate, unchanged.
    const bool spatial = interest_relevant(entity, view, settings, known, always_relevant, owned,
                                           occlusion);
    if (frames_before_cull_ == 0u || !entity.id.valid()) {
        // v1: no bookkeeping, no state, identical result.
        return spatial;
    }
    // Unconditionally relevant entities need no cull state.
    if (always_relevant || owned || !view.has_viewpoint) {
        return spatial;
    }

    const u32 key = pack_net_id(entity.id);
    if (spatial) {
        // The frame the object was last in range is frame one of the holdover.
        present_.insert(key);
        Countdown& state = countdowns_[key];
        state.remaining = frames_before_cull_;
        state.token = frame_token_;
        return true;
    }

    // Out of range: only a live countdown keeps it relevant.
    const auto it = countdowns_.find(key);
    if (it == countdowns_.end()) {
        return false;
    }
    advance(it->second);
    if (it->second.remaining == 0u) {
        countdowns_.erase(it);
        return false;
    }
    return true;
}

u32 InterestCullTracker::countdown(NetId id) const {
    const auto it = countdowns_.find(pack_net_id(id));
    return it == countdowns_.end() ? 0u : it->second.remaining;
}

bool InterestCullTracker::is_present(NetId id) const {
    return present_.find(pack_net_id(id)) != present_.end();
}

bool InterestCullTracker::was_present_last_tick(NetId id) const {
    return previous_present_.find(pack_net_id(id)) != previous_present_.end();
}

bool interest_relevant(const InterestEntity& entity, const InterestView& view,
                       const InterestSettings& settings, bool known, bool always_relevant,
                       bool owned, InterestCullTracker& tracker) {
    return tracker.relevant(entity, view, settings, known, always_relevant, owned,
                            InterestOcclusion{});
}

bool interest_relevant(const InterestEntity& entity, const InterestView& view,
                       const InterestSettings& settings, bool known, bool always_relevant,
                       bool owned, InterestCullTracker& tracker, const InterestOcclusion& occlusion) {
    return tracker.relevant(entity, view, settings, known, always_relevant, owned, occlusion);
}

std::vector<NetId> interest_query_bruteforce(std::span<const InterestEntity> entities,
                                             const InterestView& view,
                                             const InterestSettings& settings) {
    return interest_query_bruteforce(entities, view, settings, InterestOcclusion{});
}

std::vector<NetId> interest_query_bruteforce(std::span<const InterestEntity> entities,
                                             const InterestView& view,
                                             const InterestSettings& settings,
                                             const InterestOcclusion& occlusion) {
    std::vector<NetId> result;
    result.reserve(entities.size());
    for (const InterestEntity& entity : entities) {
        if (interest_relevant(entity, view, settings, false, false, false, occlusion)) {
            result.push_back(entity.id);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace whale::net
