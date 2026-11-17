#include "test_framework.h"
#include "whale/asset/AssetRegistry.h"
#include "whale/asset/ContentManager.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"

#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace whale;

std::filesystem::path unique_directory(const char* label) {
    static u32 counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("whale_m16d_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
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

std::vector<u8> bytes_of(std::string_view text) {
    return {text.begin(), text.end()};
}

// The late-disk switch is process-wide; restore both the previous switch value
// and the counter baseline so these cases cannot leak into each other.
struct LateProbeGate {
    explicit LateProbeGate(bool enabled) : previous(asset::late_probe_enabled()) {
        asset::set_late_probe_enabled(enabled);
        asset::reset_late_probe_stats();
    }
    ~LateProbeGate() {
        asset::reset_late_probe_stats();
        asset::set_late_probe_enabled(previous);
    }
    LateProbeGate(const LateProbeGate&) = delete;
    LateProbeGate& operator=(const LateProbeGate&) = delete;

    bool previous;
};

void write_bytes(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(file));
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    REQUIRE(static_cast<bool>(file));
}

std::vector<u8> make_manifest(const char* name, const char* product_path, std::span<const u8> product) {
    asset::CookedManifest manifest;
    manifest.package = "m16d-test";
    manifest.platform = "windows";
    manifest.profile = "test";
    manifest.cooker = "m16d-test";

    asset::ManifestAsset asset;
    asset.id = asset::make_asset_id(name);
    asset.name = name;
    asset.source = std::string(name) + ".gltf";
    asset.source_size = 1;
    asset.source_hash = asset::hash128(asset.source);
    asset.importer = "gltf";
    asset.importer_version = 1;

    asset::ProductInfo product_info;
    product_info.kind = asset::ProductKind::Mesh;
    product_info.sub = 0;
    product_info.size = product.size();
    product_info.hash = asset::hash128(product);
    product_info.path = product_path;
    asset.products.push_back(product_info);
    manifest.assets.push_back(asset);
    return asset::encode_manifest(manifest);
}

asset::PakBuildResult make_pak(const char* path, const char* name, std::string_view bytes) {
    asset::PakBuildEntry entry;
    entry.path = path;
    entry.id = asset::make_asset_id(name);
    entry.kind = asset::ProductKind::Mesh;
    entry.sub = 0;
    entry.bytes = bytes_of(bytes);
    return asset::build_pak(std::span<const asset::PakBuildEntry>(&entry, 1));
}

} // namespace

TEST_CASE(asset_registry_mounts_loose_and_pak_sources) {
    TemporaryDirectory root("registry");
    const std::vector<u8> loose_bytes = bytes_of("loose cube mesh bytes");
    const std::vector<u8> manifest_bytes =
        make_manifest("cube", "meshes/cube.kmesh", std::span<const u8>(loose_bytes));
    write_bytes(root.path / "meshes" / "cube.kmesh", std::span<const u8>(loose_bytes));
    write_bytes(root.path / "manifest.whalebin", std::span<const u8>(manifest_bytes));

    const asset::PakBuildResult pak = make_pak("meshes/cube.kmesh", "cube", "pak cube mesh bytes");
    REQUIRE(!pak.bytes.empty());
    const std::filesystem::path pak_path = root.path / "cooked.whalepak";
    write_bytes(pak_path, std::span<const u8>(pak.bytes));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 10, "manifest.whalebin", &error));
    REQUIRE(registry.mount_pak(pak_path, 5, &error));
    CHECK(registry.source_count() == 2);

    const asset::AssetBlobHandle by_path = registry.resolve("meshes/cube.kmesh", &error);
    REQUIRE(by_path != nullptr);
    CHECK(by_path->bytes == loose_bytes); // higher priority wins
    CHECK(by_path->hash == asset::hash128(loose_bytes));

    const asset::AssetBlobHandle by_id =
        registry.resolve(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0, &error);
    REQUIRE(by_id != nullptr);
    CHECK(by_id->bytes == loose_bytes);

    asset::AssetId identity;
    asset::ProductKind kind = asset::ProductKind::Texture;
    u32 sub = 99;
    REQUIRE(registry.identity("meshes/cube.kmesh", identity, kind, sub));
    CHECK(identity == asset::make_asset_id("cube"));
    CHECK(kind == asset::ProductKind::Mesh);
    CHECK(sub == 0);

    asset::AssetRegistry pak_registry;
    REQUIRE(pak_registry.mount_pak(pak_path, 0, &error));
    const asset::AssetBlobHandle pak_blob = pak_registry.resolve("meshes/cube.kmesh", &error);
    REQUIRE(pak_blob != nullptr);
    CHECK(pak_blob->bytes == bytes_of("pak cube mesh bytes"));
    CHECK(pak_registry.resolve(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0, &error) != nullptr);
}

