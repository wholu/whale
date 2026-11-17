#include "whale/facet/Brush.h"
#include "whale/facet/Controls.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

#include <chrono>
#include <cmath>
#include <cstdio>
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

bool near(f32 actual, f32 expected, f32 epsilon = 1.0e-4f) {
    return std::fabs(actual - expected) <= epsilon;
}

Image* add_image(Widget& parent, Vec2 size, Color color, Slot slot = {}) {
    auto image = std::make_unique<Image>(Brush::solid(color), "image");
    image->set_preferred_size(size);
    Image* raw = image.get();
    parent.add_child(std::move(image), slot);
    return raw;
}

} // namespace

TEST_CASE(facet_canvas_anchors_offsets_and_alignment) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(1000.0f, 800.0f);

    Slot stretch;
    stretch.anchors = Anchors::fill();
    stretch.offsets = {10.0f, 20.0f, 30.0f, 40.0f};
    stretch.auto_size = false;
    Image* filled = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0xFFFFFF), stretch);

    Slot centered;
    centered.anchors = Anchors::center();
    centered.offsets = Offsets::position_size({-100.0f, -40.0f}, {200.0f, 80.0f});
    centered.alignment = {0.5f, 0.5f};
    centered.auto_size = false;
    Image* center = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0xFFFFFF), centered);

    Slot corner;
    corner.anchors = Anchors::bottom_right();
    corner.offsets = Offsets::position_size({-20.0f, -20.0f}, {100.0f, 50.0f});
    corner.alignment = {1.0f, 1.0f};
    corner.auto_size = false;
    Image* bottom_right = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0xFFFFFF), corner);

    pump(ui);

    CHECK(filled->geometry() == Rect(10.0f, 20.0f, 960.0f, 740.0f));
    CHECK(center->geometry() == Rect(300.0f, 320.0f, 200.0f, 80.0f));
    CHECK(bottom_right->geometry() == Rect(880.0f, 730.0f, 100.0f, 50.0f));
}

TEST_CASE(facet_canvas_auto_size_uses_desired_size) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(640.0f, 480.0f);

    Slot slot;
    slot.offsets = Offsets::position_size({12.0f, 8.0f}, {0.0f, 0.0f});
    Image* child = add_image(*root, {48.0f, 24.0f}, Color::from_hex(0xFFFFFF), slot);
    pump(ui);

    CHECK_NEAR(child->desired_size().x, 48.0f, 1.0e-6);
    CHECK_NEAR(child->desired_size().y, 24.0f, 1.0e-6);
    CHECK(child->geometry() == Rect(12.0f, 8.0f, 48.0f, 24.0f));
}

TEST_CASE(facet_canvas_paint_order_follows_z) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(100.0f, 100.0f);

    Slot low;
    low.anchors = Anchors::fill();
    low.auto_size = false;
    low.z_order = 0.0f;
    Image* low_image = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0xFF0000), low);

    Slot high = low;
    high.z_order = 5.0f;
    Image* high_image = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0x0000FF), high);

    pump(ui);
    const auto& commands = ui.draw_list().commands();
    REQUIRE(commands.size() >= 2);
    // Highest z paints last so it wins visually and in hit testing.
    CHECK(commands.back().brush.color == Color::from_hex(0x0000FF));
    CHECK(commands[commands.size() - 2].brush.color == Color::from_hex(0xFF0000));
    CHECK(near(low_image->geometry().width, 100.0f));
    CHECK(near(high_image->geometry().width, 100.0f));
}

TEST_CASE(facet_box_flex_and_spacing) {
    UiRoot ui;
    auto box = std::make_unique<BoxPanel>(Axis::Horizontal, "root");
    BoxPanel* root = box.get();
    root->set_spacing(10.0f);
    ui.set_root(std::move(box));
    ui.set_viewport(600.0f, 100.0f);

    Slot fixed_slot;
    Image* fixed = add_image(*root, {100.0f, 40.0f}, Color::from_hex(0xFFFFFF), fixed_slot);

    Slot flex_one;
    flex_one.flex = 1.0f;
    Image* one = add_image(*root, {10.0f, 40.0f}, Color::from_hex(0xFFFFFF), flex_one);

    Slot flex_two = flex_one;
    flex_two.flex = 2.0f;
    Image* two = add_image(*root, {10.0f, 40.0f}, Color::from_hex(0xFFFFFF), flex_two);

    pump(ui);

    CHECK(near(fixed->geometry().width, 100.0f));
    CHECK(near(one->geometry().width, (600.0f - 100.0f - 20.0f) / 3.0f));
    CHECK(near(two->geometry().width, 2.0f * (600.0f - 100.0f - 20.0f) / 3.0f));
    CHECK(near(one->geometry().x, 110.0f));
    CHECK(near(two->geometry().x, 110.0f + one->geometry().width + 10.0f));
    // The cross axis stretches to the panel height.
    CHECK(near(fixed->geometry().height, 100.0f));
}

