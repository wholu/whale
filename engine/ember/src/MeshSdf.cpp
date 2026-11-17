#include "whale/ember/MeshSdf.h"

#include "whale/asset/CookedMesh.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace whale::ember {
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

[[nodiscard]] u64 hash_mix(u64 hash, u64 value) noexcept {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

[[nodiscard]] bool finite_vec3(const Vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// ---------------------------------------------------------------------------
// derived volume/grid (opt-in, pure)
// ---------------------------------------------------------------------------

// (BuildSignedDistanceField), Whale has no brick atlas, no indirection
// dimensions and no cvars, so: `resolution` replaces BrickSize*IndirectionDims,
// `voxel_density`/`resolution_scale` replace r.DistanceFields.*, and the
// volume-space normalization becomes an exposed local_to_volume_scale.

[[nodiscard]] u32 max_grid_blocks(const MeshSdfGridParams& params) noexcept {
    const u32 maximum = params.max_resolution == 0u ? kMeshSdfMaxResolution : params.max_resolution;
    const bool scaled_up = std::isfinite(params.resolution_scale) && params.resolution_scale > 1.0f;
    const u32 blocks = scaled_up ? maximum : maximum / 2u;
    return blocks == 0u ? 1u : blocks;
}

// desired = extent * density * scale per axis, rounded, clamped to [1, blocks].
[[nodiscard]] u32 derive_dimension(f32 extent, const MeshSdfGridParams& params) noexcept {
    f32 density = std::isfinite(params.voxel_density) ? params.voxel_density : 0.0f;
    f32 scale = std::isfinite(params.resolution_scale) ? params.resolution_scale : 0.0f;
    if (density < 0.0f) {
        density = 0.0f;
    }
    if (scale < 0.0f) {
        scale = 0.0f;
    }
    if (!(extent > 0.0f) || density == 0.0f || scale == 0.0f) {
        return 1u;
    }
    const f32 desired = extent * density * scale;
    if (!std::isfinite(desired) || desired < 1.0f) {
        return 1u;
    }
    const u32 blocks = max_grid_blocks(params);
    const f64 rounded = std::floor(static_cast<f64>(desired) + 0.5);
    return static_cast<u32>(std::clamp<f64>(rounded, 1.0, static_cast<f64>(blocks)));
}

// Vec3 has no subscript operator, so the per-axis loops below address components
// through these two helpers.
[[nodiscard]] f32 axis_at(const Vec3& value, u32 axis) noexcept {
    switch (axis) {
    case 0u: return value.x;
    case 1u: return value.y;
    default: return value.z;
    }
}

[[nodiscard]] f32& axis_ref(Vec3& value, u32 axis) noexcept {
    switch (axis) {
    case 0u: return value.x;
    case 1u: return value.y;
    default: return value.z;
    }
}

// the reference's object-space texel size: size / max(dims - 2*voxels, 1). The count is the
// grid minus the excluded border on both sides, so the result is one texel and
// expanding the box by it adds exactly one border voxel per side. The max()
// keeps a 1- or 2-voxel grid finite.
[[nodiscard]] Vec3 border_texel_size(const Vec3& size, const u32 dims[3], f32 voxels) noexcept {
    const f32 excluded = 2.0f * voxels;
    Vec3 texel{};
    const u32 axis[3] = {dims[0], dims[1], dims[2]};
    for (u32 index = 0; index < 3u; ++index) {
        const f32 count = static_cast<f32>(axis[index]) - excluded;
        const f32 clamped_count = count > 1.0f ? count : 1.0f;
        const f32 value = axis_at(size, index) / clamped_count;
        axis_ref(texel, index) = std::isfinite(value) && value > 0.0f ? value : 0.0f;
    }
    return texel;
}


// Closest distance from `point` to triangle (a, b, c). This is the standard
// region-based closest-point test; it returns the exact Euclidean distance.
[[nodiscard]] f32 point_triangle_distance(const Vec3& point, const Vec3& a, const Vec3& b,
                                          const Vec3& c) noexcept {
    const Vec3 ab = b - a;
    const Vec3 ac = c - a;
    const Vec3 ap = point - a;
    const f32 d1 = dot(ab, ap);
    const f32 d2 = dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        return length(ap);
    }

    const Vec3 bp = point - b;
    const f32 d3 = dot(ab, bp);
    const f32 d4 = dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) {
        return length(bp);
    }

    const f32 vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const f32 denominator = d1 - d3;
        if (std::fabs(denominator) <= 1.0e-20f) {
            return length(ap);
        }
        const f32 v = d1 / denominator;
        return length(point - (a + ab * v));
    }

    const Vec3 cp = point - c;
    const f32 d5 = dot(ab, cp);
    const f32 d6 = dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) {
        return length(cp);
    }

    const f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const f32 denominator = d2 - d6;
        if (std::fabs(denominator) <= 1.0e-20f) {
            return length(ap);
        }
        const f32 w = d2 / denominator;
        return length(point - (a + ac * w));
    }

    const f32 va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const f32 denominator = (d4 - d3) + (d5 - d6);
        if (std::fabs(denominator) <= 1.0e-20f) {
            return length(bp);
        }
        const f32 w = (d4 - d3) / denominator;
        return length(point - (b + (c - b) * w));
    }

    const f32 denominator = va + vb + vc;
    if (std::fabs(denominator) <= 1.0e-20f) {
 // Degenerate triangle: collapse to the closest edge midpoint.
        return std::min({length(ap), length(bp), length(cp)});
    }
    const f32 inverse = 1.0f / denominator;
    const f32 v = vb * inverse;
    const f32 w = vc * inverse;
    return length(point - (a + ab * v + ac * w));
}

// Signed solid angle of the triangle seen from `point`, in steradians. The sum
// over a closed, outward-oriented mesh is +/-4*pi inside and ~0 outside.
[[nodiscard]] f64 triangle_solid_angle(const Vec3& point, const Vec3& a, const Vec3& b,
                                       const Vec3& c) noexcept {
    const f64 ax = static_cast<f64>(a.x) - static_cast<f64>(point.x);
    const f64 ay = static_cast<f64>(a.y) - static_cast<f64>(point.y);
    const f64 az = static_cast<f64>(a.z) - static_cast<f64>(point.z);
    const f64 bx = static_cast<f64>(b.x) - static_cast<f64>(point.x);
    const f64 by = static_cast<f64>(b.y) - static_cast<f64>(point.y);
    const f64 bz = static_cast<f64>(b.z) - static_cast<f64>(point.z);
    const f64 cx = static_cast<f64>(c.x) - static_cast<f64>(point.x);
    const f64 cy = static_cast<f64>(c.y) - static_cast<f64>(point.y);
    const f64 cz = static_cast<f64>(c.z) - static_cast<f64>(point.z);

    const f64 la = std::sqrt(ax * ax + ay * ay + az * az);
    const f64 lb = std::sqrt(bx * bx + by * by + bz * bz);
    const f64 lc = std::sqrt(cx * cx + cy * cy + cz * cz);
    if (!(la > 0.0) || !(lb > 0.0) || !(lc > 0.0)) {
        return 0.0;
    }

    const f64 numerator =
        ax * (by * cz - bz * cy) + ay * (bz * cx - bx * cz) + az * (bx * cy - by * cx);
    const f64 denominator = la * lb * lc + (ax * bx + ay * by + az * bz) * lc +
                            (bx * cx + by * cy + bz * cz) * la +
                            (cx * ax + cy * ay + cz * az) * lb;
    return 2.0 * std::atan2(numerator, denominator);
}

