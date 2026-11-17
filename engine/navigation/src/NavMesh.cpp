#include "whale/navigation/NavMesh.h"
#include "whale/core/FormatMagic.h"
#include "whale/core/Log.h"
#include <array>

#include "whale/math/Math.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace whale::navigation {

namespace {

constexpr u32 kAssetVersion = 2;
constexpr u32 kAssetVersionLegacy = 1;
constexpr std::array<u8, 4> kAssetMagic = format::magic_bytes<4>(format::kNavMesh);
constexpr int kMaxContourVerts = 4000;
constexpr int kMaxQueryNodes = 2048;
constexpr u32 kRandomSeed = 0x9E3779B9u;

// Detour stores tile and polygon ids in one 32-bit reference when
// DT_POLYREF64 is off. Leave at least ten salt bits so repeated unload/load
// cycles allocate fresh references.
constexpr u32 kMaxReferenceBits = 22;
// x, y, six bounds floats and a data size, plus at least one payload byte.
constexpr usize kMinSerializedTileBytes = 4u + 4u + 24u + 4u + 1u;

// Opt-in vertical tolerance for the string puller,

// vertex only where the corridor's direction changes, so a staircase of walkable
// terraces is emitted as one straight line that steers over the steps. the reference's
// answer is a new DT_STRAIGHTPATH_ALL_CROSSINGS query plus a vertical funnel
// inside the puller: every corridor edge becomes a crossing, the crossings are
// ordered by their advance along the corridor, and a segment is kept open only
// while it stays within the tolerance band of every crossing it spans.
//
// `points` is the path Detour returned for that query, one vertex per crossing in
// corridor order. `s[index]` is the horizontal advance of that crossing from the
// anchor and `h[index]` its height. The anchor is the last emitted vertex;
// [slope_min, slope_max] is the intersection of the tolerance intervals of every
// crossing since the anchor; a crossing whose exact slope from the anchor falls
// outside that interval cannot be reached within the tolerance, so the pending
// vertex closes the segment and becomes the new anchor. The first and last
// vertices always survive, and a crossing that cannot be measured (non-finite
// height, or no advance from the anchor) closes the segment instead of being
// dropped, so the funnel never invents geometry.
void merge_crossings_within_height_tolerance(Array<Vec3>& points, f32 tolerance) {
    if (points.size() < 3u || tolerance <= 0.0f) {
        return;
    }

    std::vector<f32> s(points.size(), 0.0f);
    std::vector<f32> h(points.size(), 0.0f);
    for (usize index = 0; index < points.size(); ++index) {
        const Vec3& point = points[index];
        h[index] = point.y;
        if (index > 0) {
            const Vec3& previous = points[index - 1];
            const f32 dx = point.x - previous.x;
            const f32 dz = point.z - previous.z;
            const f32 step = std::sqrt(dx * dx + dz * dz);
            s[index] = s[index - 1] + (std::isfinite(step) ? step : 0.0f);
        }
    }
    constexpr f32 kMinAdvance = 1.0e-6f;
    const f32 infinite = std::numeric_limits<f32>::infinity();

    Array<Vec3> out;
    out.reserve(points.size());
    out.push_back(points.front());

    usize anchor = 0u;  // index of the last emitted vertex
    usize pending = 1u; // candidate vertex for the next closure
    f32 slope_min = -infinite;
    f32 slope_max = infinite;
    for (usize index = 1; index + 1u < points.size(); ++index) {
        const f32 advance = s[index] - s[anchor];
        if (!std::isfinite(h[index]) || !std::isfinite(h[anchor]) || !(advance > kMinAdvance)) {
 // A crossing stacked on the anchor carries no new interval, and an
 // unmeasurable height closes rather than guesses: either way emit the
 // pending vertex and re-anchor with an unconstrained funnel.
            out.push_back(points[pending]);
            anchor = pending;
            pending = index;
            slope_min = -infinite;
            slope_max = infinite;
            continue;
        }
        const f32 rise = h[index] - h[anchor];
        const f32 slope = rise / advance;
        if (slope < slope_min || slope > slope_max) {
 // This crossing is outside the funnel the segment has been keeping:
 // close it at the pending vertex and restart from there, constrained
 // only by this crossing.
            out.push_back(points[pending]);
            anchor = pending;
            pending = index;
            const f32 restart = s[index] - s[anchor];
            if (restart > kMinAdvance && std::isfinite(h[index]) && std::isfinite(h[anchor])) {
                const f32 restart_rise = h[index] - h[anchor];
                slope_min = (restart_rise - tolerance) / restart;
                slope_max = (restart_rise + tolerance) / restart;
            } else {
                slope_min = -infinite;
                slope_max = infinite;
            }
            continue;
        }
        slope_min = std::max(slope_min, (rise - tolerance) / advance);
        slope_max = std::min(slope_max, (rise + tolerance) / advance);
        pending = index;
    }

    out.push_back(points[pending]);
    out.push_back(points.back());
    points = out;
}
[[nodiscard]] f32 clamp_extent(f32 value) {
    return clamp(std::isfinite(value) ? value : 2.0f, 0.1f, 100.0f);
}

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
 *error = message;
    }
}

// Scoped re-entry guard for the opt-in observer. find_path is const and the
// shared NavMesh may be observed from a const host pointer, so the latch lives
// in Impl and is held only for the duration of one dispatching call.
struct DispatchLatch {
    bool* flag = nullptr;

    DispatchLatch() = default;
    explicit DispatchLatch(bool& target) noexcept : flag(&target) { target = true; }
    ~DispatchLatch() {
        if (flag != nullptr) {
 *flag = false;
        }
    }
    DispatchLatch(const DispatchLatch&) = delete;
    DispatchLatch& operator=(const DispatchLatch&) = delete;
};

void append_bytes(Array<u8>& out, const void* data, usize count) {
    if (count == 0) {
        return;
    }
    const auto* source = static_cast<const u8*>(data);
    for (usize index = 0; index < count; ++index) {
        out.push_back(source[index]);
    }
}

void append_u32(Array<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value));
    out.push_back(static_cast<u8>(value >> 8));
    out.push_back(static_cast<u8>(value >> 16));
    out.push_back(static_cast<u8>(value >> 24));
}

void append_i32(Array<u8>& out, int value) {
    append_u32(out, std::bit_cast<u32>(static_cast<std::int32_t>(value)));
}

void append_u64(Array<u8>& out, u64 value) {
    append_u32(out, static_cast<u32>(value));
    append_u32(out, static_cast<u32>(value >> 32));
}

void append_f32(Array<u8>& out, f32 value) {
    append_u32(out, std::bit_cast<u32>(value));
}

[[nodiscard]] u64 hash_bytes(u64 hash, const void* data, usize count) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize index = 0; index < count; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

void hash_u32(u64& hash, u32 value) {
    const u8 bytes[4] = {static_cast<u8>(value), static_cast<u8>(value >> 8), static_cast<u8>(value >> 16),
                         static_cast<u8>(value >> 24)};
    hash = hash_bytes(hash, bytes, sizeof(bytes));
}

void hash_f32(u64& hash, f32 value) {
    hash_u32(hash, std::bit_cast<u32>(value));
}

void hash_settings(u64& hash, const NavMeshBuildSettings& settings) {
    hash_f32(hash, settings.cell_size);
    hash_f32(hash, settings.cell_height);
    hash_f32(hash, settings.agent_radius);
    hash_f32(hash, settings.agent_height);
    hash_f32(hash, settings.agent_max_climb);
    hash_f32(hash, settings.agent_max_slope_deg);
    hash_f32(hash, settings.max_edge_length);
    hash_f32(hash, settings.max_simplification_error);
    hash_f32(hash, settings.min_region_area);
    hash_f32(hash, settings.merge_region_area);
    hash_f32(hash, settings.detail_sample_distance);
    hash_f32(hash, settings.detail_sample_max_error);
    hash_u32(hash, settings.max_verts_per_poly);
    hash_f32(hash, settings.tile_size);
    hash_u32(hash, settings.max_tiles);
    hash_u32(hash, settings.max_polys_per_tile);
    hash_u32(hash, settings.walkable_flags);
    hash_u32(hash, settings.ground_area);
}

void hash_bounds(u64& hash, const NavMeshBounds& bounds) {
    hash_f32(hash, bounds.min.x);
    hash_f32(hash, bounds.min.y);
    hash_f32(hash, bounds.min.z);
    hash_f32(hash, bounds.max.x);
    hash_f32(hash, bounds.max.y);
    hash_f32(hash, bounds.max.z);
}

void hash_vec3(u64& hash, const Vec3& value) {
    hash_f32(hash, value.x);
    hash_f32(hash, value.y);
    hash_f32(hash, value.z);
}

[[nodiscard]] u32 ceil_log2(u32 value) {
    return value <= 1 ? 0u : std::bit_width(value - 1u);
}

[[nodiscard]] bool references_fit(u32 max_tiles, u32 max_polys) {
    if (max_tiles == 0 || max_polys == 0) {
        return false;
    }
    return ceil_log2(max_tiles) + ceil_log2(max_polys) <= kMaxReferenceBits;
}

