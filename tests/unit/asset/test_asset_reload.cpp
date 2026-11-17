#include "whale/asset/AssetReloader.h"
#include "whale/asset/Manifest.h"
#include "test_framework.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

// The manifest encoder/parser already refuses malformed product paths
// (Manifest.cpp: normalize_pak_path), so the strict preflight is reachable in
// production only as defense in depth. This friend mirrors the reloader's
// intake call sites without widening its public API.
struct AssetReloaderTestAccess {
    static bool intake(AssetReloader& reloader, std::string_view key) {
        const std::string error = reloader.product_key_error(key);
        if (!error.empty()) {
            reloader.last_error_ = error;
            return false;
        }
        return true;
    }

    static std::filesystem::path resolve(const AssetReloader& reloader, std::string_view key) {
        return reloader.resolve_product(key);
    }
};

} // namespace whale::asset

namespace {

using namespace whale;

asset::AssetReloaderConfig make_config(const std::filesystem::path& root, bool strict) {
    asset::AssetReloaderConfig config;
    config.root = root;
    config.manifest = "manifest.whalebin";
    config.strict_product_paths = strict;
    return config;
}

std::filesystem::path unique_directory(const char* label) {
    static u32 counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("whale_m23_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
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

void write_bytes(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(file));
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    REQUIRE(static_cast<bool>(file));
}

std::vector<u8> make_manifest_bytes(const std::string& platform,
                                    const std::vector<u8>& product_bytes,
                                    const std::string& product_path = "meshes/cube.kmesh") {
    asset::CookedManifest manifest;
    manifest.package = "m23-test";
    manifest.platform = platform;
    manifest.profile = "test";
    manifest.cooker = "m23-test-1";

    asset::ManifestAsset cube;
    cube.id = asset::make_asset_id("cube");
    cube.name = "cube";
    cube.source = "cube.gltf";
    cube.source_size = 8;
    cube.source_hash = asset::hash128("cube-source");
    cube.importer = "gltf";
    cube.importer_version = 1;

    asset::ProductInfo product;
    product.kind = asset::ProductKind::Mesh;
    product.sub = 0;
    product.size = product_bytes.size();
    product.hash = asset::hash128(product_bytes);
    product.path = product_path;
    cube.products.push_back(product);

    manifest.assets.push_back(cube);
    return asset::encode_manifest(manifest);
}

struct Fixture {
    TemporaryDirectory root;
    std::vector<u8> product;
    std::string platform = "windows";

    explicit Fixture(const char* label) : root(label) {}

    void publish() {
        write_bytes(root.path / "meshes" / "cube.kmesh", product);
        write_bytes(root.path / "manifest.whalebin", make_manifest_bytes(platform, product));
    }
};

} // namespace

TEST_CASE(asset_reload_modified_product_fires_once) {
    Fixture fixture("modified");
    fixture.product = {'v', '1'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });

    std::string error;
    REQUIRE(reloader.open(&error));
    CHECK(reloader.is_open());
    CHECK(reloader.poll().empty());
    CHECK(manifest_calls == 0);
    CHECK(product_calls == 0);

    const asset::AssetBlobHandle before = reloader.product("meshes/cube.kmesh");
    REQUIRE(before != nullptr);
    CHECK(before->bytes == fixture.product);

    fixture.product = {'v', '2', '!'};
    write_bytes(fixture.root.path / "meshes" / "cube.kmesh", fixture.product);

    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == asset::AssetEventKind::Product);
    CHECK(events[0].path == "meshes/cube.kmesh");
    CHECK(!events[0].removed);
    CHECK(product_calls == 1);
    CHECK(manifest_calls == 0);

    const asset::AssetBlobHandle after = reloader.product("meshes/cube.kmesh");
    REQUIRE(after != nullptr);
    CHECK(after->bytes == fixture.product);
    CHECK(after->generation > before->generation);
    CHECK(after->hash == asset::hash128(fixture.product));

    CHECK(reloader.poll().empty());
    CHECK(product_calls == 1);
}

TEST_CASE(asset_reload_touch_without_content_change_is_silent) {
    Fixture fixture("touch");
    fixture.product = {'s', 'a', 'm', 'e'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    int product_calls = 0;
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());

    const std::filesystem::path product_path = fixture.root.path / "meshes" / "cube.kmesh";
    const auto original_time = std::filesystem::last_write_time(product_path);
    std::filesystem::last_write_time(product_path, original_time + std::chrono::seconds(5));

    CHECK(reloader.poll().empty());
    CHECK(product_calls == 0);

    // Rewriting identical bytes must not reload either, even though mtime and
    // the inode's write stamp changed.
    write_bytes(product_path, fixture.product);
    CHECK(reloader.poll().empty());
    CHECK(product_calls == 0);
}

