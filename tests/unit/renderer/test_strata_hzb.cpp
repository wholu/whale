// test_strata_hzb.cpp - part of tests/unit/renderer/test_strata_hzb.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_strata_hzb_shared.h.

#include "strata/StrataCuller.h"
#include "strata/StrataHzb.h"
#include "strata/StrataHzbPass.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

#include "unit/renderer/test_strata_hzb_shared.h"

TEST_CASE(strata_hzb_mip_dimensions_and_values) {
    // A 8 x 4 image exercises both a non-square chain and clamping at odd sizes.
    const u32 width = 8u;
    const u32 height = 4u;
    std::vector<f32> depth(static_cast<usize>(width) * height, 0.25f);
    depth[0] = 0.75f;         // far corner raises level-0 max
    depth[width + 1u] = 1.0f; // far-plane texel is empty
    const StrataHzbPyramid pyramid = strata_hzb_build_cpu(width, height, depth);
    REQUIRE(pyramid.valid());
    REQUIRE(strata_hzb_level_count(width, height) == 4u);
    REQUIRE(pyramid.levels.size() == 4u);
    CHECK(pyramid.levels[0].width == 8u);
    CHECK(pyramid.levels[0].height == 4u);
    CHECK(pyramid.levels[1].width == 4u);
    CHECK(pyramid.levels[1].height == 2u);
    CHECK(pyramid.levels[2].width == 2u);
    CHECK(pyramid.levels[2].height == 1u);
    CHECK(pyramid.levels[3].width == 1u);
    CHECK(pyramid.levels[3].height == 1u);

    const StrataHzbLevel& base = pyramid.levels[0];
    CHECK_NEAR(pyramid.max_depth[base.offset + 0u], 0.75f, 1.0e-6f);
    CHECK_NEAR(pyramid.min_depth[base.offset + 0u], 0.75f, 1.0e-6f);
    // The far-plane texel is empty: max 0, min 1.
    CHECK(pyramid.max_depth[base.offset + width + 1u] == 0.0f);
    CHECK(pyramid.min_depth[base.offset + width + 1u] == 1.0f);

    // Level 1 spans 2 x 2 blocks. The first block contains 0.75 and 0.25 and one empty texel,
    // so it is incomplete and stores (1, 0). The block at x = 1 is fully covered.
    const StrataHzbLevel& level1 = pyramid.levels[1];
    CHECK(pyramid.max_depth[level1.offset + 0u] == 0.0f);
    CHECK(pyramid.min_depth[level1.offset + 0u] == 1.0f);
    CHECK_NEAR(pyramid.max_depth[level1.offset + 1u], 0.25f, 1.0e-6f);
    CHECK_NEAR(pyramid.min_depth[level1.offset + 1u], 0.25f, 1.0e-6f);
    // The empty texel makes the coarse root incomplete.
    CHECK(pyramid.max_depth[pyramid.levels[3].offset] == 0.0f);
}

TEST_CASE(strata_hzb_box_visibility_and_conservative_cases) {
    const StrataHzbPyramid wall = strata_hzb_build_cpu(kWidth, kHeight, flat_depth(0.5f));
    REQUIRE(wall.valid());

    // Behind the wall: occluded.
    StrataHzbTest test =
        strata_hzb_test_bounds_cpu(wall, Mat4::identity(), {-0.5f, -0.5f, 0.78f}, {0.5f, 0.5f, 0.82f});
    CHECK(test.occluded);

    // In front of the wall: visible.
    test = strata_hzb_test_bounds_cpu(wall, Mat4::identity(), {-0.5f, -0.5f, 0.28f}, {0.5f, 0.5f, 0.32f});
    CHECK(!test.occluded);

    // A box crossing the near plane (negative clip z under the identity projection) is visible.
    test = strata_hzb_test_bounds_cpu(wall, Mat4::identity(), {-0.5f, -0.5f, -0.1f}, {0.5f, 0.5f, 0.05f});
    CHECK(!test.occluded);

    // A screen-covering box takes the large-cluster fallback even though it is behind the wall.
    test = strata_hzb_test_bounds_cpu(wall, Mat4::identity(), {-2.0f, -2.0f, 0.78f}, {2.0f, 2.0f, 0.82f});
    CHECK(!test.occluded);

    // Empty pyramid (all far): nothing can occlude.
    const StrataHzbPyramid empty = strata_hzb_build_cpu(kWidth, kHeight, flat_depth(1.0f));
    test = strata_hzb_test_bounds_cpu(empty, Mat4::identity(), {-0.5f, -0.5f, 0.78f}, {0.5f, 0.5f, 0.82f});
    CHECK(!test.occluded);

    // Invalid pyramid: visible.
    test = strata_hzb_test_bounds_cpu(StrataHzbPyramid{}, Mat4::identity(), {-0.5f, -0.5f, 0.9f},
                                      {0.5f, 0.5f, 1.0f});
    CHECK(!test.occluded);

    // Sub-pixel rect: no pixel centre is covered, so it cannot be rejected.
    test = strata_hzb_test_bounds_cpu(wall, Mat4::identity(), {-0.001f, -0.001f, 0.78f},
                                      {0.001f, 0.001f, 0.82f});
    CHECK(!test.occluded);
}

