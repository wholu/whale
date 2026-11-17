// PrefabSerialization.cpp - The scene-level prefab serialization.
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

std::string PrefabScene::serialize(const std::function<u32(Entity)>& to_serial) const {
    std::string out;
    out += std::string(kPrefabSceneMagic) + " " + std::to_string(kPrefabSceneVersion) + "\n";

    std::vector<const PrefabInstance*> ordered;
    ordered.reserve(instances_.size());
    for (const PrefabInstance& instance : instances_) {
        // Serial id 0 is a valid entity (the first entity in preorder), unlike an
        // entity handle where 0 means null.
        if (scene_.registry().valid(instance.root) && to_serial != nullptr) {
            ordered.push_back(&instance);
        }
    }
    std::sort(ordered.begin(), ordered.end(),
              [&to_serial](const PrefabInstance* a, const PrefabInstance* b) {
                  return to_serial(a->root) < to_serial(b->root);
              });
    for (const PrefabInstance* instance : ordered) {
        const u32 root_serial = to_serial(instance->root);
        const bool has_parent = instance->parent_instance != kInvalidEntity &&
                                scene_.registry().valid(instance->parent_instance);
        const std::string parent_token =
            has_parent ? std::to_string(to_serial(instance->parent_instance)) : std::string("-");
        out += "instance " + std::to_string(root_serial) + " " + asset_text(instance->asset) +
               " " + parent_token + " " + std::to_string(instance->parent_local_id) + " " +
               std::to_string(instance->applied_revision) + "\n";
    }
    for (const PrefabInstance* instance : ordered) {
        const u32 root_serial = to_serial(instance->root);
        std::vector<std::pair<u64, Entity>> nodes(instance->nodes.begin(), instance->nodes.end());
        std::sort(nodes.begin(), nodes.end());
        for (const auto& [local_id, entity] : nodes) {
            if (!scene_.registry().valid(entity)) {
                continue;
            }
            out += "node " + std::to_string(root_serial) + " " + std::to_string(local_id) + " " +
                   std::to_string(to_serial(entity)) + "\n";
        }
    }

    std::vector<const PrefabOverride*> ordered_overrides;
    ordered_overrides.reserve(overrides_.size());
    for (const PrefabOverride& entry : overrides_) {
        ordered_overrides.push_back(&entry);
    }
    std::sort(ordered_overrides.begin(), ordered_overrides.end(),
              [](const PrefabOverride* a, const PrefabOverride* b) { return a->key < b->key; });
    for (const PrefabOverride* entry : ordered_overrides) {
        if (find_instance(entry->key.instance) == nullptr) {
            continue;
        }
        const u32 root_serial = to_serial(entry->key.instance);
        out += "override " + std::to_string(root_serial) + " " +
               std::to_string(entry->key.local_id) + " " +
               percent_encode(entry->key.component) + " " +
               (entry->key.field.empty() ? std::string("-") : percent_encode(entry->key.field)) +
               " " + hex_encode(std::span<const u8>(entry->value)) + " " +
               (entry->has_base ? hex_encode(std::span<const u8>(entry->base))
                                : std::string("!")) +
               "\n";
    }

    for (const PrefabComponentEdit& edit : added_components_) {
        if (find_instance(edit.instance) == nullptr ||
            !scene_.registry().valid(edit.instance)) {
            continue;
        }
        out += "added_component " + std::to_string(to_serial(edit.instance)) + " " +
               std::to_string(edit.local_id) + " " + percent_encode(edit.component) + "\n";
    }
    for (const PrefabComponentEdit& edit : removed_components_) {
        if (find_instance(edit.instance) == nullptr ||
            !scene_.registry().valid(edit.instance)) {
            continue;
        }
        out += "removed_component " + std::to_string(to_serial(edit.instance)) + " " +
               std::to_string(edit.local_id) + " " + percent_encode(edit.component) + "\n";
    }
    for (const PrefabNodeEdit& edit : removed_nodes_) {
        if (find_instance(edit.instance) == nullptr ||
            !scene_.registry().valid(edit.instance)) {
            continue;
        }
        out += "removed_node " + std::to_string(to_serial(edit.instance)) + " " +
               std::to_string(edit.local_id) + "\n";
    }
    return out;
}

