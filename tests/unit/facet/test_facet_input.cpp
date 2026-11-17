#include "whale/facet/Controls.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

#include <cmath>
#include <memory>
#include <string>

using namespace whale;
using namespace whale::facet;

namespace {

void pump(UiRoot& ui, int frames = 1) {
    for (int frame = 0; frame < frames; ++frame) {
        ui.update(1.0f / 60.0f);
    }
}

Button* add_button(Widget& parent, const std::string& label, Rect rect, f32 z = 0.0f) {
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({rect.x, rect.y}, {rect.width, rect.height});
    slot.auto_size = false;
    slot.z_order = z;
    auto button = std::make_unique<Button>(label, label);
    Button* raw = button.get();
    parent.add_child(std::move(button), slot);
    return raw;
}

KeyEvent key(input::Key value, bool shift = false) {
    KeyEvent event;
    event.key = value;
    event.shift = shift;
    return event;
}

} // namespace

TEST_CASE(facet_button_click_press_and_release) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* button = add_button(*root, "Play", {20.0f, 20.0f, 120.0f, 40.0f});
    int clicks = 0;
    button->set_on_click([&clicks]() { ++clicks; });
    pump(ui);

    CHECK(ui.pointer_down(PointerButton::Left, {60.0f, 40.0f}));
    CHECK(button->pressed());
    CHECK(ui.captured() == button);
    CHECK(ui.pointer_up(PointerButton::Left, {60.0f, 40.0f}));
    CHECK(!button->pressed());
    CHECK(clicks == 1);
    CHECK(ui.captured() == nullptr);

    // Releasing outside cancels the click but the press was still owned.
    CHECK(ui.pointer_down(PointerButton::Left, {60.0f, 40.0f}));
    CHECK(ui.pointer_up(PointerButton::Left, {300.0f, 200.0f}));
    CHECK(clicks == 1);
    CHECK(!button->pressed());
}

TEST_CASE(facet_button_keyboard_and_gamepad_accept) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    std::string action;
    ui.set_action_handler([&action](std::string_view value) { action = std::string(value); });

    Button* first = add_button(*root, "One", {20.0f, 20.0f, 120.0f, 40.0f});
    add_button(*root, "Two", {20.0f, 80.0f, 120.0f, 40.0f});
    first->set_action("one");
    pump(ui);

    ui.set_focus(first);
    CHECK(ui.key_down(key(input::Key::Enter)));
    CHECK(action == "one");

    action.clear();
    CHECK(ui.navigate(NavDirection::Accept));
    CHECK(action == "one");

    action.clear();
    CHECK(ui.key_down(key(input::Key::Space)));
    CHECK(action == "one");
}

TEST_CASE(facet_button_ignores_disabled_and_non_left_buttons) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* button = add_button(*root, "Disabled", {20.0f, 20.0f, 120.0f, 40.0f});
    pump(ui);

    CHECK(!ui.pointer_down(PointerButton::Right, {60.0f, 40.0f}));
    button->set_enabled(false);
    pump(ui);
    CHECK(!ui.pointer_down(PointerButton::Left, {60.0f, 40.0f}));
    CHECK(!button->pressed());
    CHECK(ui.captured() == nullptr);

    button->set_enabled(true);
    button->set_visibility(Visibility::Hidden);
    pump(ui);
    CHECK(!ui.pointer_down(PointerButton::Left, {60.0f, 40.0f}));
}

TEST_CASE(facet_hit_test_uses_z_order_not_insertion_order) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* bottom = add_button(*root, "Bottom", {20.0f, 20.0f, 120.0f, 40.0f}, 0.0f);
    Button* top = add_button(*root, "Top", {40.0f, 30.0f, 120.0f, 40.0f}, 4.0f);
    int bottom_clicks = 0;
    int top_clicks = 0;
    bottom->set_on_click([&bottom_clicks]() { ++bottom_clicks; });
    top->set_on_click([&top_clicks]() { ++top_clicks; });
    pump(ui);

    CHECK(ui.pointer_down(PointerButton::Left, {80.0f, 45.0f}));
    CHECK(ui.hovered() == top);
    CHECK(ui.pointer_up(PointerButton::Left, {80.0f, 45.0f}));
    CHECK(top_clicks == 1);
    CHECK(bottom_clicks == 0);

    // Outside the top button the lower one still receives the press.
    CHECK(ui.pointer_down(PointerButton::Left, {30.0f, 25.0f}));
    CHECK(ui.pointer_up(PointerButton::Left, {30.0f, 25.0f}));
    CHECK(bottom_clicks == 1);
}

