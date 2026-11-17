#include "whale/facet/Controls.h"
#include "whale/facet/DataContext.h"
#include "whale/facet/Observable.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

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

Button* add_button(Widget& parent, const std::string& label) {
    auto button = std::make_unique<Button>(label, label);
    Button* raw = button.get();
    parent.add_child(std::move(button), {});
    return raw;
}

} // namespace

TEST_CASE(facet_data_context_creates_and_preserves_values) {
    DataContext context;
    const f32& number = context.number("speed", 4.0f).get();
    CHECK_NEAR(number, 4.0f, 1.0e-6);
    (void)context.number("speed", 99.0f);
    CHECK_NEAR(context.find_number("speed")->get(), 4.0f, 1.0e-6);
    CHECK(context.find_number("missing") == nullptr);

    (void)context.string("name", "player");
    CHECK(context.find_string("name") != nullptr);
    CHECK(context.find_string("name")->get() == "player");

    (void)context.boolean("paused", true);
    CHECK(context.find_boolean("paused")->get());
    (void)context.color("tint", Color::from_hex(0x102030));
    CHECK(context.find_color("tint")->get() == Color::from_hex(0x102030));

    context.clear();
    CHECK(context.find_string("name") == nullptr);
    CHECK(context.find_number("speed") == nullptr);
    CHECK(context.find_boolean("paused") == nullptr);
    CHECK(context.find_color("tint") == nullptr);
}

TEST_CASE(facet_observable_versions_change_only_on_real_updates) {
    FloatProperty value(1.0f);
    CHECK(value.version() == 1);
    value.set(1.0f);
    CHECK(value.version() == 1);
    value.set(2.0f);
    CHECK(value.version() == 2);
    value.touch();
    CHECK(value.version() == 3);
    CHECK_NEAR(value.get(), 2.0f, 1.0e-6);

    StringProperty text("a");
    const u64 version = text.version();
    text.set("a");
    CHECK(text.version() == version);
    text.set("b");
    CHECK(text.version() == version + 1);
}

TEST_CASE(facet_text_binding_applies_once_per_version) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    StringProperty& score = ui.data().string("hud.score", "0000");
    auto block = std::make_unique<TextBlock>("", "score");
    TextBlock* text = block.get();
    text->add_binding({BindingTarget::Text, "hud.score", false});
    root->add_child(std::move(block), {});
    pump(ui);
    CHECK(text->text() == "0000");

    text->reset_debug_counters();
    pump(ui, 5);
    // An unchanged observable does not re-apply the value, so no relayout.
    CHECK(text->measure_calls() == 0);

    score.set("12450");
    pump(ui);
    CHECK(text->text() == "12450");
    CHECK(text->measure_calls() == 1);
}

TEST_CASE(facet_visibility_and_enabled_bindings) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    BoolProperty& visible = ui.data().boolean("hud.visible", true);
    BoolProperty& enabled = ui.data().boolean("hud.enabled", true);
    Button* button = add_button(*root, "Bound");
    button->add_binding({BindingTarget::Visibility, "hud.visible", false});
    button->add_binding({BindingTarget::Enabled, "hud.enabled", false});
    pump(ui);
    CHECK(button->visibility() == Visibility::Visible);
    CHECK(button->enabled());

    visible.set(false);
    enabled.set(false);
    pump(ui);
    CHECK(button->visibility() == Visibility::Collapsed);
    CHECK(!button->enabled());
    // A collapsed widget is removed from the focus order and hit testing.
    CHECK(ui.focus_order().empty());
    CHECK(!ui.pointer_down(PointerButton::Left, {20.0f, 20.0f}));

    visible.set(true);
    enabled.set(true);
    pump(ui);
    CHECK(button->visibility() == Visibility::Visible);
    CHECK(button->enabled());
    CHECK(ui.focus_order().size() == 1);
}

TEST_CASE(facet_text_color_binding_updates_style_and_repaints) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    ColorProperty& color = ui.data().color("hud.color", Color::from_hex(0xFFFFFF));
    auto block = std::make_unique<TextBlock>("Score", "score");
    TextBlock* text = block.get();
    text->add_binding({BindingTarget::TextColor, "hud.color", false});
    root->add_child(std::move(block), {});
    pump(ui);

    color.set(Color::from_hex(0xFF3020));
    pump(ui);
    CHECK(text->style().text.color == Color::from_hex(0xFF3020));
    CHECK(text->style().normal.text_color == Color::from_hex(0xFF3020));
    REQUIRE(!ui.draw_list().commands().empty());
    CHECK(ui.draw_list().commands().back().brush.color == Color::from_hex(0xFF3020));
}