[[nodiscard]] bool finite_mat4(const Mat4& matrix) noexcept {
    for (f32 value : matrix.m) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool invertible_mat4(const Mat4& matrix) noexcept {
    const auto at = [&matrix](u32 row, u32 column) {
        return static_cast<f64>(matrix.m[column * 4u + row]);
    };
    const auto det3 = [&at](u32 r0, u32 r1, u32 r2, u32 c0, u32 c1, u32 c2) {
        return at(r0, c0) * (at(r1, c1) * at(r2, c2) - at(r1, c2) * at(r2, c1)) -
               at(r0, c1) * (at(r1, c0) * at(r2, c2) - at(r1, c2) * at(r2, c0)) +
               at(r0, c2) * (at(r1, c0) * at(r2, c1) - at(r1, c1) * at(r2, c0));
    };
    const f64 determinant = at(0u, 0u) * det3(1u, 2u, 3u, 1u, 2u, 3u) -
                            at(0u, 1u) * det3(1u, 2u, 3u, 0u, 2u, 3u) +
                            at(0u, 2u) * det3(1u, 2u, 3u, 0u, 1u, 3u) -
                            at(0u, 3u) * det3(1u, 2u, 3u, 0u, 1u, 2u);
    return std::isfinite(determinant) && std::fabs(determinant) > 1.0e-12;
}

} // namespace

bool derive_mesh_sdf_grid(const Vec3& mesh_bounds_min, const Vec3& mesh_bounds_max,
                           const MeshSdfGridParams& params, MeshSdfGrid& out) noexcept {
    out = MeshSdfGrid{};
    if (!finite_vec3(mesh_bounds_min) || !finite_vec3(mesh_bounds_max)) {
        return false;
    }

 // Rule 1: every axis extent is raised to the floor, so a flat sheet still
 // produces a usable grid instead of a degenerate voxel size.
    Vec3 bounds_min = Vec3{std::min(mesh_bounds_min.x, mesh_bounds_max.x),
                           std::min(mesh_bounds_min.y, mesh_bounds_max.y),
                           std::min(mesh_bounds_min.z, mesh_bounds_max.z)};
    Vec3 bounds_max = Vec3{std::max(mesh_bounds_min.x, mesh_bounds_max.x),
                           std::max(mesh_bounds_min.y, mesh_bounds_max.y),
                           std::max(mesh_bounds_max.z, mesh_bounds_max.z)};
    const Vec3 centre = (bounds_min + bounds_max) * 0.5f;
    Vec3 extent = (bounds_max - bounds_min) * 0.5f;
    bool clamped = false;
    for (u32 axis = 0; axis < 3u; ++axis) {
        if (!(axis_at(extent, axis) >= kMeshSdfMinGridExtent)) {
            axis_ref(extent, axis) = kMeshSdfMinGridExtent;
            clamped = true;
        }
    }
    bounds_min = centre - extent;
    bounds_max = centre + extent;
    Vec3 size = bounds_max - bounds_min;

 // Rule 2: dimensions from the clamped box.
    u32 dims[3] = {derive_dimension(size.x, params), derive_dimension(size.y, params),
                   derive_dimension(size.z, params)};

 // Rule 3: a mostly two-sided mesh expands by one central-difference texel
 // computed from THOSE dimensions, before the border expansion. the reference applies
 // this only to two-sided meshes because it adds real tracing cost.
    bool two_sided_expanded = false;
    if (params.mostly_two_sided) {
        const Vec3 texel = border_texel_size(size, dims, kMeshSdfTwoSidedExpandVoxels);
        for (u32 axis = 0; axis < 3u; ++axis) {
            axis_ref(bounds_min, axis) -= axis_at(texel, axis);
            axis_ref(bounds_max, axis) += axis_at(texel, axis);
        }
        size = bounds_max - bounds_min;
        two_sided_expanded = true;
    }

 // Rule 4: one border voxel from the final dimensions, so bilinear gradient
 // reconstruction has a full voxel border on every side.
    const u32 border = params.border_voxels == 0u ? 1u : params.border_voxels;
    const Vec3 texel = border_texel_size(size, dims, static_cast<f32>(border));
    for (u32 axis = 0; axis < 3u; ++axis) {
        axis_ref(bounds_min, axis) -= axis_at(texel, axis);
        axis_ref(bounds_max, axis) += axis_at(texel, axis);
    }
    size = bounds_max - bounds_min;

    const Vec3 voxel_size = Vec3{size.x / static_cast<f32>(dims[0]),
                                 size.y / static_cast<f32>(dims[1]),
                                 size.z / static_cast<f32>(dims[2])};
    if (!finite_vec3(voxel_size) || !(voxel_size.x > 0.0f) || !(voxel_size.y > 0.0f) ||
        !(voxel_size.z > 0.0f)) {
        return false;
    }

    const f32 largest = std::max(size.x, std::max(size.y, size.z));
    const f32 scale = largest > 0.0f && std::isfinite(largest) ? 1.0f / largest : 0.0f;

    out.bounds_min = bounds_min;
    out.bounds_max = bounds_max;
    out.voxel_size = voxel_size;
    out.dims[0] = dims[0];
    out.dims[1] = dims[1];
    out.dims[2] = dims[2];
    out.local_to_volume_scale = scale;
    out.max_distance = length(voxel_size) * 48.0f + 1.0f;
    out.two_sided_expanded = two_sided_expanded;
    out.bounds_clamped = clamped;
    return true;
}

// Shared build core. `out_error == nullptr` leaves the dense path untouched.
MeshSdfVolume build_mesh_sdf_impl(std::span<const Vec3> positions, std::span<const u32> indices,
                                  const MeshSdfParams& params, MeshSdfStatus* status,
                                  MeshSdfErrorField* out_error);

bool derive_mesh_sdf_volume_grid(std::span<const Vec3> positions, std::span<const u32> indices,
                                 const MeshSdfParams& params, MeshSdfVolume& out,
                                 MeshSdfStatus* status) noexcept {
    const auto finish = [status](MeshSdfStatus value) {
        if (status != nullptr) {
 *status = value;
        }
    };
    out = MeshSdfVolume{};

    if (params.resolution < 2u || params.resolution > kMeshSdfMaxResolution ||
        params.max_voxels == 0u || !std::isfinite(params.band_voxels) ||
        !(params.band_voxels > 0.0f) || !std::isfinite(params.padding) ||
        params.padding < 0.0f) {
        finish(MeshSdfStatus::InvalidResolution);
        return false;
    }

    const u64 voxel_count = static_cast<u64>(params.resolution) * params.resolution *
                            params.resolution;
    if (voxel_count > params.max_voxels || voxel_count > kMeshSdfMaxVoxels) {
        finish(MeshSdfStatus::TooManyVoxels);
        return false;
    }

    for (const Vec3& position : positions) {
        if (!finite_vec3(position)) {
            finish(MeshSdfStatus::NonFiniteInput);
            return false;
        }
    }

    Vec3 bounds_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                    std::numeric_limits<f32>::max()};
    Vec3 bounds_max{-std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                    -std::numeric_limits<f32>::max()};
    u32 triangle_count = 0u;
    for (usize offset = 0; offset + 2u < indices.size(); offset += 3u) {
        const u32 i0 = indices[offset];
        const u32 i1 = indices[offset + 1u];
        const u32 i2 = indices[offset + 2u];
        if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
            finish(MeshSdfStatus::InvalidIndex);
            return false;
        }
        const Vec3& a = positions[i0];
        const Vec3& b = positions[i1];
        const Vec3& c = positions[i2];
        if (length_squared(cross(b - a, c - a)) <= 1.0e-16f) {
            continue; // Degenerate triangle: no area, no distance or winding contribution.
        }
        ++triangle_count;
        bounds_min.x = std::min(bounds_min.x, std::min(a.x, std::min(b.x, c.x)));
        bounds_min.y = std::min(bounds_min.y, std::min(a.y, std::min(b.y, c.y)));
        bounds_min.z = std::min(bounds_min.z, std::min(a.z, std::min(b.z, c.z)));
        bounds_max.x = std::max(bounds_max.x, std::max(a.x, std::max(b.x, c.x)));
        bounds_max.y = std::max(bounds_max.y, std::max(a.y, std::max(b.y, c.y)));
        bounds_max.z = std::max(bounds_max.z, std::max(a.z, std::max(b.z, c.z)));
    }

    if (triangle_count == 0u) {
        finish(MeshSdfStatus::EmptyMesh);
        return false;
    }

    const Vec3 mesh_extent = bounds_max - bounds_min;
    const f32 largest_extent = std::max(mesh_extent.x, std::max(mesh_extent.y, mesh_extent.z));
    if (!(largest_extent > 0.0f) || !std::isfinite(largest_extent)) {
        finish(MeshSdfStatus::EmptyMesh);
        return false;
    }

    const f32 padding = largest_extent * params.padding + largest_extent * 1.0e-4f;
    const Vec3 mesh_center = (bounds_min + bounds_max) * 0.5f;
    const f32 half_side = largest_extent * 0.5f + padding;
    out.bounds_min = mesh_center - Vec3{half_side, half_side, half_side};
    out.bounds_max = mesh_center + Vec3{half_side, half_side, half_side};
    out.voxel_size = Vec3{2.0f * half_side / static_cast<f32>(params.resolution)};
    out.dims[0] = params.resolution;
    out.dims[1] = params.resolution;
    out.dims[2] = params.resolution;
    out.max_distance = params.band_voxels * out.voxel_size.x;
    finish(MeshSdfStatus::Ok);
    return true;
}