TEST_CASE(asset_registry_priority_and_tie_order) {
    TemporaryDirectory root("priority");
    const std::vector<u8> low_bytes = bytes_of("low priority");
    const std::vector<u8> high_bytes = bytes_of("high priority");
    const std::vector<u8> low_manifest =
        make_manifest("prop", "props/prop.kmesh", std::span<const u8>(low_bytes));
    const std::vector<u8> high_manifest =
        make_manifest("prop", "props/prop.kmesh", std::span<const u8>(high_bytes));

    const std::filesystem::path low_root = root.path / "low";
    const std::filesystem::path high_root = root.path / "high";
    write_bytes(low_root / "props" / "prop.kmesh", std::span<const u8>(low_bytes));
    write_bytes(low_root / "manifest.whalebin", std::span<const u8>(low_manifest));
    write_bytes(high_root / "props" / "prop.kmesh", std::span<const u8>(high_bytes));
    write_bytes(high_root / "manifest.whalebin", std::span<const u8>(high_manifest));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(low_root, 1, "manifest.whalebin", &error));
    REQUIRE(registry.mount_directory(high_root, 5, "manifest.whalebin", &error));
    CHECK(registry.resolve("props/prop.kmesh", &error)->bytes == high_bytes);

    asset::AssetRegistry tie;
    REQUIRE(tie.mount_directory(low_root, 3, "manifest.whalebin", &error));
    REQUIRE(tie.mount_directory(high_root, 3, "manifest.whalebin", &error));
    // Equal priority: the later mount wins.
    CHECK(tie.resolve("props/prop.kmesh", &error)->bytes == high_bytes);

    asset::AssetRegistry tie_reverse;
    REQUIRE(tie_reverse.mount_directory(high_root, 3, "manifest.whalebin", &error));
    REQUIRE(tie_reverse.mount_directory(low_root, 3, "manifest.whalebin", &error));
    CHECK(tie_reverse.resolve("props/prop.kmesh", &error)->bytes == low_bytes);
}

TEST_CASE(asset_registry_mount_invalidates_cached_bytes_and_misses) {
    TemporaryDirectory root("remount");
    const std::vector<u8> low_bytes = bytes_of("low priority bytes");
    const std::vector<u8> high_bytes = bytes_of("high priority bytes");
    const std::vector<u8> low_manifest =
        make_manifest("prop", "props/prop.kmesh", std::span<const u8>(low_bytes));
    const std::vector<u8> high_manifest =
        make_manifest("prop", "props/prop.kmesh", std::span<const u8>(high_bytes));

    const std::filesystem::path low_root = root.path / "low";
    const std::filesystem::path high_root = root.path / "high";
    write_bytes(low_root / "props" / "prop.kmesh", std::span<const u8>(low_bytes));
    write_bytes(low_root / "manifest.whalebin", std::span<const u8>(low_manifest));
    write_bytes(high_root / "props" / "prop.kmesh", std::span<const u8>(high_bytes));
    write_bytes(high_root / "manifest.whalebin", std::span<const u8>(high_manifest));
    write_bytes(high_root / "props" / "extra.kmesh", std::span<const u8>(high_bytes));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(low_root, 1, "manifest.whalebin", &error));
    // Populate both the blob cache and the missing list before the better
    // source arrives; mount() must discard both.
    REQUIRE(registry.resolve("props/prop.kmesh", &error) != nullptr);
    CHECK(registry.resolve("props/prop.kmesh", &error)->bytes == low_bytes);
    CHECK(registry.resolve("props/extra.kmesh", &error) == nullptr);
    REQUIRE(registry.missing_products().size() == 1);

    REQUIRE(registry.mount_directory(high_root, 5, "manifest.whalebin", &error));
    const asset::AssetBlobHandle now = registry.resolve("props/prop.kmesh", &error);
    REQUIRE(now != nullptr);
    CHECK(now->bytes == high_bytes);
    CHECK(now->hash == asset::hash128(high_bytes));
    const asset::AssetBlobHandle extra = registry.resolve("props/extra.kmesh", &error);
    REQUIRE(extra != nullptr);
    CHECK(extra->bytes == high_bytes);
}

