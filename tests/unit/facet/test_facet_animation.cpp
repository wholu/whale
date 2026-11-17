#include "whale/facet/Animation.h"
#include "whale/facet/Brush.h"
#include "whale/facet/Controls.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

#include <cmath>
#include <memory>

using namespace whale;
using namespace whale::facet;

namespace {

std::shared_ptr<Timeline> fade_timeline(f32 duration = 1.0f) {
    auto timeline = std::make_shared<Timeline>();
    timeline->name = "fade";
    timeline->duration = duration;
    AnimationTrack opacity;
    opacity.property = AnimProperty::Opacity;
    opacity.keys.push_back({0.0f, 0.0f, Easing::Linear});
    opacity.keys.push_back({duration, 1.0f, Easing::OutQuad});
    timeline->tracks.push_back(opacity);
    return timeline;
}

void pump(UiRoot& ui, f32 dt, int frames = 1) {
    for (int frame = 0; frame < frames; ++frame) {
        ui.update(dt);
    }
}

} // namespace

TEST_CASE(facet_easing_curves_are_bounded) {
    CHECK_NEAR(apply_easing(Easing::Linear, 0.5f), 0.5f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::InQuad, 0.5f), 0.25f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::OutQuad, 0.5f), 0.75f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::InOutQuad, 0.5f), 0.5f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::InCubic, 0.5f), 0.125f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::OutCubic, 0.5f), 0.875f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::InOutCubic, 0.5f), 0.5f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::OutBack, 0.0f), 0.0f, 1.0e-6);
    CHECK_NEAR(apply_easing(Easing::OutBack, 1.0f), 1.0f, 1.0e-6);
}

TEST_CASE(facet_track_sampling_and_clamping) {
    AnimationTrack track;
    track.property = AnimProperty::TranslationX;
    track.keys.push_back({0.0f, 0.0f, Easing::Linear});
    track.keys.push_back({1.0f, 10.0f, Easing::Linear});
    track.keys.push_back({2.0f, 20.0f, Easing::Linear});

    CHECK_NEAR(track.sample(-1.0f), 0.0f, 1.0e-6);
    CHECK_NEAR(track.sample(0.0f), 0.0f, 1.0e-6);
    CHECK_NEAR(track.sample(0.5f), 5.0f, 1.0e-6);
    CHECK_NEAR(track.sample(1.5f), 15.0f, 1.0e-6);
    CHECK_NEAR(track.sample(9.0f), 20.0f, 1.0e-6);

    AnimationTrack empty;
    CHECK_NEAR(empty.sample(0.5f), 0.0f, 1.0e-6);
}

TEST_CASE(facet_timeline_sample_marks_present_properties_only) {
    auto timeline = fade_timeline();
    AnimationTrack scale;
    scale.property = AnimProperty::Scale;
    scale.keys.push_back({0.0f, 1.0f, Easing::Linear});
    scale.keys.push_back({1.0f, 1.5f, Easing::Linear});
    timeline->tracks.push_back(scale);

    const AnimationValues values = timeline->sample(0.5f);
    CHECK(values.has(AnimProperty::Opacity));
    CHECK(values.has(AnimProperty::Scale));
    CHECK(!values.has(AnimProperty::Rotation));
    CHECK_NEAR(values.opacity, 0.75f, 1.0e-5);
    CHECK_NEAR(values.scale, 1.25f, 1.0e-5);
}

TEST_CASE(facet_animation_state_play_loop_finish_and_seek) {
    auto timeline = fade_timeline(0.5f);
    AnimationState state(timeline, false, 1.0f);
    state.play();
    CHECK(state.playing());
    CHECK(!state.finished());

    CHECK(state.update(0.25f));
    CHECK_NEAR(state.time(), 0.25f, 1.0e-5);
    CHECK_NEAR(state.values().opacity, 0.75f, 1.0e-5); // OutQuad at t=0.5

    // No change at zero delta.
    CHECK(!state.update(0.0f));

    CHECK(state.update(1.0f));
    CHECK(!state.playing());
    CHECK(state.finished());
    CHECK_NEAR(state.time(), 0.5f, 1.0e-5);
    CHECK_NEAR(state.values().opacity, 1.0f, 1.0e-5);

    state.seek(0.1f);
    CHECK(!state.finished());
    CHECK_NEAR(state.time(), 0.1f, 1.0e-5);

    state.set_speed(2.0f);
    state.resume();
    CHECK(state.update(0.1f));
    CHECK_NEAR(state.time(), 0.3f, 1.0e-5);

    AnimationState looped(timeline, true, 1.0f);
    looped.play();
    looped.update(0.6f);
    CHECK(looped.playing());
    CHECK_NEAR(looped.time(), 0.1f, 1.0e-5);
    CHECK_NEAR(looped.values().opacity, 0.36f, 1.0e-5);

    AnimationState empty(std::make_shared<Timeline>(), false, 1.0f);
    empty.play();
    CHECK(!empty.playing());
}

