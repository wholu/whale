#include "whale/audio/AudioHrirManifest.h"
#include "whale/core/JsonText.h"
#include "whale/core/Array.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string_view>
#include <utility>

namespace whale {
namespace {

// ---------------------------------------------------------------------------
// Minimal strict JSON reader. whale_audio links only core/scene, so this stays
// self-contained instead of pulling in one of the engine's json::Value modules.
// Supported values: object, array, string, number, bool and null.
// ---------------------------------------------------------------------------
// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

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
    [[nodiscard]] const JsonValue* member(std::string_view key) const;
};
// Defined after JsonValue is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    JsonValue second;
};

const JsonValue* JsonValue::member(std::string_view key) const {
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& item : object) {
        if (std::string_view(item.first) == key) {
            return &item.second;
        }
    }
    return nullptr;
}


class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out)) {
            return false;
        }
        skip_ws();
        if (pos_ != text_.size()) {
            return fail("trailing characters after JSON value");
        }
        return true;
    }

    const std::string& error() const { return error_; }

private:
    std::string_view text_;
    usize pos_ = 0;
    u32 depth_ = 0;
    std::string error_;

    bool fail(const char* message) {
        if (error_.empty()) {
            error_ = message;
        }
        return false;
    }

    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool expect(char c, const char* message) {
        if (pos_ >= text_.size() || text_[pos_] != c) {
            return fail(message);
        }
        ++pos_;
        return true;
    }

    bool literal(std::string_view word, JsonValue& out, JsonValue::Type type, bool value) {
        if (text_.substr(pos_, word.size()) != word) {
            return fail("invalid JSON literal");
        }
        pos_ += word.size();
        out.type = type;
        out.boolean = value;
        return true;
    }

    // Bounded recursion: a manifest nests three levels, and parser frames plus the
    // recursive JsonValue destruction would otherwise turn a few thousand open
    // brackets into a stack overflow.
    static constexpr u32 kMaxDepth = 64;

    bool parse_value(JsonValue& out) {
        skip_ws();
        if (pos_ >= text_.size()) {
            return fail("unexpected end of JSON");
        }
        const char c = text_[pos_];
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
            out.type = JsonValue::Type::String;
            return parse_string(out.string);
        }
        if (c == 't') {
            return literal("true", out, JsonValue::Type::Bool, true);
        }
        if (c == 'f') {
            return literal("false", out, JsonValue::Type::Bool, false);
        }
        if (c == 'n') {
            return literal("null", out, JsonValue::Type::Null, false);
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return fail("unexpected character in JSON");
    }

    bool parse_object(JsonValue& out) {
        out.type = JsonValue::Type::Object;
        ++pos_; // '{'
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_ws();
            if (pos_ >= text_.size() || text_[pos_] != '"') {
                return fail("expected object key");
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_ws();
            if (!expect(':', "expected ':' after object key")) {
                return false;
            }
            JsonValue value;
            if (!parse_value(value)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_ws();
            if (pos_ >= text_.size()) {
                return fail("unterminated object");
            }
            const char separator = text_[pos_++];
            if (separator == '}') {
                return true;
            }
            if (separator != ',') {
                return fail("expected ',' or '}' in object");
            }
        }
    }

    bool parse_array(JsonValue& out) {
        out.type = JsonValue::Type::Array;
        ++pos_; // '['
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonValue value;
            if (!parse_value(value)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_ws();
            if (pos_ >= text_.size()) {
                return fail("unterminated array");
            }
            const char separator = text_[pos_++];
            if (separator == ']') {
                return true;
            }
            if (separator != ',') {
                return fail("expected ',' or ']' in array");
            }
        }
    }

    bool hex4(u32& out) {
        if (pos_ + 4u > text_.size()) {
            return fail("short \\u escape");
        }
        u32 value = 0;
        for (u32 i = 0; i < 4u; ++i) {
            const char c = text_[pos_ + i];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<u32>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<u32>(c - 'a') + 10u;
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<u32>(c - 'A') + 10u;
            } else {
                return fail("invalid \\u escape");
            }
        }
        pos_ += 4u;
        out = value;
        return true;
    }

    bool parse_string(std::string& out) {
        ++pos_; // opening quote
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return fail("control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) {
                return fail("unfinished escape");
            }
            const char escape = text_[pos_++];
            switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    u32 code = 0;
                    if (!hex4(code)) {
                        return false;
                    }
                    if (code >= 0xD800u && code <= 0xDBFFu && pos_ + 2u <= text_.size() &&
                        text_[pos_] == '\\' && text_[pos_ + 1u] == 'u') {
                        pos_ += 2u;
                        u32 low = 0;
                        if (!hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                            return fail("invalid surrogate pair");
                        }
                        code = 0x10000u + ((code - 0xD800u) << 10u) + (low - 0xDC00u);
                    }
                    core::json::append_utf8(out, code);
                    break;
                }
                default: return fail("invalid string escape");
            }
        }
        return fail("unterminated string");
    }

    bool parse_number(JsonValue& out) {
        const usize begin = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= text_.size()) {
            return fail("invalid number");
        }
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("invalid number");
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
                return fail("invalid number fraction");
            }
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
                return fail("invalid number exponent");
            }
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        }
        const std::string token(text_.substr(begin, pos_ - begin));
        char* end = nullptr;
        const f64 value = std::strtod(token.c_str(), &end);
        if (end == nullptr || *end != '\0') {
            return fail("invalid number");
        }
        // 1e400 is valid JSON grammar but not a usable angle: reject it here
        // so the loader never sees an infinity.
        if (!std::isfinite(value)) {
            return fail("non-finite number");
        }
        out.type = JsonValue::Type::Number;
        out.number = value;
        return true;
    }
};

