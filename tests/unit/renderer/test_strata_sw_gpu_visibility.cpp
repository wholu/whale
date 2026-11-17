// test_strata_sw_gpu_visibility.cpp - part of the Strata software-raster GPU test suite, split out of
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

TEST_CASE(strata_sw_gpu_visibility_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_visibility_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_visibility_matches_cpu: compute/storage image unavailable\n");
        return;
    }
    const std::vector<u8> clear_code = read_effect_spirv("strata_sw_clear.comp.spv");
    const std::vector<u8> raster_code = read_effect_spirv("strata_sw_raster.comp.spv");
    const std::vector<u8> resolve_code = read_effect_spirv("strata_sw_resolve.comp.spv");
    const std::vector<u8> preview_code = read_effect_spirv("strata_sw_preview.frag.spv");
    REQUIRE(!clear_code.empty());
    REQUIRE(!raster_code.empty());
    REQUIRE(!resolve_code.empty());
    REQUIRE(!preview_code.empty());

    constexpr u32 width = 64u;
    constexpr u32 height = 64u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    std::vector<StrataSwTriangle> triangles;
    triangles.push_back(
        screen_triangle_px(2.0f, 2.0f, 30.0f, 2.0f, 2.0f, 30.0f, width, height, 0.25f, 1u,
                           0x00FF4040u));
    triangles.push_back(
        screen_triangle_px(34.0f, 2.0f, 62.0f, 2.0f, 34.0f, 30.0f, width, height, 0.50f, 2u,
                           0x0040FF40u));
    // Depth tie against triangle 0; id 0 must win.
    triangles.push_back(
        screen_triangle_px(6.0f, 6.0f, 26.0f, 6.0f, 6.0f, 26.0f, width, height, 0.25f, 3u,
                           0x004040FFu));
    // Backface (reversed winding).
    StrataSwTriangle backface =
        screen_triangle_px(40.0f, 40.0f, 40.0f, 60.0f, 60.0f, 40.0f, width, height, 0.10f, 4u);
    triangles.push_back(backface);
    // Off-screen.
    triangles.push_back(
        screen_triangle_px(-20.0f, -20.0f, -8.0f, -20.0f, -20.0f, -8.0f, width, height, 0.30f,
                           5u));
    // Sub-pixel triangle at pixel (50, 10).
    triangles.push_back(
        screen_triangle_px(50.10f, 10.10f, 50.25f, 10.12f, 50.12f, 10.28f, width, height, 0.75f,
                           6u));

    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
    REQUIRE(recorded);

    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(cpu_image.valid());

    u32 mismatches = 0;
    u32 depth_mismatches = 0;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u64 cpu_key = cpu_image.key_at(x, y);
            const u64 gpu_key = gpu_image.key_at(x, y);
            const u32 cpu_triangle = strata_sw_key_triangle(cpu_key);
            const u32 gpu_triangle = strata_sw_key_triangle(gpu_key);
            if (cpu_triangle != gpu_triangle) {
                ++mismatches;
                continue;
            }
            if (cpu_triangle != 0u) {
                const u32 cpu_depth = strata_sw_key_depth(cpu_key);
                const u32 gpu_depth = strata_sw_key_depth(gpu_key);
                const u32 delta = cpu_depth > gpu_depth ? cpu_depth - gpu_depth
                                                        : gpu_depth - cpu_depth;
                if (delta > 1u) {
                    ++depth_mismatches;
                }
                CHECK(cpu_image.cluster_at(x, y) == gpu_image.cluster_at(x, y));
            }
        }
    }
    CHECK(mismatches == 0u);
    CHECK(depth_mismatches == 0u);
    CHECK(gpu_image.stats.covered == cpu_image.stats.covered);
    CHECK(gpu_image.stats.subpixel == 1u);
    CHECK(cpu_image.stats.subpixel == 1u);
    CHECK(gpu_image.stats.fragments != 0u);
    std::printf("    GPU %ux%u: %u triangles, %u fragments, %u covered, %u subpixel\n", width,
                height, gpu_image.stats.triangles, gpu_image.stats.fragments,
                gpu_image.stats.covered, gpu_image.stats.subpixel);
}

