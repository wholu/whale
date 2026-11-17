#include "cluster/ClusterGrid.h"
#include "cluster/ShadowAtlas.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

using namespace whale;
using namespace whale::renderer::cluster;

namespace {

// Independent oracle for a cluster: clamp the light centre to the box and compare squared
// distance. Deliberately not cluster::light_reaches_aabb, so the test does not validate the module
// with itself.
bool reference_touches(const ClusterLight& light, const ClusterAabb& aabb) {
    const f32 range = light.position_range.w;
    if (!(range > 0.0f)) {
        return false;
    }
    const f32 cx = std::clamp(light.position_range.x, aabb.min_point.x, aabb.max_point.x);
    const f32 cy = std::clamp(light.position_range.y, aabb.min_point.y, aabb.max_point.y);
    const f32 cz = std::clamp(light.position_range.z, aabb.min_point.z, aabb.max_point.z);
    const f32 dx = light.position_range.x - cx;
    const f32 dy = light.position_range.y - cy;
    const f32 dz = light.position_range.z - cz;
    return dx * dx + dy * dy + dz * dz <= range * range;
}

std::vector<u32> reference_cluster(const ClusterAabb& aabb, const std::vector<ClusterLight>& lights) {
    std::vector<u32> result;
    for (usize index = 0; index < lights.size(); ++index) {
        if (reference_touches(lights[index], aabb)) {
            result.push_back(static_cast<u32>(index));
        }
    }
    return result;
}

// 200 deterministic point/spot lights in view space, 1-100 m out, ranges 1-9 m.
std::vector<ClusterLight> make_test_lights(u32 count) {
    std::vector<ClusterLight> lights;
    lights.reserve(count);
    u32 state = 0x12345678u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) / 16777216.0f;
    };
    for (u32 index = 0; index < count; ++index) {
        const f32 z = next() * 2.0f - 1.0f;
        const f32 angle = next() * 6.28318530718f;
        const f32 radius_xy = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const f32 distance = 1.0f + next() * 99.0f;
        const Vec3 position{std::cos(angle) * radius_xy * distance, std::sin(angle) * radius_xy * distance,
                            -distance};
        const f32 range = 1.0f + next() * 8.0f;
        if ((index % 5u) == 0u) {
            lights.push_back(make_spot_light(position, Vec3{0.0f, 0.0f, 1.0f}, range, 0.25f, 0.5f));
        } else {
            lights.push_back(make_point_light(position, range));
        }
    }
    return lights;
}

Mat4 test_projection() {
    return Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f);
}

} // namespace

TEST_CASE(cluster_grid_shape_and_slice_mapping) {
    const ClusterGridDesc desc;
    CHECK(desc.cluster_count() == 3456u);
    CHECK(desc.valid());
    CHECK(desc.render_width / desc.tiles_x == 120u);
    CHECK(desc.render_height / desc.tiles_y == 120u);

    const SliceMapping mapping = make_slice_mapping(desc.near_plane, desc.max_distance, desc.slices);
    CHECK_NEAR(slice_start_distance(mapping, 0, desc.slices), 0.1f, 1.0e-5f);
    CHECK_NEAR(slice_start_distance(mapping, desc.slices, desc.slices), 200.0f, 0.05f);

    // Every slice is the same ratio wider than the previous one.
    const f32 ratio =
        slice_start_distance(mapping, 1, desc.slices) / slice_start_distance(mapping, 0, desc.slices);
    for (u32 slice = 1; slice < desc.slices; ++slice) {
        const f32 local = slice_start_distance(mapping, slice, desc.slices) /
                          slice_start_distance(mapping, slice - 1u, desc.slices);
        CHECK_NEAR(local, ratio, 1.0e-4f);
    }

    const ClusterCoordinates top_left = find_cluster(desc, mapping, 0.5f, 0.5f, 0.11f);
    CHECK(top_left.tile_x == 0u);
    CHECK(top_left.tile_y == 0u);
    CHECK(top_left.slice == 0u);

    const ClusterCoordinates bottom_right = find_cluster(desc, mapping, 1919.5f, 1079.5f, 199.0f);
    CHECK(bottom_right.tile_x == 15u);
    CHECK(bottom_right.tile_y == 8u);
    CHECK(bottom_right.slice == 23u);

    CHECK(find_cluster(desc, mapping, 0.5f, 0.5f, 1.0e9f).slice == 23u);
    CHECK(find_cluster(desc, mapping, 0.5f, 0.5f, -5.0f).slice == 0u);
    CHECK(cluster_index(desc, {15u, 8u, 23u}) == 3455u);
}

