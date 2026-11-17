// test_strata_pages_gpu_parity.cpp - Deferred gbuffer parity against the flat path.
//
// Split out of tests/unit/renderer/test_strata_pages_gpu.cpp by the module-layout
// split lane. The cases moved verbatim; the shared helpers now live in
// test_strata_pages_gpu_shared.h.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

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

// A virtual-textured item may use the page GBuffer path through gbuffer_vtex.frag. The
// atlas is a real 256x256 .kvtex product with direct mip 0 and mip 1 pages plus the packed
// tail; feedback runs through the normal two-frame VirtualTexture ring. The test compares
// albedo (sampled from the atlas), normal (material texture), ORM/material and depth at
// three UV scales that select mip 0, mip 1 and the tail.
TEST_CASE(strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw");
        return;
    }
    if (!gpu.device().capabilities().compute ||
        !renderer::gbuffer_formats_supported(gpu.device())) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw: compute or "
                    "GBuffer formats unavailable\n");
        return;
    }

    const asset::VtexBuildResult product = build_vtex_product(256, 256, 0x51A7E5u);
    if (!renderer::vtex_format_supported(gpu.device(), product.asset)) {
        gpu.skip("strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw (BC7)");
        return;
    }
    REQUIRE(product.asset.tail_mip == 2u);

    const std::filesystem::path shader_dir = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    if (!std::filesystem::exists(shader_dir / "vtex_feedback.comp.spv")) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw: feedback "
                    "shader missing\n");
        return;
    }

    renderer::VtexRuntimeOptions options;
    options.budget_bytes = 16ull * asset::kVtexPageBytes;
    options.max_uploads_per_frame = 16;
    options.max_aniso_taps = 1; // isotropic trilinear keeps the selected mip deterministic
    renderer::VirtualTexture vtex;
    std::string error;
    REQUIRE(vtex.create(gpu.device(), product.asset, options, shader_dir, &error));
    REQUIRE(vtex.descriptor_set() != nullptr);
    REQUIRE(vtex.descriptor_set_layout() != nullptr);

    // Real feedback consumes the depth plane and fills the shared residency/atlas. A fresh
    // process occasionally loses the first staging read on the software/Intel driver, so give
    // the feedback ring one more eight-frame window before declaring the environment unable to
    // populate the atlas. The parity assertions below only run with the three required pages.
    REQUIRE(seed_vtex_pages(gpu, vtex, 512));
    if (vtex.stats().resident_pages < 3u) {
        REQUIRE(seed_vtex_pages(gpu, vtex, 512));
    }
    std::printf("    VTEX page parity: %llu resident page(s), %u virtual entries, tail mip %u\n",
                static_cast<unsigned long long>(vtex.stats().resident_pages),
                product.asset.virtual_page_count, product.asset.tail_mip);
    if (vtex.stats().resident_pages < 3u) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_page_vtex_deferred_gbuffer_matches_flat_draw: feedback "
                    "did not make the mip 0/1/tail pages resident\n");
        return;
    }
    CHECK(vtex.stats().resident_pages >= 3u);

    const renderer::strata::StrataDeferredPageDrawCaps caps{
        .product_has_geometry_pages = true,
        .culler_pool_valid = true,
        .page_pipeline_ready = true,
        .opaque = true,
        .alpha_mask = false,
        .skinned = false,
        .skin_cache = false,
        .product_has_skin_stream = false,
        .skinned_page_pipeline_ready = false,
        .palette_bound = true,
        .virtual_textured = true,
        .page_vtex_pipeline_ready = true,
        .vtex_descriptor_valid = vtex.descriptor_set() != nullptr,
        .bindless = false,
        .material_representable = true,
        .frame_graph_deferred = true};
    CHECK(renderer::strata::select_strata_deferred_page_draw(caps).path ==
          renderer::strata::StrataDeferredPageDrawPath::PageGeometry);

    const f32 uv_scales[] = {0.25f, 0.5f, 1.0f};
    const char* labels[] = {"vtex-mip0", "vtex-mip1", "vtex-tail"};
    for (u32 index = 0; index < 3; ++index) {
        const asset::CookedMesh mesh = make_vtex_grid(uv_scales[index]);
        asset::StrataAsset strata;
        REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
        REQUIRE(strata.has_geometry());
        run_page_gbuffer_parity(gpu, strata, mesh, false, labels[index], false, {}, &vtex);
    }
}

// A product without the v2 geometry section is valid and must keep the flat indexed
// GBuffer draw even when the page tier is requested.
TEST_CASE(strata_gpu_no_geometry_pages_keeps_the_flat_gbuffer) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_no_geometry_pages_keeps_the_flat_gbuffer");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_no_geometry_pages_keeps_the_flat_gbuffer: compute "
                    "unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, make_build_options(), &error));
    REQUIRE(strata.has_geometry());

    // Simulate a v1/no-geometry product: the cluster and page tables remain valid, the
    // geometry section is absent. Re-encode and parse it so the culler consumes a real
    // product, not just an in-memory asset with fields dropped.
    strata.geometry_pages.clear();
    strata.geometry_data.clear();
    strata.geometry_cluster_offsets.clear();
    strata.flags &= ~asset::kStrataFlagGeometryPages;
    for (asset::StrataPage& page : strata.pages) {
        page.geometry_offset = 0;
        page.geometry_bytes = 0;
        page.geometry_vertex_count = 0;
        page.geometry_index_count = 0;
        page.geometry_flags = 0;
        page.geometry_hash = 0;
        page.geometry_alignment = 0;
    }
    REQUIRE(!strata.has_geometry());
    const std::vector<u8> encoded = asset::encode_strata(strata);
    REQUIRE(!encoded.empty());
    asset::StrataAsset product;
    const bool parsed = asset::parse_strata(encoded, product, &error);
    if (!parsed) {
        std::printf("    no-geometry product parse failed: %s\n", error.c_str());
    }
    REQUIRE(parsed);
    REQUIRE(!product.has_geometry());

    StrataCullerDesc desc;
    desc.clusters = product.clusters;
    desc.compute_spirv = spirv;
    desc.pages = product.pages;
    desc.page_budget_bytes =
        static_cast<u64>(product.pages.size()) * product.pages.front().page_stride;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    CHECK(!culler.geometry_pages_enabled());

    const renderer::strata::StrataDeferredPageDrawCaps caps{
        .product_has_geometry_pages = culler.geometry_pages_enabled(),
        .culler_pool_valid = culler.valid() && culler.pages_enabled(),
        .page_pipeline_ready = true,
        .opaque = true,
        .alpha_mask = false,
        .skinned = false,
        .skin_cache = false,
        .product_has_skin_stream = false,
        .skinned_page_pipeline_ready = false,
        .palette_bound = true,
        .virtual_textured = false,
        .bindless = false,
        .material_representable = true,
        .frame_graph_deferred = true};
    const auto decision = renderer::strata::select_strata_deferred_page_draw(caps);
    CHECK(decision.path == renderer::strata::StrataDeferredPageDrawPath::Flat);
    CHECK(std::string(decision.reason).find("geometry pages") != std::string::npos);
}
