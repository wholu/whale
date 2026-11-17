#include "whale/facet/Controls.h"

#include "whale/facet/UiRoot.h"

#include <algorithm>
#include <cmath>

namespace whale::facet {

TextBlock::TextBlock(std::string text, std::string name)
    : Widget(std::move(name)), text_(std::move(text)) {
    if (name_.empty()) {
        name_ = "TextBlock";
    }
    set_style(default_text_style());
}

void TextBlock::set_text(std::string value) {
    if (text_ == value) {
        return;
    }
    text_ = std::move(value);
    invalidate(Invalidation::Layout);
}

void TextBlock::set_wrap_width(f32 value) {
    if (wrap_width_ == value) {
        return;
    }
    wrap_width_ = value;
    invalidate(Invalidation::Layout);
}

Vec2 TextBlock::measure_self(const LayoutContext& context) {
    const f32 wrap_width =
        wrap_width_ > 0.0f ? wrap_width_
                           : (style_.text.wrap ? std::max(0.0f, context.viewport.x - style_.padding.horizontal())
                                              : 0.0f);
    if (wrap_width > 0.0f) {
        const WrappedText wrapped =
            context.wrap(style_.text.font, style_.text.size, text_, wrap_width, style_.text.line_spacing);
        lines_ = wrapped.lines;
        line_height_ = context.line_height(style_.text.font, style_.text.size) *
                       std::max(0.1f, style_.text.line_spacing);
        return wrapped.size;
    }
    lines_.clear();
    line_height_ = context.line_height(style_.text.font, style_.text.size) *
                   std::max(0.1f, style_.text.line_spacing);
    return context.measure_text(style_.text.font, style_.text.size, text_);
}

void TextBlock::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    (void)visual;
    if (text_.empty()) {
        return;
    }
    const Rect area = content_rect();
    const f32 line_height = line_height_ > 0.0f
                                ? line_height_
                                : (style_.text.size * 1.25f * std::max(0.1f, style_.text.line_spacing));
    const std::vector<std::string> fallback{text_};
    const std::vector<std::string>& lines = lines_.empty() ? fallback : lines_;
    const f32 total_height = line_height * static_cast<f32>(lines.size());
    f32 y = area.y;
    if (style_.text.vertical_align == TextVerticalAlign::Center) {
        y = area.y + (area.height - total_height) * 0.5f;
    } else if (style_.text.vertical_align == TextVerticalAlign::Bottom) {
        y = area.bottom() - total_height;
    }
    const Color color = style_.text.color * tint_;
    for (const std::string& line : lines) {
        Rect line_rect{area.x, y, area.width, line_height};
        if (wrapped_whitespace_gate()) {
            // The paint path has no injected measurer (LayoutContext lives in
            // measure only), so use the deterministic fallback for widths.
            const std::string_view line_view(line);
            MonospaceTextMeasurer measurer;
            const f32 measured_width =
                measurer.measure(style_.text.font, style_.text.size, line_view).size.x;
            usize tail = line_view.size();
            while (tail > 0) {
                const unsigned char character = static_cast<unsigned char>(line_view[tail - 1]);
                if (character == ' ' || character == '\t' || character == '\n' ||
                    character == '\r' || character == '\v' || character == '\f') {
                    --tail;
                } else {
                    break;
                }
            }
            const f32 trailing_width =
                measurer.measure(style_.text.font, style_.text.size, line_view.substr(tail)).size.x;
            const WrappedLineMetrics metrics =
                wrapped_line_metrics(line_view, measured_width, trailing_width);
            if (metrics.side != WrappedWhitespaceSide::None) {
                ++wrapped_whitespace_counters().trailing_spaces_detected;
                if (!metrics.last_logical_ltr) {
                    ++wrapped_whitespace_counters().rtl_last_logical;
                }
            }
            // R4: this one per-line rect feeds both the shadow and the glyph
            // run. FacetPainter right-aligns by the FULL measured text width,
            // so omitting trailing whitespace shifts the rect right by that
            // width and the visible edge lands on the original line edge.
            if (style_.text.align == TextAlign::Right &&
                !wrapped_whitespace_uses_full_width(style_.text.align, metrics.side)) {
                const f32 shift = std::max(0.0f, measured_width - metrics.visible_width);
                if (shift > 0.0f) {
                    line_rect.x += shift;
                    ++wrapped_whitespace_counters().wrapped_lines_adjusted;
                }
            }
        }
        if (style_.text.shadow) {
            list.add_text(line_rect.translated(style_.text.shadow_offset), line, style_.text.font,
                          style_.text.size, style_.text.shadow_color * tint_, style_.text.align,
                          TextVerticalAlign::Center, opacity);
        }
        list.add_text(line_rect, line, style_.text.font, style_.text.size, color,
                      style_.text.align, TextVerticalAlign::Center, opacity);
        y += line_height;
    }
}