TEST_CASE(asset_reload_manifest_change_reloads_products) {
    Fixture fixture("manifest");
    fixture.product = {'a'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());

    const asset::AssetBlobHandle before =
        reloader.product(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0);
    REQUIRE(before != nullptr);

    fixture.platform = "linux";
    fixture.product = {'b', 'b', 'b'};
    fixture.publish();

    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == asset::AssetEventKind::Manifest);
    CHECK(events[1].kind == asset::AssetEventKind::Product);
    CHECK(manifest_calls == 1);
    CHECK(product_calls == 1);
    CHECK(reloader.manifest().platform == "linux");
    CHECK(reloader.manifest_generation() == events[0].generation);

    const asset::AssetBlobHandle after =
        reloader.product(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0);
    REQUIRE(after != nullptr);
    CHECK(after->bytes == fixture.product);
    CHECK(after->generation == events[1].generation);
}

TEST_CASE(asset_reload_manifest_only_change_does_not_reload_unchanged_products) {
    Fixture fixture("manifest_only");
    fixture.product = {'k'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());

    fixture.platform = "linux";
    write_bytes(fixture.root.path / "manifest.whalebin",
                make_manifest_bytes(fixture.platform, fixture.product));

    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == asset::AssetEventKind::Manifest);
    CHECK(manifest_calls == 1);
    CHECK(product_calls == 0);
}

TEST_CASE(asset_reload_rapid_changes_are_coalesced) {
    Fixture fixture("burst");
    fixture.product = {'0'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    int product_calls = 0;
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());

    const std::filesystem::path product_path = fixture.root.path / "meshes" / "cube.kmesh";
    write_bytes(product_path, {'b', 'u', 'r', 's', 't', '-', '1'});
    write_bytes(product_path, {'b', 'u', 'r', 's', 't', '-', '2', '2'});
    write_bytes(product_path, {'b', 'u', 'r', 's', 't', '-', '3', '3', '3'});

    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == asset::AssetEventKind::Product);
    CHECK(product_calls == 1);

    const asset::AssetBlobHandle blob = reloader.product("meshes/cube.kmesh");
    REQUIRE(blob != nullptr);
    CHECK(blob->bytes == std::vector<u8>({'b', 'u', 'r', 's', 't', '-', '3', '3', '3'}));
    CHECK(reloader.poll().empty());
    CHECK(product_calls == 1);
}

TEST_CASE(asset_reload_retires_old_blob_but_keeps_consumer_handles_alive) {
    Fixture fixture("retire");
    fixture.product = {'o', 'l', 'd'};
    fixture.publish();

    // Both payloads are three bytes, so a coarse filesystem timestamp can hide the
    // rewrite from the size/mtime fast path. Hash every poll: the content hash still
    // differs and the reload is deterministic on every filesystem.
    asset::AssetReloader reloader(
        asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin", true});
    REQUIRE(reloader.open());

    const asset::AssetBlobHandle old_blob = reloader.product("meshes/cube.kmesh");
    REQUIRE(old_blob != nullptr);

    fixture.product = {'n', 'e', 'w'};
    write_bytes(fixture.root.path / "meshes" / "cube.kmesh", fixture.product);
    REQUIRE(reloader.poll().size() == 1);
    CHECK(reloader.retired_count() >= 1);
    CHECK(old_blob->bytes == std::vector<u8>({'o', 'l', 'd'}));

    reloader.retire();
    CHECK(reloader.retired_count() == 0);
    // A consumer that copied the handle still owns the old bytes.
    CHECK(old_blob->bytes == std::vector<u8>({'o', 'l', 'd'}));
    CHECK(reloader.product("meshes/cube.kmesh")->bytes == fixture.product);
}

TEST_CASE(asset_reload_product_removal_is_reported) {
    Fixture fixture("removed");
    fixture.product = {'x'};
    fixture.publish();

    asset::AssetReloader reloader(asset::AssetReloaderConfig{fixture.root.path, "manifest.whalebin"});
    REQUIRE(reloader.open());
    REQUIRE(reloader.product("meshes/cube.kmesh") != nullptr);

    std::error_code code;
    std::filesystem::remove(fixture.root.path / "meshes" / "cube.kmesh", code);
    REQUIRE(!code);

    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == asset::AssetEventKind::Product);
    CHECK(events[0].removed);
    CHECK(reloader.product("meshes/cube.kmesh") == nullptr);
}

