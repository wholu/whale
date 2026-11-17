#include "whale/asset/MeshAsset.h"

#include "test_framework.h"

using namespace whale;
using namespace whale::asset;

namespace {

AABB unit_bounds() {
    AABB box;
    box.min = Vec3{-1.0f, -1.0f, -1.0f};
    box.max = Vec3{1.0f, 1.0f, 1.0f};
    return box;
}

// Assets are not copyable (identity and state belong to one object), so the helper fills in place.
void fill_mesh(MeshAsset& mesh) {
    mesh.vertex_count = 100u;
    mesh.index_count = 300u;
    mesh.bounds = unit_bounds();
}

} // namespace

TEST_CASE(mesh_asset_measures_and_reports_kind) {
    MeshAsset mesh{AssetId{9u, 9u}, "mesh"};
    fill_mesh(mesh);
    mesh.mark_loaded(mesh.measured_bytes(32u, 4u));
    REQUIRE(mesh.type_name() == "mesh");
    REQUIRE(mesh.usable());
    // 100 * 32 + 300 * 4
    REQUIRE(mesh.byte_size() == 4400u);
}

TEST_CASE(mesh_asset_accepts_ranges_that_fit) {
    MeshAsset mesh{AssetId{9u, 9u}, "mesh"};
    fill_mesh(mesh);
    mesh.submeshes.push_back(SubmeshAsset{0u, 150u, 0u});
    mesh.submeshes.push_back(SubmeshAsset{150u, 150u, 1u});
    std::string_view error;
    REQUIRE(mesh.validate(&error));
    REQUIRE(error.empty());
    REQUIRE(mesh.valid());
}

TEST_CASE(mesh_asset_rejects_range_past_index_buffer) {
    MeshAsset mesh{AssetId{9u, 9u}, "mesh"};
    fill_mesh(mesh);
    // Starts at the very end and claims one triangle: the far edge overflows `index_count`.
    mesh.submeshes.push_back(SubmeshAsset{300u, 3u, 0u});
    std::string_view error;
    REQUIRE(!mesh.validate(&error));
    REQUIRE(error == "submesh range runs past the index buffer");
}

TEST_CASE(mesh_asset_rejects_non_triangle_index_count) {
    MeshAsset mesh{AssetId{9u, 9u}, "mesh"};
    fill_mesh(mesh);
    mesh.submeshes.push_back(SubmeshAsset{0u, 4u, 0u});
    std::string_view error;
    REQUIRE(!mesh.validate(&error));
    REQUIRE(error == "submesh index count is not a triangle list");
}

TEST_CASE(mesh_asset_rejects_empty_geometry_and_bounds) {
    MeshAsset empty{AssetId{1u, 1u}, "mesh"};
    std::string_view error;
    REQUIRE(!empty.validate(&error));
    REQUIRE(error == "mesh has no geometry");
    REQUIRE(!empty.valid());

    MeshAsset no_bounds{AssetId{4u, 4u}, "mesh"};
    fill_mesh(no_bounds);
    no_bounds.bounds = AABB{};
    REQUIRE(!no_bounds.valid());
    REQUIRE(!no_bounds.validate(&error));
    REQUIRE(error == "mesh bounds are empty");
}

TEST_CASE(material_asset_is_a_flat_description) {
    MaterialAsset material{AssetId{2u, 3u}, "material"};
    REQUIRE(material.type_name() == "material");
    REQUIRE(!material.alpha_mask());
    REQUIRE(!material.double_sided());
    REQUIRE(!material.unlit());
    REQUIRE(!material.has_any_texture());
    // Defaults are a lit, opaque, textureless surface.
    REQUIRE(material.params.x == 0.5f);
    REQUIRE(material.uv_scale_offset.x == 1.0f);
    REQUIRE(material.uv_scale_offset.y == 1.0f);

    material.flags = 1u | 2u;
    material.base_color_texture = 7u;
    REQUIRE(material.alpha_mask());
    REQUIRE(material.double_sided());
    REQUIRE(material.has_any_texture());
    REQUIRE(!material.unlit());
}
