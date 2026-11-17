#include "test_framework.h"
#include "test_paths.h"

#include "whale/editor/AssetDatabase.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/AssetRecovery.h"
#include "whale/editor/ContentBrowser.h"
#include "whale/editor/FileDialog.h"
#include "whale/editor/ImportPipeline.h"
#include "whale/editor/ImportSettings.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/ThumbnailCache.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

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
        path = fs::temp_directory_path() / ("whale_e1_" + name + "_" + unique_suffix());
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

fs::path data_file(const char* name) {
    return test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / name;
}

bool write_text(const fs::path& path, std::string_view text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

bool copy_asset_file(const fs::path& source, const fs::path& destination) {
    std::error_code code;
    fs::create_directories(destination.parent_path(), code);
    fs::copy_file(source, destination, fs::copy_options::overwrite_existing, code);
    return !code;
}

std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

EditorAssetRefComponent* reference_of(Scene& scene, Entity entity) {
    return scene.registry().try_get<EditorAssetRefComponent>(entity);
}

} // namespace

TEST_CASE(asset_meta_round_trip_and_version_rejection) {
    AssetMeta meta;
    meta.name = "cube";
    meta.id = whale::asset::make_asset_id("cube");
    meta.source_path = "imported/cube.gltf";
    meta.staged_path = "imported/cube.gltf";
    meta.content_hash = whale::asset::hash128("cube-bytes");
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
    meta.options.material.base_color = Vec4{0.1f, 0.2f, 0.3f, 1.0f};
    meta.options.material.metallic = 0.7f;
    meta.options.material.roughness = 0.2f;
    meta.options_hash = ImportPipeline::options_hash(meta.options);
    meta.cook_state = CookState::Stale;
    meta.reimport_count = 2;

    const std::string text = serialize_asset_meta(meta);
    CHECK(text.rfind("whalemeta 1\n", 0) == 0);
    CHECK(text.find("option.mesh.up_axis=z") != std::string::npos);

    AssetMeta parsed;
    std::string error;
    REQUIRE(parse_asset_meta(text, parsed, &error));
    CHECK(error.empty());
    CHECK(parsed.name == meta.name);
    CHECK(parsed.id == meta.id);
    CHECK(parsed.source_path == meta.source_path);
    CHECK(parsed.staged_path == meta.staged_path);
    CHECK(parsed.content_hash == meta.content_hash);
    CHECK(parsed.source_size == meta.source_size);
    CHECK(parsed.importer == meta.importer);
    CHECK(parsed.importer_version == meta.importer_version);
    CHECK(parsed.options_hash == meta.options_hash);
    CHECK(parsed.options.texture.srgb == meta.options.texture.srgb);
    CHECK(parsed.options.texture.format == meta.options.texture.format);
    CHECK(parsed.options.texture.mips == meta.options.texture.mips);
    CHECK(parsed.options.texture.normal_map == meta.options.texture.normal_map);
    CHECK_NEAR(parsed.options.texture.alpha_cutoff, meta.options.texture.alpha_cutoff, 1.0e-5);
    CHECK_NEAR(parsed.options.mesh.scale, meta.options.mesh.scale, 1.0e-5);
    CHECK(parsed.options.mesh.up_axis == MeshUpAxis::Z);
    CHECK(!parsed.options.mesh.import_normals);
    CHECK_NEAR(parsed.options.material.base_color.x, 0.1f, 1.0e-5);
    CHECK_NEAR(parsed.options.material.roughness, 0.2f, 1.0e-5);
    CHECK(parsed.cook_state == CookState::Stale);
    CHECK(parsed.reimport_count == 2);

    std::string newer = text;
    // The sidecar prefix grew from 8 to 11 characters when the format was renamed Elnaru -> Whale.
    newer.replace(0, 11, "whalemeta 2");
    AssetMeta rejected;
    error.clear();
    CHECK(!parse_asset_meta(newer, rejected, &error));
    CHECK(error.find("unsupported .whalemeta version 2") != std::string::npos);

    CHECK(!parse_asset_meta("not a sidecar\n", rejected, &error));
    CHECK(!parse_asset_meta(text.substr(0, text.size() / 2), rejected, &error));
}

