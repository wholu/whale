#include "whale/asset/CookedMesh.h"
#include "whale/asset/Manifest.h"
#include "test_framework.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace whale;

asset::ManifestAsset make_asset(const char* name, asset::ProductKind kind, u32 sub) {
    asset::ManifestAsset asset;
    asset.id = asset::make_asset_id(name);
    asset.name = name;
    asset.source = std::string("meshes/") + name + ".gltf";
    asset.source_size = 128;
    asset.source_hash = asset::hash128(asset.source);
    asset.importer = "gltf";
    asset.importer_version = 1;

    asset::ProductInfo product;
    product.kind = kind;
    product.sub = sub;
    product.size = 256;
    product.hash = asset::hash128(asset.name + ".product");
    product.path = std::string("meshes/") + name + ".kmesh";
    asset.products.push_back(product);

    asset::SourceDependency source_dependency;
    source_dependency.path = std::string("meshes/") + name + ".bin";
    source_dependency.size = 32;
    source_dependency.hash = asset::hash128(source_dependency.path);
    asset.source_dependencies.push_back(source_dependency);
    return asset;
}

} // namespace

TEST_CASE(cooked_manifest_round_trips) {
    asset::CookedManifest manifest;
    manifest.package = "unit";
    manifest.platform = "windows";
    manifest.profile = "shipping";
    manifest.cooker = "whale_cook test";
    manifest.assets.push_back(make_asset("first", asset::ProductKind::Mesh, 0));
    manifest.assets.push_back(make_asset("second", asset::ProductKind::Texture, 2));
    manifest.assets[1].dependencies.push_back(
        asset::AssetDependency{manifest.assets[0].id, asset::ProductKind::Mesh, 0});

    std::string error;
    const std::vector<u8> bytes = asset::encode_manifest(manifest, &error);
    REQUIRE(!bytes.empty());

    asset::CookedManifest parsed;
    REQUIRE(asset::parse_manifest(bytes, parsed, &error));
    CHECK(parsed.package == manifest.package);
    CHECK(parsed.platform == manifest.platform);
    CHECK(parsed.profile == manifest.profile);
    CHECK(parsed.cooker == manifest.cooker);
    REQUIRE(parsed.assets.size() == 2);
    CHECK(parsed.assets[0].id == manifest.assets[0].id);
    CHECK(parsed.assets[1].products[0].kind == asset::ProductKind::Texture);
    CHECK(parsed.assets[1].products[0].sub == 2);
    REQUIRE(parsed.assets[1].dependencies.size() == 1);
    CHECK(parsed.assets[1].dependencies[0].id == manifest.assets[0].id);
    CHECK(parsed.assets[1].source_dependencies[0].path == "meshes/second.bin");

    std::vector<u8> corrupt = bytes;
    std::fill(corrupt.begin() + 20, corrupt.end(), 0);
    CHECK(!asset::parse_manifest(corrupt, parsed, &error));

    corrupt = bytes;
    corrupt[8] = 2; // manifest major
    CHECK(!asset::parse_manifest(corrupt, parsed, &error));

    corrupt = bytes;
    corrupt.pop_back();
    CHECK(!asset::parse_manifest(corrupt, parsed, &error));
}

TEST_CASE(cooked_manifest_rejects_duplicate_ids) {
    asset::CookedManifest manifest;
    manifest.package = "duplicate";
    manifest.assets.push_back(make_asset("same", asset::ProductKind::Mesh, 0));
    manifest.assets.push_back(make_asset("other", asset::ProductKind::Mesh, 0));
    manifest.assets[1].id = manifest.assets[0].id;

    const std::vector<u8> bytes = asset::encode_manifest_unchecked(manifest, nullptr);
    REQUIRE(!bytes.empty());
    asset::CookedManifest parsed;
    std::string error;
    CHECK(!asset::parse_manifest(bytes, parsed, &error));
    CHECK(error.find("duplicate") != std::string::npos);
}

TEST_CASE(cooked_mesh_without_meshlets_round_trips) {
    asset::CookedMesh mesh;
    mesh.vertices.resize(3);
    mesh.vertices[0].position = {0.0f, 0.0f, 0.0f};
    mesh.vertices[1].position = {1.0f, 0.0f, 0.0f};
    mesh.vertices[2].position = {0.0f, 1.0f, 0.0f};
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.normal = {0.0f, 0.0f, 1.0f};
        vertex.uv = {0.0f, 0.0f};
    }
    mesh.indices = {0, 1, 2};
    mesh.submeshes.push_back(asset::CookedSubmesh{0, 3, 0, 0});
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};

    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    REQUIRE(bytes.size() > asset::kCookedMeshHeaderSize);

    asset::CookedMesh parsed;
    std::string error;
    REQUIRE(asset::parse_cooked_mesh(bytes, parsed, &error));
    CHECK(parsed.vertices.size() == 3);
    CHECK(parsed.indices.size() == 3);
    CHECK(parsed.submeshes.size() == 1);
    CHECK(!parsed.has_meshlets());
    CHECK(parsed.bounds_max.x == 1.0f);
    CHECK(asset::encode_cooked_mesh(parsed) == bytes);

    // A structurally valid file whose declared bounds disagree with its
    // vertices is rejected by the bounds validator, not only by the hash.
    asset::CookedMesh inconsistent = parsed;
    inconsistent.bounds_max.x = 2.0f;
    const std::vector<u8> bad_bounds = asset::encode_cooked_mesh(inconsistent);
    CHECK(!asset::parse_cooked_mesh(bad_bounds, parsed, &error));
}
