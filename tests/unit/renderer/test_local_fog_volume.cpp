// CPU contract tests for local fog volumes: the 112-byte record, validation, per-view sort and
// capacity, tile planes and lists, the analytic radial/height integrals against numeric
// quadrature, coverage/phase, start clipping and far-to-near ray composition. No device required.

#include "gpu_test_context.h"
#include "test_framework.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/LocalFogSplatPass.h"
#include "whale/renderer/LocalFogVolume.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::local_fog;

namespace {

constexpr f32 kTolerance = 2.0e-3f;
constexpr f32 kTestPi = 3.14159265358979323846f;

Volume make_volume(Vec3 center, f32 radius = 1.0f) {
    Volume volume;
    volume.center = center;
    volume.scale = radius;
    volume.radial_extinction = 1.0f;
    return volume;
}

// Midpoint quadrature over [a, b].
template<typename Function> f32 integrate(f32 a, f32 b, int steps, Function function) {
    const f32 width = (b - a) / static_cast<f32>(steps);
    f32 sum = 0.0f;
    for (int i = 0; i < steps; ++i) {
        sum += function(a + (static_cast<f32>(i) + 0.5f) * width) * width;
    }
    return sum;
}

// Numeric radial optical depth for `1 - r^2` in unit-sphere space, normalized by 3/4 so a
// centre chord integrates to extinction * scale.
f32 numeric_radial_depth(const Volume& volume, Vec3 origin, Vec3 direction, f32 start, f32 max_distance) {
    const f32 scale = volume.scale;
    return integrate(start, max_distance, 40000, [&](f32 t) {
        const Vec3 world = origin + direction * t;
        const Vec3 relative = world - volume.center;
        const Vec3 unit =
            Vec3(dot(relative, volume.axis_x), dot(relative, volume.axis_y), dot(relative, volume.axis_z)) /
            scale;
        const f32 density = 1.0f - length_squared(unit);
        return density > 0.0f ? volume.radial_extinction * 0.75f * density : 0.0f;
    });
}

// Numeric height optical depth over the authored local height axis.
f32 numeric_height_depth(const Volume& volume, Vec3 origin, Vec3 direction, f32 start, f32 max_distance) {
    return integrate(start, max_distance, 40000, [&](f32 t) {
        const Vec3 world = origin + direction * t;
        const f32 local_height = dot(world - volume.center, volume.axis_z) - volume.height_offset;
        return volume.height_extinction *
               std::exp(std::clamp(-volume.height_falloff * local_height, -80.0f, 80.0f));
    });
}

Vec3 expected_lighting(const Volume& volume, Vec3 direction, const RayLighting& lighting) {
    const f32 phase = phase_hg(-volume.phase_g, dot(direction, normalize(lighting.to_light)));
    return lighting.sun_color * phase + Vec3(lighting.ambient);
}

} // namespace

TEST_CASE(local_fog_record_layout_and_validation) {
    CHECK(sizeof(Record) == 112u);
    CHECK(offsetof(Record, center_scale) == 0u);
    CHECK(offsetof(Record, axis_x_start) == 16u);
    CHECK(offsetof(Record, axis_y_offset) == 32u);
    CHECK(offsetof(Record, axis_z_priority) == 48u);
    CHECK(offsetof(Record, extinction_phase) == 64u);
    CHECK(offsetof(Record, albedo) == 80u);
    CHECK(offsetof(Record, emissive) == 96u);

    Volume volume = make_volume(Vec3(0.0f, 0.0f, 0.0f));
    CHECK(valid(volume));

    volume.radial_extinction = 0.0f;
    CHECK(!valid(volume)); // no extinction never contributes
    volume.height_extinction = 1.0f;
    CHECK(valid(volume));
    volume.height_extinction = -1.0f;
    CHECK(!valid(volume));
    volume.height_extinction = 0.0f;
    volume.radial_extinction = -0.5f;
    CHECK(!valid(volume));
    volume.radial_extinction = 1.0f;

    volume.scale = 0.0f;
    CHECK(!valid(volume));
    volume.scale = 1.0f;
    volume.center.x = std::nanf("");
    CHECK(!valid(volume));
}

