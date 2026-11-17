#include "whale/bindgen/Manifest.h"
#include "whale/core/Array.h"

#include "whale/reflection/Reflection.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::bindgen {
namespace {

constexpr u64 kFnvOffsetBasis = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

[[nodiscard]] constexpr u64 mix_byte(u64 hash, u8 value) noexcept {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

[[nodiscard]] u64 mix_u64(u64 hash, u64 value) noexcept {
    for (u32 index = 0; index < 8; ++index) {
        hash = mix_byte(hash, static_cast<u8>((value >> (index * 8u)) & 0xFFu));
    }
    return hash;
}

[[nodiscard]] u64 mix_string(u64 hash, std::string_view value) noexcept {
    hash = mix_u64(hash, value.size());
    for (const char character : value) {
        hash = mix_byte(hash, static_cast<u8>(character));
    }
    return hash;
}

[[nodiscard]] bool is_known_kind(std::string_view kind) noexcept {
    static constexpr const char* kKinds[] = {
        "bool",   "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float",
        "double", "vec2", "vec3",  "vec4",  "quat",  "mat4",  "string", "entity", "asset",  "enum",
    };
    for (const char* candidate : kKinds) {
        if (kind == candidate) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool is_primitive_kind(std::string_view kind) noexcept {
    return kind == "bool" || kind == "int8" || kind == "int16" || kind == "int32" || kind == "int64" ||
           kind == "uint8" || kind == "uint16" || kind == "uint32" || kind == "uint64" || kind == "float" ||
           kind == "double";
}

[[nodiscard]] u32 abi_element_size(const Field& field) noexcept {
    if (field.kind == "bool" || field.kind == "int8" || field.kind == "uint8") {
        return 1;
    }
    if (field.kind == "int16" || field.kind == "uint16") {
        return 2;
    }
    if (field.kind == "int32" || field.kind == "uint32" || field.kind == "float" || field.kind == "entity") {
        return 4;
    }
    if (field.kind == "int64" || field.kind == "uint64" || field.kind == "double" || field.kind == "asset" ||
        field.kind == "string") {
        return 8;
    }
    if (field.kind == "vec2") {
        return 8;
    }
    if (field.kind == "vec3") {
        return 12;
    }
    if (field.kind == "vec4" || field.kind == "quat") {
        return 16;
    }
    if (field.kind == "mat4") {
        return 64;
    }
    if (field.kind == "enum") {
        return field.size;
    }
    return 0;
}

[[nodiscard]] u32 abi_element_alignment(const Field& field) noexcept {
    if (field.kind == "string") {
        return 8;
    }
    return field.alignment;
}

[[nodiscard]] constexpr u32 align_up(u32 value, u32 alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

// ---------------------------------------------------------------------------
// Minimal JSON DOM + parser. It only needs the manifest shape we emit, so it
// deliberately supports integers (not reals), objects, arrays, strings, bools,
// and null. Keeping it local avoids adding a dependency to a build-time tool.
// ---------------------------------------------------------------------------

// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolean = false;
    // Kept as text so the full u64 range (type ids and schema hashes) survives;
    // enum values also need the signed range.
    std::string number;
    std::string text;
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
    explicit JsonParser(std::string_view input) : input_(input) {}

    [[nodiscard]] bool parse(JsonValue& out, std::string& error) {
        skip_space();
        if (!parse_value(out)) {
            error = error_ + " at byte " + std::to_string(position_);
            return false;
        }
        skip_space();
        if (position_ != input_.size()) {
            error = "trailing characters at byte " + std::to_string(position_);
            return false;
        }
        return true;
    }

private:
    void skip_space() {
        while (position_ < input_.size()) {
            const char c = input_[position_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool fail(std::string message) {
        if (error_.empty()) {
            error_ = std::move(message);
        }
        return false;
    }

    bool consume(char expected) {
        if (position_ >= input_.size() || input_[position_] != expected) {
            return fail(std::string("expected '") + expected + "'");
        }
        ++position_;
        return true;
    }

    bool parse_value(JsonValue& out) {
        skip_space();
        if (position_ >= input_.size()) {
            return fail("unexpected end of input");
        }
        switch (input_[position_]) {
        case '{':
            return parse_object(out);
        case '[':
            return parse_array(out);
        case '"':
            out.kind = JsonValue::Kind::String;
            return parse_string(out.text);
        case 't':
            return parse_literal("true", out, true);
        case 'f':
            return parse_literal("false", out, false);
        case 'n':
            return parse_literal("null", out, false);
        default:
            return parse_number(out);
        }
    }

    bool parse_literal(std::string_view literal, JsonValue& out, bool value) {
        if (input_.substr(position_, literal.size()) != literal) {
            return fail("invalid literal");
        }
        position_ += literal.size();
        out.kind = value ? JsonValue::Kind::Bool : JsonValue::Kind::Null;
        out.boolean = value;
        return true;
    }

    bool parse_number(JsonValue& out) {
        const usize start = position_;
        if (position_ < input_.size() && input_[position_] == '-') {
            ++position_;
        }
        while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') {
            ++position_;
        }
        if (start == position_) {
            return fail("invalid number");
        }
        out.kind = JsonValue::Kind::Number;
        out.number = std::string(input_.substr(start, position_ - start));
        return true;
    }

    bool parse_string(std::string& out) {
        if (!consume('"')) {
            return false;
        }
        out.clear();
        while (position_ < input_.size()) {
            const char c = input_[position_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (position_ >= input_.size()) {
                    return fail("unterminated escape");
                }
                const char escape = input_[position_++];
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
                default:
                    return fail("unsupported escape");
                }
            } else {
                out.push_back(c);
            }
        }
        return fail("unterminated string");
    }

    bool parse_array(JsonValue& out) {
        if (!consume('[')) {
            return false;
        }
        out.kind = JsonValue::Kind::Array;
        skip_space();
        if (position_ < input_.size() && input_[position_] == ']') {
            ++position_;
            return true;
        }
        while (true) {
            JsonValue element;
            if (!parse_value(element)) {
                return false;
            }
            out.array.push_back(std::move(element));
            skip_space();
            if (position_ >= input_.size()) {
                return fail("unterminated array");
            }
            if (input_[position_] == ',') {
                ++position_;
                continue;
            }
            return consume(']');
        }
    }

    bool parse_object(JsonValue& out) {
        if (!consume('{')) {
            return false;
        }
        out.kind = JsonValue::Kind::Object;
        skip_space();
        if (position_ < input_.size() && input_[position_] == '}') {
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
            if (!consume(':')) {
                return false;
            }
            JsonValue value;
            if (!parse_value(value)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ >= input_.size()) {
                return fail("unterminated object");
            }
            if (input_[position_] == ',') {
                ++position_;
                continue;
            }
            return consume('}');
        }
    }

    std::string_view input_;
    usize position_ = 0;
    std::string error_;
};

void append_escaped(std::string& out, std::string_view value) {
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
                static constexpr char kDigits[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kDigits[(static_cast<unsigned char>(c) >> 4u) & 0xFu]);
                out.push_back(kDigits[static_cast<unsigned char>(c) & 0xFu]);
            } else {
                out.push_back(c);
            }
        }
    }
    out.push_back('"');
}

void append_indent(std::string& out, int depth) {
    out.append(static_cast<usize>(depth) * 2u, ' ');
}

[[nodiscard]] const JsonValue* member(const JsonValue& object, std::string_view name) {
    return object.find(name);
}

[[nodiscard]] bool read_string(const JsonValue& object, std::string_view name, std::string& out,
                               std::string& error) {
    const JsonValue* value = member(object, name);
    if (value == nullptr || value->kind != JsonValue::Kind::String) {
        error = "missing string member '" + std::string(name) + "'";
        return false;
    }
    out = value->text;
    return true;
}

[[nodiscard]] bool read_u64(const JsonValue& object, std::string_view name, u64& out, std::string& error) {
    const JsonValue* value = member(object, name);
    if (value == nullptr || value->kind != JsonValue::Kind::Number || value->number.empty() ||
        value->number.front() == '-') {
        error = "missing unsigned member '" + std::string(name) + "'";
        return false;
    }
    const char* begin = value->number.data();
    const char* end = begin + value->number.size();
    const auto result = std::from_chars(begin, end, out);
    if (result.ec != std::errc{} || result.ptr != end) {
        error = "member '" + std::string(name) + "' is out of range";
        return false;
    }
    return true;
}

[[nodiscard]] bool read_i64(const JsonValue& object, std::string_view name, i64& out, std::string& error) {
    const JsonValue* value = member(object, name);
    if (value == nullptr || value->kind != JsonValue::Kind::Number) {
        error = "missing integer member '" + std::string(name) + "'";
        return false;
    }
    const char* begin = value->number.data();
    const char* end = begin + value->number.size();
    const auto result = std::from_chars(begin, end, out);
    if (result.ec != std::errc{} || result.ptr != end) {
        error = "member '" + std::string(name) + "' is out of range";
        return false;
    }
    return true;
}

[[nodiscard]] bool read_u32(const JsonValue& object, std::string_view name, u32& out, std::string& error) {
    u64 value = 0;
    if (!read_u64(object, name, value, error) || value > std::numeric_limits<u32>::max()) {
        error = "member '" + std::string(name) + "' does not fit u32";
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

} // namespace

std::string sanitize_identifier(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char c : value) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_') {
            result.push_back(c);
        } else {
            result.push_back('_');
        }
    }
    if (result.empty()) {
        result = "unnamed";
    }
    if (std::isdigit(static_cast<unsigned char>(result.front())) != 0) {
        result.insert(result.begin(), '_');
    }
    return result;
}

