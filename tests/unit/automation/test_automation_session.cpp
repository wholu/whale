#include "AutomationTestSupport.h"
#include "whale/automation/LightComponent.h"
#include "whale/core/AtomicFile.h"
#include "whale/editor/ContentBrowser.h"

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

namespace {

// Scans the directory instead of testing one fixed legacy `.tmp` name: the writer now uses a
// host-unique `.whaletmp<token>` sibling, so the old assertion could not fail.
bool has_atomic_temp(const std::filesystem::path& directory) {
    std::error_code code;
    for (const auto& entry : std::filesystem::directory_iterator(directory, code)) {
        if (code) {
            return false;
        }
        std::error_code file_code;
        if (entry.is_regular_file(file_code) && !file_code &&
            whale::core::is_atomic_temp(entry.path())) {
            return true;
        }
    }
    return false;
}

Json make_create(Entity parent = kInvalidEntity) {
    Json params = Json::object();
    params.set("name", parent == kInvalidEntity ? "Box" : "Child");
    if (parent != kInvalidEntity) {
        params.set("parent", Json(static_cast<i64>(parent)));
    }
    return params;
}

} // namespace

TEST_CASE(automation_create_update_delete_undo_redo) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
    CHECK(session.revision() == 1u);

    Json create = make_create();
    create.set("revision", Json(1));
    Json create_position = Json::array();
    create_position.push(Json(1.0));
    create_position.push(Json(2.0));
    create_position.push(Json(3.0));
    create.set("position", std::move(create_position));
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const Entity box = created.find("entity")->as_u32();
    CHECK(created.find("revision")->as_u64() == 2u);

    Json update = Json::object();
    update.set("revision", Json(2));
    update.set("entity", Json(box));
    update.set("name", "Updated Box");
    const Json updated = result_of(session, "entity.update", update);
    REQUIRE(updated.is_object());
    CHECK(updated.find("revision")->as_u64() == 3u);

    Json set_transform = Json::object();
    Json transform_value = Json::object();
    Json position = Json::array();
    position.push(Json(4.0));
    position.push(Json(5.0));
    position.push(Json(6.0));
    transform_value.set("position", std::move(position));
    set_transform.set("revision", Json(3));
    set_transform.set("entity", Json(box));
    set_transform.set("component", "TransformComponent");
    set_transform.set("value", std::move(transform_value));
    REQUIRE(result_of(session, "component.set", set_transform).is_object());

    Json get_transform = Json::object();
    get_transform.set("entity", Json(box));
    get_transform.set("component", "TransformComponent");
    const Json transform = result_of(session, "component.get", get_transform);
    REQUIRE(transform.is_object());
    CHECK(transform.find("value")->find("position")->as_array()[0].as_number() == 4.0);
    CHECK(transform.find("value")->find("position")->as_array()[2].as_number() == 6.0);

    Json material = Json::object();
    material.set("revision", Json(4));
    material.set("entity", Json(box));
    Json base_color = Json::array();
    base_color.push(Json(0.8));
    base_color.push(Json(0.2));
    base_color.push(Json(0.1));
    base_color.push(Json(1.0));
    material.set("base_color", std::move(base_color));
    material.set("metallic", Json(0.25));
    material.set("roughness", Json(0.35));
    const Json assigned = result_of(session, "material.assign", material);
    REQUIRE(assigned.is_object());
    CHECK(assigned.find("material")->find("metallic")->as_number() == 0.25);

    Json light = Json::object();
    light.set("revision", Json(5));
    light.set("name", "Key Light");
    light.set("kind", "point");
    light.set("intensity", Json(8.0));
    light.set("range", Json(12.0));
    const Json created_light = result_of(session, "light.create", light);
    REQUIRE(created_light.is_object());
    const Entity light_entity = created_light.find("entity")->as_u32();
    CHECK(created_light.find("light")->find("kind")->as_u32() == static_cast<u32>(LightKind::Point));

    Json light_update = Json::object();
    light_update.set("revision", Json(6));
    light_update.set("entity", Json(light_entity));
    light_update.set("intensity", Json(12.0));
    REQUIRE(result_of(session, "light.update", light_update).is_object());

    Json selection = Json::object();
    selection.set("revision", Json(7));
    Json selected = Json::array();
    selected.push(Json(box));
    selected.push(Json(light_entity));
    selection.set("entities", std::move(selected));
    const Json selected_result = result_of(session, "selection.set", selection);
    REQUIRE(selected_result.is_object());
    CHECK(selected_result.find("selection")->as_array().size() == 2u);
    CHECK(selected_result.find("active")->as_u32() == light_entity);

    Json delete_params = Json::object();
    delete_params.set("revision", Json(8));
    delete_params.set("entity", Json(box));
    const Json deleted = result_of(session, "entity.delete", delete_params);
    REQUIRE(deleted.is_object());
    CHECK(deleted.find("removed")->as_u64() == 1u);
    CHECK(session.scene().registry().live_count() == 1u);

    Json undo = Json::object();
    undo.set("revision", Json(9));
    const Json undone = result_of(session, "undo", undo);
    REQUIRE(undone.is_object());
    CHECK(undone.find("revision")->as_u64() == 10u);
    CHECK(session.scene().registry().live_count() == 2u);

    Json redo = Json::object();
    redo.set("revision", Json(10));
    const Json redone = result_of(session, "redo", redo);
    REQUIRE(redone.is_object());
    CHECK(redone.find("revision")->as_u64() == 11u);
    CHECK(session.scene().registry().live_count() == 1u);

    Json undo_again = Json::object();
    undo_again.set("revision", Json(11));
    REQUIRE(result_of(session, "undo", undo_again).is_object());
    CHECK(session.scene().registry().live_count() == 2u);

    Json get_name = Json::object();
    get_name.set("entity", Json(box));
    get_name.set("component", "NameComponent");
    const Json name = result_of(session, "component.get", get_name);
    REQUIRE(name.is_object());
    CHECK(name.find("value")->find("name")->as_string() == "Updated Box");

    Json save = Json::object();
    save.set("revision", Json(12));
    save.set("path", "scenes/out.whalescene");
    const Json saved = result_of(session, "scene.save", save);
    REQUIRE(saved.is_object());
    CHECK(saved.find("saved")->as_bool());
    CHECK(saved.find("revision")->as_u64() == 12u);
    CHECK(!session.document().dirty());

    const std::string contents = project.read_file("scenes/out.whalescene");
    std::string parse_error;
    const Json document = Json::parse(contents, &parse_error);
    CHECK(parse_error.empty());
    CHECK(document.find("format")->as_string() == "whalescene");
    CHECK(document.find("entities")->as_array().size() == 2u);
    CHECK(contents.find("LightComponent") != std::string::npos);
    CHECK(contents.find("EditorMaterialComponent") != std::string::npos);
    CHECK(!std::filesystem::exists(project.root / "scenes" / "out.whalescene.tmp"));
}

