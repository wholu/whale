#include "whale/facet/Document.h"

#include "whale/facet/Controls.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace whale::facet {
namespace {

using json::Value;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

f32 to_f32(const Value* value, f32 fallback) {
    return value != nullptr ? value->float_or(fallback) : fallback;
}

std::string to_string(const Value* value, std::string fallback = {}) {
    return value != nullptr ? value->string_or(std::move(fallback)) : fallback;
}

bool to_bool(const Value* value, bool fallback) {
    return value != nullptr ? value->bool_or(fallback) : fallback;
}

Vec2 parse_vec2(const Value* value, Vec2 fallback) {
    if (value == nullptr || !value->is_array() || value->array.size() < 2) {
        return fallback;
    }
    return {value->array[0].float_or(fallback.x), value->array[1].float_or(fallback.y)};
}

Value write_vec2(Vec2 value) {
    Value result = Value::make_array();
    result.array.push_back(Value::make_number(value.x));
    result.array.push_back(Value::make_number(value.y));
    return result;
}

Thickness parse_thickness(const Value* value, Thickness fallback) {
    if (value == nullptr || !value->is_array() || value->array.size() < 4) {
        return fallback;
    }
    return {value->array[0].float_or(fallback.left), value->array[1].float_or(fallback.top),
            value->array[2].float_or(fallback.right), value->array[3].float_or(fallback.bottom)};
}

Value write_thickness(const Thickness& value) {
    Value result = Value::make_array();
    result.array.push_back(Value::make_number(value.left));
    result.array.push_back(Value::make_number(value.top));
    result.array.push_back(Value::make_number(value.right));
    result.array.push_back(Value::make_number(value.bottom));
    return result;
}

Color parse_color(const Value* value, const Color& fallback) {
    if (value == nullptr || !value->is_string()) {
        return fallback;
    }
    std::string text = value->text;
    if (text.empty() || text[0] != '#') {
        return fallback;
    }
    text.erase(text.begin());
    const auto hex = [](char character) -> i32 {
        if (character >= '0' && character <= '9') {
            return character - '0';
        }
        if (character >= 'a' && character <= 'f') {
            return character - 'a' + 10;
        }
        if (character >= 'A' && character <= 'F') {
            return character - 'A' + 10;
        }
        return -1;
    };
    if (text.size() != 6 && text.size() != 8) {
        return fallback;
    }
    i32 channels[4] = {255, 255, 255, 255};
    for (usize index = 0; index < text.size() / 2; ++index) {
        const i32 high = hex(text[index * 2]);
        const i32 low = hex(text[index * 2 + 1]);
        if (high < 0 || low < 0) {
            return fallback;
        }
        channels[index] = high * 16 + low;
    }
    return {static_cast<f32>(channels[0]) / 255.0f, static_cast<f32>(channels[1]) / 255.0f,
            static_cast<f32>(channels[2]) / 255.0f, static_cast<f32>(channels[3]) / 255.0f};
}

std::string write_color(const Color& value) {
    const auto channel = [](f32 component) {
        return static_cast<u32>(std::lround(std::clamp(component, 0.0f, 1.0f) * 255.0f));
    };
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X", channel(value.r), channel(value.g),
                  channel(value.b), channel(value.a));
    return buffer;
}

Align parse_align(const Value* value, Align fallback) {
    const std::string text = to_string(value);
    if (text == "start") {
        return Align::Start;
    }
    if (text == "center") {
        return Align::Center;
    }
    if (text == "end") {
        return Align::End;
    }
    if (text == "stretch") {
        return Align::Stretch;
    }
    return fallback;
}

std::string write_align(Align value) {
    switch (value) {
    case Align::Start:
        return "start";
    case Align::Center:
        return "center";
    case Align::End:
        return "end";
    case Align::Stretch:
        return "stretch";
    }
    return "stretch";
}

Easing parse_easing(const Value* value, Easing fallback) {
    const std::string text = to_string(value);
    if (text == "linear") {
        return Easing::Linear;
    }
    if (text == "in_quad") {
        return Easing::InQuad;
    }
    if (text == "out_quad") {
        return Easing::OutQuad;
    }
    if (text == "in_out_quad") {
        return Easing::InOutQuad;
    }
    if (text == "in_cubic") {
        return Easing::InCubic;
    }
    if (text == "out_cubic") {
        return Easing::OutCubic;
    }
    if (text == "in_out_cubic") {
        return Easing::InOutCubic;
    }
    if (text == "out_back") {
        return Easing::OutBack;
    }
    return fallback;
}

std::string write_easing(Easing value) {
    switch (value) {
    case Easing::Linear:
        return "linear";
    case Easing::InQuad:
        return "in_quad";
    case Easing::OutQuad:
        return "out_quad";
    case Easing::InOutQuad:
        return "in_out_quad";
    case Easing::InCubic:
        return "in_cubic";
    case Easing::OutCubic:
        return "out_cubic";
    case Easing::InOutCubic:
        return "in_out_cubic";
    case Easing::OutBack:
        return "out_back";
    }
    return "linear";
}

std::string parse_visibility(const Value* value, const std::string& fallback = "visible") {
    const std::string text = to_string(value, fallback);
    if (text == "visible" || text == "hit_test_invisible" || text == "self_hit_test_invisible" ||
        text == "hidden" || text == "collapsed") {
        return text;
    }
    return fallback;
}

