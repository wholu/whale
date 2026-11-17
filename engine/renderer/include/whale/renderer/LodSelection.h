#pragma once

// Screen-size LOD selection, the way a modern engine does it: a mesh carries a chain of LODs, each with the
// projected screen size below which it becomes the right choice, and the renderer picks one per primitive per
// frame. Whale's cooked meshes already carry `CookedMeshLod::screen_size`; nothing used it.
//
// Three properties matter and each is tested:
//   * **Hysteresis.** A primitive whose projected size sits exactly on a threshold would otherwise swap LOD
//     every frame as the camera drifts, and the swap is visible as a pop even when both LODs are correct. A
//     swap up needs `size > threshold * (1 + hysteresis)` and a swap down `size < threshold * (1 - hysteresis)`,
//     so the boundary becomes a band and the choice is stable inside it.
//   * **Monotonicity.** Sizes must be strictly descending along the chain: a chain that goes back up describes
//     a mesh whose coarser LOD is bigger, which is a cook bug and is rejected rather than silently sorted.
//   * **The previous choice is an input, not state.** The selector owns nothing, so a test can walk a camera
//     path through it without a renderer, and a primitive that was not drawn last frame simply passes the
//     choice it would have had.

#include "whale/core/Config.h"

#include <span>
#include <vector>

namespace whale::renderer {

// One entry of a LOD chain. `screen_size` is the projected size (see `projected_screen_size`, in the same
// units) at or below which this LOD is used. The last entry is the coarsest and its size is ignored: it is
// what remains when everything else is smaller than the camera can resolve.
struct LodLevel {
    f32 screen_size = 1.0f;
    u32 index = 0;
};

// A chain as the cooker produced it: descending sizes, LOD 0 first (the full-detail mesh).
struct LodChain {
    std::span<const LodLevel> levels;

    // True when the chain is usable: non-empty and strictly descending. An empty chain is *valid* for a mesh
    // with one LOD, which is why selection answers 0 rather than failing.
    [[nodiscard]] bool valid() const;
};

// Validates and stores a chain. Returns false (and leaves the chain empty) when the sizes are not strictly
// descending, because that chain would make selection order-dependent.
[[nodiscard]] bool build_lod_chain(std::span<const LodLevel> levels, LodChain& out);

// Projected size of a bounding sphere, in the units the chain uses. `tan_half_fov` is the tangent of half the
// vertical field of view and `viewport_height` the vertical resolution; the result is the sphere's diameter in
// pixels, so a chain authored against pixels needs no per-scene scaling.
[[nodiscard]] f32 projected_screen_size(f32 radius, f32 distance, f32 tan_half_fov, f32 viewport_height);

// Picks a LOD. `previous` is the LOD drawn last frame (pass it even when that frame did not draw this mesh).
// `hysteresis` is a fraction of the threshold, 0 meaning "swap exactly at the boundary".
[[nodiscard]] u32 select_lod(const LodChain& chain, f32 screen_size, u32 previous, f32 hysteresis = 0.1f);

// The size below which LOD `lod` is chosen, or +infinity for 0 (nothing is too small for full detail).
[[nodiscard]] f32 lod_threshold(const LodChain& chain, u32 lod);

} // namespace whale::renderer