TEST_CASE(asset_reload_strict_valid_product_is_contained_and_reloads) {
    Fixture fixture("strict_valid");
    fixture.product = {'v', '1'};
    const std::string key = "Game/Foo.bin";
    const std::filesystem::path product_file = fixture.root.path / "Game" / "Foo.bin";
    write_bytes(product_file, fixture.product);
    write_bytes(fixture.root.path / "manifest.whalebin",
                make_manifest_bytes(fixture.platform, fixture.product, key));

    asset::AssetReloader reloader(make_config(fixture.root.path, true));
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());

    CHECK(asset::AssetReloaderTestAccess::intake(reloader, key));
    CHECK(!asset::AssetReloaderTestAccess::resolve(reloader, key).empty());
    const asset::AssetBlobHandle before = reloader.product(key);
    REQUIRE(before != nullptr);
    const u64 generation = reloader.generation();
    CHECK(reloader.poll().empty());

    write_bytes(product_file, {'v', '2', '!'}); // size change defeats coarse mtimes
    const std::vector<asset::AssetEvent> events = reloader.poll();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == asset::AssetEventKind::Product);
    CHECK(events[0].path == key);
    CHECK(!events[0].removed);
    CHECK(reloader.generation() == generation + 1);
    CHECK(manifest_calls == 0);
    CHECK(product_calls == 1);

    const asset::AssetBlobHandle after = reloader.product(key);
    REQUIRE(after != nullptr);
    CHECK(after->bytes == std::vector<u8>({'v', '2', '!'}));
    CHECK(after->generation > before->generation);
}

TEST_CASE(asset_reload_strict_rejects_above_root_key) {
    Fixture fixture("strict_above_root");
    fixture.product = {'a'};
    fixture.publish();

    asset::AssetReloader reloader(make_config(fixture.root.path, true));
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());
    const u64 generation = reloader.generation();

    const std::string key = "Game/../../Outside.bin";
    CHECK(!asset::AssetReloaderTestAccess::intake(reloader, key));
    CHECK(!reloader.last_error().empty());
    CHECK(asset::AssetReloaderTestAccess::resolve(reloader, key).empty());
    CHECK(reloader.product(key) == nullptr);

    CHECK(reloader.poll().empty());
    CHECK(manifest_calls == 0);
    CHECK(product_calls == 0);
    CHECK(reloader.generation() == generation);
}

TEST_CASE(asset_reload_strict_rejects_windows_trimmed_components) {
    Fixture fixture("strict_trim");
    fixture.product = {'t'};
    fixture.publish();

    asset::AssetReloader reloader(make_config(fixture.root.path, true));
    int product_calls = 0;
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());
    const u64 generation = reloader.generation();

    for (std::string_view key : {"Game/.. /.. /Outside.bin", "Game/. /Foo.bin"}) {
        CHECK(!asset::AssetReloaderTestAccess::intake(reloader, key));
        CHECK(asset::AssetReloaderTestAccess::resolve(reloader, key).empty());
        CHECK(reloader.product(key) == nullptr);
    }
    CHECK(!reloader.last_error().empty());
    CHECK(reloader.poll().empty());
    CHECK(product_calls == 0);
    CHECK(reloader.generation() == generation);
}

TEST_CASE(asset_reload_strict_rejects_drive_and_invalid_chars_but_keeps_interior_dotdot) {
    Fixture fixture("strict_chars");
    fixture.product = {'c'};
    fixture.publish();

    asset::AssetReloader reloader(make_config(fixture.root.path, true));
    REQUIRE(reloader.open());

    for (std::string_view key : {"C:rel/Game/Foo.bin", "Game/Bad:Name.bin", "/abs/Foo.bin"}) {
        CHECK(!asset::AssetReloaderTestAccess::intake(reloader, key));
        CHECK(asset::AssetReloaderTestAccess::resolve(reloader, key).empty());
        CHECK(reloader.product(key) == nullptr);
    }
    CHECK(!reloader.last_error().empty());

    const std::string interior = "Game/../Game/Foo.bin";
    CHECK(asset::AssetReloaderTestAccess::intake(reloader, interior));
    CHECK(!asset::AssetReloaderTestAccess::resolve(reloader, interior).empty());
}

