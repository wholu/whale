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

namespace {

// Constant alpha payload. `alpha` is quantised to RGBA8, so callers derive their cutoff from the
// quantised value when they need an exact boundary.
StrataSwTexture make_solid_alpha_texture(u8 alpha) {
    StrataSwTexture texture;
    texture.width = 1u;
    texture.height = 1u;
    texture.format = StrataSwTextureFormat::Rgba8Unorm;
    texture.rgba = {255u, 255u, 255u, alpha};
    return texture;
}

// Two triangles covering the whole target, UV (0,0) top-left to (1,1) bottom-right, at `depth`.
std::vector<StrataSwTriangle> full_screen_quad(u32 width, u32 height, f32 depth,
                                                        u32 material_id) {
    std::vector<StrataSwTriangle> triangles;
    StrataSwTriangle first = screen_triangle_px(
        0.0f, 0.0f, static_cast<f32>(width), 0.0f, 0.0f, static_cast<f32>(height), width,
        height, depth, 1u);
    first.uv[0] = {0.0f, 0.0f};
    first.uv[1] = {1.0f, 0.0f};
    first.uv[2] = {0.0f, 1.0f};
    first.material_id = material_id;
    triangles.push_back(first);

    StrataSwTriangle second = screen_triangle_px(
        static_cast<f32>(width), 0.0f, static_cast<f32>(width), static_cast<f32>(height), 0.0f,
        static_cast<f32>(height), width, height, depth, 2u);
    second.uv[0] = {1.0f, 0.0f};
    second.uv[1] = {1.0f, 1.0f};
    second.uv[2] = {0.0f, 1.0f};
    second.material_id = material_id;
    triangles.push_back(second);
    return triangles;
}

} // namespace

TEST_CASE(strata_sw_top_left_rule_owns_the_shared_edge_once) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    std::vector<StrataSwTriangle> triangles;
    // Four triangles tile the 8x8 target. The left half is split along a diagonal, the right
    // half likewise, and the only vertical shared edge is x = 3.5.
    triangles.push_back(
        screen_triangle_px(0.0f, 0.0f, 3.5f, 0.0f, 3.5f, 8.0f, width, height, 0.4f, 1u));
    triangles.push_back(
        screen_triangle_px(0.0f, 0.0f, 3.5f, 8.0f, 0.0f, 8.0f, width, height, 0.4f, 2u));
    // Triangle 2 owns the shared edge: p2 -> p0 is (3.5, 8) -> (3.5, 0), a left edge.
    triangles.push_back(
        screen_triangle_px(3.5f, 0.0f, 8.0f, 8.0f, 3.5f, 8.0f, width, height, 0.4f, 3u));
    triangles.push_back(
        screen_triangle_px(3.5f, 0.0f, 8.0f, 0.0f, 8.0f, 8.0f, width, height, 0.4f, 4u));

    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(image.valid());
    REQUIRE(image.stats.covered == width * height);
    for (u32 y = 0; y < height; ++y) {
        const u64 key = image.key_at(3u, y); // x = 3, centre 3.5, exactly on the shared edge
        CHECK(strata_sw_key_triangle(key) == 3u);
    }
    // No pixel is covered twice or left empty: the union is the full 8x8 target.
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            CHECK(strata_sw_key_triangle(image.key_at(x, y)) != 0u);
        }
    }
}

TEST_CASE(strata_sw_depth_tie_breaks_on_triangle_id) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    std::vector<StrataSwTriangle> triangles;
    // Identical geometry and depth. The lower list index must win the tie.
    triangles.push_back(
        screen_triangle_px(2.0f, 2.0f, 14.0f, 2.0f, 2.0f, 14.0f, width, height, 0.5f, 7u));
    triangles.push_back(
        screen_triangle_px(2.0f, 2.0f, 14.0f, 2.0f, 2.0f, 14.0f, width, height, 0.5f, 9u));

    StrataSwView view;
    view.width = width;
    view.height = height;
    const StrataSwImage first = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(first.valid());
    REQUIRE(first.stats.covered != 0u);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u32 triangle = strata_sw_key_triangle(first.key_at(x, y));
            if (triangle != 0u) {
                CHECK(triangle == 1u);
                CHECK(first.cluster_at(x, y) == 8u); // cluster 7 + 1
            }
        }
    }
    // The output is independent of the rasteriser's internal traversal order.
    const StrataSwImage second = strata_sw_rasterize_cpu(triangles, view);
    CHECK(first.keys == second.keys);
    CHECK(first.cluster == second.cluster);
}

