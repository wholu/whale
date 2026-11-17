#include "whale/editor/Prefab.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

bool near(f32 a, f32 b) {
    return std::abs(a - b) < 1.0e-5f;
}

Entity make_entity(Scene& scene, std::string name, const Transform& local) {
    const Entity entity = scene.create_with_transform();
    if (entity == kInvalidEntity) {
        return entity;
    }
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::move(name)});
    scene.transforms().set_local(entity, local);
    return entity;
}

Prefab compact_prefab(const std::string& name) {
    Scene scene;
    const Entity root = make_entity(scene, "Root", Transform{});
    const Entity child = make_entity(scene, "Child", Transform{Vec3{0.0f, 2.0f, 0.0f},
                                                               Quat::identity(), Vec3::one()});
    CHECK(scene.set_parent(child, root));
    RenderableComponent renderable;
    renderable.mesh = 4u;
    renderable.material = 2u;
    scene.registry().emplace<RenderableComponent>(child, renderable);
    scene.transforms().resolve_all();

    return Prefab::capture(scene, root, scene.components(), name);
}

struct TempPrefabDir {
    std::filesystem::path path;

    TempPrefabDir() {
        const auto unique = std::to_string(
            static_cast<unsigned long long>(std::filesystem::file_time_type::clock::now()
                                                .time_since_epoch()
                                                .count()));
        path = std::filesystem::temp_directory_path() / ("whale-e2-" + unique);
        std::error_code code;
        std::filesystem::create_directories(path, code);
    }
    ~TempPrefabDir() {
        std::error_code code;
        std::filesystem::remove_all(path, code);
    }
};

} // namespace

TEST_CASE(prefab_round_trip_preserves_stable_ids_and_payloads) {
    Scene scene;
    const Entity root = make_entity(scene, "Root", Transform{Vec3{1.0f, 0.0f, 0.0f},
                                                              Quat::identity(), Vec3::one()});
    const Entity child = make_entity(scene, "Child", Transform{Vec3{0.0f, 2.0f, 0.0f},
                                                               Quat::identity(), Vec3::one()});
    REQUIRE(scene.set_parent(child, root));
    RenderableComponent renderable;
    renderable.mesh = 4u;
    renderable.material = 2u;
    scene.registry().emplace<RenderableComponent>(child, renderable);
    scene.transforms().resolve_all();

    Prefab prefab = Prefab::capture(scene, root, scene.components(), "Tree");
    REQUIRE(prefab.validate());
    REQUIRE(prefab.nodes.size() == 2u);
    CHECK(prefab.version == kPrefabFormatVersion);
    CHECK(prefab.root_local_id == 1u);
    CHECK(prefab.nodes[0].local_id == 1u);
    CHECK(prefab.nodes[0].ref == 1u);
    CHECK(prefab.nodes[1].local_id == 2u);
    CHECK(prefab.nodes[1].parent_local_id == 1u);
    CHECK(prefab.nodes[1].name == "Child");
    CHECK(!prefab.nodes[1].components.empty());

    const std::string first = prefab.serialize();
    CHECK(first.find("whaleprefab 2") == 0u);

    Prefab parsed;
    std::string error;
    REQUIRE(Prefab::parse(first, parsed, &error));
    CHECK(parsed.version == kPrefabFormatVersion);
    CHECK(parsed.id == prefab.id);
    CHECK(parsed.nodes.size() == prefab.nodes.size());
    CHECK(parsed.nodes[1].local_id == 2u);
    CHECK(parsed.nodes[1].ref == 2u);
    CHECK(parsed.nodes[1].parent_local_id == 1u);
    CHECK(parsed.nodes[1].name == "Child");
    CHECK(near(parsed.nodes[1].local.position.y, 2.0f));
 // Byte-stable: a second save of the parsed asset is identical.
    CHECK(parsed.serialize() == first);

    TempPrefabDir directory;
    const std::filesystem::path path = directory.path / "tree.whaleprefab";
    REQUIRE(prefab.save(path, &error));
    Prefab loaded;
    REQUIRE(Prefab::load(path, loaded, &error));
    CHECK(loaded.serialize() == first);
}

