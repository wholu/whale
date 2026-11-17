// AutomationSessionJson.cpp - Snapshot diffs, component reads and component writes.
//
// Split out of engine/automation/src/AutomationSession.cpp by the module-layout split
// lane. The member definitions moved verbatim; the shared helpers now live in
// AutomationSessionSupport.h.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/core/NameValidation.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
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

bool AutomationSession::apply_scene_write(std::string name, const WriteContext& context,
                                          const std::function<bool(CommandError&)>& mutate, Json& result,
                                          CommandError& error) {
    // PIE previews the play clone into the edit scene. A write must not race that
    // preview or silently end the human's session, so it is rejected until the
    // caller stops PIE explicitly. This also keeps parameter validation from
    // touching the session on a malformed request.
    if (!context.dry_run && play_ != nullptr && play_->active()) {
        error.numeric = -32000;
        error.code = "pie_active";
        error.message = "stop play-in-editor (pie.stop) before writing the authored scene";
        return false;
    }
    const std::string before = document_.snapshot();
    const std::vector<Entity> selection_before = selection_.entities();
    const Entity active_before = selection_.active();
    const bool dirty_before = document_.dirty();

    CommandError mutation_error;
    if (!mutate(mutation_error)) {
        std::string restore_error;
        if (!document_.restore(before, &restore_error)) {
            error.numeric = -32603;
            error.code = "internal";
            error.message = "failed to restore the scene after a rejected write: " + restore_error;
            return false;
        }
        set_selection_state(selection_before, active_before);
        document_.mark_clean();
        if (dirty_before) {
            document_.mark_dirty();
        }
        error = std::move(mutation_error);
        return false;
    }

    const std::string after = document_.snapshot();
    const Json diff = diff_snapshots(before, after);
    if (after == before && selection_.entities() == selection_before &&
        selection_.active() == active_before) {
        result = Json::object();
        result.set("applied", false);
        result.set("reason", "no_change");
        result.set("revision", Json(revision_));
        result.set("diff", Json::array());
        return true;
    }

    if (context.dry_run) {
        std::string restore_error;
        if (!document_.restore(before, &restore_error)) {
            error.numeric = -32603;
            error.code = "internal";
            error.message = "failed to restore the scene after a dry run: " + restore_error;
            return false;
        }
        set_selection_state(selection_before, active_before);
        document_.mark_clean();
        if (dirty_before) {
            document_.mark_dirty();
        }
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_change", true);
        result.set("revision", Json(revision_));
        result.set("diff", diff);
        return true;
    }

    editor::SceneDocument* document = &document_;
    const std::string before_copy = before;
    const std::string after_copy = after;
    undo_.record(
        name,
        [document, before_copy]() {
            std::string restore_error;
            if (!document->restore(before_copy, &restore_error)) {
                WHALE_LOG_ERROR("automation", "undo failed to restore the scene: {}", restore_error);
            }
            document->mark_dirty();
        },
        [document, after_copy]() {
            std::string restore_error;
            if (!document->restore(after_copy, &restore_error)) {
                WHALE_LOG_ERROR("automation", "redo failed to restore the scene: {}", restore_error);
            }
            document->mark_dirty();
        },
        before_copy.size() + after_copy.size());

    document_.mark_dirty();
    selection_.prune(scene_.registry());
    bump_revision();
    remember_undo_generation();
    result = Json::object();
    result.set("applied", true);
    result.set("revision", Json(revision_));
    result.set("diff", diff);
    Json undo = Json::object();
    undo.set("name", std::string(undo_.undo_name()));
    undo.set("undo_depth", Json(static_cast<u64>(undo_.undo_size())));
    undo.set("redo_depth", Json(static_cast<u64>(undo_.redo_size())));
    result.set("undo", std::move(undo));
    return true;
}

void AutomationSession::set_selection_state(const std::vector<Entity>& entities, Entity active) {
    apply_selection_state(scene_, selection_, entities, active);
}

