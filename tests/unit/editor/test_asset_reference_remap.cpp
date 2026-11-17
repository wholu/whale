#include "test_framework.h"

#include "whale/editor/AssetDatabase.h"
#include "whale/editor/AssetRecovery.h"
#include "whale/editor/SceneDocument.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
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
        path = fs::temp_directory_path() / ("whale_ref_remap_" + name + "_" + unique_suffix());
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

std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

EditorAssetRefComponent* reference_of(Scene& scene, Entity entity) {
    return scene.registry().try_get<EditorAssetRefComponent>(entity);
}

// The switch and its counters are process-wide. Restore the prior switch and
// clear the counters on BOTH entry and exit so an early REQUIRE cannot leak.
struct RemapGuard {
    explicit RemapGuard(bool enabled) : previous_(asset_reference_remap_enabled()) {
        reset_asset_reference_remap_stats();
        set_asset_reference_remap_enabled(enabled);
    }
    ~RemapGuard() {
        set_asset_reference_remap_enabled(previous_);
        reset_asset_reference_remap_stats();
    }
    RemapGuard(const RemapGuard&) = delete;
    RemapGuard& operator=(const RemapGuard&) = delete;

private:
    bool previous_;
};

bool no_counters() {
    const AssetReferenceRemapStats stats = asset_reference_remap_stats();
    return stats.remaps == 0 && stats.no_ops == 0 && stats.stale_skips == 0 &&
           stats.applied_renames == 0;
}

} // namespace

TEST_CASE(asset_reference_remap_gate_off_recovery_round_trip_is_unchanged) {
    RemapGuard guard(false);
    TempDir temp("off");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "existing.png", "png"));

    Scene scene;
    const Entity entity = scene.create();
    attach_asset_reference(scene, entity, root / "missing.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    SceneDocument document(scene, temp.path / "autosave.whalescene");
    document.set_external_components({make_editor_asset_ref_codec(scene)});
    std::string error;
    REQUIRE(document.save_as(temp.path / "scene.whalescene", &error));

    const std::vector<u8> before = encode_asset_reference(*reference_of(scene, entity));
    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate, root / "existing.png",
                                 root, &error));
    CHECK(reference_of(scene, entity)->status ==
          static_cast<u32>(AssetRefStatus::Resolved));
    CHECK(reference_of(scene, entity)->source_path == "missing.gltf");
    CHECK(reference_of(scene, entity)->resolved_path == "existing.png");
    CHECK(encode_asset_reference(*reference_of(scene, entity)) != before);
    CHECK(scan_missing_references(scene, root).empty());
    REQUIRE(document.save(&error));

    Scene loaded_scene;
    SceneDocument loaded_document(loaded_scene, temp.path / "autosave2.whalescene");
    loaded_document.set_external_components({make_editor_asset_ref_codec(loaded_scene)});
    REQUIRE(loaded_document.open(temp.path / "scene.whalescene", &error));
    REQUIRE(loaded_scene.registry().live_count() == 1);
    const EditorAssetRefComponent* loaded =
        reference_of(loaded_scene, loaded_scene.registry().entities().front());
    REQUIRE(loaded != nullptr);
    CHECK(loaded->source_path == "missing.gltf");
    CHECK(loaded->resolved_path == "existing.png");

    // The v1 codec emits exactly the legacy bytes when the guard is off.
    EditorAssetRefComponent expected;
    expected.kind = static_cast<u32>(AssetKind::Gltf);
    expected.status = static_cast<u32>(AssetRefStatus::Resolved);
    expected.source_path = "missing.gltf";
    expected.resolved_path = "existing.png";
    CHECK(encode_asset_reference(*loaded) == encode_asset_reference(expected));
    CHECK(asset_reference_remaps() == 0);
    CHECK(no_counters());
}

