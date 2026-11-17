// test_strata_sw_per_item_skin.cpp - opt-in per-item compact skin records for the Strata software
// visibility bridge.
//
// Whale's own Strata bridge layout (docs/strata-visibility-shading.md §8,
// docs/known-gaps.md:52-57). No code was copied. Closes the documented per-item-record gap.
//
// The new layout is deliberately opt-in (StrataSwPassDesc::per_item_skin_records). These cases
// pin the three properties that make it safe, plus end-to-end GPU velocity parity:
//   * one 432-byte record per distinct (cluster/item, skin-input payload) group, never one per
//     item when the item's triangles have different corners (a single record cannot hold them);
//   * a fully static scene uploads no skin/side tables and no dummy record;
//   * the side table is dense and every slot is inside the record table, so the raster's existing
//     bounds guards cannot read out of range.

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
#include <cmath>
#include <cstdio>
#include <set>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

// One skinned/WPO triangle with the same input payload on each call. The screen footprint is
// fixed; only the fields the skin record stores are set here.
StrataSwTriangle skinned_triangle_px(f32 ax, f32 ay, f32 bx, f32 by, f32 cx, f32 cy, u32 width,
                                     u32 height, f32 depth, u32 cluster) {
    StrataSwTriangle triangle =
        screen_triangle_px(ax, ay, bx, by, cx, cy, width, height, depth, cluster);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset |
                     kStrataSwTrianglePreviousPosition;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = 0u;
    triangle.wpo_offset = {0.01f, 0.0f, 0.0f};
    triangle.wpo_prev_offset = {0.005f, 0.0f, 0.0f};
    for (u32 corner = 0u; corner < 3u; ++corner) {
        triangle.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
        triangle.prev_position[corner] = triangle.position[corner];
    }
    return triangle;
}

} // namespace

TEST_CASE(strata_sw_per_item_skin_groups_identical_item_geometry) {
    constexpr u32 width = 32u;
    constexpr u32 height = 32u;
    // Five triangles of one item with identical skin inputs: one shared record, dense side map.
    std::vector<StrataSwTriangle> triangles;
    for (u32 i = 0u; i < 5u; ++i) {
        triangles.push_back(skinned_triangle_px(2.0f, 2.0f, 20.0f, 3.0f, 3.0f, 20.0f, width,
                                                height, 0.35f, 7u));
    }
    u32 record_count = 0u;
    const std::vector<u32> side =
        strata_sw_build_per_item_skin_index_table(triangles, false, &record_count);
    REQUIRE(side.size() == triangles.size());
    CHECK(record_count == 1u);
    for (u32 slot : side) {
        CHECK(slot == 0u);
    }

    // A second item with coincidentally identical geometry must NOT share the first item's slot:
    // the item/cluster id is part of the grouping key.
    triangles.push_back(skinned_triangle_px(2.0f, 2.0f, 20.0f, 3.0f, 3.0f, 20.0f, width, height,
                                            0.35f, 8u));
    const std::vector<u32> two_items =
        strata_sw_build_per_item_skin_index_table(triangles, false, &record_count);
    REQUIRE(two_items.size() == triangles.size());
    CHECK(record_count == 2u);
    CHECK(two_items[5] != two_items[0]);

    // Different corners in the SAME item cannot share a record: the 432-byte record holds only
    // three bind positions and the raster writes only three clip positions into it. Sharing would
    // race and feed one triangle the other's clip positions. This is the honest deviation from a
    // literal one-record-per-item layout.
    triangles[1] = skinned_triangle_px(2.0f, 2.0f, 18.0f, 4.0f, 4.0f, 18.0f, width, height,
                                       0.35f, 7u);
    const std::vector<u32> distinct =
        strata_sw_build_per_item_skin_index_table(triangles, false, &record_count);
    REQUIRE(distinct.size() == triangles.size());
    CHECK(record_count == 3u);
    CHECK(distinct[0] == distinct[2]);
    CHECK(distinct[1] != distinct[0]);

    // A static triangle keeps the sentinel and pays no record, even inside a positional item.
    triangles[2].flags = 0u;
    const std::vector<u32> mixed =
        strata_sw_build_per_item_skin_index_table(triangles, false, &record_count);
    REQUIRE(mixed.size() == triangles.size());
    CHECK(mixed[2] == kStrataSwNoSkinRecord);
    CHECK(record_count == 3u);
}

