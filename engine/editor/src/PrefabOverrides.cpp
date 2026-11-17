// PrefabOverrides.cpp - Component and node overrides plus the instance refresh.
//
// Split out of engine/editor/src/Prefab.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in PrefabSupport.h.

#include "whale/editor/Prefab.h"

#include "whale/editor/Selection.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>


#include "PrefabSupport.h"

namespace whale::editor {

bool PrefabScene::apply_override(const PrefabOverride& override_record, std::string* error) {
    const PrefabInstance* instance = find_instance(override_record.key.instance);
    if (instance == nullptr) {
        set_error(error, "prefab instance root is no longer live");
        return false;
    }
    const Entity entity = node_entity(*instance, override_record.key.local_id);
    if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
        set_error(error, "prefab override target is no longer live");
        return false;
    }
    if (override_record.key.component == kTransformComponentName) {
        TransformComponent* transform = scene_.registry().try_get<TransformComponent>(entity);
        if (transform == nullptr) {
            set_error(error, "transform override target has no transform");
            return false;
        }
        f32 value = 0.0f;
        if (!decode_f32(override_record.value, value)) {
            set_error(error, "transform override value is not an f32");
            return false;
        }
        f32* field = transform_field(transform->local, override_record.key.field);
        if (field == nullptr) {
            set_error(error, "unknown transform field '" + override_record.key.field + "'");
            return false;
        }
        *field = value;
        (void)scene_.transforms().set_local(entity, transform->local);
        return true;
    }
    if (override_record.key.component == kNameComponentName) {
        const std::string name(reinterpret_cast<const char*>(override_record.value.data()),
                               override_record.value.size());
        if (NameComponent* component = scene_.registry().try_get<NameComponent>(entity)) {
            component->name = name;
        } else {
            scene_.registry().emplace<NameComponent>(entity, NameComponent{name});
        }
        return true;
    }

    const PrefabNode* node = prefab_node_for(*instance, override_record.key.local_id);
    if (node == nullptr) {
        set_error(error, "prefab node for the override is missing");
        return false;
    }
    const PrefabComponentData* authored = find_component(*node, override_record.key.component);
    const ComponentInfo* info = component_info(scene_.components(), override_record.key.component);
    if (info == nullptr) {
        set_error(error, "component '" + override_record.key.component + "' is not registered");
        return false;
    }
    PrefabComponentData component;
    component.name = override_record.key.component;
    component.version = authored != nullptr ? authored->version : info->version;
    component.data = override_record.value;
    if (!apply_component_payload(*instance, entity, component)) {
        set_error(error, "component override could not be applied");
        return false;
    }
    return true;
}

bool PrefabScene::set_override(const PrefabOverrideKey& key, std::span<const u8> value,
                               std::span<const u8> base, bool has_base, std::string* error) {
    if (key.instance == kInvalidEntity || key.component.empty()) {
        set_error(error, "override key is incomplete");
        return false;
    }
    PrefabOverride record;
    record.key = key;
    record.value.assign(value.begin(), value.end());
    record.base.assign(base.begin(), base.end());
    record.has_base = has_base;
    if (!apply_override(record, error)) {
        return false;
    }
    auto existing = std::find_if(overrides_.begin(), overrides_.end(),
                                 [&key](const PrefabOverride& entry) { return entry.key == key; });
    if (existing != overrides_.end()) {
        *existing = std::move(record);
    } else {
        overrides_.push_back(std::move(record));
    }
    sort_ledgers();
    return true;
}