bool AutomationSession::apply_selection_write(std::string name, const WriteContext& context,
                                              const std::vector<Entity>& entities, Entity active,
                                              Json& result, CommandError& error) {
    const std::vector<Entity> before = selection_.entities();
    const Entity active_before = selection_.active();
    set_selection_state(entities, active);
    const std::vector<Entity> after = selection_.entities();
    const Entity active_after = selection_.active();
    const bool changed = before != after || active_before != active_after;

    Json diff = Json::array();
    Json change = Json::object();
    change.set("op", "selection");
    change.set("entities", selection_json(selection_));
    change.set("active", Json(active_after));
    diff.push(std::move(change));

    if (!changed) {
        result = Json::object();
        result.set("applied", false);
        result.set("reason", "no_change");
        result.set("revision", Json(revision_));
        result.set("diff", Json::array());
        return true;
    }
    if (context.dry_run) {
        set_selection_state(before, active_before);
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_change", true);
        result.set("revision", Json(revision_));
        result.set("diff", std::move(diff));
        return true;
    }

    // The undo stack may be borrowed from the live editor and can outlive this
    // session. Capture only the scene/selection it restores into.
    Scene* scene = &scene_;
    editor::Selection* selection = &selection_;
    undo_.record(
        name,
        [scene, selection, before, active_before]() {
            apply_selection_state(*scene, *selection, before, active_before);
        },
        [scene, selection, after, active_after]() {
            apply_selection_state(*scene, *selection, after, active_after);
        });
    bump_revision();
    remember_undo_generation();
    result = Json::object();
    result.set("applied", true);
    result.set("revision", Json(revision_));
    result.set("selection", selection_json(selection_));
    result.set("active", Json(selection_.active()));
    result.set("diff", std::move(diff));
    Json undo = Json::object();
    undo.set("name", std::string(undo_.undo_name()));
    undo.set("undo_depth", Json(static_cast<u64>(undo_.undo_size())));
    undo.set("redo_depth", Json(static_cast<u64>(undo_.redo_size())));
    result.set("undo", std::move(undo));
    (void)error;
    return true;
}