TEST_CASE(strata_sw_per_item_skin_static_scene_reports_no_records) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_per_item_skin_static_scene_reports_no_records");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_per_item_skin_static_scene: compute/storage image "
                    "unavailable\n");
        return;
    }
    constexpr u32 width = 32u;
    constexpr u32 height = 24u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.per_item_skin_records = true;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());
    CHECK(pass.per_item_skin_records());
    CHECK(pass.skin_record_count() == 0u);

    const u64 target = static_cast<u64>(width) * height * 2u * sizeof(u32);
    const u64 palette = (2u + kStrataSwMaxSkinBones) * sizeof(Mat4);
    CHECK(pass.visibility_bytes() == target + palette);

    std::array<StrataSwTriangle, 3> triangles = {
        screen_triangle_px(2.0f, 2.0f, 12.0f, 2.0f, 2.0f, 12.0f, width, height, 0.4f, 0u),
        screen_triangle_px(14.0f, 2.0f, 24.0f, 2.0f, 14.0f, 12.0f, width, height, 0.5f, 1u),
        screen_triangle_px(26.0f, 2.0f, 30.0f, 2.0f, 26.0f, 12.0f, width, height, 0.6f, 2u)};
    // No skin bytes and no side-table bytes: no dummy record is uploaded for a static scene.
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.skin_record_count() == 0u);
    CHECK(pass.visibility_bytes() == target + 3u * kStrataSwTriangleRecordBytes + palette);

    // One positional triangle of each of two items: two records and one side entry per triangle.
    triangles[0].flags = kStrataSwTriangleSkinned;
    triangles[1].flags = kStrataSwTriangleWorldPositionOffset;
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.skin_record_count() == 2u);
    CHECK(pass.visibility_bytes() == target + 3u * kStrataSwTriangleRecordBytes + palette +
                                          2u * kStrataSwSkinRecordBytes +
                                          3u * kStrataSwSkinIndexBytes);

    // Returning to a static scene releases both tables again (no stale dummy survives).
    triangles[0].flags = 0u;
    triangles[1].flags = 0u;
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.skin_record_count() == 0u);
    CHECK(pass.visibility_bytes() == target + 3u * kStrataSwTriangleRecordBytes + palette);

    // The default layout is untouched: it still keeps one never-read record and sentinel entry.
    desc.per_item_skin_records = false;
    StrataSwPass legacy;
    REQUIRE(legacy.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    CHECK(!legacy.per_item_skin_records());
    CHECK(legacy.skin_record_count() == 1u);
    CHECK(legacy.visibility_bytes() == target + kStrataSwSkinRecordBytes +
                                           kStrataSwSkinIndexBytes + palette);
    REQUIRE(legacy.set_triangles(triangles, Mat4::identity()));
    CHECK(legacy.skin_record_count() == 1u);
    CHECK(legacy.visibility_bytes() == target + 3u * kStrataSwTriangleRecordBytes + palette +
                                           kStrataSwSkinRecordBytes + kStrataSwSkinIndexBytes);
}

TEST_CASE(strata_sw_per_item_skin_side_table_is_dense_and_bounded) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    std::vector<StrataSwTriangle> triangles = {
        skinned_triangle_px(1.0f, 1.0f, 8.0f, 1.0f, 1.0f, 8.0f, width, height, 0.4f, 0u),
        screen_triangle_px(4.0f, 4.0f, 14.0f, 4.0f, 4.0f, 14.0f, width, height, 0.5f, 0u),
        skinned_triangle_px(9.0f, 1.0f, 15.0f, 1.0f, 9.0f, 8.0f, width, height, 0.6f, 0u),
        skinned_triangle_px(1.0f, 1.0f, 8.0f, 1.0f, 1.0f, 8.0f, width, height, 0.4f, 0u)};
    u32 record_count = 0u;
    const std::vector<u32> side =
        strata_sw_build_per_item_skin_index_table(triangles, false, &record_count);
    REQUIRE(side.size() == triangles.size());
    CHECK(record_count == 2u);
    CHECK(side[0] == 0u);
    CHECK(side[1] == kStrataSwNoSkinRecord);
    CHECK(side[2] == 1u);
    CHECK(side[3] == side[0]);

    // Every emitted slot is in range and the used set is exactly [0, record_count): no holes,
    // so the raster's `slot >= skins.length()` guard never has to hide a bad upload.
    std::set<u32> used;
    for (u32 slot : side) {
        if (slot == kStrataSwNoSkinRecord) {
            continue;
        }
        CHECK(slot < record_count);
        CHECK(strata_sw_resolve_skin_record(slot, record_count) == slot);
        used.insert(slot);
    }
    CHECK(used.size() == record_count);
    for (u32 slot = 0u; slot < record_count; ++slot) {
        CHECK(used.count(slot) == 1u);
    }
    // Defensive fallbacks the shaders rely on are unchanged.
    CHECK(strata_sw_resolve_skin_record(kStrataSwNoSkinRecord, record_count) ==
          kStrataSwNoSkinRecord);
    CHECK(strata_sw_resolve_skin_record(record_count, record_count) == kStrataSwNoSkinRecord);
}

