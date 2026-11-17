#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/net/NetTypes.h"

#include <functional>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace whale::net {

// Straight-line visibility probe supplied by the caller.
//
// engine/net has no physics dependency (the network layer must stay usable in a
// headless build and in tests without Jolt), so the server passes a small lambda
// over its own world: "is the segment from `from` to `to` blocked?". Returning
// true means the entity is *not* visible. A null probe disables visibility
// screening and leaves interest exactly as it was.
using InterestOcclusion = std::function<bool(const Vec3& from, const Vec3& to)>;

// One XZ interest grid is built per tick and shared by every client's view.
// Screening is coarse by design: a circle test on the ground plane, an optional
// view cone, and then - only for the survivors - a bounded number of
// line-of-sight traces.
struct InterestSettings {
    f32 cell_size = 32.0f;
    // The grid is clamped to this square. Entities outside it land in a border
    // cell and are rejected by the exact distance test, as in the reference
    // ReplicationGraph grid.
    f32 world_half_extent = 1024.0f;
    f32 radius = 120.0f;
    // A client keeps an already-known entity until it passes the leave radius.
    // Hysteresis stops an entity on the boundary from flapping every tick.
    f32 leave_radius = 132.0f;
    // Cosine of the half-angle of an optional view cone. Values <= -1 disable
    // the cone. Always-relevant and owned entities bypass it in the server.
    f32 view_cone_cos = -1.0f;
    // Entities closer than this are never culled by the view cone (a player
    // standing inside a prop still sees it).
    f32 view_cone_near_radius = 2.0f;
    // Line-of-sight screening. Off by default; a session that already runs an
    // interest radius pays nothing until it opts in *and* supplies a probe.
    bool require_line_of_sight = false;
    // The trace runs at this height above the viewpoint and above the entity, so
    // an entity on the far side of a low wall is blocked while one on a ledge is
    // not. Both ends use the same height on purpose: a single number cannot drift
    // into "trace from the eyes to the feet", which reports every floor as a wall.
    f32 line_of_sight_height = 1.5f;
    // v2: number of vertical samples per line-of-sight test. 1 keeps the v1
    // single-height trace. N > 1 traces heights h/N .. h and treats the entity
    // as visible when any sample is clear, so a low wall no longer hides a
    // large entity. Each sample is charged to the trace budget below.
    u32 line_of_sight_samples = 1;
    // Budget per query. Entities are traced in the grid's deterministic traversal
    // order and anything past the budget is *accepted*: a crowded tick degrades to
    // the cheaper test rather than stalling, and the degradation is identical on
    // every machine running the same inputs.
    u32 max_line_of_sight_traces = 64;
    // v3 opt-in: an entity that leaves the cull radius stays relevant for this
    // many frames. The frame it was last in range counts as frame one, so N=3
    // means "in range on frame 0, still held on frames 1 and 2, culled on frame
    // 3". 0 (the default) keeps the v1 spatial-only behaviour byte-for-byte.
    // This is session-wide configuration; the per-connection countdown state is
    // held by InterestCullTracker and is inert until it opts in as well.
    u32 frames_before_cull = 0;

    // Spatial-cache invalidation
    // CacheOverlappingLeaves: a cache derived from leaf bounds plus the node
    // hierarchy stays valid while neither changed, so the rebuild is skipped
    // when the cache is clean
    // This only changes *how often* the counting sort runs, never the query
    // answer: a clean grid still refreshes exact positions in place. Set false
    // to get the original rebuild-every-call path byte-for-byte.
    bool skip_unchanged_rebuild = true;
};

struct InterestEntity {
    NetId id{};
    Vec3 position{};
};

struct InterestView {
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, 1.0f};
    bool has_viewpoint = true;
};

// Uniform XZ grid in compressed-row (CSR) form. Building is a counting sort:
// count, prefix sum, scatter. Queries walk only the cells overlapping the
// interest circle and then apply the exact distance test.
class InterestGrid {
public:
    void rebuild(std::span<const InterestEntity> entities, const InterestSettings& settings);
    void clear();

    // Appends relevant NetIds in ascending NetId order. The output is sorted so
    // a query is deterministic regardless of cell traversal order.
    void query(const InterestView& view,
               const InterestSettings& settings,
               std::vector<NetId>& out) const;