Json AutomationSession::diff_snapshots(std::string_view before, std::string_view after) const {
    Json result = Json::array();
    std::string before_error;
    std::string after_error;
    const Json before_root = Json::parse(before, &before_error);
    const Json after_root = Json::parse(after, &after_error);
    if (!before_error.empty() || !after_error.empty()) {
        return result;
    }
    const Json* before_entities = before_root.find("entities");
    const Json* after_entities = after_root.find("entities");
    if (after_entities == nullptr || !after_entities->is_array()) {
        return result;
    }

    std::map<u32, const Json*> before_by_id;
    if (before_entities != nullptr && before_entities->is_array()) {
        for (const Json& entity : before_entities->as_array()) {
            if (!entity.is_object()) {
                continue;
            }
            const Json* id = entity.find("entity");
            if (id != nullptr && id->is_number()) {
                before_by_id[id->as_u32()] = &entity;
            }
        }
    }

    const Json* before_extensions = before_root.find("extensions");
    const Json* after_extensions = after_root.find("extensions");
    const std::string before_extensions_dump =
        before_extensions == nullptr ? std::string() : before_extensions->dump();
    const std::string after_extensions_dump =
        after_extensions == nullptr ? std::string() : after_extensions->dump();
    if (before_extensions_dump != after_extensions_dump) {
        Json entry = Json::object();
        entry.set("op", "update");
        entry.set("entity", -1);
        Json fields = Json::array();
        fields.push("extensions");
        entry.set("fields", std::move(fields));
        result.push(std::move(entry));
    }

    std::set<u32> seen;
    for (const Json& entity : after_entities->as_array()) {
        if (!entity.is_object()) {
            continue;
        }
        const Json* id = entity.find("entity");
        if (id == nullptr || !id->is_number()) {
            continue;
        }
        const u32 entity_id = id->as_u32();
        seen.insert(entity_id);
        const auto before_iterator = before_by_id.find(entity_id);
        if (before_iterator == before_by_id.end()) {
            Json entry = Json::object();
            entry.set("op", "create");
            entry.set("entity", Json(entity_id));
            if (const Json* name = entity.find("name"); name != nullptr) {
                entry.set("name", *name);
            }
            result.push(std::move(entry));
            continue;
        }
        const Json& previous = *before_iterator->second;
        if (previous.dump() == entity.dump()) {
            continue;
        }
        Json fields = Json::array();
        for (const auto& [key, value] : entity.as_object()) {
            if (key == "id" || key == "entity") {
                continue;
            }
            const Json* old_value = previous.find(key);
            if (old_value == nullptr) {
                fields.push(key);
            } else if (key == "transform" && old_value->is_object() && value.is_object()) {
                for (const char* field : {"position", "rotation", "scale"}) {
                    const Json* old_field = old_value->find(field);
                    const Json* new_field = value.find(field);
                    if ((old_field == nullptr) != (new_field == nullptr) ||
                        (old_field != nullptr && old_field->dump() != new_field->dump())) {
                        fields.push(std::string("transform.") + field);
                    }
                }
            } else if (old_value->dump() != value.dump()) {
                fields.push(key);
            }
        }
        for (const auto& [key, value] : previous.as_object()) {
            (void)value;
            if (key != "id" && key != "entity" && entity.find(key) == nullptr) {
                fields.push(key);
            }
        }
        if (fields.as_array().empty()) {
            fields.push("entity");
        }
        Json entry = Json::object();
        entry.set("op", "update");
        entry.set("entity", Json(entity_id));
        if (const Json* name = entity.find("name"); name != nullptr) {
            entry.set("name", *name);
        }
        entry.set("fields", std::move(fields));
        result.push(std::move(entry));
    }

    for (const auto& [entity_id, entity] : before_by_id) {
        if (seen.contains(entity_id)) {
            continue;
        }
        Json entry = Json::object();
        entry.set("op", "delete");
        entry.set("entity", Json(entity_id));
        if (const Json* name = entity->find("name"); name != nullptr) {
            entry.set("name", *name);
        }
        result.push(std::move(entry));
    }

    std::sort(result.as_array().begin(), result.as_array().end(), [](const Json& a, const Json& b) {
        const Json* a_entity = a.find("entity");
        const Json* b_entity = b.find("entity");
        const i64 a_id = a_entity == nullptr ? -1 : a_entity->as_i64(-1);
        const i64 b_id = b_entity == nullptr ? -1 : b_entity->as_i64(-1);
        if (a_id != b_id) {
            return a_id < b_id;
        }
        const Json* a_op = a.find("op");
        const Json* b_op = b.find("op");
        return (a_op == nullptr ? std::string() : a_op->as_string()) <
               (b_op == nullptr ? std::string() : b_op->as_string());
    });
    return result;
}

