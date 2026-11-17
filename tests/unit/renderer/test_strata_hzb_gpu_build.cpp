// test_strata_hzb_gpu_build.cpp - part of tests/unit/renderer/test_strata_hzb.cpp, split out by the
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

TEST_CASE(strata_hzb_gpu_cull_is_a_subset_and_off_matches_the_cut) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_hzb_gpu_cull_is_a_subset_and_off_matches_the_cut");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_gpu_cull_is_a_subset_and_off_matches_the_cut: compute "
                    "unavailable\n");
        return;
    }
    const std::vector<u8> cull_spirv = read_effect_spirv("strata_cull.comp.spv");
    const std::vector<u8> build_spirv = read_effect_spirv("strata_hzb_build.comp.spv");
    REQUIRE(!cull_spirv.empty());
    REQUIRE(!build_spirv.empty());

    // One root cluster on the z = 0 plane, seen from (0.5, 0.5, 3). A constant 0.5 depth image
    // represents an opaque wall in front of it, so the HZB must reject it; disabling the pass
    // must reproduce the unfiltered cut exactly.
    asset::StrataAsset strata;
    asset::StrataCluster cluster;
    cluster.index_count = 3u;
    cluster.first_index = 0u;
    cluster.center = {0.5f, 0.5f, 0.0f};
    cluster.radius = 0.2f;
    cluster.bounds_min = {0.4f, 0.4f, -0.01f};
    cluster.bounds_max = {0.6f, 0.6f, 0.01f};
    cluster.parent = asset::kStrataNoParent;
    strata.clusters.push_back(cluster);

    constexpr u32 extent = 64u;
    const std::filesystem::path build_shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    StrataHzbPass builder;
    REQUIRE(builder.create(gpu.device(), build_shader, extent, extent));

    std::vector<f32> depth(static_cast<usize>(extent) * extent, 0.5f);
    rhi::TextureDesc depth_desc;
    depth_desc.width = extent;
    depth_desc.height = extent;
    depth_desc.format = rhi::TextureFormat::R32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    depth_desc.name = "strata_hzb_cull_depth";
    auto depth_texture = gpu.device().create_texture(depth_desc);
    REQUIRE(depth_texture != nullptr);
    REQUIRE(gpu.device().upload_texture(*depth_texture, depth.data(), depth.size() * sizeof(f32)));

    StrataHzbViewStamp stamp;
    stamp.width = extent;
    stamp.height = extent;
    stamp.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                            Mat4::look_at_rh({0.5f, 0.5f, 3.0f}, {0.5f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.0f});
    stamp.eye = {0.5f, 0.5f, 3.0f};
    stamp.forward = {0.0f, 0.0f, -1.0f};

    // Frame 0 culls against slot 1, so build that slot explicitly.
    bool built = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        built = builder.record(commands, *depth_texture, extent, extent, 1u, stamp);
    }));
    REQUIRE(built);

    asset::StrataView view;
    view.view_projection = stamp.view_projection;
    view.eye = stamp.eye;
    view.forward = stamp.forward;
    view.viewport_height = static_cast<f32>(extent);
    view.tan_half_fov_y = std::tan(1.0471976f * 0.5f);
    view.near_plane = 0.1f;
    view.error_px = 1000.0f;

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = cull_spirv;
    desc.hzb_buffers[0] = builder.buffer_for_slot(0u);
    desc.hzb_buffers[1] = builder.buffer_for_slot(1u);
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());

    std::vector<u32> visible(culler.capacity());
    std::vector<u32> args(culler.capacity() * 5u);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        culler.set_hzb(true, builder.level_count(), extent, extent);
        recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
    }));
    REQUIRE(recorded);
    u32 hzb_count = 0;
    REQUIRE(culler.readback(hzb_count, visible, args));
    CHECK(hzb_count == 0u);

    // CPU reference agrees with the GPU rejection.
    const StrataHzbPyramid pyramid = strata_hzb_build_cpu(extent, extent, depth);
    REQUIRE(pyramid.valid());
    asset::StrataCut base_cut;
    base_cut.clusters = {0u};
    base_cut.triangle_count = 1u;
    asset::StrataCut filtered;
    StrataHzbFilterStats stats;
    REQUIRE(strata_hzb_filter_cut_cpu(strata, base_cut, pyramid, view, filtered, &stats));
    CHECK(filtered.clusters.empty());
    CHECK(stats.rejected == 1u);

    // Disabled HZB: the original cut passes through unchanged.
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        culler.set_hzb(false, 0u, 0u, 0u);
        recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
    }));
    REQUIRE(recorded);
    u32 plain_count = 0;
    REQUIRE(culler.readback(plain_count, visible, args));
    CHECK(plain_count == 1u);
    CHECK(visible[0] == 0u);
}

