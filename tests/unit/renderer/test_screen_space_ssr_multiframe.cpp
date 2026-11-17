// test_screen_space_ssr_multiframe.cpp - Multi-frame and Hi-Z gate SSR readback.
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

TEST_CASE(screen_space_ssr_multiframe_ring_readback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_multiframe_ring_readback");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_multiframe_ring_readback: no compute/storage images\n");
        return;
    }

    constexpr u32 kFull = 64;
    constexpr u32 kHalf = 32;
    constexpr u32 kFullPixels = kFull * kFull;
    constexpr u32 kFrames = 6;
    constexpr u32 kMissFrame = 4;
    constexpr u8 kRoughness = 89u; // 0.349: confidence = 1 - r / 0.7 ~= 0.501

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFull;
    view.height = kFull;

    // A single tilted plane across the whole view. The tilted normal sends a large, stable interior
    // region into the plane, so temporal accumulation is observable without a moving camera.
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const Vec3 world_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<f32> depth_data(kFullPixels, plane_depth);
    std::vector<u16> normal_data(kFullPixels * 4u);
    std::vector<u16> scene_data(kFullPixels * 4u);
    std::vector<u16> velocity_data(kFullPixels * 2u, 0u);
    std::vector<u8> material_data(kFullPixels * 4u);
    for (u32 index = 0; index < kFullPixels; ++index) {
        normal_data[index * 4u + 0u] = to_half(world_normal.x);
        normal_data[index * 4u + 1u] = to_half(world_normal.y);
        normal_data[index * 4u + 2u] = to_half(world_normal.z);
        normal_data[index * 4u + 3u] = to_half(1.0f);
        // Constant scene colour: the 3x3 clamp cannot widen the history box, so the confidence
        // recurrence below is the only thing the readback can show changing.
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
    auto depth = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::R32Float,
                                      sampled_upload, "ssr_ring_depth");
    auto normals = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                        sampled_upload, "ssr_ring_normals");
    auto scene = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                      sampled_upload, "ssr_ring_scene");
    auto material = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rgba8Unorm,
                                         sampled_upload, "ssr_ring_material");
    auto velocity = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rg16Float,
                                         sampled_upload, "ssr_ring_velocity");
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(material != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));
    REQUIRE(device.upload_texture(*velocity, velocity_data.data(), velocity_data.size() * sizeof(u16)));

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsrPass pass;
    REQUIRE(pass.create(device, shaders / "ssr_trace.comp.spv", shaders / "ssr_resolve.frag.spv",
                        shaders / "fullscreen.vert.spv", shaders / "ssr_temporal.comp.spv"));

    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.10f;
    settings.max_roughness = 0.70f;
    // Edge and distance fade are disabled so a hit's confidence is the constant roughness fade;
    // the accumulator then has a fixed per-frame sample weight and a monotone confidence ramp.
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    settings.hiz_enabled = false;
    settings.temporal.enabled = true;
    settings.temporal.history_alpha = 0.88f;
    settings.temporal.roughness_boost = 0.08f;
    settings.temporal.reset = false;

    renderer::FrameGraph graph(device);
    REQUIRE(graph.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    const renderer::TextureHandle depth_handle = graph.import_texture(*depth);
    const renderer::TextureHandle normal_handle = graph.import_texture(*normals);
    const renderer::TextureHandle scene_handle = graph.import_texture(*scene);
    const renderer::TextureHandle material_handle = graph.import_texture(*material);
    const renderer::TextureHandle velocity_handle = graph.import_texture(*velocity);
    REQUIRE(depth_handle != renderer::FrameGraph::kInvalid);
    REQUIRE(velocity_handle != renderer::FrameGraph::kInvalid);

    renderer::SsrInputs inputs;
    inputs.depth = depth_handle;
    inputs.normals = normal_handle;
    inputs.material = material_handle;
    inputs.scene_color = scene_handle;
    inputs.velocity = velocity_handle;
    inputs.material_has_metallic = true;
    const renderer::TextureHandle reflection =
        pass.add_to_graph(graph, inputs, view, settings);
    REQUIRE(reflection != renderer::FrameGraph::kInvalid);
    graph.add_side_effect(reflection);
    graph.compile();
    REQUIRE(pass.resolve_input_texture() != nullptr);
    for (u32 slot = 0; slot < renderer::kSsrHistoryRing; ++slot) {
        REQUIRE(pass.history_texture(slot) != nullptr);
    }

    std::array<SsrGpuReadback, renderer::kSsrHistoryRing> history{};
    for (SsrGpuReadback& slot : history) {
        slot = create_ssr_gpu_readback(device, kHalf, kHalf);
        REQUIRE(slot.staging != nullptr);
    }
    SsrGpuReadback accumulated = create_ssr_gpu_readback(device, kHalf, kHalf);
    SsrGpuReadback resolved = create_ssr_gpu_readback(device, kFull, kFull);
    REQUIRE(accumulated.staging != nullptr);
    REQUIRE(resolved.staging != nullptr);

    // Snapshot of the resolve input alpha per frame, at the full history layout.
    std::array<std::vector<u16>, kFrames> accumulated_frames{};
    std::array<std::vector<u16>, kFrames> write_slot_frames{};
    std::array<u32, kFrames> observed_read{};
    std::array<u32, kFrames> observed_write{};

    for (u32 frame = 0; frame < kFrames; ++frame) {
        // Frame kMissFrame makes one full-resolution pixel rough enough that the trace rejects it
        // and writes a confidence-0 fallback while the centre depth stays valid. Frame 5 restores
        // it: that exercises the persistent-history handoff through the real accumulator.
        if (frame == kMissFrame || frame == kFrames - 1u) {
            const u8 roughness = frame == kMissFrame ? 255u : kRoughness;
            material_data.assign(kFullPixels * 4u, 0u);
            for (u32 index = 0; index < kFullPixels; ++index) {
                material_data[index * 4u + 0u] = roughness;
                material_data[index * 4u + 2u] = 255u;
            }
            REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));
        }
        REQUIRE(device.begin_frame());
        graph.set_backbuffer(device.backbuffer());
        graph.execute(device.command_list());
        device.end_frame();
        device.wait_idle();

        observed_read[frame] = pass.last_history_read_slot();
        observed_write[frame] = pass.last_history_write_slot();

        std::vector<std::pair<const rhi::Texture*, SsrGpuReadback*>> targets;
        for (u32 slot = 0; slot < renderer::kSsrHistoryRing; ++slot) {
            targets.emplace_back(pass.history_texture(slot), &history[slot]);
        }
        targets.emplace_back(pass.resolve_input_texture(), &accumulated);
        REQUIRE(read_ssr_gpu_textures(device, targets));
        accumulated_frames[frame] = accumulated.texels;
        write_slot_frames[frame] = history[observed_write[frame]].texels;
    }

    // (a) The production pass rotated exactly the helper's slots, and every frame's read slot is
    // the previous frame's write slot. read != write and the two point at different textures.
    const renderer::SsrHistorySlots expected = renderer::ssr_history_slots(0u);
    CHECK(expected.read == 0u);
    CHECK(expected.write == 1u);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        const renderer::SsrHistorySlots slots = renderer::ssr_history_slots(frame);
        CHECK(observed_read[frame] == slots.read);
        CHECK(observed_write[frame] == slots.write);
        CHECK(observed_read[frame] != observed_write[frame]);
        CHECK(pass.history_texture(observed_read[frame]) !=
              pass.history_texture(observed_write[frame]));
        if (frame > 0u) {
            CHECK(observed_read[frame] == observed_write[frame - 1u]);
        }
    }
    // 0 -> 1 -> 2 -> 0 over the first four frames.
    CHECK(observed_read[0] == 0u && observed_write[0] == 1u);
    CHECK(observed_read[1] == 1u && observed_write[1] == 2u);
    CHECK(observed_read[2] == 2u && observed_write[2] == 0u);
    CHECK(observed_read[3] == 0u && observed_write[3] == 1u);

    // The pass does use accumulated temporal output as the resolve input when accumulation is on.
    CHECK(pass.resolve_input_texture() != nullptr);

    // (b) Find a pixel that hits every pre-miss frame and whose confidence strictly grows. The
    // confidence recurrence converges to 1 instead of restarting, which cannot happen if the ring
    // read/write mapping or the persistent history is wrong.
    const auto alpha_at = [](const std::vector<u16>& texels, u32 half_x, u32 half_y) {
        return from_half(texels[(static_cast<usize>(half_y) * kHalf + half_x) * 4u + 3u]);
    };
    u32 witness_x = kHalf;
    u32 witness_y = kHalf;
    for (u32 y = 1; y + 1u < kHalf && witness_x == kHalf; ++y) {
        for (u32 x = 1; x + 1u < kHalf; ++x) {
            const f32 a0 = alpha_at(accumulated_frames[0], x, y);
            const f32 a1 = alpha_at(accumulated_frames[1], x, y);
            const f32 a2 = alpha_at(accumulated_frames[2], x, y);
            const f32 a3 = alpha_at(accumulated_frames[3], x, y);
            bool neighbours_hit = true;
            for (i32 dy = -1; dy <= 1 && neighbours_hit; ++dy) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const f32 neighbour = alpha_at(
                        accumulated_frames[0], static_cast<u32>(static_cast<i32>(x) + dx),
                        static_cast<u32>(static_cast<i32>(y) + dy));
                    if (!(neighbour > 0.05f)) {
                        neighbours_hit = false;
                        break;
                    }
                }
            }
            if (neighbours_hit && a0 > 0.25f && a0 < 0.75f && a1 > a0 + 0.05f &&
                a2 > a1 + 0.02f && a3 > a2 + 0.005f) {
                witness_x = x;
                witness_y = y;
                break;
            }
        }
    }
    REQUIRE(witness_x < kHalf);
    REQUIRE(witness_y < kHalf);
    const f32 witness_a0 = alpha_at(accumulated_frames[0], witness_x, witness_y);
    const f32 witness_a3 = alpha_at(accumulated_frames[3], witness_x, witness_y);
    CHECK(witness_a0 > 0.25f);
    CHECK(witness_a3 > witness_a0 + 0.1f);
    CHECK(witness_a3 < 1.0f);

    // (c) The miss frame resolves at confidence 0 but leaves the pre-miss persistent history in the
    // slot the next frame reads.
    const u32 miss_write = observed_write[kMissFrame];
    const f32 miss_resolve_alpha = alpha_at(accumulated_frames[kMissFrame], witness_x, witness_y);
    CHECK(miss_resolve_alpha <= 1.0e-4f);
    const f32 persistent_before =
        from_half(write_slot_frames[kMissFrame]
                      [(static_cast<usize>(witness_y) * kHalf + witness_x) * 4u + 3u]);
    CHECK(std::fabs(persistent_before - witness_a3) <= 2.0e-3f);
    (void)miss_write;

    // The post-miss hit resumes above the pre-miss confidence instead of restarting at one sample.
    const f32 post_miss = alpha_at(accumulated_frames[kFrames - 1u], witness_x, witness_y);
    CHECK(post_miss > witness_a3);
    CHECK(post_miss > witness_a0 + 0.1f);
    CHECK(post_miss <= 1.0f + 1.0e-4f);
    std::printf("    ring readback witness (%u,%u): a0=%.4f a1=%.4f a2=%.4f a3=%.4f "
                "miss=%.4f post=%.4f persistent=%.4f\n",
                witness_x, witness_y, witness_a0,
                alpha_at(accumulated_frames[1], witness_x, witness_y),
                alpha_at(accumulated_frames[2], witness_x, witness_y), witness_a3,
                miss_resolve_alpha, post_miss, persistent_before);
}