void refresh_mesh_sdf_volume_content_hash(MeshSdfVolume& volume) noexcept {
    u64 hash = kFnvOffset;
    hash = hash_mix(hash, volume.dims[0]);
    hash = hash_mix(hash, volume.dims[1]);
    hash = hash_mix(hash, volume.dims[2]);
    const auto mix_float = [&hash](f32 value) {
        hash = hash_mix(hash, static_cast<u64>(std::bit_cast<u32>(value)));
    };
    mix_float(volume.bounds_min.x);
    mix_float(volume.bounds_min.y);
    mix_float(volume.bounds_min.z);
    mix_float(volume.bounds_max.x);
    mix_float(volume.bounds_max.y);
    mix_float(volume.bounds_max.z);
    mix_float(volume.voxel_size.x);
    mix_float(volume.voxel_size.y);
    mix_float(volume.voxel_size.z);
    mix_float(volume.max_distance);
    for (f32 value : volume.data) {
        mix_float(value);
    }
    volume.content_hash = hash;
}

bool MeshSdfVolume::valid() const noexcept {
    const u64 expected =
        static_cast<u64>(dims[0]) * static_cast<u64>(dims[1]) * static_cast<u64>(dims[2]);
    return dims[0] > 0u && dims[1] > 0u && dims[2] > 0u && data.size() == expected &&
           voxel_size.x > 0.0f && voxel_size.y > 0.0f && voxel_size.z > 0.0f &&
           std::isfinite(max_distance) && max_distance > 0.0f;
}

usize MeshSdfVolume::voxel_count() const noexcept {
    return static_cast<usize>(dims[0]) * static_cast<usize>(dims[1]) *
           static_cast<usize>(dims[2]);
}

Vec3 MeshSdfVolume::bounds_center() const noexcept {
    return (bounds_min + bounds_max) * 0.5f;
}

bool MeshSdfErrorField::valid() const noexcept {
    const u64 expected =
        static_cast<u64>(dims[0]) * static_cast<u64>(dims[1]) * static_cast<u64>(dims[2]);
    return dims[0] > 0u && dims[1] > 0u && dims[2] > 0u && data.size() == expected &&
           std::isfinite(uniform_error) && uniform_error > 0.0f &&
           std::isfinite(max_distance) && max_distance > 0.0f;
}

usize MeshSdfErrorField::voxel_count() const noexcept {
    return static_cast<usize>(dims[0]) * static_cast<usize>(dims[1]) *
           static_cast<usize>(dims[2]);
}

f32 MeshSdfVolume::sample_local(const Vec3& point) const noexcept {
    if (!valid() || !finite_vec3(point)) {
        return max_distance > 0.0f ? max_distance : 0.0f;
    }
    if (point.x < bounds_min.x || point.y < bounds_min.y || point.z < bounds_min.z ||
        point.x > bounds_max.x || point.y > bounds_max.y || point.z > bounds_max.z) {
        return max_distance;
    }

    const f32 gx = (point.x - bounds_min.x) / voxel_size.x - 0.5f;
    const f32 gy = (point.y - bounds_min.y) / voxel_size.y - 0.5f;
    const f32 gz = (point.z - bounds_min.z) / voxel_size.z - 0.5f;
    const f32 max_x = static_cast<f32>(dims[0] - 1u);
    const f32 max_y = static_cast<f32>(dims[1] - 1u);
    const f32 max_z = static_cast<f32>(dims[2] - 1u);
    const f32 cx = std::clamp(gx, 0.0f, max_x);
    const f32 cy = std::clamp(gy, 0.0f, max_y);
    const f32 cz = std::clamp(gz, 0.0f, max_z);
    const u32 x0 = static_cast<u32>(std::floor(cx));
    const u32 y0 = static_cast<u32>(std::floor(cy));
    const u32 z0 = static_cast<u32>(std::floor(cz));
    const u32 x1 = std::min(x0 + 1u, dims[0] - 1u);
    const u32 y1 = std::min(y0 + 1u, dims[1] - 1u);
    const u32 z1 = std::min(z0 + 1u, dims[2] - 1u);
    const f32 fx = cx - static_cast<f32>(x0);
    const f32 fy = cy - static_cast<f32>(y0);
    const f32 fz = cz - static_cast<f32>(z0);

    const auto at = [this](u32 x, u32 y, u32 z) {
        const usize index = (static_cast<usize>(z) * dims[1] + y) * dims[0] + x;
        return data[index];
    };
    const f32 c000 = at(x0, y0, z0);
    const f32 c100 = at(x1, y0, z0);
    const f32 c010 = at(x0, y1, z0);
    const f32 c110 = at(x1, y1, z0);
    const f32 c001 = at(x0, y0, z1);
    const f32 c101 = at(x1, y0, z1);
    const f32 c011 = at(x0, y1, z1);
    const f32 c111 = at(x1, y1, z1);

    const f32 c00 = c000 + (c100 - c000) * fx;
    const f32 c10 = c010 + (c110 - c010) * fx;
    const f32 c01 = c001 + (c101 - c001) * fx;
    const f32 c11 = c011 + (c111 - c011) * fx;
    const f32 c0 = c00 + (c10 - c00) * fy;
    const f32 c1 = c01 + (c11 - c01) * fy;
    return c0 + (c1 - c0) * fz;
}

Vec3 MeshSdfVolume::gradient_local(const Vec3& point) const noexcept {
    if (!valid()) {
        return Vec3::zero();
    }
    const Vec3 h{std::max(voxel_size.x, 1.0e-6f), std::max(voxel_size.y, 1.0e-6f),
                 std::max(voxel_size.z, 1.0e-6f)};
    const f32 dx = sample_local(Vec3{point.x + h.x, point.y, point.z}) -
                   sample_local(Vec3{point.x - h.x, point.y, point.z});
    const f32 dy = sample_local(Vec3{point.x, point.y + h.y, point.z}) -
                   sample_local(Vec3{point.x, point.y - h.y, point.z});
    const f32 dz = sample_local(Vec3{point.x, point.y, point.z + h.z}) -
                   sample_local(Vec3{point.x, point.y, point.z - h.z});
    return Vec3{dx / (2.0f * h.x), dy / (2.0f * h.y), dz / (2.0f * h.z)};
}

