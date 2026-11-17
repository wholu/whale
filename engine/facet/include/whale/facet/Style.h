#pragma once

#include "whale/facet/Brush.h"
#include "whale/facet/Types.h"

#include <string>

namespace whale::facet {

// Text style is intentionally data, not a pointer to a renderer object. The
// host maps `font` to a rasterized face (the demo maps "body", "title", and
// "mono" onto ImGui font atlases; tests map them to a deterministic measurer).
struct TextStyle {
    std::string font = "body";
    f32 size = 16.0f;
    Color color{0.90f, 0.92f, 0.96f, 1.0f};
    TextAlign align = TextAlign::Left;
    TextVerticalAlign vertical_align = TextVerticalAlign::Center;
    bool wrap = false;
    f32 line_spacing = 1.15f;
    f32 letter_spacing = 0.0f;
    bool shadow = false;
    Color shadow_color{0.0f, 0.0f, 0.0f, 0.55f};
    Vec2 shadow_offset{1.0f, 1.0f};
};

// One state of a widget's visual. Background, border, and text color are
// independent so hover/pressed/disabled changes never touch layout.
struct VisualStyle {
    Brush background{};
    Brush border{};
    Color text_color{0.90f, 0.92f, 0.96f, 1.0f};
    f32 border_width = 0.0f;
    f32 corner_radius = 0.0f;
    Color overlay{0.0f, 0.0f, 0.0f, 0.0f};
};

struct WidgetStyle {
    VisualStyle normal{};
    VisualStyle hovered{};
    VisualStyle pressed{};
    VisualStyle disabled{};
    VisualStyle focused{};
    TextStyle text{};
    Thickness padding{};
    // Extra content inset while pressed (visual only; layout is unchanged).
    Thickness pressed_padding{};
    f32 opacity = 1.0f;
};

// Shared defaults used by documents and by hand-built test trees.
[[nodiscard]] WidgetStyle default_widget_style();
[[nodiscard]] WidgetStyle default_panel_style();
[[nodiscard]] WidgetStyle default_button_style();
[[nodiscard]] WidgetStyle default_text_style();
[[nodiscard]] WidgetStyle default_slider_style();

} // namespace whale::facet
