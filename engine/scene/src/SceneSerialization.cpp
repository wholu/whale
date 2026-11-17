#include "whale/scene/SceneSerialization.h"

#include "whale/core/Log.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "whale/core/JsonText.h"
#include "whale/core/Array.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace whale {
namespace {

// ---------------------------------------------------------------------------
// Minimal JSON DOM. Only the subset emitted by save_scene_json is produced, but the
// parser accepts standard JSON numbers, strings, arrays, objects, booleans and null.
// ---------------------------------------------------------------------------
// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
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
    [[nodiscard]] const JsonValue* find(std::string_view key) const;
};
// Defined after JsonValue is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    JsonValue second;
};

// Out of line, because iterating the object list needs JsonMember complete and it
// is not while JsonValue is still being defined.
const JsonValue* JsonValue::find(std::string_view key) const {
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


class JsonParser final {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(JsonValue& out, std::string& error) {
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
    bool parse_value(JsonValue& out, int depth) {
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
        case '"':
            out.type = JsonValue::Type::String;
            return parse_string(out.string);
        case 't':
            return parse_literal("true", JsonValue::Type::Bool, out, true);
        case 'f':
            return parse_literal("false", JsonValue::Type::Bool, out, false);
        case 'n':
            return parse_literal("null", JsonValue::Type::Null, out, false);
        default:
            return parse_number(out);
        }
    }

    bool parse_literal(std::string_view literal, JsonValue::Type type, JsonValue& out, bool boolean) {
        if (text_.substr(position_, literal.size()) != literal) {
            error_ = "invalid JSON literal";
            return false;
        }
        position_ += literal.size();
        out.type = type;
        out.boolean = boolean;
        return true;
    }

    bool parse_object(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Object;
        ++position_; // {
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
                error_ = "expected ':' after a JSON object key";
                return false;
            }
            ++position_;
            skip_whitespace();
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skip_whitespace();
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
    }

    bool parse_array(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Array;
        ++position_; // [
        skip_whitespace();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        for (;;) {
            skip_whitespace();
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_whitespace();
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
    }

    bool parse_string(std::string& out) {
        ++position_; // opening quote
        out.clear();
        while (position_ < text_.size()) {
            const char character = text_[position_++];
            if (character == '"') {
                return true;
            }
            if (character != '\\') {
                out.push_back(character);
                continue;
            }
            if (position_ >= text_.size()) {
                error_ = "unterminated JSON escape";
                return false;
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
                u32 codepoint = 0;
                if (!parse_hex4(codepoint)) {
                    return false;
                }
                if (codepoint >= 0xD800u && codepoint <= 0xDBFFu && position_ + 6 <= text_.size() &&
                    text_[position_] == '\\' && text_[position_ + 1] == 'u') {
                    const usize saved = position_;
                    position_ += 2;
                    u32 low = 0;
                    if (!parse_hex4(low)) {
                        return false;
                    }
                    if (low >= 0xDC00u && low <= 0xDFFFu) {
                        codepoint = 0x10000u + ((codepoint - 0xD800u) << 10u) + (low - 0xDC00u);
                    } else {
                        position_ = saved;
                    }
                }
                core::json::append_utf8(out, codepoint);
                break;
            }
            default:
                error_ = "invalid JSON escape";
                return false;
            }
        }
        error_ = "unterminated JSON string";
        return false;
    }

    bool parse_hex4(u32& value) {
        if (position_ + 4 > text_.size()) {
            error_ = "truncated \\u escape";
            return false;
        }
        value = 0;
        for (int digit = 0; digit < 4; ++digit) {
            const char character = text_[position_++];
            value <<= 4u;
            if (character >= '0' && character <= '9') {
                value |= static_cast<u32>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                value |= static_cast<u32>(character - 'a' + 10);
            } else if (character >= 'A' && character <= 'F') {
                value |= static_cast<u32>(character - 'A' + 10);
            } else {
                error_ = "invalid hex digit in \\u escape";
                return false;
            }
        }
        return true;
    }

    bool parse_number(JsonValue& out) {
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
        if (start == position_) {
            error_ = "invalid JSON value";
            return false;
        }
        const std::string_view token = text_.substr(start, position_ - start);
        out.type = JsonValue::Type::Number;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), out.number);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size()) {
            error_ = "invalid JSON number";
            return false;
        }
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