TEST_CASE(asset_reference_remap_locate_rewrites_both_paths_and_scan_is_clean) {
    RemapGuard guard(true);
    TempDir temp("moved");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "models" / "old" / "chest.gltf", "old"));
    REQUIRE(write_text(root / "models" / "new" / "chest.gltf", "new"));

    Scene scene;
    const Entity entity = scene.create();
    attach_asset_reference(scene, entity, root / "models" / "old" / "chest.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    CHECK(scan_missing_references(scene, root).empty());

    SceneDocument document(scene, temp.path / "autosave.whalescene");
    document.set_external_components({make_editor_asset_ref_codec(scene)});
    std::string error;
    REQUIRE(document.save_as(temp.path / "scene.whalescene", &error));

    // The asset is renamed on disk between the save and the dialog decision.
    std::error_code code;
    fs::remove(root / "models" / "old" / "chest.gltf", code);
    CHECK(!code);
    REQUIRE(scan_missing_references(scene, root).size() == 1);

    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate,
                                 root / "models" / "new" / "chest.gltf", root, &error));
    CHECK(reference_of(scene, entity)->source_path == "models/new/chest.gltf");
    CHECK(reference_of(scene, entity)->resolved_path == "models/new/chest.gltf");
    CHECK(reference_of(scene, entity)->status == static_cast<u32>(AssetRefStatus::Resolved));
    CHECK(scan_missing_references(scene, root).empty());
    CHECK(asset_reference_remaps() == 1);
    CHECK(asset_reference_applied_renames() == 1);
    CHECK(asset_reference_no_ops() == 0);

    REQUIRE(document.save_as(temp.path / "scene.whalescene", &error));
    const std::string saved = read_text(temp.path / "scene.whalescene");
    // The external codec hex-encodes its payload; the UTF-8 bytes of the new
    // path appear as hex and the stale path must be gone.
    CHECK(saved.find("6d6f64656c732f6e65772f63686573742e676c7466") != std::string::npos);
    CHECK(saved.find("6d6f64656c732f6f6c64") == std::string::npos);

    Scene loaded_scene;
    SceneDocument loaded_document(loaded_scene, temp.path / "autosave2.whalescene");
    loaded_document.set_external_components({make_editor_asset_ref_codec(loaded_scene)});
    REQUIRE(loaded_document.open(temp.path / "scene.whalescene", &error));
    REQUIRE(loaded_scene.registry().live_count() == 1);
    const EditorAssetRefComponent* loaded =
        reference_of(loaded_scene, loaded_scene.registry().entities().front());
    REQUIRE(loaded != nullptr);
    CHECK(loaded->source_path == "models/new/chest.gltf");
    CHECK(loaded->resolved_path == "models/new/chest.gltf");
    CHECK(scan_missing_references(loaded_scene, root).empty());
}

TEST_CASE(asset_reference_remap_stale_export_is_skipped_and_sibling_survives) {
    RemapGuard guard(true);
    TempDir temp("stale");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "old.png", "old"));
    REQUIRE(write_text(root / "valid.png", "valid"));

    Scene scene;
    const Entity stale = scene.create();
    const Entity sibling = scene.create();
    attach_asset_reference(scene, stale, root / "old.png", root,
                           static_cast<u32>(AssetKind::Image));
    attach_asset_reference(scene, sibling, root / "valid.png", root,
                           static_cast<u32>(AssetKind::Image));

    SceneDocument document(scene, temp.path / "autosave.whalescene");
    document.set_external_components({make_editor_asset_ref_codec(scene)});
    std::string error;
    REQUIRE(document.save_as(temp.path / "scene.whalescene", &error));

    // Rename between save and load; the scan latches the project root, then the
    // codec validates each persisted resolved path against it on load.
    std::error_code code;
    fs::rename(root / "old.png", root / "new.png", code);
    CHECK(!code);
    REQUIRE(scan_missing_references(scene, root).size() == 1);

    Scene loaded_scene;
    SceneDocument loaded_document(loaded_scene, temp.path / "autosave2.whalescene");
    loaded_document.set_external_components({make_editor_asset_ref_codec(loaded_scene)});
    REQUIRE(loaded_document.open(temp.path / "scene.whalescene", &error));
    REQUIRE(loaded_scene.registry().live_count() == 2);

    usize components = 0;
    for (const Entity entity : loaded_scene.registry().entities()) {
        const EditorAssetRefComponent* loaded = reference_of(loaded_scene, entity);
        if (loaded != nullptr) {
            ++components;
            // Codec load restores the persisted source path; resolved_path is
            // populated lazily by the next recovery/scan pass.
            CHECK(loaded->source_path == "valid.png");
        }
    }
    CHECK(components == 1);
    CHECK(asset_reference_stale_skips() == 1);
    CHECK(asset_reference_remaps() == 0);
    CHECK(asset_reference_applied_renames() == 0);
}

TEST_CASE(asset_reference_remap_is_idempotent_and_reuses_the_old_name) {
    RemapGuard guard(true);
    TempDir temp("idem");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "old.gltf", "old"));
    REQUIRE(write_text(root / "new.gltf", "new"));

    // Pure helper: a second identical rename is a no-op; renaming back restores.
    std::string source = "models/old/chest.gltf";
    std::string resolved = "models/old/chest.gltf";
    bool changed = false;
    REQUIRE(remap_asset_reference(source, resolved, "models/old", "models/new", changed));
    CHECK(changed);
    CHECK(source == "models/new/chest.gltf");
    CHECK(resolved == "models/new/chest.gltf");
    changed = false;
    REQUIRE(remap_asset_reference(source, resolved, "models/old", "models/new", changed));
    CHECK(!changed);
    CHECK(source == "models/new/chest.gltf");
    changed = false;
    REQUIRE(remap_asset_reference(source, resolved, "models/new", "models/old", changed));
    CHECK(changed);
    CHECK(source == "models/old/chest.gltf");
    CHECK(resolved == "models/old/chest.gltf");
    changed = true;
    CHECK(!remap_asset_reference(source, resolved, "", "models/new", changed));
    CHECK(!changed);
    CHECK(no_counters()); // the helper is pure: direct calls never count

    // Integrated path: the same Locate twice counts one remap and one no-op,
    // then locating the original file again reuses the old name correctly.
    Scene scene;
    const Entity entity = scene.create();
    attach_asset_reference(scene, entity, root / "old.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    std::string error;
    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate, root / "new.gltf",
                                 root, &error));
    CHECK(reference_of(scene, entity)->source_path == "new.gltf");
    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate, root / "new.gltf",
                                 root, &error));
    CHECK(reference_of(scene, entity)->source_path == "new.gltf");
    CHECK(asset_reference_remaps() == 1);
    CHECK(asset_reference_no_ops() == 1);
    CHECK(asset_reference_applied_renames() == 1);
    REQUIRE(apply_asset_recovery(scene, entity, AssetRecoveryAction::Locate, root / "old.gltf",
                                 root, &error));
    CHECK(reference_of(scene, entity)->source_path == "old.gltf");
    CHECK(reference_of(scene, entity)->resolved_path == "old.gltf");
    CHECK(asset_reference_remaps() == 2);
    CHECK(asset_reference_applied_renames() == 2);
}

