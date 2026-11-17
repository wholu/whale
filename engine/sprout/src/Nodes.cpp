#include "whale/sprout/Nodes.h"

#include "whale/math/Math.h"
#include "whale/sprout/Rng.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace whale::sprout {
namespace {

constexpr f32 kEpsilon = 1.0e-6f;

// Iterates the world-aligned grid cells that overlap `limit` (intersected with
// `surface_bounds`). The grid is anchored at surface_bounds.min so two adjacent
// streaming cells see exactly the same candidate lattice.
struct GridRange {
    i32 ix0 = 0;
    i32 ix1 = -1;
    i32 iz0 = 0;
    i32 iz1 = -1;

    [[nodiscard]] u64 count() const {
        if (ix1 < ix0 || iz1 < iz0) {
            return 0;
        }
        return static_cast<u64>(ix1 - ix0 + 1) * static_cast<u64>(iz1 - iz0 + 1);
    }
};

// ---- Opt-in finite/capped sampling guards (default OFF) --------------------
//

// excludes non-finite triangles and refuses to spin
// or allocate without bound while sampling. Whale has no triangles, TRange or
// octree, so the finite checks below apply to candidate point coordinates and
// to the conflict-probe budget; `ExecutionContext::max_points` is the analogue
// of the reference's clamped NumSamples. Every helper here is pure: counter publication
// happens only at the call sites and only while the process-wide gate is on.
// Gate OFF never calls any of these helpers.

constexpr u64 kGuardProbeFactor = 100ull;
constexpr u64 kGuardProbeSlack = 1000ull;
constexpr u64 kGuardProbeCeiling = 4000000ull;
// 2^64 - 2048: exactly representable as f64, so casting a smaller value to u64
// is defined even on MSVC/x64 where the f64->u64 conversion is not saturating.
constexpr f64 kGuardU64Ceiling = 18446744073709549568.0;

[[nodiscard]] bool guard_finite(f32 value) noexcept { return std::isfinite(value); }

[[nodiscard]] bool guard_finite(const Vec3& value) noexcept {
    return guard_finite(value.x) && guard_finite(value.y) && guard_finite(value.z);
}

[[nodiscard]] bool guard_finite(const Vec4& value) noexcept {
    return guard_finite(value.x) && guard_finite(value.y) && guard_finite(value.z) &&
           guard_finite(value.w);
}

[[nodiscard]] bool guard_finite(const AABB& bounds) noexcept {
    return bounds.is_valid() && guard_finite(bounds.min) && guard_finite(bounds.max);
}

// A zero or unbounded normal would make align_up_to() emit NaNs even though all
// three components are finite; reject it under the gate as non-finite geometry.
[[nodiscard]] bool guard_finite_normal(const Vec3& value) noexcept {
    if (!guard_finite(value)) {
        return false;
    }
    const f64 squared = static_cast<f64>(value.x) * static_cast<f64>(value.x) +
                        static_cast<f64>(value.y) * static_cast<f64>(value.y) +
                        static_cast<f64>(value.z) * static_cast<f64>(value.z);
    return std::isfinite(squared) && squared > static_cast<f64>(kEpsilon);
}

// Checks the coordinate BEFORE floor(value / cell_size) is narrowed to i32.
[[nodiscard]] bool guard_cell_coord(f32 value, f32 cell_size) noexcept {
    if (!guard_finite(value) || !guard_finite(cell_size) || cell_size <= 0.0f) {
        return false;
    }
    const f64 scaled = static_cast<f64>(value) / static_cast<f64>(cell_size);
    return std::isfinite(scaled) &&
           scaled >= static_cast<f64>(std::numeric_limits<i32>::min()) &&
           scaled <= static_cast<f64>(std::numeric_limits<i32>::max());
}

[[nodiscard]] i32 guard_i32_from_f64(f64 value) noexcept {
    if (!std::isfinite(value) || value <= static_cast<f64>(std::numeric_limits<i32>::min())) {
        return std::numeric_limits<i32>::min();
    }
    if (value >= static_cast<f64>(std::numeric_limits<i32>::max())) {
        return std::numeric_limits<i32>::max();
    }
    return static_cast<i32>(value);
}

// Saturating neighbour index so cx +- reach can never wrap an i32 cell key.
[[nodiscard]] i32 guard_cell_index(i64 value) noexcept {
    return guard_i32_from_f64(static_cast<f64>(value));
}

[[nodiscard]] u64 guard_saturated_mul(u64 a, u64 b) noexcept {
    if (a == 0u || b == 0u) {
        return 0u;
    }
    return a > std::numeric_limits<u64>::max() / b ? std::numeric_limits<u64>::max() : a * b;
}

// the reference's 100*NumSamples+1000 attempt ceiling, clamped before it can overflow.
[[nodiscard]] u64 guard_probe_cap(u64 requested) noexcept {
    const u64 bounded = std::min<u64>(requested, kGuardProbeCeiling / kGuardProbeFactor);
    return std::min<u64>(bounded * kGuardProbeFactor + kGuardProbeSlack, kGuardProbeCeiling);
}

[[nodiscard]] u64 guard_u64_from_f64(f64 value) noexcept {
    if (!std::isfinite(value) || value <= 0.0) {
        return 0u;
    }
    return value >= kGuardU64Ceiling ? std::numeric_limits<u64>::max()
                                     : static_cast<u64>(value);
}

[[nodiscard]] bool guard_finite_count(f64 raw, u64& count) noexcept {
    if (!std::isfinite(raw) || raw <= 0.0) {
        count = 0u;
        return false;
    }
    count = raw >= kGuardU64Ceiling ? std::numeric_limits<u64>::max() : static_cast<u64>(raw);
    return true;
}

[[nodiscard]] u64 guard_point_bytes(u64 points, u64 attribute_columns) noexcept {
    const u64 column_bytes = guard_saturated_mul(attribute_columns, sizeof(f32));
    const u64 per_point = column_bytes >= std::numeric_limits<u64>::max() - sizeof(Point)
                              ? std::numeric_limits<u64>::max()
                              : column_bytes + static_cast<u64>(sizeof(Point));
    return guard_saturated_mul(points, per_point);
}

[[nodiscard]] GridRange guard_grid_range(const AABB& domain, const AABB& limit, f32 spacing) {
    GridRange range;
    if (!guard_finite(domain) || !guard_finite(limit) || !guard_finite(spacing) || spacing <= 0.0f) {
        return range;
    }
    const f64 origin_x = domain.min.x;
    const f64 origin_z = domain.min.z;
    const f64 step = spacing;
    const f64 min_x = std::max(origin_x, static_cast<f64>(limit.min.x));
    const f64 max_x = std::min(static_cast<f64>(domain.max.x), static_cast<f64>(limit.max.x));
    const f64 min_z = std::max(origin_z, static_cast<f64>(limit.min.z));
    const f64 max_z = std::min(static_cast<f64>(domain.max.z), static_cast<f64>(limit.max.z));
    if (max_x < min_x || max_z < min_z) {
        return range;
    }
    range.ix0 = guard_cell_index(static_cast<i64>(guard_i32_from_f64(std::floor((min_x - origin_x) / step))) - 1);
    range.ix1 = guard_cell_index(static_cast<i64>(guard_i32_from_f64(std::ceil((max_x - origin_x) / step))) + 1);
    range.iz0 = guard_cell_index(static_cast<i64>(guard_i32_from_f64(std::floor((min_z - origin_z) / step))) - 1);
    range.iz1 = guard_cell_index(static_cast<i64>(guard_i32_from_f64(std::ceil((max_z - origin_z) / step))) + 1);
    return range;
}

// i64 differences keep the count exact even for a full i32 index span; the
// multiply saturates instead of wrapping into a small, plausible-looking count.
[[nodiscard]] u64 guard_grid_count(const GridRange& range) noexcept {
    if (range.ix1 < range.ix0 || range.iz1 < range.iz0) {
        return 0u;
    }
    const u64 nx = static_cast<u64>(static_cast<i64>(range.ix1) - static_cast<i64>(range.ix0) + 1);
    const u64 nz = static_cast<u64>(static_cast<i64>(range.iz1) - static_cast<i64>(range.iz0) + 1);
    return guard_saturated_mul(nx, nz);
}

// Range-checked ceil-to-i32 for the volume sampler's axis counts.
[[nodiscard]] bool guard_span_counts(const Vec3& span, f32 spacing, i32& nx, i32& ny, i32& nz,
                                     u64& count) noexcept {
    if (!guard_finite(span) || !guard_finite(spacing) || spacing <= 0.0f || span.x <= 0.0f ||
        span.y <= 0.0f || span.z <= 0.0f) {
        return false;
    }
    const f64 step = spacing;
    nx = guard_i32_from_f64(std::ceil(static_cast<f64>(span.x) / step));
    ny = guard_i32_from_f64(std::ceil(static_cast<f64>(span.y) / step));
    nz = guard_i32_from_f64(std::ceil(static_cast<f64>(span.z) / step));
    count = guard_saturated_mul(guard_saturated_mul(static_cast<u64>(nx), static_cast<u64>(ny)),
                                static_cast<u64>(nz));
    return true;
}

Quat align_up_to(const Vec3& normal) {
    const Vec3 up = Vec3::unit_y();
    const f32 cosine = clamp(dot(up, normal), -1.0f, 1.0f);
    if (cosine > 0.99999f) {
        return Quat::identity();
    }
    if (cosine < -0.99999f) {
        return Quat::from_axis_angle(Vec3::unit_z(), kPi);
    }
    const Vec3 axis = normalize(cross(up, normal));
    return Quat::from_axis_angle(axis, std::acos(cosine));
}

bool in_cell(const ExecutionContext& context, const Vec3& point) {
    if (!context.cell_bounds.has_value()) {
        return true;
    }
    const AABB& cell = *context.cell_bounds;
    return point.x >= cell.min.x && point.x < cell.max.x && point.z >= cell.min.z &&
           point.z < cell.max.z;
}

bool in_box(const Vec3& point, const Vec3& low, const Vec3& high) {
    return point.x >= low.x && point.x <= high.x && point.y >= low.y && point.y <= high.y &&
           point.z >= low.z && point.z <= high.z;
}

// ---- Opt-in grass exclusion geometry (XZ plane) -----------------------------
// Only reached when a surface sampler enables the clearance mask. Kept in this
// TU so the default sample path and its RNG sequence are untouched.
f32 grass_distance_to_segment(f32 px, f32 pz, f32 ax, f32 az, f32 bx, f32 bz) {
    const f32 dx = bx - ax;
    const f32 dz = bz - az;
    const f32 length_squared = dx * dx + dz * dz;
    f32 t = 0.0f;
    if (length_squared > kEpsilon) {
        t = clamp(((px - ax) * dx + (pz - az) * dz) / length_squared, 0.0f, 1.0f);
    }
    const f32 closest_x = ax + dx * t;
    const f32 closest_z = az + dz * t;
    return std::sqrt((px - closest_x) * (px - closest_x) +
                     (pz - closest_z) * (pz - closest_z));
}

f32 grass_distance_to_outline(const std::vector<Vec3>& points, f32 x, f32 z) {
    if (points.size() < 3) {
        return std::numeric_limits<f32>::infinity();
    }
    f32 best = std::numeric_limits<f32>::infinity();
    for (usize i = 0; i < points.size(); ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[(i + 1) % points.size()];
        best = min_value(best, grass_distance_to_segment(x, z, a.x, a.z, b.x, b.z));
    }
    return best;
}

bool grass_point_in_outline(const std::vector<Vec3>& points, f32 x, f32 z) {
    if (points.size() < 3) {
        return false;
    }
    bool inside = false;
    for (usize i = 0, j = points.size() - 1; i < points.size(); j = i++) {
        const Vec3& a = points[i];
        const Vec3& b = points[j];
        if (((a.z > z) != (b.z > z)) &&
            (x < (b.x - a.x) * (z - a.z) / (b.z - a.z) + a.x)) {
            inside = !inside;
        }
    }
    return inside;
}

// One footprint answer is retained process-wide; publishing a different key
// replaces it so repeated publishes cannot grow memory without bound. Only the
// opt-in mask touches this cache.
std::mutex& grass_cache_mutex() {
    static std::mutex mutex;
    return mutex;
}

GrassExclusionCache& grass_cache() {
    static GrassExclusionCache cache;
    return cache;
}

// The grid lattice contract is documented with the GridRange definition above.
GridRange grid_range(const AABB& domain, const AABB& limit, f32 spacing) {
    GridRange range;
    if (!domain.is_valid() || spacing <= 0.0f) {
        return range;
    }
    const f32 min_x = max_value(domain.min.x, limit.min.x);
    const f32 max_x = min_value(domain.max.x, limit.max.x);
    const f32 min_z = max_value(domain.min.z, limit.min.z);
    const f32 max_z = min_value(domain.max.z, limit.max.z);
    if (max_x < min_x || max_z < min_z) {
        return range;
    }
    range.ix0 = static_cast<i32>(std::floor((min_x - domain.min.x) / spacing)) - 1;
    range.ix1 = static_cast<i32>(std::ceil((max_x - domain.min.x) / spacing)) + 1;
    range.iz0 = static_cast<i32>(std::floor((min_z - domain.min.z) / spacing)) - 1;
    range.iz1 = static_cast<i32>(std::ceil((max_z - domain.min.z) / spacing)) + 1;
    return range;
}

// Samples a triangle heightfield with a vertical ray. The test mesh path is
// deliberately simple and dense; production landscapes provide height_at.
bool triangle_height(const Surface& surface, f32 x, f32 z, f32& height, Vec3* normal) {
    if (surface.indices.size() < 3 || surface.vertices.empty()) {
        return false;
    }
    bool hit = false;
    f32 best = -std::numeric_limits<f32>::infinity();
    for (usize index = 0; index + 2 < surface.indices.size(); index += 3) {
        const u32 i0 = surface.indices[index + 0];
        const u32 i1 = surface.indices[index + 1];
        const u32 i2 = surface.indices[index + 2];
        if (i0 >= surface.vertices.size() || i1 >= surface.vertices.size() ||
            i2 >= surface.vertices.size()) {
            continue;
        }
        const Vec3& a = surface.vertices[i0];
        const Vec3& b = surface.vertices[i1];
        const Vec3& c = surface.vertices[i2];
        const f32 denominator = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
        if (std::fabs(denominator) < kEpsilon) {
            continue;
        }
        const f32 wa = ((b.z - c.z) * (x - c.x) + (c.x - b.x) * (z - c.z)) / denominator;
        const f32 wb = ((c.z - a.z) * (x - c.x) + (a.x - c.x) * (z - c.z)) / denominator;
        const f32 wc = 1.0f - wa - wb;
        if (wa < -1.0e-4f || wb < -1.0e-4f || wc < -1.0e-4f) {
            continue;
        }
        const f32 y = wa * a.y + wb * b.y + wc * c.y;
        if (y > best) {
            best = y;
            hit = true;
            if (normal != nullptr) {
 *normal = normalize(cross(b - a, c - a));
                if (normal->y < 0.0f) {
 *normal = -*normal;
                }
            }
        }
    }
    if (hit) {
        height = best;
    }
    return hit;
}

bool lookup_surface(const ExecutionContext& context, const std::string& name,
                    const Surface*& surface, std::string* error, const char* node_name) {
    auto it = context.surfaces.find(name);
    if (it == context.surfaces.end()) {
        if (error != nullptr) {
 *error = std::string(node_name) + " requires surface '" + name + "'";
        }
        return false;
    }
    surface = &it->second;
    return true;
}

bool ensure_point_budget(const ExecutionContext& context, u64 count, std::string* error) {
    if (count > context.max_points) {
 // Under the gate this is the pre-flight refusal: no caller has reserved
 // or copied anything yet. Gate OFF keeps the original diagnostic exactly.
        if (sprout_finite_guard_enabled()) {
            note_sprout_rejected_before_allocate();
        }
        if (error != nullptr) {
 *error = "sampler would exceed the point budget";
        }
        return false;
    }
    return true;
}

bool sample_surface(const Node& node, ExecutionContext& context, PointCloud& out,
                    std::string* error) {
    const std::string surface_name = node.param_string("surface", "terrain");
    const Surface* surface = nullptr;
    if (!lookup_surface(context, surface_name, surface, error, "surface sampler")) {
        return false;
    }
    if (!surface->bounds.is_valid()) {
        if (error != nullptr) {
 *error = "surface sampler: surface bounds are invalid";
        }
        return false;
    }
    const f32 spacing = max_value(0.01f, node.param_float("spacing", 8.0f));
    const f32 jitter = clamp(node.param_float("jitter", 0.6f), 0.0f, 1.0f);
    const f32 density = clamp(node.param_float("density", 1.0f), 0.0f, 1.0f);
    const bool align = node.param_bool("align", true) && context.align_to_normal;
    const bool write_attributes = node.param_bool("write_attributes", true);
    const f32 extent = max_value(0.001f, node.param_float("point_extent", 0.5f));
    const bool guard_on = sprout_finite_guard_enabled();

 // Opt-in clearance mask (default off). Everything below is skipped unless a
 // caller explicitly sets exclusion_enabled, leaving the default path intact.
    const bool use_exclusion = node.param_bool("exclusion_enabled", false);
    std::vector<Vec3> exclusion_outline;
    f32 exclusion_min_z = 0.0f;
    f32 exclusion_max_gap = 0.0f;
    f32 exclusion_fade_start = 0.0f;
    bool exclusion_convex = true;
    if (use_exclusion) {
        exclusion_outline = node.param_vec3_list("exclusion_outline");
        exclusion_min_z = node.param_float("exclusion_min_z", 0.0f);
        exclusion_max_gap = max_value(0.0f, node.param_float("exclusion_max_gap", 0.0f));
        exclusion_fade_start = node.param_float("exclusion_fade_start", 0.0f);
        const u64 key = grass_exclusion_key(exclusion_outline, exclusion_min_z,
                                            exclusion_max_gap, exclusion_fade_start);
        std::lock_guard<std::mutex> guard(grass_cache_mutex());
        const GrassExclusionCache::Answer* cached = grass_cache().find(key);
        if (cached == nullptr) {
            GrassExclusionCache::Answer fresh;
            fresh.convex = grass_outline_visible(exclusion_outline);
            fresh.min_z = exclusion_min_z;
            cached = &grass_cache().publish(key, fresh);
        }
        exclusion_convex = cached->convex;
    }

    AABB limit = surface->bounds;
    if (context.cell_bounds.has_value()) {
        limit.min.x = max_value(limit.min.x, context.cell_bounds->min.x);
        limit.min.z = max_value(limit.min.z, context.cell_bounds->min.z);
        limit.max.x = min_value(limit.max.x, context.cell_bounds->max.x);
        limit.max.z = min_value(limit.max.z, context.cell_bounds->max.z);
    }
    GridRange range;
    if (guard_on) {
        if (!guard_finite(surface->bounds) || !guard_finite(limit) || !guard_finite(spacing)) {
            note_sprout_non_finite_excluded();
        }
        range = guard_grid_range(surface->bounds, limit, spacing);
    } else {
        range = grid_range(surface->bounds, limit, spacing);
    }
    const u64 candidate_count = guard_on ? guard_grid_count(range) : range.count();
    if (!ensure_point_budget(context, candidate_count, error)) {
        return false;
    }
    if (guard_on) {
        const u64 columns = write_attributes ? (2u + (surface->splat_at ? 4u : 0u)) : 0u;
        note_sprout_peak_bytes(guard_point_bytes(candidate_count / 2u + 1u, columns));
    }
    if (candidate_count == 0) {
        return true;
    }
    out.points.reserve(static_cast<usize>(candidate_count / 2 + 1));
    if (write_attributes) {
        out.ensure_attribute("height", 0.0f);
        out.ensure_attribute("slope", 0.0f);
        if (surface->splat_at) {
            for (u32 channel = 0; channel < 4; ++channel) {
                out.ensure_attribute("splat" + std::to_string(channel), 0.0f);
            }
        }
    }

    u64 attempts = 0;
    const u64 attempt_cap = guard_on ? guard_probe_cap(candidate_count) : 0u;
    bool capped = false;
    for (i32 iz = range.iz0; iz <= range.iz1 && !capped; ++iz) {
        for (i32 ix = range.ix0; ix <= range.ix1; ++ix) {
 // the reference's bounded rejection loop analogue: once the attempt ceiling is
 // reached the sampler stops instead of probing or allocating more.
            if (guard_on && ++attempts > attempt_cap) {
                note_sprout_loop_capped();
                capped = true;
                break;
            }
            Rng rng(stream_seed(context.seed, node.id, 1, ix, iz, 0x53555246ull));
            const f32 unit_x = rng.next_f32();
            const f32 unit_z = rng.next_f32();
            const f32 x = surface->bounds.min.x +
                          (static_cast<f32>(ix) + 0.5f + (unit_x - 0.5f) * jitter) * spacing;
            const f32 z = surface->bounds.min.z +
                          (static_cast<f32>(iz) + 0.5f + (unit_z - 0.5f) * jitter) * spacing;
            if (guard_on && (!guard_finite(x) || !guard_finite(z) || !guard_finite(extent))) {
                note_sprout_non_finite_excluded();
                continue;
            }
            if (x < surface->bounds.min.x || x > surface->bounds.max.x ||
                z < surface->bounds.min.z || z > surface->bounds.max.z) {
                continue;
            }
            if (!in_cell(context, Vec3{x, 0.0f, z})) {
                continue;
            }
            f32 height = 0.0f;
            Vec3 normal = Vec3::unit_y();
            if (!surface_height(*surface, x, z, height, &normal)) {
                continue;
            }
            if (guard_on && (!guard_finite(height) || !guard_finite_normal(normal))) {
                note_sprout_non_finite_excluded();
                continue;
            }
            Vec4 guarded_splat{};
            bool guarded_splat_ready = false;
            if (guard_on && write_attributes && surface->splat_at) {
                guarded_splat = surface->splat_at(x, z);
                guarded_splat_ready = true;
                if (!guard_finite(guarded_splat)) {
                    note_sprout_non_finite_excluded();
                    continue;
                }
            }
            if (use_exclusion) {
 // A point inside the footprint has zero horizontal gap; outside
 // points fall back to the distance to the nearest outline edge.
                const f32 horizontal = grass_point_in_outline(exclusion_outline, x, z)
                                           ? 0.0f
                                           : grass_distance_to_outline(exclusion_outline, x, z);
                const f32 vertical = max_value(0.0f, exclusion_min_z - height);
                const f32 gap = std::sqrt(horizontal * horizontal + vertical * vertical);
                const f32 strength = grass_cut_strength(gap, exclusion_max_gap,
                                                        exclusion_fade_start);
                if (strength >= 1.0f) {
                    continue; // fully inside the exclusion
                }
                if (strength > 0.0f) {
 // A non-convex outline cannot be partially cut, so fall back
 // to a binary cut against the original footprint.
                    const std::vector<Vec3> mask =
                        exclusion_convex ? grass_scale_outline(exclusion_outline, strength)
                                         : exclusion_outline;
                    if (grass_point_in_outline(mask, x, z)) {
                        continue;
                    }
                }
            }
            if (density < 1.0f && rng.next_f32() >= density) {
                continue;
            }
            Point point;
            point.seed = rng.next_u32();
            point.bounds_extent = Vec3{extent, extent, extent};
            point.position = Vec3{x, height, z};
            point.rotation = align ? align_up_to(normal) : Quat::identity();
            if (write_attributes) {
                out.points.push_back(point);
                const usize index = out.points.size() - 1;
                out.set_attribute("height", index, height);
                out.set_attribute("slope", index, normal.y);
                if (surface->splat_at) {
 // Under the gate the splat was sampled and validated before
 // the point was appended, so no partial attribute is written.
                    const Vec4 splat = guarded_splat_ready ? guarded_splat : surface->splat_at(x, z);
                    for (u32 channel = 0; channel < 4; ++channel) {
                        const f32 values[4] = {splat.x, splat.y, splat.z, splat.w};
                        out.set_attribute("splat" + std::to_string(channel), index, values[channel]);
                    }
                }
            } else {
                out.points.push_back(point);
            }
        }
    }
    out.validate_attributes(0.0f);
    return true;
}

bool sample_volume(const Node& node, ExecutionContext& context, PointCloud& out,
                   std::string* error) {
    const Vec3 low = node.param_vec3("bounds_min", Vec3{-100.0f, 0.0f, -100.0f});
    const Vec3 high = node.param_vec3("bounds_max", Vec3{100.0f, 40.0f, 100.0f});
    const f32 spacing = max_value(0.01f, node.param_float("spacing", 8.0f));
    const f32 jitter = clamp(node.param_float("jitter", 1.0f), 0.0f, 1.0f);
    const f32 density = clamp(node.param_float("density", 1.0f), 0.0f, 1.0f);
    const bool guard_on = sprout_finite_guard_enabled();
    const Vec3 span = high - low;
    if (guard_on && (!guard_finite(low) || !guard_finite(high) || !guard_finite(spacing) ||
                     !guard_finite(jitter) || !guard_finite(density))) {
        note_sprout_non_finite_excluded();
        return true;
    }
    if (span.x <= 0.0f || span.y <= 0.0f || span.z <= 0.0f) {
        if (error != nullptr) {
 *error = "volume sampler: bounds are empty";
        }
        return false;
    }
    i32 nx = 0;
    i32 ny = 0;
    i32 nz = 0;
    u64 count = 0;
    if (guard_on) {
        if (!guard_span_counts(span, spacing, nx, ny, nz, count)) {
            note_sprout_non_finite_excluded();
            return true;
        }
    } else {
        nx = static_cast<i32>(std::ceil(span.x / spacing));
        ny = static_cast<i32>(std::ceil(span.y / spacing));
        nz = static_cast<i32>(std::ceil(span.z / spacing));
        count = static_cast<u64>(nx) * static_cast<u64>(ny) * static_cast<u64>(nz);
    }
    if (!ensure_point_budget(context, count, error)) {
        return false;
    }
    if (guard_on) {
        note_sprout_peak_bytes(guard_point_bytes(count, 0u));
    }
    u64 attempts = 0;
    const u64 attempt_cap = guard_on ? guard_probe_cap(count) : 0u;
    bool capped = false;
    for (i32 iz = 0; iz < nz && !capped; ++iz) {
        for (i32 iy = 0; iy < ny && !capped; ++iy) {
            for (i32 ix = 0; ix < nx; ++ix) {
                if (guard_on && ++attempts > attempt_cap) {
                    note_sprout_loop_capped();
                    capped = true;
                    break;
                }
                Rng rng(stream_seed(context.seed, node.id, 2, ix, iz,
                                    static_cast<u64>(iy) * 1315423911ull + 0x564F4C55ull));
                const f32 x = low.x + (static_cast<f32>(ix) + 0.5f + (rng.next_f32() - 0.5f) * jitter) * spacing;
                const f32 y = low.y + (static_cast<f32>(iy) + 0.5f + (rng.next_f32() - 0.5f) * jitter) * spacing;
                const f32 z = low.z + (static_cast<f32>(iz) + 0.5f + (rng.next_f32() - 0.5f) * jitter) * spacing;
                if (guard_on && (!guard_finite(x) || !guard_finite(y) || !guard_finite(z))) {
                    note_sprout_non_finite_excluded();
                    continue;
                }
                if (!in_box(Vec3{x, y, z}, low, high) || !in_cell(context, Vec3{x, y, z})) {
                    continue;
                }
                if (density < 1.0f && rng.next_f32() >= density) {
                    continue;
                }
                Point point;
                point.position = Vec3{x, y, z};
                point.seed = rng.next_u32();
                out.points.push_back(point);
            }
        }
    }
    out.validate_attributes(0.0f);
    return true;
}

bool sample_spline(const Node& node, ExecutionContext& context, PointCloud& out,
                   std::string* error) {
    std::vector<Vec3> control = node.param_vec3_list("points");
    if (control.empty()) {
        const std::string spline_name = node.param_string("spline", "path");
        auto it = context.splines.find(spline_name);
        if (it == context.splines.end()) {
            if (error != nullptr) {
 *error = "spline sampler: no control points and no named spline";
            }
            return false;
        }
        control = it->second;
    }
    if (control.size() < 2) {
        if (error != nullptr) {
 *error = "spline sampler: at least two control points are required";
        }
        return false;
    }
    const f32 spacing = max_value(0.01f, node.param_float("spacing", 4.0f));
    const bool align = node.param_bool("align", true) && context.align_to_normal;
    const Vec3 offset = node.param_vec3("offset", Vec3{0.0f, 0.0f, 0.0f});
    const bool guard_on = sprout_finite_guard_enabled();

    f64 total_length = 0.0;
    if (guard_on) {
 // Accumulate in f64 over finite segments only; a non-finite control
 // point cannot poison the budget estimate or the emitted positions.
        for (usize index = 1; index < control.size(); ++index) {
            const Vec3& start = control[index - 1];
            const Vec3& end = control[index];
            if (!guard_finite(start) || !guard_finite(end)) {
                note_sprout_non_finite_excluded();
                continue;
            }
 // Keep the legacy f32 segment length for finite control points so
 // the guarded path emits byte-identical samples; only non-finite
 // segments are excluded or clamped.
            const f32 segment_length = length(end - start);
            if (!std::isfinite(segment_length)) {
                note_sprout_non_finite_excluded();
                continue;
            }
            total_length += static_cast<f64>(segment_length);
            if (!std::isfinite(total_length)) {
                note_sprout_non_finite_excluded();
                total_length = kGuardU64Ceiling;
                break;
            }
        }
    } else {
        for (usize index = 1; index < control.size(); ++index) {
            total_length += static_cast<f64>(length(control[index] - control[index - 1]));
        }
    }
    u64 count = 0;
    if (guard_on) {
        if (!guard_finite(spacing) || !guard_finite(offset) ||
            !guard_finite_count(std::floor(total_length / spacing) + 1.0, count)) {
            note_sprout_non_finite_excluded();
            count = 0;
        }
    } else {
        count = static_cast<u64>(std::floor(total_length / spacing)) + 1;
    }
    if (!ensure_point_budget(context, count, error)) {
        return false;
    }
    if (guard_on) {
        note_sprout_peak_bytes(guard_point_bytes(count, 2u));
    }

 // Keep the legacy f32 accumulation for finite segments; parity with the
 // unguarded path depends on the exact travelled value.
    f32 travelled = 0.0f;
    u64 attempts = 0;
    const u64 attempt_cap = guard_on ? guard_probe_cap(count) : 0u;
    bool capped = false;
    for (usize index = 1; index < control.size() && !capped; ++index) {
        const Vec3 start = control[index - 1];
        const Vec3 end = control[index];
        const Vec3 delta = end - start;
        const f32 segment_length = length(delta);
        if (guard_on && (!guard_finite(start) || !guard_finite(end) || !guard_finite(delta) ||
                         !guard_finite(segment_length) || !guard_finite_normal(delta))) {
            note_sprout_non_finite_excluded();
            continue;
        }
        if (segment_length <= kEpsilon) {
            continue;
        }
        const Vec3 tangent = normalize(delta);
        f32 local = 0.0f;
        while (local <= segment_length && !capped) {
            if (guard_on && ++attempts > attempt_cap) {
                note_sprout_loop_capped();
                capped = true;
                break;
            }
            const f32 t = local / segment_length;
            const Vec3 position = start + delta * t + offset;
            const f64 distance = static_cast<f64>(travelled) + static_cast<f64>(local);
            if (guard_on && (!guard_finite(position) || !guard_finite(distance) ||
                             !guard_finite(static_cast<f32>(distance)))) {
                note_sprout_non_finite_excluded();
                local += spacing;
                continue;
            }
            if (in_cell(context, position)) {
                Point point;
                point.position = position;
                u64 distance_key = static_cast<u64>(distance * 1000.0);
                if (guard_on) {
                    distance_key = guard_u64_from_f64(distance * 1000.0);
                }
                point.seed = stream_seed(context.seed, node.id, 3, 0, 0, distance_key) & 0xffffffffu;
                if (align) {
                    point.rotation = align_up_to(Vec3{tangent.x, 0.3f, tangent.z});
                }
                out.points.push_back(point);
                out.set_attribute("distance", out.points.size() - 1, static_cast<f32>(distance));
                out.set_attribute("slope", out.points.size() - 1, 1.0f);
            }
            local += spacing;
        }
        travelled += segment_length;
        if (guard_on && !std::isfinite(travelled)) {
            note_sprout_non_finite_excluded();
            travelled = 0.0f;
        }
    }
    out.validate_attributes(0.0f);
    return true;
}

bool sample_grid(const Node& node, ExecutionContext& context, PointCloud& out,
                 std::string* error) {
    const Vec3 low = node.param_vec3("bounds_min", Vec3{-512.0f, 0.0f, -512.0f});
    const Vec3 high = node.param_vec3("bounds_max", Vec3{512.0f, 0.0f, 512.0f});
    const f32 spacing = max_value(0.01f, node.param_float("spacing", 8.0f));
    const f32 jitter = clamp(node.param_float("jitter", 0.5f), 0.0f, 1.0f);
    const f32 density = clamp(node.param_float("density", 1.0f), 0.0f, 1.0f);
    const std::string surface_name = node.param_string("height_surface", "");
    const Surface* surface = nullptr;
    if (!surface_name.empty() &&
        !lookup_surface(context, surface_name, surface, error, "grid sampler")) {
        return false;
    }
    const bool guard_on = sprout_finite_guard_enabled();
    if (guard_on && (!guard_finite(low) || !guard_finite(high) || !guard_finite(spacing) ||
                     !guard_finite(jitter) || !guard_finite(density))) {
        note_sprout_non_finite_excluded();
        return true;
    }

    AABB domain = AABB::from_min_max(low, high);
    if (surface != nullptr && surface->bounds.is_valid()) {
        domain = surface->bounds;
    }
    AABB limit = domain;
    if (context.cell_bounds.has_value()) {
        limit.min.x = max_value(limit.min.x, context.cell_bounds->min.x);
        limit.min.z = max_value(limit.min.z, context.cell_bounds->min.z);
        limit.max.x = min_value(limit.max.x, context.cell_bounds->max.x);
        limit.max.z = min_value(limit.max.z, context.cell_bounds->max.z);
    }
    GridRange range;
    if (guard_on) {
        if (!guard_finite(domain) || !guard_finite(limit)) {
            note_sprout_non_finite_excluded();
        }
        range = guard_grid_range(domain, limit, spacing);
    } else {
        range = grid_range(domain, limit, spacing);
    }
    const u64 candidate_count = guard_on ? guard_grid_count(range) : range.count();
    if (!ensure_point_budget(context, candidate_count, error)) {
        return false;
    }
    if (guard_on) {
        const u64 columns = surface != nullptr ? 2u : 0u;
        note_sprout_peak_bytes(guard_point_bytes(candidate_count, columns));
    }
    u64 attempts = 0;
    const u64 attempt_cap = guard_on ? guard_probe_cap(candidate_count) : 0u;
    bool capped = false;
    for (i32 iz = range.iz0; iz <= range.iz1 && !capped; ++iz) {
        for (i32 ix = range.ix0; ix <= range.ix1; ++ix) {
            if (guard_on && ++attempts > attempt_cap) {
                note_sprout_loop_capped();
                capped = true;
                break;
            }
            Rng rng(stream_seed(context.seed, node.id, 4, ix, iz, 0x47524944ull));
            const f32 x = domain.min.x +
                          (static_cast<f32>(ix) + 0.5f + (rng.next_f32() - 0.5f) * jitter) * spacing;
            const f32 z = domain.min.z +
                          (static_cast<f32>(iz) + 0.5f + (rng.next_f32() - 0.5f) * jitter) * spacing;
            if (guard_on && (!guard_finite(x) || !guard_finite(z) || !guard_finite(low.y))) {
                note_sprout_non_finite_excluded();
                continue;
            }
            if (!in_box(Vec3{x, low.y, z}, domain.min, domain.max) || !in_cell(context, Vec3{x, 0.0f, z})) {
                continue;
            }
            if (density < 1.0f && rng.next_f32() >= density) {
                continue;
            }
            f32 y = low.y;
            Vec3 normal = Vec3::unit_y();
            if (surface != nullptr && !surface_height(*surface, x, z, y, &normal)) {
                continue;
            }
            if (guard_on && (!guard_finite(y) || !guard_finite_normal(normal))) {
                note_sprout_non_finite_excluded();
                continue;
            }
            Point point;
            point.position = Vec3{x, y, z};
            point.seed = rng.next_u32();
            point.rotation = context.align_to_normal ? align_up_to(normal) : Quat::identity();
            out.points.push_back(point);
            out.set_attribute("slope", out.points.size() - 1, normal.y);
            out.set_attribute("height", out.points.size() - 1, y);
        }
    }
    out.validate_attributes(0.0f);
    return true;
}

std::vector<Point> filter_points(const PointCloud& input, const std::vector<bool>& keep) {
    std::vector<Point> result;
    for (usize index = 0; index < input.points.size(); ++index) {
        if (index < keep.size() && keep[index]) {
            result.push_back(input.points[index]);
        }
    }
    return result;
}

void copy_attributes_for_keep(const PointCloud& input, PointCloud& out,
                              const std::vector<bool>& keep) {
    for (const auto& [name, column] : input.attributes) {
        std::vector<f32>& target = out.ensure_attribute(name, 0.0f);
        target.clear();
        target.reserve(out.points.size());
        for (usize index = 0; index < keep.size() && index < column.size(); ++index) {
            if (keep[index]) {
                target.push_back(column[index]);
            }
        }
        target.resize(out.points.size(), 0.0f);
    }
}

u64 cell_key(i32 x, i32 y, i32 z) {
    return (static_cast<u64>(static_cast<u32>(x)) << 42u) ^
           (static_cast<u64>(static_cast<u32>(y)) << 21u) ^
           static_cast<u32>(z);
}

bool poisson_disk(const Node& node, ExecutionContext& context, const PointCloud& input,
                  PointCloud& out, std::string* error) {
    f32 min_distance = max_value(0.001f, node.param_float("min_distance", 3.0f));
    f32 cell_size = min_distance;
    const bool sort_by_seed = node.param_bool("randomize", true);
    const bool guard_on = sprout_finite_guard_enabled();
    if (guard_on) {
 // The legacy node ignores context; under the gate `max_points` is the
 // clamped NumSamples analogue and is enforced BEFORE any allocation.
        if (!guard_finite(min_distance) || cell_size <= 0.0f) {
            note_sprout_non_finite_excluded();
            min_distance = 0.001f;
            cell_size = min_distance;
        }
        if (input.points.size() > static_cast<usize>(context.max_points)) {
            note_sprout_rejected_before_allocate();
            if (error != nullptr) {
 *error = "poisson disk: input exceeds the point budget before allocation";
            }
            return false;
        }
        note_sprout_peak_bytes(
            guard_point_bytes(input.points.size(), input.attributes.size() + 1u));
    }
    const f32 min_squared = min_distance * min_distance;

    std::vector<usize> order(input.points.size());
    std::iota(order.begin(), order.end(), 0);
    if (sort_by_seed) {
        std::stable_sort(order.begin(), order.end(), [&](usize a, usize b) {
            return input.points[a].seed < input.points[b].seed;
        });
    }
    std::unordered_map<u64, std::vector<usize>> cells;
    std::vector<bool> keep(input.points.size(), false);
    std::vector<usize> accepted;
    const i32 reach = 2;
    if (guard_on) {
        u64 probes = 0;
        const u64 probe_cap = guard_probe_cap(input.points.size());
 // Once the cap fires, the rest of the candidates are accepted directly
 // without probing; the counter records one cap episode, not every skip.
        bool cap_reached = false;
        for (usize source : order) {
            const Vec3& position = input.points[source].position;
 // Finite and safe i32 cell-key range BEFORE the floor/cast: a NaN
 // coordinate would otherwise slip past the distance comparison.
            if (!guard_finite(position) || !guard_cell_coord(position.x, cell_size) ||
                !guard_cell_coord(position.y, cell_size) ||
                !guard_cell_coord(position.z, cell_size)) {
                note_sprout_non_finite_excluded();
                continue;
            }
            const i32 cx = static_cast<i32>(std::floor(static_cast<f64>(position.x) / cell_size));
            const i32 cy = static_cast<i32>(std::floor(static_cast<f64>(position.y) / cell_size));
            const i32 cz = static_cast<i32>(std::floor(static_cast<f64>(position.z) / cell_size));
            bool conflict = false;
            for (i32 dz = -reach; dz <= reach && !conflict && !cap_reached; ++dz) {
                for (i32 dy = -reach; dy <= reach && !conflict && !cap_reached; ++dy) {
                    for (i32 dx = -reach; dx <= reach && !conflict && !cap_reached; ++dx) {
                        if (++probes > probe_cap) {
                            note_sprout_loop_capped();
                            cap_reached = true; // switch to bounded direct acceptance
                            break;
                        }
                        const i32 nx = guard_cell_index(static_cast<i64>(cx) + dx);
                        const i32 ny = guard_cell_index(static_cast<i64>(cy) + dy);
                        const i32 nz = guard_cell_index(static_cast<i64>(cz) + dz);
                        const auto it = cells.find(cell_key(nx, ny, nz));
                        if (it == cells.end()) {
                            continue;
                        }
                        for (usize other : it->second) {
                            if (++probes > probe_cap) {
                                note_sprout_loop_capped();
                                cap_reached = true;
                                break;
                            }
                            const Vec3 delta = input.points[other].position - position;
                            if (!guard_finite(delta)) {
                                note_sprout_non_finite_excluded();
                                continue;
                            }
                            const f64 squared = static_cast<f64>(delta.x) * delta.x +
                                                static_cast<f64>(delta.y) * delta.y +
                                                static_cast<f64>(delta.z) * delta.z;
                            if (squared < static_cast<f64>(min_squared)) {
                                conflict = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (!conflict) {
                keep[source] = true;
                accepted.push_back(source);
                cells[cell_key(cx, cy, cz)].push_back(source);
            }
        }
    } else {
        for (usize source : order) {
            const Vec3& position = input.points[source].position;
            const i32 cx = static_cast<i32>(std::floor(position.x / cell_size));
            const i32 cy = static_cast<i32>(std::floor(position.y / cell_size));
            const i32 cz = static_cast<i32>(std::floor(position.z / cell_size));
            bool conflict = false;
            for (i32 dz = -reach; dz <= reach && !conflict; ++dz) {
                for (i32 dy = -reach; dy <= reach && !conflict; ++dy) {
                    for (i32 dx = -reach; dx <= reach && !conflict; ++dx) {
                        const auto it = cells.find(cell_key(cx + dx, cy + dy, cz + dz));
                        if (it == cells.end()) {
                            continue;
                        }
                        for (usize other : it->second) {
                            if (length_squared(input.points[other].position - position) < min_squared) {
                                conflict = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (!conflict) {
                keep[source] = true;
                accepted.push_back(source);
                cells[cell_key(cx, cy, cz)].push_back(source);
            }
        }
    }
    std::sort(accepted.begin(), accepted.end());
    out.points.clear();
    out.points.reserve(accepted.size());
    for (usize index : accepted) {
        out.points.push_back(input.points[index]);
    }
    std::vector<bool> sorted_keep(input.points.size(), false);
    for (usize index : accepted) {
        sorted_keep[index] = true;
    }
    copy_attributes_for_keep(input, out, sorted_keep);
    if (out.points.size() > context.max_points) {
        if (error != nullptr) {
 *error = "poisson disk exceeded the point budget";
        }
        return false;
    }
    return true;
}

bool density_filter(const Node& node, const PointCloud& input, PointCloud& out,
                    std::string* error) {
    (void)error;
    const f32 lower = node.param_float("lower", 0.0f);
    const f32 upper = node.param_float("upper", 1.0f);
    const f32 low = min_value(lower, upper);
    const f32 high = max_value(lower, upper);
    const bool invert = node.param_bool("invert", false);
    const bool normalize = node.param_bool("normalize", false) && !invert;
    const f32 alpha = (high > low + kEpsilon) ? 1.0f / (high - low) : 0.0f;
    std::vector<bool> keep(input.points.size(), false);
    for (usize index = 0; index < input.points.size(); ++index) {
        const f32 density = input.points[index].density;
        const bool inside = density >= low && density <= high;
        keep[index] = invert ? !inside : inside;
    }
    out.points = filter_points(input, keep);
    copy_attributes_for_keep(input, out, keep);
    if (normalize) {
        for (Point& point : out.points) {
            const f32 value = clamp(point.density, low, high);
            point.density = clamp((value - low) * alpha, 0.0f, 1.0f);
        }
    }
    return true;
}

bool attribute_select(const Node& node, const PointCloud& input, PointCloud& out,
                      std::string* error) {
    (void)error;
    const std::string attribute = node.param_string("attribute", "$density");
    const f32 low = min_value(node.param_float("min", 0.0f), node.param_float("max", 1.0f));
    const f32 high = max_value(node.param_float("min", 0.0f), node.param_float("max", 1.0f));
    const bool invert = node.param_bool("invert", false);
    const bool keep_zero = node.param_bool("keep_zero_density", false);
    std::vector<bool> keep(input.points.size(), false);
    for (usize index = 0; index < input.points.size(); ++index) {
        if (!keep_zero && input.points[index].density <= 0.0f) {
            continue;
        }
        const f32 value = input.attribute_or(attribute, index, 0.0f);
        const bool inside = value >= low && value <= high;
        keep[index] = invert ? !inside : inside;
    }
    out.points = filter_points(input, keep);
    copy_attributes_for_keep(input, out, keep);
    return true;
}

bool attribute_math(const Node& node, const PointCloud& input, PointCloud& out,
                    std::string* error) {
    (void)error;
    const std::string attribute_a = node.param_string("attribute_a", "$density");
    const std::string attribute_b = node.param_string("attribute_b", "");
    const f32 constant_a = node.param_float("constant_a", 0.0f);
    const f32 constant_b = node.param_float("constant_b", 0.0f);
    const std::string output = node.param_string("output", "$density");
    const i32 operation = node.param_int("operation", 2); // 0 add, 1 sub, 2 mul, 3 min, 4 max, 5 pow
    const f32 clamp_low = node.param_float("clamp_min", 0.0f);
    const f32 clamp_high = node.param_float("clamp_max", 1.0f);

    out = input;
    std::vector<f32>& column = out.ensure_attribute(output == "$density" ? "$density_tmp" : output,
                                                    0.0f);
    column.resize(out.points.size(), 0.0f);
    for (usize index = 0; index < out.points.size(); ++index) {
        const f32 a = attribute_a.empty() ? constant_a
                                          : out.attribute_or(attribute_a, index, constant_a);
        const f32 b = attribute_b.empty() ? constant_b
                                          : out.attribute_or(attribute_b, index, constant_b);
        f32 value = a;
        switch (operation) {
        case 0: value = a + b; break;
        case 1: value = a - b; break;
        case 2: value = a * b; break;
        case 3: value = min_value(a, b); break;
        case 4: value = max_value(a, b); break;
        case 5: value = std::pow(max_value(a, 0.0f), b); break;
        default: break;
        }
        value = clamp(value, clamp_low, clamp_high);
        if (output == "$density") {
            out.points[index].density = value;
        } else {
            column[index] = value;
        }
    }
    out.attributes.erase("$density_tmp");
    return true;
}

bool bounds_filter(const Node& node, const PointCloud& input, PointCloud& out,
                   std::string* error) {
    (void)error;
    const Vec3 low = node.param_vec3("bounds_min", Vec3{-512.0f, -100.0f, -512.0f});
    const Vec3 high = node.param_vec3("bounds_max", Vec3{512.0f, 500.0f, 512.0f});
    const bool inside_mode = node.param_bool("inside", true);
    const f32 max_extent = node.param_float("max_extent", 0.0f);
    std::vector<bool> keep(input.points.size(), false);
    for (usize index = 0; index < input.points.size(); ++index) {
        const Point& point = input.points[index];
        const bool inside = in_box(point.position, low, high);
        bool keep_point = inside_mode ? inside : !inside;
        if (max_extent > 0.0f) {
            const AABB bounds = input.point_bounds(point);
            const Vec3 size = bounds.size();
            keep_point = keep_point && size.x <= max_extent && size.z <= max_extent;
        }
        keep[index] = keep_point;
    }
    out.points = filter_points(input, keep);
    copy_attributes_for_keep(input, out, keep);
    return true;
}

bool self_prune(const Node& node, const PointCloud& input, PointCloud& out, std::string* error) {
    const bool large_to_small = node.param_int("mode", 0) == 0;
    const f32 overlap = max_value(0.0f, node.param_float("overlap", 0.0f));
    const f32 cell_size = max_value(0.1f, node.param_float("cell_size", 4.0f));
    std::vector<usize> order(input.points.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](usize a, usize b) {
        const Vec3 size_a = input.point_bounds(input.points[a]).size();
        const Vec3 size_b = input.point_bounds(input.points[b]).size();
        const f32 volume_a = size_a.x * size_a.y * size_a.z;
        const f32 volume_b = size_b.x * size_b.y * size_b.z;
        if (std::fabs(volume_a - volume_b) > kEpsilon) {
            return large_to_small ? volume_a > volume_b : volume_a < volume_b;
        }
        return input.points[a].seed < input.points[b].seed;
    });

    std::unordered_map<u64, std::vector<usize>> cells;
    std::vector<bool> kept(input.points.size(), false);
    const i32 reach = 3;
    for (usize source : order) {
        const AABB bounds = input.point_bounds(input.points[source]);
        const Vec3 center = bounds.center();
        const i32 cx = static_cast<i32>(std::floor(center.x / cell_size));
        const i32 cy = static_cast<i32>(std::floor(center.y / cell_size));
        const i32 cz = static_cast<i32>(std::floor(center.z / cell_size));
        bool conflict = false;
        for (i32 dz = -reach; dz <= reach && !conflict; ++dz) {
            for (i32 dy = -reach; dy <= reach && !conflict; ++dy) {
                for (i32 dx = -reach; dx <= reach && !conflict; ++dx) {
                    const auto it = cells.find(cell_key(cx + dx, cy + dy, cz + dz));
                    if (it == cells.end()) {
                        continue;
                    }
                    for (usize other : it->second) {
                        AABB other_bounds = input.point_bounds(input.points[other]);
                        if (overlap > 0.0f) {
                            other_bounds.min = other_bounds.min + other_bounds.size() * (overlap * 0.5f);
                            other_bounds.max = other_bounds.max - other_bounds.size() * (overlap * 0.5f);
                        }
                        if (bounds.intersects(other_bounds)) {
                            conflict = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!conflict) {
            kept[source] = true;
            cells[cell_key(cx, cy, cz)].push_back(source);
        }
    }
    out.points = filter_points(input, kept);
    copy_attributes_for_keep(input, out, kept);
    if (out.points.size() > input.points.size()) {
        if (error != nullptr) {
 *error = "self pruning produced more points than its input";
        }
        return false;
    }
    return true;
}

bool transform_jitter(const Node& node, ExecutionContext& context, PointCloud& cloud) {
    const Vec3 offset_min = node.param_vec3("offset_min", Vec3{0.0f, 0.0f, 0.0f});
    const Vec3 offset_max = node.param_vec3("offset_max", offset_min);
    const Vec3 rotation_min = node.param_vec3("rotation_min", Vec3{0.0f, 0.0f, 0.0f});
    const Vec3 rotation_max = node.param_vec3("rotation_max", rotation_min);
    const f32 scale_min = node.param_float("scale_min", 1.0f);
    const f32 scale_max = node.param_float("scale_max", scale_min);
    const bool uniform = node.param_bool("uniform_scale", true);
    const bool recompute_seed = node.param_bool("recompute_seed", true);
    for (usize index = 0; index < cloud.points.size(); ++index) {
        Rng rng(stream_seed(context.seed, node.id, 5, static_cast<i32>(index), 0, 0x4A495454ull));
        Point& point = cloud.points[index];
        const Vec3 offset{rng.range(offset_min.x, offset_max.x),
                          rng.range(offset_min.y, offset_max.y),
                          rng.range(offset_min.z, offset_max.z)};
        point.position = point.position + offset;
        const Quat spin = Quat::from_euler(rng.range(rotation_min.x, rotation_max.x),
                                           rng.range(rotation_min.y, rotation_max.y),
                                           rng.range(rotation_min.z, rotation_max.z));
        point.rotation = (spin * point.rotation).normalized();
        if (uniform) {
            const f32 scale = rng.range(scale_min, scale_max);
            point.scale = Vec3{scale, scale, scale};
        } else {
            point.scale = Vec3{rng.range(scale_min, scale_max), rng.range(scale_min, scale_max),
                               rng.range(scale_min, scale_max)};
        }
        if (recompute_seed) {
            point.seed = point.seed ^ rng.next_u32();
        }
    }
    return true;
}

bool spawn_instances(const Node& node, const PointCloud& input, InstanceSet& out,
                     bool foliage, u32 max_instances, std::string* error) {
    (void)error;
    const u32 mesh = static_cast<u32>(node.param_int("mesh", 0));
    const u32 material = static_cast<u32>(node.param_int("material", 0));
    const u32 variant_count = max_value<u32>(1u, static_cast<u32>(node.param_int("variant_count", 1)));
    const Vec4 color = node.param_vec4("color", Vec4{0.42f, 0.62f, 0.30f, 1.0f});
    const f32 max_distance = max_value(1.0f, node.param_float("max_distance", 250.0f));
    const f32 wind = node.param_float("wind", foliage ? 0.16f : 0.0f);
    const usize target = std::min<usize>(input.points.size(), max_instances);
    out.reserve(target);
    for (usize index = 0; index < target; ++index) {
 // Even stride keeps spatial coverage when the instance budget trims a
 // dense point stream.
        const usize source = input.points.empty() ? 0 : (index * input.points.size()) / target;
        const Point& point = input.points[source];
        const u32 point_mesh = mesh + (foliage ? (point.seed % variant_count) : 0u);
 // The shared point-to-instance boundary,
 // ) refuses a point whose rotation is not a rotation.
        if (!project_instance(point, point_mesh, material, out)) {
            continue;
        }
        Instance& instance = out.instances.back();
        if (foliage) {
            const f32 height = std::fabs(point.position.y);
            const f32 shade = 0.72f + 0.28f * (1.0f - clamp(height / 40.0f, 0.0f, 1.0f));
            instance.color = Vec4{color.x * shade, color.y * shade, color.z * shade, 1.0f};
            instance.params = Vec4{max_distance * 0.72f, max_distance, wind, 0.0f};
        } else {
            instance.color = color;
            instance.params = Vec4{max_distance * 0.8f, max_distance, 0.0f, 0.0f};
        }
    }
    return true;
}

bool run_subgraph(const Node& node, ExecutionContext& context, const std::vector<NodeValue>& inputs,
                  NodeValue& out, std::string* error) {    if (context.subgraph_depth >= kMaxSubgraphDepth) {
        if (error != nullptr) {
 *error = "subgraph depth limit reached";
        }
        return false;
    }
    const std::string name = node.param_string("graph", "");
    auto it = context.subgraphs.find(name);
    if (it == context.subgraphs.end() || it->second == nullptr) {
        if (error != nullptr) {
 *error = "subgraph '" + name + "' was not provided by the host";
        }
        return false;
    }
    ExecutionContext nested = context;
    nested.seed = combine_seed(context.seed, node.id, 0x53554247ull);
    nested.subgraph_depth = context.subgraph_depth + 1;
    GraphExecutor executor(nested);
    ExecutionResult result = executor.execute(*it->second);
    if (!result.ok) {
        if (error != nullptr) {
 *error = result.error;
        }
        return false;
    }
    (void)inputs;
    out = std::move(result.value);
    return true;
}

f32 lattice(u64 seed, i32 x, i32 z) {
    const u64 key = combine_seed(seed, static_cast<u64>(static_cast<u32>(x)) |
                                           (static_cast<u64>(static_cast<u32>(z)) << 32u));
    return static_cast<f32>(key & 0xffffu) / 65535.0f;
}

f32 value_noise(u64 seed, f32 x, f32 z) {
    const i32 x0 = static_cast<i32>(std::floor(x));
    const i32 z0 = static_cast<i32>(std::floor(z));
    const f32 fx = x - static_cast<f32>(x0);
    const f32 fz = z - static_cast<f32>(z0);
    const f32 sx = fx * fx * (3.0f - 2.0f * fx);
    const f32 sz = fz * fz * (3.0f - 2.0f * fz);
    const f32 a = lattice(seed, x0, z0);
    const f32 b = lattice(seed, x0 + 1, z0);
    const f32 c = lattice(seed, x0, z0 + 1);
    const f32 d = lattice(seed, x0 + 1, z0 + 1);
    return lerp(lerp(a, b, sx), lerp(c, d, sx), sz);
}

f32 demo_height(u64 seed, f32 scale, f32 x, f32 z) {
    f32 value = 0.0f;
    f32 amplitude = 1.0f;
    f32 frequency = 1.0f / 180.0f;
    f32 total = 0.0f;
    for (u32 octave = 0; octave < 5; ++octave) {
        value += value_noise(combine_seed(seed, octave, 0x4E4F4953ull), x * frequency,
                             z * frequency) *
                 amplitude;
        total += amplitude;
        amplitude *= 0.5f;
        frequency *= 2.07f;
    }
    return (value / total - 0.5f) * scale;
}

} // namespace

Surface make_demo_terrain_surface(f32 size, u64 seed, f32 height_scale) {
    Surface surface;
    surface.name = "terrain";
    const f32 half = size * 0.5f;
    surface.bounds = AABB::from_min_max(Vec3{-half, -height_scale * 2.0f, -half},
                                        Vec3{half, height_scale * 2.0f, half});
    surface.height_at = [seed, height_scale](f32 x, f32 z) {
        return demo_height(seed, height_scale, x, z);
    };
    surface.normal_at = [seed, height_scale](f32 x, f32 z) {
        constexpr f32 step = 0.75f;
        const f32 left = demo_height(seed, height_scale, x - step, z);
        const f32 right = demo_height(seed, height_scale, x + step, z);
        const f32 down = demo_height(seed, height_scale, x, z - step);
        const f32 up = demo_height(seed, height_scale, x, z + step);
        return normalize(Vec3{-(right - left) / (2.0f * step), 1.0f,
                              -(up - down) / (2.0f * step)});
    };
    return surface;
}


f32 grass_cut_strength(f32 gap, f32 max_gap, f32 fade_start) {

 // a hard cut at max_gap. The same fallback covers non-finite or inverted
 // fade starts (and a non-finite max_gap).
    f32 inner = std::isfinite(max_gap) ? max_gap : 0.0f;
    f32 outer = fade_start;
    if (!std::isfinite(outer) || outer <= inner) {
        outer = 0.0f;
    }
    if (outer <= 0.0f) {
        return gap <= inner ? 1.0f : 0.0f;
    }
    if (gap <= inner) {
        return 1.0f;
    }
    if (gap >= outer) {
        return 0.0f;
    }
    return (outer - gap) / (outer - inner);
}

bool grass_outline_visible(const std::vector<Vec3>& points) {
    if (points.size() < 3) {
        return true;
    }
    const usize count = points.size();
    f32 winding = 0.0f;
    for (usize i = 0; i < count; ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[(i + 1) % count];
        const Vec3& c = points[(i + 2) % count];
        const f32 first_x = b.x - a.x;
        const f32 first_z = b.z - a.z;
        const f32 second_x = c.x - b.x;
        const f32 second_z = c.z - b.z;
        const f32 cross = first_x * second_z - first_z * second_x;
        if (std::fabs(cross) < kEpsilon) {
            continue;
        }
        if (winding == 0.0f) {
            winding = cross;
        } else if ((cross > 0.0f) != (winding > 0.0f)) {
            return false; // concave: cannot partially cut
        }
    }
    return true;
}

std::vector<Vec3> grass_scale_outline(const std::vector<Vec3>& points, f32 strength) {
    std::vector<Vec3> scaled;
    if (points.empty()) {
        return scaled;
    }
    Vec3 center{0.0f, 0.0f, 0.0f};
    for (const Vec3& point : points) {
        center += point;
    }
    center = center / static_cast<f32>(points.size());
    scaled.reserve(points.size());
    for (const Vec3& point : points) {
        scaled.push_back(center + (point - center) * strength);
    }
    return scaled;
}

u64 grass_exclusion_key(const std::vector<Vec3>& points, f32 min_z, f32 max_gap,
                        f32 fade_start) {
    const auto bits = [](f32 value) -> u64 {
        u32 raw = 0;
        std::memcpy(&raw, &value, sizeof(raw));
        return static_cast<u64>(raw);
    };
    u64 key = mix64(0x47524153ull); // "GRAS"
    for (const Vec3& point : points) {
        key = combine_seed(key, bits(point.x), bits(point.y), bits(point.z));
    }
    key = combine_seed(key, bits(min_z), bits(max_gap), bits(fade_start));
    return key;
}

bool surface_contains(const Surface& surface, f32 x, f32 z) {
    if (!surface.bounds.is_valid()) {
        return false;
    }
    if (x < surface.bounds.min.x || x > surface.bounds.max.x || z < surface.bounds.min.z ||
        z > surface.bounds.max.z) {
        return false;
    }
    if (surface.height_at) {
        return true;
    }
    f32 height = 0.0f;
    return triangle_height(surface, x, z, height, nullptr);
}

bool surface_height(const Surface& surface, f32 x, f32 z, f32& height, Vec3* normal) {
    if (surface.height_at) {
        height = surface.height_at(x, z);
        if (normal != nullptr) {
            if (surface.normal_at) {
 *normal = surface.normal_at(x, z);
            } else {
                const f32 step = 0.5f;
                const f32 left = surface.height_at(x - step, z);
                const f32 right = surface.height_at(x + step, z);
                const f32 down = surface.height_at(x, z - step);
                const f32 up = surface.height_at(x, z + step);
 *normal = normalize(Vec3{-(right - left) / (2.0f * step), 1.0f,
                                         -(up - down) / (2.0f * step)});
            }
        }
        return true;
    }
    if (surface.normal_at && normal != nullptr) {
 *normal = surface.normal_at(x, z);
    }
    return triangle_height(surface, x, z, height, normal);
}

f32 surface_slope(const Surface& surface, f32 x, f32 z) {
    Vec3 normal = Vec3::unit_y();
    f32 height = 0.0f;
    if (!surface_height(surface, x, z, height, &normal)) {
        return 0.0f;
    }
    return normal.y;
}

bool execute_node(const Graph& graph, const Node& node, const std::vector<NodeValue>& inputs,
                  ExecutionContext& context, NodeValue& out, std::string* error) {
    const auto input_cloud = [&](usize slot) -> PointCloud {
        if (slot >= inputs.size()) {
            return {};
        }
        if (const PointCloud* points = value_points(inputs[slot])) {
            return *points;
        }
        return {};
    };

    switch (node.kind) {
    case NodeKind::SurfaceSampler: {
        PointCloud cloud;
        if (!sample_surface(node, context, cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::VolumeSampler: {
        PointCloud cloud;
        if (!sample_volume(node, context, cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::SplineSampler: {
        PointCloud cloud;
        if (!sample_spline(node, context, cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::GridSampler: {
        PointCloud cloud;
        if (!sample_grid(node, context, cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::PoissonDisk: {
        PointCloud cloud;
        if (!poisson_disk(node, context, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::DensityFilter: {
        PointCloud cloud;
        if (!density_filter(node, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::AttributeSelect: {
        PointCloud cloud;
        if (!attribute_select(node, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::AttributeMath: {
        PointCloud cloud;
        if (!attribute_math(node, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::BoundsFilter: {
        PointCloud cloud;
        if (!bounds_filter(node, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::SelfPrune: {
        PointCloud cloud;
        if (!self_prune(node, input_cloud(0), cloud, error)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::TransformJitter: {
        PointCloud cloud = input_cloud(0);
        if (!transform_jitter(node, context, cloud)) {
            return false;
        }
        out = std::move(cloud);
        return true;
    }
    case NodeKind::StaticMeshSpawner: {
        InstanceSet instances;
        if (!spawn_instances(node, input_cloud(0), instances, false, context.max_instances,
                             error)) {
            return false;
        }
        out = std::move(instances);
        return true;
    }
    case NodeKind::FoliageSpawner: {
        InstanceSet instances;
        if (!spawn_instances(node, input_cloud(0), instances, true, context.max_instances,
                             error)) {
            return false;
        }
        out = std::move(instances);
        return true;
    }
    case NodeKind::Subgraph: {
        return run_subgraph(node, context, inputs, out, error);
    }
    }
    (void)graph;
    if (error != nullptr) {
 *error = "unknown node kind";
    }
    return false;
}

const std::vector<NodeInfo>& node_infos() {
    static const std::vector<NodeInfo> infos = {
        NodeInfo{NodeKind::SurfaceSampler, "surface_sampler", "Surface Sampler", "Sampler", 1,
                 {{"surface", Param::Type::String, Param::make_string("terrain"),
                   "Named CPU surface from the execution context"},
                  {"spacing", Param::Type::Float, Param::make_float(8.0f), "Grid spacing in metres"},
                  {"jitter", Param::Type::Float, Param::make_float(0.6f), "Jitter within the grid cell"},
                  {"density", Param::Type::Float, Param::make_float(1.0f), "Emission probability"},
                  {"point_extent", Param::Type::Float, Param::make_float(0.5f), "Local half extent"},
                  {"align", Param::Type::Bool, Param::make_bool(true), "Align to the surface normal"},
                  {"write_attributes", Param::Type::Bool, Param::make_bool(true),
                   "Write height/slope/splat attributes"},
 // Opt-in moving-exclusion clearance mask (default off).
                   {"exclusion_enabled", Param::Type::Bool, Param::make_bool(false),
                    "Apply the moving grass exclusion clearance mask"},
                   {"exclusion_outline", Param::Type::Vec3List, Param::make_vec3_list({}),
                    "Exclusion footprint polygon in XZ"},
                   {"exclusion_min_z", Param::Type::Float, Param::make_float(0.0f),
                    "Exclusion bottom height for height fading"},
                   {"exclusion_max_gap", Param::Type::Float, Param::make_float(0.0f),
                    "Gap within which the exclusion cuts fully"},
                   {"exclusion_fade_start", Param::Type::Float, Param::make_float(0.0f),
                    "Gap at which the exclusion cut fades out (0 = hard cut)"}}},
        NodeInfo{NodeKind::VolumeSampler, "volume_sampler", "Volume Sampler", "Sampler", 0,
                 {{"bounds_min", Param::Type::Vec3, Param::make_vec3(Vec3{-100.0f, 0.0f, -100.0f}), ""},
                  {"bounds_max", Param::Type::Vec3, Param::make_vec3(Vec3{100.0f, 40.0f, 100.0f}), ""},
                  {"spacing", Param::Type::Float, Param::make_float(8.0f), ""},
                  {"jitter", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"density", Param::Type::Float, Param::make_float(1.0f), ""}}},
        NodeInfo{NodeKind::SplineSampler, "spline_sampler", "Spline Sampler", "Sampler", 0,
                 {{"spline", Param::Type::String, Param::make_string("path"), "Named spline fallback"},
                  {"points", Param::Type::Vec3List, Param::make_vec3_list({}), "Inline control points"},
                  {"spacing", Param::Type::Float, Param::make_float(4.0f), ""},
                  {"offset", Param::Type::Vec3, Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f}), ""},
                  {"align", Param::Type::Bool, Param::make_bool(true), ""}}},
        NodeInfo{NodeKind::GridSampler, "grid_sampler", "Grid Sampler", "Sampler", 0,
                 {{"bounds_min", Param::Type::Vec3, Param::make_vec3(Vec3{-512.0f, 0.0f, -512.0f}), ""},
                  {"bounds_max", Param::Type::Vec3, Param::make_vec3(Vec3{512.0f, 0.0f, 512.0f}), ""},
                  {"spacing", Param::Type::Float, Param::make_float(8.0f), ""},
                  {"jitter", Param::Type::Float, Param::make_float(0.5f), ""},
                  {"density", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"height_surface", Param::Type::String, Param::make_string(""), "Optional surface name"}}},
        NodeInfo{NodeKind::PoissonDisk, "poisson_disk", "Poisson Disk", "Filter", 1,
                 {{"min_distance", Param::Type::Float, Param::make_float(3.0f), "Minimum point distance"},
                  {"randomize", Param::Type::Bool, Param::make_bool(true), "Seed-order acceptance"}}},
        NodeInfo{NodeKind::DensityFilter, "density_filter", "Density Filter", "Filter", 1,
                 {{"lower", Param::Type::Float, Param::make_float(0.0f), ""},
                  {"upper", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"invert", Param::Type::Bool, Param::make_bool(false), ""},
                  {"normalize", Param::Type::Bool, Param::make_bool(false), ""}}},
        NodeInfo{NodeKind::AttributeSelect, "attribute_select", "Attribute Select", "Filter", 1,
                 {{"attribute", Param::Type::String, Param::make_string("$density"), ""},
                  {"min", Param::Type::Float, Param::make_float(0.0f), ""},
                  {"max", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"invert", Param::Type::Bool, Param::make_bool(false), ""},
                  {"keep_zero_density", Param::Type::Bool, Param::make_bool(false), ""}}},
        NodeInfo{NodeKind::AttributeMath, "attribute_math", "Attribute Math", "Attribute", 1,
                 {{"attribute_a", Param::Type::String, Param::make_string("$density"), ""},
                  {"attribute_b", Param::Type::String, Param::make_string(""), ""},
                  {"constant_a", Param::Type::Float, Param::make_float(0.0f), ""},
                  {"constant_b", Param::Type::Float, Param::make_float(0.0f), ""},
                  {"operation", Param::Type::Int, Param::make_int(2), "0 add, 1 sub, 2 mul, 3 min, 4 max, 5 pow"},
                  {"output", Param::Type::String, Param::make_string("$density"), ""},
                  {"clamp_min", Param::Type::Float, Param::make_float(0.0f), ""},
                  {"clamp_max", Param::Type::Float, Param::make_float(1.0f), ""}}},
        NodeInfo{NodeKind::BoundsFilter, "bounds_filter", "Bounds Filter", "Filter", 1,
                 {{"bounds_min", Param::Type::Vec3, Param::make_vec3(Vec3{-512.0f, -100.0f, -512.0f}), ""},
                  {"bounds_max", Param::Type::Vec3, Param::make_vec3(Vec3{512.0f, 500.0f, 512.0f}), ""},
                  {"inside", Param::Type::Bool, Param::make_bool(true), ""},
                  {"max_extent", Param::Type::Float, Param::make_float(0.0f), ""}}},
        NodeInfo{NodeKind::SelfPrune, "self_prune", "Self Prune", "Filter", 1,
                 {{"mode", Param::Type::Int, Param::make_int(0), "0 large-to-small, 1 small-to-large"},
                  {"overlap", Param::Type::Float, Param::make_float(0.0f), "Shrink overlap by this fraction"},
                  {"cell_size", Param::Type::Float, Param::make_float(4.0f), ""}}},
        NodeInfo{NodeKind::TransformJitter, "transform_jitter", "Transform Jitter", "Transform", 1,
                 {{"offset_min", Param::Type::Vec3, Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f}), ""},
                  {"offset_max", Param::Type::Vec3, Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f}), ""},
                  {"rotation_min", Param::Type::Vec3, Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f}), ""},
                  {"rotation_max", Param::Type::Vec3, Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f}), ""},
                  {"scale_min", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"scale_max", Param::Type::Float, Param::make_float(1.0f), ""},
                  {"uniform_scale", Param::Type::Bool, Param::make_bool(true), ""},
                  {"recompute_seed", Param::Type::Bool, Param::make_bool(true), ""}}},
        NodeInfo{NodeKind::StaticMeshSpawner, "static_mesh_spawner", "Static Mesh Spawner", "Spawn", 1,
                 {{"mesh", Param::Type::Int, Param::make_int(0), "Opaque host mesh id"},
                  {"material", Param::Type::Int, Param::make_int(0), "Opaque host material id"},
                  {"color", Param::Type::Vec4, Param::make_vec4(Vec4{0.7f, 0.7f, 0.7f, 1.0f}), ""},
                  {"max_distance", Param::Type::Float, Param::make_float(250.0f), ""}}},
        NodeInfo{NodeKind::FoliageSpawner, "foliage_spawner", "Foliage Spawner", "Spawn", 1,
                 {{"mesh", Param::Type::Int, Param::make_int(0), ""},
                  {"material", Param::Type::Int, Param::make_int(0), ""},
                  {"variant_count", Param::Type::Int, Param::make_int(1), ""},
                  {"color", Param::Type::Vec4, Param::make_vec4(Vec4{0.32f, 0.58f, 0.26f, 1.0f}), ""},
                  {"max_distance", Param::Type::Float, Param::make_float(420.0f), ""},
                  {"wind", Param::Type::Float, Param::make_float(0.16f), ""}}},
        NodeInfo{NodeKind::Subgraph, "subgraph", "Subgraph", "Graph", 1,
                 {{"graph", Param::Type::String, Param::make_string(""), "Named subgraph from the host"}}},
    };
    return infos;
}

const NodeInfo* node_info(NodeKind kind) {
    for (const NodeInfo& info : node_infos()) {
        if (info.kind == kind) {
            return &info;
        }
    }
    return nullptr;
}

const NodeInfo* node_info(std::string_view id) {
    for (const NodeInfo& info : node_infos()) {
        if (id == info.id) {
            return &info;
        }
    }
    return nullptr;
}

NodeKind node_kind_from_id(std::string_view id, bool* found) {
    if (const NodeInfo* info = node_info(id)) {
        if (found != nullptr) {
 *found = true;
        }
        return info->kind;
    }
    if (found != nullptr) {
 *found = false;
    }
    return NodeKind::GridSampler;
}

std::string_view node_id(NodeKind kind) {
    if (const NodeInfo* info = node_info(kind)) {
        return info->id;
    }
    return "grid_sampler";
}

std::map<std::string, Param> default_params(NodeKind kind) {
    std::map<std::string, Param> params;
    if (const NodeInfo* info = node_info(kind)) {
        for (const ParamInfo& param : info->params) {
            params.emplace(param.name, param.default_value);
        }
    }
    return params;
}

} // namespace whale::sprout
