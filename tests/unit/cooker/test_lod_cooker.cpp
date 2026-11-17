#include "whale/asset/CookedMesh.h"
#include "whale/asset/Lod.h"
#include "whale/asset/Manifest.h"
#include "whale/cooker/Cooker.h"
#include "whale/cooker/LodCook.h"
#include "whale/math/Mat4.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace whale;

struct TemporaryDirectory {
    std::filesystem::path path;
    explicit TemporaryDirectory(const char* label) {
        static u32 counter = 0;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("whale_r6_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
        std::error_code code;
        std::filesystem::remove_all(path, code);
        std::filesystem::create_directories(path, code);
    }
    ~TemporaryDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path, code);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

// Flat grid in the XZ plane. Open borders make it easy to prove that LOD
// generation never moves or removes a boundary vertex.
asset::CookedMesh make_grid(u32 columns, u32 rows, u32 material = 0) {
    asset::CookedMesh mesh;
    mesh.vertices.reserve((columns + 1) * (rows + 1));
    for (u32 z = 0; z <= rows; ++z) {
        for (u32 x = 0; x <= columns; ++x) {
            asset::MeshVertex vertex;
            vertex.position = {static_cast<f32>(x), 0.0f, static_cast<f32>(z)};
            vertex.normal = {0.0f, 1.0f, 0.0f};
            vertex.uv = {static_cast<f32>(x) / static_cast<f32>(columns),
                         static_cast<f32>(z) / static_cast<f32>(rows)};
            mesh.vertices.push_back(vertex);
        }
    }
    for (u32 z = 0; z < rows; ++z) {
        for (u32 x = 0; x < columns; ++x) {
            const u32 a = z * (columns + 1) + x;
            const u32 b = a + 1;
            const u32 c = a + columns + 1;
            const u32 d = c + 1;
            mesh.indices.insert(mesh.indices.end(), {a, c, b, b, c, d});
        }
    }
    mesh.submeshes.push_back(
        asset::CookedSubmesh{0, static_cast<u32>(mesh.indices.size()), material, 0});
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {static_cast<f32>(columns), 0.0f, static_cast<f32>(rows)};
    return mesh;
}

struct PositionKey {
    u32 x = 0;
    u32 y = 0;
    u32 z = 0;
    auto operator<=>(const PositionKey&) const = default;
};

PositionKey position_key(const Vec3& value) {
    PositionKey key;
    std::memcpy(&key.x, &value.x, sizeof(u32));
    std::memcpy(&key.y, &value.y, sizeof(u32));
    std::memcpy(&key.z, &value.z, sizeof(u32));
    return key;
}

using EdgeKey = std::pair<PositionKey, PositionKey>;

EdgeKey edge_key(const Vec3& a, const Vec3& b) {
    const PositionKey first = position_key(a);
    const PositionKey second = position_key(b);
    return first < second ? EdgeKey{first, second} : EdgeKey{second, first};
}

// Position-keyed boundary edges: edges used by exactly one triangle. Seam-free
// LODs must keep the same boundary edge set.
std::set<EdgeKey> boundary_edges(const asset::CookedMesh& mesh, u32 lod_index) {
    const asset::CookedMeshLod& lod = mesh.lods.at(lod_index);
    std::map<EdgeKey, u32> counts;
    CHECK(lod.first_index + lod.index_count <= mesh.indices.size());
    for (u32 offset = 0; offset + 2 < lod.index_count; offset += 3) {
        const u32 i0 = mesh.indices[lod.first_index + offset];
        const u32 i1 = mesh.indices[lod.first_index + offset + 1];
        const u32 i2 = mesh.indices[lod.first_index + offset + 2];
        CHECK(i0 < mesh.vertices.size());
        CHECK(i1 < mesh.vertices.size());
        CHECK(i2 < mesh.vertices.size());
        if (i0 >= mesh.vertices.size() || i1 >= mesh.vertices.size() || i2 >= mesh.vertices.size()) {
            continue;
        }
        const Vec3& a = mesh.vertices[i0].position;
        const Vec3& b = mesh.vertices[i1].position;
        const Vec3& c = mesh.vertices[i2].position;
        ++counts[edge_key(a, b)];
        ++counts[edge_key(b, c)];
        ++counts[edge_key(c, a)];
    }
    std::set<EdgeKey> boundary;
    for (const auto& [edge, count] : counts) {
        if (count == 1) {
            boundary.insert(edge);
        }
    }
    return boundary;
}

std::vector<u8> read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
    }
    return bytes;
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

} // namespace

