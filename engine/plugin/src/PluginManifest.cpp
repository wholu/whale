#include "whale/plugin/PluginManifest.h"

#include "whale/plugin/PluginApi.h"
#include "whale/core/JsonText.h"
#include "whale/core/Array.h"

#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::plugin {
namespace {

constexpr usize kMaxJsonDepth = 32;
constexpr usize kMaxBinaryPath = 260;

// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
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
    [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept;
};
// Defined after JsonValue is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    JsonValue second;
};

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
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


class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    [[nodiscard]] bool parse(JsonValue& out, std::string& error) {
        skip_whitespace();
        if (!parse_value(out, 0)) {
            error = std::move(error_);
            return false;
        }
        skip_whitespace();
        if (position_ != text_.size()) {
            error_ = std::format("unexpected trailing content at byte {}", position_);
            error = std::move(error_);
            return false;
        }
        return true;
    }

private:
    [[nodiscard]] bool fail(std::string_view message) {
        error_ = std::format("{} at byte {}", message, position_);
        return false;
    }

    void skip_whitespace() noexcept {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                break;
            }
            ++position_;
        }
    }

    [[nodiscard]] bool consume(char expected) {
        if (position_ >= text_.size() || text_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    [[nodiscard]] bool match(std::string_view literal) {
        if (text_.substr(position_, literal.size()) != literal) {
            return false;
        }
        position_ += literal.size();
        return true;
    }

    [[nodiscard]] bool parse_value(JsonValue& out, usize depth) {
        if (depth > kMaxJsonDepth) {
            return fail("JSON nesting is too deep");
        }
        skip_whitespace();
        if (position_ >= text_.size()) {
            return fail("unexpected end of document");
        }
        switch (text_[position_]) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"':
            out.type = JsonValue::Type::String;
            return parse_string(out.string);
        case 't':
            if (match("true")) {
                out.type = JsonValue::Type::Bool;
                out.boolean = true;
                return true;
            }
            return fail("invalid literal");
        case 'f':
            if (match("false")) {
                out.type = JsonValue::Type::Bool;
                out.boolean = false;
                return true;
            }
            return fail("invalid literal");
        case 'n':
            if (match("null")) {
                out.type = JsonValue::Type::Null;
                return true;
            }
            return fail("invalid literal");
        default:
            return parse_number(out);
        }
    }

    [[nodiscard]] bool parse_object(JsonValue& out, usize depth) {
        out.type = JsonValue::Type::Object;
        ++position_; // '{'
        skip_whitespace();
        if (consume('}')) {
            return true;
        }
        while (true) {
            skip_whitespace();
            if (position_ >= text_.size() || text_[position_] != '"') {
                return fail("expected an object key");
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            for (const auto& [existing, value] : out.object) {
                (void)value;
                if (existing == key) {
                    return fail("duplicate object key '" + key + "'");
                }
            }
            skip_whitespace();
            if (!consume(':')) {
                return fail("expected ':' after an object key");
            }
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_whitespace();
            if (consume(',')) {
                continue;
            }
            if (consume('}')) {
                return true;
            }
            return fail("expected ',' or '}' in an object");
        }
    }

    [[nodiscard]] bool parse_array(JsonValue& out, usize depth) {
        out.type = JsonValue::Type::Array;
        ++position_; // '['
        skip_whitespace();
        if (consume(']')) {
            return true;
        }
        while (true) {
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_whitespace();
            if (consume(',')) {
                continue;
            }
            if (consume(']')) {
                return true;
            }
            return fail("expected ',' or ']' in an array");
        }
    }

    [[nodiscard]] bool parse_string(std::string& out) {
        if (!consume('"')) {
            return fail("expected a string");
        }
        out.clear();
        while (position_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[position_]);
            if (c == '"') {
                ++position_;
                return true;
            }
            if (c < 0x20u) {
                return fail("control character in a string");
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                ++position_;
                continue;
            }

            ++position_;
            if (position_ >= text_.size()) {
                return fail("unterminated escape sequence");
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
                u32 code_point = 0;
                if (!parse_hex4(code_point)) {
                    return false;
                }
                if (code_point >= 0xD800u && code_point <= 0xDBFFu) {
                    if (position_ + 2 > text_.size() || text_[position_] != '\\' ||
                        text_[position_ + 1] != 'u') {
                        return fail("unpaired UTF-16 high surrogate");
                    }
                    position_ += 2;
                    u32 low = 0;
                    if (!parse_hex4(low)) {
                        return false;
                    }
                    if (low < 0xDC00u || low > 0xDFFFu) {
                        return fail("invalid UTF-16 low surrogate");
                    }
                    code_point = 0x10000u + ((code_point - 0xD800u) << 10u) + (low - 0xDC00u);
                } else if (code_point >= 0xDC00u && code_point <= 0xDFFFu) {
                    return fail("unpaired UTF-16 low surrogate");
                }
                core::json::append_utf8(out, code_point);
                break;
            }
            default:
                return fail("unknown escape sequence");
            }
        }
        return fail("unterminated string");
    }

    [[nodiscard]] bool parse_hex4(u32& out) {
        if (position_ + 4 > text_.size()) {
            return fail("truncated \\u escape");
        }
        u32 value = 0;
        for (int index = 0; index < 4; ++index) {
            const char c = text_[position_ + static_cast<usize>(index)];
            value <<= 4u;
            if (c >= '0' && c <= '9') {
                value |= static_cast<u32>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<u32>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<u32>(c - 'A' + 10);
            } else {
                return fail("invalid hex digit in a \\u escape");
            }
        }
        position_ += 4;
        out = value;
        return true;
    }

    [[nodiscard]] bool parse_number(JsonValue& out) {
        const usize start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        if (position_ >= text_.size() || text_[position_] < '0' || text_[position_] > '9') {
            return fail("invalid number");
        }
        if (text_[position_] == '0') {
            ++position_;
        } else {
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
                ++position_;
            }
        }
        if (position_ < text_.size() && text_[position_] == '.') {
            ++position_;
            if (position_ >= text_.size() || text_[position_] < '0' || text_[position_] > '9') {
                return fail("invalid fraction in a number");
            }
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
                ++position_;
            }
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            if (position_ >= text_.size() || text_[position_] < '0' || text_[position_] > '9') {
                return fail("invalid exponent in a number");
            }
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') {
                ++position_;
            }
        }

        const std::string token(text_.substr(start, position_ - start));
        try {
            out.number = std::stod(token);
        } catch (...) {
            return fail("number is out of range");
        }
        if (!std::isfinite(out.number)) {
            return fail("number is not finite");
        }
        out.type = JsonValue::Type::Number;
        return true;
    }

    std::string_view text_;
    usize position_ = 0;
    std::string error_;
};

