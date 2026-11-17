#include "whale/facet/Controls.h"
#include "whale/facet/DataContext.h"
#include "whale/facet/Document.h"
#include "whale/facet/Json.h"
#include "whale/facet/Panels.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"
#include "test_paths.h"

#include <filesystem>
#include <memory>
#include <string>

using namespace whale;
using namespace whale::facet;

namespace {

const char* kDocument = R"json(
{
  // Authored assets accept comments and trailing commas.
  "format": "whaleui",
  "version": 1,
  "name": "pause_menu",
  "textures": { "icon": 42, },
  "styles": {
    "panel": {
      "padding": [8, 6, 8, 6],
      "text": { "size": 20, "align": "center", "vertical": "center" },
      "normal": {
        "background": { "kind": "solid", "color": "#112233EE", "radius": 6 },
        "border": { "kind": "solid", "color": "#445566FF", "radius": 6 },
        "border_width": 1,
      },
    },
  },
  "animations": {
    "fade": {
      "duration": 1.0,
      "loop": true,
      "tracks": [
        {
          "property": "opacity",
          "keys": [
            { "time": 0.0, "value": 0.0, "easing": "out_cubic" },
            { "time": 1.0, "value": 1.0, "easing": "linear" },
          ],
        },
      ],
    },
  },
  "root": {
    "type": "CanvasPanel",
    "name": "root",
    "children": [
      {
        "type": "TextBlock",
        "name": "label",
        "text": "hello",
        "style": "panel",
        "slot": { "anchors": [0, 0, 1, 1], "offsets": [1, 2, 3, 4], "auto_size": false, "z": 2 },
      },
      {
        "type": "Button",
        "name": "ok",
        "label": "OK",
        "action": "ok",
        "bind": [
          { "target": "visibility", "source": "ui.visible" },
          { "target": "text", "source": "ui.label" },
        ],
        "animation": { "name": "fade", "autoplay": true, "loop": true, "speed": 2.0 },
      },
      {
        "type": "GridPanel",
        "name": "grid",
        "column_spacing": 3,
        "row_spacing": 4,
        "columns": [ { "kind": "fixed", "value": 40 }, { "kind": "star", "value": 2 } ],
        "rows": [ { "kind": "auto" } ],
        "children": [
          { "type": "Image", "name": "icon", "brush": { "kind": "texture", "texture": "icon", "size": [16, 16], "tint": "#FFFFFFFF" },
            "slot": { "row": 0, "column": 1, "row_span": 1, "column_span": 1 } },
        ],
      },
    ],
  },
}
)json";

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(facet_json_accepts_comments_trailing_commas_and_escapes) {
    json::Value value;
    std::string error;
    REQUIRE(json::parse(R"json(
        // a line comment
        {
          "text": "quote \" slash \\ newline \n tab \t",
          /* block comment */
          "list": [1, 2, 3,],
          "flag": true,
        }
    )json",
                       value, &error));
    REQUIRE(value.is_object());
    REQUIRE(value.find("list") != nullptr);
    CHECK(value.find("list")->array.size() == 3);
    CHECK(value.find("flag")->boolean);
    CHECK(value.find("text")->text == "quote \" slash \\ newline \n tab \t");

    json::Value broken;
    CHECK(!json::parse("{ \"a\": }", broken, &error));
    CHECK(!error.empty());
    CHECK(!json::parse("[1, 2", broken, &error));
}

TEST_CASE(facet_json_write_keeps_key_order_and_round_trips) {
    json::Value value = json::Value::make_object();
    value.set("z", json::Value::make_number(1));
    value.set("a", json::Value::make_string("x"));
    value.set("m", json::Value::make_bool(true));
    json::Value array = json::Value::make_array();
    array.array.push_back(json::Value::make_number(1.5));
    array.array.push_back(json::Value::make_null());
    value.set("list", std::move(array));

    const std::string text = json::write(value, 2);
    CHECK(text.find("\"z\"") < text.find("\"a\""));
    json::Value parsed;
    REQUIRE(json::parse(text, parsed));
    REQUIRE(parsed.find("list") != nullptr);
    CHECK(parsed.find("list")->array.size() == 2);
    CHECK(parsed.find("list")->array[0].number == 1.5);
    CHECK(parsed.find("list")->array[1].is_null());
}

