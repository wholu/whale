// test_strata_sw_gpu_parity_b.cpp - part of the Strata software-raster GPU test suite, split out of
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

TEST_CASE(strata_sw_gpu_skinned_normal_and_tangent_match_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_skinned_normal_and_tangent_match_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !device.capabilities().descriptor_indexing ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_skinned_normal_and_tangent_match_cpu: unsupported\n");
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

    constexpr f32 kHalfPi = 1.5707963267948966f;
    const Mat4 rotation = Mat4::rotation_z(kHalfPi);
    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 2u;
    palette.bones[0] = Mat4::translation({0.02f, 0.0f, 0.0f}) * rotation;
    palette.bones[1] = Mat4::translation({-0.02f, 0.0f, 0.0f}) * rotation;
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};
    REQUIRE(pass.set_skin_palettes(palettes));
    CHECK(pass.skin_palette_count() == 1u);

    // A 2x1 normal map whose texels decode to tangent-space (0, 0, 1) and (1, 0, 0). Bilinear
    // sampling at the texel centres (u = 0.25 and 0.75) returns the exact texel.
    StrataSwTexture normal_map;
    normal_map.width = 2u;
    normal_map.height = 1u;
    normal_map.format = StrataSwTextureFormat::Rgba8Unorm;
    normal_map.rgba = {128u, 128u, 255u, 255u, 255u, 128u, 128u, 255u};
    const std::array<StrataSwTexture, 1> cpu_textures = {normal_map};
    std::vector<u32> slots;
    REQUIRE(pass.set_textures(cpu_textures, &slots));
    REQUIRE(slots.size() == 1u);

    StrataSwMaterial material0;
    material0.flags = kStrataSwMaterialNormalMap;
    material0.normal_texture = slots[0];
    material0.normal_scale = 1.0f;
    StrataSwMaterial material1 = material0;
    // Shift the transformed UV onto the second texel for the tangent probe.
    material1.uv_transform = {0.5f, 0.0f, 1.0f, 1.0f};
    const std::array<StrataSwMaterial, 2> materials = {material0, material1};
    REQUIRE(pass.set_materials(materials));

    const Mat4 inverse_rotation = Mat4::rotation_z(-kHalfPi);
    const auto rotation_probe = [&](f32 ax, f32 ay, f32 bx, f32 by, f32 cx, f32 cy,
                                    u32 material_id) {
        StrataSwTriangle triangle =
            screen_triangle_px(ax, ay, bx, by, cx, cy, width, height, 0.35f, 0u);
        // Undo the palette rotation so the skinning stage maps the bind positions back onto the
        // requested screen coordinates (the two bone translations cancel in the 0.5/0.5 blend).
        for (u32 corner = 0; corner < 3u; ++corner) {
            triangle.position[corner] =
                (inverse_rotation * Vec4(triangle.position[corner], 1.0f)).xyz();
            triangle.normal[corner] = {1.0f, 0.0f, 0.0f};
            triangle.tangent[corner] = {0.0f, 1.0f, 0.0f, 1.0f};
            triangle.uv[corner] = {0.25f, 0.5f};
            triangle.skin_joints[corner] = {0.0f, 1.0f, 0.0f, 0.0f};
            triangle.skin_weights[corner] = {0.5f, 0.5f, 0.0f, 0.0f};
        }
        triangle.flags = kStrataSwTriangleSkinned;
        triangle.skin_palette = 0u;
        triangle.material_id = material_id;
        return triangle;
    };
    const std::array<StrataSwTriangle, 2> triangles = {
        rotation_probe(4.0f, 6.0f, 28.0f, 6.0f, 4.0f, 40.0f, 0u),
        rotation_probe(36.0f, 6.0f, 60.0f, 6.0f, 36.0f, 40.0f, 1u)};
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));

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

    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    REQUIRE(normal_staging != nullptr);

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
        commands.transition(*normal, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*normal, *normal_staging);
        commands.buffer_barrier(*normal_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    }));
    REQUIRE(recorded);
    std::vector<u8> normal_data(static_cast<usize>(normal_bytes));
    REQUIRE(normal_staging->read(normal_data.data(), normal_bytes));

    StrataSwView view;
    view.width = width;
    view.height = height;
    StrataSwMaterial cpu_material0 = material0;
    cpu_material0.normal_texture = 0u;
    StrataSwMaterial cpu_material1 = material1;
    cpu_material1.normal_texture = 0u;
    const std::array<StrataSwMaterial, 2> cpu_materials = {cpu_material0, cpu_material1};
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(triangles, view, cpu_materials, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer = strata_sw_resolve_gbuffer_cpu(
        cpu_image, triangles, cpu_materials, view, cpu_textures, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);
    CHECK(cpu_gbuffer.stats.missing_normal == 0u);

    u32 compared = 0u;
    f32 max_normal_dot = 1.0f;
    bool saw_deformed_normal = false;
    bool saw_deformed_tangent = false;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize pixel = static_cast<usize>(y) * width + x;
            const usize normal_offset = pixel * 8u;
            const f32 gpu_front = half_to_float(static_cast<u16>(
                static_cast<u32>(normal_data[normal_offset + 6u]) |
                static_cast<u32>(normal_data[normal_offset + 7u]) << 8u));
            const StrataSwGbufferPixel& cpu = cpu_gbuffer.at(x, y);
            if (gpu_front < 0.5f || cpu.normal.w < 0.5f) {
                continue;
            }
            bool interior = x > 0u && y > 0u && x + 1u < width && y + 1u < height;
            if (interior) {
                interior = cpu_gbuffer.at(x - 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x + 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y - 1u).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y + 1u).normal.w >= 0.5f;
            }
            if (!interior) {
                continue;
            }
            ++compared;
            const Vec3 gpu_normal{
                half_to_float(static_cast<u16>(normal_data[normal_offset + 0u]) |
                              (static_cast<u32>(normal_data[normal_offset + 1u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 2u]) |
                              (static_cast<u32>(normal_data[normal_offset + 3u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 4u]) |
                              (static_cast<u32>(normal_data[normal_offset + 5u]) << 8u))};
            const Vec3 cpu_normal = cpu.normal.xyz();
            max_normal_dot = std::min(max_normal_dot, dot(gpu_normal, cpu_normal));
            // The bind normal is +X and the bind tangent +Y. Rz(90) maps them to +Y and -X; a
            // resolve that still shaded the bind bytes could not produce either direction.
            saw_deformed_normal =
                saw_deformed_normal || dot(cpu_normal, Vec3{0.0f, 1.0f, 0.0f}) > 0.999f;
            saw_deformed_tangent = saw_deformed_tangent ||
                                   dot(cpu_normal, Vec3{-1.0f, 0.0f, 0.0f}) > 0.999f;
        }
    }
    CHECK(compared != 0u);
    CHECK(max_normal_dot >= 0.999f);
    CHECK(saw_deformed_normal);
    CHECK(saw_deformed_tangent);
    std::printf("    GPU skinned normals/tangents %ux%u: %u compared, normal dot %.6f, "
                "normal-probe %d tangent-probe %d\n",
                width, height, compared, static_cast<double>(max_normal_dot),
                saw_deformed_normal ? 1 : 0, saw_deformed_tangent ? 1 : 0);
}

