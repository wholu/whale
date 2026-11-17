#include "whale/facet/Panels.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace whale::facet {
namespace {

f32 align_offset(Align align, f32 available, f32 size) {
    switch (align) {
    case Align::Center:
        return std::max(0.0f, (available - size) * 0.5f);
    case Align::End:
        return std::max(0.0f, available - size);
    case Align::Start:
    case Align::Stretch:
        return 0.0f;
    }
    return 0.0f;
}

f32 along(Vec2 value, Axis axis) {
    return axis == Axis::Horizontal ? value.x : value.y;
}

f32 cross(Vec2 value, Axis axis) {
    return axis == Axis::Horizontal ? value.y : value.x;
}

f32 padding_along(const Thickness& padding, Axis axis) {
    return axis == Axis::Horizontal ? padding.horizontal() : padding.vertical();
}

} // namespace

CanvasPanel::CanvasPanel(std::string name) : Widget(std::move(name)) {
    set_name(name_.empty() ? "CanvasPanel" : name_);
}

Vec2 CanvasPanel::measure_self(const LayoutContext& context) {
    Vec2 desired{};
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        child->measure(context);
        const Slot& slot = slot_at(index);
        Vec2 size = slot.auto_size ? child->desired_size()
                                   : Vec2{slot.offsets.right, slot.offsets.bottom};
        const f32 docked_x = (slot.anchors.minimum.x == slot.anchors.maximum.x &&
                              (slot.anchors.minimum.x <= 0.0f || slot.anchors.minimum.x >= 1.0f))
                                 ? std::fabs(slot.offsets.left)
                                 : 0.0f;
        const f32 docked_y = (slot.anchors.minimum.y == slot.anchors.maximum.y &&
                              (slot.anchors.minimum.y <= 0.0f || slot.anchors.minimum.y >= 1.0f))
                                 ? std::fabs(slot.offsets.top)
                                 : 0.0f;
        desired.x = std::max(desired.x, size.x + docked_x);
        desired.y = std::max(desired.y, size.y + docked_y);
    }
    return desired;
}

void CanvasPanel::arrange_children() {
    const Rect area = content_rect();
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const f32 anchor_min_x = area.x + slot.anchors.minimum.x * area.width;
        const f32 anchor_min_y = area.y + slot.anchors.minimum.y * area.height;
        const f32 anchor_max_x = area.x + slot.anchors.maximum.x * area.width;
        const f32 anchor_max_y = area.y + slot.anchors.maximum.y * area.height;
        const Vec2 size = slot.auto_size ? child->desired_size()
                                         : Vec2{slot.offsets.right, slot.offsets.bottom};

        Rect rect;
        if (slot.anchors.stretches_horizontal()) {
            rect.x = anchor_min_x + slot.offsets.left;
            rect.width = std::max(0.0f, anchor_max_x - rect.x - slot.offsets.right);
        } else {
            rect.x = anchor_min_x + slot.offsets.left - size.x * slot.alignment.x;
            rect.width = size.x;
        }
        if (slot.anchors.stretches_vertical()) {
            rect.y = anchor_min_y + slot.offsets.top;
            rect.height = std::max(0.0f, anchor_max_y - rect.y - slot.offsets.bottom);
        } else {
            rect.y = anchor_min_y + slot.offsets.top - size.y * slot.alignment.y;
            rect.height = size.y;
        }
        child->arrange(rect);
    }
}

void CanvasPanel::children_in_paint_order(std::vector<usize>& order) const {
    order.resize(child_count());
    std::iota(order.begin(), order.end(), usize{0});
    std::stable_sort(order.begin(), order.end(), [this](usize left, usize right) {
        return slot_at(left).z_order < slot_at(right).z_order;
    });
}

BoxPanel::BoxPanel(Axis orientation, std::string name)
    : Widget(std::move(name)), orientation_(orientation) {
    if (name_.empty()) {
        name_ = orientation == Axis::Horizontal ? "HorizontalBox" : "VerticalBox";
    }
}

