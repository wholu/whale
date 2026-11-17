#include "whale/renderer/RenderScale.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

u32 scaled_and_clamped(u32 value, f32 scale) {
    const f64 scaled = static_cast<f64>(value) * static_cast<f64>(scale);
    const u32 rounded = static_cast<u32>(std::max(1L, std::lround(scaled)));
    return std::max(1u, rounded);
}

} // namespace

Extent2D render_extent(u32 output_width, u32 output_height, f32 render_scale) {
    if (output_width == 0 || output_height == 0) {
        return Extent2D{1, 1};
    }
    const f32 scale = std::clamp(render_scale, kMinRenderScale, kMaxRenderScale);
    if (scale >= 0.9999f) {
        return Extent2D{output_width, output_height};
    }
    return Extent2D{scaled_and_clamped(output_width, scale),
                    scaled_and_clamped(output_height, scale)};
}

} // namespace whale::renderer