[[nodiscard]] bool validate_settings(const NavMeshBuildSettings& settings, std::string* error) {
    if (!std::isfinite(settings.cell_size) || settings.cell_size < 0.05f ||
        !std::isfinite(settings.cell_height) || settings.cell_height < 0.05f) {
        set_error(error, "navmesh cell size and height must be at least 0.05");
        return false;
    }
    if (!std::isfinite(settings.agent_radius) || settings.agent_radius <= 0.0f ||
        !std::isfinite(settings.agent_height) || settings.agent_height <= 0.0f) {
        set_error(error, "navmesh agent radius and height must be positive");
        return false;
    }
    if (!std::isfinite(settings.agent_max_slope_deg) || settings.agent_max_slope_deg <= 0.0f ||
        settings.agent_max_slope_deg >= 90.0f) {
        set_error(error, "navmesh max slope must be between 0 and 90 degrees");
        return false;
    }
    if (!std::isfinite(settings.agent_max_climb) || settings.agent_max_climb < 0.0f) {
        set_error(error, "navmesh max climb must be non-negative");
        return false;
    }
 // Detour tiles support at most DT_VERTS_PER_POLYGON (6) vertices per poly.
    if (settings.max_verts_per_poly < 3 || settings.max_verts_per_poly > 6) {
        set_error(error, "navmesh max_verts_per_poly must be in [3, 6]");
        return false;
    }
    if (!std::isfinite(settings.tile_size) || settings.tile_size < 0.0f) {
        set_error(error, "navmesh tile_size must be zero or positive");
        return false;
    }
    if (settings.ground_area >= kNavMaxAreas) {
        set_error(error, "navmesh ground_area must be below 64");
        return false;
    }
    if (!references_fit(settings.max_tiles, settings.max_polys_per_tile)) {
        set_error(error, "navmesh max_tiles/max_polys_per_tile exceed Detour reference bits");
        return false;
    }
    return true;
}

[[nodiscard]] bool validate_links(std::span<const NavOffMeshLink> links, std::string* error) {
    for (const NavOffMeshLink& link : links) {
        if (!std::isfinite(link.start.x) || !std::isfinite(link.start.y) || !std::isfinite(link.start.z) ||
            !std::isfinite(link.end.x) || !std::isfinite(link.end.y) || !std::isfinite(link.end.z)) {
            set_error(error, "off-mesh link endpoint is not finite");
            return false;
        }
        if (!std::isfinite(link.radius) || link.radius <= 0.0f) {
            set_error(error, "off-mesh link radius must be positive");
            return false;
        }
        if (link.area >= kNavMaxAreas) {
            set_error(error, "off-mesh link area must be below 64");
            return false;
        }
    }
    return true;
}

// one
// generation-time diagnostic per link whose endpoint tiles exceed a 2x2 block.
// `point_tile` is the very same origin/tile-width mapping used to assign links
// to tiles, so the warning cannot disagree with the link's real placement.
template <typename PointTile>
void collect_spanning_link_diagnostics(std::span<const NavOffMeshLink> links, PointTile point_tile,
                                       std::vector<LinkSpanDiagnostic>& out) {
    for (usize index = 0; index < links.size(); ++index) {
        const NavOffMeshLink& link = links[index];

 // An endpoint with no owning tile cannot be attributed; stay quiet.
        int start_x = 0;
        int start_y = 0;
        int end_x = 0;
        int end_y = 0;
        if (!point_tile(link.start, start_x, start_y) || !point_tile(link.end, end_x, end_y)) {
            continue;
        }

        int min_x = std::min(start_x, end_x);
        int max_x = std::max(start_x, end_x);
        int min_y = std::min(start_y, end_y);
        int max_y = std::max(start_y, end_y);
        const Vec3 midpoint{(link.start.x + link.end.x) * 0.5f, (link.start.y + link.end.y) * 0.5f,
                            (link.start.z + link.end.z) * 0.5f};
        int mid_x = 0;
        int mid_y = 0;
        if (point_tile(midpoint, mid_x, mid_y)) {
            min_x = std::min(min_x, mid_x);
            max_x = std::max(max_x, mid_x);
            min_y = std::min(min_y, mid_y);
            max_y = std::max(max_y, mid_y);
        }
        if (max_x - min_x <= 1 && max_y - min_y <= 1) {
            continue;
        }

        LinkSpanDiagnostic diagnostic;
        diagnostic.link_id = static_cast<u32>(index);
        diagnostic.user_id = link.user_id;
        diagnostic.start = link.start;
        diagnostic.end = link.end;
        diagnostic.tile_x = start_x;
        diagnostic.tile_y = start_y;
        diagnostic.min_x = min_x;
        diagnostic.min_y = min_y;
        out.push_back(diagnostic);

        WHALE_LOG_WARN("navmesh.offmesh",
                       "off-mesh link {} (user_id {}) spans more than a 2x2 tile block: "
                       "start=({:.3f}, {:.3f}, {:.3f}) end=({:.3f}, {:.3f}, {:.3f}) "
                       "owner=({}, {}) block=[{}, {}]x[{}, {}]",
                       diagnostic.link_id, diagnostic.user_id, link.start.x, link.start.y, link.start.z,
                       link.end.x, link.end.y, link.end.z, start_x, start_y, min_x, min_x + 1, min_y,
                       min_y + 1);
    }
}

struct BuildBuffers {
    std::vector<f32> positions;
    std::vector<int> indices;
};

[[nodiscard]] bool make_buffers(std::span<const Vec3> positions, std::span<const u32> indices,
                                BuildBuffers& buffers, std::string* error) {
    if (positions.size() < 3 || indices.size() < 3 || indices.size() % 3 != 0) {
        set_error(error, "navmesh input needs at least one triangle");
        return false;
    }
    if (positions.size() > static_cast<usize>(std::numeric_limits<int>::max()) / 3 ||
        indices.size() > static_cast<usize>(std::numeric_limits<int>::max())) {
        set_error(error, "navmesh input is too large");
        return false;
    }

    buffers.positions.resize(positions.size() * 3);
    for (usize index = 0; index < positions.size(); ++index) {
        const Vec3& value = positions[index];
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
            set_error(error, "navmesh input contains a non-finite position");
            return false;
        }
        buffers.positions[index * 3 + 0] = value.x;
        buffers.positions[index * 3 + 1] = value.y;
        buffers.positions[index * 3 + 2] = value.z;
    }

    buffers.indices.resize(indices.size());
    for (usize index = 0; index < indices.size(); ++index) {
        if (static_cast<usize>(indices[index]) >= positions.size()) {
            set_error(error, "navmesh input index is out of range");
            return false;
        }
        buffers.indices[index] = static_cast<int>(indices[index]);
    }

    return true;
}

[[nodiscard]] NavMeshBounds input_bounds(const BuildBuffers& buffers) {
    NavMeshBounds bounds;
    bounds.min = {std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                  std::numeric_limits<f32>::max()};
    bounds.max = {-std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                  -std::numeric_limits<f32>::max()};
    for (usize index = 0; index + 2 < buffers.positions.size(); index += 3) {
        bounds.min.x = std::min(bounds.min.x, buffers.positions[index + 0]);
        bounds.min.y = std::min(bounds.min.y, buffers.positions[index + 1]);
        bounds.min.z = std::min(bounds.min.z, buffers.positions[index + 2]);
        bounds.max.x = std::max(bounds.max.x, buffers.positions[index + 0]);
        bounds.max.y = std::max(bounds.max.y, buffers.positions[index + 1]);
        bounds.max.z = std::max(bounds.max.z, buffers.positions[index + 2]);
    }
    return bounds;
}

[[nodiscard]] bool triangle_intersects(const BuildBuffers& buffers, usize triangle, const Vec3& bmin,
                                       const Vec3& bmax) {
    const usize base = triangle * 3;
    f32 min_x = std::numeric_limits<f32>::max();
    f32 min_z = std::numeric_limits<f32>::max();
    f32 max_x = -std::numeric_limits<f32>::max();
    f32 max_z = -std::numeric_limits<f32>::max();
    for (usize corner = 0; corner < 3; ++corner) {
        const int vertex = buffers.indices[base + corner];
        const f32 x = buffers.positions[static_cast<usize>(vertex) * 3 + 0];
        const f32 z = buffers.positions[static_cast<usize>(vertex) * 3 + 2];
        min_x = std::min(min_x, x);
        min_z = std::min(min_z, z);
        max_x = std::max(max_x, x);
        max_z = std::max(max_z, z);
    }
    return max_x >= bmin.x && min_x <= bmax.x && max_z >= bmin.z && min_z <= bmax.z;
}

[[nodiscard]] BuildBuffers filter_triangles(const BuildBuffers& buffers, const Vec3& bmin,
                                            const Vec3& bmax) {
    BuildBuffers filtered;
    filtered.positions = buffers.positions;
    const usize triangle_count = buffers.indices.size() / 3;
    for (usize triangle = 0; triangle < triangle_count; ++triangle) {
        if (!triangle_intersects(buffers, triangle, bmin, bmax)) {
            continue;
        }
        const usize base = triangle * 3;
        filtered.indices.push_back(buffers.indices[base + 0]);
        filtered.indices.push_back(buffers.indices[base + 1]);
        filtered.indices.push_back(buffers.indices[base + 2]);
    }
    return filtered;
}

struct TileBuildResult {
    std::vector<u8> data;
    NavMeshBounds bounds{};
    u32 poly_count = 0;
};

