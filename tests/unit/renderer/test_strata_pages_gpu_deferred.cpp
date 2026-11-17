// test_strata_pages_gpu_deferred.cpp - The per-frame table publishing and the budget shrink.
//
// Split out of tests/unit/renderer/test_strata_pages_gpu.cpp by the module-layout
// split lane. The cases moved verbatim; the shared helpers now live in
// test_strata_pages_gpu_shared.h.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

#include "test_strata_pages_gpu_shared.h"

// The deferred GBuffer page path must fill the same channels as the flat indexed draw
// over the same cull set. Position is observed through the GBuffer depth attachment
// (there is no separate position target), and the material channel carries roughness in
// R and metalness in G. All four pages are resident, so this isolates decode/quantization.
TEST_CASE(strata_gpu_page_deferred_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_page_deferred_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_deferred_gbuffer_matches_flat_draw: compute or "
                    "GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());

    run_page_gbuffer_parity(gpu, strata, mesh, false, "resident");
}

// Root pages only: the cull shader substitutes a coarser ancestor for every finer page,
// so the page draw must shade exactly the fallback cluster set. The flat reference uses
// the same source index ranges as that fallback list, not the finer CPU cut.
TEST_CASE(strata_gpu_page_deferred_gbuffer_falls_back_to_ancestor) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_page_deferred_gbuffer_falls_back_to_ancestor");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_deferred_gbuffer_falls_back_to_ancestor: compute or "
                    "GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());
    REQUIRE(count_root_pages(strata) < strata.pages.size());

    run_page_gbuffer_parity(gpu, strata, mesh, true, "root-only");
}

// The skinned page path must write the same GBuffer channels as pbr_skinned.vert
// for the same real palette: position/depth, normal, albedo, material and velocity.
TEST_CASE(strata_gpu_skinned_page_deferred_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_skinned_page_deferred_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_skinned_page_deferred_gbuffer_matches_flat_draw: compute "
                    "or GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_skinned_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());
    REQUIRE(strata.has_skin());

    const std::vector<Mat4> palette = make_skin_palette();
    const renderer::strata::StrataPageDraw decision =
        renderer::strata::select_strata_page_draw({.product_has_geometry_pages = true,
                                                   .culler_pool_valid = true,
                                                   .page_pipeline_ready = true,
                                                   .opaque = true,
                                                   .alpha_mask = false,
                                                   .skinned = true,
                                                   .skin_cache = false,
                                                   .product_has_skin_stream = true,
                                                   .skinned_page_pipeline_ready = true,
                                                   .palette_bound = true,
                                                   .virtual_textured = false,
                                                   .bindless = false,
                                                   .material_representable = true});
    CHECK(decision.path == renderer::strata::StrataPageDrawPath::PageGeometry);

    run_page_gbuffer_parity(gpu, strata, mesh, false, "skinned", true, palette);
}

// The v2 previous-palette page permutation reads its second palette at set 1
// binding 7 and uses it only for the previous-clip position. With the previous
// palette equal to the live one, the permutation must produce a bit-comparable
// GBuffer to the flat skinned draw — this is the numeric readback gate for the
// binding-7 wiring and the velocity formula.
TEST_CASE(strata_gpu_prev_palette_page_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_prev_palette_page_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_prev_palette_page_gbuffer_matches_flat_draw: compute or "
                    "GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_skinned_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());
    REQUIRE(strata.has_skin());

    const std::vector<Mat4> palette = make_skin_palette();
    run_page_gbuffer_parity(gpu, strata, mesh, false, "prev-palette", true, palette, nullptr, nullptr,
                            palette);
}

// Deformation-differential oracle: with the live palette at identity and the
// previous palette translating every bone by (dx, dy, 0), the page velocity is
// 0.5 * (ndc - prev_ndc) * (1, -1). For the fixed parity camera and a flat
// grid at z = 0 this reduces to (0.5 * P00 / 3) * (0.02 - dx, dy), where 0.02
// is the camera's own x pan and P00 = 1/tan(30 deg). The flat draw keeps the
// live palette for its previous position, so it cannot serve as the oracle
// here; the analytic value does.
TEST_CASE(strata_gpu_prev_palette_velocity_matches_deformation_oracle) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_prev_palette_velocity_matches_deformation_oracle");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        return;
    }

    const asset::CookedMesh mesh = make_skinned_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_skin());

    constexpr f32 kDx = 0.15f;
    constexpr f32 kDy = 0.05f;
    std::vector<Mat4> live(renderer::kMaxSkinBones, Mat4::identity());
    std::vector<Mat4> previous(renderer::kMaxSkinBones, Mat4::identity());
    for (Mat4& matrix : previous) {
        matrix = Mat4::translation({kDx, kDy, 0.0f});
    }
    // The camera's 0.02 x offset orbits the target, so it adds no parallax at
    // the focal plane; only the palette delta contributes.
    constexpr f64 kScale = 0.5 * 1.7320508075688772 / 3.0;
    const Vec2 expected{static_cast<f32>(kScale * -kDx), static_cast<f32>(kScale * kDy)};
    run_page_gbuffer_parity(gpu, strata, mesh, false, "prev-deformation", true, live, nullptr, nullptr,
                            previous, expected);
}