Vec2 BoxPanel::measure_self(const LayoutContext& context) {
    Vec2 desired{};
    usize visible = 0;
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        child->measure(context);
        const Slot& slot = slot_at(index);
        const Vec2 child_size = child->desired_size();
        if (orientation_ == Axis::Vertical) {
            desired.y += child_size.y + slot.padding.vertical();
            desired.x = std::max(desired.x, child_size.x + slot.padding.horizontal());
        } else {
            desired.x += child_size.x + slot.padding.horizontal();
            desired.y = std::max(desired.y, child_size.y + slot.padding.vertical());
        }
        ++visible;
    }
    if (visible > 1) {
        const f32 total_spacing = spacing_ * static_cast<f32>(visible - 1);
        if (orientation_ == Axis::Vertical) {
            desired.y += total_spacing;
        } else {
            desired.x += total_spacing;
        }
    }
    return desired;
}

void BoxPanel::arrange_children() {
    const Rect area = content_rect();
    std::vector<usize> visible;
    f32 fixed_extent = 0.0f;
    f32 flex_sum = 0.0f;
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        visible.push_back(index);
        const Slot& slot = slot_at(index);
        if (slot.flex > 0.0f) {
            flex_sum += slot.flex;
        } else {
            fixed_extent += along(child->desired_size(), orientation_) +
                            padding_along(slot.padding, orientation_);
        }
    }
    if (visible.empty()) {
        return;
    }
    const f32 total_extent = along({area.width, area.height}, orientation_);
    const f32 total_spacing = spacing_ * static_cast<f32>(visible.size() - 1);
    const f32 remaining = std::max(0.0f, total_extent - fixed_extent - total_spacing);
    const f32 cross_extent = cross({area.width, area.height}, orientation_);
    f32 cursor = orientation_ == Axis::Horizontal ? area.x : area.y;

    for (usize index : visible) {
        Widget* child = child_at(index);
        const Slot& slot = slot_at(index);
        f32 extent = 0.0f;
        if (slot.flex > 0.0f && flex_sum > 0.0f) {
            extent = remaining * (slot.flex / flex_sum);
        } else {
            extent = along(child->desired_size(), orientation_) +
                     padding_along(slot.padding, orientation_);
        }
        Rect cell;
        if (orientation_ == Axis::Horizontal) {
            cell = {cursor, area.y, extent, cross_extent};
        } else {
            cell = {area.x, cursor, cross_extent, extent};
        }
        Rect content = cell.inset(slot.padding);
        const Align cross_align =
            orientation_ == Axis::Horizontal ? slot.vertical_align : slot.horizontal_align;
        f32 child_cross = cross(child->desired_size(), orientation_);
        if (cross_align == Align::Stretch) {
            child_cross = cross({content.width, content.height}, orientation_);
        } else {
            child_cross = std::min(child_cross, cross({content.width, content.height}, orientation_));
        }
        const f32 cross_offset = align_offset(
            cross_align, cross({content.width, content.height}, orientation_), cross(child->desired_size(), orientation_));
        Rect child_rect;
        if (orientation_ == Axis::Horizontal) {
            child_rect = {content.x, content.y + cross_offset, content.width, child_cross};
        } else {
            child_rect = {content.x + cross_offset, content.y, child_cross, content.height};
        }
        child->arrange(child_rect);
        cursor += extent + spacing_;
    }
}

StackPanel::StackPanel(Axis orientation, std::string name)
    : Widget(std::move(name)), orientation_(orientation) {
    if (name_.empty()) {
        name_ = orientation == Axis::Horizontal ? "HorizontalStack" : "VerticalStack";
    }
}

Vec2 StackPanel::measure_self(const LayoutContext& context) {
    Vec2 desired{};
    usize visible = 0;
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        child->measure(context);
        const Slot& slot = slot_at(index);
        const Vec2 child_size = child->desired_size();
        if (orientation_ == Axis::Vertical) {
            desired.y += child_size.y + slot.padding.vertical();
            desired.x = std::max(desired.x, child_size.x + slot.padding.horizontal());
        } else {
            desired.x += child_size.x + slot.padding.horizontal();
            desired.y = std::max(desired.y, child_size.y + slot.padding.vertical());
        }
        ++visible;
    }
    if (visible > 1) {
        if (orientation_ == Axis::Vertical) {
            desired.y += spacing_ * static_cast<f32>(visible - 1);
        } else {
            desired.x += spacing_ * static_cast<f32>(visible - 1);
        }
    }
    return desired;
}