TEST_CASE(strata_sw_backface_and_off_screen_are_culled) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    view.backface_cull = true;

    // Reversed winding (screen area negative).
    StrataSwTriangle backface =
        screen_triangle_px(2.0f, 2.0f, 2.0f, 14.0f, 14.0f, 2.0f, width, height, 0.2f, 1u);
    const StrataSwImage culled = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&backface, 1u), view);
    CHECK(culled.stats.covered == 0u);
    CHECK(culled.stats.culled == 1u);

    // Double-sided draws the same reversed triangle.
    backface.flags = kStrataSwTriangleDoubleSided;
    const StrataSwImage double_sided = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&backface, 1u), view);
    CHECK(double_sided.stats.covered != 0u);

    // Entirely outside the viewport. The centroid fallback must not pull it in.
    StrataSwTriangle off_screen =
        screen_triangle_px(-12.0f, -12.0f, -4.0f, -12.0f, -12.0f, -4.0f, width, height, 0.3f, 2u);
    const StrataSwImage off = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&off_screen, 1u), view);
    CHECK(off.stats.covered == 0u);
    CHECK(off.stats.subpixel == 0u);

    // A finite clip position that projects beyond the 1e7 screen bound is `invalid`, not
    // `clipped`; the old shared counter made a huge-screen scene look near-plane culled.
    StrataSwTriangle huge =
        screen_triangle_px(1.5e7f, 2.0f, 1.5e7f + 64.0f, 2.0f, 1.5e7f, 3.0f, width, height, 0.3f,
                           3u);
    const StrataSwImage huge_image =
        strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&huge, 1u), view);
    CHECK(huge_image.stats.covered == 0u);
    CHECK(huge_image.stats.culled == 1u);
    CHECK(huge_image.stats.invalid == 1u);
    CHECK(huge_image.stats.clipped == 0u);

    // clip w <= 1e-6 is the near-plane rejection and is the only path that increments
    // `clipped`. A zero view-projection makes every clip w zero.
    StrataSwView near_plane = view;
    near_plane.view_projection = Mat4::zero();
    const StrataSwImage near_image = strata_sw_rasterize_cpu(
        std::span<const StrataSwTriangle>(&backface, 1u), near_plane);
    CHECK(near_image.stats.covered == 0u);
    CHECK(near_image.stats.culled == 1u);
    CHECK(near_image.stats.clipped == 1u);
    CHECK(near_image.stats.invalid == 0u);
}

TEST_CASE(strata_sw_subpixel_triangle_uses_the_centroid_fallback) {
    constexpr u32 width = 24u;
    constexpr u32 height = 24u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    // All three vertices live inside pixel (10, 10); no pixel centre is covered.
    StrataSwTriangle tiny =
        screen_triangle_px(10.10f, 10.10f, 10.25f, 10.12f, 10.12f, 10.28f, width, height, 0.6f,
                           3u);
    const StrataSwImage image = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&tiny, 1u), view);
    REQUIRE(image.valid());
    CHECK(image.stats.covered == 1u);
    CHECK(image.stats.subpixel == 1u);
    CHECK(strata_sw_key_triangle(image.key_at(10u, 10u)) == 1u);
    CHECK(image.cluster_at(10u, 10u) == 4u);

    // Disabling the fallback leaves the sub-pixel triangle invisible.
    view.subpixel_fallback = false;
    const StrataSwImage strict = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(&tiny, 1u), view);
    CHECK(strict.stats.covered == 0u);
}

TEST_CASE(strata_sw_alpha_cutout_owns_no_pixel_on_the_cut_half) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    const std::vector<StrataSwTriangle> triangles = full_screen_quad(width, height, 0.4f, 0u);
    const StrataSwTexture half_alpha = make_half_alpha_texture(4u);
    const std::array<StrataSwTexture, 1> textures = {half_alpha};
    StrataSwMaterial material;
    material.base_color = {0.20f, 0.60f, 0.35f, 1.0f};
    material.flags = kStrataSwMaterialAlphaMask;
    material.alpha_texture = 0u;
    material.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    const StrataSwImage image =
        strata_sw_rasterize_cpu(triangles, view, materials, textures);
    REQUIRE(image.valid());
    // u < 0.5 is discarded; the mask's ramp crosses the cutoff between pixel columns 7 and 8.
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u32 triangle_id = strata_sw_key_triangle(image.key_at(x, y));
            if (x < width / 2u) {
                CHECK(triangle_id == 0u);
                CHECK(image.key_at(x, y) == strata_sw_empty_key());
            } else {
                CHECK(triangle_id != 0u);
            }
        }
    }
    CHECK(image.stats.covered == width * height / 2u);
    CHECK(image.stats.alpha_discarded == width * height / 2u);

    // The alpha texture is not the albedo: a surviving pixel still resolves the base colour, and
    // a cut pixel stays empty (not black geometry).
    const StrataSwGbuffer gbuffer =
        strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view, textures);
    REQUIRE(gbuffer.valid());
    CHECK(gbuffer.at(2u, 2u).depth >= 1.0f);
    CHECK(gbuffer.at(2u, 2u).albedo.x == 0.0f);
    CHECK_NEAR(gbuffer.at(12u, 12u).albedo.x, 0.20f, 1.0e-6f);

    // The flag clear, a missing slot, an out-of-range slot and an invalid payload are all opaque.
    const auto check_opaque = [&](const StrataSwMaterial& candidate,
                                  std::span<const StrataSwTexture> texture_span) {
        const std::array<StrataSwMaterial, 1> single = {candidate};
        const StrataSwImage result =
            strata_sw_rasterize_cpu(triangles, view, single, texture_span);
        CHECK(result.stats.covered == width * height);
        CHECK(result.stats.alpha_discarded == 0u);
    };
    StrataSwMaterial opaque = material;
    opaque.flags = 0u;
    check_opaque(opaque, textures);

    opaque = material;
    opaque.alpha_texture = kStrataSwNoTexture;
    check_opaque(opaque, textures);

    opaque = material;
    opaque.alpha_texture = 7u;
    check_opaque(opaque, textures);

    opaque = material;
    StrataSwTexture invalid;
    invalid.width = 4u;
    invalid.height = 4u; // no payload: valid() is false
    const std::array<StrataSwTexture, 1> invalid_textures = {invalid};
    check_opaque(opaque, invalid_textures);
}

