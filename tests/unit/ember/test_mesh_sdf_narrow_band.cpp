// Opt-in flat sparse narrow-band mesh SDF with per-voxel error bounds.
//

// reference and the ideas. These tests exercise
// Whale's FLAT SPARSE NARROW BAND (sorted sparse array), which is NOT an octree
// and NOT a copy of the the reference implementation.

#include "whale/ember/MeshSdf.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::ember;

namespace {

struct Mesh {
    std::vector<Vec3> positions;
    std::vector<u32> indices;
};

// Closed, outward-wound cube (two triangles per face).
Mesh make_cube(f32 half_extent, const Vec3& offset = Vec3::zero()) {
    Mesh mesh;
    const Vec3 corners[8] = {
        {-half_extent, -half_extent, -half_extent}, {half_extent, -half_extent, -half_extent},
        {half_extent, half_extent, -half_extent},   {-half_extent, half_extent, -half_extent},
        {-half_extent, -half_extent, half_extent},  {half_extent, -half_extent, half_extent},
        {half_extent, half_extent, half_extent},    {-half_extent, half_extent, half_extent},
    };
    for (const Vec3& corner : corners) {
        mesh.positions.push_back(corner + offset);
    }
    const u32 triangles[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, // -Z
        4u, 5u, 6u, 4u, 6u, 7u, // +Z
        0u, 1u, 5u, 0u, 5u, 4u, // -Y
        3u, 7u, 6u, 3u, 6u, 2u, // +Y
        0u, 4u, 7u, 0u, 7u, 3u, // -X
        1u, 2u, 6u, 1u, 6u, 5u, // +X
    };
    for (u32 index : triangles) {
        mesh.indices.push_back(index);
    }
    return mesh;
}

Mesh make_thin_wall(f32 half_thickness, f32 half_extent) {
    Mesh mesh;
    const Vec3 corners[8] = {
        {-half_thickness, -half_extent, -half_extent}, {half_thickness, -half_extent, -half_extent},
        {half_thickness, half_extent, -half_extent},   {-half_thickness, half_extent, -half_extent},
        {-half_thickness, -half_extent, half_extent},  {half_thickness, -half_extent, half_extent},
        {half_thickness, half_extent, half_extent},    {-half_thickness, half_extent, half_extent},
    };
    for (const Vec3& corner : corners) {
        mesh.positions.push_back(corner);
    }
    const u32 triangles[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u, 0u, 1u, 5u, 0u, 5u, 4u,
        3u, 7u, 6u, 3u, 6u, 2u, 0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };
    for (u32 index : triangles) {
        mesh.indices.push_back(index);
    }
    return mesh;
}

Mesh merge_meshes(const std::vector<Mesh>& parts) {
    Mesh result;
    for (const Mesh& part : parts) {
        const u32 base = static_cast<u32>(result.positions.size());
        result.positions.insert(result.positions.end(), part.positions.begin(), part.positions.end());
        for (u32 index : part.indices) {
            result.indices.push_back(base + index);
        }
    }
    return result;
}

MeshSdfNarrowBandParams narrow_params(u32 resolution, f32 band, MeshSdfBandUnit unit,
                                      f32 padding = 0.05f) {
    MeshSdfNarrowBandParams params;
    params.resolution = resolution;
    params.band_width = band;
    params.band_unit = unit;
    params.padding = padding;
    return params;
}

Vec3 cell_corner(const MeshSdfNarrowBand& field, u32 x, u32 y, u32 z, u32 cx, u32 cy, u32 cz) {
    return {field.bounds_min.x + (static_cast<f32>(x) + static_cast<f32>(cx)) * field.voxel_size.x,
            field.bounds_min.y + (static_cast<f32>(y) + static_cast<f32>(cy)) * field.voxel_size.y,
            field.bounds_min.z + (static_cast<f32>(z) + static_cast<f32>(cz)) * field.voxel_size.z};
}

// Independent brute-force closest-point-on-triangle distance (Ericson region
// test), deliberately separate from the builder's implementation.
f32 brute_point_triangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 ab = b - a;
    const Vec3 ac = c - a;
    const Vec3 ap = p - a;
    const f32 d1 = dot(ab, ap);
    const f32 d2 = dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        return length(ap);
    }
    const Vec3 bp = p - b;
    const f32 d3 = dot(ab, bp);
    const f32 d4 = dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) {
        return length(bp);
    }
    const f32 vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        return length(ap - ab * (d1 / (d1 - d3)));
    }
    const Vec3 cp = p - c;
    const f32 d5 = dot(ab, cp);
    const f32 d6 = dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) {
        return length(cp);
    }
    const f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        return length(ap - ac * (d2 / (d2 - d6)));
    }
    const f32 va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const f32 w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return length(bp - (c - b) * w); // closest = B + (C-B)*w, so bp - (C-B)*w
    }
    const f32 denominator = va + vb + vc;
    const f32 inv = 1.0f / denominator;
    return length(ap - ab * (vb * inv) - ac * (vc * inv));
}