TEST_CASE(asset_reference_remap_foreign_case_and_subpath_rules) {
    RemapGuard guard(true);

    std::string source = "models/old/textures/grit.png";
    std::string resolved;
    bool changed = false;
    REQUIRE(remap_asset_reference(source, resolved, "other/old", "other/new", changed));
    CHECK(!changed);
    CHECK(source == "models/old/textures/grit.png");
    CHECK(resolved.empty());

    changed = false;
    REQUIRE(remap_asset_reference(source, resolved, "models\\old", "models\\new", changed));
    CHECK(changed);
    CHECK(source == "models/new/textures/grit.png");
    CHECK(resolved.empty()); // an empty foreign field stays empty
    CHECK(no_counters());

    // Segment boundary, not string prefix: "models/older" must not match.
    std::string lookalike = "models/older/chest.gltf";
    changed = false;
    REQUIRE(remap_asset_reference(lookalike, resolved, "models/old", "models/new", changed));
    CHECK(!changed);
    CHECK(lookalike == "models/older/chest.gltf");

    std::string cased = "models/old/chest.gltf";
    changed = false;
    REQUIRE(remap_asset_reference(cased, resolved, "MODELS/OLD", "MODELS/NEW", changed));
#ifdef _WIN32
    CHECK(changed);
    CHECK(cased == "MODELS/NEW/chest.gltf");
#else
    CHECK(!changed);
    CHECK(cased == "models/old/chest.gltf");
#endif

    // Absolute or parent-escaping rename specs are refused without mutating.
    changed = true;
    CHECK(!remap_asset_reference(cased, resolved, "/absolute", "models/new", changed));
    CHECK(!changed);
    CHECK(!remap_asset_reference(cased, resolved, "models/../../old", "models/new", changed));
    CHECK(!changed);
#ifdef _WIN32
    CHECK(!remap_asset_reference(cased, resolved, "C:/old", "models/new", changed));
#endif
    CHECK(no_counters());
}

TEST_CASE(asset_reference_remap_ignored_stays_ignored_and_counters_reset) {
    RemapGuard guard(true);
    TempDir temp("ignored");
    const fs::path root = temp.path / "assets";
    REQUIRE(write_text(root / "existing.png", "png"));

    Scene scene;
    const Entity ignored = scene.create();
    attach_asset_reference(scene, ignored, root / "missing.gltf", root,
                           static_cast<u32>(AssetKind::Gltf));
    std::string error;
    REQUIRE(apply_asset_recovery(scene, ignored, AssetRecoveryAction::Ignore, {}, root, &error));
    REQUIRE(reference_of(scene, ignored)->status ==
            static_cast<u32>(AssetRefStatus::Ignored));

    bool changed = true;
    CHECK(!apply_asset_reference_remap(*reference_of(scene, ignored), "missing.gltf",
                                       "existing.png", changed));
    CHECK(!changed);
    CHECK(reference_of(scene, ignored)->source_path == "missing.gltf");
    CHECK(reference_of(scene, ignored)->resolved_path.empty());
    CHECK(reference_of(scene, ignored)->status == static_cast<u32>(AssetRefStatus::Ignored));
    CHECK(scan_missing_references(scene, root).empty());
    CHECK(no_counters());

    const Entity live = scene.create();
    attach_asset_reference(scene, live, root / "existing.png", root,
                           static_cast<u32>(AssetKind::Image));
    const std::string old_path = reference_of(scene, live)->source_path;
    changed = false;
    REQUIRE(apply_asset_reference_remap(*reference_of(scene, live), old_path, "moved.png",
                                        changed));
    CHECK(changed);
    CHECK(reference_of(scene, live)->source_path == "moved.png");
    CHECK(asset_reference_remaps() == 1);
    CHECK(asset_reference_no_ops() == 0);

    reset_asset_reference_remap_stats();
    CHECK(no_counters());
    const std::string replay_old = reference_of(scene, live)->source_path;
    changed = true;
    REQUIRE(apply_asset_reference_remap(*reference_of(scene, live), replay_old, "moved.png",
                                        changed));
    CHECK(!changed);
    CHECK(asset_reference_remaps() == 0);
    CHECK(asset_reference_no_ops() == 1);
    CHECK(reference_of(scene, live)->source_path == "moved.png");
    CHECK(reference_of(scene, ignored)->status == static_cast<u32>(AssetRefStatus::Ignored));
}