Json AutomationSession::component_value(Entity entity, std::string_view component) const {
    const Registry& registry = scene_.registry();
    if (component == "TransformComponent") {
        const TransformComponent* transform = registry.try_get<TransformComponent>(entity);
        if (transform == nullptr) {
            return Json();
        }
        Json value = Json::object();
        value.set("position", vec3_json(transform->local.position));
        value.set("rotation", quat_json(transform->local.rotation));
        value.set("scale", vec3_json(transform->local.scale));
        return value;
    }
    if (component == "NameComponent") {
        const NameComponent* name = registry.try_get<NameComponent>(entity);
        if (name == nullptr) {
            return Json();
        }
        Json value = Json::object();
        value.set("name", name->name);
        return value;
    }
    if (component == "RenderableComponent") {
        const RenderableComponent* renderable = registry.try_get<RenderableComponent>(entity);
        if (renderable == nullptr) {
            return Json();
        }
        Json value = Json::object();
        value.set("mesh", Json(renderable->mesh));
        value.set("material", Json(renderable->material));
        value.set("flags", Json(renderable->flags));
        value.set("bounds", aabb_json(renderable->bounds));
        return value;
    }
    if (component == "LightComponent") {
        const LightComponent* light = registry.try_get<LightComponent>(entity);
        if (light == nullptr) {
            return Json();
        }
        Json value = Json::object();
        value.set("kind", static_cast<u32>(light->kind));
        value.set("color", vec3_json(light->color));
        value.set("intensity", Json(static_cast<double>(light->intensity)));
        value.set("range", Json(static_cast<double>(light->range)));
        value.set("inner_angle", Json(static_cast<double>(light->inner_angle)));
        value.set("outer_angle", Json(static_cast<double>(light->outer_angle)));
        value.set("cast_shadows", Json(light->cast_shadows));
        value.set("enabled", Json(light->enabled));
        return value;
    }
    if (component == "EditorMaterialComponent") {
        const EditorMaterialComponent* material = registry.try_get<EditorMaterialComponent>(entity);
        if (material == nullptr) {
            return Json();
        }
        Json value = Json::object();
        value.set("base_color", vec4_json(material->base_color));
        value.set("metallic", Json(static_cast<double>(material->metallic)));
        value.set("roughness", Json(static_cast<double>(material->roughness)));
        value.set("emissive_strength", Json(static_cast<double>(material->emissive_strength)));
        value.set("flags", Json(material->flags));
        return value;
    }
    if (component == "VisibleTag" && registry.has<VisibleTag>(entity)) {
        return Json::object();
    }
    if (component == "HiddenTag" && registry.has<HiddenTag>(entity)) {
        return Json::object();
    }
    return Json();
}

Json AutomationSession::component_names(Entity entity) const {
    Json names = Json::array();
    for (const ComponentInfo* info : scene_.components().all_sorted_by_name()) {
        const SparseSet* pool = scene_.registry().pool_by_id(info->type_id);
        if (pool != nullptr && pool->contains(entity)) {
            names.push(info->name);
        }
    }
    if (scene_.registry().has<EditorMaterialComponent>(entity)) {
        names.push("EditorMaterialComponent");
    }
    return names;
}

Json AutomationSession::entity_summary(Entity entity) const {
    Json summary = Json::object();
    summary.set("entity", Json(entity));
    const NameComponent* name = scene_.registry().try_get<NameComponent>(entity);
    summary.set("name", name == nullptr ? std::string() : name->name);
    const Entity parent = scene_.hierarchy().parent(entity);
    summary.set("parent", Json(parent == kInvalidEntity ? -1 : static_cast<i64>(parent)));
    const TransformComponent* transform = scene_.registry().try_get<TransformComponent>(entity);
    summary.set("position", transform == nullptr ? Json::array() : vec3_json(transform->local.position));
    summary.set("components", component_names(entity));
    return summary;
}

