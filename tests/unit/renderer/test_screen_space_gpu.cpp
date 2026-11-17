#include "whale/math/Math.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "strata/StrataHzb.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

namespace {

renderer::SsrSettings make_hiz_settings() {
    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.1f;
    settings.max_roughness = 0.7f;
    settings.edge_fade = 0.02f;
    settings.distance_fade = 0.2f;
    settings.hiz_enabled = true;
    settings.hiz_start_level = 3;
    settings.hiz_max_cells = renderer::kSsrHzbMaxCells;
    return settings;
}

} // namespace

TEST_CASE(screen_space_ssr_hiz_layout_matches_strata) {
    // The shader indexes the flat Strata buffer with the same level extents and offsets the build
    // uses; a mismatch here would silently read the wrong mip.
    const std::pair<u32, u32> extents[] = {{320u, 180u}, {127u, 97u}, {1280u, 720u}};
    for (const auto& [width, height] : extents) {
        const std::vector<f32> depth(static_cast<usize>(width) * height, 0.5f);
        for (const bool half_mip0 : {true, false}) {
            const TestSsrHzb hzb = build_ssr_hzb(width, height, depth, half_mip0);
            REQUIRE(hzb.layout.valid());
            CHECK(hzb.layout.level_count == static_cast<u32>(hzb.pyramid.levels.size()));
            CHECK(hzb.layout.mip0_width == hzb.pyramid.width);
            CHECK(hzb.layout.mip0_height == hzb.pyramid.height);
            for (u32 level = 0; level < hzb.layout.level_count; ++level) {
                CHECK(renderer::ssr_hzb_level_extent(hzb.layout.mip0_width, level) ==
                      hzb.pyramid.levels[level].width);
                CHECK(renderer::ssr_hzb_level_extent(hzb.layout.mip0_height, level) ==
                      hzb.pyramid.levels[level].height);
                CHECK(renderer::ssr_hzb_level_offset(hzb.layout, level) ==
                      hzb.pyramid.levels[level].offset);
            }
        }
    }
}

TEST_CASE(screen_space_ssr_hiz_hits_same_plane_as_linear) {
    const renderer::ScreenSpaceView view = make_view();
    const renderer::SsrSettings settings = make_hiz_settings();
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const std::vector<f32> depth(static_cast<usize>(view.width) * view.height, plane_depth);
    const TestSsrHzb hzb = build_ssr_hzb(view.width, view.height, depth);
    REQUIRE(hzb.layout.valid());

    const auto sample_depth = [plane_depth](const Vec2&) { return plane_depth; };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };
    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    const renderer::SsrRayHit linear =
        renderer::trace_ssr_ray(view, settings, origin, direction, sample_depth);
    const renderer::SsrRayHit hiz = renderer::trace_ssr_ray_hiz(
        view, settings, hzb.layout, origin, direction, sample_depth, sample_hzb);

    REQUIRE(linear.hit);
    REQUIRE(hiz.hit);
    // Tolerance: two level-0 cells at this extent (2 px per cell) in UV, and half the thickness
    // in view space.
    CHECK(std::fabs(hiz.uv.x - linear.uv.x) < 2.0f * 2.0f / static_cast<f32>(view.width));
    CHECK(std::fabs(hiz.uv.y - linear.uv.y) < 2.0f * 2.0f / static_cast<f32>(view.height));
    CHECK_NEAR(hiz.distance, linear.distance, 0.2f);
    CHECK(hiz.confidence > 0.0f);
    CHECK_NEAR(hiz.confidence, linear.confidence, 0.2f);
}

TEST_CASE(screen_space_ssr_hiz_finds_a_thin_occluder) {
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings = make_hiz_settings();
    settings.thickness = 0.08f;
    settings.max_distance = 10.0f;

    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction = normalize(Vec3{0.45f, 0.0f, -1.0f});
    // Place the thin occluder where the ray is at view z = -4, between two uniform linear steps.
    const f32 direction_z_step = direction.z * settings.max_distance;
    REQUIRE(direction_z_step < -1.0e-3f);
    const f32 crossing_t = (-4.0f - origin.z) / direction_z_step;
    REQUIRE(crossing_t > 0.0f && crossing_t < 1.0f);
    // The march parameterises UV linearly between the projected ray start and end; place the band
    // at that interpolated position, not at the perspective projection of the 3D crossing point.
    const Vec2 uv_start = project_test_uv(view, origin);
    const Vec2 uv_end = project_test_uv(view, origin + direction * settings.max_distance);
    const Vec2 crossing_uv = uv_start + (uv_end - uv_start) * crossing_t;
    const u32 band_center =
        std::min(static_cast<u32>(crossing_uv.x * static_cast<f32>(view.width)),
                 view.width - 1u);
    REQUIRE(band_center > 3u && band_center + 3u < view.width);

    const f32 occluder_depth = depth_at_view_z(view.projection, -4.0f);
    const f32 floor_depth = depth_at_view_z(view.projection, -6.0f);
    std::vector<f32> depth(static_cast<usize>(view.width) * view.height, floor_depth);
    for (u32 y = 0; y < view.height; ++y) {
        for (u32 x = band_center - 2u; x <= band_center + 1u; ++x) {
            depth[static_cast<usize>(y) * view.width + x] = occluder_depth;
        }
    }
    const TestSsrHzb hzb = build_ssr_hzb(view.width, view.height, depth);
    REQUIRE(hzb.layout.valid());

    const auto sample_depth = [&depth, &view](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(view.width)),
                               view.width - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(view.height)),
                               view.height - 1u);
        return depth[static_cast<usize>(y) * view.width + x];
    };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };

    // The 12-step linear march samples at t = 2/12 and 3/12 but the occluder sits at t ~= 0.22,
    // so it steps over the band and finds neither it nor the floor.
    const renderer::SsrRayHit linear =
        renderer::trace_ssr_ray(view, settings, origin, direction, sample_depth);
    CHECK(!linear.hit);

    // Hi-Z descends to the band's level-0 cells and sub-samples the cell interval, so the same
    // ray hits the occluder.
    const renderer::SsrRayHit hiz = renderer::trace_ssr_ray_hiz(
        view, settings, hzb.layout, origin, direction, sample_depth, sample_hzb);
    REQUIRE(hiz.hit);
    CHECK(hiz.uv.x >= static_cast<f32>(band_center - 2u) / static_cast<f32>(view.width));
    CHECK(hiz.uv.x <= static_cast<f32>(band_center + 2u) / static_cast<f32>(view.width));
}