TEST_CASE(facet_box_vertical_layout_and_padding) {
    UiRoot ui;
    auto box = std::make_unique<BoxPanel>(Axis::Vertical, "root");
    BoxPanel* root = box.get();
    ui.set_root(std::move(box));
    ui.set_viewport(300.0f, 200.0f);

    Slot padded;
    padded.padding = Thickness(5.0f, 4.0f, 5.0f, 4.0f);
    padded.horizontal_align = Align::Center;
    Image* first = add_image(*root, {80.0f, 30.0f}, Color::from_hex(0xFFFFFF), padded);
    Image* second = add_image(*root, {60.0f, 20.0f}, Color::from_hex(0xFFFFFF), {});
    pump(ui);

    CHECK(near(first->geometry().y, 4.0f));
    CHECK(near(first->geometry().height, 30.0f));
    CHECK(near(first->geometry().width, 80.0f));
    CHECK(near(first->geometry().x, (300.0f - 80.0f) * 0.5f));
    CHECK(near(second->geometry().y, 38.0f));
}

TEST_CASE(facet_stack_keeps_desired_size) {
    UiRoot ui;
    auto stack = std::make_unique<StackPanel>(Axis::Vertical, "root");
    StackPanel* root = stack.get();
    root->set_spacing(6.0f);
    ui.set_root(std::move(stack));
    ui.set_viewport(400.0f, 300.0f);

    Slot start;
    start.horizontal_align = Align::Start;
    Image* first = add_image(*root, {50.0f, 20.0f}, Color::from_hex(0xFFFFFF), start);
    Slot end;
    end.horizontal_align = Align::End;
    Image* second = add_image(*root, {70.0f, 25.0f}, Color::from_hex(0xFFFFFF), end);
    pump(ui);

    CHECK(first->geometry() == Rect(0.0f, 0.0f, 50.0f, 20.0f));
    CHECK(second->geometry() == Rect(330.0f, 26.0f, 70.0f, 25.0f));
}

TEST_CASE(facet_overlay_alignment) {
    UiRoot ui;
    auto overlay = std::make_unique<Overlay>("root");
    Overlay* root = overlay.get();
    ui.set_root(std::move(overlay));
    ui.set_viewport(600.0f, 200.0f);

    Slot slot;
    slot.horizontal_align = Align::Center;
    slot.vertical_align = Align::End;
    slot.padding = Thickness(10.0f);
    Image* child = add_image(*root, {100.0f, 50.0f}, Color::from_hex(0xFFFFFF), slot);
    pump(ui);

    CHECK(near(child->geometry().x, 10.0f + (580.0f - 100.0f) * 0.5f));
    CHECK(near(child->geometry().y, 10.0f + (180.0f - 50.0f)));
    CHECK(child->geometry() == Rect(250.0f, 140.0f, 100.0f, 50.0f));
}

TEST_CASE(facet_grid_star_fixed_auto_and_span) {
    UiRoot ui;
    auto grid = std::make_unique<GridPanel>("root");
    GridPanel* root = grid.get();
    root->set_columns({GridTrack::fixed(100.0f), GridTrack::star(1.0f), GridTrack::star(2.0f)});
    root->set_rows({GridTrack::fixed(50.0f), GridTrack::star()});
    root->set_spacing(0.0f, 0.0f);
    ui.set_root(std::move(grid));
    ui.set_viewport(600.0f, 200.0f);

    Slot first;
    first.column = 0;
    first.row = 0;
    Image* a = add_image(*root, {20.0f, 20.0f}, Color::from_hex(0xFFFFFF), first);

    Slot second;
    second.column = 1;
    second.row = 0;
    Image* b = add_image(*root, {20.0f, 20.0f}, Color::from_hex(0xFFFFFF), second);

    Slot third;
    third.column = 2;
    third.row = 1;
    Image* c = add_image(*root, {20.0f, 20.0f}, Color::from_hex(0xFFFFFF), third);

    pump(ui);

    CHECK(a->geometry() == Rect(0.0f, 0.0f, 100.0f, 50.0f));
    CHECK(near(b->geometry().x, 100.0f));
    CHECK(near(b->geometry().width, 500.0f / 3.0f));
    CHECK(near(c->geometry().x, 100.0f + 500.0f / 3.0f));
    CHECK(near(c->geometry().width, 1000.0f / 3.0f));
    CHECK(near(c->geometry().y, 50.0f));
    CHECK(near(c->geometry().height, 150.0f));
}