MeshSdfVolume build_mesh_sdf(const asset::CookedMesh& mesh, const MeshSdfParams& params,
                             MeshSdfStatus* status) {
    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
    return build_mesh_sdf(positions, mesh.indices, params, status);
}

MeshSdfVolume build_mesh_sdf_impl(std::span<const Vec3> positions, std::span<const u32> indices,
                                  const MeshSdfParams& params, MeshSdfStatus* status,
                                  MeshSdfErrorField* out_error) {
    const auto finish = [status](MeshSdfStatus value) {
        if (status != nullptr) {
 *status = value;
        }
    };

    MeshSdfVolume volume;
 // The grid comes from the shared rule every producer uses, so a volume built on
 // the device lands on the same grid as one built here.
    if (!derive_mesh_sdf_volume_grid(positions, indices, params, volume, status)) {
        return volume;
    }
    const u64 voxel_count = static_cast<u64>(volume.dims[0]) * volume.dims[1] * volume.dims[2];
    volume.data.assign(static_cast<usize>(voxel_count), volume.max_distance);

 // Iterate in a fixed z/y/x order and accumulate in f64. No hash map or
 // parallel reduction participates, so the same input produces the same
 // bytes on every run.
    const f64 inside_threshold = 2.0 * 3.14159265358979323846;
    for (u32 z = 0; z < params.resolution; ++z) {
        for (u32 y = 0; y < params.resolution; ++y) {
            for (u32 x = 0; x < params.resolution; ++x) {
                const Vec3 sample{
                    volume.bounds_min.x + (static_cast<f32>(x) + 0.5f) * volume.voxel_size.x,
                    volume.bounds_min.y + (static_cast<f32>(y) + 0.5f) * volume.voxel_size.y,
                    volume.bounds_min.z + (static_cast<f32>(z) + 0.5f) * volume.voxel_size.z};

                f32 nearest = volume.max_distance;
                f64 winding = 0.0;
                for (usize offset = 0; offset + 2u < indices.size(); offset += 3u) {
                    const Vec3& a = positions[indices[offset]];
                    const Vec3& b = positions[indices[offset + 1u]];
                    const Vec3& c = positions[indices[offset + 2u]];
                    if (length_squared(cross(b - a, c - a)) <= 1.0e-16f) {
                        continue;
                    }
                    const f32 candidate = point_triangle_distance(sample, a, b, c);
                    if (candidate < nearest) {
                        nearest = candidate;
                    }
                    winding += triangle_solid_angle(sample, a, b, c);
                }
                const bool inside = std::fabs(winding) > inside_threshold;
                const usize index =
                    (static_cast<usize>(z) * params.resolution + y) * params.resolution + x;
                volume.data[index] = inside ? -nearest : nearest;
            }
        }
    }

    refresh_mesh_sdf_volume_content_hash(volume);

 // Opt-in conservative error field. Kept strictly behind `out_error` so the
 // dense build path above produces byte-identical data and content_hash.
 // from SparseNarrowBandMeshSDF's "distance + error" idea:
 // a uniform bound of half the cell diagonal is always safe because the
 // true surface, when it passes through a voxel cell, is at most half that
 // cell's diagonal away from the sampled centre. Adding the bound lets the
 // collision test treat "distance - error" as a lower bound on the true
 // distance everywhere inside the cell.
    if (out_error != nullptr) {
        const f32 half_diagonal = 0.5f * length(volume.voxel_size);
        if (!std::isfinite(half_diagonal) || !(half_diagonal > 0.0f) ||
            !finite_vec3(volume.voxel_size)) {
            finish(MeshSdfStatus::DegenerateGrid);
            return MeshSdfVolume{};
        }
        MeshSdfErrorField field;
        field.uniform_error = half_diagonal;
        field.max_distance = volume.max_distance;
        field.dims[0] = volume.dims[0];
        field.dims[1] = volume.dims[1];
        field.dims[2] = volume.dims[2];
        field.data.assign(static_cast<usize>(voxel_count), field.max_distance);
        for (usize index = 0; index < volume.data.size(); ++index) {
 // In-band voxels store the uniform bound; out-of-band voxels store
 // the same max-distance sentinel the dense volume uses.
            field.data[index] = volume.data[index] < volume.max_distance
                                    ? field.uniform_error
                                    : field.max_distance;
        }
 *out_error = std::move(field);
    }

    finish(MeshSdfStatus::Ok);
    return volume;
}

MeshSdfVolume build_mesh_sdf(std::span<const Vec3> positions, std::span<const u32> indices,
                             const MeshSdfParams& params, MeshSdfStatus* status) {
    return build_mesh_sdf_impl(positions, indices, params, status, nullptr);
}

MeshSdfVolume build_mesh_sdf_checked(std::span<const Vec3> positions,
                                     std::span<const u32> indices,
                                     const MeshSdfParams& params, MeshSdfErrorField* out_error,
                                     MeshSdfStatus* status) {
    return build_mesh_sdf_impl(positions, indices, params, status, out_error);
}

MeshSdfVolume build_mesh_sdf_checked(const asset::CookedMesh& mesh, const MeshSdfParams& params,
                                     MeshSdfErrorField* out_error, MeshSdfStatus* status) {
    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
    return build_mesh_sdf_impl(positions, mesh.indices, params, status, out_error);
}

MeshSdfConservativeSample sample_conservative(const MeshSdfVolume& volume,
                                              const MeshSdfErrorField& errors,
                                              const Vec3& local_pos) noexcept {
    const f32 sentinel = volume.max_distance > 0.0f ? volume.max_distance : 0.0f;
    if (!volume.valid() || !errors.valid() || !finite_vec3(local_pos)) {
        return {sentinel, sentinel};
    }
    const f32 raw = volume.sample_local(local_pos);
 // Out-of-band voxels (and points outside the padded bounds) return the
 // documented sentinel in both fields; subtracting the error there would
 // invent a collision at the narrow-band boundary.
    if (!(raw < volume.max_distance)) {
        return {sentinel, sentinel};
    }
    return {raw - errors.uniform_error, raw + errors.uniform_error};
}

f32 conservative_distance(const MeshSdfVolume& volume, const MeshSdfErrorField& errors,
                          const Vec3& local_pos) noexcept {
    return sample_conservative(volume, errors, local_pos).distance_minus_error;
}

const char* mesh_sdf_status_name(MeshSdfStatus status) noexcept {
    switch (status) {
    case MeshSdfStatus::Ok:
        return "ok";
    case MeshSdfStatus::EmptyMesh:
        return "empty-mesh";
    case MeshSdfStatus::TooManyVoxels:
        return "too-many-voxels";
    case MeshSdfStatus::NonFiniteInput:
        return "non-finite-input";
    case MeshSdfStatus::InvalidResolution:
        return "invalid-resolution";
    case MeshSdfStatus::InvalidIndex:
        return "invalid-index";
    case MeshSdfStatus::DegenerateGrid:
        return "degenerate-grid";
    }
    return "unknown";
}