void StackPanel::arrange_children() {
    const Rect area = content_rect();
    f32 cursor = orientation_ == Axis::Horizontal ? area.x : area.y;
    const f32 cross_extent = cross({area.width, area.height}, orientation_);
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const Vec2 child_size = child->desired_size();
        const f32 extent = along(child_size, orientation_) + padding_along(slot.padding, orientation_);
        Rect cell;
        if (orientation_ == Axis::Horizontal) {
            cell = {cursor, area.y, extent, cross_extent};
        } else {
            cell = {area.x, cursor, cross_extent, extent};
        }
        Rect content = cell.inset(slot.padding);
        const Align cross_align =
            orientation_ == Axis::Horizontal ? slot.vertical_align : slot.horizontal_align;
        f32 child_cross = cross(child_size, orientation_);
        if (cross_align == Align::Stretch) {
            child_cross = cross({content.width, content.height}, orientation_);
        } else {
            child_cross = std::min(child_cross, cross({content.width, content.height}, orientation_));
        }
        const f32 offset = align_offset(cross_align, cross({content.width, content.height}, orientation_),
                                        cross(child_size, orientation_));
        Rect child_rect;
        if (orientation_ == Axis::Horizontal) {
            child_rect = {content.x, content.y + offset, content.width, child_cross};
        } else {
            child_rect = {content.x + offset, content.y, child_cross, content.height};
        }
        child->arrange(child_rect);
        cursor += extent + spacing_;
    }
}

Overlay::Overlay(std::string name) : Widget(std::move(name)) {
    if (name_.empty()) {
        name_ = "Overlay";
    }
}

Vec2 Overlay::measure_self(const LayoutContext& context) {
    Vec2 desired{};
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        child->measure(context);
        desired.x = std::max(desired.x, child->desired_size().x);
        desired.y = std::max(desired.y, child->desired_size().y);
    }
    return desired;
}

void Overlay::arrange_children() {
    const Rect area = content_rect();
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const Rect padded = area.inset(slot.padding);
        const Vec2 desired = child->desired_size();
        const f32 width = slot.horizontal_align == Align::Stretch ? padded.width
                                                                  : std::min(desired.x, padded.width);
        const f32 height = slot.vertical_align == Align::Stretch ? padded.height
                                                                 : std::min(desired.y, padded.height);
        const f32 x = padded.x + align_offset(slot.horizontal_align, padded.width, desired.x);
        const f32 y = padded.y + align_offset(slot.vertical_align, padded.height, desired.y);
        child->arrange({x, y, width, height});
    }
}

GridPanel::GridPanel(std::string name) : Widget(std::move(name)) {
    if (name_.empty()) {
        name_ = "GridPanel";
    }
}