    // Same query with line-of-sight screening. `occlusion` may be empty, which is
    // equivalent to the overload above. `traces` (optional) receives how many
    // segments were actually probed, so a session can log the cost of the budget.
    void query(const InterestView& view,
               const InterestSettings& settings,
               std::vector<NetId>& out,
               const InterestOcclusion& occlusion,
               u32* traces = nullptr) const;

    [[nodiscard]] bool empty() const noexcept { return sorted_.empty(); }
    [[nodiscard]] usize entity_count() const noexcept { return sorted_.size(); }
    [[nodiscard]] usize cell_count() const noexcept { return cell_start_.empty() ? 0 : cell_start_.size() - 1; }
    [[nodiscard]] f32 cell_size() const noexcept { return settings_.cell_size; }
    [[nodiscard]] f32 origin_x() const noexcept { return origin_x_; }
    [[nodiscard]] f32 origin_z() const noexcept { return origin_z_; }
    [[nodiscard]] u32 dim_x() const noexcept { return dim_x_; }
    [[nodiscard]] u32 dim_z() const noexcept { return dim_z_; }

    // Diagnostics / test introspection. Counts full counting-sort rebuilds only:
    // a skipped clean cache or an explicit clear() does not increment it.
    [[nodiscard]] u64 rebuild_count() const noexcept { return rebuild_count_; }
    [[nodiscard]] bool cache_dirty() const noexcept { return dirty_; }
    // Force the next rebuild to do the real work. Only needed by callers that
    // change cache inputs outside the entity span / settings pair; ordinary
    // add/remove/cross-cell-move is detected automatically.
    void mark_dirty() noexcept { dirty_ = true; }

private:
    void cell_coords(Vec3 position, u32& cx, u32& cz) const;
    [[nodiscard]] u32 cell_index(u32 cx, u32 cz) const { return cz * dim_x_ + cx; }

    // Cache-key comparison for the incoming entity span. The cell assignment is
    // the key: a move inside a cell is not dirty, a cross-cell move is.
    [[nodiscard]] bool span_changed(std::span<const InterestEntity> entities) const;
    // Clean-cache fast path. The CSR layout is unchanged, but exact positions
    // may have moved within their cells and query() reads those positions.
    void refresh_positions(std::span<const InterestEntity> entities);

    bool dirty_ = true; // the very first rebuild always does the real work
    u64 rebuild_count_ = 0;
    // Cache keys captured at the last full rebuild, in input-span order.
    std::vector<NetId> cached_ids_;
    std::vector<u32> cached_cells_;
    // For each CSR slot, the input index that wrote it. Lets refresh_positions
    // update exact positions without re-running the counting sort or allocating.
    std::vector<usize> sorted_input_order_;

    InterestSettings settings_{};
    f32 origin_x_ = -1024.0f;
    f32 origin_z_ = -1024.0f;
    u32 dim_x_ = 0;
    u32 dim_z_ = 0;
    std::vector<u32> cell_start_;
    std::vector<NetId> sorted_;
    std::vector<Vec3> sorted_positions_;
};

// Straight O(n) scan used by unit tests as the reference for the grid.
[[nodiscard]] std::vector<NetId> interest_query_bruteforce(
    std::span<const InterestEntity> entities,
    const InterestView& view,
    const InterestSettings& settings);

[[nodiscard]] std::vector<NetId> interest_query_bruteforce(
    std::span<const InterestEntity> entities,
    const InterestView& view,
    const InterestSettings& settings,
    const InterestOcclusion& occlusion);

// Server-side relevancy decision for one entity. `known` selects the leave
// radius; always-relevant and owned entities bypass distance and the cone.
[[nodiscard]] bool interest_relevant(const InterestEntity& entity,
                                     const InterestView& view,
                                     const InterestSettings& settings,
                                     bool known,
                                     bool always_relevant,
                                     bool owned);

// Visibility is an *entry* test only: an entity the client already knows stays
// relevant until it leaves the leave radius, even when something moves in front
// of it. Toggling on visibility alone makes an entity pop and re-spawn every time
// a door swings past, and the client would see a spawn/despawn storm instead of an
// object it simply cannot see for a moment. A "recently visible" timer belongs to
// the caller's known-set bookkeeping, not to this predicate.
[[nodiscard]] bool interest_relevant(const InterestEntity& entity,
                                     const InterestView& view,
                                     const InterestSettings& settings,
                                     bool known,
                                     bool always_relevant,
                                     bool owned,
                                     const InterestOcclusion& occlusion);