TEST_CASE(strata_sw_gpu_alpha_cutout_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_alpha_cutout_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_alpha_cutout: compute/storage image unavailable\n");
        return;
    }
    if (!gpu.device().capabilities().descriptor_indexing) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_alpha_cutout: no descriptor indexing\n");
        return;
    }

    constexpr u32 width = 64u;
    constexpr u32 height = 64u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    // A full-screen quad tilted in depth so clip w varies across it: screen-linear interpolation
    // would move the cutout, the perspective-correct weights must not.
    const Mat4 view_projection =
        Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
        Mat4::look_at_rh(Vec3{0.0f, 0.0f, 3.0f}, Vec3{0.0f, 0.0f, 0.0f},
                         Vec3{0.0f, 1.0f, 0.0f});
    StrataSwTriangle first;
    first.position[0] = {-1.0f, 0.7f, -0.6f};
    first.position[1] = {1.0f, 0.7f, 0.6f};
    first.position[2] = {-1.0f, -0.7f, -0.6f};
    first.uv[0] = {0.0f, 0.0f};
    first.uv[1] = {1.0f, 0.0f};
    first.uv[2] = {0.0f, 1.0f};
    first.material_id = 0u;
    StrataSwTriangle second;
    second.position[0] = {-1.0f, -0.7f, -0.6f};
    second.position[1] = {1.0f, 0.7f, 0.6f};
    second.position[2] = {1.0f, -0.7f, 0.6f};
    second.uv[0] = {0.0f, 1.0f};
    second.uv[1] = {1.0f, 0.0f};
    second.uv[2] = {1.0f, 1.0f};
    second.material_id = 0u;
    const std::vector<StrataSwTriangle> triangles = {first, second};

    const std::array<StrataSwTexture, 1> textures = {make_half_alpha_texture(4u)};
    std::vector<u32> texture_slots;
    REQUIRE(pass.set_textures(textures, &texture_slots));
    REQUIRE(texture_slots.size() == 1u);

    // A rejected replacement must not destroy the working table or leave the descriptor sets
    // pointing at freed textures. The invalid payload fails validation before any swap.
    StrataSwTexture invalid_texture;
    invalid_texture.width = 4u;
    invalid_texture.height = 4u; // no rgba payload -> valid() is false
    const std::array<StrataSwTexture, 1> invalid_textures = {invalid_texture};
    CHECK(!pass.set_textures(invalid_textures));
    CHECK(pass.valid());

    StrataSwMaterial gpu_material;
    gpu_material.base_color = {0.35f, 0.72f, 0.45f, 1.0f};
    gpu_material.flags = kStrataSwMaterialAlphaMask;
    gpu_material.alpha_texture = texture_slots[0];
    gpu_material.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> gpu_materials = {gpu_material};
    REQUIRE(pass.set_materials(gpu_materials));
    REQUIRE(pass.set_triangles(triangles, view_projection));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
    REQUIRE(recorded);

    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    view.view_projection = view_projection;
    StrataSwMaterial cpu_material = gpu_material;
    cpu_material.alpha_texture = 0u;
    const std::array<StrataSwMaterial, 1> cpu_materials = {cpu_material};
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(triangles, view, cpu_materials, textures);
    REQUIRE(cpu_image.valid());

    u32 mismatches = 0;
    u32 depth_mismatches = 0;
    u32 max_depth_delta = 0;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u64 cpu_key = cpu_image.key_at(x, y);
            const u64 gpu_key = gpu_image.key_at(x, y);
            if (strata_sw_key_triangle(cpu_key) != strata_sw_key_triangle(gpu_key)) {
                ++mismatches;
                continue;
            }
            if (strata_sw_key_triangle(cpu_key) != 0u) {
                const u32 delta = strata_sw_key_depth(cpu_key) > strata_sw_key_depth(gpu_key)
                                      ? strata_sw_key_depth(cpu_key) - strata_sw_key_depth(gpu_key)
                                      : strata_sw_key_depth(gpu_key) - strata_sw_key_depth(cpu_key);
                max_depth_delta = std::max(max_depth_delta, delta);
                // The strongly tilted quad amplifies float differences in the depth plane; the
                // visibility id stays exact, which is what alpha coverage depends on.
                if (delta > 4u) {
                    ++depth_mismatches;
                }
            }
        }
    }
    CHECK(mismatches == 0u);
    CHECK(depth_mismatches == 0u);
    CHECK(gpu_image.stats.covered == cpu_image.stats.covered);
    CHECK(gpu_image.stats.alpha_discarded == cpu_image.stats.alpha_discarded);
    CHECK(cpu_image.stats.alpha_discarded != 0u);
    CHECK(cpu_image.stats.covered != 0u);
    CHECK(cpu_image.stats.covered < width * height);

    // The resolve sees only surviving keys: a discarded fragment leaves the cleared GBuffer.
    const StrataSwGbuffer cpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(cpu_image, triangles, cpu_materials, view, textures);
    const StrataSwGbuffer gpu_gbuffer =
        strata_sw_resolve_gbuffer_cpu(gpu_image, triangles, cpu_materials, view, textures);
    REQUIRE(cpu_gbuffer.valid());
    REQUIRE(gpu_gbuffer.valid());
    CHECK(cpu_gbuffer.stats.covered == gpu_gbuffer.stats.covered);
    CHECK(cpu_gbuffer.stats.covered == cpu_image.stats.covered);
    for (u32 y = 0; y < height; y += 7u) {
        for (u32 x = 0; x < width; x += 7u) {
            const bool gpu_covered = strata_sw_key_triangle(gpu_image.key_at(x, y)) != 0u;
            if (!gpu_covered) {
                CHECK(gpu_gbuffer.at(x, y).depth >= 1.0f);
                CHECK(gpu_gbuffer.at(x, y).albedo.x == 0.0f);
            }
        }
    }
    std::printf("    GPU alpha 64x64: %u fragments, %u covered, %u cut; CPU/GPU mismatches %u, "
                "max depth delta %u\n",
                gpu_image.stats.fragments, gpu_image.stats.covered,
                gpu_image.stats.alpha_discarded, mismatches, max_depth_delta);
}