TEST_CASE(screen_space_ssr_hiz_odd_extent_finds_the_last_column) {
    // 127x97 half mip 0 is 64x49. The last level-0 cell covers only full column 126, not the
    // stretched [63/64, 1] interval the old `cell / ceil(W / 2)` bounds implied. A one-pixel
    // occluder in that last column must be found by the traversal.
    constexpr u32 kWidth = 127;
    constexpr u32 kHeight = 97;
    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f),
                                              static_cast<f32>(kWidth) / static_cast<f32>(kHeight),
                                              0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kWidth;
    view.height = kHeight;

    renderer::SsrSettings settings = make_hiz_settings();
    settings.thickness = 0.35f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;

    const Vec3 origin{0.0f, 0.0f, -2.0f};
    // Aim the last sample at the centre of the last column at view z = -3.6: the segment ends
    // there, so the screen-space chord is exactly the projected end and the traversal reaches the
    // final level-0 cell. The occluder at z = -3.5 is then 0.1 m in front of the ray, inside the
    // thickness tolerance.
    const Vec2 target_uv{(126.5f / static_cast<f32>(kWidth)), 0.5f};
    const f32 target_depth = depth_at_view_z(view.projection, -3.6f);
    const Vec4 clip{target_uv.x * 2.0f - 1.0f, 1.0f - target_uv.y * 2.0f, target_depth, 1.0f};
    const Vec4 view_clip = view.inverse_projection() * clip;
    REQUIRE(view_clip.w > 1.0e-6f);
    const Vec3 target{view_clip.x / view_clip.w, view_clip.y / view_clip.w,
                      view_clip.z / view_clip.w};
    const Vec3 direction = normalize(target - origin);
    settings.max_distance = length(target - origin);
    REQUIRE(settings.max_distance > 1.0f);

    const f32 floor_depth = depth_at_view_z(view.projection, -6.0f);
    const f32 occluder_depth = depth_at_view_z(view.projection, -3.5f);
    std::vector<f32> depth(static_cast<usize>(kWidth) * kHeight, floor_depth);
    for (u32 y = 0; y < kHeight; ++y) {
        depth[static_cast<usize>(y) * kWidth + (kWidth - 1u)] = occluder_depth;
    }
    const TestSsrHzb hzb = build_ssr_hzb(kWidth, kHeight, depth);
    REQUIRE(hzb.layout.valid());
    CHECK(hzb.layout.mip0_width == 64u);
    CHECK(hzb.layout.mip0_height == 49u);

    // Coverage-exact bounds are the contract the traversal and the shader share. The old
    // `cell / ceil(W / 2)` form would report [63/64, 1] for the last column instead of
    // [126/127, 1], so this assertion fails on the pre-fix formula even when the ray happens to
    // reach the occluder through a lucky tap.
    const renderer::SsrHzbCellBounds first =
        renderer::ssr_hiz_cell_bounds(hzb.layout, 0u, 0u, 0u, kWidth, kHeight);
    CHECK_NEAR(first.u0, 0.0f, 1.0e-6f);
    CHECK_NEAR(first.v0, 0.0f, 1.0e-6f);
    CHECK_NEAR(first.u1, 2.0f / static_cast<f32>(kWidth), 1.0e-6f);
    CHECK_NEAR(first.v1, 2.0f / static_cast<f32>(kHeight), 1.0e-6f);
    const renderer::SsrHzbCellBounds penultimate =
        renderer::ssr_hiz_cell_bounds(hzb.layout, 0u, 62u, 48u, kWidth, kHeight);
    CHECK_NEAR(penultimate.u0, 124.0f / static_cast<f32>(kWidth), 1.0e-6f);
    CHECK_NEAR(penultimate.u1, 126.0f / static_cast<f32>(kWidth), 1.0e-6f);
    const renderer::SsrHzbCellBounds last =
        renderer::ssr_hiz_cell_bounds(hzb.layout, 0u, 63u, 48u, kWidth, kHeight);
    CHECK_NEAR(last.u0, 126.0f / static_cast<f32>(kWidth), 1.0e-6f);
    CHECK_NEAR(last.u1, 1.0f, 1.0e-6f);
    CHECK_NEAR(last.v0, 96.0f / static_cast<f32>(kHeight), 1.0e-6f);
    CHECK_NEAR(last.v1, 1.0f, 1.0e-6f);

    const auto sample_depth = [&depth](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(kWidth)), kWidth - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(kHeight)), kHeight - 1u);
        return depth[static_cast<usize>(y) * kWidth + x];
    };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };
    const renderer::SsrRayHit hit = renderer::trace_ssr_ray_hiz(
        view, settings, hzb.layout, origin, direction, sample_depth, sample_hzb);
    REQUIRE(hit.hit);
    CHECK(hit.uv.x >= 126.0f / static_cast<f32>(kWidth) - 1.0e-5f);
    CHECK(hit.uv.x <= 1.0f);
    CHECK(hit.distance > 0.0f);
}

TEST_CASE(screen_space_ssr_hiz_misses_and_clamps) {
    const renderer::ScreenSpaceView view = make_view();
    const renderer::SsrSettings settings = make_hiz_settings();
    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction = normalize(Vec3{0.35f, 0.0f, -1.0f});

    // A surface beyond the maximum distance: every complete cell rejects and the traversal ends
    // without a hit, which the pass writes as the IBL fallback at confidence 0.
    const f32 far_depth = depth_at_view_z(view.projection, -40.0f);
    const std::vector<f32> far_depth_grid(static_cast<usize>(view.width) * view.height, far_depth);
    const TestSsrHzb far_hzb = build_ssr_hzb(view.width, view.height, far_depth_grid);
    const auto far_sample_depth = [far_depth](const Vec2&) { return far_depth; };
    const auto far_sample_hzb = [&far_hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(far_hzb.pyramid, level, x, y);
    };
    const renderer::SsrRayHit miss = renderer::trace_ssr_ray_hiz(
        view, settings, far_hzb.layout, origin, direction, far_sample_depth, far_sample_hzb);
    CHECK(!miss.hit);
    CHECK_NEAR(miss.confidence, 0.0f, 1.0e-6);

    // Sky: the pyramid stores incomplete (1, 0) cells everywhere. The traversal must descend and
    // point-test instead of skipping, and still miss.
    const std::vector<f32> sky_depth(static_cast<usize>(view.width) * view.height, 1.0f);
    const TestSsrHzb sky_hzb = build_ssr_hzb(view.width, view.height, sky_depth);
    const auto sky_sample_depth = [](const Vec2&) { return 1.0f; };
    const auto sky_sample_hzb = [&sky_hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(sky_hzb.pyramid, level, x, y);
    };
    const renderer::SsrRayHit sky_miss = renderer::trace_ssr_ray_hiz(
        view, settings, sky_hzb.layout, origin, direction, sky_sample_depth, sky_sample_hzb);
    CHECK(!sky_miss.hit);
    CHECK_NEAR(sky_miss.confidence, 0.0f, 1.0e-6);
}

