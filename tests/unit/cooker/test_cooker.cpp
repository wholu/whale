#include "whale/asset/AssetId.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/Hash.h"
#include "whale/asset/Manifest.h"
#include "whale/cooker/Cooker.h"
#include "test_framework.h"
#include "test_paths.h"

#include <chrono>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace whale;

std::filesystem::path unique_directory(const char* label) {
    static u32 counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("whale_m16_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
    std::error_code code;
    std::filesystem::remove_all(directory, code);
    std::filesystem::create_directories(directory, code);
    return directory;
}

struct TemporaryDirectory {
    std::filesystem::path path;
    explicit TemporaryDirectory(const char* label) : path(unique_directory(label)) {}
    ~TemporaryDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path, code);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

std::filesystem::path data_directory() {
    return test::absolute_path(WHALE_TEST_COOK_DATA_DIR);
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

cooker::CookOptions options_for(const std::filesystem::path& manifest, const std::filesystem::path& output) {
    cooker::CookOptions options;
    options.manifest = manifest;
    options.output = output;
    return options;
}

void write_bytes(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
}

void write_text(const std::filesystem::path& path, std::string_view text) {
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void write_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    if (offset + 4 > bytes.size()) {
        return;
    }
    for (u32 index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

} // namespace

TEST_CASE(cooker_cooks_cube_and_manifest_round_trips) {
    TemporaryDirectory output("cook_cube");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "manifest.json", output.path));

    REQUIRE(result.ok);
    CHECK(result.cooked_assets == 1);
    CHECK(result.skipped_assets == 0);
    REQUIRE(result.order.size() == 1);
    CHECK(result.order[0] == "cube");
    CHECK(std::filesystem::exists(output.path / "manifest.whalebin"));
    CHECK(std::filesystem::exists(output.path / "meshes" / "cube.kmesh"));

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(output.path / "manifest.whalebin", manifest, &error));
    CHECK(manifest.package == "m16-test");
    CHECK(manifest.platform == "windows");
    CHECK(manifest.profile == "test");
    REQUIRE(manifest.assets.size() == 1);
    const asset::ManifestAsset& cooked = manifest.assets.front();
    CHECK(cooked.id == asset::make_asset_id("cube"));
    CHECK(cooked.name == "cube");
    CHECK(cooked.source == "cube.gltf");
    CHECK(cooked.importer == "gltf");
    CHECK(cooked.source_hash.hi != 0 || cooked.source_hash.lo != 0);
    CHECK(cooked.source_dependencies.size() == 2);
    REQUIRE(cooked.products.size() == 2);
    CHECK(cooked.products[0].kind == asset::ProductKind::Mesh);
    CHECK(cooked.products[0].sub == 0);
    CHECK(cooked.products[0].path == "meshes/cube.kmesh");
    CHECK(cooked.products[0].size == std::filesystem::file_size(output.path / cooked.products[0].path));
    CHECK(cooked.products[1].kind == asset::ProductKind::GlintCards);
    CHECK(cooked.products[1].path == "glint/cube.kcards");
    CHECK(cooked.products[1].size == std::filesystem::file_size(output.path / cooked.products[1].path));

    CHECK(asset::find_asset(manifest, cooked.id) == &cooked);
    CHECK(asset::find_product(cooked, asset::ProductKind::Mesh, 0) == &cooked.products[0]);
    CHECK(asset::find_product(cooked, asset::ProductKind::Mesh, 1) == nullptr);

    asset::GlintCardSet cards;
    REQUIRE(asset::load_glint_cards(output.path / cooked.products[1].path, cards, &error));
    REQUIRE(cards.cards.size() == 6);
    CHECK(cards.cards.front().page_size == asset::kGlintCardsPageSize);

    asset::CookedMesh mesh;
    REQUIRE(asset::load_cooked_mesh(output.path / cooked.products[0].path, mesh, &error));
    CHECK(mesh.version_major == asset::kCookedMeshMajor);
    // v2 appends a decimated LOD chain after LOD0; the base level still holds
    // exactly the source cube geometry.
    REQUIRE(!mesh.lods.empty());
    CHECK(mesh.lods.front().vertex_count == 24);
    CHECK(mesh.lods.front().index_count == 36);
    REQUIRE(mesh.submeshes.size() >= 1);
    CHECK(mesh.submeshes[0].first_index == 0);
    CHECK(mesh.submeshes[0].index_count == 36);
    CHECK(mesh.submeshes[0].material_index == 0);
    CHECK(mesh.bounds_min.x <= mesh.bounds_max.x);
    CHECK(mesh.has_meshlets());
    CHECK(mesh.lods.front().first_index == 0);
    CHECK(mesh.lods.front().first_vertex == 0);

    // Re-encoding a loaded product must reproduce the exact canonical bytes.
    const std::vector<u8> bytes = read_bytes(output.path / cooked.products[0].path);
    CHECK(asset::encode_cooked_mesh(mesh) == bytes);
}

