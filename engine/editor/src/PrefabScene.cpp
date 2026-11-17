// PrefabScene.cpp - The PrefabScene instance bookkeeping.
//
// Split out of engine/editor/src/Prefab.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in PrefabSupport.h.

#include "whale/editor/Prefab.h"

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

void PrefabScene::clear() {
    instances_.clear();
    overrides_.clear();
    added_components_.clear();
    removed_components_.clear();
    removed_nodes_.clear();
}

void PrefabScene::register_document(SceneDocument& document) {
    SceneTextExtension extension;
    extension.name = "prefab_instances";
    extension.version = kPrefabSceneVersion;
    extension.save = [this](const SceneSerializationContext& context, std::string& text) {
        text = serialize(context.to_serial);
        return true;
    };
    extension.load = [this](u32 version, std::string_view text,
                            const SceneSerializationContext& context, std::string* error) {
        if (version > kPrefabSceneVersion) {
            set_error(error, "unsupported prefab instance table version " + std::to_string(version));
            return false;
        }
        return deserialize(text, context.from_serial, error);
    };
    extension.reset = [this]() { clear(); };
    document.set_extensions({std::move(extension)});
}

void PrefabScene::unregister_document(SceneDocument& document) {
    document.set_extensions({});
}

const PrefabInstance* PrefabScene::find_instance(Entity root) const {
    for (const PrefabInstance& instance : instances_) {
        if (instance.root == root) {
            return &instance;
        }
    }
    return nullptr;
}

PrefabInstance* PrefabScene::find_instance_mut(Entity root) {
    for (PrefabInstance& instance : instances_) {
        if (instance.root == root) {
            return &instance;
        }
    }
    return nullptr;
}

const PrefabInstance* PrefabScene::find_instance_containing(Entity entity) const {
    const PrefabInstance* best = nullptr;
    std::size_t best_depth = 0;
    for (const PrefabInstance& instance : instances_) {
        bool contains = instance.root == entity;
        if (!contains) {
            for (const auto& [local_id, bound] : instance.nodes) {
                (void)local_id;
                if (bound == entity) {
                    contains = true;
                    break;
                }
            }
        }
        if (!contains) {
            continue;
        }
        const std::size_t depth = instance_depth(instances_, instance);
        if (best == nullptr || depth >= best_depth) {
            best = &instance;
            best_depth = depth;
        }
    }
    return best;
}

bool PrefabScene::is_instance_root(Entity entity) const {
    return find_instance(entity) != nullptr;
}

bool PrefabScene::is_instanced(Entity entity) const {
    return find_instance_containing(entity) != nullptr;
}

std::vector<u64> PrefabScene::path_to(Entity instance_root, u64 local_id) const {
    std::vector<u64> path;
    const PrefabInstance* instance = find_instance(instance_root);
    if (instance == nullptr || instance->nodes.find(local_id) == instance->nodes.end()) {
        return path;
    }
    u64 current = local_id;
    for (std::size_t guard = 0; guard <= instances_.size(); ++guard) {
        path.push_back(current);
        if (instance->parent_instance == kInvalidEntity) {
            break;
        }
        current = instance->parent_local_id;
        instance = find_instance(instance->parent_instance);
        if (instance == nullptr) {
            path.clear();
            break;
        }
    }
    std::reverse(path.begin(), path.end());
    return path;
}

Entity PrefabScene::entity_for(Entity instance_root, u64 local_id) const {
    const PrefabInstance* instance = find_instance(instance_root);
    if (instance == nullptr) {
        return kInvalidEntity;
    }
    const auto found = instance->nodes.find(local_id);
    return found == instance->nodes.end() ? kInvalidEntity : found->second;
}

Entity PrefabScene::node_entity(const PrefabInstance& instance, u64 local_id) const {
    const auto found = instance.nodes.find(local_id);
    return found == instance.nodes.end() ? kInvalidEntity : found->second;
}

const Prefab* PrefabScene::prefab_for(const PrefabInstance& instance) const {
    return library_ != nullptr ? library_->find(instance.asset) : nullptr;
}

