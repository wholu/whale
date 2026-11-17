// test_terrain_paging.cpp - part of tests/unit/renderer/test_landscape.cpp, split out by the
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

TEST_CASE(terrain_page_encode_decode_is_deterministic) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    renderer::Landscape landscape = make_landscape(desc, 1337);
    REQUIRE(landscape.valid());

    const terrain::PageKey key{0, 1, 1};
    const std::vector<u8> encoded = landscape.heightfield().encode_page(key);
    REQUIRE(encoded.size() == terrain::kHeightPageEncodedBytes);

    terrain::HeightPage decoded;
    REQUIRE(landscape.heightfield().decode_page(encoded, decoded));
    CHECK(decoded.key == key);
    CHECK(decoded.quads == terrain::kHeightPageQuads);
    CHECK(decoded.content_hash == decoded.compute_content_hash());
    CHECK(encoded == decoded.encode());

    const std::optional<terrain::PageInfo> info = landscape.heightfield().page_info(key);
    REQUIRE(info.has_value());
    CHECK(info->content_hash == decoded.content_hash);
    CHECK(info->size_meters > 0.0f);
    CHECK(info->min_height <= info->max_height);

    std::vector<u8> corrupt = encoded;
    corrupt[0] ^= 0xFFu;
    CHECK(!terrain::HeightPage::decode(corrupt).has_value());
    std::vector<u8> truncated(encoded.begin(), encoded.end() - 1);
    CHECK(!terrain::HeightPage::decode(truncated).has_value());
}

TEST_CASE(terrain_create_rejects_oversized_page_hierarchy) {
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 1u << 16;
    info.height = 1u << 16;
    // 1024 x 1024 base pages, well past the hierarchy cap. create() must reject
    // this before materialising any page.
    CHECK(!field.create(info));
    CHECK(!field.valid());
}

TEST_CASE(terrain_page_residency_uses_lru_and_budget) {
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 257;
    info.spacing = 1.0f;
    info.height_scale = 40.0f;
    info.origin = Vec3{-128.0f, 0.0f, -128.0f};
    info.resident_budget_bytes = terrain::kHeightPageEncodedBytes * 4u;
    renderer::Heightfield field;
    REQUIRE(field.create(info));
    field.generate_fbm(11, 40.0f);

    const terrain::PageKey root = field.root_page();
    CHECK(field.is_resident(root)); // the coarsest page is pinned for fallback
    const std::size_t before = field.resident_count();
    CHECK(before <= 4u);

    const terrain::PageKey first{0, 0, 0};
    const terrain::PageKey second{0, 1, 0};
    const terrain::PageKey third{0, 2, 0};
    const terrain::PageKey fourth{0, 3, 0};
    const terrain::PageKey fifth{0, 0, 1};
    REQUIRE(field.ensure_resident(first));
    REQUIRE(field.ensure_resident(second));
    REQUIRE(field.ensure_resident(third));
    REQUIRE(field.ensure_resident(fourth));
    REQUIRE(field.ensure_resident(fifth));
    CHECK(field.resident_count() <= 4u);
    CHECK(field.resident_bytes() <= info.resident_budget_bytes);
    CHECK(field.is_resident(root) || field.pin_root()); // root removal is refused while pinned
    CHECK(!field.evict_page(root));
    CHECK(field.eviction_count() > 0u);

    field.set_page_budget(terrain::kHeightPageEncodedBytes * 2u);
    CHECK(field.resident_bytes() <= terrain::kHeightPageEncodedBytes * 2u + terrain::kHeightPageEncodedBytes);
}

TEST_CASE(terrain_missing_page_falls_back_to_resident_ancestor) {
    renderer::Landscape landscape = make_full_landscape();
    REQUIRE(landscape.valid());
    renderer::Heightfield& field = landscape.heightfield();
    const terrain::PageKey base{0, 2, 2};
    const terrain::PageKey ancestor{1, 1, 1};
    REQUIRE(field.is_resident(base));
    REQUIRE(field.is_resident(ancestor));
    REQUIRE(field.evict_page(base));
    CHECK(!field.is_resident(base));

    const std::optional<terrain::PageInfo> base_info = field.page_info(base);
    REQUIRE(base_info.has_value());
    const f32 world_x = base_info->origin_x + base_info->size_meters * 0.5f;
    const f32 world_z = base_info->origin_z + base_info->size_meters * 0.5f;
    const terrain::PageSample sample = field.sample_page(world_x, world_z);
    CHECK(sample.valid);
    CHECK(sample.coarse);
    CHECK(sample.page.level >= 1u);
    CHECK(sample.page == ancestor || sample.page.level > 1u);

    // The fallback is not a hole: height and normal still come from the shared sampling path.
    CHECK_NEAR(sample.height, field.sample_height(world_x, world_z), 1.0e-5f);
    CHECK_NEAR(length(field.sample_normal(world_x, world_z)), 1.0f, 1.0e-3f);
}

