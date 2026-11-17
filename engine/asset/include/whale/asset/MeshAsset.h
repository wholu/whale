#pragma once

// Mesh and material assets (architecture step 4b).
//
// Both are *descriptions*, not GPU objects: a mesh asset knows how many vertices and indices it has, how its
// index range is split into submeshes and what space it occupies; a material asset knows the surface
// parameters a shader needs. Uploading either is the renderer's job, so a cooked scene can be validated,
// filtered by bounds and culled on the CPU without a device — and the sample's draw list can be described
// without naming a renderer type.

#include "Asset.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"

#include <span>
#include <vector>

namespace whale::asset {

// One drawable range inside a mesh. `material_index` indexes the mesh's own material list, not an asset id,
// because the list order is what cooked geometry was sorted by.
struct SubmeshAsset {
    u32 first_index = 0;
    u32 index_count = 0;
    u32 material_index = 0;

    [[nodiscard]] bool empty() const { return index_count == 0; }
};

struct MeshAsset : Asset {
    MeshAsset(AssetId id, std::string_view type) : Asset(id), type_(type) {}

    [[nodiscard]] std::string_view type_name() const override { return type_; }

    u32 vertex_count = 0;
    u32 index_count = 0;
    // Local-space extent, already padded by skinning if the mesh is deforming.
    AABB bounds{};
    std::vector<SubmeshAsset> submeshes;
    // True when the vertex stream carries skin weights, so a culler knows the bounds can move.
    bool skinned = false;

    // Sums the submesh ranges and sizes them by `bytes_per_index`/`bytes_per_vertex`, which is what a
    // budget query wants and what `Asset::mark_loaded()` should record after upload.
    [[nodiscard]] u64 measured_bytes(u32 bytes_per_vertex, u32 bytes_per_index) const;

    // Returns false and leaves the mesh untouched when the submesh ranges do not fit `index_count`.
    bool validate(std::string_view* error);
    [[nodiscard]] bool valid() const;

private:
    std::string_view type_;
};

// A surface description. Deliberately flat: a shader permutation reads it, so nothing here needs a virtual
// call, and a cook can diff two materials field by field.
struct MaterialAsset : Asset {
    MaterialAsset(AssetId id, std::string_view type) : Asset(id), type_(type) {}

    [[nodiscard]] std::string_view type_name() const override { return type_; }

    Vec3 base_color{1.0f, 1.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    // x = roughness, y = metallic, z = normal strength, w = ambient occlusion.
    Vec4 params{0.5f, 0.0f, 1.0f, 1.0f};
    // Applied in the vertex stage; identity by default so an untouched material costs nothing.
    Vec4 uv_scale_offset{1.0f, 1.0f, 0.0f, 0.0f};
    // Texture slots resolved into the bindless heap by whoever uploads. Zero means "none".
    u32 base_color_texture = 0;
    u32 normal_texture = 0;
    u32 metallic_roughness_texture = 0;
    u32 emissive_texture = 0;
    // Surface flags: bit 0 alpha mask, bit 1 double sided, bit 2 emissive ramp, bit 3 unlit.
    u32 flags = 0;

    [[nodiscard]] bool alpha_mask() const { return (flags & 1u) != 0u; }
    [[nodiscard]] bool double_sided() const { return (flags & 2u) != 0u; }
    [[nodiscard]] bool unlit() const { return (flags & 8u) != 0u; }
    [[nodiscard]] bool has_any_texture() const {
        return (base_color_texture | normal_texture | metallic_roughness_texture | emissive_texture) != 0u;
    }

private:
    std::string_view type_;
};

} // namespace whale::asset
