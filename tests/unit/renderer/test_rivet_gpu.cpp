// test_rivet_gpu.cpp - part of tests/unit/renderer/test_rivet.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_rivet_shared.h.

#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/RenderScale.h"
#include "whale/renderer/TaaCpu.h"
#include "rivet/Rivet.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::renderer::rivet;

#include "unit/renderer/test_rivet_shared.h"

TEST_CASE(rivet_upscale_gpu_matches_cpu_reconstruction) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rivet_upscale_gpu_matches_cpu_reconstruction");
        return;
    }
    whale::rhi::Device& device = gpu.device();

    constexpr u32 kInternalWidth = 8;
    constexpr u32 kInternalHeight = 6;

    const std::vector<u8> vertex = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment = read_effect_spirv("rivet_upscale.frag.spv");
    REQUIRE(!vertex.empty());
    REQUIRE(!fragment.empty());

    rhi::TextureDesc input_desc;
    input_desc.width = kInternalWidth;
    input_desc.height = kInternalHeight;
    input_desc.format = rhi::TextureFormat::Rgba16Float;
    input_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    input_desc.name = "rivet_parity_resolved";
    auto resolved = device.create_texture(input_desc);
    REQUIRE(resolved != nullptr);

    rhi::TextureDesc depth_desc;
    depth_desc.width = kInternalWidth;
    depth_desc.height = kInternalHeight;
    depth_desc.format = rhi::TextureFormat::R32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    depth_desc.name = "rivet_parity_depth";
    auto depth = device.create_texture(depth_desc);
    REQUIRE(depth != nullptr);

    std::vector<u16> color_data(static_cast<usize>(kInternalWidth) * kInternalHeight * 4u);
    std::vector<Vec3> cpu_resolved(static_cast<usize>(kInternalWidth) * kInternalHeight);
    for (u32 y = 0; y < kInternalHeight; ++y) {
        for (u32 x = 0; x < kInternalWidth; ++x) {
            const Vec3 texel = parity_texel(x, y);
            cpu_resolved[static_cast<usize>(y) * kInternalWidth + x] = texel;
            const usize offset = (static_cast<usize>(y) * kInternalWidth + x) * 4u;
            color_data[offset + 0] = to_half(texel.x);
            color_data[offset + 1] = to_half(texel.y);
            color_data[offset + 2] = to_half(texel.z);
            color_data[offset + 3] = to_half(1.0f);
        }
    }
    std::vector<f32> depth_data(static_cast<usize>(kInternalWidth) * kInternalHeight, 0.5f);
    REQUIRE(device.upload_texture(*resolved, color_data.data(), color_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    UpscaleParityParams params;
    params.control = Vec4(1.0f, 0.0f, 3.0f, 0.0f);
    params.lens = Vec4(0.1f, 200.0f, 0.577350269f, 0.0f);
    auto uniform = device.create_buffer(&params, sizeof(params), rhi::BufferUsage::Uniform);
    REQUIRE(uniform != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_uniform_buffer(0, *uniform, sizeof(params));
    set->write_combined_image_sampler(1, *resolved, *sampler);
    set->write_combined_image_sampler(2, *depth, *sampler);

    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex;
    pipeline_desc.fragment_spirv = fragment;
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.vertex_stride = 0;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba16Float;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.color_attachment_count = 1;
    auto pipeline = device.create_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    // 1x, 2x, 3x and 4x. With an 8x6 internal target the output sizes are 8x6, 16x12, 24x18
    // and 32x24; the edges exercise the clamped tap path at every factor.
    for (const f32 upscale : {1.0f, 2.0f, 3.0f, 4.0f}) {
        const u32 output_width = static_cast<u32>(kInternalWidth) * static_cast<u32>(upscale);
        const u32 output_height = static_cast<u32>(kInternalHeight) * static_cast<u32>(upscale);

        rhi::TextureDesc output_desc;
        output_desc.width = output_width;
        output_desc.height = output_height;
        output_desc.format = rhi::TextureFormat::Rgba16Float;
        output_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        output_desc.name = "rivet_parity_output";
        auto output = device.create_texture(output_desc);
        REQUIRE(output != nullptr);

        const u64 output_bytes = static_cast<u64>(output_width) * output_height * 4u * sizeof(u16);
        auto staging = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
        REQUIRE(staging != nullptr);

        params.extents =
            Vec4(static_cast<f32>(output_width), static_cast<f32>(output_height),
                 static_cast<f32>(kInternalWidth), static_cast<f32>(kInternalHeight));
        params.control.x = upscale;

        for (const u32 mode : {0u, 1u, 2u}) {
            params.control.w = static_cast<f32>(mode);
            uniform->write(&params, sizeof(params));
            const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
                commands.transition(*output, rhi::TextureLayout::ColorAttachment);
                commands.begin_rendering(*output, nullptr, false, {0.0f, 0.0f, 0.0f, 1.0f},
                                         false);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(output_width),
                                      static_cast<f32>(output_height));
                commands.set_scissor(0, 0, output_width, output_height);
                commands.bind_pipeline(*pipeline);
                commands.bind_descriptor_set(0, *set);
                commands.draw(3);
                commands.end_rendering();
                commands.transition(*output, rhi::TextureLayout::TransferSrc);
                commands.copy_texture_to_buffer(*output, *staging);
            });
            REQUIRE(submitted);

            std::vector<u16> captured(static_cast<usize>(output_width) * output_height * 4u);
            REQUIRE(staging->read(captured.data(), output_bytes));

            const u32 radius = lanczos_lite_radius(upscale);
            const u32 side = radius * 2u + 1u;
            f32 max_error = 0.0f;
            for (u32 y = 0; y < output_height; ++y) {
                for (u32 x = 0; x < output_width; ++x) {
                    const Vec2 input_pos{(static_cast<f32>(x) + 0.5f) / upscale,
                                         (static_cast<f32>(y) + 0.5f) / upscale};
                    const i32 base_x = static_cast<i32>(std::floor(input_pos.x - 0.5f));
                    const i32 base_y = static_cast<i32>(std::floor(input_pos.y - 0.5f));
                    const Vec2 fraction{input_pos.x - (static_cast<f32>(base_x) + 0.5f),
                                        input_pos.y - (static_cast<f32>(base_y) + 0.5f)};
                    const auto sample_at = [&](i32 sx, i32 sy) {
                        const u32 cx =
                            static_cast<u32>(std::clamp<i32>(sx, 0, kInternalWidth - 1));
                        const u32 cy =
                            static_cast<u32>(std::clamp<i32>(sy, 0, kInternalHeight - 1));
                        return cpu_resolved[static_cast<usize>(cy) * kInternalWidth + cx];
                    };
                    Vec3 expected{};
                    if (mode == 0u) {
                        std::array<Vec3, 4> taps{};
                        for (u32 ty = 0; ty < 2u; ++ty) {
                            for (u32 tx = 0; tx < 2u; ++tx) {
                                taps[ty * 2u + tx] =
                                    sample_at(base_x + static_cast<i32>(tx),
                                              base_y + static_cast<i32>(ty));
                            }
                        }
                        expected = reconstruct_bilinear(taps, fraction);
                    } else if (mode == 1u) {
                        std::vector<Vec3> taps(static_cast<usize>(side) * side);
                        std::vector<Vec2> deltas(static_cast<usize>(side) * side);
                        for (u32 ty = 0; ty < side; ++ty) {
                            for (u32 tx = 0; tx < side; ++tx) {
                                const i32 offset_x = static_cast<i32>(tx) -
                                                     static_cast<i32>(radius);
                                const i32 offset_y = static_cast<i32>(ty) -
                                                     static_cast<i32>(radius);
                                const i32 sx = base_x + offset_x;
                                const i32 sy = base_y + offset_y;
                                const u32 cx =
                                    static_cast<u32>(std::clamp<i32>(sx, 0, kInternalWidth - 1));
                                const u32 cy =
                                    static_cast<u32>(std::clamp<i32>(sy, 0, kInternalHeight - 1));
                                const usize index = static_cast<usize>(ty) * side + tx;
                                taps[index] =
                                    cpu_resolved[static_cast<usize>(cy) * kInternalWidth + cx];
                                // The shader derives the kernel delta from the clamped tap
                                // centre, not from the unclamped offset.
                                deltas[index] =
                                    Vec2{static_cast<f32>(cx) + 0.5f - input_pos.x,
                                         static_cast<f32>(cy) + 0.5f - input_pos.y};
                            }
                        }
                        expected = reconstruct_lanczos_lite(taps, deltas, 1.0f / upscale);
                    } else {
                        std::array<Vec3, 16> taps{};
                        for (u32 ty = 0; ty < 4u; ++ty) {
                            for (u32 tx = 0; tx < 4u; ++tx) {
                                taps[ty * 4u + tx] =
                                    sample_at(base_x + static_cast<i32>(tx) - 1,
                                              base_y + static_cast<i32>(ty) - 1);
                            }
                        }
                        expected = reconstruct_catmull_rom(taps, fraction);
                    }
                    const usize offset = (static_cast<usize>(y) * output_width + x) * 4u;
                    const Vec3 actual{from_half(captured[offset + 0]),
                                      from_half(captured[offset + 1]),
                                      from_half(captured[offset + 2])};
                    max_error = std::max(max_error, std::abs(actual.x - expected.x));
                    max_error = std::max(max_error, std::abs(actual.y - expected.y));
                    max_error = std::max(max_error, std::abs(actual.z - expected.z));
                }
            }
            std::printf("    upscale parity %.0fx mode %u (%ux%u, %u taps): max error %.6f\n",
                        upscale, mode, output_width, output_height,
                        mode == 1u ? side * side : (mode == 0u ? 4u : 16u), max_error);
            CHECK(max_error <= 0.003f);
        }
    }

    // Depth-attenuation parity at 2x. The left half of the internal target is near and the
    // right half is far; Lanczos taps across the step must be attenuated exactly like the
    // shader. The expected value uses the same optional per-tap similarity multipliers and the
    // aligned linearize_depth() oracle, so this also pins the CPU/GPU epsilon contract.
    std::vector<f32> varied_depth(static_cast<usize>(kInternalWidth) * kInternalHeight, 0.5f);
    for (u32 y = 0; y < kInternalHeight; ++y) {
        for (u32 x = 0; x < kInternalWidth; ++x) {
            varied_depth[static_cast<usize>(y) * kInternalWidth + x] = x >= 4u ? 0.9f : 0.5f;
        }
    }
    REQUIRE(device.upload_texture(*depth, varied_depth.data(),
                                  varied_depth.size() * sizeof(f32)));

    constexpr u32 kDepthOutputWidth = 16;
    constexpr u32 kDepthOutputHeight = 12;
    rhi::TextureDesc depth_output_desc;
    depth_output_desc.width = kDepthOutputWidth;
    depth_output_desc.height = kDepthOutputHeight;
    depth_output_desc.format = rhi::TextureFormat::Rgba16Float;
    depth_output_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
    depth_output_desc.name = "rivet_parity_depth_output";
    auto depth_output = device.create_texture(depth_output_desc);
    REQUIRE(depth_output != nullptr);
    const u64 depth_output_bytes =
        static_cast<u64>(kDepthOutputWidth) * kDepthOutputHeight * 4u * sizeof(u16);
    auto depth_staging =
        device.create_buffer(nullptr, depth_output_bytes, rhi::BufferUsage::Staging);
    REQUIRE(depth_staging != nullptr);

    params.extents = Vec4(static_cast<f32>(kDepthOutputWidth),
                          static_cast<f32>(kDepthOutputHeight),
                          static_cast<f32>(kInternalWidth),
                          static_cast<f32>(kInternalHeight));
    params.control = Vec4(2.0f, 0.0f, 3.0f, 1.0f);
    uniform->write(&params, sizeof(params));
    const bool depth_submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*depth_output, rhi::TextureLayout::ColorAttachment);
        commands.begin_rendering(*depth_output, nullptr, false, {0.0f, 0.0f, 0.0f, 1.0f}, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kDepthOutputWidth),
                              static_cast<f32>(kDepthOutputHeight));
        commands.set_scissor(0, 0, kDepthOutputWidth, kDepthOutputHeight);
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, *set);
        commands.draw(3);
        commands.end_rendering();
        commands.transition(*depth_output, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*depth_output, *depth_staging);
    });
    REQUIRE(depth_submitted);
    std::vector<u16> depth_captured(static_cast<usize>(kDepthOutputWidth) *
                                    kDepthOutputHeight * 4u);
    REQUIRE(depth_staging->read(depth_captured.data(), depth_output_bytes));

    constexpr f32 kNear = 0.1f;
    constexpr f32 kFar = 200.0f;
    constexpr f32 kTanHalfFovY = 0.577350269f;
    f32 depth_max_error = 0.0f;
    for (u32 y = 0; y < kDepthOutputHeight; ++y) {
        for (u32 x = 0; x < kDepthOutputWidth; ++x) {
            const Vec2 input_pos{(static_cast<f32>(x) + 0.5f) * 0.5f,
                                 (static_cast<f32>(y) + 0.5f) * 0.5f};
            const i32 base_x = static_cast<i32>(std::floor(input_pos.x - 0.5f));
            const i32 base_y = static_cast<i32>(std::floor(input_pos.y - 0.5f));
            const i32 center_x = std::clamp(
                static_cast<i32>(std::floor(input_pos.x + 0.5f)), 0,
                static_cast<i32>(kInternalWidth) - 1);
            const i32 center_y = std::clamp(
                static_cast<i32>(std::floor(input_pos.y + 0.5f)), 0,
                static_cast<i32>(kInternalHeight) - 1);
            const f32 center_depth = linearize_depth(
                varied_depth[static_cast<usize>(center_y) * kInternalWidth + center_x],
                kNear, kFar);
            const f32 pixel_world =
                2.0f * std::max(kTanHalfFovY, 1.0e-5f) * std::max(center_depth, 0.0f) /
                static_cast<f32>(kInternalHeight);
            const f32 depth_epsilon = pixel_world * 3.0f * 2.0f;

            const u32 radius = lanczos_lite_radius(2.0f);
            const u32 side = radius * 2u + 1u;
            std::vector<Vec3> taps(static_cast<usize>(side) * side);
            std::vector<Vec2> deltas(static_cast<usize>(side) * side);
            std::vector<f32> similarity(static_cast<usize>(side) * side);
            for (u32 ty = 0; ty < side; ++ty) {
                for (u32 tx = 0; tx < side; ++tx) {
                    const i32 sx = base_x + static_cast<i32>(tx) - static_cast<i32>(radius);
                    const i32 sy = base_y + static_cast<i32>(ty) - static_cast<i32>(radius);
                    const u32 cx = static_cast<u32>(
                        std::clamp<i32>(sx, 0, static_cast<i32>(kInternalWidth) - 1));
                    const u32 cy = static_cast<u32>(
                        std::clamp<i32>(sy, 0, static_cast<i32>(kInternalHeight) - 1));
                    const usize index = static_cast<usize>(ty) * side + tx;
                    taps[index] = cpu_resolved[static_cast<usize>(cy) * kInternalWidth + cx];
                    deltas[index] = Vec2{static_cast<f32>(cx) + 0.5f - input_pos.x,
                                         static_cast<f32>(cy) + 0.5f - input_pos.y};
                    const f32 tap_depth = linearize_depth(
                        varied_depth[static_cast<usize>(cy) * kInternalWidth + cx], kNear,
                        kFar);
                    similarity[index] = reconstruction_depth_similarity(
                        tap_depth, center_depth, depth_epsilon);
                }
            }
            const Vec3 expected =
                reconstruct_lanczos_lite(taps, deltas, 0.5f, similarity);
            const usize offset = (static_cast<usize>(y) * kDepthOutputWidth + x) * 4u;
            const Vec3 actual{from_half(depth_captured[offset + 0]),
                              from_half(depth_captured[offset + 1]),
                              from_half(depth_captured[offset + 2])};
            depth_max_error = std::max(depth_max_error, std::abs(actual.x - expected.x));
            depth_max_error = std::max(depth_max_error, std::abs(actual.y - expected.y));
            depth_max_error = std::max(depth_max_error, std::abs(actual.z - expected.z));
        }
    }
    std::printf("    upscale depth attenuation 2x mode 1: max error %.6f\n", depth_max_error);
    CHECK(depth_max_error <= 0.003f);
}

