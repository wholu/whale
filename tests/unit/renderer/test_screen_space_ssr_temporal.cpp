// test_screen_space_ssr_temporal.cpp - Temporal readback and the post sample graph.
//
// Split out of tests/unit/renderer/test_screen_space_courtyard.cpp by the
// module-layout split lane. The cases moved verbatim; the shared helpers now live in
// test_screen_space_courtyard_shared.h.

#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/renderer/ScreenSpace.h"
#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

// ---------------------------------------------------------------------------------------------
// Multi-frame GPU readback through a real SsrPass
// ---------------------------------------------------------------------------------------------
//
// These tests drive the cached FrameGraph once per frame with begin_frame()/end_frame() so the
// pass sees a real monotonically increasing Device::frame_index(). That is the only way to observe
// the temporal kRing rotation, the persistent-history handoff and the per-frame Hi-Z gate through
// the production descriptor sets and barriers instead of the standalone shader dispatch.


#include "test_screen_space_courtyard_shared.h"


TEST_CASE(screen_space_ssr_odd_extent_temporal_camera_readback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_odd_extent_temporal_camera_readback");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf(
            "    SKIP screen_space_ssr_odd_extent_temporal_camera_readback: no compute/storage "
            "images\n");
        return;
    }

    constexpr u32 kFullWidth = 127;
    constexpr u32 kFullHeight = 97;
    constexpr u32 kHalfWidth = 64;
    constexpr u32 kHalfHeight = 49;
    constexpr u32 kFrames = 5;
    constexpr u32 kMissFrame = 3;
    constexpr f32 kPlaneZ = -5.0f;
    constexpr u8 kRoughness = 89u; // 0.349 -> roughness fade ~0.501

    const auto make_view = [](u32 frame) {
        renderer::ScreenSpaceView result;
        result.view = Mat4::look_at_rh(
            {0.0f, 0.0f, 0.0f},
            {0.04f * static_cast<f32>(frame), 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
        result.projection = Mat4::perspective_rh_zo(
            radians(60.0f), static_cast<f32>(kFullWidth) / static_cast<f32>(kFullHeight), 0.1f,
            100.0f);
        result.near_plane = 0.1f;
        result.far_plane = 100.0f;
        result.width = kFullWidth;
        result.height = kFullHeight;
        return result;
    };

    const Vec3 world_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<u16> normal_data(static_cast<usize>(kFullWidth) * kFullHeight * 4u);
    std::vector<u16> scene_data(static_cast<usize>(kFullWidth) * kFullHeight * 4u);
    std::vector<u8> material_data(static_cast<usize>(kFullWidth) * kFullHeight * 4u);
    for (u32 index = 0; index < kFullWidth * kFullHeight; ++index) {
        normal_data[index * 4u + 0u] = to_half(world_normal.x);
        normal_data[index * 4u + 1u] = to_half(world_normal.y);
        normal_data[index * 4u + 2u] = to_half(world_normal.z);
        normal_data[index * 4u + 3u] = to_half(1.0f);
        scene_data[index * 4u + 0u] = to_half(0.5f);
        scene_data[index * 4u + 1u] = to_half(0.25f);
        scene_data[index * 4u + 2u] = to_half(0.125f);
        scene_data[index * 4u + 3u] = to_half(1.0f);
        material_data[index * 4u + 0u] = kRoughness;
        material_data[index * 4u + 1u] = 0u;
        material_data[index * 4u + 2u] = 255u;
        material_data[index * 4u + 3u] = 0u;
    }

    const rhi::TextureUsage sampled_upload =
        rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    auto depth = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::R32Float, sampled_upload,
                                      "ssr_odd_temporal_depth");
    auto normals = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                        rhi::TextureFormat::Rgba16Float, sampled_upload,
                                        "ssr_odd_temporal_normals");
    auto scene = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::Rgba16Float, sampled_upload,
                                      "ssr_odd_temporal_scene");
    auto material = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                         rhi::TextureFormat::Rgba8Unorm, sampled_upload,
                                         "ssr_odd_temporal_material");
    auto velocity = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                         rhi::TextureFormat::Rg16Float, sampled_upload,
                                         "ssr_odd_temporal_velocity");
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(material != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsrPass pass;
    REQUIRE(pass.create(device, shaders / "ssr_trace.comp.spv", shaders / "ssr_resolve.frag.spv",
                        shaders / "fullscreen.vert.spv", shaders / "ssr_temporal.comp.spv"));

    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.max_roughness = 0.70f;
    settings.material_roughness = 0.10f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    settings.hiz_enabled = false;
    settings.temporal.enabled = true;
    settings.temporal.history_alpha = 0.88f;
    settings.temporal.roughness_boost = 0.08f;
    settings.temporal.reset = false;

    renderer::FrameGraph graph(device);
    REQUIRE(graph.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    renderer::SsrInputs inputs;
    inputs.depth = graph.import_texture(*depth);
    inputs.normals = graph.import_texture(*normals);
    inputs.scene_color = graph.import_texture(*scene);
    inputs.material = graph.import_texture(*material);
    inputs.velocity = graph.import_texture(*velocity);
    inputs.material_has_metallic = true;
    const renderer::TextureHandle reflection = pass.add_to_graph(graph, inputs, make_view(0u),
                                                                 settings);
    REQUIRE(reflection != renderer::FrameGraph::kInvalid);
    graph.add_side_effect(reflection);
    graph.compile();
    REQUIRE(pass.resolve_input_texture() != nullptr);
    for (u32 slot = 0; slot < renderer::kSsrHistoryRing; ++slot) {
        REQUIRE(pass.history_texture(slot) != nullptr);
    }

    std::array<SsrGpuReadback, kFrames> accumulated{};
    std::array<SsrGpuReadback, kFrames> resolved{};
    std::array<SsrGpuReadback, kFrames> write_slot{};
    for (u32 frame = 0; frame < kFrames; ++frame) {
        accumulated[frame] = create_ssr_gpu_readback(device, kHalfWidth, kHalfHeight);
        resolved[frame] = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
        write_slot[frame] = create_ssr_gpu_readback(device, kHalfWidth, kHalfHeight);
        REQUIRE(accumulated[frame].staging != nullptr);
        REQUIRE(resolved[frame].staging != nullptr);
        REQUIRE(write_slot[frame].staging != nullptr);
    }

    std::array<u32, kFrames> observed_read{};
    std::array<u32, kFrames> observed_write{};
    std::vector<u16> frame_one_velocity;

    for (u32 frame = 0; frame < kFrames; ++frame) {
        const renderer::ScreenSpaceView view = make_view(frame);
        const renderer::ScreenSpaceView previous_view = make_view(frame == 0u ? 0u : frame - 1u);
        TestPlaneFrame frame_data;
        fill_oriented_plane_frame(kFullWidth, kFullHeight, kPlaneZ, view,
                                  frame == 0u ? nullptr : &previous_view, frame_data);
        REQUIRE(device.upload_texture(*depth, frame_data.depth.data(),
                                      frame_data.depth.size() * sizeof(f32)));
        REQUIRE(device.upload_texture(*velocity, frame_data.velocity.data(),
                                      frame_data.velocity.size() * sizeof(u16)));
        if (frame == 1u) {
            frame_one_velocity = frame_data.velocity;
        }
        if (frame == kMissFrame || frame == kFrames - 1u) {
            const u8 roughness = frame == kMissFrame ? 255u : kRoughness;
            for (u32 index = 0; index < kFullWidth * kFullHeight; ++index) {
                material_data[index * 4u + 0u] = roughness;
            }
            REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));
        }

        pass.set_view(view);
        REQUIRE(device.begin_frame());
        graph.set_backbuffer(device.backbuffer());
        graph.execute(device.command_list());
        device.end_frame();
        device.wait_idle();

        observed_read[frame] = pass.last_history_read_slot();
        observed_write[frame] = pass.last_history_write_slot();
        REQUIRE(read_ssr_gpu_textures(
            device, {{pass.resolve_input_texture(), &accumulated[frame]},
                     {graph.texture(reflection), &resolved[frame]},
                     {pass.history_texture(observed_write[frame]), &write_slot[frame]}}));
    }

    const renderer::SsrHistorySlots expected_first = renderer::ssr_history_slots(0u);
    CHECK(expected_first.read == 0u);
    CHECK(expected_first.write == 1u);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        const renderer::SsrHistorySlots slots = renderer::ssr_history_slots(frame);
        CHECK(observed_read[frame] == slots.read);
        CHECK(observed_write[frame] == slots.write);
        if (frame > 0u) {
            CHECK(observed_read[frame] == observed_write[frame - 1u]);
        }
    }

    const auto alpha_at = [](const SsrGpuReadback& target, u32 x, u32 y) {
        return from_half(target.texels[(static_cast<usize>(y) * kHalfWidth + x) * 4u + 3u]);
    };
    u32 witness_x = kHalfWidth;
    u32 witness_y = kHalfHeight;
    for (u32 y = 1u; y + 1u < kHalfHeight && witness_x == kHalfWidth; ++y) {
        for (u32 x = 1u; x + 1u < kHalfWidth; ++x) {
            bool neighbours_hit = true;
            for (i32 dy = -1; dy <= 1 && neighbours_hit; ++dy) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (!(alpha_at(accumulated[0], static_cast<u32>(static_cast<i32>(x) + dx),
                                   static_cast<u32>(static_cast<i32>(y) + dy)) > 0.05f)) {
                        neighbours_hit = false;
                        break;
                    }
                }
            }
            const f32 a0 = alpha_at(accumulated[0], x, y);
            const f32 a1 = alpha_at(accumulated[1], x, y);
            const f32 a2 = alpha_at(accumulated[2], x, y);
            if (neighbours_hit && a0 > 0.2f && a0 < 0.8f && a1 > a0 + 0.01f &&
                a2 > a1 + 0.002f) {
                witness_x = x;
                witness_y = y;
                break;
            }
        }
    }
    REQUIRE(witness_x < kHalfWidth);
    REQUIRE(witness_y < kHalfHeight);
    const f32 a0 = alpha_at(accumulated[0], witness_x, witness_y);
    const f32 a1 = alpha_at(accumulated[1], witness_x, witness_y);
    const f32 a2 = alpha_at(accumulated[2], witness_x, witness_y);
    CHECK(a1 > a0 + 0.01f);
    CHECK(a2 > a1 + 0.002f);

    // The witness lies on a surface that actually moved on screen: the real reprojection
    // velocity is non-zero, so the history is a genuine previous-frame reprojection.
    const u32 witness_full_x = std::min(2u * witness_x + 1u, kFullWidth - 1u);
    const u32 witness_full_y = std::min(2u * witness_y + 1u, kFullHeight - 1u);
    REQUIRE(!frame_one_velocity.empty());
    const f32 witness_velocity_x =
        from_half(frame_one_velocity[(static_cast<usize>(witness_full_y) * kFullWidth +
                                      witness_full_x) * 2u + 0u]);
    const f32 witness_velocity_y =
        from_half(frame_one_velocity[(static_cast<usize>(witness_full_y) * kFullWidth +
                                      witness_full_x) * 2u + 1u]);
    CHECK(std::fabs(witness_velocity_x) + std::fabs(witness_velocity_y) > 1.0e-4f);

    // Frame 3 is an IBL-less miss: the resolve input drops to confidence 0 while the persistent
    // slot keeps the last accumulated history for the next frame.
    const f32 miss_resolve_alpha = alpha_at(accumulated[kMissFrame], witness_x, witness_y);
    CHECK(miss_resolve_alpha <= 1.0e-4f);
    const f32 persistent_alpha = alpha_at(write_slot[kMissFrame], witness_x, witness_y);
    CHECK(persistent_alpha > 0.2f);
    CHECK(std::fabs(persistent_alpha - a2) <= 5.0e-2f);

    // Frame 4 (hit again) resumes above the first sample instead of restarting.
    const f32 recovered = alpha_at(accumulated[kFrames - 1u], witness_x, witness_y);
    CHECK(recovered > a0 + 0.05f);
    CHECK(recovered > miss_resolve_alpha);

    // The full-resolution resolve sees the same temporal input on the hit and miss frames.
    const auto resolved_alpha_at = [&](u32 frame) {
        return from_half(resolved[frame].texels[(static_cast<usize>(witness_full_y) * kFullWidth +
                                                 witness_full_x) * 4u + 3u]);
    };
    CHECK(resolved_alpha_at(2u) > 0.2f);
    CHECK(resolved_alpha_at(kMissFrame) <= 1.0e-3f);
    CHECK(resolved_alpha_at(kFrames - 1u) > 0.2f);

    std::printf("    odd-extent temporal readback: 127x97 over 64x49, witness (%u,%u) "
                "velocity=(%.5f,%.5f); a0=%.4f a1=%.4f a2=%.4f miss=%.4f persistent=%.4f "
                "recovered=%.4f\n",
                witness_x, witness_y, witness_velocity_x, witness_velocity_y, a0, a1, a2,
                miss_resolve_alpha, persistent_alpha, recovered);
}