TEST_CASE(cluster_grid_slices_match_boundaries) {
    const ClusterGridDesc desc;
    const SliceMapping mapping = make_slice_mapping(desc.near_plane, desc.max_distance, desc.slices);

    for (u32 slice = 1; slice < desc.slices; ++slice) {
        const f32 start = slice_start_distance(mapping, slice, desc.slices);
        const ClusterCoordinates after = find_cluster(desc, mapping, 960.0f, 540.0f, start * 1.001f);
        const ClusterCoordinates before = find_cluster(desc, mapping, 960.0f, 540.0f, start * 0.999f);
        CHECK(after.slice == slice);
        CHECK(before.slice == slice - 1u);
    }

    // A depth below the near plane clamps to slice 0; beyond max_distance clamps to the last.
    const ClusterCoordinates near_slice = find_cluster(desc, mapping, 960.0f, 540.0f, 0.01f);
    const ClusterCoordinates far_slice = find_cluster(desc, mapping, 960.0f, 540.0f, 1.0e6f);
    CHECK(near_slice.slice == 0u);
    CHECK(far_slice.slice == desc.slices - 1u);
}

TEST_CASE(cluster_aabbs_contain_cluster_centres) {
    const ClusterGridDesc desc;
    const SliceMapping mapping = make_slice_mapping(desc.near_plane, desc.max_distance, desc.slices);
    const Mat4 projection = test_projection();
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, projection, aabbs);

    const f32 p00 = projection.m[0];
    const f32 p11 = projection.m[5];

    for (u32 slice = 0; slice < desc.slices; ++slice) {
        const f32 near_depth = slice_start_distance(mapping, slice, desc.slices);
        const f32 far_depth = slice_start_distance(mapping, slice + 1u, desc.slices);
        const f32 depth = std::sqrt(near_depth * far_depth); // geometric middle

        for (u32 tile_y = 0; tile_y < desc.tiles_y; ++tile_y) {
            for (u32 tile_x = 0; tile_x < desc.tiles_x; ++tile_x) {
                const f32 ndc_x =
                    -1.0f + 2.0f * (static_cast<f32>(tile_x) + 0.5f) / static_cast<f32>(desc.tiles_x);
                // Negative-height viewport: NDC +Y is the top row, gl_FragCoord.y grows down.
                const f32 ndc_y =
                    1.0f - 2.0f * (static_cast<f32>(tile_y) + 0.5f) / static_cast<f32>(desc.tiles_y);

                const Vec3 point{ndc_x * depth / p00, ndc_y * depth / p11, -depth};
                const f32 frag_x = (ndc_x * 0.5f + 0.5f) * static_cast<f32>(desc.render_width);
                const f32 frag_y = (1.0f - ndc_y) * 0.5f * static_cast<f32>(desc.render_height);

                const ClusterCoordinates found = find_cluster(desc, mapping, frag_x, frag_y, depth);
                CHECK(found.tile_x == tile_x);
                CHECK(found.tile_y == tile_y);
                CHECK(found.slice == slice);

                const ClusterAabb& box = aabbs[cluster_index(desc, {tile_x, tile_y, slice})];
                const f32 slack = 1.0e-2f * (1.0f + depth);
                CHECK(point.x >= box.min_point.x - slack);
                CHECK(point.x <= box.max_point.x + slack);
                CHECK(point.y >= box.min_point.y - slack);
                CHECK(point.y <= box.max_point.y + slack);
                CHECK(point.z >= box.min_point.z - slack);
                CHECK(point.z <= box.max_point.z + slack);
            }
        }
    }
}

