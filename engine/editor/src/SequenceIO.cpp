#include "whale/editor/SequenceIO.h"
#include "whale/core/Array.h"

#include "whale/scene/BinaryStream.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>

namespace whale::editor {
namespace {

// ---------------------------------------------------------------------------
// Deterministic JSON writer
// ---------------------------------------------------------------------------

std::string quote(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (const char character : value) {
        const unsigned char code = static_cast<unsigned char>(character);
        switch (character) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (code < 0x20) {
                static constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[(code >> 4) & 0xF]);
                out.push_back(kHex[code & 0xF]);
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string number(f32 value) {
    if (!std::isfinite(value)) {
        value = 0.0f;
    }
    if (value == 0.0f) {
        return "0";
    }
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                      std::chars_format::general,
                                      std::numeric_limits<f32>::max_digits10);
    if (result.ec != std::errc{}) {
        return "0";
    }
    return std::string(buffer, result.ptr);
}

std::string id_string(u64 value) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (usize index = 0; index < 16; ++index) {
        out[15 - index] = kHex[(value >> (index * 4)) & 0xF];
    }
    return out;
}

const char* interpolation_name(SequenceInterpolation interpolation) {
    switch (interpolation) {
    case SequenceInterpolation::Step:
        return "step";
    case SequenceInterpolation::Linear:
        return "linear";
    case SequenceInterpolation::Cubic:
        return "cubic";
    }
    return "linear";
}

const char* track_kind_name(SequenceTrackKind kind) {
    switch (kind) {
    case SequenceTrackKind::Transform:
        return "transform";
    case SequenceTrackKind::CameraCut:
        return "camera_cut";
    case SequenceTrackKind::Event:
        return "event";
    case SequenceTrackKind::Audio:
        return "audio";
    }
    return "transform";
}

const char* binding_kind_name(SequenceBindingKind kind) {
    return kind == SequenceBindingKind::Camera ? "camera" : "entity";
}

const char* channel_name(usize index) {
    static constexpr const char* kNames[kSequenceTransformChannels] = {
        "location_x", "location_y", "location_z", "rotation_x", "rotation_y", "rotation_z",
        "scale_x",    "scale_y",    "scale_z",
    };
    return index < kSequenceTransformChannels ? kNames[index] : "location_x";
}

void write_keys(std::string& out, const SequenceChannel& channel) {
    out += "[";
    for (usize index = 0; index < channel.keys.size(); ++index) {
        const SequenceScalarKey& key = channel.keys[index];
        if (index != 0) {
            out += ", ";
        }
        out += "{\"tick\": " + std::to_string(key.tick) + ", \"value\": " + number(key.value) +
               ", \"interp\": \"" + interpolation_name(key.interpolation) + "\"";
        if (!key.auto_tangent) {
            out += ", \"auto_tangent\": false, \"tangent\": " + number(key.tangent);
        }
        out += "}";
    }
    out += "]";
}

std::string save_json(const Sequence& sequence) {
    std::string out;
    out += "{\n";
    out += "  \"format\": \"" + std::string(kSequenceJsonFormat) + "\",\n";
    out += "  \"version\": " + std::to_string(kSequenceFormatVersion) + ",\n";
    out += "  \"name\": " + quote(sequence.name) + ",\n";
    out += "  \"tick_resolution\": " + std::to_string(sequence.tick_resolution) + ",\n";
    out += "  \"display_rate\": " + std::to_string(sequence.display_rate) + ",\n";
    out += "  \"duration_ticks\": " + std::to_string(sequence.duration_ticks) + ",\n";
    out += "  \"next_binding_id\": " + std::to_string(sequence.next_binding_id) + ",\n";
    out += "  \"next_track_id\": " + std::to_string(sequence.next_track_id) + ",\n";

    out += "  \"bindings\": [";
    if (!sequence.bindings.empty()) {
        out += "\n";
        for (usize index = 0; index < sequence.bindings.size(); ++index) {
            const SequenceBinding& binding = sequence.bindings[index];
            out += "    {\"id\": \"" + id_string(binding.id) + "\", \"name\": " +
                   quote(binding.name) + ", \"kind\": \"" + binding_kind_name(binding.kind) +
                   "\", \"entity\": " + std::to_string(binding.entity) + "}";
            if (index + 1 != sequence.bindings.size()) {
                out += ",";
            }
            out += "\n";
        }
        out += "  ";
    }
    out += "],\n";

    out += "  \"tracks\": [";
    if (!sequence.tracks.empty()) {
        out += "\n";
        for (usize index = 0; index < sequence.tracks.size(); ++index) {
            const SequenceTrack& track = sequence.tracks[index];
            out += "    {\n";
            out += "      \"id\": \"" + id_string(track.id) + "\",\n";
            out += "      \"kind\": \"" + std::string(track_kind_name(track.kind)) + "\",\n";
            out += "      \"enabled\": " + std::string(track.enabled ? "true" : "false") + ",\n";
            out += "      \"binding\": \"" + id_string(track.binding_id) + "\"";
            switch (track.kind) {
            case SequenceTrackKind::Transform:
                out += ",\n      \"channels\": [\n";
                for (usize channel_index = 0; channel_index < kSequenceTransformChannels;
                     ++channel_index) {
                    const SequenceChannel& channel = track.channels[channel_index];
                    out += "        {\"channel\": \"" + std::string(channel_name(channel_index)) +
                           "\", \"enabled\": " + (channel.enabled ? "true" : "false") +
                           ", \"keys\": ";
                    write_keys(out, channel);
                    out += "}";
                    if (channel_index + 1 != kSequenceTransformChannels) {
                        out += ",";
                    }
                    out += "\n";
                }
                out += "      ]\n";
                break;
            case SequenceTrackKind::CameraCut:
                out += ",\n      \"cuts\": [";
                if (!track.cuts.empty()) {
                    out += "\n";
                    for (usize cut_index = 0; cut_index < track.cuts.size(); ++cut_index) {
                        const SequenceCameraCut& cut = track.cuts[cut_index];
                        out += "        {\"camera\": \"" + id_string(cut.camera_binding) +
                               "\", \"start\": " + std::to_string(cut.start_tick) +
                               ", \"end\": " + std::to_string(cut.end_tick) +
                               ", \"blend\": " + std::to_string(cut.blend_ticks) + "}";
                        if (cut_index + 1 != track.cuts.size()) {
                            out += ",";
                        }
                        out += "\n";
                    }
                    out += "      ";
                }
                out += "]\n";
                break;
            case SequenceTrackKind::Event:
                out += ",\n      \"events\": [";
                if (!track.events.empty()) {
                    out += "\n";
                    for (usize event_index = 0; event_index < track.events.size(); ++event_index) {
                        const SequenceEventKey& event = track.events[event_index];
                        out += "        {\"tick\": " + std::to_string(event.tick) + ", \"name\": " +
                               quote(event.name) + ", \"payload\": " + quote(event.payload) + "}";
                        if (event_index + 1 != track.events.size()) {
                            out += ",";
                        }
                        out += "\n";
                    }
                    out += "      ";
                }
                out += "]\n";
                break;
            case SequenceTrackKind::Audio:
                out += ",\n      \"clips\": [";
                if (!track.clips.empty()) {
                    out += "\n";
                    for (usize clip_index = 0; clip_index < track.clips.size(); ++clip_index) {
                        const SequenceAudioClip& clip = track.clips[clip_index];
                        out += "        {\"start\": " + std::to_string(clip.start_tick) +
                               ", \"duration\": " + std::to_string(clip.duration_ticks) +
                               ", \"asset\": " + quote(clip.asset) + ", \"volume\": " +
                               number(clip.volume) + ", \"pitch\": " + number(clip.pitch) + "}";
                        if (clip_index + 1 != track.clips.size()) {
                            out += ",";
                        }
                        out += "\n";
                    }
                    out += "      ";
                }
                out += "]\n";
                break;
            }
            out += "    }";
            if (index + 1 != sequence.tracks.size()) {
                out += ",";
            }
            out += "\n";
        }
        out += "  ";
    }
    out += "]\n";
    out += "}\n";
    return out;
}

// ---------------------------------------------------------------------------
// Minimal JSON DOM. Only what the sequence schema uses, with duplicate-key and
// trailing-token rejection so a malformed file never partially loads.
// ---------------------------------------------------------------------------

// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;

