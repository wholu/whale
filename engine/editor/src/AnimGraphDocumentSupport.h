#pragma once

// Shared helpers for the animation-graph document translation units, split out of
// engine/editor/src/AnimGraphDocument.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The anonymous-namespace
// helper block and the namespace-scope name tables moved here verbatim, still inside
// `namespace whale::editor`, with their definitions marked `inline`: one definition
// across the units, and no unit warns about a helper it does not call.

#include "whale/editor/AnimGraphDocument.h"

#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "whale/core/AtomicFile.h"
#include "whale/core/Array.h"
#include "whale/core/JsonText.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


namespace whale::editor {

constexpr std::string_view kFormatName = "whale-anim-graph";
constexpr u32 kFormatVersion = 1;

// ---------------------------------------------------------------------------
// Minimal JSON DOM. The animation graph asset is the only consumer; keeping the
// codec local avoids a cross-module dependency on the game/profiling JSON.
// ---------------------------------------------------------------------------

// A pair whose second element is Json cannot be instantiated while Json is still
// incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet. Pattern
// copied from engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward
// declaration plus a whale::Array member, which both STLs accept while the element
// is incomplete. Member and field names stay `object` / `first` / `second`, so no
// call site changes.
struct JsonMember;

struct Json {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string number_text;
    std::string string;
    std::vector<Json> array;
    whale::Array<JsonMember> object;

    static Json make_null() { return {}; }
    static Json make_bool(bool value) {
        Json result;
        result.type = Type::Bool;
        result.boolean = value;
        return result;
    }
    static Json make_number(f64 value) {
        Json result;
        result.type = Type::Number;
        result.number = value;
        return result;
    }
    static Json make_u64(u64 value) {
        Json result;
        result.type = Type::Number;
        result.number = static_cast<f64>(value);
        char buffer[32];
        const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
        result.number_text.assign(buffer, converted.ptr);
        return result;
    }
    static Json make_f32(f32 value) {
        Json result;
        result.type = Type::Number;
        result.number = static_cast<f64>(value);
        char buffer[32];
        const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
        result.number_text.assign(buffer, converted.ptr);
        return result;
    }
    static Json make_string(std::string value) {
        Json result;
        result.type = Type::String;
        result.string = std::move(value);
        return result;
    }
    static Json make_array() {
        Json result;
        result.type = Type::Array;
        return result;
    }
    static Json make_object() {
        Json result;
        result.type = Type::Object;
        return result;
    }

    // Declared here, defined after JsonMember: iterating the object list needs
    // JsonMember complete, which it is not while Json is still being defined.
    [[nodiscard]] const Json* find(std::string_view key) const;
    Json& set(std::string key, Json value);

    Json& push(Json value) {
        if (type != Type::Array) {
            *this = make_array();
        }
        array.push_back(std::move(value));
        return array.back();
    }
};

// Defined after Json is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    Json second;
};

// `inline` because this header is included by eight translation units and the
// anim-graph tests, so an out-of-line definition would be emitted once per TU.
inline const Json* Json::find(std::string_view key) const {
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& entry : object) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

inline Json& Json::set(std::string key, Json value) {
    if (type != Type::Object) {
        *this = make_object();
    }
    for (auto& entry : object) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return entry.second;
        }
    }
    object.emplace_back(std::move(key), std::move(value));
    return object.back().second;
}

// The UTF-8 append is shared with the JSON readers and the module's own JSON
// writer; see engine/core/include/whale/core/JsonText.h. This stays as a
// forwarder because seven translation units and the anim-graph tests include
// this header and call it unqualified, so changing the body here rather than at
// every call site keeps the change contained.
inline void append_utf8(std::string& out, u32 codepoint) {
    core::json::append_utf8(out, codepoint);
}

class JsonParser final {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    [[nodiscard]] bool parse(Json& out) {
        skip_space();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_space();
        if (position_ != text_.size()) {
            error_ = "trailing data after JSON document";
            return false;
        }
        return true;
    }

