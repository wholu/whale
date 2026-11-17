#pragma once

// Shared helpers for the automation session translation units, split out of
// engine/automation/src/AutomationSession.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The anonymous-namespace
// helper block moved here verbatim, still inside `whale::automation` (which is where
// unqualified lookup of the engine's types came from), with its definitions marked
// `inline`: one definition across the units, and no unit warns about a helper it does
// not call.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/core/NameValidation.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>


namespace whale::automation {


constexpr const char* kProtocolName = "whale.automation/1";

[[nodiscard]] inline std::filesystem::path canonical_root(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, error);
    if (!error) {
        return canonical;
    }
    return std::filesystem::absolute(path, error);
}

[[nodiscard]] inline bool finite_f32(double number) {
    if (!std::isfinite(number)) {
        return false;
    }
    const f32 converted = static_cast<f32>(number);
    return std::isfinite(converted);
}

[[nodiscard]] inline bool read_vec3(const Json& value, Vec3& out, std::string& detail) {
    if (!value.is_array() || value.as_array().size() != 3) {
        detail = "must be an array of three numbers";
        return false;
    }
    std::array<f32, 3> numbers{};
    for (usize index = 0; index < 3; ++index) {
        const Json& element = value.as_array()[index];
        if (!element.is_number() || !finite_f32(element.as_number())) {
            detail = "component " + std::to_string(index) + " must be a finite 32-bit number";
            return false;
        }
        numbers[index] = static_cast<f32>(element.as_number());
    }
    out = Vec3{numbers[0], numbers[1], numbers[2]};
    return true;
}

[[nodiscard]] inline bool read_vec4(const Json& value, Vec4& out, std::string& detail) {
    if (!value.is_array() || value.as_array().size() != 4) {
        detail = "must be an array of four numbers";
        return false;
    }
    std::array<f32, 4> numbers{};
    for (usize index = 0; index < 4; ++index) {
        const Json& element = value.as_array()[index];
        if (!element.is_number() || !finite_f32(element.as_number())) {
            detail = "component " + std::to_string(index) + " must be a finite 32-bit number";
            return false;
        }
        numbers[index] = static_cast<f32>(element.as_number());
    }
    out = Vec4{numbers[0], numbers[1], numbers[2], numbers[3]};
    return true;
}

[[nodiscard]] inline bool read_quat(const Json& value, Quat& out, std::string& detail) {
    if (!value.is_array() || value.as_array().size() != 4) {
        detail = "must be an array of four numbers [x, y, z, w]";
        return false;
    }
    std::array<f32, 4> numbers{};
    for (usize index = 0; index < 4; ++index) {
        const Json& element = value.as_array()[index];
        if (!element.is_number() || !finite_f32(element.as_number())) {
            detail = "component " + std::to_string(index) + " must be a finite 32-bit number";
            return false;
        }
        numbers[index] = static_cast<f32>(element.as_number());
    }
    Quat rotation{numbers[0], numbers[1], numbers[2], numbers[3]};
    if (rotation.length_squared() <= 1.0e-12f) {
        detail = "quaternion must have non-zero length";
        return false;
    }
    out = rotation.normalized();
    return true;
}

[[nodiscard]] inline bool read_u32(const Json& value, u32& out, std::string& detail) {
    if (!value.is_number()) {
        detail = "must be an integer";
        return false;
    }
    const double number = value.as_number();
    if (!std::isfinite(number) || number < 0.0 ||
        number > static_cast<double>(std::numeric_limits<u32>::max()) || std::floor(number) != number) {
        detail = "must be an integer in [0, 4294967295]";
        return false;
    }
    out = static_cast<u32>(number);
    return true;
}

[[nodiscard]] inline bool read_f32(const Json& value, f32& out, std::string& detail) {
    if (!value.is_number() || !finite_f32(value.as_number())) {
        detail = "must be a finite 32-bit number";
        return false;
    }
    out = static_cast<f32>(value.as_number());
    return true;
}

[[nodiscard]] inline Json vec3_json(const Vec3& value) {
    Json array = Json::array();
    array.push(Json(static_cast<double>(value.x)));
    array.push(Json(static_cast<double>(value.y)));
    array.push(Json(static_cast<double>(value.z)));
    return array;
}

[[nodiscard]] inline Json vec4_json(const Vec4& value) {
    Json array = Json::array();
    array.push(Json(static_cast<double>(value.x)));
    array.push(Json(static_cast<double>(value.y)));
    array.push(Json(static_cast<double>(value.z)));
    array.push(Json(static_cast<double>(value.w)));
    return array;
}

[[nodiscard]] inline Json quat_json(const Quat& value) {
    Json array = Json::array();
    array.push(Json(static_cast<double>(value.x)));
    array.push(Json(static_cast<double>(value.y)));
    array.push(Json(static_cast<double>(value.z)));
    array.push(Json(static_cast<double>(value.w)));
    return array;
}

[[nodiscard]] inline Json aabb_json(const AABB& bounds) {
    Json object = Json::object();
    object.set("min", vec3_json(bounds.min));
    object.set("max", vec3_json(bounds.max));
    return object;
}

