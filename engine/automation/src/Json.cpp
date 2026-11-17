#include "whale/automation/Json.h"

#include "whale/core/JsonText.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>

namespace whale::automation {
namespace {

[[nodiscard]] bool is_digit(char character) noexcept {
    return character >= '0' && character <= '9';
}

// Process-wide opt-in; false keeps the v1 byte-identical responses.
std::atomic<bool> g_strict_integer_validation{false};

void append_escaped(std::string& out, std::string_view text) {
    out.push_back('"');
    for (const char character : text) {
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
            if (static_cast<unsigned char>(character) < 0x20u) {
                static constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[(static_cast<unsigned char>(character) >> 4u) & 0xFu]);
                out.push_back(kHex[static_cast<unsigned char>(character) & 0xFu]);
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
}

class Parser final {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    [[nodiscard]] bool parse(Json& out, std::string& error) {
        skip_whitespace();
        if (!parse_value(out, 0)) {
            error = error_.empty() ? "invalid JSON" : error_;
            return false;
        }
        skip_whitespace();
        if (position_ != text_.size()) {
            error = "trailing data after JSON document";
            return false;
        }
        return true;
    }

private:
    [[nodiscard]] bool parse_value(Json& out, int depth) {
        if (depth > 128) {
            error_ = "JSON nesting is too deep";
            return false;
        }
        if (position_ >= text_.size()) {
            error_ = "unexpected end of JSON";
            return false;
        }
        switch (text_[position_]) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"': {
            std::string value;
            if (!parse_string(value)) {
                return false;
            }
            out = Json(std::move(value));
            return true;
        }
        case 't':
            return parse_literal("true", Json(true), out);
        case 'f':
            return parse_literal("false", Json(false), out);
        case 'n':
            return parse_literal("null", Json(), out);
        default:
            return parse_number(out);
        }
    }

    [[nodiscard]] bool parse_literal(std::string_view literal, Json value, Json& out) {
        if (text_.substr(position_, literal.size()) != literal) {
            error_ = "invalid JSON literal";
            return false;
        }
        position_ += literal.size();
        out = std::move(value);
        return true;
    }

    [[nodiscard]] bool parse_object(Json& out, int depth) {
        out = Json::object();
        ++position_;
        skip_whitespace();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }
        for (;;) {
            skip_whitespace();
            std::string key;
            if (position_ >= text_.size() || text_[position_] != '"' || !parse_string(key)) {
                error_ = "expected a JSON object key";
                return false;
            }
            skip_whitespace();
            if (position_ >= text_.size() || text_[position_] != ':') {
                error_ = "expected ':' after JSON object key";
                return false;
            }
            ++position_;
            skip_whitespace();
            Json value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.set(std::move(key), std::move(value));
            skip_whitespace();
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON object";
                return false;
            }
            if (text_[position_] == '}') {
                ++position_;
                return true;
            }
            if (text_[position_] != ',') {
                error_ = "expected ',' or '}' in JSON object";
                return false;
            }
            ++position_;
        }
    }

    [[nodiscard]] bool parse_array(Json& out, int depth) {
        out = Json::array();
        ++position_;
        skip_whitespace();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        for (;;) {
            skip_whitespace();
            Json value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.push(std::move(value));
            skip_whitespace();
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON array";
                return false;
            }
            if (text_[position_] == ']') {
                ++position_;
                return true;
            }
            if (text_[position_] != ',') {
                error_ = "expected ',' or ']' in JSON array";
                return false;
            }
            ++position_;
        }
    }

    [[nodiscard]] bool parse_string(std::string& out) {
        // The string scan and its hex-escape reader are shared with the game
        // module's JSON reader; see engine/core/include/whale/core/JsonText.h.
        // This reader has always rejected a lone low surrogate, so that is what
        // it asks the shared scanner for.
        const auto fail_here = [this](std::string_view message) { error_ = std::string(message); };
        return core::json::scan_string(text_, position_, out, fail_here,
                                       /*reject_lone_low_surrogate=*/true);
    }

    [[nodiscard]] bool parse_number(Json& out) {
        const usize start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        if (position_ >= text_.size()) {
            error_ = "truncated JSON number";
            return false;
        }
        if (text_[position_] == '0') {
            ++position_;
        } else if (text_[position_] >= '1' && text_[position_] <= '9') {
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        } else {
            error_ = "invalid JSON number";
            return false;
        }
        bool floating = false;
        if (position_ < text_.size() && text_[position_] == '.') {
            floating = true;
            ++position_;
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                error_ = "invalid JSON fraction";
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            floating = true;
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                error_ = "invalid JSON exponent";
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }

        const std::string_view token = text_.substr(start, position_ - start);
        if (!floating) {
            i64 integer = 0;
            const auto result = std::from_chars(token.data(), token.data() + token.size(), integer);
            if (result.ec == std::errc() && result.ptr == token.data() + token.size()) {
                out = Json(integer);
                return true;
            }
        }
        double number = 0.0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), number);
        if (result.ec != std::errc() || result.ptr != token.data() + token.size()) {
            error_ = "JSON number is out of range";
            return false;
        }
        if (!std::isfinite(number)) {
            error_ = "JSON number is not finite";
            return false;
        }
        out = Json(number);
        return true;
    }

    void skip_whitespace() {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r') {
                break;
            }
            ++position_;
        }
    }

    std::string_view text_;
    usize position_ = 0;
    std::string error_;
};

} // namespace