TEST_CASE(facet_grid_auto_tracks_from_content) {
    UiRoot ui;
    auto grid = std::make_unique<GridPanel>("root");
    GridPanel* root = grid.get();
    root->set_columns({GridTrack::auto_size(), GridTrack::star()});
    root->set_rows({GridTrack::auto_size()});
    ui.set_root(std::move(grid));
    ui.set_viewport(300.0f, 100.0f);

    Slot label_slot;
    label_slot.column = 0;
    label_slot.row = 0;
    Image* label = add_image(*root, {75.0f, 18.0f}, Color::from_hex(0xFFFFFF), label_slot);
    Slot value_slot;
    value_slot.column = 1;
    value_slot.row = 0;
    Image* value = add_image(*root, {10.0f, 18.0f}, Color::from_hex(0xFFFFFF), value_slot);

    pump(ui);
    CHECK(near(label->geometry().width, 75.0f));
    CHECK(near(value->geometry().x, 75.0f));
    CHECK(near(value->geometry().width, 225.0f));
}

TEST_CASE(facet_scrollbox_clamps_offset_and_wheel) {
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

    for (int index = 0; index < 3; ++index) {
        add_image(*scroll_box, {80.0f, 50.0f}, Color::from_hex(0xFFFFFF), {});
    }
    pump(ui);

    CHECK(near(scroll_box->viewport_extent(), 100.0f));
    CHECK(near(scroll_box->content_extent(), 150.0f));
    CHECK(near(scroll_box->max_scroll_offset(), 50.0f));

    scroll_box->set_scroll_offset(40.0f);
    pump(ui);
    CHECK(near(scroll_box->scroll_offset(), 40.0f));
    CHECK(near(scroll_box->child_at(0)->geometry().y, -40.0f));

    // Wheel events route through hit testing and bubble to the scroll parent.
    CHECK(ui.pointer_wheel(-1.0f, {50.0f, 50.0f}));
    pump(ui);
    CHECK(near(scroll_box->scroll_offset(), 50.0f));

    scroll_box->scroll_by(-1000.0f);
    CHECK(near(scroll_box->scroll_offset(), 0.0f));
    scroll_box->scroll_by(1000.0f);
    CHECK(near(scroll_box->scroll_offset(), 50.0f));
}

TEST_CASE(facet_scrollbox_hit_test_clips_offscreen_children) {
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

    auto button = std::make_unique<Button>("Offscreen", "offscreen");
    Button* offscreen = button.get();
    scroll_box->add_child(std::move(button), {});
    // Non-interactive images below create enough content to scroll the button
    // entirely above the viewport without becoming hit-test targets themselves.
    for (int index = 0; index < 5; ++index) {
        add_image(*scroll_box, {80.0f, 50.0f}, Color::from_hex(0xFFFFFF), {});
    }
    scroll_box->set_scroll_offset(0.0f);
    pump(ui);

    // The button starts at y=0 and is 38 px high; scroll it above the viewport.
    scroll_box->scroll_by(200.0f);
    pump(ui);
    CHECK(offscreen->geometry().bottom() <= 0.0f);
    CHECK(ui.pointer_down(PointerButton::Left, {20.0f, 20.0f}) == false);
}