[[nodiscard]] bool build_tile_data(const BuildBuffers& buffers, std::span<const NavOffMeshLink> links,
                                   const NavMeshBuildSettings& settings, const Vec3& tile_bmin,
                                   const Vec3& tile_bmax, int border_size, int tile_x, int tile_y,
                                   bool allow_empty, TileBuildResult& out, std::string* error) {
    if (buffers.indices.empty()) {
        set_error(error, "navmesh tile contains no triangles");
        return false;
    }

    rcContext context(false);

    rcConfig config{};
    config.cs = settings.cell_size;
    config.ch = settings.cell_height;
    config.walkableSlopeAngle = settings.agent_max_slope_deg;
    config.walkableHeight = static_cast<int>(std::ceil(settings.agent_height / config.ch));
    config.walkableClimb = static_cast<int>(std::floor(settings.agent_max_climb / config.ch));
    config.walkableRadius = static_cast<int>(std::ceil(settings.agent_radius / config.cs));
    config.maxEdgeLen = static_cast<int>(settings.max_edge_length / config.cs);
    config.maxSimplificationError = settings.max_simplification_error;
    config.minRegionArea = static_cast<int>(settings.min_region_area * settings.min_region_area);
    config.mergeRegionArea = static_cast<int>(settings.merge_region_area * settings.merge_region_area);
    config.maxVertsPerPoly = static_cast<int>(settings.max_verts_per_poly);
    config.detailSampleDist =
        settings.detail_sample_distance < 0.9f ? 0.0f : config.cs * settings.detail_sample_distance;
    config.detailSampleMaxError = config.ch * settings.detail_sample_max_error;

    if (config.walkableHeight < 1 || config.walkableClimb < 0 || config.walkableRadius < 1) {
        set_error(error, "navmesh voxel parameters collapse to zero; increase agent radius or height");
        return false;
    }

    config.bmin[0] = tile_bmin.x;
    config.bmin[1] = tile_bmin.y;
    config.bmin[2] = tile_bmin.z;
    config.bmax[0] = tile_bmax.x;
    config.bmax[1] = tile_bmax.y;
    config.bmax[2] = tile_bmax.z;

    rcCalcGridSize(config.bmin, config.bmax, config.cs, &config.width, &config.height);
    if (config.width < 3 || config.height < 3 || config.width > 8192 || config.height > 8192) {
        set_error(error, "navmesh grid size is invalid or larger than 8192 cells");
        return false;
    }

    std::unique_ptr<rcHeightfield, decltype(&rcFreeHeightField)> heightfield(rcAllocHeightfield(),
                                                                             &rcFreeHeightField);
    if (!heightfield) {
        set_error(error, "failed to allocate Recast heightfield");
        return false;
    }
    if (!rcCreateHeightfield(&context, *heightfield, config.width, config.height, config.bmin, config.bmax,
                             config.cs, config.ch)) {
        set_error(error, "failed to create Recast heightfield");
        return false;
    }

    const int triangle_count = static_cast<int>(buffers.indices.size() / 3);
    std::vector<u8> triangle_areas(static_cast<usize>(triangle_count), RC_NULL_AREA);
    rcMarkWalkableTriangles(&context, config.walkableSlopeAngle, buffers.positions.data(),
                            static_cast<int>(buffers.positions.size() / 3), buffers.indices.data(),
                            triangle_count, triangle_areas.data());
    if (!rcRasterizeTriangles(&context, buffers.positions.data(),
                              static_cast<int>(buffers.positions.size() / 3), buffers.indices.data(),
                              triangle_areas.data(), triangle_count, *heightfield, config.walkableClimb)) {
        set_error(error, "failed to rasterize navmesh triangles");
        return false;
    }

    rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *heightfield);
    rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *heightfield);
    rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *heightfield);

    std::unique_ptr<rcCompactHeightfield, decltype(&rcFreeCompactHeightfield)> compact(
        rcAllocCompactHeightfield(), &rcFreeCompactHeightfield);
    if (!compact || !rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb,
 *heightfield, *compact)) {
        set_error(error, "failed to build Recast compact heightfield");
        return false;
    }

 // The heightfield is no longer needed and can release its memory early.
    heightfield.reset();

    if (!rcErodeWalkableArea(&context, config.walkableRadius, *compact)) {
        set_error(error, "failed to erode navmesh walkable area");
        return false;
    }
    if (!rcBuildDistanceField(&context, *compact)) {
        set_error(error, "failed to build navmesh distance field");
        return false;
    }
    if (!rcBuildRegions(&context, *compact, border_size, config.minRegionArea, config.mergeRegionArea)) {
        set_error(error, "failed to build navmesh regions");
        return false;
    }

    std::unique_ptr<rcContourSet, decltype(&rcFreeContourSet)> contours(rcAllocContourSet(),
                                                                        &rcFreeContourSet);
    if (!contours || !rcBuildContours(&context, *compact, config.maxSimplificationError, config.maxEdgeLen,
 *contours, kMaxContourVerts)) {
        set_error(error, "failed to build navmesh contours");
        return false;
    }

    std::unique_ptr<rcPolyMesh, decltype(&rcFreePolyMesh)> poly_mesh(rcAllocPolyMesh(), &rcFreePolyMesh);
    if (!poly_mesh || !rcBuildPolyMesh(&context, *contours, config.maxVertsPerPoly, *poly_mesh)) {
        set_error(error, "failed to build navmesh polygons");
        return false;
    }

    std::unique_ptr<rcPolyMeshDetail, decltype(&rcFreePolyMeshDetail)> detail_mesh(rcAllocPolyMeshDetail(),
                                                                                   &rcFreePolyMeshDetail);
    if (!detail_mesh || !rcBuildPolyMeshDetail(&context, *poly_mesh, *compact, config.detailSampleDist,
                                               config.detailSampleMaxError, *detail_mesh)) {
        set_error(error, "failed to build navmesh detail mesh");
        return false;
    }

    if (poly_mesh->npolys == 0) {
        if (allow_empty) {
            return true;
        }
        set_error(error, "navmesh build produced no walkable polygons");
        return false;
    }

    for (int poly = 0; poly < poly_mesh->npolys; ++poly) {
        if (poly_mesh->areas[poly] != RC_NULL_AREA) {
            poly_mesh->areas[poly] = settings.ground_area;
            poly_mesh->flags[poly] = settings.walkable_flags;
        } else {
            poly_mesh->flags[poly] = 0;
        }
    }

 // Off-mesh connections are stored in the tile that owns their midpoint.
 // Detour links the endpoints to the nearest polygons in this or a loaded
 // neighbour tile, so a jump that crosses a seam still stitches correctly.
 //
 // A RightToLeft link is emitted as a plain forward connection with its two
 // endpoints swapped, because Whale's vendored Detour only understands
 // `DT_OFFMESH_CON_BIDIR` and has no reversed flag to set. The tile that owns
 // the link is the one that owns its (symmetric) midpoint, so the swap does
 // not move the link between tiles. See NavOffMeshLink::direction.
    std::vector<f32> link_verts;
    std::vector<f32> link_radii;
    std::vector<u16> link_flags;
    std::vector<u8> link_areas;
    std::vector<u8> link_directions;
    std::vector<u32> link_ids;
    for (const NavOffMeshLink& link : links) {
        const f32 midpoint_x = (link.start.x + link.end.x) * 0.5f;
        const f32 midpoint_z = (link.start.z + link.end.z) * 0.5f;
        const bool inside = midpoint_x >= tile_bmin.x && midpoint_x <= tile_bmax.x &&
                            midpoint_z >= tile_bmin.z && midpoint_z <= tile_bmax.z;
        if (!inside) {
            continue;
        }
        const bool reversed = link.direction == NavLinkDirection::RightToLeft;
        const Vec3& from = reversed ? link.end : link.start;
        const Vec3& to = reversed ? link.start : link.end;
        link_verts.push_back(from.x);
        link_verts.push_back(from.y);
        link_verts.push_back(from.z);
        link_verts.push_back(to.x);
        link_verts.push_back(to.y);
        link_verts.push_back(to.z);
        link_radii.push_back(link.radius);
        link_flags.push_back(link.flags != 0
                                 ? link.flags
                                 : (link.type == NavOffMeshType::Teleport ? kNavTeleportFlag : kNavJumpFlag));
        link_areas.push_back(link.area);
        link_directions.push_back(link.traversable_both_ways() ? DT_OFFMESH_CON_BIDIR : 0u);
        link_ids.push_back(link.user_id);
    }

    dtNavMeshCreateParams params{};
    params.verts = poly_mesh->verts;
    params.vertCount = poly_mesh->nverts;
    params.polys = poly_mesh->polys;
    params.polyFlags = poly_mesh->flags;
    params.polyAreas = poly_mesh->areas;
    params.polyCount = poly_mesh->npolys;
    params.nvp = poly_mesh->nvp;
    params.detailMeshes = detail_mesh->meshes;
    params.detailVerts = detail_mesh->verts;
    params.detailVertsCount = detail_mesh->nverts;
    params.detailTris = detail_mesh->tris;
    params.detailTriCount = detail_mesh->ntris;
    if (!link_verts.empty()) {
        params.offMeshConVerts = link_verts.data();
        params.offMeshConRad = link_radii.data();
        params.offMeshConFlags = link_flags.data();
        params.offMeshConAreas = link_areas.data();
        params.offMeshConDir = link_directions.data();
        params.offMeshConUserID = link_ids.data();
        params.offMeshConCount = static_cast<int>(link_verts.size() / 6);
    }
    params.walkableHeight = settings.agent_height;
    params.walkableRadius = settings.agent_radius;
    params.walkableClimb = settings.agent_max_climb;
    std::memcpy(params.bmin, poly_mesh->bmin, sizeof(params.bmin));
    std::memcpy(params.bmax, poly_mesh->bmax, sizeof(params.bmax));
    params.cs = config.cs;
    params.ch = config.ch;
    params.userId = static_cast<unsigned int>(tile_y) << 16 | static_cast<unsigned int>(tile_x);
    params.tileX = tile_x;
    params.tileY = tile_y;
    params.tileLayer = 0;
    params.buildBvTree = true;

    unsigned char* nav_data = nullptr;
    int nav_data_size = 0;
    if (!dtCreateNavMeshData(&params, &nav_data, &nav_data_size) || nav_data == nullptr ||
        nav_data_size <= 0) {
        set_error(error, "failed to create Detour navmesh data");
        return false;
    }

    out.data.assign(nav_data, nav_data + nav_data_size);
    dtFree(nav_data);

    out.bounds.min = {poly_mesh->bmin[0], poly_mesh->bmin[1], poly_mesh->bmin[2]};
    out.bounds.max = {poly_mesh->bmax[0], poly_mesh->bmax[1], poly_mesh->bmax[2]};
    out.poly_count = static_cast<u32>(poly_mesh->npolys);
    return true;
}

[[nodiscard]] f32 distance_3d(const Vec3& a, const Vec3& b) {
    return distance(a, b);
}