TEST_CASE(cooker_is_deterministic_across_output_directories) {
    TemporaryDirectory first("deterministic_a");
    TemporaryDirectory second("deterministic_b");

    cooker::CookOptions first_options = options_for(data_directory() / "manifest.json", first.path);
    first_options.force = true;
    cooker::CookOptions second_options = options_for(data_directory() / "manifest.json", second.path);
    second_options.force = true;

    const cooker::CookResult a = cooker::cook(first_options);
    const cooker::CookResult b = cooker::cook(second_options);
    REQUIRE(a.ok);
    REQUIRE(b.ok);
    CHECK(a.manifest_hash == b.manifest_hash);
    CHECK(a.output_hash == b.output_hash);

    CHECK(read_bytes(first.path / "manifest.whalebin") == read_bytes(second.path / "manifest.whalebin"));
    CHECK(read_bytes(first.path / "meshes" / "cube.kmesh") ==
          read_bytes(second.path / "meshes" / "cube.kmesh"));
}

TEST_CASE(cooker_incremental_skip_and_force) {
    TemporaryDirectory output("incremental");
    cooker::CookOptions options = options_for(data_directory() / "manifest.json", output.path);

    const cooker::CookResult first = cooker::cook(options);
    REQUIRE(first.ok);
    CHECK(first.cooked_assets == 1);
    CHECK(first.skipped_assets == 0);

    const cooker::CookResult second = cooker::cook(options);
    REQUIRE(second.ok);
    CHECK(second.cooked_assets == 0);
    CHECK(second.skipped_assets == 1);
    CHECK(second.output_hash == first.output_hash);
    CHECK(second.manifest_hash == first.manifest_hash);

    options.force = true;
    const cooker::CookResult third = cooker::cook(options);
    REQUIRE(third.ok);
    CHECK(third.cooked_assets == 1);
    CHECK(third.skipped_assets == 0);
    CHECK(third.output_hash == first.output_hash);
}

TEST_CASE(cooker_prunes_products_after_an_asset_is_removed) {
    TemporaryDirectory source("recook_source");
    const std::filesystem::path data = data_directory();
    for (const char* file : {"cube.gltf", "cube.bin", "checker.png"}) {
        std::error_code code;
        std::filesystem::copy_file(data / file, source.path / file,
                                   std::filesystem::copy_options::overwrite_existing, code);
        REQUIRE(!code);
    }
    write_text(source.path / "two.json",
               "{\"package\":\"recook\",\"platform\":\"windows\",\"profile\":\"test\","
               "\"assets\":[{\"name\":\"a\",\"type\":\"mesh\",\"source\":\"cube.gltf\"},"
               "{\"name\":\"b\",\"type\":\"mesh\",\"source\":\"cube.gltf\"}]}");
    write_text(source.path / "one.json",
               "{\"package\":\"recook\",\"platform\":\"windows\",\"profile\":\"test\","
               "\"assets\":[{\"name\":\"a\",\"type\":\"mesh\",\"source\":\"cube.gltf\"}]}");

    TemporaryDirectory output("recook_output");
    const cooker::CookResult two =
        cooker::cook(options_for(source.path / "two.json", output.path));
    REQUIRE(two.ok);
    CHECK(std::filesystem::exists(output.path / "meshes" / "a.kmesh"));
    CHECK(std::filesystem::exists(output.path / "meshes" / "b.kmesh"));
    CHECK(std::filesystem::exists(output.path / "glint" / "b.kcards"));

    // Add one stale file per managed product family plus an unrelated file.
    // The recook below must delete the former and preserve the latter.
    write_text(output.path / "strata" / "b.kstrata", "stale");
    write_text(output.path / "vtex" / "b.kvtex", "stale");
    write_text(output.path / "vtex" / "b.astc.kvtex", "stale");
    write_text(output.path / "textures" / "b.ktex", "stale");
    write_text(output.path / "notes.txt", "keep me");

    const cooker::CookResult one =
        cooker::cook(options_for(source.path / "one.json", output.path));
    REQUIRE(one.ok);
    CHECK(!std::filesystem::exists(output.path / "meshes" / "b.kmesh"));
    CHECK(!std::filesystem::exists(output.path / "glint" / "b.kcards"));
    CHECK(!std::filesystem::exists(output.path / "strata" / "b.kstrata"));
    CHECK(!std::filesystem::exists(output.path / "vtex" / "b.kvtex"));
    CHECK(!std::filesystem::exists(output.path / "vtex" / "b.astc.kvtex"));
    CHECK(!std::filesystem::exists(output.path / "textures" / "b.ktex"));
    CHECK(std::filesystem::exists(output.path / "meshes" / "a.kmesh"));
    CHECK(std::filesystem::exists(output.path / "glint" / "a.kcards"));
    CHECK(read_bytes(output.path / "notes.txt") ==
          std::vector<u8>({'k', 'e', 'e', 'p', ' ', 'm', 'e'}));

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(output.path / "manifest.whalebin", manifest, &error));
    REQUIRE(manifest.assets.size() == 1);
    CHECK(manifest.assets[0].name == "a");
}

