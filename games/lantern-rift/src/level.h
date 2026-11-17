#pragma once

// The rift, as data.
//
// A level is a list of solids and a list of lanterns, generated from a seed. Keeping it data (and a pure
// function of the seed) means the same rift is drawn by the renderer and walked by the player, and a test can
// check that every lantern is reachable without a GPU.

#include "whale/core/Config.h"
#include "whale/math/Aabb.h"
#include "whale/math/Vec.h"

#include <vector>

namespace lantern_rift {

using whale::AABB;
using whale::f32;
using whale::u32;
using whale::Vec3;

struct Solid {
    AABB bounds{};
    // Which procedural material the renderer should use: 0 ruin stone, 1 dry ground, 2 metal.
    u32 material = 0;
    // Ruin walls break the sight line and cast; lumps of rubble only cast.
    bool occluder = true;
};

struct Lantern {
    Vec3 position{};
    f32 radius = 0.9f;
    bool taken = false;
};

struct Gate {
    Vec3 position{};
    f32 half_width = 2.2f;
    f32 half_height = 3.0f;
    bool open = false;
};

struct Level {
    // Kept because the floor jitter is a function of the seed: without it the renderer's floor mesh and the
    // player's ground query would answer differently for the same level.
    u32 seed = 0;
    std::vector<Solid> solids;
    std::vector<Lantern> lanterns;
    Gate gate;
    Vec3 spawn{0.0f, 0.0f, 0.0f};
    f32 ground_y = 0.0f;
    // How many lanterns must be lit before the gate opens. Every lantern is a light source, so this is also a
    // ceiling on how many lights the scene can be asked to carry.
    u32 lanterns_needed = 0;
};

// Deterministic: the same seed gives the same rift, which is what makes a capture comparable between runs.
[[nodiscard]] Level build_level(u32 seed, u32 lantern_count = 7u);

// The floor height at a point. Flat in this level, but it is a function rather than a constant so the player
// step and the level stay one source of truth when the rift gains a slope.
[[nodiscard]] f32 ground_height(const Level& level, const Vec3& point);

// True when the point is inside any solid. Used to keep lanterns and the spawn out of walls.
[[nodiscard]] bool inside_solid(const Level& level, const Vec3& point, f32 margin = 0.4f);

} // namespace lantern_rift
