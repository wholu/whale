#pragma once

#include "whale/facet/Widget.h"

#include <functional>
#include <string>

namespace whale::facet {

class TextBlock : public Widget {
public:
    explicit TextBlock(std::string text = {}, std::string name = {});
    [[nodiscard]] const char* kind() const override { return "TextBlock"; }

    [[nodiscard]] const std::string& text() const { return text_; }
    void set_text(std::string value);
    void set_wrap_width(f32 value);
    [[nodiscard]] f32 wrap_width() const { return wrap_width_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const override;
    void set_bound_text(const std::string& value) override;

    std::string text_;
    f32 wrap_width_ = 0.0f;
    std::vector<std::string> lines_;
    f32 line_height_ = 0.0f;
};

class Button : public Widget {
public:
    explicit Button(std::string label = {}, std::string name = {});
    [[nodiscard]] const char* kind() const override { return "Button"; }

    [[nodiscard]] const std::string& label() const { return label_; }
    void set_label(std::string value);
    void set_on_click(std::function<void()> callback) { on_click_ = std::move(callback); }
    [[nodiscard]] std::function<void()>& on_click_callback() { return on_click_; }

    bool on_pointer_down(const PointerEvent& event) override;
    bool on_pointer_up(const PointerEvent& event) override;
    bool on_key_down(const KeyEvent& event) override;
    bool accept() override;

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;
    void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const override;
    void set_bound_text(const std::string& value) override;

    std::string label_;
    std::function<void()> on_click_;
};

enum class ImageFit : u8 { Stretch, Contain, Cover };

class Image : public Widget {
public:
    explicit Image(Brush brush = {}, std::string name = {});
    [[nodiscard]] const char* kind() const override { return "Image"; }

    void set_brush(Brush brush);
    [[nodiscard]] const Brush& brush() const { return brush_; }
    void set_fit(ImageFit fit) {
        fit_ = fit;
        invalidate(Invalidation::Paint);
    }
    [[nodiscard]] ImageFit fit() const { return fit_; }
    void set_preferred_size(Vec2 size) {
        preferred_size_ = size;
        invalidate();
    }
    [[nodiscard]] Vec2 preferred_size() const { return preferred_size_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const override;

    Brush brush_;
    Vec2 preferred_size_{48.0f, 48.0f};
    ImageFit fit_ = ImageFit::Stretch;
};

class Slider : public Widget {
public:
    explicit Slider(std::string name = {});
    [[nodiscard]] const char* kind() const override { return "Slider"; }

    void set_range(f32 minimum, f32 maximum);
    [[nodiscard]] f32 minimum() const { return minimum_; }
    [[nodiscard]] f32 maximum() const { return maximum_; }
    void set_step(f32 value) { step_ = std::max(0.0f, value); }
    [[nodiscard]] f32 step() const { return step_; }

    void set_value(f32 value);
    [[nodiscard]] f32 value() const { return value_; }
    [[nodiscard]] f32 normalized_value() const;

    void set_preferred_size(Vec2 size) {
        preferred_size_ = size;
        invalidate();
    }
    [[nodiscard]] Vec2 preferred_size() const { return preferred_size_; }
    void set_orientation(Axis value) {
        orientation_ = value;
        invalidate();
    }
    [[nodiscard]] Axis orientation() const { return orientation_; }

    void set_on_value_changed(std::function<void(f32)> callback) {
        on_value_changed_ = std::move(callback);
    }
    void set_track_color(const Color& value) { track_color_ = value; invalidate(Invalidation::Paint); }
    void set_fill_color(const Color& value) { fill_color_ = value; invalidate(Invalidation::Paint); }
    void set_handle_color(const Color& value) { handle_color_ = value; invalidate(Invalidation::Paint); }

    bool on_pointer_down(const PointerEvent& event) override;
    bool on_pointer_up(const PointerEvent& event) override;
    void on_pointer_move(const PointerEvent& event) override;
    bool on_key_down(const KeyEvent& event) override;
    bool on_navigation(NavDirection direction) override;

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const override;
    void set_bound_value(f32 value) override;
    [[nodiscard]] f32 bound_value() const override;

    void commit_value(f32 value);

    f32 minimum_ = 0.0f;
    f32 maximum_ = 1.0f;
    f32 value_ = 0.5f;
    f32 step_ = 0.0f;
    Axis orientation_ = Axis::Horizontal;
    Vec2 preferred_size_{220.0f, 22.0f};
    bool dragging_ = false;
    Color track_color_ = Color::from_hex(0x3B4351);
    Color fill_color_ = Color::from_hex(0x6F9AD8);
    Color handle_color_ = Color::from_hex(0xE8F0FF);
    std::function<void(f32)> on_value_changed_;
};

} // namespace whale::facet
