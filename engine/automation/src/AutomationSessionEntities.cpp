// AutomationSessionEntities.cpp - Entity, selection, material, light, save and undo writes.
//
// Split out of engine/automation/src/AutomationSession.cpp by the module-layout split
// lane. The member definitions moved verbatim; the shared helpers now live in
// AutomationSessionSupport.h.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/Prefab.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>


#include "AutomationSessionSupport.h"

namespace whale::automation {

bool AutomationSession::update_entity(const Json& params, CommandError& error) {
    const Json* entity_value = params.find("entity");
    u32 entity_id = 0;
    std::string entity_detail;
    if (entity_value == nullptr || !read_u32(*entity_value, entity_id, entity_detail) ||
        entity_id == 0) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "entity must be a positive integer";
        error.data.set("field", "entity");
        return false;
    }
    const Entity entity = entity_id;
    if (!scene_.registry().valid(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity does not exist";
        error.data.set("field", "entity");
        return false;
    }

    bool changed = false;
    std::string detail;
    if (const Json* value = params.find("name"); value != nullptr) {
        if (!value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "name must be a string";
            error.data.set("field", "name");
            return false;
        }
        const std::string name = value->as_string();
        if (!valid_name(name, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "name");
            return false;
        }
        if (NameComponent* component = scene_.registry().try_get<NameComponent>(entity);
            component != nullptr) {
            component->name = name;
        } else {
            scene_.registry().emplace<NameComponent>(entity, NameComponent{name});
        }
        changed = true;
    }

    TransformComponent* transform = scene_.registry().try_get<TransformComponent>(entity);
    const bool has_transform_fields = params.find("position") != nullptr ||
                                      params.find("rotation") != nullptr || params.find("scale") != nullptr;
    if (has_transform_fields) {
        if (transform == nullptr) {
            error.numeric = -32000;
            error.code = "not_found";
            error.message = "entity has no transform";
            error.data.set("field", "entity");
            return false;
        }
        Transform local = transform->local;
        if (const Json* value = params.find("position"); value != nullptr) {
            if (!read_vec3(*value, local.position, detail)) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = detail;
                error.data.set("field", "position");
                return false;
            }
        }
        if (const Json* value = params.find("rotation"); value != nullptr) {
            if (!read_quat(*value, local.rotation, detail)) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = detail;
                error.data.set("field", "rotation");
                return false;
            }
        }
        if (const Json* value = params.find("scale"); value != nullptr) {
            if (!read_vec3(*value, local.scale, detail)) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = detail;
                error.data.set("field", "scale");
                return false;
            }
        }
        if (!scene_.transforms().set_local(entity, local)) {
            error.numeric = -32603;
            error.code = "internal";
            error.message = "failed to set the local transform";
            return false;
        }
        changed = true;
    }

    if (const Json* value = params.find("parent"); value != nullptr) {
        if (!value->is_number()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "parent must be an entity id or -1";
            error.data.set("field", "parent");
            return false;
        }
        const i64 requested = value->as_i64(-1);
        if (requested <= 0) {
            if (!scene_.detach(entity)) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "cannot detach the entity";
                error.data.set("field", "parent");
                return false;
            }
        } else {
            const Entity parent = static_cast<Entity>(requested);
            if (!scene_.set_parent(entity, parent)) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "cannot parent the entity to the requested entity";
                error.data.set("field", "parent");
                return false;
            }
        }
        changed = true;
    }

    if (!changed) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "no updatable fields were supplied";
        return false;
    }
    return true;
}

bool AutomationSession::delete_entity(const Json& params, Json& deleted, CommandError& error) {
    const Json* entity_value = params.find("entity");
    u32 entity_id = 0;
    std::string detail;
    if (entity_value == nullptr || !read_u32(*entity_value, entity_id, detail) || entity_id == 0) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "entity must be a positive integer";
        error.data.set("field", "entity");
        return false;
    }
    const Entity entity = entity_id;
    if (!scene_.registry().valid(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity does not exist";
        error.data.set("field", "entity");
        return false;
    }
    const std::vector<Entity> subtree = editor::collect_subtree(scene_, entity);
    const bool guarded = editor::prefab_root_delete_guard_enabled();
    editor::PrefabScene* ledger = guarded ? editor::prefab_root_delete_guard_scene() : nullptr;
    usize removed = 0;
    if (guarded && ledger != nullptr) {
        editor::DeleteGuardOptions options;
        options.protect_prefab_roots = true;
        options.prefabs = ledger;
        const std::function<bool(Entity)> veto = [ledger](Entity candidate) {
            return editor::can_delete_entity(*ledger, candidate);
        };
        removed = editor::delete_subtree(scene_, entity, veto, options);
    } else if (!guarded) {
        // Original path, unchanged while the opt-in is off.
        removed = editor::delete_subtree(scene_, entity);
    }
    // With no ledger published the guarded path refuses the batch: removed stays 0
    // and no entity is destroyed. Report only handles that actually went away.
    deleted = Json::object();
    deleted.set("removed", Json(static_cast<u64>(removed)));
    Json entities = Json::array();
    for (Entity removed_entity : subtree) {
        if (!guarded || !scene_.registry().valid(removed_entity)) {
            entities.push(Json(removed_entity));
        }
    }
    deleted.set("entities", std::move(entities));
    return true;
}

