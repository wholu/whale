#include "whale/asset/CookedMesh.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/asset/Manifest.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace whale;

std::filesystem::path unique_directory(const char* label) {
    static u32 counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("whale_sec1_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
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

void append_u32(std::vector<u8>& output, u32 value) {
    for (u32 index = 0; index < 4; ++index) {
        output.push_back(static_cast<u8>(value >> (index * 8)));
    }
}

void append_f32(std::vector<u8>& output, f32 value) {
    append_u32(output, std::bit_cast<u32>(value));
}

void write_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    if (offset + 4 > bytes.size()) {
        return;
    }
    for (u32 index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

std::vector<u8> build_glb(std::string_view json, std::span<const u8> bin) {
    std::vector<u8> json_bytes(json.begin(), json.end());
    while ((json_bytes.size() % 4) != 0) {
        json_bytes.push_back(static_cast<u8>(' '));
    }
    std::vector<u8> bin_bytes(bin.begin(), bin.end());
    while ((bin_bytes.size() % 4) != 0) {
        bin_bytes.push_back(0);
    }
    std::vector<u8> output;
    append_u32(output, 0x46546C67u);
    append_u32(output, 2u);
    const usize total = 12 + 8 + json_bytes.size() + (bin_bytes.empty() ? 0 : 8 + bin_bytes.size());
    append_u32(output, static_cast<u32>(total));
    append_u32(output, static_cast<u32>(json_bytes.size()));
    append_u32(output, 0x4E4F534Au);
    output.insert(output.end(), json_bytes.begin(), json_bytes.end());
    if (!bin_bytes.empty()) {
        append_u32(output, static_cast<u32>(bin_bytes.size()));
        append_u32(output, 0x004E4942u);
        output.insert(output.end(), bin_bytes.begin(), bin_bytes.end());
    }
    return output;
}

std::vector<u8> triangle_bin() {
    std::vector<u8> bin;
    const f32 positions[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    for (const f32 value : positions) {
        append_f32(bin, value);
    }
    for (const u16 index : {0u, 1u, 2u}) {
        bin.push_back(static_cast<u8>(index));
        bin.push_back(static_cast<u8>(index >> 8));
    }
    return bin;
}

constexpr std::string_view kTriangleJson =
    R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],"buffers":[{"byteLength":42}]})";

std::vector<u8> make_triangle_glb() {
    return build_glb(kTriangleJson, triangle_bin());
}

asset::ManifestAsset make_manifest_asset(const char* name, const char* path) {
    asset::ManifestAsset asset;
    asset.id = asset::make_asset_id(name);
    asset.name = name;
    asset.source = std::string(name) + ".gltf";
    asset.source_size = 128;
    asset.importer = "gltf";
    asset.importer_version = 1;
    asset::ProductInfo product;
    product.kind = asset::ProductKind::Mesh;
    product.sub = 0;
    product.size = 256;
    product.path = path;
    asset.products.push_back(std::move(product));
    return asset;
}

std::vector<u8> make_manifest_with_path(std::string path) {
    asset::CookedManifest manifest;
    manifest.package = "sec1";
    manifest.assets.push_back(make_manifest_asset("asset", path.c_str()));
    return asset::encode_manifest_unchecked(manifest, nullptr);
}

void write_file(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
}

// Returns the offset of a component payload in a saved WHALES image.
usize find_payload_offset(std::span<const u8> bytes, std::string_view component) {
    const auto found = std::search(bytes.begin(), bytes.end(), component.begin(), component.end());
    if (found == bytes.end()) {
        return bytes.size();
    }
    const usize after_name = static_cast<usize>(found - bytes.begin()) + component.size();
    return after_name + 4 + 4 + 4 + 4; // version, record count, serial, payload size
}

usize find_payload_size_offset(std::span<const u8> bytes, std::string_view component) {
    const auto found = std::search(bytes.begin(), bytes.end(), component.begin(), component.end());
    if (found == bytes.end()) {
        return bytes.size();
    }
    const usize after_name = static_cast<usize>(found - bytes.begin()) + component.size();
    return after_name + 4 + 4 + 4; // version, record count, serial
}

} // namespace