bool PrefabScene::capture_override(Entity instance_root, u64 local_id, std::string_view component,
                                   std::string_view field, std::string* error) {
    const PrefabInstance* instance = find_instance(instance_root);
    if (instance == nullptr) {
        set_error(error, "instance root is not a live prefab instance");
        return false;
    }
    const PrefabNode* node = prefab_node_for(*instance, local_id);
    if (node == nullptr) {
        set_error(error, "local id " + std::to_string(local_id) + " is not in the prefab");
        return false;
    }
    const Entity entity = node_entity(*instance, local_id);
    if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
        set_error(error, "prefab node is not live in the scene");
        return false;
    }

    if (component == kTransformComponentName || component == "Transform") {
        Transform current;
        if (const TransformComponent* transform =
                scene_.registry().try_get<TransformComponent>(entity)) {
            current = transform->local;
        }
        std::vector<std::string_view> fields;
        if (!field.empty()) {
            if (!is_transform_field(field)) {
                set_error(error, "unknown transform field '" + std::string(field) + "'");
                return false;
            }
            fields.push_back(field);
        } else {
            append_transform_fields(fields);
        }
        for (const std::string_view name : fields) {
            PrefabOverrideKey key{instance_root, local_id, std::string(kTransformComponentName),
                                  std::string(name)};
            const f32* current_value = transform_field(current, name);
            const f32* baseline = transform_field(node->local, name);
            if (current_value == nullptr || baseline == nullptr) {
                set_error(error, "unknown transform field '" + std::string(name) + "'");
                return false;
            }
            if (nearly_equal(*current_value, *baseline)) {
                overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                                [&key](const PrefabOverride& entry) {
                                                    return entry.key == key;
                                                }),
                                 overrides_.end());
                continue;
            }
            const std::vector<u8> value_bytes = encode_f32(*current_value);
            const std::vector<u8> base_bytes = encode_f32(*baseline);
            if (!set_override(key, value_bytes, base_bytes, true, error)) {
                return false;
            }
        }
        return true;
    }

    if (component == kNameComponentName && (field.empty() || field == "name")) {
        const NameComponent* name = scene_.registry().try_get<NameComponent>(entity);
        const std::string current = name != nullptr ? name->name : std::string{};
        PrefabOverrideKey key{instance_root, local_id, std::string(kNameComponentName), "name"};
        if (current == node->name) {
            overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                            [&key](const PrefabOverride& entry) {
                                                return entry.key == key;
                                            }),
                             overrides_.end());
            return true;
        }
        const std::vector<u8> value_bytes(current.begin(), current.end());
        const std::vector<u8> base_bytes(node->name.begin(), node->name.end());
        return set_override(key, value_bytes, base_bytes, true, error);
    }

    const PrefabComponentData* authored = find_component(*node, component);
    const ComponentInfo* info = component_info(scene_.components(), component);
    if (info == nullptr) {
        set_error(error, "component '" + std::string(component) + "' is not registered");
        return false;
    }
    if (!field.empty()) {
        set_error(error, "component '" + std::string(component) +
                             "' has no reflected field overrides");
        return false;
    }
    if (authored == nullptr) {
        PrefabComponentEdit edit{instance_root, local_id, std::string(component)};
        if (!has_component_edit(added_components_, instance_root, local_id, component)) {
            added_components_.push_back(std::move(edit));
        }
        removed_components_.erase(
            std::remove_if(removed_components_.begin(), removed_components_.end(),
                           [&](const PrefabComponentEdit& entry) {
                               return entry.instance == instance_root &&
                                      entry.local_id == local_id &&
                                      entry.component == component;
                           }),
            removed_components_.end());
        sort_ledgers();
        return true;
    }
    const std::vector<u8> current = current_component_payload(*instance, entity, *authored);
    SparseSet* pool = scene_.registry().pool_by_id(info->type_id);
    const bool present = pool != nullptr && pool->contains(entity);
    PrefabOverrideKey key{instance_root, local_id, std::string(component), std::string{}};
    if (!present) {
        removed_components_.push_back({instance_root, local_id, std::string(component)});
        overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                        [&key](const PrefabOverride& entry) {
                                            return entry.key == key;
                                        }),
                         overrides_.end());
        sort_ledgers();
        return true;
    }
    if (current == authored->data) {
        overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                        [&key](const PrefabOverride& entry) {
                                            return entry.key == key;
                                        }),
                         overrides_.end());
        return true;
    }
    return set_override(key, current, authored->data, true, error);
}

