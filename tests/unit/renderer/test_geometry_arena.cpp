// test_geometry_arena.cpp - lane E5: packing every mesh into one vertex/index arena.
//
// The arena exists so that a multi-draw-indirect call can hold items with different meshes; before it, a
// batch could only merge items of one mesh. Two properties carry the correctness: entries must not
// overlap (an overlap draws another mesh's triangles, which looks like corrupted geometry) and offsets
// must respect the device alignment (a misaligned vertex offset shifts every attribute by a few bytes).

#include "cull/GeometryArena.h"
#include "test_framework.h"

#include <vector>

using namespace whale;
using namespace whale::renderer::cull;

namespace {

ArenaMeshDesc mesh(u32 vertices, u32 indices, u64 hash, u32 stride = 32u, u32 index_bytes = 4u) {
    ArenaMeshDesc desc;
    desc.vertex_count = vertices;
    desc.vertex_stride = stride;
    desc.index_count = indices;
    desc.index_bytes = index_bytes;
    desc.content_hash = hash;
    return desc;
}

ArenaLimits limits() {
    ArenaLimits value;
    value.vertex_stride = 32u;
    return value;
}

} // namespace

TEST_CASE(arena_plan_packs_meshes_back_to_back) {
    const std::vector<ArenaMeshDesc> meshes = {mesh(10u, 30u, 1u), mesh(6u, 12u, 2u)};
    const ArenaLayout layout = arena_plan(meshes, limits());
    REQUIRE(layout.valid());
    REQUIRE(layout.entries.size() == 2u);
    CHECK(layout.entries[0].vertex_offset == 0u);
    CHECK(layout.entries[0].index_offset == 0u);
    CHECK(layout.entries[1].vertex_offset == 10u);
    CHECK(layout.entries[1].index_offset == 120u); // 30 u32 indices
    CHECK(layout.vertex_count == 16u);
    CHECK(layout.vertex_bytes == 16u * 32u);
    CHECK(layout.index_bytes == 120u + 48u);
    CHECK(layout.shared_meshes == 0u);
}

TEST_CASE(arena_plan_shares_byte_identical_meshes) {
    // The sample draws the same mesh at many transforms. Packing it once and pointing every entry at the
    // same region is the difference between an arena that grows with instances and one that grows with
    // distinct meshes.
    const std::vector<ArenaMeshDesc> meshes = {mesh(8u, 24u, 7u), mesh(8u, 24u, 7u), mesh(8u, 24u, 7u)};
    const ArenaLayout layout = arena_plan(meshes, limits());
    REQUIRE(layout.valid());
    CHECK(layout.shared_meshes == 2u);
    CHECK(layout.vertex_count == 8u);
    CHECK(layout.entries[1].vertex_offset == 0u);
    CHECK(layout.entries[2].index_offset == 0u);
    CHECK(layout.entries[1].shared);
    CHECK(!layout.entries[0].shared);
}

TEST_CASE(arena_plan_does_not_share_on_a_partial_hash_match) {
    // Same content hash but a different index count: the data matches only up to the shorter mesh, so
    // sharing would draw indices the other mesh does not own.
    const std::vector<ArenaMeshDesc> meshes = {mesh(8u, 24u, 9u), mesh(8u, 12u, 9u)};
    const ArenaLayout layout = arena_plan(meshes, limits());
    REQUIRE(layout.valid());
    CHECK(layout.shared_meshes == 0u);
    CHECK(layout.entries[1].vertex_offset == 8u);
    CHECK(layout.entries[1].index_offset == 96u);
}

TEST_CASE(arena_plan_respects_the_vertex_alignment) {
    // A 16-byte vertex offset alignment over a 24-byte stride does not divide evenly: gcd(24, 16) = 8, so
    // the step is 2 vertices. One vertex (byte 24) is misaligned, two (byte 48) are aligned.
    ArenaLimits aligned = limits();
    aligned.vertex_stride = 24u;
    aligned.vertex_alignment = 16u;
    const std::vector<ArenaMeshDesc> meshes = {mesh(1u, 3u, 1u, 24u), mesh(1u, 3u, 2u, 24u)};
    const ArenaLayout layout = arena_plan(meshes, aligned);
    REQUIRE(layout.valid());
    CHECK(layout.entries[1].vertex_offset == 2u);
    CHECK(arena_vertex_byte(layout.entries[1], 24u) % 16u == 0u);
}

TEST_CASE(arena_plan_rejects_a_mismatched_vertex_stride) {
    const std::vector<ArenaMeshDesc> meshes = {mesh(4u, 12u, 1u), mesh(4u, 12u, 2u, 40u)};
    const ArenaLayout layout = arena_plan(meshes, limits());
    CHECK(!layout.valid());
    CHECK(!layout.error.empty());
    CHECK(layout.entries.empty());
}

TEST_CASE(arena_plan_rejects_overflow_instead_of_truncating) {
    ArenaLimits small = limits();
    small.max_vertex_bytes = 100u;
    const std::vector<ArenaMeshDesc> meshes = {mesh(10u, 30u, 1u)};
    const ArenaLayout layout = arena_plan(meshes, small);
    CHECK(!layout.valid());
    CHECK(layout.error.find("vertex") != std::string::npos);

    ArenaLimits small_indices = limits();
    small_indices.max_index_bytes = 8u;
    const ArenaLayout index_over = arena_plan(meshes, small_indices);
    CHECK(!index_over.valid());
}

TEST_CASE(arena_plan_is_deterministic) {
    std::vector<ArenaMeshDesc> meshes;
    for (u32 index = 0; index < 32u; ++index) {
        meshes.push_back(mesh(4u + index, 12u + index * 3u, index % 5u));
    }
    const ArenaLayout first = arena_plan(meshes, limits());
    const ArenaLayout second = arena_plan(meshes, limits());
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    CHECK(first.vertex_bytes == second.vertex_bytes);
    CHECK(first.index_bytes == second.index_bytes);
    for (usize index = 0; index < first.entries.size(); ++index) {
        CHECK(first.entries[index].vertex_offset == second.entries[index].vertex_offset);
        CHECK(first.entries[index].index_offset == second.entries[index].index_offset);
        CHECK(first.entries[index].shared == second.entries[index].shared);
    }
}

TEST_CASE(arena_plan_rejects_an_empty_mesh) {
    // An empty mesh would take the current offset and draw whatever the previous mesh left there.
    const std::vector<ArenaMeshDesc> meshes = {mesh(0u, 0u, 1u)};
    const ArenaLayout layout = arena_plan(meshes, limits());
    CHECK(!layout.valid());
}
