// test_strata_sw_transparent.cpp - opt-in transparent-material + bindless-material-index path for
// the Strata software visibility bridge.
//
// Strata transparent/bindless behaviour (see


// changed: it still resolves a single nearest fragment per pixel and has no blended permutation.
// The new path is the CPU/software oracle (StrataSwRaster.h/.cpp) plus host-side bindless material
// stats on StrataSwPass. HONEST REMAINING LIMITATION: there is no GPU back-to-front sort/blend;
// a full GPU transparent pipeline needs shader rewrites (transparent fragment list + ordering or
// weighted-blended OIT), which are outside this change. See the note in StrataSwRaster.h.
//
// The opt-in is at the API/table level: existing callers of strata_sw_rasterize_cpu() keep the
// byte-identical v1 visibility output; callers that need compositing opt in by setting a material's
// blend_mode to Translucent/Masked and calling strata_sw_composite_transparent_cpu().

#include "whale/renderer/GBuffer.h"
#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "unit/renderer/test_strata_sw_shared.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

// Two triangles forming a full-screen quad at `depth`, with `material_id`, front-facing under an
// identity view-projection (screen Y grows down, so these wind positive).
std::vector<StrataSwTriangle> full_quad(f32 x0, f32 y0, f32 x1, f32 y1, u32 width, u32 height,
                                        f32 depth, u32 material_id) {
    std::vector<StrataSwTriangle> result;
    result.push_back(screen_triangle_px(x0, y0, x1, y0, x0, y1, width, height, depth, 0u));
    result.push_back(screen_triangle_px(x1, y0, x1, y1, x0, y1, width, height, depth, 0u));
    for (StrataSwTriangle& triangle : result) {
        triangle.material_id = material_id;
    }
    return result;
}

StrataSwView test_view(u32 width, u32 height) {
    StrataSwView view;
    view.width = width;
    view.height = height;
    view.view_projection = Mat4::identity();
    return view;
}

StrataSwMaterial translucent_material(Vec4 color) {
    StrataSwMaterial material;
    material.base_color = color;
    material.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    return material;
}

} // namespace

TEST_CASE(strata_sw_transparent_opaque_default_path_is_byte_identical) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    const StrataSwView view = test_view(width, height);

    // A default material stays v1 opaque: blend_mode 0 with no alpha-mask flag resolves to Opaque,
    // and the record layout (96 bytes, blend_mode on the unread pad0 scalar) is unchanged.
    static_assert(sizeof(StrataSwMaterial) == 96);
    static_assert(offsetof(StrataSwMaterial, blend_mode) == 84);
    CHECK(StrataSwMaterial{}.blend_mode == 0u);
    CHECK(strata_sw_material_blend_mode(StrataSwMaterial{}) == StrataSwBlendMode::Opaque);

    // Two overlapping quads: far submitted first, near second. The v1 raster is nearest-wins.
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height,
                                                        0.6f, 0u);
    const std::vector<StrataSwTriangle> near = full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height,
                                                         0.3f, 0u);
    triangles.insert(triangles.end(), near.begin(), near.end());

    // No material table: the exact v1 call signature and behaviour.
    const StrataSwImage legacy = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(legacy.valid());
    const u64 center = legacy.key_at(4u, 4u);
    // Far quad = ids 1,2; near quad = ids 3,4. The centre sample is in the second triangle of the
    // near quad (id 4), which wins the depth test.
    CHECK(strata_sw_key_triangle(center) == 4u);
    CHECK(strata_sw_key_depth(center) == strata_sw_quantize_depth(0.3f));

    // Passing an explicit all-opaque material table (blend_mode 0) is byte-for-byte identical:
    // the opaque fast path never samples a texture or blends.
    const std::array<StrataSwMaterial, 2> opaque = {StrataSwMaterial{}, StrataSwMaterial{}};
    const StrataSwImage with_opaque = strata_sw_rasterize_cpu(triangles, view, opaque);
    REQUIRE(with_opaque.valid());
    CHECK(with_opaque.keys == legacy.keys);
    CHECK(with_opaque.cluster == legacy.cluster);
    CHECK(with_opaque.stats.covered == legacy.stats.covered);
}

