// test_strata_pages_geometry.cpp - Geometry-page decode and the page-miss fallback.
//
// Split out of tests/unit/renderer/test_strata_pages_gpu.cpp by the module-layout
// split lane. The cases moved verbatim; the shared helpers now live in
// test_strata_pages_gpu_shared.h.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

#include "test_strata_pages_gpu_shared.h"

TEST_CASE(strata_geometry_gpu_page_miss_falls_back_to_a_resident_page) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_geometry_gpu_page_miss_falls_back_to_a_resident_page");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_geometry_gpu_page_miss_falls_back_to_a_resident_page: compute "
                    "unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    const std::vector<u8> args_spirv = read_effect_spirv("strata_geometry_args.comp.spv");
    REQUIRE(!spirv.empty());
    REQUIRE(!args_spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());
    const u32 root_pages = count_root_pages(strata);
    REQUIRE(root_pages > 0u);
    REQUIRE(root_pages < strata.pages.size());
    const u32 geometry_stride = [&] {
        u32 maximum = 0u;
        for (const asset::StrataGeometryPage& geometry : strata.geometry_pages) {
            maximum = std::max(maximum, (geometry.data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
                                            ~(asset::kStrataGeometrySlotAlignment - 1u));
        }
        return maximum;
    }();

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    desc.geometry_pages = strata.geometry_pages;
    desc.geometry_data = strata.geometry_data;
    desc.geometry_cluster_offsets = strata.geometry_cluster_offsets;
    desc.geometry_args_spirv = args_spirv;
    desc.page_budget_bytes =
        static_cast<u64>(root_pages) * (strata.pages.front().page_stride + geometry_stride);
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    REQUIRE(culler.geometry_pages_enabled());
    CHECK(culler.page_stats().resident_pages == root_pages);
    CHECK(culler.geometry_stride() == geometry_stride);

    const asset::StrataView view = make_view(0.01f);
    asset::StrataCut cut;
    REQUIRE(asset::cut_clusters(strata, view, cut, &error));
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);

    u32 count = 0;
    std::vector<u32> visible(culler.capacity());
    std::vector<u32> args(culler.capacity() * 5u);
    REQUIRE(culler.readback(count, visible, args));
    std::vector<u32> expected;
    for (const u32 cluster : cut.clusters) {
        const u32 fallback = culler.page_table()->fallback_cluster(cluster);
        REQUIRE(fallback != kStrataPageUnmapped);
        REQUIRE(culler.page_table()->resident(strata.clusters[fallback].page));
        expected.push_back(fallback);
    }
    std::sort(expected.begin(), expected.end());
    expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
    std::vector<u32> actual(visible.begin(), visible.begin() + count);
    std::sort(actual.begin(), actual.end());
    CHECK(actual == expected);
    CHECK(culler.page_stats().unmapped_clusters == 0u);

    // The page draw record is a single instanced command with the fixed cap.
    std::vector<u32> geometry_args(5u, 0u);
    auto args_readback = gpu.device().create_buffer(nullptr, sizeof(u32) * 5u, rhi::BufferUsage::Staging);
    REQUIRE(args_readback);
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(culler.geometry_args_buffer(), rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(culler.geometry_args_buffer(), *args_readback, sizeof(u32) * 5u);
        commands.buffer_barrier(*args_readback, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    }));
    REQUIRE(args_readback->read(geometry_args.data(), sizeof(u32) * 5u));
    CHECK(geometry_args[0] == asset::kStrataMaxClusterTriangles * 3u);
    CHECK(geometry_args[1] == count);
    CHECK(geometry_args[2] == 0u);
    CHECK(geometry_args[3] == 0u);
    CHECK(geometry_args[4] == 0u);
}