TEST_CASE(terrain_quadtree_screen_error_and_page_budget) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    desc.chunks_x = 32;
    desc.chunks_z = 32;
    desc.origin = Vec3{-1024.0f, 0.0f, -1024.0f};
    renderer::Landscape landscape = make_landscape(desc, 4242);
    REQUIRE(landscape.valid());

    const Vec3 camera{0.0f, 220.0f, -180.0f};
    const Frustum frustum =
        camera_frustum(camera, Vec3{0.0f, 0.0f, 420.0f}, 3000.0f);
    renderer::LandscapeLodSettings settings;
    settings.max_nodes = 64;
    settings.max_page_requests = 12;
    settings.viewport_height = 720;
    settings.max_screen_error_px = 2.0f;
    const renderer::LandscapeLodResult result =
        landscape.select_lod_nodes(frustum, camera, settings);
    CHECK(!result.nodes.empty());
    CHECK(result.nodes.size() <= settings.max_nodes);
    CHECK(result.page_requests <= settings.max_page_requests);
    CHECK(result.page_fallbacks <= result.nodes.size());

    bool has_fine = false;
    bool has_coarse = false;
    for (const renderer::LandscapeNode& node : result.nodes) {
        has_fine = has_fine || node.level == 0;
        has_coarse = has_coarse || node.level > 0;
        CHECK(node.screen_error_px >= 0.0f);
        CHECK(node.bounds.is_valid());
    }
    CHECK(has_fine);
    CHECK(has_coarse);

    // A tight screen-error threshold must refine at least as far as a larger one.
    settings.max_screen_error_px = 0.5f;
    const renderer::LandscapeLodResult strict =
        landscape.select_lod_nodes(frustum, camera, settings);
    u32 fine_strict = 0;
    for (const renderer::LandscapeNode& node : strict.nodes) {
        fine_strict += node.level == 0 ? 1u : 0u;
    }
    CHECK(fine_strict >= 1u);
    CHECK(strict.nodes.size() <= settings.max_nodes);

    // A tight node budget must not drop quadrants. The old refinement appended children in
    // place and stopped mid-subtree when the budget ran out, leaving holes while the node count
    // still looked valid. A top-down frustum sees the whole field, so the selected rectangles
    // must cover it completely.
    settings.max_nodes = 4;
    settings.max_screen_error_px = 0.01f;
    const Vec3 top_camera{0.0f, 2000.0f, 0.0f};
    const Frustum top_frustum =
        camera_frustum(top_camera, Vec3{0.0f, 0.0f, 0.0f}, 4000.0f);
    const renderer::LandscapeLodResult tight =
        landscape.select_lod_nodes(top_frustum, top_camera, settings);
    CHECK(!tight.nodes.empty());
    CHECK(tight.nodes.size() <= settings.max_nodes);
    const f32 field_min_x = landscape.desc().origin.x;
    const f32 field_min_z = landscape.desc().origin.z;
    const f32 field_extent_x = landscape.heightfield().extent_x();
    const f32 field_extent_z = landscape.heightfield().extent_z();
    u32 covered = 0;
    u32 total = 0;
    for (u32 z = 0; z < 8u; ++z) {
        for (u32 x = 0; x < 8u; ++x) {
            const f32 px =
                field_min_x + (static_cast<f32>(x) + 0.5f) / 8.0f * field_extent_x;
            const f32 pz =
                field_min_z + (static_cast<f32>(z) + 0.5f) / 8.0f * field_extent_z;
            ++total;
            for (const renderer::LandscapeNode& node : tight.nodes) {
                if (px >= node.bounds.min.x && px <= node.bounds.max.x &&
                    pz >= node.bounds.min.z && pz <= node.bounds.max.z) {
                    ++covered;
                    break;
                }
            }
        }
    }
    CHECK(covered == total);
}

TEST_CASE(terrain_coarse_page_bounds_cover_child_extrema) {
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129u; // two 64-quad pages plus the shared edge sample
    info.height = 129u;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{0.0f, 0.0f, 0.0f};
    std::vector<f32> heights(static_cast<usize>(info.width) * info.height);
    for (u32 z = 0; z < info.height; ++z) {
        for (u32 x = 0; x < info.width; ++x) {
            heights[static_cast<usize>(z) * info.width + x] =
                static_cast<f32>((x * 7u + z * 13u) % 97u) * 0.25f;
        }
    }
    REQUIRE(field.create_from_samples(info.width, info.height, info.spacing, info.height_scale,
                                      info.origin, heights));

    const std::optional<terrain::PageInfo> coarse =
        field.page_info(terrain::PageKey{0, 1, 0});
    REQUIRE(coarse.has_value());
    f32 child_min = std::numeric_limits<f32>::max();
    f32 child_max = std::numeric_limits<f32>::lowest();
    for (u32 z = 0; z < 2u; ++z) {
        for (u32 x = 0; x < 2u; ++x) {
            const std::optional<terrain::PageInfo> child =
                field.page_info(terrain::PageKey{0, static_cast<i32>(x),
                                                 static_cast<i32>(z)});
            REQUIRE(child.has_value());
            child_min = std::min(child_min, child->min_height);
            child_max = std::max(child_max, child->max_height);
        }
    }
    // The coarse samples are averages; deriving the coarse page bounds from them would shrink
    // the AABB and let frustum culling/raycasts clip real peaks.
    CHECK(coarse->min_height <= child_min);
    CHECK(coarse->max_height >= child_max);
}

