// test_strata_sw_gpu_parity_a.cpp - part of the Strata software-raster GPU test suite, split out of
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

TEST_CASE(strata_sw_gpu_visibility_gbuffer_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_visibility_gbuffer_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_visibility_gbuffer_matches_cpu: unsupported\n");
        return;
    }
    const std::vector<u8> gbuffer_vertex = read_effect_spirv("strata_sw_gbuffer.vert.spv");
    const std::vector<u8> gbuffer_fragment = read_effect_spirv("strata_sw_gbuffer.frag.spv");
    REQUIRE(!gbuffer_vertex.empty());
    REQUIRE(!gbuffer_fragment.empty());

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

    std::vector<StrataSwTriangle> triangles;
    for (u32 index = 0; index < 3u; ++index) {
        const f32 x0 = 2.0f + static_cast<f32>(index) * 14.0f;
        StrataSwTriangle triangle =
            screen_triangle_px(x0, 2.0f, x0 + 12.0f, 3.0f, x0 + 2.0f, 28.0f, width, height,
                               0.2f + 0.15f * static_cast<f32>(index), index);
        triangle.normal[0] = {0.0f, 0.0f, 1.0f};
        triangle.normal[1] = {0.2f, 0.3f, 0.9327379f};
        triangle.normal[2] = {-0.3f, 0.1f, 0.9486833f};
        triangle.uv[0] = {0.0f, 0.0f};
        triangle.uv[1] = {1.0f, 0.0f};
        triangle.uv[2] = {0.0f, 1.0f};
        triangle.material_id = 0u;
        triangles.push_back(triangle);
    }
    StrataSwMaterial material;
    material.base_color = {0.45f, 0.30f, 0.20f, 1.0f};
    material.params = {0.25f, 0.60f, 0.85f, 1.0f};
    material.flags = kStrataSwMaterialOcclusion;
    material.gbuffer_flags = 1u;
    const std::array<StrataSwMaterial, 1> materials = {material};
    REQUIRE(pass.set_materials(materials));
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

    const u64 albedo_bytes = static_cast<u64>(width) * height * 4u;
    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    const u64 velocity_bytes = static_cast<u64>(width) * height * 4u;
    auto albedo_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    auto material_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    auto velocity_staging = device.create_buffer(nullptr, velocity_bytes, rhi::BufferUsage::Staging);
    auto depth_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    REQUIRE(albedo_staging != nullptr);
    REQUIRE(normal_staging != nullptr);
    REQUIRE(material_staging != nullptr);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);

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
    }));
    REQUIRE(recorded);

    std::vector<u8> albedo_data(static_cast<usize>(albedo_bytes));
    std::vector<u8> normal_data(static_cast<usize>(normal_bytes));
    std::vector<u8> material_data(static_cast<usize>(albedo_bytes));
    std::vector<u8> velocity_data(static_cast<usize>(velocity_bytes));
    std::vector<u8> depth_data(static_cast<usize>(albedo_bytes));
    REQUIRE(albedo_staging->read(albedo_data.data(), albedo_bytes));
    REQUIRE(normal_staging->read(normal_data.data(), normal_bytes));
    REQUIRE(material_staging->read(material_data.data(), albedo_bytes));
    REQUIRE(velocity_staging->read(velocity_data.data(), velocity_bytes));
    REQUIRE(depth_staging->read(depth_data.data(), albedo_bytes));

    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(triangles, view);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, triangles, materials, view);
    REQUIRE(cpu_gbuffer.valid());

    u32 compared = 0;
    f32 max_albedo_error = 0.0f;
    f32 max_material_error = 0.0f;
    f32 max_normal_dot = 1.0f;
    u32 worst_normal_x = 0;
    u32 worst_normal_y = 0;
    f32 max_depth_error = 0.0f;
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
            // Raster-edge pixels can land on opposite sides of a sample point in the GPU and
            // CPU rasterisers, which changes their barycentrics. Surface parity is measured on
            // the interior; the edge cases are covered by the visibility parity test above.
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
            const f32 gpu_albedo[3] = {
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 0u]) / 255.0f),
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 1u]) / 255.0f),
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 2u]) / 255.0f)};
            max_albedo_error = std::max({max_albedo_error,
                                         std::abs(gpu_albedo[0] - cpu.albedo.x),
                                         std::abs(gpu_albedo[1] - cpu.albedo.y),
                                         std::abs(gpu_albedo[2] - cpu.albedo.z)});
            const f32 gpu_roughness = static_cast<f32>(material_data[pixel * 4u + 0u]) / 255.0f;
            const f32 gpu_metallic = static_cast<f32>(material_data[pixel * 4u + 1u]) / 255.0f;
            const f32 gpu_ao = static_cast<f32>(material_data[pixel * 4u + 2u]) / 255.0f;
            max_material_error =
                std::max({max_material_error, std::abs(gpu_roughness - cpu.material.x),
                          std::abs(gpu_metallic - cpu.material.y),
                          std::abs(gpu_ao - cpu.material.z)});
            const Vec3 gpu_normal{
                half_to_float(static_cast<u16>(normal_data[normal_offset + 0u]) |
                              (static_cast<u32>(normal_data[normal_offset + 1u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 2u]) |
                              (static_cast<u32>(normal_data[normal_offset + 3u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 4u]) |
                              (static_cast<u32>(normal_data[normal_offset + 5u]) << 8u))};
            const f32 normal_dot = dot(gpu_normal, cpu.normal.xyz());
            if (normal_dot < max_normal_dot) {
                max_normal_dot = normal_dot;
                worst_normal_x = x;
                worst_normal_y = y;
            }
            const f32 gpu_depth = std::bit_cast<f32>(
                static_cast<u32>(depth_data[pixel * 4u + 0u]) |
                (static_cast<u32>(depth_data[pixel * 4u + 1u]) << 8u) |
                (static_cast<u32>(depth_data[pixel * 4u + 2u]) << 16u) |
                (static_cast<u32>(depth_data[pixel * 4u + 3u]) << 24u));
            max_depth_error = std::max(max_depth_error, std::abs(gpu_depth - cpu.depth));
            const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 0u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 1u]) << 8u)));
            const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 2u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 3u]) << 8u)));
            CHECK_NEAR(gpu_velocity_x, 0.0f, 1.0e-6f);
            CHECK_NEAR(gpu_velocity_y, 0.0f, 1.0e-6f);
        }
    }
    CHECK(compared != 0u);
    // sRGB/UNORM8 quantisation, half-float normals and the 24-bit depth key are the only
    // differences; the pipeline writes the same values as the CPU reference.
    CHECK(max_albedo_error <= 1.5f / 255.0f);
    CHECK(max_material_error <= 1.0f / 255.0f + 1.0e-5f);
    CHECK(max_normal_dot >= 0.9995f);
    // Two 24-bit quanta: the GPU quantises the same perspective-correct z after a
    // different fused-multiply order than the CPU reference. The measured value is 1.19e-7
    // (two quanta); compare it against exact D32 in the mesh-capture test instead.
    CHECK(max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    std::printf("    GPU GBuffer %ux%u: %u pixels, albedo %.4g, material %.4g, normal dot %.6f "
                "at (%u,%u), depth %.3g\n",
                width, height, compared, static_cast<double>(max_albedo_error),
                static_cast<double>(max_material_error), static_cast<double>(max_normal_dot),
                worst_normal_x, worst_normal_y, static_cast<double>(max_depth_error));
}

