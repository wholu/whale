#include "test_framework.h"

#include "whale/editor/AssetMeta.h"
#include "whale/editor/ImportSettings.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

using namespace whale;
using namespace whale::editor;

namespace {

namespace fs = std::filesystem;

std::string unique_suffix() {
    static u64 counter = 0;
    ++counter;
    return std::to_string(static_cast<unsigned long long>(
               std::chrono::steady_clock::now().time_since_epoch().count())) +
           "_" + std::to_string(counter);
}

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string& name) {
        path = fs::temp_directory_path() / ("whale_meta_tx_" + name + "_" + unique_suffix());
        std::error_code code;
        fs::remove_all(path, code);
        fs::create_directories(path, code);
    }
    ~TempDir() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

bool write_text(const fs::path& path, std::string_view text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

// The gate is process-wide, so restore the caller's value on scope exit and
// reset the counters on both entry and exit; an early REQUIRE cannot leak state
// into another case.
struct TransactionalGuard {
    explicit TransactionalGuard(bool enabled) : previous_(asset_meta_transactional_enabled()) {
        reset_asset_meta_transactional_stats();
        set_asset_meta_transactional_enabled(enabled);
    }
    ~TransactionalGuard() {
        set_asset_meta_transactional_enabled(previous_);
        reset_asset_meta_transactional_stats();
    }
    TransactionalGuard(const TransactionalGuard&) = delete;
    TransactionalGuard& operator=(const TransactionalGuard&) = delete;

private:
    bool previous_;
};

AssetMeta sample_meta() {
    AssetMeta meta;
    meta.name = "cube";
    meta.id = asset::make_asset_id("cube");
    meta.source_path = "imported/cube.gltf";
    meta.staged_path = "imported/cube.gltf";
    meta.content_hash = asset::hash128("cube-bytes");
    meta.source_size = 42;
    meta.importer = "mesh";
    meta.importer_version = 3;
    meta.options.texture.srgb = false;
    meta.options.texture.format = TextureFormat::Bc5;
    meta.options.texture.mips = 4;
    meta.options.texture.normal_map = true;
    meta.options.texture.alpha_cutoff = 0.25f;
    meta.options.mesh.scale = 2.5f;
    meta.options.mesh.up_axis = MeshUpAxis::Z;
    meta.options.mesh.import_normals = false;
    meta.options.mesh.import_tangents = false;
    meta.options.mesh.lod_bias = 1.25f;
    meta.options.material.base_color = Vec4{0.1f, 0.2f, 0.3f, 1.0f};
    meta.options.material.metallic = 0.7f;
    meta.options.material.roughness = 0.2f;
    meta.options.material.emissive_strength = 0.4f;
    meta.options.material.material_class = MaterialClass::Masked;
    meta.options_hash = asset::hash128("cube-options");
    meta.cook_state = CookState::Stale;
    meta.reimport_count = 2;
    meta.products.push_back(
        AssetProduct{"imported/cube.gltf.bin", asset::hash128("product-bytes"), 128});
    meta.references.push_back("textures/grit.png");
    meta.references.push_back("materials/rock.mat");
    return meta;
}

// Field-by-field equality: AssetMeta itself has no operator==, and a serialized
// string comparison could hide a stale field that serializes identically.
bool same_meta(const AssetMeta& lhs, const AssetMeta& rhs) {
    return lhs.version == rhs.version && lhs.name == rhs.name && lhs.id == rhs.id &&
           lhs.source_path == rhs.source_path && lhs.staged_path == rhs.staged_path &&
           lhs.content_hash == rhs.content_hash && lhs.source_size == rhs.source_size &&
           lhs.importer == rhs.importer && lhs.importer_version == rhs.importer_version &&
           lhs.options_hash == rhs.options_hash && lhs.options == rhs.options &&
           lhs.cook_state == rhs.cook_state && lhs.reimport_count == rhs.reimport_count &&
           lhs.products == rhs.products && lhs.references == rhs.references;
}

std::string without_line(std::string_view text, std::string_view key) {
    const std::string prefix = std::string(key) + "=";
    std::string out;
    std::size_t position = 0;
    while (position < text.size()) {
        const std::size_t found = text.find('\n', position);
        const std::size_t stop = found == std::string_view::npos ? text.size() : found;
        const std::string_view line = text.substr(position, stop - position);
        if (line.rfind(std::string_view(prefix), 0) != 0) {
            out.append(line);
            out.push_back('\n');
        }
        if (found == std::string_view::npos) {
            break;
        }
        position = found + 1;
    }
    return out;
}

std::string insert_before(std::string_view text, std::string_view key, std::string_view extra) {
    const std::size_t at = text.find(std::string(key) + "=");
    if (at == std::string_view::npos) {
        return std::string(text);
    }
    std::string out(text);
    out.insert(at, extra);
    return out;
}

} // namespace

