#include "whale/asset/Delta.h"
#include "whale/asset/AssetRegistry.h"
#include "whale/asset/ContentManager.h"
#include "whale/asset/LayeredPak.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/Patch.h"
#include "whale/asset/PatchManifest.h"
#include "whale/asset/PatchStore.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <atomic>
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

std::vector<u8> bytes_of(std::string_view text) {
    return std::vector<u8>(text.begin(), text.end());
}

std::vector<u8> pattern_bytes(usize size, u8 seed, u8 salt = 0) {
    std::vector<u8> bytes(size);
    // Small LCG: deterministic but high-entropy enough that a full repack is
    // visibly larger than a one-region delta.
    u32 state = static_cast<u32>(seed) * 2654435761u + static_cast<u32>(salt) * 40503u + 1u;
    for (usize index = 0; index < size; ++index) {
        state = state * 1664525u + 1013904223u;
        bytes[index] = static_cast<u8>(state >> 24);
    }
    return bytes;
}

bool write_bytes(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), code);
        if (code) {
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

bool write_text(const std::filesystem::path& path, std::string_view text) {
    return write_bytes(path, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()));
}

std::vector<u8> read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
    }
    return bytes;
}

std::filesystem::path unique_directory(const char* label) {
    static std::atomic<unsigned long long> counter{0};
    std::error_code code;
    const std::filesystem::path directory =
        test::process_temp_directory("whale_p2") /
        (std::string(label) + "_" + std::to_string(++counter));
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

asset::PakBuildEntry make_entry(const std::string& path, const asset::AssetId& id, asset::ProductKind kind,
                                u32 sub, std::vector<u8> bytes, const std::vector<u8>& delta_base = {},
                                bool compress = false, u32 align = 0) {
    asset::PakBuildEntry entry;
    entry.path = path;
    entry.id = id;
    entry.kind = kind;
    entry.sub = sub;
    entry.bytes = std::move(bytes);
    entry.delta_base = delta_base;
    entry.compress = compress;
    entry.align = align;
    return entry;
}

struct ProductSpec {
    const char* asset_name;
    const char* asset_source;
    const char* product_path;
    asset::ProductKind kind;
    u32 sub;
    std::vector<u8> bytes;
};

void add_asset(asset::CookedManifest& manifest, const ProductSpec& spec) {
    asset::ManifestAsset asset;
    asset.id = asset::make_asset_id(spec.asset_name);
    asset.name = spec.asset_name;
    asset.source = spec.asset_source;
    asset.source_size = spec.bytes.size();
    asset.source_hash = asset::hash128(spec.bytes);
    asset.importer = "test";
    asset.importer_version = 1;
    asset::ProductInfo product;
    product.kind = spec.kind;
    product.sub = spec.sub;
    product.size = spec.bytes.size();
    product.hash = asset::hash128(spec.bytes);
    product.path = spec.product_path;
    asset.products.push_back(std::move(product));
    manifest.assets.push_back(std::move(asset));
}

asset::CookedManifest make_manifest(std::span<const ProductSpec> specs, bool new_version) {
    asset::CookedManifest manifest;
    manifest.package = "p2-fixture";
    manifest.platform = "windows-x64";
    manifest.profile = "default";
    manifest.cooker = new_version ? "test-p2-v2" : "test-p2-v1";
    for (const ProductSpec& spec : specs) {
        add_asset(manifest, spec);
    }
    return manifest;
}

std::vector<asset::PakBuildEntry> product_entries(std::span<const ProductSpec> specs,
                                                  const asset::CookedManifest& manifest,
                                                  bool compress) {
    std::vector<asset::PakBuildEntry> entries;
    for (const ProductSpec& spec : specs) {
        const asset::ManifestAsset* source = asset::find_asset(manifest, asset::make_asset_id(spec.asset_name));
        if (source == nullptr) {
            continue;
        }
        const asset::ProductInfo* product =
            asset::find_product(*source, spec.kind, spec.sub);
        if (product == nullptr) {
            continue;
        }
        entries.push_back(make_entry(product->path, source->id, product->kind, product->sub, spec.bytes,
                                     {}, compress));
    }
    return entries;
}

struct PatchFixture {
    std::filesystem::path root;
    std::filesystem::path base_pak;
    std::filesystem::path patch_pak;
    std::filesystem::path patch_manifest;
    asset::CookedManifest base_manifest;
    asset::CookedManifest new_manifest;
    std::vector<u8> old_mesh;
    std::vector<u8> new_mesh;
    std::vector<u8> keep_bytes;
    std::vector<u8> added_bytes;
    u64 base_build_id = 0;
    asset::PatchBuildResult build;
};

bool build_fixture(const std::filesystem::path& root, PatchFixture& fixture, std::string* error) {
    fixture.root = root;
    fixture.old_mesh = pattern_bytes(65536, 3);
    fixture.new_mesh = fixture.old_mesh;
    for (usize index = 1024; index < 2048; ++index) {
        fixture.new_mesh[index] = static_cast<u8>(fixture.new_mesh[index] ^ 0x5A);
    }
    fixture.keep_bytes = pattern_bytes(8192, 9);
    fixture.added_bytes = pattern_bytes(1024, 21);

    const ProductSpec base_specs[] = {
        {"cube", "cube.gltf", "content/cube.kmesh", asset::ProductKind::Mesh, 0, fixture.old_mesh},
        {"keep", "keep.png", "content/keep.ktx", asset::ProductKind::Texture, 1, fixture.keep_bytes},
        {"old-font", "old.font", "content/old.elf", asset::ProductKind::Font, 0, pattern_bytes(2048, 5)},
    };
    const ProductSpec new_specs[] = {
        {"cube", "cube.gltf", "content/cube.kmesh", asset::ProductKind::Mesh, 0, fixture.new_mesh},
        {"keep", "keep.png", "content/keep.ktx", asset::ProductKind::Texture, 1, fixture.keep_bytes},
        {"new-mesh", "new.gltf", "content/new.kmesh", asset::ProductKind::Mesh, 0, fixture.added_bytes},
    };
    fixture.base_manifest = make_manifest(base_specs, false);
    fixture.new_manifest = make_manifest(new_specs, true);

    const std::filesystem::path v1 = root / "v1";
    const std::filesystem::path v2 = root / "v2";
    const std::vector<u8> base_manifest_bytes = asset::encode_manifest(fixture.base_manifest, error);
    const std::vector<u8> new_manifest_bytes = asset::encode_manifest(fixture.new_manifest, error);
    if (base_manifest_bytes.empty() || new_manifest_bytes.empty()) {
        return false;
    }
    if (!write_bytes(v1 / "manifest.whalebin", base_manifest_bytes) ||
        !write_bytes(v2 / "manifest.whalebin", new_manifest_bytes)) {
        *error = "failed to write manifests";
        return false;
    }
    for (const ProductSpec& spec : base_specs) {
        if (!write_bytes(v1 / spec.product_path, spec.bytes)) {
            *error = "failed to write base product";
            return false;
        }
    }
    if (!write_bytes(v2 / "content/cube.kmesh", fixture.new_mesh) ||
        !write_bytes(v2 / "content/new.kmesh", fixture.added_bytes)) {
        *error = "failed to write v2 products";
        return false;
    }

    std::vector<asset::PakBuildEntry> base_entries =
        product_entries(base_specs, fixture.base_manifest, true);
    asset::PakBuildEntry manifest_entry;
    manifest_entry.path = "manifest.whalebin";
    manifest_entry.bytes = base_manifest_bytes;
    base_entries.push_back(std::move(manifest_entry));
    fixture.base_pak = root / "base.whalepak";
    if (!asset::write_pak(fixture.base_pak, base_entries, {}, error)) {
        return false;
    }
    asset::PakReader base_reader;
    if (!base_reader.open(fixture.base_pak, error)) {
        return false;
    }
    fixture.base_build_id = base_reader.build_id();

    asset::PatchBuildConfig config;
    config.base_layers = {fixture.base_pak};
    config.new_content = v2;
    config.options.compress = true;
    config.options.zstd_level = 3;
    fixture.build = asset::build_patch(config);
    if (!fixture.build.ok) {
        *error = fixture.build.error;
        return false;
    }
    fixture.patch_pak = root / "patch-1.whalepak";
    fixture.patch_manifest = root / "patch-1.whalebin";
    if (!asset::write_patch(fixture.patch_pak, fixture.patch_manifest, fixture.build, error)) {
        return false;
    }
    return true;
}

bool copy_file_to(const std::filesystem::path& source, const std::filesystem::path& destination,
                  std::string* error) {
    std::error_code code;
    std::filesystem::create_directories(destination.parent_path(), code);
    std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing,
                               code);
    if (code) {
        *error = "failed to copy " + source.string() + ": " + code.message();
        return false;
    }
    return true;
}

} // namespace