TEST_CASE(strata_sw_gpu_alpha_cut_covered_centre_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_alpha_cut_covered_centre_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_alpha_cut_covered_centre: compute/storage image "
                    "unavailable\n");
        return;
    }
    if (!gpu.device().capabilities().descriptor_indexing) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_alpha_cut_covered_centre: no descriptor indexing\n");
        return;
    }

    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    StrataSwTriangle triangle =
        screen_triangle_px(5.0f, 5.45f, 6.5f, 5.55f, 6.5f, 5.75f, width, height, 0.5f, 0u);
    triangle.uv[0] = {0.0f, 0.5f};
    triangle.uv[1] = {1.0f, 0.5f};
    triangle.uv[2] = {1.0f, 0.5f};
    const std::array<StrataSwTriangle, 1> triangles = {triangle};

    const std::array<StrataSwTexture, 1> textures = {make_half_alpha_texture(4u)};
    std::vector<u32> texture_slots;
    REQUIRE(pass.set_textures(textures, &texture_slots));
    REQUIRE(texture_slots.size() == 1u);
    StrataSwMaterial gpu_material;
    gpu_material.flags = kStrataSwMaterialAlphaMask;
    gpu_material.alpha_texture = texture_slots[0];
    gpu_material.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> gpu_materials = {gpu_material};
    REQUIRE(pass.set_materials(gpu_materials));
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
    REQUIRE(recorded);
    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    REQUIRE(gpu_image.valid());

    StrataSwView view;
    view.width = width;
    view.height = height;
    StrataSwMaterial cpu_material = gpu_material;
    cpu_material.alpha_texture = 0u;
    const std::array<StrataSwMaterial, 1> cpu_materials = {cpu_material};
    const StrataSwImage cpu_image =
        strata_sw_rasterize_cpu(triangles, view, cpu_materials, textures);
    REQUIRE(cpu_image.valid());

    CHECK(gpu_image.stats.alpha_discarded == 1u);
    CHECK(cpu_image.stats.alpha_discarded == 1u);
    CHECK(gpu_image.stats.covered == 0u);
    CHECK(cpu_image.stats.covered == 0u);
    CHECK(gpu_image.stats.subpixel == 0u);
    CHECK(cpu_image.stats.subpixel == 0u);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            CHECK(gpu_image.key_at(x, y) == cpu_image.key_at(x, y));
            CHECK(gpu_image.key_at(x, y) == strata_sw_empty_key());
        }
    }
}