Visibility visibility_from_string(const std::string& text) {
    if (text == "hit_test_invisible") {
        return Visibility::HitTestInvisible;
    }
    if (text == "self_hit_test_invisible") {
        return Visibility::SelfHitTestInvisible;
    }
    if (text == "hidden") {
        return Visibility::Hidden;
    }
    if (text == "collapsed") {
        return Visibility::Collapsed;
    }
    return Visibility::Visible;
}

std::string visibility_to_string(Visibility value) {
    switch (value) {
    case Visibility::Visible:
        return "visible";
    case Visibility::HitTestInvisible:
        return "hit_test_invisible";
    case Visibility::SelfHitTestInvisible:
        return "self_hit_test_invisible";
    case Visibility::Hidden:
        return "hidden";
    case Visibility::Collapsed:
        return "collapsed";
    }
    return "visible";
}

const Value* find_value(const Value& object, std::string_view key) {
    return object.is_object() ? object.find(key) : nullptr;
}

// --- brushes --------------------------------------------------------------

Brush parse_brush(const Value& value, const std::map<std::string, u64>& textures,
                  const Brush& fallback) {
    if (!value.is_object()) {
        return fallback;
    }
    const std::string kind = to_string(find_value(value, "kind"));
    if (kind == "none") {
        return Brush::none();
    }
    if (kind == "solid") {
        Brush brush = Brush::solid(parse_color(find_value(value, "color"), Color{}),
                                   to_f32(find_value(value, "radius"), 0.0f));
        brush.tile = to_bool(find_value(value, "tile"), false);
        return brush;
    }
    if (kind == "texture" || kind == "nine_slice") {
        u64 handle = 0;
        const Value* texture = find_value(value, "texture");
        if (texture != nullptr && texture->is_string()) {
            const auto iterator = textures.find(texture->text);
            if (iterator != textures.end()) {
                handle = iterator->second;
            }
        } else if (texture != nullptr && texture->is_number()) {
            handle = static_cast<u64>(texture->number);
        }
        const Vec2 size = parse_vec2(find_value(value, "size"), {0.0f, 0.0f});
        const Color color = parse_color(find_value(value, "tint"), Color{});
        if (kind == "nine_slice") {
            Brush brush = Brush::nine_slice(
                handle, size, parse_thickness(find_value(value, "slice"), Thickness{}), color);
            const Value* uv = find_value(value, "uv");
            if (uv != nullptr && uv->is_array() && uv->array.size() >= 4) {
                brush.uv = {uv->array[0].float_or(0.0f), uv->array[1].float_or(0.0f),
                            uv->array[2].float_or(1.0f), uv->array[3].float_or(1.0f)};
            }
            brush.tile = to_bool(find_value(value, "tile"), false);
            return brush;
        }
        Brush brush = Brush::textured(handle, size, color);
        const Value* uv = find_value(value, "uv");
        if (uv != nullptr && uv->is_array() && uv->array.size() >= 4) {
            brush.uv = {uv->array[0].float_or(0.0f), uv->array[1].float_or(0.0f),
                        uv->array[2].float_or(1.0f), uv->array[3].float_or(1.0f)};
        }
        brush.tile = to_bool(find_value(value, "tile"), false);
        return brush;
    }
    return fallback;
}

std::string texture_name(const std::map<std::string, u64>& textures, u64 handle) {
    for (const auto& entry : textures) {
        if (entry.second == handle) {
            return entry.first;
        }
    }
    return {};
}

Value write_brush(const Brush& brush, const std::map<std::string, u64>& textures) {
    Value value = Value::make_object();
    switch (brush.kind) {
    case BrushKind::None:
        value.set("kind", Value::make_string("none"));
        return value;
    case BrushKind::Solid:
        value.set("kind", Value::make_string("solid"));
        value.set("color", Value::make_string(write_color(brush.color)));
        if (brush.corner_radius > 0.0f) {
            value.set("radius", Value::make_number(brush.corner_radius));
        }
        return value;
    case BrushKind::Texture:
    case BrushKind::NineSlice:
        value.set("kind", Value::make_string(brush.kind == BrushKind::NineSlice ? "nine_slice"
                                                                               : "texture"));
        if (brush.texture != 0) {
            const std::string name = texture_name(textures, brush.texture);
            value.set("texture", name.empty() ? Value::make_number(static_cast<f64>(brush.texture))
                                              : Value::make_string(name));
        }
        if (brush.texture_size.x > 0.0f && brush.texture_size.y > 0.0f) {
            value.set("size", write_vec2(brush.texture_size));
        }
        value.set("tint", Value::make_string(write_color(brush.color)));
        if (brush.kind == BrushKind::NineSlice) {
            value.set("slice", write_thickness(brush.slice));
        }
        if (brush.uv != Rect{0.0f, 0.0f, 1.0f, 1.0f}) {
            Value uv = Value::make_array();
            uv.array.push_back(Value::make_number(brush.uv.x));
            uv.array.push_back(Value::make_number(brush.uv.y));
            uv.array.push_back(Value::make_number(brush.uv.width));
            uv.array.push_back(Value::make_number(brush.uv.height));
            value.set("uv", std::move(uv));
        }
        if (brush.tile) {
            value.set("tile", Value::make_bool(true));
        }
        return value;
    }
    return value;
}

