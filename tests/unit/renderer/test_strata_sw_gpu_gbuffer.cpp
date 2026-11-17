// test_strata_sw_gpu_gbuffer.cpp - part of the Strata software-raster GPU test suite, split out of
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

TEST_CASE(strata_sw_gbuffer_matches_mesh_reference_within_quantization) {
    constexpr u32 width = 64u;
    constexpr u32 height = 48u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    view.view_projection =
        Mat4::perspective_rh_zo(1.0471976f, static_cast<f32>(width) / height, 0.1f, 20.0f) *
        Mat4::look_at_rh(Vec3{0.0f, 0.0f, 2.5f}, Vec3{0.0f, 0.0f, 0.0f},
                         Vec3{0.0f, 1.0f, 0.0f});

    // A single perspective quad, split into two triangles with smoothly varying normals so
    // interpolation and normal reconstruction are both exercised. The triangles are separated
    // in z so the visibility key never has to break a depth tie.
    std::array<StrataSwTriangle, 2> triangles;
    const Vec3 positions[4] = {{-0.8f, -0.6f, 0.0f},
                               {0.9f, -0.5f, -0.2f},
                               {-0.7f, 0.7f, -0.4f},
                               {0.8f, 0.8f, -0.6f}};
    const Vec3 normals[4] = {{0.0f, 0.0f, 1.0f},
                             {0.3f, 0.0f, 0.9539392f},
                             {-0.2f, 0.4f, 0.8944272f},
                             {0.2f, -0.3f, 0.9327379f}};
    const Vec2 uvs[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const u32 indices[2][3] = {{0u, 2u, 1u}, {2u, 3u, 1u}};
    for (u32 index = 0; index < 2u; ++index) {
        for (u32 corner = 0; corner < 3u; ++corner) {
            const u32 vertex = indices[index][corner];
            triangles[index].position[corner] = positions[vertex];
            triangles[index].normal[corner] = normalize(normals[vertex]);
            triangles[index].uv[corner] = uvs[vertex];
            triangles[index].tangent[corner] = {1.0f, 0.0f, 0.0f, 1.0f};
        }
        triangles[index].material_id = 0u;
        triangles[index].cluster_id = 1u;
    }

    StrataSwMaterial material;
    material.base_color = {0.15f, 0.4f, 0.8f, 1.0f};
    material.params = {0.35f, 0.55f, 0.75f, 1.0f};
    material.gbuffer_flags = 1u;
    const std::array<StrataSwMaterial, 1> materials = {material};

    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    const StrataSwGbuffer resolved =
        strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view);
    const StrataSwGbuffer mesh = mesh_gbuffer_reference(triangles, materials, view);
    REQUIRE(resolved.valid());
    REQUIRE(mesh.valid());

    u32 compared = 0;
    u32 coverage_mismatch = 0;
    f32 max_normal_dot_error = 1.0f;
    f32 max_depth_error = 0.0f;
    f32 max_albedo_error = 0.0f;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const StrataSwGbufferPixel& a = resolved.at(x, y);
            const StrataSwGbufferPixel& b = mesh.at(x, y);
            const bool a_covered = a.normal.w != 0.0f;
            const bool b_covered = b.depth < 1.0f;
            if (a_covered != b_covered) {
                ++coverage_mismatch;
                continue;
            }
            if (!a_covered) {
                continue;
            }
            ++compared;
            max_normal_dot_error = std::min(max_normal_dot_error, dot(a.normal.xyz(), b.normal.xyz()));
            max_depth_error = std::max(max_depth_error, std::abs(a.depth - b.depth));
            max_albedo_error = std::max({max_albedo_error, std::abs(a.albedo.x - b.albedo.x),
                                         std::abs(a.albedo.y - b.albedo.y),
                                         std::abs(a.albedo.z - b.albedo.z)});
            CHECK_NEAR(a.material.x, b.material.x, 1.0e-5f);
            CHECK_NEAR(a.material.y, b.material.y, 1.0e-5f);
            CHECK_NEAR(a.material.z, b.material.z, 1.0e-5f);
            CHECK_NEAR(a.material.w, b.material.w, 1.0e-5f);
        }
    }
    CHECK(compared != 0u);
    CHECK(coverage_mismatch == 0u);
    // 24-bit depth: the raster quantises NDC z, and the comparison is against a float reference
    // recomputed from the same projected vertices. The measured bound is four quanta; a pixel
    // that used the centroid fallback is excluded by the equal normal.w/depth coverage check.
    CHECK(max_depth_error <= 4.0f / static_cast<f32>(kStrataSwDepthMax));
    CHECK(max_albedo_error <= 1.0e-6f);
    CHECK(max_normal_dot_error >= 0.9999f);
    std::printf("    parity %ux%u: %u pixels, depth %.3g, normal dot %.7f, albedo %.3g\n", width,
                height, compared, static_cast<double>(max_depth_error),
                static_cast<double>(max_normal_dot_error),
                static_cast<double>(max_albedo_error));
}