void TextBlock::set_bound_text(const std::string& value) {
    set_text(value);
}

Button::Button(std::string label, std::string name)
    : Widget(std::move(name)), label_(std::move(label)) {
    if (name_.empty()) {
        name_ = "Button";
    }
    set_style(default_button_style());
    set_focusable(true);
    set_interactive(true);
}

void Button::set_label(std::string value) {
    if (label_ == value) {
        return;
    }
    label_ = std::move(value);
    invalidate(Invalidation::Layout);
}

Vec2 Button::measure_self(const LayoutContext& context) {
    if (child_count() > 0 && child_at(0) != nullptr) {
        Widget* content = child_at(0);
        content->measure(context);
        return content->desired_size();
    }
    if (label_.empty()) {
        return {0.0f, style_.text.size * 1.25f};
    }
    return context.measure_text(style_.text.font, style_.text.size, label_);
}

void Button::arrange_children() {
    if (child_count() == 0 || child_at(0) == nullptr) {
        return;
    }
    Rect area = content_rect();
    const Slot& slot = slot_at(0);
    area = area.inset(slot.padding);
    child_at(0)->arrange(area);
}

void Button::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    if (label_.empty() || child_count() > 0) {
        return;
    }
    const Rect area = content_rect();
    const f32 pressed_shift = pressed_ ? 1.0f : 0.0f;
    const Rect text_area = area.translated({0.0f, pressed_shift});
    const Color color = (visual.text_color.a > 0.0f ? visual.text_color : style_.text.color) * tint_;
    if (style_.text.shadow) {
        list.add_text(text_area.translated(style_.text.shadow_offset), label_, style_.text.font,
                      style_.text.size, style_.text.shadow_color * tint_, style_.text.align,
                      style_.text.vertical_align, opacity);
    }
    list.add_text(text_area, label_, style_.text.font, style_.text.size, color, style_.text.align,
                  style_.text.vertical_align, opacity);
}

void Button::set_bound_text(const std::string& value) {
    set_label(value);
}

bool Button::on_pointer_down(const PointerEvent& event) {
    if (!enabled_ || (event.button != PointerButton::Left && event.button != PointerButton::Touch)) {
        return false;
    }
    set_pressed(true);
    return true;
}

bool Button::on_pointer_up(const PointerEvent& event) {
    if (!pressed_) {
        return false;
    }
    const bool inside = geometry_.contains(event.position);
    set_pressed(false);
    if (inside && enabled_) {
        (void)accept();
    }
    return true;
}

bool Button::on_key_down(const KeyEvent& event) {
    if (event.key == input::Key::Enter || event.key == input::Key::Space) {
        return accept();
    }
    return false;
}

bool Button::accept() {
    if (!enabled_ || !paints(visibility_)) {
        return false;
    }
    if (!action_.empty() && root() != nullptr) {
        root()->trigger_action(action_);
    }
    if (on_click_) {
        on_click_();
    }
    return true;
}