bool AutomationSession::create_light(const Json& params, Json& created, CommandError& error) {
    Json entity_params = Json::object();
    bool has_name = false;
    for (const char* key : {"name", "position", "rotation", "parent"}) {
        if (const Json* value = params.find(key); value != nullptr) {
            entity_params.set(key, *value);
            has_name = has_name || std::string_view(key) == "name";
        }
    }
    if (!has_name) {
        entity_params.set("name", "Light");
    }
    Json created_entity;
    if (!create_entity(entity_params, created_entity, error)) {
        return false;
    }
    const Entity entity = created_entity.find("entity")->as_u32();
    Json patch = Json::object();
    for (const char* key :
         {"kind", "color", "intensity", "range", "inner_angle", "outer_angle", "cast_shadows", "enabled"}) {
        if (const Json* value = params.find(key); value != nullptr) {
            patch.set(key, *value);
        }
    }
    if (!set_component_value(entity, "LightComponent", patch, error)) {
        return false;
    }
    created = created_entity;
    created.set("light", component_value(entity, "LightComponent"));
    return true;
}

bool AutomationSession::update_light(const Json& params, CommandError& error) {
    const Json* entity_value = params.find("entity");
    u32 entity_id = 0;
    std::string detail;
    if (entity_value == nullptr || !read_u32(*entity_value, entity_id, detail) || entity_id == 0) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "entity must be a positive integer";
        error.data.set("field", "entity");
        return false;
    }
    const Entity entity = entity_id;
    if (!scene_.registry().valid(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity does not exist";
        error.data.set("field", "entity");
        return false;
    }
    if (!scene_.registry().has<LightComponent>(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity has no LightComponent";
        error.data.set("field", "entity");
        return false;
    }
    Json value = Json::object();
    bool changed = false;
    for (const char* key :
         {"kind", "color", "intensity", "range", "inner_angle", "outer_angle", "cast_shadows", "enabled"}) {
        if (const Json* field = params.find(key); field != nullptr) {
            value.set(key, *field);
            changed = true;
        }
    }
    if (!changed) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "no light fields were supplied";
        return false;
    }
    return set_component_value(entity, "LightComponent", value, error);
}

bool AutomationSession::assign_material(const Json& params, Json& assigned, CommandError& error) {
    const Json* entity_value = params.find("entity");
    u32 entity_id = 0;
    std::string detail;
    if (entity_value == nullptr || !read_u32(*entity_value, entity_id, detail) || entity_id == 0) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "entity must be a positive integer";
        error.data.set("field", "entity");
        return false;
    }
    const Entity entity = entity_id;
    if (!scene_.registry().valid(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity does not exist";
        error.data.set("field", "entity");
        return false;
    }

    Json material = Json::object();
    bool changed = false;
    for (const char* key : {"base_color", "metallic", "roughness", "emissive_strength", "flags"}) {
        if (const Json* value = params.find(key); value != nullptr) {
            material.set(key, *value);
            changed = true;
        }
    }
    if (const Json* value = params.find("renderable_material"); value != nullptr) {
        u32 material_index = 0;
        std::string detail;
        if (!read_u32(*value, material_index, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "renderable_material");
            return false;
        }
        RenderableComponent* renderable = scene_.registry().try_get<RenderableComponent>(entity);
        if (renderable == nullptr) {
            RenderableComponent created;
            created.material = material_index;
            created.bounds = AABB::from_min_max(Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, 0.5f, 0.5f});
            scene_.registry().emplace<RenderableComponent>(entity, created);
            renderable = scene_.registry().try_get<RenderableComponent>(entity);
        }
        renderable->material = material_index;
        changed = true;
    }
    if (!changed) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "no material fields were supplied";
        return false;
    }
    if (!material.as_object().empty() &&
        !set_component_value(entity, "EditorMaterialComponent", material, error)) {
        return false;
    }
    assigned = Json::object();
    assigned.set("entity", Json(entity));
    assigned.set("material", component_value(entity, "EditorMaterialComponent"));
    if (const RenderableComponent* renderable = scene_.registry().try_get<RenderableComponent>(entity);
        renderable != nullptr) {
        assigned.set("renderable_material", Json(renderable->material));
    }
    return true;
}