GridPanel::SolvedGrid GridPanel::solve(const LayoutContext& context, f32 available_width,
                                       f32 available_height, bool measure_only) const {
    (void)measure_only;
    const usize column_count = std::max<usize>(1, columns_.size());
    const usize row_count = std::max<usize>(1, rows_.size());
    SolvedGrid result;
    result.columns.assign(column_count, 0.0f);
    result.rows.assign(row_count, 0.0f);
    std::vector<f32> column_auto(column_count, 0.0f);
    std::vector<f32> column_fixed(column_count, 0.0f);
    std::vector<f32> row_auto(row_count, 0.0f);
    std::vector<f32> row_fixed(row_count, 0.0f);

    for (usize index = 0; index < column_count; ++index) {
        const GridTrack& track = columns_.empty() ? GridTrack::star() : columns_[index];
        if (track.kind == GridTrack::Kind::Fixed) {
            column_fixed[index] = std::max(0.0f, track.value);
        }
    }
    for (usize index = 0; index < row_count; ++index) {
        const GridTrack& track = rows_.empty() ? GridTrack::star() : rows_[index];
        if (track.kind == GridTrack::Kind::Fixed) {
            row_fixed[index] = std::max(0.0f, track.value);
        }
    }

    for (usize index = 0; index < child_count(); ++index) {
        const Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const Vec2 desired = child->desired_size();
        const i32 column = std::clamp(slot.column, 0, static_cast<i32>(column_count) - 1);
        const i32 row = std::clamp(slot.row, 0, static_cast<i32>(row_count) - 1);
        const i32 column_span =
            std::clamp(slot.column_span, 1, static_cast<i32>(column_count) - column);
        const i32 row_span = std::clamp(slot.row_span, 1, static_cast<i32>(row_count) - row);
        if (column_span == 1) {
            column_auto[static_cast<usize>(column)] =
                std::max(column_auto[static_cast<usize>(column)],
                         desired.x + slot.padding.horizontal());
        } else {
            f32 occupied = column_spacing_ * static_cast<f32>(column_span - 1);
            for (i32 offset = 0; offset < column_span; ++offset) {
                const usize track = static_cast<usize>(column + offset);
                occupied += column_fixed[track] + column_auto[track];
            }
            const f32 deficit = desired.x + slot.padding.horizontal() - occupied;
            if (deficit > 0.0f) {
                f32 auto_count = 0.0f;
                for (i32 offset = 0; offset < column_span; ++offset) {
                    const usize track = static_cast<usize>(column + offset);
                    if (columns_.empty() || columns_[track].kind == GridTrack::Kind::Auto) {
                        auto_count += 1.0f;
                    }
                }
                if (auto_count > 0.0f) {
                    const f32 share = deficit / auto_count;
                    for (i32 offset = 0; offset < column_span; ++offset) {
                        const usize track = static_cast<usize>(column + offset);
                        if (columns_.empty() || columns_[track].kind == GridTrack::Kind::Auto) {
                            column_auto[track] += share;
                        }
                    }
                }
            }
        }
        if (row_span == 1) {
            row_auto[static_cast<usize>(row)] =
                std::max(row_auto[static_cast<usize>(row)], desired.y + slot.padding.vertical());
        } else {
            f32 occupied = row_spacing_ * static_cast<f32>(row_span - 1);
            for (i32 offset = 0; offset < row_span; ++offset) {
                const usize track = static_cast<usize>(row + offset);
                occupied += row_fixed[track] + row_auto[track];
            }
            const f32 deficit = desired.y + slot.padding.vertical() - occupied;
            if (deficit > 0.0f) {
                f32 auto_count = 0.0f;
                for (i32 offset = 0; offset < row_span; ++offset) {
                    const usize track = static_cast<usize>(row + offset);
                    if (rows_.empty() || rows_[track].kind == GridTrack::Kind::Auto) {
                        auto_count += 1.0f;
                    }
                }
                if (auto_count > 0.0f) {
                    const f32 share = deficit / auto_count;
                    for (i32 offset = 0; offset < row_span; ++offset) {
                        const usize track = static_cast<usize>(row + offset);
                        if (rows_.empty() || rows_[track].kind == GridTrack::Kind::Auto) {
                            row_auto[track] += share;
                        }
                    }
                }
            }
        }
    }

    f32 non_star_width = column_spacing_ * static_cast<f32>(column_count - 1);
    f32 star_weight = 0.0f;
    for (usize index = 0; index < column_count; ++index) {
        const GridTrack& track = columns_.empty() ? GridTrack::star() : columns_[index];
        result.columns[index] = track.kind == GridTrack::Kind::Fixed ? column_fixed[index]
                                  : track.kind == GridTrack::Kind::Auto ? column_auto[index]
                                                                        : 0.0f;
        if (track.kind == GridTrack::Kind::Star) {
            star_weight += std::max(0.0f, track.value);
        } else {
            non_star_width += result.columns[index];
        }
    }
    const f32 available_for_stars = available_width > 0.0f ? available_width - non_star_width : 0.0f;
    if (star_weight > 0.0f && available_for_stars > 0.0f) {
        for (usize index = 0; index < column_count; ++index) {
            const GridTrack& track = columns_.empty() ? GridTrack::star() : columns_[index];
            if (track.kind == GridTrack::Kind::Star) {
                result.columns[index] = available_for_stars * (std::max(0.0f, track.value) / star_weight);
            }
        }
    }

    f32 non_star_height = row_spacing_ * static_cast<f32>(row_count - 1);
    f32 row_star_weight = 0.0f;
    for (usize index = 0; index < row_count; ++index) {
        const GridTrack& track = rows_.empty() ? GridTrack::star() : rows_[index];
        result.rows[index] = track.kind == GridTrack::Kind::Fixed ? row_fixed[index]
                             : track.kind == GridTrack::Kind::Auto ? row_auto[index]
                                                                   : 0.0f;
        if (track.kind == GridTrack::Kind::Star) {
            row_star_weight += std::max(0.0f, track.value);
        } else {
            non_star_height += result.rows[index];
        }
    }
    const f32 available_for_rows = available_height > 0.0f ? available_height - non_star_height : 0.0f;
    if (row_star_weight > 0.0f && available_for_rows > 0.0f) {
        for (usize index = 0; index < row_count; ++index) {
            const GridTrack& track = rows_.empty() ? GridTrack::star() : rows_[index];
            if (track.kind == GridTrack::Kind::Star) {
                result.rows[index] = available_for_rows * (std::max(0.0f, track.value) / row_star_weight);
            }
        }
    }
    (void)context;
    return result;
}

