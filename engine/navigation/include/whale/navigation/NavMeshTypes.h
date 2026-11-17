#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <cmath>

namespace whale::navigation {

// ---- Which tile owns a point ------------------------------------------------
//
// ("[Navigation] HasCompleteDataInRadius
// and HasCompleteDataAroundSegment return false past the int32 tile grid", CL

// copied. the reference derived a tile coordinate with
// `(int)floor((loc - origin) / tile_size)`, which is undefined behaviour the moment
// the floor leaves int32 - a location far from the navmesh origin, or a non-finite
// one, does that - and then had its grid check happen *after* the narrowing cast, so
// the cast's answer was already whatever the compiler chose. Whale's tile mapping
// has the same shape and the same caller-supplied exposure (an off-mesh link's
// endpoints).
//
// The rule here is the reference's, in Whale's terms: do the whole computation in f64, refuse a
// non-finite point outright, and only narrow once the value is known to be inside the
// grid. The grid check is then an ordinary range test rather than a rescue.

// Whether a point lies on a tile of the grid, and which one. The grid is
// `tiles_x` by `tiles_y` tiles of `tile_width`, anchored at `origin` on the XZ
// plane. Returns false - and writes nothing - for a non-finite point, a
// non-positive tile width, an empty grid, or a point outside it. `out_x`/`out_y`
// are only then valid.
[[nodiscard]] inline bool point_on_tile_grid(const Vec3& point, const Vec3& origin,
                                              f32 tile_width, u32 tiles_x, u32 tiles_y,
                                              int& out_x, int& out_y) noexcept {
    if (!std::isfinite(point.x) || !std::isfinite(point.z) || !std::isfinite(tile_width) ||
        !(tile_width > 0.0f) || tiles_x == 0u || tiles_y == 0u) {
        return false;
    }
    const f64 raw_x = std::floor((static_cast<f64>(point.x) - static_cast<f64>(origin.x)) /
                                 static_cast<f64>(tile_width));
    const f64 raw_y = std::floor((static_cast<f64>(point.z) - static_cast<f64>(origin.z)) /
                                 static_cast<f64>(tile_width));
    if (!std::isfinite(raw_x) || !std::isfinite(raw_y)) {
        return false;
    }
    if (raw_x < 0.0 || raw_y < 0.0 || raw_x >= static_cast<f64>(tiles_x) ||
        raw_y >= static_cast<f64>(tiles_y)) {
        return false;
    }
 // The range test above bounds both values by the grid, so this narrowing cast
 // is defined whatever the compiler does with an out-of-range double.
    out_x = static_cast<int>(raw_x);
    out_y = static_cast<int>(raw_y);
    return true;
}

// Detour supports 64 area ids. Area 0 is ordinary ground by default; games can
// assign costs to the other ids and build off-mesh links with a conflicting
// area id to make them more or less attractive.
inline constexpr u32 kNavMaxAreas = 64;

// Default polygon flag bits. Ground polygons get `walkable_flags`, off-mesh
// links get one of the link flags. Query filters include/exclude these bits.
inline constexpr u16 kNavWalkableFlag = 0x0001;
inline constexpr u16 kNavJumpFlag = 0x0002;
inline constexpr u16 kNavTeleportFlag = 0x0004;
inline constexpr u16 kNavAllFlags = 0xFFFF;

// Recast parameters. Distances are metres and angles are degrees. The defaults
// target a humanoid walking on a 0.3 m grid; games should tune cell size and
// agent radius together so the erosion radius is at least two cells.
struct NavMeshBuildSettings {
    f32 cell_size = 0.3f;
    f32 cell_height = 0.2f;

    f32 agent_radius = 0.5f;
    f32 agent_height = 2.0f;
    f32 agent_max_climb = 0.4f;
    f32 agent_max_slope_deg = 45.0f;

    f32 max_edge_length = 12.0f;
    f32 max_simplification_error = 1.3f;
    f32 min_region_area = 8.0f;
    f32 merge_region_area = 20.0f;

    u32 max_verts_per_poly = 6; // Detour supports 3..6

 // Recast samples detail geometry at (cell_size * detail_sample_distance)
 // and accepts (cell_height * detail_sample_max_error) deviation. Zero
 // disables the corresponding detail stage.
    f32 detail_sample_distance = 6.0f;
    f32 detail_sample_max_error = 1.0f;

 // Tiling. Zero keeps the M19 single-tile behaviour. A positive value is
 // rounded to whole cells and becomes both the tile width and height. Each
 // tile is built with a border of (agent radius + 3) cells so walkable
 // polygons meet across seams; Detour stitches the neighbours when loaded.
    f32 tile_size = 0.0f;
    u32 max_tiles = 1024;
    u32 max_polys_per_tile = 4096;