TEST_CASE(strata_sw_gpu_resize_reallocates_the_visibility_buffers) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_resize_reallocates_the_visibility_buffers");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_resize: compute/storage image unavailable\n");
        return;
    }
    StrataSwPassDesc desc;
    desc.width = 32u;
    desc.height = 24u;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    const auto draw_and_read = [&](u32 width, u32 height) -> StrataSwImage {
        const std::array<StrataSwTriangle, 1> triangles = {
            screen_triangle_px(2.0f, 2.0f, static_cast<f32>(width) - 2.0f, 2.0f, 2.0f,
                               static_cast<f32>(height) - 2.0f, width, height, 0.4f, 1u)};
        CHECK(pass.set_triangles(triangles, Mat4::identity()));
        bool recorded = false;
        CHECK(gpu.device().submit_immediate(
            [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
        CHECK(recorded);
        StrataSwImage image;
        CHECK(pass.readback(0u, image));
        return image;
    };

    const StrataSwImage first = draw_and_read(32u, 24u);
    REQUIRE(first.valid());
    CHECK(first.width == 32u);
    CHECK(first.height == 24u);
    CHECK(first.stats.covered != 0u);
    const u64 first_bytes = pass.visibility_bytes();

    // The host calls resize from a graph rebuild after wait_idle(); rebuild both extents here.
    gpu.device().wait_idle();
    REQUIRE(pass.resize(48u, 32u));
    CHECK(pass.width() == 48u);
    CHECK(pass.height() == 32u);
    CHECK(pass.visibility_bytes() > first_bytes);

    const StrataSwImage second = draw_and_read(48u, 32u);
    REQUIRE(second.valid());
    CHECK(second.width == 48u);
    CHECK(second.height == 32u);
    CHECK(second.stats.covered != 0u);
    CHECK(second.stats.covered > first.stats.covered);

    // Re-requesting the current extent is a no-op.
    gpu.device().wait_idle();
    CHECK(pass.resize(48u, 32u));
    CHECK(pass.width() == 48u);
}

TEST_CASE(strata_sw_gpu_visibility_bytes_use_one_dummy_skin_record_for_static_scenes) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_visibility_bytes_use_one_dummy_skin_record_for_static_scenes");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_visibility_bytes: compute/storage image "
                    "unavailable\n");
        return;
    }
    constexpr u32 width = 32u;
    constexpr u32 height = 24u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    constexpr u64 kSkinRecordBytes = kStrataSwSkinRecordBytes;
    constexpr u64 kTriangleRecordBytes = kStrataSwTriangleRecordBytes;
    constexpr u64 kSkinIndexBytes = kStrataSwSkinIndexBytes;
    constexpr u64 kPaletteBytes = (2u + 128u) * sizeof(Mat4); // two view matrices + one 128-bone palette
    const u64 visibility_target = static_cast<u64>(width) * height * 2u * sizeof(u32);
    CHECK(pass.visibility_bytes() ==
          visibility_target + kSkinRecordBytes + kSkinIndexBytes + kPaletteBytes);

    std::array<StrataSwTriangle, 3> triangles = {
        screen_triangle_px(2.0f, 2.0f, 12.0f, 2.0f, 2.0f, 12.0f, width, height, 0.4f, 0u),
        screen_triangle_px(14.0f, 2.0f, 24.0f, 2.0f, 14.0f, 12.0f, width, height, 0.5f, 1u),
        screen_triangle_px(26.0f, 2.0f, 30.0f, 2.0f, 26.0f, 12.0f, width, height, 0.6f, 2u)};
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    const u64 triangle_table =
        static_cast<u64>(triangles.size()) * kTriangleRecordBytes;
    CHECK(pass.visibility_bytes() == visibility_target + triangle_table + kPaletteBytes +
                                         kSkinRecordBytes + kSkinIndexBytes);

    // One positional triangle among three static ones owns exactly one compact record. The side
    // table still has one u32 per submitted triangle so every positional index is represented.
    triangles[1].flags = kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset;
    triangles[1].skin_palette = 0u;
    u32 record_count = 0u;
    const std::vector<u32> index_table =
        strata_sw_build_skin_index_table(triangles, &record_count);
    REQUIRE(index_table.size() == triangles.size());
    CHECK(record_count == 1u);
    CHECK(index_table[0] == kStrataSwNoSkinRecord);
    CHECK(index_table[1] == 0u);
    CHECK(index_table[2] == kStrataSwNoSkinRecord);
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.visibility_bytes() == visibility_target + triangle_table + kPaletteBytes +
                                         kSkinRecordBytes +
                                         static_cast<u64>(triangles.size()) * kSkinIndexBytes);

    // Re-uploading a static list returns to the dummy record and the single sentinel index entry.
    triangles[1].flags = 0u;
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.visibility_bytes() == visibility_target + triangle_table + kPaletteBytes +
                                         kSkinRecordBytes + kSkinIndexBytes);
}

