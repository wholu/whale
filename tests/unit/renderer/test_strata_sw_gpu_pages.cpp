// test_strata_sw_gpu_pages.cpp - part of the Strata software-raster GPU test suite, split out of
// tests/unit/renderer/test_strata_sw_gpu.cpp by the module-layout split lane.
//
// The cases moved verbatim; the include block is the original file's, so the
// helpers in unit/renderer/test_strata_sw_shared.h stay shared exactly as
// before. Behavior is unchanged.

#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/renderer/test_strata_sw_shared.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/PbrMath.h"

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

TEST_CASE(strata_sw_geometry_pages_decode_into_the_visibility_resolve) {
    const asset::CookedMesh mesh = make_quad_mesh(Vec3{-0.5f, -0.5f, 0.0f}, 0u);
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));
    REQUIRE(strata.has_geometry());

    std::vector<u32> page_ids;
    for (u32 page = 0; page < strata.geometry_pages.size(); ++page) {
        page_ids.push_back(page);
    }
    StrataSwMaterial material;
    material.base_color = {0.6f, 0.3f, 0.2f, 1.0f};
    const std::array<StrataSwMaterial, 1> materials = {material};
    std::vector<StrataSwTriangle> triangles;
    StrataSwGeometryStats stats;
    REQUIRE(strata_sw_append_geometry_pages(strata, page_ids, Mat4::identity(), materials, triangles, &stats,
                                            &error));
    CHECK(stats.pages == strata.geometry_pages.size());
    CHECK(stats.triangles == 2u);
    CHECK(stats.skipped_triangles == 0u);
    REQUIRE(triangles.size() == 2u);

    // Quantized positions are inside the documented UNORM16 bound.
    for (const StrataSwTriangle& triangle : triangles) {
        for (u32 corner = 0; corner < 3u; ++corner) {
            CHECK_NEAR(length(triangle.normal[corner]), 1.0f, 1.0e-5f);
            CHECK(triangle.uv[corner].x >= 0.0f);
            CHECK(triangle.uv[corner].x <= 1.0f);
        }
    }

    StrataSwView view;
    view.width = 24u;
    view.height = 24u;
    view.view_projection =
        Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 10.0f) *
        Mat4::look_at_rh(Vec3{0.0f, 0.0f, 3.0f}, Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const StrataSwImage image = strata_sw_rasterize_cpu(triangles, view);
    REQUIRE(image.stats.covered != 0u);
    const StrataSwGbuffer gbuffer = strata_sw_resolve_gbuffer_cpu(image, triangles, materials, view);
    REQUIRE(gbuffer.valid());
    CHECK(gbuffer.stats.covered == image.stats.covered);
    CHECK(gbuffer.stats.missing_material == 0u);
    CHECK_NEAR(gbuffer.at(12u, 12u).albedo.x, 0.6f, 1.0e-6f);
    CHECK_NEAR(gbuffer.at(12u, 12u).normal.z, 1.0f, 0.05f);
}

TEST_CASE(strata_sw_geometry_pages_consume_skin_stream) {
    const asset::CookedMesh mesh = make_quad_mesh(Vec3{-0.5f, -0.5f, 0.0f}, 0u);
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));
    REQUIRE(strata.geometry_pages.size() == 1u);

    // Inject a single-influence skin stream into the page blob. Cookers write
    // this section for skinned sources; the bridge must consume it rather than
    // freezing the triangle to the bind pose.
    asset::StrataGeometryPage& directory = strata.geometry_pages.front();
    asset::StrataGeometryPageHeader header;
    std::memcpy(&header, strata.geometry_data.data() + directory.data_offset, sizeof(header));
    const u32 skin_offset = (directory.data_bytes + 15u) & ~15u;
    const u32 skin_bytes = header.vertex_count * asset::kStrataGeometrySkinStride;
    strata.geometry_data.resize(directory.data_offset + skin_offset + skin_bytes, 0u);
    u8* skin = strata.geometry_data.data() + directory.data_offset + skin_offset;
    for (u32 vertex = 0; vertex < header.vertex_count; ++vertex) {
        u8* record = skin + vertex * asset::kStrataGeometrySkinStride;
        std::memset(record, 0, asset::kStrataGeometrySkinStride);
        record[8u] = 255u; // joint 0 weight 1.0, UNORM8
    }
    header.skin_offset = skin_offset;
    header.flags |= asset::kStrataGeometryFlagSkinned;
    std::memcpy(strata.geometry_data.data() + directory.data_offset, &header, sizeof(header));
    directory.data_bytes = skin_offset + skin_bytes;

    const std::array<StrataSwMaterial, 1> materials = {StrataSwMaterial{}};
    std::vector<StrataSwTriangle> triangles;
    StrataSwGeometryStats stats;
    const Mat4 model = Mat4::translation(Vec3{20.0f, 0.0f, 0.0f});
    const std::array<u32, 1> page_ids = {0u};
    REQUIRE(strata_sw_append_geometry_pages(strata, page_ids, model, materials, triangles, &stats,
                                            &error));
    CHECK(stats.triangles == 2u);
    CHECK(stats.skinned_triangles == 2u);
    REQUIRE(triangles.size() == 2u);
    for (const StrataSwTriangle& triangle : triangles) {
        CHECK((triangle.flags & kStrataSwTriangleSkinned) != 0u);
        CHECK_NEAR(triangle.skin_weights[0].x, 1.0f, 1.0e-3f);
        CHECK(triangle.position[0].x < 2.0f); // bind space, not model-translated
    }
}