TEST_CASE(cooked_mesh_rejects_corrupt_headers) {
    TemporaryDirectory output("corrupt");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "manifest.json", output.path));
    REQUIRE(result.ok);

    const std::vector<u8> valid = read_bytes(output.path / "meshes" / "cube.kmesh");
    REQUIRE(valid.size() > 160);

    asset::CookedMesh mesh;
    std::string error;

    CHECK(!asset::parse_cooked_mesh(std::span<const u8>(valid).first(4), mesh, &error));

    std::vector<u8> corrupt = valid;
    corrupt[0] ^= 0xFF;
    CHECK(!asset::parse_cooked_mesh(corrupt, mesh, &error));

    corrupt = valid;
    corrupt[4] = 99; // major
    CHECK(!asset::parse_cooked_mesh(corrupt, mesh, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedMeshHeader, vertex_offset)] = 3; // alignment
    CHECK(!asset::parse_cooked_mesh(corrupt, mesh, &error));

    corrupt = valid;
    corrupt.pop_back();
    CHECK(!asset::parse_cooked_mesh(corrupt, mesh, &error));

    corrupt = valid;
    corrupt.back() ^= 0x01;
    CHECK(!asset::parse_cooked_mesh(corrupt, mesh, &error));
}

TEST_CASE(cooker_orders_assets_by_dependency) {
    TemporaryDirectory output("dependency_order");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "dependency-manifest.json", output.path));
    REQUIRE(result.ok);
    REQUIRE(result.order.size() == 2);
    CHECK(result.order[0] == "base");
    CHECK(result.order[1] == "derived");

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(output.path / "manifest.whalebin", manifest, &error));
    REQUIRE(manifest.assets.size() == 2);
    CHECK(manifest.assets[0].name == "base");
    CHECK(manifest.assets[1].name == "derived");
    REQUIRE(manifest.assets[1].dependencies.size() == 1);
    CHECK(manifest.assets[1].dependencies[0].id == asset::make_asset_id("base"));
    CHECK(manifest.assets[1].dependencies[0].kind == asset::ProductKind::Mesh);
}

TEST_CASE(cooker_rejects_dependency_cycles) {
    TemporaryDirectory output("cycle");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "cycle-manifest.json", output.path));
    CHECK(!result.ok);
    CHECK(result.error.find("cycle") != std::string::npos);
}

TEST_CASE(asset_ids_and_hashes_are_stable) {
    const asset::AssetId cube = asset::make_asset_id("cube");
    CHECK(cube == asset::make_asset_id("cube"));
    CHECK(cube != asset::make_asset_id("Cube"));
    CHECK(cube.valid());

    asset::AssetId parsed;
    REQUIRE(asset::parse_asset_id(asset::asset_id_to_string(cube), parsed));
    CHECK(parsed == cube);
    CHECK(!asset::parse_asset_id("not-an-id", parsed));

    const asset::Hash128 text = asset::hash128("whale");
    CHECK(text == asset::hash128("whale"));
    CHECK(text != asset::hash128("whalearU"));
    CHECK(text.hex().size() == 32);
}

TEST_CASE(cooker_rejects_case_insensitive_name_collisions) {
    TemporaryDirectory directory("case_collision");
    const std::filesystem::path manifest = directory.path / "manifest.json";
    const std::string text =
        R"({"package":"sec1","assets":[{"name":"Cube","type":"mesh","source":"cube.gltf"},{"name":"cube","type":"mesh","source":"cube.gltf"}]})";
    write_bytes(manifest, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()));

    TemporaryDirectory output("case_collision_out");
    const cooker::CookResult result = cooker::cook(options_for(manifest, output.path));
    CHECK(!result.ok);
    CHECK(result.error.find("case-insensitive") != std::string::npos);
}