namespace {

// Shared push-out response. The ONLY difference between modes is `distance_at`:
// the dense overload passes sample_local, the conservative overload passes
// conservative_distance (d - err). Everything below is the original dense body
// byte-for-byte, so leaving the opt-in off cannot change any result.
template <typename DistanceFn>
MeshSdfPush mesh_sdf_push_out_impl(const MeshSdfVolume& volume, const Mat4& local_to_world,
                                   const Vec3& world_position, const Vec3& world_velocity,
                                   f32 restitution, f32 friction, DistanceFn distance_at) noexcept {
    MeshSdfPush result;
    result.position = world_position;
    result.velocity = world_velocity;
    if (!volume.valid() || !finite_mat4(local_to_world) || !invertible_mat4(local_to_world)) {
        return result;
    }

    const Mat4 world_to_local = local_to_world.inverse();
    if (!finite_mat4(world_to_local)) {
        return result;
    }
    const Vec3 local = world_to_local.transform_point(world_position);
    const f32 distance = distance_at(local);
    if (!(distance < 0.0f)) {
        return result;
    }

    Vec3 gradient = volume.gradient_local(local);
    if (length_squared(gradient) <= 1.0e-12f) {
        gradient = local - volume.bounds_center();
        if (length_squared(gradient) <= 1.0e-12f) {
            gradient = Vec3::unit_y();
        }
    }
    const Vec3 local_normal = normalize(gradient);
    const Vec3 local_position = local + local_normal * (-distance);
    const Vec3 world_normal = normalize(local_to_world.transform_direction(local_normal));
    if (length_squared(world_normal) <= 1.0e-12f) {
        return result;
    }

    const f32 bounce = std::clamp(restitution, 0.0f, 1.0f);
    const f32 keep = 1.0f - std::clamp(friction, 0.0f, 1.0f);
    Vec3 velocity = world_velocity;
    const f32 normal_velocity = dot(velocity, world_normal);
    if (normal_velocity < 0.0f) {
        velocity -= world_normal * ((1.0f + bounce) * normal_velocity);
    }
    const Vec3 normal_part = world_normal * dot(velocity, world_normal);
    velocity = normal_part + (velocity - normal_part) * keep;

    result.hit = true;
    result.position = local_to_world.transform_point(local_position);
    result.velocity = velocity;
    result.normal = world_normal;
    return result;
}

} // namespace

MeshSdfPush mesh_sdf_push_out(const MeshSdfVolume& volume, const Mat4& local_to_world,
                              const Vec3& world_position, const Vec3& world_velocity,
                              f32 restitution, f32 friction) noexcept {
    return mesh_sdf_push_out_impl(
        volume, local_to_world, world_position, world_velocity, restitution, friction,
        [&volume](const Vec3& local) { return volume.sample_local(local); });
}

MeshSdfPush mesh_sdf_push_out(const MeshSdfVolume& volume, const MeshSdfErrorField& errors,
                              const Mat4& local_to_world, const Vec3& world_position,
                              const Vec3& world_velocity, f32 restitution, f32 friction) noexcept {
    return mesh_sdf_push_out_impl(
        volume, local_to_world, world_position, world_velocity, restitution, friction,
        [&volume, &errors](const Vec3& local) {
            return conservative_distance(volume, errors, local);
        });
}

// --- Opt-in flat sparse narrow-band field -----------------------------------

// Honest note: this is a FLAT SPARSE NARROW BAND (sorted sparse
// array), not an octree and not a copied implementation.