// --- styles ---------------------------------------------------------------

VisualStyle parse_visual(const Value* value, const VisualStyle& fallback,
                        const std::map<std::string, u64>& textures) {
    if (value == nullptr || !value->is_object()) {
        return fallback;
    }
    VisualStyle style = fallback;
    if (const Value* background = find_value(*value, "background")) {
        style.background = parse_brush(*background, textures, style.background);
    }
    if (const Value* border = find_value(*value, "border")) {
        style.border = parse_brush(*border, textures, style.border);
    }
    if (const Value* text = find_value(*value, "text_color")) {
        style.text_color = parse_color(text, style.text_color);
    }
    style.border_width = to_f32(find_value(*value, "border_width"), style.border_width);
    style.corner_radius = to_f32(find_value(*value, "corner_radius"), style.corner_radius);
    style.overlay = parse_color(find_value(*value, "overlay"), style.overlay);
    return style;
}

Value write_visual(const VisualStyle& style, const std::map<std::string, u64>& textures) {
    Value value = Value::make_object();
    value.set("background", write_brush(style.background, textures));
    value.set("border", write_brush(style.border, textures));
    value.set("text_color", Value::make_string(write_color(style.text_color)));
    value.set("border_width", Value::make_number(style.border_width));
    value.set("corner_radius", Value::make_number(style.corner_radius));
    if (style.overlay.a > 0.0f) {
        value.set("overlay", Value::make_string(write_color(style.overlay)));
    }
    return value;
}

TextStyle parse_text_style(const Value* value, const TextStyle& fallback) {
    if (value == nullptr || !value->is_object()) {
        return fallback;
    }
    TextStyle style = fallback;
    style.font = to_string(find_value(*value, "font"), style.font);
    style.size = to_f32(find_value(*value, "size"), style.size);
    style.color = parse_color(find_value(*value, "color"), style.color);
    const std::string align = to_string(find_value(*value, "align"));
    if (align == "left") {
        style.align = TextAlign::Left;
    } else if (align == "center") {
        style.align = TextAlign::Center;
    } else if (align == "right") {
        style.align = TextAlign::Right;
    }
    const std::string vertical = to_string(find_value(*value, "vertical"));
    if (vertical == "top") {
        style.vertical_align = TextVerticalAlign::Top;
    } else if (vertical == "center") {
        style.vertical_align = TextVerticalAlign::Center;
    } else if (vertical == "bottom") {
        style.vertical_align = TextVerticalAlign::Bottom;
    }
    style.wrap = to_bool(find_value(*value, "wrap"), style.wrap);
    style.line_spacing = to_f32(find_value(*value, "line_spacing"), style.line_spacing);
    style.letter_spacing = to_f32(find_value(*value, "letter_spacing"), style.letter_spacing);
    style.shadow = to_bool(find_value(*value, "shadow"), style.shadow);
    style.shadow_color = parse_color(find_value(*value, "shadow_color"), style.shadow_color);
    style.shadow_offset = parse_vec2(find_value(*value, "shadow_offset"), style.shadow_offset);
    return style;
}

Value write_text_style(const TextStyle& style) {
    Value value = Value::make_object();
    value.set("font", Value::make_string(style.font));
    value.set("size", Value::make_number(style.size));
    value.set("color", Value::make_string(write_color(style.color)));
    value.set("align", Value::make_string(style.align == TextAlign::Left
                                              ? "left"
                                              : (style.align == TextAlign::Center ? "center" : "right")));
    value.set("vertical", Value::make_string(style.vertical_align == TextVerticalAlign::Top
                                                 ? "top"
                                                 : (style.vertical_align == TextVerticalAlign::Center
                                                        ? "center"
                                                        : "bottom")));
    value.set("wrap", Value::make_bool(style.wrap));
    value.set("line_spacing", Value::make_number(style.line_spacing));
    if (style.letter_spacing != 0.0f) {
        value.set("letter_spacing", Value::make_number(style.letter_spacing));
    }
    if (style.shadow) {
        value.set("shadow", Value::make_bool(true));
        value.set("shadow_color", Value::make_string(write_color(style.shadow_color)));
        value.set("shadow_offset", write_vec2(style.shadow_offset));
    }
    return value;
}

WidgetStyle parse_widget_style(const Value& value, const std::map<std::string, u64>& textures) {
    WidgetStyle style = default_widget_style();
    style.padding = parse_thickness(find_value(value, "padding"), style.padding);
    style.pressed_padding = parse_thickness(find_value(value, "pressed_padding"), style.pressed_padding);
    style.opacity = to_f32(find_value(value, "opacity"), style.opacity);
    style.text = parse_text_style(find_value(value, "text"), style.text);
    style.normal = parse_visual(find_value(value, "normal"), style.normal, textures);
    style.hovered = parse_visual(find_value(value, "hovered"), style.normal, textures);
    style.pressed = parse_visual(find_value(value, "pressed"), style.normal, textures);
    style.disabled = parse_visual(find_value(value, "disabled"), style.normal, textures);
    style.focused = parse_visual(find_value(value, "focused"), style.normal, textures);
    return style;
}