TEST_CASE(strata_sw_transparent_two_quads_compose_back_to_front) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    const StrataSwView view = test_view(width, height);

    // Submission order is deliberately WRONG (near first, far second). A naive painter's walk in
    // submission order would composite blue then red and produce (0.5, 0, 0.25); the correct
    // back-to-front sort composites red then blue and produces (0.25, 0, 0.5).
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height,
                                                        0.3f, 1u); // near, blue, id 1
    const std::vector<StrataSwTriangle> far = full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height,
                                                        0.6f, 0u); // far, red, id 2
    triangles.insert(triangles.end(), far.begin(), far.end());

    const std::array<StrataSwMaterial, 2> materials = {
        translucent_material({1.0f, 0.0f, 0.0f, 0.5f}), // id 0: red
        translucent_material({0.0f, 0.0f, 1.0f, 0.5f}), // id 1: blue
    };
    const StrataSwComposite composite =
        strata_sw_composite_transparent_cpu(triangles, materials, view);
    REQUIRE(composite.valid());
    CHECK(composite.stats.triangles == 4u);
    CHECK(composite.stats.used_materials == 2u);
    CHECK(composite.stats.oob_material_fallbacks == 0u);
    CHECK(composite.stats.transparent_fragments > 0u);
    CHECK(composite.stats.opaque_fragments == 0u);
    CHECK(composite.stats.covered == width * height);

    const StrataSwCompositePixel pixel = composite.at(4u, 4u);
    // source-over: blue over red -> (0.25, 0, 0.5), alpha 0.75.
    CHECK(std::abs(pixel.color.x - 0.25f) <= 1.0e-5f);
    CHECK(std::abs(pixel.color.y - 0.00f) <= 1.0e-5f);
    CHECK(std::abs(pixel.color.z - 0.50f) <= 1.0e-5f);
    CHECK(std::abs(pixel.color.w - 0.75f) <= 1.0e-5f);
    // The centre sample (4.5, 4.5) lies in the second triangle of each quad (x + y > 8), so the
    // nearest fragment is the blue quad's second triangle (id 2).
    CHECK(pixel.top_triangle == 2u);
    CHECK(std::abs(pixel.depth - static_cast<f32>(strata_sw_quantize_depth(0.3f)) /
                                     static_cast<f32>(kStrataSwDepthMax)) <= 1.0e-6f);

    // Sanity: the wrong (front-to-back) order would give (0.5, 0, 0.25) - a different value.
    CHECK(std::abs(pixel.color.x - 0.5f) > 0.1f);
}

TEST_CASE(strata_sw_transparent_masked_material_discards_below_cutoff) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    const StrataSwView view = test_view(width, height);
    const std::vector<StrataSwTriangle> triangles =
        full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height, 0.4f, 0u);

    StrataSwTexture alpha_texture;
    alpha_texture.width = 1u;
    alpha_texture.height = 1u;
    alpha_texture.format = StrataSwTextureFormat::Rgba8Unorm;
    const std::array<StrataSwTexture, 1> textures = {alpha_texture};

    StrataSwMaterial masked;
    masked.base_color = {1.0f, 1.0f, 1.0f, 1.0f};
    masked.blend_mode = static_cast<u32>(StrataSwBlendMode::Masked);
    masked.alpha_texture = 0u;
    masked.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> materials = {masked};

    // Alpha 64 (~0.251) < 0.5: every fragment is discarded, so the target stays clear.
    alpha_texture.rgba = {255u, 255u, 255u, 64u};
    const std::array<StrataSwTexture, 1> cut = {alpha_texture};
    const StrataSwComposite cut_result =
        strata_sw_composite_transparent_cpu(triangles, materials, view, cut);
    REQUIRE(cut_result.valid());
    CHECK(cut_result.stats.alpha_discarded > 0u);
    CHECK(cut_result.stats.covered == 0u);
    CHECK(cut_result.stats.opaque_fragments == 0u);
    CHECK(cut_result.at(4u, 4u).top_triangle == 0u);
    CHECK(cut_result.at(4u, 4u).color.w == 0.0f);

    // Alpha 255 (1.0) >= 0.5: every fragment survives and the material is opaque.
    alpha_texture.rgba = {255u, 255u, 255u, 255u};
    const std::array<StrataSwTexture, 1> keep = {alpha_texture};
    const StrataSwComposite keep_result =
        strata_sw_composite_transparent_cpu(triangles, materials, view, keep);
    REQUIRE(keep_result.valid());
    CHECK(keep_result.stats.alpha_discarded == 0u);
    CHECK(keep_result.stats.opaque_fragments > 0u);
    CHECK(keep_result.stats.covered == width * height);
    const StrataSwCompositePixel pixel = keep_result.at(4u, 4u);
    CHECK(std::abs(pixel.color.x - 1.0f) <= 1.0e-5f);
    CHECK(std::abs(pixel.color.w - 1.0f) <= 1.0e-5f);
    CHECK(pixel.top_triangle == 2u); // centre sample is in the quad's second triangle

    // An untextured material that only sets the legacy alpha-mask flag still resolves to Masked,
    // preserving v1 cutout semantics for callers that never set blend_mode.
    StrataSwMaterial legacy_mask;
    legacy_mask.flags = kStrataSwMaterialAlphaMask;
    CHECK(strata_sw_material_blend_mode(legacy_mask) == StrataSwBlendMode::Masked);
}