TEST_CASE(strata_sw_compact_skin_index_bounds_and_static_fallback) {
    static_assert(kStrataSwTriangleRecordBytes == 256u);
    static_assert(kStrataSwSkinRecordBytes == 432u);
    static_assert(kStrataSwSkinIndexBytes == 4u);
    CHECK(kStrataSwNoSkinRecord == 0xFFFFFFFFu);
    CHECK(strata_sw_resolve_skin_record(0u, 1u) == 0u);
    CHECK(strata_sw_resolve_skin_record(2u, 3u) == 2u);
    CHECK(strata_sw_resolve_skin_record(kStrataSwNoSkinRecord, 4u) == kStrataSwNoSkinRecord);
    CHECK(strata_sw_resolve_skin_record(3u, 3u) == kStrataSwNoSkinRecord);

    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    std::array<StrataSwTriangle, 3> triangles = {
        screen_triangle_px(1.0f, 1.0f, 8.0f, 1.0f, 1.0f, 8.0f, width, height, 0.4f, 0u),
        screen_triangle_px(4.0f, 4.0f, 14.0f, 4.0f, 4.0f, 14.0f, width, height, 0.5f, 1u),
        screen_triangle_px(9.0f, 1.0f, 15.0f, 1.0f, 9.0f, 8.0f, width, height, 0.6f, 2u)};
    u32 record_count = 0u;
    std::vector<u32> table = strata_sw_build_skin_index_table(triangles, &record_count);
    REQUIRE(table.size() == triangles.size());
    CHECK(record_count == 0u);
    for (u32 value : table) {
        CHECK(value == kStrataSwNoSkinRecord);
    }

    triangles[0].flags = kStrataSwTriangleWorldPositionOffset;
    triangles[2].flags = kStrataSwTriangleSkinned;
    table = strata_sw_build_skin_index_table(triangles, &record_count);
    REQUIRE(table.size() == triangles.size());
    // Compact numbering counts only positional triangles: the WPO at 0 is record 0, the static
    // triangle at 1 is absent, and the skinned triangle at 2 is record 1.
    CHECK(record_count == 2u);
    CHECK(table[0] == 0u);
    CHECK(table[1] == kStrataSwNoSkinRecord);
    CHECK(table[2] == 1u);

    // The bind-position fallback the out-of-range branch takes is the same one an absent palette
    // takes: a skinned triangle with no palette is bit-identical to its static form.
    for (StrataSwTriangle& triangle : triangles) {
        triangle.flags = kStrataSwTriangleSkinned;
        triangle.skin_palette = kStrataSwNoSkinPalette;
    }
    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage bind_image = strata_sw_rasterize_cpu(triangles, view);
    std::array<StrataSwTriangle, 3> static_triangles = triangles;
    for (StrataSwTriangle& triangle : static_triangles) {
        triangle.flags = 0u;
    }
    const StrataSwImage static_image = strata_sw_rasterize_cpu(static_triangles, view);
    REQUIRE(bind_image.valid());
    REQUIRE(static_image.valid());
    REQUIRE(bind_image.keys == static_image.keys);
    REQUIRE(bind_image.cluster == static_image.cluster);
}

