#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/scene/AnimationComponents.h"
#include "whale/scene/Scene.h"

#include <vector>

namespace whale {

// Samples every AnimationPlayerComponent before the physics sync. Iterates
// entities in ascending order, advances only on the fixed step, and converts
// root motion into a velocity for CharacterComponent (so Jolt remains the only
// writer of the simulated transform) or into a local-transform delta for pure
// animated roots.
//
// The library is copied once; M10 supports one skeleton/clip set per system.
// Multiple libraries and skeleton handles arrive with the asset registry.
class AnimationSystem {
public:
    void set_library(anim::Skeleton skeleton, std::vector<anim::Clip> clips);
    [[nodiscard]] bool ready() const noexcept { return ready_; }

    // Starts or cross-fades the entity's clip. Safe before the first update.
    void play(Scene& scene, Entity entity, u16 clip, f32 fade_duration = 0.0f, bool restart = true);

    void update(Scene& scene, f32 fixed_dt);

    [[nodiscard]] const anim::Skeleton& skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<anim::Clip>& clips() const noexcept { return clips_; }

private:
    void bind(AnimationPlayerComponent& component);

    anim::Skeleton skeleton_;
    std::vector<anim::Clip> clips_;
    bool ready_ = false;
};

} // namespace whale