TEST_CASE(local_fog_pack_record_orthonormalizes_and_clamps) {
    Volume volume = make_volume(Vec3(1.0f, 2.0f, 3.0f), 4.0f);
    volume.axis_x = Vec3(2.0f, 1.0f, 0.0f);
    volume.axis_y = Vec3(0.0f, 1.0f, 0.0f);
    volume.axis_z = Vec3(0.0f, 0.0f, 2.0f);
    volume.start_distance = -5.0f;
    volume.height_offset = 0.7f;
    volume.height_falloff = 0.0f;
    volume.phase_g = 0.35f;
    volume.sort_priority = 7u;

    const Record record = pack_record(volume);
    const Vec3 axis_x = record.axis_x_start.xyz();
    const Vec3 axis_y = record.axis_y_offset.xyz();
    const Vec3 axis_z = record.axis_z_priority.xyz();
    CHECK_NEAR(length(axis_x), 1.0f, 1.0e-4f);
    CHECK_NEAR(length(axis_y), 1.0f, 1.0e-4f);
    CHECK_NEAR(length(axis_z), 1.0f, 1.0e-4f);
    CHECK_NEAR(dot(axis_x, axis_y), 0.0f, 1.0e-4f);
    CHECK_NEAR(dot(axis_x, axis_z), 0.0f, 1.0e-4f);
    CHECK_NEAR(dot(axis_y, axis_z), 0.0f, 1.0e-4f);
    CHECK_NEAR(axis_z.z, 1.0f, 1.0e-4f); // authored height axis is preserved
    CHECK_NEAR(record.center_scale.w, 4.0f, 1.0e-5f);
    CHECK_NEAR(record.axis_x_start.w, 0.0f, 1.0e-6f); // negative start clamps to zero
    CHECK_NEAR(record.axis_y_offset.w, 0.7f, 1.0e-5f);
    CHECK_NEAR(record.axis_z_priority.w, 7.0f, 1.0e-5f);
    CHECK_NEAR(record.extinction_phase.z, 0.01f, 1.0e-6f); // falloff floor
    CHECK_NEAR(record.extinction_phase.w, 0.35f, 1.0e-5f);

    Volume invalid = make_volume(Vec3(0.0f, 0.0f, 0.0f));
    invalid.radial_extinction = 0.0f;
    const Record empty = pack_record(invalid);
    CHECK_NEAR(empty.center_scale.w, 0.0f, 0.0f);
    CHECK_NEAR(empty.extinction_phase.x, 0.0f, 0.0f);
}

TEST_CASE(local_fog_global_start_and_view_distance) {
    CHECK_NEAR(global_start_distance(0.0f), 0.1f, 1.0e-6f);
    CHECK_NEAR(global_start_distance(-30.0f), 0.1f, 1.0e-6f);
    CHECK_NEAR(global_start_distance(25.0f), 25.0f, 1.0e-6f);
    CHECK_NEAR(global_start_distance(std::nanf("")), 10.0f, 1.0e-6f);

    View empty;
    CHECK(empty.empty());
    CHECK_NEAR(view_start_distance(empty, 10.0f), 10.0f, 1.0e-6f);
    CHECK_NEAR(view_start_distance(empty, 4.0f), 4.0f, 1.0e-6f);

    const Volume volumes[] = {
        make_volume(Vec3(0.0f, 0.0f, -20.0f), 2.0f),
        make_volume(Vec3(0.0f, 0.0f, -8.0f), 1.0f),
    };
    ViewCamera camera;
    View view;
    build_view(volumes, 2, camera, 1280, 720, 64, 8, view);
    CHECK(view.record_count == 2u);
    // min(max(start, distance - scale)) over the volumes: 7 m for the near volume (camera at the
    // origin, centre 8 m away, radius 1 m).
    CHECK_NEAR(view.depth_bound_start, 7.0f, 1.0e-4f);
    CHECK_NEAR(view_start_distance(view, 10.0f), 10.0f, 1.0e-4f);
    CHECK_NEAR(view_start_distance(view, 3.0f), 7.0f, 1.0e-4f);
}