TEST_CASE(strata_geometry_gpu_repair_emits_page_args) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_geometry_gpu_repair_emits_page_args");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    const std::vector<u8> args_spirv = read_effect_spirv("strata_geometry_args.comp.spv");
    REQUIRE(!spirv.empty());
    REQUIRE(!args_spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    const u32 root_pages = count_root_pages(strata);
    REQUIRE(root_pages > 0u);
    u32 geometry_stride = 0u;
    for (const asset::StrataGeometryPage& geometry : strata.geometry_pages) {
        geometry_stride =
            std::max(geometry_stride, (geometry.data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
                                          ~(asset::kStrataGeometrySlotAlignment - 1u));
    }

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    desc.geometry_pages = strata.geometry_pages;
    desc.geometry_data = strata.geometry_data;
    desc.geometry_cluster_offsets = strata.geometry_cluster_offsets;
    desc.geometry_args_spirv = args_spirv;
    desc.page_budget_bytes =
        static_cast<u64>(root_pages) * (strata.pages.front().page_stride + geometry_stride);
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.geometry_pages_enabled());

    const asset::StrataView view = make_view(0.01f);
    bool recorded = false;
    bool repaired = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, view, 0u);
        if (recorded) {
            repaired = culler.record_repair(commands, 0u);
        }
    }));
    REQUIRE(recorded);
    REQUIRE(repaired);

    std::array<u32, 5u> repair_args{};
    auto readback = gpu.device().create_buffer(nullptr, sizeof(repair_args), rhi::BufferUsage::Staging);
    REQUIRE(readback);
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(culler.repair_args_buffer(), rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(culler.repair_args_buffer(), *readback, sizeof(repair_args));
        commands.buffer_barrier(*readback, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::HostRead);
    }));
    REQUIRE(readback->read(repair_args.data(), sizeof(repair_args)));
    // The repair path uses the same page draw record shape as the main cut.
    CHECK(repair_args[0] == asset::kStrataMaxClusterTriangles * 3u);
    CHECK(repair_args[2] == 0u);
    CHECK(repair_args[3] == 0u);
    CHECK(repair_args[4] == 0u);
}

TEST_CASE(strata_pages_gpu_table_publishes_over_three_frames) {
    whale_gpu_test::GpuContext gpu(false, 3);
    if (!gpu.valid()) {
        gpu.skip("strata_pages_gpu_table_publishes_over_three_frames");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_pages_gpu_table_publishes_over_three_frames: compute "
                    "unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    const u32 root_pages = count_root_pages(strata);
    REQUIRE(strata.pages.size() > root_pages + 3u);

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    desc.page_budget_bytes = static_cast<u64>(strata.pages.size()) * strata.pages.front().page_stride;
    desc.frame_slots = 3;
    desc.page_uploads_per_frame = root_pages + 1u;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    REQUIRE(culler.frame_slots() == 3u);
    REQUIRE(culler.page_streamer()->frame_slots() == 3u);

    const asset::StrataView view = make_view(2.0f);
    u32 previous = 0;
    for (u64 frame = 0; frame < 3u; ++frame) {
        bool recorded = false;
        REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            recorded = culler.record_for_frame(commands, view, 0, Mat4::identity(), frame);
        }));
        REQUIRE(recorded);
        std::vector<u32> table(strata.pages.size(), 0u);
        REQUIRE(culler.read_page_table(table));
        u32 resident = 0;
        for (const u32 slot : table) {
            resident += slot != 0u ? 1u : 0u;
        }
        CHECK(resident >= root_pages + frame + 1u);
        if (frame != 0u) {
            CHECK(resident > previous);
        }
        previous = resident;
    }
    CHECK(previous < strata.pages.size());
    REQUIRE(culler.page_streamer()->flush_uploads());
    std::vector<u32> table(strata.pages.size(), 0u);
    REQUIRE(culler.read_page_table(table));
    for (const u32 slot : table) {
        CHECK(slot != 0u);
    }
}

TEST_CASE(strata_pages_gpu_budget_shrink_keeps_a_valid_table) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_pages_gpu_budget_shrink_keeps_a_valid_table");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_pages_gpu_budget_shrink_keeps_a_valid_table: compute "
                    "unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    const u32 root_pages = count_root_pages(strata);
    const u32 stride = strata.pages.front().page_stride;
    const u64 budget = static_cast<u64>(strata.pages.size()) * stride;

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    desc.page_budget_bytes = budget;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    bool warm = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { warm = culler.record(commands, make_view(2.0f), 0); }));
    REQUIRE(warm);
    REQUIRE(culler.page_streamer()->flush_uploads());
    CHECK(culler.page_stats().resident_pages == strata.pages.size());

    REQUIRE(culler.page_table()->resize(root_pages, static_cast<u64>(root_pages) * stride, &error));
    CHECK(culler.page_stats().resident_pages == root_pages);
    CHECK(culler.page_stats().physical_slots == root_pages);

    const asset::StrataView view = make_view(2.0f);
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);

    std::vector<u32> gpu_table(strata.pages.size(), 0u);
    REQUIRE(culler.read_page_table(gpu_table));
    for (u32 page = 0; page < strata.pages.size(); ++page) {
        CHECK(gpu_table[page] == culler.page_table()->page_table()[page]);
        if ((strata.pages[page].flags & asset::kStrataPageFlagRoot) != 0u) {
            CHECK(gpu_table[page] != 0u);
        }
    }
}