TEST_CASE(lod_options_are_validated) {
    std::string error;
    cooker::LodChainOptions options;
    CHECK(cooker::validate_lod_options(options, &error));

    options.levels = 0;
    CHECK(!cooker::validate_lod_options(options, &error));
    options = cooker::LodChainOptions{};
    options.levels = asset::kCookedMeshMaxLods + 1;
    CHECK(!cooker::validate_lod_options(options, &error));
    options = cooker::LodChainOptions{};
    options.reduction = 1;
    CHECK(!cooker::validate_lod_options(options, &error));
    options = cooker::LodChainOptions{};
    options.target_error = 2.0f;
    CHECK(!cooker::validate_lod_options(options, &error));
    options = cooker::LodChainOptions{};
    options.min_screen_size = 1.0f;
    CHECK(!cooker::validate_lod_options(options, &error));
}

TEST_CASE(lod_chain_is_deterministic_and_monotonic) {
    cooker::LodChainOptions options;
    options.levels = 3;
    options.reduction = 2;
    options.min_triangles = 8;
    options.target_error = 0.01f;

    asset::CookedMesh first = make_grid(12, 12);
    asset::CookedMesh second = first;
    std::string error;
    REQUIRE(cooker::build_lod_chain(first, options, &error));
    REQUIRE(cooker::build_lod_chain(second, options, &error));

    REQUIRE(first.lods.size() == 3);
    CHECK(first.lods[0].vertex_count == 169);
    CHECK(first.lods[0].index_count == 288 * 3);
    CHECK(first.lods[0].screen_size == 1.0f);
    CHECK(first.lods[1].screen_size == 0.5f);
    CHECK(first.lods[2].screen_size == 0.25f);
    CHECK(first.lods[1].index_count < first.lods[0].index_count);
    CHECK(first.lods[2].index_count < first.lods[1].index_count);
    CHECK(first.lods[2].geometric_error >= first.lods[1].geometric_error);

    CHECK(first.bounds_min.x == 0.0f);
    CHECK(first.bounds_max.x == 12.0f);
    CHECK(first.bounds_max.z == 12.0f);
    CHECK(first.lods.back().first_index + first.lods.back().index_count == first.indices.size());
    CHECK(first.lods.back().first_vertex + first.lods.back().vertex_count == first.vertices.size());

    for (u32 level = 0; level < first.lods.size(); ++level) {
        const asset::CookedMeshLod& lod = first.lods[level];
        REQUIRE(lod.index_count % 3 == 0);
        for (u32 offset = 0; offset < lod.index_count; ++offset) {
            const u32 index = first.indices[lod.first_index + offset];
            REQUIRE(index >= lod.first_vertex);
            REQUIRE(index < lod.first_vertex + lod.vertex_count);
        }
    }

    // Byte-identical output and an exact parse/encode round trip.
    CHECK(asset::encode_cooked_mesh(first) == asset::encode_cooked_mesh(second));
    asset::CookedMesh parsed;
    REQUIRE(asset::parse_cooked_mesh(asset::encode_cooked_mesh(first), parsed, &error));
    CHECK(asset::encode_cooked_mesh(parsed) == asset::encode_cooked_mesh(first));
    CHECK(asset::select_lod_level(parsed, 0.9f) == 0);
    CHECK(asset::select_lod_level(parsed, 0.4f) == 1);
    CHECK(asset::select_lod_level(parsed, 0.2f) == 2);
}

TEST_CASE(lod_chain_keeps_open_borders_seam_free) {
    cooker::LodChainOptions options;
    options.levels = 3;
    options.reduction = 2;
    options.min_triangles = 4;

    asset::CookedMesh mesh = make_grid(8, 8);

    std::string error;
    REQUIRE(cooker::build_lod_chain(mesh, options, &error));
    const std::set<EdgeKey> original = boundary_edges(mesh, 0);
    REQUIRE(!original.empty());
    REQUIRE(mesh.lods.size() >= 2);
    for (u32 level = 1; level < mesh.lods.size(); ++level) {
        CHECK(boundary_edges(mesh, level) == original);
    }
}

