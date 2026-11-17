// test_strata_hzb_resize.cpp - part of tests/unit/renderer/test_strata_hzb.cpp, split out by the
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

TEST_CASE(strata_hzb_gpu_repair_restores_the_dynamic_occluder) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_hzb_gpu_repair_restores_the_dynamic_occluder");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_gpu_repair_restores_the_dynamic_occluder: compute "
                    "unavailable\n");
        return;
    }
    const std::vector<u8> cull_spirv = read_effect_spirv("strata_cull.comp.spv");
    const std::vector<u8> build_spirv = read_effect_spirv("strata_hzb_build.comp.spv");
    REQUIRE(!cull_spirv.empty());
    REQUIRE(!build_spirv.empty());

    const asset::StrataAsset strata = make_repair_asset();
    const asset::StrataView view = make_repair_view();
    constexpr u32 extent = kRepairExtent;

    const std::filesystem::path shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    StrataHzbBuildOptions options;
    options.half_mip0 = true;
    StrataHzbPass builder;
    REQUIRE(builder.create(gpu.device(), shader, extent, extent, options));
    const u32 mip_width = builder.mip0_width(extent);
    const u32 mip_height = builder.mip0_height(extent);

    const auto make_depth = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = extent;
        desc.height = extent;
        desc.format = rhi::TextureFormat::R32Float;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return gpu.device().create_texture(desc);
    };
    const std::vector<f32> previous_depth = wall_depth(32u);
    const std::vector<f32> current_depth = wall_depth(16u);
    const std::vector<f32> far_depth = flat_depth_for_extent(1.0f);
    auto previous_texture = make_depth("strata_hzb_repair_previous");
    auto current_texture = make_depth("strata_hzb_repair_current");
    auto far_texture = make_depth("strata_hzb_repair_far");
    REQUIRE(previous_texture != nullptr);
    REQUIRE(current_texture != nullptr);
    REQUIRE(far_texture != nullptr);
    REQUIRE(gpu.device().upload_texture(*previous_texture, previous_depth.data(),
                                       previous_depth.size() * sizeof(f32)));
    REQUIRE(gpu.device().upload_texture(*current_texture, current_depth.data(),
                                       current_depth.size() * sizeof(f32)));
    REQUIRE(gpu.device().upload_texture(*far_texture, far_depth.data(),
                                       far_depth.size() * sizeof(f32)));

    StrataHzbViewStamp stamp;
    stamp.width = extent;
    stamp.height = extent;
    stamp.view_projection = view.view_projection;
    stamp.eye = view.eye;
    stamp.forward = view.forward;

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = cull_spirv;
    desc.hzb_buffers[0] = builder.buffer_for_slot(0u);
    desc.hzb_buffers[1] = builder.buffer_for_slot(1u);
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());

    std::vector<u32> visible(culler.capacity());
    std::vector<u32> repair_visible(culler.capacity());
    // Rejected entries are (cluster, instance) pairs, hence two words per record.
    std::vector<u32> rejected_list(culler.capacity() * 2u);
    std::vector<u32> args(culler.capacity() * 5u);
    culler.set_hzb(true, builder.level_count(), mip_width, mip_height, true, extent, extent);

    // Frame 0: the previous-frame pyramid (slot 1) still has the wall at pixel 32. A and C are
    // rejected, B is visible.
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = builder.record(commands, *previous_texture, extent, extent, 1u, stamp);
        if (recorded) {
            recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
        }
    }));
    REQUIRE(recorded);
    u32 main_count = 0;
    REQUIRE(culler.readback(main_count, visible, args));
    REQUIRE(main_count == 1u);
    CHECK(visible[0] == 2u);

    // The opaque pass moved the wall; build the current-frame pyramid into slot 0 and run the
    // repair dispatch. Only A is newly visible; C stays behind the wall.
    bool repaired = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        repaired = builder.record(commands, *current_texture, extent, extent, 0u, stamp);
        if (repaired) {
            repaired = culler.record_repair(commands, 0u);
        }
    }));
    REQUIRE(repaired);
    REQUIRE(culler.readback(main_count, visible, args));
    u32 rejected_count = 0;
    u32 repaired_count = 0;
    REQUIRE(culler.readback_repair(rejected_count, repaired_count, repair_visible, rejected_list));
    CHECK(main_count == 1u);
    CHECK(visible[0] == 2u);
    CHECK(rejected_count == 2u);
    CHECK(repaired_count == 1u);
    CHECK(repair_visible[0] == 0u);
    std::vector<u32> rejected_sorted;
    rejected_sorted.reserve(rejected_count);
    for (u32 entry = 0; entry < rejected_count; ++entry) {
        rejected_sorted.push_back(rejected_list[static_cast<usize>(entry) * 2u]);
        // A single-instance culler always names instance 0.
        CHECK(rejected_list[static_cast<usize>(entry) * 2u + 1u] == 0u);
    }
    std::sort(rejected_sorted.begin(), rejected_sorted.end());
    CHECK((rejected_sorted == std::vector<u32>{0u, 1u}));
    // No double draw: the repair list is disjoint from the main list.
    CHECK(visible[0] != repair_visible[0]);

    // CPU reference agrees on both lists for the same half-resolution pyramids.
    const StrataHzbPyramid previous_cpu =
        strata_hzb_build_cpu(extent, extent, previous_depth, options);
    const StrataHzbPyramid current_cpu =
        strata_hzb_build_cpu(extent, extent, current_depth, options);
    asset::StrataCut main_cut;
    asset::StrataCut repair_cut;
    StrataHzbFrameStats stats;
    REQUIRE(strata_hzb_frame_cpu(strata, make_repair_cut(), previous_cpu, current_cpu, view,
                                 main_cut, repair_cut, &stats));
    CHECK((main_cut.clusters == std::vector<u32>{2u}));
    CHECK((repair_cut.clusters == std::vector<u32>{0u}));
    CHECK(stats.pre_repair_rejected == 2u);
    CHECK(stats.repaired == 1u);
    CHECK(stats.still_rejected == 1u);

    // Control: rebuild the previous slot from the *current* wall. The main pass now sees A and B
    // and the repair list is empty, so the repair draw never duplicates a cluster.
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = builder.record(commands, *current_texture, extent, extent, 1u, stamp);
        if (recorded) {
            recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
        }
        if (recorded) {
            recorded = culler.record_repair(commands, 0u);
        }
    }));
    REQUIRE(recorded);
    REQUIRE(culler.readback(main_count, visible, args));
    REQUIRE(culler.readback_repair(rejected_count, repaired_count, repair_visible, rejected_list));
    CHECK(main_count == 2u);
    CHECK(rejected_count == 1u);
    CHECK(rejected_list[0] == 1u); // C is still behind the wall
    CHECK(repaired_count == 0u);

    // And with the wall fully removed, everything is restored in the same frame.
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = builder.record(commands, *far_texture, extent, extent, 0u, stamp);
        if (recorded) {
            recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
        }
        if (recorded) {
            recorded = culler.record_repair(commands, 0u);
        }
    }));
    REQUIRE(recorded);
    REQUIRE(culler.readback(main_count, visible, args));
    REQUIRE(culler.readback_repair(rejected_count, repaired_count, repair_visible, rejected_list));
    const u32 previous_main = main_count;
    CHECK(rejected_count == 1u); // C, because slot 1 was rebuilt from the current wall
    CHECK(previous_main + repaired_count == 3u);
    (void)far_texture;
}