TEST_CASE(delta_codec_round_trips_and_rejects_wrong_base) {
    const std::vector<u8> old_bytes = pattern_bytes(1 << 16, 1);
    std::vector<u8> new_bytes = old_bytes;
    for (usize index = 200; index < 4000; ++index) {
        new_bytes[index] = static_cast<u8>(new_bytes[index] + 1);
    }

    std::string error;
    std::vector<u8> delta;
    REQUIRE(asset::make_delta(old_bytes, new_bytes, 5, delta, &error));
    REQUIRE(delta.size() > asset::kDeltaHeaderSize);

    asset::DeltaInfo info;
    REQUIRE(asset::parse_delta_header(delta, info, &error));
    CHECK(info.base_size == old_bytes.size());
    CHECK(info.raw_size == new_bytes.size());
    CHECK(info.base_hash == asset::hash128(old_bytes));
    CHECK(info.payload_size == delta.size() - asset::kDeltaHeaderSize);

    std::vector<u8> decoded;
    REQUIRE(asset::apply_delta(old_bytes, delta, decoded, &error));
    CHECK(decoded == new_bytes);

    std::vector<u8> again;
    REQUIRE(asset::make_delta(old_bytes, new_bytes, 5, again, &error));
    CHECK(again == delta);

    std::vector<u8> wrong_base = old_bytes;
    wrong_base[0] ^= 0xFF;
    CHECK(!asset::apply_delta(wrong_base, delta, decoded, &error));
    CHECK(error.find("base") != std::string::npos);

    std::vector<u8> corrupt = delta;
    corrupt[asset::kDeltaHeaderSize + 3] ^= 0x01;
    CHECK(!asset::apply_delta(old_bytes, corrupt, decoded, &error));

    // An empty new product is a valid delta result and decodes to zero bytes.
    std::vector<u8> empty_delta;
    REQUIRE(asset::make_delta(old_bytes, {}, 3, empty_delta, &error));
    REQUIRE(asset::apply_delta(old_bytes, empty_delta, decoded, &error));
    CHECK(decoded.empty());

    CHECK(!asset::make_delta(old_bytes, new_bytes, 0, delta, &error));
    CHECK(!asset::parse_delta_header(std::span<const u8>(), info, &error));
}