    // A pair whose second element is JsonValue cannot be instantiated while JsonValue is
    // still incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet:
    // "incomplete type 'std::pair<std::basic_string<char>, JsonValue>' used in type trait
    // expression". The pattern here is the one this module already uses in
    // engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward declaration plus a
    // whale::Array member, which both STLs accept while the element is incomplete.
    // The member and field names stay `object` / `first` / `second`, so no call site changes.
    whale::Array<JsonMember> object;

    // Declared here, defined after JsonMember: iterating the object list needs
    // JsonMember complete, which it is not while JsonValue is still being defined.
    [[nodiscard]] const JsonValue* find(std::string_view key) const;
};
// Defined after JsonValue is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    JsonValue second;
};

const JsonValue* JsonValue::find(std::string_view key) const {
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}


class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    [[nodiscard]] bool parse(JsonValue& out, std::string& error) {
        skip_space();
        if (!parse_value(out, error)) {
            return false;
        }
        skip_space();
        if (position_ != text_.size()) {
            error = "trailing characters after JSON document";
            return false;
        }
        return true;
    }

private:
    void skip_space() {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        if (position_ < text_.size() && text_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    // A sequence document nests six levels (root -> tracks -> keys -> value), so the
    // cap leaves room without letting an authored file recurse the parser off the
    // stack. Parser frames are large and the JsonValue tree is destroyed recursively
    // too, so a few thousand open brackets used to kill the process.
    static constexpr u32 kMaxDepth = 64;

    bool parse_value(JsonValue& out, std::string& error) {
        skip_space();
        if (position_ >= text_.size()) {
            error = "unexpected end of JSON";
            return false;
        }
        const char character = text_[position_];
        if (character == '{' || character == '[') {
            if (depth_ >= kMaxDepth) {
                error = "JSON nesting is too deep";
                return false;
            }
            ++depth_;
            const bool parsed = character == '{' ? parse_object(out, error)
                                                : parse_array(out, error);
            --depth_;
            return parsed;
        }
        if (character == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.string, error);
        }
        if (character == 't') {
            return parse_literal("true", out, true, error);
        }
        if (character == 'f') {
            return parse_literal("false", out, false, error);
        }
        if (character == 'n') {
            return parse_literal("null", out, false, error);
        }
        return parse_number(out, error);
    }

    bool parse_literal(std::string_view literal, JsonValue& out, bool boolean, std::string& error) {
        if (text_.substr(position_, literal.size()) != literal) {
            error = "invalid literal";
            return false;
        }
        position_ += literal.size();
        out.type = boolean ? JsonValue::Type::Bool : JsonValue::Type::Null;
        out.boolean = boolean;
        return true;
    }

    bool parse_object(JsonValue& out, std::string& error) {
        out.type = JsonValue::Type::Object;
        out.object.clear();
        ++position_; // {
        skip_space();
        if (consume('}')) {
            return true;
        }
        while (true) {
            skip_space();
            if (position_ >= text_.size() || text_[position_] != '"') {
                error = "object key must be a string";
                return false;
            }
            std::string key;
            if (!parse_string(key, error)) {
                return false;
            }
            for (const auto& [name, value] : out.object) {
                (void)value;
                if (name == key) {
                    error = "duplicate object key: " + key;
                    return false;
                }
            }
            skip_space();
            if (!consume(':')) {
                error = "expected ':' after object key";
                return false;
            }
            JsonValue value;
            if (!parse_value(value, error)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (consume(',')) {
                continue;
            }
            if (consume('}')) {
                return true;
            }
            error = "expected ',' or '}' in object";
            return false;
        }
    }

    bool parse_array(JsonValue& out, std::string& error) {
        out.type = JsonValue::Type::Array;
        out.array.clear();
        ++position_; // [
        skip_space();
        if (consume(']')) {
            return true;
        }
        while (true) {
            JsonValue value;
            if (!parse_value(value, error)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_space();
            if (consume(',')) {
                continue;
            }
            if (consume(']')) {
                return true;
            }
            error = "expected ',' or ']' in array";
            return false;
        }
    }

    bool parse_string(std::string& out, std::string& error) {
        ++position_; // opening quote
        out.clear();
        while (position_ < text_.size()) {
            const char character = text_[position_++];
            if (character == '"') {
                return true;
            }
            if (static_cast<unsigned char>(character) < 0x20) {
                error = "control character in string";
                return false;
            }
            if (character != '\\') {
                out.push_back(character);
                continue;
            }
            if (position_ >= text_.size()) {
                error = "unterminated escape";
                return false;
            }
            const char escape = text_[position_++];
            switch (escape) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                if (position_ + 4 > text_.size()) {
                    error = "truncated unicode escape";
                    return false;
                }
                u32 code = 0;
                for (int digit = 0; digit < 4; ++digit) {
                    const char hex = text_[position_++];
                    code <<= 4;
                    if (hex >= '0' && hex <= '9') {
                        code |= static_cast<u32>(hex - '0');
                    } else if (hex >= 'a' && hex <= 'f') {
                        code |= static_cast<u32>(hex - 'a' + 10);
                    } else if (hex >= 'A' && hex <= 'F') {
                        code |= static_cast<u32>(hex - 'A' + 10);
                    } else {
                        error = "invalid unicode escape";
                        return false;
                    }
                }
                if (code <= 0x7F) {
                    out.push_back(static_cast<char>(code));
                } else if (code <= 0x7FF) {
                    out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                }
                break;
            }
            default:
                error = "unsupported escape";
                return false;
            }
        }
        error = "unterminated string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& error) {
        const usize start = position_;
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if ((character >= '0' && character <= '9') || character == '-' || character == '+' ||
                character == '.' || character == 'e' || character == 'E') {
                ++position_;
            } else {
                break;
            }
        }
        if (start == position_) {
            error = "expected a value";
            return false;
        }
        double value = 0.0;
        const auto result =
            std::from_chars(text_.data() + start, text_.data() + position_, value,
                            std::chars_format::general);
        if (result.ec != std::errc{} || result.ptr != text_.data() + position_) {
            error = "invalid number";
            return false;
        }
        out.type = JsonValue::Type::Number;
        out.number = value;
        return true;
    }

    std::string_view text_;
    usize position_ = 0;
    u32 depth_ = 0;
};

