// test_landscape.cpp - part of tests/unit/renderer/test_landscape.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_landscape_shared.h.

#include "test_framework.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/Landscape.h"
#include "whale/terrain/PageProvider.h"
#include "whale/terrain/PageStreamer.h"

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

TEST_CASE(landscape_default_descriptor_is_one_kilometre) {
    const renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    CHECK(desc.chunks_x == 16);
    CHECK(desc.chunks_z == 16);
    CHECK(desc.chunk_size == 64.0f);
    CHECK(static_cast<f32>(desc.chunks_x) * desc.chunk_size == 1024.0f);
    CHECK(desc.quads_per_chunk == 32);
    CHECK(renderer::kLandscapeLayerCount == 4);
}

TEST_CASE(heightfield_bilinear_and_normals) {
    renderer::Heightfield heightfield;
    (void)heightfield.create(5, 5, 1.0f, 10.0f);
    for (u32 z = 0; z < 5; ++z) {
        for (u32 x = 0; x < 5; ++x) {
            heightfield.set_sample(x, z, static_cast<f32>(x) + static_cast<f32>(z) * 2.0f);
        }
    }
    heightfield.refresh_extents();

    CHECK_NEAR(heightfield.sample(0.0f, 0.0f), 0.0f, 1.0e-5f);
    CHECK_NEAR(heightfield.sample(2.5f, 2.5f), 7.5f, 1.0e-5f);
    CHECK_NEAR(heightfield.sample(-4.0f, -4.0f), 0.0f, 1.0e-5f);
    CHECK_NEAR(heightfield.sample(9.0f, 9.0f), 12.0f, 1.0e-5f);

    const Vec3 normal = heightfield.normal_at_sample(2.0f, 2.0f);
    CHECK(normal.y > 0.0f);
    CHECK_NEAR(length(normal), 1.0f, 1.0e-4f);
    CHECK(normal.x < 0.0f); // height rises with +x, so the normal tilts toward -x
    CHECK(normal.z < 0.0f);
    CHECK_NEAR(heightfield.min_height(), 0.0f, 1.0e-5f);
    CHECK_NEAR(heightfield.max_height(), 12.0f, 1.0e-5f);
}

TEST_CASE(heightfield_fbm_is_deterministic) {
    renderer::Heightfield first;
    renderer::Heightfield second;
    renderer::Heightfield different;
    (void)first.create(65, 65, 2.0f, 8.0f);
    (void)second.create(65, 65, 2.0f, 8.0f);
    (void)different.create(65, 65, 2.0f, 8.0f);
    first.generate_fbm(77, 8.0f);
    second.generate_fbm(77, 8.0f);
    different.generate_fbm(78, 8.0f);

    const std::vector<f32> first_samples = first.dense_samples();
    const std::vector<f32> second_samples = second.dense_samples();
    const std::vector<f32> different_samples = different.dense_samples();
    REQUIRE(first_samples.size() == second_samples.size());
    bool identical = true;
    bool differs = false;
    for (usize index = 0; index < first_samples.size(); ++index) {
        identical = identical && first_samples[index] == second_samples[index];
        differs = differs || first_samples[index] != different_samples[index];
    }
    CHECK(identical);
    CHECK(differs);
    CHECK(first.min_height() < first.max_height());
    CHECK(first.min_height() >= -8.5f);
    CHECK(first.max_height() <= 8.5f);
}

