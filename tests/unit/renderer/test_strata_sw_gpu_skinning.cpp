// test_strata_sw_gpu_skinning.cpp - part of the Strata software-raster GPU test suite, split out of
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

TEST_CASE(strata_sw_skinned_position_and_velocity_use_both_palettes_and_wpo) {
    StrataSwSkinPalette current = StrataSwSkinPalette::identity();
    current.bone_count = 2u;
    current.bones[0] = Mat4::translation({0.05f, 0.0f, 0.0f});
    current.bones[1] = Mat4::translation({0.0f, 0.05f, 0.0f});
    StrataSwSkinPalette previous = StrataSwSkinPalette::identity();
    previous.bone_count = 2u;
    previous.bones[0] = Mat4::translation({-0.05f, 0.0f, 0.0f});
    previous.bones[1] = Mat4::translation({0.0f, -0.05f, 0.0f});
    const std::array<StrataSwSkinPalette, 2> palettes = {current, previous};

    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 24.0f, 4.0f, 4.0f, 24.0f, 32u, 32u, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTrianglePreviousPosition |
                     kStrataSwTriangleWorldPositionOffset;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = 1u;
    triangle.wpo_offset = {0.01f, 0.0f, 0.0f};
    triangle.wpo_prev_offset = {-0.01f, 0.0f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.skin_joints[corner] = {0.0f, 1.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {0.5f, 0.5f, 0.0f, 0.0f};
        // The primitive itself does not move for the palette/WPO assertions below.
        triangle.prev_position[corner] = triangle.position[corner];
    }

    const Vec3 bind = triangle.position[0];
    const Vec3 current_position =
        strata_sw_skin_position(triangle, 0u, palettes, false);
    const Vec3 previous_position =
        strata_sw_skin_position(triangle, 0u, palettes, true);
    CHECK_NEAR(current_position.x, bind.x + 0.025f + 0.01f, 1.0e-6f);
    CHECK_NEAR(current_position.y, bind.y + 0.025f, 1.0e-6f);
    CHECK_NEAR(current_position.z, bind.z, 1.0e-6f);
    CHECK_NEAR(previous_position.x, bind.x - 0.025f - 0.01f, 1.0e-6f);
    CHECK_NEAR(previous_position.y, bind.y - 0.025f, 1.0e-6f);
    CHECK_NEAR(previous_position.z, bind.z, 1.0e-6f);

    // The previous frame must skin the previous vertex position, not the current bind position.
    // This is the skinned/WPO analogue of pbr.vert's prev_model * local_position.
    const Vec3 moved_previous = bind + Vec3{0.20f, -0.10f, 0.05f};
    triangle.prev_position[0] = moved_previous;
    const Vec3 skinned_previous =
        strata_sw_skin_position(triangle, 0u, palettes, true);
    CHECK_NEAR(skinned_previous.x, moved_previous.x - 0.025f - 0.01f, 1.0e-6f);
    CHECK_NEAR(skinned_previous.y, moved_previous.y - 0.025f, 1.0e-6f);
    CHECK_NEAR(skinned_previous.z, moved_previous.z, 1.0e-6f);
    triangle.prev_position[0] = bind;

    // A present palette with bone_count == 0 is an all-identity blend. It must scale by the
    // imported weight sum (here 0.75), not short-circuit to the bind position.
    StrataSwSkinPalette zero_bones = StrataSwSkinPalette::identity();
    zero_bones.bone_count = 0u;
    const std::array<StrataSwSkinPalette, 1> zero_table = {zero_bones};
    triangle.skin_weights[0] = {0.5f, 0.25f, 0.0f, 0.0f};
    const Vec3 identity_blend =
        strata_sw_skin_position(triangle, 0u, zero_table, false);
    CHECK_NEAR(identity_blend.x, 0.75f * bind.x + 0.01f, 1.0e-6f);
    CHECK_NEAR(identity_blend.y, 0.75f * bind.y, 1.0e-6f);
    CHECK_NEAR(identity_blend.z, 0.75f * bind.z, 1.0e-6f);
    triangle.skin_weights[0] = {0.5f, 0.5f, 0.0f, 0.0f};

    // A missing previous palette reuses the current one, matching pbr.vert's live-palette skinning.
    triangle.prev_skin_palette = kStrataSwNoSkinPalette;
    const Vec3 reused_previous =
        strata_sw_skin_position(triangle, 0u, palettes, true);
    CHECK_NEAR(reused_previous.x, bind.x + 0.025f - 0.01f, 1.0e-6f);
    CHECK_NEAR(reused_previous.y, bind.y + 0.025f, 1.0e-6f);

    // An empty or out-of-range palette keeps the bind position (plus WPO), never garbage.
    triangle.prev_skin_palette = 1u;
    const Vec3 no_palette = strata_sw_skin_position(triangle, 0u, {}, false);
    CHECK_NEAR(no_palette.x, bind.x + 0.01f, 1.0e-6f);
    CHECK_NEAR(no_palette.y, bind.y, 1.0e-6f);
    triangle.skin_palette = 99u;
    const Vec3 out_of_range = strata_sw_skin_position(triangle, 0u, palettes, false);
    CHECK_NEAR(out_of_range.x, bind.x + 0.01f, 1.0e-6f);

    // Resolve velocity: identity view-projection, previous view equal to the current, so the
    // only motion is the palette + WPO delta. pbr.vert's 0.5 * (ndc - prev_ndc) * (1, -1).
    triangle.skin_palette = 0u;
    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwView view;
    view.width = 32u;
    view.height = 32u;
    view.has_previous_view = true;
    view.prev_view_projection = Mat4::identity();
    const StrataSwImage image =
        strata_sw_rasterize_cpu(one, view, {}, {}, palettes);
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer gbuffer =
        strata_sw_resolve_gbuffer_cpu(image, one, {}, view, {}, palettes);
    REQUIRE(gbuffer.valid());
    REQUIRE(gbuffer.stats.covered != 0u);
    const StrataSwGbufferPixel& pixel = gbuffer.at(6u, 6u);
    CHECK(pixel.normal.w > 0.5f);
    CHECK_NEAR(pixel.velocity.x, 0.5f * (0.07f), 1.0e-5f);
    CHECK_NEAR(pixel.velocity.y, 0.5f * -(0.05f), 1.0e-5f);
    const u64 key = image.key_at(6u, 6u);
    const f32 expected_depth = current_position.z;
    CHECK_NEAR(static_cast<f32>(strata_sw_key_depth(key)) /
                   static_cast<f32>(kStrataSwDepthMax),
               expected_depth, 2.0f / static_cast<f32>(kStrataSwDepthMax));

    // Without a previous view the CPU must report zero velocity even when the triangle carries a
    // different previous vertex position. The GPU mirrors this by collapsing the previous frame
    // to the current one when set_triangles() receives a null previous view.
    StrataSwTriangle moved = triangle;
    moved.prev_position[0] = moved.position[0] + Vec3{0.2f, -0.1f, 0.0f};
    const std::array<StrataSwTriangle, 1> moved_list = {moved};
    StrataSwView no_previous_view;
    no_previous_view.width = 32u;
    no_previous_view.height = 32u;
    const StrataSwImage no_previous_image =
        strata_sw_rasterize_cpu(moved_list, no_previous_view, {}, {}, palettes);
    REQUIRE(no_previous_image.stats.covered != 0u);
    const StrataSwGbuffer no_previous_gbuffer = strata_sw_resolve_gbuffer_cpu(
        no_previous_image, moved_list, {}, no_previous_view, {}, palettes);
    REQUIRE(no_previous_gbuffer.valid());
    CHECK_NEAR(no_previous_gbuffer.at(6u, 6u).velocity.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(no_previous_gbuffer.at(6u, 6u).velocity.y, 0.0f, 1.0e-6f);
}

TEST_CASE(strata_sw_non_finite_skin_joint_indices_are_safe) {
    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 2u;
    palette.bones[0] = Mat4::translation({0.10f, 0.0f, 0.0f});
    palette.bones[1] = Mat4::translation({0.0f, 0.10f, 0.0f});
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};

    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 20.0f, 4.0f, 4.0f, 20.0f, 32u, 32u, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned;
    triangle.skin_palette = 0u;
    const f32 nan = std::bit_cast<f32>(0x7FC00000u);
    const f32 positive_infinity = std::bit_cast<f32>(0x7F800000u);
    const f32 negative_infinity = std::bit_cast<f32>(0xFF800000u);
    // Every non-finite joint maps to index 0 (bone 0); 1e30 clamps to 127 (identity).
    triangle.skin_joints[0] = {nan, positive_infinity, negative_infinity, 1.0e30f};
    triangle.skin_weights[0] = {0.25f, 0.25f, 0.25f, 0.25f};
    const Vec3 bind = triangle.position[0];
    const Vec3 result = strata_sw_skin_position(triangle, 0u, palettes, false);
    CHECK(std::isfinite(result.x));
    CHECK(std::isfinite(result.y));
    CHECK(std::isfinite(result.z));
    // Three index-0 influences (bone 0) and one identity influence, each weighted 0.25.
    CHECK_NEAR(result.x, bind.x + 0.075f, 1.0e-6f);
    CHECK_NEAR(result.y, bind.y, 1.0e-6f);
    CHECK_NEAR(result.z, bind.z, 1.0e-6f);
}

TEST_CASE(strata_sw_static_path_stays_byte_identical_with_skin_fields_present) {
    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 1u;
    palette.bones[0] = Mat4::translation({0.4f, -0.3f, 0.2f});
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};
    constexpr u32 width = 32u;
    constexpr u32 height = 24u;
    StrataSwTriangle plain =
        screen_triangle_px(2.0f, 2.0f, 28.0f, 3.0f, 5.0f, 21.0f, width, height, 0.35f, 7u);
    plain.uv[0] = {0.1f, 0.2f};
    plain.uv[1] = {0.9f, 0.2f};
    plain.uv[2] = {0.1f, 0.8f};
    StrataSwTriangle decorated = plain;
    decorated.skin_joints[0] = {0.0f, 1.0f, 2.0f, 3.0f};
    decorated.skin_weights[0] = {0.25f, 0.25f, 0.25f, 0.25f};
    decorated.wpo_offset = {9.0f, -4.0f, 2.0f};
    decorated.wpo_prev_offset = {-9.0f, 4.0f, -2.0f};
    decorated.wpo_corner[0] = {0.1f, 0.2f, 0.3f};
    decorated.wpo_corner[1] = {-0.4f, 0.0f, 0.5f};
    decorated.wpo_corner[2] = {0.0f, -0.6f, 0.7f};
    decorated.wpo_prev_corner[0] = {-0.3f, 0.2f, 0.1f};
    decorated.wpo_prev_corner[1] = {0.4f, 0.0f, -0.5f};
    decorated.wpo_prev_corner[2] = {0.0f, 0.6f, -0.7f};
    decorated.skin_palette = 0u;
    decorated.prev_skin_palette = 0u;

    StrataSwView view;
    view.width = width;
    view.height = height;
    const std::array<StrataSwTriangle, 1> plain_list = {plain};
    const std::array<StrataSwTriangle, 1> decorated_list = {decorated};
    const StrataSwImage a = strata_sw_rasterize_cpu(plain_list, view, {}, {}, palettes);
    const StrataSwImage b = strata_sw_rasterize_cpu(decorated_list, view, {}, {}, palettes);
    REQUIRE(a.valid());
    REQUIRE(b.valid());
    REQUIRE(a.keys.size() == b.keys.size());
    REQUIRE(a.cluster.size() == b.cluster.size());
    CHECK(std::memcmp(a.keys.data(), b.keys.data(), a.keys.size() * sizeof(u64)) == 0);
    CHECK(std::memcmp(a.cluster.data(), b.cluster.data(), a.cluster.size() * sizeof(u32)) == 0);
    CHECK(a.stats.covered == b.stats.covered);

    const StrataSwGbuffer ga = strata_sw_resolve_gbuffer_cpu(a, plain_list, {}, view, {}, palettes);
    const StrataSwGbuffer gb =
        strata_sw_resolve_gbuffer_cpu(b, decorated_list, {}, view, {}, palettes);
    REQUIRE(ga.valid());
    REQUIRE(gb.valid());
    REQUIRE(ga.pixels.size() == gb.pixels.size());
    CHECK(std::memcmp(ga.pixels.data(), gb.pixels.data(),
                      ga.pixels.size() * sizeof(StrataSwGbufferPixel)) == 0);
}