bool read_string(const JsonValue& object, std::string_view key, std::string& out,
                 std::string& error, bool required = true) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        if (required) {
            error = "missing field: " + std::string(key);
        }
        return !required;
    }
    if (value->type != JsonValue::Type::String) {
        error = "field is not a string: " + std::string(key);
        return false;
    }
    out = value->string;
    return true;
}

bool read_i64(const JsonValue& object, std::string_view key, i64& out, std::string& error,
              bool required = true) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        if (required) {
            error = "missing field: " + std::string(key);
        }
        return !required;
    }
    if (value->type != JsonValue::Type::Number || !std::isfinite(value->number)) {
        error = "field is not a number: " + std::string(key);
        return false;
    }
    if (value->number < static_cast<double>(std::numeric_limits<i64>::min()) ||
        value->number > static_cast<double>(std::numeric_limits<i64>::max())) {
        error = "integer out of range: " + std::string(key);
        return false;
    }
    out = static_cast<i64>(value->number);
    return true;
}

bool read_u64(const JsonValue& object, std::string_view key, u64& out, std::string& error,
              bool required = true) {
    i64 value = 0;
    if (!read_i64(object, key, value, error, required)) {
        return false;
    }
    if (value < 0) {
        error = "field is negative: " + std::string(key);
        return false;
    }
    out = static_cast<u64>(value);
    return true;
}

