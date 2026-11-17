#include "whale/physics/FractureGenerator.h"

#include "whale/core/Array.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::physics {
namespace {

struct SplitMix64 {
    u64 state = 0;

    [[nodiscard]] u64 next() noexcept {
        state += 0x9E3779B97F4A7C15ull;
        u64 value = state;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return value ^ (value >> 31);
    }

    // [0, 1) with 24 bits of mantissa. Enough for plane placement and jitter.
    [[nodiscard]] f32 unit() noexcept { return static_cast<f32>(next() >> 40) * (1.0f / 16777216.0f); }
};

[[nodiscard]] bool finite_positive(const Vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && value.x > 0.0f &&
           value.y > 0.0f && value.z > 0.0f;
}

[[nodiscard]] f32 box_volume(const Vec3& half_extents) noexcept {
    return 8.0f * half_extents.x * half_extents.y * half_extents.z;
}

[[nodiscard]] f32 cell_volume(const Vec3& half_extents) noexcept {
    return box_volume(half_extents);
}

struct BoxCell {
    Vec3 center{};
    Vec3 half_extents{};
};

[[nodiscard]] u32 largest_extent_axis(const Vec3& half_extents) noexcept {
    // Deterministic tie break: X, then Y, then Z.
    if (half_extents.x >= half_extents.y && half_extents.x >= half_extents.z) {
        return 0u;
    }
    if (half_extents.y >= half_extents.z) {
        return 1u;
    }
    return 2u;
}

// Split `root` into `count` axis-aligned cells. The largest cell is split on
// its longest axis; the split fraction comes from a stream keyed by the seed
// and the current cell count, so the result is independent of allocator or
// schedule. The final cell list is sorted by center for stable ids.
void split_box(const BoxCell& root, u32 count, u64 seed, Array<BoxCell>& out) {
    out.clear();
    out.push_back(root);
    if (count == 0) {
        return;
    }

    SplitMix64 rng{seed};
    while (out.size() < count) {
        usize victim = 0;
        f32 victim_volume = cell_volume(out[0].half_extents);
        for (usize index = 1; index < out.size(); ++index) {
            const f32 volume = cell_volume(out[index].half_extents);
            if (volume > victim_volume) {
                victim = index;
                victim_volume = volume;
            }
        }

        BoxCell& cell = out[victim];
        const u32 axis = largest_extent_axis(cell.half_extents);
        f32 half[3] = {cell.half_extents.x, cell.half_extents.y, cell.half_extents.z};
        f32 center[3] = {cell.center.x, cell.center.y, cell.center.z};
        if (half[axis] <= 1.0e-5f) {
            break;
        }

        // 0.35 .. 0.65 keeps both children non-degenerate and avoids a long
        // run of paper-thin slabs.
        const f32 fraction = 0.35f + 0.30f * rng.unit();
        const f32 total = 2.0f * half[axis];
        const f32 left_length = total * fraction;
        const f32 right_length = total - left_length;

        BoxCell left = cell;
        BoxCell right = cell;
        f32 left_half[3] = {left.half_extents.x, left.half_extents.y, left.half_extents.z};
        f32 right_half[3] = {right.half_extents.x, right.half_extents.y, right.half_extents.z};
        f32 left_center[3] = {left.center.x, left.center.y, left.center.z};
        f32 right_center[3] = {right.center.x, right.center.y, right.center.z};

        left_half[axis] = left_length * 0.5f;
        right_half[axis] = right_length * 0.5f;
        left_center[axis] = center[axis] - half[axis] + left_length * 0.5f;
        right_center[axis] = center[axis] + half[axis] - right_length * 0.5f;

        left.half_extents = Vec3{left_half[0], left_half[1], left_half[2]};
        right.half_extents = Vec3{right_half[0], right_half[1], right_half[2]};
        left.center = Vec3{left_center[0], left_center[1], left_center[2]};
        right.center = Vec3{right_center[0], right_center[1], right_center[2]};

        out[victim] = left;
        out.push_back(right);
    }

    std::sort(out.begin(), out.end(), [](const BoxCell& a, const BoxCell& b) {
        if (a.center.x != b.center.x) {
            return a.center.x < b.center.x;
        }
        if (a.center.y != b.center.y) {
            return a.center.y < b.center.y;
        }
        return a.center.z < b.center.z;
    });
}

// ---- Convex cell clipping -------------------------------------------------
//
// A cell is the intersection of half-spaces dot(n, p) <= d. Start with the six
// box planes and add one bisector per other site. Vertices are emitted by
// intersecting every plane triple and keeping points inside all half-spaces.
// The face loop below is only used for volume and centroid; the runtime still
// simulates the documented AABB box, exactly as it does for authored chunks.

struct Plane {
    Vec3 normal{};
    f32 offset = 0.0f;
};

[[nodiscard]] bool inside(const Plane& plane, const Vec3& point) noexcept {
    return dot(plane.normal, point) <= plane.offset + 1.0e-4f;
}

[[nodiscard]] bool intersect_planes(const Plane& a, const Plane& b, const Plane& c, Vec3& out) noexcept {
    const Vec3 bc = cross(b.normal, c.normal);
    const f32 denominator = dot(a.normal, bc);
    if (std::fabs(denominator) < 1.0e-7f) {
        return false;
    }
    const Vec3 ca = cross(c.normal, a.normal);
    const Vec3 ab = cross(a.normal, b.normal);
    out = (bc * a.offset + ca * b.offset + ab * c.offset) / denominator;
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

void deduplicate(Array<Vec3>& points) {
    Array<Vec3> unique;
    unique.reserve(points.size());
    for (const Vec3& point : points) {
        bool seen = false;
        for (const Vec3& existing : unique) {
            if (length_squared(existing - point) <= 1.0e-8f) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            unique.push_back(point);
        }
    }
    points = std::move(unique);
}

struct ConvexCell {
    Vec3 centroid{};
    f32 volume = 0.0f;
    Array<Vec3> hull_points;
    Vec3 half_extents{};
};

[[nodiscard]] bool compute_cell(const Array<Plane>& planes, ConvexCell& out) {
    Array<Vec3> vertices;
    for (usize first = 0; first < planes.size(); ++first) {
        for (usize second = first + 1; second < planes.size(); ++second) {
            for (usize third = second + 1; third < planes.size(); ++third) {
                Vec3 point;
                if (!intersect_planes(planes[first], planes[second], planes[third], point)) {
                    continue;
                }
                bool valid = true;
                for (const Plane& plane : planes) {
                    if (!inside(plane, point)) {
                        valid = false;
                        break;
                    }
                }
                if (valid) {
                    vertices.push_back(point);
                }
            }
        }
    }
    deduplicate(vertices);
    if (vertices.size() < 4) {
        return false;
    }

    f32 signed_volume = 0.0f;
    Vec3 weighted_centroid{};
    for (const Plane& plane : planes) {
        Array<Vec3> face;
        for (const Vec3& vertex : vertices) {
            if (std::fabs(dot(plane.normal, vertex) - plane.offset) <= 1.0e-4f) {
                face.push_back(vertex);
            }
        }
        if (face.size() < 3) {
            continue;
        }

        // Build a tangent frame with u x v == n so a counter-clockwise sort
        // produces outward-facing triangles.
        Vec3 reference =
            std::fabs(plane.normal.x) < std::fabs(plane.normal.y)
                ? (std::fabs(plane.normal.x) < std::fabs(plane.normal.z) ? Vec3::unit_x() : Vec3::unit_z())
                : (std::fabs(plane.normal.y) < std::fabs(plane.normal.z) ? Vec3::unit_y() : Vec3::unit_z());
        Vec3 u = normalize(cross(reference, plane.normal));
        if (length_squared(u) <= 0.0f) {
            continue;
        }
        const Vec3 v = cross(plane.normal, u);

        Vec3 center{};
        for (const Vec3& point : face) {
            center += point;
        }
        center /= static_cast<f32>(face.size());

        std::sort(face.begin(), face.end(), [&](const Vec3& a, const Vec3& b) {
            const Vec3 da = a - center;
            const Vec3 db = b - center;
            return std::atan2(dot(da, v), dot(da, u)) < std::atan2(dot(db, v), dot(db, u));
        });

        for (usize index = 1; index + 1 < face.size(); ++index) {
            const Vec3 a = face[0];
            const Vec3 b = face[index];
            const Vec3 c = face[index + 1];
            const f32 tetra = dot(a, cross(b, c)) / 6.0f;
            signed_volume += tetra;
            weighted_centroid += (a + b + c) * (tetra / 4.0f);
        }
    }

    if (!std::isfinite(signed_volume) || std::fabs(signed_volume) <= 1.0e-9f) {
        return false;
    }
    out.volume = std::fabs(signed_volume);
    out.centroid = weighted_centroid / signed_volume;
    if (!std::isfinite(out.centroid.x) || !std::isfinite(out.centroid.y) ||
        !std::isfinite(out.centroid.z)) {
        return false;
    }

    Vec3 minimum{1.0e30f, 1.0e30f, 1.0e30f};
    Vec3 maximum{-1.0e30f, -1.0e30f, -1.0e30f};
    out.hull_points.clear();
    out.hull_points.reserve(vertices.size());
    for (const Vec3& vertex : vertices) {
        const Vec3 local = vertex - out.centroid;
        out.hull_points.push_back(local);
        minimum.x = local.x < minimum.x ? local.x : minimum.x;
        minimum.y = local.y < minimum.y ? local.y : minimum.y;
        minimum.z = local.z < minimum.z ? local.z : minimum.z;
        maximum.x = local.x > maximum.x ? local.x : maximum.x;
        maximum.y = local.y > maximum.y ? local.y : maximum.y;
        maximum.z = local.z > maximum.z ? local.z : maximum.z;
    }
    // The centroid is not necessarily the AABB center, so the box must reach
    // the farthest vertex on each side rather than half the AABB span.
    out.half_extents = Vec3{std::fmax(std::fabs(minimum.x), std::fabs(maximum.x)),
                            std::fmax(std::fabs(minimum.y), std::fabs(maximum.y)),
                            std::fmax(std::fabs(minimum.z), std::fabs(maximum.z))};
    out.half_extents.x = std::fmax(out.half_extents.x, 1.0e-4f);
    out.half_extents.y = std::fmax(out.half_extents.y, 1.0e-4f);
    out.half_extents.z = std::fmax(out.half_extents.z, 1.0e-4f);
    return true;
}

void generate_voronoi_roots(const Vec3& half_extents, u32 cell_count, u64 seed, Array<BoxCell>& boxes,
                            Array<ConvexCell>& cells, Array<Vec3>& centroids) {
    cells.clear();
    boxes.clear();
    centroids.clear();
    if (cell_count == 0) {
        return;
    }

    SplitMix64 rng{seed ^ 0xD1B54A32D192ED03ull};
    Array<Vec3> sites;
    sites.reserve(cell_count);
    for (u32 index = 0; index < cell_count; ++index) {
        // Jittered stratification keeps cells from collapsing onto one another
        // for small counts while remaining deterministic.
        const f32 margin = 0.18f;
        const f32 x = (-1.0f + 2.0f * (0.5f / static_cast<f32>(cell_count) +
                                       static_cast<f32>(index) / static_cast<f32>(cell_count))) *
                      (1.0f - margin);
        const f32 y = (rng.unit() * 2.0f - 1.0f) * (1.0f - margin);
        const f32 z = (rng.unit() * 2.0f - 1.0f) * (1.0f - margin);
        sites.push_back(Vec3{x * half_extents.x, y * half_extents.y, z * half_extents.z});
    }

    Array<Plane> box_planes;
    box_planes.push_back(Plane{Vec3::unit_x(), half_extents.x});
    box_planes.push_back(Plane{-Vec3::unit_x(), half_extents.x});
    box_planes.push_back(Plane{Vec3::unit_y(), half_extents.y});
    box_planes.push_back(Plane{-Vec3::unit_y(), half_extents.y});
    box_planes.push_back(Plane{Vec3::unit_z(), half_extents.z});
    box_planes.push_back(Plane{-Vec3::unit_z(), half_extents.z});

    for (usize index = 0; index < sites.size(); ++index) {
        Array<Plane> planes = box_planes;
        for (usize other = 0; other < sites.size(); ++other) {
            if (other == index) {
                continue;
            }
            const Vec3 delta = sites[other] - sites[index];
            const f32 distance_squared = length_squared(delta);
            if (distance_squared <= 1.0e-10f) {
                continue;
            }
            Plane bisector;
            bisector.normal = normalize(delta);
            bisector.offset = dot(bisector.normal, (sites[index] + sites[other]) * 0.5f);
            planes.push_back(bisector);
        }

        ConvexCell cell;
        if (!compute_cell(planes, cell)) {
            continue;
        }
        cells.push_back(std::move(cell));
        centroids.push_back(cells.back().centroid);
    }

    // Stable order: centroid, then volume. Ids are assigned from this order.
    Array<usize> order;
    order.reserve(cells.size());
    for (usize index = 0; index < cells.size(); ++index) {
        order.push_back(index);
    }
    std::sort(order.begin(), order.end(), [&](usize a, usize b) {
        const Vec3& ca = centroids[a];
        const Vec3& cb = centroids[b];
        if (ca.x != cb.x) {
            return ca.x < cb.x;
        }
        if (ca.y != cb.y) {
            return ca.y < cb.y;
        }
        if (ca.z != cb.z) {
            return ca.z < cb.z;
        }
        return cells[a].volume > cells[b].volume;
    });

    Array<ConvexCell> sorted_cells;
    sorted_cells.reserve(order.size());
    for (const usize index : order) {
        sorted_cells.push_back(std::move(cells[index]));
    }
    cells = std::move(sorted_cells);
}

[[nodiscard]] bool finalize_asset(FractureGenerationResult& result, u32 root_count, u8 max_depth,
                                  f32 density) {
    if (result.asset.chunks.empty()) {
        result.error = "fracture generation produced no chunks";
        return false;
    }
    f32 mass_sum = 0.0f;
    for (const FractureChunk& chunk : result.asset.chunks) {
        if (chunk.parent == kNoChunkParent) {
            mass_sum += chunk.mass;
        }
    }
    if (!std::isfinite(mass_sum) || mass_sum <= 0.0f) {
        result.error = "fracture generation produced an invalid root mass";
        return false;
    }
    result.asset.total_mass = mass_sum;
    result.asset.root_count = root_count;
    result.asset.max_depth = max_depth;
    result.asset.hash = fracture_asset_hash(result.asset);
    if (result.asset.hash == 0) {
        result.error = "fracture generation produced the reserved zero hash";
        return false;
    }
    (void)density;
    result.ok = true;
    return true;
}

// Number of nodes in a complete hierarchy family: 1 + N + N^2 + ... + N^level.
// Saturates early because the caller only compares the result to the chunk
// budget (<= kMaxFractureChunks).
[[nodiscard]] u64 hierarchy_family(u32 children, u32 levels) noexcept {
    if (children == 0) {
        return 1;
    }
    u64 family = 1;
    u64 term = 1;
    for (u32 level = 0; level < levels; ++level) {
        if (term > kMaxFractureChunks) {
            return static_cast<u64>(kMaxFractureChunks) + 1u;
        }
        term *= children;
        family += term;
        if (family > kMaxFractureChunks) {
            return static_cast<u64>(kMaxFractureChunks) + 1u;
        }
    }
    return family;
}

// Children are generated in the parent's local box and their positions are
// expressed relative to the parent chunk origin. `child_depth` is the authored
// level (parent.depth + 1). Returns the number of chunks appended.
u32 append_children(const BoxCell& parent_box, u32 parent_id, u32 child_count, u64 seed, f32 parent_mass,
                    f32 parent_volume, u8 child_depth, Array<FractureChunk>& chunks) {
    if (child_count == 0) {
        return 0;
    }
    Array<BoxCell> child_boxes;
    split_box(BoxCell{Vec3{}, parent_box.half_extents}, child_count, seed, child_boxes);
    const f32 parent_box_volume = cell_volume(parent_box.half_extents);
    if (parent_box_volume <= 0.0f) {
        return 0;
    }
    const f32 source_volume = parent_volume > 0.0f ? parent_volume : parent_box_volume;
    f32 assigned = 0.0f;
    u32 appended = 0;
    for (usize index = 0; index < child_boxes.size(); ++index) {
        const BoxCell& box = child_boxes[index];
        FractureChunk child;
        child.id = static_cast<u32>(chunks.size());
        child.parent = parent_id;
        child.depth = child_depth;
        child.local_position = box.center;
        child.half_extents = box.half_extents;
        child.volume = source_volume * (cell_volume(box.half_extents) / parent_box_volume);
        child.mass = parent_mass * (cell_volume(box.half_extents) / parent_box_volume);
        if (index + 1 == child_boxes.size()) {
            // Absorb the floating-point remainder in the last child so the
            // hierarchy conserves mass exactly.
            child.mass = parent_mass - assigned;
        }
        if (child.mass <= 0.0f) {
            child.mass = 1.0e-6f;
        }
        assigned += child.mass;
        chunks.push_back(std::move(child));
        ++appended;
    }
    return appended;
}

// Breadth-first hierarchy generation. Roots occupy chunks[0..root_count). Each
// level appends children in parent order, so ids and runtime serials stay in
// parent-before-child order and every parent mass is partitioned exactly.
void append_hierarchy(Array<FractureChunk>& chunks, u32 root_count, u32 levels, u32 children, u64 seed,
                      u8& out_max_depth) {
    if (levels == 0 || children == 0 || root_count == 0) {
        return;
    }
    Array<u32> parents;
    parents.reserve(root_count);
    for (u32 index = 0; index < root_count; ++index) {
        parents.push_back(index);
    }

    for (u32 depth = 1; depth <= levels; ++depth) {
        const usize first = chunks.size();
        for (const u32 parent_index : parents) {
            // Copy: append_children may reallocate chunks.
            const FractureChunk parent = chunks[parent_index];
            u64 child_seed = seed * 0xD1342543DE82EF95ull +
                             static_cast<u64>(parent_index) * 0x9E3779B97F4A7C15ull;
            if (depth > 1) {
                child_seed ^= static_cast<u64>(depth) * 0x94D049BB133111EBull;
            }
            (void)append_children(BoxCell{parent.local_position, parent.half_extents}, parent.id, children,
                                  child_seed, parent.mass, parent.volume, static_cast<u8>(depth), chunks);
        }
        if (chunks.size() == first) {
            break;
        }
        const usize end = chunks.size();
        parents.clear();
        parents.reserve(end - first);
        for (usize index = first; index < end; ++index) {
            parents.push_back(static_cast<u32>(index));
        }
        out_max_depth = static_cast<u8>(depth);
    }
}

} // namespace

const char* fracture_pattern_name(FracturePattern pattern) noexcept {
    switch (pattern) {
    case FracturePattern::Slab:
        return "slab";
    case FracturePattern::Voronoi:
        return "voronoi";
    }
    return "unknown";
}

FractureGenerationResult generate_fracture(const FractureGenerationParams& params) {
    FractureGenerationResult result;

    if (!finite_positive(params.half_extents)) {
        result.error = "half_extents must be finite and positive";
        return result;
    }
    // Bound the source size: huge extents overflow the tetra volumes below and
    // turn the Voronoi centroid into NaN before validation runs.
    const f32 max_extent = std::max({params.half_extents.x, params.half_extents.y,
                                     params.half_extents.z});
    if (max_extent > 1.0e6f) {
        result.error = "half_extents exceed the supported world scale";
        return result;
    }
    if (!std::isfinite(params.density) || params.density <= 0.0f) {
        result.error = "density must be finite and positive";
        return result;
    }
    if (!std::isfinite(params.break_threshold) || params.break_threshold <= 0.0f) {
        result.error = "break_threshold must be finite and positive";
        return result;
    }

    u32 budget = params.chunk_budget == 0 ? 1u : params.chunk_budget;
    budget = std::min(budget, kMaxFractureChunks);
    if (params.pattern == FracturePattern::Voronoi) {
        budget = std::min(budget, kMaxVoronoiChunks);
    }

    const u32 requested_children = params.hierarchy_children;
    u32 requested_levels = params.hierarchy_levels;
    requested_levels = requested_levels == 0 ? 1u : requested_levels;
    requested_levels = std::min(requested_levels, static_cast<u32>(kMaxFractureDepth));
    u32 hierarchy_levels = 0;
    u32 root_budget = budget;
    u32 children_per_root = 0;
    if (requested_children > 0 && budget > 1) {
        if (requested_levels <= 1) {
            const u32 groups =
                requested_children >= budget ? budget : std::min(budget, requested_children + 1u);
            root_budget = std::max(1u, budget / groups);
            children_per_root = std::min(requested_children, (budget - root_budget) / root_budget);
            hierarchy_levels = children_per_root > 0 ? 1u : 0u;
        } else {
            u32 levels = requested_levels;
            u64 family = hierarchy_family(requested_children, levels);
            while (levels > 1 && family > budget) {
                --levels;
                family = hierarchy_family(requested_children, levels);
            }
            if (family > budget) {
                // Degrade to the proven single-level allocation.
                const u32 groups =
                    requested_children >= budget ? budget : std::min(budget, requested_children + 1u);
                root_budget = std::max(1u, budget / groups);
                children_per_root = std::min(requested_children, (budget - root_budget) / root_budget);
                hierarchy_levels = children_per_root > 0 ? 1u : 0u;
            } else {
                hierarchy_levels = levels;
                root_budget = static_cast<u32>(std::max<u64>(1u, static_cast<u64>(budget) / family));
                children_per_root = requested_children;
            }
        }
    }
    if (params.pattern == FracturePattern::Voronoi) {
        root_budget = std::min(root_budget, kMaxVoronoiChunks);
    }

    result.asset.name =
        std::string("generated_") + fracture_pattern_name(params.pattern) + "_" + std::to_string(params.seed);
    result.asset.break_threshold = params.break_threshold;

    u32 root_count = 0;
    u8 max_depth = 0;
    f32 density = params.density;

    if (params.pattern == FracturePattern::Slab) {
        Array<BoxCell> roots;
        split_box(BoxCell{Vec3{}, params.half_extents}, root_budget,
                  static_cast<u64>(params.seed) * 0x9E3779B97F4A7C15ull, roots);
        const f32 source_volume = box_volume(params.half_extents);

        for (usize index = 0; index < roots.size(); ++index) {
            const BoxCell& root = roots[index];
            FractureChunk chunk;
            chunk.id = static_cast<u32>(result.asset.chunks.size());
            chunk.local_position = root.center;
            chunk.half_extents = root.half_extents;
            chunk.volume = cell_volume(root.half_extents);
            chunk.mass = chunk.volume * density;
            result.asset.chunks.push_back(std::move(chunk));
        }

        // Absorb numeric drift so the slab total equals density * source box.
        const f32 target_mass = source_volume * density;
        if (!result.asset.chunks.empty()) {
            f32 sum = 0.0f;
            for (const FractureChunk& chunk : result.asset.chunks) {
                sum += chunk.mass;
            }
            const f32 scale = sum > 0.0f ? target_mass / sum : 1.0f;
            for (FractureChunk& chunk : result.asset.chunks) {
                chunk.mass *= scale;
            }
        }

        root_count = static_cast<u32>(result.asset.chunks.size());
        if (children_per_root > 0) {
            append_hierarchy(result.asset.chunks, root_count, hierarchy_levels, children_per_root,
                             static_cast<u64>(params.seed), max_depth);
        }
    } else {
        Array<BoxCell> root_boxes;
        Array<ConvexCell> cells;
        Array<Vec3> centroids;
        generate_voronoi_roots(params.half_extents, root_budget, static_cast<u64>(params.seed), root_boxes,
                               cells, centroids);
        if (cells.empty()) {
            result.error = "voronoi generation produced no valid cells";
            return result;
        }

        const f32 source_volume = box_volume(params.half_extents);
        f32 measured_volume = 0.0f;
        for (const ConvexCell& cell : cells) {
            measured_volume += cell.volume;
        }
        // Degenerate cells are dropped; renormalize mass over the source box so
        // the asset still conserves the authored total.
        const f32 volume_scale = measured_volume > 0.0f ? source_volume / measured_volume : 1.0f;

        for (usize index = 0; index < cells.size(); ++index) {
            const ConvexCell& cell = cells[index];
            FractureChunk chunk;
            chunk.id = static_cast<u32>(result.asset.chunks.size());
            chunk.local_position = cell.centroid;
            chunk.half_extents = cell.half_extents;
            chunk.volume = cell.volume * volume_scale;
            chunk.mass = chunk.volume * density;
            chunk.hull_points = cell.hull_points;
            result.asset.chunks.push_back(std::move(chunk));
        }
        root_count = static_cast<u32>(result.asset.chunks.size());

        if (children_per_root > 0) {
            append_hierarchy(result.asset.chunks, root_count, hierarchy_levels, children_per_root,
                             static_cast<u64>(params.seed), max_depth);
        }
    }

    if (!finalize_asset(result, root_count, max_depth, density)) {
        return result;
    }
    return result;
}

} // namespace whale::physics