Value write_widget_style(const WidgetStyle& style, const std::map<std::string, u64>& textures) {
    Value value = Value::make_object();
    value.set("padding", write_thickness(style.padding));
    value.set("text", write_text_style(style.text));
    value.set("normal", write_visual(style.normal, textures));
    value.set("hovered", write_visual(style.hovered, textures));
    value.set("pressed", write_visual(style.pressed, textures));
    value.set("disabled", write_visual(style.disabled, textures));
    value.set("focused", write_visual(style.focused, textures));
    if (style.opacity != 1.0f) {
        value.set("opacity", Value::make_number(style.opacity));
    }
    if (style.pressed_padding != Thickness{}) {
        value.set("pressed_padding", write_thickness(style.pressed_padding));
    }
    return value;
}

// --- slots ----------------------------------------------------------------

Slot parse_slot(const Value* value) {
    Slot slot;
    if (value == nullptr || !value->is_object()) {
        return slot;
    }
    if (const Value* anchors = find_value(*value, "anchors");
        anchors != nullptr && anchors->is_array() && anchors->array.size() >= 4) {
        slot.anchors.minimum = {anchors->array[0].float_or(0.0f), anchors->array[1].float_or(0.0f)};
        slot.anchors.maximum = {anchors->array[2].float_or(0.0f), anchors->array[3].float_or(0.0f)};
    }
    if (const Value* offsets = find_value(*value, "offsets");
        offsets != nullptr && offsets->is_array() && offsets->array.size() >= 4) {
        slot.offsets = {offsets->array[0].float_or(0.0f), offsets->array[1].float_or(0.0f),
                        offsets->array[2].float_or(0.0f), offsets->array[3].float_or(0.0f)};
    }
    slot.alignment = parse_vec2(find_value(*value, "alignment"), slot.alignment);
    slot.padding = parse_thickness(find_value(*value, "padding"), slot.padding);
    slot.flex = to_f32(find_value(*value, "flex"), slot.flex);
    slot.horizontal_align = parse_align(find_value(*value, "h_align"), slot.horizontal_align);
    slot.vertical_align = parse_align(find_value(*value, "v_align"), slot.vertical_align);
    slot.row = static_cast<i32>(to_f32(find_value(*value, "row"), static_cast<f32>(slot.row)));
    slot.column = static_cast<i32>(to_f32(find_value(*value, "column"), static_cast<f32>(slot.column)));
    slot.row_span = static_cast<i32>(to_f32(find_value(*value, "row_span"), static_cast<f32>(slot.row_span)));
    slot.column_span =
        static_cast<i32>(to_f32(find_value(*value, "column_span"), static_cast<f32>(slot.column_span)));
    slot.z_order = to_f32(find_value(*value, "z"), slot.z_order);
    slot.auto_size = to_bool(find_value(*value, "auto_size"), slot.auto_size);
    return slot;
}

Value write_slot(const Slot& slot) {
    Value value = Value::make_object();
    Value anchors = Value::make_array();
    anchors.array.push_back(Value::make_number(slot.anchors.minimum.x));
    anchors.array.push_back(Value::make_number(slot.anchors.minimum.y));
    anchors.array.push_back(Value::make_number(slot.anchors.maximum.x));
    anchors.array.push_back(Value::make_number(slot.anchors.maximum.y));
    value.set("anchors", std::move(anchors));
    Value offsets = Value::make_array();
    offsets.array.push_back(Value::make_number(slot.offsets.left));
    offsets.array.push_back(Value::make_number(slot.offsets.top));
    offsets.array.push_back(Value::make_number(slot.offsets.right));
    offsets.array.push_back(Value::make_number(slot.offsets.bottom));
    value.set("offsets", std::move(offsets));
    value.set("alignment", write_vec2(slot.alignment));
    value.set("padding", write_thickness(slot.padding));
    value.set("flex", Value::make_number(slot.flex));
    value.set("h_align", Value::make_string(write_align(slot.horizontal_align)));
    value.set("v_align", Value::make_string(write_align(slot.vertical_align)));
    value.set("row", Value::make_number(slot.row));
    value.set("column", Value::make_number(slot.column));
    value.set("row_span", Value::make_number(slot.row_span));
    value.set("column_span", Value::make_number(slot.column_span));
    value.set("z", Value::make_number(slot.z_order));
    value.set("auto_size", Value::make_bool(slot.auto_size));
    return value;
}

// --- timeline -------------------------------------------------------------

std::shared_ptr<Timeline> parse_timeline(const std::string& name, const Value& value) {
    if (!value.is_object()) {
        return nullptr;
    }
    auto timeline = std::make_shared<Timeline>();
    timeline->name = name;
    timeline->duration = std::max(0.0f, to_f32(find_value(value, "duration"), 0.25f));
    timeline->loop = to_bool(find_value(value, "loop"), false);
    const Value* tracks = find_value(value, "tracks");
    if (tracks != nullptr && tracks->is_array()) {
        for (const Value& track_value : tracks->array) {
            if (!track_value.is_object()) {
                continue;
            }
            AnimationTrack track;
            if (!anim_property_from_name(to_string(find_value(track_value, "property")),
                                          track.property)) {
                continue;
            }
            const Value* keys = find_value(track_value, "keys");
            if (keys != nullptr && keys->is_array()) {
                for (const Value& key_value : keys->array) {
                    Keyframe key;
                    key.time = std::max(0.0f, to_f32(find_value(key_value, "time"), 0.0f));
                    key.value = to_f32(find_value(key_value, "value"), 0.0f);
                    key.easing = parse_easing(find_value(key_value, "easing"), Easing::Linear);
                    track.keys.push_back(key);
                }
            }
            std::sort(track.keys.begin(), track.keys.end(),
                      [](const Keyframe& left, const Keyframe& right) { return left.time < right.time; });
            if (!track.keys.empty()) {
                timeline->tracks.push_back(std::move(track));
            }
        }
    }
    return timeline;
}

