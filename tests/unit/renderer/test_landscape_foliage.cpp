// test_landscape_foliage.cpp - part of tests/unit/renderer/test_landscape.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_landscape_shared.h.

#include "whale/math/Frustum.h"
#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/Landscape.h"
#include "whale/terrain/PageProvider.h"
#include "whale/terrain/PageStreamer.h"
#include "test_framework.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace whale;

#include "unit/renderer/test_landscape_shared.h"

TEST_CASE(foliage_instance_and_vertex_layouts) {
    CHECK(sizeof(renderer::FoliageInstance) == 64);
    CHECK(offsetof(renderer::FoliageInstance, position) == 0);
    CHECK(offsetof(renderer::FoliageInstance, scale) == 12);
    CHECK(offsetof(renderer::FoliageInstance, yaw) == 16);
    CHECK(offsetof(renderer::FoliageInstance, phase) == 20);
    CHECK(offsetof(renderer::FoliageInstance, type) == 24);
    CHECK(offsetof(renderer::FoliageInstance, seed) == 28);
    CHECK(offsetof(renderer::FoliageInstance, tint) == 32);
    CHECK(offsetof(renderer::FoliageInstance, params) == 48);

    CHECK(sizeof(renderer::FoliageVertex) == 32);
    const renderer::FoliageMesh mesh = renderer::build_foliage_quad_mesh();
    CHECK(mesh.vertices.size() == 8);
    CHECK(mesh.indices.size() == 12);
    f32 min_y = 1.0f;
    f32 max_y = 0.0f;
    bool has_z_quad = false;
    bool has_x_quad = false;
    for (const renderer::FoliageVertex& vertex : mesh.vertices) {
        min_y = std::min(min_y, vertex.position.y);
        max_y = std::max(max_y, vertex.position.y);
        has_z_quad = has_z_quad || std::fabs(vertex.position.z) > 0.0f;
        has_x_quad = has_x_quad || std::fabs(vertex.position.x) > 0.0f;
        CHECK(vertex.uv.x >= 0.0f && vertex.uv.x <= 1.0f);
        CHECK(vertex.uv.y >= 0.0f && vertex.uv.y <= 1.0f);
    }
    CHECK_NEAR(min_y, 0.0f, 1.0e-5f);
    CHECK_NEAR(max_y, 1.0f, 1.0e-5f);
    CHECK(has_z_quad);
    CHECK(has_x_quad);
}

TEST_CASE(foliage_scatter_fifty_thousand_deterministic) {
    renderer::Landscape landscape = make_full_landscape();
    renderer::FoliageSettings settings = renderer::default_foliage_settings();
    renderer::FoliageField first;
    REQUIRE(first.create(landscape, settings));
    CHECK(first.instance_count() == 50000);
    CHECK(first.cell_count() == 256);
    CHECK(first.cells_x() == 16);
    CHECK(first.cells_z() == 16);
    CHECK(first.range_count() > 0);
    CHECK(first.range_count() <= first.cell_count());

    renderer::FoliageField second;
    REQUIRE(second.create(landscape, settings));
    REQUIRE(second.instance_count() == first.instance_count());
    bool identical = true;
    for (u32 index = 0; index < first.instance_count(); ++index) {
        const renderer::FoliageInstance& a = first.instances()[index];
        const renderer::FoliageInstance& b = second.instances()[index];
        identical = identical && a.position.x == b.position.x && a.position.y == b.position.y &&
                    a.position.z == b.position.z && a.scale == b.scale && a.yaw == b.yaw &&
                    a.type == b.type && a.seed == b.seed;
    }
    CHECK(identical);

    bool above_ground = true;
    bool inside = true;
    for (const renderer::FoliageInstance& instance : first.instances()) {
        const f32 terrain = landscape.height_at(instance.position.x, instance.position.z);
        above_ground =
            above_ground && instance.position.y <= terrain + 0.01f && instance.position.y >= terrain - 0.30f;
        inside = inside && landscape.contains(instance.position.x, instance.position.z);
    }
    CHECK(above_ground);
    CHECK(inside);

    // Ranges cover the instance buffer exactly once and stay contiguous.
    u32 cursor = 0;
    bool contiguous = true;
    for (const renderer::FoliageRange& range : first.ranges()) {
        contiguous = contiguous && range.first_instance == cursor && range.instance_count > 0;
        cursor += range.instance_count;
    }
    CHECK(contiguous);
    CHECK(cursor == first.instance_count());
}

TEST_CASE(foliage_target_instances_respects_max_instances) {
    renderer::Landscape landscape = make_full_landscape();
    renderer::FoliageSettings settings = renderer::default_foliage_settings();
    settings.max_instances = 64;
    settings.target_instances = 50000;
    renderer::FoliageField field;
    REQUIRE(field.create(landscape, settings));
    CHECK(field.instance_count() <= 64u);
    CHECK(field.instance_count() == 64u);
}