TEST_CASE(terrain_lod_meshes_stitch_without_holes) {
    renderer::Landscape landscape = make_full_landscape();
    REQUIRE(landscape.valid());
    const renderer::TerrainMesh left = landscape.build_page_mesh(0, 0, 0);
    const renderer::TerrainMesh right = landscape.build_page_mesh(0, 1, 0);
    const renderer::TerrainMesh fine = landscape.build_page_mesh(0, 2, 0);
    const renderer::TerrainMesh coarse = landscape.build_page_mesh(1, 0, 0);
    REQUIRE(!left.vertices.empty());
    REQUIRE(!right.vertices.empty());
    REQUIRE(!fine.vertices.empty());
    REQUIRE(!coarse.vertices.empty());

    const u32 side = terrain::kHeightPageSamplesPerSide;
    bool shared_edge_exact = true;
    for (u32 row = 0; row < side; ++row) {
        const renderer::TerrainVertex& a = left.vertices[row * side + (side - 1u)];
        const renderer::TerrainVertex& b = right.vertices[row * side];
        shared_edge_exact = shared_edge_exact &&
                            std::fabs(a.position.x - b.position.x) < 1.0e-4f &&
                            std::fabs(a.position.y - b.position.y) < 1.0e-4f &&
                            std::fabs(a.position.z - b.position.z) < 1.0e-4f;
    }
    CHECK(shared_edge_exact);

    // A coarse node and a fine node share one edge. Every fine boundary vertex must sit within
    // the coarse skirt depth of the linearly interpolated coarse edge.
    const f32 coarse_step = landscape.heightfield().spacing() * 2.0f;
    const f32 skirt_depth = std::max(2.0f, (coarse.bounds.max.y - coarse.bounds.min.y) * 0.10f);
    bool covered = true;
    for (u32 row = 0; row < side; ++row) {
        const renderer::TerrainVertex& fine_vertex = fine.vertices[row * side];
        const f32 local = (fine_vertex.position.z - coarse.vertices[0].position.z) / coarse_step;
        const u32 j0 = std::min(static_cast<u32>(std::max(local, 0.0f)), terrain::kHeightPageQuads);
        const u32 j1 = std::min(j0 + 1u, terrain::kHeightPageQuads);
        const f32 t = clamp(local - static_cast<f32>(j0), 0.0f, 1.0f);
        const f32 coarse_y = lerp(coarse.vertices[j0 * side + (side - 1u)].position.y,
                                  coarse.vertices[j1 * side + (side - 1u)].position.y, t);
        covered = covered && std::fabs(fine_vertex.position.y - coarse_y) <= skirt_depth + 1.0e-3f;
    }
    CHECK(covered);
    CHECK(coarse.bounds.min.y < coarse.vertices[0].position.y - 1.0f);

    // Skirts duplicate the page perimeter, so each mesh has the four main edges covered.
    CHECK(left.vertices.size() ==
          static_cast<usize>(side) * side + static_cast<usize>(side - 1u) * 4u);
}

TEST_CASE(terrain_sampling_is_deterministic_and_matches_drawn_mesh) {
    renderer::Landscape first = make_full_landscape();
    renderer::Landscape second = make_full_landscape();
    REQUIRE(first.valid());
    REQUIRE(second.valid());

    bool identical = true;
    for (u32 index = 0; index < 32; ++index) {
        const f32 x = -400.0f + static_cast<f32>(index) * 25.0f;
        const f32 z = 300.0f - static_cast<f32>(index) * 19.0f;
        const terrain::TerrainSample a = first.sample_terrain(x, z);
        const terrain::TerrainSample b = second.sample_terrain(x, z);
        identical = identical && a.height == b.height && a.normal.x == b.normal.x &&
                    a.normal.y == b.normal.y && a.normal.z == b.normal.z;
    }
    CHECK(identical);

    const renderer::TerrainMesh mesh = first.build_page_mesh(0, 1, 1);
    REQUIRE(!mesh.vertices.empty());
    f32 max_height_error = 0.0f;
    f32 max_normal_error = 0.0f;
    const usize surface_vertices = static_cast<usize>(terrain::kHeightPageSamplesPerSide) *
                                   terrain::kHeightPageSamplesPerSide;
    for (usize index = 0; index < surface_vertices; ++index) {
        const renderer::TerrainVertex& vertex = mesh.vertices[index];
        const terrain::TerrainSample sample = first.sample_terrain(vertex.position.x, vertex.position.z);
        max_height_error = std::max(max_height_error,
                                    std::fabs(sample.height - vertex.position.y));
        max_normal_error = std::max(max_normal_error,
                                    length(sample.normal - vertex.normal));
    }
    // GPU parity contract: the uploaded vertex is produced by the same sampler, so the only
    // accepted difference is float rounding in the mesh copy.
    CHECK(max_height_error <= 1.0e-4f);
    CHECK(max_normal_error <= 1.0e-3f);
}

TEST_CASE(terrain_collision_and_navigation_use_the_same_sampler) {
    renderer::Landscape landscape = make_full_landscape();
    REQUIRE(landscape.valid());
    const f32 x = 120.0f;
    const f32 z = -220.0f;
    const f32 surface = landscape.height_at(x, z);
    const std::optional<terrain::TerrainRayHit> hit =
        terrain::raycast_heightfield(landscape.heightfield(), Vec3{x, surface + 400.0f, z},
                                     Vec3{0.0f, -1.0f, 0.0f});
    REQUIRE(hit.has_value());
    CHECK_NEAR(hit->position.y, surface, 0.05f);
    CHECK_NEAR(hit->position.x, x, 0.05f);
    CHECK_NEAR(hit->position.z, z, 0.05f);
    CHECK(hit->normal.y > 0.0f);

    CHECK_NEAR(terrain::navigation_height_at(landscape.heightfield(), x, z), surface, 1.0e-5f);
    CHECK_NEAR(length(terrain::navigation_normal_at(landscape.heightfield(), x, z)), 1.0f,
               1.0e-3f);

    const std::optional<terrain::TerrainRayHit> miss =
        terrain::raycast_heightfield(landscape.heightfield(), Vec3{x, surface + 100.0f, z},
                                     Vec3{0.0f, 1.0f, 0.0f});
    CHECK(!miss.has_value());
}

