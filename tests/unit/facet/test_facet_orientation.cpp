#include "whale/facet/Brush.h"
#include "whale/facet/Controls.h"
#include "whale/facet/DrawList.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::facet;

TEST_CASE(facet_visibility_flags_match_contract) {
    CHECK(is_visible(Visibility::Visible));
    CHECK(is_visible(Visibility::HitTestInvisible));
    CHECK(is_visible(Visibility::SelfHitTestInvisible));
    CHECK(is_visible(Visibility::Hidden));
    CHECK(!is_visible(Visibility::Collapsed));

    CHECK(paints(Visibility::Visible));
    CHECK(paints(Visibility::HitTestInvisible));
    CHECK(paints(Visibility::SelfHitTestInvisible));
    CHECK(!paints(Visibility::Hidden));
    CHECK(!paints(Visibility::Collapsed));

    // HitTestInvisible paints and its children receive pointers, but the
    // widget itself does not.
    CHECK(!hit_tests_self(Visibility::HitTestInvisible));
    CHECK(hit_tests_children(Visibility::HitTestInvisible));
    CHECK(hit_tests_self(Visibility::SelfHitTestInvisible));
    CHECK(!hit_tests_children(Visibility::Hidden));
}

TEST_CASE(facet_draw_list_clip_stack_intersects) {
    DrawList list;
    list.set_viewport({0.0f, 0.0f, 1280.0f, 720.0f});
    list.add_solid({10.0f, 20.0f, 30.0f, 40.0f}, Color::from_hex(0xFFFFFF));
    REQUIRE(list.size() == 1);
    CHECK(!list.commands().back().has_clip);

    list.push_clip({0.0f, 0.0f, 100.0f, 100.0f});
    list.push_clip({50.0f, 50.0f, 200.0f, 200.0f});
    list.add_solid({60.0f, 60.0f, 20.0f, 20.0f}, Color::from_hex(0xFFFFFF));
    CHECK(list.current_clip() == Rect(50.0f, 50.0f, 50.0f, 50.0f));
    CHECK(list.commands().back().has_clip);
    CHECK(list.commands().back().clip == Rect(50.0f, 50.0f, 50.0f, 50.0f));

    list.pop_clip();
    list.add_solid({10.0f, 10.0f, 10.0f, 10.0f}, Color::from_hex(0xFFFFFF));
    CHECK(list.commands().back().clip == Rect(0.0f, 0.0f, 100.0f, 100.0f));
    list.pop_clip();
    CHECK(!list.has_clip());

    // Degenerate commands are rejected before they reach the backend.
    const usize before = list.size();
    list.add_solid({0.0f, 0.0f, 0.0f, 10.0f}, Color::from_hex(0xFFFFFF));
    list.add_solid({0.0f, 0.0f, 10.0f, 10.0f}, Color::from_hex(0xFFFFFF).with_alpha(0.0f));
    list.add_text({0.0f, 0.0f, 10.0f, 10.0f}, "", "body", 16.0f, Color{}, TextAlign::Left,
                  TextVerticalAlign::Top);
    CHECK(list.size() == before);
}

TEST_CASE(facet_draw_list_transform_scales_around_pivot_then_translates) {
    DrawList list;
    list.push_clip({0.0f, 0.0f, 100.0f, 100.0f});
    list.push_transform({10.0f, 5.0f}, 2.0f, {0.0f, 0.0f});
    list.add_solid({1.0f, 2.0f, 3.0f, 4.0f}, Color::from_hex(0xFFFFFF));
    list.pop_transform();
    list.pop_clip();

    REQUIRE(list.size() == 1);
    CHECK_NEAR(list.commands().back().rect.x, 12.0f, 1.0e-5);
    CHECK_NEAR(list.commands().back().rect.y, 9.0f, 1.0e-5);
    CHECK_NEAR(list.commands().back().rect.width, 6.0f, 1.0e-5);
    CHECK_NEAR(list.commands().back().rect.height, 8.0f, 1.0e-5);
    // A visual transform must not move the logical clip rectangle.
    CHECK(list.commands().back().clip == Rect(0.0f, 0.0f, 100.0f, 100.0f));
    CHECK(list.commands().back().sequence == 1);
}