TEST_CASE(cluster_grid_custom_dimensions) {
    ClusterGridDesc desc;
    desc.tiles_x = 8;
    desc.tiles_y = 4;
    desc.slices = 6;
    desc.render_width = 800;
    desc.render_height = 600;
    desc.near_plane = 0.2f;
    desc.max_distance = 50.0f;
    desc.last_slice_far_distance = 100.0f;
    CHECK(desc.valid());
    CHECK(desc.cluster_count() == 8u * 4u * 6u);

    const SliceMapping mapping = make_slice_mapping(desc.near_plane, desc.max_distance, desc.slices);
    CHECK_NEAR(slice_start_distance(mapping, desc.slices, desc.slices), 50.0f, 0.01f);
    CHECK(find_cluster(desc, mapping, 0.0f, 0.0f, 0.25f).tile_x == 0u);
    CHECK(find_cluster(desc, mapping, 799.0f, 599.0f, 0.25f).tile_x == 7u);
    CHECK(find_cluster(desc, mapping, 799.0f, 599.0f, 0.25f).tile_y == 3u);

    const std::vector<ClusterLight> lights = make_test_lights(50);
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, Mat4::perspective_rh_zo(1.0471976f, 4.0f / 3.0f, 0.2f, 200.0f), aabbs);

    std::vector<ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(desc.cluster_count() * lights.size());
    ClusterStats stats;
    assign_lights_cpu(desc, aabbs, lights, ranges, indices, stats, static_cast<u32>(lights.size()));

    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        const std::vector<u32> expected = reference_cluster(aabbs[cluster], lights);
        CHECK(ranges[cluster].count == expected.size());
        for (usize entry = 0; entry < expected.size(); ++entry) {
            CHECK(indices[ranges[cluster].offset + entry] == expected[entry]);
        }
    }
    CHECK(stats.dropped_light_count == 0u);
    CHECK(stats.cluster_count == desc.cluster_count());
}

TEST_CASE(cluster_light_assignment_matches_bruteforce) {
    const ClusterGridDesc desc;
    const std::vector<ClusterLight> lights = make_test_lights(200);
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, test_projection(), aabbs);

    // Default capacities: 64 lights per cluster, 3456 * 64 entries in the shared list.
    std::vector<ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(kDefaultIndexCapacity);
    ClusterStats stats;
    assign_lights_cpu(desc, aabbs, lights, ranges, indices, stats);

    u32 expected_entries = 0;
    u32 expected_dropped = 0;
    u32 expected_max = 0;
    u32 non_empty = 0;

    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        const std::vector<u32> expected = reference_cluster(aabbs[cluster], lights);
        const u32 clamped = std::min(static_cast<u32>(expected.size()), kMaxLightsPerCluster);

        CHECK(ranges[cluster].count == clamped);
        if (clamped > 0) {
            ++non_empty;
            CHECK(ranges[cluster].offset + clamped <= indices.size());
            for (u32 entry = 0; entry < clamped; ++entry) {
                CHECK(indices[ranges[cluster].offset + entry] == expected[entry]);
            }
        }

        expected_entries += clamped;
        expected_dropped += static_cast<u32>(expected.size()) - clamped;
        expected_max = std::max(expected_max, clamped);
    }

    CHECK(non_empty > 20u);
    CHECK(stats.cluster_count == desc.cluster_count());
    CHECK(stats.light_index_count == expected_entries);
    CHECK(stats.dropped_light_count == expected_dropped);
    CHECK(stats.max_lights_per_cluster == expected_max);
    CHECK(expected_max >= 1u);
}

TEST_CASE(cluster_light_assignment_without_capacity_pressure_is_exact) {
    const ClusterGridDesc desc;
    const std::vector<ClusterLight> lights = make_test_lights(200);
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, test_projection(), aabbs);

    // No per-cluster cap and a shared list large enough for every cluster to hold every light.
    const u32 per_cluster_cap = static_cast<u32>(lights.size());
    std::vector<ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(static_cast<usize>(desc.cluster_count()) * lights.size());
    ClusterStats stats;
    assign_lights_cpu(desc, aabbs, lights, ranges, indices, stats, per_cluster_cap);

    u32 expected_entries = 0;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        const std::vector<u32> expected = reference_cluster(aabbs[cluster], lights);
        CHECK(ranges[cluster].count == expected.size());
        for (usize entry = 0; entry < expected.size(); ++entry) {
            CHECK(indices[ranges[cluster].offset + entry] == expected[entry]);
        }
        expected_entries += static_cast<u32>(expected.size());
    }
    CHECK(stats.light_index_count == expected_entries);
    CHECK(stats.dropped_light_count == 0u);
}