TEST_CASE(pak_delta_entries_require_the_exact_base) {
    const std::vector<u8> old_bytes = pattern_bytes(32768, 2);
    std::vector<u8> new_bytes = old_bytes;
    for (usize index = 100; index < 3000; ++index) {
        new_bytes[index] = static_cast<u8>(new_bytes[index] ^ 0x3C);
    }

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("content/mesh.kmesh", asset::make_asset_id("cube"),
                                 asset::ProductKind::Mesh, 0, new_bytes, old_bytes, true));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    CHECK(reader.minor() == asset::kPakMinor);
    const asset::PakEntry* entry = reader.find("content/mesh.kmesh");
    REQUIRE(entry != nullptr);
    CHECK(entry->codec == asset::PakCodec::ZstdDelta);
    CHECK(reader.has_delta_entries());

    std::vector<u8> bytes;
    CHECK(!reader.read(*entry, bytes, &error));
    CHECK(error.find("delta") != std::string::npos);
    CHECK(!reader.verify(&error));
    CHECK(error.find("delta") != std::string::npos);

    REQUIRE(reader.read_with_base(*entry, old_bytes, bytes, &error));
    CHECK(bytes == new_bytes);

    std::vector<u8> wrong_base = old_bytes;
    wrong_base[7] ^= 0xFF;
    CHECK(!reader.read_with_base(*entry, wrong_base, bytes, &error));

    // A delta that does not shrink the product falls back to a complete blob.
    std::vector<asset::PakBuildEntry> fallback;
    fallback.push_back(make_entry("content/tiny.bin", asset::make_asset_id("tiny"),
                                  asset::ProductKind::Mesh, 0, bytes_of("x"),
                                  pattern_bytes(1024, 8), true));
    const asset::PakBuildResult tiny = asset::build_pak(fallback, {}, &error);
    REQUIRE(!tiny.bytes.empty());
    REQUIRE(reader.open(tiny.bytes, &error));
    entry = reader.find("content/tiny.bin");
    REQUIRE(entry != nullptr);
    CHECK(entry->codec == asset::PakCodec::None);
    REQUIRE(reader.read(*entry, bytes, &error));
    CHECK(bytes == bytes_of("x"));
}

TEST_CASE(layered_pak_overrides_adds_and_removes) {
    const std::vector<u8> old_a = pattern_bytes(8192, 4);
    std::vector<u8> new_a = old_a;
    for (usize index = 40; index < 800; ++index) {
        new_a[index] = static_cast<u8>(new_a[index] + 3);
    }
    const std::vector<u8> old_b = bytes_of("old b");
    const std::vector<u8> keep = bytes_of("keep");

    std::vector<asset::PakBuildEntry> base_entries;
    base_entries.push_back(make_entry("content/a.bin", asset::make_asset_id("a"), asset::ProductKind::Mesh, 0,
                                      old_a));
    base_entries.push_back(make_entry("content/b.bin", asset::make_asset_id("b"), asset::ProductKind::Mesh, 0,
                                      old_b));
    base_entries.push_back(make_entry("content/keep.bin", asset::make_asset_id("keep"),
                                      asset::ProductKind::Mesh, 0, keep));
    std::string error;
    const asset::PakBuildResult base = asset::build_pak(base_entries, {}, &error);
    REQUIRE(!base.bytes.empty());

    std::vector<asset::PakBuildEntry> patch_entries;
    patch_entries.push_back(make_entry("content/a.bin", asset::make_asset_id("a"), asset::ProductKind::Mesh, 0,
                                       new_a, old_a));
    patch_entries.push_back(make_entry("content/c.bin", asset::make_asset_id("c"), asset::ProductKind::Mesh, 0,
                                       bytes_of("new c")));
    const asset::PakBuildResult patch = asset::build_pak(patch_entries, {}, &error);
    REQUIRE(!patch.bytes.empty());

    const std::vector<std::string> removals = {"content/b.bin"};
    asset::LayeredPak layered;
    REQUIRE(layered.add_layer(base.bytes, {}, &error));
    REQUIRE(layered.add_layer(patch.bytes, removals, &error));
    CHECK(layered.layer_count() == 2);
    CHECK(layered.layer_build_id(0) == base.build_id);
    CHECK(layered.layer_build_id(1) == patch.build_id);

    std::vector<u8> bytes;
    REQUIRE(layered.read("content/a.bin", bytes, &error));
    CHECK(bytes == new_a);
    REQUIRE(layered.read("content/c.bin", bytes, &error));
    CHECK(bytes == bytes_of("new c"));
    REQUIRE(layered.read("content/keep.bin", bytes, &error));
    CHECK(bytes == keep);
    CHECK(layered.find("content/b.bin") == nullptr);
    CHECK(layered.removed("content/b.bin"));
    CHECK(layered.find(asset::make_asset_id("b"), asset::ProductKind::Mesh, 0) == nullptr);
    CHECK(!layered.read("content/b.bin", bytes, &error));
    CHECK(layered.verify(&error));

    // The runtime registry can consume the merged view as one source.
    asset::AssetRegistry registry;
    REQUIRE(registry.mount_layered_pak(std::move(layered), 0, &error));
    const asset::AssetBlobHandle blob = registry.resolve("content/a.bin", &error);
    REQUIRE(blob != nullptr);
    CHECK(blob->bytes == new_a);
    CHECK(registry.resolve("content/b.bin", &error) == nullptr);
    CHECK(registry.contains("content/keep.bin"));

    // A delta layer without its base cannot resolve.
    asset::LayeredPak orphan;
    const std::vector<std::string> no_removals;
    REQUIRE(orphan.add_layer(patch.bytes, no_removals, &error));
    CHECK(!orphan.read("content/a.bin", bytes, &error));
    CHECK(error.find("base") != std::string::npos);
}