TEST_CASE(strata_sw_gbuffer_samples_textures_and_velocity_like_the_mesh_path) {
    constexpr u32 width = 64u;
    constexpr u32 height = 48u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    const Mat4 projection =
        Mat4::perspective_rh_zo(1.0471976f, static_cast<f32>(width) / height, 0.1f, 20.0f);
    view.view_projection =
        projection * Mat4::look_at_rh(Vec3{0.0f, 0.0f, 2.5f}, Vec3{0.0f, 0.0f, 0.0f},
                                      Vec3{0.0f, 1.0f, 0.0f});
    view.prev_view_projection =
        projection * Mat4::look_at_rh(Vec3{0.03f, 0.01f, 2.6f}, Vec3{0.0f, 0.0f, 0.0f},
                                      Vec3{0.0f, 1.0f, 0.0f});
    view.has_previous_view = true;

    const Vec3 motion{0.05f, 0.02f, -0.03f};
    std::array<StrataSwTriangle, 2> triangles;
    const Vec3 positions[4] = {{-0.8f, -0.6f, 0.0f},
                               {0.9f, -0.5f, -0.2f},
                               {-0.7f, 0.7f, -0.4f},
                               {0.8f, 0.8f, -0.6f}};
    const Vec3 normals[4] = {{0.0f, 0.0f, 1.0f},
                             {0.3f, 0.0f, 0.9539392f},
                             {-0.2f, 0.4f, 0.8944272f},
                             {0.2f, -0.3f, 0.9327379f}};
    const Vec2 uvs[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const u32 indices[2][3] = {{0u, 2u, 1u}, {2u, 3u, 1u}};
    for (u32 index = 0; index < 2u; ++index) {
        for (u32 corner = 0; corner < 3u; ++corner) {
            const u32 vertex = indices[index][corner];
            triangles[index].position[corner] = positions[vertex] + motion;
            triangles[index].prev_position[corner] = positions[vertex];
            triangles[index].normal[corner] = normalize(normals[vertex]);
            triangles[index].uv[corner] = uvs[vertex];
            triangles[index].tangent[corner] = {1.0f, 0.0f, 0.0f, 1.0f};
        }
        triangles[index].flags = kStrataSwTrianglePreviousPosition;
        triangles[index].material_id = 0u;
        triangles[index].cluster_id = 1u;
    }

    const std::array<StrataSwTexture, 3> textures = make_test_textures();
    StrataSwMaterial material;
    material.base_color = {0.55f, 0.42f, 0.30f, 1.0f};
    material.params = {0.10f, 0.55f, 1.0f, 1.0f};
    material.uv_transform = {0.0f, 0.0f, 1.0f, 1.0f};
    material.albedo_texture = 0u;
    material.normal_texture = 1u;
    material.orm_texture = 2u;
    material.flags = kStrataSwMaterialNormalMap | kStrataSwMaterialOcclusion;
    material.normal_scale = 1.0f;
    material.occlusion_strength = 1.0f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    const StrataSwGbuffer resolved =
        strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view, textures);
    const StrataSwGbuffer mesh =
        mesh_gbuffer_reference(triangles, materials, view, textures);
    REQUIRE(resolved.valid());
    REQUIRE(mesh.valid());
    CHECK(resolved.stats.textured != 0u);
    CHECK(resolved.stats.missing_albedo == 0u);
    CHECK(resolved.stats.missing_normal == 0u);
    CHECK(resolved.stats.missing_orm == 0u);

    u32 compared = 0;
    u32 coverage_mismatch = 0;
    f32 max_normal_dot = 1.0f;
    f32 max_depth_error = 0.0f;
    f32 max_albedo_error = 0.0f;
    f32 max_material_error = 0.0f;
    f32 max_velocity_error = 0.0f;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const StrataSwGbufferPixel& a = resolved.at(x, y);
            const StrataSwGbufferPixel& b = mesh.at(x, y);
            const bool a_covered = a.normal.w != 0.0f;
            const bool b_covered = b.normal.w != 0.0f;
            if (a_covered != b_covered) {
                ++coverage_mismatch;
                continue;
            }
            if (!a_covered) {
                continue;
            }
            ++compared;
            max_normal_dot = std::min(max_normal_dot, dot(a.normal.xyz(), b.normal.xyz()));
            max_depth_error = std::max(max_depth_error, std::abs(a.depth - b.depth));
            max_albedo_error = std::max({max_albedo_error, std::abs(a.albedo.x - b.albedo.x),
                                         std::abs(a.albedo.y - b.albedo.y),
                                         std::abs(a.albedo.z - b.albedo.z)});
            max_material_error =
                std::max({max_material_error, std::abs(a.material.x - b.material.x),
                          std::abs(a.material.y - b.material.y),
                          std::abs(a.material.z - b.material.z)});
            max_velocity_error =
                std::max({max_velocity_error, std::abs(a.velocity.x - b.velocity.x),
                          std::abs(a.velocity.y - b.velocity.y)});
        }
    }
    CHECK(compared != 0u);
    CHECK(coverage_mismatch == 0u);
    CHECK(max_depth_error <= 4.0f / static_cast<f32>(kStrataSwDepthMax));
    CHECK(max_albedo_error <= 1.0e-6f);
    CHECK(max_material_error <= 1.0e-5f);
    CHECK(max_normal_dot >= 0.9999f);
    CHECK(max_velocity_error <= 1.0e-5f);
    CHECK(std::abs(mesh.at(width / 2u, height / 2u).velocity.x) > 1.0e-5f ||
          std::abs(mesh.at(width / 2u, height / 2u).velocity.y) > 1.0e-5f);
    std::printf("    textured parity %ux%u: %u pixels, albedo %.3g, material %.3g, "
                "normal dot %.7f, depth %.3g, velocity %.3g\n",
                width, height, compared, static_cast<double>(max_albedo_error),
                static_cast<double>(max_material_error),
                static_cast<double>(max_normal_dot), static_cast<double>(max_depth_error),
                static_cast<double>(max_velocity_error));
}

