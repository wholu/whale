#pragma once

#include "whale/facet/Animation.h"
#include "whale/facet/DrawList.h"
#include "whale/facet/Input.h"
#include "whale/facet/Layout.h"
#include "whale/facet/Style.h"
#include "whale/facet/Types.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::facet {

class DataContext;
class UiRoot;
class Widget;

// One child's layout parameters. Containers read only the fields that apply to
// them: Canvas uses anchors/offsets/alignment/z, Box uses flex/padding/align,
// Grid uses rows/columns/spans, Overlay uses padding/align, ScrollBox uses
// padding. Keeping one slot type makes the serialization and round-trip simple.
struct Slot {
    Anchors anchors{};
    Offsets offsets{};
    Vec2 alignment{0.0f, 0.0f};
    Thickness padding{};
    f32 flex = 0.0f;
    Align horizontal_align = Align::Stretch;
    Align vertical_align = Align::Stretch;
    i32 row = 0;
    i32 column = 0;
    i32 row_span = 1;
    i32 column_span = 1;
    f32 z_order = 0.0f;
    bool auto_size = true;
};

enum class BindingTarget : u8 {
    Text,
    Visibility,
    Enabled,
    TextColor,
    Value,
};

struct BindingDesc {
    BindingTarget target = BindingTarget::Text;
    std::string source;
    bool two_way = false;
};

struct AnimationDesc {
    std::string name;
    bool loop = false;
    f32 speed = 1.0f;
    bool autoplay = true;
};

// Base retained widget. Children own their widgets; parents hold raw pointers
// back. `measure()` and `arrange()` cache their results and are skipped when no
// invalidation has reached them, which is what keeps a data-bound HUD cheap.
class Widget {
public:
    explicit Widget(std::string name = {});
    virtual ~Widget();

    Widget(const Widget&) = delete;
    Widget& operator=(const Widget&) = delete;

    [[nodiscard]] virtual const char* kind() const { return "Widget"; }

    [[nodiscard]] const std::string& name() const { return name_; }
    void set_name(std::string value) { name_ = std::move(value); }

    [[nodiscard]] Widget* parent() const { return parent_; }
    [[nodiscard]] UiRoot* root() const { return root_; }

    // --- tree -------------------------------------------------------------
    Widget& add_child(std::unique_ptr<Widget> child, Slot slot = {});
    [[nodiscard]] std::unique_ptr<Widget> remove_child(Widget* child);
    void clear_children();
    [[nodiscard]] usize child_count() const { return children_.size(); }
    [[nodiscard]] Widget* child_at(usize index) const;
    [[nodiscard]] const Slot& slot_at(usize index) const;
    [[nodiscard]] Slot& slot_at(usize index);
    [[nodiscard]] Widget* find_by_name(std::string_view name);
    [[nodiscard]] const Widget* find_by_name(std::string_view name) const;
    void for_each(const std::function<void(Widget&)>& visitor);
    void for_each(const std::function<void(const Widget&)>& visitor) const;

    // --- state ------------------------------------------------------------
    [[nodiscard]] Visibility visibility() const { return visibility_; }
    void set_visibility(Visibility value);
    [[nodiscard]] bool enabled() const { return enabled_; }
    void set_enabled(bool value);
    [[nodiscard]] bool focusable() const { return focusable_; }
    void set_focusable(bool value);
    [[nodiscard]] bool interactive() const { return interactive_; }
    void set_interactive(bool value);
    [[nodiscard]] bool focused() const { return focused_; }
    void set_focused(bool value);
    [[nodiscard]] bool hovered() const { return hovered_; }
    void set_hovered(bool value);
    [[nodiscard]] bool pressed() const { return pressed_; }
    void set_pressed(bool value);
    [[nodiscard]] bool clips_children() const { return clips_children_; }
    void set_clips_children(bool value);
    [[nodiscard]] f32 z_order() const { return z_order_; }
    void set_z_order(f32 value);

    [[nodiscard]] const WidgetStyle& style() const { return style_; }
    void set_style(WidgetStyle style, std::string style_name = {});
    [[nodiscard]] const std::string& style_name() const { return style_name_; }

    [[nodiscard]] const std::string& action() const { return action_; }
    void set_action(std::string value) { action_ = std::move(value); }

    [[nodiscard]] const AnimationDesc& animation_desc() const { return animation_desc_; }
    void set_animation_desc(AnimationDesc value) { animation_desc_ = std::move(value); }

    // --- layout -----------------------------------------------------------
    [[nodiscard]] const Vec2& desired_size() const { return desired_size_; }
    [[nodiscard]] const Rect& geometry() const { return geometry_; }
    [[nodiscard]] Rect content_rect() const { return geometry_.inset(style_.padding); }
    [[nodiscard]] bool measure_dirty() const { return measure_dirty_; }
    [[nodiscard]] bool arrange_dirty() const { return arrange_dirty_; }

    virtual void measure(const LayoutContext& context);
    virtual void arrange(const Rect& rect);
    void invalidate(Invalidation reason = Invalidation::Layout);