TEST_CASE(asset_meta_gate_off_truncated_load_keeps_legacy_clear) {
    TransactionalGuard guard(false);
    TempDir temp("off");
    const fs::path path = temp.path / "cube.gltf.whalemeta";
    const std::string text = serialize_asset_meta(sample_meta());
    // Cutting into the header fails before any field is parsed, so the legacy
    // `meta = AssetMeta{}` before validation is directly observable.
    REQUIRE(write_text(path, text.substr(0, 5)));

    AssetMeta rejected = sample_meta();
    std::string error;
    CHECK(!load_asset_meta(path, rejected, &error));
    CHECK(error == "not an whalemeta sidecar");
    CHECK(rejected.name.empty());
    CHECK(rejected.products.empty());
    CHECK(rejected.references.empty());
    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.preserved_rejections == 0);
    CHECK(stats.committed_loads == 0);
    CHECK(stats.file_rejections == 0);
}

TEST_CASE(asset_meta_gate_on_bad_header_preserves_object) {
    TransactionalGuard guard(true);
    TempDir temp("bad_header");
    const fs::path path = temp.path / "cube.gltf.whalemeta";
    REQUIRE(write_text(path, "bogus 1\nname=cube\n"));

    AssetMeta live = sample_meta();
    const AssetMeta pristine = sample_meta();
    std::string error;
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(error == "not an whalemeta sidecar");
    CHECK(same_meta(live, pristine));

    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.preserved_rejections == 1);
    CHECK(stats.committed_loads == 0);
    CHECK(stats.file_rejections == 0);
}

TEST_CASE(asset_meta_gate_on_missing_required_field_preserves_object) {
    TransactionalGuard guard(true);
    TempDir temp("missing_field");
    const fs::path path = temp.path / "cube.gltf.whalemeta";

    AssetMeta live = sample_meta();
    const AssetMeta pristine = sample_meta();
    std::string error;

    // First rejection: bad header. Second rejection: structurally valid
    // sidecar with the required id field removed; the counter accumulates.
    REQUIRE(write_text(path, "bogus 1\n"));
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(same_meta(live, pristine));

    REQUIRE(write_text(path, without_line(serialize_asset_meta(sample_meta()), "id")));
    error.clear();
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(error == ".whalemeta is missing a required field");
    CHECK(error.find("field") != std::string::npos);
    CHECK(same_meta(live, pristine));

    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.preserved_rejections == 2);
    CHECK(stats.committed_loads == 0);
}

TEST_CASE(asset_meta_gate_on_late_bad_product_commits_nothing) {
    TransactionalGuard guard(true);
    TempDir temp("late_product");
    const fs::path path = temp.path / "cube.gltf.whalemeta";

    std::string text = serialize_asset_meta(sample_meta());
    const std::string extra = "product=imported/extra.bin|" + asset::hash128("extra").hex() +
                              "|64\nreference=textures/extra.png\nproduct=broken|zzzz|7\n";
    // Everything up to the last line is valid, and the good product/reference
    // lines reach the staging object before the malformed record is rejected.
    text = insert_before(text, "reimport_count", extra);
    REQUIRE(write_text(path, text));

    AssetMeta live = sample_meta();
    const AssetMeta pristine = sample_meta();
    std::string error;
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(error == "invalid .whalemeta product record");
    CHECK(same_meta(live, pristine));
    CHECK(live.products.size() == 1);
    CHECK(live.products[0].path == "imported/cube.gltf.bin");
    CHECK(live.references.size() == 2);
    CHECK(live.references[0] == "textures/grit.png");

    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.preserved_rejections == 1);
    CHECK(stats.committed_loads == 0);
}