bool read_u32(const JsonValue& object, std::string_view key, u32& out, std::string& error,
              bool required = true) {
    u64 value = 0;
    if (!read_u64(object, key, value, error, required)) {
        return false;
    }
    if (value > std::numeric_limits<u32>::max()) {
        error = "field is too large: " + std::string(key);
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

bool read_f32(const JsonValue& object, std::string_view key, f32& out, std::string& error,
              bool required = true) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        if (required) {
            error = "missing field: " + std::string(key);
        }
        return !required;
    }
    if (value->type != JsonValue::Type::Number || !std::isfinite(value->number)) {
        error = "field is not a finite number: " + std::string(key);
        return false;
    }
    out = static_cast<f32>(value->number);
    return true;
}

bool read_bool(const JsonValue& object, std::string_view key, bool& out, std::string& error,
               bool required = true) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        if (required) {
            error = "missing field: " + std::string(key);
        }
        return !required;
    }
    if (value->type != JsonValue::Type::Bool) {
        error = "field is not a boolean: " + std::string(key);
        return false;
    }
    out = value->boolean;
    return true;
}

bool read_id(const JsonValue& object, std::string_view key, u64& out, std::string& error) {
    std::string text;
    if (!read_string(object, key, text, error)) {
        return false;
    }
    if (text.empty() || text.size() > 16) {
        error = "invalid id: " + std::string(key);
        return false;
    }
    u64 value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        error = "invalid id: " + std::string(key);
        return false;
    }
    out = value;
    return true;
}

bool parse_interpolation(const std::string& text, SequenceInterpolation& out) {
    if (text == "step") {
        out = SequenceInterpolation::Step;
    } else if (text == "linear") {
        out = SequenceInterpolation::Linear;
    } else if (text == "cubic") {
        out = SequenceInterpolation::Cubic;
    } else {
        return false;
    }
    return true;
}

bool read_keys(const JsonValue& value, SequenceChannel& channel, std::string& error,
               i64 duration) {
    if (value.type != JsonValue::Type::Array) {
        error = "keys is not an array";
        return false;
    }
    for (const JsonValue& entry : value.array) {
        if (entry.type != JsonValue::Type::Object) {
            error = "key is not an object";
            return false;
        }
        SequenceScalarKey key;
        if (!read_i64(entry, "tick", key.tick, error) || key.tick < 0) {
            if (error.empty()) {
                error = "key tick is negative";
            }
            return false;
        }
        if (key.tick > duration) {
            error = "key tick exceeds duration";
            return false;
        }
        if (!read_f32(entry, "value", key.value, error)) {
            return false;
        }
        std::string interpolation;
        if (!read_string(entry, "interp", interpolation, error) ||
            !parse_interpolation(interpolation, key.interpolation)) {
            if (error.empty()) {
                error = "invalid interpolation";
            }
            return false;
        }
        if (!read_bool(entry, "auto_tangent", key.auto_tangent, error, false)) {
            return false;
        }
        if (!read_f32(entry, "tangent", key.tangent, error, false)) {
            return false;
        }
        channel.keys.push_back(key);
    }
    return true;
}

bool parse_binding(const JsonValue& value, SequenceBinding& binding, std::string& error) {
    if (value.type != JsonValue::Type::Object) {
        error = "binding is not an object";
        return false;
    }
    if (!read_id(value, "id", binding.id, error) ||
        !read_string(value, "name", binding.name, error)) {
        return false;
    }
    if (binding.id == 0) {
        error = "binding id must be nonzero";
        return false;
    }
    std::string kind;
    if (!read_string(value, "kind", kind, error)) {
        return false;
    }
    if (kind == "camera") {
        binding.kind = SequenceBindingKind::Camera;
    } else if (kind == "entity") {
        binding.kind = SequenceBindingKind::Entity;
    } else {
        error = "invalid binding kind";
        return false;
    }
    u32 entity = 0;
    if (!read_u32(value, "entity", entity, error)) {
        return false;
    }
    binding.entity = static_cast<Entity>(entity);
    return true;
}

