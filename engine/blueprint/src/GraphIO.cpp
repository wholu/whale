#include "whale/blueprint/GraphIO.h"

#include "whale/core/Array.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <system_error>

namespace whale::blueprint {
namespace {

// A pair whose second element is Json cannot be instantiated while Json is still
// incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet. The
// pattern is the one engine/physics/src/FractureAsset.cpp already uses: a
// TOP-LEVEL forward declaration plus a whale::Array member, which both STLs accept
// while the element is incomplete. Member and field names stay `object`,
// `first`/`second`, so no call site changes.
struct JsonMember;

struct Json {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string string;
    std::vector<Json> array;
    whale::Array<JsonMember> object;

    // Declared here, defined after JsonMember: iterating the object list needs
    // JsonMember complete, which it is not while Json is still being defined.
    [[nodiscard]] const Json* find(std::string_view key) const;
    [[nodiscard]] bool is_object() const { return type == Type::Object; }
    [[nodiscard]] bool is_array() const { return type == Type::Array; }
    [[nodiscard]] bool is_string() const { return type == Type::String; }
    [[nodiscard]] bool is_number() const { return type == Type::Number; }
    [[nodiscard]] bool is_bool() const { return type == Type::Bool; }
};

// Defined after Json is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    Json second;
};

const Json* Json::find(std::string_view key) const {
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

class Parser {
public:
    Parser(std::string_view text, std::string* error) : text_(text), error_(error) {}

    // The parser is recursive descent and every level of nesting costs a stack frame
    // here plus a Json destruction frame afterwards, so an authored file of 2000 open
    // brackets overflowed the stack and killed the process. A graph file nests five
    // levels (root -> nodes -> pin array -> pin object -> value); anything deeper is
    // either malformed or hostile.
    static constexpr u32 kMaxDepth = 64;

    bool parse(Json& out) {
        skip_space();
        if (!parse_value(out)) {
            return false;
        }
        skip_space();
        if (position_ != text_.size()) {
            return fail("trailing characters after the root value");
        }
        return true;
    }

private:
    bool fail(std::string message) {
        if (error_ != nullptr) {
            *error_ = std::format("JSON at byte {}: {}", position_, message);
        }
        return false;
    }

    void skip_space() {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool parse_value(Json& out) {
        if (position_ >= text_.size()) {
            return fail("unexpected end of input");
        }
        switch (text_[position_]) {
        case '{':
        case '[': {
            if (depth_ >= kMaxDepth) {
                return fail("nesting is too deep");
            }
            ++depth_;
            const bool parsed = text_[position_] == '{' ? parse_object(out) : parse_array(out);
            --depth_;
            return parsed;
        }
        case '"':
            out.type = Json::Type::String;
            return parse_string(out.string);
        case 't':
            if (text_.substr(position_, 4) == "true") {
                position_ += 4;
                out.type = Json::Type::Bool;
                out.boolean = true;
                return true;
            }
            return fail("expected true");
        case 'f':
            if (text_.substr(position_, 5) == "false") {
                position_ += 5;
                out.type = Json::Type::Bool;
                out.boolean = false;
                return true;
            }
            return fail("expected false");
        case 'n':
            if (text_.substr(position_, 4) == "null") {
                position_ += 4;
                out.type = Json::Type::Null;
                return true;
            }
            return fail("expected null");
        default:
            return parse_number(out);
        }
    }

    bool parse_number(Json& out) {
        // The number token is delimited inside the view first. strtod() would keep
        // scanning past the end of a string_view that is not NUL terminated, and it
        // also accepts "0x10", "nan" and "inf", none of which JSON allows.
        usize end = position_;
        while (end < text_.size()) {
            const char c = text_[end];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' ||
                c == 'E') {
                ++end;
                continue;
            }
            break;
        }
        if (end == position_) {
            return fail("expected a number");
        }
        f64 value = 0.0;
        const char* first = text_.data() + position_;
        const char* last = text_.data() + end;
        const auto result = std::from_chars(first, last, value, std::chars_format::general);
        if (result.ec != std::errc{} || result.ptr != last) {
            return fail("expected a number");
        }
        position_ = end;
        out.type = Json::Type::Number;
        out.number = value;
        return true;
    }

    bool parse_string(std::string& out) {
        if (text_[position_] != '"') {
            return fail("expected a string");
        }
        ++position_;
        out.clear();
        while (position_ < text_.size()) {
            const char c = text_[position_++];
            if (c == '"') {
                return true;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (position_ >= text_.size()) {
                return fail("unterminated escape");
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
                    return fail("short unicode escape");
                }
                u32 code = 0;
                for (u32 index = 0; index < 4; ++index) {
                    const char digit = text_[position_++];
                    code <<= 4;
                    if (digit >= '0' && digit <= '9') {
                        code |= static_cast<u32>(digit - '0');
                    } else if (digit >= 'a' && digit <= 'f') {
                        code |= static_cast<u32>(digit - 'a' + 10);
                    } else if (digit >= 'A' && digit <= 'F') {
                        code |= static_cast<u32>(digit - 'A' + 10);
                    } else {
                        return fail("bad unicode escape");
                    }
                }
                if (code < 0x80) {
                    out.push_back(static_cast<char>(code));
                } else if (code < 0x800) {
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
                return fail("unknown escape");
            }
        }
        return fail("unterminated string");
    }

    bool parse_array(Json& out) {
        ++position_;
        out.type = Json::Type::Array;
        skip_space();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        while (true) {
            Json value;
            if (!parse_value(value)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return fail("unterminated array");
            }
            if (text_[position_] == ',') {
                ++position_;
                skip_space();
                continue;
            }
            if (text_[position_] == ']') {
                ++position_;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }

    bool parse_object(Json& out) {
        ++position_;
        out.type = Json::Type::Object;
        skip_space();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }
        while (true) {
            skip_space();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (position_ >= text_.size() || text_[position_] != ':') {
                return fail("expected ':'");
            }
            ++position_;
            skip_space();
            Json value;
            if (!parse_value(value)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return fail("unterminated object");
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == '}') {
                ++position_;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    std::string_view text_;
    std::string* error_ = nullptr;
    usize position_ = 0;
    u32 depth_ = 0;
};

void write_escaped(std::string& out, std::string_view text) {
    out.push_back('"');
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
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

void write_key(std::string& out, std::string_view key, int indent) {
    out.append(static_cast<usize>(indent) * 2u, ' ');
    write_escaped(out, key);
    out += ": ";
}

void write_number(std::string& out, f64 value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                      std::chars_format::general, 9);
    if (result.ec == std::errc{}) {
        out.append(buffer, result.ptr);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.9g", value);
        out += buffer;
    }
}

std::string guid_string(Guid guid) {
    return std::to_string(guid);
}

bool read_guid(const Json& object, std::string_view key, Guid& out, std::string* error) {
    const Json* value = object.find(key);
    if (value == nullptr || !value->is_string()) {
        if (error != nullptr) {
            *error = std::format("missing GUID field '{}'", key);
        }
        return false;
    }
    u64 parsed = 0;
    const char* begin = value->string.data();
    const char* end = begin + value->string.size();
    const auto result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) {
        if (error != nullptr) {
            *error = std::format("malformed GUID field '{}'", key);
        }
        return false;
    }
    out = parsed;
    return true;
}

const Json* require_array(const Json& object, std::string_view key, std::string* error) {
    const Json* value = object.find(key);
    if (value == nullptr || !value->is_array()) {
        if (error != nullptr) {
            *error = std::format("missing array '{}'", key);
        }
        return nullptr;
    }
    return value;
}

bool read_string(const Json& object, std::string_view key, std::string& out, std::string* error) {
    const Json* value = object.find(key);
    if (value == nullptr || !value->is_string()) {
        if (error != nullptr) {
            *error = std::format("missing string '{}'", key);
        }
        return false;
    }
    out = value->string;
    return true;
}

bool read_number(const Json& object, std::string_view key, f64& out, std::string* error) {
    const Json* value = object.find(key);
    if (value == nullptr || !value->is_number()) {
        if (error != nullptr) {
            *error = std::format("missing number '{}'", key);
        }
        return false;
    }
    // `1e999` parses to infinity, and a caller that narrows it (a u32 version field,
    // an f32 coordinate) would be casting a value it cannot represent.
    if (!std::isfinite(value->number)) {
        if (error != nullptr) {
            *error = std::format("non-finite number '{}'", key);
        }
        return false;
    }
    out = value->number;
    return true;
}

bool read_bool(const Json& object, std::string_view key, bool& out, std::string* error) {
    const Json* value = object.find(key);
    if (value == nullptr || !value->is_bool()) {
        if (error != nullptr) {
            *error = std::format("missing bool '{}'", key);
        }
        return false;
    }
    out = value->boolean;
    return true;
}

bool read_enum(const Json& object, std::string_view key, std::string& out, std::string* error) {
    return read_string(object, key, out, error);
}

} // namespace

std::string graph_to_json(const Graph& graph) {
    std::string out;
    out.reserve(4096);
    out += "{\n";
    write_key(out, "format", 1);
    out += std::to_string(graph.format_version);
    out += ",\n";
    write_key(out, "id", 1);
    write_escaped(out, guid_string(graph.id));
    out += ",\n";
    write_key(out, "kind", 1);
    write_escaped(out, graph_kind_name(graph.kind));
    out += ",\n";
    write_key(out, "name", 1);
    write_escaped(out, graph.name);
    out += ",\n";
    write_key(out, "next_guid", 1);
    write_escaped(out, std::to_string(graph.next_guid));
    out += ",\n";

    write_key(out, "variables", 1);
    out += "[";
    for (usize index = 0; index < graph.variables.size(); ++index) {
        const Variable& variable = graph.variables[index];
        out += index == 0 ? "\n" : ",\n";
        out += "    {\n";
        write_key(out, "id", 3);
        write_escaped(out, guid_string(variable.id));
        out += ",\n";
        write_key(out, "name", 3);
        write_escaped(out, variable.name);
        out += ",\n";
        write_key(out, "type", 3);
        write_escaped(out, value_type_name(variable.type));
        out += ",\n";
        write_key(out, "default", 3);
        write_escaped(out, variable.default_value.to_string());
        out += ",\n";
        write_key(out, "exposed", 3);
        out += variable.exposed ? "true" : "false";
        out += "\n    }";
    }
    out += graph.variables.empty() ? "],\n" : "\n  ],\n";

    write_key(out, "nodes", 1);
    out += "[";
    for (usize index = 0; index < graph.nodes.size(); ++index) {
        const Node& node = graph.nodes[index];
        out += index == 0 ? "\n" : ",\n";
        out += "    {\n";
        write_key(out, "id", 3);
        write_escaped(out, guid_string(node.id));
        out += ",\n";
        write_key(out, "kind", 3);
        write_escaped(out, node_kind_name(node.kind));
        out += ",\n";
        write_key(out, "name", 3);
        write_escaped(out, node.name);
        out += ",\n";
        write_key(out, "function", 3);
        write_escaped(out, node.function);
        out += ",\n";
        write_key(out, "event", 3);
        write_escaped(out, event_kind_name(node.event_kind));
        out += ",\n";
        write_key(out, "compare", 3);
        write_escaped(out, compare_op_name(node.compare_op));
        out += ",\n";
        write_key(out, "arithmetic", 3);
        write_escaped(out, arithmetic_op_name(node.arithmetic_op));
        out += ",\n";
        write_key(out, "variable", 3);
        write_escaped(out, guid_string(node.variable));
        out += ",\n";
        write_key(out, "literal_type", 3);
        write_escaped(out, value_type_name(node.literal.type));
        out += ",\n";
        write_key(out, "literal", 3);
        write_escaped(out, node.literal.to_string());
        out += ",\n";
        write_key(out, "pure", 3);
        out += node.pure ? "true" : "false";
        out += ",\n";
        write_key(out, "x", 3);
        write_number(out, node.x);
        out += ",\n";
        write_key(out, "y", 3);
        write_number(out, node.y);
        out += ",\n";
        write_key(out, "pins", 3);
        out += "[";
        for (usize pin_index = 0; pin_index < node.pins.size(); ++pin_index) {
            const Pin& pin = node.pins[pin_index];
            out += pin_index == 0 ? "\n" : ",\n";
            out += "        {\n";
            write_key(out, "id", 5);
            write_escaped(out, guid_string(pin.id));
            out += ",\n";
            write_key(out, "name", 5);
            write_escaped(out, pin.name);
            out += ",\n";
            write_key(out, "type", 5);
            write_escaped(out, pin_type_name(pin.type));
            out += ",\n";
            write_key(out, "direction", 5);
            write_escaped(out, pin_direction_name(pin.direction));
            out += ",\n";
            write_key(out, "default_type", 5);
            write_escaped(out, value_type_name(pin.default_value.type));
            out += ",\n";
            write_key(out, "default", 5);
            write_escaped(out, pin.default_value.to_string());
            out += ",\n";
            write_key(out, "required", 5);
            out += pin.required ? "true" : "false";
            out += "\n        }";
        }
        out += node.pins.empty() ? "]\n    }" : "\n      ]\n    }";
    }
    out += graph.nodes.empty() ? "],\n" : "\n  ],\n";

    write_key(out, "links", 1);
    out += "[";
    for (usize index = 0; index < graph.links.size(); ++index) {
        const Link& link = graph.links[index];
        out += index == 0 ? "\n" : ",\n";
        out += "    {";
        out += "\"id\": ";
        write_escaped(out, guid_string(link.id));
        out += ", \"from\": ";
        write_escaped(out, guid_string(link.from_pin));
        out += ", \"to\": ";
        write_escaped(out, guid_string(link.to_pin));
        out += "}";
    }
    out += graph.links.empty() ? "]\n" : "\n  ]\n";
    out += "}\n";
    return out;
}

bool graph_from_json(std::string_view text, Graph& graph, std::string* error) {
    Json root;
    Parser parser(text, error);
    if (!parser.parse(root)) {
        return false;
    }
    if (!root.is_object()) {
        if (error != nullptr) {
            *error = "root is not an object";
        }
        return false;
    }
    Graph loaded;
    f64 number = 0.0;
    if (!read_number(root, "format", number, error)) {
        return false;
    }
    // read_number() rejects a non-finite token, but a finite one the target cannot hold (1e300)
    // is still undefined at the conversion, so the range is settled before the cast.
    if (number < 0.0 || number > static_cast<f64>(std::numeric_limits<u32>::max())) {
        if (error != nullptr) {
            *error = std::format("graph version {} is out of range", number);
        }
        return false;
    }
    loaded.format_version = static_cast<u32>(number);
    if (loaded.format_version != Graph::kFormatVersion) {
        if (error != nullptr) {
            *error = std::format("unsupported graph version {}", loaded.format_version);
        }
        return false;
    }
    if (!read_guid(root, "id", loaded.id, error)) {
        return false;
    }
    std::string text_value;
    if (!read_enum(root, "kind", text_value, error) ||
        !graph_kind_from_name(text_value, loaded.kind)) {
        if (error != nullptr && error->empty()) {
            *error = "unknown graph kind";
        }
        return false;
    }
    if (!read_string(root, "name", loaded.name, error)) {
        return false;
    }
    std::string next;
    if (!read_string(root, "next_guid", next, error)) {
        return false;
    }
    {
        const auto result = std::from_chars(next.data(), next.data() + next.size(), loaded.next_guid);
        if (result.ec != std::errc{}) {
            if (error != nullptr) {
                *error = "malformed next_guid";
            }
            return false;
        }
    }

    const Json* variables = require_array(root, "variables", error);
    if (variables == nullptr) {
        return false;
    }
    for (const Json& entry : variables->array) {
        if (!entry.is_object()) {
            if (error != nullptr) {
                *error = "variable entry is not an object";
            }
            return false;
        }
        Variable variable;
        if (!read_guid(entry, "id", variable.id, error) ||
            !read_string(entry, "name", variable.name, error)) {
            return false;
        }
        if (!read_string(entry, "type", text_value, error) ||
            !value_type_from_name(text_value, variable.type)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown variable type";
            }
            return false;
        }
        std::string default_text;
        if (!read_string(entry, "default", default_text, error) ||
            !Literal::parse(default_text, variable.type, variable.default_value)) {
            if (error != nullptr && error->empty()) {
                *error = "malformed variable default";
            }
            return false;
        }
        if (!read_bool(entry, "exposed", variable.exposed, error)) {
            return false;
        }
        loaded.variables.push_back(std::move(variable));
    }

    const Json* nodes = require_array(root, "nodes", error);
    if (nodes == nullptr) {
        return false;
    }
    for (const Json& entry : nodes->array) {
        if (!entry.is_object()) {
            if (error != nullptr) {
                *error = "node entry is not an object";
            }
            return false;
        }
        Node node;
        if (!read_guid(entry, "id", node.id, error) ||
            !read_string(entry, "name", node.name, error) ||
            !read_string(entry, "function", node.function, error) ||
            !read_guid(entry, "variable", node.variable, error)) {
            return false;
        }
        if (!read_enum(entry, "kind", text_value, error) ||
            !node_kind_from_name(text_value, node.kind)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown node kind";
            }
            return false;
        }
        if (!read_enum(entry, "event", text_value, error) ||
            !event_kind_from_name(text_value, node.event_kind)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown event kind";
            }
            return false;
        }
        if (!read_enum(entry, "compare", text_value, error) ||
            !compare_op_from_name(text_value, node.compare_op)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown compare op";
            }
            return false;
        }
        if (!read_enum(entry, "arithmetic", text_value, error) ||
            !arithmetic_op_from_name(text_value, node.arithmetic_op)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown arithmetic op";
            }
            return false;
        }
        if (!read_string(entry, "literal_type", text_value, error) ||
            !value_type_from_name(text_value, node.literal.type)) {
            if (error != nullptr && error->empty()) {
                *error = "unknown literal type";
            }
            return false;
        }
        std::string literal_text;
        if (!read_string(entry, "literal", literal_text, error) ||
            !Literal::parse(literal_text, node.literal.type, node.literal)) {
            if (error != nullptr && error->empty()) {
                *error = "malformed literal";
            }
            return false;
        }
        if (!read_bool(entry, "pure", node.pure, error)) {
            return false;
        }
        if (!read_number(entry, "x", number, error)) {
            return false;
        }
        node.x = static_cast<f32>(number);
        if (!read_number(entry, "y", number, error)) {
            return false;
        }
        node.y = static_cast<f32>(number);

        const Json* pins = require_array(entry, "pins", error);
        if (pins == nullptr) {
            return false;
        }
        for (const Json& pin_entry : pins->array) {
            if (!pin_entry.is_object()) {
                if (error != nullptr) {
                    *error = "pin entry is not an object";
                }
                return false;
            }
            Pin pin;
            pin.node = node.id;
            if (!read_guid(pin_entry, "id", pin.id, error) ||
                !read_string(pin_entry, "name", pin.name, error)) {
                return false;
            }
            if (!read_enum(pin_entry, "type", text_value, error) ||
                !pin_type_from_name(text_value, pin.type)) {
                if (error != nullptr && error->empty()) {
                    *error = "unknown pin type";
                }
                return false;
            }
            if (!read_enum(pin_entry, "direction", text_value, error) ||
                !pin_direction_from_name(text_value, pin.direction)) {
                if (error != nullptr && error->empty()) {
                    *error = "unknown pin direction";
                }
                return false;
            }
            if (!read_string(pin_entry, "default_type", text_value, error) ||
                !value_type_from_name(text_value, pin.default_value.type)) {
                if (error != nullptr && error->empty()) {
                    *error = "unknown pin default type";
                }
                return false;
            }
            std::string default_text;
            if (!read_string(pin_entry, "default", default_text, error) ||
                !Literal::parse(default_text, pin.default_value.type, pin.default_value)) {
                if (error != nullptr && error->empty()) {
                    *error = "malformed pin default";
                }
                return false;
            }
            if (!read_bool(pin_entry, "required", pin.required, error)) {
                return false;
            }
            node.pins.push_back(std::move(pin));
        }
        loaded.nodes.push_back(std::move(node));
    }

    const Json* links = require_array(root, "links", error);
    if (links == nullptr) {
        return false;
    }
    for (const Json& entry : links->array) {
        if (!entry.is_object()) {
            if (error != nullptr) {
                *error = "link entry is not an object";
            }
            return false;
        }
        Link link;
        if (!read_guid(entry, "id", link.id, error) ||
            !read_guid(entry, "from", link.from_pin, error) ||
            !read_guid(entry, "to", link.to_pin, error)) {
            return false;
        }
        loaded.links.push_back(link);
    }

    graph = std::move(loaded);
    return true;
}

bool save_graph(const std::filesystem::path& path, const Graph& graph, std::string* error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = std::format("cannot open '{}' for writing", path.string());
        }
        return false;
    }
    file << graph_to_json(graph);
    if (!file.good()) {
        if (error != nullptr) {
            *error = std::format("failed while writing '{}'", path.string());
        }
        return false;
    }
    return true;
}

bool load_graph(const std::filesystem::path& path, Graph& graph, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = std::format("cannot open '{}'", path.string());
        }
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    return graph_from_json(contents.str(), graph, error);
}

} // namespace whale::blueprint