TEST_CASE(strata_sw_gbuffer_missing_textures_fall_back_and_count) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    StrataSwTriangle triangle =
        screen_triangle_px(1.0f, 1.0f, 7.0f, 1.0f, 1.0f, 7.0f, width, height, 0.4f, 1u);
    triangle.uv[0] = {0.0f, 0.0f};
    triangle.uv[1] = {1.0f, 0.0f};
    triangle.uv[2] = {0.0f, 1.0f};
    const std::array<StrataSwTriangle, 1> one = {triangle};
    StrataSwMaterial material;
    material.base_color = {0.25f, 0.5f, 0.75f, 0.8f};
    material.params = {0.3f, 0.65f, 0.9f, 1.0f};
    material.albedo_texture = 0u;
    material.normal_texture = 1u;
    material.orm_texture = 2u;
    material.flags = kStrataSwMaterialNormalMap | kStrataSwMaterialOcclusion;
    material.normal_scale = 1.0f;
    material.occlusion_strength = 0.5f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    const StrataSwImage image = strata_sw_rasterize_cpu(one, view);
    REQUIRE(image.stats.covered != 0u);
    // The material names three maps but the resolve has no texture span: every covered pixel
    // uses the constant factors and increments all three counters.
    const StrataSwGbuffer fallback =
        strata_sw_resolve_gbuffer_cpu(image, one, materials, view);
    REQUIRE(fallback.valid());
    CHECK(fallback.stats.covered == image.stats.covered);
    CHECK(fallback.stats.textured == 0u);
    CHECK(fallback.stats.missing_albedo == fallback.stats.covered);
    CHECK(fallback.stats.missing_normal == fallback.stats.covered);
    CHECK(fallback.stats.missing_orm == fallback.stats.covered);
    const StrataSwGbufferPixel& pixel = fallback.at(3u, 3u);
    CHECK_NEAR(pixel.albedo.x, 0.25f, 1.0e-6f);
    CHECK_NEAR(pixel.albedo.y, 0.5f, 1.0e-6f);
    CHECK_NEAR(pixel.albedo.z, 0.75f, 1.0e-6f);
    CHECK_NEAR(pixel.albedo.w, 0.8f, 1.0e-6f);
    CHECK_NEAR(pixel.material.x, 0.65f, 1.0e-6f); // roughness
    CHECK_NEAR(pixel.material.y, 0.30f, 1.0e-6f); // metallic
    // gbuffer.frag samples a white ORM fallback, so a missing map leaves AO at 1.0.
    CHECK_NEAR(pixel.material.z, 1.0f, 1.0e-6f);
    CHECK_NEAR(pixel.normal.z, 1.0f, 1.0e-5f);    // geometry normal, no map applied

    // A material without the normal-map bit does not report a missing normal map.
    StrataSwMaterial plain = material;
    plain.flags = kStrataSwMaterialOcclusion;
    const std::array<StrataSwMaterial, 1> plain_materials = {plain};
    const StrataSwGbuffer plain_result =
        strata_sw_resolve_gbuffer_cpu(image, one, plain_materials, view);
    CHECK(plain_result.stats.missing_normal == 0u);
    CHECK(plain_result.stats.missing_albedo == plain_result.stats.covered);
    CHECK(plain_result.stats.missing_orm == plain_result.stats.covered);

    // The NoShadow material flag must reach the packed GBuffer byte (bit 0), like the mesh path.
    StrataSwMaterial shadowless = material;
    shadowless.flags = kStrataSwMaterialNoShadow;
    shadowless.gbuffer_flags = 0u;
    const std::array<StrataSwMaterial, 1> shadowless_materials = {shadowless};
    const StrataSwGbuffer shadowless_result =
        strata_sw_resolve_gbuffer_cpu(image, one, shadowless_materials, view);
    CHECK_NEAR(shadowless_result.at(3u, 3u).material.w, 1.0f / 255.0f, 1.0e-6f);
}

