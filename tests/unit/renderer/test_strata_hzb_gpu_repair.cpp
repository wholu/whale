// test_strata_hzb_gpu_repair.cpp - part of tests/unit/renderer/test_strata_hzb.cpp, split out by the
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

TEST_CASE(strata_hzb_repair_restores_exactly_the_newly_visible_set) {
    const asset::StrataAsset strata = make_repair_asset();
    const asset::StrataCut cut = make_repair_cut();
    const asset::StrataView view = make_repair_view();
    StrataHzbBuildOptions half;
    half.half_mip0 = true;

    for (const bool use_half : {false, true}) {
        half.half_mip0 = use_half;
        const StrataHzbPyramid previous = strata_hzb_build_cpu(
            kRepairExtent, kRepairExtent, wall_depth(32u), half);
        const StrataHzbPyramid current = strata_hzb_build_cpu(
            kRepairExtent, kRepairExtent, wall_depth(16u), half);
        REQUIRE(previous.valid());
        REQUIRE(current.valid());

        asset::StrataCut main_cut;
        asset::StrataCut repair_cut;
        StrataHzbFrameStats stats;
        REQUIRE(strata_hzb_frame_cpu(strata, cut, previous, current, view, main_cut, repair_cut,
                                     &stats));
        // B (index 2) is never covered. A (index 0) was rejected by the old wall and is visible
        // again. C (index 1) is still behind the wall.
        REQUIRE(main_cut.clusters.size() == 1u);
        CHECK(main_cut.clusters[0] == 2u);
        REQUIRE(repair_cut.clusters.size() == 1u);
        CHECK(repair_cut.clusters[0] == 0u);
        CHECK(stats.tested == 3u);
        CHECK(stats.pre_repair_rejected == 2u);
        CHECK(stats.repaired == 1u);
        CHECK(stats.still_rejected == 1u);
        CHECK(stats.final_visible == 2u);
        // The two draw lists are disjoint; the union is exactly the current-frame visible set.
        CHECK(!contains(main_cut.clusters, repair_cut.clusters[0]));
        CHECK(!contains(repair_cut.clusters, 1u));

        // No dynamic change: the repair list is empty and nothing is drawn twice.
        asset::StrataCut static_main;
        asset::StrataCut static_repair;
        StrataHzbFrameStats static_stats;
        REQUIRE(strata_hzb_frame_cpu(strata, cut, previous, previous, view, static_main,
                                     static_repair, &static_stats));
        CHECK(static_main.clusters.size() == 1u);
        CHECK(static_repair.clusters.empty());
        CHECK(static_stats.repaired == 0u);
        CHECK(static_stats.still_rejected == 2u);

        // Wall removed entirely: both previously rejected clusters are restored.
        const StrataHzbPyramid empty = strata_hzb_build_cpu(
            kRepairExtent, kRepairExtent, flat_depth_for_extent(1.0f), half);
        asset::StrataCut open_main;
        asset::StrataCut open_repair;
        StrataHzbFrameStats open_stats;
        REQUIRE(strata_hzb_frame_cpu(strata, cut, previous, empty, view, open_main, open_repair,
                                     &open_stats));
        REQUIRE(open_repair.clusters.size() == 2u);
        CHECK(open_repair.clusters[0] == 0u);
        CHECK(open_repair.clusters[1] == 1u);
        CHECK(open_stats.final_visible == 3u);

        // Determinism: identical input -> identical lists.
        asset::StrataCut again_main;
        asset::StrataCut again_repair;
        REQUIRE(strata_hzb_frame_cpu(strata, cut, previous, current, view, again_main,
                                     again_repair));
        CHECK(again_main.clusters == main_cut.clusters);
        CHECK(again_repair.clusters == repair_cut.clusters);
    }

    // An invalid current pyramid restores nothing; the disabled path stays byte-identical.
    const StrataHzbPyramid previous =
        strata_hzb_build_cpu(kRepairExtent, kRepairExtent, wall_depth(32u), half);
    const std::vector<u32> rejected = {0u, 1u};
    asset::StrataCut repair;
    StrataHzbRepairStats repair_stats;
    REQUIRE(strata_hzb_repair_cut_cpu(strata, rejected, StrataHzbPyramid{}, view, repair,
                                      &repair_stats));
    CHECK(repair.clusters.empty());
    CHECK(repair_stats.still_rejected == 2u);
    (void)previous;
}

TEST_CASE(strata_hzb_gpu_half_build_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_hzb_gpu_half_build_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_gpu_half_build_matches_cpu: compute unavailable\n");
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
    StrataHzbBuildOptions options;
    options.half_mip0 = true;
    const StrataHzbPyramid reference = strata_hzb_build_cpu(width, height, depth, options);
    REQUIRE(reference.valid());
    CHECK(reference.width == 4u);
    CHECK(reference.texel_count() == 4u * 4u + 2u * 2u + 1u);

    const std::filesystem::path shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    StrataHzbPass pass;
    REQUIRE(pass.create(gpu.device(), shader, width, height, options));
    CHECK(pass.half_mip0());
    CHECK(pass.mip0_width(width) == 4u);
    CHECK(pass.level_count() == strata_hzb_level_count(4u, 4u));

    rhi::TextureDesc depth_desc;
    depth_desc.width = width;
    depth_desc.height = height;
    depth_desc.format = rhi::TextureFormat::R32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    depth_desc.name = "strata_hzb_half_depth";
    auto depth_texture = gpu.device().create_texture(depth_desc);
    REQUIRE(depth_texture != nullptr);
    REQUIRE(gpu.device().upload_texture(*depth_texture, depth.data(), depth.size() * sizeof(f32)));

    StrataHzbViewStamp stamp;
    stamp.width = width;
    stamp.height = height;
    stamp.view_projection = Mat4::identity();
    stamp.eye = {0.0f, 0.0f, 3.0f};
    stamp.forward = {0.0f, 0.0f, -1.0f};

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
            commands.buffer_barrier(*readback, rhi::BufferAccess::TransferWrite,
                                    rhi::BufferAccess::HostRead);
        }
    }));
    REQUIRE(recorded);

    std::vector<f32> gpu_data(static_cast<usize>(reference.texel_count()) * 2u);
    REQUIRE(readback->read(gpu_data.data(), bytes));
    f32 worst = 0.0f;
    for (usize index = 0; index < reference.texel_count(); ++index) {
        worst = std::max(worst, std::abs(gpu_data[index * 2u + 0u] - reference.min_depth[index]));
        worst = std::max(worst, std::abs(gpu_data[index * 2u + 1u] - reference.max_depth[index]));
    }
    CHECK(worst <= 1.0e-6f);
    std::printf("    strata HZB half GPU/CPU worst delta %.7f over %zu texels\n",
                static_cast<double>(worst), reference.texel_count());
}

