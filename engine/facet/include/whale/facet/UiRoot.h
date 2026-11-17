#pragma once

#include "whale/facet/DataContext.h"
#include "whale/facet/DrawList.h"
#include "whale/facet/Input.h"
#include "whale/facet/Layout.h"
#include "whale/facet/Text.h"
#include "whale/facet/Widget.h"

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace whale::facet {

// Owns the widget tree, the frame clock, layout caches, and input routing.
// Typical frame:
//   root.set_viewport(framebuffer_w, framebuffer_h);
//   root.update(dt);                 // bindings, animations, relayout if dirty
//   painter.paint(root.draw_list()); // one ImGui draw-list pass
class UiRoot {
public:
    UiRoot();
    ~UiRoot();

    UiRoot(const UiRoot&) = delete;
    UiRoot& operator=(const UiRoot&) = delete;

    void set_root(std::unique_ptr<Widget> root);
    [[nodiscard]] Widget* root() const { return root_.get(); }
    [[nodiscard]] std::unique_ptr<Widget> take_root();

    // Physical framebuffer size. Layout uses physical / dpi_scale.
    void set_viewport(f32 physical_width, f32 physical_height);
    [[nodiscard]] f32 physical_width() const { return physical_width_; }
    [[nodiscard]] f32 physical_height() const { return physical_height_; }
    [[nodiscard]] f32 logical_width() const { return logical_width_; }
    [[nodiscard]] f32 logical_height() const { return logical_height_; }
    void set_dpi_scale(f32 scale);
    [[nodiscard]] f32 dpi_scale() const { return dpi_scale_; }

    void set_text_measurer(const TextMeasurer* measurer);
    [[nodiscard]] const LayoutContext& layout_context() const { return context_; }

    // Polls bindings, advances animations, then re-measures/re-arranges and
    // rebuilds the draw list only when something was invalidated.
    void update(f32 delta_seconds);
    void rebuild();
    [[nodiscard]] const DrawList& draw_list() const { return draw_list_; }

    void mark_dirty(Invalidation reason);
    [[nodiscard]] bool layout_dirty() const { return layout_dirty_; }
    [[nodiscard]] bool paint_dirty() const { return paint_dirty_; }
    [[nodiscard]] u64 layout_generation() const { return layout_generation_; }
    [[nodiscard]] u64 paint_generation() const { return paint_generation_; }

    // --- input routing (positions are physical pixels) --------------------
    bool pointer_move(Vec2 physical_position);
    bool pointer_down(PointerButton button, Vec2 physical_position);
    bool pointer_up(PointerButton button, Vec2 physical_position);
    bool pointer_wheel(f32 amount, Vec2 physical_position);
    bool key_down(const KeyEvent& event);
    bool key_up(const KeyEvent& event);
    bool navigate(NavDirection direction);
    bool accept();

    void set_focus(Widget* widget);
    [[nodiscard]] Widget* focused() const { return focused_; }
    [[nodiscard]] Widget* hovered() const { return hovered_; }
    [[nodiscard]] Widget* captured() const { return captured_; }
    [[nodiscard]] bool focus_next(bool backward = false);
    [[nodiscard]] bool focus_direction(NavDirection direction);
    [[nodiscard]] std::vector<Widget*> focus_order() const;

    void pointer_capture_lost();

    // Called when a widget subtree is detached from a live tree. Focus, hover,
    // and pointer capture must not keep pointing into the removed subtree:
    // those members are raw pointers and the caller may destroy it immediately.
    void notify_subtree_detached(const Widget* subtree);

    [[nodiscard]] DataContext& data() { return data_; }
    [[nodiscard]] const DataContext& data() const { return data_; }

    void set_action_handler(std::function<void(std::string_view)> handler) {
        action_handler_ = std::move(handler);
    }
    void trigger_action(std::string_view action) const;

    [[nodiscard]] Vec2 to_logical(Vec2 physical) const {
        return {physical.x / dpi_scale_, physical.y / dpi_scale_};
    }

private:
    void attach_root(Widget* widget);
    void clear_states();
    void validate_focus();
    void update_hover(Widget* target);
    void layout_now();
    void paint_now();
    [[nodiscard]] Widget* hit_test(Vec2 logical_point);

    std::unique_ptr<Widget> root_;
    DataContext data_;
    LayoutContext context_{};
    DrawList draw_list_;
    f32 physical_width_ = 1280.0f;
    f32 physical_height_ = 720.0f;
    f32 logical_width_ = 1280.0f;
    f32 logical_height_ = 720.0f;
    f32 dpi_scale_ = 1.0f;

    bool layout_dirty_ = true;
    bool paint_dirty_ = true;
    u64 layout_generation_ = 0;
    u64 paint_generation_ = 0;

    Widget* hovered_ = nullptr;
    Widget* focused_ = nullptr;
    Widget* captured_ = nullptr;
    PointerButton captured_button_ = PointerButton::Left;
    std::function<void(std::string_view)> action_handler_;
};

} // namespace whale::facet