TEST_CASE(automation_stale_revision_conflict) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = make_create();
    create.set("revision", Json(1));
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const Entity box = created.find("entity")->as_u32();
    CHECK(session.revision() == 2u);

    Json update = Json::object();
    update.set("revision", Json(1));
    update.set("entity", Json(box));
    update.set("name", "Stale");
    const Json conflict = invoke(session, "entity.update", update);
    CHECK(error_code(conflict) == "conflict");
    const Json* data = conflict.find("error")->find("data");
    REQUIRE(data != nullptr);
    CHECK(data->find("revision")->as_u64() == 2u);
    CHECK(data->find("expected")->as_u64() == 1u);
    CHECK(session.revision() == 2u);

    Json get_name = Json::object();
    get_name.set("entity", Json(box));
    get_name.set("component", "NameComponent");
    const Json name = result_of(session, "component.get", get_name);
    CHECK(name.find("value")->find("name")->as_string() == "Box");

    update.set("revision", Json(2));
    CHECK(result_of(session, "entity.update", update).is_object());
    CHECK(session.revision() == 3u);
}

TEST_CASE(automation_dry_run_does_not_mutate) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = make_create();
    create.set("revision", Json(1));
    REQUIRE(result_of(session, "entity.create", create).is_object());
    CHECK(session.revision() == 2u);

    Json dry_create = Json::object();
    dry_create.set("revision", Json(2));
    dry_create.set("name", "Sphere");
    dry_create.set("dry_run", Json(true));
    const Json dry = result_of(session, "entity.create", dry_create);
    REQUIRE(dry.is_object());
    CHECK(!dry.find("applied")->as_bool());
    CHECK(dry.find("dry_run")->as_bool());
    CHECK(dry.find("would_change")->as_bool());
    CHECK(dry.find("revision")->as_u64() == 2u);
    REQUIRE(dry.find("diff")->is_array());
    REQUIRE(dry.find("diff")->as_array().size() == 1u);
    CHECK(dry.find("diff")->as_array()[0].find("op")->as_string() == "create");
    CHECK(session.scene().registry().live_count() == 1u);
    CHECK(session.revision() == 2u);
    CHECK(session.undo_stack().undo_size() == 1u);

    Json real_create = Json::object();
    real_create.set("revision", Json(2));
    real_create.set("name", "Sphere");
    const Json real = result_of(session, "entity.create", real_create);
    REQUIRE(real.is_object());
    CHECK(real.find("revision")->as_u64() == 3u);
    CHECK(session.scene().registry().live_count() == 2u);

    Entity box = kInvalidEntity;
    for (Entity entity : session.scene().registry().entities()) {
        if (const NameComponent* name = session.scene().registry().try_get<NameComponent>(entity);
            name != nullptr && name->name == "Box") {
            box = entity;
        }
    }
    REQUIRE(box != kInvalidEntity);

    Json dry_delete = Json::object();
    dry_delete.set("revision", Json(3));
    dry_delete.set("entity", Json(box));
    dry_delete.set("dry_run", Json(true));
    const Json dry_deleted = result_of(session, "entity.delete", dry_delete);
    REQUIRE(dry_deleted.is_object());
    CHECK(dry_deleted.find("diff")->as_array()[0].find("op")->as_string() == "delete");
    CHECK(session.scene().registry().live_count() == 2u);
    CHECK(session.revision() == 3u);

    Json dry_set = Json::object();
    Json value = Json::object();
    Json position = Json::array();
    position.push(Json(9.0));
    position.push(Json(0.0));
    position.push(Json(0.0));
    value.set("position", std::move(position));
    dry_set.set("revision", Json(3));
    dry_set.set("entity", Json(box));
    dry_set.set("component", "TransformComponent");
    dry_set.set("value", std::move(value));
    dry_set.set("dry_run", Json(true));
    const Json dry_updated = result_of(session, "component.set", dry_set);
    REQUIRE(dry_updated.is_object());
    CHECK(dry_updated.find("diff")->as_array()[0].find("op")->as_string() == "update");
    CHECK(dry_updated.find("diff")->as_array()[0].find("fields")->as_array()[0].as_string() ==
          "transform.position");

    Json get_transform = Json::object();
    get_transform.set("entity", Json(box));
    get_transform.set("component", "TransformComponent");
    const Json transform = result_of(session, "component.get", get_transform);
    CHECK(transform.find("value")->find("position")->as_array()[0].as_number() == 0.0);
    CHECK(session.revision() == 3u);
}