TEST_CASE(import_pipeline_stages_png_and_gltf_with_cook_hook) {
    TempDir temp("pipeline");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);

    ImportPipeline pipeline;
    pipeline.set_root(root);
    std::vector<ImportResult> cooked;
    pipeline.set_cook_hook([&cooked](const ImportResult& result) { cooked.push_back(result); });

    ImportRequest png_request;
    png_request.source = data_file("checker.png");
    png_request.destination = "imported";
    png_request.name = "checker";
    png_request.conflict = ConflictPolicy::KeepBoth;
    ImportResult png_result;
    std::string error;
    REQUIRE(pipeline.import_file(png_request, png_result, &error));
    CHECK(error.empty());
    CHECK(png_result.ok);
    CHECK(fs::is_regular_file(png_result.staged_path));
    CHECK(fs::is_regular_file(png_result.meta_path));
    CHECK(png_result.meta.importer == "texture");
    CHECK(png_result.meta.staged_path == "imported/checker.png");
    CHECK(png_result.meta.cook_state == CookState::NotCooked);
    CHECK(png_result.meta.id.valid());
    CHECK(cooked.size() == 1);

    whale::asset::Hash128 source_hash;
    u64 source_size = 0;
    REQUIRE(hash_source_file(png_request.source, source_hash, source_size));
    CHECK(png_result.meta.content_hash == source_hash);
    CHECK(png_result.meta.source_size == source_size);

    whale::asset::Hash128 staged_hash;
    u64 staged_size = 0;
    REQUIRE(hash_source_file(png_result.staged_path, staged_hash, staged_size));
    CHECK(staged_hash == source_hash);

    AssetMeta loaded;
    REQUIRE(load_asset_meta(png_result.meta_path, loaded, &error));
    CHECK(loaded.id == png_result.meta.id);
    const std::string sidecar = read_text(png_result.meta_path);
    CHECK(sidecar.rfind("whalemeta 1\n", 0) == 0);
    CHECK(sidecar.find("importer=texture") != std::string::npos);

    const SourcePreview preview = pipeline.preview_source(png_request.source);
    CHECK(preview.valid);
    CHECK(preview.kind == ImportKind::Texture);
    CHECK(preview.width > 0);
    CHECK(preview.height > 0);

    ImportRequest mesh_request;
    mesh_request.source = data_file("cube.gltf");
    mesh_request.destination = "imported";
    mesh_request.name = "cube";
    mesh_request.conflict = ConflictPolicy::KeepBoth;
    ImportResult mesh_result;
    REQUIRE(pipeline.import_file(mesh_request, mesh_result, &error));
    CHECK(mesh_result.ok);
    CHECK(mesh_result.meta.importer == "mesh");
    CHECK(fs::is_regular_file(mesh_result.staged_path));
    CHECK(fs::is_regular_file(mesh_result.staged_path.parent_path() / "cube.bin"));
    CHECK(cooked.size() == 2);

    const SourcePreview mesh_preview = pipeline.preview_source(mesh_request.source);
    CHECK(mesh_preview.valid);
    CHECK(mesh_preview.kind == ImportKind::Mesh);
    CHECK(mesh_preview.triangle_count > 0);
    CHECK(mesh_preview.vertex_count > 0);
}