TEST_CASE(asset_registry_reports_missing_products_without_crashing) {
    TemporaryDirectory root("missing");
    const std::vector<u8> product = bytes_of("present");
    const std::vector<u8> manifest = make_manifest("present", "present.kmesh", std::span<const u8>(product));
    write_bytes(root.path / "present.kmesh", std::span<const u8>(product));
    write_bytes(root.path / "manifest.whalebin", std::span<const u8>(manifest));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "manifest.whalebin", &error));

    CHECK(registry.resolve("absent.kmesh", &error) == nullptr);
    CHECK(!error.empty());
    CHECK(registry.resolve(asset::make_asset_id("absent"), asset::ProductKind::Mesh, 0, &error) == nullptr);
    CHECK(registry.resolve(asset::make_asset_id("present"), asset::ProductKind::Texture, 0, &error) ==
          nullptr);

    const std::vector<asset::MissingProduct> missing = registry.missing_products();
    REQUIRE(missing.size() == 3);
    CHECK(missing[0].path == "absent.kmesh");
    CHECK(missing[1].has_id);
    CHECK(missing[2].id == asset::make_asset_id("present"));
    CHECK(missing[2].kind == asset::ProductKind::Texture);

    registry.clear_missing();
    CHECK(registry.missing_products().empty());
    CHECK(registry.resolve("present.kmesh", &error) != nullptr);
}

TEST_CASE(content_manager_reload_swaps_generations) {
    TemporaryDirectory root("reload");
    const std::vector<u8> first = bytes_of("first product bytes");
    const std::vector<u8> second = bytes_of("second product bytes with a different length");
    write_bytes(root.path / "meshes" / "cube.kmesh", std::span<const u8>(first));
    write_bytes(root.path / "manifest.whalebin",
                std::span<const u8>(make_manifest("cube", "meshes/cube.kmesh", std::span<const u8>(first))));

    asset::ContentManagerConfig config;
    asset::ContentMount mount;
    mount.path = root.path;
    mount.watch = true;
    config.mounts.push_back(mount);
    config.hash_every_poll = true;

    asset::ContentManager content;
    std::string error;
    REQUIRE(content.open(config, &error));
    CHECK(content.is_open());
    CHECK(content.watching());
    CHECK(content.manifest().assets.size() == 1);

    const asset::AssetBlobHandle before =
        content.resolve(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0, &error);
    REQUIRE(before != nullptr);
    CHECK(before->bytes == first);
    const u64 first_generation = before->generation;

    write_bytes(root.path / "meshes" / "cube.kmesh", std::span<const u8>(second));
    std::vector<asset::AssetEvent> events = content.poll();
    REQUIRE(!events.empty());
    bool saw_product = false;
    for (const asset::AssetEvent& event : events) {
        if (event.kind == asset::AssetEventKind::Product) {
            saw_product = true;
            CHECK(event.generation > first_generation);
        }
    }
    CHECK(saw_product);

    const asset::AssetBlobHandle after =
        content.resolve(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0, &error);
    REQUIRE(after != nullptr);
    CHECK(after->bytes == second);
    CHECK(after->generation > first_generation);

    // The consumer-held old handle stays alive until it is released.
    content.retire();
    CHECK(before->bytes == first);
    CHECK(after->bytes == second);
}