TEST_CASE(strata_sw_gbuffer_backface_flips_the_normal_map_basis) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    StrataSwTexture flat_normal;
    flat_normal.width = 1u;
    flat_normal.height = 1u;
    flat_normal.format = StrataSwTextureFormat::Rgba8Unorm;
    flat_normal.rgba = {128u, 128u, 255u, 255u};
    const std::array<StrataSwTexture, 1> textures = {flat_normal};

    StrataSwMaterial material;
    material.base_color = {0.5f, 0.5f, 0.5f, 1.0f};
    material.params = {0.0f, 0.5f, 1.0f, 1.0f};
    material.normal_texture = 0u;
    material.flags = kStrataSwMaterialDoubleSided | kStrataSwMaterialNormalMap;
    material.normal_scale = 1.0f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    StrataSwTriangle front =
        screen_triangle_px(2.0f, 2.0f, 14.0f, 2.0f, 2.0f, 14.0f, width, height, 0.5f, 1u);
    StrataSwTriangle back =
        screen_triangle_px(2.0f, 2.0f, 2.0f, 14.0f, 14.0f, 2.0f, width, height, 0.5f, 1u);
    back.flags = kStrataSwTriangleDoubleSided;
    for (u32 corner = 0; corner < 3u; ++corner) {
        front.normal[corner] = {0.0f, 0.0f, 1.0f};
        back.normal[corner] = {0.0f, 0.0f, 1.0f};
        front.uv[corner] = back.uv[corner] = {0.5f, 0.5f};
        front.tangent[corner] = back.tangent[corner] = {1.0f, 0.0f, 0.0f, 1.0f};
    }
    const std::array<StrataSwTriangle, 1> front_list = {front};
    const std::array<StrataSwTriangle, 1> back_list = {back};
    const StrataSwImage front_image = strata_sw_rasterize_cpu(front_list, view);
    const StrataSwImage back_image = strata_sw_rasterize_cpu(back_list, view);
    const StrataSwGbuffer front_result =
        strata_sw_resolve_gbuffer_cpu(front_image, front_list, materials, view, textures);
    const StrataSwGbuffer back_result =
        strata_sw_resolve_gbuffer_cpu(back_image, back_list, materials, view, textures);
    CHECK(front_result.stats.backface == 0u);
    CHECK(back_result.stats.backface == back_result.stats.covered);
    CHECK(front_result.at(3u, 3u).normal.z > 0.99f);
    CHECK(back_result.at(3u, 3u).normal.z < -0.99f);
    CHECK(back_result.at(3u, 3u).normal.w == 0.0f);
    CHECK(dot(front_result.at(3u, 3u).normal.xyz(),
              back_result.at(3u, 3u).normal.xyz()) < -0.999f);
}