TEST_CASE(screen_space_ssr_hzb_gate_multiframe_readback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_hzb_gate_multiframe_readback");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf(
            "    SKIP screen_space_ssr_hzb_gate_multiframe_readback: no compute/storage images\n");
        return;
    }

    constexpr u32 kFull = 64;
    constexpr u32 kFullPixels = kFull * kFull;

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFull;
    view.height = kFull;

    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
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

    const rhi::TextureUsage sampled_upload =
        rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    auto depth = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::R32Float,
                                      sampled_upload, "ssr_gate_depth");
    auto normals = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                        sampled_upload, "ssr_gate_normals");
    auto scene = make_ssr_gpu_texture(device, kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                      sampled_upload, "ssr_gate_scene");
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));
    auto hzb_buffer = device.create_buffer(hzb_data.data(), hzb_data.size() * sizeof(f32),
                                           rhi::BufferUsage::Storage);
    REQUIRE(hzb_buffer != nullptr);

    const std::filesystem::path shaders = effect_shader_dir();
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
    // Temporal accumulation is off: the resolve reads the raw trace, so a forced-linear frame is
    // directly comparable with a pass that has no pyramid bound at all.
    settings.temporal.enabled = false;

    // The gated pass: a real pyramid at build time, with per-frame resolver overrides.
    bool build_ready = true;
    bool resolver_returns_buffer = true;
    renderer::SsrPass gated_pass;
    REQUIRE(gated_pass.create(device, shaders / "ssr_trace.comp.spv",
                              shaders / "ssr_resolve.frag.spv", shaders / "fullscreen.vert.spv",
                              shaders / "ssr_temporal.comp.spv"));
    renderer::FrameGraph gated_graph(device);
    REQUIRE(gated_graph.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    renderer::SsrInputs gated_inputs;
    gated_inputs.depth = gated_graph.import_texture(*depth);
    gated_inputs.normals = gated_graph.import_texture(*normals);
    gated_inputs.scene_color = gated_graph.import_texture(*scene);
    gated_inputs.hzb.buffer = hzb_buffer.get();
    gated_inputs.hzb.layout = hzb.layout;
    gated_inputs.hzb.frame_buffer = [&resolver_returns_buffer, &hzb_buffer](u64) {
        return resolver_returns_buffer ? hzb_buffer.get() : nullptr;
    };
    gated_inputs.hzb.frame_ready = [&build_ready](u64) { return build_ready; };
    const renderer::TextureHandle gated_reflection =
        gated_pass.add_to_graph(gated_graph, gated_inputs, view, settings);
    REQUIRE(gated_reflection != renderer::FrameGraph::kInvalid);
    gated_graph.add_side_effect(gated_reflection);
    gated_graph.compile();

    // The reference pass has no pyramid bound at all, exactly like the pre-Hi-Z linear path.
    renderer::SsrPass linear_pass;
    REQUIRE(linear_pass.create(device, shaders / "ssr_trace.comp.spv",
                               shaders / "ssr_resolve.frag.spv", shaders / "fullscreen.vert.spv",
                               shaders / "ssr_temporal.comp.spv"));
    renderer::FrameGraph linear_graph(device);
    REQUIRE(linear_graph.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    renderer::SsrInputs linear_inputs;
    linear_inputs.depth = linear_graph.import_texture(*depth);
    linear_inputs.normals = linear_graph.import_texture(*normals);
    linear_inputs.scene_color = linear_graph.import_texture(*scene);
    const renderer::TextureHandle linear_reflection =
        linear_pass.add_to_graph(linear_graph, linear_inputs, view, settings);
    REQUIRE(linear_reflection != renderer::FrameGraph::kInvalid);
    linear_graph.add_side_effect(linear_reflection);
    linear_graph.compile();

    REQUIRE(gated_graph.texture(gated_reflection) != nullptr);
    REQUIRE(linear_graph.texture(linear_reflection) != nullptr);

    SsrGpuReadback frame_a = create_ssr_gpu_readback(device, kFull, kFull);
    SsrGpuReadback frame_b = create_ssr_gpu_readback(device, kFull, kFull);
    SsrGpuReadback frame_c = create_ssr_gpu_readback(device, kFull, kFull);
    SsrGpuReadback linear_reference = create_ssr_gpu_readback(device, kFull, kFull);
    REQUIRE(frame_a.staging != nullptr);
    REQUIRE(frame_b.staging != nullptr);
    REQUIRE(frame_c.staging != nullptr);
    REQUIRE(linear_reference.staging != nullptr);

    const auto run_gated = [&](SsrGpuReadback& target) {
        REQUIRE(device.begin_frame());
        gated_graph.set_backbuffer(device.backbuffer());
        gated_graph.execute(device.command_list());
        device.end_frame();
        device.wait_idle();
        REQUIRE(read_ssr_gpu_textures(
            device, {{gated_graph.texture(gated_reflection), &target}}));
    };

    // Frame A: the pyramid is valid and the producer reports success.
    build_ready = true;
    resolver_returns_buffer = true;
    gated_pass.request_reset();
    run_gated(frame_a);
    const bool gate_a = gated_pass.last_trace_hzb_active();
    CHECK(gate_a);

    // Frame B: a genuinely failed build for this frame (frame_ready false) forces params5.x = 0.
    build_ready = false;
    resolver_returns_buffer = true;
    gated_pass.request_reset();
    run_gated(frame_b);
    const bool gate_b = gated_pass.last_trace_hzb_active();
    CHECK(!gate_b);

    // Frame C: the build succeeded, but the ring resolver returns no buffer for this frame.
    build_ready = true;
    resolver_returns_buffer = false;
    gated_pass.request_reset();
    run_gated(frame_c);
    const bool gate_c = gated_pass.last_trace_hzb_active();
    CHECK(!gate_c);

    // The reference pass, frame with no HZB bound at all.
    REQUIRE(device.begin_frame());
    linear_graph.set_backbuffer(device.backbuffer());
    linear_graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();
    REQUIRE(read_ssr_gpu_textures(device, {{linear_graph.texture(linear_reflection),
                                            &linear_reference}}));

    const auto max_ulp_delta = [](const std::vector<u16>& left, const std::vector<u16>& right) {
        u32 maximum = 0;
        u32 differing = 0;
        for (usize index = 0; index < left.size(); ++index) {
            if (left[index] == right[index]) {
                continue;
            }
            ++differing;
            const i32 delta = std::abs(static_cast<i32>(left[index]) - static_cast<i32>(right[index]));
            maximum = std::max(maximum, static_cast<u32>(delta));
        }
        return std::pair<u32, u32>{maximum, differing};
    };
    const auto [b_vs_c_ulp, b_vs_c_count] = max_ulp_delta(frame_b.texels, frame_c.texels);
    const auto [b_vs_linear_ulp, b_vs_linear_count] =
        max_ulp_delta(frame_b.texels, linear_reference.texels);
    const auto [c_vs_linear_ulp, c_vs_linear_count] =
        max_ulp_delta(frame_c.texels, linear_reference.texels);

    // Frame B and C take the linear path; they must reproduce the no-HZB pass exactly (a tolerance
    // of one half-float LSB is allowed only as a guard against driver rounding).
    CHECK(b_vs_c_ulp <= 1u);
    CHECK(b_vs_linear_ulp <= 1u);
    CHECK(c_vs_linear_ulp <= 1u);
    CHECK(b_vs_c_count == 0u);
    CHECK(b_vs_linear_count == 0u);
    CHECK(c_vs_linear_count == 0u);

    const auto [a_vs_b_ulp, a_vs_b_count] = max_ulp_delta(frame_a.texels, frame_b.texels);
    // A bound+ready pyramid and the forced-linear gate must not produce the same image here: the
    // synthetic pyramid deliberately disagrees with the plane/sky scene, so this also proves the
    // gate actually selects the trace path rather than only flipping a flag.
    CHECK(a_vs_b_count > 0u);
    std::printf("    Hi-Z gate readback: A-vs-B %u texel(s), max %u ULP; B/C/linear %u/%u/%u\n",
                a_vs_b_count, a_vs_b_ulp, b_vs_c_count, b_vs_linear_count, c_vs_linear_count);
}

// ---------------------------------------------------------------------------------------------
// GPU resolve-vs-oracle readback and odd-extent multi-frame scenes
// ---------------------------------------------------------------------------------------------
//
// The resolve parity case drives the production `ssr.resolve` raster pass, then replays
// `renderer::ssr_resolve_gather()` on the exact half-resolution texels and full-resolution depth
// the GPU consumed. That isolates the gather (taps, mapping, weights, confidence) from the trace
// and makes every output texel, not just a witness, a parity assertion.