TEST_CASE(layered_pak_moves_an_identity_to_a_new_path_consistently) {
    const auto moved = asset::make_asset_id("moved");
    std::vector<asset::PakBuildEntry> base_entries;
    base_entries.push_back(make_entry("content/old.bin", moved, asset::ProductKind::Mesh, 0,
                                      bytes_of("old body")));
    base_entries.push_back(make_entry("content/keep.bin", asset::make_asset_id("keep"),
                                      asset::ProductKind::Mesh, 0, bytes_of("keep")));
    std::string error;
    const asset::PakBuildResult base = asset::build_pak(base_entries, {}, &error);
    REQUIRE(!base.bytes.empty());

    std::vector<asset::PakBuildEntry> moved_entries;
    moved_entries.push_back(make_entry("content/new.bin", moved, asset::ProductKind::Mesh, 0,
                                       bytes_of("new body")));
    const asset::PakBuildResult moved_layer = asset::build_pak(moved_entries, {}, &error);
    REQUIRE(!moved_layer.bytes.empty());

    asset::LayeredPak layered;
    REQUIRE(layered.add_layer(base.bytes, {}, &error));
    REQUIRE(layered.add_layer(moved_layer.bytes, {}, &error));

    // The old path must disappear with the identity, so path and id lookups
    // both resolve to the new entry.
    CHECK(layered.find("content/old.bin") == nullptr);
    const asset::PakEntry* by_path = layered.find("content/new.bin");
    REQUIRE(by_path != nullptr);
    const asset::PakEntry* by_id = layered.find(moved, asset::ProductKind::Mesh, 0);
    REQUIRE(by_id != nullptr);
    CHECK(by_id->path == "content/new.bin");
    CHECK(by_id == by_path);

    std::vector<u8> bytes;
    CHECK(!layered.read("content/old.bin", bytes, &error));
    REQUIRE(layered.read("content/new.bin", bytes, &error));
    CHECK(bytes == bytes_of("new body"));
    REQUIRE(layered.read("content/keep.bin", bytes, &error));
    CHECK(bytes == bytes_of("keep"));
    CHECK(layered.verify(&error));
}

TEST_CASE(patch_manifest_chain_round_trips_and_rejects_breaks) {
    asset::PatchManifest first;
    first.sequence = 1;
    first.base_build_id = 0x1111;
    first.pak_build_id = 0x2222;
    first.pak_digest = asset::hash128("pak one");
    first.package = "game";
    first.platform = "windows-x64";
    asset::PatchChange change;
    change.path = "content/a.kmesh";
    change.id = asset::make_asset_id("a");
    change.kind = asset::ProductKind::Mesh;
    change.raw_size = 10;
    change.product_hash = asset::hash128("new a");
    change.delta = true;
    first.changes.push_back(change);

    std::string error;
    const std::vector<u8> first_bytes = asset::encode_patch_manifest(first, &error);
    REQUIRE(!first_bytes.empty());
    CHECK(first.chain_hash != asset::Hash128{});

    asset::PatchManifest parsed;
    REQUIRE(asset::parse_patch_manifest(first_bytes, parsed, &error));
    CHECK(parsed.sequence == 1);
    CHECK(parsed.base_build_id == 0x1111);
    CHECK(parsed.pak_build_id == 0x2222);
    CHECK(parsed.chain_hash == first.chain_hash);
    REQUIRE(parsed.changes.size() == 1);
    CHECK(parsed.changes[0].delta);
    CHECK(parsed.changes[0].product_hash == asset::hash128("new a"));

    asset::PatchManifest second;
    second.sequence = 2;
    second.base_build_id = first.pak_build_id;
    second.pak_build_id = 0x3333;
    second.pak_digest = asset::hash128("pak two");
    second.parent_chain_hash = first.chain_hash;
    second.package = first.package;
    second.platform = first.platform;
    asset::PatchRemoval removal;
    removal.path = "content/old.elf";
    removal.id = asset::make_asset_id("old");
    removal.kind = asset::ProductKind::Font;
    second.removals.push_back(removal);
    const std::vector<u8> second_bytes = asset::encode_patch_manifest(second, &error);
    REQUIRE(!second_bytes.empty());
    asset::PatchManifest parsed_second;
    REQUIRE(asset::parse_patch_manifest(second_bytes, parsed_second, &error));

    const std::vector<asset::PatchManifest> chain = {parsed, parsed_second};
    CHECK(asset::validate_patch_chain(chain, 0x1111, &error));
    CHECK(!asset::validate_patch_chain(chain, 0x9999, &error));

    std::vector<asset::PatchManifest> bad = chain;
    bad[1].parent_chain_hash = asset::Hash128{};
    CHECK(!asset::validate_patch_chain(bad, 0x1111, &error));

    bad = chain;
    bad[1].sequence = 3;
    CHECK(!asset::validate_patch_chain(bad, 0x1111, &error));

    bad = chain;
    bad[1].base_build_id = 0x4444;
    CHECK(!asset::validate_patch_chain(bad, 0x1111, &error));

    std::vector<u8> corrupt = second_bytes;
    corrupt.back() ^= 0x01;
    CHECK(!asset::parse_patch_manifest(corrupt, parsed_second, &error));

    asset::PatchManifest duplicate;
    duplicate.sequence = 1;
    duplicate.package = "game";
    duplicate.platform = "windows";
    duplicate.changes.push_back(change);
    asset::PatchChange same_path = change;
    same_path.id = asset::make_asset_id("b");
    duplicate.changes.push_back(same_path);
    CHECK(asset::encode_patch_manifest(duplicate, &error).empty());

    asset::PatchManifest escape;
    escape.sequence = 1;
    escape.package = "game";
    escape.platform = "windows";
    asset::PatchChange escaped_change = change;
    escaped_change.path = "../escape.kmesh";
    escape.changes.push_back(escaped_change);
    CHECK(asset::encode_patch_manifest(escape, &error).empty());
}