TEST_CASE(cluster_struct_layout_contract) {
    CHECK(verify_layout());
    CHECK(sizeof(ClusterLight) == 64);
    CHECK(sizeof(ClusterAabb) == 32);
    CHECK(sizeof(ClusterGridUniforms) == 64);

    const ClusterLight point = make_point_light({1.0f, 2.0f, -3.0f}, 4.0f);
    CHECK(point.position_range.x == 1.0f);
    CHECK(point.position_range.z == -3.0f);
    CHECK(point.position_range.w == 4.0f);
    CHECK(point.direction_kind.w == static_cast<f32>(LightKind::Point));
    CHECK(point.spot.w == 0.0f);

    const ClusterLight spot = make_spot_light({0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, -1.0f}, 8.0f, 0.2f, 0.4f);
    CHECK(spot.direction_kind.z == -1.0f);
    CHECK_NEAR(spot.spot.x, std::cos(0.2f), 1.0e-6f);
    CHECK_NEAR(spot.spot.y, std::cos(0.4f), 1.0e-6f);
    CHECK(spot.spot.w == 0.0f);

    // The 1-based IES atlas slot shares spot.w with the cone cosines; zero means no profile.
    const ClusterLight profiled_point =
        make_point_light({0.0f, 2.0f, 0.0f}, 5.0f, Vec3::one(), 1.0f, 2u, 9u);
    CHECK(profiled_point.spot.z == 2.0f);
    CHECK(profiled_point.spot.w == 9.0f);
    const ClusterLight profiled_spot = make_spot_light({0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, -1.0f},
                                                       8.0f, 0.2f, 0.4f, Vec3::one(), 1.0f, 3u, 11u);
    CHECK(profiled_spot.spot.z == 3.0f);
    CHECK(profiled_spot.spot.w == 11.0f);

    const ClusterLight zero_range = make_point_light({0.0f, 0.0f, -5.0f}, 0.0f);
    ClusterAabb box;
    box.min_point = Vec4(-1.0f, -1.0f, -6.0f, 0.0f);
    box.max_point = Vec4(1.0f, 1.0f, -4.0f, 0.0f);
    CHECK(!light_reaches_aabb(zero_range, box));
    CHECK(light_reaches_aabb(make_point_light({0.0f, 0.0f, -5.0f}, 2.0f), box));
}

TEST_CASE(shadow_atlas_stub_layout) {
    ShadowAtlasAllocator atlas;
    CHECK(atlas.cell_count() == 64u);
    CHECK(atlas.free_cells() == 64u);

    const ShadowAtlasRect first_spot = atlas.allocate_spot();
    CHECK(first_spot.valid);
    CHECK(first_spot.x == 0u);
    CHECK(first_spot.y == 0u);
    CHECK(first_spot.width == 512u);
    CHECK(first_spot.height == 512u);
    CHECK(atlas.free_cells() == 60u);

    // 16 spot tiles exactly fill the atlas; the 17th reports overflow instead of overlapping.
    for (u32 index = 1; index < 16; ++index) {
        CHECK(atlas.allocate_spot().valid);
    }
    CHECK(atlas.free_cells() == 0u);
    CHECK(atlas.stats().spot_count == 16u);
    CHECK(!atlas.allocate_spot().valid);
    CHECK(atlas.stats().overflow_count == 1u);

    atlas.reset();
    CHECK(atlas.free_cells() == 64u);
    CHECK(atlas.stats().spot_count == 0u);

    // Ten point lights: 60 faces, all inside the atlas and pairwise distinct.
    std::vector<ShadowAtlasRect> faces;
    for (u32 light = 0; light < 10u; ++light) {
        const u32 slot = atlas.allocate_point();
        CHECK(slot != kInvalidShadowSlot);
        CHECK(slot == light);
        for (u32 face = 0; face < kShadowPointFaces; ++face) {
            const ShadowAtlasRect rect = atlas.point_face_rect(slot, face);
            CHECK(rect.valid);
            CHECK(rect.x + rect.width <= kShadowAtlasSize);
            CHECK(rect.y + rect.height <= kShadowAtlasSize);
            for (const ShadowAtlasRect& other : faces) {
                const bool overlap = rect.x < other.x + other.width && other.x < rect.x + rect.width &&
                                     rect.y < other.y + other.height && other.y < rect.y + rect.height;
                CHECK(!overlap);
            }
            faces.push_back(rect);
        }
    }
    CHECK(faces.size() == 60u);
    CHECK(atlas.free_cells() == 4u);
    CHECK(atlas.allocate_point() == kInvalidShadowSlot);
    CHECK(atlas.stats().overflow_count == 1u);

    // Mixed use fits: eight spots consume 32 cells, four points 24, one more point 6.
    atlas.reset();
    for (u32 spot = 0; spot < 8u; ++spot) {
        CHECK(atlas.allocate_spot().valid);
    }
    for (u32 point = 0; point < 4u; ++point) {
        CHECK(atlas.allocate_point() != kInvalidShadowSlot);
    }
    CHECK(atlas.allocate_point() != kInvalidShadowSlot);
    CHECK(atlas.free_cells() == 2u);
}