TEST_CASE(automation_atomic_save_and_replace) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    project.write_file("scenes/atomic.whalescene",
                       "{\"format\":\"whalescene\",\"version\":2,\"entities\":[]}");

    Json create = make_create();
    create.set("revision", Json(1));
    REQUIRE(result_of(session, "entity.create", create).is_object());

    Json save = Json::object();
    save.set("revision", Json(2));
    save.set("path", "scenes/atomic.whalescene");
    REQUIRE(result_of(session, "scene.save", save).is_object());
    std::string parse_error;
    Json document = Json::parse(project.read_file("scenes/atomic.whalescene"), &parse_error);
    CHECK(parse_error.empty());
    CHECK(document.find("entities")->as_array().size() == 1u);
    CHECK(!has_atomic_temp(project.root / "scenes"));

    Json second = make_create();
    second.set("revision", Json(2));
    second.set("name", "Second");
    REQUIRE(result_of(session, "entity.create", second).is_object());

    Json save_second = Json::object();
    save_second.set("revision", Json(3));
    save_second.set("path", "scenes/atomic.whalescene");
    REQUIRE(result_of(session, "scene.save", save_second).is_object());
    document = Json::parse(project.read_file("scenes/atomic.whalescene"), &parse_error);
    CHECK(parse_error.empty());
    CHECK(document.find("entities")->as_array().size() == 2u);
    CHECK(!has_atomic_temp(project.root / "scenes"));
}