TEST_CASE(import_pipeline_reimport_on_hash_and_option_change) {
    TempDir temp("reimport");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = temp.path / "source";
    fs::create_directories(root);
    fs::create_directories(source_dir);
    const fs::path source = source_dir / "maybe.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), source));

    ImportPipeline pipeline;
    pipeline.set_root(root);
    u32 cook_calls = 0;
    pipeline.set_cook_hook([&cook_calls](const ImportResult&) { ++cook_calls; });

    ImportRequest request;
    request.source = source;
    request.destination = "imported";
    request.name = "maybe";
    request.options.texture.srgb = true;
    ImportResult imported;
    std::string error;
    REQUIRE(pipeline.import_file(request, imported, &error));
    CHECK(cook_calls == 1);

    AssetMeta meta;
    REQUIRE(load_asset_meta(imported.meta_path, meta, &error));
    CHECK(!ImportPipeline::needs_reimport(meta, source, request.options));

    ImportOptions changed = request.options;
    changed.texture.srgb = false;
    CHECK(ImportPipeline::needs_reimport(meta, source, changed));

    ImportResult reimported;
    REQUIRE(pipeline.reimport_meta(imported.meta_path, changed, reimported, &error));
    CHECK(reimported.reimported);
    CHECK(reimported.meta.reimport_count == 1);
    CHECK(reimported.meta.cook_state == CookState::Stale);
    CHECK(cook_calls == 2);

    AssetMeta current;
    REQUIRE(load_asset_meta(imported.meta_path, current, &error));
    CHECK(current.options_hash == ImportPipeline::options_hash(changed));
    CHECK(!ImportPipeline::needs_reimport(current, source, changed));

    ImportResult unchanged;
    REQUIRE(pipeline.reimport_meta(imported.meta_path, changed, unchanged, &error));
    CHECK(!unchanged.reimported);
    CHECK(cook_calls == 2);

    // Appending to the source changes its content hash and triggers a re-stage.
    {
        std::ofstream file(source, std::ios::binary | std::ios::app);
        file.put('\n');
    }
    CHECK(ImportPipeline::needs_reimport(current, source, changed));
    ImportResult changed_source;
    REQUIRE(pipeline.reimport_meta(imported.meta_path, changed, changed_source, &error));
    CHECK(changed_source.reimported);
    CHECK(changed_source.meta.reimport_count == 2);
    CHECK(cook_calls == 3);
}

TEST_CASE(import_path_policy_rejects_traversal_and_bad_names) {
    TempDir temp("paths");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root / "imported");

    fs::path canonical;
    std::string error;
    CHECK(ImportPipeline::validate_destination(root, "imported", canonical, &error));
    CHECK(ImportPipeline::is_within(root, canonical));

    error.clear();
    CHECK(!ImportPipeline::validate_destination(root, "../escape", canonical, &error));
    CHECK(error.find("..") != std::string::npos);

    error.clear();
    CHECK(!ImportPipeline::validate_destination(root, temp.path / "outside", canonical, &error));
    CHECK(!error.empty());

    CHECK(ImportPipeline::is_within(root, root / "imported" / "a.png"));
    CHECK(!ImportPipeline::is_within(root, temp.path / "outside" / "a.png"));

    CHECK(!ImportPipeline::validate_asset_name("../evil", &error));
    CHECK(!ImportPipeline::validate_asset_name("..", &error));
    CHECK(!ImportPipeline::validate_asset_name("bad:name", &error));
    CHECK(ImportPipeline::validate_asset_name("good.name", &error));
    error.clear();
    CHECK(ImportPipeline::sanitize_asset_name("a:b*c") == "a_b_c");

    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = data_file("checker.png");
    request.destination = "imported";
    request.name = "../evil";
    ImportResult result;
    CHECK(!pipeline.import_file(request, result, &error));
    CHECK(!fs::exists(root / "evil.png"));
}