const PrefabNode* PrefabScene::prefab_node_for(const PrefabInstance& instance,
                                               u64 local_id) const {
    const Prefab* prefab = prefab_for(instance);
    return prefab != nullptr ? prefab->find(local_id) : nullptr;
}

std::vector<u8> PrefabScene::current_component_payload(const PrefabInstance& instance,
                                                       Entity entity,
                                                       const PrefabComponentData& component) {
    const Prefab* prefab = prefab_for(instance);
    if (prefab == nullptr) {
        return {};
    }
    const ComponentInfo* info = component_info(scene_.components(), component.name);
    if (info == nullptr) {
        return {};
    }
    const auto to_serial = [prefab, &instance](Entity target) -> u32 {
        for (const auto& [local_id, bound] : instance.nodes) {
            if (bound != target) {
                continue;
            }
            const PrefabNode* node = prefab->find(local_id);
            return node != nullptr ? node->ref : 0u;
        }
        return 0u;
    };
    return save_component_payload(scene_, entity, *info, to_serial);
}

bool PrefabScene::apply_component_payload(const PrefabInstance& instance, Entity entity,
                                          const PrefabComponentData& component) {
    const Prefab* prefab = prefab_for(instance);
    if (prefab == nullptr || !scene_.registry().valid(entity)) {
        return false;
    }
    ComponentReadContext context;
    context.from_serial = [&instance, prefab](u32 ref) -> Entity {
        for (const auto& [local_id, bound] : instance.nodes) {
            const PrefabNode* node = prefab->find(local_id);
            if (node != nullptr && node->ref == ref) {
                return bound;
            }
        }
        return kInvalidEntity;
    };
    std::string error;
    if (!whale::editor::apply_component_payload(scene_, entity, component, context, &error)) {
        WHALE_LOG_WARN("editor.prefab", "component '{}' was dropped: {}", component.name, error);
        return false;
    }
    return true;
}

PrefabInstantiateResult PrefabScene::instantiate(const asset::AssetId& asset,
                                                 const Transform& placement, Entity parent) {
    PrefabInstantiateResult result;
    if (library_ == nullptr) {
        result.error = "no prefab library is attached";
        return result;
    }
    const Prefab* prefab = library_->find(asset);
    if (prefab == nullptr) {
        result.error = "prefab asset '" + asset_text(asset) + "' is not loaded";
        return result;
    }
    return instantiate(*prefab, placement, parent);
}

PrefabInstantiateResult PrefabScene::instantiate(const Prefab& prefab, const Transform& placement,
                                                 Entity parent) {
    std::vector<asset::AssetId> stack;
    return instantiate_internal(prefab, placement, parent, kInvalidEntity, kInvalidEntity, 0u,
                                stack);
}