Vec2 GridPanel::measure_self(const LayoutContext& context) {
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child != nullptr && child->visibility() != Visibility::Collapsed) {
            child->measure(context);
        }
    }
    const SolvedGrid grid = solve(context, -1.0f, -1.0f, true);
    f32 width = 0.0f;
    for (f32 value : grid.columns) {
        width += value;
    }
    f32 height = 0.0f;
    for (f32 value : grid.rows) {
        height += value;
    }
    width += column_spacing_ * static_cast<f32>(grid.columns.empty() ? 0 : grid.columns.size() - 1);
    height += row_spacing_ * static_cast<f32>(grid.rows.empty() ? 0 : grid.rows.size() - 1);
    return {width, height};
}

void GridPanel::arrange_children() {
    const Rect area = content_rect();
    const SolvedGrid grid = solve({}, area.width, area.height, false);
    std::vector<f32> column_offsets(grid.columns.size(), 0.0f);
    std::vector<f32> row_offsets(grid.rows.size(), 0.0f);
    for (usize index = 1; index < grid.columns.size(); ++index) {
        column_offsets[index] = column_offsets[index - 1] + grid.columns[index - 1] + column_spacing_;
    }
    for (usize index = 1; index < grid.rows.size(); ++index) {
        row_offsets[index] = row_offsets[index - 1] + grid.rows[index - 1] + row_spacing_;
    }
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const i32 column = std::clamp(slot.column, 0, static_cast<i32>(grid.columns.size()) - 1);
        const i32 row = std::clamp(slot.row, 0, static_cast<i32>(grid.rows.size()) - 1);
        const i32 column_span =
            std::clamp(slot.column_span, 1, static_cast<i32>(grid.columns.size()) - column);
        const i32 row_span = std::clamp(slot.row_span, 1, static_cast<i32>(grid.rows.size()) - row);
        f32 width = column_spacing_ * static_cast<f32>(column_span - 1);
        for (i32 offset = 0; offset < column_span; ++offset) {
            width += grid.columns[static_cast<usize>(column + offset)];
        }
        f32 height = row_spacing_ * static_cast<f32>(row_span - 1);
        for (i32 offset = 0; offset < row_span; ++offset) {
            height += grid.rows[static_cast<usize>(row + offset)];
        }
        const Rect cell{area.x + column_offsets[static_cast<usize>(column)],
                        area.y + row_offsets[static_cast<usize>(row)], width, height};
        child->arrange(cell.inset(slot.padding));
    }
}

ScrollBox::ScrollBox(Axis orientation, std::string name)
    : Widget(std::move(name)), orientation_(orientation) {
    if (name_.empty()) {
        name_ = "ScrollBox";
    }
    set_clips_children(true);
    // The wheel is routed through hit testing, so a scroll region must be a
    // pointer target even though it has no button press behavior of its own.
    set_interactive(true);
    style_ = default_panel_style();
    // Content padding is expressed by the slots; the region itself must give
    // the full viewport to its children or the scrollbar and clipping math
    // shrink by the panel inset.
    style_.padding = Thickness{};
}

Vec2 ScrollBox::measure_self(const LayoutContext& context) {
    Vec2 desired{};
    usize visible = 0;
    f32 content = 0.0f;
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        child->measure(context);
        const Slot& slot = slot_at(index);
        const Vec2 child_size = child->desired_size();
        content += along(child_size, orientation_) + padding_along(slot.padding, orientation_);
        if (orientation_ == Axis::Vertical) {
            desired.x = std::max(desired.x, child_size.x + slot.padding.horizontal());
            desired.y = content;
        } else {
            desired.y = std::max(desired.y, child_size.y + slot.padding.vertical());
            desired.x = content;
        }
        ++visible;
    }
    if (visible > 1) {
        content += spacing_ * static_cast<f32>(visible - 1);
        if (orientation_ == Axis::Vertical) {
            desired.y = content;
        } else {
            desired.x = content;
        }
    }
    return desired;
}