TEST_CASE(screen_space_ssr_hiz_refines_to_the_plane) {
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings = make_hiz_settings();
    settings.refine_steps = 6;
    settings.hiz_start_level = 4;
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const std::vector<f32> depth(static_cast<usize>(view.width) * view.height, plane_depth);
    const TestSsrHzb hzb = build_ssr_hzb(view.width, view.height, depth);

    const auto sample_depth = [plane_depth](const Vec2&) { return plane_depth; };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };
    // A slanted ray: the hit is at 3 / |direction.z| metres along the 10 m ray.
    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction = normalize(Vec3{0.3f, 0.0f, -1.0f});
    const renderer::SsrRayHit hit = renderer::trace_ssr_ray_hiz(
        view, settings, hzb.layout, origin, direction, sample_depth, sample_hzb);
    REQUIRE(hit.hit);
    const f32 expected_distance = 3.0f / std::fabs(direction.z);
    CHECK_NEAR(hit.distance, expected_distance, 0.02f);
}

TEST_CASE(screen_space_ssr_hiz_no_pyramid_is_byte_identical) {
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings = make_hiz_settings();
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const std::vector<f32> depth(static_cast<usize>(view.width) * view.height, plane_depth);
    const TestSsrHzb hzb = build_ssr_hzb(view.width, view.height, depth);
    const auto sample_depth = [plane_depth](const Vec2&) { return plane_depth; };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };
    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction = normalize(Vec3{0.25f, 0.0f, -1.0f});
    const renderer::SsrRayHit reference =
        renderer::trace_ssr_ray(view, settings, origin, direction, sample_depth);

    // Disabled setting: the oracle delegates to the linear march.
    renderer::SsrSettings disabled = settings;
    disabled.hiz_enabled = false;
    const renderer::SsrRayHit off = renderer::trace_ssr_ray_hiz(
        view, disabled, hzb.layout, origin, direction, sample_depth, sample_hzb);
    CHECK(off.hit == reference.hit);
    CHECK(off.uv.x == reference.uv.x);
    CHECK(off.uv.y == reference.uv.y);
    CHECK(off.distance == reference.distance);
    CHECK(off.confidence == reference.confidence);

    // No layout and no sampler also take the linear path unchanged.
    const renderer::SsrRayHit no_layout = renderer::trace_ssr_ray_hiz(
        view, settings, {}, origin, direction, sample_depth, sample_hzb);
    CHECK(no_layout.hit == reference.hit);
    CHECK(no_layout.uv.x == reference.uv.x);
    CHECK(no_layout.uv.y == reference.uv.y);
    CHECK(no_layout.distance == reference.distance);
    CHECK(no_layout.confidence == reference.confidence);

    std::function<renderer::SsrHzbSample(u32, u32, u32)> empty_sampler;
    const renderer::SsrRayHit no_sampler = renderer::trace_ssr_ray_hiz(
        view, settings, hzb.layout, origin, direction, sample_depth, empty_sampler);
    CHECK(no_sampler.hit == reference.hit);
    CHECK(no_sampler.uv.x == reference.uv.x);
    CHECK(no_sampler.uv.y == reference.uv.y);
    CHECK(no_sampler.distance == reference.distance);
    CHECK(no_sampler.confidence == reference.confidence);
}

TEST_CASE(screen_space_ssr_cone_tile_classification) {
    renderer::SsrSettings settings;
    renderer::SsrTileStats stats;
    stats.sample_count = 64;
    stats.sky_count = 60;
    CHECK(renderer::ssr_classify_tile(stats, settings) == renderer::SsrTileClass::Sky);

    stats.sky_count = 0;
    stats.min_linear_depth = 5.0f;
    stats.max_linear_depth = 5.2f;
    stats.normal_coherence = 0.999f;
    stats.max_velocity = 0.001f;
    CHECK(renderer::ssr_classify_tile(stats, settings) == renderer::SsrTileClass::Planar);

    // A depth step, a normal break and motion each force the complex class.
    stats.max_linear_depth = 8.0f;
    CHECK(renderer::ssr_classify_tile(stats, settings) == renderer::SsrTileClass::Complex);
    stats.max_linear_depth = 5.1f;
    stats.normal_coherence = 0.5f;
    CHECK(renderer::ssr_classify_tile(stats, settings) == renderer::SsrTileClass::Complex);
    stats.normal_coherence = 0.999f;
    stats.max_velocity = 0.2f;
    CHECK(renderer::ssr_classify_tile(stats, settings) == renderer::SsrTileClass::Complex);

    // Tile aggregation mirrors the shader: sky fraction, linear depth range, normal coherence and
    // maximum velocity are all sampled over the same 8x8 full-resolution block.
    const renderer::ScreenSpaceView view = make_view();
    std::vector<f32> depth(static_cast<usize>(view.width) * view.height, 1.0f);
    std::vector<Vec3> normals(depth.size(), Vec3{0.0f, 0.0f, -1.0f});
    std::vector<Vec2> velocity(depth.size(), Vec2{});
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            depth[static_cast<usize>(y) * view.width + x] = plane_depth;
        }
    }
    velocity[static_cast<usize>(4) * view.width + 4] = Vec2{0.05f, 0.0f};
    renderer::SsrTileSampleInputs inputs;
    inputs.sample_depth = [&depth, &view](u32 x, u32 y) {
        return depth[static_cast<usize>(y) * view.width + x];
    };
    inputs.sample_view_normal = [&normals, &view](u32 x, u32 y) {
        return normals[static_cast<usize>(y) * view.width + x];
    };
    inputs.sample_velocity = [&velocity, &view](u32 x, u32 y) {
        return velocity[static_cast<usize>(y) * view.width + x];
    };
    const renderer::SsrTileStats tile = renderer::ssr_tile_stats(view, 0, 0, inputs);
    CHECK(tile.sample_count == 64u);
    CHECK(tile.sky_count == 0u);
    CHECK(tile.normal_coherence > 0.999f);
    CHECK_NEAR(tile.max_velocity, 0.05f, 1.0e-6f);
    CHECK(renderer::ssr_classify_tile(tile, settings) == renderer::SsrTileClass::Complex);
}

