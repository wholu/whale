// test_strata_sw_gpu_parity_c.cpp - part of the Strata software-raster GPU test suite, split out of
// tests/unit/renderer/test_strata_sw_gpu.cpp by the module-layout split lane.
//
// The cases moved verbatim; the include block is the original file's, so the
// helpers in unit/renderer/test_strata_sw_shared.h stay shared exactly as
// before. Behavior is unchanged.

#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/PbrMath.h"
#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "unit/renderer/test_strata_sw_shared.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

TEST_CASE(strata_sw_gpu_mixed_scene_compact_skin_table_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_mixed_scene_compact_skin_table_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_mixed_scene_compact_skin_table: unsupported\n");
        return;
    }

    constexpr u32 width = 64u;
    constexpr u32 height = 48u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    StrataSwSkinPalette current = StrataSwSkinPalette::identity();
    current.bone_count = 1u;
    current.bones[0] = Mat4::translation({0.03f, 0.0f, 0.0f});
    StrataSwSkinPalette previous = StrataSwSkinPalette::identity();
    previous.bone_count = 1u;
    previous.bones[0] = Mat4::translation({-0.02f, 0.0f, 0.0f});
    const std::array<StrataSwSkinPalette, 2> palettes = {current, previous};
    REQUIRE(pass.set_skin_palettes(palettes));

    std::array<StrataSwTriangle, 4> mixed = {
        screen_triangle_px(2.0f, 2.0f, 14.0f, 2.0f, 2.0f, 20.0f, width, height, 0.25f, 0u),
        screen_triangle_px(6.0f, 24.0f, 58.0f, 24.0f, 8.0f, 44.0f, width, height, 0.5f, 1u),
        screen_triangle_px(18.0f, 2.0f, 30.0f, 2.0f, 18.0f, 20.0f, width, height, 0.3f, 2u),
        screen_triangle_px(34.0f, 2.0f, 46.0f, 2.0f, 34.0f, 20.0f, width, height, 0.35f, 3u)};
    StrataSwTriangle& positional = mixed[1];
    positional.flags = kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset |
                       kStrataSwTrianglePreviousPosition;
    positional.skin_palette = 0u;
    positional.prev_skin_palette = 1u;
    positional.wpo_offset = {0.02f, 0.0f, 0.0f};
    positional.wpo_prev_offset = {-0.02f, 0.0f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        positional.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
        positional.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
        positional.prev_position[corner] =
            positional.position[corner] + Vec3{0.04f, -0.03f, 0.02f};
    }
    for (StrataSwTriangle& triangle : mixed) {
        triangle.material_id = 0u;
        triangle.uv[0] = {0.0f, 0.0f};
        triangle.uv[1] = {1.0f, 0.0f};
        triangle.uv[2] = {0.0f, 1.0f};
    }
    std::array<StrataSwTriangle, 4> static_scene = mixed;
    static_scene[1].flags = 0u;

    StrataSwMaterial material;
    material.base_color = {0.45f, 0.30f, 0.20f, 1.0f};
    material.params = {0.25f, 0.60f, 0.85f, 1.0f};
    material.flags = kStrataSwMaterialOcclusion;
    material.gbuffer_flags = 1u;
    const std::array<StrataSwMaterial, 1> materials = {material};
    REQUIRE(pass.set_materials(materials));

    const Mat4 view_projection = Mat4::identity();
    const Mat4 previous_view_projection = Mat4::translation({0.01f, 0.0f, 0.0f});

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.albedo.usage = texture_descs.albedo.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.normal.usage = texture_descs.normal.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.material.usage = texture_descs.material.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.velocity.usage = texture_descs.velocity.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.depth.usage = texture_descs.depth.usage | rhi::TextureUsage::TransferSrc;
    std::unique_ptr<rhi::Texture> albedo = device.create_texture(texture_descs.albedo);
    std::unique_ptr<rhi::Texture> normal = device.create_texture(texture_descs.normal);
    std::unique_ptr<rhi::Texture> material_texture = device.create_texture(texture_descs.material);
    std::unique_ptr<rhi::Texture> velocity = device.create_texture(texture_descs.velocity);
    std::unique_ptr<rhi::Texture> depth = device.create_texture(texture_descs.depth);
    REQUIRE(albedo != nullptr);
    REQUIRE(normal != nullptr);
    REQUIRE(material_texture != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(depth != nullptr);

    const u64 color_bytes = static_cast<u64>(width) * height * 4u;
    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    const auto albedo_staging = device.create_buffer(nullptr, color_bytes, rhi::BufferUsage::Staging);
    const auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    const auto material_staging =
        device.create_buffer(nullptr, color_bytes, rhi::BufferUsage::Staging);
    const auto velocity_staging =
        device.create_buffer(nullptr, color_bytes, rhi::BufferUsage::Staging);
    const auto depth_staging = device.create_buffer(nullptr, color_bytes, rhi::BufferUsage::Staging);
    REQUIRE(albedo_staging != nullptr);
    REQUIRE(normal_staging != nullptr);
    REQUIRE(material_staging != nullptr);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);

    struct FrameBytes {
        std::vector<u8> albedo;
        std::vector<u8> normal;
        std::vector<u8> material;
        std::vector<u8> velocity;
        std::vector<u8> depth;
    };
    const rhi::ClearColor clear{0.0f, 0.0f, 0.0f, 0.0f};
    const auto record_frame = [&](std::span<const StrataSwTriangle> current,
                                  FrameBytes& out) -> bool {
        if (!pass.set_triangles(current, view_projection, &previous_view_projection)) {
            return false;
        }
        bool recorded = false;
        if (!device.submit_immediate([&](rhi::CommandList& commands) {
                recorded = pass.record(commands, 0u);
                commands.transition(*albedo, rhi::TextureLayout::ColorAttachment);
                commands.transition(*normal, rhi::TextureLayout::ColorAttachment);
                commands.transition(*material_texture, rhi::TextureLayout::ColorAttachment);
                commands.transition(*velocity, rhi::TextureLayout::ColorAttachment);
                commands.transition(*depth, rhi::TextureLayout::DepthAttachment);
                std::array<rhi::Texture*, 4> colors = {
                    albedo.get(), normal.get(), material_texture.get(), velocity.get()};
                commands.begin_rendering_mrt(
                    std::span<rhi::Texture* const>(colors.data(), colors.size()), depth.get(),
                    false, clear, false, 1.0f);
                pass.record_gbuffer(commands, width, height, 0u);
                commands.end_rendering();
                commands.transition(*albedo, rhi::TextureLayout::TransferSrc);
                commands.transition(*normal, rhi::TextureLayout::TransferSrc);
                commands.transition(*material_texture, rhi::TextureLayout::TransferSrc);
                commands.transition(*velocity, rhi::TextureLayout::TransferSrc);
                commands.transition(*depth, rhi::TextureLayout::TransferSrc);
                commands.copy_texture_to_buffer(*albedo, *albedo_staging);
                commands.copy_texture_to_buffer(*normal, *normal_staging);
                commands.copy_texture_to_buffer(*material_texture, *material_staging);
                commands.copy_texture_to_buffer(*velocity, *velocity_staging);
                commands.copy_texture_to_buffer(*depth, *depth_staging);
                commands.buffer_barrier(*albedo_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
                commands.buffer_barrier(*normal_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
                commands.buffer_barrier(*material_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
                commands.buffer_barrier(*velocity_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
                commands.buffer_barrier(*depth_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
            })) {
            return false;
        }
        if (!recorded) {
            return false;
        }
        out.albedo.resize(static_cast<usize>(color_bytes));
        out.normal.resize(static_cast<usize>(normal_bytes));
        out.material.resize(static_cast<usize>(color_bytes));
        out.velocity.resize(static_cast<usize>(color_bytes));
        out.depth.resize(static_cast<usize>(color_bytes));
        return albedo_staging->read(out.albedo.data(), color_bytes) &&
               normal_staging->read(out.normal.data(), normal_bytes) &&
               material_staging->read(out.material.data(), color_bytes) &&
               velocity_staging->read(out.velocity.data(), color_bytes) &&
               depth_staging->read(out.depth.data(), color_bytes);
    };

    const u64 visibility_target = static_cast<u64>(width) * height * 2u * sizeof(u32);
    const u64 triangle_table =
        static_cast<u64>(mixed.size()) * kStrataSwTriangleRecordBytes;
    const u64 palette_bytes = (2u + 2u * 128u) * sizeof(Mat4);

    FrameBytes static_before;
    REQUIRE(record_frame(static_scene, static_before));
    CHECK(pass.visibility_bytes() == visibility_target + triangle_table + palette_bytes +
                                         kStrataSwSkinRecordBytes + kStrataSwSkinIndexBytes);

    FrameBytes mixed_bytes;
    REQUIRE(record_frame(mixed, mixed_bytes));
    // One positional triangle pays one 432-byte record; the side table is one u32 per triangle.
    CHECK(pass.visibility_bytes() ==
          visibility_target + triangle_table + palette_bytes + kStrataSwSkinRecordBytes +
              static_cast<u64>(mixed.size()) * kStrataSwSkinIndexBytes);

    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.has_previous_view = true;
    view.prev_view_projection = previous_view_projection;
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(mixed, view, materials, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, mixed, materials, view, {}, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());

    u32 id_mismatches = 0u;
    u32 depth_mismatches = 0u;
    u32 compared = 0u;
    f32 max_velocity_error = 0.0f;
    f32 max_depth_error = 0.0f;
    f32 max_albedo_error = 0.0f;
    f32 max_material_error = 0.0f;
    f32 min_normal_dot = 1.0f;
    bool saw_velocity = false;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u64 cpu_key = cpu_image.key_at(x, y);
            const u64 gpu_key = gpu_image.key_at(x, y);
            const u32 cpu_id = strata_sw_key_triangle(cpu_key);
            if (cpu_id != strata_sw_key_triangle(gpu_key)) {
                ++id_mismatches;
                continue;
            }
            if (cpu_id == 0u) {
                continue;
            }
            const u32 cpu_depth_key = strata_sw_key_depth(cpu_key);
            const u32 gpu_depth_key = strata_sw_key_depth(gpu_key);
            const u32 depth_delta = cpu_depth_key > gpu_depth_key
                                        ? cpu_depth_key - gpu_depth_key
                                        : gpu_depth_key - cpu_depth_key;
            if (depth_delta > 1u) {
                ++depth_mismatches;
            }
            bool interior = x > 0u && y > 0u && x + 1u < width && y + 1u < height;
            if (interior) {
                const auto same_triangle = [&](u32 nx, u32 ny) {
                    return strata_sw_key_triangle(cpu_image.key_at(nx, ny)) == cpu_id;
                };
                interior = same_triangle(x - 1u, y) && same_triangle(x + 1u, y) &&
                           same_triangle(x, y - 1u) && same_triangle(x, y + 1u);
            }
            if (!interior) {
                continue;
            }
            ++compared;
            const usize pixel = static_cast<usize>(y) * width + x;
            const StrataSwGbufferPixel& cpu = cpu_gbuffer.at(x, y);

            const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                mixed_bytes.velocity[pixel * 4u + 0u] |
                (static_cast<u32>(mixed_bytes.velocity[pixel * 4u + 1u]) << 8u)));
            const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                mixed_bytes.velocity[pixel * 4u + 2u] |
                (static_cast<u32>(mixed_bytes.velocity[pixel * 4u + 3u]) << 8u)));
            max_velocity_error =
                std::max({max_velocity_error, std::abs(gpu_velocity_x - cpu.velocity.x),
                          std::abs(gpu_velocity_y - cpu.velocity.y)});
            saw_velocity = saw_velocity || std::abs(gpu_velocity_x) > 1.0e-4f ||
                           std::abs(gpu_velocity_y) > 1.0e-4f;

            const f32 gpu_depth = std::bit_cast<f32>(
                static_cast<u32>(mixed_bytes.depth[pixel * 4u + 0u]) |
                (static_cast<u32>(mixed_bytes.depth[pixel * 4u + 1u]) << 8u) |
                (static_cast<u32>(mixed_bytes.depth[pixel * 4u + 2u]) << 16u) |
                (static_cast<u32>(mixed_bytes.depth[pixel * 4u + 3u]) << 24u));
            max_depth_error = std::max(max_depth_error, std::abs(gpu_depth - cpu.depth));

            const f32 gpu_albedo[3] = {
                renderer::pbr::srgb_to_linear(
                    static_cast<f32>(mixed_bytes.albedo[pixel * 4u + 0u]) / 255.0f),
                renderer::pbr::srgb_to_linear(
                    static_cast<f32>(mixed_bytes.albedo[pixel * 4u + 1u]) / 255.0f),
                renderer::pbr::srgb_to_linear(
                    static_cast<f32>(mixed_bytes.albedo[pixel * 4u + 2u]) / 255.0f)};
            max_albedo_error =
                std::max({max_albedo_error, std::abs(gpu_albedo[0] - cpu.albedo.x),
                          std::abs(gpu_albedo[1] - cpu.albedo.y),
                          std::abs(gpu_albedo[2] - cpu.albedo.z)});
            const f32 gpu_roughness = static_cast<f32>(mixed_bytes.material[pixel * 4u + 0u]) / 255.0f;
            const f32 gpu_metallic = static_cast<f32>(mixed_bytes.material[pixel * 4u + 1u]) / 255.0f;
            const f32 gpu_ao = static_cast<f32>(mixed_bytes.material[pixel * 4u + 2u]) / 255.0f;
            max_material_error =
                std::max({max_material_error, std::abs(gpu_roughness - cpu.material.x),
                          std::abs(gpu_metallic - cpu.material.y),
                          std::abs(gpu_ao - cpu.material.z)});
            const usize normal_offset = pixel * 8u;
            const f32 gpu_normal[3] = {
                half_to_float(static_cast<u16>(mixed_bytes.normal[normal_offset + 0u] |
                                               (static_cast<u32>(mixed_bytes.normal[normal_offset + 1u]) << 8u))),
                half_to_float(static_cast<u16>(mixed_bytes.normal[normal_offset + 2u] |
                                               (static_cast<u32>(mixed_bytes.normal[normal_offset + 3u]) << 8u))),
                half_to_float(static_cast<u16>(mixed_bytes.normal[normal_offset + 4u] |
                                               (static_cast<u32>(mixed_bytes.normal[normal_offset + 5u]) << 8u)))};
            const f32 dot = gpu_normal[0] * cpu.normal.x + gpu_normal[1] * cpu.normal.y +
                            gpu_normal[2] * cpu.normal.z;
            min_normal_dot = std::min(min_normal_dot, dot);
        }
    }
    CHECK(id_mismatches == 0u);
    CHECK(depth_mismatches == 0u);
    CHECK(compared != 0u);
    CHECK(saw_velocity);
    CHECK(max_velocity_error <= 1.0e-3f);
    CHECK(max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    CHECK(max_albedo_error <= 0.02f);
    CHECK(max_material_error <= 0.02f);
    CHECK(min_normal_dot >= 0.999f);
    std::printf("    GPU mixed compact skin %ux%u: %u compared, id %u, depth %u, velocity %.3g, "
                "albedo %.3g, material %.3g, normal dot %.4f\n",
                width, height, compared, id_mismatches, depth_mismatches,
                static_cast<double>(max_velocity_error),
                static_cast<double>(max_albedo_error),
                static_cast<double>(max_material_error),
                static_cast<double>(min_normal_dot));

    FrameBytes static_after;
    REQUIRE(record_frame(static_scene, static_after));
    CHECK(pass.visibility_bytes() == visibility_target + triangle_table + palette_bytes +
                                         kStrataSwSkinRecordBytes + kStrataSwSkinIndexBytes);
    CHECK(static_before.albedo == static_after.albedo);
    CHECK(static_before.normal == static_after.normal);
    CHECK(static_before.material == static_after.material);
    CHECK(static_before.velocity == static_after.velocity);
    CHECK(static_before.depth == static_after.depth);
}

