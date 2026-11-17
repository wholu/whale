#pragma once

#include "whale/facet/Types.h"

#include <cstdint>

namespace whale::facet {

// A UI brush is a small, serializable description of a fill. `texture` is an
// opaque backend handle supplied by the host (ImGui painter, editor preview, or
// a test recorder). A zero handle selects the untextured fallback.
enum class BrushKind : u8 {
    None,
    Solid,
    Texture,
    NineSlice,
};

struct Brush {
    BrushKind kind = BrushKind::None;
    Color color{1.0f, 1.0f, 1.0f, 1.0f};
    u64 texture = 0;
    Vec2 texture_size{0.0f, 0.0f};
    // Nine-slice corner sizes in logical units.
    Thickness slice{};
    // Normalized source region.
    Rect uv{0.0f, 0.0f, 1.0f, 1.0f};
    f32 corner_radius = 0.0f;
    bool tile = false;

    [[nodiscard]] static Brush none() { return {}; }

    [[nodiscard]] static Brush solid(const Color& value, f32 radius = 0.0f) {
        Brush brush;
        brush.kind = BrushKind::Solid;
        brush.color = value;
        brush.corner_radius = radius;
        return brush;
    }

    [[nodiscard]] static Brush textured(u64 handle, Vec2 source_size, const Color& tint = Color{}) {
        Brush brush;
        brush.kind = BrushKind::Texture;
        brush.texture = handle;
        brush.texture_size = source_size;
        brush.color = tint;
        return brush;
    }

    [[nodiscard]] static Brush nine_slice(u64 handle, Vec2 source_size, const Thickness& corners,
                                          const Color& tint = Color{}) {
        Brush brush;
        brush.kind = BrushKind::NineSlice;
        brush.texture = handle;
        brush.texture_size = source_size;
        brush.slice = corners;
        brush.color = tint;
        return brush;
    }

    [[nodiscard]] constexpr bool visible() const {
        return kind != BrushKind::None && color.a > 0.0f;
    }
};

} // namespace whale::facet