TEST_CASE(screen_space_ssr_cone_footprint_is_deterministic_and_wide) {
    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = 64;
    view.height = 64;
    renderer::SsrSettings settings = make_hiz_settings();
    settings.cone_enabled = true;
    settings.max_distance = 10.0f;
    settings.material_roughness = 0.1f;
    settings.thickness = 0.35f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    // At 64 px height the resolution scale is 64/720; this raw radius is about 8 pixels.
    settings.cone_base_radius = 90.0f;

    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    // Sky everywhere except one texel eight pixels to the right of the centre, at the depth the ray
    // reaches at t = 0.25. The centre march cannot see it; the fixed +X footprint tap can.
    std::vector<f32> depth(static_cast<usize>(view.width) * view.height, 1.0f);
    const u32 patch_x = view.width / 2u + 8u;
    const u32 patch_y = view.height / 2u;
    const f32 patch_depth = depth_at_view_z(view.projection, -4.4f);
    depth[static_cast<usize>(patch_y) * view.width + patch_x] = patch_depth;
    const auto sample_depth = [&depth, &view](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(view.width)),
                               view.width - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(view.height)),
                               view.height - 1u);
        return depth[static_cast<usize>(y) * view.width + x];
    };

    // Sky class disables the footprint; the same geometry is a miss.
    const renderer::SsrRayHit narrow = renderer::trace_ssr_ray_cone(
        view, settings, {}, renderer::SsrTileClass::Sky, origin, direction, sample_depth, {});
    CHECK(!narrow.hit);

    const renderer::SsrRayHit wide = renderer::trace_ssr_ray_cone(
        view, settings, {}, renderer::SsrTileClass::Complex, origin, direction, sample_depth, {});
    REQUIRE(wide.hit);
    CHECK(wide.uv.x > 0.55f);

    // Identical inputs produce identical results (no random tap or temporal state).
    const renderer::SsrRayHit again = renderer::trace_ssr_ray_cone(
        view, settings, {}, renderer::SsrTileClass::Complex, origin, direction, sample_depth, {});
    CHECK(again.hit == wide.hit);
    CHECK(again.uv.x == wide.uv.x);
    CHECK(again.uv.y == wide.uv.y);
    CHECK(again.distance == wide.distance);
    CHECK(again.confidence == wide.confidence);

    // A planar tile uses the reduced linear budget but still lands on the analytic plane.
    std::vector<f32> plane(static_cast<usize>(view.width) * view.height,
                           depth_at_view_z(view.projection, -5.0f));
    const auto sample_plane = [&plane, &view](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(view.width)),
                               view.width - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(view.height)),
                               view.height - 1u);
        return plane[static_cast<usize>(y) * view.width + x];
    };
    const renderer::SsrRayHit planar = renderer::trace_ssr_ray_cone(
        view, settings, {}, renderer::SsrTileClass::Planar, origin, direction, sample_plane, {});
    REQUIRE(planar.hit);
    CHECK(std::fabs(planar.uv.x - 0.5f) < 2.0f / static_cast<f32>(view.width));
    CHECK(std::fabs(planar.uv.y - 0.5f) < 2.0f / static_cast<f32>(view.height));
}

TEST_CASE(screen_space_ssr_hzb_frame_gate_falls_back_to_linear) {
    // A failed/missing build must force params5.x = 0 for that frame. The pass combines three
    // inputs through ssr_hzb_trace_active(); any false selects the no-HZB path.
    CHECK(!renderer::ssr_hzb_trace_active(false, true, true));
    CHECK(!renderer::ssr_hzb_trace_active(true, false, true));  // build failed
    CHECK(!renderer::ssr_hzb_trace_active(true, true, false));  // resolver returned null
    CHECK(renderer::ssr_hzb_trace_active(true, true, true));

    // The forced-linear branch is exactly the no-HZB reference. Pin that with the CPU oracle:
    // disabling Hi-Z (the state the gate produces) returns trace_ssr_ray() field for field.
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.1f;
    settings.max_roughness = 0.7f;
    settings.edge_fade = 0.02f;
    settings.distance_fade = 0.2f;
    settings.hiz_enabled = false;
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const auto sample_depth = [plane_depth](const Vec2&) { return plane_depth; };
    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 direction = normalize(Vec3{0.25f, 0.0f, -1.0f});
    const renderer::SsrRayHit reference =
        renderer::trace_ssr_ray(view, settings, origin, direction, sample_depth);
    const renderer::SsrRayHit gated = renderer::trace_ssr_ray_hiz(
        view, settings, {}, origin, direction, sample_depth, {});
    CHECK(gated.hit == reference.hit);
    CHECK_NEAR(gated.uv.x, reference.uv.x, 1.0e-7f);
    CHECK_NEAR(gated.uv.y, reference.uv.y, 1.0e-7f);
    CHECK_NEAR(gated.distance, reference.distance, 1.0e-6f);
    CHECK_NEAR(gated.confidence, reference.confidence, 1.0e-6f);
}