// --- GPU/CPU resolve parity: velocity fallback and COP rules ----------------------------------

TEST_CASE(rivet_resolve_gpu_matches_cpu_spatial_and_cop_rules) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rivet_resolve_gpu_matches_cpu_spatial_and_cop_rules");
        return;
    }
    whale::rhi::Device& device = gpu.device();

    constexpr u32 kSize = 3;
    constexpr usize kPixels = kSize * kSize;
    constexpr usize kCenter = 1u * kSize + 1u;

    const std::vector<u8> vertex = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment = read_effect_spirv("rivet_resolve.frag.spv");
    REQUIRE(!vertex.empty());
    REQUIRE(!fragment.empty());

    const auto make_sampled = [&](rhi::TextureFormat format, const char* name,
                                  bool transfer_dst) {
        rhi::TextureDesc desc;
        desc.width = kSize;
        desc.height = kSize;
        desc.format = format;
        desc.usage = rhi::TextureUsage::Sampled;
        if (transfer_dst) {
            desc.usage = desc.usage | rhi::TextureUsage::TransferDst;
        }
        desc.name = name;
        return device.create_texture(desc);
    };

    auto current_color = make_sampled(rhi::TextureFormat::Rgba16Float, "rivet_resolve_current",
                                      true);
    auto velocity = make_sampled(rhi::TextureFormat::Rg16Float, "rivet_resolve_velocity", true);
    auto depth = make_sampled(rhi::TextureFormat::R32Float, "rivet_resolve_depth", true);
    auto history_color = make_sampled(rhi::TextureFormat::Rgba16Float,
                                      "rivet_resolve_history_color", true);
    auto history_depth = make_sampled(rhi::TextureFormat::R32Float,
                                      "rivet_resolve_history_depth", true);
    auto history_normal = make_sampled(rhi::TextureFormat::Rgba16Float,
                                       "rivet_resolve_history_normal", true);
    auto current_normal = make_sampled(rhi::TextureFormat::Rgba16Float,
                                       "rivet_resolve_current_normal", true);
    REQUIRE(current_color != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(depth != nullptr);
    REQUIRE(history_color != nullptr);
    REQUIRE(history_depth != nullptr);
    REQUIRE(history_normal != nullptr);
    REQUIRE(current_normal != nullptr);

    const auto upload_rgba = [&](rhi::Texture& texture, const std::array<Vec3, kPixels>& colors) {
        std::vector<u16> data(kPixels * 4u);
        for (usize index = 0; index < kPixels; ++index) {
            data[index * 4u + 0u] = to_half(colors[index].x);
            data[index * 4u + 1u] = to_half(colors[index].y);
            data[index * 4u + 2u] = to_half(colors[index].z);
            data[index * 4u + 3u] = to_half(1.0f);
        }
        CHECK(device.upload_texture(texture, data.data(), data.size() * sizeof(u16)));
    };
    const auto upload_rg16 = [&](rhi::Texture& texture,
                                 const std::array<Vec2, kPixels>& values) {
        std::vector<u16> data(kPixels * 2u);
        for (usize index = 0; index < kPixels; ++index) {
            data[index * 2u + 0u] = to_half(values[index].x);
            data[index * 2u + 1u] = to_half(values[index].y);
        }
        CHECK(device.upload_texture(texture, data.data(), data.size() * sizeof(u16)));
    };
    const auto upload_r32 = [&](rhi::Texture& texture,
                                const std::array<f32, kPixels>& values) {
        CHECK(device.upload_texture(texture, values.data(), values.size() * sizeof(f32)));
    };

    // Spatial-fallback pattern: neighbours 0.375 and centre 0.5. The 25% relative luma
    // difference is exactly at the threshold (accepted), so the 1-2-1 / 2-4-2 / 1-2-1
    // estimate is (12 * 0.375 + 4 * 0.5) / 16 = 0.40625, distinct from the current 0.5.
    std::array<Vec3, kPixels> pattern{};
    pattern.fill(Vec3{0.375f});
    pattern[kCenter] = Vec3{0.5f};
    std::array<Vec3, kPixels> flat_half{};
    flat_half.fill(Vec3{0.5f});
    std::array<Vec3, kPixels> history_fill{};
    history_fill.fill(Vec3{0.1f});
    std::array<Vec3, kPixels> normal{};
    normal.fill(Vec3{0.0f, 0.0f, 1.0f});
    std::array<Vec2, kPixels> zero_velocity{};
    zero_velocity.fill(Vec2{});
    std::array<Vec2, kPixels> rejected_velocity{};
    rejected_velocity.fill(Vec2{});
    rejected_velocity[kCenter] = Vec2{1.0f, 0.0f}; // > 0.25 screen/frame, validation rejects it
    std::array<f32, kPixels> depth_half{};
    depth_half.fill(0.5f);
    std::array<f32, kPixels> depth_one_metre{};
    depth_one_metre.fill(0.90045f); // linearizes to ~1.0 m with near 0.1 / far 200
    std::array<f32, kPixels> no_history_depth{};
    no_history_depth.fill(0.0f);

    upload_rgba(*current_color, pattern);
    upload_rgba(*history_color, history_fill);
    upload_rgba(*history_normal, normal);
    upload_rgba(*current_normal, normal);
    upload_rg16(*velocity, zero_velocity);
    upload_r32(*depth, depth_half);
    upload_r32(*history_depth, no_history_depth);

    std::array<std::unique_ptr<rhi::Texture>, 4> targets;
    const std::array<rhi::TextureFormat, 4> target_formats = {
        rhi::TextureFormat::Rgba16Float, rhi::TextureFormat::R32Float,
        rhi::TextureFormat::Rgba16Float, rhi::TextureFormat::Rgba16Float};
    for (u32 index = 0; index < targets.size(); ++index) {
        rhi::TextureDesc desc;
        desc.width = kSize;
        desc.height = kSize;
        desc.format = target_formats[index];
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        desc.name = "rivet_resolve_parity_target";
        targets[index] = device.create_texture(desc);
        REQUIRE(targets[index] != nullptr);
    }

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
    REQUIRE(point_sampler != nullptr);
    REQUIRE(linear_sampler != nullptr);

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {7, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    ResolveParityParams params;
    params.viewport = Vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                           static_cast<f32>(kSize), static_cast<f32>(kSize));
    params.lens = Vec4(0.1f, 200.0f, 0.577350269f, 0.0f);
    params.inverse_view_projection = Mat4::identity();
    params.previous_view_projection = Mat4::identity();
    params.control = Vec4(0.0f, 0.0f, 1.0f, 0.45f);
    params.rejection = Vec4(3.0f, 0.0f, 0.0f, 1.0f);
    params.quality = Vec4(2.0f, 1.0f, 0.25f, 1.0f); // clamp disabled, validate velocity
    params.closest = Vec4(0.0f, 1.0f, 0.9f, 1.5f);
    params.ladder = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    auto uniform = device.create_buffer(&params, sizeof(params), rhi::BufferUsage::Uniform);
    REQUIRE(uniform != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_uniform_buffer(0, *uniform, sizeof(params));
    set->write_combined_image_sampler(1, *current_color, *point_sampler);
    set->write_combined_image_sampler(2, *velocity, *point_sampler);
    set->write_combined_image_sampler(3, *depth, *point_sampler);
    set->write_combined_image_sampler(4, *history_color, *linear_sampler);
    set->write_combined_image_sampler(5, *history_depth, *point_sampler);
    set->write_combined_image_sampler(6, *history_normal, *point_sampler);
    set->write_combined_image_sampler(7, *current_normal, *point_sampler);

    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex;
    pipeline_desc.fragment_spirv = fragment;
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.vertex_stride = 0;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = target_formats[0];
    pipeline_desc.color_format1 = target_formats[1];
    pipeline_desc.color_format2 = target_formats[2];
    pipeline_desc.color_format3 = target_formats[3];
    pipeline_desc.depth_attachment = false;
    pipeline_desc.color_attachment_count = 4;
    auto pipeline = device.create_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u64 readback_bytes = static_cast<u64>(kPixels) * 4u * sizeof(u16);
    auto staging = device.create_buffer(nullptr, readback_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const auto render_center = [&](const ResolveParityParams& values) -> f32 {
        uniform->write(&values, sizeof(values));
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            for (auto& target : targets) {
                commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            }
            rhi::Texture* colors[4] = {targets[0].get(), targets[1].get(), targets[2].get(),
                                       targets[3].get()};
            commands.begin_rendering_mrt(std::span<rhi::Texture* const>(colors, 4), nullptr,
                                         false, {0.0f, 0.0f, 0.0f, 1.0f}, false);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kSize), static_cast<f32>(kSize));
            commands.set_scissor(0, 0, kSize, kSize);
            commands.bind_pipeline(*pipeline);
            commands.bind_descriptor_set(0, *set);
            commands.draw(3);
            commands.end_rendering();
            commands.transition(*targets[0], rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*targets[0], *staging);
        });
        CHECK(submitted);
        std::vector<u16> captured(kPixels * 4u);
        CHECK(staging->read(captured.data(), readback_bytes));
        return from_half(captured[kCenter * 4u]);
    };

    // 1) Rejected velocity with the spatial fallback enabled. on_screen_reproj is true (the
    // identity reprojection lands on screen), so the shader must return the 3x3 estimate, not
    // the current centre. This is the GPU/CPU assertion for `use_spatial`.
    ResolveParityParams velocity_case = params;
    velocity_case.rejection.w = 1.0f;
    upload_rg16(*velocity, rejected_velocity);
    const f32 velocity_fallback = render_center(velocity_case);
    CHECK_NEAR(velocity_fallback, 0.40625f, 1.0e-4f);

    ResolveInputs velocity_inputs;
    velocity_inputs.current = Vec3{0.5f};
    velocity_inputs.history = Vec3{0.1f};
    velocity_inputs.history_blurred = velocity_inputs.history;
    velocity_inputs.history_sample_count = 12.0f;
    velocity_inputs.box = box_of(0.5f, 0.5f);
    velocity_inputs.spatial_fallback = Vec3{0.40625f};
    velocity_inputs.spatial_fallback_valid = true;
    velocity_inputs.velocity_rejected = true;
    CHECK_NEAR(resolve_pixel(velocity_inputs).color.x, velocity_fallback, 1.0e-4f);

    // 2) Same rejected velocity with the fallback off: the shader reverts to the current sample.
    velocity_case.rejection.w = 0.0f;
    const f32 velocity_current = render_center(velocity_case);
    CHECK_NEAR(velocity_current, 0.5f, 1.0e-4f);

    // 3) COP enabled with no previous candidate and a non-sky current pixel: `cop_missing`
    // forces a disocclusion, and the enabled fallback supplies the same 3x3 estimate.
    upload_rg16(*velocity, zero_velocity);
    ResolveParityParams missing_case = params;
    missing_case.rejection.w = 1.0f;
    missing_case.closest.x = 1.0f;
    const f32 cop_missing = render_center(missing_case);
    CHECK_NEAR(cop_missing, 0.40625f, 1.0e-4f);

    // 4) Dilated COP candidate: depth 1 m at a neighbour wins over the 5 m centre. The shader
    // skips rectification and the variance clamp, so the 0.75 history (alpha 1/16) blends to
    // 0.734375 instead of being clamped to the flat 0.5 neighbourhood. 0.75, 0.5 and 1/16 are
    // exact in binary16, so this is a rounding-free GPU/CPU comparison.
    upload_rgba(*current_color, flat_half);
    upload_r32(*depth, depth_one_metre);
    std::array<f32, kPixels> history_depth_neighbour{};
    history_depth_neighbour.fill(1.0e-6f);
    history_depth_neighbour[kCenter] = 5.0f;
    history_depth_neighbour[1u * kSize + 2u] = 1.0f;
    upload_r32(*history_depth, history_depth_neighbour);
    std::array<Vec3, kPixels> history_neighbour{};
    history_neighbour.fill(Vec3{0.1f});
    history_neighbour[1u * kSize + 2u] = Vec3{0.75f};
    upload_rgba(*history_color, history_neighbour);
    ResolveParityParams dilated_case = params;
    dilated_case.control.w = 1.0f;       // luma rejection off
    dilated_case.rejection.y = 0.0f;     // rectification off
    dilated_case.rejection.w = 0.0f;     // spatial fallback off
    dilated_case.quality.x = 0.0f;       // legacy RGB clamp (would clamp 0.9 to 0.5)
    dilated_case.closest.x = 1.0f;
    const f32 dilated = render_center(dilated_case);
    CHECK_NEAR(dilated, 0.734375f, 1.0e-5f);

    ResolveInputs dilated_inputs;
    dilated_inputs.current = Vec3{0.5f};
    dilated_inputs.history = Vec3{0.75f};
    dilated_inputs.history_blurred = Vec3{0.1f};
    dilated_inputs.history_sample_count = 16.0f;
    dilated_inputs.box = box_of(0.5f, 0.0f);
    dilated_inputs.rectification = 0.30f;
    dilated_inputs.luma_rejection = 1.0f;
    dilated_inputs.cop_dilated = true;
    CHECK_NEAR(resolve_pixel(dilated_inputs).color.x, dilated, 1.0e-4f);
}

// --- Render scale ----------------------------------------------------------------------------