TEST_CASE(strata_sw_skinned_normals_and_tangents_follow_a_rotating_two_bone_palette) {
    constexpr f32 kHalfPi = 1.5707963267948966f;
    const Mat4 rotation = Mat4::rotation_z(kHalfPi);
    StrataSwSkinPalette current = StrataSwSkinPalette::identity();
    current.bone_count = 2u;
    current.bones[0] = Mat4::translation({0.02f, 0.0f, 0.0f}) * rotation;
    current.bones[1] = Mat4::translation({-0.02f, 0.0f, 0.0f}) * rotation;
    StrataSwSkinPalette previous = StrataSwSkinPalette::identity();
    previous.bone_count = 2u;
    previous.bones[0] =
        Mat4::translation({0.02f, 0.0f, 0.0f}) * Mat4::rotation_z(-kHalfPi);
    previous.bones[1] =
        Mat4::translation({-0.02f, 0.0f, 0.0f}) * Mat4::rotation_z(-kHalfPi);
    const std::array<StrataSwSkinPalette, 2> palettes = {current, previous};

    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 28.0f, 4.0f, 4.0f, 28.0f, 32u, 32u, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned | kStrataSwTrianglePreviousPosition;
    triangle.skin_palette = 0u;
    triangle.prev_skin_palette = 1u;
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.normal[corner] = {1.0f, 0.0f, 0.0f};
        triangle.tangent[corner] = {0.0f, 1.0f, 0.0f, 1.0f};
        triangle.skin_joints[corner] = {0.0f, 1.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {0.5f, 0.5f, 0.0f, 0.0f};
    }

    // Rz(90) * (1, 0, 0) = (0, 1, 0) and Rz(90) * (0, 1, 0) = (-1, 0, 0).
    const Vec3 normal = strata_sw_skin_normal(triangle, 0u, palettes, false);
    CHECK_NEAR(normal.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(normal.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(normal.z, 0.0f, 1.0e-6f);
    CHECK_NEAR(length(normal), 1.0f, 1.0e-6f);
    const Vec4 tangent = strata_sw_skin_tangent(triangle, 0u, palettes, false);
    CHECK_NEAR(tangent.x, -1.0f, 1.0e-6f);
    CHECK_NEAR(tangent.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(tangent.z, 0.0f, 1.0e-6f);
    CHECK(tangent.w == 1.0f);

    // The previous palette is the opposite rotation: the same bind directions map the other way.
    const Vec3 previous_normal = strata_sw_skin_normal(triangle, 0u, palettes, true);
    CHECK_NEAR(previous_normal.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(previous_normal.y, -1.0f, 1.0e-6f);
    const Vec4 previous_tangent = strata_sw_skin_tangent(triangle, 0u, palettes, true);
    CHECK_NEAR(previous_tangent.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(previous_tangent.y, 0.0f, 1.0e-6f);

    // A missing palette keeps the bind attribute exactly, so the static-equivalent fallback still
    // applies to the attribute half of the stage.
    const Vec3 no_palette = strata_sw_skin_normal(triangle, 0u, {}, false);
    CHECK(no_palette.x == 1.0f);
    CHECK(no_palette.y == 0.0f);
    CHECK(strata_sw_skin_tangent(triangle, 0u, {}, false).w == 1.0f);
}

TEST_CASE(strata_sw_skinned_plane_shades_with_the_rotated_basis_not_the_bind_pose) {
    constexpr u32 width = 32u;
    constexpr u32 height = 32u;
    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 1u;
    palette.bones[0] = Mat4::rotation_z(1.5707963267948966f);
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};

    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 28.0f, 4.0f, 4.0f, 28.0f, width, height, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned;
    triangle.skin_palette = 0u;
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.normal[corner] = {1.0f, 0.0f, 0.0f};
        triangle.tangent[corner] = {0.0f, 1.0f, 0.0f, 1.0f};
        triangle.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
    }
    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwView view;
    view.width = width;
    view.height = height;

    // Plain material: the GBuffer normal is the deformed geometry normal.
    const StrataSwImage image = strata_sw_rasterize_cpu(one, view, {}, {}, palettes);
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer gbuffer =
        strata_sw_resolve_gbuffer_cpu(image, one, {}, view, {}, palettes);
    REQUIRE(gbuffer.valid());
    REQUIRE(gbuffer.stats.covered != 0u);
    // Skinning also rotates the clip-space positions, so locate a covered pixel instead of
    // assuming the bind-pose footprint.
    u32 sample_x = 0u;
    u32 sample_y = 0u;
    bool found = false;
    for (u32 y = 0; y < height && !found; ++y) {
        for (u32 x = 0; x < width; ++x) {
            if (strata_sw_key_triangle(image.key_at(x, y)) != 0u) {
                sample_x = x;
                sample_y = y;
                found = true;
                break;
            }
        }
    }
    REQUIRE(found);
    const Vec3 resolved = gbuffer.at(sample_x, sample_y).normal.xyz();
    CHECK_NEAR(resolved.x, 0.0f, 1.0e-4f);
    CHECK_NEAR(resolved.y, 1.0f, 1.0e-4f);
    CHECK_NEAR(resolved.z, 0.0f, 1.0e-4f);
    const Vec3 bind{1.0f, 0.0f, 0.0f};
    CHECK(std::abs(dot(resolved, bind)) < 1.0e-4f);

    // A constant (1, 0, 0) tangent-space normal map reconstructs the deformed tangent:
    // Rz(90) * (0, 1, 0) = (-1, 0, 0). The bind tangent would have produced (0, 1, 0).
    StrataSwTexture tangent_map;
    tangent_map.width = 1u;
    tangent_map.height = 1u;
    tangent_map.format = StrataSwTextureFormat::Rgba8Unorm;
    tangent_map.rgba = {255u, 128u, 128u, 255u};
    const std::array<StrataSwTexture, 1> tangent_textures = {tangent_map};
    StrataSwMaterial material;
    material.flags = kStrataSwMaterialNormalMap;
    material.normal_texture = 0u;
    material.normal_scale = 1.0f;
    const std::array<StrataSwMaterial, 1> materials = {material};
    const StrataSwGbuffer mapped =
        strata_sw_resolve_gbuffer_cpu(image, one, materials, view, tangent_textures, palettes);
    REQUIRE(mapped.valid());
    const Vec3 tangent_direction = mapped.at(sample_x, sample_y).normal.xyz();
    // The decoded map texel is (1, 128/255*2-1, 0) rather than an exact (1, 0, 0), so the small
    // residual bitangent component (about 0.004) is expected.
    CHECK_NEAR(tangent_direction.x, -1.0f, 1.0e-2f);
    CHECK_NEAR(tangent_direction.y, 0.0f, 1.0e-2f);
    CHECK_NEAR(tangent_direction.z, 0.0f, 1.0e-2f);
    CHECK(dot(tangent_direction, Vec3{0.0f, 1.0f, 0.0f}) < 0.1f);
}

TEST_CASE(strata_sw_skinned_normal_and_tangent_scale_fallbacks_are_finite) {
    const Vec3 bind_normal = normalize(Vec3{1.0f, 1.0f, 0.0f});
    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 4.0f, 20.0f, 4.0f, 4.0f, 20.0f, 32u, 32u, 0.4f, 0u);
    triangle.flags = kStrataSwTriangleSkinned;
    triangle.skin_palette = 0u;
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.normal[corner] = bind_normal;
        triangle.tangent[corner] = {0.0f, 1.0f, 0.0f, -1.0f};
        triangle.skin_joints[corner] = {0.0f, 0.0f, 0.0f, 0.0f};
        triangle.skin_weights[corner] = {1.0f, 0.0f, 0.0f, 0.0f};
    }

    // A = diag(2, 0.5, 1). cofactor(A) = diag(0.5, 2, 2), so the +45-degree bind normal tilts toward
    // +Y: normalize(1, 4, 0). The tangent follows A * (0, 1, 0) = (0, 0.5, 0) -> (0, 1, 0).
    StrataSwSkinPalette scaled = StrataSwSkinPalette::identity();
    scaled.bone_count = 1u;
    scaled.bones[0] = Mat4::scale({2.0f, 0.5f, 1.0f});
    const std::array<StrataSwSkinPalette, 1> scaled_table = {scaled};
    const Vec3 scaled_normal = strata_sw_skin_normal(triangle, 0u, scaled_table, false);
    const Vec3 expected = normalize(Vec3{1.0f, 4.0f, 0.0f});
    CHECK_NEAR(scaled_normal.x, expected.x, 1.0e-6f);
    CHECK_NEAR(scaled_normal.y, expected.y, 1.0e-6f);
    CHECK_NEAR(scaled_normal.z, 0.0f, 1.0e-6f);
    CHECK_NEAR(length(scaled_normal), 1.0f, 1.0e-6f);
    const Vec4 scaled_tangent = strata_sw_skin_tangent(triangle, 0u, scaled_table, false);
    CHECK_NEAR(scaled_tangent.y, 1.0f, 1.0e-6f);
    CHECK(scaled_tangent.w == -1.0f); // pbr.vert copies the imported handedness unchanged

    // A singular basis has a zero cofactor: the bind direction survives, normalized and finite.
    StrataSwSkinPalette singular = StrataSwSkinPalette::identity();
    singular.bone_count = 1u;
    singular.bones[0] = Mat4::scale({0.0f, 0.0f, 0.0f});
    const std::array<StrataSwSkinPalette, 1> singular_table = {singular};
    const Vec3 singular_normal = strata_sw_skin_normal(triangle, 0u, singular_table, false);
    CHECK(std::isfinite(singular_normal.x));
    CHECK(std::isfinite(singular_normal.y));
    CHECK(std::isfinite(singular_normal.z));
    CHECK_NEAR(length(singular_normal), 1.0f, 1.0e-6f);
    CHECK_NEAR(singular_normal.x, bind_normal.x, 1.0e-6f);
    CHECK_NEAR(singular_normal.y, bind_normal.y, 1.0e-6f);

    // A non-finite palette also takes the bind fallback instead of propagating NaN.
    StrataSwSkinPalette non_finite = StrataSwSkinPalette::identity();
    non_finite.bone_count = 1u;
    non_finite.bones[0] = Mat4::scale({std::bit_cast<f32>(0x7FC00000u), 1.0f, 1.0f});
    const std::array<StrataSwSkinPalette, 1> non_finite_table = {non_finite};
    const Vec3 fallback_normal = strata_sw_skin_normal(triangle, 0u, non_finite_table, false);
    const Vec4 fallback_tangent = strata_sw_skin_tangent(triangle, 0u, non_finite_table, false);
    CHECK(std::isfinite(fallback_normal.x));
    CHECK(std::isfinite(fallback_normal.y));
    CHECK(std::isfinite(fallback_normal.z));
    CHECK_NEAR(length(fallback_normal), 1.0f, 1.0e-6f);
    CHECK(std::isfinite(fallback_tangent.x));
    CHECK(std::isfinite(fallback_tangent.y));
    CHECK(std::isfinite(fallback_tangent.z));

    // A present palette with bone_count == 0 is the padded all-identity blend: the direction is the
    // bind direction, never a short-circuit to garbage.
    StrataSwSkinPalette zero_bones = StrataSwSkinPalette::identity();
    zero_bones.bone_count = 0u;
    const std::array<StrataSwSkinPalette, 1> zero_table = {zero_bones};
    const Vec3 identity_normal = strata_sw_skin_normal(triangle, 0u, zero_table, false);
    CHECK_NEAR(identity_normal.x, bind_normal.x, 1.0e-6f);
    CHECK_NEAR(identity_normal.y, bind_normal.y, 1.0e-6f);
}

TEST_CASE(strata_sw_linear_wpo_shear_bends_normals_and_tangents) {
    constexpr f32 kLift = 1.5f;
    constexpr u32 width = 32u;
    constexpr u32 height = 32u;
    StrataSwTriangle triangle =
        screen_triangle_px(4.0f, 6.0f, 28.0f, 6.0f, 4.0f, 40.0f, width, height, 0.35f, 0u);
    triangle.flags = kStrataSwTriangleWorldPositionOffset;
    const Vec3 e1 = triangle.position[1] - triangle.position[0];
    const Vec3 e2 = triangle.position[2] - triangle.position[0];
    const Vec3 bind_normal = normalize(cross(e1, e2));
    const Vec3 bind_tangent = normalize(e1);
    const Vec3 wpo = {0.0f, 0.0f, kLift};
    triangle.wpo_corner[1] = wpo;
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.normal[corner] = bind_normal;
        triangle.tangent[corner] = {bind_tangent.x, bind_tangent.y, bind_tangent.z, 1.0f};
    }

    // f1 = e1 + wpo and f2 = e2, so the deformed geometric normal is cross(f1, f2) and the
    // deformed +e1 tangent is f1 itself (the triangle Jacobian maps e1 to f1 exactly).
    const Vec3 f1 = e1 + wpo;
    const Vec3 f2 = e2;
    const Vec3 expected_normal = normalize(cross(f1, f2));
    const Vec3 expected_tangent = normalize(f1);

    for (u32 corner = 0; corner < 3u; ++corner) {
        const Vec3 normal = strata_sw_skin_normal(triangle, corner, {}, false);
        CHECK_NEAR(normal.x, expected_normal.x, 1.0e-6f);
        CHECK_NEAR(normal.y, expected_normal.y, 1.0e-6f);
        CHECK_NEAR(normal.z, expected_normal.z, 1.0e-6f);
        CHECK_NEAR(length(normal), 1.0f, 1.0e-6f);
        const Vec4 tangent = strata_sw_skin_tangent(triangle, corner, {}, false);
        CHECK_NEAR(tangent.x, expected_tangent.x, 1.0e-6f);
        CHECK_NEAR(tangent.y, expected_tangent.y, 1.0e-6f);
        CHECK_NEAR(tangent.z, expected_tangent.z, 1.0e-6f);
        CHECK(tangent.w == 1.0f);
    }
    // The bind direction is visibly wrong: dot(+Z, expected) = 1 / sqrt(1 + t^2).
    CHECK(dot(bind_normal, expected_normal) < 0.85f);

    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage image = strata_sw_rasterize_cpu(one, view);
    REQUIRE(image.valid());
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer gbuffer = strata_sw_resolve_gbuffer_cpu(image, one, {}, view);
    REQUIRE(gbuffer.valid());

    u32 sample_x = 0u;
    u32 sample_y = 0u;
    bool found = false;
    for (u32 y = 0; y < height && !found; ++y) {
        for (u32 x = 0; x < width; ++x) {
            if (strata_sw_key_triangle(image.key_at(x, y)) != 0u) {
                sample_x = x;
                sample_y = y;
                found = true;
                break;
            }
        }
    }
    REQUIRE(found);
    const Vec3 resolved_normal = gbuffer.at(sample_x, sample_y).normal.xyz();
    CHECK_NEAR(resolved_normal.x, expected_normal.x, 1.0e-5f);
    CHECK_NEAR(resolved_normal.y, expected_normal.y, 1.0e-5f);
    CHECK_NEAR(resolved_normal.z, expected_normal.z, 1.0e-5f);

    // A constant (1, 0, 0) normal map reconstructs the deformed +X tangent through the TBN. The
    // bind tangent would produce +X exactly; the lifted triangle produces normalize(1, 0, t).
    StrataSwTexture tangent_map;
    tangent_map.width = 1u;
    tangent_map.height = 1u;
    tangent_map.format = StrataSwTextureFormat::Rgba8Unorm;
    tangent_map.rgba = {255u, 128u, 128u, 255u};
    const std::array<StrataSwTexture, 1> tangent_textures = {tangent_map};
    StrataSwMaterial material;
    material.flags = kStrataSwMaterialNormalMap;
    material.normal_texture = 0u;
    material.normal_scale = 1.0f;
    const std::array<StrataSwMaterial, 1> materials = {material};
    const StrataSwGbuffer mapped =
        strata_sw_resolve_gbuffer_cpu(image, one, materials, view, tangent_textures);
    REQUIRE(mapped.valid());
    const Vec3 mapped_normal = mapped.at(sample_x, sample_y).normal.xyz();
    CHECK_NEAR(mapped_normal.x, expected_tangent.x, 1.0e-2f);
    CHECK_NEAR(mapped_normal.y, expected_tangent.y, 1.0e-2f);
    CHECK_NEAR(mapped_normal.z, expected_tangent.z, 1.0e-2f);
}