TEST_CASE(layered_pak_rejects_bad_removals_without_changing_the_archive) {
    std::string error;
    std::vector<asset::PakBuildEntry> base_entries;
    base_entries.push_back(make_entry("content/a.bin", asset::make_asset_id("a"),
                                      asset::ProductKind::Mesh, 0, bytes_of("old a")));
    base_entries.push_back(make_entry("content/b.bin", asset::make_asset_id("b"),
                                      asset::ProductKind::Mesh, 0, bytes_of("old b")));
    const asset::PakBuildResult base = asset::build_pak(base_entries, {}, &error);
    REQUIRE(base.bytes.size() >= asset::kPakHeaderSize);

    std::vector<asset::PakBuildEntry> patch_entries;
    patch_entries.push_back(make_entry("content/a.bin", asset::make_asset_id("a"),
                                       asset::ProductKind::Mesh, 0, bytes_of("new a")));
    patch_entries.push_back(make_entry("content/c.bin", asset::make_asset_id("c"),
                                       asset::ProductKind::Mesh, 0, bytes_of("new c")));
    const asset::PakBuildResult patch = asset::build_pak(patch_entries, {}, &error);
    REQUIRE(patch.bytes.size() >= asset::kPakHeaderSize);

    asset::LayeredPak layered;
    REQUIRE(layered.add_layer(base.bytes, {}, &error));

    // A rejected tombstone list must not merge the layer first.
    const std::vector<std::string> escaped = {"../escape.bin"};
    error.clear();
    CHECK(!layered.add_layer(patch.bytes, escaped, &error));
    CHECK(!error.empty());
    CHECK(layered.layer_count() == 1u);
    std::vector<u8> bytes;
    REQUIRE(layered.read("content/a.bin", bytes, &error));
    CHECK(bytes == bytes_of("old a"));
    CHECK(layered.find("content/c.bin") == nullptr);

    // A layer cannot both provide and remove the same path.
    const std::vector<std::string> conflicted = {"content/c.bin"};
    error.clear();
    CHECK(!layered.add_layer(patch.bytes, conflicted, &error));
    CHECK(layered.layer_count() == 1u);
    CHECK(layered.find("content/c.bin") == nullptr);

    const std::vector<std::string> removals = {"content/b.bin"};
    REQUIRE(layered.add_layer(patch.bytes, removals, &error));
    CHECK(layered.layer_count() == 2u);
    CHECK(layered.find("content/b.bin") == nullptr);
    CHECK(layered.removed("content/b.bin"));
    CHECK(layered.removed("content\\b.bin"));
    REQUIRE(layered.read("content/c.bin", bytes, &error));
    CHECK(bytes == bytes_of("new c"));
}

TEST_CASE(patch_manifest_accepts_glint_cards_products) {
    asset::PatchManifest manifest;
    manifest.sequence = 1;
    manifest.package = "game";
    manifest.platform = "windows-x64";
    asset::PatchChange change;
    change.path = "glint/cube.kcards";
    change.id = asset::make_asset_id("cube_cards");
    change.kind = asset::ProductKind::GlintCards;
    change.raw_size = 512;
    change.product_hash = asset::hash128("card placement");
    manifest.changes.push_back(change);
    asset::PatchRemoval removal;
    removal.path = "glint/old.kcards";
    removal.id = asset::make_asset_id("old_cards");
    removal.kind = asset::ProductKind::GlintCards;
    manifest.removals.push_back(removal);

    std::string error;
    const std::vector<u8> bytes = asset::encode_patch_manifest(manifest, &error);
    REQUIRE(!bytes.empty());
    asset::PatchManifest parsed;
    REQUIRE(asset::parse_patch_manifest(bytes, parsed, &error));
    REQUIRE(parsed.changes.size() == 1u);
    CHECK(parsed.changes[0].kind == asset::ProductKind::GlintCards);
    REQUIRE(parsed.removals.size() == 1u);
    CHECK(parsed.removals[0].kind == asset::ProductKind::GlintCards);
}

