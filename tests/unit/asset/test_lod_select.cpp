#include "whale/asset/CookedMesh.h"
#include "whale/asset/Lod.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace whale;

asset::CookedMesh make_triangle_mesh() {
    asset::CookedMesh mesh;
    mesh.vertices.resize(3);
    mesh.vertices[0].position = {0.0f, 0.0f, 0.0f};
    mesh.vertices[1].position = {1.0f, 0.0f, 0.0f};
    mesh.vertices[2].position = {0.0f, 1.0f, 0.0f};
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.normal = {0.0f, 0.0f, 1.0f};
    }
    mesh.indices = {0, 1, 2};
    mesh.submeshes.push_back(asset::CookedSubmesh{0, 3, 0, 0});
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};
    return mesh;
}

asset::CookedMeshLod make_lod(u32 first_vertex, u32 vertex_count, u32 first_index, u32 index_count,
                              u32 first_submesh, u32 submesh_count, f32 screen_size, f32 error = 0.0f) {
    asset::CookedMeshLod lod;
    lod.first_vertex = first_vertex;
    lod.vertex_count = vertex_count;
    lod.first_index = first_index;
    lod.index_count = index_count;
    lod.first_submesh = first_submesh;
    lod.submesh_count = submesh_count;
    lod.screen_size = screen_size;
    lod.geometric_error = error;
    return lod;
}

} // namespace

TEST_CASE(lod_projection_scale_matches_vertical_fov) {
    const Mat4 projection = Mat4::perspective_rh_zo(90.0f * 3.14159265358979323846f / 180.0f, 16.0f / 9.0f,
                                                    0.1f, 1000.0f);
 // f = 1/tan(45) = 1, so P00 = 9/16 and P11 = 1: the larger axis wins.
    CHECK_NEAR(asset::projection_scale(projection), 0.5, 1.0e-6);
    CHECK(asset::projection_scale(Mat4::zero()) == 0.0f);
}

TEST_CASE(lod_screen_size_matches_ue_projection) {
    const Vec3 center{0.0f, 0.0f, 0.0f};
    const Vec3 origin{0.0f, 0.0f, 10.0f};
 // 0.5 * 2 * radius / distance for a unit sphere at 10 m.
    CHECK_NEAR(asset::compute_screen_size(center, 1.0f, origin, 0.5f), 0.1, 1.0e-6);
 // Inside the sphere the distance is clamped to one metre.
    CHECK_NEAR(asset::compute_screen_size(center, 1.0f, center, 0.5f), 1.0, 1.0e-6);
    CHECK(asset::compute_screen_size(center, 0.0f, origin, 0.5f) == 0.0f);
    CHECK(asset::compute_screen_size(center, 1.0f, origin, 0.0f) == 0.0f);

    const Mat4 projection = Mat4::perspective_rh_zo(90.0f * 3.14159265358979323846f / 180.0f, 16.0f / 9.0f,
                                                    0.1f, 1000.0f);
    CHECK_NEAR(asset::compute_screen_size(center, 1.0f, origin, projection), 0.1, 1.0e-6);
}

TEST_CASE(lod_draw_distance_inverts_screen_size) {
    const f32 distance = asset::compute_draw_distance(0.1f, 1.0f, 0.5f);
    CHECK_NEAR(distance, 10.0, 1.0e-5);
    CHECK_NEAR(asset::compute_draw_distance(asset::compute_screen_size({0.0f, 0.0f, 0.0f}, 1.0f,
                                                                       {0.0f, 0.0f, distance}, 0.5f),
                                            1.0f, 0.5f),
               distance, 1.0e-4);
    CHECK(asset::compute_draw_distance(0.0f, 1.0f, 0.5f) == 0.0f);
}

TEST_CASE(lod_selection_walks_thresholds_like_ue) {
    std::vector<asset::CookedMeshLod> lods{
        make_lod(0, 24, 0, 36, 0, 1, 1.0f),
        make_lod(24, 12, 36, 18, 1, 1, 0.5f),
        make_lod(36, 6, 54, 9, 2, 1, 0.25f),
    };
 // At or above full coverage the mesh keeps LOD0.
    CHECK(asset::select_lod_level(lods, 1.0f) == 0);
    CHECK(asset::select_lod_level(lods, 4.0f) == 0);
    CHECK(asset::select_lod_level(lods, 0.9f) == 0);
 // Thresholds are strict, like the reference's `ScreenSize > coverage` test: exactly
 // 0.5 still renders the finer level, 0.49 switches to LOD1.
    CHECK(asset::select_lod_level(lods, 0.5f) == 0);
    CHECK(asset::select_lod_level(lods, 0.49f) == 1);
    CHECK(asset::select_lod_level(lods, 0.25f) == 1);
    CHECK(asset::select_lod_level(lods, 0.24f) == 2);
    CHECK(asset::select_lod_level(lods, 0.01f) == 2);
 // Degenerate inputs fall back to the base level.
    CHECK(asset::select_lod_level(std::span<const asset::CookedMeshLod>(), 0.1f) == 0);
    CHECK(asset::select_lod_level(lods, std::nanf("")) == 0);

    asset::CookedMesh mesh = make_triangle_mesh();
    mesh.lods = lods;
    CHECK(asset::select_lod_level(mesh, 0.2f) == 2);

    const Mat4 projection = Mat4::perspective_rh_zo(90.0f * 3.14159265358979323846f / 180.0f, 1.0f, 0.1f,
                                                    1000.0f);
    CHECK(asset::select_lod_for_sphere(mesh, {0.0f, 0.0f, 0.0f}, 1.0f, {0.0f, 0.0f, 40.0f}, projection) == 2);
    CHECK(asset::select_lod_for_sphere(mesh, {0.0f, 0.0f, 0.0f}, 1.0f, {0.0f, 0.0f, 1.0f}, projection) == 0);
}