TEST_CASE(cooked_mesh_layout_is_upload_ready) {
    asset::CookedMesh mesh;
    mesh.vertices.resize(3);
    mesh.vertices[0].position = {0.0f, 0.0f, 0.0f};
    mesh.vertices[1].position = {1.0f, 0.0f, 0.0f};
    mesh.vertices[2].position = {0.0f, 1.0f, 0.0f};
    mesh.indices = {0, 1, 2};
    mesh.submeshes.push_back(asset::CookedSubmesh{0, 3, 0, 0});
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};

    std::string error;
    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    REQUIRE(!bytes.empty());

    asset::CookedMeshHeader header{};
    REQUIRE(bytes.size() >= sizeof(header));
    std::memcpy(&header, bytes.data(), sizeof(header));
    CHECK(header.vertex_layout == asset::kCookedVertexLayout);
    CHECK(header.vertex_stride == 80);
    CHECK(header.vertex_count == 3);
    CHECK(header.index_count == 3);
    CHECK(header.submesh_count == 1);
    CHECK(header.vertex_offset % 16 == 0);
    CHECK(header.index_offset % 16 == 0);
    CHECK(header.submesh_offset % 16 == 0);

    asset::CookedMesh parsed;
    REQUIRE(asset::parse_cooked_mesh(bytes, parsed, &error));
    REQUIRE(parsed.vertices.size() == 3);
    CHECK(parsed.vertices[0].position.x == 0.0f);
    CHECK(parsed.vertices[1].position.x == 1.0f);
    CHECK(parsed.submeshes[0].first_index == 0);
    CHECK(parsed.submeshes[0].index_count == 3);
    CHECK(parsed.indices == mesh.indices);

    // The serialized sections are exactly the 80-byte vertices and 32-bit indices.
    CHECK(bytes.size() >= header.vertex_offset + parsed.vertices.size() * sizeof(asset::MeshVertex));
    CHECK(std::memcmp(bytes.data() + header.vertex_offset, parsed.vertices.data(),
                      parsed.vertices.size() * sizeof(asset::MeshVertex)) == 0);
    CHECK(std::memcmp(bytes.data() + header.index_offset, parsed.indices.data(),
                      parsed.indices.size() * sizeof(u32)) == 0);
    CHECK(sizeof(asset::MeshVertex) == 80);
    CHECK(offsetof(asset::MeshVertex, position) == 0);
    CHECK(offsetof(asset::MeshVertex, normal) == 12);
    CHECK(offsetof(asset::MeshVertex, uv) == 24);
    CHECK(offsetof(asset::MeshVertex, tangent) == 32);
    CHECK(offsetof(asset::MeshVertex, joints) == 48);
    CHECK(offsetof(asset::MeshVertex, weights) == 64);
}

TEST_CASE(asset_registry_concurrent_same_path_resolves_share_one_blob) {
    TemporaryDirectory root("registry-threads");
    const std::vector<u8> bytes = bytes_of("shared product bytes");
    write_bytes(root.path / "meshes" / "shared.kmesh", std::span<const u8>(bytes));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "", &error));

    constexpr int kThreads = 16;
    std::vector<asset::AssetBlobHandle> blobs(static_cast<usize>(kThreads));
    std::vector<std::thread> workers;
    for (int index = 0; index < kThreads; ++index) {
        workers.emplace_back(
            [&, index] { blobs[static_cast<usize>(index)] = registry.resolve("meshes/shared.kmesh"); });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    for (const asset::AssetBlobHandle& blob : blobs) {
        REQUIRE(blob != nullptr);
        CHECK(blob->bytes == bytes);
        CHECK(blob.get() == blobs[0].get()); // one shared read, not one per thread
    }
}

TEST_CASE(asset_registry_concurrent_distinct_paths_resolve_correct_bytes) {
    TemporaryDirectory root("registry-distinct");
    constexpr int kFiles = 32;
    std::vector<std::vector<u8>> payloads;
    for (int index = 0; index < kFiles; ++index) {
        std::vector<u8> payload(4096, static_cast<u8>(index + 1));
        const std::string path = "assets/item" + std::to_string(index) + ".bin";
        write_bytes(root.path / path, std::span<const u8>(payload));
        payloads.push_back(std::move(payload));
    }

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "", &error));

    std::vector<asset::AssetBlobHandle> blobs(static_cast<usize>(kFiles));
    std::vector<std::thread> workers;
    for (int thread_index = 0; thread_index < 8; ++thread_index) {
        workers.emplace_back([&, thread_index] {
            for (int index = thread_index; index < kFiles; index += 8) {
                const std::string path = "assets/item" + std::to_string(index) + ".bin";
                blobs[static_cast<usize>(index)] = registry.resolve(path);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    for (int index = 0; index < kFiles; ++index) {
        REQUIRE(blobs[static_cast<usize>(index)] != nullptr);
        CHECK(blobs[static_cast<usize>(index)]->bytes == payloads[static_cast<usize>(index)]);
    }
}

TEST_CASE(asset_registry_publish_beyond_a_cached_read) {
    TemporaryDirectory root("registry-publish");
    write_bytes(root.path / "data.bin", std::span<const u8>(bytes_of("original bytes")));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "", &error));
    REQUIRE(registry.resolve("data.bin", &error) != nullptr);

    const std::vector<u8> replacement = bytes_of("published bytes");
    auto blob = std::make_shared<asset::AssetBlob>();
    blob->path = "data.bin";
    blob->bytes = replacement;
    blob->hash = asset::hash128(replacement);
    registry.publish("data.bin", std::move(blob));

    const asset::AssetBlobHandle resolved = registry.resolve("data.bin", &error);
    REQUIRE(resolved != nullptr);
    CHECK(resolved->bytes == replacement);

    registry.invalidate("data.bin");
    const asset::AssetBlobHandle reloaded = registry.resolve("data.bin", &error);
    REQUIRE(reloaded != nullptr);
    CHECK(reloaded->bytes == bytes_of("original bytes"));
}

TEST_CASE(asset_registry_late_probe_off_keeps_mount_snapshot) {
    LateProbeGate gate(false);
    TemporaryDirectory root("late-off");

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "manifest.whalebin", &error));

    asset::ContentManagerConfig config;
    asset::ContentMount content_mount;
    content_mount.path = root.path;
    config.mounts.push_back(content_mount);
    asset::ContentManager content;
    REQUIRE(content.open(config, &error));

    // Both snapshots were taken while the directory was empty.
    const std::vector<u8> product = bytes_of("late product bytes");
    const std::vector<u8> manifest =
        make_manifest("late", "props/late.kmesh", std::span<const u8>(product));
    write_bytes(root.path / "manifest.whalebin", std::span<const u8>(manifest));
    write_bytes(root.path / "props" / "late.kmesh", std::span<const u8>(product));

    CHECK(!registry.contains("manifest.whalebin"));
    CHECK(!registry.contains("props/late.kmesh"));
    CHECK(registry.resolve("props/late.kmesh", &error) == nullptr);
    REQUIRE(registry.missing_products().size() == 1);
    CHECK(asset::late_probe_count() == 0);

    CHECK(content.manifest().assets.empty());
    CHECK(content.resolve("props/late.kmesh", &error) == nullptr);
    REQUIRE(content.missing_products().size() == 1);
    CHECK(asset::late_probe_count() == 0);
}