TEST_CASE(strata_sw_transparent_oob_material_falls_back_and_is_counted) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    const StrataSwView view = test_view(width, height);

    // Resolver contract, mirroring strata_sw_resolve_skin_record().
    CHECK(strata_sw_resolve_material_index(0u, 2u) == 0u);
    CHECK(strata_sw_resolve_material_index(1u, 2u) == 1u);
    CHECK(strata_sw_resolve_material_index(2u, 2u) == kStrataSwNoMaterial);
    CHECK(strata_sw_resolve_material_index(99u, 1u) == kStrataSwNoMaterial);

    // One in-range opaque material, one triangle naming an out-of-range index.
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 4.0f, 8.0f, width, height,
                                                        0.4f, 0u);
    const std::vector<StrataSwTriangle> bad = full_quad(4.0f, 0.0f, 8.0f, 8.0f, width, height,
                                                        0.4f, 7u);
    triangles.insert(triangles.end(), bad.begin(), bad.end());
    const std::array<StrataSwMaterial, 1> materials = {StrataSwMaterial{}};

    const StrataSwComposite composite =
        strata_sw_composite_transparent_cpu(triangles, materials, view);
    REQUIRE(composite.valid());
    // Both triangles of the bad quad name id 7; the counter is per submitted triangle.
    CHECK(composite.stats.oob_material_fallbacks == 2u);
    CHECK(composite.stats.used_materials == 1u);
    CHECK(composite.stats.opaque_fragments > 0u);
    // The OOB triangles fell back to the default opaque material (white, alpha 1) rather than
    // reading past the table; both halves of the target are covered.
    CHECK(composite.stats.covered == width * height);
    CHECK(std::abs(composite.at(6u, 4u).color.w - 1.0f) <= 1.0e-5f);
}

TEST_CASE(strata_sw_transparent_bindless_table_128_materials_no_oob) {
    constexpr u32 width = 8u;
    constexpr u32 height = 8u;
    constexpr u32 count = 128u;
    const StrataSwView view = test_view(width, height);

    std::vector<StrataSwMaterial> materials(count);
    for (u32 i = 0u; i < count; ++i) {
        materials[i].base_color = {static_cast<f32>(i) / static_cast<f32>(count), 0.0f, 0.0f, 1.0f};
        materials[i].blend_mode = 0u; // opaque; v1 fill rules
    }
    std::vector<StrataSwTriangle> triangles;
    for (u32 i = 0u; i < count; ++i) {
        std::vector<StrataSwTriangle> one =
            full_quad(0.0f, 0.0f, 8.0f, 8.0f, width, height, 0.2f + 0.005f * i, i);
        triangles.insert(triangles.end(), one.begin(), one.end());
        // Every id must resolve inside the table: no fixed-capacity assumption, no OOB fallback.
        CHECK(strata_sw_resolve_material_index(i, count) == i);
    }

    const StrataSwComposite composite =
        strata_sw_composite_transparent_cpu(triangles, materials, view);
    REQUIRE(composite.valid());
    CHECK(composite.stats.triangles == count * 2u);
    CHECK(composite.stats.used_materials == count);
    CHECK(composite.stats.oob_material_fallbacks == 0u);
    CHECK(composite.stats.covered == width * height);
    CHECK(composite.at(4u, 4u).top_triangle != 0u);
}

TEST_CASE(strata_sw_gpu_bindless_material_stats_accessors) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_bindless_material_stats_accessors");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_bindless_material_stats: unsupported\n");
        return;
    }

    constexpr u32 width = 16u;
    constexpr u32 height = 16u;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());
    // Creation installs one default material.
    CHECK(pass.used_material_count() == 0u);
    CHECK(pass.oob_material_fallback_count() == 0u);

    const std::array<StrataSwMaterial, 3> materials = {StrataSwMaterial{}, StrataSwMaterial{},
                                                       StrataSwMaterial{}};
    REQUIRE(pass.set_materials(materials));

    std::vector<StrataSwTriangle> triangles;
    for (u32 id : {0u, 1u, 2u, 0u, 99u}) {
        std::vector<StrataSwTriangle> one =
            full_quad(0.0f, 0.0f, 16.0f, 16.0f, width, height, 0.4f, id);
        triangles.insert(triangles.end(), one.begin(), one.end());
    }
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    CHECK(pass.used_material_count() == 3u);  // ids 0, 1, 2 are live
    CHECK(pass.oob_material_fallback_count() == 2u); // id 99 on two triangles (one quad = 2 tris)

    // Shrinking the table recomputes from the same ids, in the other API order. Among
    // {0, 1, 2, 0, 99} each quad contributes 2 triangles: id 2 -> 2 tris and id 99 -> 2 tris are
    // now out of range, so oob == 4 and only ids 0, 1 remain live.
    const std::array<StrataSwMaterial, 2> smaller = {StrataSwMaterial{}, StrataSwMaterial{}};
    REQUIRE(pass.set_materials(smaller));
    CHECK(pass.used_material_count() == 2u);
    CHECK(pass.oob_material_fallback_count() == 4u);
}
