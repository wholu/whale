#pragma once

#include "whale/core/Config.h"

namespace whale::game {

class GameWorld;

// A single number that changes when the simulation changes, and only then.
//
// A replay is verified by re-running the same intents and comparing hashes, so
// the hash has to be exactly as strict as the simulation: it is computed over the
// *raw bits* of every simulated float, not over rounded or quantized values. Two
// ticks that differ in the last mantissa bit - which is what a changed integration
// order or a different compiler flag produces - hash differently, and that is the
// point. A tolerance would let a divergence through until it was large enough to
// be visible, which is precisely when it is too late to find the cause.
//
// What is included: the fixed-tick clock, the player (transform, velocity,
// heading, speed, and the ground/moving/running flags), the NPC, the world stats
// that gameplay reads, the vehicle when one exists, and the transform of every
// instance marked `dynamic`. What is *not* included: render-facing interpolation
// history (it is sampled, never simulated), bounds and palettes (derived), and
// any wall-clock value, so a hash is stable across machines and frame rates.
[[nodiscard]] u64 hash_world_state(const GameWorld& world);

// Same hash, continued into an existing one. `hash_world_state` is
// `hash_world_state_into(world, kWorldStateHashSeed)`.
inline constexpr u64 kWorldStateHashSeed = 0xCBF29CE484222325ull; // FNV-1a 64
[[nodiscard]] u64 hash_world_state_into(const GameWorld& world, u64 seed);

} // namespace whale::game