TEST_CASE(lod_chain_preserves_material_sections) {
    // Two adjacent grids become two submeshes in one mesh.
    asset::CookedMesh mesh;
    const asset::CookedMesh left = make_grid(4, 4, 0);
    const asset::CookedMesh right = make_grid(4, 4, 1);

    mesh.vertices = left.vertices;
    const u32 right_vertex_base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.insert(mesh.vertices.end(), right.vertices.begin(), right.vertices.end());
    mesh.indices = left.indices;
    const u32 right_index_base = static_cast<u32>(mesh.indices.size());
    for (const u32 index : right.indices) {
        mesh.indices.push_back(index + right_vertex_base);
    }
    mesh.submeshes.push_back(asset::CookedSubmesh{0, static_cast<u32>(left.indices.size()), 0, 0});
    mesh.submeshes.push_back(
        asset::CookedSubmesh{right_index_base, static_cast<u32>(right.indices.size()), 1, 0});
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {4.0f, 0.0f, 4.0f};

    cooker::LodChainOptions options;
    options.levels = 3;
    options.reduction = 2;
    options.min_triangles = 4;
    std::string error;
    REQUIRE(cooker::build_lod_chain(mesh, options, &error));
    REQUIRE(mesh.lods.size() >= 2);

    for (u32 level = 0; level < mesh.lods.size(); ++level) {
        const asset::CookedMeshLod& lod = mesh.lods[level];
        REQUIRE(lod.submesh_count == 2);
        CHECK(mesh.submeshes[lod.first_submesh].material_index == 0);
        CHECK(mesh.submeshes[lod.first_submesh + 1].material_index == 1);
        CHECK(mesh.submeshes[lod.first_submesh].first_index == lod.first_index);
        CHECK(mesh.submeshes[lod.first_submesh].index_count +
                  mesh.submeshes[lod.first_submesh + 1].index_count ==
              lod.index_count);
    }
}

TEST_CASE(hlod_proxy_merge_is_lossless_and_deterministic) {
    const asset::CookedMesh a = make_grid(4, 4, 0);
    const asset::CookedMesh b = make_grid(4, 4, 1);

    cooker::HlodSource first;
    first.mesh = &a;
    first.transform = Mat4::translation({10.0f, 0.0f, 0.0f});
    cooker::HlodSource second;
    second.mesh = &b;

    std::vector<cooker::HlodSource> sources{first, second};
    cooker::HlodMergeOptions options;
    options.build_lods = true;
    options.lods.levels = 3;
    options.lods.min_triangles = 4;

    asset::CookedMesh proxy;
    std::string error;
    REQUIRE(cooker::merge_hlod_proxy(sources, options, proxy, &error));
    CHECK(proxy.is_hlod_proxy());
    // LOD0 is the merged base; the chain appends coarser levels after it.
    CHECK(proxy.lods[0].vertex_count == a.vertices.size() + b.vertices.size());
    CHECK(proxy.lods[0].index_count == a.indices.size() + b.indices.size());
    CHECK(proxy.lods[0].submesh_count == 2);
    CHECK(proxy.submeshes[0].material_index == 0);
    // The second source owns material 1, so the proxy shifts it past the first
    // source's material block (0..0).
    CHECK(proxy.submeshes[1].material_index == 2);
    CHECK(proxy.bounds_min.x == 0.0f);
    CHECK(proxy.bounds_max.x == 14.0f);
    CHECK(proxy.lods.size() >= 2);
    CHECK(proxy.vertices[0].position.x == 10.0f);

    asset::CookedMesh again;
    REQUIRE(cooker::merge_hlod_proxy(sources, options, again, &error));
    CHECK(asset::encode_cooked_mesh(proxy) == asset::encode_cooked_mesh(again));

    // Without a chain, the proxy still carries a valid single LOD0 record.
    options.build_lods = false;
    asset::CookedMesh flat;
    REQUIRE(cooker::merge_hlod_proxy(sources, options, flat, &error));
    CHECK(flat.lods.size() == 1);
    CHECK(flat.lods[0].index_count == flat.indices.size());
}

TEST_CASE(hlod_proxy_merge_rejects_bad_sources) {
    asset::CookedMesh mesh = make_grid(2, 2);
    cooker::HlodMergeOptions options;
    asset::CookedMesh proxy;
    std::string error;

    std::vector<cooker::HlodSource> empty;
    CHECK(!cooker::merge_hlod_proxy(empty, options, proxy, &error));

    cooker::HlodSource missing;
    std::vector<cooker::HlodSource> null_source{missing};
    CHECK(!cooker::merge_hlod_proxy(null_source, options, proxy, &error));

    cooker::HlodSource bad_lod;
    bad_lod.mesh = &mesh;
    bad_lod.lod = 4;
    std::vector<cooker::HlodSource> out_of_range{bad_lod};
    CHECK(!cooker::merge_hlod_proxy(out_of_range, options, proxy, &error));
}

