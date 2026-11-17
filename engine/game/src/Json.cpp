#include "whale/game/Json.h"

#include "whale/core/JsonText.h"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace whale::game::json {
namespace {

constexpr int kMaxDepth = 96;

[[nodiscard]] bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

[[nodiscard]] bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

struct Parser {
    std::string_view text;
    usize offset = 0;
    std::string* error = nullptr;
    int depth = 0;

    [[nodiscard]] bool at_end() const noexcept { return offset >= text.size(); }
    [[nodiscard]] char peek() const noexcept { return offset < text.size() ? text[offset] : '\0'; }

    void skip_space() noexcept {
        while (!at_end() && is_space(text[offset])) {
            ++offset;
        }
    }

    bool fail(std::string_view message) {
        if (error != nullptr && error->empty()) {
            *error = std::string(message) + " at byte " + std::to_string(offset);
        }
        return false;
    }

    // The string scan and its hex-escape reader are shared with the automation
    // module's JSON reader; see engine/core/include/whale/core/JsonText.h. This
    // reader has always accepted a lone low surrogate and encoded it as a code
    // point, so that is what it asks the shared scanner for.
    bool parse_string(std::string& out) {
        const auto fail_here = [this](std::string_view message) { (void)fail(message); };
        return core::json::scan_string(text, offset, out, fail_here,
                                       /*reject_lone_low_surrogate=*/false);
    }