// ---------------------------------------------------------------------------------------------
// Courtyard (production GBuffer) SSR readback
// ---------------------------------------------------------------------------------------------
//
// The sample dumps one frame's GBuffer inputs and SSR targets through `--ssr-readback <dir>`.
// These tests replay the same CPU oracles the synthetic scenes use on those bytes. This is the
// production coverage: the depth/normals/material/velocity come from the courtyard's deferred
// GBuffer, not a hand-built plane.


TEST_CASE(post_sample_graph_orders_bloom_before_grading) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::filesystem::path dot_path = directory / "post_all.dot";
    const std::string args =
        "--headless --deferred --post-all --no-taa --deterministic --frames 1 --width 320 "
        "--height 180 --graph-dot \"" +
        dot_path.string() + "\"";
    const ReadbackRun run = run_pbr_readback(directory, args);
    if (run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP post_sample_graph_orders_bloom_before_grading: %s\n",
                    run.log.c_str());
        return;
    }
    REQUIRE(run.outcome == ReadbackOutcome::Ok);
    const std::vector<std::string> names = graph_pass_names(read_text_file(dot_path));
    REQUIRE(!names.empty());

    const std::optional<usize> dof_coc = graph_pass_index(names, "dof.coc");
    const std::optional<usize> dof_gather = graph_pass_index(names, "dof.gather");
    const std::optional<usize> dof_composite = graph_pass_index(names, "dof.composite");
    const std::optional<usize> bloom_setup = graph_pass_index(names, "bloom.setup");
    const std::optional<usize> grade = graph_pass_index(names, "post.grade");
    const std::optional<usize> tonemap = graph_pass_index(names, "post.tonemap");
    REQUIRE(dof_coc.has_value());
    REQUIRE(dof_gather.has_value());
    REQUIRE(dof_composite.has_value());
    REQUIRE(bloom_setup.has_value());
    REQUIRE(grade.has_value());
    REQUIRE(tonemap.has_value());
    CHECK(*dof_coc < *dof_gather);
    CHECK(*dof_gather < *dof_composite);
    CHECK(*dof_composite < *bloom_setup);
    CHECK(*bloom_setup < *grade);
    CHECK(*grade < *tonemap);
    std::printf("    post graph order: dof %zu/%zu/%zu bloom %zu grade %zu tonemap %zu\n",
                *dof_coc, *dof_gather, *dof_composite, *bloom_setup, *grade, *tonemap);
}

