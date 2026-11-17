#include "whale/facet/Json.h"
#include "whale/core/JsonText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace whale::facet::json {
namespace {

// The same cap the scene JSON parser applies: facet documents are authored by
// tools, so anything nested this deep is hostile input or a generator bug.
constexpr int kMaxNestingDepth = 128;

class Parser {
public:
    Parser(std::string_view text, std::string* error) : text_(text), error_(error) {}

    bool run(Value& out) {
        skip_space();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_space();
        if (position_ != text_.size()) {
            return fail("unexpected trailing characters");
        }
        return true;
    }

private:
    bool fail(std::string message) {
        if (error_ != nullptr) {
            *error_ = std::move(message) + " at byte " + std::to_string(position_);
        }
        return false;
    }

    void skip_space() {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
                ++position_;
                continue;
            }
            if (character == '/' && position_ + 1 < text_.size()) {
                if (text_[position_ + 1] == '/') {
                    position_ += 2;
                    while (position_ < text_.size() && text_[position_] != '\n') {
                        ++position_;
                    }
                    continue;
                }
                if (text_[position_ + 1] == '*') {
                    position_ += 2;
                    while (position_ + 1 < text_.size() &&
                           !(text_[position_] == '*' && text_[position_ + 1] == '/')) {
                        ++position_;
                    }
                    position_ = std::min(text_.size(), position_ + 2);
                    continue;
                }
            }
            break;
        }
    }

    bool parse_value(Value& out, int depth) {
        // Containers recurse through parse_value, so a hostile document made of
        // nested brackets would otherwise run until the stack dies. The scene
        // JSON parser caps at the same depth.
        if (depth > kMaxNestingDepth) {
            return fail("JSON nesting is too deep");
        }
        if (position_ >= text_.size()) {
            return fail("expected a value");
        }
        const char character = text_[position_];
        if (character == '{') {
            return parse_object(out, depth);
        }
        if (character == '[') {
            return parse_array(out, depth);
        }
        if (character == '"') {
            out.type = Value::Type::String;
            return parse_string(out.text);
        }
        if (character == 't') {
            if (!consume("true")) {
                return fail("expected true");
            }
            out = Value::make_bool(true);
            return true;
        }
        if (character == 'f') {
            if (!consume("false")) {
                return fail("expected false");
            }
            out = Value::make_bool(false);
            return true;
        }
        if (character == 'n') {
            if (!consume("null")) {
                return fail("expected null");
            }
            out = Value::make_null();
            return true;
        }
        return parse_number(out);
    }

    bool consume(std::string_view token) {
        if (text_.substr(position_, token.size()) != token) {
            return false;
        }
        position_ += token.size();
        return true;
    }

    bool parse_object(Value& out, int depth) {
        out = Value::make_object();
        ++position_;
        skip_space();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }
        while (position_ < text_.size()) {
            skip_space();
            if (position_ >= text_.size() || text_[position_] != '"') {
                return fail("expected an object key");
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (position_ >= text_.size() || text_[position_] != ':') {
                return fail("expected ':' after an object key");
            }
            ++position_;
            skip_space();
            Value value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                skip_space();
                if (position_ < text_.size() && text_[position_] == '}') {
                    ++position_;
                    return true;
                }
                continue;
            }
            if (position_ < text_.size() && text_[position_] == '}') {
                ++position_;
                return true;
            }
            return fail("expected ',' or '}'");
        }
        return fail("unterminated object");
    }

    bool parse_array(Value& out, int depth) {
        out = Value::make_array();
        ++position_;
        skip_space();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        while (position_ < text_.size()) {
            skip_space();
            Value value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_space();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                skip_space();
                if (position_ < text_.size() && text_[position_] == ']') {
                    ++position_;
                    return true;
                }
                continue;
            }
            if (position_ < text_.size() && text_[position_] == ']') {
                ++position_;
                return true;
            }
            return fail("expected ',' or ']'");
        }
        return fail("unterminated array");
    }

    bool parse_string(std::string& out) {
        ++position_;
        out.clear();
        while (position_ < text_.size()) {
            const char character = text_[position_++];
            if (character == '"') {
                return true;
            }
            if (character == '\\') {
                if (position_ >= text_.size()) {
                    return fail("unterminated escape");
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
                        return fail("short unicode escape");
                    }
                    u32 codepoint = 0;
                    for (u32 index = 0; index < 4; ++index) {
                        const char hex = text_[position_++];
                        codepoint <<= 4;
                        if (hex >= '0' && hex <= '9') {
                            codepoint |= static_cast<u32>(hex - '0');
                        } else if (hex >= 'a' && hex <= 'f') {
                            codepoint |= static_cast<u32>(hex - 'a' + 10);
                        } else if (hex >= 'A' && hex <= 'F') {
                            codepoint |= static_cast<u32>(hex - 'A' + 10);
                        } else {
                            return fail("bad unicode escape");
                        }
                    }
                    core::json::append_utf8(out, codepoint);
                    break;
                }
                default:
                    return fail("unknown escape");
                }
                continue;
            }
            out.push_back(character);
        }
        return fail("unterminated string");
    }

    bool parse_number(Value& out) {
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
            return fail("invalid number");
        }
        const std::string token(text_.substr(start, position_ - start));
        char* end = nullptr;
        const f64 value = std::strtod(token.c_str(), &end);
        if (end == token.c_str()) {
            return fail("invalid number");
        }
        out = Value::make_number(value);
        return true;
    }

    std::string_view text_;
    std::string* error_ = nullptr;
    usize position_ = 0;
};