namespace {

constexpr f64 kNarrowInsideThreshold = 2.0 * 3.14159265358979323846;
// A cell with this many triangles within one cell radius is treated as a
// "dense" reference; the density inflation saturates here. This is a proxy for
// local triangle density (and hence how fast the nearest-triangle set can
// change across the cell), deliberately conservative.
constexpr f32 kNarrowDenseReference = 8.0f;

[[nodiscard]] bool narrow_bounds_finite(const MeshSdfNarrowBand& field) noexcept {
    return finite_vec3(field.bounds_min) && finite_vec3(field.bounds_max) &&
           finite_vec3(field.voxel_size) && field.voxel_size.x > 0.0f &&
           field.voxel_size.y > 0.0f && field.voxel_size.z > 0.0f;
}

// Index of the cell whose centre is bounds_min + (i + 0.5) * voxel_size. The
// cell spans [bounds_min + i*h, bounds_min + (i+1)*h).
[[nodiscard]] bool narrow_cell_index(const MeshSdfNarrowBand& field, const Vec3& point, u32& x,
                                     u32& y, u32& z) noexcept {
    if (!finite_vec3(point) || !narrow_bounds_finite(field)) {
        return false;
    }
    const auto axis = [](f32 value, f32 minimum, f32 size, u32 dimension) {
        const f32 relative = (value - minimum) / size;
        if (!std::isfinite(relative) || relative < 0.0f) {
            return dimension; // out of bounds -> sentinel
        }
        const f64 floored = std::floor(static_cast<f64>(relative));
        if (floored >= static_cast<f64>(dimension)) {
            return dimension; // out of bounds -> sentinel
        }
        return static_cast<u32>(floored);
    };
    x = axis(point.x, field.bounds_min.x, field.voxel_size.x, field.dims[0]);
    y = axis(point.y, field.bounds_min.y, field.voxel_size.y, field.dims[1]);
    z = axis(point.z, field.bounds_min.z, field.voxel_size.z, field.dims[2]);
    return x < field.dims[0] && y < field.dims[1] && z < field.dims[2];
}

[[nodiscard]] const MeshSdfNarrowVoxel* find_narrow_voxel(const MeshSdfNarrowBand& field, u32 x,
                                                         u32 y, u32 z) noexcept {
    const u64 key = mesh_sdf_narrow_voxel_key(x, y, z);
    const auto it = std::lower_bound(
        field.voxels.begin(), field.voxels.end(), key,
        [](const MeshSdfNarrowVoxel& voxel, u64 wanted) {
            return mesh_sdf_narrow_voxel_key(voxel.x, voxel.y, voxel.z) < wanted;
        });
    if (it != field.voxels.end() &&
        mesh_sdf_narrow_voxel_key(it->x, it->y, it->z) == key) {
        return &*it;
    }
    return nullptr;
}

struct NarrowTriangle {
    Vec3 a{};
    Vec3 b{};
    Vec3 c{};
    Vec3 normal{}; // unit outward normal from cross(b - a, c - a)
    Vec3 aabb_min{};
    Vec3 aabb_max{};
};

[[nodiscard]] f32 narrow_aabb_distance(const Vec3& point, const NarrowTriangle& triangle) noexcept {
    const f32 dx = std::max({triangle.aabb_min.x - point.x, 0.0f, point.x - triangle.aabb_max.x});
    const f32 dy = std::max({triangle.aabb_min.y - point.y, 0.0f, point.y - triangle.aabb_max.y});
    const f32 dz = std::max({triangle.aabb_min.z - point.z, 0.0f, point.z - triangle.aabb_max.z});
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Sparse gradient from the stored voxel distances. Neighbouring cells that are
// outside the band are skipped; a missing axis keeps its fallback component.
[[nodiscard]] Vec3 narrow_gradient(const MeshSdfNarrowBand& field, u32 x, u32 y, u32 z,
                                   const Vec3& fallback) noexcept {
    const u32 next[3][3] = {{1u, 0u, 0u}, {0u, 1u, 0u}, {0u, 0u, 1u}};
    const auto sample_axis = [&field, &next](u32 cx, u32 cy, u32 cz, u32 axis, f32& lower,
                                             f32& upper) {
        bool have_lower = false;
        bool have_upper = false;
        const bool can_down = (axis == 0u) ? (cx > 0u) : (axis == 1u) ? (cy > 0u) : (cz > 0u);
        if (can_down) {
            const MeshSdfNarrowVoxel* voxel =
                find_narrow_voxel(field, cx - next[axis][0], cy - next[axis][1],
                                  cz - next[axis][2]);
            if (voxel != nullptr) {
                lower = voxel->distance;
                have_lower = true;
            }
        }
        const bool can_up = (axis == 0u) ? (cx + 1u < field.dims[0])
                            : (axis == 1u) ? (cy + 1u < field.dims[1])
                                           : (cz + 1u < field.dims[2]);
        if (can_up) {
            const MeshSdfNarrowVoxel* voxel =
                find_narrow_voxel(field, cx + next[axis][0], cy + next[axis][1],
                                  cz + next[axis][2]);
            if (voxel != nullptr) {
                upper = voxel->distance;
                have_upper = true;
            }
        }
        return have_lower && have_upper;
    };

    Vec3 gradient = Vec3::zero();
    f32 lower = 0.0f;
    f32 upper = 0.0f;
    if (sample_axis(x, y, z, 0u, lower, upper)) {
        gradient.x = (upper - lower) * 0.5f / field.voxel_size.x;
    } else {
        gradient.x = fallback.x;
    }
    if (sample_axis(x, y, z, 1u, lower, upper)) {
        gradient.y = (upper - lower) * 0.5f / field.voxel_size.y;
    } else {
        gradient.y = fallback.y;
    }
    if (sample_axis(x, y, z, 2u, lower, upper)) {
        gradient.z = (upper - lower) * 0.5f / field.voxel_size.z;
    } else {
        gradient.z = fallback.z;
    }
    if (!finite_vec3(gradient) || length_squared(gradient) <= 1.0e-12f) {
        return fallback;
    }
    return gradient;
}

} // namespace

u64 mesh_sdf_narrow_voxel_key(u32 x, u32 y, u32 z) noexcept {
    return static_cast<u64>(x) | (static_cast<u64>(y) << 21) | (static_cast<u64>(z) << 42);
}

// Single definition of the band's deterministic hash. A producer that is not
// `build_mesh_sdf_narrow_band` (a GPU build, a deserializer, a fixture) calls
// this so `content_hash` is a function of the data rather than of its origin.
void refresh_mesh_sdf_narrow_content_hash(MeshSdfNarrowBand& band) noexcept {
    u64 hash = kFnvOffset;
    hash = hash_mix(hash, band.dims[0]);
    hash = hash_mix(hash, band.dims[1]);
    hash = hash_mix(hash, band.dims[2]);
    const auto mix_float = [&hash](f32 value) {
        hash = hash_mix(hash, static_cast<u64>(std::bit_cast<u32>(value)));
    };
    mix_float(band.bounds_min.x);
    mix_float(band.bounds_min.y);
    mix_float(band.bounds_min.z);
    mix_float(band.bounds_max.x);
    mix_float(band.bounds_max.y);
    mix_float(band.bounds_max.z);
    mix_float(band.voxel_size.x);
    mix_float(band.voxel_size.y);
    mix_float(band.voxel_size.z);
    mix_float(band.band_width);
    mix_float(band.base_error);
    for (const MeshSdfNarrowVoxel& voxel : band.voxels) {
        hash = hash_mix(hash, mesh_sdf_narrow_voxel_key(voxel.x, voxel.y, voxel.z));
        mix_float(voxel.distance);
        mix_float(voxel.error);
    }
    band.content_hash = hash;
}

bool MeshSdfNarrowBand::valid() const noexcept {
    return dims[0] > 0u && dims[1] > 0u && dims[2] > 0u && narrow_bounds_finite(*this) &&
           std::isfinite(bounds_min.x) && std::isfinite(bounds_min.y) &&
           std::isfinite(bounds_min.z) && std::isfinite(bounds_max.x) &&
           std::isfinite(bounds_max.y) && std::isfinite(bounds_max.z) &&
           std::isfinite(max_distance) && max_distance > 0.0f &&
           std::isfinite(base_error) && base_error > 0.0f &&
           std::isfinite(band_width) && band_width > 0.0f;
}

usize MeshSdfNarrowBand::allocated_voxel_count() const noexcept {
    return voxels.size();
}

u64 MeshSdfNarrowBand::memory_bytes() const noexcept {
    return static_cast<u64>(voxels.size()) * static_cast<u64>(sizeof(MeshSdfNarrowVoxel));
}

f32 MeshSdfNarrowBand::max_error() const noexcept {
    f32 largest = base_error;
    for (const MeshSdfNarrowVoxel& voxel : voxels) {
        largest = std::max(largest, voxel.error);
    }
    return largest;
}

MeshSdfNarrowBandStats MeshSdfNarrowBand::stats() const noexcept {
    MeshSdfNarrowBandStats result;
    result.allocated_voxels = static_cast<u64>(voxels.size());
    result.memory_bytes = memory_bytes();
    result.max_error = max_error();
    result.base_error = base_error;
    result.band_width = band_width;
    return result;
}

f32 MeshSdfNarrowBand::voxel_error(u32 x, u32 y, u32 z) const noexcept {
    if (!valid()) {
        return max_distance > 0.0f ? max_distance : 0.0f;
    }
    const MeshSdfNarrowVoxel* voxel = find_narrow_voxel(*this, x, y, z);
    return voxel != nullptr ? voxel->error : max_distance;
}

f32 MeshSdfNarrowBand::voxel_error_at(const Vec3& local_pos) const noexcept {
    u32 x = 0u;
    u32 y = 0u;
    u32 z = 0u;
    if (!narrow_cell_index(*this, local_pos, x, y, z)) {
        return max_distance > 0.0f ? max_distance : 0.0f;
    }
    return voxel_error(x, y, z);
}

bool derive_mesh_sdf_narrow_grid(std::span<const Vec3> positions, std::span<const u32> indices,
                                 const MeshSdfNarrowBandParams& params, MeshSdfNarrowGrid& out,
                                 MeshSdfStatus* status) noexcept {
    const auto finish = [status](MeshSdfStatus value) {
        if (status != nullptr) {
 *status = value;
        }
    };
    out = MeshSdfNarrowGrid{};

    if (params.resolution < 2u || params.resolution > kMeshSdfMaxResolution ||
        params.max_voxels == 0u || !std::isfinite(params.band_width) ||
        !(params.band_width > 0.0f) || !std::isfinite(params.padding) || params.padding < 0.0f) {
        finish(MeshSdfStatus::InvalidResolution);
        return false;
    }
    for (const Vec3& position : positions) {
        if (!finite_vec3(position)) {
            finish(MeshSdfStatus::NonFiniteInput);
            return false;
        }
    }

 // Mesh-space AABB over the non-degenerate triangles: a zero-area triangle is
 // skipped by every producer, so it contributes no bounds.
    Vec3 bounds_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                    std::numeric_limits<f32>::max()};
    Vec3 bounds_max{-std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                    -std::numeric_limits<f32>::max()};
    for (usize offset = 0u; offset + 2u < indices.size(); offset += 3u) {
        const u32 i0 = indices[offset];
        const u32 i1 = indices[offset + 1u];
        const u32 i2 = indices[offset + 2u];
        if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
            finish(MeshSdfStatus::InvalidIndex);
            return false;
        }
        const Vec3& a = positions[i0];
        const Vec3& b = positions[i1];
        const Vec3& c = positions[i2];
        if (length_squared(cross(b - a, c - a)) <= 1.0e-16f) {
            continue;
        }
        bounds_min.x = std::min(bounds_min.x, std::min(a.x, std::min(b.x, c.x)));
        bounds_min.y = std::min(bounds_min.y, std::min(a.y, std::min(b.y, c.y)));
        bounds_min.z = std::min(bounds_min.z, std::min(a.z, std::min(b.z, c.z)));
        bounds_max.x = std::max(bounds_max.x, std::max(a.x, std::max(b.x, c.x)));
        bounds_max.y = std::max(bounds_max.y, std::max(a.y, std::max(b.y, c.y)));
        bounds_max.z = std::max(bounds_max.z, std::max(a.z, std::max(b.z, c.z)));
    }
    const Vec3 mesh_extent = bounds_max - bounds_min;
    const f32 largest_extent = std::max(mesh_extent.x, std::max(mesh_extent.y, mesh_extent.z));
    if (!(largest_extent > 0.0f) || !std::isfinite(largest_extent)) {
        finish(MeshSdfStatus::EmptyMesh);
        return false;
    }

 // Opt-in derived grid (default OFF): the volume box, per-axis
 // dimensions and voxel size come from derive_mesh_sdf_grid instead of the
 // cube-around-the-largest-extent box and the explicit `resolution`.
    if (params.use_derived_grid) {
        MeshSdfGridParams grid_params;
        grid_params.max_resolution = kMeshSdfMaxResolution;
        MeshSdfGrid grid;
        if (!derive_mesh_sdf_grid(bounds_min, bounds_max, grid_params, grid)) {
            finish(MeshSdfStatus::DegenerateGrid);
            return false;
        }
        out.bounds_min = grid.bounds_min;
        out.bounds_max = grid.bounds_max;
        out.voxel_size = grid.voxel_size;
        out.dims[0] = grid.dims[0];
        out.dims[1] = grid.dims[1];
        out.dims[2] = grid.dims[2];
        out.use_derived_grid = true;
        const u64 total = static_cast<u64>(grid.dims[0]) * static_cast<u64>(grid.dims[1]) *
                          static_cast<u64>(grid.dims[2]);
        if (total > params.max_voxels) {
            finish(MeshSdfStatus::TooManyVoxels);
            return false;
        }
    } else {
        const f32 padding = largest_extent * params.padding + largest_extent * 1.0e-4f;
        const Vec3 mesh_center = (bounds_min + bounds_max) * 0.5f;
        const f32 half_side = largest_extent * 0.5f + padding;
        out.bounds_min = mesh_center - Vec3{half_side, half_side, half_side};
        out.bounds_max = mesh_center + Vec3{half_side, half_side, half_side};
        out.voxel_size = Vec3{2.0f * half_side / static_cast<f32>(params.resolution)};
        out.dims[0] = params.resolution;
        out.dims[1] = params.resolution;
        out.dims[2] = params.resolution;
    }

    const f32 cell_radius = 0.5f * length(out.voxel_size);
    if (!std::isfinite(cell_radius) || !(cell_radius > 0.0f)) {
        finish(MeshSdfStatus::DegenerateGrid);
        return false;
    }
    out.base_error = cell_radius;
    const f32 band_m = params.band_unit == MeshSdfBandUnit::Voxels ? params.band_width * out.voxel_size.x
                                                                  : params.band_width;
    if (!std::isfinite(band_m) || !(band_m > 0.0f)) {
        finish(MeshSdfStatus::InvalidResolution);
        return false;
    }
    out.band_width = band_m;
    out.max_distance = band_m + 8.0f * cell_radius + 1.0f;
    if (!std::isfinite(out.max_distance) || !(out.max_distance > 0.0f)) {
        finish(MeshSdfStatus::DegenerateGrid);
        return false;
    }
    finish(MeshSdfStatus::Ok);
    return true;
}