std::string pascal_case(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    bool upper_next = true;
    for (const char c : value) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0) {
            upper_next = true;
            continue;
        }
        if (upper_next) {
            result.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            upper_next = false;
        } else {
            result.push_back(c);
        }
    }
    if (result.empty()) {
        result = "Field";
    }
    if (std::isdigit(static_cast<unsigned char>(result.front())) != 0) {
        result.insert(result.begin(), '_');
    }
    return result;
}

std::string upper_identifier(std::string_view value) {
    std::string result = sanitize_identifier(value);
    for (char& c : result) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return result;
}

Manifest build_manifest(std::span<const reflection::TypeInfo* const> types) {
    Manifest manifest;
    manifest.types.reserve(types.size());
    for (const reflection::TypeInfo* info : types) {
        if (info == nullptr) {
            continue;
        }
        Type type;
        type.name = info->name;
        type.category = info->is_enum() ? "enum" : "struct";
        type.id = info->id;
        type.schema_hash = info->schema_hash;
        type.size = info->size;
        type.alignment = info->alignment;
        type.flags = static_cast<u32>(info->flags);
        type.base = info->base_name;
        type.fields.reserve(info->fields.size());
        for (const reflection::FieldInfo& source : info->fields) {
            Field field;
            field.name = source.name;
            field.kind = reflection::field_kind_name(source.kind);
            field.type_name = source.type_name;
            field.offset = source.offset;
            field.size = source.size;
            field.alignment = source.alignment;
            field.element_count = source.element_count;
            field.flags = static_cast<u32>(source.flags);
            type.fields.push_back(std::move(field));
        }
        type.enumerators.reserve(info->enumerators.size());
        for (const reflection::EnumEntry& source : info->enumerators) {
            type.enumerators.push_back(Enumerator{source.name, source.value});
        }
        manifest.types.push_back(std::move(type));
    }
    normalize(manifest);
    return manifest;
}