// Automation's name gate now forwards to the shared core policy. With the opt-in
// switch off this is the historical helper verbatim; with it on the same call sites
// (entity.update here and component.set in AutomationSessionJson.cpp) also reject the
// reserved None name. Keeping the name and signature means no call site changes.
[[nodiscard]] inline bool valid_name(std::string_view name, std::string& detail) {
    return core::name_allowed(name, detail);
}

[[nodiscard]] inline std::string lower_copy(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return result;
}

[[nodiscard]] inline std::string first_component(const std::filesystem::path& relative) {
    for (const std::filesystem::path& part : relative) {
        return lower_copy(part.string());
    }
    return {};
}

[[nodiscard]] inline bool is_protected_prefix(const std::filesystem::path& relative) {
    const std::string first = first_component(relative);
    return first == "assets" || first == "resources" || first == ".git";
}

// Asset tools expose the asset tree and scene documents. Source, build, and
// tool directories are never readable through this endpoint.
[[nodiscard]] inline bool is_asset_view_path(const std::filesystem::path& relative) {
    const std::string first = first_component(relative);
    return first == "assets" || first == "scenes" || first == "resources";
}

[[nodiscard]] inline std::string asset_kind_name(const std::filesystem::path& path) {
    if (path.extension() == ".whalescene") {
        return "Scene";
    }
    return std::string(editor::AssetDatabase::kind_name(editor::AssetDatabase::classify(path)));
}

[[nodiscard]] inline std::string base64_encode(std::span<const u8> bytes) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2u) / 3u * 4u);
    usize index = 0;
    while (index + 3u <= bytes.size()) {
        const u32 value = (static_cast<u32>(bytes[index]) << 16u) |
                          (static_cast<u32>(bytes[index + 1u]) << 8u) | static_cast<u32>(bytes[index + 2u]);
        out.push_back(kAlphabet[(value >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(value >> 12u) & 0x3Fu]);
        out.push_back(kAlphabet[(value >> 6u) & 0x3Fu]);
        out.push_back(kAlphabet[value & 0x3Fu]);
        index += 3u;
    }
    if (index < bytes.size()) {
        const u32 first = static_cast<u32>(bytes[index]);
        const u32 second = index + 1u < bytes.size() ? static_cast<u32>(bytes[index + 1u]) : 0u;
        const u32 value = (first << 16u) | (second << 8u);
        out.push_back(kAlphabet[(value >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(value >> 12u) & 0x3Fu]);
        out.push_back(index + 1u < bytes.size() ? kAlphabet[(value >> 6u) & 0x3Fu] : '=');
        out.push_back('=');
    }
    return out;
}

[[nodiscard]] inline bool is_utf8_text(std::span<const u8> bytes) {
    usize index = 0;
    while (index < bytes.size()) {
        const u8 byte = bytes[index];
        if (byte == 0u) {
            return false;
        }
        if (byte < 0x80u) {
            ++index;
            continue;
        }
        u32 length = 0;
        u32 code_point = 0;
        if ((byte & 0xE0u) == 0xC0u) {
            length = 2;
            code_point = byte & 0x1Fu;
        } else if ((byte & 0xF0u) == 0xE0u) {
            length = 3;
            code_point = byte & 0x0Fu;
        } else if ((byte & 0xF8u) == 0xF0u) {
            length = 4;
            code_point = byte & 0x07u;
        } else {
            return false;
        }
        if (index + length > bytes.size()) {
            return false;
        }
        for (u32 offset = 1; offset < length; ++offset) {
            const u8 continuation = bytes[index + offset];
            if ((continuation & 0xC0u) != 0x80u) {
                return false;
            }
            code_point = (code_point << 6u) | (continuation & 0x3Fu);
        }
        if ((length == 2 && code_point < 0x80u) || (length == 3 && code_point < 0x800u) ||
            (length == 4 && code_point < 0x10000u) || code_point > 0x10FFFFu ||
            (code_point >= 0xD800u && code_point <= 0xDFFFu)) {
            return false;
        }
        index += length;
    }
    return true;
}

[[nodiscard]] inline Json selection_json(const editor::Selection& selection) {
    Json array = Json::array();
    for (Entity entity : selection.entities()) {
        array.push(Json(entity));
    }
    return array;
}

[[nodiscard]] inline bool load_contents(const std::filesystem::path& path, std::vector<u8>& contents,
                                 std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    contents.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "failed while reading '" + path.string() + "'";
        }
        return false;
    }
    return true;
}

[[nodiscard]] inline std::string kind_name_lower(editor::AssetKind kind) {
    return lower_copy(editor::AssetDatabase::kind_name(kind));
}

// Selection undo/redo callbacks own only the borrowed scene and selection.
// Keeping this free of AutomationSession lets a callback recorded on a shared
// editor undo stack outlive the automation endpoint that created it.
inline void apply_selection_state(Scene& scene, editor::Selection& selection,
                           const std::vector<Entity>& entities, Entity active) {
    selection.clear();
    const auto add_if_live = [&scene, &selection](Entity entity) {
        if (entity != kInvalidEntity && scene.registry().valid(entity) &&
            !selection.contains(entity)) {
            selection.add(entity);
        }
    };
    for (Entity entity : entities) {
        if (active != kInvalidEntity && entity == active) {
            continue;
        }
        add_if_live(entity);
    }
    add_if_live(active);
    if (selection.empty()) {
        for (Entity entity : entities) {
            add_if_live(entity);
        }
    }
}

} // namespace whale::automation