Json::Json(bool value) : type_(Type::Bool), bool_(value) {}

Json::Json(int value) : type_(Type::Number), integer_(true), integer_value_(value) {}

Json::Json(u32 value) : type_(Type::Number), integer_(true), integer_value_(value) {}

Json::Json(i64 value) : type_(Type::Number), integer_(true), integer_value_(value) {}

Json::Json(u64 value) : type_(Type::Number) {
    if (value <= static_cast<u64>(std::numeric_limits<i64>::max())) {
        integer_ = true;
        integer_value_ = static_cast<i64>(value);
    } else {
        number_ = static_cast<double>(value);
    }
}

Json::Json(double value) : type_(Type::Number), number_(value) {
    if (std::isfinite(value) && value >= -9223372036854775808.0 &&
        value < 9223372036854775808.0 && std::floor(value) == value) {
        integer_ = true;
        integer_value_ = static_cast<i64>(value);
    }
}

Json::Json(const char* value) : type_(Type::String), string_(value == nullptr ? "" : value) {}

Json::Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

Json Json::array() {
    Json value;
    value.type_ = Type::Array;
    return value;
}

Json Json::object() {
    Json value;
    value.type_ = Type::Object;
    return value;
}

Json Json::parse(std::string_view text, std::string* error) {
    Json value;
    std::string message;
    Parser parser(text);
    if (!parser.parse(value, message)) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return Json();
    }
    if (error != nullptr) {
        error->clear();
    }
    return value;
}

bool Json::as_bool(bool fallback) const noexcept {
    return type_ == Type::Bool ? bool_ : fallback;
}

double Json::as_number(double fallback) const noexcept {
    if (type_ != Type::Number) {
        return fallback;
    }
    return integer_ ? static_cast<double>(integer_value_) : number_;
}

i64 Json::as_i64(i64 fallback) const noexcept {
    if (type_ != Type::Number) {
        return fallback;
    }
    if (integer_) {
        return integer_value_;
    }
    if (!std::isfinite(number_) || number_ < -9223372036854775808.0 ||
        number_ >= 9223372036854775808.0) {
        return fallback;
    }
    return static_cast<i64>(number_);
}

u64 Json::as_u64(u64 fallback) const noexcept {
    if (type_ != Type::Number) {
        return fallback;
    }
    if (integer_) {
        return integer_value_ < 0 ? fallback : static_cast<u64>(integer_value_);
    }
    if (!std::isfinite(number_) || number_ < 0.0 ||
        number_ >= 18446744073709551616.0) {
        return fallback;
    }
    return static_cast<u64>(number_);
}

u32 Json::as_u32(u32 fallback) const noexcept {
    const u64 value = as_u64(fallback);
    return value > std::numeric_limits<u32>::max() ? fallback : static_cast<u32>(value);
}

const std::string& Json::as_string() const noexcept {
    static const std::string empty;
    return type_ == Type::String ? string_ : empty;
}

std::string& Json::as_string() noexcept {
    if (type_ != Type::String) {
        type_ = Type::String;
        string_.clear();
    }
    return string_;
}

const Json::Array& Json::as_array() const noexcept {
    static const Array empty;
    return type_ == Type::Array ? array_ : empty;
}

Json::Array& Json::as_array() noexcept {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    return array_;
}

const Json::Object& Json::as_object() const noexcept {
    static const Object empty;
    return type_ == Type::Object ? object_ : empty;
}

Json::Object& Json::as_object() noexcept {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    return object_;
}