TEST_CASE(strata_sw_gpu_readback_uses_the_recorded_slot) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_readback_uses_the_recorded_slot");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_readback_slot: compute/storage image unavailable\n");
        return;
    }
    StrataSwPassDesc desc;
    desc.width = 32u;
    desc.height = 24u;
    desc.frame_slots = 2u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.slot_count() == 2u);
    const std::array<StrataSwTriangle, 1> triangles = {
        screen_triangle_px(2.0f, 2.0f, 30.0f, 2.0f, 2.0f, 22.0f, 32u, 24u, 0.4f, 1u)};
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));

    // Record frame 1 -> slot 1 only. Slot 0 must stay cleared, and readback(1) must select the
    // slot the recorded frame wrote (end_frame() advances the device counter, so a caller that
    // reads device.frame_index() afterwards would pick slot 0).
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 1u); }));
    REQUIRE(recorded);

    StrataSwImage slot_one;
    REQUIRE(pass.readback(1u, slot_one));
    REQUIRE(slot_one.valid());
    CHECK(slot_one.stats.covered != 0u);

    StrataSwImage slot_zero;
    REQUIRE(pass.readback(0u, slot_zero));
    REQUIRE(slot_zero.valid());
    CHECK(slot_zero.stats.covered == 0u);
}

TEST_CASE(strata_sw_visibility_resolves_triangle_key_and_attributes) {
    constexpr u32 width = 32u;
    constexpr u32 height = 32u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    StrataSwTriangle triangle =
        screen_triangle_px(2.0f, 2.0f, 30.0f, 4.0f, 4.0f, 30.0f, width, height, 0.35f, 1u);
    triangle.normal[0] = {0.0f, 0.0f, 1.0f};
    triangle.normal[1] = {1.0f, 0.0f, 0.0f};
    triangle.normal[2] = {0.0f, 1.0f, 0.0f};
    triangle.uv[0] = {0.0f, 0.0f};
    triangle.uv[1] = {1.0f, 0.0f};
    triangle.uv[2] = {0.0f, 1.0f};
    triangle.material_id = 0u;

    StrataSwMaterial material;
    material.base_color = {0.25f, 0.5f, 0.75f, 1.0f};
    material.params = {0.4f, 0.6f, 0.9f, 1.0f};
    material.flags = kStrataSwMaterialOcclusion;
    material.gbuffer_flags = 1u;

    const std::array<StrataSwTriangle, 1> triangles = {triangle};
    const std::array<StrataSwMaterial, 1> materials = {material};
    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(image.valid());
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer gbuffer =
        strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view);
    REQUIRE(gbuffer.valid());
    CHECK(gbuffer.stats.covered == image.stats.covered);
    CHECK(gbuffer.stats.missing_triangle == 0u);
    CHECK(gbuffer.stats.missing_material == 0u);

    // The resolve reads the key's triangle id at every covered pixel.
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            if (strata_sw_key_triangle(image.key_at(x, y)) == 0u) {
                CHECK(gbuffer.at(x, y).depth == 1.0f);
                CHECK(gbuffer.at(x, y).normal.w == 0.0f);
                continue;
            }
            const StrataSwGbufferPixel& pixel = gbuffer.at(x, y);
            CHECK_NEAR(pixel.albedo.x, 0.25f, 1.0e-6f);
            CHECK_NEAR(pixel.albedo.y, 0.5f, 1.0e-6f);
            CHECK_NEAR(pixel.albedo.z, 0.75f, 1.0e-6f);
            CHECK_NEAR(pixel.material.x, 0.6f, 1.0e-6f); // roughness
            CHECK_NEAR(pixel.material.y, 0.4f, 1.0e-6f); // metallic
            CHECK_NEAR(pixel.material.z, 1.0f, 1.0e-6f); // AO (missing ORM -> white fallback)
            CHECK_NEAR(pixel.material.w, 1.0f / 255.0f, 1.0e-6f);
            CHECK_NEAR(length(pixel.normal.xyz()), 1.0f, 1.0e-5f);
            CHECK_NEAR(pixel.depth,
                       static_cast<f32>(strata_sw_key_depth(image.key_at(x, y))) /
                           static_cast<f32>(kStrataSwDepthMax),
                       1.0e-7f);
            CHECK(pixel.normal.w == 1.0f);
        }
    }
}