TEST_CASE(import_conflict_policies_replace_keep_both_and_fail) {
    TempDir temp("conflict");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);

    ImportPipeline pipeline;
    pipeline.set_root(root);
    u32 cook_calls = 0;
    pipeline.set_cook_hook([&cook_calls](const ImportResult&) { ++cook_calls; });

    ImportRequest request;
    request.source = data_file("checker.png");
    request.destination = "imported";
    request.name = "dup";
    request.conflict = ConflictPolicy::KeepBoth;
    ImportResult first;
    ImportResult second;
    std::string error;
    REQUIRE(pipeline.import_file(request, first, &error));
    REQUIRE(pipeline.import_file(request, second, &error));
    CHECK(first.staged_path.filename().string() == "dup.png");
    CHECK(second.staged_path.filename().string() == "dup-1.png");
    CHECK(second.meta.name == "dup-1");
    CHECK(second.meta.id != first.meta.id);
    CHECK(cook_calls == 2);

    request.conflict = ConflictPolicy::Fail;
    ImportResult failed;
    error.clear();
    CHECK(!pipeline.import_file(request, failed, &error));
    CHECK(error.find("already exists") != std::string::npos);

    // Replace keeps the existing ID and bumps the reimport counter.
    request.conflict = ConflictPolicy::Replace;
    ImportResult replaced;
    REQUIRE(pipeline.import_file(request, replaced, &error));
    CHECK(replaced.staged_path == first.staged_path);
    CHECK(replaced.meta.id == first.meta.id);
    CHECK(replaced.meta.reimport_count == 1);
    CHECK(cook_calls == 3);
}

TEST_CASE(thumbnail_cache_key_and_invalidation) {
    TempDir temp("thumbs");
    ThumbnailCache cache(temp.path / "thumbs");
    const whale::asset::AssetId id = whale::asset::make_asset_id("cube");
    const ThumbnailKey first{id, whale::asset::hash128("content-a")};
    const ThumbnailKey second{id, whale::asset::hash128("content-b")};

    CHECK(cache.path_for(first) != cache.path_for(second));
    CHECK(cache.path_for(first).extension() == ".thumb");

    ThumbnailImage generated = cache.get_or_generate(first, AssetKind::Gltf, 32);
    CHECK(generated.valid());
    CHECK(fs::is_regular_file(cache.path_for(first)));

    ThumbnailImage loaded;
    CHECK(cache.load(first, loaded));
    CHECK(loaded.width == 32);
    CHECK(loaded.rgba == generated.rgba);

    const ThumbnailImage again = ThumbnailCache::make_swatch(AssetKind::Gltf, first.content_hash, 32);
    CHECK(again.rgba == generated.rgba);

    ThumbnailImage changed = cache.get_or_generate(second, AssetKind::Gltf, 32);
    CHECK(changed.valid());
    CHECK(fs::is_regular_file(cache.path_for(second)));
    CHECK(fs::is_regular_file(cache.path_for(first)));

    cache.invalidate(first);
    CHECK(!fs::exists(cache.path_for(first)));
    CHECK(fs::is_regular_file(cache.path_for(second)));

    const ThumbnailColor color = ThumbnailCache::average_color(changed);
    CHECK(color.r >= 0.0f && color.r <= 1.0f);
    CHECK(color.g >= 0.0f && color.g <= 1.0f);
    CHECK(color.b >= 0.0f && color.b <= 1.0f);
}

