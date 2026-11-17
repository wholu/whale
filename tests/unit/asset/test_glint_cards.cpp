#include "whale/asset/GlintCards.h"
#include "test_framework.h"

#include <array>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::asset;

namespace {

// Cube with four vertices per face so every face has an unambiguous geometric normal.
CookedMesh make_cube(f32 half_extent = 1.0f) {
    CookedMesh mesh;
    const Vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vec3 tangents[6][2] = {
        {{0, 1, 0}, {0, 0, 1}}, {{0, 0, 1}, {0, 1, 0}}, {{0, 0, 1}, {1, 0, 0}},
        {{1, 0, 0}, {0, 0, 1}}, {{1, 0, 0}, {0, 1, 0}}, {{0, 1, 0}, {1, 0, 0}}};
    for (u32 face = 0; face < 6; ++face) {
        const Vec3 n = normals[face];
        const Vec3 u = tangents[face][0];
        const Vec3 v = tangents[face][1];
        const Vec3 center = n * half_extent;
        for (u32 corner = 0; corner < 4; ++corner) {
            const f32 su = (corner == 1 || corner == 2) ? 1.0f : -1.0f;
            const f32 sv = (corner >= 2) ? 1.0f : -1.0f;
            MeshVertex vertex;
            vertex.position = center + u * (su * half_extent) + v * (sv * half_extent);
            vertex.normal = n;
            vertex.uv = {su * 0.5f + 0.5f, sv * 0.5f + 0.5f};
            mesh.vertices.push_back(vertex);
        }
        const u32 base = face * 4;
        const std::array<u32, 6> indices = {base, base + 1, base + 2, base, base + 2, base + 3};
        mesh.indices.insert(mesh.indices.end(), indices.begin(), indices.end());
        CookedSubmesh submesh;
        submesh.first_index = face * 6;
        submesh.index_count = 6;
        mesh.submeshes.push_back(submesh);
    }
    mesh.bounds_min = {-half_extent, -half_extent, -half_extent};
    mesh.bounds_max = {half_extent, half_extent, half_extent};
    return mesh;
}

} // namespace

TEST_CASE(glint_cards_box_has_six_faces) {
    const CookedMesh cube = make_cube();
    const GlintCardSet set = generate_glint_cards(cube);
    REQUIRE(set.cards.size() == 6);
    std::array<bool, 6> seen{};
    for (const GlintCard& card : set.cards) {
        CHECK(card.facing < 6);
        seen[card.facing] = true;
        CHECK(card.page_size == kGlintCardsPageSize);
        CHECK(card.instance_count == 1);
        CHECK_NEAR(card.area, 4.0f, 1.0e-5);
        CHECK_NEAR(card.depth, 2.0f, 1.0e-5);
        CHECK_NEAR(card.extent_u, 2.0f, 1.0e-5);
        CHECK_NEAR(card.extent_v, 2.0f, 1.0e-5);
        Vec3 u;
        Vec3 v;
        Vec3 n;
        glint_card_basis(card.facing, u, v, n);
        CHECK_NEAR(dot(card.axis_u, u), 1.0f, 1.0e-4);
        CHECK_NEAR(dot(card.axis_v, v), 1.0f, 1.0e-4);
        CHECK_NEAR(dot(cross(card.axis_u, card.axis_v), n), 1.0f, 1.0e-4);
    }
    for (bool value : seen) {
        CHECK(value);
    }
    std::printf("    glint cards: 6 faces, page %u, depth %.3f\n", kGlintCardsPageSize,
                static_cast<double>(set.cards.front().depth));
}