const Json* Json::find(std::string_view key) const noexcept {
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (const auto& [name, value] : object_) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

Json* Json::find(std::string_view key) noexcept {
    if (type_ != Type::Object) {
        return nullptr;
    }
    for (auto& [name, value] : object_) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

Json& Json::operator[](std::string_view key) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& [name, value] : object_) {
        if (name == key) {
            return value;
        }
    }
    object_.emplace_back(std::string(key), Json());
    return object_.back().second;
}

void Json::set(std::string key, Json value) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& [name, existing] : object_) {
        if (name == key) {
            existing = std::move(value);
            return;
        }
    }
    object_.emplace_back(std::move(key), std::move(value));
}

void Json::push(Json value) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    array_.push_back(std::move(value));
}

std::string Json::dump() const {
    std::string out;
    switch (type_) {
    case Type::Null:
        out = "null";
        break;
    case Type::Bool:
        out = bool_ ? "true" : "false";
        break;
    case Type::Number: {
        char buffer[64] = {};
        if (integer_) {
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), integer_value_);
            out.assign(buffer, result.ptr);
        } else if (!std::isfinite(number_)) {
            out = "null";
        } else {
            const auto result =
                std::to_chars(buffer, buffer + sizeof(buffer), number_, std::chars_format::general);
            out.assign(buffer, result.ptr);
        }
        break;
    }
    case Type::String:
        append_escaped(out, string_);
        break;
    case Type::Array: {
        out.push_back('[');
        for (usize index = 0; index < array_.size(); ++index) {
            if (index != 0) {
                out.push_back(',');
            }
            out += array_[index].dump();
        }
        out.push_back(']');
        break;
    }
    case Type::Object: {
        out.push_back('{');
        for (usize index = 0; index < object_.size(); ++index) {
            if (index != 0) {
                out.push_back(',');
            }
            append_escaped(out, object_[index].first);
            out.push_back(':');
            out += object_[index].second.dump();
        }
        out.push_back('}');
        break;
    }
    }
    return out;
}

bool Json::operator==(const Json& other) const noexcept {
    if (type_ != other.type_) {
        return false;
    }
    switch (type_) {
    case Type::Null:
        return true;
    case Type::Bool:
        return bool_ == other.bool_;
    case Type::Number:
        if (integer_ && other.integer_) {
            return integer_value_ == other.integer_value_;
        }
        return as_number() == other.as_number();
    case Type::String:
        return string_ == other.string_;
    case Type::Array:
        return array_ == other.array_;
    case Type::Object:
        return object_ == other.object_;
    }
    return false;
}

void set_strict_integer_validation(bool enabled) noexcept {
    g_strict_integer_validation.store(enabled, std::memory_order_relaxed);
}

bool strict_integer_validation_enabled() noexcept {
    return g_strict_integer_validation.load(std::memory_order_relaxed);
}

std::string IntegerFieldSpec::field() const {
    const usize bracket = path.find('[');
    const usize dot = path.find('.');
    const usize end = std::min(bracket, dot);
    return end == std::string::npos ? path : path.substr(0, end);
}

const char* IntegerFieldSpec::kind_name() const noexcept {
    switch (kind) {
    case IntegerKind::U32:
        return "u32";
    case IntegerKind::U64:
        return "u64";
    case IntegerKind::I64:
        return "i64";
    }
    return "u64";
}

IntegerFieldSpec IntegerFieldSpec::u32(std::string path) {
    IntegerFieldSpec spec;
    spec.kind = IntegerKind::U32;
    spec.path = std::move(path);
    return spec;
}

IntegerFieldSpec IntegerFieldSpec::u64(std::string path) {
    IntegerFieldSpec spec;
    spec.kind = IntegerKind::U64;
    spec.path = std::move(path);
    return spec;
}

IntegerFieldSpec IntegerFieldSpec::i64(std::string path) {
    IntegerFieldSpec spec;
    spec.kind = IntegerKind::I64;
    spec.path = std::move(path);
    return spec;
}

IntegerFieldSpec IntegerFieldSpec::bounded(::whale::i64 lower, ::whale::u64 upper) const {
    IntegerFieldSpec spec = *this;
    spec.has_bounds = true;
    spec.min = lower;
    spec.max = upper;
    return spec;
}

Json IntegerDiagnostic::to_json() const {
    Json value = Json::object();
    value.set("field", field);
    value.set("kind", kind);
    value.set("message", message);
    value.set("path", path);
    return value;
}