TEST_CASE(asset_reload_strict_mixed_intake_produces_one_manifest_event) {
    Fixture fixture("strict_mixed");
    fixture.product = {'m', '1'};
    const std::string key = "Game/Foo.bin";
    write_bytes(fixture.root.path / "Game" / "Foo.bin", fixture.product);
    write_bytes(fixture.root.path / "manifest.whalebin",
                make_manifest_bytes(fixture.platform, fixture.product, key));

    asset::AssetReloader reloader(make_config(fixture.root.path, true));
    int manifest_calls = 0;
    int product_calls = 0;
    reloader.set_on_manifest_changed([&](const asset::AssetEvent&) { ++manifest_calls; });
    reloader.set_on_product_changed([&](const asset::AssetEvent&) { ++product_calls; });
    REQUIRE(reloader.open());
    REQUIRE(reloader.product(key) != nullptr);

    // The escaping key and the directory-style key are refused at intake. The
    // manifest parser never lets such keys into a manifest, so drive the same
    // shared helper the production intake sites use.
    CHECK(!asset::AssetReloaderTestAccess::intake(reloader, "Game/../../Outside.bin"));
    CHECK(!asset::AssetReloaderTestAccess::intake(reloader, "Game/"));

    const u64 generation = reloader.generation();
    fixture.platform = "linux";
    write_bytes(fixture.root.path / "manifest.whalebin",
                make_manifest_bytes(fixture.platform, fixture.product, key));

    const std::vector<asset::AssetEvent> first = reloader.poll();
    REQUIRE(first.size() == 1);
    CHECK(first[0].kind == asset::AssetEventKind::Manifest);
    CHECK(reloader.generation() == generation + 1);
    CHECK(manifest_calls == 1);
    CHECK(product_calls == 0);
    CHECK(reloader.product(key) != nullptr);

    // The one valid product still reloads: exactly one Product event and one
    // product callback, with no second manifest callback.
    write_bytes(fixture.root.path / "Game" / "Foo.bin", {'m', '2', '!'});
    const std::vector<asset::AssetEvent> second = reloader.poll();
    REQUIRE(second.size() == 1);
    CHECK(second[0].kind == asset::AssetEventKind::Product);
    CHECK(second[0].path == key);
    CHECK(manifest_calls == 1);
    CHECK(product_calls == 1);
}

TEST_CASE(asset_reload_strict_paths_kill_switch) {
    Fixture fixture("kill_switch");
    fixture.product = {'k', '1'};
    fixture.publish();

    asset::AssetReloader legacy(make_config(fixture.root.path, false));
    int legacy_product_calls = 0;
    legacy.set_on_product_changed([&](const asset::AssetEvent&) { ++legacy_product_calls; });
    REQUIRE(legacy.open());
    REQUIRE(legacy.product("meshes/cube.kmesh") != nullptr);

    // Default-off is v1: the same malformed key strict mode rejects is accepted
    // as a no-op, with no diagnostic and no counter change.
    const std::string malformed = "Game/.. /Foo.bin";
    CHECK(asset::AssetReloaderTestAccess::intake(legacy, malformed));
    CHECK(legacy.last_error().empty());

    const asset::AssetBlobHandle original = legacy.product("meshes/cube.kmesh");
    REQUIRE(original != nullptr);
    const std::vector<u8> original_bytes = original->bytes;
    const u64 generation = legacy.generation();

    fixture.product = {'k', '2', '!'};
    write_bytes(fixture.root.path / "meshes" / "cube.kmesh", fixture.product);
    const std::vector<asset::AssetEvent> events = legacy.poll();
    REQUIRE(events.size() == 1);
    CHECK(legacy_product_calls == 1);
    CHECK(legacy.generation() == generation + 1);
    CHECK(legacy.product("meshes/cube.kmesh")->bytes == fixture.product);

    // Opt in over the same cooked root: rejection is now active, but the
    // already published blob and the v1 reloader's state are untouched.
    asset::AssetReloader strict(make_config(fixture.root.path, true));
    REQUIRE(strict.open());
    CHECK(!asset::AssetReloaderTestAccess::intake(strict, malformed));
    CHECK(!strict.last_error().empty());
    CHECK(asset::AssetReloaderTestAccess::intake(strict, "meshes/cube.kmesh"));
    CHECK(original->bytes == original_bytes);
    CHECK(legacy.generation() == generation + 1);
    CHECK(legacy.poll().empty());
    CHECK(legacy_product_calls == 1);
}