TEST_CASE(local_fog_sort_priority_then_distance_descending) {
    // Priorities 0/5/0 and view distances 9/5/2. Descending key: priority 5 first, then the
    // farther priority-0 volume, then the nearer one.
    Volume volumes[3] = {
        make_volume(Vec3(0.0f, 0.0f, -2.0f), 1.0f),
        make_volume(Vec3(0.0f, 0.0f, -5.0f), 1.0f),
        make_volume(Vec3(0.0f, 0.0f, -9.0f), 1.0f),
    };
    volumes[1].sort_priority = 5u;

    View view;
    build_view(volumes, 3, ViewCamera{}, 1280, 720, 64, 8, view);
    REQUIRE(view.record_count == 3u);
    CHECK_NEAR(view.records[0].center_scale.z, -5.0f, 1.0e-5f);
    CHECK_NEAR(view.records[0].axis_z_priority.w, 5.0f, 1.0e-5f);
    CHECK_NEAR(view.records[1].center_scale.z, -9.0f, 1.0e-5f);
    CHECK_NEAR(view.records[1].axis_z_priority.w, 0.0f, 1.0e-5f);
    CHECK_NEAR(view.records[2].center_scale.z, -2.0f, 1.0e-5f);
}

TEST_CASE(local_fog_capacity_discards_sorted_head) {
    Volume volumes[10];
    for (u32 i = 0; i < 10u; ++i) {
        volumes[i] = make_volume(Vec3(0.0f, 0.0f, -static_cast<f32>(i + 1u)), 0.5f);
    }

    View view;
    build_view(volumes, 10, ViewCamera{}, 1280, 720, 64, 8, view);
    CHECK(view.max_per_tile == 8u);
    CHECK(view.record_count == 8u);
    // The sorted head (the farthest two) is discarded; the tail keeps distances 8..1.
    CHECK_NEAR(view.records[0].center_scale.z, -8.0f, 1.0e-5f);
    CHECK_NEAR(view.records[7].center_scale.z, -1.0f, 1.0e-5f);

    // A request above the fixed tile stride clamps to kMaxVolumesPerTile instead of overflowing
    // the per-tile list.
    View clamped;
    build_view(volumes, 10, ViewCamera{}, 1280, 720, 64, 16, clamped);
    CHECK(clamped.max_per_tile == kMaxVolumesPerTile);
    CHECK(clamped.record_count == kMaxVolumesPerTile);
    for (u32 tile = 0; tile < clamped.tiles_x * clamped.tiles_y; ++tile) {
        CHECK(clamped.tiles[tile * (1u + clamped.max_per_tile)] <= clamped.max_per_tile);
    }
}

TEST_CASE(local_fog_tile_planes_classify_spheres) {
    ViewCamera camera;
    camera.position = Vec3(0.0f, 0.0f, 0.0f);
    camera.forward = Vec3(0.0f, 0.0f, -1.0f);
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    camera.near_plane = 0.1f;

    const auto planes = tile_planes(camera, 0, 0, 100, 100, 100);
    CHECK(sphere_visible(planes.data(), planes.size(), Vec3(0.0f, 0.0f, -10.0f), 0.5f));
    CHECK(sphere_visible(planes.data(), planes.size(), Vec3(-5.0f, 0.0f, -20.0f), 1.0f));
    CHECK(!sphere_visible(planes.data(), planes.size(), Vec3(0.0f, 0.0f, 10.0f), 0.5f));
    CHECK(!sphere_visible(planes.data(), planes.size(), Vec3(-20.0f, 0.0f, -10.0f), 1.0f));
    CHECK(!sphere_visible(planes.data(), planes.size(), Vec3(0.0f, 20.0f, -10.0f), 1.0f));
    CHECK(!sphere_visible(planes.data(), planes.size(), Vec3(0.0f, 0.0f, -0.05f), 0.01f));
    CHECK(sphere_visible(planes.data(), planes.size(), Vec3(0.0f, 0.0f, -0.2f), 0.01f));

    CHECK(sphere_visible(nullptr, 0, Vec3(100.0f, 100.0f, 100.0f), 1.0f));
    const Plane disabled{};
    CHECK(sphere_visible(&disabled, 1, Vec3(100.0f, 100.0f, 100.0f), 1.0f));
}