TEST_CASE(terrain_non_finite_inputs_are_rejected) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(65, 65, 1.0f, 1.0f));
    field.set_sample(0, 0, 5.0f);

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();

    // Clamping NaN used to leave NaN and then cast it to an integer (UB).
    CHECK(field.sample(nan, 0.0f) == 0.0f);
    CHECK(field.sample(0.0f, nan) == 0.0f);
    CHECK(field.sample(inf, 0.0f) == 0.0f);
    CHECK(!field.sample_page(nan, 0.0f).valid);
    CHECK(!field.sample_terrain(0.0f, inf).valid);
    CHECK(field.sample_height(inf, nan) == 0.0f);
    const Vec3 normal = field.normal_at_sample(nan, 0.0f);
    CHECK(normal.x == 0.0f);
    CHECK(normal.y == 1.0f);
    CHECK(normal.z == 0.0f);
    CHECK(field.page_key_for_world(nan, inf, 0u) == terrain::PageKey{});

    const Vec3 origin{field.origin().x + 4.0f, field.origin().y + 40.0f, field.origin().z + 4.0f};
    CHECK(!terrain::raycast_heightfield(field, Vec3{nan, origin.y, origin.z}, Vec3{0.0f, -1.0f, 0.0f},
                                        100.0f)
               .has_value());
    CHECK(!terrain::raycast_heightfield(field, origin, Vec3{nan, -1.0f, 0.0f}, 100.0f).has_value());
    CHECK(!terrain::raycast_heightfield(field, origin, Vec3{0.0f, -1.0f, 0.0f}, inf).has_value());
    CHECK(!terrain::raycast_heightfield(field, origin, Vec3{0.0f, -1.0f, 0.0f}, -1.0f).has_value());
    CHECK(!terrain::raycast_heightfield(field, origin, Vec3{0.0f, 0.0f, 0.0f}, 100.0f).has_value());

    // The guarded finite path still hits.
    CHECK(terrain::raycast_heightfield(field, origin, Vec3{0.0f, -1.0f, 0.0f}, 100.0f).has_value());
}

TEST_CASE(terrain_page_and_lod_budget_overflow_is_rejected) {
    renderer::LandscapeFrameStats stats;
    stats.stored_pages = 512;
    stats.resident_pages = 64;
    stats.page_requests = 32;
    stats.page_bytes = 1024;
    stats.terrain_triangles = 1000;
    stats.draw_calls = 10;
    std::string reason;
    CHECK(renderer::validate_landscape_budget(stats, renderer::LandscapeBudget{}, &reason));

    renderer::LandscapeFrameStats over = stats;
    over.page_requests = 97;
    CHECK(!renderer::validate_landscape_budget(over, renderer::LandscapeBudget{}, &reason));
    CHECK(reason.find("page requests") != std::string::npos);

    over = stats;
    over.page_bytes = 300ull * 1024ull * 1024ull;
    CHECK(!renderer::validate_landscape_budget(over, renderer::LandscapeBudget{}, &reason));
    CHECK(reason.find("page bytes") != std::string::npos);

    over = stats;
    over.resident_pages = renderer::LandscapeBudget{}.max_resident_pages + 1u;
    CHECK(!renderer::validate_landscape_budget(over, renderer::LandscapeBudget{}, &reason));
    CHECK(reason.find("page count") != std::string::npos);
}

TEST_CASE(terrain_page_edge_samples_without_a_hole) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(65, 65, 1.0f, 1.0f));
    field.set_sample(64, 0, 7.0f);
    field.set_sample(64, 64, 9.0f);

    // The last row/column of a page-aligned field is the last page's final sample,
    // not a page index one past the table.
    CHECK_NEAR(field.at_sample(64, 0), 7.0f, 1.0e-5f);
    CHECK_NEAR(field.at_sample(64, 64), 9.0f, 1.0e-5f);
    CHECK_NEAR(field.sample(64.0f, 0.0f), 7.0f, 1.0e-5f);
    CHECK_NEAR(field.sample(64.0f, 64.0f), 9.0f, 1.0e-5f);

    const Vec3 origin = field.origin();
    CHECK_NEAR(field.sample_height(origin.x + 64.0f, origin.z), origin.y + 7.0f, 1.0e-5f);
    CHECK_NEAR(field.sample_height(origin.x + 64.0f, origin.z + 64.0f), origin.y + 9.0f,
               1.0e-5f);
    const terrain::TerrainSample corner =
        field.sample_terrain(origin.x + 64.0f, origin.z + 64.0f);
    CHECK(corner.valid);
    CHECK(std::isfinite(corner.normal.y));
}