// ---------------------------------------------------------------------------
// Writer helpers
// ---------------------------------------------------------------------------
void append_escaped(std::string& out, std::string_view value) {
    out.push_back('"');
    for (const char character : value) {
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
                out.push_back(kHex[(static_cast<unsigned char>(character) >> 4u) & 0x0Fu]);
                out.push_back(kHex[static_cast<unsigned char>(character) & 0x0Fu]);
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
}

void append_f32(std::string& out, f32 value) {
    if (!std::isfinite(value)) {
        out += '0';
        return;
    }
    char buffer[64] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), static_cast<double>(value),
                                      std::chars_format::general, 9);
    if (result.ec == std::errc{}) {
        out.append(buffer, result.ptr);
    } else {
        out += '0';
    }
}

void append_u32(std::string& out, u32 value) {
    char buffer[16] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

void append_i32(std::string& out, i32 value) {
    char buffer[16] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

void append_hex(std::string& out, std::span<const u8> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    out.push_back('"');
    for (const u8 byte : bytes) {
        out.push_back(kHex[(byte >> 4u) & 0x0Fu]);
        out.push_back(kHex[byte & 0x0Fu]);
    }
    out.push_back('"');
}

[[nodiscard]] int hex_digit(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

[[nodiscard]] bool parse_hex(std::string_view text, std::vector<u8>& out) {
    if ((text.size() % 2u) != 0u) {
        return false;
    }
    out.resize(text.size() / 2u);
    for (usize index = 0; index < out.size(); ++index) {
        const int high = hex_digit(text[index * 2u]);
        const int low = hex_digit(text[index * 2u + 1u]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[index] = static_cast<u8>((high << 4) | low);
    }
    return true;
}

[[nodiscard]] bool number_as_u32(const JsonValue* value, u32& out) {
    if (value == nullptr || value->type != JsonValue::Type::Number || value->number < 0.0 ||
        value->number > static_cast<double>(std::numeric_limits<u32>::max()) ||
        std::floor(value->number) != value->number) {
        return false;
    }
    out = static_cast<u32>(value->number);
    return true;
}

[[nodiscard]] bool number_as_i32(const JsonValue* value, i32& out) {
    if (value == nullptr || value->type != JsonValue::Type::Number ||
        value->number < static_cast<double>(std::numeric_limits<i32>::min()) ||
        value->number > static_cast<double>(std::numeric_limits<i32>::max()) ||
        std::floor(value->number) != value->number) {
        return false;
    }
    out = static_cast<i32>(value->number);
    return true;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] bool read_json_vec3(const JsonValue* value, Vec3& out) {
    if (value == nullptr || value->type != JsonValue::Type::Array || value->array.size() < 3u) {
        return false;
    }
    constexpr double kMaxF32 = static_cast<double>(std::numeric_limits<f32>::max());
    for (usize axis = 0; axis < 3u; ++axis) {
        const JsonValue& element = value->array[axis];
        if (element.type != JsonValue::Type::Number || !std::isfinite(element.number) ||
            element.number > kMaxF32 || element.number < -kMaxF32) {
            return false;
        }
    }
    out = Vec3{static_cast<f32>(value->array[0].number), static_cast<f32>(value->array[1].number),
               static_cast<f32>(value->array[2].number)};
    return true;
}

// A transform field is either absent/null (no transform on the entity) or an
// object with finite f32 position/rotation/scale. Rejecting out-of-range
// numbers here -- instead of silently dropping the transform -- keeps a bad
// document from loading as a successful but different scene.
[[nodiscard]] bool read_json_transform(const JsonValue& transform, Transform& out, std::string& error) {
    if (transform.type != JsonValue::Type::Object) {
        error = "scene transform is not an object";
        return false;
    }
    Transform local;
    if (!read_json_vec3(transform.find("position"), local.position)) {
        error = "scene transform position is missing, non-finite, or out of range";
        return false;
    }
    if (!read_json_vec3(transform.find("scale"), local.scale)) {
        error = "scene transform scale is missing, non-finite, or out of range";
        return false;
    }
    if (const JsonValue* rotation = transform.find("rotation"); rotation != nullptr) {
        if (rotation->type != JsonValue::Type::Array || rotation->array.size() < 4u) {
            error = "scene transform rotation is malformed";
            return false;
        }
        constexpr double kMaxF32 = static_cast<double>(std::numeric_limits<f32>::max());
        for (usize axis = 0; axis < 4u; ++axis) {
            const JsonValue& element = rotation->array[axis];
            if (element.type != JsonValue::Type::Number || !std::isfinite(element.number) ||
                element.number > kMaxF32 || element.number < -kMaxF32) {
                error = "scene transform rotation is not finite";
                return false;
            }
        }
        local.rotation =
            Quat{static_cast<f32>(rotation->array[0].number), static_cast<f32>(rotation->array[1].number),
                 static_cast<f32>(rotation->array[2].number), static_cast<f32>(rotation->array[3].number)};
    }
    out = local;
    return true;
}

struct LoadedEntity {
    u32 id = 0;
    Entity entity = kInvalidEntity;
    i32 parent_id = -1;
    Entity parent_entity = kInvalidEntity;
    const JsonValue* node = nullptr;
};

} // namespace

std::string save_scene_json(Scene& scene, const ComponentRegistry& components,
                            const SceneSerializationOptions& options) {
    Registry& registry = scene.registry();
    Hierarchy& hierarchy = scene.hierarchy();
    hierarchy.ensure_order();

    const bool filtered = options.include_entity != nullptr;
    const auto include = [&](Entity entity) {
        return registry.valid(entity) && (!filtered || options.include_entity(entity));
    };

    const Array<Entity> live = registry.entities();
    std::unordered_map<Entity, u32> serial;
    serial.reserve(live.size() * 2u + 1u);
    u32 next_serial = 0;
    for (Entity entity : hierarchy.order()) {
        if (include(entity) && serial.find(entity) == serial.end()) {
            serial.emplace(entity, next_serial++);
        }
    }
    for (Entity entity : live) {
        if (include(entity) && serial.find(entity) == serial.end()) {
            serial.emplace(entity, next_serial++);
        }
    }

    std::vector<Entity> ordered;
    ordered.reserve(serial.size());
    ordered.resize(serial.size(), kInvalidEntity);
    for (const auto& [entity, id] : serial) {
        ordered[id] = entity;
    }

    ComponentWriteContext write_context;
    write_context.to_serial = [&serial](Entity entity) -> u32 {
        const auto found = serial.find(entity);
        return found == serial.end() ? kInvalidSerialEntity : found->second;
    };

    SceneSerializationContext extension_context;
    extension_context.to_serial = write_context.to_serial;

    struct EmittedExtension {
        std::string name;
        u32 version = 1;
        std::string text;
    };
    std::vector<EmittedExtension> emitted_extensions;
    for (const SceneTextExtension& extension : options.extensions) {
        if (extension.name.empty() || !extension.save) {
            continue;
        }
        std::string text;
        if (!extension.save(extension_context, text)) {
            continue;
        }
        emitted_extensions.push_back(EmittedExtension{extension.name, extension.version, std::move(text)});
    }

    std::string out;
    out.reserve(1024u + live.size() * 512u);
    out += "{\n  \"format\": \"";
    out += kSceneJsonFormat;
    out += "\",\n  \"version\": ";
    append_u32(out, kSceneJsonVersion);
    out += ",\n  \"entities\": [\n";

    for (usize index = 0; index < ordered.size(); ++index) {
        const Entity entity = ordered[index];
        if (entity == kInvalidEntity) {
            continue;
        }
        out += "    {\n      \"id\": ";
        append_u32(out, serial.find(entity)->second);
        out += ",\n      \"entity\": ";
        append_u32(out, entity);

        const Entity parent = hierarchy.parent(entity);
        const auto parent_serial = serial.find(parent);
        out += ",\n      \"parent\": ";
        if (parent != kInvalidEntity && parent_serial != serial.end()) {
            append_i32(out, static_cast<i32>(parent_serial->second));
        } else {
            append_i32(out, -1);
        }
        out += ",\n      \"parent_entity\": ";
        // A filtered document only names parents it contains; otherwise the raw
        // handle could attach the entity to an unrelated scene entity on an
        // additive load.
        append_u32(out, parent != kInvalidEntity && parent_serial != serial.end() ? parent : kInvalidEntity);

        const NameComponent* name = registry.try_get<NameComponent>(entity);
        out += ",\n      \"name\": ";
        if (name != nullptr) {
            append_escaped(out, name->name);
        } else {
            out += "null";
        }

        const TransformComponent* transform = registry.try_get<TransformComponent>(entity);
        out += ",\n      \"transform\": ";
        if (transform != nullptr) {
            const Transform& local = transform->local;
            out += "{\"position\": [";
            append_f32(out, local.position.x);
            out += ", ";
            append_f32(out, local.position.y);
            out += ", ";
            append_f32(out, local.position.z);
            out += "], \"rotation\": [";
            append_f32(out, local.rotation.x);
            out += ", ";
            append_f32(out, local.rotation.y);
            out += ", ";
            append_f32(out, local.rotation.z);
            out += ", ";
            append_f32(out, local.rotation.w);
            out += "], \"scale\": [";
            append_f32(out, local.scale.x);
            out += ", ";
            append_f32(out, local.scale.y);
            out += ", ";
            append_f32(out, local.scale.z);
            out += "]}";
        } else {
            out += "null";
        }

        out += ",\n      \"components\": [";
        bool first_component = true;
        const auto append_component = [&](std::string_view component_name, u32 version,
                                          const std::vector<u8>& payload) {
            out += first_component ? "\n" : ",\n";
            first_component = false;
            out += "        {\"name\": ";
            append_escaped(out, component_name);
            out += ", \"version\": ";
            append_u32(out, version);
            out += ", \"data\": ";
            append_hex(out, payload);
            out += "}";
        };

        for (const ComponentInfo* info : components.all_sorted_by_name()) {
            SparseSet* pool = registry.pool_by_id(info->type_id);
            if (pool == nullptr || !pool->contains(entity)) {
                continue;
            }
            std::vector<u8> payload;
            if (info->save != nullptr) {
                BinaryWriter writer;
                info->save(pool->raw_of(entity), writer, write_context);
                payload = writer.data();
            }
            append_component(info->name, info->version, payload);
        }

        for (const SceneComponentCodec& codec : options.external_components) {
            if (codec.name.empty() || !codec.save) {
                continue;
            }
            std::vector<u8> payload;
            if (!codec.save(entity, payload)) {
                continue;
            }
            // A codec that knows its own payload invariants can reject a value
            // its loader would refuse. Skipping it here keeps the document
            // loadable; without this guard a bad payload reached disk and the
            // failure only surfaced on the next open.
            if (codec.validate && !codec.validate(entity, payload)) {
                continue;
            }
            append_component(codec.name, codec.version, payload);
        }

        out += first_component ? "]\n" : "\n      ]\n";
        out += "    }";
        if (index + 1u < ordered.size()) {
            out += ',';
        }
        out += '\n';
    }

    out += "  ]";
    if (!emitted_extensions.empty()) {
        out += ",\n  \"extensions\": {\n";
        for (usize index = 0; index < emitted_extensions.size(); ++index) {
            const EmittedExtension& extension = emitted_extensions[index];
            out += "    ";
            append_escaped(out, extension.name);
            out += ": {\"version\": ";
            append_u32(out, extension.version);
            out += ", \"data\": ";
            append_escaped(out, extension.text);
            out += "}";
            out += index + 1u < emitted_extensions.size() ? ",\n" : "\n";
        }
        out += "  }\n}\n";
    } else {
        out += "\n}\n";
    }
    return out;
}

namespace {

// The document skeleton load_scene_json validates before decoding entities: a
// root object carrying the scene format mark, a supported version and an
// entities array. is_scene_json runs exactly these checks after a full parse;
// the load path runs them and then decodes.
bool scene_document_header_ok(const JsonValue& root, std::string* error) {
    if (root.type != JsonValue::Type::Object) {
        set_error(error, "invalid scene JSON: root is not an object");
        return false;
    }

    const JsonValue* format = root.find("format");
    if (format == nullptr || format->type != JsonValue::Type::String || format->string != kSceneJsonFormat) {
        set_error(error, "not an whalescene document");
        return false;
    }

    const JsonValue* version_value = root.find("version");
    u32 version = 0;
    if (!number_as_u32(version_value, version)) {
        set_error(error, "scene version is missing or invalid");
        return false;
    }
    if (version < kSceneJsonMinVersion || version > kSceneJsonVersion) {
        set_error(error, "unsupported scene version " + std::to_string(version) +
                             " (supported: " + std::to_string(kSceneJsonMinVersion) + ".." +
                             std::to_string(kSceneJsonVersion) + ")");
        return false;
    }

    const JsonValue* entities_value = root.find("entities");
    if (entities_value == nullptr || entities_value->type != JsonValue::Type::Array) {
        set_error(error, "scene JSON has no entities array");
        return false;
    }
    return true;
}

} // namespace

// v2: prepared scene, parsed off the main thread so commit never re-parses JSON.
struct PreparedScene::Impl {
    JsonValue root;
    std::vector<LoadedEntity> records;
    u32 entity_count = 0;
};

PreparedScene::PreparedScene() : impl_(std::make_unique<Impl>()) {}
PreparedScene::~PreparedScene() = default;
PreparedScene::PreparedScene(PreparedScene&&) noexcept = default;
PreparedScene& PreparedScene::operator=(PreparedScene&&) noexcept = default;

std::unique_ptr<PreparedScene> prepare_scene(std::string_view json, std::string* error) {
    auto prepared = std::make_unique<PreparedScene>();
    JsonValue& root = prepared->impl_->root;
    std::string parse_error;
    JsonParser parser(json);
    if (!parser.parse(root, parse_error)) {
        set_error(error, "invalid scene JSON: " + parse_error);
        return nullptr;
    }
    if (!scene_document_header_ok(root, error)) {
        return nullptr;
    }
    prepared->impl_->entity_count = static_cast<u32>(root.find("entities")->array.size());
    return prepared;
}

u32 PreparedScene::entity_count() const noexcept {
    return impl_->entity_count;
}

bool PreparedScene::apply(Scene& scene, const ComponentRegistry& components,
                          const SceneSerializationOptions& options, bool additive, std::string* error,
                          std::vector<Entity>* created_entities) const {
    JsonValue& root = impl_->root;
    std::vector<LoadedEntity>& records = impl_->records;

    // Build validated records on the applying thread; parsing the DOM on the
    // worker is the expensive part this prepared form avoids repeating.
    const JsonValue* entities_value = root.find("entities");

    records.reserve(entities_value->array.size());
    std::unordered_set<u32> used_ids;
    std::unordered_set<Entity> used_entities;
    Scene validation_scene;
    for (const JsonValue& node : entities_value->array) {
        if (node.type != JsonValue::Type::Object) {
            set_error(error, "scene entity is not an object");
            return false;
        }
        LoadedEntity record;
        u32 id = 0;
        if (!number_as_u32(node.find("id"), id) || !used_ids.insert(id).second) {
            set_error(error, "scene entity id is missing or duplicated");
            return false;
        }
        record.id = id;

        u32 raw_entity = 0;
        if (number_as_u32(node.find("entity"), raw_entity) && raw_entity != kInvalidEntity) {
            if (!used_entities.insert(raw_entity).second) {
                set_error(error, "scene entity handle is duplicated");
                return false;
            }
            record.entity = raw_entity;
        }

        i32 parent_id = -1;
        if (node.find("parent") != nullptr && !number_as_i32(node.find("parent"), parent_id)) {
            set_error(error, "scene entity parent id is invalid");
            return false;
        }
        record.parent_id = parent_id;

        u32 parent_entity = 0;
        if (number_as_u32(node.find("parent_entity"), parent_entity)) {
            record.parent_entity = parent_entity;
        }

        // Validate component payloads before mutating the scene. Known
        // components are decoded into a scratch Scene so a bad length or a
        // non-finite float is rejected before the first entity is created.
        if (const JsonValue* component_list = node.find("components");
            component_list != nullptr && component_list->type == JsonValue::Type::Array) {
            for (const JsonValue& component : component_list->array) {
                if (component.type != JsonValue::Type::Object) {
                    set_error(error, "scene component record is not an object");
                    return false;
                }
                const JsonValue* data = component.find("data");
                if (data == nullptr || data->type != JsonValue::Type::String) {
                    set_error(error, "scene component record has no data");
                    return false;
                }
                std::vector<u8> payload;
                if (!parse_hex(data->string, payload)) {
                    set_error(error, "scene component data is not valid hex");
                    return false;
                }
                const JsonValue* name_value = component.find("name");
                u32 component_version = 0;
                if (name_value == nullptr || name_value->type != JsonValue::Type::String ||
                    !number_as_u32(component.find("version"), component_version)) {
                    continue;
                }
                const ComponentInfo* info = components.find(name_value->string);
                if (info == nullptr || info->version != component_version || info->create_pool == nullptr ||
                    info->load == nullptr) {
                    continue;
                }
                info->create_pool(validation_scene.registry());
                SparseSet* pool = validation_scene.registry().pool_by_id(info->type_id);
                if (pool == nullptr) {
                    set_error(error, "scene component pool is unavailable");
                    return false;
                }
                const Entity probe = validation_scene.create();
                void* value = pool->emplace_default(probe);
                if (!info->is_tag && value == nullptr) {
                    set_error(error, "scene component payload is invalid for '" + name_value->string + "'");
                    return false;
                }
                BinaryReader reader(payload);
                ComponentReadContext probe_context;
                probe_context.from_serial = [](u32) -> Entity { return kInvalidEntity; };
                if (!info->load(reader, static_cast<u32>(payload.size()), value, probe_context) ||
                    !reader.at_end()) {
                    set_error(error, "scene component payload is invalid for '" + name_value->string + "'");
                    return false;
                }
            }
        }

        // Validate the readable transform before the target scene is touched.
        if (const JsonValue* transform = node.find("transform"); transform != nullptr) {
            if (transform->type != JsonValue::Type::Null) {
                Transform ignored;
                std::string transform_error;
                if (!read_json_transform(*transform, ignored, transform_error)) {
                    set_error(error, std::move(transform_error));
                    return false;
                }
            }
        }

        record.node = &node;
        records.push_back(record);
    }
    std::unordered_map<u32, Entity> by_id;
    by_id.reserve(records.size() * 2u + 1u);
    for (const LoadedEntity& record : records) {
        // An additive load never steals a handle that belongs to another live
        // entity (for example a neighbouring cell). The serial id mapping keeps
        // the document's hierarchy and entity references intact regardless.
        Entity entity = kInvalidEntity;
        if (record.entity != kInvalidEntity && !scene.registry().valid(record.entity) &&
            scene.registry().restore(record.entity)) {
            entity = record.entity;
        } else {
            entity = scene.create();
        }
        by_id.emplace(record.id, entity);
        if (additive && created_entities != nullptr) {
            created_entities->push_back(entity);
        }
    }

    ComponentReadContext read_context;
    read_context.from_serial = [&by_id](u32 serial_id) -> Entity {
        const auto found = by_id.find(serial_id);
        return found == by_id.end() ? kInvalidEntity : found->second;
    };

    for (const LoadedEntity& record : records) {
        const Entity entity = by_id.find(record.id)->second;
        if (!scene.registry().valid(entity)) {
            continue;
        }
        const JsonValue& node = *record.node;

        if (const JsonValue* name = node.find("name");
            name != nullptr && name->type == JsonValue::Type::String) {
            if (NameComponent* component = scene.registry().try_get<NameComponent>(entity)) {
                component->name = name->string;
            } else {
                scene.registry().emplace<NameComponent>(entity, NameComponent{name->string});
            }
        }

        if (const JsonValue* component_list = node.find("components");
            component_list != nullptr && component_list->type == JsonValue::Type::Array) {
            for (const JsonValue& component : component_list->array) {
                const JsonValue* name_value = component.find("name");
                u32 component_version = 0;
                if (name_value == nullptr || name_value->type != JsonValue::Type::String ||
                    !number_as_u32(component.find("version"), component_version)) {
                    continue;
                }
                const JsonValue* data = component.find("data");
                if (data == nullptr || data->type != JsonValue::Type::String) {
                    continue;
                }
                std::vector<u8> payload;
                if (!parse_hex(data->string, payload)) {
                    continue;
                }

                if (const ComponentInfo* info = components.find(name_value->string)) {
                    if (info->version != component_version || info->create_pool == nullptr) {
                        WHALE_LOG_WARN("scene.serialization",
                                       "skipping '{}' version {} (registered version {})", name_value->string,
                                       component_version, info->version);
                        continue;
                    }
                    info->create_pool(scene.registry());
                    SparseSet* pool = scene.registry().pool_by_id(info->type_id);
                    if (pool == nullptr || pool->contains(entity)) {
                        continue;
                    }
                    void* value = pool->emplace_default(entity);
                    if (info->load == nullptr) {
                        continue;
                    }
                    if (!info->is_tag && value == nullptr) {
                        // Roll the just-emplaced default back off the entity: an
                        // additive stream that aborts here must not leave a
                        // zeroed component behind for the entities already
                        // loaded to read.
                        pool->remove(entity);
                        set_error(error,
                                  "scene component payload is invalid for '" + name_value->string + "'");
                        return false;
                    }
                    BinaryReader reader(payload);
                    if (!info->load(reader, static_cast<u32>(payload.size()), value, read_context) ||
                        !reader.at_end()) {
                        pool->remove(entity);
                        set_error(error,
                                  "scene component payload is invalid for '" + name_value->string + "'");
                        return false;
                    }
                    continue;
                }

                const auto codec =
                    std::find_if(options.external_components.begin(), options.external_components.end(),
                                 [&name_value](const SceneComponentCodec& candidate) {
                                     return candidate.name == name_value->string;
                                 });
                if (codec == options.external_components.end() || !codec->load) {
                    WHALE_LOG_WARN("scene.serialization", "skipping unknown component '{}'",
                                   name_value->string);
                    continue;
                }
                if (codec->version != component_version) {
                    WHALE_LOG_WARN("scene.serialization",
                                   "skipping external '{}' version {} (registered version {})", codec->name,
                                   component_version, codec->version);
                    continue;
                }
                if (!codec->load(entity, payload)) {
                    WHALE_LOG_WARN("scene.serialization", "failed to load external component '{}'",
                                   codec->name);
                }
            }
        }

        if (const JsonValue* transform = node.find("transform");
            transform != nullptr && transform->type != JsonValue::Type::Null) {
            Transform local;
            std::string transform_error;
            if (!read_json_transform(*transform, local, transform_error)) {
                set_error(error, std::move(transform_error));
                return false;
            }
            if (!scene.registry().has<TransformComponent>(entity)) {
                scene.add_transform(entity);
            }
            scene.transforms().set_local(entity, local);
        }
    }

    for (const LoadedEntity& record : records) {
        const Entity child = by_id.find(record.id)->second;
        Entity parent = kInvalidEntity;
        if (record.parent_id >= 0) {
            const auto found = by_id.find(static_cast<u32>(record.parent_id));
            if (found != by_id.end()) {
                parent = found->second;
            }
        } else if (record.parent_entity != kInvalidEntity && scene.registry().valid(record.parent_entity)) {
            parent = record.parent_entity;
        }
        if (parent == kInvalidEntity || parent == child || !scene.registry().valid(parent)) {
            continue;
        }
        if (!scene.registry().has<TransformComponent>(child)) {
            scene.add_transform(child);
        }
        if (!scene.registry().has<TransformComponent>(parent)) {
            scene.add_transform(parent);
        }
        if (!scene.set_parent(child, parent)) {
            WHALE_LOG_WARN("scene.serialization", "hierarchy link {} -> {} was rejected on load", child,
                           parent);
        }
    }

    if (const JsonValue* extensions = root.find("extensions");
        extensions != nullptr && !options.extensions.empty()) {
        if (extensions->type != JsonValue::Type::Object) {
            set_error(error, "scene extensions are not an object");
            return false;
        }
        SceneSerializationContext extension_context;
        extension_context.from_serial = read_context.from_serial;
        std::vector<const SceneTextExtension*> applied_extensions;
        // An extension may publish state outside the Scene (prefab tables, for
        // example). The scene swap restores the document, but only the extension
        // itself can undo those side effects, so unwind already-loaded ones in
        // reverse order before reporting any extension failure.
        const auto unwind_extensions = [&applied_extensions] {
            for (auto it = applied_extensions.rbegin(); it != applied_extensions.rend(); ++it) {
                if ((*it)->rollback != nullptr) {
                    (*it)->rollback();
                }
            }
        };
        for (const SceneTextExtension& extension : options.extensions) {
            if (extension.name.empty() || !extension.load) {
                continue;
            }
            const JsonValue* record = extensions->find(extension.name);
            if (record == nullptr) {
                continue;
            }
            if (record->type != JsonValue::Type::Object) {
                set_error(error, "scene extension '" + extension.name + "' is not an object");
                unwind_extensions();
                return false;
            }
            u32 extension_version = 0;
            const JsonValue* data = record->find("data");
            if (!number_as_u32(record->find("version"), extension_version) || data == nullptr ||
                data->type != JsonValue::Type::String) {
                set_error(error, "scene extension '" + extension.name + "' is malformed");
                unwind_extensions();
                return false;
            }
            if (!extension.load(extension_version, data->string, extension_context, error)) {
                if (error != nullptr && error->empty()) {
                    *error = "scene extension '" + extension.name + "' failed to load";
                }
                unwind_extensions();
                return false;
            }
            applied_extensions.push_back(&extension);
        }
    }

    scene.transforms().resolve_all();
    return true;
}

static bool load_scene_json_impl(Scene& scene, const ComponentRegistry& components, std::string_view json,
                                 const SceneSerializationOptions& options, bool additive, std::string* error,
                                 std::vector<Entity>* created_entities) {
    if (created_entities != nullptr) {
        created_entities->clear();
    }
    auto prepared = prepare_scene(json, error);
    if (!prepared) {
        return false;
    }
    return prepared->apply(scene, components, options, additive, error, created_entities);
}

bool load_scene_json(Scene& scene, const ComponentRegistry& components, std::string_view json,
                     const SceneSerializationOptions& options, std::string* error) {
    // Move the live contents aside, then load into the caller's scene. Loading
    // in place matters: document extensions (prefabs, for example) capture the
    // Scene object and validate entity references against it, and
    // Registry::restore preserves the exact packed handle/generation from the
    // document. On any failure the untouched backup is swapped back, so a bad
    // document still leaves the live scene exactly as it was.
    Scene backup;
    backup.swap_contents(scene);
    if (!load_scene_json_impl(scene, components, json, options, false, error, nullptr)) {
        scene.swap_contents(backup);
        return false;
    }
    return true;
}

bool load_scene_json_additive(Scene& scene, const ComponentRegistry& components, std::string_view json,
                              const SceneSerializationOptions& options, std::string* error,
                              std::vector<Entity>* created_entities) {
    return load_scene_json_impl(scene, components, json, options, true, error, created_entities);
}

bool count_scene_json_entities(std::string_view json, u32& count) {
    count = 0u;
    JsonValue root;
    std::string parse_error;
    JsonParser parser(json);
    if (!parser.parse(root, parse_error) || !scene_document_header_ok(root, nullptr)) {
        return false;
    }
    const JsonValue* entities = root.find("entities");
    if (entities == nullptr || entities->type != JsonValue::Type::Array) {
        return false;
    }
    count = static_cast<u32>(entities->array.size());
    return true;
}

bool is_scene_json(std::string_view json) {
    // The whole document is parsed, not a byte prefix: a file whose first 512
    // bytes merely mention the format tokens is not a scene document.
    JsonValue root;
    std::string parse_error;
    JsonParser parser(json);
    if (!parser.parse(root, parse_error)) {
        return false;
    }
    return scene_document_header_ok(root, nullptr);
}

} // namespace whale