bool AutomationSession::set_selection(const Json& params, Json& applied, CommandError& error) {
    const Json* entities_value = params.find("entities");
    if (entities_value == nullptr || !entities_value->is_array()) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "entities must be an array of entity ids";
        error.data.set("field", "entities");
        return false;
    }
    std::vector<Entity> entities;
    for (const Json& value : entities_value->as_array()) {
        u32 entity_id = 0;
        std::string detail;
        if (!read_u32(value, entity_id, detail) || entity_id == 0) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "entities must contain positive integer entity ids";
            error.data.set("field", "entities");
            return false;
        }
        const Entity entity = entity_id;
        if (!scene_.registry().valid(entity)) {
            error.numeric = -32000;
            error.code = "not_found";
            error.message = "selected entity does not exist";
            error.data.set("field", "entities");
            return false;
        }
        if (std::find(entities.begin(), entities.end(), entity) == entities.end()) {
            entities.push_back(entity);
        }
    }

    Entity active = entities.empty() ? kInvalidEntity : entities.back();
    if (const Json* value = params.find("active"); value != nullptr) {
        u32 active_id = 0;
        std::string detail;
        // 0 (kInvalidEntity) is accepted as "no explicit active". Selection::add makes the last
        // selected entity active, which is the same result as the pre-strict parser.
        if (!read_u32(*value, active_id, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "active must be a non-negative integer entity id";
            error.data.set("field", "active");
            return false;
        }
        active = active_id;
        if (active != kInvalidEntity &&
            std::find(entities.begin(), entities.end(), active) == entities.end()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "active must be one of entities";
            error.data.set("field", "active");
            return false;
        }
    }

    WriteContext context;
    if (!check_write(params, context, error)) {
        return false;
    }
    // Selection is an authored-document write like the others: PIE previews the play
    // clone into the edit scene, so the ids the caller validated above may stop
    // matching what the editor shows between this check and the apply.
    if (!context.dry_run && play_ != nullptr && play_->active()) {
        error.numeric = -32000;
        error.code = "pie_active";
        error.message = "stop play-in-editor (pie.stop) before changing the selection";
        return false;
    }
    return apply_selection_write("selection.set", context, entities, active, applied, error);
}

bool AutomationSession::perform_undo_redo(bool redo, const Json& params, Json& result, CommandError& error) {
    WriteContext context;
    if (!check_write(params, context, error)) {
        return false;
    }
    if (!context.dry_run && play_ != nullptr && play_->active()) {
        error.numeric = -32000;
        error.code = "pie_active";
        error.message = "stop play-in-editor (pie.stop) before undo/redo";
        return false;
    }
    if ((!redo && !undo_.can_undo()) || (redo && !undo_.can_redo())) {
        error.numeric = -32000;
        error.code = "no_change";
        error.message = redo ? "nothing to redo" : "nothing to undo";
        return false;
    }

    const std::string before = document_.snapshot();
    const std::vector<Entity> selection_before = selection_.entities();
    const Entity active_before = selection_.active();
    const bool dirty_before = document_.dirty();

    const bool applied = redo ? undo_.redo() : undo_.undo();
    if (!applied) {
        error.numeric = -32603;
        error.code = "internal";
        error.message = redo ? "redo failed" : "undo failed";
        return false;
    }
    const std::string after = document_.snapshot();
    const Json diff = diff_snapshots(before, after);

    if (context.dry_run) {
        const bool restored = redo ? undo_.undo() : undo_.redo();
        if (!restored) {
            error.numeric = -32603;
            error.code = "internal";
            error.message = "failed to restore the undo stack after a dry run";
            return false;
        }
        set_selection_state(selection_before, active_before);
        document_.mark_clean();
        if (dirty_before) {
            document_.mark_dirty();
        }
        remember_undo_generation();
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_change", true);
        result.set("revision", Json(revision_));
        result.set("diff", diff);
        return true;
    }

    bump_revision();
    remember_undo_generation();
    selection_.prune(scene_.registry());
    result = Json::object();
    result.set("applied", true);
    result.set("revision", Json(revision_));
    result.set("diff", diff);
    Json undo = Json::object();
    undo.set("can_undo", Json(undo_.can_undo()));
    undo.set("can_redo", Json(undo_.can_redo()));
    undo.set("undo_name", std::string(undo_.undo_name()));
    undo.set("redo_name", std::string(undo_.redo_name()));
    undo.set("undo_depth", Json(static_cast<u64>(undo_.undo_size())));
    undo.set("redo_depth", Json(static_cast<u64>(undo_.redo_size())));
    result.set("undo", std::move(undo));
    return true;
}