TEST_CASE(strata_sw_gpu_linear_wpo_bends_normal_and_tangent_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_linear_wpo_bends_normal_and_tangent_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !device.capabilities().descriptor_indexing ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_linear_wpo_bends_normal_and_tangent_matches_cpu: "
                    "unsupported\n");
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
    CHECK(pass.skin_palette_count() == 0u);

    StrataSwTexture normal_map;
    normal_map.width = 2u;
    normal_map.height = 1u;
    normal_map.format = StrataSwTextureFormat::Rgba8Unorm;
    normal_map.rgba = {128u, 128u, 255u, 255u, 255u, 128u, 128u, 255u};
    const std::array<StrataSwTexture, 1> cpu_textures = {normal_map};
    std::vector<u32> slots;
    REQUIRE(pass.set_textures(cpu_textures, &slots));
    REQUIRE(slots.size() == 1u);

    StrataSwMaterial material0;
    material0.flags = kStrataSwMaterialNormalMap;
    material0.normal_texture = slots[0];
    material0.normal_scale = 1.0f;
    StrataSwMaterial material1 = material0;
    material1.uv_transform = {0.5f, 0.0f, 1.0f, 1.0f};
    const std::array<StrataSwMaterial, 2> materials = {material0, material1};
    REQUIRE(pass.set_materials(materials));

    const auto wpo_probe = [&](f32 ax, f32 ay, f32 bx, f32 by, f32 cx, f32 cy,
                               u32 material_id) {
        StrataSwTriangle triangle =
            screen_triangle_px(ax, ay, bx, by, cx, cy, width, height, 0.35f, 0u);
        triangle.flags = kStrataSwTriangleWorldPositionOffset;
        triangle.wpo_corner[1] = {0.0f, 0.0f, 0.8f};
        const Vec3 edge1 = triangle.position[1] - triangle.position[0];
        const Vec3 edge2 = triangle.position[2] - triangle.position[0];
        const Vec3 normal = normalize(cross(edge1, edge2));
        const Vec3 tangent = normalize(edge1);
        for (u32 corner = 0; corner < 3u; ++corner) {
            triangle.normal[corner] = normal;
            triangle.tangent[corner] = {tangent.x, tangent.y, tangent.z, 1.0f};
            triangle.uv[corner] = {0.25f, 0.5f};
        }
        triangle.material_id = material_id;
        return triangle;
    };
    const std::array<StrataSwTriangle, 2> triangles = {
        wpo_probe(4.0f, 6.0f, 28.0f, 6.0f, 4.0f, 40.0f, 0u),
        wpo_probe(36.0f, 6.0f, 60.0f, 6.0f, 36.0f, 40.0f, 1u)};
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.normal.usage = texture_descs.normal.usage | rhi::TextureUsage::TransferSrc;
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

    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    REQUIRE(normal_staging != nullptr);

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
        commands.transition(*normal, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*normal, *normal_staging);
        commands.buffer_barrier(*normal_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    }));
    REQUIRE(recorded);
    std::vector<u8> normal_data(static_cast<usize>(normal_bytes));
    REQUIRE(normal_staging->read(normal_data.data(), normal_bytes));

    StrataSwView view;
    view.width = width;
    view.height = height;
    StrataSwMaterial cpu_material0 = material0;
    cpu_material0.normal_texture = 0u;
    StrataSwMaterial cpu_material1 = material1;
    cpu_material1.normal_texture = 0u;
    const std::array<StrataSwMaterial, 2> cpu_materials = {cpu_material0, cpu_material1};
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(triangles, view, cpu_materials, {});
    const StrataSwGbuffer cpu_gbuffer = strata_sw_resolve_gbuffer_cpu(
        cpu_image, triangles, cpu_materials, view, cpu_textures);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);

    const Vec3 edge1 = triangles[0].position[1] - triangles[0].position[0];
    const Vec3 edge2 = triangles[0].position[2] - triangles[0].position[0];
    const Vec3 deformed_edge1 = edge1 + triangles[0].wpo_corner[1];
    const Vec3 expected_normal = normalize(cross(deformed_edge1, edge2));
    const Vec3 expected_tangent = normalize(deformed_edge1);
    const Vec3 bind_normal = normalize(cross(edge1, edge2));
    CHECK(dot(bind_normal, expected_normal) < 0.9f);
    u32 compared = 0u;
    f32 max_normal_dot = 1.0f;
    bool saw_tilted_normal = false;
    bool saw_tilted_tangent = false;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize pixel = static_cast<usize>(y) * width + x;
            const usize normal_offset = pixel * 8u;
            const f32 gpu_front = half_to_float(static_cast<u16>(
                static_cast<u32>(normal_data[normal_offset + 6u]) |
                static_cast<u32>(normal_data[normal_offset + 7u]) << 8u));
            const StrataSwGbufferPixel& cpu = cpu_gbuffer.at(x, y);
            if (gpu_front < 0.5f || cpu.normal.w < 0.5f) {
                continue;
            }
            bool interior = x > 0u && y > 0u && x + 1u < width && y + 1u < height;
            if (interior) {
                interior = cpu_gbuffer.at(x - 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x + 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y - 1u).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y + 1u).normal.w >= 0.5f;
            }
            if (!interior) {
                continue;
            }
            ++compared;
            const Vec3 gpu_normal{
                half_to_float(static_cast<u16>(normal_data[normal_offset + 0u] |
                                               (static_cast<u32>(normal_data[normal_offset + 1u])
                                                << 8u))),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 2u] |
                                               (static_cast<u32>(normal_data[normal_offset + 3u])
                                                << 8u))),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 4u] |
                                               (static_cast<u32>(normal_data[normal_offset + 5u])
                                                << 8u)))};
            max_normal_dot = std::min(max_normal_dot, dot(gpu_normal, cpu.normal.xyz()));
            saw_tilted_normal =
                saw_tilted_normal || dot(cpu.normal.xyz(), expected_normal) > 0.999f;
            saw_tilted_tangent =
                saw_tilted_tangent || dot(cpu.normal.xyz(), expected_tangent) > 0.999f;
        }
    }
    CHECK(compared != 0u);
    CHECK(max_normal_dot >= 0.999f);
    CHECK(saw_tilted_normal);
    CHECK(saw_tilted_tangent);
    std::printf("    GPU WPO normal/tangent %ux%u: %u compared, normal dot %.6f, "
                "normal-probe %d tangent-probe %d\n",
                width, height, compared, static_cast<double>(max_normal_dot),
                saw_tilted_normal ? 1 : 0, saw_tilted_tangent ? 1 : 0);
}