TEST_CASE(terrain_deserialize_rejects_impossible_hierarchy_and_keeps_state) {
    terrain::PagedHeightfield source;
    REQUIRE(source.create(65, 65, 1.0f, 1.0f));
    source.set_sample(4, 4, 3.0f);
    std::vector<u8> bytes = source.serialize();

    const auto write_u32 = [](std::vector<u8>& data, usize offset, u32 value) {
        data[offset + 0] = static_cast<u8>(value & 0xFFu);
        data[offset + 1] = static_cast<u8>((value >> 8u) & 0xFFu);
        data[offset + 2] = static_cast<u8>((value >> 16u) & 0xFFu);
        data[offset + 3] = static_cast<u8>((value >> 24u) & 0xFFu);
    };
    // Header layout: magic 4, version 2, reserved 2, width, height, ..., page_count at 40.
    write_u32(bytes, 8u, 1000000u);
    write_u32(bytes, 12u, 1000000u);
    write_u32(bytes, 40u, 1u);

    terrain::PagedHeightfield target;
    REQUIRE(target.create(65, 65, 1.0f, 1.0f));
    target.set_sample(4, 4, 5.0f);
    CHECK(!target.deserialize(bytes));
    CHECK_NEAR(target.sample(4.0f, 4.0f), 5.0f, 1.0e-5f);
}

TEST_CASE(terrain_page_info_cache_tracks_edits_and_level_bounds) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129, 129, 1.0f, 1.0f));
    const terrain::PageKey key{0, 0, 0};
    const auto before = field.page_info(key);
    REQUIRE(before.has_value());

    field.set_sample(4, 4, 5.0f);
    const auto after = field.page_info(key);
    REQUIRE(after.has_value());
    CHECK(after->max_height >= 5.0f);
    CHECK(after->content_hash != before->content_hash);

    // Repeated queries must return the same cached metadata.
    const auto again = field.page_info(key);
    REQUIRE(again.has_value());
    CHECK(again->content_hash == after->content_hash);

    CHECK(field.page_span_at(0u) == field.page_quads());
    CHECK(field.page_span_at(32u) == 0u);
    // A span that would not fit u32 is reported as invalid instead of wrapping.
    CHECK(field.page_span_at(31u) == 0u);
}

// ---------------------------------------------------------------------------

// duplicate edge copy, canonical lower-right read order. Tests below use an RAII
// guard so a case cannot leak the gate or its counters into another case.
// ---------------------------------------------------------------------------
namespace {

struct ScopedEdgeCopyGuard {
    explicit ScopedEdgeCopyGuard(terrain::PagedHeightfield& field, bool enabled = true)
        : field_(field), previous_(field.edge_copy_guard()) {
        field_.reset_edge_copy_counters();
        field_.set_edge_copy_guard(enabled);
    }
    ~ScopedEdgeCopyGuard() {
        field_.set_edge_copy_guard(previous_);
        field_.reset_edge_copy_counters();
    }
    ScopedEdgeCopyGuard(const ScopedEdgeCopyGuard&) = delete;
    ScopedEdgeCopyGuard& operator=(const ScopedEdgeCopyGuard&) = delete;

private:
    terrain::PagedHeightfield& field_;
    bool previous_;
};

terrain::HeightPage stored_page(const terrain::PagedHeightfield& field, const terrain::PageKey& key) {
    const std::vector<u8> bytes = field.encode_page(key);
    const std::optional<terrain::HeightPage> page = terrain::HeightPage::decode(bytes);
    if (!page.has_value()) {
        return terrain::HeightPage{};
    }
    CHECK(page->key == key);
    return *page;
}

// set_sample also rebuilds mips, and the existing rebuild marks those pages dirty.
// Count only base-level keys when asserting how many page COPIES a write touched.
u64 base_dirty_count(const terrain::PagedHeightfield& field) {
    const std::vector<terrain::PageKey> keys = field.dirty_pages();
    u64 count = 0;
    for (const terrain::PageKey& key : keys) {
        count += key.level == 0u ? 1u : 0u;
    }
    return count;
}

} // namespace

TEST_CASE(terrain_edge_copy_gate_off_keeps_legacy_single_page_write) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129u, 129u, 1.0f, 1.0f));
    CHECK(!field.edge_copy_guard());

    field.set_sample(64u, 32u, 8.0f);
    CHECK_NEAR(field.at_sample(64u, 32u), 8.0f, 1.0e-5f);
    // The left page still owns a zero duplicate of the shared vertex.
    CHECK_NEAR(field.sample(63.5f, 32.0f), 0.0f, 1.0e-5f);
    const terrain::HeightPage upper_left = stored_page(field, terrain::PageKey{0, 0, 0});
    CHECK_NEAR(upper_left.at(64u, 32u), 0.0f, 1.0e-5f);
    CHECK(base_dirty_count(field) == 1u);
    CHECK(field.edge_copies_written() == 0u);
}

TEST_CASE(terrain_edge_copy_guarded_write_fans_out_to_every_duplicate) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard(field);
        field.set_sample(64u, 32u, 8.0f);

        const terrain::HeightPage left = stored_page(field, terrain::PageKey{0, 0, 0});
        const terrain::HeightPage right = stored_page(field, terrain::PageKey{0, 1, 0});
        CHECK_NEAR(left.at(64u, 32u), 8.0f, 1.0e-5f);
        CHECK_NEAR(right.at(0u, 32u), 8.0f, 1.0e-5f);
        CHECK_NEAR(field.at_sample(64u, 32u), 8.0f, 1.0e-5f);
        // Whale's sampler is bilinear: 63.5 is halfway between the 0 at 63 and the
        // now-fanned-out 8 at 64. The guard makes the left copy visible, not a
        // nearest-sample plateau (the legacy value here was 0).
        CHECK_NEAR(field.sample(63.5f, 32.0f), 4.0f, 1.0e-5f);
        CHECK(base_dirty_count(field) == 2u);
        CHECK(field.edge_copies_written() == 2u);
    }
    CHECK(!field.edge_copy_guard());
}