bool AutomationSession::set_component_value(Entity entity, std::string_view component, const Json& value,
                                            CommandError& error) {
    if (!scene_.registry().valid(entity)) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "entity does not exist";
        error.data.set("field", "entity");
        return false;
    }
    if (!value.is_object()) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "value must be an object";
        error.data.set("field", "value");
        return false;
    }

    const auto fail_field = [&](std::string field, std::string message) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = std::move(message);
        error.data.set("field", std::move(field));
        return false;
    };
    const auto fail_unknown = [&](std::string field) {
        error.numeric = -32000;
        error.code = "unknown_field";
        error.message = "unknown field";
        error.data.set("field", std::move(field));
        return false;
    };

    if (component == "TransformComponent") {
        TransformComponent* transform = scene_.registry().try_get<TransformComponent>(entity);
        Transform local = transform != nullptr ? transform->local : Transform{};
        for (const auto& [key, field_value] : value.as_object()) {
            if (key == "position") {
                std::string detail;
                if (!read_vec3(field_value, local.position, detail)) {
                    return fail_field(key, detail);
                }
            } else if (key == "rotation") {
                std::string detail;
                if (!read_quat(field_value, local.rotation, detail)) {
                    return fail_field(key, detail);
                }
            } else if (key == "scale") {
                std::string detail;
                if (!read_vec3(field_value, local.scale, detail)) {
                    return fail_field(key, detail);
                }
            } else {
                return fail_unknown(key);
            }
        }
        if (transform == nullptr && !scene_.add_transform(entity)) {
            return fail_field("entity", "entity cannot receive a transform");
        }
        if (!scene_.transforms().set_local(entity, local)) {
            return fail_field("entity", "failed to set the local transform");
        }
        return true;
    }
    if (component == "NameComponent") {
        NameComponent* name = scene_.registry().try_get<NameComponent>(entity);
        std::string new_name = name == nullptr ? std::string() : name->name;
        for (const auto& [key, field_value] : value.as_object()) {
            if (key != "name") {
                return fail_unknown(key);
            }
            if (!field_value.is_string()) {
                return fail_field(key, "must be a string");
            }
            new_name = field_value.as_string();
        }
        std::string detail;
        // Shared rename policy: `valid_name` forwards to core::name_allowed, so the
        // opt-in switch adds the reserved None rejection here as well as on the
        // top-level entity.update path. Refusal leaves the component and the
        // enclosing write transaction untouched (invalid_argument, field "name").
        if (!valid_name(new_name, detail)) {
            return fail_field("name", detail);
        }
        if (name == nullptr) {
            scene_.registry().emplace<NameComponent>(entity, NameComponent{new_name});
        } else {
            name->name = new_name;
        }
        return true;
    }
    if (component == "RenderableComponent") {
        RenderableComponent* renderable = scene_.registry().try_get<RenderableComponent>(entity);
        RenderableComponent parsed = renderable != nullptr ? *renderable : RenderableComponent{};
        if (renderable == nullptr) {
            parsed.bounds = AABB::from_min_max(Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, 0.5f, 0.5f});
        }
        for (const auto& [key, field_value] : value.as_object()) {
            std::string detail;
            if (key == "mesh") {
                if (!read_u32(field_value, parsed.mesh, detail)) {
                    return fail_field(key, detail);
                }
            } else if (key == "material") {
                if (!read_u32(field_value, parsed.material, detail)) {
                    return fail_field(key, detail);
                }
            } else if (key == "flags") {
                if (!read_u32(field_value, parsed.flags, detail)) {
                    return fail_field(key, detail);
                }
            } else {
                return fail_unknown(key);
            }
        }
        if (renderable == nullptr) {
            scene_.registry().emplace<RenderableComponent>(entity, parsed);
        } else {
            *renderable = parsed;
        }
        return true;
    }
    if (component == "LightComponent") {
        LightComponent* light = scene_.registry().try_get<LightComponent>(entity);
        LightComponent parsed = light != nullptr ? *light : LightComponent{};
        for (const auto& [key, field_value] : value.as_object()) {
            std::string detail;
            if (key == "kind") {
                if (field_value.is_string()) {
                    const std::string kind = lower_copy(field_value.as_string());
                    if (kind == "directional") {
                        parsed.kind = static_cast<u8>(LightKind::Directional);
                    } else if (kind == "point") {
                        parsed.kind = static_cast<u8>(LightKind::Point);
                    } else if (kind == "spot") {
                        parsed.kind = static_cast<u8>(LightKind::Spot);
                    } else {
                        return fail_field(key, "must be directional, point, or spot");
                    }
                } else {
                    u32 kind = 0;
                    if (!read_u32(field_value, kind, detail) || kind > static_cast<u32>(LightKind::Spot)) {
                        return fail_field(key, "must be 0, 1, 2, directional, point, or spot");
                    }
                    parsed.kind = static_cast<u8>(kind);
                }
            } else if (key == "color") {
                if (!read_vec3(field_value, parsed.color, detail)) {
                    return fail_field(key, detail);
                }
                if (parsed.color.x < 0.0f || parsed.color.y < 0.0f || parsed.color.z < 0.0f) {
                    return fail_field(key, "color components must be non-negative");
                }
            } else if (key == "intensity") {
                if (!read_f32(field_value, parsed.intensity, detail) || parsed.intensity < 0.0f) {
                    return fail_field(key, "must be a non-negative finite number");
                }
            } else if (key == "range") {
                if (!read_f32(field_value, parsed.range, detail) || parsed.range <= 0.0f) {
                    return fail_field(key, "must be a positive finite number");
                }
            } else if (key == "inner_angle") {
                if (!read_f32(field_value, parsed.inner_angle, detail) || parsed.inner_angle < 0.0f ||
                    parsed.inner_angle > 180.0f) {
                    return fail_field(key, "must be in [0, 180]");
                }
            } else if (key == "outer_angle") {
                if (!read_f32(field_value, parsed.outer_angle, detail) || parsed.outer_angle < 0.0f ||
                    parsed.outer_angle > 180.0f) {
                    return fail_field(key, "must be in [0, 180]");
                }
            } else if (key == "cast_shadows") {
                if (!field_value.is_bool()) {
                    return fail_field(key, "must be a boolean");
                }
                parsed.cast_shadows = field_value.as_bool();
            } else if (key == "enabled") {
                if (!field_value.is_bool()) {
                    return fail_field(key, "must be a boolean");
                }
                parsed.enabled = field_value.as_bool();
            } else {
                return fail_unknown(key);
            }
        }
        if (parsed.outer_angle < parsed.inner_angle) {
            return fail_field("outer_angle", "must be greater than or equal to inner_angle");
        }
        if (light == nullptr) {
            scene_.registry().emplace<LightComponent>(entity, parsed);
        } else {
            *light = parsed;
        }
        return true;
    }
    if (component == "EditorMaterialComponent") {
        EditorMaterialComponent* material = scene_.registry().try_get<EditorMaterialComponent>(entity);
        EditorMaterialComponent parsed = material != nullptr ? *material : EditorMaterialComponent{};
        for (const auto& [key, field_value] : value.as_object()) {
            std::string detail;
            if (key == "base_color") {
                if (!read_vec4(field_value, parsed.base_color, detail)) {
                    return fail_field(key, detail);
                }
            } else if (key == "metallic") {
                if (!read_f32(field_value, parsed.metallic, detail) || parsed.metallic < 0.0f ||
                    parsed.metallic > 1.0f) {
                    return fail_field(key, "must be in [0, 1]");
                }
            } else if (key == "roughness") {
                if (!read_f32(field_value, parsed.roughness, detail) || parsed.roughness < 0.0f ||
                    parsed.roughness > 1.0f) {
                    return fail_field(key, "must be in [0, 1]");
                }
            } else if (key == "emissive_strength") {
                if (!read_f32(field_value, parsed.emissive_strength, detail) ||
                    parsed.emissive_strength < 0.0f) {
                    return fail_field(key, "must be a non-negative finite number");
                }
            } else if (key == "flags") {
                if (!read_u32(field_value, parsed.flags, detail)) {
                    return fail_field(key, detail);
                }
            } else {
                return fail_unknown(key);
            }
        }
        if (material == nullptr) {
            scene_.registry().emplace<EditorMaterialComponent>(entity, parsed);
        } else {
            *material = parsed;
        }
        return true;
    }
    if (component == "VisibleTag" || component == "HiddenTag") {
        bool present = true;
        for (const auto& [key, field_value] : value.as_object()) {
            if (key != "present") {
                return fail_unknown(key);
            }
            if (!field_value.is_bool()) {
                return fail_field(key, "must be a boolean");
            }
            present = field_value.as_bool();
        }
        if (component == "VisibleTag") {
            if (present) {
                scene_.registry().emplace_or_replace<VisibleTag>(entity);
                scene_.registry().remove<HiddenTag>(entity);
            } else {
                scene_.registry().remove<VisibleTag>(entity);
            }
        } else {
            if (present) {
                scene_.registry().emplace_or_replace<HiddenTag>(entity);
                scene_.registry().remove<VisibleTag>(entity);
            } else {
                scene_.registry().remove<HiddenTag>(entity);
            }
        }
        return true;
    }

    error.numeric = -32000;
    error.code = "unsupported_component";
    error.message = "unknown component name";
    error.data.set("field", "component");
    error.data.set("component", std::string(component));
    return false;
}