TEST_CASE(strata_sw_gpu_visibility_gbuffer_samples_textures) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_visibility_gbuffer_samples_textures");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !device.capabilities().descriptor_indexing ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_visibility_gbuffer_samples_textures: unsupported\n");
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

    const std::array<StrataSwTexture, 3> cpu_textures = make_test_textures();
    std::vector<u32> slots;
    REQUIRE(pass.set_textures(cpu_textures, &slots));
    REQUIRE(slots.size() == 3u);

    StrataSwMaterial material;
    material.base_color = {0.55f, 0.42f, 0.30f, 1.0f};
    material.params = {0.10f, 0.55f, 1.0f, 1.0f};
    material.albedo_texture = slots[0];
    material.normal_texture = slots[1];
    material.orm_texture = slots[2];
    material.flags = kStrataSwMaterialNormalMap | kStrataSwMaterialOcclusion;
    material.normal_scale = 1.0f;
    material.occlusion_strength = 1.0f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    std::vector<StrataSwTriangle> triangles;
    for (u32 index = 0; index < 3u; ++index) {
        const f32 x0 = 2.0f + static_cast<f32>(index) * 14.0f;
        StrataSwTriangle triangle =
            screen_triangle_px(x0, 2.0f, x0 + 12.0f, 3.0f, x0 + 2.0f, 28.0f, width, height,
                               0.2f + 0.15f * static_cast<f32>(index), index);
        triangle.normal[0] = {0.0f, 0.0f, 1.0f};
        triangle.normal[1] = {0.2f, 0.3f, 0.9327379f};
        triangle.normal[2] = {-0.3f, 0.1f, 0.9486833f};
        triangle.uv[0] = {0.0f, 0.0f};
        triangle.uv[1] = {1.0f, 0.0f};
        triangle.uv[2] = {0.0f, 1.0f};
        triangle.material_id = 0u;
        triangles.push_back(triangle);
    }
    REQUIRE(pass.set_materials(materials));
    // Camera motion only: the primitive positions do not change, so the previous clip
    // positions come from the previous view-projection.
    const Mat4 prev_view = Mat4::translation(Vec3{-0.03f, 0.02f, 0.0f});
    REQUIRE(pass.set_triangles(triangles, Mat4::identity(), &prev_view));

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

    const u64 albedo_bytes = static_cast<u64>(width) * height * 4u;
    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    const u64 velocity_bytes = static_cast<u64>(width) * height * 4u;
    auto albedo_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    auto normal_staging = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    auto material_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    auto velocity_staging = device.create_buffer(nullptr, velocity_bytes, rhi::BufferUsage::Staging);
    auto depth_staging = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    REQUIRE(albedo_staging != nullptr);
    REQUIRE(normal_staging != nullptr);
    REQUIRE(material_staging != nullptr);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);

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
    }));
    REQUIRE(recorded);

    std::vector<u8> albedo_data(static_cast<usize>(albedo_bytes));
    std::vector<u8> normal_data(static_cast<usize>(normal_bytes));
    std::vector<u8> material_data(static_cast<usize>(albedo_bytes));
    std::vector<u8> velocity_data(static_cast<usize>(velocity_bytes));
    std::vector<u8> depth_data(static_cast<usize>(albedo_bytes));
    REQUIRE(albedo_staging->read(albedo_data.data(), albedo_bytes));
    REQUIRE(normal_staging->read(normal_data.data(), normal_bytes));
    REQUIRE(material_staging->read(material_data.data(), albedo_bytes));
    REQUIRE(velocity_staging->read(velocity_data.data(), velocity_bytes));
    REQUIRE(depth_staging->read(depth_data.data(), albedo_bytes));

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.prev_view_projection = prev_view;
    view.has_previous_view = true;
    // The GPU material stores descriptor-array slots; the CPU span is indexed 0..2.
    StrataSwMaterial cpu_material = material;
    cpu_material.albedo_texture = 0u;
    cpu_material.normal_texture = 1u;
    cpu_material.orm_texture = 2u;
    const std::array<StrataSwMaterial, 1> cpu_materials = {cpu_material};
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(triangles, view);
    const StrataSwGbuffer cpu_gbuffer = strata_sw_resolve_gbuffer_cpu(
        cpu_image, triangles, cpu_materials, view, cpu_textures);
    REQUIRE(cpu_gbuffer.valid());
    CHECK(cpu_gbuffer.stats.missing_albedo == 0u);
    CHECK(cpu_gbuffer.stats.missing_normal == 0u);
    CHECK(cpu_gbuffer.stats.missing_orm == 0u);

    u32 compared = 0;
    f32 max_albedo_error = 0.0f;
    f32 max_material_error = 0.0f;
    f32 max_normal_dot = 1.0f;
    f32 max_velocity_error = 0.0f;
    f32 max_depth_error = 0.0f;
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
            const f32 gpu_albedo[3] = {
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 0u]) / 255.0f),
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 1u]) / 255.0f),
                renderer::pbr::srgb_to_linear(static_cast<f32>(albedo_data[pixel * 4u + 2u]) / 255.0f)};
            max_albedo_error = std::max({max_albedo_error,
                                         std::abs(gpu_albedo[0] - cpu.albedo.x),
                                         std::abs(gpu_albedo[1] - cpu.albedo.y),
                                         std::abs(gpu_albedo[2] - cpu.albedo.z)});
            const f32 gpu_roughness = static_cast<f32>(material_data[pixel * 4u + 0u]) / 255.0f;
            const f32 gpu_metallic = static_cast<f32>(material_data[pixel * 4u + 1u]) / 255.0f;
            const f32 gpu_ao = static_cast<f32>(material_data[pixel * 4u + 2u]) / 255.0f;
            max_material_error =
                std::max({max_material_error, std::abs(gpu_roughness - cpu.material.x),
                          std::abs(gpu_metallic - cpu.material.y),
                          std::abs(gpu_ao - cpu.material.z)});
            const Vec3 gpu_normal{
                half_to_float(static_cast<u16>(normal_data[normal_offset + 0u]) |
                              (static_cast<u32>(normal_data[normal_offset + 1u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 2u]) |
                              (static_cast<u32>(normal_data[normal_offset + 3u]) << 8u)),
                half_to_float(static_cast<u16>(normal_data[normal_offset + 4u]) |
                              (static_cast<u32>(normal_data[normal_offset + 5u]) << 8u))};
            max_normal_dot = std::min(max_normal_dot, dot(gpu_normal, cpu.normal.xyz()));
            const f32 gpu_depth = std::bit_cast<f32>(
                static_cast<u32>(depth_data[pixel * 4u + 0u]) |
                (static_cast<u32>(depth_data[pixel * 4u + 1u]) << 8u) |
                (static_cast<u32>(depth_data[pixel * 4u + 2u]) << 16u) |
                (static_cast<u32>(depth_data[pixel * 4u + 3u]) << 24u));
            max_depth_error = std::max(max_depth_error, std::abs(gpu_depth - cpu.depth));
            const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 0u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 1u]) << 8u)));
            const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                velocity_data[pixel * 4u + 2u] |
                (static_cast<u32>(velocity_data[pixel * 4u + 3u]) << 8u)));
            max_velocity_error =
                std::max({max_velocity_error, std::abs(gpu_velocity_x - cpu.velocity.x),
                          std::abs(gpu_velocity_y - cpu.velocity.y)});
        }
    }
    CHECK(compared != 0u);
    CHECK(max_albedo_error <= 3.5f / 255.0f);
    CHECK(max_material_error <= 2.0f / 255.0f);
    CHECK(max_normal_dot >= 0.999f);
    // Two 24-bit quanta: the GPU quantises the same perspective-correct z after a
    // different fused-multiply order than the CPU reference. The measured value is 1.19e-7
    // (two quanta); compare it against exact D32 in the mesh-capture test instead.
    CHECK(max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    CHECK(max_velocity_error <= 1.0e-3f);
    std::printf("    GPU textured GBuffer %ux%u: %u pixels, albedo %.4g, material %.4g, "
                "normal dot %.6f, depth %.3g, velocity %.3g\n",
                width, height, compared, static_cast<double>(max_albedo_error),
                static_cast<double>(max_material_error), static_cast<double>(max_normal_dot),
                static_cast<double>(max_depth_error), static_cast<double>(max_velocity_error));
}