 // Area id and flag bits assigned to every walkable ground polygon. Off-mesh
 // links carry their own values.
    u16 walkable_flags = kNavWalkableFlag;
    u8 ground_area = 0;
};

struct NavMeshBounds {
    Vec3 min{};
    Vec3 max{};
};

enum class NavOffMeshType : u8 {
    Jump = 0,
    Teleport = 1,
};

// Which way an off-mesh connection may be traversed.
//

// reversed direction") adds `DT_OFFMESH_CON_REVERSED` so a RightToLeft link is
// not silently generated as LeftToRight. Whale's vendored Detour is pinned
// upstream and only carries `DT_OFFMESH_CON_BIDIR`, so the reversed direction is
// expressed on the HOST side instead: a `Reverse` link is emitted as a forward
// connection with its two endpoints swapped, which produces the same one-way
// traversal in the same tile. That is the same trade the reference's own
// NavigationSystemTypes.cpp makes when it swaps the endpoints and leaves the
// direction LeftToRight.
enum class NavLinkDirection : u8 {
    BothWays = 0,
 // start -> end only.
    LeftToRight = 1,
 // end -> start only. Emitted as a swapped forward connection.
    RightToLeft = 2,
};

// A jump or teleport connection across a gap. Both endpoints are world space
// and should lie on or near walkable polygons. `flags == 0` selects the
// default flag for the connection type; `area` is a Detour area id used by
// query area costs. `direction` decides which ways the link may be walked.
//
// `bidirectional` is the legacy spelling of `direction == BothWays` and is kept
// so existing callers and fixtures compile unchanged; setting `direction` to
// anything else takes precedence over it (the two cannot disagree, because a
// non-BothWays `direction` is the only way to say otherwise). Prefer `direction`
// for new code.
struct NavOffMeshLink {
    Vec3 start{};
    Vec3 end{};
    f32 radius = 0.3f;
    bool bidirectional = true;
    u16 flags = 0;
    u8 area = 0;
    u32 user_id = 0;
    NavOffMeshType type = NavOffMeshType::Jump;
    NavLinkDirection direction = NavLinkDirection::BothWays;

 // The effective direction: `direction` wins when it is set to a one-way
 // value, otherwise the legacy `bidirectional` flag decides.
    [[nodiscard]] bool traversable_both_ways() const noexcept {
        return direction == NavLinkDirection::BothWays && bidirectional;
    }
    [[nodiscard]] bool traversable_end_to_start() const noexcept {
        return direction == NavLinkDirection::RightToLeft || traversable_both_ways();
    }
};

// Generation-time, opt-in diagnostic for one off-mesh link whose endpoint tiles


// link is assigned to — and `min_x/min_y` anchors the 2x2 block `[min_x, min_x+1]
// x [min_y, min_y+1]` that will be connected. Produced only by a tiled
// NavMesh::build that requests diagnostics; never by deserialize or streaming.
struct LinkSpanDiagnostic {
    u32 link_id = 0; // index of the link in the build's offmesh_links span
    u32 user_id = 0; // NavOffMeshLink::user_id, preserved verbatim
    Vec3 start{};
    Vec3 end{};
    int tile_x = 0;
    int tile_y = 0;
    int min_x = 0;
    int min_y = 0;
};

// Per-query traversal policy. `include_flags` is a mask: a polygon must share
// at least one bit. `exclude_flags` rejects matching polygons. Area costs are
// indexed by Detour area id; ids without an explicit cost use 1.
struct NavQueryFilter {
    u16 include_flags = kNavAllFlags;
    u16 exclude_flags = 0;
    Array<f32> area_costs;

    [[nodiscard]] f32 area_cost(u8 area) const noexcept {
        return area < area_costs.size() ? area_costs[area] : 1.0f;
    }

 // A cost that is not finite, or is not strictly positive, is refused instead of
 // stored: NavMesh::find_path() hands this value straight to the vendored
 // Detour filter (NavMesh.cpp), where a zero or negative cost makes an area free
 // and a non-finite one poisons every comparison - the search then returns a
 // path with no error reported. Refusing matches the rule the crowd path already
 // applies to the same quantity (Crowd::set_area_cost clamps to 0..64 and rejects
 // a non-finite cost), so both readers of a cost now agree on what a usable cost
 // is. `false` means the value was not stored and the previous cost stands.
    [[nodiscard]] bool set_area_cost(u8 area, f32 cost) {
        if (!std::isfinite(cost) || cost <= 0.0f || cost > 64.0f) {
            return false;
        }
        if (area_costs.size() <= area) {
            area_costs.resize(static_cast<usize>(area) + 1u);
            for (usize index = 0; index < area_costs.size(); ++index) {
                if (area_costs[index] <= 0.0f) {
                    area_costs[index] = 1.0f;
                }
            }
        }
        area_costs[area] = cost;
        return true;
    }
};

enum class NavPathStatus : u8 {
    Success = 0,
    Partial = 1,
    Failed = 2,
    Invalid = 3,
};

// World-space waypoints. The first point is the closest navmesh point to the
// requested start; the last point is the requested end or, for a partial path,
// the furthest reachable point.
struct NavPath {
    Array<Vec3> points;
    NavPathStatus status = NavPathStatus::Failed;