[[nodiscard]] bool is_identifier_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '.' || c == '-';
}

[[nodiscard]] bool valid_name(std::string_view value) noexcept {
    if (value.empty() || value.size() > static_cast<usize>(WHALE_PLUGIN_MAX_NAME)) {
        return false;
    }
    for (const char c : value) {
        if (!is_identifier_char(c)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_entry(std::string_view value) noexcept {
    if (value.empty() || value.size() > static_cast<usize>(WHALE_PLUGIN_MAX_NAME)) {
        return false;
    }
    for (const char c : value) {
        const bool ok =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_text(std::string_view value, usize max_length) noexcept {
    if (value.empty() || value.size() > max_length) {
        return false;
    }
    for (const unsigned char c : value) {
        if (c < 0x20u) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool read_u32(const JsonValue& value, u32& out) {
    if (value.type != JsonValue::Type::Number) {
        return false;
    }
    if (value.number < 1.0 || value.number > static_cast<f64>(std::numeric_limits<u32>::max())) {
        return false;
    }
    if (std::floor(value.number) != value.number) {
        return false;
    }
    out = static_cast<u32>(value.number);
    return true;
}

} // namespace

bool PluginManifest::parse(std::string_view text, PluginManifest& out, std::string& error) {
    JsonValue root;
    if (!JsonParser(text).parse(root, error)) {
        return false;
    }
    if (root.type != JsonValue::Type::Object) {
        error = "plugin manifest must be a JSON object";
        return false;
    }

    PluginManifest manifest;

    const JsonValue* name = root.find("name");
    if (name == nullptr || name->type != JsonValue::Type::String || !valid_name(name->string)) {
        error = std::format("'name' must be a 1-{} byte identifier (letters, digits, '_', '-', '.')",
                            WHALE_PLUGIN_MAX_NAME);
        return false;
    }
    manifest.name = name->string;

    const JsonValue* version = root.find("version");
    if (version == nullptr || version->type != JsonValue::Type::String ||
        !valid_text(version->string, WHALE_PLUGIN_MAX_VERSION)) {
        error = std::format("'version' must be a 1-{} byte printable string", WHALE_PLUGIN_MAX_VERSION);
        return false;
    }
    manifest.version = version->string;

    if (const JsonValue* entry = root.find("entry"); entry != nullptr) {
        if (entry->type != JsonValue::Type::String || !valid_entry(entry->string)) {
            error = "'entry' must be a C identifier";
            return false;
        }
        manifest.entry = entry->string;
    }

    if (const JsonValue* binary = root.find("binary"); binary != nullptr) {
        if (binary->type != JsonValue::Type::String || !valid_text(binary->string, kMaxBinaryPath)) {
            error = std::format("'binary' must be a 1-{} byte non-empty path", kMaxBinaryPath);
            return false;
        }
        const std::filesystem::path binary_path(binary->string);
        if (binary_path.is_relative()) {
            for (const auto& component : binary_path) {
                if (component == "..") {
                    error = "'binary' must not escape the plugin directory";
                    return false;
                }
            }
        }
        manifest.binary = binary->string;
    }

    const JsonValue* abi = root.find("abi");
    if (abi == nullptr || abi->type != JsonValue::Type::Object) {
        error = "'abi' must be an object with integer 'min' and 'max'";
        return false;
    }
    const JsonValue* min_abi = abi->find("min");
    const JsonValue* max_abi = abi->find("max");
    if (min_abi == nullptr || max_abi == nullptr || !read_u32(*min_abi, manifest.min_abi) ||
        !read_u32(*max_abi, manifest.max_abi)) {
        error = "'abi.min' and 'abi.max' must be positive 32-bit integers";
        return false;
    }
    if (manifest.min_abi > manifest.max_abi) {
        error =
            std::format("'abi.min' ({}) must not exceed 'abi.max' ({})", manifest.min_abi, manifest.max_abi);
        return false;
    }

    const JsonValue* platforms = root.find("platforms");
    if (platforms == nullptr || platforms->type != JsonValue::Type::Array || platforms->array.empty()) {
        error = "'platforms' must be a non-empty array of platform tokens";
        return false;
    }
    for (const JsonValue& value : platforms->array) {
        if (value.type != JsonValue::Type::String) {
            error = "every 'platforms' entry must be a string";
            return false;
        }
        const u32 mask = platform_mask_for_token(value.string);
        if (mask == 0) {
            error = std::format("unknown platform token '{}'", value.string);
            return false;
        }
        manifest.platform_mask |= mask;
        manifest.platforms.push_back(value.string);
    }

    out = std::move(manifest);
    return true;
}

bool PluginManifest::load(const std::filesystem::path& path, PluginManifest& out, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = std::format("cannot open plugin manifest '{}'", path.string());
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string parse_error;
    if (!parse(text, out, parse_error)) {
        error = std::format("{}: {}", path.string(), parse_error);
        return false;
    }
    return true;
}

std::string_view current_platform_token() {
#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
    return "windows-arm64";
#elif defined(_WIN32)
    return "windows-x64";
#elif defined(__APPLE__)
    return "macos-universal";
#elif defined(__aarch64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
}

u32 platform_mask_for_token(std::string_view token) {
    if (token == "windows-x64") {
        return WHALE_PLUGIN_PLATFORM_WINDOWS_X64;
    }
    if (token == "windows-arm64") {
        return WHALE_PLUGIN_PLATFORM_WINDOWS_ARM64;
    }
    if (token == "linux-x64") {
        return WHALE_PLUGIN_PLATFORM_LINUX_X64;
    }
    if (token == "linux-arm64") {
        return WHALE_PLUGIN_PLATFORM_LINUX_ARM64;
    }
    if (token == "macos-universal") {
        return WHALE_PLUGIN_PLATFORM_MACOS_UNIVERSAL;
    }
    return 0;
}

std::filesystem::path default_plugin_binary(const std::filesystem::path& directory, std::string_view name) {
#if defined(_WIN32)
    constexpr std::string_view prefix;
    constexpr std::string_view suffix = ".dll";
#elif defined(__APPLE__)
    constexpr std::string_view prefix = "lib";
    constexpr std::string_view suffix = ".dylib";
#else
    constexpr std::string_view prefix = "lib";
    constexpr std::string_view suffix = ".so";
#endif
    return directory / (std::string(prefix) + std::string(name) + std::string(suffix));
}

} // namespace whale::plugin