Value write_timeline(const Timeline& timeline) {
    Value value = Value::make_object();
    value.set("duration", Value::make_number(timeline.duration));
    value.set("loop", Value::make_bool(timeline.loop));
    Value tracks = Value::make_array();
    for (const AnimationTrack& track : timeline.tracks) {
        Value track_value = Value::make_object();
        track_value.set("property", Value::make_string(anim_property_name(track.property)));
        Value keys = Value::make_array();
        for (const Keyframe& key : track.keys) {
            Value key_value = Value::make_object();
            key_value.set("time", Value::make_number(key.time));
            key_value.set("value", Value::make_number(key.value));
            key_value.set("easing", Value::make_string(write_easing(key.easing)));
            keys.array.push_back(std::move(key_value));
        }
        track_value.set("keys", std::move(keys));
        tracks.array.push_back(std::move(track_value));
    }
    value.set("tracks", std::move(tracks));
    return value;
}

// --- widget tree ----------------------------------------------------------

std::unique_ptr<Widget> make_widget(const std::string& type) {
    if (type == "CanvasPanel") {
        return std::make_unique<CanvasPanel>();
    }
    if (type == "HorizontalBox") {
        return std::make_unique<BoxPanel>(Axis::Horizontal);
    }
    if (type == "VerticalBox") {
        return std::make_unique<BoxPanel>(Axis::Vertical);
    }
    if (type == "HorizontalStack") {
        return std::make_unique<StackPanel>(Axis::Horizontal);
    }
    if (type == "VerticalStack") {
        return std::make_unique<StackPanel>(Axis::Vertical);
    }
    if (type == "Overlay") {
        return std::make_unique<Overlay>();
    }
    if (type == "GridPanel") {
        return std::make_unique<GridPanel>();
    }
    if (type == "ScrollBox") {
        return std::make_unique<ScrollBox>();
    }
    if (type == "TextBlock") {
        return std::make_unique<TextBlock>();
    }
    if (type == "Button") {
        return std::make_unique<Button>();
    }
    if (type == "Image") {
        return std::make_unique<Image>();
    }
    if (type == "Slider") {
        return std::make_unique<Slider>();
    }
    if (type == "Widget") {
        return std::make_unique<Widget>();
    }
    return nullptr;
}

const std::string binding_target_name(BindingTarget target) {
    switch (target) {
    case BindingTarget::Text:
        return "text";
    case BindingTarget::Visibility:
        return "visibility";
    case BindingTarget::Enabled:
        return "enabled";
    case BindingTarget::TextColor:
        return "text_color";
    case BindingTarget::Value:
        return "value";
    }
    return "text";
}

bool parse_binding_target(const std::string& name, BindingTarget& out) {
    if (name == "text") {
        out = BindingTarget::Text;
        return true;
    }
    if (name == "visibility") {
        out = BindingTarget::Visibility;
        return true;
    }
    if (name == "enabled") {
        out = BindingTarget::Enabled;
        return true;
    }
    if (name == "text_color") {
        out = BindingTarget::TextColor;
        return true;
    }
    if (name == "value") {
        out = BindingTarget::Value;
        return true;
    }
    return false;
}

bool parse_widget(const Value& value, const UiDocument& document, Widget& parent,
                  std::string* error);

bool parse_children(const Value& value, const UiDocument& document, Widget& parent,
                    std::string* error) {
    const Value* children = find_value(value, "children");
    if (children == nullptr || !children->is_array()) {
        return true;
    }
    for (const Value& child_value : children->array) {
        if (!child_value.is_object()) {
            return fail(error, "a child entry is not an object");
        }
        if (!parse_widget(child_value, document, parent, error)) {
            return false;
        }
    }
    return true;
}