bool parse_track(const JsonValue& value, SequenceTrack& track, std::string& error,
                 i64 duration) {
    if (value.type != JsonValue::Type::Object) {
        error = "track is not an object";
        return false;
    }
    if (!read_id(value, "id", track.id, error) ||
        !read_id(value, "binding", track.binding_id, error) ||
        !read_bool(value, "enabled", track.enabled, error)) {
        return false;
    }
    if (track.id == 0) {
        error = "track id must be nonzero";
        return false;
    }
    std::string kind;
    if (!read_string(value, "kind", kind, error)) {
        return false;
    }
    if (kind == "transform") {
        track.kind = SequenceTrackKind::Transform;
    } else if (kind == "camera_cut") {
        track.kind = SequenceTrackKind::CameraCut;
    } else if (kind == "event") {
        track.kind = SequenceTrackKind::Event;
    } else if (kind == "audio") {
        track.kind = SequenceTrackKind::Audio;
    } else {
        error = "invalid track kind";
        return false;
    }

    const JsonValue* payload = value.find(track_kind_name(track.kind));
    if (payload == nullptr) {
        // Transform tracks use "channels"; the other kinds use plural array names.
        if (track.kind == SequenceTrackKind::CameraCut) {
            payload = value.find("cuts");
        } else if (track.kind == SequenceTrackKind::Event) {
            payload = value.find("events");
        } else if (track.kind == SequenceTrackKind::Audio) {
            payload = value.find("clips");
        } else {
            payload = value.find("channels");
        }
    }
    if (payload == nullptr) {
        error = "track payload is missing";
        return false;
    }

    switch (track.kind) {
    case SequenceTrackKind::Transform: {
        if (payload->type != JsonValue::Type::Array) {
            error = "channels is not an array";
            return false;
        }
        for (const JsonValue& entry : payload->array) {
            if (entry.type != JsonValue::Type::Object) {
                error = "channel is not an object";
                return false;
            }
            std::string name;
            if (!read_string(entry, "channel", name, error)) {
                return false;
            }
            usize channel_index = kSequenceTransformChannels;
            for (usize index = 0; index < kSequenceTransformChannels; ++index) {
                if (name == channel_name(index)) {
                    channel_index = index;
                    break;
                }
            }
            if (channel_index == kSequenceTransformChannels) {
                error = "unknown transform channel: " + name;
                return false;
            }
            SequenceChannel& channel = track.channels[channel_index];
            if (!read_bool(entry, "enabled", channel.enabled, error)) {
                return false;
            }
            const JsonValue* keys = entry.find("keys");
            if (keys == nullptr) {
                error = "channel keys are missing";
                return false;
            }
            if (!read_keys(*keys, channel, error, duration)) {
                return false;
            }
        }
        break;
    }
    case SequenceTrackKind::CameraCut: {
        if (payload->type != JsonValue::Type::Array) {
            error = "cuts is not an array";
            return false;
        }
        for (const JsonValue& entry : payload->array) {
            if (entry.type != JsonValue::Type::Object) {
                error = "cut is not an object";
                return false;
            }
            SequenceCameraCut cut;
            i64 blend = 0;
            if (!read_id(entry, "camera", cut.camera_binding, error) ||
                !read_i64(entry, "start", cut.start_tick, error) ||
                !read_i64(entry, "end", cut.end_tick, error) ||
                !read_i64(entry, "blend", blend, error)) {
                return false;
            }
            if (cut.start_tick < 0 || cut.end_tick <= cut.start_tick || blend < 0 ||
                cut.end_tick > duration || cut.camera_binding == 0) {
                error = "invalid camera cut range";
                return false;
            }
            cut.blend_ticks = blend;
            track.cuts.push_back(cut);
        }
        break;
    }
    case SequenceTrackKind::Event: {
        if (payload->type != JsonValue::Type::Array) {
            error = "events is not an array";
            return false;
        }
        for (const JsonValue& entry : payload->array) {
            if (entry.type != JsonValue::Type::Object) {
                error = "event is not an object";
                return false;
            }
            SequenceEventKey event;
            if (!read_i64(entry, "tick", event.tick, error) ||
                !read_string(entry, "name", event.name, error) ||
                !read_string(entry, "payload", event.payload, error)) {
                return false;
            }
            if (event.tick < 0 || event.tick > duration) {
                error = "event tick outside sequence";
                return false;
            }
            track.events.push_back(std::move(event));
        }
        break;
    }
    case SequenceTrackKind::Audio: {
        if (payload->type != JsonValue::Type::Array) {
            error = "clips is not an array";
            return false;
        }
        for (const JsonValue& entry : payload->array) {
            if (entry.type != JsonValue::Type::Object) {
                error = "clip is not an object";
                return false;
            }
            SequenceAudioClip clip;
            if (!read_i64(entry, "start", clip.start_tick, error) ||
                !read_i64(entry, "duration", clip.duration_ticks, error) ||
                !read_string(entry, "asset", clip.asset, error) ||
                !read_f32(entry, "volume", clip.volume, error) ||
                !read_f32(entry, "pitch", clip.pitch, error)) {
                return false;
            }
            if (clip.start_tick < 0 || clip.duration_ticks < 0 ||
                clip.start_tick > duration || clip.pitch <= 0.0f) {
                error = "invalid audio clip";
                return false;
            }
            track.clips.push_back(std::move(clip));
        }
        break;
    }
    }
    return true;
}