TEST_CASE(facet_two_way_value_binding) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    FloatProperty& volume = ui.data().number("settings.volume", 0.25f);
    auto slider = std::make_unique<Slider>("volume");
    Slider* raw = slider.get();
    raw->set_range(0.0f, 1.0f);
    raw->set_preferred_size({200.0f, 22.0f});
    raw->add_binding({BindingTarget::Value, "settings.volume", true});
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({20.0f, 20.0f}, {200.0f, 22.0f});
    slot.auto_size = false;
    root->add_child(std::move(slider), slot);
    pump(ui);
    CHECK_NEAR(raw->value(), 0.25f, 1.0e-5);

    volume.set(0.75f);
    pump(ui);
    CHECK_NEAR(raw->value(), 0.75f, 1.0e-5);

    // A pointer drag writes back through the same binding on the next tick.
    const Rect area = raw->content_rect();
    const f32 x = area.x + area.width * 0.4f;
    CHECK(ui.pointer_down(PointerButton::Left, {x, area.center().y}));
    CHECK(ui.pointer_up(PointerButton::Left, {x, area.center().y}));
    pump(ui);
    CHECK_NEAR(volume.get(), raw->value(), 1.0e-4);
    CHECK_NEAR(volume.get(), 0.4f, 1.0e-4);
}

TEST_CASE(facet_one_way_value_binding_does_not_write_back) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    FloatProperty& health = ui.data().number("player.health", 0.5f);
    auto slider = std::make_unique<Slider>("health");
    Slider* raw = slider.get();
    raw->set_range(0.0f, 1.0f);
    raw->set_preferred_size({200.0f, 22.0f});
    raw->add_binding({BindingTarget::Value, "player.health", false});
    Slot slot;
    slot.offsets = Offsets::position_size({20.0f, 20.0f}, {200.0f, 22.0f});
    slot.auto_size = false;
    root->add_child(std::move(slider), slot);
    pump(ui);
    CHECK_NEAR(raw->value(), 0.5f, 1.0e-5);

    const Rect area = raw->content_rect();
    const f32 x = area.x + area.width * 0.9f;
    CHECK(ui.pointer_down(PointerButton::Left, {x, area.center().y}));
    CHECK(ui.pointer_up(PointerButton::Left, {x, area.center().y}));
    pump(ui, 2);
    CHECK(raw->value() > 0.8f);
    CHECK_NEAR(health.get(), 0.5f, 1.0e-5);
}

TEST_CASE(facet_missing_binding_sources_are_ignored) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(200.0f, 100.0f);

    auto block = std::make_unique<TextBlock>("stable", "text");
    TextBlock* text = block.get();
    text->add_binding({BindingTarget::Text, "no.such.string", false});
    text->add_binding({BindingTarget::Value, "no.such.number", false});
    text->add_binding({BindingTarget::Visibility, "no.such.boolean", false});
    root->add_child(std::move(block), {});
    pump(ui, 3);
    CHECK(text->text() == "stable");
    CHECK(text->visibility() == Visibility::Visible);
}

TEST_CASE(facet_binding_reference_survives_context_growth) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(300.0f, 200.0f);

    FloatProperty& speed = ui.data().number("debug.speed", 1.0f);
    auto slider = std::make_unique<Slider>("speed");
    Slider* raw = slider.get();
    raw->set_range(0.0f, 10.0f);
    raw->add_binding({BindingTarget::Value, "debug.speed", false});
    root->add_child(std::move(slider), {});
    pump(ui);
    CHECK_NEAR(raw->value(), 1.0f, 1.0e-5);

    // Force unordered_map rehashes; the observable is stored in a node, so the
    // captured reference must stay valid.
    for (int index = 0; index < 512; ++index) {
        (void)ui.data().number("extra." + std::to_string(index), static_cast<f32>(index));
    }
    speed.set(7.0f);
    pump(ui);
    CHECK_NEAR(raw->value(), 7.0f, 1.0e-5);
}