TEST_CASE(facet_widget_animation_paints_without_relayout) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Slot slot;
    slot.anchors = Anchors::fill();
    slot.auto_size = false;
    auto image = std::make_unique<Image>(Brush::solid(Color::from_hex(0xFFFFFF)), "image");
    Image* widget = image.get();
    root->add_child(std::move(image), slot);
    pump(ui, 1.0f / 60.0f);

    const u64 layout_generation = ui.layout_generation();
    widget->play_animation(fade_timeline(), false, 1.0f);
    CHECK(widget->animation_playing());
    CHECK_NEAR(widget->opacity(), 0.0f, 1.0e-6);

    pump(ui, 0.5f);
    CHECK_NEAR(widget->opacity(), 0.75f, 1.0e-5);
    CHECK(ui.layout_generation() == layout_generation);
    REQUIRE(!ui.draw_list().commands().empty());
    CHECK_NEAR(ui.draw_list().commands().back().opacity, 0.75f, 1.0e-5);

    pump(ui, 0.6f);
    CHECK(!widget->animation_playing());
    CHECK_NEAR(widget->opacity(), 1.0f, 1.0e-5);
    CHECK(ui.layout_generation() == layout_generation);
}

TEST_CASE(facet_widget_transform_animation_moves_paint_only) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(400.0f, 300.0f);

    Slot slot;
    slot.anchors = Anchors::top_left();
    slot.offsets = Offsets::position_size({100.0f, 100.0f}, {50.0f, 50.0f});
    slot.auto_size = false;
    auto image = std::make_unique<Image>(Brush::solid(Color::from_hex(0xFFFFFF)), "image");
    Image* widget = image.get();
    root->add_child(std::move(image), slot);
    pump(ui, 1.0f / 60.0f);

    auto timeline = std::make_shared<Timeline>();
    timeline->duration = 1.0f;
    AnimationTrack move;
    move.property = AnimProperty::TranslationX;
    move.keys.push_back({0.0f, 0.0f, Easing::Linear});
    move.keys.push_back({1.0f, 40.0f, Easing::Linear});
    timeline->tracks.push_back(move);

    const Rect geometry = widget->geometry();
    widget->play_animation(timeline, false, 1.0f);
    pump(ui, 0.5f);
    CHECK(widget->geometry() == geometry); // layout never moves
    REQUIRE(!ui.draw_list().commands().empty());
    CHECK_NEAR(ui.draw_list().commands().back().rect.x, geometry.x + 20.0f, 1.0e-4);
}

TEST_CASE(facet_widget_stop_animation_restores_start_values) {
    UiRoot ui;
    auto canvas = std::make_unique<CanvasPanel>("root");
    CanvasPanel* root = canvas.get();
    ui.set_root(std::move(canvas));
    ui.set_viewport(300.0f, 200.0f);

    auto image = std::make_unique<Image>(Brush::solid(Color::from_hex(0xFFFFFF)), "image");
    Image* widget = image.get();
    root->add_child(std::move(image), {});
    pump(ui, 1.0f / 60.0f);

    widget->play_animation(fade_timeline(), false, 1.0f);
    pump(ui, 0.5f);
    CHECK_NEAR(widget->opacity(), 0.75f, 1.0e-5);
    widget->stop_animation();
    CHECK_NEAR(widget->opacity(), 0.0f, 1.0e-6); // restore to the first key
    CHECK(!widget->animation_playing());
}
