#include "level.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace lantern_rift {

namespace {

constexpr f32 kRiftHalfLength = 34.0f;
constexpr f32 kRiftHalfWidth = 7.0f;

f32 hash_2d(f32 x, f32 z, u32 seed) {
    // Deterministic without a noise library: the floor of a level must be reproducible from its seed on any
    // machine, because the mesh and the player's ground query both come from this function.
    f32 value = std::sin(x * 127.1f + z * 311.7f + static_cast<f32>(seed) * 0.0173f) * 43758.5453f;
    return value - std::floor(value);
}

f32 value_noise(f32 x, f32 z, u32 seed) {
    const f32 ix = std::floor(x);
    const f32 iz = std::floor(z);
    const f32 fx = x - ix;
    const f32 fz = z - iz;
    // Smoothstep interpolation: linear interpolation leaves the ridges of a value-noise field visible as creases.
    const f32 sx = fx * fx * (3.0f - 2.0f * fx);
    const f32 sz = fz * fz * (3.0f - 2.0f * fz);
    const f32 a = hash_2d(ix, iz, seed);
    const f32 b = hash_2d(ix + 1.0f, iz, seed);
    const f32 c = hash_2d(ix, iz + 1.0f, seed);
    const f32 d = hash_2d(ix + 1.0f, iz + 1.0f, seed);
    const f32 top = a + (b - a) * sx;
    const f32 bottom = c + (d - c) * sx;
    return top + (bottom - top) * sz;
}

f32 ground_jitter(u32 seed, f32 x, f32 z) {
    // Three octaves at decreasing amplitude: broad undulation, rubble mounds, and a fine grain that keeps the floor
    // from reading as a smooth sheet at walking distance. Amplitudes are small on purpose - the rift is walkable,
    // so the terrain suggests shape rather than blocking movement.
    f32 height = 0.0f;
    f32 amplitude = 0.95f;
    f32 frequency = 0.11f;
    for (int octave = 0; octave < 4; ++octave) {
        height += (value_noise(x * frequency, z * frequency, seed + static_cast<u32>(octave) * 97u) -
                   0.5f) * 2.0f * amplitude;
        amplitude *= 0.42f;
        frequency *= 2.7f;
    }
    // A shallow trough along the rift axis: walkers have already flattened the middle.
    const f32 centre = 1.0f - std::min(std::abs(x) / kRiftHalfWidth, 1.0f);
    height -= centre * centre * 0.18f;
    return height;
}

} // namespace

Level build_level(u32 seed, u32 lantern_count) {
    Level level;
    level.seed = seed;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<f32> unit(0.0f, 1.0f);

    // The walls: two long ruin rows with gaps, so the rift has places to hide a lantern behind.
    for (f32 z = -kRiftHalfLength; z < kRiftHalfLength; z += 6.0f) {
        for (f32 side = -1.0f; side <= 1.0f; side += 2.0f) {
            if (unit(rng) < 0.22f) {
                continue; // a broken stretch: the player can see through, and light leaks through it
            }
            const f32 height = 2.2f + unit(rng) * 2.8f;
            Solid wall;
            wall.bounds = AABB{{side * (kRiftHalfWidth + 0.6f) - 0.9f, 0.0f, z - 1.4f},
                               {side * (kRiftHalfWidth + 0.6f) + 0.9f, height, z + 1.4f}};
            wall.material = 0;
            level.solids.push_back(wall);
        }
    }

    // Rubble: never taller than the player's step, never inside the walking line.
    for (u32 index = 0; index < 26u; ++index) {
        const f32 x = (unit(rng) * 2.0f - 1.0f) * (kRiftHalfWidth - 1.5f);
        const f32 z = (unit(rng) * 2.0f - 1.0f) * kRiftHalfLength;
        if (std::abs(x) < 2.0f && z > -6.0f) {
            continue; // keep the spawn corridor clear
        }
        const f32 size = 0.25f + unit(rng) * 0.35f;
        Solid rubble;
        rubble.bounds = AABB{{x - size, 0.0f, z - size}, {x + size, size, z + size}};
        rubble.material = 1;
        level.solids.push_back(rubble);
    }

    // Lanterns walk up the rift in a rough line with lateral offsets, so the run is a path rather than a sweep.
    for (u32 index = 0; index < lantern_count; ++index) {
        const f32 t = static_cast<f32>(index + 1u) / static_cast<f32>(lantern_count + 1u);
        Lantern lantern;
        lantern.position.x = (unit(rng) * 2.0f - 1.0f) * 4.2f;
        lantern.position.z = -kRiftHalfLength + t * 2.0f * kRiftHalfLength * 0.86f;
        lantern.position.y = 0.9f + ground_jitter(seed, lantern.position.x, lantern.position.z);
        level.lanterns.push_back(lantern);
    }
    level.lanterns_needed = lantern_count;

    level.gate.position = {0.0f, 0.0f, kRiftHalfLength - 4.0f};
    // The near end, facing the rift: yaw 0 looks down -Z, so the spawn has to be at +Z or the first thing the
    // player sees is the inside of the far wall.
    level.spawn = {0.0f, 0.0f, kRiftHalfLength - 5.0f};
    level.ground_y = 0.0f;
    return level;
}

f32 ground_height(const Level& level, const Vec3& point) {
    // The jitter is a property of the level's seed, so the same seed answers the same height here and in the
    // renderer's floor mesh.
    return ground_jitter(level.seed, point.x, point.z);
}

bool inside_solid(const Level& level, const Vec3& point, f32 margin) {
    for (const Solid& solid : level.solids) {
        if (point.x >= solid.bounds.min.x - margin && point.x <= solid.bounds.max.x + margin &&
            point.y >= solid.bounds.min.y - margin && point.y <= solid.bounds.max.y + margin &&
            point.z >= solid.bounds.min.z - margin && point.z <= solid.bounds.max.z + margin) {
            return true;
        }
    }
    return false;
}

} // namespace lantern_rift