TEST_CASE(asset_registry_late_probe_recovers_late_manifest) {
    LateProbeGate gate(true);
    TemporaryDirectory root("late-manifest");

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "manifest.whalebin", &error));

    const std::vector<u8> product = bytes_of("late manifest product bytes");
    const std::vector<u8> manifest =
        make_manifest("late", "props/late.kmesh", std::span<const u8>(product));
    write_bytes(root.path / "props" / "late.kmesh", std::span<const u8>(product));
    write_bytes(root.path / "manifest.whalebin", std::span<const u8>(manifest));

    // This is the host chain ContentManager::load_manifest_locked uses:
    // contains("manifest.whalebin") then resolve("manifest.whalebin").
    CHECK(registry.contains("manifest.whalebin"));
    const asset::AssetBlobHandle blob = registry.resolve("manifest.whalebin", &error);
    REQUIRE(blob != nullptr);
    asset::CookedManifest parsed;
    REQUIRE(asset::parse_manifest(std::span<const u8>(blob->bytes), parsed, &error));
    REQUIRE(parsed.assets.size() == 1);
    CHECK(parsed.assets[0].products.size() == 1);
    CHECK(asset::late_probe_found() == 1);
    CHECK(asset::late_probe_accepted() == 1);
    CHECK(registry.missing_products().empty());
}

TEST_CASE(asset_registry_late_probe_recovers_late_product) {
    TemporaryDirectory root("late-product");
    {
        LateProbeGate gate(false);
        asset::AssetRegistry baseline;
        std::string error;
        REQUIRE(baseline.mount_directory(root.path, 0, "", &error));
        CHECK(!baseline.contains("props/late.bin"));
    }

    LateProbeGate gate(true);
    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root.path, 0, "", &error)); // still an empty snapshot
    const std::vector<u8> bytes = bytes_of("late product bytes");
    write_bytes(root.path / "props" / "late.bin", std::span<const u8>(bytes));

    CHECK(registry.contains("props/late.bin"));
    CHECK(asset::late_probe_count() == 1);
    const asset::AssetBlobHandle blob = registry.resolve("props/late.bin", &error);
    REQUIRE(blob != nullptr);
    CHECK(blob->bytes == bytes);
    CHECK(registry.missing_products().empty());
    CHECK(asset::late_probe_count() == 1);
    CHECK(asset::late_probe_found() == 1);
    CHECK(asset::late_probe_accepted() == 1);

    const asset::AssetBlobHandle cached = registry.resolve("props/late.bin", &error);
    REQUIRE(cached != nullptr);
    CHECK(cached.get() == blob.get());
    CHECK(asset::late_probe_count() == 1);
}