[[nodiscard]] dtQueryFilter make_filter(const NavQueryFilter* source) {
    dtQueryFilter filter;
    if (source == nullptr) {
        return filter;
    }
    filter.setIncludeFlags(source->include_flags);
    filter.setExcludeFlags(source->exclude_flags);
    for (u32 area = 0; area < kNavMaxAreas; ++area) {
        f32 cost = source->area_cost(static_cast<u8>(area));
        if (!std::isfinite(cost) || cost <= 0.0f) {
            cost = 1.0f;
        }
        filter.setAreaCost(static_cast<int>(area), cost);
    }
    return filter;
}

[[nodiscard]] bool overlaps_xz(const NavMeshBounds& a, const NavMeshBounds& b, f32 radius) {
    return a.min.x <= b.max.x + radius && a.max.x >= b.min.x - radius &&
           a.min.z <= b.max.z + radius && a.max.z >= b.min.z - radius;
}

struct HashTile {
    int x = 0;
    int y = 0;
    NavMeshBounds bounds{};
    std::span<const u8> data;
};

[[nodiscard]] u64 compute_content_hash_v1(const NavMeshBuildSettings& settings, const NavMeshBounds& bounds,
                                           std::span<const u8> data) {
    u64 hash = 1469598103934665603ull; // FNV-1a offset basis.
    hash_f32(hash, settings.cell_size);
    hash_f32(hash, settings.cell_height);
    hash_f32(hash, settings.agent_radius);
    hash_f32(hash, settings.agent_height);
    hash_f32(hash, settings.agent_max_climb);
    hash_f32(hash, settings.agent_max_slope_deg);
    hash_f32(hash, settings.max_edge_length);
    hash_f32(hash, settings.max_simplification_error);
    hash_f32(hash, settings.min_region_area);
    hash_f32(hash, settings.merge_region_area);
    hash_f32(hash, settings.detail_sample_distance);
    hash_f32(hash, settings.detail_sample_max_error);
    hash_u32(hash, settings.max_verts_per_poly);
    hash_bounds(hash, bounds);
    hash = hash_bytes(hash, data.data(), data.size());
    return hash;
}

[[nodiscard]] u64 compute_content_hash(const NavMeshBuildSettings& settings, const NavMeshBounds& bounds,
                                       const Vec3& tile_origin, f32 tile_width,
                                       std::span<const HashTile> tiles) {
    u64 hash = 1469598103934665603ull; // FNV-1a offset basis.
    hash_settings(hash, settings);
    hash_bounds(hash, bounds);
    hash_vec3(hash, tile_origin);
    hash_f32(hash, tile_width);
    hash_u32(hash, static_cast<u32>(tiles.size()));
    for (const HashTile& tile : tiles) {
        hash_u32(hash, std::bit_cast<u32>(static_cast<std::int32_t>(tile.x)));
        hash_u32(hash, std::bit_cast<u32>(static_cast<std::int32_t>(tile.y)));
        hash_bounds(hash, tile.bounds);
        hash_u32(hash, static_cast<u32>(tile.data.size()));
        hash = hash_bytes(hash, tile.data.data(), tile.data.size());
    }
    return hash;
}

} // namespace

f32 NavPath::length() const noexcept {
    f32 total = 0.0f;
    for (usize index = 1; index < points.size(); ++index) {
        total += distance_3d(points[index - 1], points[index]);
    }
    return total;
}

struct NavMesh::Impl {
    struct Tile {
        int x = 0;
        int y = 0;
        NavMeshBounds bounds{}; // Nominal, non-overlapping tile rectangle.
        Array<u8> data;         // Pristine Detour tile bytes.
        dtTileRef ref = 0;
        u32 poly_count = 0;
        bool loaded = false;
    };

    dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;

 // Pristine tile bytes used for serialization, hashing, and reloading.
 // Detour mutates the runtime copy while building tile links.
    std::vector<Tile> tiles;
    NavMeshBuildSettings settings{};
    NavMeshBounds bounds{};
    Vec3 tile_origin{};
    f32 tile_width = 0.0f;
    u64 hash = 0;

 // Opt-in observer state. Plain fields in the hidden Impl keep NavMesh's
 // public object layout (and every serialized byte) unchanged; `mutable`
 // records that registration is a const operation from a host's perspective.
    mutable NavPathfindingObserver* observer = nullptr;
    mutable NavPathObserverOptions observer_options{};
    mutable bool observer_dispatch = false;