TEST_CASE(facet_document_loads_versioned_tree_styles_and_bindings) {
    UiRoot ui;
    ui.set_viewport(800.0f, 600.0f);
    DataContext& constants = ui.data();
    (void)constants.boolean("ui.visible", false);
    (void)constants.string("ui.label", "Bound");

    UiDocument document;
    std::string error;
    REQUIRE(document.load_from_string(kDocument, constants, &error));
    CHECK(error.empty());
    CHECK(document.name() == "pause_menu");
    REQUIRE(document.root() != nullptr);
    CHECK(std::string(document.root()->kind()) == "CanvasPanel");
    CHECK(document.root()->child_count() == 3);
    CHECK(document.textures().at("icon") == 42);
    CHECK(document.styles().size() == 1);
    REQUIRE(document.animations().count("fade") == 1);

    TextBlock* label = static_cast<TextBlock*>(document.find("label"));
    REQUIRE(label != nullptr);
    CHECK(label->text() == "hello");
    CHECK(label->style_name() == "panel");
    CHECK_NEAR(label->style().padding.left, 8.0f, 1.0e-6);
    CHECK_NEAR(label->style().text.size, 20.0f, 1.0e-6);
    CHECK(label->style().text.align == TextAlign::Center);
    CHECK(label->style().normal.background.kind == BrushKind::Solid);
    CHECK(document.root()->slot_at(0).anchors == Anchors::fill());
    CHECK(document.root()->slot_at(0).offsets == Offsets(1.0f, 2.0f, 3.0f, 4.0f));
    CHECK(document.root()->slot_at(0).z_order == 2.0f);
    CHECK(!document.root()->slot_at(0).auto_size);

    Button* ok = static_cast<Button*>(document.find("ok"));
    REQUIRE(ok != nullptr);
    CHECK(ok->label() == "OK");
    CHECK(ok->action() == "ok");
    CHECK(ok->bindings().size() == 2);
    CHECK(ok->bindings()[0].target == BindingTarget::Visibility);
    CHECK(ok->bindings()[0].source == "ui.visible");
    CHECK(ok->bindings()[1].target == BindingTarget::Text);
    CHECK(ok->animation_playing());
    CHECK_NEAR(ok->animation_desc().speed, 2.0f, 1.0e-6);
    CHECK(ok->animation_desc().loop);

    Image* icon = static_cast<Image*>(document.find("icon"));
    REQUIRE(icon != nullptr);
    CHECK(icon->brush().kind == BrushKind::Texture);
    CHECK(icon->brush().texture == 42);
    CHECK_NEAR(icon->brush().texture_size.x, 16.0f, 1.0e-6);
    CHECK_NEAR(icon->brush().texture_size.y, 16.0f, 1.0e-6);

    // Binding resolution is deferred until the first frame so the caller can
    // finish populating the data context.
    ui.set_root(document.take_root());
    ui.update(0.0f);
    CHECK(ok->label() == "Bound");
    CHECK(ok->visibility() == Visibility::Collapsed);
}

TEST_CASE(facet_document_save_load_save_is_stable) {
    DataContext constants;
    UiDocument document;
    REQUIRE(document.load_from_string(kDocument, constants));
    const std::string first = document.save_to_string();
    CHECK(contains(first, "\"format\": \"whaleui\""));
    CHECK(contains(first, "\"version\": 1"));

    UiDocument reloaded;
    std::string error;
    REQUIRE(reloaded.load_from_string(first, constants, &error));
    const std::string second = reloaded.save_to_string();
    CHECK(first == second);
    REQUIRE(reloaded.find("grid") != nullptr);
    CHECK(std::string_view(reloaded.find("grid")->kind()) == "GridPanel");
    const GridPanel* grid = static_cast<const GridPanel*>(reloaded.find("grid"));
    CHECK(grid->columns().size() == 2);
    CHECK(grid->columns()[0].kind == GridTrack::Kind::Fixed);
    CHECK(grid->columns()[1].kind == GridTrack::Kind::Star);
    CHECK_NEAR(grid->columns()[1].value, 2.0f, 1.0e-6);
    CHECK(grid->rows().size() == 1);
    CHECK(grid->rows()[0].kind == GridTrack::Kind::Auto);
}

TEST_CASE(facet_document_saves_and_loads_a_file) {
    const std::filesystem::path path =
        test::process_temp_directory("whale_facet_document_test") / "document.whaleui";
    DataContext constants;
    UiDocument document;
    REQUIRE(document.load_from_string(kDocument, constants));
    std::string error;
    REQUIRE(document.save_to_file(path, &error));
    CHECK(std::filesystem::exists(path));

    UiDocument loaded;
    REQUIRE(loaded.load_from_file(path, constants, &error));
    CHECK(loaded.name() == "pause_menu");
    CHECK(loaded.find("label") != nullptr);
    std::error_code ignored;
    (void)std::filesystem::remove(path, ignored);
    CHECK(!std::filesystem::exists(path));
}