TEST_CASE(asset_registry_late_probe_rejects_malformed_paths) {
    LateProbeGate gate(true);
    TemporaryDirectory outer("late-malformed");
    const std::filesystem::path root = outer.path / "mounted";
    std::filesystem::create_directories(root);
    write_bytes(outer.path / "escape.bin", std::span<const u8>(bytes_of("do not find me")));
    const std::string absolute = (root / "absent.bin").lexically_normal().generic_string();

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_directory(root, 0, "", &error));

    const std::string_view malformed[] = {"", "../escape.bin", absolute.c_str(), "/absolute.bin"};
    for (const std::string_view key : malformed) {
        CHECK(!registry.contains(key));
        CHECK(registry.resolve(key, &error) == nullptr);
    }
    CHECK(asset::late_probe_count() == 0);
    CHECK(asset::late_probe_found() == 0);
    CHECK(asset::late_probe_accepted() == 0);
    CHECK(registry.missing_products().empty());
}

TEST_CASE(asset_registry_late_probe_pak_mount_is_final) {
    LateProbeGate gate(true);
    TemporaryDirectory root("late-pak-final");
    const asset::PakBuildResult pak = make_pak("props/present.bin", "present", "pak present bytes");
    REQUIRE(!pak.bytes.empty());
    const std::filesystem::path pak_path = root.path / "cooked.whalepak";
    write_bytes(pak_path, std::span<const u8>(pak.bytes));
    // The missing key exists as a loose file on disk, but no loose source is
    // mounted: a pak-only view stays final.
    write_bytes(root.path / "props" / "absent.bin", std::span<const u8>(bytes_of("loose bytes")));

    asset::AssetRegistry registry;
    std::string error;
    REQUIRE(registry.mount_pak(pak_path, 0, &error));
    CHECK(registry.contains("props/present.bin"));
    CHECK(!registry.contains("props/absent.bin"));
    CHECK(registry.resolve("props/absent.bin", &error) == nullptr);
    CHECK(asset::late_probe_count() == 0);
    CHECK(asset::late_probe_found() == 0);
}

TEST_CASE(asset_registry_late_probe_after_publish_does_not_duplicate) {
    LateProbeGate gate(true);
    TemporaryDirectory root("late-publish");
    const std::vector<u8> first = bytes_of("first watched bytes");
    const std::vector<u8> changed = bytes_of("second watched bytes");
    const std::vector<u8> late = bytes_of("late probed bytes");
    const std::vector<u8> manifest =
        make_manifest("watched", "props/watched.bin", std::span<const u8>(first));
    write_bytes(root.path / "props" / "watched.bin", std::span<const u8>(first));
    write_bytes(root.path / "manifest.whalebin", std::span<const u8>(manifest));

    asset::ContentManagerConfig config;
    asset::ContentMount mount;
    mount.path = root.path;
    mount.watch = true;
    config.mounts.push_back(mount);
    config.hash_every_poll = true;

    asset::ContentManager content;
    std::string error;
    REQUIRE(content.open(config, &error));
    REQUIRE(content.watching());

    const asset::AssetBlobHandle initial = content.resolve("props/watched.bin", &error);
    REQUIRE(initial != nullptr);
    CHECK(initial->bytes == first);

    write_bytes(root.path / "props" / "watched.bin", std::span<const u8>(changed));
    const std::vector<asset::AssetEvent> events = content.poll();
    bool published = false;
    for (const asset::AssetEvent& event : events) {
        if (event.kind == asset::AssetEventKind::Product && event.path == "props/watched.bin" &&
            event.blob != nullptr) {
            published = true;
        }
    }
    REQUIRE(published);
    const asset::AssetBlobHandle after_publish = content.resolve("props/watched.bin", &error);
    REQUIRE(after_publish != nullptr);
    CHECK(after_publish->bytes == changed);
    CHECK(asset::late_probe_count() == 0);

    const u64 generation_before = content.generation();
    write_bytes(root.path / "props" / "late.bin", std::span<const u8>(late));
    const asset::AssetBlobHandle probed = content.resolve("props/late.bin", &error);
    REQUIRE(probed != nullptr);
    CHECK(probed->bytes == late);
    CHECK(asset::late_probe_accepted() == 1);
    CHECK(asset::late_probe_count() == 1);
    CHECK(content.generation() == generation_before + 1);

    const asset::AssetBlobHandle again = content.resolve("props/late.bin", &error);
    REQUIRE(again != nullptr);
    CHECK(again.get() == probed.get());
    CHECK(asset::late_probe_count() == 1);
    CHECK(asset::late_probe_accepted() == 1);
    CHECK(content.missing_products().empty());
}