TEST_CASE(gltf_rejects_node_cycle) {
    asset::Model model;
    std::string error;
    const auto glb = build_glb(
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"children":[1]},{"children":[0]}]})",
        std::span<const u8>{});
    CHECK(!asset::load_gltf_memory(glb, model, &error));
    CHECK(!error.empty());
    CHECK(model.vertices.empty());
    CHECK(model.indices.empty());
}

TEST_CASE(gltf_rejects_out_of_range_accessor) {
    constexpr std::string_view json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],"buffers":[{"byteLength":36}]})";
    std::vector<u8> bin;
    for (int index = 0; index < 9; ++index) {
        append_f32(bin, static_cast<f32>(index));
    }
    asset::Model model;
    std::string error;
    CHECK(!asset::load_gltf_memory(build_glb(json, bin), model, &error));
    CHECK(model.vertices.empty());
}

TEST_CASE(gltf_vertex_budget_is_enforced) {
    asset::Model model;
    std::string error;
    asset::GltfLimits limits;
    limits.max_vertex_bytes = 16;
    CHECK(!asset::load_gltf_memory(make_triangle_glb(), model, &error, limits));
    CHECK(error.find("budget") != std::string::npos);
    CHECK(model.vertices.empty());

    limits.max_vertex_bytes = asset::GltfLimits{}.max_vertex_bytes;
    CHECK(asset::load_gltf_memory(make_triangle_glb(), model, &error, limits));
    CHECK(model.valid());
}

TEST_CASE(gltf_rejects_external_image_traversal) {
    constexpr std::string_view json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],"textures":[{"source":0}],"images":[{"uri":"../escape.png"}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],"buffers":[{"byteLength":42}]})";
    TemporaryDirectory directory("gltf_uri");
    const std::filesystem::path gltf = directory.path / "escape.gltf";
    write_file(gltf, build_glb(json, triangle_bin()));

    asset::Model model;
    std::string error;
    CHECK(!asset::load_gltf(gltf, model, &error));
    CHECK(error.find("escapes") != std::string::npos);
    CHECK(model.vertices.empty());
}

TEST_CASE(image_accepts_png_and_rejects_bad_headers) {
    constexpr u8 kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
        0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F,
        0x15, 0xC4, 0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60,
        0x60, 0x60, 0x60, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0xA5, 0xF6, 0x45, 0x40, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
    };
    asset::Image image;
    std::string error;
    REQUIRE(asset::load_image_memory(kPng1x1, image, &error));
    CHECK(image.width == 1);
    CHECK(image.height == 1);
    CHECK(image.valid());

    asset::ImageLimits limits;
    limits.max_width = 0;
    CHECK(!asset::load_image_memory(kPng1x1, image, &error, limits));
    CHECK(image.width == 0);
    CHECK(image.pixels.empty());

    limits = asset::ImageLimits{};
    limits.max_decoded_bytes = 3;
    CHECK(!asset::load_image_memory(kPng1x1, image, &error, limits));

    const std::array<u8, 8> garbage = {0x13, 0x37, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(!asset::load_image_memory(garbage, image, &error));

    std::vector<u8> huge(std::begin(kPng1x1), std::end(kPng1x1));
    write_u32_at(huge, 16, 0x0000FFFFu);
    write_u32_at(huge, 20, 0x0000FFFFu);
    CHECK(!asset::load_image_memory(huge, image, &error));
}

