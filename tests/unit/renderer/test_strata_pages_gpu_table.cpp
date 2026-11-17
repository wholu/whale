// test_strata_pages_gpu_table.cpp - The page table after streaming, the flat-path equality and the ancestor fallback.
//
// Split out of tests/unit/renderer/test_strata_pages_gpu.cpp by the module-layout
// split lane. The cases moved verbatim; the shared helpers now live in
// test_strata_pages_gpu_shared.h.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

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

TEST_CASE(strata_pages_gpu_page_table_matches_cpu_after_streaming) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_pages_gpu_page_table_matches_cpu_after_streaming");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_pages_gpu_page_table_matches_cpu_after_streaming: compute "
                    "unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.pages.size() > count_root_pages(strata));

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    desc.page_budget_bytes = static_cast<u64>(strata.pages.size()) * strata.pages.front().page_stride;
    desc.page_uploads_per_frame = 1;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    REQUIRE(culler.page_table() != nullptr);
    REQUIRE(culler.page_streamer() != nullptr);

    const asset::StrataView view = make_view(2.0f);
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);
    CHECK(culler.page_table()->pending_uploads() + 1u <= strata.pages.size());

    // The first frame installs one page above the pinned root tier.
    std::vector<u32> gpu_table(strata.pages.size(), 0u);
    REQUIRE(culler.read_page_table(gpu_table));
    for (u32 page = 0; page < strata.pages.size(); ++page) {
        CHECK(gpu_table[page] == culler.page_table()->page_table()[page]);
    }

    // Finish the streamed pages through the same staging ring.
    REQUIRE(culler.page_streamer()->flush_uploads());
    REQUIRE(culler.read_page_table(gpu_table));
    for (u32 page = 0; page < strata.pages.size(); ++page) {
        CHECK(culler.page_table()->resident(page));
        CHECK(gpu_table[page] == culler.page_table()->page_table()[page]);
        CHECK(gpu_table[page] != 0u);
    }
    CHECK(culler.page_stats().resident_bytes == culler.page_stats().budget_bytes);
}

TEST_CASE(strata_pages_gpu_draws_match_the_flat_path_when_all_pages_resident) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_pages_gpu_draws_match_the_flat_path_when_all_pages_resident");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_pages_gpu_draws_match_the_flat_path_when_all_pages_resident: "
                    "compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));

    StrataCullerDesc flat_desc;
    flat_desc.clusters = strata.clusters;
    flat_desc.compute_spirv = spirv;
    StrataCuller flat(gpu.device(), flat_desc);
    REQUIRE(flat.valid());

    StrataCullerDesc page_desc = flat_desc;
    page_desc.pages = strata.pages;
    page_desc.page_budget_bytes = static_cast<u64>(strata.pages.size()) * strata.pages.front().page_stride;
    StrataCuller paged(gpu.device(), page_desc);
    REQUIRE(paged.valid());
    REQUIRE(paged.pages_enabled());

    // Warm the page pool so the parity frame sees every page resident.
    bool warm = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { warm = paged.record(commands, make_view(2.0f), 0); }));
    REQUIRE(warm);
    REQUIRE(paged.page_streamer()->flush_uploads());
    CHECK(paged.page_stats().resident_pages == strata.pages.size());

    const asset::StrataView view = make_view(2.0f);
    std::vector<u32> flat_visible(flat.capacity());
    std::vector<u32> flat_args(flat.capacity() * 5u);
    std::vector<u32> page_visible(paged.capacity());
    std::vector<u32> page_args(paged.capacity() * 5u);
    u32 flat_count = 0;
    u32 page_count = 0;

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = flat.record(commands, view, 0); }));
    REQUIRE(recorded);
    REQUIRE(flat.readback(flat_count, flat_visible, flat_args));

    recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = paged.record(commands, view, 0); }));
    REQUIRE(recorded);
    REQUIRE(paged.readback(page_count, page_visible, page_args));

    REQUIRE(page_count == flat_count);
    std::vector<u32> flat_set(flat_visible.begin(), flat_visible.begin() + flat_count);
    std::vector<u32> page_set(page_visible.begin(), page_visible.begin() + page_count);
    std::sort(flat_set.begin(), flat_set.end());
    std::sort(page_set.begin(), page_set.end());
    CHECK(flat_set == page_set);

    std::vector<u32> flat_args_sorted(flat_args.begin(), flat_args.begin() + flat_count * 5u);
    std::vector<u32> page_args_sorted(page_args.begin(), page_args.begin() + page_count * 5u);
    const auto sort_args = [](std::vector<u32>& args) {
        std::vector<std::array<u32, 5>> records;
        for (usize index = 0; index + 5 <= args.size(); index += 5) {
            records.push_back(
                {args[index], args[index + 1], args[index + 2], args[index + 3], args[index + 4]});
        }
        std::sort(records.begin(), records.end());
        for (usize index = 0; index < records.size(); ++index) {
            for (u32 field = 0; field < 5; ++field) {
                args[index * 5 + field] = records[index][field];
            }
        }
    };
    sort_args(flat_args_sorted);
    sort_args(page_args_sorted);
    CHECK(flat_args_sorted == page_args_sorted);
}