bool AutomationSession::create_entity(const Json& params, Json& created, CommandError& error) {
    std::string name = "Entity";
    if (const Json* value = params.find("name"); value != nullptr) {
        if (!value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "name must be a string";
            error.data.set("field", "name");
            return false;
        }
        name = value->as_string();
    }
    std::string detail;
    // entity.create keeps the historical base rules regardless of the opt-in
    // rename switch: this port is scoped to renaming existing names.
    if (!core::valid_name(name, detail)) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = detail;
        error.data.set("field", "name");
        return false;
    }

    Transform transform;
    if (const Json* value = params.find("position"); value != nullptr) {
        if (!read_vec3(*value, transform.position, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "position");
            return false;
        }
    }
    if (const Json* value = params.find("rotation"); value != nullptr) {
        if (!read_quat(*value, transform.rotation, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "rotation");
            return false;
        }
    }
    if (const Json* value = params.find("scale"); value != nullptr) {
        if (!read_vec3(*value, transform.scale, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "scale");
            return false;
        }
    }

    Entity parent = kInvalidEntity;
    if (const Json* value = params.find("parent"); value != nullptr) {
        if (!value->is_number()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "parent must be an entity id or -1";
            error.data.set("field", "parent");
            return false;
        }
        const i64 requested = value->as_i64(-1);
        if (requested > 0) {
            parent = static_cast<Entity>(requested);
            if (!scene_.registry().valid(parent) || !scene_.registry().has<TransformComponent>(parent)) {
                error.numeric = -32000;
                error.code = "not_found";
                error.message = "parent entity does not exist or has no transform";
                error.data.set("field", "parent");
                return false;
            }
        }
    }

    bool has_renderable = false;
    RenderableComponent renderable;
    renderable.bounds = AABB::from_min_max(Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, 0.5f, 0.5f});
    if (const Json* value = params.find("mesh"); value != nullptr) {
        if (!read_u32(*value, renderable.mesh, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "mesh");
            return false;
        }
        has_renderable = true;
    }
    if (const Json* value = params.find("material"); value != nullptr) {
        if (!read_u32(*value, renderable.material, detail)) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = detail;
            error.data.set("field", "material");
            return false;
        }
        has_renderable = true;
    }

    const Entity entity = scene_.create_with_transform();
    if (!scene_.transforms().set_local(entity, transform)) {
        scene_.destroy(entity);
        error.numeric = -32603;
        error.code = "internal";
        error.message = "failed to create the entity transform";
        return false;
    }
    scene_.registry().emplace<NameComponent>(entity, NameComponent{name});
    if (has_renderable) {
        scene_.registry().emplace<RenderableComponent>(entity, renderable);
    }
    if (parent != kInvalidEntity && !scene_.set_parent(entity, parent)) {
        scene_.destroy(entity);
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "cannot parent the entity to the requested entity";
        error.data.set("field", "parent");
        return false;
    }

    created = Json::object();
    created.set("entity", Json(entity));
    created.set("name", name);
    return true;
}
} // namespace whale::automation