TEST_CASE(strata_sw_gbuffer_backface_barycentrics_match_the_mesh_path) {
    constexpr u32 width = 32u;
    constexpr u32 height = 24u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    // Clockwise in screen space -> negative signed area -> backface. The 0.1 px offset keeps
    // pixel centres off the exact edges: fill ownership there is arbitrary, and this test is
    // about the resolved attributes, not about which of two identical edges wins.
    StrataSwTriangle back = screen_triangle_px(2.1f, 2.1f, 2.1f, 21.9f, 29.9f, 2.1f, width,
                                               height, 0.5f, 1u);
    back.flags = kStrataSwTriangleDoubleSided;
    back.material_id = 0u;
    const Vec3 normals[3] = {normalize(Vec3{0.25f, 0.0f, 1.0f}),
                             normalize(Vec3{-0.30f, 0.10f, 1.0f}),
                             normalize(Vec3{0.10f, -0.20f, 1.0f})};
    const Vec2 uvs[3] = {{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 0.0f}};
    for (u32 corner = 0; corner < 3u; ++corner) {
        back.normal[corner] = normals[corner];
        back.uv[corner] = uvs[corner];
        back.tangent[corner] = {1.0f, 0.0f, 0.0f, 1.0f};
    }
    const std::array<StrataSwTriangle, 1> triangles = {back};
    StrataSwMaterial material;
    material.base_color = {0.2f, 0.6f, 0.3f, 1.0f};
    material.params = {0.1f, 0.4f, 1.0f, 1.0f};
    material.flags = kStrataSwMaterialDoubleSided;
    const std::array<StrataSwMaterial, 1> materials = {material};

    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    const StrataSwGbuffer resolved =
        strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view);
    const StrataSwGbuffer mesh = mesh_gbuffer_reference(triangles, materials, view);
    REQUIRE(resolved.valid());
    REQUIRE(mesh.valid());
    CHECK(resolved.stats.covered != 0u);
    CHECK(resolved.stats.backface == resolved.stats.covered);
    CHECK(resolved.stats.subpixel == 0u);

    u32 compared = 0;
    u32 coverage_mismatch = 0;
    f32 max_depth_error = 0.0f;
    f32 min_normal_dot = 1.0f;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const StrataSwGbufferPixel& a = resolved.at(x, y);
            const StrataSwGbufferPixel& b = mesh.at(x, y);
            const bool a_covered = a.normal.w != 0.0f || a.depth < 1.0f;
            const bool b_covered = b.normal.w != 0.0f || b.depth < 1.0f;
            if (a_covered != b_covered) {
                ++coverage_mismatch;
                continue;
            }
            if (!a_covered) {
                continue;
            }
            ++compared;
            max_depth_error = std::max(max_depth_error, std::abs(a.depth - b.depth));
            min_normal_dot = std::min(min_normal_dot, dot(a.normal.xyz(), b.normal.xyz()));
            CHECK(a.normal.w == b.normal.w);
        }
    }
    CHECK(compared != 0u);
    CHECK(coverage_mismatch == 0u);
    CHECK(max_depth_error <= 4.0f / static_cast<f32>(kStrataSwDepthMax));
    CHECK(min_normal_dot >= 0.9999f);
    std::printf("    backface parity %ux%u: %u pixels, depth %.3g, normal dot %.7f\n", width,
                height, compared, static_cast<double>(max_depth_error),
                static_cast<double>(min_normal_dot));
}