bool parse_widget(const Value& value, const UiDocument& document, Widget& parent,
                  std::string* error) {
    const std::string type = to_string(find_value(value, "type"));
    std::unique_ptr<Widget> widget = make_widget(type);
    if (widget == nullptr) {
        return fail(error, "unknown widget type '" + type + "'");
    }
    widget->set_name(to_string(find_value(value, "name"), type));
    if (const Value* style_value = find_value(value, "style")) {
        if (style_value->is_string()) {
            const auto iterator = document.styles().find(style_value->text);
            if (iterator == document.styles().end()) {
                return fail(error, "unknown style '" + style_value->text + "'");
            }
            widget->set_style(iterator->second, style_value->text);
        } else if (style_value->is_object()) {
            widget->set_style(parse_widget_style(*style_value, document.textures()));
        }
    }
    widget->set_visibility(
        visibility_from_string(parse_visibility(find_value(value, "visibility"))));
    widget->set_enabled(to_bool(find_value(value, "enabled"), true));
    widget->set_focusable(to_bool(find_value(value, "focusable"), widget->focusable()));
    widget->set_interactive(to_bool(find_value(value, "interactive"), widget->interactive()));
    widget->set_z_order(to_f32(find_value(value, "z"), 0.0f));
    widget->set_clips_children(to_bool(find_value(value, "clipping"), false));
    widget->set_action(to_string(find_value(value, "action")));

    if (type == "TextBlock") {
        static_cast<TextBlock*>(widget.get())->set_text(to_string(find_value(value, "text")));
        if (const Value* wrap = find_value(value, "wrap_width")) {
            static_cast<TextBlock*>(widget.get())->set_wrap_width(wrap->float_or(0.0f));
        }
    } else if (type == "Button") {
        static_cast<Button*>(widget.get())->set_label(to_string(find_value(value, "label")));
    } else if (type == "Image") {
        Image* image = static_cast<Image*>(widget.get());
        if (const Value* brush = find_value(value, "brush")) {
            image->set_brush(parse_brush(*brush, document.textures(), image->brush()));
        }
        const std::string fit = to_string(find_value(value, "fit"), "stretch");
        image->set_fit(fit == "contain"   ? ImageFit::Contain
                       : fit == "cover" ? ImageFit::Cover
                                        : ImageFit::Stretch);
        image->set_preferred_size(parse_vec2(find_value(value, "preferred"),
                                             image->preferred_size()));
    } else if (type == "Slider") {
        Slider* slider = static_cast<Slider*>(widget.get());
        const f32 minimum = to_f32(find_value(value, "min"), 0.0f);
        const f32 maximum = to_f32(find_value(value, "max"), 1.0f);
        slider->set_range(minimum, maximum);
        slider->set_step(to_f32(find_value(value, "step"), 0.0f));
        slider->set_value(to_f32(find_value(value, "value"), minimum));
        slider->set_orientation(to_string(find_value(value, "orientation"), "horizontal") ==
                                        "vertical"
                                    ? Axis::Vertical
                                    : Axis::Horizontal);
        slider->set_preferred_size(
            parse_vec2(find_value(value, "preferred"), slider->preferred_size()));
    } else if (type == "HorizontalBox" || type == "VerticalBox") {
        static_cast<BoxPanel*>(widget.get())
            ->set_spacing(to_f32(find_value(value, "spacing"), 0.0f));
    } else if (type == "HorizontalStack" || type == "VerticalStack") {
        static_cast<StackPanel*>(widget.get())
            ->set_spacing(to_f32(find_value(value, "spacing"), 0.0f));
    } else if (type == "GridPanel") {
        GridPanel* grid = static_cast<GridPanel*>(widget.get());
        grid->set_spacing(to_f32(find_value(value, "column_spacing"), 0.0f),
                          to_f32(find_value(value, "row_spacing"), 0.0f));
        const auto parse_tracks = [](const Value* tracks, std::vector<GridTrack>& out) {
            if (tracks == nullptr || !tracks->is_array()) {
                return;
            }
            out.clear();
            for (const Value& track_value : tracks->array) {
                const std::string kind = to_string(find_value(track_value, "kind"), "star");
                const f32 track_size = to_f32(find_value(track_value, "value"), 1.0f);
                if (kind == "auto") {
                    out.push_back(GridTrack::auto_size());
                } else if (kind == "fixed") {
                    out.push_back(GridTrack::fixed(track_size));
                } else {
                    out.push_back(GridTrack::star(track_size));
                }
            }
        };
        std::vector<GridTrack> columns = grid->columns();
        std::vector<GridTrack> rows = grid->rows();
        parse_tracks(find_value(value, "columns"), columns);
        parse_tracks(find_value(value, "rows"), rows);
        grid->set_columns(std::move(columns));
        grid->set_rows(std::move(rows));
    } else if (type == "ScrollBox") {
        ScrollBox* scroll = static_cast<ScrollBox*>(widget.get());
        scroll->set_orientation(to_string(find_value(value, "orientation"), "vertical") ==
                                        "horizontal"
                                    ? Axis::Horizontal
                                    : Axis::Vertical);
        scroll->set_spacing(to_f32(find_value(value, "spacing"), 0.0f));
        scroll->set_scrollbar_visible(to_bool(find_value(value, "scrollbar"), true));
    }

    if (const Value* bindings = find_value(value, "bind")) {
        if (bindings->is_array()) {
            for (const Value& binding_value : bindings->array) {
                BindingDesc binding;
                if (!parse_binding_target(to_string(find_value(binding_value, "target")),
                                          binding.target)) {
                    return fail(error, "unknown binding target");
                }
                binding.source = to_string(find_value(binding_value, "source"));
                binding.two_way = to_bool(find_value(binding_value, "two_way"), false);
                widget->add_binding(std::move(binding));
            }
        }
    }

    if (const Value* animation = find_value(value, "animation")) {
        AnimationDesc desc;
        if (animation->is_string()) {
            desc.name = animation->text;
        } else if (animation->is_object()) {
            desc.name = to_string(find_value(*animation, "name"));
            desc.loop = to_bool(find_value(*animation, "loop"), false);
            desc.speed = to_f32(find_value(*animation, "speed"), 1.0f);
            desc.autoplay = to_bool(find_value(*animation, "autoplay"), true);
        }
        widget->set_animation_desc(std::move(desc));
    }

    if (!parse_children(value, document, *widget, error)) {
        return false;
    }
    parent.add_child(std::move(widget), parse_slot(find_value(value, "slot")));
    return true;
}

Value write_widget(const Widget& widget, const std::map<std::string, u64>& textures);

