#pragma once

// Shared helpers for the prefab translation units, split out of
// engine/editor/src/Prefab.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The two anonymous-namespace
// helper blocks moved here verbatim, still inside `namespace whale::editor`, with their
// definitions marked `inline`: one definition across the units, and no unit warns about
// a helper it does not call.

#include "whale/editor/Prefab.h"
#include "whale/core/FormatMagic.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>


namespace whale::editor {


constexpr u16 kPrefabSceneVersion = 2;
constexpr std::string_view kPrefabSceneMagic = format::kPrefabScene;

inline void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

inline std::string percent_encode(std::string_view value) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size());
    for (const unsigned char character : value) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '.' ||
                          character == '_' || character == '-';
        if (safe) {
            out.push_back(static_cast<char>(character));
        } else {
            out.push_back('%');
            out.push_back(kHex[(character >> 4u) & 0x0Fu]);
            out.push_back(kHex[character & 0x0Fu]);
        }
    }
    return out;
}

inline bool percent_decode(std::string_view value, std::string& out) {
    out.clear();
    out.reserve(value.size());
    const auto hex = [](char character) -> int {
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
    };
    for (usize index = 0; index < value.size(); ++index) {
        if (value[index] != '%') {
            out.push_back(value[index]);
            continue;
        }
        if (index + 2u >= value.size()) {
            return false;
        }
        const int high = hex(value[index + 1u]);
        const int low = hex(value[index + 2u]);
        if (high < 0 || low < 0) {
            return false;
        }
        out.push_back(static_cast<char>((high << 4) | low));
        index += 2u;
    }
    return true;
}

inline std::string hex_encode(std::span<const u8> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    if (bytes.empty()) {
        return "-";
    }
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (const u8 byte : bytes) {
        out.push_back(kHex[(byte >> 4u) & 0x0Fu]);
        out.push_back(kHex[byte & 0x0Fu]);
    }
    return out;
}