u64 compute_manifest_hash(const Manifest& manifest) {
    u64 hash = kFnvOffsetBasis;
    hash = mix_u64(hash, manifest.abi_version);
    hash = mix_u64(hash, manifest.types.size());
    for (const Type& type : manifest.types) {
        hash = mix_string(hash, type.name);
        hash = mix_u64(hash, type.id);
        hash = mix_u64(hash, type.schema_hash);
        hash = mix_u64(hash, type.size);
        hash = mix_u64(hash, type.alignment);
        hash = mix_u64(hash, type.flags);
        hash = mix_string(hash, type.base);
    }
    return hash == 0 ? 1 : hash;
}

void normalize(Manifest& manifest) {
    std::sort(manifest.types.begin(), manifest.types.end(), [](const Type& left, const Type& right) {
        if (left.name != right.name) {
            return left.name < right.name;
        }
        return left.schema_hash < right.schema_hash;
    });
    manifest.manifest_hash = compute_manifest_hash(manifest);
}

bool validate_manifest(const Manifest& manifest, std::string& error) {
    if (manifest.abi_version != kAbiVersion) {
        error = "unsupported ABI version " + std::to_string(manifest.abi_version);
        return false;
    }
    if (manifest.types.empty()) {
        error = "manifest contains no types";
        return false;
    }
    std::string previous_name;
    for (const Type& type : manifest.types) {
        if (type.name.empty()) {
            error = "type with empty name";
            return false;
        }
        if (!previous_name.empty() && type.name < previous_name) {
            error = "types are not sorted by name";
            return false;
        }
        if (!type.name.empty() && type.name == previous_name) {
            error = "duplicate type '" + type.name + "'";
            return false;
        }
        previous_name = type.name;
        if (type.category != "struct" && type.category != "enum") {
            error = "type '" + type.name + "' has unsupported category '" + type.category + "'";
            return false;
        }
        if (type.size == 0 || type.alignment == 0 || (type.alignment & (type.alignment - 1u)) != 0) {
            error = "type '" + type.name + "' has invalid size/alignment";
            return false;
        }
        if (type.category == "enum") {
            if (type.fields.size() != 0 || type.enumerators.empty()) {
                error = "enum '" + type.name + "' must have entries and no fields";
                return false;
            }
            if (type.size != 1 && type.size != 2 && type.size != 4 && type.size != 8) {
                error = "enum '" + type.name + "' has unsupported storage width";
                return false;
            }
            for (const Enumerator& entry : type.enumerators) {
                if (entry.name.empty()) {
                    error = "enum '" + type.name + "' has an unnamed entry";
                    return false;
                }
            }
            continue;
        }

        if (type.fields.empty()) {
            error = "struct '" + type.name + "' has no fields";
            return false;
        }
        u64 previous_offset = 0;
        for (const Field& field : type.fields) {
            if (field.name.empty()) {
                error = "type '" + type.name + "' has an unnamed field";
                return false;
            }
            if (!is_known_kind(field.kind)) {
                error =
                    "field '" + type.name + "::" + field.name + "' has unsupported kind '" + field.kind + "'";
                return false;
            }
            if (field.kind == "string" && field.element_count != 1) {
                error = "field '" + type.name + "::" + field.name +
                        "' uses an array of strings; use the two-pass UTF-8 bridge";
                return false;
            }
            if (field.element_count > 1 && !is_primitive_kind(field.kind)) {
                error = "field '" + type.name + "::" + field.name +
                        "' has a non-primitive array, which this generator does not mirror";
                return false;
            }
            if (field.kind == "enum" && field.type_name.empty()) {
                error = "field '" + type.name + "::" + field.name + "' is an enum without type_name";
                return false;
            }
            if (field.size == 0 || field.element_count == 0 || field.alignment == 0 ||
                (field.alignment & (field.alignment - 1u)) != 0) {
                error = "field '" + type.name + "::" + field.name + "' has invalid size/alignment";
                return false;
            }
            if (field.offset < previous_offset) {
                error = "field '" + type.name + "::" + field.name + "' is out of declaration order";
                return false;
            }
            const u64 end = static_cast<u64>(field.offset) +
                            static_cast<u64>(field.size) * static_cast<u64>(field.element_count);
            if (end > type.size) {
                error = "field '" + type.name + "::" + field.name + "' exceeds the type size";
                return false;
            }
            previous_offset = field.offset;
        }
    }
    return true;
}