void ScrollBox::arrange_children() {
    const Rect area = content_rect();
    viewport_extent_ = along({area.width, area.height}, orientation_);
    content_extent_ = 0.0f;
    usize visible = 0;
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        content_extent_ += along(child->desired_size(), orientation_) +
                           padding_along(slot.padding, orientation_);
        ++visible;
    }
    if (visible > 1) {
        content_extent_ += spacing_ * static_cast<f32>(visible - 1);
    }
    max_scroll_ = std::max(0.0f, content_extent_ - viewport_extent_);
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, max_scroll_);

    f32 cursor = (orientation_ == Axis::Horizontal ? area.x : area.y) - scroll_offset_;
    const f32 cross_extent = cross({area.width, area.height}, orientation_);
    for (usize index = 0; index < child_count(); ++index) {
        Widget* child = child_at(index);
        if (child == nullptr || child->visibility() == Visibility::Collapsed) {
            continue;
        }
        const Slot& slot = slot_at(index);
        const Vec2 child_size = child->desired_size();
        const f32 extent = along(child_size, orientation_) + padding_along(slot.padding, orientation_);
        Rect cell;
        if (orientation_ == Axis::Horizontal) {
            cell = {cursor, area.y, extent, cross_extent};
        } else {
            cell = {area.x, cursor, cross_extent, extent};
        }
        Rect content = cell.inset(slot.padding);
        const Align cross_align =
            orientation_ == Axis::Horizontal ? slot.vertical_align : slot.horizontal_align;
        f32 child_cross = cross(child_size, orientation_);
        if (cross_align == Align::Stretch) {
            child_cross = cross({content.width, content.height}, orientation_);
        } else {
            child_cross = std::min(child_cross, cross({content.width, content.height}, orientation_));
        }
        const f32 offset = align_offset(cross_align, cross({content.width, content.height}, orientation_),
                                        cross(child_size, orientation_));
        Rect child_rect;
        if (orientation_ == Axis::Horizontal) {
            child_rect = {content.x, content.y + offset, content.width, child_cross};
        } else {
            child_rect = {content.x + offset, content.y, child_cross, content.height};
        }
        child->arrange(child_rect);
        cursor += extent + spacing_;
    }
}

void ScrollBox::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    (void)visual;
    if (!scrollbar_visible_ || max_scroll_ <= 0.0f || viewport_extent_ <= 0.0f) {
        return;
    }
    constexpr f32 kThickness = 4.0f;
    constexpr f32 kMargin = 3.0f;
    const Rect area = content_rect();
    const f32 fraction = std::clamp(viewport_extent_ / std::max(viewport_extent_, content_extent_),
                                    0.05f, 1.0f);
    const Color track = Color::from_hex(0xFFFFFF, 0.10f * opacity);
    const Color thumb = Color::from_hex(0x9FB6DA, 0.80f * opacity);
    if (orientation_ == Axis::Vertical) {
        const Rect bar{area.right() - kThickness - kMargin, area.y, kThickness, area.height};
        list.add_solid(bar, track, kThickness * 0.5f);
        const f32 travel = area.height - kThickness;
        const f32 thumb_size = std::max(kThickness * 2.0f, area.height * fraction);
        const f32 position =
            area.y + (travel - thumb_size + kThickness) * (scroll_offset_ / std::max(1.0f, max_scroll_));
        list.add_solid({bar.x, position, kThickness, thumb_size}, thumb, kThickness * 0.5f);
    } else {
        const Rect bar{area.x, area.bottom() - kThickness - kMargin, area.width, kThickness};
        list.add_solid(bar, track, kThickness * 0.5f);
        const f32 travel = area.width - kThickness;
        const f32 thumb_size = std::max(kThickness * 2.0f, area.width * fraction);
        const f32 position =
            area.x + (travel - thumb_size + kThickness) * (scroll_offset_ / std::max(1.0f, max_scroll_));
        list.add_solid({position, bar.y, thumb_size, kThickness}, thumb, kThickness * 0.5f);
    }
}

void ScrollBox::set_scroll_offset(f32 value) {
    const f32 clamped = std::clamp(value, 0.0f, max_scroll_);
    if (scroll_offset_ == clamped) {
        return;
    }
    scroll_offset_ = clamped;
    // Content positions change, but the panel's own desired size does not.
    arrange_dirty_ = true;
    invalidate(Invalidation::Layout);
}

void ScrollBox::scroll_by(f32 delta) {
    set_scroll_offset(scroll_offset_ + delta);
}

bool ScrollBox::on_pointer_wheel(const PointerEvent& event) {
    if (max_scroll_ <= 0.0f || event.wheel == 0.0f) {
        return false;
    }
    scroll_by(-event.wheel * 48.0f);
    return true;
}

} // namespace whale::facet