TEST_CASE(strata_sw_degenerate_wpo_attributes_stay_finite) {
    StrataSwTriangle triangle;
    triangle.position[0] = {-0.5f, -0.5f, 0.35f};
    triangle.position[1] = {0.5f, -0.5f, 0.35f};
    triangle.position[2] = {-0.5f, 0.5f, 0.35f};
    triangle.flags = kStrataSwTriangleWorldPositionOffset;
    for (u32 corner = 0; corner < 3u; ++corner) {
        triangle.normal[corner] = {0.0f, 0.0f, 1.0f};
        triangle.tangent[corner] = {1.0f, 0.0f, 0.0f, 1.0f};
    }
    triangle.wpo_corner[1] = {std::bit_cast<f32>(0x7FC00000u), 0.0f, 0.0f};
    for (u32 corner = 0; corner < 3u; ++corner) {
        const Vec3 normal = strata_sw_skin_normal(triangle, corner, {}, false);
        CHECK_NEAR(normal.x, 0.0f, 1.0e-6f);
        CHECK_NEAR(normal.y, 0.0f, 1.0e-6f);
        CHECK_NEAR(normal.z, 1.0f, 1.0e-6f);
        const Vec4 tangent = strata_sw_skin_tangent(triangle, corner, {}, false);
        CHECK(std::isfinite(tangent.x));
        CHECK(std::isfinite(tangent.y));
        CHECK(std::isfinite(tangent.z));
        CHECK(tangent.w == 1.0f);
    }

    // Collinear bind positions: the bind edge has zero height, so the triangle Jacobian is
    // undefined even though the offsets are finite. Fall back to the bind direction.
    triangle.position[2] = {1.5f, -0.5f, 0.35f};
    triangle.wpo_corner[1] = {0.0f, 0.3f, 0.0f};
    const Vec3 normal = strata_sw_skin_normal(triangle, 0u, {}, false);
    CHECK(std::isfinite(normal.x));
    CHECK(std::isfinite(normal.y));
    CHECK(std::isfinite(normal.z));
    CHECK_NEAR(length(normal), 1.0f, 1.0e-6f);
    const Vec4 tangent = strata_sw_skin_tangent(triangle, 0u, {}, false);
    CHECK(std::isfinite(tangent.x));
    CHECK(std::isfinite(tangent.y));
    CHECK(std::isfinite(tangent.z));
}