std::string manifest_to_json(const Manifest& manifest) {
    std::string out;
    out += "{\n  \"format\": ";
    append_escaped(out, kManifestFormat);
    out += ",\n  \"abi_version\": " + std::to_string(manifest.abi_version);
    out += ",\n  \"manifest_hash\": " + std::to_string(manifest.manifest_hash);
    out += ",\n  \"types\": [";
    if (!manifest.types.empty()) {
        out.push_back('\n');
    }
    for (usize type_index = 0; type_index < manifest.types.size(); ++type_index) {
        const Type& type = manifest.types[type_index];
        append_indent(out, 2);
        out += "{\n";
        append_indent(out, 3);
        out += "\"name\": ";
        append_escaped(out, type.name);
        out += ",\n";
        append_indent(out, 3);
        out += "\"category\": ";
        append_escaped(out, type.category);
        out += ",\n";
        append_indent(out, 3);
        out += "\"id\": " + std::to_string(type.id) + ",\n";
        append_indent(out, 3);
        out += "\"schema_hash\": " + std::to_string(type.schema_hash) + ",\n";
        append_indent(out, 3);
        out += "\"size\": " + std::to_string(type.size) + ",\n";
        append_indent(out, 3);
        out += "\"alignment\": " + std::to_string(type.alignment) + ",\n";
        append_indent(out, 3);
        out += "\"flags\": " + std::to_string(type.flags) + ",\n";
        append_indent(out, 3);
        out += "\"base\": ";
        append_escaped(out, type.base);
        out += ",\n";
        append_indent(out, 3);
        out += "\"fields\": [";
        if (!type.fields.empty()) {
            out.push_back('\n');
        }
        for (usize field_index = 0; field_index < type.fields.size(); ++field_index) {
            const Field& field = type.fields[field_index];
            append_indent(out, 4);
            out += "{\n";
            append_indent(out, 5);
            out += "\"name\": ";
            append_escaped(out, field.name);
            out += ",\n";
            append_indent(out, 5);
            out += "\"kind\": ";
            append_escaped(out, field.kind);
            out += ",\n";
            append_indent(out, 5);
            out += "\"type_name\": ";
            append_escaped(out, field.type_name);
            out += ",\n";
            append_indent(out, 5);
            out += "\"offset\": " + std::to_string(field.offset) + ",\n";
            append_indent(out, 5);
            out += "\"size\": " + std::to_string(field.size) + ",\n";
            append_indent(out, 5);
            out += "\"alignment\": " + std::to_string(field.alignment) + ",\n";
            append_indent(out, 5);
            out += "\"element_count\": " + std::to_string(field.element_count) + ",\n";
            append_indent(out, 5);
            out += "\"flags\": " + std::to_string(field.flags) + "\n";
            append_indent(out, 4);
            out += field_index + 1 == type.fields.size() ? "}\n" : "},\n";
        }
        append_indent(out, 3);
        out += "],\n";
        append_indent(out, 3);
        out += "\"enumerators\": [";
        if (!type.enumerators.empty()) {
            out.push_back('\n');
        }
        for (usize entry_index = 0; entry_index < type.enumerators.size(); ++entry_index) {
            const Enumerator& entry = type.enumerators[entry_index];
            append_indent(out, 4);
            out += "{\"name\": ";
            append_escaped(out, entry.name);
            out += ", \"value\": " + std::to_string(entry.value) + "}";
            out += entry_index + 1 == type.enumerators.size() ? "\n" : ",\n";
        }
        append_indent(out, 3);
        out += "]\n";
        append_indent(out, 2);
        out += type_index + 1 == manifest.types.size() ? "}\n" : "},\n";
    }
    out += "  ]\n}\n";
    return out;
}