TEST_CASE(image_probe_reads_dimensions_without_decoding_pixels) {
    constexpr u8 kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
        0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F,
        0x15, 0xC4, 0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60,
        0x60, 0x60, 0x60, 0x60, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0xA5, 0xF6, 0x45, 0x40, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
    };
    std::string error;
    asset::ImageSize size;
    REQUIRE(asset::probe_image_size(kPng1x1, size, &error));
    CHECK(size.width == 1);
    CHECK(size.height == 1);

    // A second container for the multi-dimension case: a BMP header carries no
    // checksum, so the dimensions can be authored exactly. 4x3 24-bit, rows
    // bottom-up and padded to four bytes (here 4*3 is already a multiple of 4).
    std::vector<u8> bmp;
    const auto append_u16 = [&bmp](u16 value) {
        bmp.push_back(static_cast<u8>(value & 0xFFu));
        bmp.push_back(static_cast<u8>(value >> 8));
    };
    const auto append_u32b = [&bmp](u32 value) {
        bmp.push_back(static_cast<u8>(value & 0xFFu));
        bmp.push_back(static_cast<u8>((value >> 8) & 0xFFu));
        bmp.push_back(static_cast<u8>((value >> 16) & 0xFFu));
        bmp.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    };
    constexpr u32 kPixels = 4u * 3u;
    constexpr u32 kDataBytes = kPixels * 3u;
    bmp.push_back('B');
    bmp.push_back('M');
    append_u32b(54u + kDataBytes);
    append_u32b(0);
    append_u32b(54u);
    append_u32b(40u);
    append_u32b(4u);
    append_u32b(3u);
    append_u16(1u);
    append_u16(24u);
    append_u32b(0u);
    append_u32b(kDataBytes);
    append_u32b(2835u);
    append_u32b(2835u);
    append_u32b(0u);
    append_u32b(0u);
    REQUIRE(bmp.size() == 54u);
    for (u32 index = 0; index < kPixels; ++index) {
        bmp.push_back(static_cast<u8>(index * 4u));       // b
        bmp.push_back(static_cast<u8>(index * 2u));       // g
        bmp.push_back(static_cast<u8>(200u - index * 4u)); // r
    }

    REQUIRE(asset::probe_image_size(bmp, size, &error));
    CHECK(size.width == 4);
    CHECK(size.height == 3);
    asset::Image decoded;
    REQUIRE(asset::load_image_memory(bmp, decoded, &error));
    CHECK(decoded.width == size.width);
    CHECK(decoded.height == size.height);
    CHECK(decoded.pixels.size() == kPixels * 4u);

    // A refused probe zeroes the output and says why, so a rejection cannot be
    // read as a 0x0 image that "fits".
    const std::array<u8, 8> garbage = {0x13, 0x37, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    asset::ImageSize zeroed{7, 9};
    CHECK(!asset::probe_image_size(garbage, zeroed, &error));
    CHECK(zeroed.width == 0);
    CHECK(zeroed.height == 0);

    asset::ImageLimits limits;
    limits.max_width = 0;
    CHECK(!asset::probe_image_size(kPng1x1, zeroed, &error, limits));
    CHECK(zeroed.width == 0);

    limits = asset::ImageLimits{};
    limits.max_decoded_bytes = 3;
    CHECK(!asset::probe_image_size(kPng1x1, zeroed, &error, limits));

    limits = asset::ImageLimits{};
    limits.max_width = 3;
    limits.max_height = 3;
    CHECK(!asset::probe_image_size(bmp, zeroed, &error, limits));  // header is 4x3
    CHECK(!asset::load_image_memory(bmp, decoded, &error, limits));  // and the load agrees

    // Empty and oversize encodings are refused the same way the load refuses them.
    const std::span<const u8> empty;
    CHECK(!asset::probe_image_size(empty, zeroed, &error));
    limits = asset::ImageLimits{};
    limits.max_encoded_bytes = 8;
    CHECK(!asset::probe_image_size(bmp, zeroed, &error, limits));
    CHECK(!asset::load_image_memory(bmp, decoded, &error, limits));

    // The file form: a real file answers, a missing file and a text file do not.
    TemporaryDirectory directory("image_probe");
    const std::filesystem::path image = directory.path / "probe.bmp";
    write_file(image, bmp);
    REQUIRE(asset::probe_image_size(image, size, &error));
    CHECK(size.width == 4);
    CHECK(size.height == 3);
    asset::Image loaded;
    REQUIRE(asset::load_image(image, loaded, &error));
    CHECK(loaded.width == size.width);
    CHECK(loaded.height == size.height);

    CHECK(!asset::probe_image_size(directory.path / "missing.png", zeroed, &error));
    CHECK(zeroed.width == 0);

    const std::filesystem::path text = directory.path / "text.png";
    write_file(text, std::vector<u8>{'n', 'o', 't', ' ', 'a', 'n', ' ', 'i', 'm', 'a', 'g', 'e'});
    CHECK(!asset::probe_image_size(text, zeroed, &error));
    CHECK(zeroed.width == 0);
    CHECK(!asset::load_image(text, loaded, &error));
}