TEST_CASE(strata_hzb_gpu_build_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_hzb_gpu_build_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_gpu_build_matches_cpu: compute unavailable\n");
        return;
    }
    const std::vector<u8> spirv = read_effect_spirv("strata_hzb_build.comp.spv");
    REQUIRE(!spirv.empty());

    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    std::vector<f32> depth(static_cast<usize>(width) * height);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            depth[static_cast<usize>(y) * width + x] = static_cast<f32>((x + y) % 7u + 1u) * 0.1f;
        }
    }
    const StrataHzbPyramid reference = strata_hzb_build_cpu(width, height, depth);
    REQUIRE(reference.valid());

    const std::filesystem::path shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    StrataHzbPass pass;
    REQUIRE(pass.create(gpu.device(), shader, width, height));
    REQUIRE(pass.level_count() == strata_hzb_level_count(width, height));

    rhi::TextureDesc depth_desc;
    depth_desc.width = width;
    depth_desc.height = height;
    depth_desc.format = rhi::TextureFormat::R32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    depth_desc.name = "strata_hzb_test_depth";
    auto depth_texture = gpu.device().create_texture(depth_desc);
    REQUIRE(depth_texture != nullptr);
    REQUIRE(gpu.device().upload_texture(*depth_texture, depth.data(), depth.size() * sizeof(f32)));

    StrataHzbViewStamp stamp;
    stamp.width = width;
    stamp.height = height;
    stamp.view_projection = Mat4::identity();
    stamp.eye = {0.0f, 0.0f, 3.0f};
    stamp.forward = {0.0f, 0.0f, -1.0f};
    stamp.near_plane = 0.1f;
    stamp.tan_half_fov_y = 0.57735026f;

    const u64 bytes = static_cast<u64>(reference.texel_count()) * sizeof(f32) * 2u;
    auto readback = gpu.device().create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(readback != nullptr);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = pass.record(commands, *depth_texture, width, height, 0u, stamp);
        if (recorded) {
            commands.buffer_barrier(*pass.buffer_for_slot(0u), rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*pass.buffer_for_slot(0u), *readback, bytes);
            commands.buffer_barrier(*readback, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::HostRead);
        }
    }));
    REQUIRE(recorded);

    std::vector<f32> gpu_data(static_cast<usize>(reference.texel_count()) * 2u);
    REQUIRE(readback->read(gpu_data.data(), bytes));
    f32 worst_min = 0.0f;
    f32 worst_max = 0.0f;
    const auto compare = [&](usize index) {
        const f32 expected_min = reference.min_depth[index];
        const f32 expected_max = reference.max_depth[index];
        worst_min = std::max(worst_min, std::abs(gpu_data[index * 2u + 0u] - expected_min));
        worst_max = std::max(worst_max, std::abs(gpu_data[index * 2u + 1u] - expected_max));
    };
    for (usize index = 0; index < reference.texel_count(); ++index) {
        compare(index);
    }
    CHECK(worst_min <= 1.0e-6f);
    CHECK(worst_max <= 1.0e-6f);

    CHECK(!pass.ready_for_cull(0u, width, height, stamp));
    CHECK(pass.ready_for_cull(1u, width, height, stamp));
    StrataHzbViewStamp moved = stamp;
    moved.eye.y += 5.0f;
    CHECK(!pass.ready_for_cull(1u, width, height, moved));
    CHECK(!pass.ready_for_cull(1u, width + 1u, height, stamp));

    std::printf("    strata HZB GPU/CPU worst min %.7f max %.7f over %zu texels\n",
                static_cast<double>(worst_min), static_cast<double>(worst_max), reference.texel_count());
}

TEST_CASE(strata_hzb_half_rect_rounding) {
    StrataHzbBuildOptions half;
    half.half_mip0 = true;
    std::vector<f32> depth(8u * 4u, 0.25f);
    const StrataHzbPyramid pyramid = strata_hzb_build_cpu(8u, 4u, depth, half);
    REQUIRE(pyramid.valid());

    // Two pixels per mip-0 texel: a rect must cover the whole 2 x 2 block.
    StrataHzbTexelRect rect = strata_hzb_texel_rect_cpu(pyramid, 0, 0, 1, 1, 0u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 0 && rect.y0 == 0 && rect.x1 == 0 && rect.y1 == 0);

    rect = strata_hzb_texel_rect_cpu(pyramid, 0, 0, 0, 1, 0u);
    CHECK(!rect.valid); // only one column: no fully covered texel
    rect = strata_hzb_texel_rect_cpu(pyramid, 1, 0, 1, 1, 0u);
    CHECK(!rect.valid);

    rect = strata_hzb_texel_rect_cpu(pyramid, 2, 2, 3, 3, 0u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 1 && rect.y0 == 1 && rect.x1 == 1 && rect.y1 == 1);

    rect = strata_hzb_texel_rect_cpu(pyramid, 6, 2, 7, 3, 0u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 3 && rect.y0 == 1 && rect.x1 == 3 && rect.y1 == 1);

    // Level 1 covers 4 x 4 pixels per texel.
    rect = strata_hzb_texel_rect_cpu(pyramid, 0, 0, 3, 3, 1u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 0 && rect.y0 == 0 && rect.x1 == 0 && rect.y1 == 0);
    rect = strata_hzb_texel_rect_cpu(pyramid, 0, 0, 2, 2, 1u);
    CHECK(!rect.valid);

    // The full-resolution reference maps pixels 1:1 at level 0.
    const StrataHzbPyramid full = strata_hzb_build_cpu(8u, 4u, depth);
    rect = strata_hzb_texel_rect_cpu(full, 1, 1, 2, 2, 0u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 1 && rect.y0 == 1 && rect.x1 == 2 && rect.y1 == 2);

    // Odd extents: the trailing pixel is its own clipped texel, not dropped.
    std::vector<f32> odd(7u * 5u, 0.25f);
    const StrataHzbPyramid odd_half = strata_hzb_build_cpu(7u, 5u, odd, half);
    CHECK(odd_half.width == 4u);
    CHECK(odd_half.height == 3u);
    rect = strata_hzb_texel_rect_cpu(odd_half, 6, 4, 6, 4, 0u);
    CHECK(rect.valid);
    CHECK(rect.x0 == 3 && rect.y0 == 2 && rect.x1 == 3 && rect.y1 == 2);
}