TEST_CASE(splat_classification_and_paint_normalization) {
    renderer::Landscape landscape;
    renderer::LandscapeDesc desc = small_desc();
    REQUIRE(landscape.create(desc));
    renderer::Heightfield& heightfield = landscape.heightfield();
    // Flat left half, a steep ramp on the right half, and a tall peak in one corner.
    for (u32 z = 0; z < heightfield.height(); ++z) {
        for (u32 x = 0; x < heightfield.width(); ++x) {
            f32 value = 0.0f;
            if (x > heightfield.width() / 2) {
                value = 40.0f; // a vertical cliff at the chunk resolution
            }
            if (x >= heightfield.width() - 3 && z >= heightfield.height() - 3) {
                value = 200.0f; // a flat snow-capped peak
            }
            heightfield.set_sample(x, z, value);
        }
    }
    heightfield.refresh_extents();
    landscape.splat().classify_from_heightfield(heightfield);

    const Vec4 steep = landscape.splat().weights_at(heightfield.width() / 2 + 1, heightfield.height() / 2);
    CHECK(steep.y > steep.x); // rock dominates the ramp
    const Vec4 peak = landscape.splat().weights_at(heightfield.width() - 1, heightfield.height() - 1);
    CHECK(peak.w > peak.x); // snow dominates the peak
    const Vec4 flat = landscape.splat().weights_at(1, 1);
    CHECK(flat.x > flat.y);

    const Vec4 before = landscape.splat().weights_at(2, 2);
    const Vec4 untouched_before = landscape.splat().weights_at(heightfield.width() - 1, 0);
    CHECK(landscape.splat().paint_weight(2.0f, 2.0f, 2.0f, 0.75f, 2));
    const Vec4 after = landscape.splat().weights_at(2, 2);
    CHECK(after.z > before.z);
    CHECK_NEAR(after.x + after.y + after.z + after.w, 1.0f, 1.0e-4f);
    const Vec4 untouched = landscape.splat().weights_at(heightfield.width() - 1, 0);
    CHECK_NEAR(untouched.x, untouched_before.x, 1.0e-4f);
    CHECK_NEAR(untouched.y, untouched_before.y, 1.0e-4f);
}

TEST_CASE(landscape_chunk_bounds_and_world_queries) {
    renderer::Landscape landscape = make_landscape(small_desc());
    REQUIRE(landscape.valid());
    CHECK(landscape.chunk_count() == 4);
    CHECK_NEAR(landscape.total_size_x(), 128.0f, 1.0e-5f);

    const AABB first = landscape.chunk_bounds(0, 0);
    const AABB second = landscape.chunk_bounds(1, 0);
    REQUIRE(first.is_valid());
    REQUIRE(second.is_valid());
    CHECK_NEAR(first.max.x, second.min.x, 1.0e-4f);
    CHECK_NEAR(first.min.z, second.min.z, 1.0e-4f);

    const f32 world_x = -32.0f;
    const f32 world_z = 16.0f;
    CHECK(landscape.contains(world_x, world_z));
    CHECK(!landscape.contains(500.0f, 500.0f));
    const f32 height = landscape.height_at(world_x, world_z);
    CHECK(height >= landscape.heightfield().min_height() - 0.01f);
    CHECK(height <= landscape.heightfield().max_height() + 0.01f);
    const Vec3 normal = landscape.normal_at(world_x, world_z);
    CHECK(normal.y > 0.0f);
}