TEST_CASE(automation_external_edit_bumps_revision) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = make_create();
    create.set("revision", Json(1));
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const Entity box = created.find("entity")->as_u32();
    CHECK(session.revision() == 2u);

    session.note_external_edit();
    CHECK(session.revision() == 3u);

    Json update = Json::object();
    update.set("revision", Json(2));
    update.set("entity", Json(box));
    update.set("name", "Stale");
    CHECK(error_code(invoke(session, "entity.update", update)) == "conflict");

    update.set("revision", Json(3));
    CHECK(result_of(session, "entity.update", update).is_object());
    CHECK(session.revision() == 4u);
}

TEST_CASE(automation_hierarchy_and_subtree_delete) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json parent_params = make_create();
    parent_params.set("revision", Json(1));
    const Json parent_created = result_of(session, "entity.create", parent_params);
    REQUIRE(parent_created.is_object());
    const Entity parent = parent_created.find("entity")->as_u32();

    Json child_params = make_create(parent);
    child_params.set("revision", Json(2));
    const Json child_created = result_of(session, "entity.create", child_params);
    REQUIRE(child_created.is_object());
    const Entity child = child_created.find("entity")->as_u32();

    const Json listed = result_of(session, "entity.list");
    REQUIRE(listed.is_object());
    REQUIRE(listed.find("entities")->as_array().size() == 2u);
    bool parent_link_seen = false;
    for (const Json& entity : listed.find("entities")->as_array()) {
        if (entity.find("entity")->as_u32() == child) {
            parent_link_seen = entity.find("parent")->as_i64() == static_cast<i64>(parent);
        }
    }
    CHECK(parent_link_seen);

    Json delete_parent = Json::object();
    delete_parent.set("revision", Json(3));
    delete_parent.set("entity", Json(parent));
    const Json deleted = result_of(session, "entity.delete", delete_parent);
    REQUIRE(deleted.is_object());
    CHECK(deleted.find("removed")->as_u64() == 2u);
    CHECK(session.scene().registry().live_count() == 0u);

    Json undo = Json::object();
    undo.set("revision", Json(4));
    REQUIRE(result_of(session, "undo", undo).is_object());
    CHECK(session.scene().registry().live_count() == 2u);
    CHECK(session.scene().hierarchy().parent(child) == parent);
}

TEST_CASE(automation_save_refuses_a_non_scene_target) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json save = Json::object();
    save.set("revision", Json(1));
    save.set("path", "CMakeLists.txt");
    const Json rejected = invoke(session, "scene.save", save);
    CHECK(error_code(rejected) == "invalid_path");

    save.set("path", "scenes/generated.whalescene");
    const Json accepted = invoke(session, "scene.save", save);
    REQUIRE(accepted.is_object());
    CHECK(accepted.find("result") != nullptr);
    CHECK(std::filesystem::exists(project.root / "scenes" / "generated.whalescene"));
}

