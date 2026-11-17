// Conservative per-voxel error bounds for the mesh SDF (opt-in mode).
//


// reference. The tests below exercise Whale's uniform cell-diagonal
// error bound; this is not a copy of the the reference implementation.

#include "whale/ember/MeshSdf.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::ember;

namespace {

struct WallMesh {
    std::vector<Vec3> positions;
    std::vector<u32> indices;
};

// Closed, outward-wound box. `half_thickness` is the X half-extent; the y/z
// extent is 2 * half_extent. The thin-wall fixture makes this box narrower than
// a single voxel so no voxel centre lies inside it.
WallMesh make_wall(f32 half_thickness, f32 half_extent) {
    WallMesh mesh;
    const Vec3 corners[8] = {
        {-half_thickness, -half_extent, -half_extent},
        {half_thickness, -half_extent, -half_extent},
        {half_thickness, half_extent, -half_extent},
        {-half_thickness, half_extent, -half_extent},
        {-half_thickness, -half_extent, half_extent},
        {half_thickness, -half_extent, half_extent},
        {half_thickness, half_extent, half_extent},
        {-half_thickness, half_extent, half_extent},
    };
    for (const Vec3& corner : corners) {
        mesh.positions.push_back(corner);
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

MeshSdfParams thin_params() {
    MeshSdfParams params;
    params.resolution = 32u;
    params.band_voxels = 3.0f;
    params.padding = 0.0f;
    return params;
}

struct WallFixture {
    WallMesh mesh;
    MeshSdfVolume volume;
    MeshSdfErrorField errors;
    f32 voxel = 0.0f;
    f32 error = 0.0f;
};

// Builds a wall 0.018 units thick. With a 32^3 grid over a 2-unit domain the
// voxel size is ~0.0625, so the wall is ~0.29 voxels thick and invisible to the
// dense sampler (every voxel centre reports a positive distance).
WallFixture make_thin_wall_fixture() {
    WallFixture fixture;
    fixture.mesh = make_wall(0.009f, 1.0f);
    MeshSdfStatus status = MeshSdfStatus::Ok;
    fixture.volume = build_mesh_sdf_checked(fixture.mesh.positions, fixture.mesh.indices,
                                            thin_params(), &fixture.errors, &status);
    if (status == MeshSdfStatus::Ok) {
        fixture.voxel = fixture.volume.voxel_size.x;
        fixture.error = fixture.errors.uniform_error;
    }
    return fixture;
}

Vec3 voxel_centre(const MeshSdfVolume& volume, u32 x, u32 y, u32 z) {
    return {volume.bounds_min.x + (static_cast<f32>(x) + 0.5f) * volume.voxel_size.x,
            volume.bounds_min.y + (static_cast<f32>(y) + 0.5f) * volume.voxel_size.y,
            volume.bounds_min.z + (static_cast<f32>(z) + 0.5f) * volume.voxel_size.z};
}

} // namespace

TEST_CASE(mesh_sdf_conservative_distance_is_bounded_by_raw) {
    const WallFixture fixture = make_thin_wall_fixture();
    REQUIRE(fixture.volume.valid());
    REQUIRE(fixture.errors.valid());

 // The error bound is exactly half the cell diagonal.
    const f32 expected_error = 0.5f * std::sqrt(3.0f) * fixture.voxel;
    CHECK_NEAR(fixture.error, expected_error, 1.0e-6f);
    CHECK(fixture.errors.data.size() == fixture.volume.data.size());

 // Turning the opt-in off (null error field) leaves the dense volume
 // byte-for-byte identical, including its content hash.
    const MeshSdfVolume dense =
        build_mesh_sdf(fixture.mesh.positions, fixture.mesh.indices, thin_params());
    REQUIRE(dense.valid());
    CHECK(dense.content_hash == fixture.volume.content_hash);
    CHECK(dense.data == fixture.volume.data);

    bool saw_in_band = false;
    constexpr f32 kEpsilon = 1.0e-5f;
    for (u32 z = 0u; z < fixture.volume.dims[2]; z += 3u) {
        for (u32 y = 0u; y < fixture.volume.dims[1]; y += 3u) {
            for (u32 x = 0u; x < fixture.volume.dims[0]; x += 3u) {
                const Vec3 point = voxel_centre(fixture.volume, x, y, z);
                const f32 raw = fixture.volume.sample_local(point);
                const MeshSdfConservativeSample bounded =
                    sample_conservative(fixture.volume, fixture.errors, point);
 // d - err <= raw <= d + err (err >= 0).
                CHECK(bounded.distance_minus_error <= raw + kEpsilon);
                CHECK(bounded.distance_plus_error >= raw - kEpsilon);
                CHECK(bounded.distance_minus_error <= bounded.distance_plus_error + kEpsilon);
                CHECK(std::isfinite(bounded.distance_minus_error));
                CHECK(std::isfinite(bounded.distance_plus_error));
                if (raw < fixture.volume.max_distance) {
                    saw_in_band = true;
                }
            }
        }
    }
    CHECK(saw_in_band);
}

TEST_CASE(mesh_sdf_out_of_band_voxels_return_sentinel) {
    const WallFixture fixture = make_thin_wall_fixture();
    REQUIRE(fixture.volume.valid());
    REQUIRE(fixture.errors.valid());

 // A point beyond the padded bounds: dense sampler and conservative sampler
 // both report the documented max-distance sentinel.
    const Vec3 outside{fixture.volume.bounds_max.x + 1.0f, 0.0f, 0.0f};
    CHECK_NEAR(fixture.volume.sample_local(outside), fixture.volume.max_distance, 1.0e-6f);
    const MeshSdfConservativeSample bounded =
        sample_conservative(fixture.volume, fixture.errors, outside);
    CHECK_NEAR(bounded.distance_minus_error, fixture.volume.max_distance, 1.0e-6f);
    CHECK_NEAR(bounded.distance_plus_error, fixture.volume.max_distance, 1.0e-6f);
    CHECK_NEAR(conservative_distance(fixture.volume, fixture.errors, outside),
               fixture.volume.max_distance, 1.0e-6f);

    usize out_of_band = 0u;
    usize in_band = 0u;
    for (usize index = 0u; index < fixture.volume.data.size(); ++index) {
        if (fixture.volume.data[index] == fixture.volume.max_distance) {
            ++out_of_band;
            CHECK(fixture.errors.data[index] == fixture.errors.max_distance);
        } else {
            ++in_band;
            CHECK(fixture.errors.data[index] == fixture.errors.uniform_error);
        }
    }
    CHECK(out_of_band > 0u);
    CHECK(in_band > 0u);
}

TEST_CASE(mesh_sdf_checked_rejects_non_finite_and_degenerate_inputs) {
 // Non-finite position.
    {
        WallMesh mesh = make_wall(0.009f, 1.0f);
        mesh.positions[0].x = std::nanf("");
        MeshSdfErrorField errors;
        MeshSdfStatus status = MeshSdfStatus::Ok;
        const MeshSdfVolume volume = build_mesh_sdf_checked(
            mesh.positions, mesh.indices, thin_params(), &errors, &status);
        CHECK(status == MeshSdfStatus::NonFiniteInput);
        CHECK(!volume.valid());
        CHECK(!errors.valid());
        CHECK(errors.data.empty());
    }

 // Degenerate mesh: only zero-area (collinear) triangles.
    {
        WallMesh mesh;
        mesh.positions.push_back(Vec3{0.0f, 0.0f, 0.0f});
        mesh.positions.push_back(Vec3{1.0f, 0.0f, 0.0f});
        mesh.positions.push_back(Vec3{2.0f, 0.0f, 0.0f});
        mesh.indices.push_back(0u);
        mesh.indices.push_back(1u);
        mesh.indices.push_back(2u);
        MeshSdfErrorField errors;
        MeshSdfStatus status = MeshSdfStatus::Ok;
        const MeshSdfVolume volume = build_mesh_sdf_checked(
            mesh.positions, mesh.indices, thin_params(), &errors, &status);
        CHECK(status == MeshSdfStatus::EmptyMesh);
        CHECK(!volume.valid());
        CHECK(!errors.valid());
    }

 // Invalid resolution is rejected before any error field is produced.
    {
        WallMesh mesh = make_wall(0.009f, 1.0f);
        MeshSdfParams params = thin_params();
        params.resolution = 1u;
        MeshSdfErrorField errors;
        MeshSdfStatus status = MeshSdfStatus::Ok;
        const MeshSdfVolume volume = build_mesh_sdf_checked(
            mesh.positions, mesh.indices, params, &errors, &status);
        CHECK(status == MeshSdfStatus::InvalidResolution);
        CHECK(!volume.valid());
        CHECK(!errors.valid());
    }

 // Sampling with invalid outputs is finite and never reports a collision.
    const MeshSdfVolume invalid_volume;
    const MeshSdfErrorField invalid_errors;
    const MeshSdfConservativeSample bounded =
        sample_conservative(invalid_volume, invalid_errors, Vec3::zero());
    CHECK(std::isfinite(bounded.distance_minus_error));
    CHECK(std::isfinite(bounded.distance_plus_error));
    CHECK(bounded.distance_minus_error >= 0.0f);
    CHECK(!mesh_sdf_push_out(invalid_volume, invalid_errors, Mat4::identity(), Vec3::zero(),
                             Vec3::zero(), 0.0f, 0.0f)
               .hit);
}

TEST_CASE(mesh_sdf_conservative_mode_stops_thin_wall_tunneling) {
    const WallFixture fixture = make_thin_wall_fixture();
    REQUIRE(fixture.volume.valid());
    REQUIRE(fixture.errors.valid());

 // The wall is thinner than one voxel and the error bound is the half
 // diagonal (~0.866 voxels), so the conservative shell is far wider than
 // the dense penetration window.
    CHECK(2.0f * 0.009f < fixture.voxel);
    CHECK(fixture.error > 0.5f * fixture.voxel);

    struct RunResult {
        f32 x = 0.0f;
        bool hit = false;
        f32 min_raw = std::numeric_limits<f32>::max();
    };
 // Both modes walk the SAME trajectory with the SAME substep size. The
 // substep (0.6 voxels) is smaller than the conservative shell width
 // (~1.73 voxels), so conservative mode must sample inside it.
    const f32 step = 0.6f * fixture.voxel;
    const auto run = [&](bool conservative) {
        RunResult result;
        Vec3 position{-2.4f * fixture.voxel, 0.0f, 0.0f};
        for (u32 substep = 0u; substep < 14u; ++substep) {
            position.x += step;
            const Vec3 velocity{6.0f, 0.0f, 0.0f};
            const MeshSdfPush push =
                conservative
                    ? mesh_sdf_push_out(fixture.volume, fixture.errors, Mat4::identity(), position,
                                        velocity, 0.0f, 1.0f)
                    : mesh_sdf_push_out(fixture.volume, Mat4::identity(), position, velocity,
                                        0.0f, 1.0f);
            result.min_raw = std::min(result.min_raw, fixture.volume.sample_local(position));
            if (push.hit) {
                result.hit = true;
                position = push.position; // clamp to the sampled surface this substep
                break;
            }
        }
        result.x = position.x;
        return result;
    };

    const RunResult dense = run(false);
    const RunResult guarded = run(true);

 // Dense mode never sees a negative distance: the sub-voxel wall is
 // invisible, so the fast particle tunnels straight through it.
    CHECK(dense.min_raw > 0.0f);
    CHECK(!dense.hit);
    CHECK(dense.x > 0.009f + 0.5f * fixture.voxel);

 // Conservative mode uses d - err, detects the wall while the particle is
 // still on the approach side, and clamps it there.
    CHECK(guarded.hit);
    CHECK(guarded.x < 0.0f);
    CHECK(guarded.x > -4.0f * fixture.voxel);
    CHECK(std::isfinite(guarded.x));
}

TEST_CASE(mesh_sdf_finite_inputs_stay_finite) {
    const WallFixture fixture = make_thin_wall_fixture();
    REQUIRE(fixture.volume.valid());
    REQUIRE(fixture.errors.valid());

    CHECK(std::all_of(fixture.volume.data.begin(), fixture.volume.data.end(),
                      [](f32 value) { return std::isfinite(value); }));
    CHECK(std::all_of(fixture.errors.data.begin(), fixture.errors.data.end(),
                      [](f32 value) { return std::isfinite(value); }));
    CHECK(std::isfinite(fixture.error));

    for (u32 z = 0u; z < fixture.volume.dims[2]; z += 5u) {
        for (u32 y = 0u; y < fixture.volume.dims[1]; y += 5u) {
            for (u32 x = 0u; x < fixture.volume.dims[0]; x += 5u) {
                const Vec3 point = voxel_centre(fixture.volume, x, y, z);
                const MeshSdfConservativeSample bounded =
                    sample_conservative(fixture.volume, fixture.errors, point);
                CHECK(std::isfinite(bounded.distance_minus_error));
                CHECK(std::isfinite(bounded.distance_plus_error));
                CHECK(std::isfinite(conservative_distance(fixture.volume, fixture.errors, point)));
            }
        }
    }

    const Vec3 approach{-0.4f * fixture.voxel, 0.0f, 0.0f};
    const MeshSdfPush push = mesh_sdf_push_out(fixture.volume, fixture.errors, Mat4::identity(),
                                               approach, Vec3{5.0f, 0.0f, 0.0f}, 0.5f, 0.2f);
    CHECK(std::isfinite(push.position.x));
    CHECK(std::isfinite(push.position.y));
    CHECK(std::isfinite(push.position.z));
    CHECK(std::isfinite(push.velocity.x));
    CHECK(std::isfinite(push.velocity.y));
    CHECK(std::isfinite(push.velocity.z));
    CHECK(std::isfinite(push.normal.x));
    CHECK(std::isfinite(push.normal.y));
    CHECK(std::isfinite(push.normal.z));

 // A non-finite query point returns the finite sentinel, never NaN.
    const MeshSdfConservativeSample bad =
        sample_conservative(fixture.volume, fixture.errors, Vec3{std::nanf(""), 0.0f, 0.0f});
    CHECK(std::isfinite(bad.distance_minus_error));
    CHECK(std::isfinite(bad.distance_plus_error));
    CHECK(bad.distance_minus_error >= 0.0f);
}