TEST_CASE(facet_draw_list_brush_kinds_and_text_fields) {
    DrawList list;
    list.add_brush({0.0f, 0.0f, 100.0f, 50.0f}, Brush::solid(Color::from_hex(0x112233), 6.0f));
    CHECK(list.commands().back().kind == DrawKind::SolidRect);
    CHECK(list.commands().back().brush.corner_radius == 6.0f);

    Brush nine = Brush::nine_slice(9, {64.0f, 64.0f}, {8.0f, 8.0f, 8.0f, 8.0f});
    nine.uv = {0.0f, 0.25f, 1.0f, 0.5f};
    list.add_brush({0.0f, 0.0f, 120.0f, 80.0f}, nine);
    CHECK(list.commands().back().kind == DrawKind::NineSlice);
    CHECK(list.commands().back().brush.texture == 9);
    CHECK(list.commands().back().brush.slice == Thickness(8.0f));
    CHECK(list.commands().back().brush.uv == Rect(0.0f, 0.25f, 1.0f, 0.5f));

    // A nine-slice without a host texture degrades to a solid fill.
    Brush untextured = Brush::nine_slice(0, {64.0f, 64.0f}, {8.0f, 8.0f, 8.0f, 8.0f});
    list.add_brush({0.0f, 0.0f, 30.0f, 30.0f}, untextured);
    CHECK(list.commands().back().kind == DrawKind::SolidRect);

    list.add_border({0.0f, 0.0f, 100.0f, 50.0f}, Color::from_hex(0xFFFFFF), 2.0f, 5.0f);
    CHECK(list.commands().back().border_width == 2.0f);
    CHECK(list.commands().back().brush.corner_radius == 5.0f);

    list.add_text({0.0f, 0.0f, 100.0f, 20.0f}, "label", "title", 22.0f,
                  Color::from_hex(0xF0F0F0), TextAlign::Right, TextVerticalAlign::Bottom);
    const DrawCommand& text = list.commands().back();
    CHECK(text.kind == DrawKind::Text);
    CHECK(text.text == "label");
    CHECK(text.font == "title");
    CHECK_NEAR(text.font_size, 22.0f, 1.0e-6);
    CHECK(text.text_align == TextAlign::Right);
    CHECK(text.text_vertical_align == TextVerticalAlign::Bottom);
    CHECK((text.brush.color == Color::from_hex(0xF0F0F0)));
}

TEST_CASE(facet_ui_draw_list_is_top_left_y_down) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(320.0f, 180.0f);

    Slot top;
    top.anchors = Anchors::top_left();
    top.offsets = Offsets::position_size({10.0f, 12.0f}, {30.0f, 8.0f});
    top.auto_size = false;
    auto top_image = std::make_unique<Image>(Brush::solid(Color::from_hex(0x00FF00)), "top");
    top_image->set_preferred_size({30.0f, 8.0f});
    Image* top_widget = top_image.get();
    root->add_child(std::move(top_image), top);

    Slot bottom;
    bottom.anchors = Anchors::bottom_right();
    bottom.offsets = Offsets::position_size({-10.0f, -12.0f}, {30.0f, 8.0f});
    bottom.alignment = {1.0f, 1.0f};
    bottom.auto_size = false;
    auto bottom_image = std::make_unique<Image>(Brush::solid(Color::from_hex(0xFF0000)), "bottom");
    bottom_image->set_preferred_size({30.0f, 8.0f});
    Image* bottom_widget = bottom_image.get();
    root->add_child(std::move(bottom_image), bottom);

    ui.update(0.0f);
    CHECK(top_widget->geometry() == Rect(10.0f, 12.0f, 30.0f, 8.0f));
    CHECK(bottom_widget->geometry() == Rect(280.0f, 160.0f, 30.0f, 8.0f));

    const auto& commands = ui.draw_list().commands();
    REQUIRE(commands.size() == 2);
    // Insertion order paints top-left first; Y grows down and both commands
    // carry the root clip in logical units.
    CHECK(commands[0].rect.y == 12.0f);
    CHECK(commands[1].rect.y == 160.0f);
    CHECK(commands[0].has_clip);
    CHECK(commands[0].clip == Rect(0.0f, 0.0f, 320.0f, 180.0f));
    CHECK(commands[0].rect.width == 30.0f);
}

TEST_CASE(facet_pointer_positions_convert_from_physical_to_logical) {
    UiRoot ui;
    ui.set_viewport(512.0f, 288.0f);
    ui.set_dpi_scale(2.0f);
    const Vec2 logical = ui.to_logical({128.0f, 72.0f});
    CHECK_NEAR(logical.x, 64.0f, 1.0e-6);
    CHECK_NEAR(logical.y, 36.0f, 1.0e-6);
    CHECK_NEAR(ui.logical_width(), 256.0f, 1.0e-6);
    CHECK_NEAR(ui.logical_height(), 144.0f, 1.0e-6);
}

TEST_CASE(facet_paint_clip_is_the_intersection_of_ancestors) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(200.0f, 100.0f);

    auto clip_panel = std::make_unique<CanvasPanel>("clip");
    CanvasPanel* clip = clip_panel.get();
    clip->set_clips_children(true);
    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({25.0f, 20.0f}, {80.0f, 40.0f});
    slot.auto_size = false;
    root->add_child(std::move(clip_panel), slot);

    auto image = std::make_unique<Image>(Brush::solid(Color::from_hex(0xFFFFFF)), "child");
    image->set_preferred_size({60.0f, 20.0f});
    clip->add_child(std::move(image), {});
    ui.update(0.0f);

    const auto& commands = ui.draw_list().commands();
    REQUIRE(!commands.empty());
    CHECK(commands.back().has_clip);
    CHECK(commands.back().clip == Rect(25.0f, 20.0f, 80.0f, 40.0f));
    CHECK(commands.back().rect == Rect(25.0f, 20.0f, 60.0f, 20.0f));
}