TEST_CASE(strata_sw_static_render_bytes_ignore_a_rotating_palette) {
    StrataSwSkinPalette palette = StrataSwSkinPalette::identity();
    palette.bone_count = 2u;
    palette.bones[0] = Mat4::rotation_z(1.5707963267948966f);
    palette.bones[1] = Mat4::rotation_x(1.5707963267948966f);
    const std::array<StrataSwSkinPalette, 1> palettes = {palette};

    constexpr u32 width = 32u;
    constexpr u32 height = 24u;
    StrataSwTriangle triangle =
        screen_triangle_px(2.0f, 2.0f, 28.0f, 3.0f, 5.0f, 21.0f, width, height, 0.35f, 7u);
    triangle.uv[0] = {0.1f, 0.2f};
    triangle.uv[1] = {0.9f, 0.2f};
    triangle.uv[2] = {0.1f, 0.8f};
    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwView view;
    view.width = width;
    view.height = height;

    const StrataSwImage without = strata_sw_rasterize_cpu(one, view);
    const StrataSwImage with = strata_sw_rasterize_cpu(one, view, {}, {}, palettes);
    REQUIRE(without.valid());
    REQUIRE(with.valid());
    REQUIRE(without.keys.size() == with.keys.size());
    CHECK(std::memcmp(without.keys.data(), with.keys.data(),
                      without.keys.size() * sizeof(u64)) == 0);
    CHECK(std::memcmp(without.cluster.data(), with.cluster.data(),
                      without.cluster.size() * sizeof(u32)) == 0);

    const StrataSwGbuffer ga = strata_sw_resolve_gbuffer_cpu(without, one, {}, view);
    const StrataSwGbuffer gb =
        strata_sw_resolve_gbuffer_cpu(with, one, {}, view, {}, palettes);
    REQUIRE(ga.valid());
    REQUIRE(gb.valid());
    REQUIRE(ga.pixels.size() == gb.pixels.size());
    CHECK(std::memcmp(ga.pixels.data(), gb.pixels.data(),
                      ga.pixels.size() * sizeof(StrataSwGbufferPixel)) == 0);
}

