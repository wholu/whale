#include "test_framework.h"
#include "whale/asset/MeshMerge.h"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

using namespace whale;

namespace {

asset::MeshVertex merge_vertex(const Vec3& position, const Vec3& normal) {
    return {position,
            normal,
            Vec2{0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 1.0f},
            Vec4{0.0f, 0.0f, 0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
}

// One axis-aligned box with six quad faces. The renderer's cooked meshes use the
// same clockwise winding, so the merge keeps the face order and index pattern.
asset::CookedMesh merge_box(const Vec3& min, const Vec3& max) {
    asset::CookedMesh mesh;
    const Vec3 corners[8] = {
        {min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, min.y, max.z}, {min.x, min.y, max.z},
        {min.x, max.y, min.z}, {max.x, max.y, min.z}, {max.x, max.y, max.z}, {min.x, max.y, max.z},
    };
    struct Face {
        u32 indices[4];
        Vec3 normal;
    };
    const Face faces[6] = {
        {{3, 2, 6, 7}, {0, 0, 1}},  {{1, 0, 4, 5}, {0, 0, -1}}, {{2, 1, 5, 6}, {1, 0, 0}},
        {{0, 3, 7, 4}, {-1, 0, 0}}, {{7, 6, 5, 4}, {0, 1, 0}},  {{0, 1, 2, 3}, {0, -1, 0}},
    };
    for (const Face& face : faces) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (u32 corner = 0; corner < 4; ++corner) {
            mesh.vertices.push_back(merge_vertex(corners[face.indices[corner]], face.normal));
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
    }
    mesh.submeshes.push_back({0, static_cast<u32>(mesh.indices.size()), 0, 0});
    mesh.bounds_min = min;
    mesh.bounds_max = max;
    return mesh;
}

bool same_vec3(const Vec3& a, const Vec3& b) {
    return std::memcmp(&a, &b, sizeof(Vec3)) == 0;
}

bool same_vertices(const std::vector<asset::MeshVertex>& a, const std::vector<asset::MeshVertex>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (usize index = 0; index < a.size(); ++index) {
        if (std::memcmp(&a[index].position, &b[index].position, sizeof(Vec3)) != 0 ||
            std::memcmp(&a[index].normal, &b[index].normal, sizeof(Vec3)) != 0 ||
            std::memcmp(&a[index].tangent, &b[index].tangent, sizeof(Vec4)) != 0 ||
            std::memcmp(&a[index].uv, &b[index].uv, sizeof(Vec2)) != 0 ||
            std::memcmp(&a[index].joints, &b[index].joints, sizeof(Vec4)) != 0 ||
            std::memcmp(&a[index].weights, &b[index].weights, sizeof(Vec4)) != 0) {
            return false;
        }
    }
    return true;
}

asset::MeshMergeItem merge_item(const asset::CookedMesh& mesh, Mat4 transform, std::string identity,
                                std::string material = "group") {
    asset::MeshMergeItem item;
    item.mesh = &mesh;
    item.transform = transform;
    item.identity = std::move(identity);
    item.material = std::move(material);
    return item;
}

} // namespace

TEST_CASE(mesh_merge_is_deterministic_and_content_addressed) {
    const asset::CookedMesh left = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const asset::CookedMesh right = merge_box({-0.25f, 0.0f, -0.25f}, {0.25f, 0.5f, 0.25f});
    const std::array<asset::MeshMergeItem, 2> items = {
        merge_item(left, Mat4::translation(Vec3{-1.0f, 0.0f, 0.0f}), "cell:0,0|actor:a"),
        merge_item(right, Mat4::translation(Vec3{1.0f, 0.0f, 0.0f}), "cell:1,0|actor:b"),
    };

    asset::CookedMesh first;
    asset::Hash128 first_hash;
    asset::MeshMergeStats first_stats;
    REQUIRE(asset::merge_meshes(items, first, first_hash, &first_stats));
    asset::CookedMesh second;
    asset::Hash128 second_hash;
    REQUIRE(asset::merge_meshes(items, second, second_hash));

    CHECK(first_hash == second_hash);
    CHECK(first.vertices.size() == second.vertices.size());
    CHECK(first.indices == second.indices);
    CHECK(first.vertices.size() == left.vertices.size() + right.vertices.size());
    CHECK(first.submeshes.size() == 1u);
    CHECK(first.submeshes[0].index_count == first.indices.size());
    CHECK((first.flags & asset::kCookedMeshFlagsHlodProxy) != 0u);
    CHECK(first.bounds_min.x < -1.0f);
    CHECK(first.bounds_max.x > 1.0f);
    CHECK(first_stats.source_count == 2u);
    CHECK(first_stats.triangles == first.indices.size() / 3u);

    // A different material identity is a different content-addressed product even when the
    // triangles are identical.
    std::array<asset::MeshMergeItem, 2> changed = items;
    changed[1].material = "other";
    asset::CookedMesh other;
    asset::Hash128 other_hash;
    REQUIRE(asset::merge_meshes(changed, other, other_hash));
    CHECK(other_hash != first_hash);
}

TEST_CASE(mesh_merge_v1_options_are_byte_identical) {
    const asset::CookedMesh box = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const std::array<asset::MeshMergeItem, 1> items = {
        merge_item(box, Mat4::translation(Vec3{1.0f, 2.0f, 3.0f}), "cell|actor"),
    };

    asset::CookedMesh legacy;
    asset::Hash128 legacy_hash;
    asset::MeshMergeStats legacy_stats;
    REQUIRE(asset::merge_meshes(items, legacy, legacy_hash, &legacy_stats));

    asset::CookedMesh explicit_default;
    asset::Hash128 explicit_hash;
    asset::MeshMergeStats explicit_stats;
    REQUIRE(asset::merge_meshes(items, explicit_default, explicit_hash, &explicit_stats, nullptr,
                                asset::MeshMergeOptions{}));

    CHECK(legacy_hash == explicit_hash);
    CHECK(same_vertices(legacy.vertices, explicit_default.vertices));
    CHECK(legacy.indices == explicit_default.indices);
    CHECK(legacy_stats.vertices == explicit_stats.vertices);
    CHECK(explicit_stats.welded_vertices == 0u);
}

TEST_CASE(mesh_merge_welding_collapses_identical_sources) {
    const asset::CookedMesh box = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const std::array<asset::MeshMergeItem, 2> items = {
        merge_item(box, Mat4::identity(), "cell|one"),
        merge_item(box, Mat4::identity(), "cell|two"),
    };
    asset::MeshMergeOptions options;
    options.weld_vertices = true;

    asset::CookedMesh welded;
    asset::Hash128 welded_hash;
    asset::MeshMergeStats welded_stats;
    REQUIRE(asset::merge_meshes(items, welded, welded_hash, &welded_stats, nullptr, options));

    asset::CookedMesh plain;
    asset::Hash128 plain_hash;
    asset::MeshMergeStats plain_stats;
    REQUIRE(asset::merge_meshes(items, plain, plain_hash, &plain_stats));

    CHECK(plain_stats.vertices == 48u);
    CHECK(welded_stats.vertices == 24u);
    CHECK(welded_stats.welded_vertices == 24u);
    // Welding changes only the vertex array: topology and coverage stay identical.
    CHECK(welded_stats.indices == plain_stats.indices);
    CHECK(welded_stats.triangles == plain_stats.triangles);
    CHECK(same_vec3(welded.bounds_min, plain.bounds_min));
    CHECK(same_vec3(welded.bounds_max, plain.bounds_max));
    CHECK(welded_hash != plain_hash);

    // Deterministic and order-stable: a second welded merge matches byte for byte.
    asset::CookedMesh again;
    asset::Hash128 again_hash;
    REQUIRE(asset::merge_meshes(items, again, again_hash, nullptr, nullptr, options));
    CHECK(again_hash == welded_hash);
    CHECK(same_vertices(again.vertices, welded.vertices));
    CHECK(again.indices == welded.indices);
}

TEST_CASE(mesh_merge_welding_preserves_distinct_normals_and_uvs) {
    // A box corner is shared by three faces with different normals. If welding
    // compared positions only, a 24-vertex box would collapse to 8 and shading
    // would change. The full-attribute key must keep all 24.
    const asset::CookedMesh box = merge_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    const std::array<asset::MeshMergeItem, 1> items = {
        merge_item(box, Mat4::identity(), "cell|box"),
    };
    asset::MeshMergeOptions options;
    options.weld_vertices = true;

    asset::CookedMesh welded;
    asset::Hash128 hash;
    asset::MeshMergeStats stats;
    REQUIRE(asset::merge_meshes(items, welded, hash, &stats, nullptr, options));
    CHECK(stats.vertices == 24u);
    CHECK(stats.welded_vertices == 0u);
}

TEST_CASE(mesh_merge_consumes_atlas_uv_rects) {
    const asset::CookedMesh box = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const asset::MeshMergeItem plain = merge_item(box, Mat4::identity(), "cell|actor");
    const std::array<asset::MeshMergeItem, 1> identity = {plain};
    asset::MeshMergeItem atlased = plain;
    atlased.uv_rect = Vec4{0.25f, 0.5f, 0.75f, 1.0f};
    const std::array<asset::MeshMergeItem, 1> remapped = {atlased};

    asset::CookedMesh first;
    asset::Hash128 first_hash;
    REQUIRE(asset::merge_meshes(identity, first, first_hash));

    asset::CookedMesh second;
    asset::Hash128 second_hash;
    REQUIRE(asset::merge_meshes(remapped, second, second_hash));

    REQUIRE(first.vertices.size() == second.vertices.size());
    CHECK(first_hash != second_hash);
    bool changed = false;
    for (usize index = 0; index < first.vertices.size(); ++index) {
        const float u = first.vertices[index].uv.x;
        const float v = first.vertices[index].uv.y;
        const float expected_u = 0.25f + u * 0.5f;
        const float expected_v = 0.5f + v * 0.5f;
        CHECK(std::abs(second.vertices[index].uv.x - expected_u) < 1.0e-6f);
        CHECK(std::abs(second.vertices[index].uv.y - expected_v) < 1.0e-6f);
        if (std::abs(second.vertices[index].uv.x - u) > 1.0e-6f) {
            changed = true;
        }
    }
    CHECK(changed);
    CHECK(first.indices == second.indices);
}

TEST_CASE(mesh_merge_external_position_transform_is_used_and_hashed) {
    const asset::CookedMesh box = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const Mat4 transform = Mat4::translation(Vec3{5.0f, 0.0f, 0.0f});
    const std::array<asset::MeshMergeItem, 1> items = {
        merge_item(box, transform, "cell|actor"),
    };
    asset::MeshMergeOptions options;
    u32 callback_calls = 0u;
    options.transform_positions = [&](f32* positions, u32 vertex_count, const u32* sources,
                                      const Mat4* transforms, u32 transform_count) {
        CHECK(vertex_count == box.vertices.size());
        ++callback_calls;
        CHECK(transform_count == 1u);
        for (usize index = 0; index < box.vertices.size(); ++index) {
            CHECK(sources[index] == 0u);
            const Vec3 world = transforms[0].transform_point(
                Vec3{positions[index * 4u], positions[index * 4u + 1u], positions[index * 4u + 2u]});
            positions[index * 4u] = world.x;
            positions[index * 4u + 1u] = world.y;
            positions[index * 4u + 2u] = world.z;
        }
    };

    asset::CookedMesh merged;
    asset::Hash128 hash;
    asset::MeshMergeStats stats;
    REQUIRE(asset::merge_meshes(items, merged, hash, &stats, nullptr, options));
    CHECK(callback_calls == 1u);
    CHECK(merged.vertices.size() == box.vertices.size());
    CHECK(std::abs(merged.vertices.front().position.x - (box.vertices.front().position.x + 5.0f)) < 1.0e-5f);
    CHECK(merged.bounds_min.x > 4.0f);

    asset::MeshMergeOptions incompatible = options;
    incompatible.weld_vertices = true;
    CHECK(!asset::merge_meshes(items, merged, hash, &stats, nullptr, incompatible));
}

TEST_CASE(mesh_merge_hash_depends_on_the_supplied_order) {
    const asset::CookedMesh left = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    const asset::CookedMesh right = merge_box({-0.25f, 0.0f, -0.25f}, {0.25f, 0.5f, 0.25f});
    const asset::MeshMergeItem a =
        merge_item(left, Mat4::translation(Vec3{-1.0f, 0.0f, 0.0f}), "cell:0,0|actor:a");
    const asset::MeshMergeItem b =
        merge_item(right, Mat4::translation(Vec3{1.0f, 0.0f, 0.0f}), "cell:1,0|actor:b");
    const std::array<asset::MeshMergeItem, 2> forward = {a, b};
    const std::array<asset::MeshMergeItem, 2> backward = {b, a};

    asset::CookedMesh first;
    asset::Hash128 first_hash;
    asset::CookedMesh second;
    asset::Hash128 second_hash;
    REQUIRE(asset::merge_meshes(forward, first, first_hash));
    REQUIRE(asset::merge_meshes(backward, second, second_hash));
    // The caller owns ordering: the group builder sorts by identity before merging, so a
    // different supplied order is a different content-addressed product by design.
    CHECK(first_hash != second_hash);
    CHECK(first.vertices.size() == second.vertices.size());
}

TEST_CASE(mesh_merge_uses_only_lod0) {
    // A cooked v2 mesh appends LOD1 after LOD0. Merging every level would stack two copies of the
    // geometry in one submesh; the group proxy must contribute exactly the LOD0 range.
    const asset::CookedMesh base = merge_box({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f});
    asset::CookedMesh chained = base;
    const u32 lod0_vertices = static_cast<u32>(chained.vertices.size());
    const u32 lod0_indices = static_cast<u32>(chained.indices.size());
    const u32 lod1_base = lod0_vertices;
    for (u32 offset = 0; offset < lod0_vertices; ++offset) {
        asset::MeshVertex vertex = chained.vertices[offset];
        vertex.position.y *= 0.5f;
        chained.vertices.push_back(vertex);
    }
    for (u32 offset = 0; offset < lod0_indices; ++offset) {
        chained.indices.push_back(lod1_base + chained.indices[offset]);
    }
    chained.lods.push_back({0, lod0_vertices, 0, lod0_indices, 0, 1, 1.0f, 0.0f, {}});
    chained.lods.push_back({lod0_vertices, lod0_vertices, lod0_indices, lod0_indices, 1, 1, 0.5f, 0.1f, {}});
    chained.submeshes.push_back({lod0_indices, lod0_indices, 0, 0});

    const std::array<asset::MeshMergeItem, 1> items = {merge_item(chained, Mat4::identity(), "cell:0,0|lod")};
    asset::CookedMesh merged;
    asset::Hash128 hash;
    asset::MeshMergeStats stats;
    REQUIRE(asset::merge_meshes(items, merged, hash, &stats));
    CHECK(merged.vertices.size() == lod0_vertices);
    CHECK(merged.indices.size() == lod0_indices);
    CHECK(stats.triangles == lod0_indices / 3u);

    // A legacy mesh without a LOD chain still contributes its whole array.
    const std::array<asset::MeshMergeItem, 1> legacy = {
        merge_item(base, Mat4::identity(), "cell:0,0|legacy")};
    asset::CookedMesh legacy_merged;
    asset::Hash128 legacy_hash;
    REQUIRE(asset::merge_meshes(legacy, legacy_merged, legacy_hash));
    CHECK(legacy_merged.vertices.size() == base.vertices.size());
    CHECK(legacy_merged.indices.size() == base.indices.size());
}

TEST_CASE(mesh_merge_rejects_non_finite_transforms) {
    const asset::CookedMesh box = merge_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    Mat4 broken = Mat4::identity();
    broken.m[12] = std::nanf("");
    const std::array<asset::MeshMergeItem, 1> items = {merge_item(box, broken, "cell:0,0|nan")};
    asset::CookedMesh merged;
    asset::Hash128 hash;
    std::string error;
    CHECK(!asset::merge_meshes(items, merged, hash, nullptr, &error));
    CHECK(!error.empty());
}

TEST_CASE(mesh_merge_hash_frames_strings) {
    const asset::CookedMesh box = merge_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    // ("x", "group") and ("xgroup", "") concatenate to the same bytes without a length prefix.
    const std::array<asset::MeshMergeItem, 1> first = {merge_item(box, Mat4::identity(), "x", "group")};
    const std::array<asset::MeshMergeItem, 1> second = {merge_item(box, Mat4::identity(), "xgroup", "")};
    asset::CookedMesh a;
    asset::CookedMesh b;
    asset::Hash128 hash_a;
    asset::Hash128 hash_b;
    REQUIRE(asset::merge_meshes(first, a, hash_a));
    REQUIRE(asset::merge_meshes(second, b, hash_b));
    CHECK(hash_a != hash_b);
}

TEST_CASE(mesh_merge_transforms_positions_and_normals) {
    const asset::CookedMesh box = merge_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    const std::array<asset::MeshMergeItem, 1> items = {
        merge_item(box, Mat4::translation(Vec3{5.0f, 2.0f, -3.0f}) * Mat4::scale(Vec3{2.0f, 2.0f, 2.0f}),
                   "cell:2,2|actor:scaled"),
    };
    asset::CookedMesh merged;
    asset::Hash128 hash;
    REQUIRE(asset::merge_meshes(items, merged, hash));
    CHECK_NEAR(merged.bounds_min.x, 4.0f, 1.0e-5f);
    CHECK_NEAR(merged.bounds_min.y, 1.0f, 1.0e-5f);
    CHECK_NEAR(merged.bounds_min.z, -4.0f, 1.0e-5f);
    CHECK_NEAR(merged.bounds_max.x, 6.0f, 1.0e-5f);
    CHECK_NEAR(merged.bounds_max.y, 3.0f, 1.0e-5f);
    CHECK_NEAR(merged.bounds_max.z, -2.0f, 1.0e-5f);
    CHECK_NEAR(length(merged.vertices[0].normal), 1.0f, 1.0e-5f);

    // A singular transform must not poison the normals with NaNs.
    const std::array<asset::MeshMergeItem, 1> singular = {
        merge_item(box, Mat4::scale(Vec3{0.0f, 0.0f, 0.0f}), "cell:3,3|actor:degenerate"),
    };
    asset::CookedMesh flat;
    asset::Hash128 flat_hash;
    REQUIRE(asset::merge_meshes(singular, flat, flat_hash));
    for (const asset::MeshVertex& vertex : flat.vertices) {
        CHECK(std::isfinite(vertex.position.x));
        CHECK(std::isfinite(vertex.position.y));
        CHECK(std::isfinite(vertex.position.z));
        CHECK(std::isfinite(vertex.normal.x));
        CHECK(std::isfinite(vertex.normal.y));
        CHECK(std::isfinite(vertex.normal.z));
        CHECK_NEAR(length(vertex.normal), 1.0f, 1.0e-5f);
    }
}

TEST_CASE(mesh_merge_rejects_empty_and_invalid_sources) {
    asset::CookedMesh out;
    asset::Hash128 hash;
    std::string error;
    CHECK(!asset::merge_meshes({}, out, hash, nullptr, &error));
    CHECK(!error.empty());

    asset::MeshMergeItem null_item;
    null_item.identity = "cell:0,0|actor:null";
    const std::array<asset::MeshMergeItem, 1> null_items = {null_item};
    CHECK(!asset::merge_meshes(null_items, out, hash, nullptr, &error));
    CHECK(!error.empty());

    asset::CookedMesh empty_mesh;
    const std::array<asset::MeshMergeItem, 1> empty_items = {
        merge_item(empty_mesh, Mat4::identity(), "cell:0,0|actor:empty")};
    CHECK(!asset::merge_meshes(empty_items, out, hash, nullptr, &error));
    CHECK(!error.empty());
}

TEST_CASE(mesh_merge_unit_box_is_closed_and_centred) {
    const asset::CookedMesh& box = asset::unit_box_mesh();
    REQUIRE(box.valid());
    CHECK(box.vertices.size() == 24u);
    CHECK(box.indices.size() == 36u);
    CHECK_NEAR(box.bounds_min.x, -0.5f, 1.0e-6f);
    CHECK_NEAR(box.bounds_min.y, -0.5f, 1.0e-6f);
    CHECK_NEAR(box.bounds_min.z, -0.5f, 1.0e-6f);
    CHECK_NEAR(box.bounds_max.x, 0.5f, 1.0e-6f);
    CHECK_NEAR(box.bounds_max.y, 0.5f, 1.0e-6f);
    CHECK_NEAR(box.bounds_max.z, 0.5f, 1.0e-6f);
    for (size_t index = 0; index < box.indices.size(); index += 3u) {
        const Vec3 a = box.vertices[box.indices[index]].position;
        const Vec3 b = box.vertices[box.indices[index + 1u]].position;
        const Vec3 c = box.vertices[box.indices[index + 2u]].position;
        const Vec3 normal = cross(b - a, c - a);
        CHECK(length(normal) > 1.0e-5f);
    }
    asset::CookedMesh merged;
    asset::Hash128 hash;
    const std::array<asset::MeshMergeItem, 1> items = {merge_item(box, Mat4::identity(), "cell:0,0|box")};
    REQUIRE(asset::merge_meshes(items, merged, hash));
    CHECK(merged.indices.size() == box.indices.size());
}