TEST_CASE(facet_clipped_children_do_not_receive_pointer_events) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    auto clip_panel = std::make_unique<CanvasPanel>("clip");
    CanvasPanel* clip = clip_panel.get();
    clip->set_clips_children(true);
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({0.0f, 0.0f}, {100.0f, 100.0f});
    slot.auto_size = false;
    root->add_child(std::move(clip_panel), slot);

    Button* inside = add_button(*clip, "Inside", {10.0f, 10.0f, 60.0f, 40.0f});
    Button* outside = add_button(*clip, "Outside", {140.0f, 140.0f, 60.0f, 40.0f});
    pump(ui);

    CHECK(ui.pointer_down(PointerButton::Left, {20.0f, 20.0f}));
    CHECK(ui.pointer_up(PointerButton::Left, {20.0f, 20.0f}));
    CHECK(inside->pressed() == false);
    // The outside child is arranged and painted into the command list, but the
    // clip rejects it before the hit test reaches its rectangle.
    CHECK(!outside->geometry().empty());
    CHECK(!ui.pointer_down(PointerButton::Left, {160.0f, 160.0f}));
}

TEST_CASE(facet_focus_order_and_directional_navigation) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* a = add_button(*root, "A", {20.0f, 20.0f, 100.0f, 40.0f});
    Button* b = add_button(*root, "B", {20.0f, 100.0f, 100.0f, 40.0f});
    Button* c = add_button(*root, "C", {250.0f, 20.0f, 100.0f, 40.0f});
    Button* d = add_button(*root, "D", {250.0f, 100.0f, 100.0f, 40.0f});
    pump(ui);

    const std::vector<Widget*> order = ui.focus_order();
    REQUIRE(order.size() == 4);
    CHECK(order[0] == a);
    CHECK(order[1] == b);
    CHECK(order[2] == c);
    CHECK(order[3] == d);

    CHECK(ui.focus_next(false));
    CHECK(ui.focused() == a);
    CHECK(ui.focus_next(false));
    CHECK(ui.focused() == b);
    CHECK(ui.focus_next(true));
    CHECK(ui.focused() == a);
    CHECK(ui.focus_next(true));
    CHECK(ui.focused() == d);
    CHECK(ui.key_down(key(input::Key::Tab, true)));
    CHECK(ui.focused() == c);

    ui.set_focus(a);
    CHECK(ui.navigate(NavDirection::Right));
    CHECK(ui.focused() == c);
    CHECK(ui.navigate(NavDirection::Down));
    CHECK(ui.focused() == d);
    CHECK(ui.navigate(NavDirection::Left));
    CHECK(ui.focused() == b);
    CHECK(ui.navigate(NavDirection::Up));
    CHECK(ui.focused() == a);
    CHECK(!ui.navigate(NavDirection::Left));
}

TEST_CASE(facet_pointer_down_assigns_focus_and_navigation_skips_disabled) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* first = add_button(*root, "First", {20.0f, 20.0f, 100.0f, 40.0f});
    Button* second = add_button(*root, "Second", {20.0f, 80.0f, 100.0f, 40.0f});
    pump(ui);

    CHECK(ui.pointer_down(PointerButton::Left, {40.0f, 30.0f}));
    CHECK(ui.focused() == first);
    CHECK(ui.pointer_up(PointerButton::Left, {40.0f, 30.0f}));

    second->set_enabled(false);
    pump(ui);
    CHECK(ui.focus_order().size() == 1);
    ui.set_focus(second);
    CHECK(ui.focused() == first);

    second->set_visibility(Visibility::Collapsed);
    second->set_enabled(true);
    pump(ui);
    CHECK(ui.focus_order().size() == 1);
}

TEST_CASE(facet_focus_is_cleared_when_target_disappears) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* button = add_button(*root, "Focus", {20.0f, 20.0f, 100.0f, 40.0f});
    pump(ui);
    ui.set_focus(button);
    CHECK(ui.focused() == button);
    CHECK(button->focused());

    button->set_visibility(Visibility::Collapsed);
    pump(ui);
    CHECK(ui.focused() == nullptr);
    CHECK(!button->focused());
}

TEST_CASE(facet_removed_subtree_clears_focus_hover_and_capture) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    auto holder = std::make_unique<CanvasPanel>("holder");
    CanvasPanel* holder_ptr = holder.get();
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({0.0f, 0.0f}, {200.0f, 100.0f});
    slot.auto_size = false;
    root->add_child(std::move(holder), slot);
    Button* button = add_button(*holder_ptr, "Gone", {20.0f, 20.0f, 100.0f, 40.0f});
    pump(ui);

    CHECK(ui.pointer_down(PointerButton::Left, {40.0f, 30.0f}));
    CHECK(ui.focused() == button);
    CHECK(ui.hovered() == button);
    CHECK(ui.captured() == button);

    // The detached subtree (and its button) is destroyed immediately. The root
    // must not keep raw pointers into it.
    std::unique_ptr<Widget> removed = root->remove_child(holder_ptr);
    CHECK(ui.focused() == nullptr);
    CHECK(ui.hovered() == nullptr);
    CHECK(ui.captured() == nullptr);
    CHECK(!ui.pointer_up(PointerButton::Left, {40.0f, 30.0f}));
    removed.reset();
    pump(ui);

    // clear_children clears the same routing state for every detached child.
    add_button(*root, "Still", {20.0f, 150.0f, 100.0f, 40.0f});
    pump(ui);
    CHECK(ui.pointer_down(PointerButton::Left, {40.0f, 160.0f}));
    CHECK(ui.focused() != nullptr);
    root->clear_children();
    CHECK(ui.focused() == nullptr);
    CHECK(ui.hovered() == nullptr);
    CHECK(ui.captured() == nullptr);
}