TEST_CASE(strata_sw_gpu_positional_camera_motion_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_positional_camera_motion_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_positional_camera_motion: unsupported\n");
        return;
    }

    constexpr u32 width = 64u;
    constexpr u32 height = 48u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 1u;
    palette.bones[0] = Mat4::translation({0.05f, 0.0f, 0.0f});
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};
    REQUIRE(pass.set_skin_palettes(palettes));

    StrataSwTriangle triangle =
        screen_triangle_px(6.0f, 4.0f, 58.0f, 6.0f, 8.0f, 44.0f, width, height, 0.35f, 0u);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = kStrataSwNoSkinPalette;
    triangle.wpo_offset = {0.02f, 0.0f, 0.0f};
    // These are deliberately far away: with PreviousPosition clear the upload and the CPU both
    // ignore them, so a non-zero velocity can only come from the previous view.
    triangle.wpo_prev_offset = {-0.30f, 0.20f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
        triangle.prev_position[corner] =
            triangle.position[corner] + Vec3{0.40f, -0.25f, 0.0f};
    }
    StrataSwMaterial material;
    material.base_color = {0.4f, 0.5f, 0.6f, 1.0f};
    const std::array<StrataSwMaterial, 1> materials = {material};
    const std::array<StrataSwTriangle, 1> one = {triangle};

    const Mat4 view_projection = Mat4::identity();
    const Mat4 previous_view_projection = Mat4::translation({-0.09f, 0.05f, 0.0f});
    REQUIRE(pass.set_materials(materials));
    REQUIRE(pass.set_triangles(one, view_projection, &previous_view_projection));
    // The distinct previous view and a positional record: one 432-byte record plus one u32 side
    // table entry for the single submitted triangle.
    CHECK(pass.visibility_bytes() ==
          static_cast<u64>(width) * height * 2u * sizeof(u32) + 256u +
              (2u + 128u) * sizeof(Mat4) + 432u + kStrataSwSkinIndexBytes);

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.velocity.usage = texture_descs.velocity.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.depth.usage = texture_descs.depth.usage | rhi::TextureUsage::TransferSrc;
    std::unique_ptr<rhi::Texture> albedo = device.create_texture(texture_descs.albedo);
    std::unique_ptr<rhi::Texture> normal = device.create_texture(texture_descs.normal);
    std::unique_ptr<rhi::Texture> material_texture = device.create_texture(texture_descs.material);
    std::unique_ptr<rhi::Texture> velocity = device.create_texture(texture_descs.velocity);
    std::unique_ptr<rhi::Texture> depth = device.create_texture(texture_descs.depth);
    REQUIRE(albedo != nullptr);
    REQUIRE(normal != nullptr);
    REQUIRE(material_texture != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(depth != nullptr);

    const u64 velocity_bytes = static_cast<u64>(width) * height * 4u;
    const u64 depth_bytes = static_cast<u64>(width) * height * 4u;
    auto velocity_staging = device.create_buffer(nullptr, velocity_bytes, rhi::BufferUsage::Staging);
    auto depth_staging = device.create_buffer(nullptr, depth_bytes, rhi::BufferUsage::Staging);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);
    std::vector<u8> velocity_data(static_cast<usize>(velocity_bytes));
    std::vector<u8> depth_data(static_cast<usize>(depth_bytes));
    const rhi::ClearColor clear{0.0f, 0.0f, 0.0f, 0.0f};

    bool recorded = false;
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        recorded = pass.record(commands, 0u);
        commands.transition(*albedo, rhi::TextureLayout::ColorAttachment);
        commands.transition(*normal, rhi::TextureLayout::ColorAttachment);
        commands.transition(*material_texture, rhi::TextureLayout::ColorAttachment);
        commands.transition(*velocity, rhi::TextureLayout::ColorAttachment);
        commands.transition(*depth, rhi::TextureLayout::DepthAttachment);
        std::array<rhi::Texture*, 4> colors = {albedo.get(), normal.get(), material_texture.get(),
                                               velocity.get()};
        commands.begin_rendering_mrt(std::span<rhi::Texture* const>(colors.data(), colors.size()),
                                     depth.get(), false, clear, false, 1.0f);
        pass.record_gbuffer(commands, width, height, 0u);
        commands.end_rendering();
        commands.transition(*velocity, rhi::TextureLayout::TransferSrc);
        commands.transition(*depth, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*velocity, *velocity_staging);
        commands.copy_texture_to_buffer(*depth, *depth_staging);
        commands.buffer_barrier(*velocity_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*depth_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    }));
    REQUIRE(recorded);
    REQUIRE(velocity_staging->read(velocity_data.data(), velocity_bytes));
    REQUIRE(depth_staging->read(depth_data.data(), depth_bytes));

    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.has_previous_view = true;
    view.prev_view_projection = previous_view_projection;
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(one, view, {}, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, one, materials, view, {}, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);

    // Every corner has the same camera delta, so the resolved velocity is the constant
    // 0.5 * (current_ndc - previous_ndc) * (1, -1).
    const Vec2 expected_velocity{0.045f, 0.025f};
    u32 compared = 0u;
    u32 id_mismatches = 0u;
    f32 max_velocity_error = 0.0f;
    f32 max_depth_error = 0.0f;
    for (u32 y = 1u; y + 1u < height; ++y) {
        for (u32 x = 1u; x + 1u < width; ++x) {
            const u64 cpu_key = cpu_image.key_at(x, y);
            const u64 gpu_key = gpu_image.key_at(x, y);
            if (strata_sw_key_triangle(cpu_key) != strata_sw_key_triangle(gpu_key)) {
                ++id_mismatches;
                continue;
            }
            if (strata_sw_key_triangle(cpu_key) == 0u) {
                continue;
            }
            bool interior = true;
            for (const Vec2 offset : {Vec2{-1.0f, 0.0f}, Vec2{1.0f, 0.0f}, Vec2{0.0f, -1.0f},
                                      Vec2{0.0f, 1.0f}}) {
                const u32 sample_x = static_cast<u32>(static_cast<f32>(x) + offset.x);
                const u32 sample_y = static_cast<u32>(static_cast<f32>(y) + offset.y);
                interior = interior &&
                           strata_sw_key_triangle(cpu_image.key_at(sample_x, sample_y)) != 0u;
            }
            if (!interior) {
                continue;
            }
            ++compared;
            const usize pixel = static_cast<usize>(y) * width + x;
            const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 0u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 1u]) << 8u)));
            const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 2u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 3u]) << 8u)));
            const StrataSwGbufferPixel& cpu = cpu_gbuffer.at(x, y);
            max_velocity_error = std::max({max_velocity_error,
                                           std::abs(gpu_velocity_x - cpu.velocity.x),
                                           std::abs(gpu_velocity_y - cpu.velocity.y)});
            CHECK(std::abs(gpu_velocity_x) > 1.0e-3f);
            CHECK(std::abs(gpu_velocity_y) > 1.0e-3f);
            CHECK_NEAR(cpu.velocity.x, expected_velocity.x, 1.0e-5f);
            CHECK_NEAR(cpu.velocity.y, expected_velocity.y, 1.0e-5f);
            const f32 gpu_depth = std::bit_cast<f32>(
                static_cast<u32>(depth_data[pixel * 4u + 0u]) |
                (static_cast<u32>(depth_data[pixel * 4u + 1u]) << 8u) |
                (static_cast<u32>(depth_data[pixel * 4u + 2u]) << 16u) |
                (static_cast<u32>(depth_data[pixel * 4u + 3u]) << 24u));
            max_depth_error = std::max(max_depth_error, std::abs(gpu_depth - cpu.depth));
        }
    }
    CHECK(id_mismatches == 0u);
    CHECK(compared != 0u);
    CHECK(max_velocity_error <= 1.0e-3f);
    CHECK(max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    std::printf("    GPU positional camera motion %ux%u: %u compared, velocity %.3g, "
                "depth %.3g\n",
                width, height, compared, static_cast<double>(max_velocity_error),
                static_cast<double>(max_depth_error));
}