TEST_CASE(automation_assets_query_and_log) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    const Json assets = result_of(session, "asset.list");
    REQUIRE(assets.is_object());
    CHECK(assets.find("count")->as_u64() >= 2u);

    Json search = Json::object();
    search.set("query", "triangle");
    const Json found = result_of(session, "asset.search", search);
    REQUIRE(found.is_object());
    REQUIRE(found.find("assets")->as_array().size() == 1u);
    CHECK(found.find("assets")->as_array()[0].find("kind")->as_string() == "Mesh");

    Json validate = Json::object();
    validate.set("path", "assets/triangle.gltf");
    const Json valid = result_of(session, "asset.validate", validate);
    REQUIRE(valid.is_object());
    CHECK(valid.find("valid")->as_bool());
    CHECK(valid.find("read_only")->as_bool());

    Json missing = Json::object();
    missing.set("path", "assets/missing.gltf");
    const Json missing_result = result_of(session, "asset.validate", missing);
    REQUIRE(missing_result.is_object());
    CHECK(!missing_result.find("valid")->as_bool());

    Json read = Json::object();
    read.set("path", "assets/notes.txt");
    const Json contents = result_of(session, "asset.read", read);
    REQUIRE(contents.is_object());
    CHECK(contents.find("encoding")->as_string() == "utf8");
    CHECK(contents.find("data")->as_string() == "automation notes\n");

    Json tail = Json::object();
    tail.set("lines", Json(10));
    const Json log = result_of(session, "log.tail", tail);
    REQUIRE(log.is_object());
    CHECK(log.find("lines")->is_array());

    const Json selection = result_of(session, "selection.get");
    REQUIRE(selection.is_object());
    CHECK(selection.find("entities")->as_array().empty());

    const Json query = result_of(session, "scene.query");
    REQUIRE(query.is_object());
    CHECK(query.find("write_enabled")->as_bool());
    CHECK(query.find("entity_count")->as_u64() == 0u);
}

TEST_CASE(automation_selection_undo_outlives_a_borrowed_session) {
    TempProject project;
    Scene scene;
    editor::SceneDocument document(scene, project.root / ".whale" / "autosave.whalescene");
    editor::UndoStack undo;
    editor::Selection selection;
    const Entity first = scene.create_with_transform();
    const Entity second = scene.create_with_transform();

    AutomationBindings bindings;
    bindings.scene = &scene;
    bindings.document = &document;
    bindings.undo = &undo;
    bindings.selection = &selection;
    {
        AutomationSession session(make_config(project, true), bindings);
        Json params = Json::object();
        params.set("revision", Json(session.revision()));
        Json entities = Json::array();
        entities.push(Json(first));
        entities.push(Json(second));
        params.set("entities", std::move(entities));
        REQUIRE(result_of(session, "selection.set", params).is_object());
        REQUIRE(selection.size() == 2u);
    }

 // The session is gone, but the editor-owned undo stack still holds the
 // callbacks. They must restore into the borrowed selection, not `this`.
    selection.clear();
    REQUIRE(undo.undo());
    CHECK(selection.empty());
    REQUIRE(undo.redo());
    CHECK(selection.size() == 2u);
    CHECK(selection.contains(first));
    CHECK(selection.contains(second));
}

TEST_CASE(automation_scene_open_clears_old_snapshot_history) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = make_create();
    create.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "entity.create", create).is_object());
    REQUIRE(session.revision() == 2u);
    REQUIRE(session.snapshot_at(1).has_value());
    REQUIRE(session.snapshot_at(2).has_value());

    Json open = Json::object();
    open.set("path", "scenes/base.whalescene");
    open.set("revision", Json(session.revision()));
    open.set("force", true);
    REQUIRE(result_of(session, "scene.open", open).is_object());

 // The new document must not inherit the previous scene's retained
 // snapshots; only the freshly checkpointed revision is available.
    CHECK(session.scene().registry().live_count() == 0u);
    CHECK(!session.snapshot_at(1).has_value());
    CHECK(!session.snapshot_at(2).has_value());
    CHECK(session.snapshot_at(session.revision()).has_value());
}

// ("FindNodeReferences lists