// Per-connection cull holdover. Iris NetObjectGridFilter
// keeps an object relevant
// for FrameCountBeforeCulling frames after it leaves the cull distance, and a
// destroyed object's countdown must not carry over to whatever reuses its

//
// One tracker per connection. Countdowns are keyed by the *stable* NetId
// (slot + generation via pack_net_id), never by a dense array slot: recycling a
// slot for a new generation cannot inherit a dead object's remaining frames,
// and an explicit forget() clears the id even if a generation is ever reused.
//
// Every member is inert while frames_before_cull == 0 (the default), so an
// existing call site that never opts in keeps the exact v1 spatial answer.
class InterestCullTracker {
public:
    // Set to 0 to disable. Disabling clears any live state so a later re-enable
    // starts from a clean slate.
    void set_frames_before_cull(u32 frames);
    [[nodiscard]] u32 frames_before_cull() const noexcept { return frames_before_cull_; }
    // Copy the session opt-in out of an InterestSettings (convenience).
    void configure(const InterestSettings& settings) { set_frames_before_cull(settings.frames_before_cull); }

    // Advance one simulation frame for this connection. Call once per tick,
    // before asking about that frame's entities. Bumps the per-frame token and
    // decrements each live countdown exactly once; a repeated call inside the
    // same frame is harmless because each entry remembers the token it was last
    // advanced on. This is the tick boundary the countdown relies on - there is
    // no ambient clock in engine/net, so a caller that never calls this (or
    // otherwise bumps the token) will hold entities indefinitely.
    void note_tick();
    // Aliases for call sites that already speak in tick/begin_tick terms.
    void begin_tick() { note_tick(); }
    void update_countdowns() { note_tick(); }

    // Forget a destroyed entity's stable id. Use this on despawn so a new object
    // that lands in the same dense slot starts with no countdown at all.
    void forget(NetId id);
    void remove(NetId id) { forget(id); }
    void clear();

    // Relevance including holdover. `known` selects the leave radius as in the
    // spatial predicate; the countdown extends it, never replaces it.
    [[nodiscard]] bool relevant(const InterestEntity& entity, const InterestView& view,
                                const InterestSettings& settings, bool known, bool always_relevant,
                                bool owned,
                                const InterestOcclusion& occlusion = InterestOcclusion{});

    // Diagnostics / test introspection.
    [[nodiscard]] u32 countdown(NetId id) const;
    [[nodiscard]] bool is_present(NetId id) const;
    [[nodiscard]] bool was_present_last_tick(NetId id) const;
    [[nodiscard]] usize active_countdowns() const noexcept { return countdowns_.size(); }
    [[nodiscard]] u64 frame_token() const noexcept { return frame_token_; }

private:
    struct Countdown {
        u32 remaining = 0;
        u64 token = 0;
    };
    void advance(Countdown& state) const;

    u32 frames_before_cull_ = 0;
    u64 frame_token_ = 0;
    // Countdown is keyed by stable wire id (slot + generation), not a dense
    // slot, so index reuse cannot leak state.
    std::map<u32, Countdown> countdowns_;
    // Which stable ids were spatially in range this tick / the previous tick.
    // Holdover-only ids are deliberately not present in either set.
    std::set<u32> present_;
    std::set<u32> previous_present_;
};

// Tracker-aware overloads. The existing overloads above are untouched and keep
// the v1 behaviour; these are the only entry points that consult a tracker.
[[nodiscard]] bool interest_relevant(const InterestEntity& entity,
                                     const InterestView& view,
                                     const InterestSettings& settings,
                                     bool known,
                                     bool always_relevant,
                                     bool owned,
                                     InterestCullTracker& tracker);

[[nodiscard]] bool interest_relevant(const InterestEntity& entity,
                                     const InterestView& view,
                                     const InterestSettings& settings,
                                     bool known,
                                     bool always_relevant,
                                     bool owned,
                                     InterestCullTracker& tracker,
                                     const InterestOcclusion& occlusion);

} // namespace whale::net