// Alpha-masked page geometry must write the same GBuffer as the flat indexed
// ALPHA_MASK draw: albedo (including opacity), normal, material, velocity and
// coverage. The base-color map is a real 16x16 RGBA8 gradient, so two cutoffs
// select different diamond-free coverage boundaries while the page and flat
// paths sample the same texture slot and material cutoff.
TEST_CASE(strata_gpu_page_alpha_deferred_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_page_alpha_deferred_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_alpha_deferred_gbuffer_matches_flat_draw: compute "
                    "or GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_alpha_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());

    const std::vector<u8> texels = make_alpha_texels(16u);
    REQUIRE(texels.size() == 16u * 16u * 4u);

    const renderer::strata::StrataDeferredPageDrawCaps caps{
        .product_has_geometry_pages = true,
        .culler_pool_valid = true,
        .page_pipeline_ready = true,
        .opaque = false,
        .alpha_mask = true,
        .alpha_page_pipeline_ready = true,
        .alpha_material_representable =
            renderer::strata::strata_page_alpha_material_representable(renderer::ShaderPermutationAlphaMask),
        .skinned = false,
        .skin_cache = false,
        .product_has_skin_stream = false,
        .skinned_page_pipeline_ready = false,
        .palette_bound = true,
        .virtual_textured = false,
        .page_vtex_pipeline_ready = false,
        .vtex_descriptor_valid = false,
        .bindless = false,
        .material_representable = false,
        .frame_graph_deferred = true};
    CHECK(renderer::strata::select_strata_deferred_page_draw(caps).path ==
          renderer::strata::StrataDeferredPageDrawPath::PageGeometry);

    const f32 cutoffs[] = {0.25f, 0.75f};
    const char* labels[] = {"alpha-cutoff-0.25", "alpha-cutoff-0.75"};
    for (u32 index = 0; index < 2u; ++index) {
        const AlphaParity alpha{texels.data(), 16u, 16u, cutoffs[index]};
        run_page_gbuffer_parity(gpu, strata, mesh, false, labels[index], false, {}, nullptr, &alpha);
    }
}

// A skinned alpha-masked item must page through the SKINNING page module and write the
// same GBuffer channels as the flat skinned cutout draw: depth/position, normal, albedo
// with the cutout applied at the material's cutoff, the roughness/metalness material
// buffer and velocity. The grid carries two bones, the real 128-matrix palette and an
// alpha map with holes, so the two cutoffs select different coverage and the discarded
// pixel count must match exactly.
TEST_CASE(strata_gpu_skinned_page_alpha_deferred_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_skinned_page_alpha_deferred_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute || !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_skinned_page_alpha_deferred_gbuffer_matches_flat_draw: "
                    "compute or GBuffer formats unavailable\n");
        return;
    }

    const asset::CookedMesh mesh = make_skinned_alpha_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());
    REQUIRE(strata.has_skin());

    const std::vector<u8> texels = make_alpha_hole_texels(32u);
    REQUIRE(texels.size() == 32u * 32u * 4u);

    const renderer::strata::StrataDeferredPageDrawCaps caps{
        .product_has_geometry_pages = true,
        .culler_pool_valid = true,
        .page_pipeline_ready = true,
        .opaque = false,
        .alpha_mask = true,
        .alpha_page_pipeline_ready = false,
        .alpha_skinned_page_pipeline_ready = true,
        .alpha_material_representable =
            renderer::strata::strata_page_alpha_material_representable(renderer::ShaderPermutationAlphaMask),
        .skinned = true,
        .skin_cache = false,
        .product_has_skin_stream = true,
        .skinned_page_pipeline_ready = true,
        .palette_bound = true,
        .virtual_textured = false,
        .page_vtex_pipeline_ready = false,
        .vtex_descriptor_valid = false,
        .bindless = false,
        .material_representable = false,
        .frame_graph_deferred = true};
    CHECK(renderer::strata::select_strata_deferred_page_draw(caps).path ==
          renderer::strata::StrataDeferredPageDrawPath::PageGeometry);

    const std::vector<Mat4> palette = make_skin_palette();
    const f32 cutoffs[] = {0.25f, 0.75f};
    const char* labels[] = {"skinned-alpha-cutoff-0.25", "skinned-alpha-cutoff-0.75"};
    for (u32 index = 0; index < 2u; ++index) {
        const AlphaParity alpha{texels.data(), 32u, 32u, cutoffs[index]};
        run_page_gbuffer_parity(gpu, strata, mesh, false, labels[index], true, palette, nullptr, &alpha);
    }
}