inline int hex_digit(char character) {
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

inline bool hex_decode(std::string_view text, std::vector<u8>& out) {
    out.clear();
    if (text == "-") {
        return true;
    }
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

inline bool parse_u64(std::string_view text, u64& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

inline bool parse_u32(std::string_view text, u32& value) {
    u64 wide = 0;
    if (!parse_u64(text, wide) || wide > std::numeric_limits<u32>::max()) {
        return false;
    }
    value = static_cast<u32>(wide);
    return true;
}

inline bool parse_u16(std::string_view text, u16& value) {
    u32 wide = 0;
    if (!parse_u32(text, wide) || wide > std::numeric_limits<u16>::max()) {
        return false;
    }
    value = static_cast<u16>(wide);
    return true;
}

inline bool parse_f32(std::string_view text, f32& value) {
    std::string owned(text);
    char* end = nullptr;
    const f32 parsed = std::strtof(owned.c_str(), &end);
    if (end != owned.c_str() + owned.size()) {
        return false;
    }
    value = parsed;
    return true;
}

inline void append_f32(std::string& out, f32 value) {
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

inline std::string transform_to_text(const Transform& transform) {
    std::string out;
    const auto append_vec3 = [&out](const Vec3& value) {
        append_f32(out, value.x);
        out += ',';
        append_f32(out, value.y);
        out += ',';
        append_f32(out, value.z);
    };
    append_vec3(transform.position);
    out += ';';
    append_f32(out, transform.rotation.x);
    out += ',';
    append_f32(out, transform.rotation.y);
    out += ',';
    append_f32(out, transform.rotation.z);
    out += ',';
    append_f32(out, transform.rotation.w);
    out += ';';
    append_vec3(transform.scale);
    return out;
}

inline bool parse_vec3(std::string_view text, Vec3& value) {
    std::array<f32, 3> parts{};
    usize start = 0;
    for (usize index = 0; index < parts.size(); ++index) {
        const usize comma = text.find(',', start);
        const usize end = comma == std::string_view::npos ? text.size() : comma;
        if (!parse_f32(text.substr(start, end - start), parts[index])) {
            return false;
        }
        if (index + 1u < parts.size() && comma == std::string_view::npos) {
            return false;
        }
        start = end + 1u;
    }
    value = Vec3{parts[0], parts[1], parts[2]};
    return true;
}

inline bool parse_transform(std::string_view text, Transform& transform) {
    const usize first = text.find(';');
    const usize second = first == std::string_view::npos ? std::string_view::npos
                                                        : text.find(';', first + 1u);
    if (first == std::string_view::npos || second == std::string_view::npos) {
        return false;
    }
    if (!parse_vec3(text.substr(0, first), transform.position)) {
        return false;
    }
    std::string_view rotation = text.substr(first + 1u, second - first - 1u);
    std::array<f32, 4> parts{};
    usize start = 0;
    for (usize index = 0; index < parts.size(); ++index) {
        const usize comma = rotation.find(',', start);
        const usize end = comma == std::string_view::npos ? rotation.size() : comma;
        if (!parse_f32(rotation.substr(start, end - start), parts[index])) {
            return false;
        }
        start = end + 1u;
    }
    transform.rotation = Quat{parts[0], parts[1], parts[2], parts[3]};
    return parse_vec3(text.substr(second + 1u), transform.scale);
}

inline std::vector<std::string_view> split_lines(std::string_view text) {
    std::vector<std::string_view> lines;
    usize position = 0;
    while (position <= text.size()) {
        const usize newline = text.find('\n', position);
        const usize end = newline == std::string_view::npos ? text.size() : newline;
        std::string_view line = text.substr(position, end - position);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        lines.push_back(line);
        if (newline == std::string_view::npos) {
            break;
        }
        position = newline + 1u;
    }
    return lines;
}

inline std::vector<std::string_view> tokenize(std::string_view line) {
    std::vector<std::string_view> tokens;
    usize position = 0;
    while (position < line.size()) {
        while (position < line.size() && line[position] == ' ') {
            ++position;
        }
        if (position >= line.size()) {
            break;
        }
        const usize start = position;
        while (position < line.size() && line[position] != ' ') {
            ++position;
        }
        tokens.push_back(line.substr(start, position - start));
    }
    return tokens;
}

inline bool nearly_equal(f32 a, f32 b) {
    return a == b || std::abs(a - b) <= 1.0e-6f;
}

inline std::string asset_text(const asset::AssetId& id) {
    return asset::asset_id_to_string(id);
}

inline const ComponentInfo* component_info(const ComponentRegistry& components,
                                    std::string_view name) {
    return components.find(name);
}

inline std::vector<u8> save_component_payload(Scene& scene, Entity entity, const ComponentInfo& info,
                                       const std::function<u32(Entity)>& to_serial) {
    SparseSet* pool = scene.registry().pool_by_id(info.type_id);
    if (pool == nullptr || !pool->contains(entity)) {
        return {};
    }
    BinaryWriter writer;
    if (info.save != nullptr) {
        ComponentWriteContext context;
        context.to_serial = to_serial;
        info.save(pool->raw_of(entity), writer, context);
    }
    return writer.data();
}

inline bool apply_component_payload(Scene& scene, Entity entity, const PrefabComponentData& component,
                             const ComponentReadContext& context, std::string* error) {
    const ComponentInfo* info = component_info(scene.components(), component.name);
    if (info == nullptr) {
        set_error(error, "unknown component '" + component.name + "'");
        return false;
    }
    if (info->version != component.version) {
        set_error(error, "component '" + component.name + "' is version " +
                             std::to_string(component.version) + ", registered version is " +
                             std::to_string(info->version));
        return false;
    }
    if (info->create_pool == nullptr) {
        set_error(error, "component '" + component.name + "' cannot create a pool");
        return false;
    }
    info->create_pool(scene.registry());
    SparseSet* pool = scene.registry().pool_by_id(info->type_id);
    if (pool == nullptr) {
        set_error(error, "component '" + component.name + "' has no pool");
        return false;
    }
    if (pool->contains(entity)) {
        pool->remove(entity);
    }
    void* value = pool->emplace_default(entity);
    if (info->load != nullptr) {
        BinaryReader reader(component.data);
        if (!info->load(reader, static_cast<u32>(component.data.size()), value, context) ||
            !reader.at_end()) {
            // A truncated or over-long payload must not masquerade as a valid
            // component holding default values.
            pool->remove(entity);
            set_error(error, "component '" + component.name + "' payload is invalid");
            return false;
        }
    }
    return true;
}

inline const PrefabComponentData* find_component(const PrefabNode& node, std::string_view name) {
    for (const PrefabComponentData& component : node.components) {
        if (component.name == name) {
            return &component;
        }
    }
    return nullptr;
}

inline std::vector<u8> encode_f32(f32 value) {
    BinaryWriter writer;
    writer.write_f32(value);
    return writer.data();
}

inline bool decode_f32(std::span<const u8> bytes, f32& value) {
    if (bytes.size() != 4u) {
        return false;
    }
    BinaryReader reader(bytes);
    return reader.read_f32(value);
}

inline f32* transform_field(Transform& transform, std::string_view field) {
    if (field == "position.x") {
        return &transform.position.x;
    }
    if (field == "position.y") {
        return &transform.position.y;
    }
    if (field == "position.z") {
        return &transform.position.z;
    }
    if (field == "rotation.x") {
        return &transform.rotation.x;
    }
    if (field == "rotation.y") {
        return &transform.rotation.y;
    }
    if (field == "rotation.z") {
        return &transform.rotation.z;
    }
    if (field == "rotation.w") {
        return &transform.rotation.w;
    }
    if (field == "scale.x") {
        return &transform.scale.x;
    }
    if (field == "scale.y") {
        return &transform.scale.y;
    }
    if (field == "scale.z") {
        return &transform.scale.z;
    }
    return nullptr;
}

inline const f32* transform_field(const Transform& transform, std::string_view field) {
    return transform_field(const_cast<Transform&>(transform), field);
}

inline bool is_transform_field(std::string_view field) {
    Transform transform;
    return transform_field(transform, field) != nullptr;
}

inline void append_transform_fields(std::vector<std::string_view>& fields) {
    for (const std::string_view field : kTransformPositionFields) {
        fields.push_back(field);
    }
    for (const std::string_view field : kTransformRotationFields) {
        fields.push_back(field);
    }
    for (const std::string_view field : kTransformScaleFields) {
        fields.push_back(field);
    }
}



inline bool has_override(const std::vector<PrefabOverride>& overrides, const PrefabOverrideKey& key) {
    return std::any_of(overrides.begin(), overrides.end(),
                       [&key](const PrefabOverride& entry) { return entry.key == key; });
}

inline const PrefabOverride* find_override_entry(const std::vector<PrefabOverride>& overrides,
                                          const PrefabOverrideKey& key) {
    for (const PrefabOverride& entry : overrides) {
        if (entry.key == key) {
            return &entry;
        }
    }
    return nullptr;
}

inline bool has_component_edit(const std::vector<PrefabComponentEdit>& edits, Entity instance, u64 local_id,
                        std::string_view component) {
    return std::any_of(edits.begin(), edits.end(), [&](const PrefabComponentEdit& edit) {
        return edit.instance == instance && edit.local_id == local_id &&
               edit.component == component;
    });
}

inline bool has_node_edit(const std::vector<PrefabNodeEdit>& edits, Entity instance, u64 local_id) {
    return std::any_of(edits.begin(), edits.end(), [&](const PrefabNodeEdit& edit) {
        return edit.instance == instance && edit.local_id == local_id;
    });
}

inline std::size_t instance_depth(const std::vector<PrefabInstance>& instances, const PrefabInstance& target) {
    std::size_t depth = 0;
    Entity cursor = target.parent_instance;
    for (std::size_t guard = 0; guard <= instances.size(); ++guard) {
        if (cursor == kInvalidEntity) {
            break;
        }
        const auto found = std::find_if(instances.begin(), instances.end(),
                                        [cursor](const PrefabInstance& candidate) {
                                            return candidate.root == cursor;
                                        });
        if (found == instances.end()) {
            break;
        }
        ++depth;
        cursor = found->parent_instance;
    }
    return depth;
}


} // namespace whale::editor
