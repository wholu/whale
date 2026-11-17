#include "whale/game/Settings.h"

#include "whale/game/Json.h"
#include "whale/game/SavePaths.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace whale::game {
namespace {

constexpr const char* kSchema = "whale.settings/1";


// consulted re-adds layers
// when an ini is rebuilt; Whale has no file-backed config layers, so a gate-on
// load snapshots the top-level JSON members as static in-memory values, not
// re-read from disk between saves. Snapshots with a known field's name are the
// "hierarchy re-added it" collision case and are dropped on save.
struct DynamicLayer {
    std::string key;
    json::Value value;
};

bool g_preserve_dynamic_layers = false;
std::vector<DynamicLayer> g_dynamic_layers;
SettingsLayerStats g_layer_stats{};

[[nodiscard]] bool is_known_setting_key(std::string_view key) noexcept {
    return key == "schema" || key == "resolution_scale" || key == "vsync" ||
           key == "mouse_sensitivity" || key == "master_volume" ||
           key == "display_mode" || key == "language";
}

// json::Value holds decoded UTF-8 bytes; a malformed sequence must not reach a
// settings file. Reject overlong forms, surrogates and out-of-range scalars.
[[nodiscard]] bool is_valid_utf8(std::string_view text) noexcept {
    usize offset = 0;
    while (offset < text.size()) {
        const u8 lead = static_cast<u8>(text[offset]);
        if (lead < 0x80u) {
            ++offset;
            continue;
        }
        usize length = 0;
        u32 code_point = 0;
        if (lead >= 0xC2u && lead <= 0xDFu) {
            length = 2;
            code_point = lead & 0x1Fu;
        } else if (lead >= 0xE0u && lead <= 0xEFu) {
            length = 3;
            code_point = lead & 0x0Fu;
        } else if (lead >= 0xF0u && lead <= 0xF4u) {
            length = 4;
            code_point = lead & 0x07u;
        } else {
            return false; // stray continuation, overlong lead or out-of-range lead
        }
        if (offset + length > text.size()) {
            return false;
        }
        for (usize index = 1; index < length; ++index) {
            const u8 continuation = static_cast<u8>(text[offset + index]);
            if ((continuation & 0xC0u) != 0x80u) {
                return false;
            }
            code_point = (code_point << 6) | (continuation & 0x3Fu);
        }
        if ((length == 2 && code_point < 0x80u) || (length == 3 && code_point < 0x800u) ||
            (length == 4 && code_point < 0x10000u) ||
            (code_point >= 0xD800u && code_point <= 0xDFFFu) || code_point > 0x10FFFFu) {
            return false;
        }
        offset += length;
    }
    return true;
}

[[nodiscard]] bool is_representable(const json::Value& value) noexcept {
    switch (value.type()) {
    case json::Value::Type::Null:
    case json::Value::Type::Bool:
        return true;
    case json::Value::Type::Number:
        // The JSON parser already refuses non-finite literals; keep this check
        // so any other source of a retained value cannot write invalid JSON.
        return std::isfinite(value.number_or(0.0));
    case json::Value::Type::String: {
        const std::string text = value.string_or(std::string{});
        return is_valid_utf8(text);
    }
    case json::Value::Type::Array:
        for (const json::Value& element : value.array()) {
            if (!is_representable(element)) {
                return false;
            }
        }
        return true;
    case json::Value::Type::Object:
        for (const auto& [key, member] : value.object()) {
            if (!is_valid_utf8(key) || !is_representable(member)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

} // namespace

void set_settings_dynamic_layer_preservation(bool enabled) noexcept {
    g_preserve_dynamic_layers = enabled;
    if (!enabled) {
        g_dynamic_layers.clear();
        g_layer_stats = {};
    }
}

bool settings_dynamic_layer_preservation_enabled() noexcept {
    return g_preserve_dynamic_layers;
}

SettingsLayerStats settings_layer_stats() noexcept {
    return g_layer_stats;
}

void reset_settings_layer_stats() noexcept {
    g_layer_stats = {};
}

const char* display_mode_name(DisplayMode mode) noexcept {
    switch (mode) {
    case DisplayMode::Windowed:
        return "windowed";
    case DisplayMode::Fullscreen:
        return "fullscreen";
    case DisplayMode::Borderless:
        return "borderless";
    }
    return "windowed";
}

DisplayMode display_mode_from_name(std::string_view name) noexcept {
    if (name == "fullscreen") {
        return DisplayMode::Fullscreen;
    }
    if (name == "borderless") {
        return DisplayMode::Borderless;
    }
    return DisplayMode::Windowed;
}

Settings Settings::defaults() {
    return Settings{};
}

void Settings::clamp() {
    resolution_scale = std::clamp(resolution_scale, 0.35f, 2.0f);
    if (language.empty() || language.size() > 16) {
        language = "en";
    }
    for (const char character : language) {
        const bool ok = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                        (character >= '0' && character <= '9') || character == '-' || character == '_';
        if (!ok) {
            // A language id reaches a file name; keep it boring.
            language = "en";
            break;
        }
    }
    mouse_sensitivity = std::clamp(mouse_sensitivity, 0.1f, 5.0f);
    master_volume = std::clamp(master_volume, 0.0f, 1.0f);
}

std::filesystem::path Settings::default_path() {
    return default_settings_path();
}

bool Settings::load(const std::filesystem::path& path, std::string* error) {
    // Every load starts clean: a refused document (bad schema included) must
    // retain nothing, and a gate-off load must not revive an older snapshot.
    g_dynamic_layers.clear();
    g_layer_stats = {};

    std::string text;
    if (!json::read_text_file(path.string(), text, error)) {
        return false;
    }
    json::Value root;
    if (!json::parse(text, root, error)) {
        return false;
    }
    if (!root.is_object()) {
        if (error != nullptr) {
            *error = "settings root is not an object";
        }
        return false;
    }
    const json::Value* schema = root.find("schema");
    if (schema != nullptr && schema->is_string() && schema->string_or("") != kSchema) {
        if (error != nullptr) {
            *error = "unsupported settings schema '" + schema->string_or("") + "'";
        }
        return false;
    }

    if (g_preserve_dynamic_layers) {
        // Snapshot the whole top layer in document order (including members
        // named after known fields, which save() drops as re-added layers).
        for (const auto& [key, value] : root.object()) {
            g_dynamic_layers.push_back({key, value});
        }
    }

    Settings loaded = defaults();
    if (const json::Value* value = root.find("resolution_scale"); value != nullptr) {
        loaded.resolution_scale = value->f32_or(loaded.resolution_scale);
    }
    if (const json::Value* value = root.find("vsync"); value != nullptr) {
        loaded.vsync = value->boolean_or(loaded.vsync);
    }
    if (const json::Value* value = root.find("mouse_sensitivity"); value != nullptr) {
        loaded.mouse_sensitivity = value->f32_or(loaded.mouse_sensitivity);
    }
    if (const json::Value* value = root.find("master_volume"); value != nullptr) {
        loaded.master_volume = value->f32_or(loaded.master_volume);
    }
    if (const json::Value* value = root.find("display_mode"); value != nullptr) {
        loaded.display_mode = display_mode_from_name(value->string_or("windowed"));
    }
    if (const json::Value* value = root.find("language"); value != nullptr) {
        loaded.language = value->string_or("en");
    }
    loaded.clamp();
    *this = loaded;
    return true;
}

bool Settings::save(const std::filesystem::path& path, std::string* error) const {
    g_layer_stats = {};
    json::Value root = json::Value::make_object();
    root.set("schema", json::Value::make_string(kSchema));
    root.set("resolution_scale", json::Value::make_number(resolution_scale));
    root.set("vsync", json::Value::make_bool(vsync));
    root.set("mouse_sensitivity", json::Value::make_number(mouse_sensitivity));
    root.set("master_volume", json::Value::make_number(master_volume));
    root.set("display_mode", json::Value::make_string(display_mode_name(display_mode)));
    root.set("language", json::Value::make_string(language));

    if (g_preserve_dynamic_layers) {
        std::vector<DynamicLayer> survivors;
        survivors.reserve(g_dynamic_layers.size());
        for (DynamicLayer& layer : g_dynamic_layers) {
            if (is_known_setting_key(layer.key)) {
                // The hierarchy re-adds known fields above; the snapshot copy
                // is dropped permanently so no duplicate can outrank the live
                // value on a later save.
                ++g_layer_stats.conflict_drops;
                continue;
            }
            if (!is_valid_utf8(layer.key) || !is_representable(layer.value)) {
                ++g_layer_stats.rejected_unknowns;
                continue;
            }
            root.set(layer.key, layer.value);
            ++g_layer_stats.preserved_keys;
            survivors.push_back(std::move(layer));
        }
        g_dynamic_layers.swap(survivors);
    } else {
        g_dynamic_layers.clear();
    }
    return json::write_text_file(path.string(), json::stringify(root), error);
}

} // namespace whale::game