// defaults off, so each case restores the previous value when it leaves scope.
namespace {

class ScopedRankedAssetSearch final {
public:
    explicit ScopedRankedAssetSearch(bool enabled)
        : previous_(editor::ranked_asset_search_enabled()) {
        editor::set_ranked_asset_search_enabled(enabled);
    }

    ~ScopedRankedAssetSearch() { editor::set_ranked_asset_search_enabled(previous_); }

    ScopedRankedAssetSearch(const ScopedRankedAssetSearch&) = delete;
    ScopedRankedAssetSearch& operator=(const ScopedRankedAssetSearch&) = delete;

private:
    bool previous_ = false;
};

std::vector<std::string> search_result_paths(const Json& result) {
    std::vector<std::string> paths;
    const Json* assets = result.find("assets");
    if (assets == nullptr || !assets->is_array()) {
        return paths;
    }
    for (const Json& asset : assets->as_array()) {
        const Json* path = asset.find("path");
        if (path != nullptr && path->is_string()) {
            paths.push_back(path->as_string());
        }
    }
    return paths;
}

Json search_params(std::string query, u64 limit) {
    Json params = Json::object();
    params.set("query", std::move(query));
    params.set("limit", Json(limit));
    return params;
}

void write_rank_fixtures(TempProject& project) {
    const std::string gltf = "{\"asset\":{\"version\":\"2.0\"}}";
    project.write_file("assets/a_delay_demo.gltf", gltf);
    project.write_file("assets/aaa_delay_x.gltf", gltf);
    project.write_file("assets/delay.gltf", gltf);
}

std::vector<std::string> visible_paths(const editor::AssetDatabase& database,
                                       const editor::ContentBrowserState& state) {
    std::vector<std::string> paths;
    for (const editor::AssetEntry* entry : editor::visible_entries(database, state)) {
        paths.push_back(entry->relative.generic_string());
    }
    return paths;
}

} // namespace

TEST_CASE(automation_asset_search_ranked_exact_survives_truncation) {
    TempProject project;
    write_rank_fixtures(project);

    {
        ScopedRankedAssetSearch gate(false);
        AutomationSession session(make_config(project, true));
        REQUIRE(session.open_initial(nullptr));
        const auto paths = search_result_paths(result_of(session, "asset.search", search_params("delay", 1)));
        REQUIRE(paths.size() == 1u);
        CHECK(paths[0] == "a_delay_demo.gltf"); // legacy path order
    }
    {
        ScopedRankedAssetSearch gate(true);
        AutomationSession session(make_config(project, true));
        REQUIRE(session.open_initial(nullptr));
        const auto paths = search_result_paths(result_of(session, "asset.search", search_params("delay", 1)));
        REQUIRE(paths.size() == 1u);
        CHECK(paths[0] == "delay.gltf"); // exact tier survives a limit of 1
    }
}

TEST_CASE(automation_asset_search_ranked_tier_order) {
    TempProject project;
    write_rank_fixtures(project);
    project.write_file("assets/delayable.gltf", "{\"asset\":{\"version\":\"2.0\"}}");

    ScopedRankedAssetSearch gate(true);
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
    const auto paths = search_result_paths(result_of(session, "asset.search", search_params("delay", 4)));
    REQUIRE(paths.size() == 4u);
    CHECK(paths[0] == "delay.gltf");        // bucket 0: exact menu name
    CHECK(paths[1] == "delayable.gltf");    // bucket 1: menu-name prefix
    CHECK(paths[2] == "a_delay_demo.gltf"); // bucket 2: other, stable path order
    CHECK(paths[3] == "aaa_delay_x.gltf");  // bucket 2: other, stable path order
}

TEST_CASE(automation_asset_search_ranked_reference_exact) {
    TempProject project;
    write_rank_fixtures(project);

    ScopedRankedAssetSearch gate(true);
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
 // Whale's entry.relative is the file name, so the reference key is that
 // name (the reference used a full reference path); a full "assets/" query is not a
 // reference-exact match here.
    const auto paths =
        search_result_paths(result_of(session, "asset.search", search_params("delay.gltf", 100)));
    REQUIRE(paths.size() == 1u); // the reference key is an exact match; stems are not
    CHECK(paths[0] == "delay.gltf");
}