Image::Image(Brush brush, std::string name) : Widget(std::move(name)), brush_(std::move(brush)) {
    if (name_.empty()) {
        name_ = "Image";
    }
    set_style(default_widget_style());
}

void Image::set_brush(Brush brush) {
    brush_ = std::move(brush);
    invalidate(Invalidation::Layout);
}

Vec2 Image::measure_self(const LayoutContext& context) {
    (void)context;
    if (brush_.texture_size.x > 0.0f && brush_.texture_size.y > 0.0f && preferred_size_.x <= 0.0f &&
        preferred_size_.y <= 0.0f) {
        return brush_.texture_size;
    }
    return preferred_size_;
}

void Image::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    (void)visual;
    const Rect area = content_rect();
    Rect target = area;
    const Vec2 source = brush_.texture_size;
    if (fit_ != ImageFit::Stretch && source.x > 0.0f && source.y > 0.0f) {
        const f32 scale_x = area.width / source.x;
        const f32 scale_y = area.height / source.y;
        f32 scale = fit_ == ImageFit::Contain ? std::min(scale_x, scale_y)
                                              : std::max(scale_x, scale_y);
        scale = std::max(0.0f, scale);
        const f32 width = source.x * scale;
        const f32 height = source.y * scale;
        target = {area.x + (area.width - width) * 0.5f, area.y + (area.height - height) * 0.5f,
                  width, height};
    }
    Brush brush = brush_;
    brush.color = brush.color * tint_;
    list.add_brush(target, brush, opacity, rotation_);
}

Slider::Slider(std::string name) : Widget(std::move(name)) {
    if (name_.empty()) {
        name_ = "Slider";
    }
    set_style(default_slider_style());
    set_focusable(true);
    set_interactive(true);
}

void Slider::set_range(f32 minimum, f32 maximum) {
    minimum_ = minimum;
    maximum_ = std::max(minimum, maximum);
    set_value(value_);
}

f32 Slider::normalized_value() const {
    const f32 span = maximum_ - minimum_;
    return span > 0.0f ? std::clamp((value_ - minimum_) / span, 0.0f, 1.0f) : 0.0f;
}

void Slider::set_value(f32 value) {
    const f32 clamped = std::clamp(value, minimum_, maximum_);
    if (value_ == clamped) {
        return;
    }
    value_ = clamped;
    invalidate(Invalidation::Paint);
}

void Slider::commit_value(f32 value) {
    f32 target = std::clamp(value, minimum_, maximum_);
    if (step_ > 0.0f) {
        target = minimum_ + std::round((target - minimum_) / step_) * step_;
        target = std::clamp(target, minimum_, maximum_);
    }
    const f32 old = value_;
    set_value(target);
    if (value_ != old && on_value_changed_) {
        on_value_changed_(value_);
    }
}

Vec2 Slider::measure_self(const LayoutContext& context) {
    (void)context;
    return preferred_size_;
}

void Slider::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    (void)visual;
    const Rect area = content_rect();
    const f32 fraction = normalized_value();
    if (orientation_ == Axis::Horizontal) {
        const f32 thickness = 4.0f;
        const f32 y = area.y + area.height * 0.5f - thickness * 0.5f;
        const f32 handle_radius = std::max(4.0f, std::min(7.0f, area.height * 0.32f));
        const Rect track{area.x + handle_radius, y, std::max(0.0f, area.width - handle_radius * 2.0f),
                         thickness};
        list.add_solid(track, track_color_ * tint_, thickness * 0.5f, opacity);
        Rect fill = track;
        fill.width = track.width * fraction;
        list.add_solid(fill, fill_color_ * tint_, thickness * 0.5f, opacity);
        const f32 handle_x = track.x + track.width * fraction;
        const Vec2 handle_center{handle_x, area.y + area.height * 0.5f};
        list.add_solid({handle_center.x - handle_radius, handle_center.y - handle_radius,
                        handle_radius * 2.0f, handle_radius * 2.0f},
                       handle_color_ * tint_, handle_radius, opacity);
    } else {
        const f32 thickness = 4.0f;
        const f32 x = area.x + area.width * 0.5f - thickness * 0.5f;
        const f32 handle_radius = std::max(4.0f, std::min(7.0f, area.width * 0.32f));
        const Rect track{x, area.y + handle_radius, thickness,
                         std::max(0.0f, area.height - handle_radius * 2.0f)};
        list.add_solid(track, track_color_ * tint_, thickness * 0.5f, opacity);
        Rect fill = track;
        fill.height = track.height * fraction;
        fill.y = track.bottom() - fill.height;
        list.add_solid(fill, fill_color_ * tint_, thickness * 0.5f, opacity);
        const f32 handle_y = track.bottom() - track.height * fraction;
        const Vec2 handle_center{area.x + area.width * 0.5f, handle_y};
        list.add_solid({handle_center.x - handle_radius, handle_center.y - handle_radius,
                        handle_radius * 2.0f, handle_radius * 2.0f},
                       handle_color_ * tint_, handle_radius, opacity);
    }
}