bool AutomationSession::save_scene(const Json& params, Json& result, CommandError& error) {
    WriteContext context;
    if (!check_write(params, context, error)) {
        return false;
    }
    std::filesystem::path target;
    if (const Json* value = params.find("path"); value != nullptr) {
        if (!value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "path must be a string";
            error.data.set("field", "path");
            return false;
        }
        if (!resolve_path(value->as_string(), true, false, target, error)) {
            return false;
        }
    } else {
        if (document_.path().empty()) {
            error.numeric = -32000;
            error.code = "no_path";
            error.message = "the scene has no path; pass path to save it";
            return false;
        }
        if (!resolve_path(document_.path().string(), true, false, target, error)) {
            return false;
        }
    }

    // The automation endpoint edits scenes, not arbitrary project files. Keep
    // the write surface to .whalescene; the overwrite guard itself is a full
    // parse inside SceneDocument::save_as, which refuses an existing non-scene
    // document instead of trusting a byte prefix.
    std::string extension = target.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (extension != ".whalescene") {
        error.numeric = -32000;
        error.code = "invalid_path";
        error.message = "scene.save only writes .whalescene files";
        error.data.set("field", "path");
        return false;
    }

    if (!context.dry_run && play_ != nullptr && play_->active()) {
        error.numeric = -32000;
        error.code = "pie_active";
        error.message = "stop play-in-editor (pie.stop) before saving the authored scene";
        return false;
    }
    const std::string contents = document_.snapshot();
    if (context.dry_run) {
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_save", true);
        result.set("revision", Json(revision_));
        result.set("path", relative_path(target));
        result.set("bytes", Json(static_cast<u64>(contents.size())));
        return true;
    }

    std::string save_error;
    if (!document_.save_as(target, &save_error)) {
        error.numeric = -32000;
        error.code = "io_error";
        error.message = save_error;
        return false;
    }
    result = Json::object();
    result.set("applied", true);
    result.set("saved", true);
    result.set("revision", Json(revision_));
    result.set("path", relative_path(target));
    result.set("bytes", Json(static_cast<u64>(contents.size())));
    return true;
}

bool AutomationSession::pie_state(Json& result, CommandError& error) const {
    (void)error;
    result = Json::object();
    result.set("available", Json(play_ != nullptr));
    result.set("revision", Json(revision_));
    result.set("write_enabled", Json(config_.allow_writes));
    if (play_ != nullptr) {
        const char* status = "stopped";
        if (play_->playing()) {
            status = "playing";
        } else if (play_->paused()) {
            status = "paused";
        }
        result.set("status", std::string(status));
        result.set("playing", Json(play_->playing()));
        result.set("paused", Json(play_->paused()));
        result.set("active", Json(play_->active()));
        result.set("time_scale", Json(static_cast<f64>(play_->time_scale())));
        result.set("play_time", Json(play_->play_time()));
        result.set("preview_count", Json(static_cast<u64>(play_->preview_count())));
    } else {
        result.set("status", "unavailable");
        result.set("playing", Json(false));
        result.set("paused", Json(false));
        result.set("active", Json(false));
    }

    Json capture = Json::object();
    capture.set("ready", Json(last_capture_.ready));
    capture.set("pending", Json(last_capture_.pending));
    capture.set("path", relative_path(last_capture_.path));
    capture.set("resource", "whale://pie/capture");
    capture.set("revision", Json(last_capture_.revision));
    capture.set("width", Json(static_cast<u64>(last_capture_.width)));
    capture.set("height", Json(static_cast<u64>(last_capture_.height)));
    capture.set("bytes", Json(last_capture_.bytes));
    if (!last_capture_.error.empty()) {
        capture.set("error", last_capture_.error);
    }
    result.set("capture", std::move(capture));
    return true;
}

} // namespace whale::automation
