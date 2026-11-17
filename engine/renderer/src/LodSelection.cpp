#include "whale/renderer/LodSelection.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace whale::renderer {

bool LodChain::valid() const {
    if (levels.empty()) {
        return true;
    }
    for (usize index = 1; index < levels.size(); ++index) {
        if (!(levels[index].screen_size < levels[index - 1].screen_size)) {
            return false;
        }
    }
    return true;
}

bool build_lod_chain(std::span<const LodLevel> levels, LodChain& out) {
    out.levels = {};
    if (levels.empty()) {
        return true;
    }
    for (usize index = 1; index < levels.size(); ++index) {
        // Strict: equal sizes would make the pick depend on which entry the loop reached first.
        if (!(levels[index].screen_size < levels[index - 1].screen_size)) {
            return false;
        }
    }
    out.levels = levels;
    return true;
}

f32 projected_screen_size(f32 radius, f32 distance, f32 tan_half_fov, f32 viewport_height) {
    if (!(radius > 0.0f) || !(tan_half_fov > 0.0f) || !(viewport_height > 0.0f)) {
        return 0.0f;
    }
    // A sphere at the camera plane would project to infinity; clamping the distance to its own radius is the
    // same answer clip space gives (the sphere covers the screen) without dividing by zero.
    const f32 safe_distance = std::max(distance, radius);
    return (radius / (safe_distance * tan_half_fov)) * viewport_height;
}

f32 lod_threshold(const LodChain& chain, u32 lod) {
    if (lod == 0u || lod >= chain.levels.size()) {
        return std::numeric_limits<f32>::infinity();
    }
    return chain.levels[lod].screen_size;
}

u32 select_lod(const LodChain& chain, f32 screen_size, u32 previous, f32 hysteresis) {
    if (chain.levels.empty()) {
        return 0u;
    }
    const usize count = chain.levels.size();
    const f32 band = std::clamp(hysteresis, 0.0f, 0.9f);
    const u32 current = std::min(previous, static_cast<u32>(count - 1u));

    // `levels[k].screen_size` is the size below which LOD `k + 1` takes over, so the coarsest LOD that a size
    // asks for is found by walking the chain once. Going down needs the size to be clearly below the edge.
    u32 coarser = 0u;
    for (u32 level = 1; level < count; ++level) {
        if (screen_size <= chain.levels[level - 1u].screen_size * (1.0f - band)) {
            coarser = level;
        }
    }
    if (coarser > current) {
        return coarser;
    }
    // Going back up needs the size to clear the upper edge of the threshold above the current choice, which is
    // what keeps a camera resting on a boundary from swapping every frame.
    u32 choice = current;
    while (choice > 0u && screen_size >= chain.levels[choice - 1u].screen_size * (1.0f + band)) {
        --choice;
    }
    return choice;
}

} // namespace whale::renderer