TEST_CASE(lod_records_round_trip_and_validate_chain) {
    asset::CookedMesh mesh = make_triangle_mesh();
    mesh.lods.push_back(make_lod(0, 3, 0, 3, 0, 1, 1.0f));

 // LOD1 appends a two-triangle decimation sharing the same submesh.
    mesh.vertices.push_back(asset::MeshVertex{});
    mesh.vertices.back().position = {0.5f, 0.5f, 0.0f};
    mesh.vertices.back().normal = {0.0f, 0.0f, 1.0f};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.submeshes[0].index_count = 6;
    mesh.submeshes.push_back(asset::CookedSubmesh{6, 3, 0, 0});
    mesh.lods[0].index_count = 6;
    mesh.lods[0].vertex_count = 4;
    mesh.lods.push_back(make_lod(4, 2, 6, 3, 1, 1, 0.5f, 0.02f));
    mesh.vertices.push_back(mesh.vertices[0]);
    mesh.vertices.push_back(mesh.vertices[2]);
    mesh.indices.push_back(4);
    mesh.indices.push_back(5);
    mesh.indices.push_back(5); // degenerate, but inside the level's vertex range

    std::string error;
    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    asset::CookedMesh parsed;
    REQUIRE(asset::parse_cooked_mesh(bytes, parsed, &error));
    REQUIRE(parsed.lods.size() == 2);
    CHECK(parsed.lods[1].screen_size == 0.5f);
    CHECK(parsed.lods[1].geometric_error == 0.02f);

 // A chain whose LOD0 does not span the whole mesh is rejected even though
 // the payload hash is valid.
    asset::CookedMesh bad = mesh;
    bad.lods[0].screen_size = 0.9f;
    const std::vector<u8> bad_bytes = asset::encode_cooked_mesh(bad);
    error.clear();
    CHECK(!asset::parse_cooked_mesh(bad_bytes, parsed, &error));
    CHECK(error.find("LOD0") != std::string::npos);

 // Non-monotonic screen sizes and overlapping vertex ranges are rejected.
    bad = mesh;
    bad.lods[1].screen_size = 1.0f;
    CHECK(!asset::parse_cooked_mesh(asset::encode_cooked_mesh(bad), parsed, &error));
    CHECK(error.find("LOD") != std::string::npos);

    bad = mesh;
    bad.lods[1].first_vertex = 2;
    CHECK(!asset::parse_cooked_mesh(asset::encode_cooked_mesh(bad), parsed, &error));

 // An index that leaves the level's own vertex range is rejected.
    bad = mesh;
    bad.indices[6] = 0;
    CHECK(!asset::parse_cooked_mesh(asset::encode_cooked_mesh(bad), parsed, &error));
}


// the reference replaces a screen-size LOD threshold with a distance threshold so meshes of
// different sizes swap at the same distance, converts it back through a fixed
// reference projection measured to the nearest point of the bounding sphere, and
// clamps the result to 1/1024 because a threshold below that packs to zero and
// reads as unbounded. Whale has no material-override tier, so only the
// conversion and its floor are ported.

TEST_CASE(lod_screen_size_for_distance_is_measured_to_the_nearest_point) {
    const f32 scale = 0.5f;
    const f32 radius = 1.0f;
    const f32 distance = 10.0f;

 // The viewer sits one radius further out than the nearest point, so the
 // measured gap is distance and not distance + span.
    const f32 screen = asset::screen_size_for_distance(distance, radius, scale);
    CHECK_NEAR(screen, asset::compute_screen_size({0.0f, 0.0f, 0.0f}, radius,
                                                  {11.0f, 0.0f, 0.0f}, scale),
               1.0e-6);
    CHECK(screen > 0.0f);

 // Both currencies round-trip, and the centre-measured v1 variant lands one
 // radius further out: that gap is the whole bug for a large cluster.
    CHECK_NEAR(asset::nearest_point_distance(screen, radius, scale), distance, 1.0e-4);
    CHECK_NEAR(asset::compute_draw_distance(screen, radius, scale), distance + radius, 1.0e-4);

 // A 1 m crate and a 128 m building get different screen-size thresholds for
 // the same distance, yet both convert back to the same switch distance.
    const f32 small_screen = asset::screen_size_for_distance(distance, 0.5f, scale);
    const f32 large_screen = asset::screen_size_for_distance(distance, 128.0f, scale);
    CHECK(small_screen != large_screen);
    CHECK_NEAR(asset::nearest_point_distance(small_screen, 0.5f, scale), distance, 1.0e-3);
    CHECK_NEAR(asset::nearest_point_distance(large_screen, 128.0f, scale), distance, 1.0e-3);

 // The centre-measured pair is off by the radius in both directions.
    CHECK_NEAR(asset::compute_draw_distance(large_screen, 128.0f, scale), distance + 128.0f, 1.0e-2);
}