TEST_CASE(patch_build_skips_unchanged_products_and_uses_deltas) {
    TemporaryDirectory temp("patch_build");
    PatchFixture fixture;
    std::string error;
    REQUIRE(build_fixture(temp.path, fixture, &error));

    CHECK(fixture.build.added_products == 1);
    CHECK(fixture.build.updated_products >= 1);
    CHECK(fixture.build.delta_products >= 1);
    CHECK(fixture.build.removed_products == 1);
    CHECK(fixture.build.manifest.sequence == 1);
    CHECK(fixture.build.manifest.base_build_id == fixture.base_build_id);
    CHECK(fixture.build.manifest.parent_chain_hash == asset::Hash128{});
    CHECK(fixture.build.manifest.package == "p2-fixture");

    asset::PakReader patch_reader;
    REQUIRE(patch_reader.open(fixture.patch_pak, &error));
    CHECK(patch_reader.build_id() == fixture.build.manifest.pak_build_id);
    CHECK(asset::hash128(read_bytes(fixture.patch_pak)) == fixture.build.manifest.pak_digest);
    CHECK(patch_reader.find("content/keep.ktx") == nullptr);
    CHECK(patch_reader.find("content/old.elf") == nullptr);
    const asset::PakEntry* cube = patch_reader.find("content/cube.kmesh");
    REQUIRE(cube != nullptr);
    CHECK(cube->codec == asset::PakCodec::ZstdDelta);
    CHECK(cube->hash == asset::hash128(fixture.new_mesh));

    asset::PatchManifest manifest;
    REQUIRE(asset::parse_patch_manifest(read_bytes(fixture.patch_manifest), manifest, &error));
    CHECK(manifest.chain_hash == fixture.build.manifest.chain_hash);
    REQUIRE(manifest.changes.size() == 3); // cube, new mesh, manifest.whalebin
    const asset::PatchChange* changed = asset::find_patch_change(manifest, "content/cube.kmesh");
    REQUIRE(changed != nullptr);
    CHECK(changed->delta);
    CHECK(changed->product_hash == asset::hash128(fixture.new_mesh));
    CHECK(asset::patch_removes_path(manifest, "content/old.elf"));

    const std::vector<std::string> removals = {"content/old.elf"};
    asset::LayeredPak layered;
    REQUIRE(layered.add_layer(fixture.base_pak, {}, &error));
    REQUIRE(layered.add_layer(fixture.patch_pak, removals, &error));
    CHECK(layered.verify(&error));

    std::vector<u8> bytes;
    REQUIRE(layered.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == fixture.new_mesh);
    REQUIRE(layered.read("content/keep.ktx", bytes, &error));
    CHECK(bytes == fixture.keep_bytes);
    REQUIRE(layered.read("content/new.kmesh", bytes, &error));
    CHECK(bytes == fixture.added_bytes);
    CHECK(!layered.read("content/old.elf", bytes, &error));

    asset::CookedManifest merged;
    REQUIRE(layered.read("manifest.whalebin", bytes, &error));
    REQUIRE(asset::parse_manifest(bytes, merged, &error));
    CHECK(merged.cooker == "test-p2-v2");
    CHECK(asset::find_asset(merged, asset::make_asset_id("new-mesh")) != nullptr);

    // A full repack of v2 is larger than the delta patch.
    std::vector<asset::PakBuildEntry> full_entries;
    const std::vector<u8> v2_manifest_bytes = read_bytes(temp.path / "v2" / "manifest.whalebin");
    full_entries.push_back(make_entry("content/cube.kmesh", asset::make_asset_id("cube"),
                                      asset::ProductKind::Mesh, 0, fixture.new_mesh, {}, true));
    full_entries.push_back(make_entry("content/keep.ktx", asset::make_asset_id("keep"),
                                      asset::ProductKind::Texture, 1, fixture.keep_bytes, {}, true));
    full_entries.push_back(make_entry("content/new.kmesh", asset::make_asset_id("new-mesh"),
                                      asset::ProductKind::Mesh, 0, fixture.added_bytes, {}, true));
    full_entries.push_back(make_entry("manifest.whalebin", {}, asset::ProductKind::Scene, 0, v2_manifest_bytes,
                                      {}, true));
    const asset::PakBuildResult full = asset::build_pak(full_entries, {}, &error);
    REQUIRE(!full.bytes.empty());
    CHECK(fixture.build.pak_bytes.size() < full.bytes.size());
}