TEST_CASE(screen_space_ssr_hiz_gpu_cpu_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_hiz_gpu_cpu_parity");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_hiz_gpu_cpu_parity: no compute/storage images\n");
        return;
    }

    constexpr u32 kFull = 64;
    constexpr u32 kHalf = 32;
    constexpr u32 kFullPixels = kFull * kFull;
    constexpr u32 kHalfPixels = kHalf * kHalf;

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFull;
    view.height = kFull;

    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    // Left half: a plane. Right half: sky, so the same dispatch covers hits and misses.
    std::vector<f32> depth_data(kFullPixels, 1.0f);
    for (u32 y = 0; y < kFull; ++y) {
        for (u32 x = 0; x < kFull / 2u; ++x) {
            depth_data[static_cast<usize>(y) * kFull + x] = plane_depth;
        }
    }
    const TestSsrHzb hzb = build_ssr_hzb(kFull, kFull, depth_data);
    REQUIRE(hzb.layout.valid());
    std::vector<f32> hzb_data(hzb.pyramid.texel_count() * 2u);
    for (u32 level = 0; level < hzb.layout.level_count; ++level) {
        const u32 width = renderer::ssr_hzb_level_extent(hzb.layout.mip0_width, level);
        const u32 height = renderer::ssr_hzb_level_extent(hzb.layout.mip0_height, level);
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const renderer::SsrHzbSample cell = sample_ssr_hzb(hzb.pyramid, level, x, y);
                const usize index =
                    static_cast<usize>(renderer::ssr_hzb_level_offset(hzb.layout, level)) +
                    static_cast<usize>(y) * width + x;
                hzb_data[index * 2u + 0u] = cell.min_depth;
                hzb_data[index * 2u + 1u] = cell.max_depth;
            }
        }
    }

    // Constant world normal tilted away from the view axis so the reflected rays leave the camera
    // instead of being clipped at the near plane.
    const Vec3 world_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<u16> normal_data(kFullPixels * 4u);
    std::vector<u16> scene_data(kFullPixels * 4u);
    for (u32 index = 0; index < kFullPixels; ++index) {
        normal_data[index * 4u + 0u] = to_half(world_normal.x);
        normal_data[index * 4u + 1u] = to_half(world_normal.y);
        normal_data[index * 4u + 2u] = to_half(world_normal.z);
        normal_data[index * 4u + 3u] = to_half(1.0f);
        scene_data[index * 4u + 0u] = to_half(0.5f);
        scene_data[index * 4u + 1u] = to_half(0.25f);
        scene_data[index * 4u + 2u] = to_half(0.125f);
        scene_data[index * 4u + 3u] = to_half(1.0f);
    }

    const auto make_texture = [&](u32 width, u32 height, rhi::TextureFormat format,
                                  rhi::TextureUsage usage, const char* name) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = usage;
        desc.name = name;
        return device.create_texture(desc);
    };
    auto depth = make_texture(kFull, kFull, rhi::TextureFormat::R32Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_hiz_depth");
    auto normals = make_texture(kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                "ssr_hiz_normals");
    auto scene = make_texture(kFull, kFull, rhi::TextureFormat::Rgba16Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_hiz_scene");
    auto output = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                               rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                                   rhi::TextureUsage::TransferSrc,
                               "ssr_hiz_output");
    rhi::TextureDesc cube_desc;
    cube_desc.width = 1;
    cube_desc.height = 1;
    cube_desc.format = rhi::TextureFormat::Rgba16Float;
    cube_desc.usage = rhi::TextureUsage::Sampled;
    cube_desc.is_cubemap = true;
    cube_desc.name = "ssr_hiz_empty_cube";
    auto empty_cube = device.create_texture(cube_desc);
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(empty_cube != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));

    auto hzb_buffer = device.create_buffer(hzb_data.data(), hzb_data.size() * sizeof(f32),
                                           rhi::BufferUsage::Storage);
    REQUIRE(hzb_buffer != nullptr);

    struct alignas(16) HizParityParams {
        Mat4 view;
        Mat4 projection;
        Mat4 inverse_projection;
        Vec4 viewport;
        Vec4 params0;
        Vec4 params1;
        Vec4 params2;
        Vec4 params3;
        Vec4 params4;
        Vec4 params5;
        Vec4 params6;
    };
    static_assert(sizeof(HizParityParams) == 320);

    HizParityParams params{};
    params.view = view.view;
    params.projection = view.projection;
    params.inverse_projection = view.inverse_projection();
    params.viewport = Vec4(static_cast<f32>(kFull), static_cast<f32>(kFull),
                           static_cast<f32>(kHalf), static_cast<f32>(kHalf));
    params.params0 = Vec4(10.0f, 0.35f, 0.70f, 0.10f);
    // Zero edge and distance fade keeps the confidence independent of the exact hit parameter, so
    // the parity check is about the traversal decision and the hit/miss classification.
    params.params1 = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    params.params2 = Vec4(12.0f, 4.0f, view.near_plane, view.far_plane);
    params.params3 = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    params.params4 = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    params.params5 = Vec4(1.0f, static_cast<f32>(hzb.layout.mip0_width),
                          static_cast<f32>(hzb.layout.mip0_height),
                          static_cast<f32>(hzb.layout.level_count));
    params.params6 = Vec4(hzb.layout.half_mip0 ? 1.0f : 0.0f, 3.0f,
                          static_cast<f32>(renderer::kSsrHzbMaxCells), 0.0f);
    auto uniform = device.create_buffer(&params, sizeof(params), rhi::BufferUsage::Uniform);
    REQUIRE(uniform != nullptr);

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    auto point_sampler = device.create_sampler(point_desc);
    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    auto linear_sampler = device.create_sampler(linear_desc);
    rhi::SamplerDesc cube_sampler_desc;
    cube_sampler_desc.linear = true;
    cube_sampler_desc.repeat = false;
    cube_sampler_desc.mip_linear = true;
    auto cube_sampler = device.create_sampler(cube_sampler_desc);
    REQUIRE(point_sampler != nullptr);
    REQUIRE(linear_sampler != nullptr);
    REQUIRE(cube_sampler != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_uniform_buffer(0, *uniform, sizeof(params));
    set->write_combined_image_sampler(1, *depth, *point_sampler);
    set->write_combined_image_sampler(2, *normals, *point_sampler);
    set->write_combined_image_sampler(3, *normals, *point_sampler);
    set->write_combined_image_sampler(4, *scene, *linear_sampler);
    set->write_combined_image_sampler(5, *empty_cube, *cube_sampler);
    set->write_storage_image(6, *output);
    set->write_storage_buffer(7, *hzb_buffer);

    const std::filesystem::path shader_path = effect_shader_dir() / "ssr_trace.comp.spv";
    std::ifstream shader_file(shader_path, std::ios::binary | std::ios::ate);
    REQUIRE(static_cast<bool>(shader_file));
    const std::streamsize shader_size = shader_file.tellg();
    std::vector<u8> spirv(static_cast<usize>(shader_size));
    shader_file.seekg(0, std::ios::beg);
    shader_file.read(reinterpret_cast<char*>(spirv.data()), shader_size);
    REQUIRE(shader_file.good() || shader_file.eof());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "ssr-hiz-parity";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u64 readback_bytes = static_cast<u64>(kHalfPixels) * 4u * sizeof(u16);
    auto staging = device.create_buffer(nullptr, readback_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        // The fallback cube is bound but never sampled when `has_fallback == 0`; the layout still
        // has to match the descriptor, so transition it explicitly.
        commands.transition(*empty_cube, rhi::TextureLayout::ShaderRead);
        commands.transition(*output, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.dispatch((kHalf + 7u) / 8u, (kHalf + 7u) / 8u, 1u);
        commands.transition(*output, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*output, *staging);
    });
    REQUIRE(submitted);
    std::vector<u16> captured(kHalfPixels * 4u);
    REQUIRE(staging->read(captured.data(), readback_bytes));

    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.10f;
    settings.max_roughness = 0.70f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    settings.hiz_enabled = true;
    settings.hiz_start_level = 3;
    settings.hiz_max_cells = renderer::kSsrHzbMaxCells;

    const auto sample_depth = [&depth_data](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(kFull)), kFull - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(kFull)), kFull - 1u);
        return depth_data[static_cast<usize>(y) * kFull + x];
    };
    const auto sample_hzb = [&hzb](u32 level, u32 x, u32 y) {
        return sample_ssr_hzb(hzb.pyramid, level, x, y);
    };

    f32 maximum_confidence_error = 0.0f;
    u32 hit_mismatches = 0;
    u32 expected_hits = 0;
    f32 maximum_color_error = 0.0f;
    for (u32 y = 0; y < kHalf; ++y) {
        for (u32 x = 0; x < kHalf; ++x) {
            const u32 full_x = x * 2u + 1u;
            const u32 full_y = y * 2u + 1u;
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(kFull),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(kFull)};
            const usize output_index = (static_cast<usize>(y) * kHalf + x) * 4u;
            const f32 gpu_confidence = from_half(captured[output_index + 3u]);

            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            f32 expected_red = 0.0f;
            f32 expected_green = 0.0f;
            f32 expected_blue = 0.0f;
            const f32 centre_depth = depth_data[static_cast<usize>(full_y) * kFull + full_x];
            if (centre_depth < 0.999999f) {
                const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, centre_depth, 1.0f};
                const Vec4 view_clip = view.inverse_projection() * clip;
                const f32 inverse_w = 1.0f / std::max(view_clip.w, 1.0e-6f);
                const Vec3 view_position{view_clip.x * inverse_w, view_clip.y * inverse_w,
                                         view_clip.z * inverse_w};
                const Vec3 view_direction = normalize(view_position);
                Vec3 reflection = view_direction - world_normal * (2.0f * dot(view_direction, world_normal));
                if (dot(reflection, world_normal) < 0.0f) {
                    reflection = reflection - world_normal * (2.0f * dot(reflection, world_normal));
                }
                reflection = normalize(reflection);
                const Vec3 origin =
                    view_position + world_normal * (settings.thickness * 0.5f + 0.005f);
                const renderer::SsrRayHit expected = renderer::trace_ssr_ray_hiz(
                    view, settings, hzb.layout, origin, reflection, sample_depth, sample_hzb);
                expected_hit = expected.hit;
                expected_confidence = expected.hit ? expected.confidence : 0.0f;
                if (expected.hit) {
                    ++expected_hits;
                    expected_red = 0.5f;
                    expected_green = 0.25f;
                    expected_blue = 0.125f;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (gpu_hit != expected_hit) {
                ++hit_mismatches;
            }
            maximum_confidence_error =
                std::max(maximum_confidence_error, std::fabs(gpu_confidence - expected_confidence));
            maximum_color_error =
                std::max({maximum_color_error,
                          std::fabs(from_half(captured[output_index + 0u]) - expected_red),
                          std::fabs(from_half(captured[output_index + 1u]) - expected_green),
                          std::fabs(from_half(captured[output_index + 2u]) - expected_blue)});
        }
    }
    CHECK(hit_mismatches == 0u);
    CHECK(expected_hits > 100u);
    CHECK(maximum_confidence_error < 2.0e-3f);
    CHECK(maximum_color_error < 2.0e-3f);

    // A frame whose build failed sets params5.x = 0. Prove that branch is the no-HZB reference:
    // dispatch the same shader with Hi-Z disabled and compare it with trace_ssr_ray().
    params.params5.x = 0.0f;
    (void)uniform->write(&params, sizeof(params));
    const bool linear_submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*output, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.dispatch((kHalf + 7u) / 8u, (kHalf + 7u) / 8u, 1u);
        commands.transition(*output, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*output, *staging);
    });
    REQUIRE(linear_submitted);
    std::vector<u16> linear_captured(kHalfPixels * 4u);
    REQUIRE(staging->read(linear_captured.data(), readback_bytes));

    f32 maximum_linear_error = 0.0f;
    u32 linear_mismatches = 0;
    u32 linear_hits = 0;
    for (u32 y = 0; y < kHalf; ++y) {
        for (u32 x = 0; x < kHalf; ++x) {
            const u32 full_x = x * 2u + 1u;
            const u32 full_y = y * 2u + 1u;
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(kFull),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(kFull)};
            const usize output_index = (static_cast<usize>(y) * kHalf + x) * 4u;
            const f32 gpu_confidence = from_half(linear_captured[output_index + 3u]);

            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            f32 expected_red = 0.0f;
            f32 expected_green = 0.0f;
            f32 expected_blue = 0.0f;
            const f32 centre_depth = depth_data[static_cast<usize>(full_y) * kFull + full_x];
            if (centre_depth < 0.999999f) {
                const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, centre_depth, 1.0f};
                const Vec4 view_clip = view.inverse_projection() * clip;
                const f32 inverse_w = 1.0f / std::max(view_clip.w, 1.0e-6f);
                const Vec3 view_position{view_clip.x * inverse_w, view_clip.y * inverse_w,
                                         view_clip.z * inverse_w};
                const Vec3 view_direction = normalize(view_position);
                Vec3 reflection =
                    view_direction - world_normal * (2.0f * dot(view_direction, world_normal));
                if (dot(reflection, world_normal) < 0.0f) {
                    reflection = reflection - world_normal * (2.0f * dot(reflection, world_normal));
                }
                reflection = normalize(reflection);
                const Vec3 origin =
                    view_position + world_normal * (settings.thickness * 0.5f + 0.005f);
                const renderer::SsrRayHit expected =
                    renderer::trace_ssr_ray(view, settings, origin, reflection, sample_depth);
                expected_hit = expected.hit;
                expected_confidence = expected.hit ? expected.confidence : 0.0f;
                if (expected.hit) {
                    ++linear_hits;
                    expected_red = 0.5f;
                    expected_green = 0.25f;
                    expected_blue = 0.125f;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (gpu_hit != expected_hit) {
                ++linear_mismatches;
            }
            maximum_linear_error =
                std::max({maximum_linear_error,
                          std::fabs(gpu_confidence - expected_confidence),
                          std::fabs(from_half(linear_captured[output_index + 0u]) - expected_red),
                          std::fabs(from_half(linear_captured[output_index + 1u]) - expected_green),
                          std::fabs(from_half(linear_captured[output_index + 2u]) - expected_blue)});
        }
    }
    CHECK(linear_mismatches == 0u);
    CHECK(linear_hits > 100u);
    CHECK(maximum_linear_error < 2.0e-3f);
}

