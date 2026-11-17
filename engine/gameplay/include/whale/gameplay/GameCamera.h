#pragma once

// Camera math for the player, kept apart from the renderer's camera so a test can check it.
//
// The player owns yaw and pitch; the camera is derived. That split matters because a demo game gets its
// camera wrong in the one way units cannot fix: the eye sits at the feet, the player looks through the floor,
// or `forward` and `right` are not perpendicular and the movement drifts. All three are cheap to test here and
// expensive to notice in a capture.

#include "whale/core/Config.h"
#include "whale/gameplay/GameSession.h"
#include "whale/math/Vec.h"

namespace whale::gameplay {

struct CameraBasis {
    Vec3 eye{};
    Vec3 forward{};  // unit, includes pitch
    Vec3 right{};    // unit, horizontal
    Vec3 flat_forward{}; // unit, horizontal: what the player walks along
};

// `interpolate` is the fraction of a frame the eye is lifted by; a demo that renders the camera at exactly the
// player's y each frame jitters on stairs less than one whose eye is smoothed, but this game has a flat floor and
// keeps it simple on purpose.
[[nodiscard]] CameraBasis camera_for(const PlayerState& player, const PlayerConfig& config = {});

// Mouse look: `delta_yaw` in radians, `delta_pitch` in radians, both already scaled by sensitivity and dt or by
// pixels - the camera does not care, it clamps what it is given.
void apply_look(PlayerState& player, f32 delta_yaw, f32 delta_pitch, const PlayerConfig& config = {});

} // namespace whale::gameplay