    [[nodiscard]] Tile* find_tile(int x, int y) {
        for (Tile& tile : tiles) {
            if (tile.x == x && tile.y == y) {
                return &tile;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const Tile* find_tile(int x, int y) const {
        for (const Tile& tile : tiles) {
            if (tile.x == x && tile.y == y) {
                return &tile;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool load(Tile& tile) {
        if (tile.loaded) {
            return true;
        }
        if (mesh == nullptr || tile.data.empty()) {
            return false;
        }
        auto* memory = static_cast<unsigned char*>(dtAlloc(tile.data.size(), DT_ALLOC_PERM));
        if (memory == nullptr) {
            return false;
        }
        std::memcpy(memory, tile.data.data(), tile.data.size());
        dtTileRef ref = 0;
        if (dtStatusFailed(
                mesh->addTile(memory, static_cast<int>(tile.data.size()), DT_TILE_FREE_DATA, 0, &ref))) {
            dtFree(memory);
            return false;
        }
        tile.ref = ref;
        tile.loaded = true;
        const dtMeshTile* mesh_tile = mesh->getTileByRef(ref);
        if (mesh_tile != nullptr && mesh_tile->header != nullptr) {
            tile.poly_count = static_cast<u32>(mesh_tile->header->polyCount);
        }
        return true;
    }

    [[nodiscard]] bool unload(Tile& tile) {
        if (!tile.loaded) {
            return true;
        }
        if (mesh == nullptr || tile.ref == 0) {
            return false;
        }
        if (dtStatusFailed(mesh->removeTile(tile.ref, nullptr, nullptr))) {
            return false;
        }
        tile.ref = 0;
        tile.loaded = false;
        return true;
    }

    [[nodiscard]] bool initialize_single(const Array<u8>& data, u32* poly_count, std::string* error);
    [[nodiscard]] bool initialize_tiled(const NavMeshBuildSettings& tile_settings, const Vec3& origin,
                                        f32 width, std::string* error);
    [[nodiscard]] bool initialize_query(std::string* error);

    ~Impl() {
        if (query != nullptr) {
            dtFreeNavMeshQuery(query);
            query = nullptr;
        }
        if (mesh != nullptr) {
            dtFreeNavMesh(mesh);
            mesh = nullptr;
        }
    }
};

NavMesh::NavMesh() = default;
NavMesh::~NavMesh() = default;
NavMesh::NavMesh(NavMesh&&) noexcept = default;
NavMesh& NavMesh::operator=(NavMesh&&) noexcept = default;

bool NavMesh::Impl::initialize_single(const Array<u8>& data, u32* poly_count, std::string* error) {
    if (data.empty()) {
        set_error(error, "navmesh has no tile data");
        return false;
    }
    auto* memory = static_cast<unsigned char*>(dtAlloc(data.size(), DT_ALLOC_PERM));
    if (memory == nullptr) {
        set_error(error, "failed to allocate Detour tile copy");
        return false;
    }
    std::memcpy(memory, data.data(), data.size());
    if (dtStatusFailed(mesh->init(memory, static_cast<int>(data.size()), DT_TILE_FREE_DATA))) {
        dtFree(memory);
        set_error(error, "failed to initialize Detour navmesh");
        return false;
    }
    const dtMeshTile* tile = static_cast<const dtNavMesh*>(mesh)->getTile(0);
    if (tile != nullptr && tile->header != nullptr) {
 *poly_count = static_cast<u32>(tile->header->polyCount);
    }
    return true;
}

bool NavMesh::Impl::initialize_tiled(const NavMeshBuildSettings& tile_settings, const Vec3& origin,
                                     f32 width, std::string* error) {
    dtNavMeshParams params{};
    params.orig[0] = origin.x;
    params.orig[1] = origin.y;
    params.orig[2] = origin.z;
    params.tileWidth = width;
    params.tileHeight = width;
    params.maxTiles = static_cast<int>(std::max(tile_settings.max_tiles, static_cast<u32>(tiles.size())));
    params.maxPolys = static_cast<int>(tile_settings.max_polys_per_tile);
    if (!references_fit(static_cast<u32>(params.maxTiles), static_cast<u32>(params.maxPolys))) {
        set_error(error, "navmesh tile/polygon counts exceed Detour reference bits");
        return false;
    }
    if (dtStatusFailed(mesh->init(&params))) {
        set_error(error, "failed to initialize tiled Detour navmesh");
        return false;
    }
    for (Tile& tile : tiles) {
        if (!load(tile)) {
            set_error(error, "failed to add Detour navmesh tile");
            return false;
        }
    }
    return true;
}

bool NavMesh::Impl::initialize_query(std::string* error) {
    query = dtAllocNavMeshQuery();
    if (query == nullptr) {
        set_error(error, "failed to allocate Detour navmesh query");
        return false;
    }
    if (dtStatusFailed(query->init(mesh, kMaxQueryNodes))) {
        set_error(error, "failed to initialize Detour navmesh query");
        return false;
    }
    return true;
}

NavMesh NavMesh::build(std::span<const Vec3> positions, std::span<const u32> indices,
                       const NavMeshBuildSettings& settings, std::string* error,
                       std::vector<LinkSpanDiagnostic>* out) {
    return build(positions, indices, std::span<const NavOffMeshLink>(), settings, error, out);
}

NavMesh NavMesh::build(std::span<const Vec3> positions, std::span<const u32> indices,
                       std::span<const NavOffMeshLink> offmesh_links, const NavMeshBuildSettings& settings,
                       std::string* error, std::vector<LinkSpanDiagnostic>* out) {
    if (error != nullptr) {
        error->clear();
    }
    if (!validate_settings(settings, error) || !validate_links(offmesh_links, error)) {
        return {};
    }

    BuildBuffers buffers;
    if (!make_buffers(positions, indices, buffers, error)) {
        return {};
    }

    const NavMeshBounds source_bounds = input_bounds(buffers);
    auto impl = std::make_unique<Impl>();
    impl->settings = settings;
    impl->mesh = dtAllocNavMesh();
    if (impl->mesh == nullptr) {
        set_error(error, "failed to allocate Detour navmesh");
        return {};
    }

    const bool tiled = settings.tile_size > 0.0f;
    if (!tiled) {
        const f32 cs = settings.cell_size;
        const Vec3 bmin{source_bounds.min.x - cs, source_bounds.min.y, source_bounds.min.z - cs};
        const Vec3 bmax{source_bounds.max.x + cs, source_bounds.max.y, source_bounds.max.z + cs};
        TileBuildResult result;
        if (!build_tile_data(buffers, offmesh_links, settings, bmin, bmax, 0, 0, 0, false, result, error)) {
            return {};
        }
        Impl::Tile tile;
        tile.data.reserve(result.data.size());
        for (u8 byte : result.data) {
            tile.data.push_back(byte);
        }
        tile.bounds = result.bounds;
        tile.x = 0;
        tile.y = 0;
        impl->bounds = result.bounds;
        impl->tile_origin = result.bounds.min;
        impl->tile_width = 0.0f;
        impl->tiles.push_back(std::move(tile));
        if (!impl->initialize_single(impl->tiles.front().data, &impl->tiles.front().poly_count, error)) {
            return {};
        }
 // init() creates the runtime tile directly; record its reference so the
 // normal unload path can remove and later re-add it.
        impl->tiles.front().ref = impl->mesh->getTileRefAt(0, 0, 0);
        if (impl->tiles.front().ref == 0) {
            set_error(error, "failed to record the single navmesh tile reference");
            return {};
        }
        impl->tiles.front().loaded = true;
    } else {
        const f32 cs = settings.cell_size;
        const f32 tile_cells_f = std::round(settings.tile_size / cs);
        const u32 tile_cells =
            static_cast<u32>(std::max(1.0f, std::min(tile_cells_f, static_cast<f32>(8192))));
        const f32 tile_width = static_cast<f32>(tile_cells) * cs;
        const int border = static_cast<int>(std::ceil(settings.agent_radius / cs)) + 3;
        if (tile_cells <= static_cast<u32>(border * 2)) {
            set_error(error, "navmesh tile_size is too small for the agent radius and border");
            return {};
        }

        const f32 grid_width = (source_bounds.max.x - source_bounds.min.x) / cs;
        const f32 grid_height = (source_bounds.max.z - source_bounds.min.z) / cs;
        const u32 tiles_x = std::max(1u, static_cast<u32>(std::ceil(grid_width / static_cast<f32>(tile_cells))));
        const u32 tiles_y =
            std::max(1u, static_cast<u32>(std::ceil(grid_height / static_cast<f32>(tile_cells))));
        if (tiles_x > settings.max_tiles || tiles_y > settings.max_tiles ||
            static_cast<u64>(tiles_x) * static_cast<u64>(tiles_y) > settings.max_tiles) {
            set_error(error, "navmesh tile grid exceeds max_tiles");
            return {};
        }

        const Vec3 origin = source_bounds.min;
 // Nominal tile coordinates. This is the same origin + cell-aligned
 // tile-width mapping used below to assign links to tiles; keeping it in
 // one place means the span warning cannot disagree with assignment. The
 // shared helper computes in f64 and refuses a non-finite point before it

 // off-mesh link endpoint outside the grid is refused rather than cast.
        const auto point_tile = [&](const Vec3& point, int& out_x, int& out_y) {
            return point_on_tile_grid(point, origin, tile_width, tiles_x, tiles_y, out_x, out_y);
        };

 // Opt-in, generation-time only: exactly one diagnostic per offending
 // link, attributed to the tile owning link.start. Never run on load.
        if (out != nullptr) {
            collect_spanning_link_diagnostics(offmesh_links, point_tile, *out);
        }

        for (u32 tile_y = 0; tile_y < tiles_y; ++tile_y) {
            for (u32 tile_x = 0; tile_x < tiles_x; ++tile_x) {
                const Vec3 inner_min{origin.x + static_cast<f32>(tile_x) * tile_width, source_bounds.min.y,
                                     origin.z + static_cast<f32>(tile_y) * tile_width};
                const Vec3 inner_max{inner_min.x + tile_width, source_bounds.max.y,
                                     inner_min.z + tile_width};
                const Vec3 build_min{inner_min.x - static_cast<f32>(border) * cs, source_bounds.min.y,
                                     inner_min.z - static_cast<f32>(border) * cs};
                const Vec3 build_max{inner_max.x + static_cast<f32>(border) * cs, source_bounds.max.y,
                                     inner_max.z + static_cast<f32>(border) * cs};

                BuildBuffers tile_buffers = filter_triangles(buffers, build_min, build_max);
                if (tile_buffers.indices.empty()) {
                    continue;
                }
 // Assign each link to the tile that owns its start endpoint,
 // falling back to the end then the midpoint. Start-on-ground is
 // the common case and keeps a jump across a chasm in a tile
 // that actually has walkable polygons. The expanded build
 // bounds overlap neighbours, so this uses the nominal point_tile
 // mapping defined above.
                std::vector<NavOffMeshLink> tile_links;
                for (const NavOffMeshLink& link : offmesh_links) {
                    int link_x = 0;
                    int link_y = 0;
                    bool assigned = point_tile(link.start, link_x, link_y);
                    if (!assigned) {
                        assigned = point_tile(link.end, link_x, link_y);
                    }
                    if (!assigned) {
                        const Vec3 midpoint{(link.start.x + link.end.x) * 0.5f,
                                            (link.start.y + link.end.y) * 0.5f,
                                            (link.start.z + link.end.z) * 0.5f};
                        assigned = point_tile(midpoint, link_x, link_y);
                    }
                    if (assigned && link_x == static_cast<int>(tile_x) &&
                        link_y == static_cast<int>(tile_y)) {
                        tile_links.push_back(link);
                    }
                }
                TileBuildResult result;
                if (!build_tile_data(tile_buffers, tile_links, settings, build_min, build_max, border,
                                     static_cast<int>(tile_x), static_cast<int>(tile_y), true, result,
                                     error)) {
                    return {};
                }
                if (result.data.empty()) {
                    continue;
                }
                Impl::Tile tile;
                tile.x = static_cast<int>(tile_x);
                tile.y = static_cast<int>(tile_y);
                tile.bounds.min = inner_min;
                tile.bounds.max = inner_max;
                tile.poly_count = result.poly_count;
                tile.data.reserve(result.data.size());
                for (u8 byte : result.data) {
                    tile.data.push_back(byte);
                }
                impl->tiles.push_back(std::move(tile));
            }
        }

        if (impl->tiles.empty()) {
            set_error(error, "navmesh build produced no walkable tiles");
            return {};
        }

 // Promote the allocation hints if a tile needed more polygons than the
 // caller reserved. The effective settings are what gets serialized and
 // hashed, so a reload allocates the same reference bit layout.
        impl->settings.max_tiles =
            std::max(impl->settings.max_tiles, static_cast<u32>(impl->tiles.size()));
        for (const Impl::Tile& tile : impl->tiles) {
            impl->settings.max_polys_per_tile =
                std::max(impl->settings.max_polys_per_tile, tile.poly_count);
        }

 // Detour reports expanded bounds per tile; compute the union from the
 // built data headers after loading.
        impl->bounds = source_bounds;
        impl->tile_origin = origin;
        impl->tile_width = tile_width;
        if (!impl->initialize_tiled(impl->settings, origin, tile_width, error)) {
            return {};
        }

 // The public bounds describe walkable extents, not the source soup.
        NavMeshBounds overall = source_bounds;
        bool has_bounds = false;
        for (const Impl::Tile& tile : impl->tiles) {
            const dtMeshTile* mesh_tile = impl->mesh->getTileByRef(tile.ref);
            if (mesh_tile == nullptr || mesh_tile->header == nullptr) {
                continue;
            }
            const NavMeshBounds tile_bounds{
                {mesh_tile->header->bmin[0], mesh_tile->header->bmin[1], mesh_tile->header->bmin[2]},
                {mesh_tile->header->bmax[0], mesh_tile->header->bmax[1], mesh_tile->header->bmax[2]}};
            if (!has_bounds) {
                overall = tile_bounds;
                has_bounds = true;
            } else {
                overall.min.x = std::min(overall.min.x, tile_bounds.min.x);
                overall.min.y = std::min(overall.min.y, tile_bounds.min.y);
                overall.min.z = std::min(overall.min.z, tile_bounds.min.z);
                overall.max.x = std::max(overall.max.x, tile_bounds.max.x);
                overall.max.y = std::max(overall.max.y, tile_bounds.max.y);
                overall.max.z = std::max(overall.max.z, tile_bounds.max.z);
            }
        }
        impl->bounds = overall;
    }

    if (!impl->initialize_query(error)) {
        return {};
    }

    std::vector<HashTile> hash_tiles;
    hash_tiles.reserve(impl->tiles.size());
    for (const Impl::Tile& tile : impl->tiles) {
        hash_tiles.push_back(HashTile{tile.x, tile.y, tile.bounds,
                                      std::span<const u8>(tile.data.data(), tile.data.size())});
    }
    impl->hash = compute_content_hash(impl->settings, impl->bounds, impl->tile_origin, impl->tile_width,
                                      std::span<const HashTile>(hash_tiles.data(), hash_tiles.size()));

    NavMesh result;
    result.impl_ = std::move(impl);
    return result;
}

NavMesh NavMesh::deserialize(std::span<const u8> bytes, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (bytes.size() < 8) {
        set_error(error, "navmesh asset is truncated");
        return {};
    }

    usize offset = 0;
    for (u8 expected : kAssetMagic) {
        if (bytes[offset++] != expected) {
            set_error(error, "navmesh asset magic does not match");
            return {};
        }
    }

    const auto read_u32 = [&bytes, &offset](u32& value) {
        if (offset + 4 > bytes.size()) {
            return false;
        }
        value = static_cast<u32>(bytes[offset]) | (static_cast<u32>(bytes[offset + 1]) << 8) |
                (static_cast<u32>(bytes[offset + 2]) << 16) | (static_cast<u32>(bytes[offset + 3]) << 24);
        offset += 4;
        return true;
    };
    const auto read_i32 = [&read_u32](int& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<std::int32_t>(bits);
        return true;
    };
    const auto read_f32 = [&read_u32](f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<f32>(bits);
        return true;
    };
    const auto read_bounds = [&read_f32](NavMeshBounds& bounds) {
        return read_f32(bounds.min.x) && read_f32(bounds.min.y) && read_f32(bounds.min.z) &&
               read_f32(bounds.max.x) && read_f32(bounds.max.y) && read_f32(bounds.max.z);
    };
    const auto read_settings = [&read_f32, &read_u32](NavMeshBuildSettings& settings) {
        return read_f32(settings.cell_size) && read_f32(settings.cell_height) &&
               read_f32(settings.agent_radius) && read_f32(settings.agent_height) &&
               read_f32(settings.agent_max_climb) && read_f32(settings.agent_max_slope_deg) &&
               read_f32(settings.max_edge_length) && read_f32(settings.max_simplification_error) &&
               read_f32(settings.min_region_area) && read_f32(settings.merge_region_area) &&
               read_f32(settings.detail_sample_distance) && read_f32(settings.detail_sample_max_error) &&
               read_u32(settings.max_verts_per_poly);
    };

    u32 version = 0;
    if (!read_u32(version)) {
        set_error(error, "navmesh asset version is truncated");
        return {};
    }
    if (version != kAssetVersion && version != kAssetVersionLegacy) {
        set_error(error, "navmesh asset version is unsupported");
        return {};
    }

    NavMeshBuildSettings settings;
    if (!read_settings(settings)) {
        set_error(error, "navmesh asset settings are truncated");
        return {};
    }

    NavMeshBounds bounds;
    if (!read_bounds(bounds)) {
        set_error(error, "navmesh asset bounds are truncated");
        return {};
    }

    auto impl = std::make_unique<Impl>();
    impl->settings = settings;
    impl->bounds = bounds;
    impl->tile_origin = bounds.min;

    std::vector<HashTile> hash_tiles;

    if (version == kAssetVersionLegacy) {
        u32 data_size = 0;
        if (!read_u32(data_size) || data_size == 0 ||
            data_size > static_cast<u32>(std::numeric_limits<int>::max()) ||
            data_size > bytes.size() - offset) {
            set_error(error, "navmesh asset data size is invalid");
            return {};
        }
        Impl::Tile tile;
        tile.x = 0;
        tile.y = 0;
        tile.bounds = bounds;
        tile.data.reserve(data_size);
        for (u32 index = 0; index < data_size; ++index) {
            tile.data.push_back(bytes[offset + index]);
        }
        offset += data_size;
        impl->tile_width = 0.0f;
        impl->tiles.push_back(std::move(tile));
    } else {
        u32 read_walkable_flags = 0;
        u32 read_ground_area = 0;
        if (!read_f32(settings.tile_size) || !read_u32(settings.max_tiles) ||
            !read_u32(settings.max_polys_per_tile) || !read_u32(read_walkable_flags) ||
            !read_u32(read_ground_area) || read_walkable_flags > 0xFFFFu || read_ground_area > 0xFFu) {
            set_error(error, "navmesh asset tiling settings are truncated");
            return {};
        }
        settings.walkable_flags = static_cast<u16>(read_walkable_flags);
        settings.ground_area = static_cast<u8>(read_ground_area);
        if (!validate_settings(settings, error)) {
            return {};
        }
        impl->settings = settings;

        Vec3 tile_origin;
        f32 tile_width = 0.0f;
        u32 tile_count = 0;
        if (!read_f32(tile_origin.x) || !read_f32(tile_origin.y) || !read_f32(tile_origin.z) ||
            !read_f32(tile_width) || !read_u32(tile_count) || tile_count == 0 ||
            tile_count > settings.max_tiles || !std::isfinite(tile_width) || tile_width < 0.0f) {
            set_error(error, "navmesh asset tile header is invalid");
            return {};
        }
        impl->tile_origin = tile_origin;
        impl->tile_width = tile_width;
 // max_tiles alone can legally be millions when max_polys_per_tile is
 // small. Bound the claim by the bytes actually left before reserving.
        if (tile_count > (bytes.size() - offset) / kMinSerializedTileBytes) {
            set_error(error, "navmesh asset tile count exceeds the asset size");
            return {};
        }
        impl->tiles.reserve(tile_count);
        for (u32 index = 0; index < tile_count; ++index) {
            Impl::Tile tile;
            if (!read_i32(tile.x) || !read_i32(tile.y) || !read_bounds(tile.bounds)) {
                set_error(error, "navmesh asset tile is truncated");
                return {};
            }
            u32 data_size = 0;
            if (!read_u32(data_size) || data_size == 0 ||
                data_size > static_cast<u32>(std::numeric_limits<int>::max()) ||
                data_size > bytes.size() - offset) {
                set_error(error, "navmesh asset tile data size is invalid");
                return {};
            }
            tile.data.reserve(data_size);
            for (u32 byte = 0; byte < data_size; ++byte) {
                tile.data.push_back(bytes[offset + byte]);
            }
            offset += data_size;
            impl->tiles.push_back(std::move(tile));
        }
    }

    u32 hash_low = 0;
    u32 hash_high = 0;
    if (!read_u32(hash_low) || !read_u32(hash_high)) {
        set_error(error, "navmesh asset hash is truncated");
        return {};
    }
    const u64 stored_hash = static_cast<u64>(hash_low) | (static_cast<u64>(hash_high) << 32);
    u64 computed_hash = 0;
    if (version == kAssetVersionLegacy) {
        computed_hash = compute_content_hash_v1(
            impl->settings, bounds, std::span<const u8>(impl->tiles.front().data.data(),
                                                        impl->tiles.front().data.size()));
    } else {
        for (const Impl::Tile& tile : impl->tiles) {
            hash_tiles.push_back(HashTile{tile.x, tile.y, tile.bounds,
                                          std::span<const u8>(tile.data.data(), tile.data.size())});
        }
        computed_hash = compute_content_hash(impl->settings, bounds, impl->tile_origin, impl->tile_width,
                                             std::span<const HashTile>(hash_tiles.data(), hash_tiles.size()));
    }
    if (stored_hash != computed_hash) {
        set_error(error, "navmesh asset content hash does not match");
        return {};
    }
    impl->hash = computed_hash;

    impl->mesh = dtAllocNavMesh();
    if (impl->mesh == nullptr) {
        set_error(error, "failed to allocate Detour navmesh");
        return {};
    }
    if (impl->tile_width > 0.0f) {
        if (!impl->initialize_tiled(impl->settings, impl->tile_origin, impl->tile_width, error)) {
            return {};
        }
    } else {
        if (impl->tiles.size() != 1 ||
            !impl->initialize_single(impl->tiles.front().data,
                                    &impl->tiles.front().poly_count, error)) {
            return {};
        }
 // Mirror the build path: init() creates the runtime tile directly, so
 // its reference must be recorded or unload_tile_at()/set_tile_loaded()
 // reject the tile forever (ref == 0) after a serialize round-trip.
        impl->tiles.front().ref = impl->mesh->getTileRefAt(0, 0, 0);
        if (impl->tiles.front().ref == 0) {
            set_error(error, "failed to record the single navmesh tile reference");
            return {};
        }
        impl->tiles.front().loaded = true;
    }

    if (!impl->initialize_query(error)) {
        return {};
    }

    NavMesh result;
    result.impl_ = std::move(impl);
    return result;
}

Array<u8> NavMesh::serialize() const {
    Array<u8> out;
    if (!valid()) {
        return out;
    }

    append_bytes(out, kAssetMagic.data(), kAssetMagic.size());
    append_u32(out, kAssetVersion);

    const NavMeshBuildSettings& settings = impl_->settings;
    append_f32(out, settings.cell_size);
    append_f32(out, settings.cell_height);
    append_f32(out, settings.agent_radius);
    append_f32(out, settings.agent_height);
    append_f32(out, settings.agent_max_climb);
    append_f32(out, settings.agent_max_slope_deg);
    append_f32(out, settings.max_edge_length);
    append_f32(out, settings.max_simplification_error);
    append_f32(out, settings.min_region_area);
    append_f32(out, settings.merge_region_area);
    append_f32(out, settings.detail_sample_distance);
    append_f32(out, settings.detail_sample_max_error);
    append_u32(out, settings.max_verts_per_poly);

    append_f32(out, impl_->bounds.min.x);
    append_f32(out, impl_->bounds.min.y);
    append_f32(out, impl_->bounds.min.z);
    append_f32(out, impl_->bounds.max.x);
    append_f32(out, impl_->bounds.max.y);
    append_f32(out, impl_->bounds.max.z);

    append_f32(out, settings.tile_size);
    append_u32(out, settings.max_tiles);
    append_u32(out, settings.max_polys_per_tile);
    append_u32(out, settings.walkable_flags);
    append_u32(out, settings.ground_area);

    append_f32(out, impl_->tile_origin.x);
    append_f32(out, impl_->tile_origin.y);
    append_f32(out, impl_->tile_origin.z);
    append_f32(out, impl_->tile_width);
    append_u32(out, static_cast<u32>(impl_->tiles.size()));

    for (const Impl::Tile& tile : impl_->tiles) {
        append_i32(out, tile.x);
        append_i32(out, tile.y);
        append_f32(out, tile.bounds.min.x);
        append_f32(out, tile.bounds.min.y);
        append_f32(out, tile.bounds.min.z);
        append_f32(out, tile.bounds.max.x);
        append_f32(out, tile.bounds.max.y);
        append_f32(out, tile.bounds.max.z);
        append_u32(out, static_cast<u32>(tile.data.size()));
        append_bytes(out, tile.data.data(), tile.data.size());
    }

    append_u64(out, impl_->hash);
    return out;
}

bool NavMesh::valid() const noexcept {
    return impl_ != nullptr && impl_->mesh != nullptr;
}

u64 NavMesh::content_hash() const noexcept {
    return valid() ? impl_->hash : 0;
}

void* NavMesh::detour_mesh() const noexcept {
    return valid() ? static_cast<void*>(impl_->mesh) : nullptr;
}

const NavMeshBuildSettings& NavMesh::settings() const noexcept {
    static const NavMeshBuildSettings kDefaultSettings{};
    return valid() ? impl_->settings : kDefaultSettings;
}

NavMeshBounds NavMesh::bounds() const noexcept {
    return valid() ? impl_->bounds : NavMeshBounds{};
}

u32 NavMesh::tile_count() const noexcept {
    return valid() ? static_cast<u32>(impl_->tiles.size()) : 0u;
}

u32 NavMesh::loaded_tile_count() const noexcept {
    if (!valid()) {
        return 0;
    }
    u32 count = 0;
    for (const Impl::Tile& tile : impl_->tiles) {
        if (tile.loaded) {
            ++count;
        }
    }
    return count;
}

bool NavMesh::tile_info(u32 index, NavTileInfo& out) const {
    if (!valid() || index >= impl_->tiles.size()) {
        return false;
    }
    const Impl::Tile& tile = impl_->tiles[index];
    out.x = tile.x;
    out.y = tile.y;
    out.bounds = tile.bounds;
    out.poly_count = tile.poly_count;
    out.loaded = tile.loaded;
    return true;
}

bool NavMesh::tile_loaded(int x, int y) const {
    if (!valid()) {
        return false;
    }
    const Impl::Tile* tile = impl_->find_tile(x, y);
    return tile != nullptr && tile->loaded;
}

bool NavMesh::set_tile_loaded(int x, int y, bool loaded) {
    if (!valid()) {
        return false;
    }
    Impl::Tile* tile = impl_->find_tile(x, y);
    if (tile == nullptr) {
        return false;
    }
    return loaded ? impl_->load(*tile) : impl_->unload(*tile);
}

bool NavMesh::load_tile_at(const Vec3& position) {
    if (!valid()) {
        return false;
    }
    if (impl_->tile_width <= 0.0f) {
        return impl_->load(impl_->tiles.front());
    }
    const int x = static_cast<int>(
        std::floor((position.x - impl_->tile_origin.x) / impl_->tile_width));
    const int y = static_cast<int>(
        std::floor((position.z - impl_->tile_origin.z) / impl_->tile_width));
    return set_tile_loaded(x, y, true);
}

bool NavMesh::unload_tile_at(const Vec3& position) {
    if (!valid()) {
        return false;
    }
    if (impl_->tile_width <= 0.0f) {
        return impl_->unload(impl_->tiles.front());
    }
    const int x = static_cast<int>(
        std::floor((position.x - impl_->tile_origin.x) / impl_->tile_width));
    const int y = static_cast<int>(
        std::floor((position.z - impl_->tile_origin.z) / impl_->tile_width));
    return set_tile_loaded(x, y, false);
}

u32 NavMesh::load_tiles_near(const Vec3& position, f32 radius) {
    if (!valid() || !std::isfinite(radius) || radius < 0.0f) {
        return 0;
    }
    const NavMeshBounds area{{position.x - radius, position.y - radius, position.z - radius},
                             {position.x + radius, position.y + radius, position.z + radius}};
    u32 loaded = 0;
    for (Impl::Tile& tile : impl_->tiles) {
        if (tile.loaded || !overlaps_xz(tile.bounds, area, 0.0f)) {
            continue;
        }
        if (impl_->load(tile)) {
            ++loaded;
        }
    }
    return loaded;
}

u32 NavMesh::unload_tiles_far(const Vec3& position, f32 radius) {
    if (!valid() || !std::isfinite(radius) || radius < 0.0f) {
        return 0;
    }
    const NavMeshBounds area{{position.x - radius, position.y - radius, position.z - radius},
                             {position.x + radius, position.y + radius, position.z + radius}};
    u32 unloaded = 0;
    for (Impl::Tile& tile : impl_->tiles) {
        if (!tile.loaded || overlaps_xz(tile.bounds, area, 0.0f)) {
            continue;
        }
        if (impl_->unload(tile)) {
            ++unloaded;
        }
    }
    return unloaded;
}

NavClosestPoint NavMesh::closest_point(const Vec3& position, f32 search_extents,
                                       const NavQueryFilter* filter) const {
    NavClosestPoint result;
    if (!valid()) {
        return result;
    }

    const f32 extents[3] = {clamp_extent(search_extents), clamp_extent(search_extents),
                            clamp_extent(search_extents)};
    const f32 center[3] = {position.x, position.y, position.z};
    dtQueryFilter query_filter = make_filter(filter);
    dtPolyRef poly = 0;
    f32 nearest[3] = {0.0f, 0.0f, 0.0f};
    if (dtStatusFailed(impl_->query->findNearestPoly(center, extents, &query_filter, &poly, nearest)) ||
        poly == 0) {
        return result;
    }

    result.point = {nearest[0], nearest[1], nearest[2]};
    result.found = true;
    return result;
}

NavPath NavMesh::find_path(const Vec3& start, const Vec3& end, const NavPathQuerySettings& settings) const {
    NavPath result;

 // Capture the observer and latch once per call. A nested find_path from a
 // callback sees `observer_dispatch == true` and emits nothing, so callbacks
 // cannot recurse into the funnel. Unregistering from a callback does not
 // invalidate the observer captured for the call already in flight.
    NavPathfindingObserver* observer = impl_ != nullptr ? impl_->observer : nullptr;
    const bool dispatch = observer != nullptr && !impl_->observer_dispatch;
    std::unique_ptr<DispatchLatch> latch;
    if (dispatch) {
        latch = std::make_unique<DispatchLatch>(impl_->observer_dispatch);
        observer->on_query_started(NavPathQueryInfo{start, end, settings});
    }

    NavPathStatus terminal_status = NavPathStatus::Invalid;
    bool terminal_success = false;
    u32 terminal_poly_count = 0;
    Array<NavCorridorPoly> corridor_metadata;
    const bool capture_corridor = dispatch && impl_->observer_options.capture_corridor;

 // Single-exit wrapper: the solve and the straight path each have one
 // terminal branch, so on_query_finished fires exactly once no matter which
 // stage stopped the query. With no observer the original code is unchanged.
    do {
        if (!valid()) {
            result.status = NavPathStatus::Invalid;
            terminal_status = result.status;
            if (dispatch) {
                observer->on_attempt_rejected(NavPathRejectReason::InvalidMesh);
            }
            break;
        }

        const u32 max_nodes = clamp(settings.max_nodes, 1u, 8192u);
        const f32 extents[3] = {clamp_extent(settings.search_extents), clamp_extent(settings.search_extents),
                               clamp_extent(settings.search_extents)};
        const f32 start_position[3] = {start.x, start.y, start.z};
        const f32 end_position[3] = {end.x, end.y, end.z};

        dtQueryFilter filter = make_filter(&settings.filter);
        dtPolyRef start_poly = 0;
        dtPolyRef end_poly = 0;
        f32 nearest_start[3] = {0.0f, 0.0f, 0.0f};
        f32 nearest_end[3] = {0.0f, 0.0f, 0.0f};

        if (dtStatusFailed(
                impl_->query->findNearestPoly(start_position, extents, &filter, &start_poly, nearest_start)) ||
            start_poly == 0) {
            result.status = NavPathStatus::Failed;
            terminal_status = result.status;
            if (dispatch) {
                observer->on_attempt_rejected(NavPathRejectReason::NoStartPoly);
            }
            break;
        }
        if (dtStatusFailed(
                impl_->query->findNearestPoly(end_position, extents, &filter, &end_poly, nearest_end)) ||
            end_poly == 0) {
            result.status = NavPathStatus::Failed;
            terminal_status = result.status;
            if (dispatch) {
                observer->on_attempt_rejected(NavPathRejectReason::NoGoalPoly);
            }
            break;
        }

        std::vector<dtPolyRef> corridor(static_cast<usize>(max_nodes));
        int corridor_size = 0;
        const dtStatus path_status =
            impl_->query->findPath(start_poly, end_poly, nearest_start, end_position, &filter, corridor.data(),
                                   &corridor_size, static_cast<int>(max_nodes));
        if (dtStatusFailed(path_status) || corridor_size <= 0) {
            result.status = NavPathStatus::Failed;
            terminal_status = result.status;
            if (dispatch) {
                observer->on_attempt_rejected(NavPathRejectReason::NoCorridor);
            }
            break;
        }

 // Capture at solve time while every Detour reference is still valid.
 // The count is what Detour actually produced, not the requested maximum.
        terminal_poly_count = static_cast<u32>(corridor_size);
        if (capture_corridor) {
            corridor_metadata.reserve(static_cast<usize>(corridor_size));
            for (int index = 0; index < corridor_size; ++index) {
                const dtPolyRef poly_ref = corridor[static_cast<usize>(index)];
                const dtMeshTile* tile = nullptr;
                const dtPoly* poly = nullptr;
                u8 area = impl_->settings.ground_area;
                u16 flags = impl_->settings.walkable_flags;
                if (dtStatusSucceed(impl_->mesh->getTileAndPolyByRef(poly_ref, &tile, &poly)) &&
                    tile != nullptr && poly != nullptr) {
                    area = static_cast<u8>(poly->getArea());
                    flags = static_cast<u16>(poly->flags);
                }
                corridor_metadata.push_back(NavCorridorPoly{static_cast<u64>(poly_ref), area, flags});
            }
        }

        bool partial = (path_status & DT_PARTIAL_RESULT) != 0;
        f32 clamped_end[3] = {end_position[0], end_position[1], end_position[2]};
        if (partial) {
            const dtPolyRef last_poly = corridor[static_cast<usize>(corridor_size - 1)];
            if (last_poly != end_poly) {
                f32 closest[3] = {0.0f, 0.0f, 0.0f};
                bool over_poly = false;
                impl_->query->closestPointOnPoly(last_poly, end_position, closest, &over_poly);
                clamped_end[0] = closest[0];
                clamped_end[1] = closest[1];
                clamped_end[2] = closest[2];
            }
        }

 // Opt-in vertical tolerance in the string puller. Off by default: a
 // non-positive or non-finite value keeps the historic query exactly as it
 // was, because Detour's own puller still merges every crossing whose
 // direction barely changes.
        const f32 height_tolerance =
            (std::isfinite(settings.height_tolerance) && settings.height_tolerance > 0.0f)
                ? settings.height_tolerance
                : 0.0f;
 // With a tolerance, the query asks Detour for one vertex per corridor edge
 // crossing: that is the input the vertical funnel needs.
        const int straight_options = height_tolerance > 0.0f ? DT_STRAIGHTPATH_ALL_CROSSINGS : 0;

        const u32 max_straight =
            settings.max_straight_points == 0 ? max_nodes + 2 : clamp(settings.max_straight_points, 2u, 8192u);
        std::vector<f32> straight(static_cast<usize>(max_straight) * 3);
        int straight_count = 0;
        const dtStatus straight_status = impl_->query->findStraightPath(
            nearest_start, clamped_end, corridor.data(), corridor_size, straight.data(), nullptr, nullptr,
            &straight_count, static_cast<int>(max_straight), straight_options);
        if (dtStatusFailed(straight_status) || straight_count <= 0) {
            result.status = NavPathStatus::Failed;
            terminal_status = result.status;
            if (dispatch) {
                observer->on_attempt_rejected(NavPathRejectReason::NoStraightPath);
            }
            break;
        }

        result.points.reserve(static_cast<usize>(straight_count));
        for (int index = 0; index < straight_count; ++index) {
            const usize base = static_cast<usize>(index) * 3;
            result.points.push_back({straight[base + 0], straight[base + 1], straight[base + 2]});
        }

 // The vertical funnel: keep a segment open across a corridor edge while it
 // stays within the tolerance of every crossing it spans, and close it at
 // the last crossing it covered. The first and last waypoints always
 // survive, so a tolerance never removes the endpoints.
        if (height_tolerance > 0.0f) {
            merge_crossings_within_height_tolerance(result.points, height_tolerance);
        }

        if (settings.max_path_length > 0.0f && std::isfinite(settings.max_path_length)) {
            const f32 limit = settings.max_path_length;
            f32 walked = 0.0f;
            usize keep = 1;
            bool truncated = false;
            for (usize index = 1; index < result.points.size(); ++index) {
                const Vec3& previous = result.points[index - 1];
                const Vec3& current = result.points[index];
                const f32 segment = distance_3d(previous, current);
                if (walked + segment >= limit) {
                    if (limit > walked && segment > 1.0e-6f) {
                        const Vec3 cut = previous + (current - previous) * ((limit - walked) / segment);
                        if (keep < result.points.size()) {
                            result.points[keep] = cut;
                            ++keep;
                        }
                    }
                    result.points.resize(keep);
                    truncated = true;
                    break;
                }
                walked += segment;
                keep = index + 1;
            }
            if (truncated) {
                partial = true;
            }
        }

        result.status = partial ? NavPathStatus::Partial : NavPathStatus::Success;
        terminal_status = result.status;
        terminal_success = true; // Success or Partial both describe a usable terminal path.
    } while (false);

    if (dispatch) {
        if (!terminal_success) {
            corridor_metadata.clear();
            terminal_poly_count = 0;
        }
        observer->on_query_finished(terminal_status, terminal_success, terminal_poly_count, corridor_metadata);
    }
    return result;
}

bool NavMesh::register_observer(NavPathfindingObserver* observer, NavPathObserverOptions options) const noexcept {
    if (impl_ == nullptr || observer == nullptr || impl_->observer != nullptr) {
        return false;
    }
    impl_->observer = observer;
    impl_->observer_options = options;
    return true;
}

void NavMesh::unregister_observer(NavPathfindingObserver* observer) const noexcept {
    if (impl_ == nullptr || (observer != nullptr && impl_->observer != observer)) {
        return;
    }
    impl_->observer = nullptr;
    impl_->observer_options = {};
}

NavRaycastHit NavMesh::raycast(const Vec3& start, const Vec3& end, f32 search_extents,
                               const NavQueryFilter* filter) const {
    NavRaycastHit result;
    if (!valid()) {
        return result;
    }

    const f32 extents[3] = {clamp_extent(search_extents), clamp_extent(search_extents),
                            clamp_extent(search_extents)};
    const f32 start_position[3] = {start.x, start.y, start.z};
    const f32 end_position[3] = {end.x, end.y, end.z};

    dtQueryFilter query_filter = make_filter(filter);
    dtPolyRef start_poly = 0;
    f32 nearest_start[3] = {0.0f, 0.0f, 0.0f};
    if (dtStatusFailed(
            impl_->query->findNearestPoly(start_position, extents, &query_filter, &start_poly, nearest_start)) ||
        start_poly == 0) {
        return result;
    }

    std::vector<dtPolyRef> corridor(static_cast<usize>(kMaxQueryNodes));
    dtRaycastHit ray_hit{};
    ray_hit.path = corridor.data();
    ray_hit.maxPath = kMaxQueryNodes;
    const dtStatus status =
        impl_->query->raycast(start_poly, nearest_start, end_position, &query_filter, 0, &ray_hit);
 // The modern overload reports FLT_MAX when there is no wall hit.
    if (dtStatusFailed(status) || ray_hit.t >= 1.0f) {
        return result;
    }

    result.hit = true;
    result.fraction = clamp(ray_hit.t, 0.0f, 1.0f);
 // Detour cast from the clamped nearest_start, so t is measured along
 // (nearest_start -> end), not (start -> end). Reconstructing the point from
 // the raw start placed the hit up to (start - nearest_start) away from the
 // real contact whenever findNearestPoly had to project the ray origin.
    const Vec3 cast_start{nearest_start[0], nearest_start[1], nearest_start[2]};
    result.point = cast_start + (end - cast_start) * result.fraction;
    result.normal = {ray_hit.hitNormal[0], ray_hit.hitNormal[1], ray_hit.hitNormal[2]};
    return result;
}

NavRandomPoint NavMesh::random_point(u32* seed, const NavQueryFilter* filter) const {
    NavRandomPoint result;
    if (!valid()) {
        return result;
    }

 // Detour wants a C function pointer, so the state lives in a thread-local.
 // Queries are documented as single-threaded; this only avoids a data race
 // with builds on unrelated threads.
    thread_local u32 random_state = kRandomSeed;
    random_state = seed != nullptr ? (*seed == 0 ? kRandomSeed : *seed) : random_state;
    const auto next_random = []() -> f32 {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 17;
        random_state ^= random_state << 5;
        return static_cast<f32>(random_state >> 8) * (1.0f / 16777216.0f);
    };

    dtQueryFilter query_filter = make_filter(filter);
    dtPolyRef poly = 0;
    f32 point[3] = {0.0f, 0.0f, 0.0f};
    if (dtStatusFailed(
            impl_->query->findRandomPoint(&query_filter, next_random, &poly, point)) ||
        poly == 0) {
        return result;
    }

    if (seed != nullptr) {
 *seed = random_state;
    }
    result.point = {point[0], point[1], point[2]};
    result.found = true;
    return result;
}

bool NavMesh::poly_height(const Vec3& position, f32& out_height, f32 search_extents,
                          const NavQueryFilter* filter) const {
    if (!valid()) {
        return false;
    }

    const f32 extents[3] = {clamp_extent(search_extents), clamp_extent(search_extents),
                            clamp_extent(search_extents)};
    const f32 center[3] = {position.x, position.y, position.z};
    dtQueryFilter query_filter = make_filter(filter);
    dtPolyRef poly = 0;
    f32 nearest[3] = {0.0f, 0.0f, 0.0f};
    if (dtStatusFailed(
            impl_->query->findNearestPoly(center, extents, &query_filter, &poly, nearest)) ||
        poly == 0) {
        return false;
    }

    f32 height = 0.0f;
    if (dtStatusFailed(impl_->query->getPolyHeight(poly, center, &height))) {
        return false;
    }
    out_height = height;
    return true;
}

void NavMesh::collect_edges(Array<NavMeshEdge>& out) const {
    if (!valid()) {
        return;
    }

    const dtNavMesh* mesh = impl_->mesh;
    const int max_tiles = mesh->getMaxTiles();
    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        const dtMeshTile* tile = mesh->getTile(tile_index);
        if (tile == nullptr || tile->header == nullptr || tile->polys == nullptr || tile->verts == nullptr) {
            continue;
        }

        for (int poly_index = 0; poly_index < tile->header->polyCount; ++poly_index) {
            const dtPoly& poly = tile->polys[poly_index];
            if (poly.getType() != DT_POLYTYPE_GROUND || poly.vertCount < 3) {
                continue;
            }
            for (int edge = 0; edge < poly.vertCount; ++edge) {
                const int next = (edge + 1) % poly.vertCount;
                const u16 a = poly.verts[edge];
                const u16 b = poly.verts[next];
                out.push_back(
                    NavMeshEdge{{tile->verts[a * 3 + 0], tile->verts[a * 3 + 1], tile->verts[a * 3 + 2]},
                                {tile->verts[b * 3 + 0], tile->verts[b * 3 + 1], tile->verts[b * 3 + 2]}});
            }
        }
    }
}

} // namespace whale::navigation