f32 brute_unsigned_distance(const Mesh& mesh, const Vec3& point) {
    f32 nearest = std::numeric_limits<f32>::max();
    for (usize offset = 0u; offset + 2u < mesh.indices.size(); offset += 3u) {
        const Vec3& a = mesh.positions[mesh.indices[offset]];
        const Vec3& b = mesh.positions[mesh.indices[offset + 1u]];
        const Vec3& c = mesh.positions[mesh.indices[offset + 2u]];
        nearest = std::min(nearest, brute_point_triangle(point, a, b, c));
    }
    return nearest;
}

struct BandFixture {
    Mesh mesh;
    MeshSdfNarrowBand field;
};

BandFixture make_cube_fixture() {
    BandFixture fixture;
    fixture.mesh = make_cube(0.7f);
    MeshSdfStatus status = MeshSdfStatus::Ok;
    fixture.field = build_mesh_sdf_narrow_band(fixture.mesh.positions, fixture.mesh.indices,
                                               narrow_params(32u, 3.0f, MeshSdfBandUnit::Voxels),
                                               &status);
    return fixture;
}

} // namespace

TEST_CASE(mesh_sdf_narrow_band_allocates_far_less_than_dense_volume) {
 // A tiny cube in a huge padded domain: the dense grid is 64^3 = 262,144
 // voxels, while the shell within `band` of the small surface is tiny.
    const Mesh mesh = make_cube(0.1f);
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand field = build_mesh_sdf_narrow_band(
        mesh.positions, mesh.indices, narrow_params(64u, 2.0f, MeshSdfBandUnit::Voxels, 8.0f),
        &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(field.valid());

    const u64 dense = static_cast<u64>(field.dims[0]) * field.dims[1] * field.dims[2];
    CHECK(dense == 64ull * 64ull * 64ull);
    CHECK(field.voxels.size() > 0u);
    CHECK(field.voxels.size() < static_cast<usize>(dense / 16u));
 // The broad phase must not have visited the whole volume either: the
 // allocated payload is a small fraction of a dense f32 volume.
    CHECK(field.memory_bytes() < dense * sizeof(f32) / 8ull);
}

TEST_CASE(mesh_sdf_narrow_band_per_voxel_error_brackets_true_surface) {
    const BandFixture fixture = make_cube_fixture();
    REQUIRE(fixture.field.valid());
    REQUIRE(!fixture.field.voxels.empty());

    const f32 expected_base = 0.5f * std::sqrt(3.0f) * fixture.field.voxel_size.x;
    CHECK_NEAR(fixture.field.base_error, expected_base, 1.0e-6f);
    constexpr f32 kTolerance = 1.0e-3f;

    usize checked = 0u;
    for (const MeshSdfNarrowVoxel& voxel : fixture.field.voxels) {
        CHECK(voxel.error >= fixture.field.base_error);
        const Vec3 centre =
            cell_corner(fixture.field, voxel.x, voxel.y, voxel.z, 0u, 0u, 0u) +
            fixture.field.voxel_size * 0.5f;
 // Independently recomputed unsigned distance at the centre matches the
 // stored magnitude to floating-point precision.
        const f32 centre_true = brute_unsigned_distance(fixture.mesh, centre);
        CHECK_NEAR(std::fabs(voxel.distance), centre_true, kTolerance);

 // Unsigned distance is 1-Lipschitz, so every point of the cell is within
 // one cell radius (<= error) of the centre distance. Check all 8 corners.
        for (u32 cz = 0u; cz < 2u; ++cz) {
            for (u32 cy = 0u; cy < 2u; ++cy) {
                for (u32 cx = 0u; cx < 2u; ++cx) {
                    const Vec3 point = cell_corner(fixture.field, voxel.x, voxel.y, voxel.z,
                                                   cx, cy, cz);
                    const f32 brute = brute_unsigned_distance(fixture.mesh, point);
                    const f32 lower = std::fabs(voxel.distance) - voxel.error;
                    const f32 upper = std::fabs(voxel.distance) + voxel.error;
                    CHECK(brute >= lower - kTolerance);
                    CHECK(brute <= upper + kTolerance);
                    ++checked;
                }
            }
        }
    }
    CHECK(checked == fixture.field.voxels.size() * 8u);
}

TEST_CASE(mesh_sdf_narrow_band_unstored_cells_return_sentinel_and_no_push) {
    const BandFixture fixture = make_cube_fixture();
    REQUIRE(fixture.field.valid());

    bool found_unstored = false;
    Vec3 unstored_centre{};
    for (u32 z = 0u; z < fixture.field.dims[2] && !found_unstored; ++z) {
        for (u32 y = 0u; y < fixture.field.dims[1] && !found_unstored; ++y) {
            for (u32 x = 0u; x < fixture.field.dims[0] && !found_unstored; ++x) {
                if (fixture.field.voxel_error(x, y, z) == fixture.field.max_distance) {
                    unstored_centre = cell_corner(fixture.field, x, y, z, 0u, 0u, 0u) +
                                      fixture.field.voxel_size * 0.5f;
                    found_unstored = true;
                }
            }
        }
    }
    REQUIRE(found_unstored);

    const MeshSdfConservativeSample bounded =
        sample_conservative(fixture.field, unstored_centre);
    CHECK_NEAR(bounded.distance_minus_error, fixture.field.max_distance, 1.0e-6f);
    CHECK_NEAR(bounded.distance_plus_error, fixture.field.max_distance, 1.0e-6f);
    CHECK_NEAR(conservative_distance(fixture.field, unstored_centre), fixture.field.max_distance,
               1.0e-6f);
    CHECK_NEAR(fixture.field.voxel_error_at(unstored_centre), fixture.field.max_distance, 1.0e-6f);

    const Vec3 velocity{3.0f, -2.0f, 1.5f};
    const MeshSdfPush push = mesh_sdf_push_out(fixture.field, Mat4::identity(), unstored_centre,
                                               velocity, 0.5f, 0.25f);
    CHECK(!push.hit);
    CHECK(push.position.x == unstored_centre.x);
    CHECK(push.position.y == unstored_centre.y);
    CHECK(push.position.z == unstored_centre.z);
    CHECK(push.velocity.x == velocity.x);
    CHECK(push.velocity.y == velocity.y);
    CHECK(push.velocity.z == velocity.z);
}

TEST_CASE(mesh_sdf_narrow_band_stops_thin_wall_tunneling_at_high_speed) {
    const Mesh mesh = make_thin_wall(0.009f, 1.0f);
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand field = build_mesh_sdf_narrow_band(
        mesh.positions, mesh.indices, narrow_params(32u, 3.0f, MeshSdfBandUnit::Voxels, 0.0f),
        &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(field.valid());
    REQUIRE(!field.voxels.empty());

    const MeshSdfVolume dense = build_mesh_sdf(mesh.positions, mesh.indices, [] {
        MeshSdfParams params;
        params.resolution = 32u;
        params.band_voxels = 3.0f;
        params.padding = 0.0f;
        return params;
    }());
    REQUIRE(dense.valid());

    const f32 voxel = field.voxel_size.x;
    CHECK(2.0f * 0.009f < voxel); // wall is thinner than one voxel
    const f32 step = 0.6f * voxel;
    const Vec3 velocity{6.0f, 0.0f, 0.0f};

    struct RunResult {
        f32 x = 0.0f;
        bool hit = false;
        f32 min_raw = std::numeric_limits<f32>::max();
    };
    const auto run = [&](bool narrow) {
        RunResult result;
        Vec3 position{-2.4f * voxel, 0.0f, 0.0f};
        for (u32 substep = 0u; substep < 14u; ++substep) {
            position.x += step;
            const MeshSdfPush push =
                narrow ? mesh_sdf_push_out(field, Mat4::identity(), position, velocity, 0.0f, 1.0f)
                       : mesh_sdf_push_out(dense, Mat4::identity(), position, velocity, 0.0f, 1.0f);
            result.min_raw = std::min(result.min_raw, dense.sample_local(position));
            if (push.hit) {
                result.hit = true;
                position = push.position;
                break;
            }
        }
        result.x = position.x;
        return result;
    };

    const RunResult dense_run = run(false);
    const RunResult narrow_run = run(true);
 // Raw dense sampling never sees the sub-voxel wall: the particle tunnels.
    CHECK(dense_run.min_raw > 0.0f);
    CHECK(!dense_run.hit);
    CHECK(dense_run.x > 0.009f + 0.5f * voxel);
 // The sparse narrow band uses d - err, detects the wall on the approach
 // side and clamps the particle there.
    CHECK(narrow_run.hit);
    CHECK(narrow_run.x < 0.0f);
    CHECK(narrow_run.x > -4.0f * voxel);
    CHECK(std::isfinite(narrow_run.x));
}

TEST_CASE(mesh_sdf_narrow_band_is_deterministic_and_nan_safe) {
    const Mesh mesh = make_cube(0.5f);
    const MeshSdfNarrowBandParams params = narrow_params(32u, 3.0f, MeshSdfBandUnit::Voxels);
    MeshSdfStatus first_status = MeshSdfStatus::Ok;
    MeshSdfStatus second_status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand first =
        build_mesh_sdf_narrow_band(mesh.positions, mesh.indices, params, &first_status);
    const MeshSdfNarrowBand second =
        build_mesh_sdf_narrow_band(mesh.positions, mesh.indices, params, &second_status);
    REQUIRE(first_status == MeshSdfStatus::Ok);
    REQUIRE(second_status == MeshSdfStatus::Ok);
    CHECK(first.content_hash == second.content_hash);
    REQUIRE(first.voxels.size() == second.voxels.size());
    for (usize index = 0u; index < first.voxels.size(); ++index) {
        const MeshSdfNarrowVoxel& a = first.voxels[index];
        const MeshSdfNarrowVoxel& b = second.voxels[index];
        CHECK(a.x == b.x);
        CHECK(a.y == b.y);
        CHECK(a.z == b.z);
        CHECK(a.distance == b.distance);
        CHECK(a.error == b.error);
        CHECK(a.normal.x == b.normal.x);
        CHECK(a.normal.y == b.normal.y);
        CHECK(a.normal.z == b.normal.z);
    }

 // Non-finite inputs are rejected without allocating anything.
    {
        Mesh bad = mesh;
        bad.positions[0].x = std::numeric_limits<f32>::quiet_NaN();
        MeshSdfStatus status = MeshSdfStatus::Ok;
        const MeshSdfNarrowBand field =
            build_mesh_sdf_narrow_band(bad.positions, bad.indices, params, &status);
        CHECK(status == MeshSdfStatus::NonFiniteInput);
        CHECK(!field.valid());
        CHECK(field.voxels.empty());
    }
    {
        MeshSdfNarrowBandParams bad_params = params;
        bad_params.band_width = std::numeric_limits<f32>::infinity();
        MeshSdfStatus status = MeshSdfStatus::Ok;
        const MeshSdfNarrowBand field =
            build_mesh_sdf_narrow_band(mesh.positions, mesh.indices, bad_params, &status);
        CHECK(status == MeshSdfStatus::InvalidResolution);
        CHECK(field.voxels.empty());
    }

 // Non-finite queries and transforms return finite, no-hit results.
    const Vec3 nan_point{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    const MeshSdfConservativeSample bad = sample_conservative(first, nan_point);
    CHECK(std::isfinite(bad.distance_minus_error));
    CHECK(std::isfinite(bad.distance_plus_error));
    CHECK(bad.distance_minus_error >= 0.0f);
    const MeshSdfPush push =
        mesh_sdf_push_out(first, Mat4::identity(), nan_point, Vec3::unit_x(), 0.5f, 0.2f);
    CHECK(!push.hit);
    CHECK(std::isfinite(push.position.x));
    CHECK(std::isfinite(push.velocity.x));
    CHECK(std::isfinite(push.normal.x));
    CHECK(std::isfinite(conservative_distance(first, nan_point)));

 // All produced values are finite.
    for (const MeshSdfNarrowVoxel& voxel : first.voxels) {
        CHECK(std::isfinite(voxel.distance));
        CHECK(std::isfinite(voxel.error));
        CHECK(std::isfinite(voxel.normal.x));
        CHECK(std::isfinite(voxel.normal.y));
        CHECK(std::isfinite(voxel.normal.z));
    }
}

TEST_CASE(mesh_sdf_narrow_band_stats_reflect_actual_allocation) {
 // Overlapping cubes create a high-density region so the per-voxel density
 // term actually widens some bounds beyond the half-diagonal base.
    const Mesh mesh = merge_meshes({make_cube(0.5f), make_cube(0.5f, Vec3{0.03f, 0.0f, 0.0f}),
                                    make_cube(0.5f, Vec3{0.06f, 0.0f, 0.0f})});
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand field = build_mesh_sdf_narrow_band(
        mesh.positions, mesh.indices, narrow_params(32u, 3.0f, MeshSdfBandUnit::Voxels), &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(field.valid());

    const MeshSdfNarrowBandStats stats = field.stats();
    CHECK(stats.allocated_voxels == static_cast<u64>(field.voxels.size()));
    CHECK(stats.memory_bytes == stats.allocated_voxels * sizeof(MeshSdfNarrowVoxel));
    CHECK(stats.memory_bytes == field.memory_bytes());
    CHECK(stats.base_error == field.base_error);
    CHECK_NEAR(stats.base_error, 0.5f * std::sqrt(3.0f) * field.voxel_size.x, 1.0e-6f);
    CHECK_NEAR(stats.band_width, 3.0f * field.voxel_size.x, 1.0e-6f);

    f32 largest = 0.0f;
    for (const MeshSdfNarrowVoxel& voxel : field.voxels) {
        largest = std::max(largest, voxel.error);
    }
    CHECK(stats.max_error == largest);
    CHECK(stats.max_error >= stats.base_error);
    CHECK(stats.max_error > stats.base_error); // density term is genuinely per-voxel

 // Sorted and unique by packed coordinate key.
    for (usize index = 1u; index < field.voxels.size(); ++index) {
        const u64 previous =
            mesh_sdf_narrow_voxel_key(field.voxels[index - 1u].x, field.voxels[index - 1u].y,
                                      field.voxels[index - 1u].z);
        const u64 current = mesh_sdf_narrow_voxel_key(field.voxels[index].x,
                                                      field.voxels[index].y, field.voxels[index].z);
        CHECK(previous < current);
    }
    CHECK(field.allocated_voxel_count() == field.voxels.size());
}

// ---------------------------------------------------------------------------
// derived volume/grid (opt-in, pure)
// ---------------------------------------------------------------------------


// no brick atlas, no indirection dimensions and no cvars, so this tests the
// coupled rules: per-axis extent floor, density-derived dimensions, the
// two-sided pullback expansion and the one-voxel gradient border.

TEST_CASE(mesh_sdf_grid_derives_dimensions_from_extent_and_density) {
    MeshSdfGrid grid;
    MeshSdfGridParams params;
    params.voxel_density = 5.0f;
    REQUIRE(derive_mesh_sdf_grid(Vec3{-3.0f, -2.0f, -1.0f}, Vec3{3.0f, 2.0f, 1.0f}, params, grid));

 // Rule 2: desired = full size * density * scale, rounded, clamped per axis.
 // Full sizes 6/4/2 * 5 = 30/20/10 voxels (the reference works on GetSize(), not extent).
    CHECK(grid.dims[0] == 30u);
    CHECK(grid.dims[1] == 20u);
    CHECK(grid.dims[2] == 10u);
 // The grid is anisotropic: each axis keeps its own density.
    CHECK(grid.voxel_size.x < grid.voxel_size.y);
    CHECK(grid.voxel_size.y < grid.voxel_size.z);
    CHECK(!grid.bounds_clamped);
    CHECK(!grid.two_sided_expanded);

 // Rule 4 adds one border texel per side, so the box is larger than the mesh
 // while dims stay at the derived values.
    CHECK(grid.bounds_min.x < -3.0f);
    CHECK(grid.bounds_max.x > 3.0f);
    CHECK_NEAR(grid.voxel_size.x * static_cast<f32>(grid.dims[0]),
               grid.bounds_max.x - grid.bounds_min.x, 1.0e-5f);
}

TEST_CASE(mesh_sdf_grid_raises_a_degenerate_axis_to_the_extent_floor) {
    MeshSdfGrid grid;
    MeshSdfGridParams params;
    params.voxel_density = 10.0f;
 // A flat sheet: zero extent on Y. X/Z half extents are 1.
    REQUIRE(derive_mesh_sdf_grid(Vec3{-1.0f, 0.0f, -1.0f}, Vec3{1.0f, 0.0f, 1.0f}, params, grid));

    CHECK(grid.bounds_clamped);
 // Y was raised from 0 to kMeshSdfMinGridExtent, so every axis now spans 2.0
 // before the rule-4 border, and 2.0 + 2 border texels after it.
    CHECK(grid.bounds_min.y < -1.0f);
    CHECK(grid.bounds_max.y > 1.0f);
    CHECK(grid.bounds_max.y - grid.bounds_min.y > 2.0f);
 // All three axes now span 2.0, so 2.0 * 10 = 20 voxels per axis.
    CHECK(grid.dims[0] == 20u);
    CHECK(grid.dims[1] == 20u);
    CHECK(grid.dims[2] == 20u);
    CHECK(grid.voxel_size.y > 0.0f);
 // The box is still a cube around the sheet.
    CHECK_NEAR(grid.bounds_max.y - grid.bounds_min.y, grid.bounds_max.x - grid.bounds_min.x,
               1.0e-5f);
}

TEST_CASE(mesh_sdf_grid_caps_dimensions_at_the_block_limit) {
    MeshSdfGrid grid;
    MeshSdfGridParams params;
    params.voxel_density = 1000.0f; // far beyond every axis
    params.max_resolution = 64u;
    REQUIRE(derive_mesh_sdf_grid(Vec3{-10.0f, -10.0f, -10.0f}, Vec3{10.0f, 10.0f, 10.0f}, params,
                                 grid));
 // scale <= 1 halves the per-mesh cap: 64/2 = 32 on every axis.
    CHECK(grid.dims[0] == 32u);
    CHECK(grid.dims[1] == 32u);
    CHECK(grid.dims[2] == 32u);

    MeshSdfGrid scaled;
    MeshSdfGridParams up = params;
    up.resolution_scale = 4.0f; // above 1 uses the full cap
    REQUIRE(derive_mesh_sdf_grid(Vec3{-10.0f, -10.0f, -10.0f}, Vec3{10.0f, 10.0f, 10.0f}, up,
                                 scaled));
    CHECK(scaled.dims[0] == 64u);
    CHECK(scaled.dims[1] == 64u);
    CHECK(scaled.dims[2] == 64u);

 // A tiny mesh still gets at least one voxel per axis, never zero.
    MeshSdfGrid tiny;
    MeshSdfGridParams low;
    low.voxel_density = 0.001f;
    REQUIRE(derive_mesh_sdf_grid(Vec3{-0.01f, -0.01f, -0.01f}, Vec3{0.01f, 0.01f, 0.01f}, low,
                                 tiny));
    CHECK(tiny.dims[0] == 1u);
    CHECK(tiny.dims[1] == 1u);
    CHECK(tiny.dims[2] == 1u);
    CHECK(tiny.bounds_clamped); // 0.02 extent is below the 1.0 floor
}

TEST_CASE(mesh_sdf_grid_two_sided_expansion_adds_a_central_difference_texel) {
    const Vec3 lo{-1.0f, -1.0f, -1.0f};
    const Vec3 hi{1.0f, 1.0f, 1.0f};
    MeshSdfGridParams params;
    params.voxel_density = 8.0f; // full size 2.0 * 8 = 16 per axis

    MeshSdfGrid single;
    REQUIRE(derive_mesh_sdf_grid(lo, hi, params, single));
    CHECK(!single.two_sided_expanded);

    MeshSdfGridParams two_sided_params = params;
    two_sided_params.mostly_two_sided = true;
    MeshSdfGrid expanded;
    REQUIRE(derive_mesh_sdf_grid(lo, hi, two_sided_params, expanded));
    CHECK(expanded.two_sided_expanded);
    CHECK(expanded.bounds_clamped == single.bounds_clamped);

 // Both grids end with the same dimensions; only the box grows.
    CHECK(expanded.dims[0] == single.dims[0]);
    CHECK(expanded.dims[1] == single.dims[1]);
    CHECK(expanded.dims[2] == single.dims[2]);
    CHECK(expanded.bounds_min.x < single.bounds_min.x);
    CHECK(expanded.bounds_max.x > single.bounds_max.x);
    CHECK(expanded.voxel_size.x > single.voxel_size.x);

 // The expansion is computed from the UNEXPANDED box, using the rule-2
 // dimensions on that box: it adds one 0.25 pullback texel per side, so the
 // growth is a fixed fraction of the pre-expansion extent.
    const f32 single_extent = single.bounds_max.x - single.bounds_min.x;
    const f32 expanded_extent = expanded.bounds_max.x - expanded.bounds_min.x;
    const f32 growth = expanded_extent - single_extent;
    CHECK(growth > 0.0f);
 // Analytically with dims 16: single = 2 + 2*(2/14) = 2.2857; two-sided first
 // adds 2*(2/15.5) then the same 2/14 border texel, giving 2.5806 and a
 // growth ratio of 2/15.5 = 0.129032.
    CHECK_NEAR(growth / single_extent, 2.0f / 15.5f, 2.0e-4f);
}

TEST_CASE(mesh_sdf_grid_border_keeps_a_one_voxel_margin_on_every_side) {
    MeshSdfGrid grid;
    MeshSdfGridParams params;
    params.voxel_density = 10.0f;
    params.border_voxels = 1u;
    REQUIRE(derive_mesh_sdf_grid(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f}, params, grid));

 // Rule 4: the box grows by one border texel beyond the sampled mesh extent.
    CHECK(grid.bounds_min.x < -1.0f);
    CHECK(grid.bounds_max.x > 1.0f);
    CHECK(grid.bounds_min.y < -1.0f);
    CHECK(grid.bounds_max.y > 1.0f);
    CHECK(grid.bounds_min.z < -1.0f);
    CHECK(grid.bounds_max.z > 1.0f);
    CHECK_NEAR(grid.voxel_size.x * static_cast<f32>(grid.dims[0]),
               grid.bounds_max.x - grid.bounds_min.x, 1.0e-5f);

 // A zero border is treated as one border voxel (a 1- or 2-voxel grid must stay
 // finite), so it derives the same box as border_voxels == 1.
    MeshSdfGrid none;
    MeshSdfGridParams no_border;
    no_border.voxel_density = 10.0f;
    no_border.border_voxels = 0u;
    REQUIRE(derive_mesh_sdf_grid(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f}, no_border,
                                 none));
    CHECK(none.dims[0] == grid.dims[0]);
    CHECK(none.dims[1] == grid.dims[1]);
    CHECK(none.dims[2] == grid.dims[2]);
    CHECK(none.voxel_size.x > 0.0f);
    CHECK_NEAR(none.bounds_min.x, grid.bounds_min.x, 1.0e-6f);
    CHECK_NEAR(none.bounds_max.x, grid.bounds_max.x, 1.0e-6f);
}

TEST_CASE(mesh_sdf_grid_rejects_non_finite_bounds) {
    MeshSdfGrid grid;
    MeshSdfGridParams params;
    CHECK(!derive_mesh_sdf_grid(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}, params, grid) ||
          grid.bounds_clamped);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!derive_mesh_sdf_grid(Vec3{nan, 0.0f, 0.0f}, Vec3{1.0f, 1.0f, 1.0f}, params, grid));
    CHECK(!derive_mesh_sdf_grid(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{nan, 1.0f, 1.0f}, params, grid));
    const f32 inf = std::numeric_limits<f32>::infinity();
    CHECK(!derive_mesh_sdf_grid(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{inf, 1.0f, 1.0f}, params, grid));
 // A failed derivation leaves the output untouched (zeroed).
    CHECK(grid.bounds_min.x == 0.0f);
    CHECK(grid.bounds_min.y == 0.0f);
    CHECK(grid.bounds_min.z == 0.0f);
    CHECK(grid.dims[0] == 0u);
    CHECK(grid.voxel_size.x == 0.0f);
}