TEST_CASE(strata_sw_geometry_pages_append_is_transactional) {
    const asset::CookedMesh mesh = make_quad_mesh(Vec3{-0.5f, -0.5f, 0.0f}, 0u);
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));
    REQUIRE(strata.has_geometry());

    const std::array<StrataSwMaterial, 1> materials = {StrataSwMaterial{}};
    std::vector<StrataSwTriangle> out(1u);
    out[0].cluster_id = 4242u;
    out[0].color = 0x00123456u;
    StrataSwGeometryStats stats;
    const std::array<u32, 2> page_ids = {0u, static_cast<u32>(strata.geometry_pages.size())};
    CHECK(
        !strata_sw_append_geometry_pages(strata, page_ids, Mat4::identity(), materials, out, &stats, &error));
    CHECK(!error.empty());
    REQUIRE(out.size() == 1u);
    CHECK(out[0].cluster_id == 4242u);
    CHECK(out[0].color == 0x00123456u);
    // The first page decoded (two triangles); the second page id is the failure.
    CHECK(stats.pages == 1u);
    CHECK(stats.triangles == 2u);
    CHECK(stats.missing_pages == 1u);
}

TEST_CASE(strata_sw_gbuffer_shader_modules_are_present) {
    const std::vector<u8> vertex = read_effect_spirv("strata_sw_gbuffer.vert.spv");
    const std::vector<u8> fragment = read_effect_spirv("strata_sw_gbuffer.frag.spv");
    const std::vector<u8> untextured = read_effect_spirv("strata_sw_gbuffer_untextured.frag.spv");
    const std::vector<u8> raster = read_effect_spirv("strata_sw_raster.comp.spv");
    const std::vector<u8> raster_textured = read_effect_spirv("strata_sw_raster_textured.comp.spv");
    CHECK(!vertex.empty());
    CHECK(!fragment.empty());
    CHECK(!untextured.empty());
    CHECK(!raster.empty());
    CHECK(!raster_textured.empty());
    // SPIR-V magic, little-endian.
    if (vertex.size() >= 4u) {
        CHECK(vertex[0] == 0x03u);
        CHECK(vertex[1] == 0x02u);
        CHECK(vertex[2] == 0x23u);
        CHECK(vertex[3] == 0x07u);
    }
    if (raster_textured.size() >= 4u) {
        CHECK(raster_textured[0] == 0x03u);
        CHECK(raster_textured[1] == 0x02u);
        CHECK(raster_textured[2] == 0x23u);
        CHECK(raster_textured[3] == 0x07u);
    }
}

TEST_CASE(strata_sw_material_record_stride_matches_the_cpp_struct) {
    // std430 pads `vec3` to 16 bytes. The material record must stay 96 bytes so material index 1
    // and beyond read their own fields instead of running 16 bytes past the uploaded buffer.
    static_assert(sizeof(StrataSwMaterial) == 96u, "C++ material record must stay 96 bytes");
    for (const char* module : {"strata_sw_raster_textured.comp.spv", "strata_sw_gbuffer.frag.spv"}) {
        const std::vector<u8> code = read_effect_spirv(module);
        REQUIRE(!code.empty());
        const std::vector<u32> strides = spirv_array_strides(code);
        // Triangle records are 256 bytes, material records 96, skin records 432. 112 is the
        // vec3-padding bug; 288/320/336/352/384/416 are the plausible mis-sizes when an old
        // `prev_clip_p` offset or the pre-J collapse of the per-corner WPO arrays is mistaken for
        // the array stride.
        CHECK(std::find(strides.begin(), strides.end(), 96u) != strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 256u) != strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 432u) != strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 112u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 288u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 320u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 336u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 352u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 384u) == strides.end());
        CHECK(std::find(strides.begin(), strides.end(), 416u) == strides.end());
    }
}