TEST_CASE(foliage_density_scales_instance_count) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    desc.chunks_x = 4;
    desc.chunks_z = 4;
    desc.origin = Vec3{-128.0f, 0.0f, -128.0f};
    renderer::Landscape landscape = make_landscape(desc);

    renderer::FoliageSettings settings = renderer::default_foliage_settings();
    settings.target_instances = 0;
    settings.max_instances = 200000;
    renderer::FoliageField full;
    REQUIRE(full.create(landscape, settings));
    settings.density_scale = 0.5f;
    renderer::FoliageField half;
    REQUIRE(half.create(landscape, settings));

    REQUIRE(full.instance_count() > 0);
    const f32 ratio = static_cast<f32>(half.instance_count()) / static_cast<f32>(full.instance_count());
    CHECK(ratio > 0.40f);
    CHECK(ratio < 0.62f);
}

TEST_CASE(foliage_frustum_and_distance_cull) {
    renderer::Landscape landscape = make_full_landscape();
    renderer::FoliageField field;
    REQUIRE(field.create(landscape, renderer::default_foliage_settings()));
    REQUIRE(field.instance_count() == 50000);

    const Vec3 camera{0.0f, 40.0f, 0.0f};
    const Frustum frustum = camera_frustum(camera, Vec3{0.0f, 0.0f, 200.0f}, 900.0f);
    const renderer::FoliageCullResult result = field.cull(frustum, camera);
    CHECK(result.total_instances == 50000);
    CHECK(result.visible_instances > 0);
    CHECK(result.visible_instances < result.total_instances);
    CHECK(result.culled_instances + result.visible_instances == result.total_instances);
    CHECK(!result.draws.empty());
    CHECK(result.draws.size() <= field.cell_count());
    u32 counted = 0;
    for (const renderer::FoliageDraw& draw : result.draws) {
        CHECK(draw.instance_count > 0);
        CHECK(draw.first_instance + draw.instance_count <= field.instance_count());
        counted += draw.instance_count;
    }
    CHECK(counted == result.visible_instances);

    const renderer::FoliageCullResult sparse = field.cull(frustum, camera, 0.25f);
    CHECK(sparse.visible_instances < result.visible_instances);

    const Frustum away =
        camera_frustum(Vec3{5000.0f, 100.0f, 5000.0f}, Vec3{5100.0f, 100.0f, 5000.0f}, 900.0f);
    const renderer::FoliageCullResult empty = field.cull(away, Vec3{5000.0f, 100.0f, 5000.0f});
    CHECK(empty.visible_instances == 0);
    CHECK(empty.draws.empty());
}

TEST_CASE(landscape_foliage_combined_budget) {
    renderer::Landscape landscape = make_full_landscape();
    renderer::FoliageField field;
    REQUIRE(field.create(landscape, renderer::default_foliage_settings()));

    const Vec3 camera{-420.0f, 70.0f, -420.0f};
    const Frustum frustum = camera_frustum(camera, Vec3{0.0f, 0.0f, 20.0f}, 1200.0f);
    std::vector<renderer::ChunkDraw> chunks;
    landscape.cull_chunks(frustum, camera, chunks);

    const renderer::FoliageCullResult foliage = field.cull(frustum, camera);

    u32 triangles = 0;
    for (const renderer::ChunkDraw& draw : chunks) {
        const renderer::TerrainMesh mesh =
            landscape.build_chunk_mesh(draw.chunk_x, draw.chunk_z, draw.lod_step);
        triangles += mesh.triangle_count();
    }

    renderer::LandscapeFrameStats stats;
    stats.chunks_total = landscape.chunk_count();
    stats.chunks_visible = static_cast<u32>(chunks.size());
    stats.terrain_triangles = triangles;
    stats.foliage_instances = field.instance_count();
    stats.foliage_visible = foliage.visible_instances;
    stats.draw_calls = static_cast<u32>(chunks.size() + foliage.draws.size());
    stats.cull_ms = foliage.cull_ms;

    std::string reason;
    CHECK(renderer::validate_landscape_budget(stats, renderer::LandscapeBudget{}, &reason));
    // A large authored landscape must not fail the visible-chunk budget when culling selected
    // only a few chunks; `chunks_total` is not a per-frame cost.
    renderer::LandscapeFrameStats large_total = stats;
    large_total.chunks_total = 100000u;
    CHECK(renderer::validate_landscape_budget(large_total, renderer::LandscapeBudget{}, &reason));
    if (!reason.empty()) {
        std::printf("    budget reason: %s\n", reason.c_str());
    }
    CHECK(stats.chunks_visible > 0);
    CHECK(stats.foliage_visible > 0);
    CHECK(stats.draw_calls <= 400);

    // A deliberately broken stat must be rejected.
    renderer::LandscapeFrameStats over = stats;
    over.draw_calls = 401;
    CHECK(!renderer::validate_landscape_budget(over, renderer::LandscapeBudget{}, &reason));
    CHECK(!reason.empty());
}