TEST_CASE(strata_hzb_partial_footprint_stays_visible) {
    std::vector<f32> depth = flat_depth(1.0f);
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth / 2u; ++x) {
            depth[static_cast<usize>(y) * kWidth + x] = 0.5f;
        }
    }
    const StrataHzbPyramid pyramid = strata_hzb_build_cpu(kWidth, kHeight, depth);
    REQUIRE(pyramid.valid());

    // Entirely over the covered left half: occluded.
    StrataHzbTest test =
        strata_hzb_test_bounds_cpu(pyramid, Mat4::identity(), {-0.9f, -0.5f, 0.78f}, {-0.1f, 0.5f, 0.82f});
    CHECK(test.occluded);

    // Straddles the silhouette into empty sky: visible, because the box could be seen there.
    test = strata_hzb_test_bounds_cpu(pyramid, Mat4::identity(), {-0.5f, -0.5f, 0.78f}, {0.5f, 0.5f, 0.82f});
    CHECK(!test.occluded);
}

TEST_CASE(strata_hzb_filter_is_monotonic_deterministic_and_disabled_is_identity) {
    const asset::StrataAsset strata = make_two_cluster_asset();
    const asset::StrataCut cut = make_cut();
    const asset::StrataView view = make_identity_view();
    const StrataHzbPyramid pyramid = strata_hzb_build_cpu(kWidth, kHeight, flat_depth(0.5f));
    REQUIRE(pyramid.valid());

    asset::StrataCut filtered;
    StrataHzbFilterStats stats;
    REQUIRE(strata_hzb_filter_cut_cpu(strata, cut, pyramid, view, filtered, &stats));
    REQUIRE(filtered.clusters.size() == 1u);
    CHECK(filtered.clusters[0] == 1u); // the near cluster survives, the far one is rejected
    CHECK(stats.tested == 2u);
    CHECK(stats.rejected == 1u);
    CHECK(filtered.triangle_count == 1u);

    asset::StrataCut again;
    StrataHzbFilterStats stats_again;
    REQUIRE(strata_hzb_filter_cut_cpu(strata, cut, pyramid, view, again, &stats_again));
    CHECK(again.clusters == filtered.clusters);
    CHECK(again.triangle_count == filtered.triangle_count);
    CHECK(stats_again.rejected == stats.rejected);

    // An empty/invalid pyramid is the documented disabled path: byte-for-byte the input cut.
    asset::StrataCut unchanged;
    StrataHzbFilterStats disabled;
    REQUIRE(strata_hzb_filter_cut_cpu(strata, cut, StrataHzbPyramid{}, view, unchanged, &disabled));
    CHECK(unchanged.clusters == cut.clusters);
    CHECK(unchanged.triangle_count == cut.triangle_count);
    CHECK(disabled.rejected == 0u);
}

TEST_CASE(strata_hzb_view_compatibility_rejects_camera_cuts) {
    StrataHzbViewStamp previous;
    previous.width = 1280u;
    previous.height = 720u;
    previous.eye = {0.0f, 0.0f, 3.0f};
    previous.forward = {0.0f, 0.0f, -1.0f};
    previous.near_plane = 0.1f;
    previous.tan_half_fov_y = 0.57735026f;

    StrataHzbViewStamp current = previous;
    CHECK(strata_hzb_view_compatible_cpu(previous, current));

    current.eye.x += 0.1f;
    CHECK(strata_hzb_view_compatible_cpu(previous, current));

    current.eye.x += 2.0f;
    CHECK(!strata_hzb_view_compatible_cpu(previous, current));

    current = previous;
    current.forward = {0.342f, 0.0f, -0.9396926f}; // 20 degrees yaw
    CHECK(!strata_hzb_view_compatible_cpu(previous, current));

    current = previous;
    current.width = 1920u;
    CHECK(!strata_hzb_view_compatible_cpu(previous, current));

    current = previous;
    current.near_plane = 0.2f;
    CHECK(!strata_hzb_view_compatible_cpu(previous, current));
}