TEST_CASE(facet_document_rejects_bad_format_version_and_types) {
    DataContext constants;
    UiDocument document;
    std::string error;

    CHECK(!document.load_from_string("{}", constants, &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!document.load_from_string(
        R"({"format":"other","version":1,"root":{"type":"Widget"}})", constants, &error));
    CHECK(contains(error, "format"));

    error.clear();
    CHECK(!document.load_from_string(
        R"({"format":"whaleui","version":2,"root":{"type":"Widget"}})", constants, &error));
    CHECK(contains(error, "version"));

    error.clear();
    CHECK(!document.load_from_string(
        R"({"format":"whaleui","version":1,"root":{"type":"UnknownPanel"}})", constants, &error));
    CHECK(contains(error, "unknown widget type"));

    error.clear();
    CHECK(!document.load_from_string(
        R"({"format":"whaleui","version":1,"root":{"type":"Button","style":"missing"}})", constants,
        &error));
    CHECK(contains(error, "unknown style"));

    error.clear();
    CHECK(!document.load_from_string(R"({"format":"whaleui","version":1})", constants, &error));
    CHECK(contains(error, "root"));
}

TEST_CASE(facet_document_timeline_sorts_keys_and_applies_autoplay) {
    DataContext constants;
    const char* text = R"json({
      "format": "whaleui",
      "version": 1,
      "animations": {
        "in": {
          "duration": 1.0,
          "tracks": [
            { "property": "opacity", "keys": [
              { "time": 1.0, "value": 1.0 },
              { "time": 0.0, "value": 0.0 }
            ] }
          ]
        }
      },
      "root": {
        "type": "CanvasPanel",
        "children": [
          { "type": "Image", "name": "fade", "animation": "in" }
        ]
      }
    })json";
    UiDocument document;
    REQUIRE(document.load_from_string(text, constants));
    Widget* image = document.find("fade");
    REQUIRE(image != nullptr);
    CHECK(image->animation_playing());
    const Timeline* timeline = image->animation_state()->timeline().get();
    REQUIRE(timeline != nullptr);
    REQUIRE(timeline->tracks.size() == 1);
    REQUIRE(timeline->tracks[0].keys.size() == 2);
    CHECK_NEAR(timeline->tracks[0].keys[0].time, 0.0f, 1.0e-6);
    CHECK_NEAR(timeline->tracks[0].keys[1].time, 1.0f, 1.0e-6);
    CHECK_NEAR(timeline->sample(0.5f).opacity, 0.5f, 1.0e-5);
}

TEST_CASE(facet_document_round_trips_nine_slice_and_slider_data) {
    DataContext constants;
    const char* text = R"json({
      "format": "whaleui",
      "version": 1,
      "textures": { "frame": 7 },
      "root": {
        "type": "CanvasPanel",
        "children": [
          {
            "type": "Image",
            "name": "frame",
            "brush": { "kind": "nine_slice", "texture": "frame", "size": [64, 64],
                       "slice": [12, 10, 11, 9], "uv": [0, 0, 1, 1],
                       "tint": "#AABBCCDD" },
            "preferred": [120, 80],
            "fit": "contain"
          },
          {
            "type": "Slider",
            "name": "volume",
            "min": -1.0, "max": 3.0, "value": 0.5, "step": 0.25,
            "orientation": "vertical", "preferred": [18, 140],
            "bind": [ { "target": "value", "source": "settings.volume", "two_way": true } ]
          }
        ]
      }
    })json";
    UiDocument document;
    REQUIRE(document.load_from_string(text, constants));
    const Image* image = static_cast<const Image*>(document.find("frame"));
    REQUIRE(image != nullptr);
    CHECK(image->brush().kind == BrushKind::NineSlice);
    CHECK(image->brush().slice == Thickness(12.0f, 10.0f, 11.0f, 9.0f));
    CHECK(image->fit() == ImageFit::Contain);
    CHECK_NEAR(image->preferred_size().x, 120.0f, 1.0e-6);
    CHECK_NEAR(image->preferred_size().y, 80.0f, 1.0e-6);

    const Slider* slider = static_cast<const Slider*>(document.find("volume"));
    REQUIRE(slider != nullptr);
    CHECK_NEAR(slider->minimum(), -1.0f, 1.0e-6);
    CHECK_NEAR(slider->maximum(), 3.0f, 1.0e-6);
    CHECK_NEAR(slider->value(), 0.5f, 1.0e-6);
    CHECK_NEAR(slider->step(), 0.25f, 1.0e-6);
    CHECK(slider->orientation() == Axis::Vertical);
    CHECK_NEAR(slider->preferred_size().x, 18.0f, 1.0e-6);
    CHECK_NEAR(slider->preferred_size().y, 140.0f, 1.0e-6);
    REQUIRE(slider->bindings().size() == 1);
    CHECK(slider->bindings()[0].two_way);

    const std::string saved = document.save_to_string();
    UiDocument reloaded;
    REQUIRE(reloaded.load_from_string(saved, constants));
    const Slider* again = static_cast<const Slider*>(reloaded.find("volume"));
    REQUIRE(again != nullptr);
    CHECK_NEAR(again->step(), 0.25f, 1.0e-6);
    CHECK(again->orientation() == Axis::Vertical);
}