MeshSdfNarrowBand build_mesh_sdf_narrow_band(std::span<const Vec3> positions,
                                             std::span<const u32> indices,
                                             const MeshSdfNarrowBandParams& params,
                                             MeshSdfStatus* status) {
    const auto finish = [status](MeshSdfStatus value) {
        if (status != nullptr) {
 *status = value;
        }
    };
    MeshSdfNarrowBand field;

 // The volume is derived by the shared rule every producer uses, so a band
 // built on the device lands on the same grid as one built here.
    MeshSdfNarrowGrid grid;
    if (!derive_mesh_sdf_narrow_grid(positions, indices, params, grid, status)) {
        return field;
    }
    field.bounds_min = grid.bounds_min;
    field.bounds_max = grid.bounds_max;
    field.voxel_size = grid.voxel_size;
    field.dims[0] = grid.dims[0];
    field.dims[1] = grid.dims[1];
    field.dims[2] = grid.dims[2];
    field.base_error = grid.base_error;
    field.band_width = grid.band_width;
    field.max_distance = grid.max_distance;
    field.use_derived_grid = grid.use_derived_grid;

 // Collect the non-degenerate triangles. The bounds were already validated by
 // derive_mesh_sdf_narrow_grid with the same degeneracy rule, so this pass only
 // gathers per-triangle data.
    std::vector<NarrowTriangle> triangles;
    for (usize offset = 0u; offset + 2u < indices.size(); offset += 3u) {
        const u32 i0 = indices[offset];
        const u32 i1 = indices[offset + 1u];
        const u32 i2 = indices[offset + 2u];
        if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
            finish(MeshSdfStatus::InvalidIndex);
            return field;
        }
        const Vec3& a = positions[i0];
        const Vec3& b = positions[i1];
        const Vec3& c = positions[i2];
        const Vec3 cross_product = cross(b - a, c - a);
        if (length_squared(cross_product) <= 1.0e-16f) {
            continue;
        }
        NarrowTriangle triangle;
        triangle.a = a;
        triangle.b = b;
        triangle.c = c;
        triangle.normal = normalize(cross_product);
        triangle.aabb_min = Vec3{std::min(a.x, std::min(b.x, c.x)),
                                 std::min(a.y, std::min(b.y, c.y)),
                                 std::min(a.z, std::min(b.z, c.z))};
        triangle.aabb_max = Vec3{std::max(a.x, std::max(b.x, c.x)),
                                 std::max(a.y, std::max(b.y, c.y)),
                                 std::max(a.z, std::max(b.z, c.z))};
        triangles.push_back(triangle);
    }
    if (triangles.empty()) {
        finish(MeshSdfStatus::EmptyMesh);
        return field;
    }

    const f32 cell_radius = field.base_error;
    const f32 band_m = field.band_width;

 // Broad phase: visit only the voxels inside each triangle's AABB expanded
 // by (band + cell radius). The dense grid is never allocated or scanned.
    const f32 expand = band_m + cell_radius;
    std::vector<u64> candidates;
    const auto clamp_axis = [](f32 value, f32 minimum, f32 size, u32 dimension) {
        const f32 relative = (value - minimum) / size;
        const f64 floored = std::floor(static_cast<f64>(relative));
        if (!std::isfinite(floored) || floored < 0.0) {
            return 0u;
        }
        return static_cast<u32>(std::min<f64>(floored, static_cast<f64>(dimension - 1u)));
    };
    for (const NarrowTriangle& triangle : triangles) {
        const u32 x0 = clamp_axis(triangle.aabb_min.x - expand, field.bounds_min.x,
                                  field.voxel_size.x, field.dims[0]);
        const u32 x1 = clamp_axis(triangle.aabb_max.x + expand, field.bounds_min.x,
                                  field.voxel_size.x, field.dims[0]);
        const u32 y0 = clamp_axis(triangle.aabb_min.y - expand, field.bounds_min.y,
                                  field.voxel_size.y, field.dims[1]);
        const u32 y1 = clamp_axis(triangle.aabb_max.y + expand, field.bounds_min.y,
                                  field.voxel_size.y, field.dims[1]);
        const u32 z0 = clamp_axis(triangle.aabb_min.z - expand, field.bounds_min.z,
                                  field.voxel_size.z, field.dims[2]);
        const u32 z1 = clamp_axis(triangle.aabb_max.z + expand, field.bounds_min.z,
                                  field.voxel_size.z, field.dims[2]);
        for (u32 z = z0; z <= z1; ++z) {
            for (u32 y = y0; y <= y1; ++y) {
                for (u32 x = x0; x <= x1; ++x) {
                    candidates.push_back(mesh_sdf_narrow_voxel_key(x, y, z));
                }
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

 // Narrow phase: exact distance + winding for each candidate centre, looping
 // in a fixed order and accumulating winding in f64 for deterministic bytes.
    for (u64 key : candidates) {
        const u32 x = static_cast<u32>(key & 0x1FFFFFull);
        const u32 y = static_cast<u32>((key >> 21) & 0x1FFFFFull);
        const u32 z = static_cast<u32>((key >> 42) & 0x1FFFFFull);
        const Vec3 centre{field.bounds_min.x + (static_cast<f32>(x) + 0.5f) * field.voxel_size.x,
                          field.bounds_min.y + (static_cast<f32>(y) + 0.5f) * field.voxel_size.y,
                          field.bounds_min.z + (static_cast<f32>(z) + 0.5f) * field.voxel_size.z};

        f32 nearest = field.max_distance;
        Vec3 nearest_normal = Vec3::zero();
        f64 winding = 0.0;
        f32 nearby_triangles = 0.0f;
        for (const NarrowTriangle& triangle : triangles) {
            const f32 candidate = point_triangle_distance(centre, triangle.a, triangle.b,
                                                          triangle.c);
            if (candidate < nearest) {
                nearest = candidate;
                nearest_normal = triangle.normal;
            }
            winding += triangle_solid_angle(centre, triangle.a, triangle.b, triangle.c);
            if (narrow_aabb_distance(centre, triangle) <= cell_radius) {
                nearby_triangles += 1.0f;
            }
        }
 // Store only the band: the signed distance magnitude is within the
 // configured band_width of the surface.
        if (!(nearest <= band_m)) {
            continue;
        }
        const bool inside = std::fabs(winding) > kNarrowInsideThreshold;
        const f32 distance = inside ? -nearest : nearest;

 // Per-voxel bound: the half-diagonal Lipschitz base is already safe;
 // add a density-driven inflation (saturating at one more cell radius)
 // so the bound genuinely reflects local triangle density.
        const f32 density = std::clamp(nearby_triangles / kNarrowDenseReference, 0.0f, 1.0f);
        f32 error = cell_radius * (1.0f + density);
        if (!std::isfinite(error) || error < cell_radius) {
            error = cell_radius;
        }
        Vec3 normal = normalize(nearest_normal);
        if (!finite_vec3(normal) || length_squared(normal) <= 1.0e-12f) {
            normal = normalize(centre - (field.bounds_min + field.bounds_max) * 0.5f);
            if (length_squared(normal) <= 1.0e-12f) {
                normal = Vec3::unit_y();
            }
        }
        MeshSdfNarrowVoxel voxel;
        voxel.x = x;
        voxel.y = y;
        voxel.z = z;
        voxel.distance = distance;
        voxel.error = error;
        voxel.normal = normal;
        field.voxels.push_back(voxel);
    }

    if (static_cast<u64>(field.voxels.size()) > params.max_voxels) {
        finish(MeshSdfStatus::TooManyVoxels);
        return MeshSdfNarrowBand{};
    }
    std::sort(field.voxels.begin(), field.voxels.end(),
              [](const MeshSdfNarrowVoxel& a, const MeshSdfNarrowVoxel& b) {
                  return mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) <
                         mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
              });

    refresh_mesh_sdf_narrow_content_hash(field);

    finish(MeshSdfStatus::Ok);
    return field;
}

MeshSdfNarrowBand build_mesh_sdf_narrow_band(const asset::CookedMesh& mesh,
                                             const MeshSdfNarrowBandParams& params,
                                             MeshSdfStatus* status) {
    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
    return build_mesh_sdf_narrow_band(positions, mesh.indices, params, status);
}

MeshSdfConservativeSample sample_conservative(const MeshSdfNarrowBand& field,
                                              const Vec3& local_pos) noexcept {
    const f32 sentinel = field.max_distance > 0.0f ? field.max_distance : 0.0f;
    u32 x = 0u;
    u32 y = 0u;
    u32 z = 0u;
    if (!narrow_cell_index(field, local_pos, x, y, z)) {
        return {sentinel, sentinel};
    }
    const MeshSdfNarrowVoxel* voxel = find_narrow_voxel(field, x, y, z);
    if (voxel == nullptr) {
        return {sentinel, sentinel};
    }
    return {voxel->distance - voxel->error, voxel->distance + voxel->error};
}

f32 conservative_distance(const MeshSdfNarrowBand& field, const Vec3& local_pos) noexcept {
    return sample_conservative(field, local_pos).distance_minus_error;
}

MeshSdfPush mesh_sdf_push_out(const MeshSdfNarrowBand& field, const Mat4& local_to_world,
                              const Vec3& world_position, const Vec3& world_velocity,
                              f32 restitution, f32 friction) noexcept {
    MeshSdfPush result;
 // A non-finite query must never leak into the no-hit result: every early return
 // below hands `result` back to the caller, so sanitise the passthrough values up front.
    result.position = finite_vec3(world_position) ? world_position : Vec3::zero();
    result.velocity = finite_vec3(world_velocity) ? world_velocity : Vec3::zero();
    if (!finite_vec3(world_position) || !finite_vec3(world_velocity) || !field.valid() ||
        !finite_mat4(local_to_world) || !invertible_mat4(local_to_world)) {
        return result;
    }

    const Mat4 world_to_local = local_to_world.inverse();
    if (!finite_mat4(world_to_local)) {
        return result;
    }
    const Vec3 local = world_to_local.transform_point(world_position);
    u32 x = 0u;
    u32 y = 0u;
    u32 z = 0u;
    if (!narrow_cell_index(field, local, x, y, z)) {
        return result;
    }
    const MeshSdfNarrowVoxel* voxel = find_narrow_voxel(field, x, y, z);
    if (voxel == nullptr) {
        return result;
    }
    const f32 distance = voxel->distance - voxel->error; // per-voxel conservative bound
    if (!(distance < 0.0f)) {
        return result;
    }

    Vec3 gradient = narrow_gradient(field, x, y, z, voxel->normal);
    if (!finite_vec3(gradient) || length_squared(gradient) <= 1.0e-12f) {
        gradient = voxel->normal;
    }
    const Vec3 local_normal = normalize(gradient);
    if (!finite_vec3(local_normal) || length_squared(local_normal) <= 1.0e-12f) {
        return result;
    }
    const Vec3 local_position = local + local_normal * (-distance);
    const Vec3 world_normal = normalize(local_to_world.transform_direction(local_normal));
    if (!finite_vec3(world_normal) || length_squared(world_normal) <= 1.0e-12f) {
        return result;
    }

    const f32 bounce = std::clamp(restitution, 0.0f, 1.0f);
    const f32 keep = 1.0f - std::clamp(friction, 0.0f, 1.0f);
    Vec3 velocity = world_velocity;
    const f32 normal_velocity = dot(velocity, world_normal);
    if (normal_velocity < 0.0f) {
        velocity -= world_normal * ((1.0f + bounce) * normal_velocity);
    }
    const Vec3 normal_part = world_normal * dot(velocity, world_normal);
    velocity = normal_part + (velocity - normal_part) * keep;

    const Vec3 world_position_out = local_to_world.transform_point(local_position);
    if (!finite_vec3(world_position_out) || !finite_vec3(velocity) || !finite_vec3(world_normal)) {
        return result;
    }

    result.hit = true;
    result.position = world_position_out;
    result.velocity = velocity;
    result.normal = world_normal;
    return result;
}

} // namespace whale::ember