PrefabInstantiateResult PrefabScene::instantiate_internal(
    const Prefab& prefab, const Transform& placement, Entity parent, Entity reuse_root,
    Entity parent_instance, u64 parent_local_id, std::vector<asset::AssetId>& stack) {
    PrefabInstantiateResult result;
    if (prefab.nodes.empty()) {
        result.error = "prefab '" + prefab.name + "' has no nodes";
        return result;
    }
    for (const asset::AssetId& asset : stack) {
        if (asset == prefab.id) {
            result.error = "nested prefab cycle through '" + prefab.name + "'";
            return result;
        }
    }
    const PrefabNode* root_node = prefab.root();
    if (root_node == nullptr) {
        result.error = "prefab '" + prefab.name + "' has no root node";
        return result;
    }
    std::string validation_error;
    if (!prefab.validate(&validation_error)) {
        result.error = "prefab '" + prefab.name + "' is invalid: " + validation_error;
        return result;
    }

    stack.push_back(prefab.id);
    const usize instance_baseline = instances_.size();

    std::unordered_map<u64, Entity> local_to_entity;
    std::vector<Entity> created;
    local_to_entity.reserve(prefab.nodes.size() * 2u + 1u);

    for (const PrefabNode& node : prefab.nodes) {
        Entity entity = kInvalidEntity;
        if (node.local_id == prefab.root_local_id && reuse_root != kInvalidEntity) {
            entity = reuse_root;
        } else {
            entity = scene_.create();
            if (entity == kInvalidEntity) {
                result.error = "entity index space exhausted";
                break;
            }
            created.push_back(entity);
        }
        local_to_entity.emplace(node.local_id, entity);
    }

    const Entity instance_root = local_to_entity.empty()
                                     ? kInvalidEntity
                                     : local_to_entity[prefab.root_local_id];
    if (instance_root == kInvalidEntity) {
        result.error = "prefab root could not be created";
    }

    PrefabInstance instance;
    instance.root = instance_root;
    instance.asset = prefab.id;
    instance.parent_instance = parent_instance;
    instance.parent_local_id = parent_local_id;
    instance.applied_revision = prefab.revision;
    instance.nodes = local_to_entity;
    if (result.error.empty()) {
        instances_.push_back(std::move(instance));
    }

    if (result.error.empty()) {
        for (const PrefabNode& node : prefab.nodes) {
            const Entity entity = local_to_entity[node.local_id];
            const bool is_root = node.local_id == prefab.root_local_id;
            const bool keep_transform = is_root && reuse_root != kInvalidEntity;

            if (node.nested_asset.valid()) {
                if (!scene_.registry().has<TransformComponent>(entity)) {
                    scene_.add_transform(entity);
                }
                if (!keep_transform) {
                    scene_.transforms().set_local(entity, node.local);
                }
                if (!is_root) {
                    const auto parent_found = local_to_entity.find(node.parent_local_id);
                    if (parent_found != local_to_entity.end()) {
                        const Entity parent_entity = parent_found->second;
                        if (!scene_.registry().has<TransformComponent>(parent_entity)) {
                            scene_.add_transform(parent_entity);
                        }
                        (void)scene_.set_parent(entity, parent_entity);
                    }
                }
                const Prefab* nested =
                    library_ != nullptr ? library_->find(node.nested_asset) : nullptr;
                if (nested == nullptr) {
                    result.error = "nested prefab '" + asset_text(node.nested_asset) +
                                   "' is not loaded";
                    break;
                }
                PrefabInstantiateResult inner =
                    instantiate_internal(*nested, node.local, kInvalidEntity, entity,
                                         instance_root, node.local_id, stack);
                result.created.insert(result.created.end(), inner.created.begin(),
                                      inner.created.end());
                if (!inner.ok()) {
                    result.error = inner.error;
                    break;
                }
                if (!node.name.empty()) {
                    if (NameComponent* name = scene_.registry().try_get<NameComponent>(entity)) {
                        name->name = node.name;
                    }
                }
                continue;
            }

            for (const PrefabComponentData& component : node.components) {
                if (keep_transform && component.name == kTransformComponentName) {
                    continue;
                }
                (void)apply_component_payload(*find_instance(instance_root), entity, component);
            }

            if (!scene_.registry().has<TransformComponent>(entity)) {
                scene_.add_transform(entity);
            }
            if (!keep_transform) {
                scene_.transforms().set_local(entity, node.local);
            }

            if (!node.name.empty()) {
                if (NameComponent* name = scene_.registry().try_get<NameComponent>(entity)) {
                    name->name = node.name;
                } else {
                    scene_.registry().emplace<NameComponent>(entity, NameComponent{node.name});
                }
            }

            if (!is_root) {
                const auto parent_found = local_to_entity.find(node.parent_local_id);
                if (parent_found != local_to_entity.end()) {
                    const Entity parent_entity = parent_found->second;
                    if (!scene_.registry().has<TransformComponent>(parent_entity)) {
                        scene_.add_transform(parent_entity);
                    }
                    (void)scene_.set_parent(entity, parent_entity);
                }
            }
        }
    }

    if (result.error.empty() && reuse_root == kInvalidEntity) {
        if (scene_.registry().has<TransformComponent>(instance_root)) {
            scene_.transforms().set_local(instance_root, placement);
        }
        if (parent != kInvalidEntity && scene_.registry().valid(parent)) {
            if (!scene_.registry().has<TransformComponent>(parent)) {
                scene_.add_transform(parent);
            }
            if (!scene_.set_parent(instance_root, parent)) {
                WHALE_LOG_WARN("editor.prefab", "prefab '{}' could not be parented", prefab.name);
            }
        }
    }

    if (!result.error.empty()) {
        while (instances_.size() > instance_baseline) {
            instances_.pop_back();
        }
        // Nested instances that had already succeeded own entities too. Their
        // records were popped above, so leaving the entities behind would leak
        // an untracked subtree into the scene.
        for (auto iterator = result.created.rbegin(); iterator != result.created.rend(); ++iterator) {
            if (scene_.registry().valid(*iterator)) {
                (void)scene_.destroy(*iterator);
            }
        }
        for (auto iterator = created.rbegin(); iterator != created.rend(); ++iterator) {
            if (scene_.registry().valid(*iterator)) {
                (void)scene_.destroy(*iterator);
            }
        }
        result.created.clear();
        stack.pop_back();
        return result;
    }

    result.created.insert(result.created.end(), created.begin(), created.end());
    result.root = instance_root;
    stack.pop_back();
    return result;
}