TEST_CASE(strata_hzb_resize_reallocates_ring_and_rebinds_cullers) {
    const std::filesystem::path shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    const std::vector<u8> cull_spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!cull_spirv.empty());
    const asset::StrataAsset strata = make_two_cluster_asset();

    for (const u32 frames : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, frames);
        if (!gpu.valid()) {
            gpu.skip("strata_hzb_resize_reallocates_ring_and_rebinds_cullers");
            return;
        }
        if (!gpu.device().capabilities().compute) {
            test::count_gpu_skip();
            std::printf("    SKIP strata_hzb_resize_reallocates_ring_and_rebinds_cullers: compute "
                        "unavailable\n");
            return;
        }

        const auto make_depth = [&](u32 width, u32 height, const char* name) {
            rhi::TextureDesc desc;
            desc.width = width;
            desc.height = height;
            desc.format = rhi::TextureFormat::R32Float;
            desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
            desc.name = name;
            auto texture = gpu.device().create_texture(desc);
            if (texture != nullptr) {
                std::vector<f32> depth(static_cast<usize>(width) * height, 0.5f);
                if (!gpu.device().upload_texture(*texture, depth.data(), depth.size() * sizeof(f32))) {
                    texture.reset();
                }
            }
            return texture;
        };
        const auto make_stamp = [](u32 width, u32 height) {
            StrataHzbViewStamp stamp;
            stamp.width = width;
            stamp.height = height;
            stamp.view_projection = Mat4::identity();
            stamp.eye = {0.0f, 0.0f, 3.0f};
            stamp.forward = {0.0f, 0.0f, -1.0f};
            stamp.near_plane = 0.1f;
            stamp.tan_half_fov_y = 0.57735026f;
            return stamp;
        };

        StrataHzbPass pass;
        REQUIRE(pass.create(gpu.device(), shader, 32u, 24u));
        CHECK(pass.slot_count() == frames);
        const u64 generation_before = pass.generation();
        std::array<const rhi::Buffer*, kStrataHzbMaxFrameSlots> before{};
        for (u32 slot = 0; slot < frames; ++slot) {
            before[slot] = pass.buffer_for_slot(slot);
            REQUIRE(before[slot] != nullptr);
        }

        auto depth_32 = make_depth(32u, 24u, "strata_hzb_resize_32");
        REQUIRE(depth_32 != nullptr);
        const StrataHzbViewStamp stamp_32 = make_stamp(32u, 24u);
        bool recorded = false;
        REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            recorded = pass.record(commands, *depth_32, 32u, 24u, 0u, stamp_32);
        }));
        REQUIRE(recorded);
        CHECK(pass.ready_for_cull(1u, 32u, 24u, stamp_32));

        // Grow: every slot is reallocated, history is reset, and a culler that cached the old
        // pointers must see the new ring after set_hzb_buffers().
        REQUIRE(pass.resize(64u, 48u));
        CHECK(pass.max_width() == 64u);
        CHECK(pass.max_height() == 48u);
        CHECK(pass.generation() > generation_before);
        for (u32 slot = 0; slot < frames; ++slot) {
            CHECK(pass.buffer_for_slot(slot) != before[slot]);
        }
        CHECK(!pass.ready_for_cull(1u, 32u, 24u, stamp_32));

        StrataCullerDesc desc;
        desc.clusters = strata.clusters;
        desc.compute_spirv = cull_spirv;
        desc.frame_slots = frames;
        for (u32 slot = 0; slot < frames; ++slot) {
            desc.hzb_buffers[slot] = before[slot];
        }
        StrataCuller culler(gpu.device(), desc);
        REQUIRE(culler.valid());
        CHECK(culler.hzb_buffer_for_slot(0u) == before[0]);
        std::array<const rhi::Buffer*, kStrataHzbMaxFrameSlots> after{};
        for (u32 slot = 0; slot < frames; ++slot) {
            after[slot] = pass.buffer_for_slot(slot);
        }
        REQUIRE(culler.set_hzb_buffers(
            std::span<const rhi::Buffer* const>(after.data(), static_cast<usize>(frames))));
        for (u32 slot = 0; slot < frames; ++slot) {
            CHECK(culler.hzb_buffer_for_slot(slot) == after[slot]);
        }

        auto depth_64 = make_depth(64u, 48u, "strata_hzb_resize_64");
        REQUIRE(depth_64 != nullptr);
        const StrataHzbViewStamp stamp_64 = make_stamp(64u, 48u);
        recorded = false;
        REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            recorded = pass.record(commands, *depth_64, 64u, 48u, 1u, stamp_64);
        }));
        REQUIRE(recorded);
        CHECK(pass.ready_for_cull(2u, 64u, 48u, stamp_64));
        CHECK(!pass.ready_for_cull(2u, 32u, 24u, stamp_32));

        // Shrink and change the aspect ratio: the same two-frame history rule applies.
        REQUIRE(pass.resize(48u, 32u));
        CHECK(pass.max_width() == 48u);
        CHECK(pass.max_height() == 32u);
        CHECK(!pass.ready_for_cull(2u, 64u, 48u, stamp_64));
        auto depth_48 = make_depth(48u, 32u, "strata_hzb_resize_48");
        REQUIRE(depth_48 != nullptr);
        const StrataHzbViewStamp stamp_48 = make_stamp(48u, 32u);
        recorded = false;
        REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            recorded = pass.record(commands, *depth_48, 48u, 32u, 2u, stamp_48);
        }));
        REQUIRE(recorded);
        CHECK(pass.ready_for_cull(3u, 48u, 32u, stamp_48));

        // A frame larger than the current allocation is rejected cleanly, not sampled.
        recorded = true;
        REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
            recorded = pass.record(commands, *depth_64, 64u, 48u, 3u, stamp_64);
        }));
        CHECK(!recorded);

        // Retired generations are released once their submissions retire.
        gpu.device().wait_idle();
        pass.collect_retired();
    }
}


