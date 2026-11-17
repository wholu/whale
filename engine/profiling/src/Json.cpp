#include "whale/profiling/Json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace whale::profiling::json {
namespace {

void dump_value(const Value& value, std::string& out, int indent, int depth);

void indent_to(std::string& out, int count) {
    out.append(static_cast<usize>(count), ' ');
}

void dump_string(std::string_view text, std::string& out) {
    out.push_back('"');
    out += escape(text);
    out.push_back('"');
}

void dump_number(f64 number, std::string& out) {
    if (!std::isfinite(number)) {
        out += "0";
        return;
    }
    char buffer[48]{};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number, std::chars_format::fixed, 4);
    if (result.ec == std::errc{}) {
        // Trim trailing zeros so integer counters read as integers and floating-point changes
        // stay visible at four decimals.
        auto length = static_cast<usize>(result.ptr - buffer);
        while (length > 0 && buffer[length - 1] == '0') {
            --length;
        }
        if (length > 0 && buffer[length - 1] == '.') {
            --length;
        }
        if (length == 0 || (length == 1 && buffer[0] == '-')) {
            out.push_back('0');
        } else {
            out.append(buffer, length);
        }
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.4f", number);
        out += buffer;
    }
}

void dump_value(const Value& value, std::string& out, int indent, int depth) {
    switch (value.type) {
    case Value::Type::Null:
        out += "null";
        break;
    case Value::Type::Bool:
        out += value.boolean ? "true" : "false";
        break;
    case Value::Type::Number:
        dump_number(value.number, out);
        break;
    case Value::Type::String:
        dump_string(value.string, out);
        break;
    case Value::Type::Array: {
        if (value.array.empty()) {
            out += "[]";
            break;
        }
        out += "[\n";
        for (usize index = 0; index < value.array.size(); ++index) {
            indent_to(out, indent * (depth + 1));
            dump_value(value.array[index], out, indent, depth + 1);
            if (index + 1 < value.array.size()) {
                out.push_back(',');
            }
            out.push_back('\n');
        }
        indent_to(out, indent * depth);
        out.push_back(']');
        break;
    }
    case Value::Type::Object: {
        if (value.object.empty()) {
            out += "{}";
            break;
        }
        out += "{\n";
        for (usize index = 0; index < value.object.size(); ++index) {
            indent_to(out, indent * (depth + 1));
            dump_string(value.object[index].first, out);
            out += ": ";
            dump_value(value.object[index].second, out, indent, depth + 1);
            if (index + 1 < value.object.size()) {
                out.push_back(',');
            }
            out.push_back('\n');
        }
        indent_to(out, indent * depth);
        out.push_back('}');
        break;
    }
    }
}

class Parser {
public:
    Parser(std::string_view text, std::string& error) : text_(text), error_(error) {}

    bool parse_document(Value& out) {
        skip_space();
        if (!parse_value(out)) {
            return false;
        }
        skip_space();
        if (position_ != text_.size()) {
            return fail("trailing characters");
        }
        return true;
    }

private:
    bool fail(const char* message) {
        if (error_.empty()) {
            error_ = std::string(message) + " at byte " + std::to_string(position_);
        }
        return false;
    }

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

    [[nodiscard]] bool consume(char expected) {
        if (position_ < text_.size() && text_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    // Bounded recursion: a capture document is a handful of levels deep, and the
    // parser frames plus the recursive Value destruction would otherwise let a few
    // thousand open brackets overflow the stack.
    static constexpr u32 kMaxDepth = 64;

    bool parse_value(Value& out) {
        skip_space();
        if (position_ >= text_.size()) {
            return fail("unexpected end of input");
        }
        const char c = text_[position_];
        if (c == '{' || c == '[') {
            if (depth_ >= kMaxDepth) {
                return fail("nesting is too deep");
            }
            ++depth_;
            const bool parsed = c == '{' ? parse_object(out) : parse_array(out);
            --depth_;
            return parsed;
        }
        if (c == '"') {
            out.type = Value::Type::String;
            return parse_string(out.string);
        }
        if (c == 't') {
            if (text_.substr(position_, 4) != "true") {
                return fail("invalid literal");
            }
            position_ += 4;
            out.type = Value::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f') {
            if (text_.substr(position_, 5) != "false") {
                return fail("invalid literal");
            }
            position_ += 5;
            out.type = Value::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n') {
            if (text_.substr(position_, 4) != "null") {
                return fail("invalid literal");
            }
            position_ += 4;
            out.type = Value::Type::Null;
            return true;
        }
        return parse_number(out);
    }

    bool parse_object(Value& out) {
        ++position_; // {
        out.type = Value::Type::Object;
        skip_space();
        if (consume('}')) {
            return true;
        }
        while (true) {
            skip_space();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (!consume(':')) {
                return fail("expected ':'");
            }
            Value member;
            if (!parse_value(member)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(member));
            skip_space();
            if (consume('}')) {
                return true;
            }
            if (!consume(',')) {
                return fail("expected ',' or '}'");
            }
        }
    }

    bool parse_array(Value& out) {
        ++position_; // [
        out.type = Value::Type::Array;
        skip_space();
        if (consume(']')) {
            return true;
        }
        while (true) {
            Value element;
            if (!parse_value(element)) {
                return false;
            }
            out.array.push_back(std::move(element));
            skip_space();
            if (consume(']')) {
                return true;
            }
            if (!consume(',')) {
                return fail("expected ',' or ']'");
            }
        }
    }

    bool parse_string(std::string& out) {
        if (!consume('"')) {
            return fail("expected string");
        }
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
            const char escape_char = text_[position_++];
            switch (escape_char) {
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
                        return fail("invalid unicode escape");
                    }
                }
                // The harness only emits ASCII, so a full UTF-16 surrogate decoder is overkill.
                if (code < 0x80) {
                    out.push_back(static_cast<char>(code));
                } else {
                    out.push_back('?');
                }
                break;
            }
            default:
                return fail("unknown escape");
            }
        }
        return fail("unterminated string");
    }

    bool parse_number(Value& out) {
        const char* begin = text_.data() + position_;
        char* end = nullptr;
        const f64 value = std::strtod(begin, &end);
        if (end == begin) {
            return fail("invalid number");
        }
        position_ += static_cast<usize>(end - begin);
        out.type = Value::Type::Number;
        out.number = value;
        return true;
    }

    std::string_view text_;
    std::string& error_;
    usize position_ = 0;
    u32 depth_ = 0;
};

} // namespace

const Value* Value::find(std::string_view key) const {
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

const Value* Value::at(usize index) const {
    if (type != Type::Array || index >= array.size()) {
        return nullptr;
    }
    return &array[index];
}

u64 Value::as_u64(u64 fallback) const {
    if (type != Type::Number || number < 0.0) {
        return fallback;
    }
    return static_cast<u64>(number);
}

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char c : text) {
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
                char buffer[8]{};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
                out += buffer;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

std::string dump(const Value& value, int indent) {
    std::string out;
    dump_value(value, out, indent, 0);
    return out;
}

bool parse(std::string_view text, Value& out, std::string& error) {
    error.clear();
    out = Value{};
    Parser parser(text, error);
    return parser.parse_document(out);
}

} // namespace whale::profiling::json