TEST_CASE(mesh_sdf_narrow_band_derived_grid_is_opt_in_and_anisotropic) {
 // A non-cubic box so the derived grid's per-axis dimensions are observable.
    const std::vector<Vec3> positions = {
        {-1.5f, -0.5f, -0.25f}, {1.5f, -0.5f, -0.25f}, {0.0f, 0.5f, -0.25f},
        {-1.5f, -0.5f, 0.25f},  {1.5f, -0.5f, 0.25f},  {0.0f, 0.5f, 0.25f},
    };
    const std::vector<u32> indices = {0u, 2u, 1u, 3u, 4u, 5u, 0u, 1u, 4u, 0u, 4u, 3u,
                                      1u, 2u, 5u, 1u, 5u, 4u, 2u, 0u, 3u, 2u, 3u, 5u};

 // Gate OFF (default): the cube box and the explicit resolution.
    MeshSdfNarrowBandParams off;
    off.resolution = 16u;
    off.band_width = 2.0f;
    MeshSdfStatus off_status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand off_field =
        build_mesh_sdf_narrow_band(positions, indices, off, &off_status);
    REQUIRE(off_status == MeshSdfStatus::Ok);
    REQUIRE(off_field.valid());
    CHECK(off_field.dims[0] == 16u);
    CHECK(off_field.dims[1] == 16u);
    CHECK(off_field.dims[2] == 16u);
    CHECK(!off_field.use_derived_grid);

 // Gate ON: per-axis dimensions derived from the box, not the cube.
    MeshSdfNarrowBandParams on = off;
    on.use_derived_grid = true;
    MeshSdfStatus on_status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand on_field =
        build_mesh_sdf_narrow_band(positions, indices, on, &on_status);
    REQUIRE(on_status == MeshSdfStatus::Ok);
    REQUIRE(on_field.valid());
 // X is the long axis (size 3.0), Z the short one (size 0.5), so dims differ.
    CHECK(on_field.dims[0] > on_field.dims[2]);
    CHECK(on_field.dims[0] >= 2u);
    CHECK(on_field.dims[1] >= 2u);
    CHECK(on_field.dims[2] >= 2u);
    CHECK(on_field.voxel_size.x < on_field.voxel_size.z);
 // The derived box covers the mesh plus its border, so it is not the cube.
    CHECK(on_field.bounds_min.x < -1.5f);
    CHECK(on_field.bounds_max.x > 1.5f);
 // Every stored voxel has a finite bound.
    for (const MeshSdfNarrowVoxel& voxel : on_field.voxels) {
        CHECK(std::isfinite(voxel.distance));
        CHECK(std::isfinite(voxel.error));
        CHECK(voxel.error > 0.0f);
    }
}

TEST_CASE(mesh_sdf_narrow_band_derived_grid_respects_the_voxel_cap) {
 // One long thin box: the derived grid must not exceed max_voxels.
    const std::vector<Vec3> positions = {
        {-40.0f, -0.5f, -0.5f}, {40.0f, -0.5f, -0.5f}, {0.0f, 0.5f, -0.5f},
        {-40.0f, -0.5f, 0.5f},  {40.0f, -0.5f, 0.5f},  {0.0f, 0.5f, 0.5f},
    };
    const std::vector<u32> indices = {0u, 2u, 1u, 3u, 4u, 5u, 0u, 1u, 4u, 0u, 4u, 3u,
                                      1u, 2u, 5u, 1u, 5u, 4u, 2u, 0u, 3u, 2u, 3u, 5u};

    MeshSdfNarrowBandParams params;
    params.use_derived_grid = true;
    params.max_voxels = 4096u; // 16^3; the derived grid is larger
    params.band_width = 1.0f;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand field =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    CHECK(status == MeshSdfStatus::TooManyVoxels);
    CHECK(field.voxels.empty());
    CHECK(!field.valid());
}