TEST_CASE(asset_meta_gate_on_success_after_failure_commits_fully) {
    TransactionalGuard guard(true);
    TempDir temp("success");
    const fs::path path = temp.path / "cube.gltf.whalemeta";

    AssetMeta stale;
    stale.name = "stale";
    stale.id = asset::make_asset_id("stale-id");
    stale.source_path = "stale/cube.gltf";
    stale.staged_path = "stale/cube.staged";
    stale.content_hash = asset::hash128("stale-content");
    stale.source_size = 999;
    stale.importer = "texture";
    stale.importer_version = 99;
    stale.options_hash = asset::hash128("stale-options");
    stale.options.texture.srgb = true;
    stale.cook_state = CookState::Current;
    stale.reimport_count = 77;
    stale.products.push_back(AssetProduct{"stale/product.bin", asset::hash128("stale-product"), 7});
    stale.references.push_back("stale/ref.png");

    const AssetMeta incoming = sample_meta();
    AssetMeta live = stale;
    std::string error;

    REQUIRE(write_text(path, "bogus 1\n"));
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(same_meta(live, stale));

    REQUIRE(write_text(path, serialize_asset_meta(incoming)));
    error.clear();
    REQUIRE(load_asset_meta(path, live, &error));
    CHECK(error.empty());
    CHECK(same_meta(live, incoming));
    // No stale field survives the one-shot commit.
    CHECK(live.name != "stale");
    CHECK(live.id == incoming.id);
    CHECK(live.source_path == incoming.source_path);
    CHECK(live.staged_path == incoming.staged_path);
    CHECK(live.content_hash == incoming.content_hash);
    CHECK(live.source_size == incoming.source_size);
    CHECK(live.importer == incoming.importer);
    CHECK(live.importer_version == incoming.importer_version);
    CHECK(live.options_hash == incoming.options_hash);
    CHECK(live.options == incoming.options);
    CHECK(live.cook_state == CookState::Stale);
    CHECK(live.reimport_count == 2);
    CHECK(live.products == incoming.products);
    CHECK(live.references == incoming.references);

    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.preserved_rejections == 1);
    CHECK(stats.committed_loads == 1);
    CHECK(stats.file_rejections == 0);
}

TEST_CASE(asset_meta_gate_on_missing_file_preserves_object) {
    TransactionalGuard guard(true);
    TempDir temp("missing_file");
    const fs::path path = temp.path / "not-here.gltf.whalemeta";

    AssetMeta live = sample_meta();
    const AssetMeta pristine = sample_meta();
    std::string error;
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(error == "cannot open '" + path.string() + "'");
    CHECK(same_meta(live, pristine));

    const AssetMetaTransactionalStats stats = asset_meta_transactional_stats();
    CHECK(stats.file_rejections == 1);
    CHECK(stats.preserved_rejections == 0);
    CHECK(stats.committed_loads == 0);
}

TEST_CASE(asset_meta_integration_fail_then_load_matches_fresh_parse) {
    TransactionalGuard guard(true);
    TempDir temp("integration");
    const fs::path path = temp.path / "cube.gltf.whalemeta";

    const AssetMeta expected = sample_meta();
    const std::string good_text = serialize_asset_meta(expected);

    AssetMeta live;
    live.name = "preloaded";
    live.cook_state = CookState::Error;
    live.references.push_back("preloaded/ref.png");
    const AssetMeta preloaded = live;
    std::string error;

    REQUIRE(write_text(path, "not a sidecar\n"));
    CHECK(!load_asset_meta(path, live, &error));
    CHECK(same_meta(live, preloaded));
    CHECK(asset_meta_transactional_stats().committed_loads == 0);

    REQUIRE(write_text(path, good_text));
    error.clear();
    REQUIRE(load_asset_meta(path, live, &error));
    CHECK(error.empty());
    CHECK(asset_meta_transactional_stats().committed_loads == 1);

    AssetMeta fresh;
    error.clear();
    REQUIRE(parse_asset_meta(good_text, fresh, &error));
    CHECK(same_meta(live, fresh));
    CHECK(serialize_asset_meta(live) == serialize_asset_meta(fresh));
    CHECK(same_meta(live, expected));
}