TEST_CASE(glint_cards_are_deterministic_and_round_trip) {
    const CookedMesh cube = make_cube();
    const GlintCardSet first = generate_glint_cards(cube);
    const GlintCardSet second = generate_glint_cards(cube);
    REQUIRE(first.cards.size() == second.cards.size());
    for (usize index = 0; index < first.cards.size(); ++index) {
        CHECK(first.cards[index].facing == second.cards[index].facing);
        CHECK(first.cards[index].center.x == second.cards[index].center.x);
        CHECK(first.cards[index].center.y == second.cards[index].center.y);
        CHECK(first.cards[index].center.z == second.cards[index].center.z);
        CHECK(first.cards[index].extent_u == second.cards[index].extent_u);
        CHECK(first.cards[index].extent_v == second.cards[index].extent_v);
    }

    std::string error;
    const std::vector<u8> bytes = encode_glint_cards(first, &error);
    if (bytes.empty()) {
        std::printf("    encode error: %s\n", error.c_str());
    }
    REQUIRE(!bytes.empty());
    CHECK(error.empty());
    const std::vector<u8> again = encode_glint_cards(second, &error);
    REQUIRE(bytes.size() == again.size());
    CHECK(bytes == again);

    GlintCardSet parsed;
    if (!parse_glint_cards(bytes, parsed, &error)) {
        std::printf("    parse error: %s\n", error.c_str());
    }
    REQUIRE(parse_glint_cards(bytes, parsed, &error));
    CHECK(error.empty());
    REQUIRE(parsed.cards.size() == first.cards.size());
    for (usize index = 0; index < parsed.cards.size(); ++index) {
        CHECK(parsed.cards[index].facing == first.cards[index].facing);
        CHECK(parsed.cards[index].center.x == first.cards[index].center.x);
        CHECK(parsed.cards[index].depth == first.cards[index].depth);
        CHECK(parsed.cards[index].extent_u == first.cards[index].extent_u);
    }

    std::vector<u8> corrupt = bytes;
    corrupt[kGlintCardsHeaderSize + 8] ^= 0x40u;
    CHECK(!parse_glint_cards(corrupt, parsed, &error));
    CHECK(!error.empty());
    std::printf("    glint cards: %zu deterministic bytes, hash round trip ok\n", bytes.size());
}

TEST_CASE(glint_cards_merge_instances_conservatively) {
    const CookedMesh cube = make_cube();
    const GlintCardSource left{cube.vertices, cube.indices, {-1.5f, 0.0f, 0.0f},
                               {1.0f, 1.0f, 1.0f}};
    const GlintCardSource right{cube.vertices, cube.indices, {1.5f, 0.0f, 0.0f},
                                {1.0f, 1.0f, 1.0f}};
    const std::array<GlintCardSource, 2> sources{left, right};
    const GlintCardSet set = generate_glint_cards(
        std::span<const GlintCardSource>(sources.data(), sources.size()));
    REQUIRE(set.cards.size() == 6);
    CHECK(set.merged_instances == 2);
    for (const GlintCard& card : set.cards) {
        CHECK(card.instance_count == 2);
        CHECK_NEAR(card.bounds_min.x, -2.5f, 1.0e-5);
        CHECK_NEAR(card.bounds_max.x, 2.5f, 1.0e-5);
    }
    // The +Y card spans both instances: 5 x 2 metres.
    const GlintCard* top = nullptr;
    for (const GlintCard& card : set.cards) {
        if (card.facing == static_cast<u32>(GlintCardFacing::PositiveY)) {
            top = &card;
        }
    }
    REQUIRE(top != nullptr);
    CHECK_NEAR(top->area, 10.0f, 1.0e-4);
    // +Y uses u = Z and v = X, so the 5 m span is extent_v.
    CHECK_NEAR(top->extent_u, 2.0f, 1.0e-4);
    CHECK_NEAR(top->extent_v, 5.0f, 1.0e-4);
    std::printf("    glint cards: merged 2 instances, top area %.3f\n",
                static_cast<double>(top->area));
}

TEST_CASE(glint_cards_cull_tiny_faces) {
    CookedMesh triangle;
    MeshVertex a;
    a.position = {-0.005f, 0.0f, 0.0f};
    a.normal = {0, 1, 0};
    MeshVertex b = a;
    b.position = {0.005f, 0.0f, 0.0f};
    MeshVertex c = a;
    c.position = {0.0f, 0.0f, 0.005f};
    triangle.vertices = {a, b, c};
    triangle.indices = {0, 1, 2};
    triangle.submeshes.push_back({0, 3, 0, 0});
    triangle.bounds_min = {-0.005f, 0.0f, 0.0f};
    triangle.bounds_max = {0.005f, 0.0f, 0.005f};
    const GlintCardSet set = generate_glint_cards(triangle);
    CHECK(set.cards.empty());
    std::printf("    glint cards: %zu cards after tiny-face cull\n", set.cards.size());
}

TEST_CASE(glint_cards_reject_corrupt_headers) {
    const CookedMesh cube = make_cube();
    const GlintCardSet set = generate_glint_cards(cube);
    std::string error;
    const std::vector<u8> bytes = encode_glint_cards(set, &error);
    REQUIRE(!bytes.empty());
    std::vector<u8> bad_magic = bytes;
    bad_magic[0] = 0u;
    GlintCardSet parsed;
    CHECK(!parse_glint_cards(bad_magic, parsed, &error));
    std::vector<u8> truncated = bytes;
    truncated.resize(bytes.size() - 1);
    CHECK(!parse_glint_cards(truncated, parsed, &error));
    CHECK(bytes.size() == kGlintCardsHeaderSize + set.cards.size() * kGlintCardsRecordSize);
}