TEST_CASE(prefab_instantiates_one_hundred_instances) {
    PrefabLibrary library;
    const Prefab source = compact_prefab("Hundred");
    library.add(source);
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    std::unordered_set<Entity> roots;
    for (u32 index = 0; index < 100u; ++index) {
        Transform placement;
        placement.position = Vec3{static_cast<f32>(index) * 2.0f, 0.0f, 0.0f};
        const PrefabInstantiateResult result = prefabs.instantiate(id, placement);
        REQUIRE(result.ok());
        CHECK(roots.insert(result.root).second);
        CHECK(!result.created.empty());
    }
    CHECK(prefabs.instances().size() == 100u);
    CHECK(scene.registry().live_count() == 200u);
    for (usize index = 0; index < prefabs.instances().size(); ++index) {
        const PrefabInstance& instance = prefabs.instances()[index];
        const Entity child = prefabs.entity_for(instance.root, 2u);
        REQUIRE(child != kInvalidEntity);
        CHECK(scene.hierarchy().parent(child) == instance.root);
        CHECK(near(scene.registry().get<TransformComponent>(instance.root).local.position.x,
                   static_cast<f32>(index) * 2.0f));
    }
}

TEST_CASE(prefab_override_diff_and_selected_revert) {
    PrefabLibrary library;
    library.add(compact_prefab("Override"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity child = prefabs.entity_for(placed.root, 2u);
    REQUIRE(child != kInvalidEntity);

    Transform moved = scene.registry().get<TransformComponent>(child).local;
    moved.position.y += 1.5f;
    moved.scale.x = 3.0f;
    scene.transforms().set_local(child, moved);
    scene.registry().get<NameComponent>(child).name = "Child Override";

    std::string error;
    const usize count = prefabs.capture_overrides(placed.root, &error);
    REQUIRE(count >= 3u);
    CHECK(error.empty());

    const PrefabOverrideKey position_y{placed.root, 2u, "TransformComponent", "position.y"};
    const PrefabOverrideKey scale_x{placed.root, 2u, "TransformComponent", "scale.x"};
    const PrefabOverrideKey name_key{placed.root, 2u, "NameComponent", "name"};
    CHECK(prefabs.find_override(position_y) != nullptr);
    CHECK(prefabs.find_override(scale_x) != nullptr);
    CHECK(prefabs.find_override(name_key) != nullptr);

 // Reverting one key must leave the other two overrides and their values alone.
    REQUIRE(prefabs.revert_override(position_y, &error));
    CHECK(near(scene.registry().get<TransformComponent>(child).local.position.y, 2.0f));
    CHECK(near(scene.registry().get<TransformComponent>(child).local.scale.x, 3.0f));
    CHECK(scene.registry().get<NameComponent>(child).name == "Child Override");
    CHECK(prefabs.find_override(position_y) == nullptr);
    CHECK(prefabs.find_override(scale_x) != nullptr);
    CHECK(prefabs.find_override(name_key) != nullptr);
}

TEST_CASE(prefab_nested_override_survives_refresh_and_reports_conflict) {
 // Inner asset: root -> Bulb, Shade.
    Scene inner_scene;
    const Entity inner_root = make_entity(inner_scene, "Lamp", Transform{});
    const Entity bulb = make_entity(inner_scene, "Bulb", Transform{Vec3{1.0f, 0.0f, 0.0f},
                                                                   Quat::identity(), Vec3::one()});
    const Entity shade = make_entity(inner_scene, "Shade", Transform{Vec3{-1.0f, 0.0f, 0.0f},
                                                                    Quat::identity(), Vec3::one()});
    REQUIRE(inner_scene.set_parent(bulb, inner_root));
    REQUIRE(inner_scene.set_parent(shade, inner_root));
    inner_scene.transforms().resolve_all();
    Prefab inner = Prefab::capture(inner_scene, inner_root, inner_scene.components(), "Lamp");

    PrefabLibrary library;
    library.add(inner);
    const asset::AssetId inner_id = library.assets().front()->id;

 // Outer authoring scene: Base with one nested Lamp instance.
    Scene authoring;
    PrefabScene authoring_prefabs(authoring, &library);
    const Entity base = make_entity(authoring, "Base", Transform{});
    const PrefabInstantiateResult nested_placed = authoring_prefabs.instantiate(inner_id);
    REQUIRE(nested_placed.ok());
    REQUIRE(authoring.set_parent(nested_placed.root, base));
    authoring.transforms().resolve_all();
    Prefab outer = Prefab::capture(authoring, base, authoring.components(), "LampPost",
                                   &authoring_prefabs);
    REQUIRE(outer.nodes.size() == 2u);
    REQUIRE(outer.find(2u) != nullptr);
    CHECK(outer.find(2u)->nested_asset == inner_id);

    library.add(outer);
    const asset::AssetId outer_id = library.find_by_name("LampPost")->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(outer_id);
    REQUIRE(placed.ok());
    const Entity nested_root = prefabs.entity_for(placed.root, 2u);
    REQUIRE(nested_root != kInvalidEntity);
    const PrefabInstance* inner_instance = prefabs.find_instance(nested_root);
    REQUIRE(inner_instance != nullptr);
    const Entity bulb_entity = prefabs.entity_for(nested_root, 2u);
    const Entity shade_entity = prefabs.entity_for(nested_root, 3u);
    REQUIRE(bulb_entity != kInvalidEntity);
    REQUIRE(shade_entity != kInvalidEntity);

 // Override the bulb, then change the inner asset under the placement.
    Transform moved = scene.registry().get<TransformComponent>(bulb_entity).local;
    moved.position.x = 4.0f;
    scene.transforms().set_local(bulb_entity, moved);
    std::string error;
    REQUIRE(prefabs.capture_overrides(nested_root, &error) >= 1u);

    Prefab* inner_asset = library.find(inner_id);
    REQUIRE(inner_asset != nullptr);
    PrefabNode* bulb_node = inner_asset->find(2u);
    REQUIRE(bulb_node != nullptr);
    bulb_node->local.position.x = 9.0f;
    PrefabNode* shade_node = inner_asset->find(3u);
    REQUIRE(shade_node != nullptr);
    shade_node->local.position.x = -6.0f;
    ++inner_asset->revision;

    const PrefabRefreshResult refreshed = prefabs.refresh_instance(placed.root);
    CHECK(refreshed.refreshed);
 // The override wins and the moved baseline is reported as a conflict.
    CHECK(near(scene.registry().get<TransformComponent>(bulb_entity).local.position.x, 4.0f));
    CHECK(near(scene.registry().get<TransformComponent>(shade_entity).local.position.x, -6.0f));
    bool conflict = false;
    for (const PrefabConflict& entry : refreshed.conflicts) {
        if (entry.key.instance == nested_root && entry.key.local_id == 2u &&
            entry.key.component == "TransformComponent" && entry.key.field == "position.x") {
            conflict = true;
        }
    }
    CHECK(conflict);
}

TEST_CASE(prefab_instantiate_and_unpack_undo_are_exact) {
    PrefabLibrary library;
    library.add(compact_prefab("Undo"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    SceneSnapshotHistory history(document, undo);
    PrefabScene prefabs(scene, &library);
    prefabs.register_document(document);

    history.begin("Instantiate Prefab");
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const Entity child = prefabs.entity_for(root, 2u);
    REQUIRE(history.commit());
    CHECK(prefabs.instances().size() == 1u);
    CHECK(scene.registry().live_count() == 2u);

    REQUIRE(undo.undo());
    CHECK(scene.registry().live_count() == 0u);
    CHECK(prefabs.instances().empty());

    REQUIRE(undo.redo());
    CHECK(scene.registry().live_count() == 2u);
    CHECK(prefabs.instances().size() == 1u);
    const PrefabInstance* restored = prefabs.find_instance(root);
    REQUIRE(restored != nullptr);
    CHECK(prefabs.entity_for(root, 2u) == child);
    CHECK(scene.hierarchy().parent(child) == root);

 // Unpack keeps entities and components but drops every prefab binding.
    history.begin("Unpack Prefab");
    CHECK(prefabs.unpack(root) == 1u);
    REQUIRE(history.commit());
    CHECK(prefabs.instances().empty());
    CHECK(scene.registry().live_count() == 2u);
    CHECK(scene.registry().valid(child));

    REQUIRE(undo.undo());
    CHECK(prefabs.instances().size() == 1u);
    CHECK(prefabs.entity_for(root, 2u) == child);
}

TEST_CASE(prefab_undo_redo_preserves_packed_entity_handles) {
    PrefabLibrary library;
    library.add(compact_prefab("Handle"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    SceneSnapshotHistory history(document, undo);
    PrefabScene prefabs(scene, &library);
    prefabs.register_document(document);

    history.begin("Instantiate Prefab");
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const Entity child = prefabs.entity_for(root, 2u);
    REQUIRE(child != kInvalidEntity);
    REQUIRE(history.commit());

    REQUIRE(undo.undo());
    REQUIRE(undo.redo());

 // Undo snapshots round-trip through load_scene_json. The packed handle
 // generation, not just the entity index, must survive the restore.
    CHECK(prefabs.find_instance(root) != nullptr);
    CHECK(prefabs.entity_for(root, 2u) == child);
    CHECK(scene.registry().valid(root));
    CHECK(scene.registry().valid(child));
    CHECK(scene.hierarchy().parent(child) == root);
    CHECK(scene.registry().get<NameComponent>(child).name == "Child");
}

TEST_CASE(prefab_v1_document_migrates_to_current_format) {
    const std::string v1 =
        "whaleprefab 1\n"
        "name=Legacy\n"
        "id=1111111111111111:2222222222222222\n"
        "root=1\n"
        "node 1 0\n"
        "name=Root\n"
        "transform=0,0,0;0,0,0,1;1,1,1\n"
        "end\n"
        "node 2 1\n"
        "name=Child\n"
        "transform=0,3,0;0,0,0,1;1,1,1\n"
        "end\n";

    Prefab prefab;
    std::string error;
    REQUIRE(Prefab::parse(v1, prefab, &error));
    CHECK(prefab.version == kPrefabFormatVersion);
    REQUIRE(prefab.nodes.size() == 2u);
    CHECK(prefab.nodes[0].ref == 1u);
    CHECK(prefab.nodes[1].ref == 2u);
    CHECK(prefab.next_ref == 3u);
    CHECK(prefab.next_local_id == 3u);
    CHECK(prefab.nodes[1].parent_local_id == 1u);
    CHECK(near(prefab.nodes[1].local.position.y, 3.0f));

    const std::string upgraded = prefab.serialize();
    CHECK(upgraded.find("whaleprefab 2") == 0u);
    CHECK(upgraded.find("node 2 2 1") != std::string::npos);
}

TEST_CASE(prefab_nested_cycle_is_rejected_at_instantiate) {
    PrefabLibrary library;
    Prefab a;
    a.name = "A";
    a.id = asset::make_asset_id("A");
    a.root_local_id = 1;
    a.next_local_id = 2;
    a.next_ref = 2;
    PrefabNode a_root;
    a_root.local_id = 1;
    a_root.ref = 1;
    a.nodes.push_back(a_root);

    Prefab b;
    b.name = "B";
    b.id = asset::make_asset_id("B");
    b.root_local_id = 1;
    b.next_local_id = 2;
    b.next_ref = 2;
    PrefabNode b_root;
    b_root.local_id = 1;
    b_root.ref = 1;
    b.nodes.push_back(b_root);

    a.nodes.front().nested_asset = b.id;
    b.nodes.front().nested_asset = a.id;
    library.add(std::move(a));
    library.add(std::move(b));

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult result = prefabs.instantiate(asset::make_asset_id("A"));
    CHECK(!result.ok());
    CHECK(result.error.find("cycle") != std::string::npos);
    CHECK(prefabs.instances().empty());
    CHECK(scene.registry().live_count() == 0u);
    CHECK(library.has_cycle(*library.find_by_name("A")));
}

TEST_CASE(prefab_nested_instantiate_failure_removes_earlier_nested_entities) {
 // Inner asset has a child so a successful nested instantiation creates an
 // entity that does not belong to the outer node list.
    Scene inner_scene;
    const Entity inner_root = make_entity(inner_scene, "InnerRoot", Transform{});
    const Entity inner_child = make_entity(inner_scene, "InnerChild", Transform{});
    REQUIRE(inner_scene.set_parent(inner_child, inner_root));
    PrefabLibrary library;
    library.add(Prefab::capture(inner_scene, inner_root, inner_scene.components(), "Inner"));
    const asset::AssetId inner_id = library.find_by_name("Inner")->id;

    Prefab outer;
    outer.name = "Outer";
    outer.id = asset::make_asset_id("Outer");
    const u64 outer_root = outer.add_node(0, "OuterRoot", Transform{});
    const u64 good_node = outer.add_node(outer_root, "GoodNested", Transform{});
    const u64 missing_node = outer.add_node(outer_root, "MissingNested", Transform{});
    outer.root_local_id = outer_root;
    outer.find(good_node)->nested_asset = inner_id;
    outer.find(missing_node)->nested_asset = asset::make_asset_id("MissingPrefab");
    REQUIRE(outer.validate());

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult result = prefabs.instantiate(outer, Transform{});
    CHECK(!result.ok());
    CHECK(result.error.find("nested prefab") != std::string::npos);
    CHECK(prefabs.instances().empty());
 // The successful nested instance ran before the missing one; its entities
 // must be removed with the failed placement instead of leaking untracked.
    CHECK(scene.registry().live_count() == 0u);
}

TEST_CASE(prefab_truncated_component_payload_is_not_installed_as_defaults) {
    PrefabLibrary library;
    Prefab& stored = library.add(compact_prefab("Truncated"));
    PrefabNode* child_node = stored.find(2);
    REQUIRE(child_node != nullptr);
    const auto renderable = std::find_if(child_node->components.begin(), child_node->components.end(),
                                         [](const PrefabComponentData& component) {
                                             return component.name == "RenderableComponent";
                                         });
    REQUIRE(renderable != child_node->components.end());
    REQUIRE(renderable->data.size() > 1u);
    renderable->data.resize(renderable->data.size() - 1u);

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult result = prefabs.instantiate(stored.id, Transform{});
    REQUIRE(result.ok());
    const Entity child = prefabs.entity_for(result.root, 2u);
    REQUIRE(child != kInvalidEntity);
 // A rejected payload leaves no component at all; it must not fall back to
 // a default-valued component that looks authored.
    CHECK(!scene.registry().has<RenderableComponent>(child));
    CHECK(scene.registry().has<NameComponent>(child));
}

TEST_CASE(prefab_instance_table_round_trips) {
    PrefabLibrary library;
    library.add(compact_prefab("Table"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(
        id, Transform{Vec3{2.0f, 1.0f, 0.0f}, Quat::identity(), Vec3::one()});
    REQUIRE(placed.ok());
    const Entity child = prefabs.entity_for(placed.root, 2u);
    Transform moved = scene.registry().get<TransformComponent>(child).local;
    moved.position.z = 7.0f;
    scene.transforms().set_local(child, moved);
    std::string error;
    REQUIRE(prefabs.capture_overrides(placed.root, &error) >= 1u);

    const std::string table = prefabs.serialize([](Entity entity) { return entity; });
    CHECK(table.find("whaleprefabstate 2") == 0u);
    CHECK(table.find("override ") != std::string::npos);

 // Deserialize into the same scene with identity serial mapping.
    PrefabScene restored(scene, &library);
    REQUIRE(restored.deserialize(table, [](u32 serial) { return static_cast<Entity>(serial); },
                                 &error));
    CHECK(restored.instances().size() == 1u);
    const PrefabInstance* instance = restored.find_instance(placed.root);
    REQUIRE(instance != nullptr);
    CHECK(restored.entity_for(placed.root, 2u) == child);
    CHECK(!restored.overrides().empty());
    const PrefabOverrideKey key{placed.root, 2u, "TransformComponent", "position.z"};
    CHECK(restored.find_override(key) != nullptr);
}

// ---------------------------------------------------------------------------
// Opt-in save-revision contract
//


// injected root decorators or KeepRebuildCounter token, so Prefab::revision is
// the save-revision analogue; the reference "procedural saves" map to Whale's
// load/parse/deserialize paths, which never bump. No format change.
//
// The gate is process-wide and defaults OFF, so each case restores the prior
// value and resets the counters when it leaves scope.
// ---------------------------------------------------------------------------
namespace {

class ScopedPrefabSaveRevision final {
public:
    explicit ScopedPrefabSaveRevision(bool enabled)
        : previous_(prefab_save_revision_enabled()) {
        reset_prefab_revision_stats();
        set_prefab_save_revision_enabled(enabled);
    }

    ~ScopedPrefabSaveRevision() {
        set_prefab_save_revision_enabled(previous_);
        reset_prefab_revision_stats();
    }

    ScopedPrefabSaveRevision(const ScopedPrefabSaveRevision&) = delete;
    ScopedPrefabSaveRevision& operator=(const ScopedPrefabSaveRevision&) = delete;

private:
    bool previous_ = false;
};

// A settings-only edit: it goes through the public mutable node handle and does
// not use add_node/remove_node, so it carries no structural bump of its own.
bool rename_child(Prefab& prefab, const std::string& name) {
    PrefabNode* child = prefab.find(2u);
    if (child == nullptr) {
        return false;
    }
    child->name = name;
    return true;
}

} // namespace

TEST_CASE(prefab_save_revision_gate_off_keeps_settings_edit_parity) {
    ScopedPrefabSaveRevision gate(false);
    TempPrefabDir directory;
    const std::filesystem::path path = directory.path / "gate_off.whaleprefab";

    Prefab authored = compact_prefab("GateOff");
    const asset::AssetId id = authored.id;
    const u32 revision = authored.revision;
    REQUIRE(rename_child(authored, "Renamed"));

    PrefabLibrary library;
    std::string error;
    REQUIRE(library.save_file(path, authored, &error));
    CHECK(error.empty());
    const Prefab* stored = library.find(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->revision == revision);
    Prefab loaded;
    REQUIRE(Prefab::load(path, loaded, &error));
    CHECK(loaded.serialize() == stored->serialize());

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const PrefabRefreshResult result = prefabs.refresh_instance(placed.root);
    CHECK(result.refreshed);
    CHECK(!result.stale);
    CHECK(result.stale_count == 0u);
    CHECK(prefab_revision_stats().stale_instances == 0u);
    CHECK(prefab_refresh_status(result, 1u).find("stale") == std::string::npos);
}

TEST_CASE(prefab_save_revision_bumps_once_on_every_non_procedural_save_path) {
    ScopedPrefabSaveRevision gate(true);
    TempPrefabDir directory;
    std::string error;

 // Prefab::save after a settings-only edit.
    Prefab direct = compact_prefab("DirectSave");
    const u32 direct_before = direct.revision;
    REQUIRE(rename_child(direct, "Renamed"));
    REQUIRE(direct.save(directory.path / "direct.whaleprefab", &error));
    CHECK(direct.revision == direct_before + 1u);
    CHECK(prefab_revision_stats().revision_bumps == 1u);
    {
 // The committed token is the one written to disk, not a stale one.
        std::ifstream file(directory.path / "direct.whaleprefab");
        REQUIRE(file.is_open());
        std::string line;
        bool found = false;
        while (std::getline(file, line)) {
            if (line == "revision=" + std::to_string(direct.revision)) {
                found = true;
                break;
            }
        }
        CHECK(found);
    }

 // PrefabLibrary::save_file takes the same single bump site.
    Prefab authored = compact_prefab("LibrarySave");
    const asset::AssetId id = authored.id;
    const u32 library_before = authored.revision;
    PrefabLibrary library;
    REQUIRE(library.save_file(directory.path / "library.whaleprefab", authored, &error));
    Prefab* stored = library.find(id);
    REQUIRE(stored != nullptr);
    CHECK(stored->revision == library_before + 1u);

 // Structural edits keep their existing single bump; a following save does
 // not add a second one.
    const u32 structural_before = stored->revision;
    const u64 added = stored->add_node(stored->root_local_id, "Extra", Transform{});
    REQUIRE(added != 0u);
    CHECK(stored->revision == structural_before + 1u);
    REQUIRE(stored->save(directory.path / "library.whaleprefab", &error));
    CHECK(stored->revision == structural_before + 1u);
    REQUIRE(stored->remove_node(added));
    CHECK(stored->revision == structural_before + 2u);
    REQUIRE(stored->save(directory.path / "library.whaleprefab", &error));
    CHECK(stored->revision == structural_before + 2u);
    CHECK(prefab_revision_stats().revision_bumps == 4u);
}

TEST_CASE(prefab_save_revision_procedural_paths_do_not_bump) {
    ScopedPrefabSaveRevision gate(true);
    TempPrefabDir directory;
    const std::string text = compact_prefab("Procedural").serialize();
    Prefab parsed;
    std::string error;
    REQUIRE(Prefab::parse(text, parsed, &error));
    const u32 revision = parsed.revision;
    CHECK(revision == 1u);
    CHECK(parsed.serialize() == text);

    const std::filesystem::path path = directory.path / "procedural.whaleprefab";
    {
        std::ofstream file(path, std::ios::binary);
        REQUIRE(file.is_open());
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    Prefab loaded;
    REQUIRE(Prefab::load(path, loaded, &error));
    CHECK(loaded.revision == revision);
    CHECK(loaded.serialize() == text);

    PrefabLibrary library;
    library.add(loaded);
    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(loaded.id);
    REQUIRE(placed.ok());
    const std::string table = prefabs.serialize([](Entity entity) { return entity; });
    PrefabScene restored(scene, &library);
    REQUIRE(restored.deserialize(table, [](u32 serial) { return static_cast<Entity>(serial); },
                                  &error));
    CHECK(library.find(loaded.id)->revision == revision);

    const PrefabRevisionStats stats = prefab_revision_stats();
    CHECK(stats.revision_bumps == 0u);
    CHECK(stats.stale_instances == 0u);
    CHECK(stats.procedural_skips >= 3u);
}

TEST_CASE(prefab_save_revision_stale_signal_clears_on_second_refresh) {
    ScopedPrefabSaveRevision gate(true);
    TempPrefabDir directory;
    PrefabLibrary library;
    library.add(compact_prefab("Stale"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const PrefabInstance* binding = prefabs.find_instance(placed.root);
    REQUIRE(binding != nullptr);
    const u32 applied = binding->applied_revision;

    Prefab& asset = *library.find(id);
    REQUIRE(rename_child(asset, "Authored Rename"));
    std::string error;
    REQUIRE(asset.save(directory.path / "stale.whaleprefab", &error));
    CHECK(asset.revision == applied + 1u);
    reset_prefab_revision_stats();

    const PrefabRefreshResult first = prefabs.refresh_instance(placed.root);
    CHECK(first.refreshed);
    CHECK(first.stale);
    CHECK(first.stale_count == 1u);
    CHECK(prefab_revision_stats().stale_instances == 1u);
    CHECK(prefab_refresh_status(first, 1u).find("stale") != std::string::npos);

    const PrefabRefreshResult second = prefabs.refresh_instance(placed.root);
    CHECK(second.refreshed);
    CHECK(!second.stale);
    CHECK(second.stale_count == 0u);
}

TEST_CASE(prefab_save_revision_stale_and_conflicts_coexist_without_losing_overrides) {
    ScopedPrefabSaveRevision gate(true);
    TempPrefabDir directory;
    PrefabLibrary library;
    library.add(compact_prefab("Orthogonal"));
    const asset::AssetId id = library.assets().front()->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity child = prefabs.entity_for(placed.root, 2u);
    REQUIRE(child != kInvalidEntity);

    Transform moved = scene.registry().get<TransformComponent>(child).local;
    moved.position.y += 1.5f;
    scene.transforms().set_local(child, moved);
    std::string error;
    REQUIRE(prefabs.capture_override(placed.root, 2u, "TransformComponent", "position.y",
                                     &error));

    Prefab& asset = *library.find(id);
    PrefabNode* child_node = asset.find(2u);
    REQUIRE(child_node != nullptr);
    child_node->local.position.y = 9.0f;
    REQUIRE(asset.save(directory.path / "orthogonal.whaleprefab", &error));
    reset_prefab_revision_stats();

    const PrefabRefreshResult result = prefabs.refresh_instance(placed.root);
    CHECK(result.refreshed);
    CHECK(result.stale);
    CHECK(result.stale_count == 1u);
    CHECK(result.conflicts.size() == 1u);
    CHECK(near(scene.registry().get<TransformComponent>(child).local.position.y, 3.5f));
}

TEST_CASE(prefab_save_revision_nested_child_bump_propagates_through_refresh_all) {
    ScopedPrefabSaveRevision gate(true);
    TempPrefabDir directory;
    std::string error;

    PrefabLibrary library;
    library.add(compact_prefab("Child"));
    const asset::AssetId child_id = library.find_by_name("Child")->id;

    Prefab outer;
    outer.name = "Parent";
    outer.id = asset::make_asset_id("Parent");
    const u64 outer_root = outer.add_node(0u, "ParentRoot", Transform{});
    const u64 nested_node = outer.add_node(outer_root, "Nested", Transform{});
    outer.root_local_id = outer_root;
    outer.find(nested_node)->nested_asset = child_id;
    REQUIRE(outer.validate());
 // Clear the structural bump latch before the placement is created.
    REQUIRE(outer.save(directory.path / "parent_seed.whaleprefab", &error));
    library.add(outer);
    const asset::AssetId parent_id = library.find_by_name("Parent")->id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    const PrefabInstantiateResult placed = prefabs.instantiate(parent_id);
    REQUIRE(placed.ok());
    const Entity nested_root = prefabs.entity_for(placed.root, nested_node);
    REQUIRE(nested_root != kInvalidEntity);
    REQUIRE(prefabs.find_instance(nested_root) != nullptr);
    REQUIRE(prefabs.instances().size() == 2u);

    Prefab& child_asset = *library.find(child_id);
    REQUIRE(rename_child(child_asset, "Renamed Child"));
    Prefab& parent_asset = *library.find(parent_id);
    REQUIRE(rename_child(parent_asset, "Renamed Parent"));
    REQUIRE(child_asset.save(directory.path / "child.whaleprefab", &error));
    REQUIRE(parent_asset.save(directory.path / "parent.whaleprefab", &error));
    reset_prefab_revision_stats();

    const PrefabRefreshResult result = prefabs.refresh_all();
    CHECK(result.refreshed);
    const PrefabRevisionStats stats = prefab_revision_stats();
    CHECK(stats.stale_instances == 2u);

    const PrefabInstance* outer_binding = prefabs.find_instance(placed.root);
    const PrefabInstance* nested_binding = prefabs.find_instance(nested_root);
    REQUIRE(outer_binding != nullptr);
    REQUIRE(nested_binding != nullptr);
    CHECK(outer_binding->applied_revision == parent_asset.revision);
    CHECK(nested_binding->applied_revision == child_asset.revision);
}