TEST_CASE(lod_screen_size_threshold_never_packs_below_the_floor) {
    const f32 floor = asset::kMinLodScreenSize;
    CHECK_NEAR(floor, 1.0f / 1024.0f, 1.0e-9);

 // Zero and negative are the values that read as "no threshold at all".
    CHECK(asset::clamp_lod_screen_size(0.0f) == floor);
    CHECK(asset::clamp_lod_screen_size(-3.0f) == floor);
 // An unmeasurable threshold is treated as the smallest trustworthy one,
 // not as unbounded (both sides of the split would draw).
    CHECK(asset::clamp_lod_screen_size(std::nanf("")) == floor);
    CHECK(asset::clamp_lod_screen_size(std::numeric_limits<f32>::infinity()) == floor);
 // Above the floor the value is returned untouched.
    CHECK(asset::clamp_lod_screen_size(floor) == floor);
    CHECK_NEAR(asset::clamp_lod_screen_size(0.01f), 0.01f, 1.0e-9);
    CHECK_NEAR(asset::clamp_lod_screen_size(0.5f), 0.5f, 1.0e-9);

 // A 1 mm crate 1 km away derives a threshold below the floor, so the clamp
 // is what keeps the split live.
    const f32 raw = asset::screen_size_for_distance(1000.0f, 0.001f, 0.5f);
    CHECK(raw < floor);
    CHECK(asset::clamp_lod_screen_size(raw) == floor);
 // ... and the floored threshold still reads back as a finite switch point.
    const f32 floored = asset::clamp_lod_screen_size(raw);
    CHECK(asset::nearest_point_distance(floored, 0.001f, 0.5f) > 0.0f);
    CHECK(std::isfinite(asset::nearest_point_distance(floored, 0.001f, 0.5f)));
}

TEST_CASE(lod_screen_size_for_distance_refuses_unmeasurable_switch_points) {
 // A non-positive distance disables the threshold, like a feature flag that
 // is off; a value the caller cannot interpret must not become one.
    CHECK(asset::screen_size_for_distance(0.0f, 1.0f, 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(-5.0f, 1.0f, 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(std::nanf(""), 1.0f, 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, 0.0f, 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, -1.0f, 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, std::nanf(""), 0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, 1.0f, 0.0f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, 1.0f, -0.5f) == 0.0f);
    CHECK(asset::screen_size_for_distance(10.0f, 1.0f, std::nanf("")) == 0.0f);

    CHECK(asset::nearest_point_distance(0.0f, 1.0f, 0.5f) == 0.0f);
    CHECK(asset::nearest_point_distance(-0.1f, 1.0f, 0.5f) == 0.0f);
    CHECK(asset::nearest_point_distance(std::nanf(""), 1.0f, 0.5f) == 0.0f);
    CHECK(asset::nearest_point_distance(0.1f, 0.0f, 0.5f) == 0.0f);
    CHECK(asset::nearest_point_distance(0.1f, 1.0f, 0.0f) == 0.0f);
 // A sphere whose centre is nearer than its own radius never yields a
 // negative gap: the nearest surface touches the camera.
    CHECK(asset::nearest_point_distance(4.0f, 5.0f, 0.5f) == 0.0f);

 // The v1 currency and the selection path are untouched.
    CHECK_NEAR(asset::compute_draw_distance(0.1f, 1.0f, 0.5f), 10.0, 1.0e-5);
    CHECK_NEAR(asset::compute_screen_size({0.0f, 0.0f, 0.0f}, 1.0f, {0.0f, 0.0f, 10.0f}, 0.5f), 0.1,
               1.0e-6);
    std::vector<asset::CookedMeshLod> lods{
        make_lod(0, 24, 0, 36, 0, 1, 1.0f),
        make_lod(24, 12, 36, 18, 1, 1, 0.5f),
        make_lod(36, 6, 54, 9, 2, 1, 0.25f),
    };
    CHECK(asset::select_lod_level(lods, 0.24f) == 2);
    CHECK(asset::select_lod_level(lods, 0.5f) == 0);
}