TEST_CASE(strata_hzb_half_mip_matches_full_reduction) {
    CHECK(strata_hzb_mip0_extent(8u, false) == 8u);
    CHECK(strata_hzb_mip0_extent(8u, true) == 4u);
    // Round up so the trailing odd row/column still belongs to a texel.
    CHECK(strata_hzb_mip0_extent(7u, true) == 4u);
    CHECK(strata_hzb_mip0_extent(5u, true) == 3u);
    CHECK(strata_hzb_mip0_extent(1u, true) == 1u);
    CHECK(strata_hzb_mip0_extent(0u, true) == 1u);

    const u32 width = 8u;
    const u32 height = 4u;
    std::vector<f32> depth(static_cast<usize>(width) * height, 0.25f);
    depth[0] = 0.75f;
    depth[static_cast<usize>(width) + 1u] = 1.0f; // empty texel
    StrataHzbBuildOptions half;
    half.half_mip0 = true;
    const StrataHzbPyramid half_pyramid = strata_hzb_build_cpu(width, height, depth, half);
    const StrataHzbPyramid full_pyramid = strata_hzb_build_cpu(width, height, depth);
    REQUIRE(half_pyramid.valid());
    REQUIRE(full_pyramid.valid());
    REQUIRE(half_pyramid.half_mip0);
    REQUIRE(!full_pyramid.half_mip0);
    CHECK(half_pyramid.width == 4u);
    CHECK(half_pyramid.height == 2u);
    CHECK(half_pyramid.pixel_width == width);
    CHECK(half_pyramid.pixel_height == height);
    REQUIRE(half_pyramid.levels.size() == 3u);
    CHECK(half_pyramid.levels[0].width == 4u);
    CHECK(half_pyramid.levels[0].height == 2u);
    CHECK(half_pyramid.levels[1].width == 2u);
    CHECK(half_pyramid.levels[1].height == 1u);
    CHECK(half_pyramid.levels[2].width == 1u);
    CHECK(half_pyramid.levels[2].height == 1u);

    // Level 0 of a half pyramid is exactly level 1 of the full pyramid: same 2 x 2 reduction,
    // same empty/incomplete rule. Every half level therefore equals full level + 1.
    REQUIRE(full_pyramid.levels.size() == half_pyramid.levels.size() + 1u);
    f32 worst_min = 0.0f;
    f32 worst_max = 0.0f;
    for (usize level = 0; level < half_pyramid.levels.size(); ++level) {
        const StrataHzbLevel& half_level = half_pyramid.levels[level];
        const StrataHzbLevel& full_level = full_pyramid.levels[level + 1u];
        REQUIRE(half_level.width == full_level.width);
        REQUIRE(half_level.height == full_level.height);
        for (u32 y = 0; y < half_level.height; ++y) {
            for (u32 x = 0; x < half_level.width; ++x) {
                const usize half_index =
                    static_cast<usize>(half_level.offset) + static_cast<usize>(y) * half_level.width + x;
                const usize full_index =
                    static_cast<usize>(full_level.offset) + static_cast<usize>(y) * full_level.width + x;
                worst_min = std::max(worst_min, std::abs(half_pyramid.min_depth[half_index] -
                                                        full_pyramid.min_depth[full_index]));
                worst_max = std::max(worst_max, std::abs(half_pyramid.max_depth[half_index] -
                                                        full_pyramid.max_depth[full_index]));
            }
        }
    }
    CHECK(worst_min == 0.0f);
    CHECK(worst_max == 0.0f);

    // The first half texel contains the empty texel, so it is incomplete (1, 0); the second is a
    // complete 0.25 block.
    const StrataHzbLevel& base = half_pyramid.levels[0];
    CHECK(half_pyramid.max_depth[base.offset] == 0.0f);
    CHECK(half_pyramid.min_depth[base.offset] == 1.0f);
    CHECK_NEAR(half_pyramid.max_depth[base.offset + 1u], 0.25f, 1.0e-6f);
    CHECK_NEAR(half_pyramid.min_depth[base.offset + 1u], 0.25f, 1.0e-6f);

    // A flat wall behaves identically at half and full resolution.
    const StrataHzbPyramid half_wall =
        strata_hzb_build_cpu(kWidth, kHeight, flat_depth(0.5f), half);
    const StrataHzbPyramid full_wall = strata_hzb_build_cpu(kWidth, kHeight, flat_depth(0.5f));
    const StrataHzbTest half_test = strata_hzb_test_bounds_cpu(
        half_wall, Mat4::identity(), {-0.5f, -0.5f, 0.78f}, {0.5f, 0.5f, 0.82f});
    const StrataHzbTest full_test = strata_hzb_test_bounds_cpu(
        full_wall, Mat4::identity(), {-0.5f, -0.5f, 0.78f}, {0.5f, 0.5f, 0.82f});
    CHECK(half_test.occluded);
    CHECK(full_test.occluded);
}
