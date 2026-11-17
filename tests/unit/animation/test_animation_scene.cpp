#include <vector>

#include "whale/animation/Clip.h"
#include "whale/animation/Skeleton.h"
#include "whale/scene/AnimationComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Scene.h"
#include "whale/scene/systems/AnimationSystem.h"
#include "test_framework.h"

using namespace whale;

namespace {

anim::Skeleton make_skeleton() {
    std::vector<anim::BoneDesc> descriptions(2);
    descriptions[0].name_hash = anim::hash_name("root");
    descriptions[1].name_hash = anim::hash_name("child");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 1.0f, 0.0f};
    anim::Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

anim::Clip make_root_clip(bool loop) {
    anim::Clip clip;
    clip.duration = 1.0f;
    clip.loop = loop;
    clip.root_bone = 0;
    anim::Track track;
    track.bone = 0;
    track.path = anim::TrackPath::Translation;
    track.interpolation = anim::Interpolation::Linear;
    track.times = {0.0f, 1.0f};
    track.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

} // namespace

TEST_CASE(scene_animation_system_advances_fixed_step_and_roots) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    AnimationPlayerComponent& component =
        scene.registry().emplace<AnimationPlayerComponent>(entity);
    component.clip_index = 0;
    component.speed = 1.0f;

    AnimationSystem system;
    system.set_library(make_skeleton(), {make_root_clip(false)});
    REQUIRE(system.ready());

    system.update(scene, 0.5f);
    CHECK_NEAR(component.player.pose().local[0].position.x, 0.5f, 1.0e-5f);
    system.update(scene, 0.5f);
    CHECK_NEAR(component.player.pose().local[0].position.x, 1.0f, 1.0e-5f);
}

TEST_CASE(scene_animation_root_motion_writes_animated_transform) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    AnimationPlayerComponent& component =
        scene.registry().emplace<AnimationPlayerComponent>(entity);
    component.clip_index = 0;
    component.root_motion = true;

    AnimationSystem system;
    system.set_library(make_skeleton(), {make_root_clip(false)});
    system.update(scene, 0.5f);

    const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity);
    REQUIRE(transform != nullptr);
    CHECK_NEAR(transform->local.position.x, 0.5f, 1.0e-5f);
}

TEST_CASE(scene_animation_character_root_motion_becomes_velocity) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    AnimationPlayerComponent& component =
        scene.registry().emplace<AnimationPlayerComponent>(entity);
    component.clip_index = 0;
    component.root_motion = true;
    CharacterComponent& character = scene.registry().emplace<CharacterComponent>(entity);

    AnimationSystem system;
    system.set_library(make_skeleton(), {make_root_clip(false)});
    system.update(scene, 0.5f);

    // The clip moves 0.5 m during the 0.5 s step, so desired velocity is 1 m/s.
    CHECK_NEAR(character.desired_velocity.x, 1.0f, 1.0e-5f);
    const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity);
    REQUIRE(transform != nullptr);
    CHECK_NEAR(transform->local.position.x, 0.0f, 1.0e-5f);
}