TEST_CASE(missing_asset_recovery_is_recorded_in_the_scene) {
    TempDir temp("recovery");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);
    REQUIRE(copy_asset_file(data_file("checker.png"), root / "existing.png"));

    Scene scene;
    const Entity entity = scene.create();
    attach_asset_reference(scene, entity, root / "missing.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    REQUIRE(reference_of(scene, entity) != nullptr);
    CHECK(reference_of(scene, entity)->status ==
          static_cast<u32>(AssetRefStatus::Unresolved));

    std::vector<MissingReference> missing = scan_missing_references(scene, root);
    REQUIRE(missing.size() == 1);
    CHECK(missing.front().entity == entity);
    CHECK(missing.front().source_path == "missing.gltf");

    SceneDocument document(scene, temp.path / "autosave.whalescene");
    document.set_external_components({make_editor_asset_ref_codec(scene)});
    std::string error;
    REQUIRE(document.save_as(temp.path / "scene.whalescene", &error));

    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate, root / "existing.png",
                                 root, &error));
    CHECK(reference_of(scene, entity)->status == static_cast<u32>(AssetRefStatus::Resolved));
    CHECK(reference_of(scene, entity)->resolved_path == "existing.png");
    CHECK(scan_missing_references(scene, root).empty());
    REQUIRE(document.save(&error));

    // The resolution must survive a fresh load through the external codec.
    Scene loaded_scene;
    SceneDocument loaded_document(loaded_scene, temp.path / "autosave2.whalescene");
    loaded_document.set_external_components({make_editor_asset_ref_codec(loaded_scene)});
    REQUIRE(loaded_document.open(temp.path / "scene.whalescene", &error));
    CHECK(loaded_scene.registry().live_count() == 1);
    const Entity loaded_entity = loaded_scene.registry().entities().front();
    const EditorAssetRefComponent* loaded_reference = reference_of(loaded_scene, loaded_entity);
    REQUIRE(loaded_reference != nullptr);
    CHECK(loaded_reference->status == static_cast<u32>(AssetRefStatus::Resolved));
    CHECK(loaded_reference->resolved_path == "existing.png");
    CHECK(scan_missing_references(loaded_scene, root).empty());

    // Ignore is stored as a decision, so the reference does not prompt again.
    const Entity ignored_entity = loaded_scene.create();
    attach_asset_reference(loaded_scene, ignored_entity, root / "missing2.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    REQUIRE(apply_asset_recovery(loaded_scene, ignored_entity, AssetRecoveryAction::Ignore, {}, root,
                                 &error));
    CHECK(reference_of(loaded_scene, ignored_entity)->status ==
          static_cast<u32>(AssetRefStatus::Ignored));
    CHECK(scan_missing_references(loaded_scene, root).empty());
}

TEST_CASE(content_browser_query_folders_search_and_type_filter) {
    TempDir temp("browser");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "a" / "cube.gltf", "{}"));
    REQUIRE(write_text(root / "a" / "b" / "checker.png", "png"));
    REQUIRE(write_text(root / "top.mat", "mat"));
    REQUIRE(write_text(root / "a" / "cube.gltf.whalemeta", "sidecar"));

    AssetDatabase database;
    database.set_root(root);
    CHECK(database.entries().size() == 4);

    const std::vector<fs::path> folders = child_folders(database, {});
    REQUIRE(folders.size() == 1);
    CHECK(folders.front().generic_string() == "a");

    const std::vector<fs::path> nested = child_folders(database, "a");
    REQUIRE(nested.size() == 1);
    CHECK(nested.front().generic_string() == "a/b");
    CHECK(make_breadcrumb("a/b") == "Assets / a / b");

    ContentBrowserState state;
    state.folder = "a";
    std::vector<const AssetEntry*> visible = visible_entries(database, state);
    REQUIRE(visible.size() == 1);
    CHECK(visible.front()->relative.generic_string() == "a/cube.gltf");

    state.recursive = true;
    state.search = "check";
    visible = visible_entries(database, state);
    REQUIRE(visible.size() == 1);
    CHECK(visible.front()->kind == AssetKind::Image);

    state.search.clear();
    state.filter = AssetKind::Image;
    visible = visible_entries(database, state);
    REQUIRE(visible.size() == 1);
    CHECK(visible.front()->relative.generic_string() == "a/b/checker.png");

    // Sidecars are never listed as assets.
    ContentBrowserState all;
    for (const AssetEntry* entry : visible_entries(database, all)) {
        CHECK(entry->relative.extension() != ".whalemeta");
    }

    CHECK(normalize_folder("../escape").empty());
    CHECK(normalize_folder("a/../b").generic_string() == "b");
}

TEST_CASE(file_dialog_fallback_seam_returns_scripted_paths) {
    ScriptedFileDialogService dialog({data_file("checker.png")});
    CHECK(!dialog.native());

    FileDialogRequest request;
    request.allow_multiple = true;
    std::vector<fs::path> paths;
    std::string error;
    REQUIRE(dialog.open_files(request, paths, &error));
    CHECK(paths.size() == 1);
    CHECK(paths.front() == data_file("checker.png"));

    paths.clear();
    CHECK(!dialog.open_files(request, paths, &error));
    CHECK(paths.empty());
}