Value write_children(const Widget& widget, const std::map<std::string, u64>& textures) {
    Value children = Value::make_array();
    for (usize index = 0; index < widget.child_count(); ++index) {
        const Widget* child = widget.child_at(index);
        if (child == nullptr) {
            continue;
        }
        Value child_value = write_widget(*child, textures);
        child_value.set("slot", write_slot(widget.slot_at(index)));
        children.array.push_back(std::move(child_value));
    }
    return children;
}

Value write_widget(const Widget& widget, const std::map<std::string, u64>& textures) {
    Value value = Value::make_object();
    value.set("type", Value::make_string(widget.kind()));
    value.set("name", Value::make_string(widget.name()));
    if (!widget.style_name().empty()) {
        value.set("style", Value::make_string(widget.style_name()));
    } else {
        value.set("style", write_widget_style(widget.style(), textures));
    }
    value.set("visibility", Value::make_string(visibility_to_string(widget.visibility())));
    value.set("enabled", Value::make_bool(widget.enabled()));
    value.set("focusable", Value::make_bool(widget.focusable()));
    if (widget.interactive() != widget.focusable()) {
        value.set("interactive", Value::make_bool(widget.interactive()));
    }
    if (widget.z_order() != 0.0f) {
        value.set("z", Value::make_number(widget.z_order()));
    }
    if (widget.clips_children()) {
        value.set("clipping", Value::make_bool(true));
    }
    if (!widget.action().empty()) {
        value.set("action", Value::make_string(widget.action()));
    }

    if (widget.kind() == std::string_view("TextBlock")) {
        const auto* text = static_cast<const TextBlock*>(&widget);
        if (!text->text().empty()) {
            value.set("text", Value::make_string(text->text()));
        }
        if (text->wrap_width() > 0.0f) {
            value.set("wrap_width", Value::make_number(text->wrap_width()));
        }
    } else if (widget.kind() == std::string_view("Button")) {
        const auto* button = static_cast<const Button*>(&widget);
        if (!button->label().empty()) {
            value.set("label", Value::make_string(button->label()));
        }
    } else if (widget.kind() == std::string_view("Image")) {
        const auto* image = static_cast<const Image*>(&widget);
        value.set("brush", write_brush(image->brush(), textures));
        value.set("fit", Value::make_string(image->fit() == ImageFit::Contain   ? "contain"
                                            : image->fit() == ImageFit::Cover ? "cover"
                                                                              : "stretch"));
        value.set("preferred", write_vec2(image->preferred_size()));
    } else if (widget.kind() == std::string_view("Slider")) {
        const auto* slider = static_cast<const Slider*>(&widget);
        value.set("min", Value::make_number(slider->minimum()));
        value.set("max", Value::make_number(slider->maximum()));
        value.set("value", Value::make_number(slider->value()));
        value.set("step", Value::make_number(slider->step()));
        value.set("orientation", Value::make_string(slider->orientation() == Axis::Vertical
                                                        ? "vertical"
                                                        : "horizontal"));
        value.set("preferred", write_vec2(slider->preferred_size()));
    } else if (widget.kind() == std::string_view("HorizontalBox") ||
               widget.kind() == std::string_view("VerticalBox")) {
        const auto* box = static_cast<const BoxPanel*>(&widget);
        value.set("spacing", Value::make_number(box->spacing()));
    } else if (widget.kind() == std::string_view("HorizontalStack") ||
               widget.kind() == std::string_view("VerticalStack")) {
        const auto* stack = static_cast<const StackPanel*>(&widget);
        value.set("spacing", Value::make_number(stack->spacing()));
    } else if (widget.kind() == std::string_view("GridPanel")) {
        const auto* grid = static_cast<const GridPanel*>(&widget);
        value.set("column_spacing", Value::make_number(grid->column_spacing()));
        value.set("row_spacing", Value::make_number(grid->row_spacing()));
        const auto write_tracks = [](const std::vector<GridTrack>& tracks) {
            Value result = Value::make_array();
            for (const GridTrack& track : tracks) {
                Value track_value = Value::make_object();
                const char* kind = track.kind == GridTrack::Kind::Auto
                                       ? "auto"
                                       : (track.kind == GridTrack::Kind::Fixed ? "fixed" : "star");
                track_value.set("kind", Value::make_string(kind));
                track_value.set("value", Value::make_number(track.value));
                result.array.push_back(std::move(track_value));
            }
            return result;
        };
        value.set("columns", write_tracks(grid->columns()));
        value.set("rows", write_tracks(grid->rows()));
    } else if (widget.kind() == std::string_view("ScrollBox")) {
        const auto* scroll = static_cast<const ScrollBox*>(&widget);
        value.set("orientation", Value::make_string(scroll->orientation() == Axis::Horizontal
                                                        ? "horizontal"
                                                        : "vertical"));
        value.set("spacing", Value::make_number(scroll->spacing()));
        value.set("scrollbar", Value::make_bool(scroll->scrollbar_visible()));
    }

    if (!widget.bindings().empty()) {
        Value bindings = Value::make_array();
        for (const BindingDesc& binding : widget.bindings()) {
            Value binding_value = Value::make_object();
            binding_value.set("target", Value::make_string(binding_target_name(binding.target)));
            binding_value.set("source", Value::make_string(binding.source));
            if (binding.two_way) {
                binding_value.set("two_way", Value::make_bool(true));
            }
            bindings.array.push_back(std::move(binding_value));
        }
        value.set("bind", std::move(bindings));
    }

    const AnimationDesc& animation = widget.animation_desc();
    if (!animation.name.empty()) {
        Value animation_value = Value::make_object();
        animation_value.set("name", Value::make_string(animation.name));
        animation_value.set("loop", Value::make_bool(animation.loop));
        animation_value.set("speed", Value::make_number(animation.speed));
        animation_value.set("autoplay", Value::make_bool(animation.autoplay));
        value.set("animation", std::move(animation_value));
    }

    if (widget.child_count() > 0) {
        value.set("children", write_children(widget, textures));
    }
    return value;
}

} // namespace