bool check_integer_argument(const Json& value, const IntegerFieldSpec& spec, u64& out,
                            IntegerDiagnostic& diagnostic) {
    diagnostic = IntegerDiagnostic{};
    const auto fail = [&](std::string message) {
        diagnostic.field = spec.field();
        diagnostic.kind = spec.kind_name();
        diagnostic.message = std::move(message);
        diagnostic.path = spec.path;
        return false;
    };

    if (!strict_integer_validation_enabled()) {
        // Legacy decode: exactly the value the v1 extraction sites used before
        // their narrowing/clamping. No bounds, no diagnostics, no rejection.
        out = spec.kind == IntegerKind::I64 ? static_cast<u64>(value.as_i64(0)) : value.as_u64(0);
        return true;
    }

    // Numeric strings are not integers at this boundary, and a JSON document
    // cannot carry NaN/Infinity; programmatic Json values still must not pass.
    if (!value.is_number()) {
        return fail("value must be a JSON number (numeric strings are not accepted)");
    }
    const double number = value.as_number();
    if (!std::isfinite(number)) {
        return fail("value must be finite");
    }

    // The type range is checked BEFORE narrowing. A fractional value that is
    // inside the range still truncates (parity: 1.9 imports as 1); a value
    // that is already outside the range does not get a second chance after
    // truncation (4294967295.9 is not a u32). `out` holds the decoded value in
    // every case, even when the range check fails, so declared bounds can be
    // reported first when they exist.
    bool within_type_range = false;
    const char* type_range_message = "";
    switch (spec.kind) {
    case IntegerKind::U32:
        within_type_range = number >= 0.0 && number <= 4294967295.0;
        type_range_message = "value is outside the u32 type range [0, 4294967295]";
        out = value.as_u64(0);
        break;
    case IntegerKind::U64:
        // Values >= 2^63 arrive here through the existing as_u64 path and keep
        // their exact bit pattern (e.g. 9223372036854775808).
        within_type_range = number >= 0.0 && number < 18446744073709551616.0;
        type_range_message = "value is outside the u64 type range [0, 18446744073709551615]";
        out = value.as_u64(0);
        break;
    case IntegerKind::I64:
        within_type_range = number >= -9223372036854775808.0 && number < 9223372036854775808.0;
        type_range_message =
            "value is outside the i64 type range [-9223372036854775808, 9223372036854775807]";
        out = static_cast<u64>(value.as_i64(0));
        break;
    }

    // Declared bounds win over the type range as the effective contract: when
    // present, their numbers are what the diagnostic reports ("from 0 to 10"),
    // even if the value also happens to exceed the underlying type's range.
    if (spec.has_bounds) {
        if (spec.kind == IntegerKind::I64) {
            const i64 signed_value = static_cast<i64>(out);
            if (signed_value < spec.min || signed_value > static_cast<i64>(spec.max)) {
                return fail("value is outside declared bounds from " + std::to_string(spec.min) +
                            " to " + std::to_string(static_cast<i64>(spec.max)));
            }
        } else if (out < static_cast<u64>(spec.min) || out > spec.max) {
            return fail("value is outside declared bounds from " + std::to_string(spec.min) +
                        " to " + std::to_string(spec.max));
        }
    }
    if (!within_type_range) {
        return fail(type_range_message);
    }
    return true;
}

std::vector<IntegerDiagnostic> validate_integer_arguments(
    const Json& params, std::span<const IntegerFieldSpec> specs) {
    std::vector<IntegerDiagnostic> diagnostics;
    if (!strict_integer_validation_enabled()) {
        return diagnostics;
    }
    for (const IntegerFieldSpec& spec : specs) {
        const bool every_element =
            spec.path.size() >= 2 && spec.path.compare(spec.path.size() - 2u, 2u, "[]") == 0;
        const std::string key =
            every_element ? spec.path.substr(0u, spec.path.size() - 2u) : spec.path;
        const Json* value = params.find(key);
        if (value == nullptr) {
            continue;
        }
        if (every_element) {
            if (!value->is_array()) {
                continue; // The handler still owns the shape check.
            }
            for (usize index = 0; index < value->as_array().size(); ++index) {
                IntegerFieldSpec element = spec;
                element.path = key + "[" + std::to_string(index) + "]";
                u64 decoded = 0;
                IntegerDiagnostic diagnostic;
                if (!check_integer_argument(value->as_array()[index], element, decoded, diagnostic)) {
                    diagnostics.push_back(std::move(diagnostic));
                }
            }
            continue;
        }
        u64 decoded = 0;
        IntegerDiagnostic diagnostic;
        if (!check_integer_argument(*value, spec, decoded, diagnostic)) {
            diagnostics.push_back(std::move(diagnostic));
        }
    }
    return diagnostics;
}

} // namespace whale::automation