    [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
    void skip_space() {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool parse_value(Json& out, int depth) {
        if (depth > 64) {
            error_ = "JSON nesting is too deep";
            return false;
        }
        skip_space();
        if (position_ >= text_.size()) {
            error_ = "unexpected end of JSON";
            return false;
        }
        switch (text_[position_]) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"':
            out.type = Json::Type::String;
            return parse_string(out.string);
        case 't':
            return parse_literal("true", Json::make_bool(true), out);
        case 'f':
            return parse_literal("false", Json::make_bool(false), out);
        case 'n':
            return parse_literal("null", Json::make_null(), out);
        default:
            return parse_number(out);
        }
    }

    bool parse_literal(std::string_view literal, Json value, Json& out) {
        if (text_.substr(position_, literal.size()) != literal) {
            error_ = "invalid JSON literal";
            return false;
        }
        position_ += literal.size();
        out = std::move(value);
        return true;
    }

    bool parse_object(Json& out, int depth) {
        out = Json::make_object();
        ++position_; // '{'
        skip_space();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }
        while (position_ < text_.size()) {
            skip_space();
            if (position_ >= text_.size() || text_[position_] != '"') {
                error_ = "expected a JSON object key";
                return false;
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (position_ >= text_.size() || text_[position_] != ':') {
                error_ = "expected ':' after a JSON object key";
                return false;
            }
            ++position_;
            Json value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON object";
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == '}') {
                ++position_;
                return true;
            }
            error_ = "expected ',' or '}' in a JSON object";
            return false;
        }
        error_ = "unterminated JSON object";
        return false;
    }

    bool parse_array(Json& out, int depth) {
        out = Json::make_array();
        ++position_; // '['
        skip_space();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        while (position_ < text_.size()) {
            Json value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON array";
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == ']') {
                ++position_;
                return true;
            }
            error_ = "expected ',' or ']' in a JSON array";
            return false;
        }
        error_ = "unterminated JSON array";
        return false;
    }

    bool parse_string(std::string& out) {
        out.clear();
        ++position_; // opening quote
        while (position_ < text_.size()) {
            const char c = text_[position_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                error_ = "control character in JSON string";
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON escape";
                return false;
            }
            const char escaped = text_[position_++];
            switch (escaped) {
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
                    error_ = "short \\u escape";
                    return false;
                }
                u32 codepoint = 0;
                for (int index = 0; index < 4; ++index) {
                    const char digit = text_[position_++];
                    codepoint <<= 4;
                    if (digit >= '0' && digit <= '9') {
                        codepoint |= static_cast<u32>(digit - '0');
                    } else if (digit >= 'a' && digit <= 'f') {
                        codepoint |= static_cast<u32>(digit - 'a' + 10);
                    } else if (digit >= 'A' && digit <= 'F') {
                        codepoint |= static_cast<u32>(digit - 'A' + 10);
                    } else {
                        error_ = "invalid \\u escape";
                        return false;
                    }
                }
                append_utf8(out, codepoint);
                break;
            }
            default:
                error_ = "unknown JSON escape";
                return false;
            }
        }
        error_ = "unterminated JSON string";
        return false;
    }

    bool parse_number(Json& out) {
        const usize start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
            ++position_;
        }
        if (position_ < text_.size() && text_[position_] == '.') {
            ++position_;
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
                ++position_;
            }
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
                ++position_;
            }
        }
        if (position_ == start) {
            error_ = "invalid JSON number";
            return false;
        }
        f64 value = 0.0;
        const char* first = text_.data() + start;
        const char* last = text_.data() + position_;
        const auto converted = std::from_chars(first, last, value);
        if (converted.ec != std::errc{} || converted.ptr != last) {
            error_ = "invalid JSON number";
            return false;
        }
        out = Json::make_number(value);
        return true;
    }

    std::string_view text_;
    usize position_ = 0;
    std::string error_;
};

inline void append_quoted(std::string& out, std::string_view value) {
    out.push_back('"');
    for (const char c : value) {
        switch (c) {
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
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
                out += buffer;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back('"');
}

inline void append_number(std::string& out, const Json& value) {
    if (!value.number_text.empty()) {
        out += value.number_text;
        return;
    }
    char buffer[64];
    const auto converted =
        std::to_chars(buffer, buffer + sizeof(buffer), value.number, std::chars_format::general);
    if (converted.ec == std::errc{}) {
        out.append(buffer, converted.ptr);
    } else {
        out += "0";
    }
}

inline void write_json(std::string& out, const Json& value, int indent) {
    const auto write_indent = [&out](int depth) { out.append(static_cast<usize>(depth) * 2, ' '); };
    switch (value.type) {
    case Json::Type::Null:
        out += "null";
        break;
    case Json::Type::Bool:
        out += value.boolean ? "true" : "false";
        break;
    case Json::Type::Number:
        append_number(out, value);
        break;
    case Json::Type::String:
        append_quoted(out, value.string);
        break;
    case Json::Type::Array:
        if (value.array.empty()) {
            out += "[]";
            break;
        }
        out += "[\n";
        for (usize index = 0; index < value.array.size(); ++index) {
            write_indent(indent + 1);
            write_json(out, value.array[index], indent + 1);
            out += index + 1 == value.array.size() ? "\n" : ",\n";
        }
        write_indent(indent);
        out += ']';
        break;
    case Json::Type::Object:
        if (value.object.empty()) {
            out += "{}";
            break;
        }
        out += "{\n";
        for (usize index = 0; index < value.object.size(); ++index) {
            write_indent(indent + 1);
            append_quoted(out, value.object[index].first);
            out += ": ";
            write_json(out, value.object[index].second, indent + 1);
            out += index + 1 == value.object.size() ? "\n" : ",\n";
        }
        write_indent(indent);
        out += '}';
        break;
    }
}

// ---------------------------------------------------------------------------
// Small JSON readers.
// ---------------------------------------------------------------------------

[[nodiscard]] inline std::string json_string(const Json& object, std::string_view key,
                                      std::string fallback = {}) {
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::String) {
        return fallback;
    }
    return value->string;
}

[[nodiscard]] inline f64 json_number(const Json& object, std::string_view key, f64 fallback = 0.0) {
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::Number) {
        return fallback;
    }
    return value->number;
}