TEST_CASE(terrain_mesh_lod_counts_and_skirts) {
    renderer::Landscape landscape = make_landscape(small_desc());
    REQUIRE(landscape.valid());

    const renderer::TerrainMesh lod0 = landscape.build_chunk_mesh(0, 0, 1);
    const renderer::TerrainMesh lod1 = landscape.build_chunk_mesh(0, 0, 2);
    const renderer::TerrainMesh lod3 = landscape.build_chunk_mesh(0, 0, 8);
    CHECK(lod0.lod_step == 1);
    CHECK(lod1.lod_step == 2);
    CHECK(lod3.lod_step == 8);

    // side = quads/step + 1; skirts duplicate the 4 * (side - 1) edge vertices.
    CHECK(lod0.vertices.size() == 9 * 9 + 4 * 8);
    CHECK(lod1.vertices.size() == 5 * 5 + 4 * 4);
    CHECK(lod3.vertices.size() == 2 * 2 + 4 * 1);
    CHECK(lod0.triangle_count() == 8 * 8 * 2 + 4 * 8 * 2);
    CHECK(lod1.triangle_count() == 4 * 4 * 2 + 4 * 4 * 2);
    CHECK(lod0.triangle_count() > lod1.triangle_count());
    CHECK(lod1.triangle_count() > lod3.triangle_count());

    CHECK(lod0.bounds.is_valid());
    CHECK(lod0.bounds.size().x >= 63.9f);
    CHECK(lod0.bounds.size().z >= 63.9f);
    // The skirt reaches below the lowest terrain sample in the chunk.
    const f32 lowest_surface = landscape.height_at(lod0.bounds.min.x, lod0.bounds.min.z);
    CHECK(lod0.bounds.min.y < lowest_surface);

    bool all_normals_unit = true;
    for (const renderer::TerrainVertex& vertex : lod0.vertices) {
        all_normals_unit = all_normals_unit && std::fabs(length(vertex.normal) - 1.0f) < 1.0e-3f;
        const f32 sum = vertex.splat.x + vertex.splat.y + vertex.splat.z + vertex.splat.w;
        all_normals_unit = all_normals_unit && std::fabs(sum - 1.0f) < 1.0e-3f;
    }
    CHECK(all_normals_unit);

    // LOD 0 and LOD 2 share the same corner samples, so the four corners must match exactly.
    const u32 lod0_side = 9;
    const u32 lod1_side = 5;
    const auto same_position = [](const renderer::TerrainVertex& a, const renderer::TerrainVertex& b) {
        return std::fabs(a.position.x - b.position.x) < 1.0e-4f &&
               std::fabs(a.position.y - b.position.y) < 1.0e-4f &&
               std::fabs(a.position.z - b.position.z) < 1.0e-4f;
    };
    CHECK(same_position(lod0.vertices[0], lod1.vertices[0]));
    CHECK(same_position(lod0.vertices[lod0_side - 1], lod1.vertices[lod1_side - 1]));
    CHECK(same_position(lod0.vertices[(lod0_side - 1) * lod0_side],
                        lod1.vertices[(lod1_side - 1) * lod1_side]));
}

TEST_CASE(terrain_adjacent_chunks_share_edge_heights) {
    renderer::Landscape landscape = make_landscape(small_desc());
    REQUIRE(landscape.valid());
    const renderer::TerrainMesh left = landscape.build_chunk_mesh(0, 1, 1);
    const renderer::TerrainMesh right = landscape.build_chunk_mesh(1, 1, 1);
    const u32 side = 9;
    bool watertight = true;
    for (u32 row = 0; row < side; ++row) {
        const renderer::TerrainVertex& a = left.vertices[row * side + (side - 1)];
        const renderer::TerrainVertex& b = right.vertices[row * side];
        watertight = watertight && std::fabs(a.position.y - b.position.y) < 1.0e-5f;
        watertight = watertight && std::fabs(a.position.x - b.position.x) < 1.0e-5f;
        watertight = watertight && std::fabs(a.position.z - b.position.z) < 1.0e-5f;
    }
    CHECK(watertight);
}

TEST_CASE(landscape_lod_selection_and_frustum_cull) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    desc.chunks_x = 4;
    desc.chunks_z = 4;
    desc.origin = Vec3{-128.0f, 0.0f, -128.0f};
    renderer::Landscape landscape = make_landscape(desc);
    REQUIRE(landscape.valid());

    const Vec3 near_camera = Vec3{-96.0f, 20.0f, -96.0f};
    CHECK(landscape.select_lod(0, 0, near_camera) == 1);
    const Vec3 far_camera = Vec3{96.0f, 20.0f, 96.0f};
    CHECK(landscape.select_lod(0, 0, far_camera) > 1);

    const Frustum frustum = camera_frustum(Vec3{-96.0f, 90.0f, -96.0f}, Vec3{0.0f, 0.0f, 60.0f}, 900.0f);
    std::vector<renderer::ChunkDraw> draws;
    landscape.cull_chunks(frustum, Vec3{-96.0f, 90.0f, -96.0f}, draws);
    CHECK(!draws.empty());
    CHECK(draws.size() < landscape.chunk_count());
    for (const renderer::ChunkDraw& draw : draws) {
        CHECK(draw.chunk_x < 4);
        CHECK(draw.chunk_z < 4);
        CHECK(draw.lod_step >= 1);
        CHECK(draw.lod_step <= 8);
    }

    const Frustum away =
        camera_frustum(Vec3{10000.0f, 100.0f, 10000.0f}, Vec3{10100.0f, 100.0f, 10000.0f}, 900.0f);
    draws.clear();
    landscape.cull_chunks(away, Vec3{10000.0f, 100.0f, 10000.0f}, draws);
    CHECK(draws.empty());
}