void write_string(std::string& out, std::string_view value) {
    out.push_back('"');
    for (char character : value) {
        switch (character) {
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
            if (static_cast<unsigned char>(character) < 0x20u) {
                char buffer[8]{};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              static_cast<unsigned int>(static_cast<unsigned char>(character)));
                out += buffer;
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
}

void write_number(std::string& out, f64 value) {
    if (!std::isfinite(value)) {
        out += "0";
        return;
    }
    if (value == std::floor(value) && std::fabs(value) < 1.0e15) {
        char buffer[32]{};
        std::snprintf(buffer, sizeof(buffer), "%.0f", value);
        out += buffer;
        return;
    }
    char buffer[40]{};
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    out += buffer;
}

void write_value(std::string& out, const Value& value, int indent, int depth) {
    const auto newline = [&](int level) {
        if (indent <= 0) {
            return;
        }
        out.push_back('\n');
        out.append(static_cast<usize>(level * indent), ' ');
    };
    switch (value.type) {
    case Value::Type::Null:
        out += "null";
        break;
    case Value::Type::Bool:
        out += value.boolean ? "true" : "false";
        break;
    case Value::Type::Number:
        write_number(out, value.number);
        break;
    case Value::Type::String:
        write_string(out, value.text);
        break;
    case Value::Type::Array:
        if (value.array.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        for (usize index = 0; index < value.array.size(); ++index) {
            if (index != 0) {
                out.push_back(',');
            }
            newline(depth + 1);
            write_value(out, value.array[index], indent, depth + 1);
        }
        newline(depth);
        out.push_back(']');
        break;
    case Value::Type::Object:
        if (value.object.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        for (usize index = 0; index < value.object.size(); ++index) {
            if (index != 0) {
                out.push_back(',');
            }
            newline(depth + 1);
            write_string(out, value.object[index].first);
            out += ": ";
            write_value(out, value.object[index].second, indent, depth + 1);
        }
        newline(depth);
        out.push_back('}');
        break;
    }
}

} // namespace

const Value* Value::find(std::string_view key) const {
    for (const auto& entry : object) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

Value* Value::find(std::string_view key) {
    for (auto& entry : object) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

const Value& Value::at(std::string_view key) const {
    static const Value kNull;
    const Value* found = find(key);
    return found != nullptr ? *found : kNull;
}

void Value::set(std::string key, Value value) {
    if (Value* existing = find(key)) {
        *existing = std::move(value);
        return;
    }
    object.emplace_back(std::move(key), std::move(value));
}

bool parse(std::string_view text, Value& out, std::string* error) {
    Parser parser(text, error);
    return parser.run(out);
}

std::string write(const Value& value, int indent) {
    std::string out;
    write_value(out, value, indent, 0);
    return out;
}

} // namespace whale::facet::json