TEST_CASE(facet_slider_pointer_drag_clamps_and_steps) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    auto slider = std::make_unique<Slider>("volume");
    Slider* raw = slider.get();
    raw->set_range(0.0f, 1.0f);
    raw->set_step(0.1f);
    raw->set_preferred_size({200.0f, 22.0f});
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({20.0f, 200.0f}, {200.0f, 22.0f});
    slot.auto_size = false;
    root->add_child(std::move(slider), slot);

    int changes = 0;
    raw->set_on_value_changed([&changes](f32) { ++changes; });
    pump(ui);

    // content padding is 6 left/right, so the usable track is 188 px wide.
    CHECK(ui.pointer_down(PointerButton::Left, {26.0f + 188.0f * 0.3f, 211.0f}));
    CHECK(raw->pressed());
    CHECK_NEAR(raw->value(), 0.3f, 1.0e-4);
    CHECK(changes == 1);

    CHECK(ui.pointer_move({26.0f + 188.0f * 0.7f, 211.0f}));
    CHECK_NEAR(raw->value(), 0.7f, 1.0e-4);
    CHECK(changes == 2);

    CHECK(ui.pointer_up(PointerButton::Left, {26.0f + 188.0f * 0.7f, 211.0f}));
    CHECK(!raw->pressed());

    // Dragging beyond the range clamps instead of escaping it.
    CHECK(ui.pointer_down(PointerButton::Left, {219.0f, 211.0f}));
    CHECK_NEAR(raw->value(), 1.0f, 1.0e-4);
    CHECK(ui.pointer_move({-500.0f, 211.0f}));
    CHECK_NEAR(raw->value(), 0.0f, 1.0e-4);
    CHECK(ui.pointer_up(PointerButton::Left, {-500.0f, 211.0f}));
}

TEST_CASE(facet_slider_keyboard_commit_and_navigation) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    auto slider = std::make_unique<Slider>("volume");
    Slider* raw = slider.get();
    raw->set_range(0.0f, 1.0f);
    raw->set_step(0.25f);
    raw->set_value(0.5f);
    root->add_child(std::move(slider), {});
    pump(ui);

    ui.set_focus(raw);
    CHECK(ui.key_down(key(input::Key::Right)));
    CHECK_NEAR(raw->value(), 0.75f, 1.0e-5);
    CHECK(ui.key_down(key(input::Key::Left)));
    CHECK_NEAR(raw->value(), 0.5f, 1.0e-5);
    CHECK(ui.key_down(key(input::Key::Home)));
    CHECK_NEAR(raw->value(), 0.0f, 1.0e-5);
    CHECK(ui.key_down(key(input::Key::End)));
    CHECK_NEAR(raw->value(), 1.0f, 1.0e-5);

    CHECK(raw->on_navigation(NavDirection::Left));
    CHECK_NEAR(raw->value(), 0.75f, 1.0e-5);
}

TEST_CASE(facet_pointer_capture_lost_clears_pressed_state) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Button* button = add_button(*root, "Hold", {20.0f, 20.0f, 100.0f, 40.0f});
    pump(ui);
    CHECK(ui.pointer_down(PointerButton::Left, {40.0f, 30.0f}));
    CHECK(button->pressed());
    ui.pointer_capture_lost();
    CHECK(!button->pressed());
    CHECK(ui.captured() == nullptr);
}

TEST_CASE(facet_scrollbox_wheel_through_interactive_child) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(200.0f, 100.0f);

    auto scroll = std::make_unique<ScrollBox>(Axis::Vertical, "scroll");
    ScrollBox* scroll_box = scroll.get();
    Slot fill;
    fill.anchors = Anchors::fill();
    fill.auto_size = false;
    root->add_child(std::move(scroll), fill);

    for (int index = 0; index < 4; ++index) {
        add_button(*scroll_box, "Row", {0.0f, 0.0f, 100.0f, 40.0f});
    }
    pump(ui);
    REQUIRE(scroll_box->max_scroll_offset() > 0.0f);

    // The button under the pointer does not consume the wheel, so it reaches
    // the scroll parent through the same hit-test target.
    CHECK(ui.pointer_wheel(-1.0f, {50.0f, 20.0f}));
    pump(ui);
    CHECK(scroll_box->scroll_offset() > 0.0f);
}