// ---------------------------------------------------------------------------
// Field helpers and validation.
// ---------------------------------------------------------------------------

bool read_u32(const JsonValue& parent, const char* key, u32& out, std::string& error) {
    const JsonValue* value = parent.member(key);
    if (value == nullptr || value->type != JsonValue::Type::Number) {
        error = std::string("missing or non-numeric '") + key + "'";
        return false;
    }
    const f64 number = value->number;
    if (!std::isfinite(number) || number < 0.0 || number > 4294967295.0 ||
        std::floor(number) != number) {
        error = std::string("invalid '") + key + "': expected a non-negative integer";
        return false;
    }
    out = static_cast<u32>(number);
    return true;
}

bool read_angle(const JsonValue& parent, const char* key, f32& out, std::string& error) {
    const JsonValue* value = parent.member(key);
    if (value == nullptr || value->type != JsonValue::Type::Number) {
        error = std::string("missing or non-numeric '") + key + "'";
        return false;
    }
    const f32 degrees = static_cast<f32>(value->number);
    if (!std::isfinite(degrees)) {
        error = std::string("non-finite '") + key + "'";
        return false;
    }
    // The manifest stores degrees (`*_deg`) while HrirDirection carries radians.
    constexpr f32 kPi = 3.14159265358979323846f;
    out = degrees * kPi / 180.0f;
    return true;
}

bool confined_relative_path(const std::string& raw, std::filesystem::path& out,
                            std::string& error) {
    if (raw.empty()) {
        error = "empty WAV path";
        return false;
    }
    const std::filesystem::path relative(raw);
    // root_name also catches drive-relative forms such as "C:hrir.wav" that
    // is_absolute() alone would miss on Windows.
    if (relative.is_absolute() || !relative.root_name().empty() ||
        !relative.root_directory().empty()) {
        error = "absolute WAV path is not allowed: " + raw;
        return false;
    }
    for (const auto& component : relative) {
        if (component == "..") {
            error = "WAV path escapes the manifest directory: " + raw;
            return false;
        }
    }
    out = relative.lexically_normal();
    return true;
}

std::string read_text_file(const std::filesystem::path& path, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        error = "cannot open manifest: " + path.string();
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

} // namespace