void Slider::set_bound_value(f32 value) {
    set_value(value);
}

f32 Slider::bound_value() const {
    return value_;
}

bool Slider::on_pointer_down(const PointerEvent& event) {
    if (!enabled_ || (event.button != PointerButton::Left && event.button != PointerButton::Touch) ||
        !geometry_.contains(event.position)) {
        return false;
    }
    dragging_ = true;
    set_pressed(true);
    const Rect area = content_rect();
    if (orientation_ == Axis::Horizontal) {
        const f32 fraction = area.width > 0.0f ? (event.position.x - area.x) / area.width : 0.0f;
        commit_value(minimum_ + (maximum_ - minimum_) * std::clamp(fraction, 0.0f, 1.0f));
    } else {
        const f32 fraction = area.height > 0.0f ? (area.bottom() - event.position.y) / area.height : 0.0f;
        commit_value(minimum_ + (maximum_ - minimum_) * std::clamp(fraction, 0.0f, 1.0f));
    }
    return true;
}

bool Slider::on_pointer_up(const PointerEvent& event) {
    (void)event;
    if (!dragging_ && !pressed_) {
        return false;
    }
    dragging_ = false;
    set_pressed(false);
    return true;
}

void Slider::on_pointer_move(const PointerEvent& event) {
    if (!dragging_ || !enabled_) {
        return;
    }
    const Rect area = content_rect();
    if (orientation_ == Axis::Horizontal) {
        const f32 fraction = area.width > 0.0f ? (event.position.x - area.x) / area.width : 0.0f;
        commit_value(minimum_ + (maximum_ - minimum_) * std::clamp(fraction, 0.0f, 1.0f));
    } else {
        const f32 fraction = area.height > 0.0f ? (area.bottom() - event.position.y) / area.height : 0.0f;
        commit_value(minimum_ + (maximum_ - minimum_) * std::clamp(fraction, 0.0f, 1.0f));
    }
}

bool Slider::on_key_down(const KeyEvent& event) {
    const f32 amount = step_ > 0.0f ? step_ : (maximum_ - minimum_) * 0.05f;
    switch (event.key) {
    case input::Key::Left:
    case input::Key::Down:
        commit_value(value_ - amount);
        return true;
    case input::Key::Right:
    case input::Key::Up:
        commit_value(value_ + amount);
        return true;
    case input::Key::Home:
        commit_value(minimum_);
        return true;
    case input::Key::End:
        commit_value(maximum_);
        return true;
    default:
        return false;
    }
}

bool Slider::on_navigation(NavDirection direction) {
    const f32 amount = step_ > 0.0f ? step_ : (maximum_ - minimum_) * 0.05f;
    switch (direction) {
    case NavDirection::Left:
    case NavDirection::Down:
        commit_value(value_ - amount);
        return true;
    case NavDirection::Right:
    case NavDirection::Up:
        commit_value(value_ + amount);
        return true;
    default:
        return false;
    }
}

} // namespace whale::facet