TEST_CASE(facet_layout_invalidation_is_incremental) {
    UiRoot ui;
    auto box = std::make_unique<BoxPanel>(Axis::Vertical, "root");
    BoxPanel* root = box.get();
    ui.set_root(std::move(box));
    ui.set_viewport(500.0f, 800.0f);

    TextBlock* text = nullptr;
    for (int index = 0; index < 10; ++index) {
        auto block = std::make_unique<TextBlock>("row " + std::to_string(index), "row");
        if (index == 0) {
            text = block.get();
        }
        root->add_child(std::move(block), {});
    }
    pump(ui, 2);

    const u64 layout_generation = ui.layout_generation();
    const u64 paint_generation = ui.paint_generation();
    root->for_each([](Widget& widget) { widget.reset_debug_counters(); });

    pump(ui, 5);
    CHECK(ui.layout_generation() == layout_generation);
    CHECK(ui.paint_generation() == paint_generation);
    root->for_each([](const Widget& widget) {
        CHECK(widget.measure_calls() == 0);
        CHECK(widget.arrange_calls() == 0);
        CHECK(widget.paint_calls() == 0);
    });

    REQUIRE(text != nullptr);
    text->set_text("a much longer first row");
    pump(ui);
    CHECK(ui.layout_generation() == layout_generation + 1);
    CHECK(ui.paint_generation() > paint_generation);
    CHECK(text->measure_calls() == 1);
}

TEST_CASE(facet_dpi_scales_logical_layout_once) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_dpi_scale(2.0f);
    ui.set_viewport(1280.0f, 720.0f);

    Slot fill;
    fill.anchors = Anchors::fill();
    fill.auto_size = false;
    Image* child = add_image(*root, {1.0f, 1.0f}, Color::from_hex(0xFFFFFF), fill);
    pump(ui);

    CHECK(near(ui.logical_width(), 640.0f));
    CHECK(near(ui.logical_height(), 360.0f));
    CHECK(child->geometry() == Rect(0.0f, 0.0f, 640.0f, 360.0f));
    CHECK(near(ui.draw_list().scale(), 2.0f));
    REQUIRE(!ui.draw_list().commands().empty());
    CHECK(near(ui.draw_list().commands().back().rect.width, 640.0f));
    CHECK(near(ui.draw_list().commands().back().rect.height, 360.0f));

    // Changing DPI forces the cached root measurement to be rebuilt.
    ui.set_dpi_scale(1.0f);
    pump(ui);
    CHECK(near(ui.logical_width(), 1280.0f));
    CHECK(child->geometry() == Rect(0.0f, 0.0f, 1280.0f, 720.0f));
}

TEST_CASE(facet_text_wraps_and_measures) {
    UiRoot ui;
    ui.set_viewport(400.0f, 300.0f);
    auto root = std::make_unique<BoxPanel>(Axis::Vertical, "root");
    BoxPanel* panel = root.get();
    ui.set_root(std::move(root));

    auto block = std::make_unique<TextBlock>("one two three four five six seven eight", "wrapped");
    TextBlock* text = block.get();
    text->set_wrap_width(100.0f);
    panel->add_child(std::move(block), {});
    pump(ui);

    CHECK(text->desired_size().x <= 100.0f + 1.0e-3f);
    CHECK(text->desired_size().y > ui.layout_context().line_height("body", 16.0f));
    CHECK(!ui.draw_list().commands().empty());
}

TEST_CASE(facet_two_hundred_widgets_stay_within_frame_budget) {
    UiRoot ui;
    auto box = std::make_unique<BoxPanel>(Axis::Vertical, "root");
    BoxPanel* root = box.get();
    ui.set_root(std::move(box));
    ui.set_viewport(1280.0f, 720.0f);

    TextBlock* first = nullptr;
    for (int index = 0; index < 200; ++index) {
        auto block = std::make_unique<TextBlock>("widget " + std::to_string(index), "row");
        if (first == nullptr) {
            first = block.get();
        }
        root->add_child(std::move(block), {});
    }
    pump(ui); // Build the caches once.

    const bool measure = test::perf_gate("facet_two_hundred_widgets_stay_within_frame_budget");
    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 60; ++frame) {
        // A single bound value changes, so every frame dirties the box chain.
        first->set_text(frame % 2 == 0 ? "frame even" : "frame odd");
        ui.update(1.0f / 60.0f);
    }
    CHECK(ui.layout_dirty() == false);
    if (measure) {
        const f64 elapsed_ms =
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
        const f64 per_frame = elapsed_ms / 60.0;
        std::printf("    facet: 200 widgets %.3f ms/frame\n", per_frame);
        CHECK(per_frame < 16.6);
    }
}