TEST_CASE(courtyard_lod_chain_reduces_cost_deterministically) {
    const std::filesystem::path demo(test::absolute_path(WHALE_TEST_DEMO_ASSET_DIR));
    cooker::MeshCookOptions options;
    options.lods.levels = 3;
    options.lods.reduction = 2;
    options.lods.target_error = 0.02f;

    asset::CookedMesh first;
    asset::CookedMesh second;
    std::vector<cooker::SourceFile> dependencies;
    std::string error;
    REQUIRE(cooker::cook_gltf_mesh(demo / "courtyard.gltf", demo, options, first, dependencies, &error));
    REQUIRE(cooker::cook_gltf_mesh(demo / "courtyard.gltf", demo, options, second, dependencies, &error));

    REQUIRE(!first.lods.empty());
    REQUIRE(first.lods[0].index_count == 1308 * 3);
    // Meshlets describe LOD0 only, even after the chain appended geometry.
    REQUIRE(first.has_meshlets());
    for (const u32 vertex : first.meshlet_vertices) {
        CHECK(vertex < first.lods[0].vertex_count);
    }
    CHECK(asset::encode_cooked_mesh(first) == asset::encode_cooked_mesh(second));

    // The courtyard is built from disconnected quads: every vertex is on an open border, so the
    // border-locked simplifier cannot collapse anything without breaking the silhouette. The chain
    // is therefore allowed to stop at LOD0, but if it produces levels they must reduce the index
    // count and keep the boundary edge set identical (the seam-free contract).
    const std::set<EdgeKey> original = boundary_edges(first, 0);
    REQUIRE(!original.empty());
    for (u32 level = 1; level < first.lods.size(); ++level) {
        CHECK(first.lods[level].index_count < first.lods[level - 1].index_count);
        if (level == 1) {
            CHECK(first.lods[level].index_count <= (first.lods[0].index_count * 4) / 5);
        }
        CHECK(boundary_edges(first, level) == original);
    }
    if (first.lods.size() > 1) {
        CHECK(first.lods.back().index_count <= (first.lods[0].index_count * 3) / 5);
    }
}

TEST_CASE(cooker_builds_hlod_proxy_assets) {
    TemporaryDirectory temp("hlod_manifest");
    std::filesystem::copy_file(test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / "cube.gltf",
                               temp.path / "cube.gltf");
    std::filesystem::copy_file(test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / "cube.bin",
                               temp.path / "cube.bin");
    std::filesystem::copy_file(test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / "checker.png",
                               temp.path / "checker.png");
    std::filesystem::copy_file(test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / "cube.gltf",
                               temp.path / "cube_b.gltf");
    write_text(temp.path / "manifest.json",
               R"({
  "package": "r6-hlod",
  "assets": [
    { "name": "a", "type": "mesh", "source": "cube.gltf", "lods": 2 },
    { "name": "b", "type": "mesh", "source": "cube_b.gltf" },
    { "name": "proxy", "type": "hlod", "sources": ["a", "b"], "lod": 0 }
  ]
})");

    cooker::CookOptions options;
    options.manifest = temp.path / "manifest.json";
    options.output = temp.path / "cooked";
    const cooker::CookResult result = cooker::cook(options);
    REQUIRE(result.ok);
    REQUIRE(result.order.size() == 3);
    CHECK(result.order[0] == "a");
    CHECK(result.order[1] == "b");
    CHECK(result.order[2] == "proxy");

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(options.output / "manifest.whalebin", manifest, &error));
    REQUIRE(manifest.assets.size() == 3);
    const asset::ManifestAsset& proxy_asset = manifest.assets[2];
    CHECK(proxy_asset.importer == "hlod");
    CHECK((proxy_asset.flags & asset::kManifestAssetFlagHlod) != 0);
    REQUIRE(proxy_asset.dependencies.size() == 2);

    asset::CookedMesh a;
    asset::CookedMesh b;
    asset::CookedMesh proxy;
    REQUIRE(asset::load_cooked_mesh(options.output / "meshes" / "a.kmesh", a, &error));
    REQUIRE(asset::load_cooked_mesh(options.output / "meshes" / "b.kmesh", b, &error));
    REQUIRE(asset::load_cooked_mesh(options.output / "meshes" / "proxy.kmesh", proxy, &error));
    CHECK(proxy.is_hlod_proxy());
    const asset::CookedMeshLod& a_lod0 = a.lods.front();
    const asset::CookedMeshLod& b_lod0 = b.lods.front();
    REQUIRE(!proxy.lods.empty());
    CHECK(proxy.lods.front().vertex_count == a_lod0.vertex_count + b_lod0.vertex_count);
    CHECK(proxy.lods.front().index_count == a_lod0.index_count + b_lod0.index_count);
    CHECK(proxy.lods.front().submesh_count == a_lod0.submesh_count + b_lod0.submesh_count);

    // A second run is fully cache-skipped and byte-identical.
    const cooker::CookResult second = cooker::cook(options);
    REQUIRE(second.ok);
    CHECK(second.skipped_assets == 3);
    CHECK(second.cooked_assets == 0);
    CHECK(second.output_hash == result.output_hash);
    CHECK(read_bytes(options.output / "meshes" / "proxy.kmesh").size() > 160);
}