TEST_CASE(patch_build_chains_a_second_patch) {
    TemporaryDirectory temp("patch_chain");
    PatchFixture fixture;
    std::string error;
    REQUIRE(build_fixture(temp.path, fixture, &error));

    std::vector<u8> third_mesh = fixture.new_mesh;
    for (usize index = 5000; index < 9000; ++index) {
        third_mesh[index] = static_cast<u8>(third_mesh[index] ^ 0x77);
    }
    const ProductSpec third_specs[] = {
        {"cube", "cube.gltf", "content/cube.kmesh", asset::ProductKind::Mesh, 0, third_mesh},
        {"keep", "keep.png", "content/keep.ktx", asset::ProductKind::Texture, 1, fixture.keep_bytes},
        {"new-mesh", "new.gltf", "content/new.kmesh", asset::ProductKind::Mesh, 0, fixture.added_bytes},
    };
    asset::CookedManifest third_manifest = make_manifest(third_specs, true);
    third_manifest.cooker = "test-p2-v3";
    const std::vector<u8> third_manifest_bytes = asset::encode_manifest(third_manifest, &error);
    REQUIRE(!third_manifest_bytes.empty());
    const std::filesystem::path v3 = temp.path / "v3";
    REQUIRE(write_bytes(v3 / "manifest.whalebin", third_manifest_bytes));
    REQUIRE(write_bytes(v3 / "content/cube.kmesh", third_mesh));

    asset::PatchBuildConfig config;
    config.base_layers = {fixture.base_pak, fixture.patch_pak};
    config.parent_patch_manifests = {fixture.patch_manifest};
    config.new_content = v3;
    const asset::PatchBuildResult second = asset::build_patch(config);
    CHECK(second.ok);
    if (!second.ok) {
        std::printf("second patch error: %s\n", second.error.c_str());
    }
    REQUIRE(second.ok);
    CHECK(second.manifest.sequence == 2);
    CHECK(second.manifest.base_build_id == fixture.build.manifest.pak_build_id);
    CHECK(second.manifest.parent_chain_hash == fixture.build.manifest.chain_hash);
    CHECK(second.added_products == 0);
    CHECK(second.updated_products >= 1);
    CHECK(second.delta_products >= 1);
    CHECK(second.removed_products == 0);

    const std::filesystem::path patch2_pak = temp.path / "patch-2.whalepak";
    const std::filesystem::path patch2_manifest = temp.path / "patch-2.whalebin";
    REQUIRE(asset::write_patch(patch2_pak, patch2_manifest, second, &error));

    asset::PatchManifest parsed_first;
    asset::PatchManifest parsed_second;
    REQUIRE(asset::parse_patch_manifest(read_bytes(fixture.patch_manifest), parsed_first, &error));
    REQUIRE(asset::parse_patch_manifest(read_bytes(patch2_manifest), parsed_second, &error));
    const std::vector<asset::PatchManifest> chain = {parsed_first, parsed_second};
    CHECK(asset::validate_patch_chain(chain, fixture.base_build_id, &error));

    asset::LayeredPak layered;
    REQUIRE(layered.add_layer(fixture.base_pak, {}, &error));
    const std::vector<std::string> first_removals = {"content/old.elf"};
    REQUIRE(layered.add_layer(fixture.patch_pak, first_removals, &error));
    REQUIRE(layered.add_layer(patch2_pak, {}, &error));
    CHECK(layered.verify(&error));
    std::vector<u8> bytes;
    REQUIRE(layered.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == third_mesh);
    REQUIRE(layered.read("content/keep.ktx", bytes, &error));
    CHECK(bytes == fixture.keep_bytes);
    REQUIRE(layered.read("content/new.kmesh", bytes, &error));
    CHECK(bytes == fixture.added_bytes);
    CHECK(!layered.read("content/old.elf", bytes, &error));
}

TEST_CASE(patch_write_publishes_the_pak_before_the_manifest) {
    TemporaryDirectory temp("patch_write");
    PatchFixture fixture;
    std::string error;
    REQUIRE(build_fixture(temp.path, fixture, &error));

    // The manifest is the commit point. Keep a sentinel there and make the pak
    // path unwritable: the failed publish must leave the old manifest intact
    // rather than pointing at a pak that was never written.
    const std::filesystem::path manifest_path = temp.path / "published.whalebin";
    REQUIRE(write_text(manifest_path, "sentinel manifest"));
    const std::filesystem::path blocker = temp.path / "blocked";
    REQUIRE(write_text(blocker, "not a directory"));
    const std::filesystem::path pak_path = blocker / "patch.whalepak";

    error.clear();
    CHECK(!asset::write_patch(pak_path, manifest_path, fixture.build, &error));
    CHECK(!error.empty());
    CHECK(read_bytes(manifest_path) == bytes_of("sentinel manifest"));

    // The pak alone is a complete file, so the manifest write is the only
    // remaining failure point once the pak succeeds.
    const std::filesystem::path written_pak = temp.path / "written.whalepak";
    const std::filesystem::path written_manifest = temp.path / "blocked" / "published.whalebin";
    error.clear();
    CHECK(!asset::write_patch(written_pak, written_manifest, fixture.build, &error));
    CHECK(!error.empty());
    CHECK(read_bytes(written_pak) == fixture.build.pak_bytes);
}

