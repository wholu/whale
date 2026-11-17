// test_screen_space_ssr_resolve.cpp - Resolve parity and odd-extent readback.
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

TEST_CASE(screen_space_ssr_resolve_gpu_oracle_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_resolve_gpu_oracle_parity");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_resolve_gpu_oracle_parity: no compute/storage images\n");
        return;
    }

    // Odd extents: 13x9 full over 7x5 half. This is the extent where deriving the tap pixel by
    // scaling the UV truncates to the left/top neighbour.
    constexpr u32 kFullWidth = 13;
    constexpr u32 kFullHeight = 9;
    constexpr u32 kHalfWidth = 7;
    constexpr u32 kHalfHeight = 5;
    constexpr u32 kFullPixels = kFullWidth * kFullHeight;

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f),
                                              static_cast<f32>(kFullWidth) /
                                                  static_cast<f32>(kFullHeight),
                                              0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFullWidth;
    view.height = kFullHeight;

    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    // All full pixels are the plane. Full pixel (7,7) is a deliberately far confident tap: 1.5 m
    // behind the plane, so the gather's exponential depth weight rejects it, while the reflected
    // ray still crosses the plane from behind within the marched span.
    const f32 far_depth = depth_at_view_z(view.projection, -6.5f);
    std::vector<f32> depth_data(kFullPixels, plane_depth);
    depth_data[static_cast<usize>(7u) * kFullWidth + 7u] = far_depth;

    // Two low-roughness texels are traced: the mixed-neighbourhood centre at full (3,7) and the
    // far-depth tap at full (7,7). Every other texel is rough and therefore writes the +X cube
    // face (green) at confidence 0. No uninitialized cube face is ever sampled.
    constexpr u8 kRough = 255u;
    constexpr u8 kSmooth = 25u;
    const Vec3 hit_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<u16> normal_data(static_cast<usize>(kFullPixels) * 4u);
    std::vector<u8> material_data(static_cast<usize>(kFullPixels) * 4u);
    std::vector<u16> scene_data(static_cast<usize>(kFullPixels) * 4u);
    for (u32 y = 0; y < kFullHeight; ++y) {
        for (u32 x = 0; x < kFullWidth; ++x) {
            const usize index = static_cast<usize>(y) * kFullWidth + x;
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(kFullWidth),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kFullHeight)};
            const bool mixed_texel = x == 3u && y == 7u;
            const bool far_texel = x == 7u && y == 7u;
            const bool hit_texel = mixed_texel || far_texel;
            const Vec3 position = test_view_position_from_depth(
                view.inverse_projection(), uv, depth_data[index]);
            // The mixed centre uses the same tilted normal as the plane elsewhere: its reflected
            // ray is grazing enough that the uniform march lands inside the thickness window.
            // The far texel starts behind the plane and must reflect back towards it; aiming at a
            // point beyond the plane gives a wide enough crossing window for the 32-step march.
            // All other texels reflect exactly along +X for the fallback cube.
            Vec3 normal = test_normal_for_reflection(position, Vec3{1.0f, 0.0f, 0.0f});
            if (mixed_texel) {
                normal = hit_normal;
            } else if (far_texel) {
                normal = test_normal_towards(position, Vec3{0.0f, 0.0f, -5.5f});
            }
            normal_data[index * 4u + 0u] = to_half(normal.x);
            normal_data[index * 4u + 1u] = to_half(normal.y);
            normal_data[index * 4u + 2u] = to_half(normal.z);
            normal_data[index * 4u + 3u] = to_half(1.0f);
            material_data[index * 4u + 0u] = hit_texel ? kSmooth : kRough;
            material_data[index * 4u + 1u] = 0u;
            material_data[index * 4u + 2u] = 255u;
            material_data[index * 4u + 3u] = 0u;
            scene_data[index * 4u + 0u] = to_half(1.0f);
            scene_data[index * 4u + 1u] = to_half(0.0f);
            scene_data[index * 4u + 2u] = to_half(0.0f);
            scene_data[index * 4u + 3u] = to_half(1.0f);
        }
    }
    // The scene colour is red; the fallback is green. A miss leaking into the gather is obvious.

    const rhi::TextureUsage sampled_upload =
        rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    auto depth = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::R32Float, sampled_upload,
                                      "ssr_resolve_parity_depth");
    auto normals = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                        rhi::TextureFormat::Rgba16Float, sampled_upload,
                                        "ssr_resolve_parity_normals");
    auto material = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                         rhi::TextureFormat::Rgba8Unorm, sampled_upload,
                                         "ssr_resolve_parity_material");
    auto scene = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::Rgba16Float, sampled_upload,
                                      "ssr_resolve_parity_scene");
    auto fallback = make_green_fallback_cube(device);
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(material != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(fallback != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsrPass pass;
    REQUIRE(pass.create(device, shaders / "ssr_trace.comp.spv", shaders / "ssr_resolve.frag.spv",
                        shaders / "fullscreen.vert.spv", shaders / "ssr_temporal.comp.spv"));

    renderer::SsrSettings settings;
    // The trace step count is a scene-construction detail here (the gather oracle is
    // independent of it); 32 steps guarantee the grazing reflection crosses at least one
    // sample inside the thickness window at this tiny extent.
    settings.steps = 32;
    settings.refine_steps = 6;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.max_roughness = 0.70f;
    settings.material_roughness = 0.10f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    settings.hiz_enabled = false;
    settings.resolve_depth_threshold = 0.20f;
    // No velocity target means no temporal pass; the resolve input is the raw trace.
    settings.temporal.enabled = false;

    renderer::FrameGraph graph(device);
    REQUIRE(graph.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    renderer::SsrInputs inputs;
    inputs.depth = graph.import_texture(*depth);
    inputs.normals = graph.import_texture(*normals);
    inputs.material = graph.import_texture(*material);
    inputs.scene_color = graph.import_texture(*scene);
    inputs.fallback_ibl = graph.import_texture(*fallback);
    inputs.fallback_max_lod = 0.0f;
    inputs.material_has_metallic = true;
    const renderer::TextureHandle reflection = pass.add_to_graph(graph, inputs, view, settings);
    REQUIRE(reflection != renderer::FrameGraph::kInvalid);
    graph.add_side_effect(reflection);
    graph.compile();
    REQUIRE(pass.resolve_input_texture() != nullptr);
    REQUIRE(graph.texture(reflection) != nullptr);

    const rhi::Texture* resolve_input = pass.resolve_input_texture();
    CHECK(resolve_input->width() == kHalfWidth);
    CHECK(resolve_input->height() == kHalfHeight);
    CHECK(graph.texture(reflection)->width() == kFullWidth);
    CHECK(graph.texture(reflection)->height() == kFullHeight);

    SsrGpuReadback half = create_ssr_gpu_readback(device, kHalfWidth, kHalfHeight);
    SsrGpuReadback full = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
    REQUIRE(half.staging != nullptr);
    REQUIRE(full.staging != nullptr);

    REQUIRE(device.begin_frame());
    graph.set_backbuffer(device.backbuffer());
    graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();
    REQUIRE(read_ssr_gpu_textures(
        device, {{resolve_input, &half}, {graph.texture(reflection), &full}}));

    const auto half_tap = [&half](u32 x, u32 y) {
        const usize index = (static_cast<usize>(y) * kHalfWidth + x) * 4u;
        return renderer::SsrResolveTap{
            {from_half(half.texels[index + 0u]), from_half(half.texels[index + 1u]),
             from_half(half.texels[index + 2u])},
            from_half(half.texels[index + 3u])};
    };

    // (1) Every full-resolution texel must equal the CPU gather replayed on the captured
    // half-resolution input and the uploaded full-resolution depth.
    f32 max_color_error = 0.0f;
    f32 max_confidence_error = 0.0f;
    u32 worst_x = 0;
    u32 worst_y = 0;
    for (u32 y = 0; y < kFullHeight; ++y) {
        for (u32 x = 0; x < kFullWidth; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(kFullWidth),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kFullHeight)};
            const renderer::SsrResolveResult expected = renderer::ssr_resolve_gather(
                uv, kFullWidth, kFullHeight, kHalfWidth, kHalfHeight,
                settings.resolve_depth_threshold, view.near_plane, view.far_plane,
                [&](u32 tap_x, u32 tap_y) { return half_tap(tap_x, tap_y); },
                [&](u32 full_x, u32 full_y) {
                    return depth_data[static_cast<usize>(full_y) * kFullWidth + full_x];
                });
            const usize index = (static_cast<usize>(y) * kFullWidth + x) * 4u;
            const Vec3 actual_color{from_half(full.texels[index + 0u]),
                                    from_half(full.texels[index + 1u]),
                                    from_half(full.texels[index + 2u])};
            const f32 actual_confidence = from_half(full.texels[index + 3u]);
            const f32 color_error =
                std::max({std::fabs(actual_color.x - expected.color.x),
                          std::fabs(actual_color.y - expected.color.y),
                          std::fabs(actual_color.z - expected.color.z)});
            const f32 confidence_error = std::fabs(actual_confidence - expected.confidence);
            if (color_error > max_color_error) {
                max_color_error = color_error;
                worst_x = x;
                worst_y = y;
            }
            max_confidence_error = std::max(max_confidence_error, confidence_error);
        }
    }
    std::printf("    resolve parity: %ux%u full / %ux%u half, max color err %.6f at (%u,%u), "
                "max confidence err %.6f\n",
                kFullWidth, kFullHeight, kHalfWidth, kHalfHeight, max_color_error, worst_x,
                worst_y, max_confidence_error);
    CHECK(max_color_error <= 3.0e-3f);
    CHECK(max_confidence_error <= 3.0e-3f);

    // The gathered full pixel whose 3x3 half neighbourhood is centred on a given half tap. The
    // shader derives it as ivec2(v_uv * half_size); reproducing that here lets the scans below
    // find real witnesses in the captured trace instead of hardcoding coordinates.
    const auto center_half_for = [&](u32 full_x, u32 full_y) {
        const f32 u = (static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(kFullWidth);
        const f32 v = (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(kFullHeight);
        return std::array<u32, 2>{
            std::min(static_cast<u32>(u * static_cast<f32>(kHalfWidth)), kHalfWidth - 1u),
            std::min(static_cast<u32>(v * static_cast<f32>(kHalfHeight)), kHalfHeight - 1u)};
    };
    const auto tap_weight = [&](u32 full_x, u32 full_y, u32 tap_x, u32 tap_y) {
        const auto tap_pixel = renderer::ssr_resolve_tap_pixel(tap_x, tap_y, kFullWidth,
                                                               kFullHeight);
        const f32 center_linear = renderer::linearize_depth(
            depth_data[static_cast<usize>(full_y) * kFullWidth + full_x], view.near_plane,
            view.far_plane);
        const f32 tap_linear = renderer::linearize_depth(
            depth_data[static_cast<usize>(tap_pixel[1]) * kFullWidth + tap_pixel[0]],
            view.near_plane, view.far_plane);
        return std::exp(-std::fabs(tap_linear - center_linear) /
                        std::max(settings.resolve_depth_threshold, 1.0e-3f));
    };

    u32 hit_taps = 0;
    u32 miss_taps = 0;
    for (u32 y = 0; y < kHalfHeight; ++y) {
        for (u32 x = 0; x < kHalfWidth; ++x) {
            if (half_tap(x, y).confidence > 0.0f) {
                ++hit_taps;
            } else {
                ++miss_taps;
            }
        }
    }
    REQUIRE(hit_taps >= 1u);
    std::printf("    resolve trace input: %u hit tap(s), %u miss tap(s)\n", hit_taps, miss_taps);

    // (2) Mixed hit/miss neighbourhood that actually exists in the capture. Find a full pixel
    // whose centre tap is a confident red hit with a strong depth weight, while at least one
    // neighbouring tap is a green confidence-0 fallback. The resolved colour must stay red: a
    // miss's RGB must not tint a hit.
    u32 mixed_full_x = kFullWidth;
    u32 mixed_full_y = kFullHeight;
    u32 mixed_center_x = 0;
    u32 mixed_center_y = 0;
    u32 mixed_miss_count = 0;
    for (u32 y = 0; y < kFullHeight && mixed_full_x == kFullWidth; ++y) {
        for (u32 x = 0; x < kFullWidth; ++x) {
            const std::array<u32, 2> center = center_half_for(x, y);
            const renderer::SsrResolveTap center_tap = half_tap(center[0], center[1]);
            if (!(center_tap.confidence > 0.1f) || !(center_tap.color.y < 0.1f) ||
                !(tap_weight(x, y, center[0], center[1]) > 0.5f)) {
                continue;
            }
            u32 misses = 0;
            bool green_miss = false;
            for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
                for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                    if (offset_x == 0 && offset_y == 0) {
                        continue;
                    }
                    const u32 tap_x = static_cast<u32>(
                        std::max(static_cast<i32>(center[0]) + offset_x, 0));
                    const u32 tap_y = static_cast<u32>(
                        std::max(static_cast<i32>(center[1]) + offset_y, 0));
                    const u32 clamped_x = std::min(tap_x, kHalfWidth - 1u);
                    const u32 clamped_y = std::min(tap_y, kHalfHeight - 1u);
                    const renderer::SsrResolveTap neighbour = half_tap(clamped_x, clamped_y);
                    if (neighbour.confidence == 0.0f) {
                        ++misses;
                        green_miss = green_miss || neighbour.color.y > 0.5f;
                    }
                }
            }
            if (misses > 0u && green_miss) {
                mixed_full_x = x;
                mixed_full_y = y;
                mixed_center_x = center[0];
                mixed_center_y = center[1];
                mixed_miss_count = misses;
                break;
            }
        }
    }
    REQUIRE(mixed_full_x < kFullWidth);
    REQUIRE(mixed_full_y < kFullHeight);
    CHECK(mixed_miss_count > 0u);
    const usize mixed_index =
        (static_cast<usize>(mixed_full_y) * kFullWidth + mixed_full_x) * 4u;
    const Vec3 mixed_color{from_half(full.texels[mixed_index + 0u]),
                           from_half(full.texels[mixed_index + 1u]),
                           from_half(full.texels[mixed_index + 2u])};
    const f32 mixed_confidence = from_half(full.texels[mixed_index + 3u]);
    CHECK(mixed_color.x > 0.2f);
    CHECK(mixed_color.y < 1.0e-3f);
    CHECK(mixed_color.z < 1.0e-3f);
    // Confidence is the weight-normalised sum over all nine taps, so one hit among eight misses
    // is ~1/9 even though the colour is fully red.
    CHECK(mixed_confidence > 0.05f);

    // (3) All-miss neighbourhood that actually exists in the capture. Every tap is a fallback,
    // so the resolved pixel must be black with zero confidence.
    u32 miss_full_x = kFullWidth;
    u32 miss_full_y = kFullHeight;
    u32 miss_center_x = 0;
    u32 miss_center_y = 0;
    for (u32 y = 0; y < kFullHeight && miss_full_x == kFullWidth; ++y) {
        for (u32 x = 0; x < kFullWidth; ++x) {
            const std::array<u32, 2> center = center_half_for(x, y);
            bool any_hit = false;
            for (i32 offset_y = -1; offset_y <= 1 && !any_hit; ++offset_y) {
                for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                    const u32 tap_x = std::min(
                        static_cast<u32>(std::max(static_cast<i32>(center[0]) + offset_x, 0)),
                        kHalfWidth - 1u);
                    const u32 tap_y = std::min(
                        static_cast<u32>(std::max(static_cast<i32>(center[1]) + offset_y, 0)),
                        kHalfHeight - 1u);
                    if (half_tap(tap_x, tap_y).confidence > 0.0f) {
                        any_hit = true;
                        break;
                    }
                }
            }
            if (!any_hit) {
                miss_full_x = x;
                miss_full_y = y;
                miss_center_x = center[0];
                miss_center_y = center[1];
                break;
            }
        }
    }
    REQUIRE(miss_full_x < kFullWidth);
    REQUIRE(miss_full_y < kFullHeight);
    const usize miss_index = (static_cast<usize>(miss_full_y) * kFullWidth + miss_full_x) * 4u;
    CHECK(from_half(full.texels[miss_index + 0u]) < 1.0e-3f);
    CHECK(from_half(full.texels[miss_index + 1u]) < 1.0e-3f);
    CHECK(from_half(full.texels[miss_index + 2u]) < 1.0e-3f);
    CHECK(from_half(full.texels[miss_index + 3u]) < 1.0e-3f);

    // (4) Depth-rejected tap that actually exists in the capture: a confident hit whose
    // exponential linear-depth weight is below 1e-3. Parity already proves it contributes what
    // the oracle says; the resolved pixel stays red because the tap cannot tint it.
    bool has_rejected_tap = false;
    u32 rejected_full_x = 0;
    u32 rejected_full_y = 0;
    u32 rejected_tap_x = 0;
    u32 rejected_tap_y = 0;
    f32 rejected_weight = 1.0f;
    f32 rejected_confidence = 0.0f;
    for (u32 y = 0; y < kFullHeight && !has_rejected_tap; ++y) {
        for (u32 x = 0; x < kFullWidth && !has_rejected_tap; ++x) {
            const std::array<u32, 2> center = center_half_for(x, y);
            for (i32 offset_y = -1; offset_y <= 1 && !has_rejected_tap; ++offset_y) {
                for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                    const u32 tap_x = std::min(
                        static_cast<u32>(std::max(static_cast<i32>(center[0]) + offset_x, 0)),
                        kHalfWidth - 1u);
                    const u32 tap_y = std::min(
                        static_cast<u32>(std::max(static_cast<i32>(center[1]) + offset_y, 0)),
                        kHalfHeight - 1u);
                    const renderer::SsrResolveTap tap = half_tap(tap_x, tap_y);
                    if (!(tap.confidence > 0.1f)) {
                        continue;
                    }
                    const f32 weight = tap_weight(x, y, tap_x, tap_y);
                    if (weight < 1.0e-3f) {
                        has_rejected_tap = true;
                        rejected_full_x = x;
                        rejected_full_y = y;
                        rejected_tap_x = tap_x;
                        rejected_tap_y = tap_y;
                        rejected_weight = weight;
                        rejected_confidence = tap.confidence;
                        break;
                    }
                }
            }
        }
    }
    REQUIRE(has_rejected_tap);
    const usize rejected_index =
        (static_cast<usize>(rejected_full_y) * kFullWidth + rejected_full_x) * 4u;
    CHECK(from_half(full.texels[rejected_index + 1u]) < 1.0e-3f);
    std::printf("    resolve witnesses: mixed full=(%u,%u) center half=(%u,%u) miss taps=%u "
                "rgb=(%.4f,%.4f,%.4f) a=%.4f; all-miss full=(%u,%u) center half=(%u,%u); "
                "depth-rejected full=(%u,%u) tap half=(%u,%u) conf=%.4f weight=%.3e\n",
                mixed_full_x, mixed_full_y, mixed_center_x, mixed_center_y, mixed_miss_count,
                mixed_color.x, mixed_color.y, mixed_color.z, mixed_confidence, miss_full_x,
                miss_full_y, miss_center_x, miss_center_y, rejected_full_x, rejected_full_y,
                rejected_tap_x, rejected_tap_y, rejected_confidence, rejected_weight);

    // (5) Odd-extent mapping itself: tap (6,4) clamps to (12,8), not to a UV-scaled (11,7).
    const std::array<u32, 2> last_tap =
        renderer::ssr_resolve_tap_pixel(6u, 4u, kFullWidth, kFullHeight);
    CHECK(last_tap[0] == 12u);
    CHECK(last_tap[1] == 8u);
}