TEST_CASE(strata_sw_alpha_cut_covered_centre_suppresses_the_centroid_fallback) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    // Pixel centre (5.5, 5.5) is the only centre covered; the triangle's centroid lands in
    // pixel (6, 5). The mask cuts the centre's u (~1/3) and passes the centroid's u (~2/3), so
    // a coverage signal taken after the alpha test let the fallback write a spurious pixel.
    StrataSwTriangle triangle =
        screen_triangle_px(5.0f, 5.45f, 6.5f, 5.55f, 6.5f, 5.75f, width, height, 0.5f, 0u);
    triangle.uv[0] = {0.0f, 0.5f};
    triangle.uv[1] = {1.0f, 0.5f};
    triangle.uv[2] = {1.0f, 0.5f};
    const std::array<StrataSwTriangle, 1> triangles = {triangle};

    const std::array<StrataSwTexture, 1> textures = {make_half_alpha_texture(4u)};
    StrataSwMaterial material;
    material.flags = kStrataSwMaterialAlphaMask;
    material.alpha_texture = 0u;
    material.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> materials = {material};

    // Guard the fixture: exactly one centre is covered and the centroid is in another pixel.
    const f32 centroid_x = (5.0f + 6.5f + 6.5f) / 3.0f;
    const f32 centroid_y = (5.45f + 5.55f + 5.75f) / 3.0f;
    CHECK(std::floor(centroid_x) == 6.0f);
    CHECK(std::floor(centroid_y) == 5.0f);
    CHECK(!strata_sw_alpha_test(material, textures, {1.0f / 3.0f, 0.5f}));
    CHECK(strata_sw_alpha_test(material, textures, {2.0f / 3.0f, 0.5f}));
    StrataSwMaterial opaque = material;
    opaque.flags = 0u;
    const std::array<StrataSwMaterial, 1> opaque_materials = {opaque};
    const StrataSwImage opaque_image =
        strata_sw_rasterize_cpu(triangles, view, opaque_materials, textures);
    CHECK(opaque_image.stats.covered == 1u);
    CHECK(strata_sw_key_triangle(opaque_image.key_at(5u, 5u)) == 1u);

    // The cut centre owns no pixel and the centroid is not evaluated as a retry.
    const StrataSwImage image =
        strata_sw_rasterize_cpu(triangles, view, materials, textures);
    REQUIRE(image.valid());
    CHECK(image.stats.alpha_discarded == 1u);
    CHECK(image.stats.covered == 0u);
    CHECK(image.stats.subpixel == 0u);
    CHECK(image.key_at(5u, 5u) == strata_sw_empty_key());
    CHECK(image.key_at(6u, 5u) == strata_sw_empty_key());
}