TEST_CASE(manifest_rejects_traversal_and_duplicates) {
    for (const std::string& path : {std::string("../escape.kmesh"), std::string("/absolute.kmesh"),
                                    std::string("C:/drive.kmesh"), std::string("a\\b.kmesh"),
                                    std::string("a/../b.kmesh"), std::string("a//b.kmesh"),
                                    std::string("assets/CON.kmesh"), std::string("assets/a:b.kmesh"),
                                    std::string("assets/trailing.kmesh."),
                                    std::string("assets/trailing-space.kmesh ")}) {
        asset::CookedManifest parsed;
        std::string error;
        CHECK(!asset::parse_manifest(make_manifest_with_path(path), parsed, &error));
    }

    std::vector<u8> nul_path = make_manifest_with_path("assets/ok.kmesh");
    {
        asset::CookedManifest manifest;
        manifest.package = "sec1";
        asset::ManifestAsset asset = make_manifest_asset("asset", "assets/ok.kmesh");
        asset.products[0].path = std::string("bad\0name.kmesh", 14);
        manifest.assets.push_back(std::move(asset));
        nul_path = asset::encode_manifest_unchecked(manifest, nullptr);
    }
    asset::CookedManifest parsed;
    std::string error;
    CHECK(!asset::parse_manifest(nul_path, parsed, &error));

    // package_len is part of the header contract and must match the first
    // payload string instead of being written and ignored.
    std::vector<u8> bad_package_len = make_manifest_with_path("assets/ok.kmesh");
    REQUIRE(bad_package_len.size() >= 20);
    write_u32_at(bad_package_len, 16, 3);
    CHECK(!asset::parse_manifest(bad_package_len, parsed, &error));
    CHECK(error.find("package length") != std::string::npos);

    asset::CookedManifest duplicate_kind;
    asset::ManifestAsset asset = make_manifest_asset("asset", "assets/a.kmesh");
    asset::ProductInfo second = asset.products[0];
    second.path = "assets/b.kmesh";
    asset.products.push_back(second);
    duplicate_kind.assets.push_back(std::move(asset));
    CHECK(!asset::parse_manifest(asset::encode_manifest_unchecked(duplicate_kind, nullptr), parsed, &error));

    asset::CookedManifest duplicate_path;
    duplicate_path.assets.push_back(make_manifest_asset("first", "assets/same.kmesh"));
    duplicate_path.assets.push_back(make_manifest_asset("second", "assets/same.kmesh"));
    CHECK(!asset::parse_manifest(asset::encode_manifest_unchecked(duplicate_path, nullptr), parsed, &error));
}