TEST_CASE(terrain_edge_copy_corner_and_seam_have_no_phantom_page) {
    terrain::PagedHeightfield field;
    // 193 x 129 => 3 x 2 base pages; x=64 and x=128 are internal seams,
    // x=128 is the last column's left neighbour (a page x=3 must never appear).
    REQUIRE(field.create(193u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard(field);

        field.set_sample(64u, 64u, 9.0f);
        CHECK(field.edge_copies_written() == 4u);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 0, 0}).at(64u, 64u), 9.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 1, 0}).at(0u, 64u), 9.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 0, 1}).at(64u, 0u), 9.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 1, 1}).at(0u, 0u), 9.0f, 1.0e-5f);
        CHECK(base_dirty_count(field) == 4u);

        field.reset_edge_copy_counters();
        field.set_sample(128u, 32u, 5.0f);
        CHECK(field.edge_copies_written() == 2u);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 1, 0}).at(64u, 32u), 5.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(field, terrain::PageKey{0, 2, 0}).at(0u, 32u), 5.0f, 1.0e-5f);
        CHECK(field.encode_page(terrain::PageKey{0, 3, 0}).empty()); // no phantom page
        for (const terrain::PageKey& key : field.dirty_pages()) {
            CHECK(key.x < 3);
        }
    }
}

TEST_CASE(terrain_edge_copy_keeps_mips_extents_hashes_and_dense_samples_consistent) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard(field);
        field.set_sample(64u, 32u, 8.0f);

        const std::vector<f32> dense = field.dense_samples();
        CHECK_NEAR(dense[32u * 129u + 64u], 8.0f, 1.0e-5f);
        const terrain::HeightPage left = stored_page(field, terrain::PageKey{0, 0, 0});
        const terrain::HeightPage right = stored_page(field, terrain::PageKey{0, 1, 0});
        CHECK(left.content_hash == left.compute_content_hash());
        CHECK(right.content_hash == right.compute_content_hash());
        CHECK_NEAR(left.at(64u, 32u), right.at(0u, 32u), 1.0e-5f);

        const std::optional<terrain::PageInfo> coarse = field.page_info(terrain::PageKey{1, 0, 0});
        REQUIRE(coarse.has_value());
        CHECK(coarse->min_height <= 0.0f);
        CHECK(coarse->max_height >= 8.0f);
        CHECK(field.min_height() <= 0.0f);
        CHECK(field.max_height() >= 8.0f);

        // Canonical coarse sourcing: the level-1 sample at (32,16) averages the
        // four level-0 samples around grid (64,32): 8 + 0 + 0 + 0 -> 2.
        terrain::HeightPage coarse_page;
        REQUIRE(field.decode_page(field.encode_page(terrain::PageKey{1, 0, 0}), coarse_page));
        CHECK_NEAR(coarse_page.at(32u, 16u), 2.0f, 1.0e-4f);
        CHECK_NEAR(field.sample(64.0f, 32.0f), 8.0f, 1.0e-5f);
        CHECK(std::isfinite(field.normal_at_sample(64u, 32u).y));
    }
}

TEST_CASE(terrain_edge_copy_missing_canonical_falls_back_to_resident_duplicate) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard(field);
        field.set_sample(64u, 32u, 8.0f);            // both copies = 8
        field.set_component_sample(64u, 32u, 11.0f); // canonical page only = 11
        CHECK(field.single_page_writes() == 1u);
        field.reset_edge_copy_counters();

        const terrain::PageKey canonical{0, 1, 0};
        REQUIRE(field.evict_page(canonical));
        CHECK(!field.is_resident(canonical));

        // The canonical copy is gone; the resident left duplicate must answer.
        CHECK_NEAR(field.at_sample(64u, 32u), 8.0f, 1.0e-5f);
        CHECK(field.canonical_fallbacks() >= 1u);
        const f32 world_x = field.origin().x + 64.0f * field.spacing();
        const f32 world_z = field.origin().z + 32.0f * field.spacing();
        const terrain::PageSample sampled = field.sample_page(world_x, world_z);
        CHECK(sampled.valid);
        CHECK(!sampled.coarse);
        CHECK_NEAR(sampled.height, field.origin().y + 8.0f, 1.0e-5f);
        CHECK(field.canonical_fallbacks() >= 2u);

        // Read/canonical helpers never install a page or insert a dirty key.
        const std::size_t dirty_before = field.dirty_page_count();
        (void)field.at_sample(64u, 32u);
        CHECK(field.dirty_page_count() == dirty_before);
        CHECK(!field.is_resident(canonical));
    }
}