    bool parse_number(f64& out) {
        const usize start = offset;
        if (peek() == '-') {
            ++offset;
        }
        while (is_digit(peek())) {
            ++offset;
        }
        if (peek() == '.') {
            ++offset;
            while (is_digit(peek())) {
                ++offset;
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            ++offset;
            if (peek() == '+' || peek() == '-') {
                ++offset;
            }
            while (is_digit(peek())) {
                ++offset;
            }
        }
        if (offset == start) {
            return fail("expected number");
        }
        const std::string token(text.substr(start, offset - start));
        char* end = nullptr;
        out = std::strtod(token.c_str(), &end);
        if (end == nullptr || *end != '\0' || !std::isfinite(out)) {
            return fail("invalid number");
        }
        return true;
    }

    bool parse_value(Value& out) {
        if (depth >= kMaxDepth) {
            return fail("document nesting is too deep");
        }
        skip_space();
        if (at_end()) {
            return fail("unexpected end of document");
        }
        ++depth;
        bool ok = false;
        const char c = peek();
        if (c == '{') {
            ok = parse_object(out);
        } else if (c == '[') {
            ok = parse_array(out);
        } else if (c == '"') {
            std::string text_value;
            ok = parse_string(text_value);
            if (ok) {
                out = Value::make_string(std::move(text_value));
            }
        } else if (c == 't') {
            ok = consume_literal("true");
            if (ok) {
                out = Value::make_bool(true);
            }
        } else if (c == 'f') {
            ok = consume_literal("false");
            if (ok) {
                out = Value::make_bool(false);
            }
        } else if (c == 'n') {
            ok = consume_literal("null");
            if (ok) {
                out = Value::make_null();
            }
        } else {
            f64 number = 0.0;
            ok = parse_number(number);
            if (ok) {
                out = Value::make_number(number);
            }
        }
        --depth;
        return ok;
    }

    bool consume_literal(std::string_view literal) {
        if (text.substr(offset, literal.size()) != literal) {
            return fail("invalid literal");
        }
        offset += literal.size();
        return true;
    }

    bool parse_object(Value& out) {
        ++offset; // '{'
        out = Value::make_object();
        skip_space();
        if (peek() == '}') {
            ++offset;
            return true;
        }
        while (true) {
            skip_space();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (peek() != ':') {
                return fail("expected ':'");
            }
            ++offset;
            Value member;
            if (!parse_value(member)) {
                return false;
            }
            out.set(std::move(key), std::move(member));
            skip_space();
            if (peek() == ',') {
                ++offset;
                continue;
            }
            if (peek() == '}') {
                ++offset;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    bool parse_array(Value& out) {
        ++offset; // '['
        out = Value::make_array();
        skip_space();
        if (peek() == ']') {
            ++offset;
            return true;
        }
        while (true) {
            Value element;
            if (!parse_value(element)) {
                return false;
            }
            out.push(std::move(element));
            skip_space();
            if (peek() == ',') {
                ++offset;
                continue;
            }
            if (peek() == ']') {
                ++offset;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }
};

void write_indent(std::string& out, int depth) {
    out.append(static_cast<usize>(depth) * 2u, ' ');
}

void write_string(std::string& out, std::string_view value) {
    out.push_back('"');
    for (const char c : value) {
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
            if (static_cast<unsigned char>(c) < 0x20u) {
                out += "\\u00";
                constexpr char kHex[] = "0123456789abcdef";
                out.push_back(kHex[(static_cast<unsigned char>(c) >> 4) & 0xFu]);
                out.push_back(kHex[static_cast<unsigned char>(c) & 0xFu]);
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back('"');
}

void write_number(std::string& out, f64 value) {
    // Shortest round-trip formatting. The previous "%.9g"-style output silently
    // changed values ("123456789.4" -> "123456789") and was not idempotent
    // ("1.23456789e+09" re-stringified as "1234567890"), which broke the save
    // checksum (it is computed over the compact text and re-verified against
    // the re-stringified DOM). to_chars always emits the shortest text that
    // parses back to the exact same double, so stringify -> parse -> stringify
    // is stable.
    char buffer[64];
    const std::to_chars_result result =
        std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
    if (result.ec == std::errc{}) {
        out.append(buffer, static_cast<usize>(result.ptr - buffer));
        return;
    }
    // Unreachable for double (the buffer above always fits); keep a round-trip
    // lossless fallback rather than silently shortening the value.
    std::ostringstream stream;
    stream.precision(17);
    stream << value;
    out += stream.str();
}

void write_value(std::string& out, const Value& value, int indent, int depth);

void write_object(std::string& out, const Value& value, int indent, int depth) {
    if (value.object().empty()) {
        out += "{}";
        return;
    }
    out += "{\n";
    for (usize index = 0; index < value.object().size(); ++index) {
        const auto& [key, member] = value.object()[index];
        write_indent(out, depth + 1);
        write_string(out, key);
        out += indent > 0 ? ": " : ":";
        write_value(out, member, indent, depth + 1);
        if (index + 1 < value.object().size()) {
            out.push_back(',');
        }
        out.push_back('\n');
    }
    write_indent(out, depth);
    out.push_back('}');
}

void write_array(std::string& out, const Value& value, int indent, int depth) {
    if (value.array().empty()) {
        out += "[]";
        return;
    }
    out += "[\n";
    for (usize index = 0; index < value.array().size(); ++index) {
        write_indent(out, depth + 1);
        write_value(out, value.array()[index], indent, depth + 1);
        if (index + 1 < value.array().size()) {
            out.push_back(',');
        }
        out.push_back('\n');
    }
    write_indent(out, depth);
    out.push_back(']');
}

void write_value(std::string& out, const Value& value, int indent, int depth) {
    switch (value.type()) {
    case Value::Type::Null:
        out += "null";
        break;
    case Value::Type::Bool:
        out += value.boolean_or(false) ? "true" : "false";
        break;
    case Value::Type::Number:
        write_number(out, value.number_or(0.0));
        break;
    case Value::Type::String:
        write_string(out, value.string_or(std::string{}));
        break;
    case Value::Type::Array:
        if (indent <= 0) {
            out.push_back('[');
            for (usize index = 0; index < value.array().size(); ++index) {
                if (index > 0) {
                    out.push_back(',');
                }
                write_value(out, value.array()[index], 0, depth + 1);
            }
            out.push_back(']');
        } else {
            write_array(out, value, indent, depth);
        }
        break;
    case Value::Type::Object:
        if (indent <= 0) {
            out.push_back('{');
            for (usize index = 0; index < value.object().size(); ++index) {
                if (index > 0) {
                    out.push_back(',');
                }
                write_string(out, value.object()[index].first);
                out.push_back(':');
                write_value(out, value.object()[index].second, 0, depth + 1);
            }
            out.push_back('}');
        } else {
            write_object(out, value, indent, depth);
        }
        break;
    }
}

} // namespace

Value Value::make_bool(bool value) {
    Value result;
    result.type_ = Type::Bool;
    result.boolean_ = value;
    return result;
}

Value Value::make_number(f64 value) {
    Value result;
    result.type_ = Type::Number;
    result.number_ = value;
    return result;
}

Value Value::make_string(std::string value) {
    Value result;
    result.type_ = Type::String;
    result.string_ = std::move(value);
    return result;
}

Value Value::make_array() {
    Value result;
    result.type_ = Type::Array;
    return result;
}

Value Value::make_object() {
    Value result;
    result.type_ = Type::Object;
    return result;
}

bool Value::boolean_or(bool fallback) const noexcept {
    return type_ == Type::Bool ? boolean_ : fallback;
}

f64 Value::number_or(f64 fallback) const noexcept {
    return type_ == Type::Number ? number_ : fallback;
}

std::string Value::string_or(std::string fallback) const {
    return type_ == Type::String ? string_ : std::move(fallback);
}

f32 Value::f32_or(f32 fallback) const noexcept {
    return type_ == Type::Number ? static_cast<f32>(number_) : fallback;
}

u32 Value::u32_or(u32 fallback) const noexcept {
    return type_ == Type::Number ? static_cast<u32>(number_) : fallback;
}

i64 Value::i64_or(i64 fallback) const noexcept {
    return type_ == Type::Number ? static_cast<i64>(number_) : fallback;
}

const Value* Value::find(std::string_view key) const noexcept {
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (const auto& [name, member] : object_) {
        if (name == key) {
            return &member;
        }
    }
    return nullptr;
}

Value* Value::find(std::string_view key) noexcept {
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (auto& [name, member] : object_) {
        if (name == key) {
            return &member;
        }
    }
    return nullptr;
}

void Value::set(std::string key, Value value) {
    if (type_ != Type::Object) {
        *this = make_object();
    }
    for (auto& [name, member] : object_) {
        if (name == key) {
            member = std::move(value);
            return;
        }
    }
    object_.emplace_back(std::move(key), std::move(value));
}

void Value::push(Value value) {
    if (type_ != Type::Array) {
        *this = make_array();
    }
    array_.push_back(std::move(value));
}

bool parse(std::string_view text, Value& out, std::string* error) {
    Parser parser{text, 0, error, 0};
    if (error != nullptr) {
        error->clear();
    }
    if (!parser.parse_value(out)) {
        return false;
    }
    parser.skip_space();
    if (!parser.at_end()) {
        return parser.fail("trailing characters");
    }
    return true;
}

std::string stringify(const Value& value, int indent) {
    std::string out;
    write_value(out, value, indent, 0);
    if (indent > 0) {
        out.push_back('\n');
    }
    return out;
}

bool read_text_file(const std::string& path, std::string& out, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path + "'";
        }
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    out = stream.str();
    return true;
}

bool write_text_file(const std::string& path, std::string_view text, std::string* error) {
    const std::filesystem::path target(path);
    std::error_code code;
    if (!target.parent_path().empty()) {
        std::filesystem::create_directories(target.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot write '" + path + "'";
        }
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file.good()) {
        if (error != nullptr) {
            *error = "write failed for '" + path + "'";
        }
        return false;
    }
    return true;
}

} // namespace whale::game::json
