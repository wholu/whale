#pragma once

#include "whale/core/Config.h"

namespace whale::ui {

// Applies the single dark editor theme. `dpi_scale` rescales the theme from a saved
// base style once per change; ScaleAllSizes is not idempotent, so never call it twice
// with cumulative values.
void apply_editor_theme(f32 dpi_scale);

} // namespace whale::ui