TEST_CASE(landscape_edit_session_undo_restores_exactly) {
    renderer::Landscape landscape = make_landscape(small_desc());
    REQUIRE(landscape.valid());
    const std::vector<f32> heights_before = height_copy(landscape);
    const std::vector<u8> weights_before = weight_copy(landscape);

    renderer::LandscapeEditSession session(landscape);
    session.begin_stroke();
    CHECK(session.sculpt(0.0f, 0.0f, 12.0f, 1.0f, 4.0f));
    CHECK(session.paint(0.0f, 0.0f, 12.0f, 0.8f, 3));
    session.end_stroke();
    CHECK(session.stroke_count() == 1);
    CHECK(session.can_undo());
    CHECK(height_copy(landscape) != heights_before);
    CHECK(weight_copy(landscape) != weights_before);

    CHECK(session.undo());
    CHECK(!session.can_undo());
    CHECK(height_copy(landscape) == heights_before);
    CHECK(weight_copy(landscape) == weights_before);

    // A stroke that does not change anything is discarded.
    session.begin_stroke();
    CHECK(!session.sculpt(10000.0f, 10000.0f, 2.0f, 1.0f, 1.0f));
    session.end_stroke();
    CHECK(session.stroke_count() == 1);
    CHECK(!session.can_undo());
}

TEST_CASE(landscape_material_contract) {
    const renderer::LandscapeMaterialUniforms uniforms =
        renderer::make_landscape_material(renderer::default_landscape_desc());
    CHECK(sizeof(renderer::LandscapeMaterialUniforms) == 160);
    CHECK(offsetof(renderer::LandscapeMaterialUniforms, layer_color) == 0);
    CHECK(offsetof(renderer::LandscapeMaterialUniforms, layer_params) == 64);
    CHECK(offsetof(renderer::LandscapeMaterialUniforms, splat_params) == 128);
    CHECK(offsetof(renderer::LandscapeMaterialUniforms, terrain_params) == 144);
    CHECK(uniforms.splat_params.x == 4.0f);
    CHECK(uniforms.terrain_params.x == 64.0f);
    CHECK(uniforms.layer_params[1].x < uniforms.layer_params[0].x); // rock tiles smaller
}

TEST_CASE(landscape_one_kilometre_geometry_budget) {
    renderer::Landscape landscape = make_full_landscape();
    REQUIRE(landscape.valid());
    CHECK_NEAR(landscape.total_size_x(), 1024.0f, 1.0e-4f);
    CHECK_NEAR(landscape.total_size_z(), 1024.0f, 1.0e-4f);
    CHECK(landscape.chunk_count() == 256);

    u32 triangles = 0;
    u32 vertices = 0;
    for (u32 z = 0; z < landscape.chunks_z(); ++z) {
        for (u32 x = 0; x < landscape.chunks_x(); ++x) {
            const renderer::TerrainMesh mesh = landscape.build_chunk_mesh(x, z, 1);
            triangles += mesh.triangle_count();
            vertices += static_cast<u32>(mesh.vertices.size());
            if (x == 0 && z == 0) {
                CHECK(mesh.bounds.is_valid());
            }
        }
    }
    CHECK(vertices == 256u * (33u * 33u + 4u * 32u));
    CHECK(triangles == 256u * (32u * 32u * 2u + 4u * 32u * 2u));

    renderer::LandscapeFrameStats stats;
    stats.chunks_total = landscape.chunk_count();
    stats.chunks_visible = 256;
    stats.terrain_triangles = triangles;
    stats.draw_calls = 256;
    std::string reason;
    CHECK(renderer::validate_landscape_budget(stats, renderer::LandscapeBudget{}, &reason));
    CHECK(reason.empty());
}