bool UiDocument::load_from_string(std::string_view text, DataContext& constants, std::string* error) {
    Value value;
    if (!json::parse(text, value, error)) {
        return false;
    }
    return from_json(value, constants, error);
}

bool UiDocument::load_from_file(const std::filesystem::path& path, DataContext& constants,
                                std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail(error, "cannot open '" + path.string() + "'");
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    return load_from_string(stream.str(), constants, error);
}

bool UiDocument::from_json(const Value& value, DataContext& constants, std::string* error) {
    if (!value.is_object()) {
        return fail(error, "root value is not an object");
    }
    const std::string format = to_string(find_value(value, "format"));
    if (format != kFormat) {
        return fail(error, "unsupported format '" + format + "'");
    }
    const f64 version = to_f32(find_value(value, "version"), 0.0f);
    if (version != static_cast<f64>(kVersion)) {
        return fail(error, "unsupported version " + std::to_string(static_cast<int>(version)) +
                               "; this build reads version " + std::to_string(kVersion));
    }
    name_ = to_string(find_value(value, "name"), "untitled");
    styles_.clear();
    textures_.clear();
    animations_.clear();
    root_.reset();

    if (const Value* textures = find_value(value, "textures"); textures != nullptr) {
        if (!textures->is_object()) {
            return fail(error, "textures must be an object");
        }
        for (const auto& entry : textures->object) {
            if (entry.second.is_number()) {
                textures_[entry.first] = static_cast<u64>(entry.second.number);
            }
        }
    }
    if (const Value* styles = find_value(value, "styles"); styles != nullptr) {
        if (!styles->is_object()) {
            return fail(error, "styles must be an object");
        }
        for (const auto& entry : styles->object) {
            if (!entry.second.is_object()) {
                return fail(error, "style '" + entry.first + "' is not an object");
            }
            styles_[entry.first] = parse_widget_style(entry.second, textures_);
        }
    }
    if (const Value* animations = find_value(value, "animations"); animations != nullptr) {
        if (!animations->is_object()) {
            return fail(error, "animations must be an object");
        }
        for (const auto& entry : animations->object) {
            if (auto timeline = parse_timeline(entry.first, entry.second)) {
                animations_[entry.first] = std::move(timeline);
            }
        }
    }
    const Value* root_value = find_value(value, "root");
    if (root_value == nullptr || !root_value->is_object()) {
        return fail(error, "missing root widget");
    }

    auto holder = std::make_unique<Widget>("__document_root__");
    if (!parse_widget(*root_value, *this, *holder, error)) {
        return false;
    }
    if (holder->child_count() != 1) {
        return fail(error, "root must contain exactly one widget");
    }
    root_ = holder->remove_child(holder->child_at(0));

    root_->for_each([&constants](Widget& widget) { widget.resolve_bindings(constants); });
    root_->for_each([this](Widget& widget) {
        const AnimationDesc& desc = widget.animation_desc();
        if (desc.name.empty()) {
            return;
        }
        const auto iterator = animations_.find(desc.name);
        if (iterator != animations_.end() && desc.autoplay) {
            widget.play_animation(iterator->second, desc.loop, desc.speed);
        }
    });
    return true;
}

Widget* UiDocument::find(std::string_view name) const {
    return root_ != nullptr ? root_->find_by_name(name) : nullptr;
}

json::Value UiDocument::to_json() const {
    Value value = Value::make_object();
    value.set("format", Value::make_string(kFormat));
    value.set("version", Value::make_number(kVersion));
    value.set("name", Value::make_string(name_));

    Value textures = Value::make_object();
    for (const auto& entry : textures_) {
        textures.set(entry.first, Value::make_number(static_cast<f64>(entry.second)));
    }
    value.set("textures", std::move(textures));

    Value styles = Value::make_object();
    for (const auto& entry : styles_) {
        styles.set(entry.first, write_widget_style(entry.second, textures_));
    }
    value.set("styles", std::move(styles));

    Value animations = Value::make_object();
    for (const auto& entry : animations_) {
        animations.set(entry.first, write_timeline(*entry.second));
    }
    value.set("animations", std::move(animations));

    if (root_ != nullptr) {
        value.set("root", write_widget(*root_, textures_));
    }
    return value;
}

std::string UiDocument::save_to_string() const {
    return json::write(to_json(), 2) + "\n";
}

bool UiDocument::save_to_file(const std::filesystem::path& path, std::string* error) const {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail(error, "cannot write '" + path.string() + "'");
    }
    file << save_to_string();
    if (!file) {
        return fail(error, "write failed for '" + path.string() + "'");
    }
    return true;
}

} // namespace whale::facet