[[nodiscard]] inline f32 json_f32(const Json& object, std::string_view key, f32 fallback = 0.0f) {
    return static_cast<f32>(json_number(object, key, static_cast<f64>(fallback)));
}

[[nodiscard]] inline u64 json_u64(const Json& object, std::string_view key, u64 fallback = 0) {
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::Number || value->number < 0.0) {
        return fallback;
    }
    return static_cast<u64>(value->number);
}

[[nodiscard]] inline bool json_bool(const Json& object, std::string_view key, bool fallback = false) {
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::Bool) {
        return fallback;
    }
    return value->boolean;
}

[[nodiscard]] inline const Json* json_array(const Json& object, std::string_view key) {
    const Json* value = object.find(key);
    if (value == nullptr || value->type != Json::Type::Array) {
        return nullptr;
    }
    return value;
}

// ---------------------------------------------------------------------------
// Authoring helpers.
// ---------------------------------------------------------------------------

constexpr AnimPinInfo kPoseOutputPins[] = {{"Pose", AnimPinType::Pose, false}};
constexpr AnimPinInfo kOutputPins[] = {{"Pose", AnimPinType::Pose, true}};
constexpr AnimPinInfo kLayeredPins[] = {{"Base", AnimPinType::Pose, true},
                                        {"Layer", AnimPinType::Pose, true},
                                        {"Pose", AnimPinType::Pose, false}};
constexpr AnimPinInfo kAdditivePins[] = {{"Base", AnimPinType::Pose, true},
                                         {"Additive", AnimPinType::Pose, true},
                                         {"Pose", AnimPinType::Pose, false}};

[[nodiscard]] inline bool is_digits(std::string_view text) {
    if (text.empty()) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// Resolves an authored clip reference. Names win; "#N" and bare integers are an
// index fallback for unnamed imported clips.
[[nodiscard]] inline u16 resolve_clip(std::string_view reference, const std::vector<anim::Clip>* clips) {
    if (clips == nullptr || reference.empty()) {
        return anim::kInvalidClip;
    }
    for (usize index = 0; index < clips->size(); ++index) {
        if (!(*clips)[index].name.empty() && (*clips)[index].name == reference) {
            return static_cast<u16>(index);
        }
    }
    std::string_view numeric = reference;
    if (numeric.front() == '#') {
        numeric.remove_prefix(1);
    }
    if (is_digits(numeric)) {
        u32 index = 0;
        const auto converted =
            std::from_chars(numeric.data(), numeric.data() + numeric.size(), index);
        if (converted.ec == std::errc{} && index < clips->size()) {
            return static_cast<u16>(index);
        }
    }
    return anim::kInvalidClip;
}

[[nodiscard]] inline bool has_error(const std::vector<AnimGraphDiagnostic>& diagnostics) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [](const AnimGraphDiagnostic& item) {
        return item.severity == AnimGraphDiagnostic::Severity::Error;
    });
}

inline void add_error(std::vector<AnimGraphDiagnostic>& diagnostics, u64 node, std::string pin,
               std::string message) {
    diagnostics.push_back(
        {AnimGraphDiagnostic::Severity::Error, node, std::move(pin), std::move(message)});
}

inline void add_warning(std::vector<AnimGraphDiagnostic>& diagnostics, u64 node, std::string pin,
                 std::string message) {
    diagnostics.push_back(
        {AnimGraphDiagnostic::Severity::Warning, node, std::move(pin), std::move(message)});
}