usize PrefabScene::capture_overrides(Entity instance_root, std::string* error) {
    const PrefabInstance* instance = find_instance(instance_root);
    if (instance == nullptr) {
        set_error(error, "instance root is not a live prefab instance");
        return 0;
    }
    const Prefab* prefab = prefab_for(*instance);
    if (prefab == nullptr) {
        set_error(error, "prefab asset is not loaded");
        return 0;
    }

    overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                    [instance_root, prefab](const PrefabOverride& entry) {
                                        if (entry.key.instance != instance_root) {
                                            return false;
                                        }
                                        const PrefabNode* node =
                                            prefab->find(entry.key.local_id);
                                        const bool root_transform =
                                            node != nullptr &&
                                            node->local_id == prefab->root_local_id &&
                                            entry.key.component == kTransformComponentName;
                                        return !root_transform;
                                    }),
                     overrides_.end());
    added_components_.erase(
        std::remove_if(added_components_.begin(), added_components_.end(),
                       [instance_root](const PrefabComponentEdit& edit) {
                           return edit.instance == instance_root;
                       }),
        added_components_.end());
    removed_components_.erase(
        std::remove_if(removed_components_.begin(), removed_components_.end(),
                       [instance_root](const PrefabComponentEdit& edit) {
                           return edit.instance == instance_root;
                       }),
        removed_components_.end());

    for (const PrefabNode& node : prefab->nodes) {
        if (node_entity(*instance, node.local_id) == kInvalidEntity) {
            continue;
        }
        const bool is_root = node.local_id == prefab->root_local_id;
        if (!is_root &&
            !capture_override(instance_root, node.local_id, kTransformComponentName, {}, error)) {
            return 0;
        }
        if (!capture_override(instance_root, node.local_id, kNameComponentName, "name", error)) {
            return 0;
        }
        for (const PrefabComponentData& component : node.components) {
            if (component.name == kTransformComponentName || component.name == kNameComponentName) {
                continue;
            }
            if (!capture_override(instance_root, node.local_id, component.name, {}, error)) {
                return 0;
            }
        }
    }

    for (const PrefabNode& node : prefab->nodes) {
        const Entity entity = node_entity(*instance, node.local_id);
        if (entity == kInvalidEntity) {
            continue;
        }
        for (const ComponentInfo* info : scene_.components().all_sorted_by_name()) {
            SparseSet* pool = scene_.registry().pool_by_id(info->type_id);
            if (pool == nullptr || !pool->contains(entity)) {
                continue;
            }
            if (info->name == kTransformComponentName || info->name == kNameComponentName) {
                continue;
            }
            if (find_component(node, info->name) == nullptr) {
                PrefabComponentEdit edit{instance_root, node.local_id, info->name};
                if (!has_component_edit(added_components_, instance_root, node.local_id,
                                        info->name)) {
                    added_components_.push_back(std::move(edit));
                }
            }
        }
    }

    sort_ledgers();
    usize count = 0;
    for (const PrefabOverride& entry : overrides_) {
        if (entry.key.instance == instance_root) {
            ++count;
        }
    }
    return count;
}

bool PrefabScene::revert_override(const PrefabOverrideKey& key, std::string* error) {
    auto found = std::find_if(overrides_.begin(), overrides_.end(),
                              [&key](const PrefabOverride& entry) { return entry.key == key; });
    if (found == overrides_.end()) {
        set_error(error, "override key is not present");
        return false;
    }
    const PrefabOverride record = *found;
    const PrefabInstance* instance = find_instance(key.instance);
    if (instance == nullptr) {
        set_error(error, "prefab instance root is no longer live");
        return false;
    }
    const Entity entity = node_entity(*instance, key.local_id);
    if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
        overrides_.erase(found);
        return true;
    }

    if (key.component == kTransformComponentName) {
        if (record.has_base) {
            f32 value = 0.0f;
            if (!decode_f32(record.base, value)) {
                set_error(error, "transform baseline is not an f32");
                return false;
            }
            TransformComponent* transform = scene_.registry().try_get<TransformComponent>(entity);
            if (transform != nullptr) {
                if (f32* field = transform_field(transform->local, key.field)) {
                    *field = value;
                    (void)scene_.transforms().set_local(entity, transform->local);
                }
            }
        }
    } else if (key.component == kNameComponentName) {
        if (record.has_base) {
            const std::string name(reinterpret_cast<const char*>(record.base.data()),
                                   record.base.size());
            if (NameComponent* component = scene_.registry().try_get<NameComponent>(entity)) {
                component->name = name;
            }
        }
    } else {
        const ComponentInfo* info = component_info(scene_.components(), key.component);
        if (info != nullptr) {
            SparseSet* pool = scene_.registry().pool_by_id(info->type_id);
            if (record.has_base) {
                const PrefabNode* node = prefab_node_for(*instance, key.local_id);
                const PrefabComponentData* authored =
                    node != nullptr ? find_component(*node, key.component) : nullptr;
                PrefabComponentData component;
                component.name = key.component;
                component.version = authored != nullptr ? authored->version : info->version;
                component.data = record.base;
                (void)apply_component_payload(*instance, entity, component);
            } else if (pool != nullptr) {
                pool->remove(entity);
            }
        }
    }

    overrides_.erase(found);
    sort_ledgers();
    return true;
}