TEST_CASE(cooked_mesh_rejects_out_of_range_meshlet_micro_index) {
    asset::CookedMesh mesh;
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};
    mesh.vertices.resize(3);
    mesh.vertices[0].position = {0.0f, 0.0f, 0.0f};
    mesh.vertices[1].position = {1.0f, 0.0f, 0.0f};
    mesh.vertices[2].position = {0.0f, 1.0f, 0.0f};
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.normal = {0.0f, 0.0f, 1.0f};
    }
    mesh.indices = {0, 1, 2};
    mesh.submeshes.push_back(asset::CookedSubmesh{0, 3, 0, 0});
    mesh.flags = asset::kCookedMeshFlagsMeshlets;
    mesh.meshlets.push_back(asset::CookedMeshlet{0, 0, 3, 3, {0.5f, 0.5f, 0.0f}, 1.0f, {}, 0, {}});
    mesh.meshlet_vertices = {0, 1, 2};
    mesh.meshlet_triangles = {0, 1, 9};

    asset::CookedMesh parsed;
    std::string error;
    CHECK(!asset::parse_cooked_mesh(asset::encode_cooked_mesh(mesh), parsed, &error));
    CHECK(error.find("micro-index") != std::string::npos);

    mesh.meshlet_triangles = {0, 1, 2};
    CHECK(asset::parse_cooked_mesh(asset::encode_cooked_mesh(mesh), parsed, &error));
}

TEST_CASE(scene_load_rejects_non_finite_transform_without_mutation) {
    Scene source;
    const Entity entity = source.create_with_transform();
    source.registry().emplace<NameComponent>(entity).name = "root";
    source.transforms().set_local(entity, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(),
                                  Vec3{1.0f, 1.0f, 1.0f});
    source.transforms().resolve_all();
    std::vector<u8> bytes = save_scene(source, source.components());

    const usize payload = find_payload_offset(bytes, "TransformComponent");
    REQUIRE(payload + 4 <= bytes.size());
    write_u32_at(bytes, payload, std::bit_cast<u32>(std::numeric_limits<f32>::quiet_NaN()));

    Scene target;
    const Entity existing = target.create_with_transform();
    target.registry().emplace<NameComponent>(existing).name = "existing";
    const usize before = target.registry().entities().size();

    std::string error;
    CHECK(!load_scene(target, target.components(), bytes));
    CHECK(target.registry().entities().size() == before);
    CHECK(target.registry().valid(existing));
    REQUIRE(target.registry().try_get<NameComponent>(existing) != nullptr);
    CHECK(target.registry().try_get<NameComponent>(existing)->name == "existing");
}

TEST_CASE(scene_load_rejects_unknown_payload_size_and_bad_serial) {
    Scene source;
    const Entity entity = source.create_with_transform();
    source.registry().emplace<NameComponent>(entity).name = "root";
    source.transforms().resolve_all();
    const std::vector<u8> bytes = save_scene(source, source.components());

    std::vector<u8> bad_size = bytes;
    const usize size_offset = find_payload_size_offset(bad_size, "TransformComponent");
    REQUIRE(size_offset + 4 <= bad_size.size());
    write_u32_at(bad_size, size_offset, 39);
    Scene target;
    std::string error;
    CHECK(!load_scene(target, target.components(), bad_size));

    // The serial id of the first component record must be inside the entity
    // table. Patch it to an out-of-range value.
    std::vector<u8> bad_serial = bytes;
    const usize payload = find_payload_offset(bad_serial, "NameComponent");
    REQUIRE(payload >= 8 && payload <= bad_serial.size());
    write_u32_at(bad_serial, payload - 8, 999);
    CHECK(!load_scene(target, target.components(), bad_serial));
}

#ifdef WHALE_TEST_ASSET_DIR
TEST_CASE(valid_demo_assets_still_load) {
    const std::filesystem::path assets(test::absolute_path(WHALE_TEST_ASSET_DIR));
    asset::Model model;
    std::string error;
    REQUIRE(asset::load_gltf(assets / "demo" / "courtyard.gltf", model, &error));
    CHECK(model.valid());
    CHECK(!model.vertices.empty());
    CHECK(!model.submeshes.empty());

    asset::Image image;
    REQUIRE(asset::load_image(assets / "checker.png", image, &error));
    CHECK(image.valid());
    CHECK(image.width == 256);
    CHECK(image.height == 256);
}
#endif