TEST_CASE(strata_sw_alpha_test_uses_the_base_color_opacity) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    const std::vector<StrataSwTriangle> triangles = full_screen_quad(width, height, 0.4f, 0u);
    const StrataSwTexture solid = make_solid_alpha_texture(255u);
    const std::array<StrataSwTexture, 1> textures = {solid};

    // pbr.frag and gbuffer.frag test `(base_color * texture(...)).a`. A tint opacity of 0.5 with a
    // fully opaque mask therefore yields 0.5: it must be cut at cutoff 0.75 and kept at cutoff 0.5.
    StrataSwMaterial material;
    material.base_color = {0.5f, 0.5f, 0.5f, 0.5f};
    material.flags = kStrataSwMaterialAlphaMask;
    material.alpha_texture = 0u;
    material.alpha_cutoff = 0.75f;
    CHECK(!strata_sw_alpha_test(material, textures, {0.5f, 0.5f}));
    const std::array<StrataSwMaterial, 1> cut = {material};
    const StrataSwImage cut_image = strata_sw_rasterize_cpu(triangles, view, cut, textures);
    CHECK(cut_image.stats.covered == 0u);
    CHECK(cut_image.stats.alpha_discarded == width * height);

    material.alpha_cutoff = 0.5f;
    CHECK(strata_sw_alpha_test(material, textures, {0.5f, 0.5f}));
    const std::array<StrataSwMaterial, 1> kept = {material};
    CHECK(strata_sw_rasterize_cpu(triangles, view, kept, textures).stats.covered ==
          width * height);
}

TEST_CASE(strata_sw_alpha_cutoff_boundary_is_inclusive) {
    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwView view;
    view.width = width;
    view.height = height;
    const std::vector<StrataSwTriangle> triangles = full_screen_quad(width, height, 0.4f, 0u);

    // One texel of 128/255. Alpha == cutoff passes because the branch discards only below it.
    const StrataSwTexture alpha = make_solid_alpha_texture(128u);
    const std::array<StrataSwTexture, 1> textures = {alpha};
    const f32 exact = 128.0f / 255.0f;
    StrataSwMaterial material;
    material.flags = kStrataSwMaterialAlphaMask;
    material.alpha_texture = 0u;
    material.alpha_cutoff = exact;
    const std::array<StrataSwMaterial, 1> materials = {material};
    CHECK(strata_sw_alpha_test(material, textures, {0.5f, 0.5f}));
    const StrataSwImage inclusive =
        strata_sw_rasterize_cpu(triangles, view, materials, textures);
    CHECK(inclusive.stats.covered == width * height);
    CHECK(inclusive.stats.alpha_discarded == 0u);

    // One ULP above the sample discards every fragment.
    material.alpha_cutoff = std::nextafter(exact, 1.0f);
    const std::array<StrataSwMaterial, 1> strict = {material};
    CHECK(!strata_sw_alpha_test(material, textures, {0.5f, 0.5f}));
    const StrataSwImage discarded =
        strata_sw_rasterize_cpu(triangles, view, strict, textures);
    CHECK(discarded.stats.covered == 0u);
    CHECK(discarded.stats.alpha_discarded == width * height);

    // Cutoff 0 keeps everything, cutoff 1 cuts every sample below full opacity.
    material.alpha_cutoff = 0.0f;
    const std::array<StrataSwMaterial, 1> zero = {material};
    CHECK(strata_sw_rasterize_cpu(triangles, view, zero, textures).stats.covered ==
          width * height);
    material.alpha_cutoff = 1.0f;
    const std::array<StrataSwMaterial, 1> one = {material};
    CHECK(strata_sw_rasterize_cpu(triangles, view, one, textures).stats.covered == 0u);
}

TEST_CASE(strata_sw_clear_is_empty_and_budget_is_bounded) {
    constexpr u32 width = 320u;
    constexpr u32 height = 180u;
    StrataSwView view;
    view.width = width;
    view.height = height;

    const StrataSwImage clear = strata_sw_clear_image(width, height);
    REQUIRE(clear.valid());
    CHECK(clear.stats.covered == 0u);
    CHECK(clear.stats.bytes == static_cast<u64>(width) * height * 12u);
    for (u64 key : clear.keys) {
        CHECK(key == strata_sw_empty_key());
    }
    CHECK(!strata_sw_clear_image(0u, 32u).valid());

    const StrataSwImage empty = strata_sw_rasterize_cpu(std::span<const StrataSwTriangle>(), view);
    REQUIRE(empty.valid());
    CHECK(empty.stats.triangles == 0u);
    CHECK(empty.stats.covered == 0u);
    CHECK(empty.keys == clear.keys);
    // Depth 24 bits, key 8 bytes, cluster 4 bytes: one 720p target is under 14 MiB.
    CHECK(clear.stats.bytes < 14ull * 1024ull * 1024ull);

    const std::vector<StrataSwTriangle> scene = strata_sw_synthetic_scene(32u, 18u, 3u, 8u);
    CHECK(scene.size() > 2048u);
    const StrataSwImage synthetic = strata_sw_rasterize_cpu(scene, view);
    CHECK(synthetic.stats.covered != 0u);
    CHECK(synthetic.stats.covered <= width * height);
    CHECK(synthetic.stats.subpixel == 0u); // the quads are larger than a pixel
}
