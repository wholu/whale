#include <cmath>
#include <string>

#include "whale/animation/Pose.h"
#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "test_framework.h"
#include "test_paths.h"

using namespace whale;

namespace {

std::filesystem::path asset_path(const char* name) {
    return test::absolute_path(WHALE_TEST_ASSET_DIR) / name;
}

bool matrix_near(const Mat4& a, const Mat4& b, f32 epsilon = 1.0e-3f) {
    for (usize index = 0; index < 16; ++index) {
        if (std::fabs(a.m[index] - b.m[index]) > epsilon) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(animation_import_character_skin_and_clips) {
    asset::Model model;
    std::string error;
    REQUIRE(asset::load_gltf(asset_path("character.gltf"), model, &error));
    CHECK(model.skinned);
    CHECK(model.skeleton.bone_count() == 15);
    CHECK(model.animations.size() == 2);
    CHECK(model.materials.size() == 1);

    for (const asset::MeshVertex& vertex : model.vertices) {
        const f32 weight_sum = vertex.weights.x + vertex.weights.y + vertex.weights.z + vertex.weights.w;
        CHECK_NEAR(weight_sum, 1.0f, 1.0e-5f);
        CHECK(vertex.joints.x >= 0.0f);
        CHECK(vertex.joints.x < static_cast<f32>(model.skeleton.bone_count()));
    }

    for (usize index = 0; index < model.skeleton.bone_count(); ++index) {
        CHECK(matrix_near(model.skeleton.bones[index].inverse_bind *
                              model.skeleton.bind_global[index],
                          Mat4::identity()));
    }

    for (const anim::Clip& clip : model.animations) {
        CHECK(clip.duration > 0.0f);
        CHECK(!clip.tracks.empty());
        CHECK(clip.root_bone != anim::kInvalidBone);
        CHECK(clip.loop);
    }

    anim::Pose pose;
    pose.reset_to_bind(model.skeleton);
    anim::sample_clip(model.animations[1], 0.25f, pose);
    CHECK(pose.finite());

    Mat4 palette[anim::kMaxBones];
    anim::compose_palette(pose, model.skeleton, false, std::span<Mat4>(palette, anim::kMaxBones));
    for (const Mat4& matrix : palette) {
        for (const f32 value : matrix.m) {
            CHECK(std::isfinite(value));
        }
    }
}

TEST_CASE(animation_import_static_model_has_no_skeleton) {
    asset::Model model;
    std::string error;
    REQUIRE(asset::load_gltf(asset_path("cube.gltf"), model, &error));
    CHECK(!model.skinned);
    CHECK(model.skeleton.bone_count() == 0);
    CHECK(model.animations.empty());
    CHECK(model.valid());
}
