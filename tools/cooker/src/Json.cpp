#include "Json.h"

#include "whale/core/Config.h"
#include "whale/core/JsonText.h"

#include <charconv>
#include <cstdint>
#include <string>

namespace whale::cooker {
namespace {

class Parser {
public:
    Parser(std::string_view text, std::string* error) : text_(text), error_(error) {}

    bool parse(JsonValue& value) {
        skip_whitespace();
        if (!parse_value(value, 0)) {
            return false;
        }
        skip_whitespace();
        if (position_ != text_.size()) {
            return fail("unexpected trailing characters");
        }
        return true;
    }

private:
    bool fail(std::string message) {
        if (error_ != nullptr && error_->empty()) {
            *error_ = std::move(message) + " at byte " + std::to_string(position_);
        }
        return false;
    }

    void skip_whitespace() {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\r' && character != '\n') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char expected) {
        if (position_ >= text_.size() || text_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    bool literal(std::string_view expected) {
        if (text_.substr(position_, expected.size()) != expected) {
            return false;
        }
        position_ += expected.size();
        return true;
    }

    bool parse_value(JsonValue& value, int depth) {
        if (depth > 64) {
            return fail("JSON nesting is too deep");
        }
        if (position_ >= text_.size()) {
            return fail("unexpected end of JSON");
        }
        switch (text_[position_]) {
        case '{':
            return parse_object(value, depth);
        case '[':
            return parse_array(value, depth);
        case '"':
            value.type = JsonValue::Type::String;
            return parse_string(value.string);
        case 't':
            if (!literal("true")) {
                return fail("invalid literal");
            }
            value.type = JsonValue::Type::Bool;
            value.boolean = true;
            return true;
        case 'f':
            if (!literal("false")) {
                return fail("invalid literal");
            }
            value.type = JsonValue::Type::Bool;
            value.boolean = false;
            return true;
        case 'n':
            if (!literal("null")) {
                return fail("invalid literal");
            }
            value.type = JsonValue::Type::Null;
            return true;
        default:
            if (text_[position_] == '-' || (text_[position_] >= '0' && text_[position_] <= '9')) {
                return parse_number(value);
            }
            return fail("unexpected character");
        }
    }

    bool parse_object(JsonValue& value, int depth) {
        value.type = JsonValue::Type::Object;
        ++position_; // {
        skip_whitespace();
        if (consume('}')) {
            return true;
        }
        while (true) {
            skip_whitespace();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (!consume(':')) {
                return fail("expected ':' after object key");
            }
            skip_whitespace();
            JsonValue child;
            if (!parse_value(child, depth + 1)) {
                return false;
            }
            value.object.emplace_back(std::move(key), std::move(child));
            skip_whitespace();
            if (consume('}')) {
                return true;
            }
            if (!consume(',')) {
                return fail("expected ',' or '}' in object");
            }
        }
    }

    bool parse_array(JsonValue& value, int depth) {
        value.type = JsonValue::Type::Array;
        ++position_; // [
        skip_whitespace();
        if (consume(']')) {
            return true;
        }
        while (true) {
            skip_whitespace();
            JsonValue child;
            if (!parse_value(child, depth + 1)) {
                return false;
            }
            value.array.push_back(std::move(child));
            skip_whitespace();
            if (consume(']')) {
                return true;
            }
            if (!consume(',')) {
                return fail("expected ',' or ']' in array");
            }
        }
    }

    bool parse_hex4(u32& value) {
        const auto fail_here = [this](std::string_view message) {
            (void)fail(std::string(message));
        };
        return core::json::scan_hex4(text_, position_, value, fail_here);
    }

    // The string scan and its hex-escape reader are shared with the engine's JSON
    // readers; see engine/core/include/whale/core/JsonText.h. This reader has
    // always accepted a lone low surrogate and encoded it as a code point, so
    // that is what it asks the shared scanner for.
    bool parse_string(std::string& output) {
        const auto fail_here = [this](std::string_view message) {
            (void)fail(std::string(message));
        };
        return core::json::scan_string(text_, position_, output, fail_here,
                                       /*reject_lone_low_surrogate=*/false);
    }

    bool parse_number(JsonValue& value) {
        const usize begin = position_;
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
        if (position_ == begin) {
            return fail("invalid number");
        }
        const char* first = text_.data() + begin;
        const char* last = text_.data() + position_;
        std::from_chars_result result = std::from_chars(first, last, value.number);
        if (result.ec != std::errc{} || result.ptr != last) {
            return fail("invalid number");
        }
        value.type = JsonValue::Type::Number;
        return true;
    }

    std::string_view text_;
    std::string* error_ = nullptr;
    usize position_ = 0;
};

} // namespace

const JsonValue* JsonValue::find(std::string_view key) const {
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

bool parse_json(std::string_view text, JsonValue& value, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    Parser parser(text, error);
    return parser.parse(value);
}

} // namespace whale::cooker