bool parse_json(Sequence& sequence, std::string_view text, std::string& error) {
    JsonValue root;
    JsonParser parser(text);
    if (!parser.parse(root, error)) {
        return false;
    }
    if (root.type != JsonValue::Type::Object) {
        error = "root is not an object";
        return false;
    }
    std::string format;
    if (!read_string(root, "format", format, error)) {
        return false;
    }
    if (format != kSequenceJsonFormat) {
        error = "not an whalesequence document";
        return false;
    }
    u32 version = 0;
    if (!read_u32(root, "version", version, error)) {
        return false;
    }
    if (version != kSequenceFormatVersion) {
        error = "unsupported sequence version: " + std::to_string(version);
        return false;
    }

    Sequence parsed;
    if (!read_string(root, "name", parsed.name, error) ||
        !read_u32(root, "tick_resolution", parsed.tick_resolution, error) ||
        !read_u32(root, "display_rate", parsed.display_rate, error) ||
        !read_i64(root, "duration_ticks", parsed.duration_ticks, error) ||
        !read_u64(root, "next_binding_id", parsed.next_binding_id, error) ||
        !read_u64(root, "next_track_id", parsed.next_track_id, error)) {
        return false;
    }
    if (parsed.tick_resolution != kSequenceTickResolution) {
        error = "unsupported tick resolution";
        return false;
    }
    if (parsed.display_rate == 0 || parsed.display_rate > 240) {
        error = "invalid display rate";
        return false;
    }
    if (parsed.duration_ticks < 0) {
        error = "negative duration";
        return false;
    }

    const JsonValue* bindings = root.find("bindings");
    if (bindings == nullptr || bindings->type != JsonValue::Type::Array) {
        error = "bindings array is missing";
        return false;
    }
    for (const JsonValue& entry : bindings->array) {
        SequenceBinding binding;
        if (!parse_binding(entry, binding, error)) {
            return false;
        }
        if (sequence_find_binding(parsed, binding.id) != nullptr) {
            error = "duplicate binding id";
            return false;
        }
        parsed.bindings.push_back(std::move(binding));
    }

    const JsonValue* tracks = root.find("tracks");
    if (tracks == nullptr || tracks->type != JsonValue::Type::Array) {
        error = "tracks array is missing";
        return false;
    }
    for (const JsonValue& entry : tracks->array) {
        SequenceTrack track;
        if (!parse_track(entry, track, error, parsed.duration_ticks)) {
            return false;
        }
        if (sequence_find_track(parsed, track.id) != nullptr) {
            error = "duplicate track id";
            return false;
        }
        parsed.tracks.push_back(std::move(track));
    }

    if (parsed.next_binding_id == 0 || parsed.next_track_id == 0) {
        error = "next ids must be nonzero";
        return false;
    }
    for (const SequenceBinding& binding : parsed.bindings) {
        if (binding.id >= parsed.next_binding_id) {
            error = "next_binding_id is behind an existing binding";
            return false;
        }
    }
    for (const SequenceTrack& track : parsed.tracks) {
        if (track.id >= parsed.next_track_id) {
            error = "next_track_id is behind an existing track";
            return false;
        }
        const bool needs_binding = track.kind == SequenceTrackKind::Transform;
        if (needs_binding && sequence_find_binding(parsed, track.binding_id) == nullptr) {
            error = "track references an unknown binding";
            return false;
        }
        if (track.kind == SequenceTrackKind::CameraCut) {
            for (const SequenceCameraCut& cut : track.cuts) {
                if (sequence_find_binding(parsed, cut.camera_binding) == nullptr) {
                    error = "camera cut references an unknown binding";
                    return false;
                }
            }
        }
    }

    sequence_sort(parsed);
    sequence = std::move(parsed);
    return true;
}

// ---------------------------------------------------------------------------
// Cooked binary
// ---------------------------------------------------------------------------

void write_keys(BinaryWriter& writer, const SequenceChannel& channel) {
    writer.write_u32(static_cast<u32>(channel.keys.size()));
    for (const SequenceScalarKey& key : channel.keys) {
        writer.write_u64(static_cast<u64>(key.tick));
        writer.write_f32(key.value);
        writer.write_u8(static_cast<u8>(key.interpolation));
        writer.write_u8(key.auto_tangent ? 1u : 0u);
        writer.write_f32(key.tangent);
    }
}

bool read_keys(BinaryReader& reader, SequenceChannel& channel) {
    u32 count = 0;
    if (!reader.read_u32(count)) {
        return false;
    }
    if (count > reader.remaining() / 18 + 1) {
        return false;
    }
    channel.keys.reserve(count);
    for (u32 index = 0; index < count; ++index) {
        SequenceScalarKey key;
        u64 tick = 0;
        u8 interpolation = 0;
        u8 auto_tangent = 0;
        if (!reader.read_u64(tick) || !reader.read_f32(key.value) ||
            !reader.read_u8(interpolation) || !reader.read_u8(auto_tangent) ||
            !reader.read_f32(key.tangent)) {
            return false;
        }
        key.tick = static_cast<i64>(tick);
        if (key.tick < 0 || interpolation > static_cast<u8>(SequenceInterpolation::Cubic)) {
            return false;
        }
        key.interpolation = static_cast<SequenceInterpolation>(interpolation);
        key.auto_tangent = auto_tangent != 0;
        channel.keys.push_back(key);
    }
    return true;
}

} // namespace

std::string save_sequence_json(const Sequence& sequence) {
    Sequence sorted = sequence;
    sequence_sort(sorted);
    return save_json(sorted);
}

bool load_sequence_json(Sequence& sequence, std::string_view json, std::string* error) {
    std::string message;
    Sequence parsed;
    if (!parse_json(parsed, json, message)) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    sequence = std::move(parsed);
    return true;
}