bool manifest_from_json(std::string_view json, Manifest& manifest, std::string& error) {
    JsonValue root;
    JsonParser parser(json);
    if (!parser.parse(root, error)) {
        return false;
    }
    if (root.kind != JsonValue::Kind::Object) {
        error = "manifest root must be an object";
        return false;
    }
    std::string format;
    if (!read_string(root, "format", format, error)) {
        return false;
    }
    if (format != kManifestFormat) {
        error = "unsupported manifest format '" + format + "'";
        return false;
    }
    Manifest result;
    u64 abi_version = 0;
    if (!read_u64(root, "abi_version", abi_version, error) || abi_version > std::numeric_limits<u32>::max()) {
        return false;
    }
    result.abi_version = static_cast<u32>(abi_version);
    u64 stored_manifest_hash = 0;
    if (!read_u64(root, "manifest_hash", stored_manifest_hash, error)) {
        return false;
    }
    const JsonValue* types = member(root, "types");
    if (types == nullptr || types->kind != JsonValue::Kind::Array) {
        error = "manifest is missing the types array";
        return false;
    }
    for (const JsonValue& type_value : types->array) {
        if (type_value.kind != JsonValue::Kind::Object) {
            error = "type entry must be an object";
            return false;
        }
        Type type;
        u64 number = 0;
        if (!read_string(type_value, "name", type.name, error) ||
            !read_string(type_value, "category", type.category, error) ||
            !read_u64(type_value, "id", type.id, error) ||
            !read_u64(type_value, "schema_hash", type.schema_hash, error) ||
            !read_u64(type_value, "size", number, error)) {
            return false;
        }
        if (number > std::numeric_limits<u32>::max()) {
            error = "type size does not fit u32";
            return false;
        }
        type.size = static_cast<u32>(number);
        if (!read_u32(type_value, "alignment", type.alignment, error) ||
            !read_u32(type_value, "flags", type.flags, error) ||
            !read_string(type_value, "base", type.base, error)) {
            return false;
        }
        const JsonValue* fields = member(type_value, "fields");
        if (fields == nullptr || fields->kind != JsonValue::Kind::Array) {
            error = "type '" + type.name + "' is missing the fields array";
            return false;
        }
        for (const JsonValue& field_value : fields->array) {
            if (field_value.kind != JsonValue::Kind::Object) {
                error = "field entry must be an object";
                return false;
            }
            Field field;
            if (!read_string(field_value, "name", field.name, error) ||
                !read_string(field_value, "kind", field.kind, error) ||
                !read_string(field_value, "type_name", field.type_name, error) ||
                !read_u32(field_value, "offset", field.offset, error) ||
                !read_u32(field_value, "size", field.size, error) ||
                !read_u32(field_value, "alignment", field.alignment, error) ||
                !read_u32(field_value, "element_count", field.element_count, error) ||
                !read_u32(field_value, "flags", field.flags, error)) {
                return false;
            }
            type.fields.push_back(std::move(field));
        }
        const JsonValue* entries = member(type_value, "enumerators");
        if (entries == nullptr || entries->kind != JsonValue::Kind::Array) {
            error = "type '" + type.name + "' is missing the enumerators array";
            return false;
        }
        for (const JsonValue& entry_value : entries->array) {
            if (entry_value.kind != JsonValue::Kind::Object) {
                error = "enumerator entry must be an object";
                return false;
            }
            Enumerator entry;
            if (!read_string(entry_value, "name", entry.name, error) ||
                !read_i64(entry_value, "value", entry.value, error)) {
                return false;
            }
            type.enumerators.push_back(std::move(entry));
        }
        result.types.push_back(std::move(type));
    }
    normalize(result);
    if (stored_manifest_hash != result.manifest_hash) {
        error = "manifest hash does not match its type records";
        return false;
    }
    manifest = std::move(result);
    return true;
}

AbiLayout compute_abi_layout(const Type& type) {
    AbiLayout layout;
    layout.fields.resize(type.fields.size());
    u32 offset = 0;
    u32 struct_alignment = 1;
    for (usize index = 0; index < type.fields.size(); ++index) {
        const Field& field = type.fields[index];
        const u32 alignment = std::min<u32>(abi_element_alignment(field), 8u);
        const u32 element_size = abi_element_size(field);
        offset = align_up(offset, alignment);
        layout.fields[index].offset = offset;
        layout.fields[index].size = element_size * field.element_count;
        layout.fields[index].alignment = alignment;
        offset += layout.fields[index].size;
        struct_alignment = std::max(struct_alignment, alignment);
    }
    layout.alignment = struct_alignment;
    layout.size = align_up(offset, struct_alignment);
    return layout;
}

} // namespace whale::bindgen
