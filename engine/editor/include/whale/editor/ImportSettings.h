#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <string>
#include <string_view>

namespace whale::editor {

// What kind of source file an import plugin accepts. The editor keeps this
// independent of the graphics stack so the pipeline and its tests are headless.
enum class ImportKind : u8 {
    Unknown,
    Texture,
    Mesh,
    Material,
};

enum class TextureFormat : u8 {
    Auto = 0,
    Rgba8 = 1,
    Bc7 = 2,
    Bc5 = 3,
    Astc4x4 = 4,
};

enum class MeshUpAxis : u8 {
    Y = 0,
    Z = 1,
};

// Surface family selected for a material source. The importer records it in the
// options hash, so changing the class forces a reimport just like a texture
// format change does.
enum class MaterialClass : u8 {
    Surface = 0,
    Masked = 1,
    Translucent = 2,
    Unlit = 3,
};

// A conflicting destination is either overwritten, written next to the existing
// file with a -1/-2 suffix, or rejected before anything is staged.
enum class ConflictPolicy : u8 {
    Replace = 0,
    KeepBoth = 1,
    Fail = 2,
};

enum class CookState : u8 {
    NotCooked = 0,
    Current = 1,
    Stale = 2,
    Error = 3,
};

struct TextureImportOptions {
    bool srgb = true;
    TextureFormat format = TextureFormat::Auto;
    u32 mips = 0; // 0 = full chain
    bool normal_map = false;
    f32 alpha_cutoff = 0.5f;

    [[nodiscard]] bool operator==(const TextureImportOptions&) const = default;
};

struct MeshImportOptions {
    f32 scale = 1.0f;
    MeshUpAxis up_axis = MeshUpAxis::Y;
    bool import_normals = true;
    bool import_tangents = true;
    // Multiplier applied to the cooked LOD distances. Positive values bias toward
    // higher detail; negative values cull in earlier.
    f32 lod_bias = 0.0f;

    [[nodiscard]] bool operator==(const MeshImportOptions&) const = default;
};

struct MaterialImportOptions {
    Vec4 base_color{0.82f, 0.84f, 0.88f, 1.0f};
    f32 metallic = 0.0f;
    f32 roughness = 0.45f;
    f32 emissive_strength = 0.0f;
    MaterialClass material_class = MaterialClass::Surface;

    // Vec4 has no equality operator (the math layer stays POD), so compare fields.
    [[nodiscard]] bool operator==(const MaterialImportOptions& other) const {
        return base_color.x == other.base_color.x && base_color.y == other.base_color.y &&
               base_color.z == other.base_color.z && base_color.w == other.base_color.w &&
               metallic == other.metallic && roughness == other.roughness &&
               emissive_strength == other.emissive_strength &&
               material_class == other.material_class;
    }
};

struct ImportOptions {
    TextureImportOptions texture;
    MeshImportOptions mesh;
    MaterialImportOptions material;

    [[nodiscard]] bool operator==(const ImportOptions&) const = default;
};

[[nodiscard]] ImportKind classify_import_kind(std::string_view path);
[[nodiscard]] std::string_view import_kind_name(ImportKind kind);
[[nodiscard]] std::string_view texture_format_name(TextureFormat format);
[[nodiscard]] bool parse_texture_format(std::string_view text, TextureFormat& format);
[[nodiscard]] std::string_view mesh_up_axis_name(MeshUpAxis axis);
[[nodiscard]] bool parse_mesh_up_axis(std::string_view text, MeshUpAxis& axis);
[[nodiscard]] std::string_view material_class_name(MaterialClass material_class);
[[nodiscard]] bool parse_material_class(std::string_view text, MaterialClass& material_class);
[[nodiscard]] std::string_view conflict_policy_name(ConflictPolicy policy);
[[nodiscard]] bool parse_conflict_policy(std::string_view text, ConflictPolicy& policy);
[[nodiscard]] std::string_view cook_state_name(CookState state);
[[nodiscard]] bool parse_cook_state(std::string_view text, CookState& state);

// Deterministic serialization used for the options hash. The format is stable
// across runs and platforms (fixed per-option order and fixed float precision).
[[nodiscard]] std::string canonical_import_options(const ImportOptions& options);

} // namespace whale::editor
