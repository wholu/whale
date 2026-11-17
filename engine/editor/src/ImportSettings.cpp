#include "whale/editor/ImportSettings.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>

namespace whale::editor {
namespace {

std::string lower_extension(std::string_view path) {
    const usize dot = path.find_last_of('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    std::string extension{path.substr(dot)};
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

} // namespace

ImportKind classify_import_kind(std::string_view path) {
    const std::string extension = lower_extension(path);
    if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" ||
        extension == ".hdr") {
        return ImportKind::Texture;
    }
    if (extension == ".gltf" || extension == ".glb") {
        return ImportKind::Mesh;
    }
    if (extension == ".mat") {
        return ImportKind::Material;
    }
    return ImportKind::Unknown;
}

std::string_view import_kind_name(ImportKind kind) {
    switch (kind) {
    case ImportKind::Texture:
        return "Texture";
    case ImportKind::Mesh:
        return "Mesh";
    case ImportKind::Material:
        return "Material";
    case ImportKind::Unknown:
        return "Unknown";
    }
    return "Unknown";
}

std::string_view texture_format_name(TextureFormat format) {
    switch (format) {
    case TextureFormat::Auto:
        return "auto";
    case TextureFormat::Rgba8:
        return "rgba8";
    case TextureFormat::Bc7:
        return "bc7";
    case TextureFormat::Bc5:
        return "bc5";
    case TextureFormat::Astc4x4:
        return "astc4x4";
    }
    return "auto";
}

bool parse_texture_format(std::string_view text, TextureFormat& format) {
    constexpr std::array<TextureFormat, 5> kFormats = {
        TextureFormat::Auto, TextureFormat::Rgba8, TextureFormat::Bc7, TextureFormat::Bc5,
        TextureFormat::Astc4x4};
    for (const TextureFormat candidate : kFormats) {
        if (texture_format_name(candidate) == text) {
            format = candidate;
            return true;
        }
    }
    return false;
}

std::string_view mesh_up_axis_name(MeshUpAxis axis) {
    return axis == MeshUpAxis::Z ? "z" : "y";
}

bool parse_mesh_up_axis(std::string_view text, MeshUpAxis& axis) {
    if (text == "y" || text == "Y") {
        axis = MeshUpAxis::Y;
        return true;
    }
    if (text == "z" || text == "Z") {
        axis = MeshUpAxis::Z;
        return true;
    }
    return false;
}

std::string_view material_class_name(MaterialClass material_class) {
    switch (material_class) {
    case MaterialClass::Surface:
        return "surface";
    case MaterialClass::Masked:
        return "masked";
    case MaterialClass::Translucent:
        return "translucent";
    case MaterialClass::Unlit:
        return "unlit";
    }
    return "surface";
}

bool parse_material_class(std::string_view text, MaterialClass& material_class) {
    constexpr std::array<MaterialClass, 4> kClasses = {
        MaterialClass::Surface, MaterialClass::Masked, MaterialClass::Translucent,
        MaterialClass::Unlit};
    for (const MaterialClass candidate : kClasses) {
        if (material_class_name(candidate) == text) {
            material_class = candidate;
            return true;
        }
    }
    return false;
}

std::string_view conflict_policy_name(ConflictPolicy policy) {
    switch (policy) {
    case ConflictPolicy::Replace:
        return "replace";
    case ConflictPolicy::KeepBoth:
        return "keep_both";
    case ConflictPolicy::Fail:
        return "fail";
    }
    return "replace";
}

bool parse_conflict_policy(std::string_view text, ConflictPolicy& policy) {
    if (text == "replace") {
        policy = ConflictPolicy::Replace;
        return true;
    }
    if (text == "keep_both" || text == "keep-both") {
        policy = ConflictPolicy::KeepBoth;
        return true;
    }
    if (text == "fail") {
        policy = ConflictPolicy::Fail;
        return true;
    }
    return false;
}

std::string_view cook_state_name(CookState state) {
    switch (state) {
    case CookState::NotCooked:
        return "not_cooked";
    case CookState::Current:
        return "current";
    case CookState::Stale:
        return "stale";
    case CookState::Error:
        return "error";
    }
    return "not_cooked";
}

bool parse_cook_state(std::string_view text, CookState& state) {
    if (text == "not_cooked") {
        state = CookState::NotCooked;
        return true;
    }
    if (text == "current") {
        state = CookState::Current;
        return true;
    }
    if (text == "stale") {
        state = CookState::Stale;
        return true;
    }
    if (text == "error") {
        state = CookState::Error;
        return true;
    }
    return false;
}

std::string canonical_import_options(const ImportOptions& options) {
    std::string out;
    out += std::format("texture.srgb={}\n", options.texture.srgb ? 1 : 0);
    out += std::format("texture.format={}\n", texture_format_name(options.texture.format));
    out += std::format("texture.mips={}\n", options.texture.mips);
    out += std::format("texture.normal_map={}\n", options.texture.normal_map ? 1 : 0);
    out += std::format("texture.alpha_cutoff={:.6f}\n", static_cast<f64>(options.texture.alpha_cutoff));
    out += std::format("mesh.scale={:.6f}\n", static_cast<f64>(options.mesh.scale));
    out += std::format("mesh.up_axis={}\n", mesh_up_axis_name(options.mesh.up_axis));
    out += std::format("mesh.normals={}\n", options.mesh.import_normals ? 1 : 0);
    out += std::format("mesh.tangents={}\n", options.mesh.import_tangents ? 1 : 0);
    out += std::format("mesh.lod_bias={:.6f}\n", static_cast<f64>(options.mesh.lod_bias));
    out += std::format("material.class={}\n", material_class_name(options.material.material_class));
    out += std::format("material.base_color={:.6f},{:.6f},{:.6f},{:.6f}\n",
                       static_cast<f64>(options.material.base_color.x),
                       static_cast<f64>(options.material.base_color.y),
                       static_cast<f64>(options.material.base_color.z),
                       static_cast<f64>(options.material.base_color.w));
    out += std::format("material.metallic={:.6f}\n", static_cast<f64>(options.material.metallic));
    out += std::format("material.roughness={:.6f}\n", static_cast<f64>(options.material.roughness));
    out += std::format("material.emissive={:.6f}\n",
                       static_cast<f64>(options.material.emissive_strength));
    return out;
}

} // namespace whale::editor
