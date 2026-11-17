#pragma once

#include "whale/core/Config.h"

namespace whale::renderer {

struct Extent2D {
    u32 width = 0;
    u32 height = 0;

    friend constexpr bool operator==(const Extent2D& a, const Extent2D& b) {
        return a.width == b.width && a.height == b.height;
    }
    friend constexpr bool operator!=(const Extent2D& a, const Extent2D& b) { return !(a == b); }
};

inline constexpr f32 kMinRenderScale = 0.25f;
inline constexpr f32 kMaxRenderScale = 1.0f;

// Internal extent for a scene rendered at `render_scale` (internal = output / upscale factor).
// A scale of 1.0 returns the output extent exactly, so the default path is untouched. The
// result is at least 1x1 and rounds to the nearest texel; the small aspect difference from
// rounding is why callers must use this extent for the projection aspect too.
[[nodiscard]] Extent2D render_extent(u32 output_width, u32 output_height, f32 render_scale);

} // namespace whale::renderer