TEST_CASE(strata_pages_gpu_falls_back_to_resident_ancestors) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_pages_gpu_falls_back_to_resident_ancestors");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_pages_gpu_falls_back_to_resident_ancestors: compute "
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
    REQUIRE(root_pages > 0u);
    REQUIRE(root_pages < strata.pages.size());

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.pages = strata.pages;
    // Pin only the root tier: every finer page is unmapped.
    desc.page_budget_bytes = static_cast<u64>(root_pages) * strata.pages.front().page_stride;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    CHECK(culler.page_stats().resident_pages == root_pages);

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
    expected.reserve(cut.clusters.size());
    for (const u32 cluster : cut.clusters) {
        const u32 fallback = culler.page_table()->fallback_cluster(cluster);
        REQUIRE(fallback != kStrataPageUnmapped);
        expected.push_back(fallback);
    }
    std::sort(expected.begin(), expected.end());
    expected.erase(std::unique(expected.begin(), expected.end()), expected.end());

    std::vector<u32> actual(visible.begin(), visible.begin() + count);
    std::sort(actual.begin(), actual.end());
    CHECK(actual == expected);
    CHECK(count > 0u);
    CHECK(count < cut.clusters.size());
    CHECK(culler.page_stats().fallback_clusters > 0u);
    CHECK(culler.page_stats().unmapped_clusters == 0u);
}

TEST_CASE(strata_geometry_gpu_decode_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_geometry_gpu_decode_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_geometry_gpu_decode_matches_cpu: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_geometry_decode.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());

    for (u32 page_id = 0; page_id < strata.geometry_pages.size(); ++page_id) {
        const asset::StrataGeometryPage& page = strata.geometry_pages[page_id];
        std::vector<asset::StrataDecodedVertex> cpu;
        REQUIRE(asset::decode_strata_geometry_page(strata, page_id, cpu, &error));

        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, strata.geometry_data.data() + page.data_offset, sizeof(header));
        auto blob = gpu.device().create_buffer(strata.geometry_data.data() + page.data_offset,
                                               page.data_bytes, rhi::BufferUsage::Storage);
        const u64 output_bytes = static_cast<u64>(page.vertex_count) * 16u * sizeof(f32);
        auto output = gpu.device().create_buffer(nullptr, output_bytes, rhi::BufferUsage::Storage);
        auto readback = gpu.device().create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
        REQUIRE(blob);
        REQUIRE(output);
        REQUIRE(readback);

        const rhi::DescriptorBinding bindings[] = {
            {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
            {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        };
        auto layout = gpu.device().create_descriptor_set_layout(bindings);
        REQUIRE(layout);
        auto set = gpu.device().create_descriptor_set(*layout);
        REQUIRE(set);
        set->write_storage_buffer(0, *blob);
        set->write_storage_buffer(1, *output);
        const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
        rhi::ComputePipelineDesc pipeline_desc;
        pipeline_desc.spirv = spirv;
        pipeline_desc.descriptor_layouts = layouts;
        pipeline_desc.push_constant_size = 96u;
        pipeline_desc.name = "strata-geometry-decode-test";
        auto pipeline = gpu.device().create_compute_pipeline(pipeline_desc);
        REQUIRE(pipeline);

        struct DecodePush {
            alignas(16) u32 layout_info[4];
            alignas(16) f32 bounds_min[4];
            alignas(16) f32 bounds_max[4];
            alignas(16) f32 uv_min[4];
            alignas(16) f32 uv_max[4];
        } push{};
        push.layout_info[0] = page.vertex_count;
        push.layout_info[1] = header.vertex_offset;
        push.layout_info[2] = page.vertex_stride;
        push.layout_info[3] = page.quantization;
        for (u32 axis = 0; axis < 3; ++axis) {
            push.bounds_min[axis] = page.bounds_min[axis];
            push.bounds_max[axis] = page.bounds_max[axis];
        }
        push.uv_min[0] = header.uv_min[0];
        push.uv_min[1] = header.uv_min[1];
        push.uv_max[0] = header.uv_max[0];
        push.uv_max[1] = header.uv_max[1];

        bool submitted = gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            commands.buffer_barrier(*blob, rhi::BufferAccess::HostWrite, rhi::BufferAccess::ShaderRead);
            commands.buffer_barrier(*output, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);
            commands.bind_compute_pipeline(*pipeline);
            commands.bind_compute_descriptor_set(0, *set);
            commands.push_compute_constants(&push, sizeof(push));
            commands.dispatch((page.vertex_count + 63u) / 64u);
            commands.buffer_barrier(*output, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*output, *readback, output_bytes);
            commands.buffer_barrier(*readback, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::HostRead);
        });
        REQUIRE(submitted);
        std::vector<f32> gpu_vertices(static_cast<usize>(page.vertex_count) * 16u);
        REQUIRE(readback->read(gpu_vertices.data(), output_bytes));

        for (u32 vertex = 0; vertex < page.vertex_count; ++vertex) {
            const f32* decoded = gpu_vertices.data() + static_cast<usize>(vertex) * 16u;
            const asset::StrataDecodedVertex& expected = cpu[vertex];
            CHECK_NEAR(decoded[0], expected.position.x, 2.0e-4f);
            CHECK_NEAR(decoded[1], expected.position.y, 2.0e-4f);
            CHECK_NEAR(decoded[2], expected.position.z, 2.0e-4f);
            const Vec3 normal{decoded[4], decoded[5], decoded[6]};
            CHECK(dot(normal, expected.normal) >= 0.99999f);
            CHECK_NEAR(decoded[8], expected.uv.x, 2.0e-5f);
            CHECK_NEAR(decoded[9], expected.uv.y, 2.0e-5f);
            CHECK_NEAR(decoded[11], expected.tangent_sign, 1.0e-6f);
        }
    }
}