TEST_CASE(strata_sw_gpu_zero_bone_palette_and_missing_previous_view_match_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_zero_bone_palette_and_missing_previous_view_match_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_zero_bone_palette_and_missing_previous_view_match_cpu: "
                    "unsupported\n");
        return;
    }

    constexpr u32 width = 48u;
    constexpr u32 height = 32u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    StrataSwSkinPalette zero_bones = StrataSwSkinPalette::identity();
    zero_bones.bone_count = 0u;
    const std::array<StrataSwSkinPalette, 1> zero_table = {zero_bones};
    REQUIRE(pass.set_skin_palettes(zero_table));
    CHECK(pass.skin_palette_count() == 1u);

    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 44.0f, 6.0f, 6.0f, 28.0f, width, height, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTrianglePreviousPosition |
                     kStrataSwTriangleWorldPositionOffset;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = 0u;
    triangle.wpo_offset = {0.05f, -0.02f, 0.0f};
    triangle.wpo_prev_offset = {-0.03f, 0.01f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.skin_joints[corner] = {0.0f, 1.0f, 2.0f, 3.0f};
        triangle.skin_weights[corner] = {0.5f, 0.25f, 0.0f, 0.0f};
        triangle.prev_position[corner] =
            triangle.position[corner] + Vec3{0.10f, -0.05f, 0.0f};
    }
    // Independent contract check: weights sum to 0.75 and every entry is identity.
    const Vec3 expected_current =
        strata_sw_skin_position(triangle, 0u, zero_table, false);
    const Vec3 expected_previous =
        strata_sw_skin_position(triangle, 0u, zero_table, true);
    CHECK_NEAR(expected_current.x, 0.75f * triangle.position[0].x + 0.05f, 1.0e-6f);
    CHECK_NEAR(expected_current.y, 0.75f * triangle.position[0].y - 0.02f, 1.0e-6f);
    CHECK_NEAR(expected_previous.x, 0.75f * triangle.prev_position[0].x - 0.03f, 1.0e-6f);
    CHECK_NEAR(expected_previous.y, 0.75f * triangle.prev_position[0].y + 0.01f, 1.0e-6f);

    StrataSwMaterial material;
    material.base_color = {0.5f, 0.6f, 0.7f, 1.0f};
    const std::array<StrataSwMaterial, 1> materials = {material};
    const std::array<StrataSwTriangle, 1> one = {triangle};
    const Mat4 view_projection = Mat4::identity();
    REQUIRE(pass.set_materials(materials));
    REQUIRE(pass.set_triangles(one, view_projection, &view_projection));

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.velocity.usage = texture_descs.velocity.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.depth.usage = texture_descs.depth.usage | rhi::TextureUsage::TransferSrc;
    std::unique_ptr<rhi::Texture> albedo = device.create_texture(texture_descs.albedo);
    std::unique_ptr<rhi::Texture> normal = device.create_texture(texture_descs.normal);
    std::unique_ptr<rhi::Texture> material_texture = device.create_texture(texture_descs.material);
    std::unique_ptr<rhi::Texture> velocity = device.create_texture(texture_descs.velocity);
    std::unique_ptr<rhi::Texture> depth = device.create_texture(texture_descs.depth);
    REQUIRE(albedo != nullptr);
    REQUIRE(normal != nullptr);
    REQUIRE(material_texture != nullptr);
    REQUIRE(velocity != nullptr);
    REQUIRE(depth != nullptr);

    const u64 velocity_bytes = static_cast<u64>(width) * height * 4u;
    const u64 depth_bytes = static_cast<u64>(width) * height * 4u;
    auto velocity_staging = device.create_buffer(nullptr, velocity_bytes, rhi::BufferUsage::Staging);
    auto depth_staging = device.create_buffer(nullptr, depth_bytes, rhi::BufferUsage::Staging);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);
    std::vector<u8> velocity_data(static_cast<usize>(velocity_bytes));
    std::vector<u8> depth_data(static_cast<usize>(depth_bytes));

    const rhi::ClearColor clear{0.0f, 0.0f, 0.0f, 0.0f};
    const auto record_frame = [&]() -> bool {
        bool recorded = false;
        if (!device.submit_immediate([&](rhi::CommandList& commands) {
                recorded = pass.record(commands, 0u);
                commands.transition(*albedo, rhi::TextureLayout::ColorAttachment);
                commands.transition(*normal, rhi::TextureLayout::ColorAttachment);
                commands.transition(*material_texture, rhi::TextureLayout::ColorAttachment);
                commands.transition(*velocity, rhi::TextureLayout::ColorAttachment);
                commands.transition(*depth, rhi::TextureLayout::DepthAttachment);
                std::array<rhi::Texture*, 4> colors = {
                    albedo.get(), normal.get(), material_texture.get(), velocity.get()};
                commands.begin_rendering_mrt(
                    std::span<rhi::Texture* const>(colors.data(), colors.size()), depth.get(),
                    false, clear, false, 1.0f);
                pass.record_gbuffer(commands, width, height, 0u);
                commands.end_rendering();
                commands.transition(*velocity, rhi::TextureLayout::TransferSrc);
                commands.transition(*depth, rhi::TextureLayout::TransferSrc);
                commands.copy_texture_to_buffer(*velocity, *velocity_staging);
                commands.copy_texture_to_buffer(*depth, *depth_staging);
                commands.buffer_barrier(*velocity_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
                commands.buffer_barrier(*depth_staging, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
            })) {
            return false;
        }
        return recorded && velocity_staging->read(velocity_data.data(), velocity_bytes) &&
               depth_staging->read(depth_data.data(), depth_bytes);
    };

    struct Parity {
        u32 id_mismatches = 0u;
        u32 depth_mismatches = 0u;
        u32 compared = 0u;
        f32 max_velocity_error = 0.0f;
        f32 max_depth_error = 0.0f;
        f32 max_gpu_velocity = 0.0f;
        bool saw_velocity = false;
    };
    const auto compare = [&](const StrataSwImage& gpu_image, const StrataSwImage& image,
                             const StrataSwGbuffer& gbuffer) {
        Parity parity;
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const u64 cpu_key = image.key_at(x, y);
                const u64 gpu_key = gpu_image.key_at(x, y);
                if (strata_sw_key_triangle(cpu_key) != strata_sw_key_triangle(gpu_key)) {
                    ++parity.id_mismatches;
                    continue;
                }
                if (strata_sw_key_triangle(cpu_key) == 0u) {
                    continue;
                }
                const u32 cpu_depth_key = strata_sw_key_depth(cpu_key);
                const u32 gpu_depth_key = strata_sw_key_depth(gpu_key);
                const u32 delta = cpu_depth_key > gpu_depth_key
                                      ? cpu_depth_key - gpu_depth_key
                                      : gpu_depth_key - cpu_depth_key;
                if (delta > 1u) {
                    ++parity.depth_mismatches;
                }
                bool interior = x > 0u && y > 0u && x + 1u < width && y + 1u < height;
                if (interior) {
                    interior = strata_sw_key_triangle(image.key_at(x - 1u, y)) != 0u &&
                               strata_sw_key_triangle(image.key_at(x + 1u, y)) != 0u &&
                               strata_sw_key_triangle(image.key_at(x, y - 1u)) != 0u &&
                               strata_sw_key_triangle(image.key_at(x, y + 1u)) != 0u;
                }
                if (!interior) {
                    continue;
                }
                ++parity.compared;
                const StrataSwGbufferPixel& cpu = gbuffer.at(x, y);
                const usize pixel = static_cast<usize>(y) * width + x;
                const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                    velocity_data[pixel * 4u + 0u] |
                    (static_cast<u32>(velocity_data[pixel * 4u + 1u]) << 8u)));
                const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                    velocity_data[pixel * 4u + 2u] |
                    (static_cast<u32>(velocity_data[pixel * 4u + 3u]) << 8u)));
                parity.max_gpu_velocity =
                    std::max({parity.max_gpu_velocity, std::abs(gpu_velocity_x),
                              std::abs(gpu_velocity_y)});
                parity.max_velocity_error =
                    std::max({parity.max_velocity_error,
                              std::abs(gpu_velocity_x - cpu.velocity.x),
                              std::abs(gpu_velocity_y - cpu.velocity.y)});
                parity.saw_velocity = parity.saw_velocity ||
                                      std::abs(gpu_velocity_x) > 1.0e-4f ||
                                      std::abs(gpu_velocity_y) > 1.0e-4f;
                const f32 gpu_depth = std::bit_cast<f32>(
                    static_cast<u32>(depth_data[pixel * 4u + 0u]) |
                    (static_cast<u32>(depth_data[pixel * 4u + 1u]) << 8u) |
                    (static_cast<u32>(depth_data[pixel * 4u + 2u]) << 16u) |
                    (static_cast<u32>(depth_data[pixel * 4u + 3u]) << 24u));
                parity.max_depth_error =
                    std::max(parity.max_depth_error, std::abs(gpu_depth - cpu.depth));
            }
        }
        return parity;
    };

    REQUIRE(record_frame());
    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());
    StrataSwView view;
    view.width = width;
    view.height = height;
    view.has_previous_view = true;
    view.prev_view_projection = view_projection;
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(one, view, {}, {}, zero_table);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, one, materials, view, {}, zero_table);
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);
    const Parity parity = compare(gpu_image, cpu_image, cpu_gbuffer);
    CHECK(parity.id_mismatches == 0u);
    CHECK(parity.depth_mismatches == 0u);
    CHECK(parity.compared != 0u);
    CHECK(parity.saw_velocity);
    CHECK(parity.max_velocity_error <= 1.0e-3f);
    CHECK(parity.max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));

    // No previous view: both sides report zero velocity even though prev_position differs.
    REQUIRE(pass.set_triangles(one, view_projection, nullptr));
    REQUIRE(record_frame());
    StrataSwImage zero_image;
    REQUIRE(pass.readback(0u, zero_image));
    REQUIRE(zero_image.valid());
    view.has_previous_view = false;
    const StrataSwImage zero_cpu_image = strata_sw_rasterize_cpu(one, view, {}, {}, zero_table);
    const StrataSwGbuffer zero_cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(zero_cpu_image, one, materials, view, {}, zero_table);
    REQUIRE(zero_cpu_gbuffer.valid());
    const Parity zero = compare(zero_image, zero_cpu_image, zero_cpu_gbuffer);
    CHECK(zero.id_mismatches == 0u);
    CHECK(zero.depth_mismatches == 0u);
    CHECK(zero.compared != 0u);
    CHECK(!zero.saw_velocity);
    CHECK(zero.max_gpu_velocity <= 1.0e-6f);
    CHECK(zero.max_velocity_error <= 1.0e-6f);
    CHECK(zero.max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    std::printf("    GPU zero-bone/no-prev %ux%u: %u compared, velocity %.3g -> %.3g, "
                "depth %.3g\n",
                width, height, parity.compared, static_cast<double>(parity.max_velocity_error),
                static_cast<double>(zero.max_gpu_velocity),
                static_cast<double>(parity.max_depth_error));
}