TEST_CASE(local_fog_a_volume_the_camera_is_inside_survives_the_tile_planes) {

    // near plane, because "the sphere is always culled even though the camera may still be inside the
    // volume". Whale's tile planes have the same defect: the near plane rejects a volume whose centre
    // sits closer to the eye than near_plane, so a small fog volume disappears the moment the camera
    // walks into it and reappears past the near plane. build_view() now keeps a volume the camera is
    // inside regardless of the plane test.
    ViewCamera camera;
    camera.position = Vec3(0.0f, 0.0f, 0.0f);
    camera.forward = Vec3(0.0f, 0.0f, -1.0f);
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    camera.near_plane = 0.1f;

    // Beside the eye, not in front of it: the centre is at depth zero and the radius does not reach
    // back to the near plane, so the plane test alone culls it (see the -0.05 case above).
    const Volume enclosed = make_volume(Vec3(0.05f, 0.0f, 0.0f), 0.06f);
    Volume volumes[] = {enclosed};
    View view;
    build_view(volumes, 1, camera, 1280, 720, 64, 8, view);

    // The volume is kept in the record list, and at least one tile lists it.
    CHECK(view.record_count >= 1u);
    CHECK(view.record_source[0] == 0u);
    u32 listed_tiles = 0u;
    for (u32 tile = 0; tile < view.tiles_x * view.tiles_y; ++tile) {
        const u32 base = tile * (1u + view.max_per_tile);
        if (base < view.tiles.storage_size() && view.tiles[base] > 0u) {
            ++listed_tiles;
        }
    }
    CHECK(listed_tiles > 0u);

    // A volume the camera is not inside still has to pass the plane test: the same volume moved past
    // the near plane is culled, so the fix is not "never cull near the camera".
    Volume far[] = {make_volume(Vec3(0.0f, 0.0f, -0.05f), 0.01f)};
    View far_view;
    build_view(far, 1, camera, 1280, 720, 64, 8, far_view);
    u32 far_listed = 0u;
    for (u32 tile = 0; tile < far_view.tiles_x * far_view.tiles_y; ++tile) {
        const u32 base = tile * (1u + far_view.max_per_tile);
        if (base < far_view.tiles.storage_size() && far_view.tiles[base] > 0u) {
            ++far_listed;
        }
    }
    CHECK(far_listed == 0u);
}

TEST_CASE(local_fog_tile_lists_encode_counts_and_indices) {
    ViewCamera camera;
    camera.forward = Vec3(0.0f, 0.0f, -1.0f);
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);

    const Volume volumes[] = {
        make_volume(Vec3(-2.0f, 0.0f, -10.0f), 1.0f),
        make_volume(Vec3(2.0f, 0.0f, -10.0f), 1.0f),
    };
    View view;
    build_view(volumes, 2, camera, 128, 64, 64, 8, view);
    REQUIRE(view.record_count == 2u);
    CHECK(view.tiles_x == 2u);
    CHECK(view.tiles_y == 1u);
    CHECK(view.tile_pixel_size == 64u);

    const u32 stride = 1u + view.max_per_tile;
    // Equal priority and distance: the packed index breaks the tie, so the right volume (index 1)
    // is record 0 and the left volume (index 0) is record 1.
    CHECK_NEAR(view.records[0].center_scale.x, 2.0f, 1.0e-5f);
    CHECK_NEAR(view.records[1].center_scale.x, -2.0f, 1.0e-5f);
    CHECK(view.tiles[0u * stride] == 1u);
    CHECK(view.tiles[0u * stride + 1u] == 1u); // left tile -> left volume record
    CHECK(view.tiles[1u * stride] == 1u);
    CHECK(view.tiles[1u * stride + 1u] == 0u); // right tile -> right volume record
    CHECK(view.tiles[0u * stride + 2u] == 0u);
}

TEST_CASE(local_fog_radial_integral_matches_quadrature) {
    Volume volume = make_volume(Vec3(0.0f, 0.0f, 0.0f), 2.0f);
    volume.radial_extinction = 0.5f;

    const Medium full =
        integrate_volume(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 12.0f, 0.0f);
    CHECK_NEAR(full.radial_optical_depth, 1.0f, 1.0e-4f);
    CHECK_NEAR(full.radial_optical_depth,
               numeric_radial_depth(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 4.0f, 8.0f),
               kTolerance);

    const Medium clipped =
        integrate_volume(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 12.0f, 5.0f);
    CHECK_NEAR(clipped.radial_optical_depth, 0.84375f, 1.0e-4f);
    CHECK_NEAR(clipped.radial_optical_depth,
               numeric_radial_depth(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 5.0f, 8.0f),
               kTolerance);

    // Before the sphere, past the sphere, and a negative start all produce no medium.
    CHECK_NEAR(integrate_volume(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 3.0f, 0.0f)
                   .radial_optical_depth,
               0.0f, 1.0e-6f);
    CHECK_NEAR(integrate_volume(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 12.0f, 9.0f)
                   .radial_optical_depth,
               0.0f, 1.0e-6f);
    CHECK_NEAR(integrate_volume(volume, Vec3(-6.0f, 0.0f, 0.0f), Vec3(-1.0f, 0.0f, 0.0f), 12.0f, 0.0f)
                   .radial_optical_depth,
               0.0f, 1.0e-6f);
}