TEST_CASE(strata_sw_gpu_per_item_skin_velocity_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_per_item_skin_velocity_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image ||
        !renderer::gbuffer_formats_supported(device)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_per_item_skin_velocity: unsupported\n");
        return;
    }

    constexpr u32 width = 64u;
    constexpr u32 height = 48u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    desc.per_item_skin_records = true;
    StrataSwPass pass;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 1u;
    palette.bones[0] = Mat4::translation({0.05f, 0.0f, 0.0f});
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};
    REQUIRE(pass.set_skin_palettes(palettes));

    // Two identical triangles of one item: the per-item layout must bank one shared record while
    // the two TriangleRecords still rasterise independently (same footprint, lower id wins).
    StrataSwTriangle triangle =
        skinned_triangle_px(6.0f, 4.0f, 58.0f, 6.0f, 8.0f, 44.0f, width, height, 0.35f, 3u);
    const std::array<StrataSwTriangle, 2> triangles = {triangle, triangle};

    StrataSwMaterial material;
    material.base_color = {0.4f, 0.5f, 0.6f, 1.0f};
    const std::array<StrataSwMaterial, 1> materials = {material};
    REQUIRE(pass.set_materials(materials));

    const Mat4 view_projection = Mat4::identity();
    const Mat4 previous_view_projection = Mat4::translation({-0.09f, 0.05f, 0.0f});
    REQUIRE(pass.set_triangles(triangles, view_projection, &previous_view_projection));
    CHECK(pass.skin_record_count() == 1u);
    CHECK(pass.visibility_bytes() ==
          static_cast<u64>(width) * height * 2u * sizeof(u32) +
              2u * kStrataSwTriangleRecordBytes + (2u + kStrataSwMaxSkinBones) * sizeof(Mat4) +
              kStrataSwSkinRecordBytes + 2u * kStrataSwSkinIndexBytes);

    renderer::GBufferTextureDescs texture_descs = renderer::gbuffer_texture_descs(width, height);
    texture_descs.velocity.usage = texture_descs.velocity.usage | rhi::TextureUsage::TransferSrc;
    texture_descs.depth.usage = texture_descs.depth.usage | rhi::TextureUsage::TransferSrc;
    std::unique_ptr<rhi::Texture> albedo = device.create_texture(texture_descs.albedo);
    std::unique_ptr<rhi::Texture> normal = device.create_texture(texture_descs.normal);
    std::unique_ptr<rhi::Texture> material_texture = device.create_texture(texture_descs.material);
    std::unique_ptr<rhi::Texture> velocity = device.create_texture(texture_descs.velocity);
    std::unique_ptr<rhi::Texture> depth = device.create_texture(texture_descs.depth);
    REQUIRE(albedo && normal && material_texture && velocity && depth);

    const u64 pixel_bytes = static_cast<u64>(width) * height * 4u;
    auto velocity_staging = device.create_buffer(nullptr, pixel_bytes, rhi::BufferUsage::Staging);
    auto depth_staging = device.create_buffer(nullptr, pixel_bytes, rhi::BufferUsage::Staging);
    REQUIRE(velocity_staging != nullptr);
    REQUIRE(depth_staging != nullptr);
    std::vector<u8> velocity_data(static_cast<usize>(pixel_bytes));
    std::vector<u8> depth_data(static_cast<usize>(pixel_bytes));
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
    REQUIRE(velocity_staging->read(velocity_data.data(), pixel_bytes));
    REQUIRE(depth_staging->read(depth_data.data(), pixel_bytes));

    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.has_previous_view = true;
    view.prev_view_projection = previous_view_projection;
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(triangles, view, {}, {}, palettes);
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, triangles, materials, view, {}, palettes);
    REQUIRE(cpu_image.valid());
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(cpu_gbuffer.stats.covered != 0u);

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
                interior = interior && strata_sw_key_triangle(cpu_image.key_at(
                                           static_cast<u32>(static_cast<f32>(x) + offset.x),
                                           static_cast<u32>(static_cast<f32>(y) + offset.y))) != 0u;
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
    std::printf("    GPU per-item skin velocity %ux%u: %u compared, velocity %.3g, depth %.3g\n",
                width, height, compared, static_cast<double>(max_velocity_error),
                static_cast<double>(max_depth_error));
}