TEST_CASE(strata_sw_texture_oracle_decodes_srgb_before_filtering_and_repeats) {
    StrataSwTexture texture;
    texture.width = 2u;
    texture.height = 1u;
    texture.format = StrataSwTextureFormat::Rgba8Srgb;
    texture.rgba = {0u, 0u, 0u, 255u, 255u, 255u, 255u, 255u};

    // Halfway between black and white: decode each texel to linear, then filter -> 0.5.
    // Filtering the encoded values and decoding afterwards would give srgb_to_linear(0.5) ~= 0.214.
    const Vec4 middle = strata_sw_sample_texture(texture, Vec2{0.5f, 0.5f});
    CHECK_NEAR(middle.x, 0.5f, 1.0e-5f);
    CHECK_NEAR(middle.y, 0.5f, 1.0e-5f);
    CHECK_NEAR(middle.z, 0.5f, 1.0e-5f);

    // Repeat addressing matches the pass sampler: 1.5 and -0.5 both wrap to 0.5.
    CHECK_NEAR(strata_sw_sample_texture(texture, Vec2{1.5f, 0.5f}).x, 0.5f, 1.0e-6f);
    CHECK_NEAR(strata_sw_sample_texture(texture, Vec2{-0.5f, 0.5f}).x, 0.5f, 1.0e-6f);
}

TEST_CASE(strata_sw_synthetic_scene_uses_positive_clip_depth) {
    const std::vector<StrataSwTriangle> triangles = strata_sw_synthetic_scene(4u, 4u, 3u, 8u);
    REQUIRE(!triangles.empty());
    std::set<f32> depths;
    for (const StrataSwTriangle& triangle : triangles) {
        for (u32 corner = 0; corner < 3u; ++corner) {
            const f32 z = triangle.position[corner].z;
            // The preview rasterises with an identity view-projection; negative clip z clamps to
            // 0 and removes every depth layer.
            CHECK(z >= 0.0f);
            CHECK(z <= 1.0f);
            depths.insert(z);
        }
    }
    CHECK(depths.size() >= 2u);
}

TEST_CASE(strata_sw_gbuffer_subpixel_textured_pixel_is_defined) {
    constexpr u32 width = 24u;
    constexpr u32 height = 24u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    const std::array<StrataSwTexture, 3> textures = make_test_textures();
    StrataSwTriangle tiny =
        screen_triangle_px(10.10f, 10.10f, 10.25f, 10.12f, 10.12f, 10.28f, width, height, 0.6f,
                           3u);
    tiny.uv[0] = {0.25f, 0.25f};
    tiny.uv[1] = {0.75f, 0.25f};
    tiny.uv[2] = {0.25f, 0.75f};
    const std::array<StrataSwTriangle, 1> one = {tiny};
    StrataSwMaterial material;
    material.albedo_texture = 0u;
    material.normal_texture = 1u;
    material.orm_texture = 2u;
    material.flags = kStrataSwMaterialNormalMap | kStrataSwMaterialOcclusion;
    const std::array<StrataSwMaterial, 1> materials = {material};
    const StrataSwImage image = strata_sw_rasterize_cpu(one, view);
    REQUIRE(image.stats.subpixel == 1u);
    const StrataSwGbuffer resolved =
        strata_sw_resolve_gbuffer_cpu(image, one, materials, view, textures);
    REQUIRE(resolved.valid());
    CHECK(resolved.stats.subpixel == 1u);
    CHECK(resolved.stats.covered == 1u);
    CHECK(resolved.stats.textured == 1u);
    const StrataSwGbufferPixel& pixel = resolved.at(10u, 10u);
    for (f32 value : {pixel.albedo.x, pixel.albedo.y, pixel.albedo.z, pixel.normal.x,
                      pixel.normal.y, pixel.normal.z, pixel.material.x, pixel.material.y,
                      pixel.material.z}) {
        CHECK(std::isfinite(value));
    }
    CHECK_NEAR(length(pixel.normal.xyz()), 1.0f, 1.0e-5f);
}