TEST_CASE(local_fog_height_integral_matches_quadrature) {
    Volume volume;
    volume.center = Vec3(0.0f, 0.0f, 0.0f);
    volume.scale = 10.0f;
    volume.radial_extinction = 0.0f;
    volume.height_extinction = 0.7f;
    volume.height_falloff = 0.2f;
    volume.height_offset = -0.3f;

    const Vec3 origin(0.0f, 0.0f, 0.0f);
    const Vec3 direction = normalize(Vec3(1.0f, 0.0f, 1.0f));
    const Medium medium = integrate_volume(volume, origin, direction, 3.0f, 0.0f);
    CHECK(medium.height_optical_depth > 0.0f);
    CHECK_NEAR(medium.height_optical_depth, numeric_height_depth(volume, origin, direction, 0.0f, 3.0f),
               kTolerance);

    // A horizontal ray has zero local-Z slope: optical depth is density * world length.
    Volume horizontal = volume;
    horizontal.scale = 40.0f;
    const Medium flat =
        integrate_volume(horizontal, Vec3(-1.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 2.0f, 0.0f);
    CHECK_NEAR(flat.height_optical_depth, 0.7f * std::exp(-0.2f * 0.3f) * 2.0f, 1.0e-4f);
}

TEST_CASE(local_fog_coverage_combines_transmittances) {
    Volume volume = make_volume(Vec3(0.0f, 0.0f, 0.0f), 1.0f);
    volume.radial_extinction = 0.8f;
    volume.height_extinction = 0.4f;
    volume.height_falloff = 0.5f;
    volume.height_offset = 0.1f;

    const Medium medium =
        integrate_volume(volume, Vec3(-2.0f, 0.2f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 4.0f, 0.0f);
    const f32 radial_transmittance = std::exp(-medium.radial_optical_depth);
    const f32 height_transmittance = std::exp(-medium.height_optical_depth);
    // The two transmittances intersect, exactly the reference's `1 - (1 - Tr)(1 - Th)`: coverage
    // is the product of the two single-mode coverages and never exceeds the weaker one.
    const f32 coverage = (1.0f - radial_transmittance) * (1.0f - height_transmittance);
    CHECK_NEAR(medium.coverage, coverage, 1.0e-5f);
    CHECK_NEAR(medium.optical_depth, -std::log(1.0f - coverage), 1.0e-5f);
    CHECK_NEAR(medium.coverage, 1.0f - std::exp(-medium.optical_depth), 1.0e-5f);
    CHECK(medium.coverage < std::min(1.0f - radial_transmittance, 1.0f - height_transmittance));
}

TEST_CASE(local_fog_phase_is_normalized_henyey_greenstein) {
    CHECK_NEAR(phase_hg(0.0f, 1.0f), 1.0f / (4.0f * kTestPi), 1.0e-6f);
    CHECK_NEAR(phase_hg(0.0f, -1.0f), 1.0f / (4.0f * kTestPi), 1.0e-6f);
    CHECK_NEAR(phase_hg(std::nanf(""), 0.3f), 1.0f / (4.0f * kTestPi), 1.0e-6f);

    const f32 forward = phase_hg(0.6f, 1.0f);
    const f32 side = phase_hg(0.6f, 0.0f);
    const f32 backward = phase_hg(0.6f, -1.0f);
    CHECK(forward > side);
    CHECK(side > backward);

    // Integral over the sphere: 2*pi * integral_{-1}^{1} p(cos) dcos == 1.
    for (const f32 g : {0.0f, 0.4f, -0.6f}) {
        const f32 norm =
            2.0f * kTestPi * integrate(-1.0f, 1.0f, 20000, [&](f32 cosine) { return phase_hg(g, cosine); });
        CHECK_NEAR(norm, 1.0f, 1.0e-3f);
    }
}

TEST_CASE(local_fog_ray_result_matches_single_volume_integral) {
    Volume volume = make_volume(Vec3(0.0f, 0.0f, 0.0f), 2.0f);
    volume.radial_extinction = 0.5f;
    volume.albedo = Vec3(0.8f, 0.6f, 0.5f);
    volume.emissive = Vec3(0.05f, 0.02f, 0.01f);
    volume.phase_g = 0.4f;

    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 2.0f, 3.0f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);
    lighting.ambient = 0.25f;

    const Vec3 origin(-6.0f, 0.0f, 0.0f);
    const Vec3 direction(1.0f, 0.0f, 0.0f);
    const Medium medium = integrate_volume(volume, origin, direction, 12.0f, 0.0f);
    const Vec3 expected =
        (volume.albedo * expected_lighting(volume, direction, lighting) + volume.emissive) * medium.coverage;

    const RayResult result = evaluate_ray(&volume, 1, origin, direction, 12.0f, lighting, 0.0f);
    CHECK_NEAR(result.transmittance, 1.0f - medium.coverage, 1.0e-5f);
    CHECK_NEAR(result.in_scattering.x, expected.x, kTolerance);
    CHECK_NEAR(result.in_scattering.y, expected.y, kTolerance);
    CHECK_NEAR(result.in_scattering.z, expected.z, kTolerance);
}

TEST_CASE(local_fog_ray_composition_is_far_to_near) {
    Volume near = make_volume(Vec3(0.0f, 0.0f, 0.0f), 1.0f);
    near.albedo = Vec3(0.9f, 0.4f, 0.2f);
    near.emissive = Vec3(0.01f, 0.0f, 0.0f);
    Volume far = make_volume(Vec3(0.0f, 0.0f, -5.0f), 1.0f);
    far.albedo = Vec3(0.2f, 0.5f, 0.9f);

    RayLighting lighting;
    lighting.sun_color = Vec3(0.8f, 0.9f, 1.0f);
    lighting.to_light = Vec3(1.0f, 0.0f, 0.0f);
    lighting.ambient = 0.1f;

    const Vec3 origin(0.0f, 0.0f, 10.0f);
    const Vec3 direction(0.0f, 0.0f, -1.0f);
    const Volume volumes[] = {near, far};

    const Medium near_medium = integrate_volume(near, origin, direction, 20.0f, 0.0f);
    const Medium far_medium = integrate_volume(far, origin, direction, 20.0f, 0.0f);
    const Vec3 near_light =
        (near.albedo * expected_lighting(near, direction, lighting) + near.emissive) * near_medium.coverage;
    const Vec3 far_light =
        (far.albedo * expected_lighting(far, direction, lighting) + far.emissive) * far_medium.coverage;

    const RayResult result = evaluate_ray(volumes, 2, origin, direction, 20.0f, lighting, 0.0f);
    const Vec3 expected = far_light * (1.0f - near_medium.coverage) + near_light;
    CHECK_NEAR(result.in_scattering.x, expected.x, kTolerance);
    CHECK_NEAR(result.in_scattering.y, expected.y, kTolerance);
    CHECK_NEAR(result.in_scattering.z, expected.z, kTolerance);
    CHECK_NEAR(result.transmittance, (1.0f - far_medium.coverage) * (1.0f - near_medium.coverage), 1.0e-5f);
}

TEST_CASE(local_fog_ray_global_and_authored_start_clip) {
    Volume near = make_volume(Vec3(0.0f, 0.0f, 0.0f), 1.0f);
    Volume far = make_volume(Vec3(0.0f, 0.0f, -5.0f), 1.0f);
    const Volume volumes[] = {near, far};
    const Vec3 origin(0.0f, 0.0f, 10.0f);
    const Vec3 direction(0.0f, 0.0f, -1.0f);
    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 1.0f, 1.0f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);

    // Global start beyond every volume leaves the ray untouched.
    const RayResult clipped = evaluate_ray(volumes, 2, origin, direction, 20.0f, lighting, 100.0f);
    CHECK_NEAR(clipped.in_scattering.x, 0.0f, 0.0f);
    CHECK_NEAR(clipped.transmittance, 1.0f, 0.0f);

    // The authored start on the near volume lands beyond its exit (ray distance 9..11 m), so
    // only the far volume contributes.
    Volume authored = near;
    authored.start_distance = 12.0f;
    const Volume authored_volumes[] = {authored, far};
    const Medium far_medium = integrate_volume(far, origin, direction, 20.0f, 0.0f);
    const Vec3 far_light =
        (far.albedo * expected_lighting(far, direction, lighting) + far.emissive) * far_medium.coverage;

    const RayResult result = evaluate_ray(authored_volumes, 2, origin, direction, 20.0f, lighting, 0.0f);
    CHECK_NEAR(result.transmittance, 1.0f - far_medium.coverage, 1.0e-5f);
    CHECK_NEAR(result.in_scattering.x, far_light.x, kTolerance);
}