TEST_CASE(automation_asset_search_ranked_normalization) {
    TempProject project;
    project.write_file("assets/DelayFX.gltf", "{\"asset\":{\"version\":\"2.0\"}}");

    ScopedRankedAssetSearch gate(true);
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
    for (const char* query : {"delay fx", "DELAY FX", "delayfx"}) {
        const auto paths = search_result_paths(result_of(session, "asset.search", search_params(query, 10)));
        REQUIRE(paths.size() == 1u);
        CHECK(paths[0] == "DelayFX.gltf"); // spaces dropped and case folded -> exact tier
    }
}

TEST_CASE(automation_asset_search_ranked_regressions) {
 // Empty and non-string queries still fail before any gate work happens.
    TempProject invalid_project;
    {
        ScopedRankedAssetSearch gate(true);
        AutomationSession session(make_config(invalid_project, true));
        REQUIRE(session.open_initial(nullptr));

        Json empty_query = Json::object();
        empty_query.set("query", "");
        const Json empty_response = invoke(session, "asset.search", empty_query);
        CHECK(error_code(empty_response) == "invalid_argument");
        CHECK(empty_response.find("result") == nullptr); // zero assets in the response

        Json numeric_query = Json::object();
        numeric_query.set("query", Json(7));
        const Json numeric_response = invoke(session, "asset.search", numeric_query);
        CHECK(error_code(numeric_response) == "invalid_argument");
        CHECK(numeric_response.find("result") == nullptr);
    }

 // With the gate off, the first-N substring matches are byte-for-byte the
 // legacy vector: path order, no menu-name or space normalization.
    TempProject project;
    write_rank_fixtures(project);
    {
        ScopedRankedAssetSearch gate(false);
        AutomationSession session(make_config(project, true));
        REQUIRE(session.open_initial(nullptr));
        const auto paths = search_result_paths(result_of(session, "asset.search", search_params("delay", 2)));
        REQUIRE(paths.size() == 2u);
        CHECK(paths[0] == "a_delay_demo.gltf");
        CHECK(paths[1] == "aaa_delay_x.gltf");
    }

 // The pre-existing automation_assets_query case is unaffected by the gate.
    TempProject default_project;
    {
        ScopedRankedAssetSearch gate(true);
        AutomationSession session(make_config(default_project, true));
        REQUIRE(session.open_initial(nullptr));
        const Json found = result_of(session, "asset.search", search_params("triangle", 100));
        REQUIRE(found.is_object());
        const auto paths = search_result_paths(found);
        REQUIRE(paths.size() == 1u);
        CHECK(paths[0] == "triangle.gltf");
        CHECK(found.find("assets")->as_array()[0].find("kind")->as_string() == "Mesh");
    }
}

TEST_CASE(automation_asset_search_ranked_content_browser_host) {
    TempProject project;
    write_rank_fixtures(project);
    project.write_file("assets/delayable.gltf", "{\"asset\":{\"version\":\"2.0\"}}");

    editor::AssetDatabase database;
    database.set_root(project.root / "assets");
    editor::ContentBrowserState state;
    state.search = "delay";

    {
        ScopedRankedAssetSearch gate(false);
        const auto paths = visible_paths(database, state);
        REQUIRE(paths.size() == 4u);
        CHECK(paths[0] == "a_delay_demo.gltf");
        CHECK(paths[1] == "aaa_delay_x.gltf");
        CHECK(paths[2] == "delay.gltf");
        CHECK(paths[3] == "delayable.gltf");
    }
    {
        ScopedRankedAssetSearch gate(true);
        const auto paths = visible_paths(database, state);
        REQUIRE(paths.size() == 4u); // same set/count, different tier order
        CHECK(paths[0] == "delay.gltf");
        CHECK(paths[1] == "delayable.gltf");
        CHECK(paths[2] == "a_delay_demo.gltf");
        CHECK(paths[3] == "aaa_delay_x.gltf");
    }
}