TEST_CASE(patch_store_activates_atomically_and_rolls_back) {
    TemporaryDirectory temp("patch_store");
    PatchFixture fixture;
    std::string error;
    REQUIRE(build_fixture(temp.path, fixture, &error));

    const std::filesystem::path store_root = temp.path / "store";
    const std::filesystem::path v1 = store_root / "versions" / "v1";
    const std::filesystem::path v2 = store_root / "versions" / "v2";
    REQUIRE(copy_file_to(fixture.base_pak, v1 / "base.whalepak", &error));
    REQUIRE(copy_file_to(fixture.base_pak, v2 / "base.whalepak", &error));
    REQUIRE(copy_file_to(fixture.patch_pak, v2 / "patch-1.whalepak", &error));
    REQUIRE(copy_file_to(fixture.patch_manifest, v2 / "patch-1.whalebin", &error));

    asset::PatchStore store(store_root);
    asset::PatchVersion version_one;
    version_one.id = "v1";
    version_one.layers.push_back(asset::PatchLayerRef{"base.whalepak", {}});
    REQUIRE(store.add_version(version_one, &error));
    REQUIRE(store.activate("v1", &error));
    CHECK(store.active_version() == "v1");
    CHECK(store.previous_version().empty());
    CHECK(!store.rollback(&error)); // nothing to roll back to yet

    asset::LayeredPak layered;
    REQUIRE(store.open_active(layered, &error));
    std::vector<u8> bytes;
    REQUIRE(layered.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == fixture.old_mesh);
    REQUIRE(layered.read("content/old.elf", bytes, &error));
    CHECK(!layered.read("content/new.kmesh", bytes, &error));

    // Opening a version is not an append: a second open must be refused rather
    // than stacking the same layers onto the existing archive.
    const usize opened_layers = layered.layer_count();
    error.clear();
    CHECK(!store.open_active(layered, &error));
    CHECK(layered.layer_count() == opened_layers);
    CHECK(error.find("empty") != std::string::npos);
    REQUIRE(layered.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == fixture.old_mesh);

    asset::PatchVersion version_two;
    version_two.id = "v2";
    version_two.layers.push_back(asset::PatchLayerRef{"base.whalepak", {}});
    version_two.layers.push_back(asset::PatchLayerRef{"patch-1.whalepak", "patch-1.whalebin"});
    REQUIRE(store.add_version(version_two, &error));

    // A broken version is rejected without disturbing the active pointer.
    const std::filesystem::path broken = store_root / "versions" / "broken";
    REQUIRE(write_text(broken / "version.whalelist",
                       "WHALELAYERS\t1\nversion\tbroken\nlayer\tmissing.whalepak\t-\n"));
    CHECK(!store.activate("broken", &error));
    CHECK(store.active_version() == "v1");

    REQUIRE(store.activate("v2", &error));
    CHECK(store.active_version() == "v2");
    CHECK(store.previous_version() == "v1");

    asset::LayeredPak patched;
    REQUIRE(store.open_active(patched, &error));
    CHECK(patched.verify(&error));
    REQUIRE(patched.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == fixture.new_mesh);
    REQUIRE(patched.read("content/keep.ktx", bytes, &error));
    CHECK(bytes == fixture.keep_bytes);
    REQUIRE(patched.read("content/new.kmesh", bytes, &error));
    CHECK(bytes == fixture.added_bytes);
    CHECK(!patched.read("content/old.elf", bytes, &error));

    // A fresh store object sees the same active version, so the switch is
    // durable rather than in-memory state.
    asset::PatchStore reopened(store_root);
    CHECK(reopened.active_version() == "v2");

    REQUIRE(store.rollback(&error));
    CHECK(store.active_version() == "v1");
    CHECK(store.previous_version() == "v2");
    asset::LayeredPak rolled_back;
    REQUIRE(store.open_active(rolled_back, &error));
    REQUIRE(rolled_back.read("content/cube.kmesh", bytes, &error));
    CHECK(bytes == fixture.old_mesh);
    REQUIRE(rolled_back.read("content/old.elf", bytes, &error));
    CHECK(!rolled_back.read("content/new.kmesh", bytes, &error));

    // Rolling back again swaps forward, which is the same atomic operation.
    REQUIRE(store.rollback(&error));
    CHECK(store.active_version() == "v2");

    // ContentManager consumes the store as one layered mount, so the game's
    // cooked content path resolves the active version without knowing about
    // the individual paks or deltas.
    asset::ContentManagerConfig config;
    asset::ContentMount mount;
    mount.patch_store = store_root;
    config.mounts.push_back(mount);
    asset::ContentManager manager;
    REQUIRE(manager.open(config, &error));
    const asset::AssetBlobHandle blob = manager.resolve("content/cube.kmesh", &error);
    REQUIRE(blob != nullptr);
    CHECK(blob->bytes == fixture.new_mesh);
    const asset::CookedManifest active_manifest = manager.manifest();
    CHECK(active_manifest.cooker == "test-p2-v2");
}

TEST_CASE(patch_version_descriptors_reject_escapes) {
    asset::PatchVersion version;
    version.id = "v1";
    version.layers.push_back(asset::PatchLayerRef{"base.whalepak", {}});
    version.layers.push_back(asset::PatchLayerRef{"patch-1.whalepak", "patch-1.whalebin"});
    std::string error;
    const std::vector<u8> bytes = asset::encode_patch_version(version, &error);
    REQUIRE(!bytes.empty());
    asset::PatchVersion parsed;
    REQUIRE(asset::parse_patch_version(bytes, parsed, &error));
    CHECK(parsed.id == "v1");
    REQUIRE(parsed.layers.size() == 2);
    CHECK(parsed.layers[0].pak == "base.whalepak");
    CHECK(parsed.layers[0].patch_manifest.empty());
    CHECK(parsed.layers[1].patch_manifest == "patch-1.whalebin");

    asset::PatchVersion escape;
    escape.id = "v1";
    escape.layers.push_back(asset::PatchLayerRef{"../base.whalepak", {}});
    CHECK(asset::encode_patch_version(escape, &error).empty());

    asset::PatchVersion base_with_manifest;
    base_with_manifest.id = "v1";
    base_with_manifest.layers.push_back(asset::PatchLayerRef{"base.whalepak", "patch.whalebin"});
    CHECK(asset::encode_patch_version(base_with_manifest, &error).empty());

    asset::PatchVersion patch_without_manifest;
    patch_without_manifest.id = "v1";
    patch_without_manifest.layers.push_back(asset::PatchLayerRef{"base.whalepak", {}});
    patch_without_manifest.layers.push_back(asset::PatchLayerRef{"patch.whalepak", {}});
    CHECK(asset::encode_patch_version(patch_without_manifest, &error).empty());

    CHECK(!asset::valid_patch_version_id(".."));
    CHECK(!asset::valid_patch_version_id("a/b"));
    CHECK(asset::valid_patch_version_id("v1.2-rc_3"));

    CHECK(!asset::parse_patch_version(bytes_of("GARBAGE\n"), parsed, &error));
}