TEST_CASE(local_fog_splat_pixel_matches_tile_scoped_ray) {
    ViewCamera camera;
    camera.forward = Vec3(0.0f, 0.0f, -1.0f);
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    const Volume volumes[] = {
        make_volume(Vec3(-2.0f, 0.0f, -10.0f), 1.0f),
        make_volume(Vec3(2.0f, 0.0f, -10.0f), 1.0f),
    };
    View view;
    build_view(volumes, 2, camera, 128, 64, 64, 8, view);
    REQUIRE(view.record_count == 2u);

    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 0.8f, 0.6f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);
    lighting.ambient = 0.25f;
    const Vec3 origin{0.0f, 0.0f, 0.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};

    // Left tile sees only volumes[0]; right tile sees only volumes[1].
    const RayResult left = splat_pixel(volumes, view, origin, direction, 100.0f, lighting, 0.0f, 10u, 10u);
    const RayResult left_expected = evaluate_ray(volumes, 1u, origin, direction, 100.0f, lighting, 0.0f);
    CHECK_NEAR(left.transmittance, left_expected.transmittance, 1.0e-5f);
    CHECK_NEAR(left.in_scattering.x, left_expected.in_scattering.x, 1.0e-5f);

    const RayResult right = splat_pixel(volumes, view, origin, direction, 100.0f, lighting, 0.0f, 100u, 10u);
    const RayResult right_expected = evaluate_ray(&volumes[1], 1u, origin, direction, 100.0f, lighting, 0.0f);
    CHECK_NEAR(right.transmittance, right_expected.transmittance, 1.0e-5f);
    CHECK_NEAR(right.in_scattering.x, right_expected.in_scattering.x, 1.0e-5f);

    // Out-of-range pixels clamp into the last tile instead of indexing past the array.
    const RayResult clamped =
        splat_pixel(volumes, view, origin, direction, 100.0f, lighting, 0.0f, 100000u, 100000u);
    CHECK(std::isfinite(clamped.in_scattering.x));
    CHECK(std::isfinite(clamped.transmittance));
}