TEST_CASE(screen_space_ssr_cone_gpu_cpu_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_cone_gpu_cpu_parity");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_cone_gpu_cpu_parity: no compute/storage images\n");
        return;
    }

    constexpr u32 kFull = 64;
    constexpr u32 kHalf = 32;
    constexpr u32 kFullPixels = kFull * kFull;
    constexpr u32 kHalfPixels = kHalf * kHalf;

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFull;
    view.height = kFull;

    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    // Left half: a coherent plane. Right half: sky. A horizontal velocity strip on the left forces
    // those 8x8 tiles into the complex class without changing their depth.
    std::vector<f32> depth_data(kFullPixels, 1.0f);
    for (u32 y = 0; y < kFull; ++y) {
        for (u32 x = 0; x < kFull / 2u; ++x) {
            depth_data[static_cast<usize>(y) * kFull + x] = plane_depth;
        }
    }
    const Vec3 world_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<u16> normal_data(kFullPixels * 4u);
    std::vector<u16> scene_data(kFullPixels * 4u);
    std::vector<u16> velocity_data(kFullPixels * 2u);
    for (u32 y = 0; y < kFull; ++y) {
        for (u32 x = 0; x < kFull; ++x) {
            const usize index = static_cast<usize>(y) * kFull + x;
            normal_data[index * 4u + 0u] = to_half(world_normal.x);
            normal_data[index * 4u + 1u] = to_half(world_normal.y);
            normal_data[index * 4u + 2u] = to_half(world_normal.z);
            normal_data[index * 4u + 3u] = to_half(1.0f);
            scene_data[index * 4u + 0u] = to_half(0.5f);
            scene_data[index * 4u + 1u] = to_half(0.25f);
            scene_data[index * 4u + 2u] = to_half(0.125f);
            scene_data[index * 4u + 3u] = to_half(1.0f);
            const f32 velocity = (x >= 8u && x < 24u) ? 0.03f : 0.0f;
            velocity_data[index * 2u + 0u] = to_half(velocity);
            velocity_data[index * 2u + 1u] = to_half(0.0f);
        }
    }

    const auto make_texture = [&](u32 width, u32 height, rhi::TextureFormat format,
                                  rhi::TextureUsage usage, const char* name) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = usage;
        desc.name = name;
        return device.create_texture(desc);
    };
    auto depth = make_texture(kFull, kFull, rhi::TextureFormat::R32Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_cone_depth");
    auto normals = make_texture(kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                "ssr_cone_normals");
    auto scene = make_texture(kFull, kFull, rhi::TextureFormat::Rgba16Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_cone_scene");
    auto velocity = make_texture(kFull, kFull, rhi::TextureFormat::Rg16Float,
                                 rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                 "ssr_cone_velocity");
    auto output = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                               rhi::TextureUsage::Storage | rhi::TextureUsage::TransferSrc,
                               "ssr_cone_output");
    auto classification = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba8Unorm,
                                       rhi::TextureUsage::Storage |
                                           rhi::TextureUsage::TransferSrc,
                                       "ssr_cone_class");
    rhi::TextureDesc cube_desc;
    cube_desc.width = 1;
    cube_desc.height = 1;
    cube_desc.format = rhi::TextureFormat::Rgba16Float;
    cube_desc.usage = rhi::TextureUsage::Sampled;
    cube_desc.is_cubemap = true;
    cube_desc.name = "ssr_cone_empty_cube";
    auto empty_cube = device.create_texture(cube_desc);
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(classification != nullptr);
    REQUIRE(empty_cube != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*velocity, velocity_data.data(),
                                  velocity_data.size() * sizeof(u16)));

    renderer::SsrSettings settings = make_hiz_settings();
    settings.hiz_enabled = false;
    settings.cone_enabled = true;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;

    struct alignas(16) ConeParityParams {
        Mat4 view;
        Mat4 projection;
        Mat4 inverse_projection;
        Vec4 viewport;
        Vec4 params0;
        Vec4 params1;
        Vec4 params2;
        Vec4 params3;
        Vec4 params4;
        Vec4 params5;
        Vec4 params6;
        Vec4 params7;
        Vec4 params8;
        Vec4 params9;
    };
    static_assert(sizeof(ConeParityParams) == 368);
    ConeParityParams params{};
    params.view = view.view;
    params.projection = view.projection;
    params.inverse_projection = view.inverse_projection();
    params.viewport = Vec4(static_cast<f32>(kFull), static_cast<f32>(kFull),
                           static_cast<f32>(kHalf), static_cast<f32>(kHalf));
    params.params0 = Vec4(settings.max_distance, settings.thickness, settings.max_roughness,
                          settings.material_roughness);
    params.params1 = Vec4(settings.intensity, settings.edge_fade, settings.distance_fade, 0.0f);
    params.params2 = Vec4(static_cast<f32>(settings.steps), static_cast<f32>(settings.refine_steps),
                          view.near_plane, view.far_plane);
    params.params3 = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    params.params4 = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    params.params5 = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    params.params6 = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    params.params7 = Vec4(1.0f, static_cast<f32>(renderer::kSsrTileSize),
                          settings.cone_base_radius, settings.cone_roughness_radius);
    params.params8 = Vec4(settings.cone_distance_radius, settings.cone_thickness_scale,
                          settings.cone_planar_step_scale, settings.cone_planar_depth_range);
    params.params9 = Vec4(settings.cone_planar_normal_coherence, settings.cone_sky_fraction,
                          settings.cone_planar_max_velocity, 1.0f);
    auto uniform = device.create_buffer(&params, sizeof(params), rhi::BufferUsage::Uniform);
    REQUIRE(uniform != nullptr);

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {9, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    auto point_sampler = device.create_sampler(point_desc);
    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    auto linear_sampler = device.create_sampler(linear_desc);
    rhi::SamplerDesc cube_sampler_desc;
    cube_sampler_desc.linear = true;
    cube_sampler_desc.repeat = false;
    cube_sampler_desc.mip_linear = true;
    auto cube_sampler = device.create_sampler(cube_sampler_desc);
    REQUIRE(point_sampler != nullptr);
    REQUIRE(linear_sampler != nullptr);
    REQUIRE(cube_sampler != nullptr);
    // Binding 7 is statically used by the Hi-Z branch but this test keeps params5.x = 0.
    const f32 empty_hzb[2] = {1.0f, 0.0f};
    auto empty_hzb_buffer =
        device.create_buffer(empty_hzb, sizeof(empty_hzb), rhi::BufferUsage::Storage);
    REQUIRE(empty_hzb_buffer != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_uniform_buffer(0, *uniform, sizeof(params));
    set->write_combined_image_sampler(1, *depth, *point_sampler);
    set->write_combined_image_sampler(2, *normals, *point_sampler);
    set->write_combined_image_sampler(3, *normals, *point_sampler);
    set->write_combined_image_sampler(4, *scene, *linear_sampler);
    set->write_combined_image_sampler(5, *empty_cube, *cube_sampler);
    set->write_storage_image(6, *output);
    set->write_storage_buffer(7, *empty_hzb_buffer);
    set->write_storage_image(8, *classification);
    set->write_combined_image_sampler(9, *velocity, *point_sampler);

    const std::filesystem::path shader_path = effect_shader_dir() / "ssr_trace.comp.spv";
    std::ifstream shader_file(shader_path, std::ios::binary | std::ios::ate);
    REQUIRE(static_cast<bool>(shader_file));
    const std::streamsize shader_size = shader_file.tellg();
    std::vector<u8> spirv(static_cast<usize>(shader_size));
    shader_file.seekg(0, std::ios::beg);
    shader_file.read(reinterpret_cast<char*>(spirv.data()), shader_size);
    REQUIRE(shader_file.good() || shader_file.eof());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "ssr-cone-parity";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u64 trace_bytes = static_cast<u64>(kHalfPixels) * 4u * sizeof(u16);
    const u64 class_bytes = static_cast<u64>(kHalfPixels) * 4u;
    auto trace_staging = device.create_buffer(nullptr, trace_bytes, rhi::BufferUsage::Staging);
    auto class_staging = device.create_buffer(nullptr, class_bytes, rhi::BufferUsage::Staging);
    REQUIRE(trace_staging != nullptr);
    REQUIRE(class_staging != nullptr);

    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*empty_cube, rhi::TextureLayout::ShaderRead);
        commands.transition(*output, rhi::TextureLayout::General);
        commands.transition(*classification, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.dispatch((kHalf + 7u) / 8u, (kHalf + 7u) / 8u, 1u);
        commands.transition(*output, rhi::TextureLayout::TransferSrc);
        commands.transition(*classification, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*output, *trace_staging);
        commands.copy_texture_to_buffer(*classification, *class_staging);
    });
    REQUIRE(submitted);
    std::vector<u16> captured(kHalfPixels * 4u);
    std::vector<u8> captured_class(kHalfPixels * 4u);
    REQUIRE(trace_staging->read(captured.data(), trace_bytes));
    REQUIRE(class_staging->read(captured_class.data(), class_bytes));

    const auto sample_depth = [&depth_data](const Vec2& uv) {
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(kFull)), kFull - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(kFull)), kFull - 1u);
        return depth_data[static_cast<usize>(y) * kFull + x];
    };
    renderer::SsrTileSampleInputs tile_inputs;
    tile_inputs.sample_depth = [&depth_data](u32 x, u32 y) {
        return depth_data[static_cast<usize>(y) * kFull + x];
    };
    tile_inputs.sample_view_normal = [&world_normal](u32, u32) { return world_normal; };
    tile_inputs.sample_velocity = [&velocity_data](u32 x, u32 y) {
        const usize index = (static_cast<usize>(y) * kFull + x) * 2u;
        return Vec2{from_half(velocity_data[index]), from_half(velocity_data[index + 1u])};
    };

    u32 class_mismatches = 0;
    u32 hit_mismatches = 0;
    u32 expected_hits = 0;
    u32 gpu_hits = 0;
    u32 sky_tiles = 0;
    u32 planar_tiles = 0;
    u32 complex_tiles = 0;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_color_error = 0.0f;
    for (u32 y = 0; y < kHalf; ++y) {
        for (u32 x = 0; x < kHalf; ++x) {
            const u32 full_x = x * 2u + 1u;
            const u32 full_y = y * 2u + 1u;
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(kFull),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(kFull)};
            const usize pixel = static_cast<usize>(y) * kHalf + x;
            const renderer::SsrTileStats stats = renderer::ssr_tile_stats(
                view, full_x / renderer::kSsrTileSize, full_y / renderer::kSsrTileSize,
                tile_inputs);
            const renderer::SsrTileClass expected_class =
                renderer::ssr_classify_tile(stats, settings);
            const u32 gpu_class = captured_class[pixel * 4u + 0u];
            if (gpu_class != static_cast<u32>(expected_class)) {
                ++class_mismatches;
            }
            if (expected_class == renderer::SsrTileClass::Sky) {
                ++sky_tiles;
            } else if (expected_class == renderer::SsrTileClass::Planar) {
                ++planar_tiles;
            } else {
                ++complex_tiles;
            }

            const usize output_index = pixel * 4u;
            const f32 gpu_confidence = from_half(captured[output_index + 3u]);
            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            f32 expected_red = 0.0f;
            f32 expected_green = 0.0f;
            f32 expected_blue = 0.0f;
            const f32 centre_depth = depth_data[static_cast<usize>(full_y) * kFull + full_x];
            if (centre_depth < 0.999999f) {
                const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, centre_depth, 1.0f};
                const Vec4 view_clip = view.inverse_projection() * clip;
                const f32 inverse_w = 1.0f / std::max(view_clip.w, 1.0e-6f);
                const Vec3 view_position{view_clip.x * inverse_w, view_clip.y * inverse_w,
                                         view_clip.z * inverse_w};
                const Vec3 view_direction = normalize(view_position);
                Vec3 reflection =
                    view_direction - world_normal * (2.0f * dot(view_direction, world_normal));
                if (dot(reflection, world_normal) < 0.0f) {
                    reflection = reflection - world_normal * (2.0f * dot(reflection, world_normal));
                }
                reflection = normalize(reflection);
                const Vec3 origin =
                    view_position + world_normal * (settings.thickness * 0.5f + 0.005f);
                const renderer::SsrRayHit expected = renderer::trace_ssr_ray_cone(
                    view, settings, {}, expected_class, origin, reflection, sample_depth, {});
                expected_hit = expected.hit;
                expected_confidence = expected.hit ? expected.confidence : 0.0f;
                if (expected.hit) {
                    ++expected_hits;
                    expected_red = 0.5f;
                    expected_green = 0.25f;
                    expected_blue = 0.125f;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (gpu_hit) {
                ++gpu_hits;
            }
            if (gpu_hit != expected_hit) {
                ++hit_mismatches;
            }
            maximum_confidence_error =
                std::max(maximum_confidence_error, std::fabs(gpu_confidence - expected_confidence));
            maximum_color_error =
                std::max({maximum_color_error,
                          std::fabs(from_half(captured[output_index + 0u]) - expected_red),
                          std::fabs(from_half(captured[output_index + 1u]) - expected_green),
                          std::fabs(from_half(captured[output_index + 2u]) - expected_blue)});
        }
    }
    std::printf("    cone parity: %u sky / %u planar / %u complex tiles, %u GPU hits, "
                "%u expected hits, class mismatches %u, hit mismatches %u, max confidence "
                "%.3e, max colour %.3e\n",
                sky_tiles, planar_tiles, complex_tiles, gpu_hits, expected_hits,
                class_mismatches, hit_mismatches, maximum_confidence_error, maximum_color_error);
    CHECK(sky_tiles > 0u);
    CHECK(planar_tiles > 0u);
    CHECK(complex_tiles > 0u);
    CHECK(class_mismatches == 0u);
    CHECK(hit_mismatches == 0u);
    CHECK(expected_hits > 32u);
    CHECK(maximum_confidence_error < 2.0e-3f);
    CHECK(maximum_color_error < 2.0e-3f);
}