std::vector<u8> save_sequence_cooked(const Sequence& sequence_value) {
    Sequence sequence = sequence_value;
    sequence_sort(sequence);
    BinaryWriter writer;
    writer.write_bytes(kSequenceCookedMagic.data(), kSequenceCookedMagic.size());
    writer.write_u16(kSequenceCookedVersion);
    writer.write_u16(0);
    writer.write_u32(sequence.tick_resolution);
    writer.write_u32(sequence.display_rate);
    writer.write_u64(static_cast<u64>(sequence.duration_ticks));
    writer.write_u64(sequence.next_binding_id);
    writer.write_u64(sequence.next_track_id);
    writer.write_string(sequence.name);

    writer.write_u32(static_cast<u32>(sequence.bindings.size()));
    for (const SequenceBinding& binding : sequence.bindings) {
        writer.write_u64(binding.id);
        writer.write_u8(static_cast<u8>(binding.kind));
        writer.write_u32(binding.entity);
        writer.write_string(binding.name);
    }

    writer.write_u32(static_cast<u32>(sequence.tracks.size()));
    for (const SequenceTrack& track : sequence.tracks) {
        writer.write_u64(track.id);
        writer.write_u8(static_cast<u8>(track.kind));
        writer.write_u8(track.enabled ? 1u : 0u);
        writer.write_u64(track.binding_id);
        switch (track.kind) {
        case SequenceTrackKind::Transform:
            for (const SequenceChannel& channel : track.channels) {
                writer.write_u8(channel.enabled ? 1u : 0u);
                write_keys(writer, channel);
            }
            break;
        case SequenceTrackKind::CameraCut:
            writer.write_u32(static_cast<u32>(track.cuts.size()));
            for (const SequenceCameraCut& cut : track.cuts) {
                writer.write_u64(cut.camera_binding);
                writer.write_u64(static_cast<u64>(cut.start_tick));
                writer.write_u64(static_cast<u64>(cut.end_tick));
                writer.write_u64(static_cast<u64>(cut.blend_ticks));
            }
            break;
        case SequenceTrackKind::Event:
            writer.write_u32(static_cast<u32>(track.events.size()));
            for (const SequenceEventKey& event : track.events) {
                writer.write_u64(static_cast<u64>(event.tick));
                writer.write_string(event.name);
                writer.write_string(event.payload);
            }
            break;
        case SequenceTrackKind::Audio:
            writer.write_u32(static_cast<u32>(track.clips.size()));
            for (const SequenceAudioClip& clip : track.clips) {
                writer.write_u64(static_cast<u64>(clip.start_tick));
                writer.write_u64(static_cast<u64>(clip.duration_ticks));
                writer.write_string(clip.asset);
                writer.write_f32(clip.volume);
                writer.write_f32(clip.pitch);
            }
            break;
        }
    }
    return writer.data();
}