namespace {

f32 splat_half_to_float(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16u;
    const u32 exponent = (half >> 10u) & 0x1fu;
    const u32 mantissa = half & 0x03ffu;
    const u32 bits = exponent == 0u
                         ? sign | (mantissa << 13u)
                         : (exponent == 31u ? sign | 0x7f800000u | (mantissa << 13u)
                                            : sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

} // namespace

TEST_CASE(gpu_local_fog_frame_graph_splat_pass_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_frame_graph_splat_pass_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("gpu_local_fog_frame_graph_splat_pass_matches_cpu",
                          "compute or RGBA16F unsupported");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("lfv_splat_test.comp.spv");
    REQUIRE(!spirv.empty());
    LocalFogSplatPass pass;
    REQUIRE(pass.create(device, spirv));
    CHECK(pass.valid());

    Volume volume;
    volume.center = Vec3(0.0f, 0.0f, -10.0f);
    volume.scale = 2.0f;
    volume.radial_extinction = 0.15f;
    volume.height_extinction = 0.08f;
    volume.height_falloff = 0.05f;
    volume.albedo = Vec3(1.0f, 0.9f, 0.8f);
    REQUIRE(valid(volume));

    const Vec3 origin{0.0f, 0.0f, 0.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    ViewCamera camera;
    camera.position = origin;
    camera.forward = direction;
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    const Volume volumes[] = {volume};
    View view;
    build_view(volumes, 1u, camera, device.width(), device.height(), 64u, 8u, view);
    REQUIRE(view.record_count == 1u);

    FrameGraph graph(device);
    const TextureHandle target = pass.add_pass(graph, view, origin, direction, Vec3(1.0f, 0.8f, 0.6f),
                                               Vec3(0.0f, 1.0f, 0.0f), 0.25f, 100.0f, 0.0f);
    REQUIRE(target != FrameGraph::kInvalid);
    graph.add_side_effect(target);
    graph.compile();
    CHECK(graph.pass_count() == 1u);

    REQUIRE(device.begin_frame());
    graph.set_backbuffer(device.backbuffer());
    graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();

    const u64 bytes = static_cast<u64>(device.width()) * device.height() * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.begin_frame());
    REQUIRE(device.capture_texture(*graph.texture(target), *staging));
    device.end_frame();
    device.wait_idle();

    std::vector<u16> pixels(static_cast<usize>(bytes) / sizeof(u16));
    REQUIRE(staging->read(pixels.data(), bytes));

    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 0.8f, 0.6f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);
    lighting.ambient = 0.25f;
    const RayResult expected = splat_pixel(volumes, view, origin, direction, 100.0f, lighting, 0.0f, 0u, 0u);
    const f32 expected_coverage = 1.0f - expected.transmittance;
    REQUIRE(expected_coverage > 0.01f);
    CHECK(std::abs(splat_half_to_float(pixels[3u]) - expected_coverage) < 3.0e-3f);
    CHECK(std::abs(splat_half_to_float(pixels[0u]) - expected.in_scattering.x) < 3.0e-3f);
}

TEST_CASE(gpu_local_fog_splat_calibrated_gain_scales_rgb_only) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_calibrated_gain_scales_rgb_only");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("gpu_local_fog_splat_calibrated_gain_scales_rgb_only",
                          "compute or RGBA16F unsupported");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("lfv_splat_test.comp.spv");
    REQUIRE(!spirv.empty());
    LocalFogSplatPass pass;
    REQUIRE(pass.create(device, spirv));

    Volume volume;
    volume.center = Vec3(0.0f, 0.0f, -10.0f);
    volume.scale = 2.0f;
    volume.radial_extinction = 0.15f;
    volume.height_extinction = 0.08f;
    volume.height_falloff = 0.05f;
    volume.albedo = Vec3(1.0f, 0.9f, 0.8f);
    REQUIRE(valid(volume));
    const Vec3 origin{0.0f, 0.0f, 0.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    ViewCamera camera;
    camera.position = origin;
    camera.forward = direction;
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    const Volume volumes[] = {volume};
    View view;
    build_view(volumes, 1u, camera, device.width(), device.height(), 64u, 8u, view);
    REQUIRE(view.record_count == 1u);

    FrameGraph graph(device);
    const TextureHandle target = pass.add_pass(graph, view, origin, direction, Vec3(1.0f, 0.8f, 0.6f),
                                               Vec3(0.0f, 1.0f, 0.0f), 0.25f, 100.0f, 0.0f, 0.5f);
    REQUIRE(target != FrameGraph::kInvalid);
    graph.add_side_effect(target);
    graph.compile();
    REQUIRE(device.begin_frame());
    graph.set_backbuffer(device.backbuffer());
    graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();

    const u64 bytes = static_cast<u64>(device.width()) * device.height() * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.begin_frame());
    REQUIRE(device.capture_texture(*graph.texture(target), *staging));
    device.end_frame();
    device.wait_idle();
    std::vector<u16> pixels(static_cast<usize>(bytes) / sizeof(u16));
    REQUIRE(staging->read(pixels.data(), bytes));

    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 0.8f, 0.6f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);
    lighting.ambient = 0.25f;
    const RayResult expected = splat_pixel(volumes, view, origin, direction, 100.0f, lighting, 0.0f, 0u, 0u);
    CHECK(std::abs(splat_half_to_float(pixels[0u]) - expected.in_scattering.x * 0.5f) < 3.0e-3f);
    CHECK(std::abs(splat_half_to_float(pixels[3u]) - (1.0f - expected.transmittance)) < 3.0e-3f);
}
