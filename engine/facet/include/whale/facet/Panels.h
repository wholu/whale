#pragma once

#include "whale/facet/Widget.h"

#include <vector>

namespace whale::facet {

// Anchored canvas layout. Children use Slot::anchors, offsets, alignment, and
// auto_size; z_order controls paint and hit order.
class CanvasPanel : public Widget {
public:
    explicit CanvasPanel(std::string name = {});
    [[nodiscard]] const char* kind() const override { return "CanvasPanel"; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;
    void children_in_paint_order(std::vector<usize>& order) const override;
};

// Horizontal or vertical box. Slots with flex > 0 share leftover space in
// proportion to their weight; the others use their desired size.
class BoxPanel : public Widget {
public:
    explicit BoxPanel(Axis orientation = Axis::Vertical, std::string name = {});
    [[nodiscard]] const char* kind() const override {
        return orientation_ == Axis::Horizontal ? "HorizontalBox" : "VerticalBox";
    }
    void set_orientation(Axis value) { orientation_ = value; invalidate(); }
    [[nodiscard]] Axis orientation() const { return orientation_; }
    void set_spacing(f32 value) { spacing_ = value; invalidate(); }
    [[nodiscard]] f32 spacing() const { return spacing_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;

    Axis orientation_ = Axis::Vertical;
    f32 spacing_ = 0.0f;
};

// Non-flex stack. Same axis model as BoxPanel but every child keeps its
// desired size and is aligned explicitly.
class StackPanel : public Widget {
public:
    explicit StackPanel(Axis orientation = Axis::Vertical, std::string name = {});
    [[nodiscard]] const char* kind() const override {
        return orientation_ == Axis::Horizontal ? "HorizontalStack" : "VerticalStack";
    }
    void set_orientation(Axis value) { orientation_ = value; invalidate(); }
    [[nodiscard]] Axis orientation() const { return orientation_; }
    void set_spacing(f32 value) { spacing_ = value; invalidate(); }
    [[nodiscard]] f32 spacing() const { return spacing_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;

    Axis orientation_ = Axis::Vertical;
    f32 spacing_ = 0.0f;
};

// Every child fills or aligns inside the same content rectangle.
class Overlay : public Widget {
public:
    explicit Overlay(std::string name = {});
    [[nodiscard]] const char* kind() const override { return "Overlay"; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;
};

struct GridTrack {
    enum class Kind : u8 { Auto, Fixed, Star };
    Kind kind = Kind::Star;
    f32 value = 1.0f;

    [[nodiscard]] static GridTrack auto_size() { return {Kind::Auto, 0.0f}; }
    [[nodiscard]] static GridTrack fixed(f32 size) { return {Kind::Fixed, size}; }
    [[nodiscard]] static GridTrack star(f32 weight = 1.0f) { return {Kind::Star, weight}; }
};

class GridPanel : public Widget {
public:
    explicit GridPanel(std::string name = {});
    [[nodiscard]] const char* kind() const override { return "GridPanel"; }

    void set_columns(std::vector<GridTrack> tracks) {
        columns_ = std::move(tracks);
        invalidate();
    }
    void set_rows(std::vector<GridTrack> tracks) {
        rows_ = std::move(tracks);
        invalidate();
    }
    [[nodiscard]] const std::vector<GridTrack>& columns() const { return columns_; }
    [[nodiscard]] const std::vector<GridTrack>& rows() const { return rows_; }
    void set_spacing(f32 column_spacing, f32 row_spacing) {
        column_spacing_ = column_spacing;
        row_spacing_ = row_spacing;
        invalidate();
    }
    [[nodiscard]] f32 column_spacing() const { return column_spacing_; }
    [[nodiscard]] f32 row_spacing() const { return row_spacing_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;

private:
    struct SolvedGrid {
        std::vector<f32> columns;
        std::vector<f32> rows;
    };
    [[nodiscard]] SolvedGrid solve(const LayoutContext& context, f32 available_width,
                                   f32 available_height, bool measure_only) const;

    std::vector<GridTrack> columns_{GridTrack::star(), GridTrack::star()};
    std::vector<GridTrack> rows_{GridTrack::star()};
    f32 column_spacing_ = 0.0f;
    f32 row_spacing_ = 0.0f;
};

// One-axis clipped scroll region with wheel support and an always-visible
// compact scrollbar. Content is arranged at -scroll_offset.
class ScrollBox : public Widget {
public:
    explicit ScrollBox(Axis orientation = Axis::Vertical, std::string name = {});
    [[nodiscard]] const char* kind() const override { return "ScrollBox"; }

    void set_orientation(Axis value) {
        orientation_ = value;
        invalidate();
    }
    [[nodiscard]] Axis orientation() const { return orientation_; }
    void set_spacing(f32 value) {
        spacing_ = value;
        invalidate();
    }
    [[nodiscard]] f32 spacing() const { return spacing_; }

    void set_scroll_offset(f32 value);
    [[nodiscard]] f32 scroll_offset() const { return scroll_offset_; }
    [[nodiscard]] f32 max_scroll_offset() const { return max_scroll_; }
    [[nodiscard]] f32 viewport_extent() const { return viewport_extent_; }
    [[nodiscard]] f32 content_extent() const { return content_extent_; }
    void scroll_by(f32 delta);

    void set_scrollbar_visible(bool value) {
        scrollbar_visible_ = value;
        invalidate(Invalidation::Paint);
    }
    [[nodiscard]] bool scrollbar_visible() const { return scrollbar_visible_; }

    bool on_pointer_wheel(const PointerEvent& event) override;

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext& context) override;
    void arrange_children() override;
    void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const override;

    Axis orientation_ = Axis::Vertical;
    f32 spacing_ = 0.0f;
    f32 scroll_offset_ = 0.0f;
    f32 max_scroll_ = 0.0f;
    f32 viewport_extent_ = 0.0f;
    f32 content_extent_ = 0.0f;
    bool scrollbar_visible_ = true;
};

} // namespace whale::facet