TEST_CASE(terrain_edge_copy_batch_edit_matches_immediate_writes) {
    terrain::PagedHeightfield batched;
    terrain::PagedHeightfield direct;
    REQUIRE(batched.create(129u, 129u, 1.0f, 1.0f));
    REQUIRE(direct.create(129u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard_batched(batched);
        ScopedEdgeCopyGuard guard_direct(direct);

        batched.begin_batch_edit();
        batched.set_sample(64u, 32u, 8.0f);
        batched.set_sample(64u, 64u, 9.0f);
        CHECK(batched.end_batch_edit());
        direct.set_sample(64u, 32u, 8.0f);
        direct.set_sample(64u, 64u, 9.0f);

        CHECK(batched.dense_samples() == direct.dense_samples());
        CHECK(batched.dirty_pages() == direct.dirty_pages());
        CHECK(batched.edge_copies_written() == direct.edge_copies_written());
        CHECK_NEAR(batched.at_sample(64u, 32u), 8.0f, 1.0e-5f);
        CHECK_NEAR(batched.at_sample(64u, 64u), 9.0f, 1.0e-5f);
        CHECK_NEAR(batched.sample(63.5f, 32.0f), direct.sample(63.5f, 32.0f), 1.0e-6f);
        CHECK_NEAR(batched.sample(63.5f, 32.0f), 4.0f, 1.0e-5f);
    }
}

// Batch edits nest. equivalent replaced a batching flag
// with a depth counter, because a flag could not express nesting: the second end of a
// nested pair closed the enclosing batch and flushed work that was not finished.
TEST_CASE(terrain_batch_edits_nest_and_only_the_outermost_end_rebuilds) {
    terrain::PagedHeightfield field;
    REQUIRE(field.create(129u, 129u, 1.0f, 1.0f));

    // A single batch behaves exactly as before: writes inside are deferred, the end
    // rebuilds, and the depth returns to zero.
    CHECK(field.batch_depth() == 0u);
    field.begin_batch_edit();
    CHECK(field.batch_depth() == 1u);
    field.set_sample(8u, 8u, 4.0f);
    field.begin_batch_edit();
    CHECK(field.batch_depth() == 2u);
    field.set_sample(16u, 16u, 5.0f);
    // Mid-batch the writes are deferred, so a read still sees the pre-batch height.
    CHECK_NEAR(field.at_sample(8u, 8u), 0.0f, 1.0e-5f);

    // The INNER end closes only its own batch: the depth drops to one and the hierarchy
    // is NOT rebuilt yet, so the second write is still deferred. A field whose levels
    // were rebuilt here would answer with a half-applied sample set.
    CHECK(!field.end_batch_edit());
    CHECK(field.batch_depth() == 1u);
    CHECK_NEAR(field.at_sample(16u, 16u), 0.0f, 1.0e-5f);

    // A third level, then two more ends, exercises that the count is symmetric.
    field.begin_batch_edit();
    CHECK(field.batch_depth() == 2u);
    field.set_sample(24u, 24u, 6.0f);
    CHECK(!field.end_batch_edit());
    CHECK(field.batch_depth() == 1u);
    // The outermost end reports true: it closed the last open batch and rebuilt.
    CHECK(field.end_batch_edit());
    CHECK(field.batch_depth() == 0u);

    // Now everything landed at once: all three values are readable, which is the
    // property a non-nesting batch could not give (the inner end would have rebuilt
    // with one value still missing).
    CHECK_NEAR(field.at_sample(8u, 8u), 4.0f, 1.0e-5f);
    CHECK_NEAR(field.at_sample(16u, 16u), 5.0f, 1.0e-5f);
    CHECK_NEAR(field.at_sample(24u, 24u), 6.0f, 1.0e-5f);

    // An end without a matching begin is REFUSED rather than rebuilding a clean field.
    CHECK(!field.end_batch_edit());
    CHECK(field.batch_depth() == 0u);
    CHECK_NEAR(field.at_sample(8u, 8u), 4.0f, 1.0e-5f);

    // A nested empty batch still closes correctly, and a batch with no writes reports
    // "closed the outermost batch" without inventing a rebuild.
    field.begin_batch_edit();
    field.begin_batch_edit();
    CHECK(field.batch_depth() == 2u);
    CHECK(!field.end_batch_edit());
    CHECK(field.end_batch_edit());
    CHECK(field.batch_depth() == 0u);
}

TEST_CASE(terrain_edge_copy_component_sample_writes_one_page_in_both_states) {
    const terrain::PageKey left{0, 0, 0};
    const terrain::PageKey right{0, 1, 0};

    terrain::PagedHeightfield off;
    REQUIRE(off.create(129u, 129u, 1.0f, 1.0f));
    off.set_component_sample(64u, 32u, 5.0f);
    CHECK(off.single_page_writes() == 1u);
    CHECK(off.edge_copies_written() == 0u);
    CHECK_NEAR(stored_page(off, left).at(64u, 32u), 0.0f, 1.0e-5f);
    CHECK_NEAR(stored_page(off, right).at(0u, 32u), 5.0f, 1.0e-5f);

    terrain::PagedHeightfield on;
    REQUIRE(on.create(129u, 129u, 1.0f, 1.0f));
    {
        ScopedEdgeCopyGuard guard(on);
        on.set_component_sample(64u, 32u, 5.0f);
        CHECK(on.single_page_writes() == 1u);
        CHECK(on.edge_copies_written() == 0u);
        CHECK_NEAR(stored_page(on, left).at(64u, 32u), 0.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(on, right).at(0u, 32u), 5.0f, 1.0e-5f);

        on.set_sample(64u, 32u, 9.0f);
        CHECK(on.edge_copies_written() == 2u);
        CHECK(on.single_page_writes() == 1u);
        CHECK_NEAR(stored_page(on, left).at(64u, 32u), 9.0f, 1.0e-5f);
        CHECK_NEAR(stored_page(on, right).at(0u, 32u), 9.0f, 1.0e-5f);
    }
}

TEST_CASE(terrain_edge_copy_host_landscape_enables_guard_and_flushes_duplicates) {
    // The shipped host must opt in; a raw PagedHeightfield stays off.
    renderer::Landscape small = make_landscape(small_desc(), 7u);
    REQUIRE(small.valid());
    CHECK(small.heightfield().edge_copy_guard());
    {
        ScopedEdgeCopyGuard guard(small.heightfield());
        const f32 before_left = small.heightfield().at_sample(7u, 4u);
        const f32 before_right = small.heightfield().at_sample(9u, 4u);
        renderer::LandscapeEditSession session(small);
        session.begin_stroke();
        // World x = origin.x + 64 is the chunk seam (grid 8) of small_desc().
        REQUIRE(session.sculpt(small.desc().origin.x + 64.0f, small.desc().origin.z + 32.0f,
                               24.0f, 1.0f, 3.0f));
        session.end_stroke();
        CHECK(small.heightfield().at_sample(7u, 4u) > before_left);
        CHECK(small.heightfield().at_sample(9u, 4u) > before_right);
    }

    // Derive a page-seam landscape from small_desc() (64 quads per chunk gives 1 m
    // spacing and a real shared vertex at grid x=64).
    renderer::LandscapeDesc seam_desc = small_desc();
    seam_desc.chunks_x = 3u;
    seam_desc.chunks_z = 2u;
    seam_desc.quads_per_chunk = 64u;
    renderer::Landscape seam = make_landscape(seam_desc, 7u);
    REQUIRE(seam.valid());
    terrain::PagedHeightfield& field = seam.heightfield();
    CHECK(field.edge_copy_guard());
    {
        ScopedEdgeCopyGuard guard(field);
        const f32 before = field.at_sample(64u, 32u);
        renderer::LandscapeEditSession session(seam);
        session.begin_stroke();
        // World (0, -32) is grid (64, 32): the boundary between base pages 0 and 1.
        REQUIRE(session.sculpt(0.0f, -32.0f, 16.0f, 1.0f, 3.0f));
        session.end_stroke();
        CHECK(field.edge_copies_written() > 0u);
        CHECK_NEAR(field.at_sample(64u, 32u), field.sample(64.0f, 32.0f), 1.0e-5f);
        const terrain::HeightPage left = stored_page(field, terrain::PageKey{0, 0, 0});
        const terrain::HeightPage right = stored_page(field, terrain::PageKey{0, 1, 0});
        CHECK_NEAR(left.at(64u, 32u), right.at(0u, 32u), 1.0e-5f);
        CHECK(right.at(0u, 32u) > before + 1.0f);

        // Serialization keeps the duplicate copies; the guard itself is per-field
        // policy and is deliberately NOT part of the on-disk format.
        const std::vector<u8> bytes = field.serialize();
        terrain::PagedHeightfield restored;
        REQUIRE(restored.deserialize(bytes));
        CHECK(!restored.edge_copy_guard());
        CHECK_NEAR(restored.at_sample(64u, 32u), field.at_sample(64u, 32u), 1.0e-5f);

        MemoryPageProvider provider;
        CHECK(write_all(field, provider) > 0u);
        std::vector<u8> left_bytes;
        std::vector<u8> right_bytes;
        REQUIRE(provider.read_page(terrain::PageKey{0, 0, 0}, left_bytes));
        REQUIRE(provider.read_page(terrain::PageKey{0, 1, 0}, right_bytes));
        const std::optional<terrain::HeightPage> flushed_left = terrain::HeightPage::decode(left_bytes);
        const std::optional<terrain::HeightPage> flushed_right = terrain::HeightPage::decode(right_bytes);
        REQUIRE(flushed_left.has_value());
        REQUIRE(flushed_right.has_value());
        CHECK_NEAR(flushed_left->at(64u, 32u), flushed_right->at(0u, 32u), 1.0e-5f);
    }
}


TEST_CASE(terrain_create_from_samples_keeps_the_residency_budget) {
    // install_descriptor() takes the budget from the descriptor it is handed, and
    // create_from_samples() builds that descriptor locally, so its resident_budget_bytes is the
    // 128 MiB default: re-seeding an existing field silently replaced the caller's streaming cap.
    // deserialize() saves and restores the same value for the same reason ("Keep the caller's
    // residency budget so an undo does not silently change streaming"), and generate_fbm() works
    // around it by hand.
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129u;
    info.height = 129u;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{0.0f, 0.0f, 0.0f};
    std::vector<f32> heights(static_cast<usize>(info.width) * info.height, 0.25f);
    REQUIRE(field.create_from_samples(info.width, info.height, info.spacing, info.height_scale,
                                      info.origin, heights));

    const usize small_budget = 256ull * 1024ull;
    field.set_page_budget(small_budget);
    REQUIRE(field.page_budget_bytes() == small_budget);

    REQUIRE(field.create_from_samples(info.width, info.height, info.spacing, info.height_scale,
                                      info.origin, heights));
    CHECK(field.page_budget_bytes() == small_budget);
    CHECK(field.resident_bytes() <= small_budget);
}
