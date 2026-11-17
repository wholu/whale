#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/physics/FractureAsset.h"

#include <string>

namespace whale::physics {

// Deterministic procedural fracture for box-shaped props.
//
// Both patterns use a splitmix64 stream keyed only by `seed`, so a seed plus a
// parameter set always produces the same chunk list, ids, masses, and canonical
// asset hash. No wall clock, thread id, or container iteration order enters the
// result.
enum class FracturePattern : u8 {
    Slab = 0,    // recursive axis-aligned box splits
    Voronoi = 1, // convex cells clipped from the box by bisector planes
};

// Bounded so a single prop cannot flood the debris budget. Slab supports the
// full asset chunk cap; Voronoi caps lower because cell construction is
// O(cells^4) in the plane-triple intersection (documented in the depth page).
inline constexpr u32 kMaxVoronoiChunks = 32;

struct FractureGenerationParams {
    // Source box half extents in the intact body's local space.
    Vec3 half_extents{0.5f, 0.5f, 0.5f};

    // Controls site placement and split planes. 0 is a valid seed.
    u32 seed = 1;
    // Upper bound on the total chunk count. Clamped to 1..kMaxFractureChunks
    // (and to kMaxVoronoiChunks for FracturePattern::Voronoi).
    u32 chunk_budget = 8;
    // Density in kg/m^3. Mass is volume * density.
    f32 density = 1000.0f;
    // Damage capacity of the intact body.
    f32 break_threshold = 100.0f;
    // 0 = flat asset. N > 0 adds child levels: each node is split into up to N
    // child chunks whose masses sum to the parent mass. The runtime spawns roots
    // first and replaces a live chunk with its children on a damage event.
    u32 hierarchy_children = 0;
    // Number of child levels generated below the roots when hierarchy_children
    // is non-zero. 1 preserves the original single-level hierarchy. Clamped to
    // 1..kMaxFractureDepth, then reduced so the requested family
    // (1 + N + N^2 + ...) fits the chunk budget.
    u32 hierarchy_levels = 1;

    FracturePattern pattern = FracturePattern::Slab;
};

struct FractureGenerationResult {
    FractureAsset asset;
    bool ok = false;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

// Generate a pre-fractured asset. Fails (ok == false) for non-finite or
// non-positive extents/density, or an invalid break threshold. The output is
// always bounded by the effective chunk budget.
[[nodiscard]] FractureGenerationResult generate_fracture(const FractureGenerationParams& params);

[[nodiscard]] const char* fracture_pattern_name(FracturePattern pattern) noexcept;

} // namespace whale::physics