TEST_CASE(strata_sw_gpu_non_uniform_skin_tangent_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_non_uniform_skin_tangent_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !device.capabilities().descriptor_indexing ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_non_uniform_skin_tangent_matches_cpu: unsupported\n");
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
    palette.bones[0] = Mat4::scale({2.0f, 0.5f, 1.0f});
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};
    REQUIRE(pass.set_skin_palettes(palettes));

    StrataSwTexture normal_map;
    normal_map.width = 2u;
    normal_map.height = 1u;
    normal_map.format = StrataSwTextureFormat::Rgba8Unorm;
    normal_map.rgba = {128u, 128u, 255u, 255u, 255u, 128u, 128u, 255u};
    const std::array<StrataSwTexture, 1> cpu_textures = {normal_map};
    std::vector<u32> slots;
    REQUIRE(pass.set_textures(cpu_textures, &slots));
    REQUIRE(slots.size() == 1u);

    StrataSwMaterial material0;
    material0.flags = kStrataSwMaterialNormalMap;
    material0.normal_texture = slots[0];
    material0.normal_scale = 1.0f;
    StrataSwMaterial material1 = material0;
    material1.uv_transform = {0.5f, 0.0f, 1.0f, 1.0f};
    const std::array<StrataSwMaterial, 2> materials = {material0, material1};
    REQUIRE(pass.set_materials(materials));

    const Vec3 bind_normal = normalize(Vec3{1.0f, 1.0f, 0.0f});
    const auto scale_probe = [&](f32 ax, f32 ay, f32 bx, f32 by, f32 cx, f32 cy,
                                 u32 material_id) {
        StrataSwTriangle triangle =
            screen_triangle_px(ax, ay, bx, by, cx, cy, width, height, 0.35f, 0u);
        triangle.flags = kStrataSwTriangleSkinned;
        triangle.skin_palette = 0u;
        for (u32 corner = 0; corner < 3u; ++corner) {
            // diag(2, 0.5, 1) skinning undoes this inverse scale.
            triangle.position[corner] =
                Vec3{triangle.position[corner].x * 0.5f, triangle.position[corner].y * 2.0f,
                     triangle.position[corner].z};
            triangle.normal[corner] = bind_normal;
            triangle.tangent[corner] = {0.0f, 1.0f, 0.0f, 1.0f};
            triangle.uv[corner] = {0.25f, 0.5f};
            triangle.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
            triangle.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
        }
        triangle.material_id = material_id;
        return triangle;
    };
    const std::array<StrataSwTriangle, 2> triangles = {
        scale_probe(4.0f, 6.0f, 28.0f, 6.0f, 4.0f, 40.0f, 0u),
        scale_probe(36.0f, 6.0f, 60.0f, 6.0f, 36.0f, 40.0f, 1u)};
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.normal.usage = texture_descs.normal.usage | rhi::TextureUsage::TransferSrc;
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

    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    REQUIRE(normal_staging != nullptr);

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
        commands.transition(*normal, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*normal, *normal_staging);
        commands.buffer_barrier(*normal_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    }));
    REQUIRE(recorded);
    std::vector<u8> normal_data(static_cast<usize>(normal_bytes));
    REQUIRE(normal_staging->read(normal_data.data(), normal_bytes));

    StrataSwView view;
    view.width = width;
    view.height = height;
    StrataSwMaterial cpu_material0 = material0;
    cpu_material0.normal_texture = 0u;
    StrataSwMaterial cpu_material1 = material1;
    cpu_material1.normal_texture = 0u;
    const std::array<StrataSwMaterial, 2> cpu_materials = {cpu_material0, cpu_material1};
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(triangles, view, cpu_materials, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer = strata_sw_resolve_gbuffer_cpu(
        cpu_image, triangles, cpu_materials, view, cpu_textures, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);

    const Vec3 expected_normal = normalize(Vec3{1.0f, 4.0f, 0.0f});
    const Vec3 expected_tangent = {0.0f, 1.0f, 0.0f};
    const Vec3 pbr_forward_normal = normalize(Vec3{4.0f, 1.0f, 0.0f});
    u32 compared = 0u;
    f32 max_normal_dot = 1.0f;
    bool saw_inverse_transpose_normal = false;
    bool saw_forward_tangent = false;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize pixel = static_cast<usize>(y) * width + x;
            const usize normal_offset = pixel * 8u;
            const f32 gpu_front = half_to_float(static_cast<u16>(
                static_cast<u32>(normal_data[normal_offset + 6u]) |
                static_cast<u32>(normal_data[normal_offset + 7u]) << 8u));
            const StrataSwGbufferPixel& cpu = cpu_gbuffer.at(x, y);
            if (gpu_front < 0.5f || cpu.normal.w < 0.5f) {
                continue;
            }
            bool interior = x > 0u && y > 0u && x + 1u < width && y + 1u < height;
            if (interior) {
                interior = cpu_gbuffer.at(x - 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x + 1u, y).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y - 1u).normal.w >= 0.5f &&
                           cpu_gbuffer.at(x, y + 1u).normal.w >= 0.5f;
            }
            if (!interior) {
                continue;
            }
            ++compared;
            const Vec3 gpu_normal{
                half_to_float(static_cast<u16>(normal_data[normal_offset + 0u] |
                                               (static_cast<u32>(normal_data[normal_offset + 1u])
                                                << 8u))),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 2u] |
                                               (static_cast<u32>(normal_data[normal_offset + 3u])
                                                << 8u))),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 4u] |
                                               (static_cast<u32>(normal_data[normal_offset + 5u])
                                                << 8u)))};
            max_normal_dot = std::min(max_normal_dot, dot(gpu_normal, cpu.normal.xyz()));
            saw_inverse_transpose_normal =
                saw_inverse_transpose_normal || dot(cpu.normal.xyz(), expected_normal) > 0.999f;
            saw_forward_tangent =
                saw_forward_tangent || dot(cpu.normal.xyz(), expected_tangent) > 0.999f;
            CHECK(dot(cpu.normal.xyz(), pbr_forward_normal) < 0.9f);
        }
    }
    CHECK(compared != 0u);
    CHECK(max_normal_dot >= 0.999f);
    CHECK(saw_inverse_transpose_normal);
    CHECK(saw_forward_tangent);
    std::printf("    GPU non-uniform skin %ux%u: %u compared, normal dot %.6f, "
                "inverse-transpose %d tangent %d\n",
                width, height, compared, static_cast<double>(max_normal_dot),
                saw_inverse_transpose_normal ? 1 : 0, saw_forward_tangent ? 1 : 0);
}
