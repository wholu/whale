#include "whale/scene/systems/AnimationSystem.h"

#include "whale/scene/Components.h"
#include "whale/scene/PhysicsComponents.h"

namespace whale {

void AnimationSystem::set_library(anim::Skeleton skeleton, std::vector<anim::Clip> clips) {
    skeleton_ = std::move(skeleton);
    clips_ = std::move(clips);
    ready_ = !skeleton_.empty() && !clips_.empty();
}

void AnimationSystem::bind(AnimationPlayerComponent& component) {
    component.player.bind(&skeleton_, &clips_);
    component.player.set_root_motion_enabled(component.root_motion);
    component.bound = true;
}

void AnimationSystem::play(Scene& scene, Entity entity, u16 clip, f32 fade_duration, bool restart) {
    AnimationPlayerComponent* component = scene.registry().try_get<AnimationPlayerComponent>(entity);
    if (component == nullptr || clip >= clips_.size()) {
        return;
    }
    if (!component->bound) {
        bind(*component);
    }
    component->clip_index = clip;
    component->player.play(clip, fade_duration, restart);
}

void AnimationSystem::update(Scene& scene, f32 fixed_dt) {
    if (!ready_) {
        return;
    }

    // Ascending entity order keeps pose/root-motion evaluation deterministic.
    scene.registry().each_entity([&](Entity entity) {
        AnimationPlayerComponent* component = scene.registry().try_get<AnimationPlayerComponent>(entity);
        if (component == nullptr) {
            return;
        }
        if (!component->bound) {
            bind(*component);
            component->player.play(component->clip_index, 0.0f, true);
        }

        component->player.set_speed(component->speed);
        component->player.set_paused(component->paused);
        component->player.set_root_motion_enabled(component->root_motion);

        if (!component->paused) {
            component->player.update(fixed_dt);
        }

        if (component->root_motion) {
            const anim::RootMotionDelta delta = component->player.take_root_motion();
            if (delta.has_motion) {
                if (CharacterComponent* character = scene.registry().try_get<CharacterComponent>(entity)) {
                    // Character root motion becomes desired velocity before sync_in;
                    // never write the transform after Jolt has simulated it.
                    if (fixed_dt > 0.0f) {
                        character->desired_velocity += delta.translation / fixed_dt;
                    }
                } else if (TransformComponent* transform =
                               scene.registry().try_get<TransformComponent>(entity)) {
                    transform->local.position += delta.translation;
                    transform->local.rotation = (delta.rotation * transform->local.rotation).normalized();
                    scene.transforms().mark_transform_dirty(entity);
                }
            }
        }
    });
}

} // namespace whale