    [[nodiscard]] bool success() const noexcept { return status == NavPathStatus::Success; }
    [[nodiscard]] bool partial() const noexcept { return status == NavPathStatus::Partial; }
    [[nodiscard]] f32 length() const noexcept;
};

// Detour's path finder works on a fixed node array. `max_nodes` bounds the
// polygon corridor; `max_straight_points` bounds the waypoint output (zero
// means max_nodes + 2). `max_path_length` truncates a path and marks it
// partial when the walked distance would exceed the limit.
struct NavPathQuerySettings {
    u32 max_nodes = 512;
    u32 max_straight_points = 0;
    f32 max_path_length = 0.0f;
    f32 search_extents = 2.0f;
    NavQueryFilter filter{};
 // Opt-in string-pulling tolerance: how far above or below the walkable
 // surface a shortcut segment may run and still be taken. Detour's string
 // puller stops at every corridor edge, so a path around a one-cell step is a
 // staircase of waypoints; with a positive tolerance the puller accepts the
 // crossing when the segment stays within this many metres of the surface and
 // drops the waypoint. Zero (the default) keeps the historic byte-identical
 // result, and a non-finite or negative value is treated as zero.
    f32 height_tolerance = 0.0f;
};

// ---------------------------------------------------------------------------
// Opt-in pathfinding observer.
//
// the reference's equivalent hooks are world/tile-lifecycle driven, run async repaths and
// commit under transactions. Whale has no tile-actor lifecycle, no async
// repath queue and no transaction commit phase, so none of those behaviours is
// faked here: this is a synchronous, per-query funnel around NavMesh::find_path
// only. No observer is registered by default, and neither NavPath nor any
// asset/wire/GPU layout changes.
// ---------------------------------------------------------------------------

// Why a query stopped before producing a corridor. Early refusals are reported
// through on_attempt_rejected; the same call still emits exactly one finish.
enum class NavPathRejectReason : u8 {
    InvalidMesh = 0,    // navmesh has no Detour mesh (default or moved-from)
    NoStartPoly = 1,    // start has no nearest poly inside the search extents
    NoGoalPoly = 2,     // end has no nearest poly inside the search extents
    NoCorridor = 3,     // Detour findPath failed or returned an empty corridor
    NoStraightPath = 4, // Detour findStraightPath failed or returned no points
};

// Owned copy of one find_path call's inputs. A callback never has to rely on
// the caller's buffers still being alive.
struct NavPathQueryInfo {
    Vec3 start{};
    Vec3 end{};
    NavPathQuerySettings settings{};
};

// One Detour corridor polygon captured at solve time. `poly_ref` is the opaque
// Detour reference; `area` and `flags` come from the live polygon data when it
// can be looked up, otherwise from the mesh's build settings.
struct NavCorridorPoly {
    u64 poly_ref = 0;
    u8 area = 0;
    u16 flags = 0;
};

// Fixed at registration. Corridor capture is off by default: the unobserved
// find_path path performs no extra allocation or copying.
struct NavPathObserverOptions {
    bool capture_corridor = false;
};

// Single-slot observer for the find_path funnel. Callbacks run on the query
// thread inside find_path; an observer must not destroy itself from a callback,
// and nested find_path calls from a callback are suppressed by a re-entry latch.
class NavPathfindingObserver {
public:
    virtual ~NavPathfindingObserver() = default;

 // Emitted once at the top of every find_path call, before any Detour solve.
    virtual void on_query_started(const NavPathQueryInfo& query) = 0;

 // Emitted exactly once per call, at whichever stage terminates it: after a
 // failed solve, after a failed straight path, or after a completed path.
 // `success` is true only when a usable path was produced (Success or
 // Partial); Failed/Invalid calls report false and an empty corridor.
    virtual void on_query_finished(NavPathStatus status, bool success, u32 poly_count,
                                   const Array<NavCorridorPoly>& corridor_metadata) = 0;

    virtual void on_attempt_rejected(NavPathRejectReason reason) = 0;
};

struct NavClosestPoint {
    Vec3 point{};
    bool found = false;
};

struct NavRaycastHit {
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 fraction = 1.0f;
    bool hit = false;
};

struct NavRandomPoint {
    Vec3 point{};
    bool found = false;
};

struct NavMeshEdge {
    Vec3 from{};
    Vec3 to{};
};

// One built tile. `bounds` is the nominal (non-overlapping) tile rectangle used
// for by-position streaming; the Detour header carries the expanded build
// bounds needed for cross-seam stitching.
struct NavTileInfo {
    int x = 0;
    int y = 0;
    NavMeshBounds bounds{};
    u32 poly_count = 0;
    bool loaded = false;
};

} // namespace whale::navigation