bool load_sequence_cooked(Sequence& sequence, std::span<const u8> data, std::string* error) {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (data.size() < kSequenceCookedMagic.size() + 4) {
        return fail("cooked sequence is truncated");
    }
    for (usize index = 0; index < kSequenceCookedMagic.size(); ++index) {
        if (data[index] != kSequenceCookedMagic[index]) {
            return fail("not a cooked sequence (bad magic)");
        }
    }
    BinaryReader reader(data.subspan(kSequenceCookedMagic.size()));
    u16 version = 0;
    u16 reserved = 0;
    Sequence parsed;
    if (!reader.read_u16(version) || version != kSequenceCookedVersion ||
        !reader.read_u16(reserved) ||
        !reader.read_u32(parsed.tick_resolution) ||
        !reader.read_u32(parsed.display_rate)) {
        return fail("unsupported cooked sequence version");
    }
    (void)reserved;
    u64 duration = 0;
    if (!reader.read_u64(duration) || duration > static_cast<u64>(std::numeric_limits<i64>::max()) ||
        !reader.read_u64(parsed.next_binding_id) || !reader.read_u64(parsed.next_track_id)) {
        return fail("truncated cooked sequence header");
    }
    parsed.duration_ticks = static_cast<i64>(duration);
    auto read_string = [&reader](std::string& out) {
        u32 length = 0;
        if (!reader.read_u32(length)) {
            return false;
        }
        const std::span<const u8> bytes = reader.take(length);
        if (bytes.size() != length) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    };
    if (!read_string(parsed.name)) {
        return fail("truncated sequence name");
    }
    if (parsed.tick_resolution != kSequenceTickResolution || parsed.display_rate == 0 ||
        parsed.display_rate > 240 || parsed.duration_ticks < 0) {
        return fail("invalid cooked sequence header");
    }

    u32 binding_count = 0;
    if (!reader.read_u32(binding_count) || binding_count > reader.remaining() / 21 + 1) {
        return fail("invalid binding count");
    }
    for (u32 index = 0; index < binding_count; ++index) {
        SequenceBinding binding;
        u8 kind = 0;
        u32 entity = 0;
        if (!reader.read_u64(binding.id) || !reader.read_u8(kind) ||
            !reader.read_u32(entity) || !read_string(binding.name) ||
            kind > static_cast<u8>(SequenceBindingKind::Camera)) {
            return fail("truncated binding");
        }
        if (binding.id == 0 || sequence_find_binding(parsed, binding.id) != nullptr) {
            return fail("invalid binding id");
        }
        binding.kind = static_cast<SequenceBindingKind>(kind);
        binding.entity = entity;
        parsed.bindings.push_back(std::move(binding));
    }

    u32 track_count = 0;
    if (!reader.read_u32(track_count) || track_count > reader.remaining() / 18 + 1) {
        return fail("invalid track count");
    }
    for (u32 index = 0; index < track_count; ++index) {
        SequenceTrack track;
        u8 kind = 0;
        u8 enabled = 0;
        if (!reader.read_u64(track.id) || !reader.read_u8(kind) ||
            !reader.read_u8(enabled) || !reader.read_u64(track.binding_id) ||
            kind > static_cast<u8>(SequenceTrackKind::Audio)) {
            return fail("truncated track");
        }
        if (track.id == 0 || sequence_find_track(parsed, track.id) != nullptr) {
            return fail("invalid track id");
        }
        track.kind = static_cast<SequenceTrackKind>(kind);
        track.enabled = enabled != 0;
        switch (track.kind) {
        case SequenceTrackKind::Transform:
            for (SequenceChannel& channel : track.channels) {
                u8 channel_enabled = 0;
                if (!reader.read_u8(channel_enabled) || !read_keys(reader, channel)) {
                    return fail("truncated transform track");
                }
                channel.enabled = channel_enabled != 0;
            }
            break;
        case SequenceTrackKind::CameraCut: {
            u32 count = 0;
            if (!reader.read_u32(count) || count > reader.remaining() / 32 + 1) {
                return fail("invalid cut count");
            }
            for (u32 cut_index = 0; cut_index < count; ++cut_index) {
                SequenceCameraCut cut;
                u64 start = 0;
                u64 end = 0;
                u64 blend = 0;
                if (!reader.read_u64(cut.camera_binding) || !reader.read_u64(start) ||
                    !reader.read_u64(end) || !reader.read_u64(blend)) {
                    return fail("truncated camera cut");
                }
                cut.start_tick = static_cast<i64>(start);
                cut.end_tick = static_cast<i64>(end);
                cut.blend_ticks = static_cast<i64>(blend);
                if (cut.start_tick < 0 || cut.end_tick <= cut.start_tick || cut.blend_ticks < 0 ||
                    cut.end_tick > parsed.duration_ticks) {
                    return fail("invalid camera cut");
                }
                track.cuts.push_back(cut);
            }
            break;
        }
        case SequenceTrackKind::Event: {
            u32 count = 0;
            if (!reader.read_u32(count) || count > reader.remaining() / 8 + 1) {
                return fail("invalid event count");
            }
            for (u32 event_index = 0; event_index < count; ++event_index) {
                SequenceEventKey event;
                u64 tick = 0;
                if (!reader.read_u64(tick) || !read_string(event.name) ||
                    !read_string(event.payload)) {
                    return fail("truncated event");
                }
                event.tick = static_cast<i64>(tick);
                if (event.tick < 0 || event.tick > parsed.duration_ticks) {
                    return fail("event tick outside sequence");
                }
                track.events.push_back(std::move(event));
            }
            break;
        }
        case SequenceTrackKind::Audio: {
            u32 count = 0;
            if (!reader.read_u32(count) || count > reader.remaining() / 16 + 1) {
                return fail("invalid clip count");
            }
            for (u32 clip_index = 0; clip_index < count; ++clip_index) {
                SequenceAudioClip clip;
                u64 start = 0;
                u64 clip_duration = 0;
                if (!reader.read_u64(start) || !reader.read_u64(clip_duration) ||
                    !read_string(clip.asset) || !reader.read_f32(clip.volume) ||
                    !reader.read_f32(clip.pitch)) {
                    return fail("truncated audio clip");
                }
                clip.start_tick = static_cast<i64>(start);
                clip.duration_ticks = static_cast<i64>(clip_duration);
                if (clip.start_tick < 0 || clip.duration_ticks < 0 ||
                    clip.start_tick > parsed.duration_ticks || clip.pitch <= 0.0f) {
                    return fail("invalid audio clip");
                }
                track.clips.push_back(std::move(clip));
            }
            break;
        }
        }
        parsed.tracks.push_back(std::move(track));
    }
    if (!reader.at_end()) {
        return fail("trailing bytes in cooked sequence");
    }
    if (parsed.next_binding_id == 0 || parsed.next_track_id == 0) {
        return fail("next ids must be nonzero");
    }
    for (const SequenceBinding& binding : parsed.bindings) {
        if (binding.id >= parsed.next_binding_id) {
            return fail("next_binding_id is behind an existing binding");
        }
    }
    for (const SequenceTrack& track : parsed.tracks) {
        if (track.id >= parsed.next_track_id) {
            return fail("next_track_id is behind an existing track");
        }
        const bool needs_binding = track.kind == SequenceTrackKind::Transform;
        if (needs_binding && sequence_find_binding(parsed, track.binding_id) == nullptr) {
            return fail("track references an unknown binding");
        }
        if (track.kind == SequenceTrackKind::CameraCut) {
            for (const SequenceCameraCut& cut : track.cuts) {
                if (sequence_find_binding(parsed, cut.camera_binding) == nullptr) {
                    return fail("camera cut references an unknown binding");
                }
            }
        }
    }
    sequence_sort(parsed);
    sequence = std::move(parsed);
    return true;
}

bool save_sequence_file(const Sequence& sequence, const std::filesystem::path& path,
                        std::string* error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open sequence for writing: " + path.string();
        }
        return false;
    }
    const std::string json = save_sequence_json(sequence);
    file.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!file.good()) {
        if (error != nullptr) {
            *error = "failed to write sequence: " + path.string();
        }
        return false;
    }
    return true;
}

bool load_sequence_file(Sequence& sequence, const std::filesystem::path& path,
                        std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open sequence: " + path.string();
        }
        return false;
    }
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "failed to read sequence: " + path.string();
        }
        return false;
    }
    return load_sequence_json(sequence, text, error);
}

bool save_sequence_cooked_file(const Sequence& sequence, const std::filesystem::path& path,
                               std::string* error) {
    const std::vector<u8> bytes = save_sequence_cooked(sequence);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open cooked sequence for writing: " + path.string();
        }
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file.good()) {
        if (error != nullptr) {
            *error = "failed to write cooked sequence: " + path.string();
        }
        return false;
    }
    return true;
}

bool load_sequence_cooked_file(Sequence& sequence, const std::filesystem::path& path,
                               std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open cooked sequence: " + path.string();
        }
        return false;
    }
    std::vector<u8> bytes{std::istreambuf_iterator<char>(file),
                          std::istreambuf_iterator<char>()};
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "failed to read cooked sequence: " + path.string();
        }
        return false;
    }
    return load_sequence_cooked(sequence, bytes, error);
}

} // namespace whale::editor