usize PrefabScene::unpack(Entity instance_root) {
    if (find_instance(instance_root) == nullptr) {
        return 0;
    }
    std::vector<Entity> roots{instance_root};
    bool grew = true;
    while (grew) {
        grew = false;
        for (const PrefabInstance& instance : instances_) {
            if (instance.parent_instance != kInvalidEntity &&
                std::find(roots.begin(), roots.end(), instance.parent_instance) != roots.end() &&
                std::find(roots.begin(), roots.end(), instance.root) == roots.end()) {
                roots.push_back(instance.root);
                grew = true;
            }
        }
    }
    for (const Entity root : roots) {
        remove_instance_records(root);
    }
    return roots.size();
}

void PrefabScene::remove_instance_records(Entity instance_root) {
    std::vector<Entity> roots{instance_root};
    bool grew = true;
    while (grew) {
        grew = false;
        for (const PrefabInstance& instance : instances_) {
            if (instance.parent_instance != kInvalidEntity &&
                std::find(roots.begin(), roots.end(), instance.parent_instance) != roots.end() &&
                std::find(roots.begin(), roots.end(), instance.root) == roots.end()) {
                roots.push_back(instance.root);
                grew = true;
            }
        }
    }
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                    [&roots](const PrefabInstance& instance) {
                                        return std::find(roots.begin(), roots.end(),
                                                         instance.root) != roots.end();
                                    }),
                     instances_.end());
    overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                    [&roots](const PrefabOverride& entry) {
                                        return std::find(roots.begin(), roots.end(),
                                                         entry.key.instance) != roots.end();
                                    }),
                     overrides_.end());
    added_components_.erase(std::remove_if(added_components_.begin(), added_components_.end(),
                                           [&roots](const PrefabComponentEdit& edit) {
                                               return std::find(roots.begin(), roots.end(),
                                                                edit.instance) != roots.end();
                                           }),
                            added_components_.end());
    removed_components_.erase(
        std::remove_if(removed_components_.begin(), removed_components_.end(),
                       [&roots](const PrefabComponentEdit& edit) {
                           return std::find(roots.begin(), roots.end(), edit.instance) !=
                                  roots.end();
                       }),
        removed_components_.end());
    removed_nodes_.erase(std::remove_if(removed_nodes_.begin(), removed_nodes_.end(),
                                        [&roots](const PrefabNodeEdit& edit) {
                                            return std::find(roots.begin(), roots.end(),
                                                             edit.instance) != roots.end();
                                        }),
                         removed_nodes_.end());
}


} // namespace whale::editor
