#include "whale/facet/Style.h"

namespace whale::facet {
namespace {

VisualStyle make_visual(const Brush& background, const Brush& border, const Color& text,
                        f32 border_width, f32 radius) {
    VisualStyle style;
    style.background = background;
    style.border = border;
    style.text_color = text;
    style.border_width = border_width;
    style.corner_radius = radius;
    return style;
}

} // namespace

WidgetStyle default_widget_style() {
    WidgetStyle style;
    style.normal = make_visual(Brush::none(), Brush::none(), Color::from_hex(0xE4E8F0), 0.0f, 0.0f);
    style.hovered = style.normal;
    style.pressed = style.normal;
    style.disabled = make_visual(Brush::none(), Brush::none(), Color::from_hex(0x7A8290), 0.0f, 0.0f);
    style.focused = style.normal;
    style.text.font = "body";
    style.text.size = 16.0f;
    style.text.color = style.normal.text_color;
    return style;
}

WidgetStyle default_panel_style() {
    WidgetStyle style = default_widget_style();
    style.normal = make_visual(Brush::solid(Color::from_hex(0x1B1E24, 0.94f), 10.0f),
                               Brush::solid(Color::from_hex(0x4B5363, 1.0f), 10.0f),
                               Color::from_hex(0xE8ECF4), 1.0f, 10.0f);
    style.padding = Thickness(18.0f, 16.0f, 18.0f, 16.0f);
    return style;
}

WidgetStyle default_button_style() {
    WidgetStyle style = default_widget_style();
    style.normal = make_visual(Brush::solid(Color::from_hex(0x363C48), 7.0f),
                               Brush::solid(Color::from_hex(0x4A5365, 1.0f), 7.0f),
                               Color::from_hex(0xEDF1F8), 1.0f, 7.0f);
    style.hovered = make_visual(Brush::solid(Color::from_hex(0x465064), 7.0f),
                                Brush::solid(Color::from_hex(0x6D87B0, 1.0f), 7.0f),
                                Color::from_hex(0xFFFFFF), 1.0f, 7.0f);
    style.pressed = make_visual(Brush::solid(Color::from_hex(0x2B3240), 7.0f),
                                Brush::solid(Color::from_hex(0x86A7DA, 1.0f), 7.0f),
                                Color::from_hex(0xFFFFFF), 1.0f, 7.0f);
    style.disabled = make_visual(Brush::solid(Color::from_hex(0x2B2F37), 7.0f),
                                 Brush::solid(Color::from_hex(0x3A404B, 1.0f), 7.0f),
                                 Color::from_hex(0x6E7684), 1.0f, 7.0f);
    style.focused = style.hovered;
    style.focused.border = Brush::solid(Color::from_hex(0x8FC2FF, 1.0f), 7.0f);
    style.focused.border_width = 2.0f;
    style.padding = Thickness(14.0f, 9.0f, 14.0f, 9.0f);
    style.text.align = TextAlign::Center;
    style.text.vertical_align = TextVerticalAlign::Center;
    return style;
}

WidgetStyle default_text_style() {
    WidgetStyle style = default_widget_style();
    style.text.color = Color::from_hex(0xE8ECF4);
    style.text.vertical_align = TextVerticalAlign::Center;
    return style;
}

WidgetStyle default_slider_style() {
    WidgetStyle style = default_widget_style();
    style.normal = make_visual(Brush::solid(Color::from_hex(0x2A303A), 4.0f),
                               Brush::solid(Color::from_hex(0x44506A, 1.0f), 4.0f),
                               Color::from_hex(0xE8ECF4), 1.0f, 4.0f);
    style.hovered = style.normal;
    style.hovered.border = Brush::solid(Color::from_hex(0x6D87B0, 1.0f), 4.0f);
    style.pressed = style.hovered;
    style.disabled = make_visual(Brush::solid(Color::from_hex(0x24282F), 4.0f),
                                 Brush::solid(Color::from_hex(0x353B45, 1.0f), 4.0f),
                                 Color::from_hex(0x6E7684), 1.0f, 4.0f);
    style.focused = style.hovered;
    style.padding = Thickness(6.0f, 4.0f, 6.0f, 4.0f);
    return style;
}

} // namespace whale::facet