usize PrefabScene::revert_overrides(Entity instance_root) {
    std::vector<PrefabOverrideKey> keys;
    for (const PrefabOverride& entry : overrides_) {
        if (entry.key.instance == instance_root) {
            keys.push_back(entry.key);
        }
    }
    usize reverted = 0;
    for (const PrefabOverrideKey& key : keys) {
        if (revert_override(key, nullptr)) {
            ++reverted;
        }
    }
    return reverted;
}

PrefabRefreshResult PrefabScene::refresh_instance(Entity instance_root) {
    std::vector<asset::AssetId> stack;
    return refresh_instance_internal(instance_root, stack);
}

PrefabRefreshResult PrefabScene::refresh_instance_internal(Entity instance_root,
                                                           std::vector<asset::AssetId>& stack) {
    PrefabRefreshResult result;
    const PrefabInstance* instance = find_instance(instance_root);
    if (instance == nullptr) {
        result.errors.push_back("instance root is not a live prefab instance");
        return result;
    }
    const Prefab* prefab = prefab_for(*instance);
    if (prefab == nullptr) {
        result.errors.push_back("prefab asset '" + asset_text(instance->asset) +
                                "' is not loaded");
        return result;
    }
    for (const asset::AssetId& asset : stack) {
        if (asset == prefab->id) {
            result.errors.push_back("nested prefab cycle through '" + prefab->name + "'");
            return result;
        }
    }
    stack.push_back(prefab->id);

    // Advisory stale signal only. It never removes entities, drops overrides,
    // or suppresses conflict reporting; overrides are still reapplied below.
    const bool stale = prefab_save_revision_enabled() &&
                       instance->applied_revision != prefab->revision;
    if (stale) {
        result.stale = true;
        result.stale_count = 1;
        prefab_revision_detail::note_stale();
    }

    Transform root_transform;
    const bool has_root_transform = scene_.registry().has<TransformComponent>(instance_root);
    if (has_root_transform) {
        root_transform = scene_.registry().get<TransformComponent>(instance_root).local;
    }
    // The old root handle, captured before any node is created. A recompiled
    // prefab can assign a new root local_id, which creates a replacement entity
    // below and leaves this handle selected until the stale subtree is destroyed.
    const Entity previous_root = instance->root;

    // Pre-create the whole level before applying payloads. Component payloads may
    // reference any node in the prefab, including a later sibling.
    for (const PrefabNode& node : prefab->nodes) {
        instance = find_instance(instance_root);
        if (instance == nullptr) {
            break;
        }
        Entity entity = node_entity(*instance, node.local_id);
        if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
            entity = scene_.create();
            if (entity == kInvalidEntity) {
                result.errors.push_back("entity index space exhausted");
                break;
            }
            result.created.push_back(entity);
            if (PrefabInstance* mutable_instance = find_instance_mut(instance_root)) {
                mutable_instance->nodes[node.local_id] = entity;
            }
        }
        if (!scene_.registry().has<TransformComponent>(entity)) {
            scene_.add_transform(entity);
        }
    }

    // analogue: remap the selected old root to the replacement
    // entity BEFORE the stale-subtree destroy loop below. The gate is process-wide
    // and opt-in; headless prefab scenes with no bound Selection stay a no-op.
    // Whale has one Selection store, so this replaces the typed-element/TEDS
    // selection-set update; there is no synthetic level object.
    if (prefab_reselect_enabled() && selection_ != nullptr && previous_root != kInvalidEntity) {
        const PrefabInstance* after_create = find_instance(instance_root);
        const Entity new_root = after_create != nullptr
                                    ? node_entity(*after_create, prefab->root_local_id)
                                    : kInvalidEntity;
        if (new_root != kInvalidEntity && new_root != previous_root) {
            selection_->replace(previous_root, new_root);
        }
    }

    for (const PrefabNode& node : prefab->nodes) {
        instance = find_instance(instance_root);
        if (instance == nullptr) {
            break;
        }
        Entity entity = node_entity(*instance, node.local_id);
        const bool is_root = node.local_id == prefab->root_local_id;
        if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
            entity = scene_.create();
            if (entity == kInvalidEntity) {
                result.errors.push_back("entity index space exhausted");
                break;
            }
            result.created.push_back(entity);
            if (PrefabInstance* mutable_instance = find_instance_mut(instance_root)) {
                mutable_instance->nodes[node.local_id] = entity;
            }
        }
        if (!scene_.registry().has<TransformComponent>(entity)) {
            scene_.add_transform(entity);
        }

        if (node.nested_asset.valid()) {
            const PrefabInstance* nested = find_instance(entity);
            if (nested == nullptr || nested->parent_instance != instance_root) {
                const Prefab* asset = library_ != nullptr ? library_->find(node.nested_asset)
                                                          : nullptr;
                if (asset == nullptr) {
                    result.errors.push_back("nested prefab '" + asset_text(node.nested_asset) +
                                            "' is not loaded");
                    continue;
                }
                const PrefabInstantiateResult inner =
                    instantiate_internal(*asset, node.local, kInvalidEntity, entity, instance_root,
                                         node.local_id, stack);
                result.created.insert(result.created.end(), inner.created.begin(),
                                      inner.created.end());
                if (!inner.ok()) {
                    result.errors.push_back(inner.error);
                }
            } else {
                PrefabRefreshResult nested_result = refresh_instance_internal(entity, stack);
                result.created.insert(result.created.end(), nested_result.created.begin(),
                                      nested_result.created.end());
                result.removed.insert(result.removed.end(), nested_result.removed.begin(),
                                      nested_result.removed.end());
                result.conflicts.insert(result.conflicts.end(), nested_result.conflicts.begin(),
                                        nested_result.conflicts.end());
                result.errors.insert(result.errors.end(), nested_result.errors.begin(),
                                     nested_result.errors.end());
                result.stale = result.stale || nested_result.stale;
                result.stale_count += nested_result.stale_count;
            }
            if (!node.name.empty()) {
                if (NameComponent* name = scene_.registry().try_get<NameComponent>(entity)) {
                    name->name = node.name;
                }
            }
            if (!is_root) {
                Transform local = node.local;
                for (const PrefabOverride& entry : overrides_) {
                    if (entry.key.instance != instance_root ||
                        entry.key.local_id != node.local_id ||
                        entry.key.component != kTransformComponentName) {
                        continue;
                    }
                    f32 value = 0.0f;
                    if (decode_f32(entry.value, value)) {
                        if (f32* field = transform_field(local, entry.key.field)) {
                            *field = value;
                        }
                    }
                }
                (void)scene_.transforms().set_local(entity, local);
                const Entity parent_entity =
                    node_entity(*find_instance(instance_root), node.parent_local_id);
                if (parent_entity != kInvalidEntity &&
                    scene_.hierarchy().parent(entity) != parent_entity) {
                    (void)scene_.set_parent(entity, parent_entity);
                }
            }
            continue;
        }

        const PrefabInstance* current = find_instance(instance_root);
        if (current == nullptr) {
            break;
        }
        for (const PrefabComponentData& component : node.components) {
            const PrefabOverrideKey whole_key{instance_root, node.local_id, component.name, {}};
            if (has_override(overrides_, whole_key) ||
                has_component_edit(removed_components_, instance_root, node.local_id,
                                   component.name)) {
                continue;
            }
            (void)apply_component_payload(*current, entity, component);
        }

        for (const ComponentInfo* info : scene_.components().all_sorted_by_name()) {
            if (info->name == kTransformComponentName || info->name == kNameComponentName) {
                continue;
            }
            SparseSet* pool = scene_.registry().pool_by_id(info->type_id);
            if (pool == nullptr || !pool->contains(entity)) {
                continue;
            }
            if (find_component(node, info->name) != nullptr) {
                continue;
            }
            if (has_component_edit(added_components_, instance_root, node.local_id, info->name)) {
                continue;
            }
            pool->remove(entity);
        }

        if (!node.name.empty() &&
            !has_override(overrides_, PrefabOverrideKey{instance_root, node.local_id,
                                                        std::string(kNameComponentName), "name"})) {
            if (NameComponent* name = scene_.registry().try_get<NameComponent>(entity)) {
                name->name = node.name;
            } else {
                scene_.registry().emplace<NameComponent>(entity, NameComponent{node.name});
            }
        }

        if (!is_root) {
            Transform local = node.local;
            for (const PrefabOverride& entry : overrides_) {
                if (entry.key.instance != instance_root ||
                    entry.key.local_id != node.local_id ||
                    entry.key.component != kTransformComponentName) {
                    continue;
                }
                f32 value = 0.0f;
                if (decode_f32(entry.value, value)) {
                    if (f32* field = transform_field(local, entry.key.field)) {
                        *field = value;
                    }
                }
            }
            (void)scene_.transforms().set_local(entity, local);
            const Entity parent_entity =
                node_entity(*find_instance(instance_root), node.parent_local_id);
            if (parent_entity != kInvalidEntity &&
                scene_.hierarchy().parent(entity) != parent_entity) {
                (void)scene_.set_parent(entity, parent_entity);
            }
        }
    }

    if (PrefabInstance* current = find_instance_mut(instance_root)) {
        std::vector<u64> stale;
        for (const auto& [local_id, entity] : current->nodes) {
            (void)entity;
            if (prefab->find(local_id) != nullptr) {
                continue;
            }
            if (has_node_edit(removed_nodes_, instance_root, local_id)) {
                continue;
            }
            bool overridden = false;
            for (const PrefabOverride& entry : overrides_) {
                if (entry.key.instance == instance_root && entry.key.local_id == local_id) {
                    overridden = true;
                    break;
                }
            }
            if (overridden) {
                result.conflicts.push_back(
                    PrefabConflict{{instance_root, local_id, {}, {}},
                                   "node was removed from the prefab but has overrides"});
                continue;
            }
            stale.push_back(local_id);
        }
        for (const u64 local_id : stale) {
            current = find_instance_mut(instance_root);
            if (current == nullptr) {
                break;
            }
            const auto found = current->nodes.find(local_id);
            if (found == current->nodes.end()) {
                continue;
            }
            const Entity entity = found->second;
            if (scene_.registry().valid(entity)) {
                std::vector<Entity> subtree = collect_subtree(scene_, entity);
                for (const Entity candidate : subtree) {
                    remove_instance_records(candidate);
                }
                // Drop every selected handle in the subtree before any entity is
                // destroyed, so no dead handle survives until the next UI prune().
                if (prefab_reselect_enabled() && selection_ != nullptr) {
                    for (const Entity candidate : subtree) {
                        selection_->remove_destroyed(candidate);
                    }
                }
                for (auto iterator = subtree.rbegin(); iterator != subtree.rend(); ++iterator) {
                    if (scene_.registry().valid(*iterator)) {
                        (void)scene_.destroy(*iterator);
                    }
                }
                result.removed.push_back(entity);
            }
            if (PrefabInstance* after = find_instance_mut(instance_root)) {
                after->nodes.erase(local_id);
            }
        }
    }

    for (const PrefabOverride& entry : overrides_) {
        if (entry.key.instance != instance_root) {
            continue;
        }
        const PrefabNode* node = prefab->find(entry.key.local_id);
        if (node == nullptr) {
            result.conflicts.push_back(PrefabConflict{entry.key, "node is missing from the prefab"});
            continue;
        }
        if (!entry.has_base) {
            continue;
        }
        std::vector<u8> baseline;
        bool baseline_exists = true;
        if (entry.key.component == kTransformComponentName) {
            const f32* value = transform_field(node->local, entry.key.field);
            if (value == nullptr) {
                result.conflicts.push_back(
                    PrefabConflict{entry.key, "transform field is missing from the prefab"});
                continue;
            }
            baseline = encode_f32(*value);
        } else if (entry.key.component == kNameComponentName) {
            baseline.assign(node->name.begin(), node->name.end());
        } else {
            const PrefabComponentData* authored = find_component(*node, entry.key.component);
            if (authored == nullptr) {
                baseline_exists = false;
            } else {
                baseline = authored->data;
            }
        }
        if (!baseline_exists) {
            result.conflicts.push_back(
                PrefabConflict{entry.key, "component is missing from the prefab"});
        } else if (baseline != entry.base) {
            result.conflicts.push_back(
                PrefabConflict{entry.key, "prefab value changed under an override"});
        }
    }

    if (has_root_transform && scene_.registry().valid(instance_root)) {
        (void)scene_.transforms().set_local(instance_root, root_transform);
    }
    for (const PrefabOverride& entry : overrides_) {
        if (entry.key.instance == instance_root) {
            std::string apply_error;
            if (!apply_override(entry, &apply_error)) {
                result.errors.push_back(std::move(apply_error));
            }
        }
    }
    if (PrefabInstance* after = find_instance_mut(instance_root)) {
        after->applied_revision = prefab->revision;
    }

    stack.pop_back();
    result.refreshed = true;
    return result;
}


} // namespace whale::editor