TEST_CASE(post_dof_speed_gate_removes_three_graph_passes) {
    const std::filesystem::path static_directory = make_readback_temp_directory();
    const std::filesystem::path static_dot = static_directory / "dof_static.dot";
    const ReadbackRun static_run = run_pbr_readback(
        static_directory, "--headless --deferred --post-dof --no-taa --deterministic --frames 1 "
                           "--width 320 --height 180 --graph-dot \"" +
                               static_dot.string() + "\"");
    if (static_run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP post_dof_speed_gate_removes_three_graph_passes: %s\n",
                    static_run.log.c_str());
        return;
    }
    REQUIRE(static_run.outcome == ReadbackOutcome::Ok);
    const std::vector<std::string> static_names = graph_pass_names(read_text_file(static_dot));
    REQUIRE(graph_pass_index(static_names, "dof.coc").has_value());
    REQUIRE(graph_pass_index(static_names, "dof.gather").has_value());
    REQUIRE(graph_pass_index(static_names, "dof.composite").has_value());

    const std::filesystem::path moving_directory = make_readback_temp_directory();
    const std::filesystem::path moving_dot = moving_directory / "dof_moving.dot";
    const ReadbackRun moving_run = run_pbr_readback(
        moving_directory,
        "--headless --deferred --post-dof --no-taa --deterministic --frames 3 --width 320 "
        "--height 180 --camera-motion 0.6 --graph-dot \"" +
            moving_dot.string() + "\"");
    REQUIRE(moving_run.outcome == ReadbackOutcome::Ok);
    const std::vector<std::string> moving_names = graph_pass_names(read_text_file(moving_dot));
    CHECK(!graph_pass_index(moving_names, "dof.coc").has_value());
    CHECK(!graph_pass_index(moving_names, "dof.gather").has_value());
    CHECK(!graph_pass_index(moving_names, "dof.composite").has_value());
    CHECK(static_names.size() == moving_names.size() + 3u);
    std::printf("    DoF speed gate pass counts: static %zu, moving %zu\n", static_names.size(),
                moving_names.size());
}

