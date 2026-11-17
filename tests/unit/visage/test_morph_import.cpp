#include <cmath>
#include <string>

#include "whale/visage/Morph.h"
#include "whale/asset/Gltf.h"
#include "test_framework.h"

using namespace whale;

namespace {

std::filesystem::path asset_path(const char* name) {
    return std::filesystem::path(WHALE_TEST_ASSET_DIR) / name;
}

} // namespace

TEST_CASE(morph_targets_import_from_gltf_with_names_and_defaults) {
    asset::Model model;
    std::string error;
    REQUIRE(asset::load_gltf(asset_path("face_morph_test.gltf"), model, &error));
    CHECK(model.has_morphs());
    CHECK(model.morphs.vertex_count == 3);
    REQUIRE(model.morphs.targets.size() == 2);
    CHECK(model.morphs.targets[0].name == "brow_inner_up_L");
    CHECK(model.morphs.targets[1].name == "jaw_open");
    CHECK(model.morphs.targets[0].name_hash == anim::hash_name("brow_inner_up_L"));
    REQUIRE(model.morph_weights.size() == 2);
    CHECK_NEAR(model.morph_weights[0], 0.25f, 1.0e-6f);
    CHECK_NEAR(model.morph_weights[1], 0.0f, 1.0e-6f);

    const anim::MorphTarget& brow = model.morphs.targets[0];
    REQUIRE(brow.deltas.size() == 3);
    CHECK_NEAR(brow.deltas[0].position.y, 0.1f, 1.0e-5f);
    CHECK_NEAR(brow.deltas[1].position.y, 0.2f, 1.0e-5f);

    const anim::MorphTarget& jaw = model.morphs.targets[1];
    REQUIRE(jaw.deltas.size() == 3);
    CHECK_NEAR(jaw.deltas[0].position.y, -0.05f, 1.0e-5f);
    CHECK_NEAR(jaw.deltas[2].position.z, 0.2f, 1.0e-5f);

    std::string validate_error;
    CHECK(anim::validate_morph_set(model.morphs, &validate_error));

    const i32 brow_index = model.morphs.find("brow_inner_up_L");
    const i32 jaw_index = model.morphs.find("jaw_open");
    REQUIRE(brow_index >= 0);
    REQUIRE(jaw_index >= 0);

    std::vector<f32> weights(model.morphs.targets.size(), 0.0f);
    weights[static_cast<usize>(brow_index)] = 1.0f;
    weights[static_cast<usize>(jaw_index)] = 1.0f;
    std::vector<anim::MorphVertex> vertices(model.morphs.vertex_count);
    for (usize index = 0; index < model.vertices.size(); ++index) {
        vertices[index].position = model.vertices[index].position;
        vertices[index].normal = model.vertices[index].normal;
        vertices[index].tangent = model.vertices[index].tangent.xyz();
    }
    REQUIRE(anim::apply_morphs(model.morphs, weights, vertices, 0, nullptr));
    CHECK_NEAR(vertices[0].position.y, 0.05f, 1.0e-5f); // 0.1 - 0.05
    CHECK_NEAR(vertices[2].position.z, 0.2f, 1.0e-5f);
    for (const anim::MorphVertex& vertex : vertices) {
        CHECK(std::isfinite(vertex.position.x));
        CHECK(std::isfinite(vertex.position.y));
        CHECK(std::isfinite(vertex.position.z));
        CHECK_NEAR(length(vertex.normal), 1.0f, 1.0e-4f);
        CHECK_NEAR(length(vertex.tangent), 1.0f, 1.0e-4f);
    }
}

TEST_CASE(morph_targets_are_absent_on_static_assets) {
    asset::Model model;
    std::string error;
    REQUIRE(asset::load_gltf(asset_path("cube.gltf"), model, &error));
    CHECK(!model.has_morphs());
    CHECK(model.morphs.targets.empty());
    CHECK(model.morph_weights.empty());
}