    [[nodiscard]] u64 measure_calls() const { return measure_calls_; }
    [[nodiscard]] u64 arrange_calls() const { return arrange_calls_; }
    [[nodiscard]] u64 paint_calls() const { return paint_calls_; }
    void reset_debug_counters() {
        measure_calls_ = 0;
        arrange_calls_ = 0;
        paint_calls_ = 0;
    }

    // --- paint ------------------------------------------------------------
    virtual void paint(DrawList& list, f32 inherited_opacity, const Rect& parent_clip) const;
    // Paint order defaults to child insertion order. Canvas sorts by z-order.
    virtual void children_in_paint_order(std::vector<usize>& order) const;

    // --- input ------------------------------------------------------------
    virtual Widget* hit_test(Vec2 point, const Rect& parent_clip);
    [[nodiscard]] virtual bool accepts_pointer() const {
        return interactive_ && hit_tests_self(visibility_) && enabled_;
    }
    virtual bool on_pointer_down(const PointerEvent& event) {
        (void)event;
        return false;
    }
    virtual bool on_pointer_up(const PointerEvent& event) {
        (void)event;
        return false;
    }
    virtual bool on_pointer_wheel(const PointerEvent& event) {
        (void)event;
        return false;
    }
    virtual void on_pointer_move(const PointerEvent& event) { (void)event; }
    virtual bool on_key_down(const KeyEvent& event) {
        (void)event;
        return false;
    }
    virtual bool on_key_up(const KeyEvent& event) {
        (void)event;
        return false;
    }
    virtual bool on_navigation(NavDirection direction) {
        (void)direction;
        return false;
    }
    virtual void on_hover_changed(bool hovered) { (void)hovered; }
    virtual void on_press_changed(bool pressed) { (void)pressed; }
    virtual void on_focus_changed(bool focused) { (void)focused; }
    virtual void on_click() {}
    // Returns true when the widget consumed Accept (button click, slider).
    virtual bool accept() { return false; }

    // --- animation --------------------------------------------------------
    void play_animation(std::shared_ptr<const Timeline> timeline, bool loop = false,
                        f32 speed = 1.0f, f32 from_time = 0.0f);
    void stop_animation();
    void update_animation(f32 delta_seconds);
    [[nodiscard]] bool animation_playing() const;
    [[nodiscard]] AnimationState* animation_state() { return animation_.get(); }
    [[nodiscard]] const AnimationState* animation_state() const { return animation_.get(); }

    // --- binding ----------------------------------------------------------
    void add_binding(BindingDesc binding);
    [[nodiscard]] const std::vector<BindingDesc>& bindings() const { return bindings_; }
    void resolve_bindings(DataContext& context);
    [[nodiscard]] bool bindings_resolved() const { return bindings_resolved_; }
    void tick_bindings();

    [[nodiscard]] f32 opacity() const { return opacity_; }
    void set_opacity(f32 value);
    [[nodiscard]] Vec2 translation() const { return translation_; }
    [[nodiscard]] f32 scale() const { return scale_; }
    [[nodiscard]] f32 rotation() const { return rotation_; }
    [[nodiscard]] const Color& tint() const { return tint_; }

protected:
    // Desired content size, excluding style padding.
    [[nodiscard]] virtual Vec2 measure_self(const LayoutContext& context);
    virtual void arrange_children() {}
    virtual void paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const;
    [[nodiscard]] virtual const VisualStyle& visual_state() const;
    void apply_animation_values(const AnimationValues& values);
    virtual void set_bound_text(const std::string& value);
    virtual void set_bound_value(f32 value);
    virtual f32 bound_value() const;

    [[nodiscard]] Rect visual_rect() const;

    std::string name_;
    std::string style_name_;
    std::string action_;
    WidgetStyle style_;    Visibility visibility_ = Visibility::Visible;
    bool enabled_ = true;
    bool focusable_ = false;
    bool interactive_ = false;
    bool focused_ = false;
    bool hovered_ = false;
    bool pressed_ = false;
    bool clips_children_ = false;
    f32 z_order_ = 0.0f;

    Vec2 desired_size_{};
    Rect geometry_{};
    bool measure_dirty_ = true;
    bool arrange_dirty_ = true;

    f32 opacity_ = 1.0f;
    Vec2 translation_{};
    f32 scale_ = 1.0f;
    f32 rotation_ = 0.0f;
    Color tint_{1.0f, 1.0f, 1.0f, 1.0f};

private:
    friend class UiRoot;

    struct Child {
        std::unique_ptr<Widget> widget;
        Slot slot;
    };

    void set_root(UiRoot* root);
    void notify_layout_parents();
    [[nodiscard]] Widget* hit_test_self_only(Vec2 point);

    Widget* parent_ = nullptr;
    UiRoot* root_ = nullptr;
    std::vector<Child> children_;

    std::unique_ptr<AnimationState> animation_;
    AnimationDesc animation_desc_;
    std::vector<BindingDesc> bindings_;
    std::vector<std::function<void()>> binding_updates_;
    bool bindings_resolved_ = false;

    u64 measure_calls_ = 0;
    u64 arrange_calls_ = 0;
    mutable u64 paint_calls_ = 0;
};

} // namespace whale::facet