[[nodiscard]] inline const char* parameter_type_name(anim::ParameterType type) {
    switch (type) {
    case anim::ParameterType::Float:
        return "float";
    case anim::ParameterType::Bool:
        return "bool";
    case anim::ParameterType::Trigger:
        return "trigger";
    }
    return "float";
}

[[nodiscard]] inline anim::ParameterType parameter_type_from_name(std::string_view name) {
    if (name == "bool") {
        return anim::ParameterType::Bool;
    }
    if (name == "trigger") {
        return anim::ParameterType::Trigger;
    }
    return anim::ParameterType::Float;
}

[[nodiscard]] inline const char* compare_name(anim::CompareOp compare) {
    switch (compare) {
    case anim::CompareOp::Greater:
        return "greater";
    case anim::CompareOp::GreaterEqual:
        return "greater_equal";
    case anim::CompareOp::Less:
        return "less";
    case anim::CompareOp::LessEqual:
        return "less_equal";
    case anim::CompareOp::Equal:
        return "equal";
    case anim::CompareOp::NotEqual:
        return "not_equal";
    }
    return "equal";
}

[[nodiscard]] inline anim::CompareOp compare_from_name(std::string_view name) {
    if (name == "greater") {
        return anim::CompareOp::Greater;
    }
    if (name == "greater_equal") {
        return anim::CompareOp::GreaterEqual;
    }
    if (name == "less") {
        return anim::CompareOp::Less;
    }
    if (name == "less_equal") {
        return anim::CompareOp::LessEqual;
    }
    if (name == "not_equal") {
        return anim::CompareOp::NotEqual;
    }
    return anim::CompareOp::Equal;
}



// ---------------------------------------------------------------------------
// Kind / pin metadata.
// ---------------------------------------------------------------------------

inline const char* anim_node_kind_name(AnimNodeKind kind) {
    switch (kind) {
    case AnimNodeKind::Clip:
        return "clip";
    case AnimNodeKind::Sequence:
        return "sequence";
    case AnimNodeKind::Blend1D:
        return "blend1d";
    case AnimNodeKind::Layered:
        return "layered";
    case AnimNodeKind::Additive:
        return "additive";
    case AnimNodeKind::StateMachine:
        return "statemachine";
    case AnimNodeKind::Output:
        return "output";
    }
    return "clip";
}

inline bool anim_node_kind_from_name(std::string_view name, AnimNodeKind& out) {
    if (name == "clip") {
        out = AnimNodeKind::Clip;
    } else if (name == "sequence") {
        out = AnimNodeKind::Sequence;
    } else if (name == "blend1d") {
        out = AnimNodeKind::Blend1D;
    } else if (name == "layered") {
        out = AnimNodeKind::Layered;
    } else if (name == "additive") {
        out = AnimNodeKind::Additive;
    } else if (name == "statemachine") {
        out = AnimNodeKind::StateMachine;
    } else if (name == "output") {
        out = AnimNodeKind::Output;
    } else {
        return false;
    }
    return true;
}

inline std::span<const AnimPinInfo> anim_node_pins(AnimNodeKind kind) {
    switch (kind) {
    case AnimNodeKind::Clip:
    case AnimNodeKind::Sequence:
    case AnimNodeKind::Blend1D:
    case AnimNodeKind::StateMachine:
        return {kPoseOutputPins, std::size(kPoseOutputPins)};
    case AnimNodeKind::Layered:
        return {kLayeredPins, std::size(kLayeredPins)};
    case AnimNodeKind::Additive:
        return {kAdditivePins, std::size(kAdditivePins)};
    case AnimNodeKind::Output:
        return {kOutputPins, std::size(kOutputPins)};
    }
    return {};
}

inline const char* anim_output_pin_name() {
    return "Pose";
}

inline const char* anim_default_title(AnimNodeKind kind) {
    switch (kind) {
    case AnimNodeKind::Clip:
        return "Clip";
    case AnimNodeKind::Sequence:
        return "Sequence";
    case AnimNodeKind::Blend1D:
        return "Blend 1D";
    case AnimNodeKind::Layered:
        return "Layered";
    case AnimNodeKind::Additive:
        return "Additive";
    case AnimNodeKind::StateMachine:
        return "State Machine";
    case AnimNodeKind::Output:
        return "Output";
    }
    return "Node";
}

inline std::string AnimGraphNode::display_title() const {
    return title.empty() ? std::string(anim_default_title(kind)) : title;
}

// ---------------------------------------------------------------------------
// AnimGraphDocument.
// ---------------------------------------------------------------------------

} // namespace whale::editor