bool PrefabScene::deserialize(std::string_view text,
                              const std::function<Entity(u32)>& from_serial,
                              std::string* error) {
    const std::vector<std::string_view> lines = split_lines(text);
    if (lines.empty()) {
        set_error(error, "empty prefab instance table");
        return false;
    }
    const std::vector<std::string_view> header = tokenize(lines.front());
    if (header.size() != 2u || header[0] != kPrefabSceneMagic) {
        set_error(error, "not an whaleprefabstate document");
        return false;
    }
    u16 version = 0;
    if (!parse_u16(header[1], version) || version > kPrefabSceneVersion) {
        set_error(error, "unsupported prefab instance table version " + std::string(header[1]));
        return false;
    }

    // Procedural path: restoring an instance table never bumps the asset.
    prefab_revision_detail::note_procedural();

    clear();
    std::unordered_map<u32, Entity> instances_by_serial;

    struct PendingNode {
        u32 root_serial = 0;
        u64 local_id = 0;
        u32 entity_serial = 0;
    };
    std::vector<PendingNode> pending_nodes;

    for (usize index = 1; index < lines.size(); ++index) {
        const std::vector<std::string_view> tokens = tokenize(lines[index]);
        if (tokens.empty()) {
            continue;
        }
        if (tokens[0] == "instance") {
            if (tokens.size() != 6u) {
                set_error(error, "malformed prefab instance record");
                return false;
            }
            u32 root_serial = 0;
            asset::AssetId asset;
            u32 parent_serial = 0;
            u64 parent_local = 0;
            u32 revision = 0;
            if (!parse_u32(tokens[1], root_serial) || !asset::parse_asset_id(tokens[2], asset) ||
                !(tokens[3] == "-" || parse_u32(tokens[3], parent_serial)) ||
                !parse_u64(tokens[4], parent_local) || !parse_u32(tokens[5], revision)) {
                set_error(error, "malformed prefab instance record");
                return false;
            }
            PrefabInstance instance;
            instance.root = from_serial != nullptr ? from_serial(root_serial) : kInvalidEntity;
            instance.asset = asset;
            instance.applied_revision = revision;
            instance.parent_local_id = parent_local;
            if (tokens[3] != "-" && from_serial != nullptr) {
                instance.parent_instance = from_serial(parent_serial);
            }
            if (instance.root == kInvalidEntity) {
                WHALE_LOG_WARN("editor.prefab", "skipping instance with a dead root serial {}",
                             root_serial);
                continue;
            }
            instances_by_serial[root_serial] = instance.root;
            instances_.push_back(std::move(instance));
        } else if (tokens[0] == "node") {
            if (tokens.size() != 4u) {
                set_error(error, "malformed prefab node binding record");
                return false;
            }
            PendingNode pending;
            if (!parse_u32(tokens[1], pending.root_serial) ||
                !parse_u64(tokens[2], pending.local_id) ||
                !parse_u32(tokens[3], pending.entity_serial)) {
                set_error(error, "malformed prefab node binding record");
                return false;
            }
            pending_nodes.push_back(pending);
        } else if (tokens[0] == "override") {
            if (tokens.size() != 7u) {
                set_error(error, "malformed prefab override record");
                return false;
            }
            u32 root_serial = 0;
            u64 local_id = 0;
            if (!parse_u32(tokens[1], root_serial) || !parse_u64(tokens[2], local_id)) {
                set_error(error, "malformed prefab override record");
                return false;
            }
            const auto found = instances_by_serial.find(root_serial);
            if (found == instances_by_serial.end()) {
                continue;
            }
            PrefabOverride entry;
            entry.key.instance = found->second;
            entry.key.local_id = local_id;
            if (!percent_decode(tokens[3], entry.key.component)) {
                set_error(error, "invalid prefab override component encoding");
                return false;
            }
            if (tokens[4] != "-" && !percent_decode(tokens[4], entry.key.field)) {
                set_error(error, "invalid prefab override field encoding");
                return false;
            }
            if (!hex_decode(tokens[5], entry.value)) {
                set_error(error, "invalid prefab override value");
                return false;
            }
            if (tokens[6] == "!") {
                entry.has_base = false;
            } else {
                entry.has_base = true;
                if (!hex_decode(tokens[6], entry.base)) {
                    set_error(error, "invalid prefab override baseline");
                    return false;
                }
            }
            overrides_.push_back(std::move(entry));
        } else if (tokens[0] == "added_component" || tokens[0] == "removed_component") {
            if (tokens.size() != 4u) {
                set_error(error, "malformed prefab component edit record");
                return false;
            }
            u32 root_serial = 0;
            u64 local_id = 0;
            if (!parse_u32(tokens[1], root_serial) || !parse_u64(tokens[2], local_id)) {
                set_error(error, "malformed prefab component edit record");
                return false;
            }
            const auto found = instances_by_serial.find(root_serial);
            if (found == instances_by_serial.end()) {
                continue;
            }
            PrefabComponentEdit edit;
            edit.instance = found->second;
            edit.local_id = local_id;
            if (!percent_decode(tokens[3], edit.component)) {
                set_error(error, "invalid prefab component edit encoding");
                return false;
            }
            (tokens[0] == "added_component" ? added_components_ : removed_components_)
                .push_back(std::move(edit));
        } else if (tokens[0] == "removed_node") {
            if (tokens.size() != 3u) {
                set_error(error, "malformed prefab removed-node record");
                return false;
            }
            u32 root_serial = 0;
            u64 local_id = 0;
            if (!parse_u32(tokens[1], root_serial) || !parse_u64(tokens[2], local_id)) {
                set_error(error, "malformed prefab removed-node record");
                return false;
            }
            const auto found = instances_by_serial.find(root_serial);
            if (found == instances_by_serial.end()) {
                continue;
            }
            removed_nodes_.push_back(PrefabNodeEdit{found->second, local_id});
        }
    }

    for (const PendingNode& pending : pending_nodes) {
        const auto found = instances_by_serial.find(pending.root_serial);
        if (found == instances_by_serial.end()) {
            continue;
        }
        const Entity entity =
            from_serial != nullptr ? from_serial(pending.entity_serial) : kInvalidEntity;
        if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
            continue;
        }
        if (PrefabInstance* instance = find_instance_mut(found->second)) {
            instance->nodes[pending.local_id] = entity;
        }
    }

    sort_ledgers();
    return true;
}


} // namespace whale::editor