// ---------------------------------------------------------------------------------------------
// Odd-extent Hi-Z frame-slot readback
// ---------------------------------------------------------------------------------------------
//
// 127x97 depth exercises the odd last row/column in the GPU traversal (half mip 0 is 64x49), the
// per-frame `SsrHzbInput::frame_buffer` resolver and the fail-closed `frame_ready` gate. Two
// different pyramids are resolved on consecutive frames; the reflection readbacks must differ,
// which can only happen if record_trace() consumed the frame's slot. The gated frame with
// frame_ready=false must be byte-identical to a pass with no pyramid bound.

TEST_CASE(screen_space_ssr_odd_extent_hiz_frame_slot_readback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_odd_extent_hiz_frame_slot_readback");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf(
            "    SKIP screen_space_ssr_odd_extent_hiz_frame_slot_readback: no compute/storage "
            "images\n");
        return;
    }

    constexpr u32 kFullWidth = 127;
    constexpr u32 kFullHeight = 97;
    constexpr u32 kFullPixels = kFullWidth * kFullHeight;

    renderer::ScreenSpaceView view;
    view.view = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = Mat4::perspective_rh_zo(radians(60.0f),
                                              static_cast<f32>(kFullWidth) /
                                                  static_cast<f32>(kFullHeight),
                                              0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = kFullWidth;
    view.height = kFullHeight;

    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    std::vector<f32> depth_data(kFullPixels, 1.0f);
    for (u32 y = 0; y < kFullHeight; ++y) {
        for (u32 x = 0; x < kFullWidth / 2u; ++x) {
            depth_data[static_cast<usize>(y) * kFullWidth + x] = plane_depth;
        }
    }
    // Slot A is built from the current depth; slot B from a much nearer plane, so the traversal
    // classifies cells differently. Resolving A on frame 0 and B on frame 1 makes the slot choice
    // observable in the reflected image.
    const TestSsrHzb hzb_a = build_ssr_hzb(kFullWidth, kFullHeight, depth_data, true);
    std::vector<f32> near_depth(kFullPixels, depth_at_view_z(view.projection, -3.0f));
    const TestSsrHzb hzb_b = build_ssr_hzb(kFullWidth, kFullHeight, near_depth, true);
    REQUIRE(hzb_a.layout.valid());
    REQUIRE(hzb_b.layout.valid());
    CHECK(hzb_a.layout.mip0_width == 64u);
    CHECK(hzb_a.layout.mip0_height == 49u);
    CHECK(hzb_b.layout.mip0_width == 64u);
    CHECK(hzb_b.layout.mip0_height == 49u);

    const Vec3 world_normal = normalize(Vec3{0.8660254f, 0.0f, 0.5f});
    std::vector<u16> normal_data(static_cast<usize>(kFullPixels) * 4u);
    std::vector<u16> scene_data(static_cast<usize>(kFullPixels) * 4u);
    std::vector<u8> material_data(static_cast<usize>(kFullPixels) * 4u);
    for (u32 index = 0; index < kFullPixels; ++index) {
        normal_data[index * 4u + 0u] = to_half(world_normal.x);
        normal_data[index * 4u + 1u] = to_half(world_normal.y);
        normal_data[index * 4u + 2u] = to_half(world_normal.z);
        normal_data[index * 4u + 3u] = to_half(1.0f);
        scene_data[index * 4u + 0u] = to_half(0.5f);
        scene_data[index * 4u + 1u] = to_half(0.25f);
        scene_data[index * 4u + 2u] = to_half(0.125f);
        scene_data[index * 4u + 3u] = to_half(1.0f);
        material_data[index * 4u + 0u] = 25u;
        material_data[index * 4u + 1u] = 0u;
        material_data[index * 4u + 2u] = 255u;
        material_data[index * 4u + 3u] = 0u;
    }

    const rhi::TextureUsage sampled_upload =
        rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    auto depth = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::R32Float, sampled_upload,
                                      "ssr_odd_hiz_depth");
    auto normals = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                        rhi::TextureFormat::Rgba16Float, sampled_upload,
                                        "ssr_odd_hiz_normals");
    auto scene = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                      rhi::TextureFormat::Rgba16Float, sampled_upload,
                                      "ssr_odd_hiz_scene");
    auto material = make_ssr_gpu_texture(device, kFullWidth, kFullHeight,
                                         rhi::TextureFormat::Rgba8Unorm, sampled_upload,
                                         "ssr_odd_hiz_material");
    REQUIRE(depth != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(scene != nullptr);
    REQUIRE(material != nullptr);
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*scene, scene_data.data(), scene_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));

    auto hzb_buffer_a = upload_ssr_hzb(device, hzb_a);
    auto hzb_buffer_b = upload_ssr_hzb(device, hzb_b);
    REQUIRE(hzb_buffer_a != nullptr);
    REQUIRE(hzb_buffer_b != nullptr);

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.max_roughness = 0.70f;
    settings.material_roughness = 0.10f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;
    settings.hiz_enabled = true;
    settings.hiz_start_level = 3;
    settings.hiz_max_cells = renderer::kSsrHzbMaxCells;
    settings.temporal.enabled = false;

    bool build_ready = true;
    std::vector<u64> resolved_frames;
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
    gated_inputs.material = gated_graph.import_texture(*material);
    gated_inputs.hzb.buffer = hzb_buffer_a.get();
    gated_inputs.hzb.layout = hzb_a.layout;
    gated_inputs.hzb.frame_buffer = [&](u64 frame_index) {
        resolved_frames.push_back(frame_index);
        return (frame_index % 2u) == 0u ? hzb_buffer_a.get() : hzb_buffer_b.get();
    };
    gated_inputs.hzb.frame_ready = [&build_ready](u64) { return build_ready; };
    const renderer::TextureHandle gated_reflection =
        gated_pass.add_to_graph(gated_graph, gated_inputs, view, settings);
    REQUIRE(gated_reflection != renderer::FrameGraph::kInvalid);
    gated_graph.add_side_effect(gated_reflection);
    gated_graph.compile();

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
    linear_inputs.material = linear_graph.import_texture(*material);
    const renderer::TextureHandle linear_reflection =
        linear_pass.add_to_graph(linear_graph, linear_inputs, view, settings);
    REQUIRE(linear_reflection != renderer::FrameGraph::kInvalid);
    linear_graph.add_side_effect(linear_reflection);
    linear_graph.compile();

    SsrGpuReadback slot_a = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
    SsrGpuReadback slot_b = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
    SsrGpuReadback gated_linear = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
    SsrGpuReadback linear_reference = create_ssr_gpu_readback(device, kFullWidth, kFullHeight);
    REQUIRE(slot_a.staging != nullptr);
    REQUIRE(slot_b.staging != nullptr);
    REQUIRE(gated_linear.staging != nullptr);
    REQUIRE(linear_reference.staging != nullptr);

    const auto run_gated = [&](SsrGpuReadback& target) {
        gated_pass.set_view(view);
        REQUIRE(device.begin_frame());
        gated_graph.set_backbuffer(device.backbuffer());
        gated_graph.execute(device.command_list());
        device.end_frame();
        device.wait_idle();
        REQUIRE(read_ssr_gpu_textures(device,
                                      {{gated_graph.texture(gated_reflection), &target}}));
    };

    // Frame 0: slot A. Frame 1: slot B. Frame 2: build failed, must take the linear path. The
    // device frame index advances in end_frame(); submit_immediate() readbacks do not advance it.
    build_ready = true;
    run_gated(slot_a);
    const bool gate_a = gated_pass.last_trace_hzb_active();
    run_gated(slot_b);
    const bool gate_b = gated_pass.last_trace_hzb_active();
    build_ready = false;
    run_gated(gated_linear);
    const bool gate_c = gated_pass.last_trace_hzb_active();
    CHECK(gate_a);
    CHECK(gate_b);
    CHECK(!gate_c);
    REQUIRE(resolved_frames.size() == 3u);
    CHECK(resolved_frames[0] == 0u);
    CHECK(resolved_frames[1] == 1u);
    CHECK(resolved_frames[2] == 2u);

    linear_pass.set_view(view);
    REQUIRE(device.begin_frame());
    linear_graph.set_backbuffer(device.backbuffer());
    linear_graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();
    REQUIRE(read_ssr_gpu_textures(
        device, {{linear_graph.texture(linear_reflection), &linear_reference}}));

    const auto max_ulp_delta = [](const std::vector<u16>& left, const std::vector<u16>& right) {
        u32 maximum = 0;
        u32 differing = 0;
        for (usize index = 0; index < left.size(); ++index) {
            if (left[index] == right[index]) {
                continue;
            }
            ++differing;
            const i32 delta =
                std::abs(static_cast<i32>(left[index]) - static_cast<i32>(right[index]));
            maximum = std::max(maximum, static_cast<u32>(delta));
        }
        return std::pair<u32, u32>{maximum, differing};
    };
    const auto [a_vs_linear_ulp, a_vs_linear_count] =
        max_ulp_delta(slot_a.texels, linear_reference.texels);
    const auto [b_vs_a_ulp, b_vs_a_count] = max_ulp_delta(slot_b.texels, slot_a.texels);
    const auto [c_vs_linear_ulp, c_vs_linear_count] =
        max_ulp_delta(gated_linear.texels, linear_reference.texels);
    // The Hi-Z traversal must change at least one hit versus the uniform march.
    CHECK(a_vs_linear_count > 0u);
    // Resolving slot B rather than slot A must change the image: the frame's buffer is consumed.
    CHECK(b_vs_a_count > 0u);
    // frame_ready=false is the no-HZB reference, byte for byte (one half-float LSB of guard).
    CHECK(c_vs_linear_count == 0u);
    CHECK(c_vs_linear_ulp <= 1u);
    std::printf("    odd-extent Hi-Z readback: 127x97 over 64x49; A-vs-linear %u texel(s) max %u "
                "ULP; B-vs-A %u texel(s) max %u ULP; gate-off-vs-linear %u texel(s) max %u ULP\n",
                a_vs_linear_count, a_vs_linear_ulp, b_vs_a_count, b_vs_a_ulp, c_vs_linear_count,
                c_vs_linear_ulp);
}

// ---------------------------------------------------------------------------------------------
// Odd-extent temporal readback with a real moving camera, velocity field and a miss
// ---------------------------------------------------------------------------------------------
//
// The scene is still synthetic (an infinite z = -5 plane), not the courtyard sample: this harness
// has no scene renderer. It does use a real per-frame view matrix, an exact GBuffer velocity
// derived by reprojecting each world-space point through the previous view, and the production
// kRing accumulator. Five frames: 0..2 accumulate, 3 misses, 4 recovers.