TEST_CASE(strata_sw_gpu_visibility_gbuffer_skinned_wpo_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_visibility_gbuffer_skinned_wpo_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_visibility_gbuffer_skinned_wpo_matches_cpu: unsupported\n");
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

    StrataSwSkinPalette current = StrataSwSkinPalette::identity();
    current.bone_count = 2u;
    current.bones[0] = Mat4::translation({0.10f, 0.0f, 0.0f});
    current.bones[1] = Mat4::translation({0.0f, 0.10f, 0.0f});
    StrataSwSkinPalette previous = StrataSwSkinPalette::identity();
    previous.bone_count = 2u;
    previous.bones[0] = Mat4::translation({-0.10f, 0.0f, 0.0f});
    previous.bones[1] = Mat4::translation({0.0f, -0.10f, 0.0f});
    const std::array<StrataSwSkinPalette, 2> palettes = {current, previous};
    REQUIRE(pass.set_skin_palettes(palettes));
    CHECK(pass.skin_palette_count() == 2u);

    // A full table is still rejected while the populated table stays live.
    std::vector<StrataSwSkinPalette> too_many(kStrataSwMaxSkinPalettes + 1u);
    CHECK(!pass.set_skin_palettes(too_many));
    CHECK(pass.skin_palette_count() == 2u);

    StrataSwTriangle triangle =
        screen_triangle_px(6.0f, 4.0f, 58.0f, 6.0f, 8.0f, 44.0f, width, height, 0.35f, 0u);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTrianglePreviousPosition |
                     kStrataSwTriangleWorldPositionOffset;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = 1u;
    triangle.wpo_offset = {0.02f, 0.0f, 0.0f};
    triangle.wpo_prev_offset = {-0.02f, 0.0f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.skin_joints[corner] = {0.0f, 1.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {0.5f, 0.5f, 0.0f, 0.0f};
        // The primitive moved between frames; the previous vertex position must win over the
        // current bind position inside the skinned/WPO previous vertex stage.
        triangle.prev_position[corner] =
            triangle.position[corner] + Vec3{0.04f, -0.03f, 0.02f};
    }
    StrataSwMaterial material;
    material.base_color = {0.4f, 0.5f, 0.6f, 1.0f};
    material.params = {0.2f, 0.7f, 1.0f, 1.0f};
    const std::array<StrataSwMaterial, 1> materials = {material};
    const std::array<StrataSwTriangle, 1> one = {triangle};
    const Mat4 view_projection = Mat4::identity();
    // A distinct previous view, so the test also exercises the view-projection half of the
    // previous-frame transform instead of only the primitive/palette/WPO delta.
    const Mat4 previous_view_projection = Mat4::translation({0.06f, -0.035f, 0.0f});
    REQUIRE(pass.set_materials(materials));
    REQUIRE(pass.set_triangles(one, view_projection, &previous_view_projection));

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
        if (!recorded) {
            return false;
        }
        return velocity_staging->read(velocity_data.data(), velocity_bytes) &&
               depth_staging->read(depth_data.data(), depth_bytes);
    };

    REQUIRE(record_frame());
    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.has_previous_view = true;
    view.prev_view_projection = previous_view_projection;
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(one, view, {}, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, one, materials, view, {}, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);

    struct Parity {
        u32 id_mismatches = 0u;
        u32 depth_mismatches = 0u;
        u32 compared = 0u;
        f32 max_velocity_error = 0.0f;
        f32 max_depth_error = 0.0f;
        bool saw_velocity = false;
    };
    const auto compare_targets = [&](const StrataSwImage& image,
                                     const StrataSwImage& gpu,
                                     const StrataSwGbuffer& gbuffer) {
        Parity parity;
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const u64 cpu_key = image.key_at(x, y);
                const u64 gpu_key = gpu.key_at(x, y);
                if (strata_sw_key_triangle(cpu_key) != strata_sw_key_triangle(gpu_key)) {
                    ++parity.id_mismatches;
                    continue;
                }
                if (strata_sw_key_triangle(cpu_key) == 0u) {
                    continue;
                }
                const u32 cpu_depth_key = strata_sw_key_depth(cpu_key);
                const u32 gpu_depth_key = strata_sw_key_depth(gpu_key);
                const u32 depth_delta = cpu_depth_key > gpu_depth_key
                                            ? cpu_depth_key - gpu_depth_key
                                            : gpu_depth_key - cpu_depth_key;
                if (depth_delta > 1u) {
                    ++parity.depth_mismatches;
                }
                const StrataSwGbufferPixel& cpu = gbuffer.at(x, y);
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
                const usize pixel = static_cast<usize>(y) * width + x;
                const f32 gpu_velocity_x = half_to_float(static_cast<u16>(
                    velocity_data[pixel * 4u + 0u] |
                    (static_cast<u32>(velocity_data[pixel * 4u + 1u]) << 8u)));
                const f32 gpu_velocity_y = half_to_float(static_cast<u16>(
                    velocity_data[pixel * 4u + 2u] |
                    (static_cast<u32>(velocity_data[pixel * 4u + 3u]) << 8u)));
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
    const Parity parity = compare_targets(cpu_image, gpu_image, cpu_gbuffer);
    CHECK(parity.id_mismatches == 0u);
    CHECK(parity.depth_mismatches == 0u);
    CHECK(parity.compared != 0u);
    CHECK(parity.saw_velocity);
    CHECK(parity.max_velocity_error <= 1.0e-3f);
    CHECK(parity.max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
    std::printf("    GPU skinned/WPO %ux%u: %u compared, depth mismatches %u, velocity %.3g, "
                "depth %.3g\n",
                width, height, parity.compared, parity.depth_mismatches,
                static_cast<double>(parity.max_velocity_error),
                static_cast<double>(parity.max_depth_error));

    // The empty table is accepted and falls back to the bind pose; it must remain usable after a
    // real re-record, not merely report a zero count.
    REQUIRE(pass.set_skin_palettes({}));
    CHECK(pass.skin_palette_count() == 0u);
    REQUIRE(record_frame());
    StrataSwImage empty_gpu_image;
    REQUIRE(pass.readback(0u, empty_gpu_image));
    REQUIRE(empty_gpu_image.valid());
    const StrataSwImage empty_cpu_image =
        strata_sw_rasterize_cpu(one, view, {}, {}, {});
    const StrataSwGbuffer empty_cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(empty_cpu_image, one, materials, view, {}, {});
    REQUIRE(empty_cpu_gbuffer.valid());
    const Parity empty_parity =
        compare_targets(empty_cpu_image, empty_gpu_image, empty_cpu_gbuffer);
    CHECK(empty_parity.id_mismatches == 0u);
    CHECK(empty_parity.depth_mismatches == 0u);
    CHECK(empty_parity.compared != 0u);
    CHECK(empty_parity.max_velocity_error <= 1.0e-3f);
    CHECK(empty_parity.max_depth_error <= 2.0f / static_cast<f32>(kStrataSwDepthMax));
}