TEST_CASE(asset_database_sweeps_stale_atomic_temps) {
    TempDir temp("atomic_sweep");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "cube.gltf", "{}"));
    const fs::path stale = root / "cube.gltf.whaletmpdeadbeef";
    const fs::path fresh = root / "fresh.gltf.whaletmpcafebabe";
    REQUIRE(write_text(stale, "partial"));
    REQUIRE(write_text(fresh, "partial"));
    std::error_code code;
    fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(2), code);
    REQUIRE(!code);

    AssetDatabase database;
    database.set_root(root);
    // An hour-old temp is dead and is swept; a fresh one may be an in-flight writer and is kept.
    CHECK(!fs::exists(stale));
    CHECK(fs::exists(fresh));
    CHECK(database.entries().size() == 1u);
}

namespace {

// The gate is process-wide, like the other ported switches: restore the caller's
// value and zero the counters on both sides so an early REQUIRE cannot leak state.
struct AssetNameAllowedGuard {
    explicit AssetNameAllowedGuard(bool enabled)
        : previous_(ImportPipeline::asset_name_allowed_enabled()) {
        ImportPipeline::reset_asset_name_allowed_stats();
        ImportPipeline::set_asset_name_allowed_enabled(enabled);
    }
    ~AssetNameAllowedGuard() {
        ImportPipeline::set_asset_name_allowed_enabled(previous_);
        ImportPipeline::reset_asset_name_allowed_stats();
    }
    AssetNameAllowedGuard(const AssetNameAllowedGuard&) = delete;
    AssetNameAllowedGuard& operator=(const AssetNameAllowedGuard&) = delete;

private:
    bool previous_;
};

std::vector<fs::path> sidecars_in(const fs::path& directory) {
    std::vector<fs::path> paths;
    std::error_code code;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, code)) {
        if (!code && entry.is_regular_file(code) && entry.path().extension() == ".whalemeta") {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

bool has_product(const ImportResult& result, const std::string& path) {
    for (const AssetProduct& product : result.meta.products) {
        if (product.path == path) {
            return true;
        }
    }
    return false;
}

bool has_reference(const ImportResult& result, const std::string& path) {
    for (const std::string& reference : result.meta.references) {
        if (reference == path) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE(import_gate_off_preserves_disallowed_derived_name) {
    TempDir temp("name_allowed_off");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    const fs::path source = source_dir / "T-Foo.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), source));

    AssetNameAllowedGuard guard(false);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = source;
    request.destination = "imported";
    ImportResult result;
    std::string error;
    REQUIRE(pipeline.import_file(request, result, &error));
    CHECK(error.empty());

    // Legacy bytes, id and paths: '-' is a legal path character for Whale's v1
    // sanitizer and stays in the derived name while the switch is off.
    CHECK(result.meta.name == "T-Foo");
    CHECK(result.meta.id == asset::make_asset_id("T-Foo"));
    CHECK(result.staged_path.filename().string() == "T-Foo.png");
    CHECK(result.meta.staged_path == "imported/T-Foo.png");
    CHECK(result.meta.source_path == "source/T-Foo.png");
    const std::string sidecar = read_text(result.meta_path);
    CHECK(sidecar.find("name=T-Foo\n") != std::string::npos);
    CHECK(sidecar.find("staged=imported/T-Foo.png\n") != std::string::npos);
    CHECK(sidecar.find("source=source/T-Foo.png\n") != std::string::npos);
    const auto stats = ImportPipeline::asset_name_allowed_stats();
    CHECK(stats.names_checked == 0);
    CHECK(stats.names_fixed == 0);
    CHECK(stats.explicit_skips == 0);
}

TEST_CASE(import_gate_on_makes_derived_name_allowed) {
    TempDir temp("name_allowed_on");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    const fs::path source = source_dir / "T-Foo.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), source));

    AssetNameAllowedGuard guard(true);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = source;
    request.destination = "imported";
    ImportResult result;
    std::string error;
    REQUIRE(pipeline.import_file(request, result, &error));
    CHECK(error.empty());

    CHECK(result.meta.name == "T_Foo");
    CHECK(result.meta.id == asset::make_asset_id("T_Foo"));
    CHECK(result.meta.id != asset::make_asset_id("T-Foo"));
    CHECK(result.staged_path.filename().string() == "T_Foo.png");
    CHECK(result.meta.staged_path == "imported/T_Foo.png");
    CHECK(result.meta.source_path == "source/T-Foo.png");
    CHECK(!fs::exists(root / "imported" / "T-Foo.png"));

    AssetMeta loaded;
    REQUIRE(load_asset_meta(result.meta_path, loaded, &error));
    CHECK(loaded.name == result.meta.name);
    CHECK(loaded.id == result.meta.id);
    CHECK(loaded.staged_path == result.meta.staged_path);
    CHECK(loaded.source_path == result.meta.source_path);
    const std::string sidecar = read_text(result.meta_path);
    CHECK(sidecar.find("name=T_Foo\n") != std::string::npos);
    CHECK(sidecar.find("staged=imported/T_Foo.png\n") != std::string::npos);
    CHECK(sidecar.find("source=source/T-Foo.png\n") != std::string::npos);

    const auto stats = ImportPipeline::asset_name_allowed_stats();
    CHECK(stats.names_checked == 1);
    CHECK(stats.names_fixed == 1);
    CHECK(stats.explicit_skips == 0);
}

TEST_CASE(import_gate_on_explicit_name_passes_through_verbatim) {
    TempDir temp("name_allowed_explicit");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    const fs::path source = source_dir / "T-Foo.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), source));

    AssetNameAllowedGuard guard(true);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = source;
    request.destination = "imported";
    request.name = "T-Foo"; // caller-authoritative, even though it is disallowed
    ImportResult result;
    std::string error;
    REQUIRE(pipeline.import_file(request, result, &error));
    CHECK(error.empty());

    CHECK(result.meta.name == "T-Foo");
    CHECK(result.meta.id == asset::make_asset_id("T-Foo"));
    CHECK(result.staged_path.filename().string() == "T-Foo.png");
    CHECK(result.meta.staged_path == "imported/T-Foo.png");
    const auto stats = ImportPipeline::asset_name_allowed_stats();
    CHECK(stats.explicit_skips == 1);
    CHECK(stats.names_checked == 0);
    CHECK(stats.names_fixed == 0);
}

TEST_CASE(import_gate_on_mesh_siblings_share_allowed_name) {
    TempDir temp("name_allowed_mesh");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    REQUIRE(copy_asset_file(data_file("cube.gltf"), source_dir / "T-Foo.gltf"));
    REQUIRE(copy_asset_file(data_file("cube.bin"), source_dir / "T-Foo.bin"));

    AssetNameAllowedGuard guard(true);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = source_dir / "T-Foo.gltf";
    request.destination = "imported";
    ImportResult result;
    std::string error;
    REQUIRE(pipeline.import_file(request, result, &error));
    CHECK(error.empty());

    CHECK(result.meta.importer == "mesh");
    CHECK(result.meta.name == "T_Foo");
    CHECK(result.staged_path.filename().string() == "T_Foo.gltf");
    CHECK(fs::is_regular_file(root / "imported" / "T_Foo.bin"));
    CHECK(!fs::exists(root / "imported" / "T-Foo.bin"));
    // Products and references point at the staged allowed-name sibling.
    CHECK(has_product(result, "imported/T_Foo.gltf"));
    CHECK(has_product(result, "imported/T_Foo.bin"));
    CHECK(has_reference(result, "imported/T_Foo.bin"));

    AssetDatabase database;
    database.set_root(root);
    database.refresh();
    const ReimportReport report = database.detect_reimport();
    REQUIRE(report.scanned == 1);
    const ReimportStatus* status = nullptr;
    for (const ReimportStatus& candidate : report.assets) {
        if (candidate.asset == result.meta.id) {
            status = &candidate;
        }
    }
    REQUIRE(status != nullptr);
    CHECK(status->state == ReimportState::Unchanged);
    for (const ReimportReason reason : status->reasons) {
        CHECK(reason != ReimportReason::ProductMissing);
    }
}

TEST_CASE(import_gate_on_reimport_prediction_matches_renamed_source) {
    TempDir temp("name_allowed_reimport");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    const fs::path source = source_dir / "T-Foo.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), source));

    AssetNameAllowedGuard guard(true);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = source;
    request.destination = "imported";
    ImportResult imported;
    std::string error;
    REQUIRE(pipeline.import_file(request, imported, &error));
    const fs::path meta_path = imported.meta_path;
    REQUIRE(fs::is_regular_file(meta_path));

    // Rename the source to its allowed stem; patch only the test fixture's
    // source_path so the sidecar still points at the file it describes.
    const fs::path renamed = source_dir / "T_Foo.png";
    std::error_code code;
    fs::rename(source, renamed, code);
    REQUIRE(!code);
    const std::string sidecar = read_text(meta_path);
    const std::string old_line = "source=source/T-Foo.png\n";
    const auto at = sidecar.find(old_line);
    REQUIRE(at != std::string::npos);
    REQUIRE(write_text(meta_path, sidecar.substr(0, at) + "source=source/T_Foo.png\n" +
                                      sidecar.substr(at + old_line.size())));

    // Change the source bytes so this is a real re-stage, not a no-op.
    {
        std::ofstream file(renamed, std::ios::binary | std::ios::app);
        file.put('\n');
    }
    ImportResult reimported;
    REQUIRE(pipeline.reimport_meta(meta_path, reimported, &error));
    CHECK(error.empty());
    CHECK(reimported.reimported);
    CHECK(reimported.meta_path == meta_path);
    CHECK(reimported.staged_path == imported.staged_path);
    CHECK(reimported.meta.staged_path == "imported/T_Foo.png");
    CHECK(sidecars_in(root / "imported").size() == 1);
    const auto stats = ImportPipeline::asset_name_allowed_stats();
    CHECK(stats.prediction_matches == 1);
    CHECK(stats.prediction_mismatches == 0);
}

TEST_CASE(import_gate_on_idempotent_name_and_empty_stem_error) {
    TempDir temp("name_allowed_idempotent");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = root / "source";
    fs::create_directories(source_dir);
    const fs::path allowed_source = source_dir / "T_Foo.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), allowed_source));

    AssetNameAllowedGuard guard(true);
    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = allowed_source;
    request.destination = "imported";
    ImportResult imported;
    std::string error;
    REQUIRE(pipeline.import_file(request, imported, &error));
    CHECK(imported.meta.name == "T_Foo");
    CHECK(imported.staged_path.filename().string() == "T_Foo.png");
    const auto stats = ImportPipeline::asset_name_allowed_stats();
    CHECK(stats.names_checked == 1);
    CHECK(stats.names_fixed == 0); // an already-allowed stem is not rewritten
    const std::string before = read_text(imported.meta_path);

    ImportResult unchanged;
    REQUIRE(pipeline.reimport_meta(imported.meta_path, unchanged, &error));
    CHECK(!unchanged.reimported);
    CHECK(unchanged.staged_path == imported.staged_path);
    CHECK(read_text(imported.meta_path) == before);

    // A stem with no identifier characters still fails with the pre-existing
    // derivation error instead of acquiring a synthetic name.
    const fs::path empty_stem = source_dir / "---.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), empty_stem));
    ImportRequest bad;
    bad.source = empty_stem;
    bad.destination = "imported";
    ImportResult failed;
    error.clear();
    CHECK(!pipeline.import_file(bad, failed, &error));
    CHECK(error == "cannot derive an asset name from the source");
    CHECK(!fs::exists(root / "imported" / "---.png"));
    CHECK(!fs::exists(root / "imported" / "---.png.whalemeta"));
}