TEST_CASE(strata_sw_gbuffer_empty_and_degenerate_are_defined) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    StrataSwImage empty = strata_sw_clear_image(width, height);
    const StrataSwGbuffer empty_gbuffer =
        strata_sw_resolve_gbuffer_cpu(empty, {}, {}, view);
    REQUIRE(empty_gbuffer.valid());
    CHECK(empty_gbuffer.stats.empty == width * height);
    for (const StrataSwGbufferPixel& pixel : empty_gbuffer.pixels) {
        CHECK(pixel.depth == 1.0f);
        CHECK(pixel.albedo.x == 0.0f);
        CHECK(pixel.normal.w == 0.0f);
        CHECK(pixel.material.x == 0.0f);
        CHECK(pixel.velocity.x == 0.0f);
    }

    // A key that names no submitted triangle must not read a stale record.
    StrataSwImage orphan = strata_sw_clear_image(width, height);
    orphan.keys[3u * width + 4u] = strata_sw_pack_key(100u, 99u);
    const StrataSwGbuffer missing =
        strata_sw_resolve_gbuffer_cpu(orphan, {}, {}, view);
    CHECK(missing.stats.missing_triangle == 1u);
    CHECK(missing.at(4u, 3u).depth == 1.0f);

    // Missing material id -> documented white, roughness-1 default.
    StrataSwTriangle triangle =
        screen_triangle_px(1.0f, 1.0f, 7.0f, 1.0f, 1.0f, 7.0f, width, height, 0.4f, 1u);
    triangle.material_id = 7u;
    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwImage image = strata_sw_rasterize_cpu(one, view);
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer no_material =
        strata_sw_resolve_gbuffer_cpu(image, one, {}, view);
    CHECK(no_material.stats.missing_material != 0u);
    CHECK_NEAR(no_material.at(2u, 2u).albedo.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(no_material.at(2u, 2u).material.x, 1.0f, 1.0e-6f); // roughness

    // Degenerate triangle named by a key is rejected, not extrapolated.
    StrataSwTriangle degenerate = triangle;
    degenerate.position[1] = degenerate.position[0];
    degenerate.position[2] = degenerate.position[0];
    const std::array<StrataSwTriangle, 1> degenerate_list = {degenerate};
    StrataSwImage degenerate_image = strata_sw_clear_image(width, height);
    degenerate_image.keys[0] = strata_sw_pack_key(10u, 1u);
    const StrataSwGbuffer degenerate_result =
        strata_sw_resolve_gbuffer_cpu(degenerate_image, degenerate_list, {}, view);
    CHECK(degenerate_result.stats.missing_triangle == 1u);
    CHECK(degenerate_result.at(0u, 0u).depth == 1.0f);

    // A double-sided backface flips the interpolated normal, matching gbuffer.frag.
    StrataSwTriangle backface =
        screen_triangle_px(1.0f, 1.0f, 1.0f, 7.0f, 7.0f, 1.0f, width, height, 0.5f, 1u);
    backface.normal[0] = backface.normal[1] = backface.normal[2] = {0.0f, 0.0f, 1.0f};
    StrataSwMaterial double_sided;
    double_sided.flags = kStrataSwMaterialDoubleSided;
    const std::array<StrataSwTriangle, 1> backface_list = {backface};
    const std::array<StrataSwMaterial, 1> backface_materials = {double_sided};
    StrataSwImage backface_image = strata_sw_clear_image(width, height);
    backface_image.keys[3u * width + 3u] = strata_sw_pack_key(200u, 1u);
    const StrataSwGbuffer flipped = strata_sw_resolve_gbuffer_cpu(
        backface_image, backface_list, backface_materials, view);
    CHECK(flipped.stats.backface == 1u);
    CHECK(flipped.at(3u, 3u).normal.z < -0.99f);
    CHECK(flipped.at(3u, 3u).normal.w == 0.0f);
}
