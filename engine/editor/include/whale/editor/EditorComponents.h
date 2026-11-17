#pragma once

#include "whale/math/Vec.h"

namespace whale {

// Editor-authored shading data. It is deliberately graphics-independent so the
// reflection registry and tests can live outside the graphics build; the viewport
// renderer turns it into renderer::MaterialUniforms.
struct EditorMaterialComponent {
    Vec4 base_color{0.82f, 0.84f, 0.88f, 1.0f};
    f32 metallic = 0.0f;
    f32 roughness = 0.45f;
    f32 emissive_strength = 0.0f;
    u32 flags = 0;
};

} // namespace whale