// Lane C.3b/C.5: the rejected list is a list of (cluster, instance) pairs, so the repair pass works for
// an instanced culler too - it re-tests the transform the main cut used instead of guessing one.
TEST_CASE(strata_hzb_gpu_repair_handles_instanced_pairs) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_hzb_gpu_repair_handles_instanced_pairs");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_gpu_repair_handles_instanced_pairs: compute unavailable\n");
        return;
    }
    const std::vector<u8> cull_spirv = read_effect_spirv("strata_cull.comp.spv");
    const std::vector<u8> build_spirv = read_effect_spirv("strata_hzb_build.comp.spv");
    REQUIRE(!cull_spirv.empty());
    REQUIRE(!build_spirv.empty());

    const asset::StrataAsset strata = make_repair_asset();
    const asset::StrataView view = make_repair_view();
    constexpr u32 extent = kRepairExtent;

    const std::filesystem::path shader =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "strata_hzb_build.comp.spv";
#else
        std::filesystem::path("shaders") / "strata_hzb_build.comp.spv";
#endif
    StrataHzbBuildOptions options;
    options.half_mip0 = true;
    StrataHzbPass builder;
    REQUIRE(builder.create(gpu.device(), shader, extent, extent, options));

    const auto make_depth = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = extent;
        desc.height = extent;
        desc.format = rhi::TextureFormat::R32Float;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return gpu.device().create_texture(desc);
    };
    const std::vector<f32> previous_depth = wall_depth(32u);
    const std::vector<f32> current_depth = wall_depth(16u);
    auto previous_texture = make_depth("strata_hzb_instanced_previous");
    auto current_texture = make_depth("strata_hzb_instanced_current");
    REQUIRE(previous_texture != nullptr);
    REQUIRE(current_texture != nullptr);
    REQUIRE(gpu.device().upload_texture(*previous_texture, previous_depth.data(),
                                       previous_depth.size() * sizeof(f32)));
    REQUIRE(gpu.device().upload_texture(*current_texture, current_depth.data(),
                                       current_depth.size() * sizeof(f32)));

    StrataHzbViewStamp stamp;
    stamp.width = extent;
    stamp.height = extent;
    stamp.view_projection = view.view_projection;
    stamp.eye = view.eye;
    stamp.forward = view.forward;

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = cull_spirv;
    desc.hzb_buffers[0] = builder.buffer_for_slot(0u);
    desc.hzb_buffers[1] = builder.buffer_for_slot(1u);
    desc.max_instances = 2u;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    culler.set_hzb(true, builder.level_count(), builder.mip0_width(extent), builder.mip0_height(extent),
                   true, extent, extent);
    // Two identical instances: the pair count doubles while the visibility answer stays the same, so
    // every expectation below is exact.
    REQUIRE(culler.set_instances(std::vector<Mat4>{Mat4::identity(), Mat4::identity()}));

    std::vector<u32> visible(culler.pair_capacity());
    std::vector<u32> args(culler.pair_capacity() * 5u);
    std::vector<u32> repair_visible(culler.pair_capacity());
    std::vector<u32> rejected_list(culler.pair_capacity() * 2u);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = builder.record(commands, *previous_texture, extent, extent, 1u, stamp);
        if (recorded) {
            recorded = culler.record_for_frame(commands, view, 0u, Mat4::identity(), 0u);
        }
    }));
    REQUIRE(recorded);
    u32 main_count = 0;
    REQUIRE(culler.readback(main_count, visible, args));
    // Cluster 2 is the only one in front of the wall, and it is drawn once per instance.
    REQUIRE(main_count == 2u);
    for (u32 index = 0; index < main_count; ++index) {
        CHECK(visible[index] == 2u);
        CHECK(args[index * 5u + 4u] < main_count);
    }
    std::vector<u32> main_slots{args[4u], args[9u]};
    CHECK(main_slots[0] != main_slots[1]);

    bool repaired = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        repaired = builder.record(commands, *current_texture, extent, extent, 0u, stamp);
        if (repaired) {
            repaired = culler.record_repair(commands, 0u);
        }
    }));
    REQUIRE(repaired);
    u32 rejected_count = 0;
    u32 repaired_count = 0;
    REQUIRE(culler.readback_repair(rejected_count, repaired_count, repair_visible, rejected_list));
    CHECK(main_count == 2u);
    // Clusters 0 and 1 are rejected for both instances.
    CHECK(rejected_count == 4u);
    std::vector<std::pair<u32, u32>> rejected_pairs;
    for (u32 entry = 0; entry < rejected_count; ++entry) {
        const u32 cluster_index = rejected_list[static_cast<usize>(entry) * 2u];
        const u32 instance_index = rejected_list[static_cast<usize>(entry) * 2u + 1u];
        CHECK(instance_index < 2u);
        rejected_pairs.emplace_back(cluster_index, instance_index);
    }
    std::sort(rejected_pairs.begin(), rejected_pairs.end());
    CHECK((rejected_pairs == std::vector<std::pair<u32, u32>>{{0u, 0u}, {0u, 1u}, {1u, 0u}, {1u, 1u}}));
    // The repair pass restores cluster 0 for both instances; cluster 1 is still behind the wall.
    CHECK(repaired_count == 2u);
    for (u32 index = 0; index < repaired_count; ++index) {
        CHECK(repair_visible[index] == 0u);
    }
}
