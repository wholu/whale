#pragma once

#include "whale/animation/Player.h"
#include "whale/core/Config.h"

namespace whale {

// Renderer-facing binding for a skinned mesh. The mesh/material are asset or
// renderer handles supplied by the game layer; scene never dereferences them.
struct SkeletonComponent {
    u32 mesh = 0;
    u32 material = 0;
    u16 skeleton_index = 0;
};

// Per-entity animation state. The player owns the two-pose blend and the
// cross-fade clocks; AnimationSystem binds it to the scene's clip library on the
// first update. Root motion is opt-in and is delivered as a delta, not by
// rewriting the character transform after physics.
struct AnimationPlayerComponent {
    u16 skeleton_index = 0;
    u16 clip_index = 0;
    f32 speed = 1.0f;
    bool loop = true;
    bool paused = false;
    bool root_motion = false;
    bool root_pinned = false;

    // Runtime state, reset when the component is created.
    anim::Player player;
    bool bound = false;
};

} // namespace whale