TEST_CASE(cooker_rejects_traversing_cached_product_paths) {
    TemporaryDirectory output("cache_traversal");
    cooker::CookOptions options = options_for(data_directory() / "manifest.json", output.path);
    // This test edits the last cached product path. Keep the mesh as the only product so the
    // byte offset and the expected product count stay stable.
    options.glint_cards = false;
    const cooker::CookResult first = cooker::cook(options);
    REQUIRE(first.ok);

    const std::filesystem::path state_path = output.path / ".whalecook-state";
    std::vector<u8> state = read_bytes(state_path);
    const std::string old_path = "meshes/cube.kmesh";
    const auto found = std::search(state.begin(), state.end(), old_path.begin(), old_path.end());
    REQUIRE(found != state.end());
    const usize path_offset = static_cast<usize>(found - state.begin());
    REQUIRE(path_offset >= 4);
    REQUIRE(path_offset + old_path.size() == state.size());

    const std::string bad_path = "../../outside.kmesh";
    state.resize(path_offset + bad_path.size());
    std::memcpy(state.data() + path_offset, bad_path.data(), bad_path.size());
    write_u32_at(state, path_offset - 4, static_cast<u32>(bad_path.size()));
    write_bytes(state_path, state);

    const std::vector<u8> product = read_bytes(output.path / old_path);
    REQUIRE(!product.empty());
    const std::filesystem::path outside =
        (output.path / bad_path).lexically_normal();
    write_bytes(outside, product);

    const cooker::CookResult second = cooker::cook(options);
    CHECK(second.ok);
    CHECK(second.cooked_assets == 1);
    CHECK(second.skipped_assets == 0);

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(output.path / "manifest.whalebin", manifest, &error));
    REQUIRE(manifest.assets.size() == 1);
    REQUIRE(manifest.assets[0].products.size() == 1);
    CHECK(manifest.assets[0].products[0].path == old_path);
}

TEST_CASE(cooker_recomputes_cached_product_hashes) {
    TemporaryDirectory output("cache_hash");
    cooker::CookOptions options = options_for(data_directory() / "manifest.json", output.path);
    const cooker::CookResult first = cooker::cook(options);
    REQUIRE(first.ok);

    const std::filesystem::path product = output.path / "meshes" / "cube.kmesh";
    std::vector<u8> bytes = read_bytes(product);
    REQUIRE(bytes.size() > 200);
    bytes[192] ^= 0x5A;
    write_bytes(product, bytes);

    const cooker::CookResult second = cooker::cook(options);
    CHECK(second.ok);
    CHECK(second.cooked_assets == 1);
    CHECK(second.skipped_assets == 0);
    CHECK(read_bytes(product) != bytes);
}

TEST_CASE(cooker_meshlet_arrays_cover_dense_mesh) {
    // Regression: meshlet output buffers used to be sized from index_count,
    // but meshopt_buildMeshlets requires bound * max_vertices and
    // bound * max_triangles * 3. Dense meshes overflowed the buffers and
    // corrupted the debug CRT heap.
    const std::filesystem::path source =
        test::absolute_path(WHALE_TEST_DEMO_ASSET_DIR) / "sphere_metal.gltf";
    REQUIRE(std::filesystem::exists(source));

    cooker::MeshCookOptions options;
    options.meshlets = true;
    options.lods.levels = 1;
    asset::CookedMesh mesh;
    std::vector<cooker::SourceFile> dependencies;
    std::string error;
    REQUIRE(cooker::cook_gltf_mesh(source, source.parent_path(), options, mesh, dependencies, &error));
    REQUIRE(mesh.has_meshlets());
    REQUIRE(!mesh.meshlet_vertices.empty());
    REQUIRE(!mesh.meshlet_triangles.empty());

    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    REQUIRE(!bytes.empty());
    asset::CookedMesh parsed;
    REQUIRE(asset::parse_cooked_mesh(bytes, parsed, &error));
    CHECK(parsed.meshlets.size() == mesh.meshlets.size());
    for (const asset::CookedMeshlet& meshlet : parsed.meshlets) {
        CHECK(meshlet.vertex_offset <= parsed.meshlet_vertices.size());
        CHECK(meshlet.vertex_count <= parsed.meshlet_vertices.size() - meshlet.vertex_offset);
        CHECK(meshlet.triangle_offset <= parsed.meshlet_triangles.size());
        CHECK(meshlet.triangle_count <= parsed.meshlet_triangles.size() - meshlet.triangle_offset);
    }
}