std::optional<HrirManifest> load_hrir_manifest(const std::filesystem::path& path,
                                               std::string* error) {
    const auto set_error = [&](const std::string& message) {
        if (error != nullptr) {
            *error = "hrir manifest: " + message;
        }
    };

    std::string detail;
    const std::string text = read_text_file(path, detail);
    if (!detail.empty()) {
        set_error(detail);
        return std::nullopt;
    }

    JsonValue root;
    JsonParser parser(text);
    if (!parser.parse(root)) {
        set_error(parser.error());
        return std::nullopt;
    }
    if (root.type != JsonValue::Type::Object) {
        set_error("root must be a JSON object");
        return std::nullopt;
    }

    HrirManifest manifest;
    if (!read_u32(root, "version", manifest.version, detail)) {
        set_error(detail);
        return std::nullopt;
    }
    if (manifest.version != 1u) {
        set_error("unsupported version " + std::to_string(manifest.version) + " (expected 1)");
        return std::nullopt;
    }

    const JsonValue* provenance = root.member("provenance");
    if (provenance == nullptr || provenance->type != JsonValue::Type::String) {
        set_error("missing or non-string 'provenance'");
        return std::nullopt;
    }
    manifest.provenance = provenance->string;
    if (manifest.provenance == "measured") {
        set_error("provenance 'measured' is not accepted; Whale ships modeled HRIR data only");
        return std::nullopt;
    }
    if (manifest.provenance != "modeled") {
        set_error("unsupported provenance '" + manifest.provenance + "'; expected 'modeled'");
        return std::nullopt;
    }

    // "sample_rate" is accepted as an alias; the baker writes "sample_rate_hz".
    if (root.member("sample_rate_hz") != nullptr) {
        if (!read_u32(root, "sample_rate_hz", manifest.sample_rate, detail)) {
            set_error(detail);
            return std::nullopt;
        }
    } else if (!read_u32(root, "sample_rate", manifest.sample_rate, detail)) {
        set_error(detail);
        return std::nullopt;
    }
    if (manifest.sample_rate == 0u) {
        set_error("'sample_rate_hz' must be positive");
        return std::nullopt;
    }
    if (!read_u32(root, "ir_frames", manifest.ir_frames, detail)) {
        set_error(detail);
        return std::nullopt;
    }
    if (manifest.ir_frames == 0u) {
        set_error("'ir_frames' must be positive");
        return std::nullopt;
    }

    std::filesystem::path manifest_dir = path.parent_path();
    if (manifest_dir.empty()) {
        manifest_dir = std::filesystem::current_path();
    }
    std::error_code ec;
    manifest_dir = std::filesystem::absolute(manifest_dir, ec);
    if (ec) {
        set_error("cannot resolve the manifest directory");
        return std::nullopt;
    }

    const JsonValue* directions = root.member("directions");
    if (directions == nullptr || directions->type != JsonValue::Type::Array) {
        set_error("'directions' must be an array");
        return std::nullopt;
    }
    manifest.directions.reserve(directions->array.size());
    for (usize index = 0; index < directions->array.size(); ++index) {
        const JsonValue& item = directions->array[index];
        const std::string where = "direction " + std::to_string(index) + ": ";
        if (item.type != JsonValue::Type::Object) {
            set_error(where + "expected an object");
            return std::nullopt;
        }

        HrirDirection entry;
        if (!read_angle(item, "azimuth_deg", entry.azimuth_rad, detail)) {
            set_error(where + detail);
            return std::nullopt;
        }
        if (!read_angle(item, "elevation_deg", entry.elevation_rad, detail)) {
            set_error(where + detail);
            return std::nullopt;
        }

        const JsonValue* files = item.member("files");
        if (files == nullptr || files->type != JsonValue::Type::Object) {
            set_error(where + "'files' must be an object");
            return std::nullopt;
        }
        const auto read_slot = [&](const char* slot, std::string& target) {
            const JsonValue* field = files->member(slot);
            if (field == nullptr || field->type != JsonValue::Type::String) {
                detail = std::string("missing 'files.") + slot + "'";
                return false;
            }
            std::filesystem::path relative;
            if (!confined_relative_path(field->string, relative, detail)) {
                return false;
            }
            const std::filesystem::path resolved = manifest_dir / relative;
            if (!std::filesystem::is_regular_file(resolved)) {
                detail = "missing WAV file: " + resolved.string();
                return false;
            }
            target = resolved.string();
            return true;
        };
        if (!read_slot("ll", entry.ll) || !read_slot("lr", entry.lr) ||
            !read_slot("rl", entry.rl) || !read_slot("rr", entry.rr)) {
            set_error(where + detail);
            return std::nullopt;
        }
        manifest.directions.push_back(std::move(entry));
    }

    return manifest;
}

} // namespace whale
