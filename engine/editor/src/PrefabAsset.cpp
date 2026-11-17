// PrefabAsset.cpp - The Prefab asset: capture, node edits, serialize, parse, save, load, validate.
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

const PrefabNode* Prefab::find(u64 local_id) const {
    for (const PrefabNode& node : nodes) {
        if (node.local_id == local_id) {
            return &node;
        }
    }
    return nullptr;
}

PrefabNode* Prefab::find(u64 local_id) {
    for (PrefabNode& node : nodes) {
        if (node.local_id == local_id) {
            return &node;
        }
    }
    return nullptr;
}

const PrefabNode* Prefab::root() const {
    if (root_local_id != 0) {
        return find(root_local_id);
    }
    return nodes.empty() ? nullptr : &nodes.front();
}

Prefab Prefab::capture(Scene& scene, Entity root_entity, const ComponentRegistry& components,
                       std::string name, const PrefabScene* nested_scene, const asset::AssetId& id,
                       std::string* error) {
    Prefab prefab;
    prefab.name = std::move(name);
    prefab.id = id.valid() ? id : asset::make_asset_id(prefab.name);
    if (root_entity == kInvalidEntity || !scene.registry().valid(root_entity)) {
        set_error(error, "prefab capture root is not a live entity");
        return prefab;
    }

    std::vector<Entity> captured;
    std::unordered_map<Entity, u64> local_ids;
    std::unordered_map<Entity, u32> refs;

    const auto is_nested_root = [nested_scene](Entity entity) {
        return nested_scene != nullptr && nested_scene->find_instance(entity) != nullptr;
    };

    std::vector<Entity> stack;
    stack.push_back(root_entity);
    while (!stack.empty()) {
        const Entity entity = stack.back();
        stack.pop_back();
        if (!scene.registry().valid(entity) || local_ids.find(entity) != local_ids.end()) {
            continue;
        }
        const u64 local_id = static_cast<u64>(captured.size()) + 1u;
        local_ids.emplace(entity, local_id);
        refs.emplace(entity, static_cast<u32>(local_id));
        captured.push_back(entity);

        // A nested instance contributes its asset reference, not a flattened copy.
        if (is_nested_root(entity)) {
            continue;
        }

        std::vector<Entity> children;
        for (Entity child = scene.hierarchy().first_child(entity); child != kInvalidEntity;
             child = scene.hierarchy().next_sibling(child)) {
            children.push_back(child);
        }
        for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator) {
            stack.push_back(*iterator);
        }
    }

    prefab.next_local_id = captured.size() + 1u;
    prefab.next_ref = static_cast<u32>(captured.size() + 1u);
    prefab.root_local_id = local_ids.find(root_entity)->second;

    const auto to_ref = [&refs](Entity entity) -> u32 {
        const auto found = refs.find(entity);
        return found == refs.end() ? 0u : found->second;
    };

    for (const Entity entity : captured) {
        PrefabNode node;
        node.local_id = local_ids.find(entity)->second;
        node.ref = refs.find(entity)->second;
        const Entity parent = scene.hierarchy().parent(entity);
        const auto parent_id = local_ids.find(parent);
        node.parent_local_id = parent_id == local_ids.end() ? 0u : parent_id->second;

        if (const NameComponent* name_component = scene.registry().try_get<NameComponent>(entity)) {
            node.name = name_component->name;
        }
        if (const TransformComponent* transform =
                scene.registry().try_get<TransformComponent>(entity)) {
            node.local = transform->local;
        }

        if (const PrefabInstance* nested = nested_scene != nullptr
                                               ? nested_scene->find_instance(entity)
                                               : nullptr) {
            node.nested_asset = nested->asset;
            prefab.nodes.push_back(std::move(node));
            continue;
        }

        for (const ComponentInfo* info : components.all_sorted_by_name()) {
            SparseSet* pool = scene.registry().pool_by_id(info->type_id);
            if (pool == nullptr || !pool->contains(entity)) {
                continue;
            }
            PrefabComponentData component;
            component.name = info->name;
            component.version = info->version;
            component.data = save_component_payload(scene, entity, *info, to_ref);
            node.components.push_back(std::move(component));
        }
        prefab.nodes.push_back(std::move(node));
    }

    // Store components and nodes in capture order so component refs stay stable.
    if (!prefab.validate(error)) {
        return prefab;
    }
    return prefab;
}

u64 Prefab::add_node(u64 parent_local_id, std::string name, const Transform& local) {
    if (parent_local_id != 0 && find(parent_local_id) == nullptr) {
        return 0;
    }
    PrefabNode node;
    node.local_id = next_local_id++;
    node.ref = next_ref++;
    node.parent_local_id = parent_local_id;
    node.name = std::move(name);
    node.local = local;
    const u64 id = node.local_id;
    nodes.push_back(std::move(node));
    ++revision;
    // This authored edit already carries the bump; a following save must not
    // bump again. The counter is only observed while the opt-in gate is on.
    revision_bumped_ = true;
    prefab_revision_detail::note_bump();
    return id;
}

bool Prefab::remove_node(u64 local_id) {
    if (local_id == root_local_id || find(local_id) == nullptr) {
        return false;
    }
    std::unordered_set<u64> doomed;
    doomed.insert(local_id);
    bool grew = true;
    while (grew) {
        grew = false;
        for (const PrefabNode& node : nodes) {
            if (doomed.find(node.parent_local_id) != doomed.end() &&
                doomed.insert(node.local_id).second) {
                grew = true;
            }
        }
    }
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&doomed](const PrefabNode& node) {
                    return doomed.find(node.local_id) != doomed.end();
                }),
                nodes.end());
    ++revision;
    revision_bumped_ = true;
    prefab_revision_detail::note_bump();
    return true;
}

std::string Prefab::serialize() const {
    std::string out;
    // Saving always upgrades the on-disk schema; `version` records what was read.
    out += std::string(kPrefabMagic) + " " + std::to_string(kPrefabFormatVersion) + "\n";
    out += "name=" + percent_encode(name) + "\n";
    out += "id=" + asset_text(id) + "\n";
    out += "revision=" + std::to_string(revision) + "\n";
    out += "root=" + std::to_string(root_local_id) + "\n";
    out += "next_local_id=" + std::to_string(next_local_id) + "\n";
    out += "next_ref=" + std::to_string(next_ref) + "\n";
    for (const PrefabNode& node : nodes) {
        out += "node " + std::to_string(node.local_id) + " " + std::to_string(node.ref) + " " +
               std::to_string(node.parent_local_id) + "\n";
        out += "name=" + percent_encode(node.name) + "\n";
        if (node.nested_asset.valid()) {
            out += "nested=" + asset_text(node.nested_asset) + "\n";
        }
        out += "transform=" + transform_to_text(node.local) + "\n";
        for (const PrefabComponentData& component : node.components) {
            out += "component " + percent_encode(component.name) + " " +
                   std::to_string(component.version) + " " +
                   hex_encode(std::span<const u8>(component.data)) + "\n";
        }
        out += "endnode\n";
    }
    return out;
}

bool Prefab::parse(std::string_view text, Prefab& out, std::string* error) {
    const std::vector<std::string_view> lines = split_lines(text);
    if (lines.empty()) {
        set_error(error, "empty .whaleprefab document");
        return false;
    }
    const std::vector<std::string_view> header = tokenize(lines.front());
    if (header.size() != 2u || header[0] != kPrefabMagic) {
        set_error(error, "not an whaleprefab document");
        return false;
    }
    u16 version = 0;
    if (!parse_u16(header[1], version) || version < kPrefabFormatMinVersion ||
        version > kPrefabFormatVersion) {
        set_error(error, "unsupported whaleprefab version " + std::string(header[1]));
        return false;
    }

    Prefab parsed;
    parsed.version = version;
    PrefabNode* current = nullptr;
    for (usize index = 1; index < lines.size(); ++index) {
        const std::string_view line = lines[index];
        if (line.empty()) {
            continue;
        }
        if (line.rfind("name=", 0) == 0 && current == nullptr) {
            if (!percent_decode(line.substr(5), parsed.name)) {
                set_error(error, "invalid prefab name encoding");
                return false;
            }
            continue;
        }
        if (line.rfind("id=", 0) == 0 && current == nullptr) {
            if (!asset::parse_asset_id(line.substr(3), parsed.id)) {
                set_error(error, "invalid prefab asset id");
                return false;
            }
            continue;
        }
        if (line.rfind("revision=", 0) == 0 && current == nullptr) {
            if (!parse_u32(line.substr(9), parsed.revision)) {
                set_error(error, "invalid prefab revision");
                return false;
            }
            continue;
        }
        if (line.rfind("root=", 0) == 0 && current == nullptr) {
            if (!parse_u64(line.substr(5), parsed.root_local_id)) {
                set_error(error, "invalid prefab root id");
                return false;
            }
            continue;
        }
        if (line.rfind("next_local_id=", 0) == 0 && current == nullptr) {
            if (!parse_u64(line.substr(14), parsed.next_local_id)) {
                set_error(error, "invalid prefab next_local_id");
                return false;
            }
            continue;
        }
        if (line.rfind("next_ref=", 0) == 0 && current == nullptr) {
            if (!parse_u32(line.substr(9), parsed.next_ref)) {
                set_error(error, "invalid prefab next_ref");
                return false;
            }
            continue;
        }
        if (line.rfind("node ", 0) == 0) {
            const std::vector<std::string_view> tokens = tokenize(line);
            if (tokens.size() != 3u && tokens.size() != 4u) {
                set_error(error, "malformed prefab node header");
                return false;
            }
            PrefabNode node;
            if (!parse_u64(tokens[1], node.local_id)) {
                set_error(error, "invalid prefab node local id");
                return false;
            }
            if (tokens.size() == 4u) {
                u32 ref = 0;
                if (!parse_u32(tokens[2], ref)) {
                    set_error(error, "invalid prefab node ref");
                    return false;
                }
                node.ref = ref;
                if (!parse_u64(tokens[3], node.parent_local_id)) {
                    set_error(error, "invalid prefab node parent");
                    return false;
                }
            } else {
                if (!parse_u64(tokens[2], node.parent_local_id)) {
                    set_error(error, "invalid prefab node parent");
                    return false;
                }
            }
            parsed.nodes.push_back(std::move(node));
            current = &parsed.nodes.back();
            continue;
        }
        if (line == "endnode" || line == "end") {
            if (current == nullptr) {
                set_error(error, "prefab node terminator without a node");
                return false;
            }
            current = nullptr;
            continue;
        }
        if (current == nullptr) {
            // Unknown header-level keys are ignored for forward compatibility.
            continue;
        }
        if (line.rfind("name=", 0) == 0) {
            if (!percent_decode(line.substr(5), current->name)) {
                set_error(error, "invalid prefab node name encoding");
                return false;
            }
        } else if (line.rfind("nested=", 0) == 0) {
            if (line.substr(7) != "-" && !asset::parse_asset_id(line.substr(7), current->nested_asset)) {
                set_error(error, "invalid nested prefab asset id");
                return false;
            }
        } else if (line.rfind("transform=", 0) == 0) {
            if (!parse_transform(line.substr(10), current->local)) {
                set_error(error, "invalid prefab node transform");
                return false;
            }
        } else if (line.rfind("component ", 0) == 0) {
            const std::vector<std::string_view> tokens = tokenize(line);
            if (tokens.size() != 4u) {
                set_error(error, "malformed prefab component record");
                return false;
            }
            PrefabComponentData component;
            if (!percent_decode(tokens[1], component.name)) {
                set_error(error, "invalid prefab component name encoding");
                return false;
            }
            if (!parse_u32(tokens[2], component.version) ||
                !hex_decode(tokens[3], component.data)) {
                set_error(error, "invalid prefab component payload");
                return false;
            }
            current->components.push_back(std::move(component));
        }
        // Unknown node-level keys are ignored for forward compatibility.
    }

    if (parsed.version == 1) {
        // v1 had no ref token: derive it from document order. Component payloads
        // in v1 were already index-addressed, so this is the exact mapping.
        u64 maximum_local = 0;
        for (usize index = 0; index < parsed.nodes.size(); ++index) {
            parsed.nodes[index].ref = static_cast<u32>(index) + 1u;
            maximum_local = std::max(maximum_local, parsed.nodes[index].local_id);
        }
        parsed.next_ref = static_cast<u32>(parsed.nodes.size()) + 1u;
        parsed.next_local_id = maximum_local + 1u;
        parsed.version = kPrefabFormatVersion;
    }
    if (!parsed.validate(error)) {
        return false;
    }
    // Procedural path: reading/parsing a document never bumps the revision.
    prefab_revision_detail::note_procedural();
    out = std::move(parsed);
    return true;
}

bool Prefab::save(const std::filesystem::path& path, std::string* error) const {
    // The one non-procedural bump site, shared by Prefab::save and
    // PrefabLibrary::save_file. add_node/remove_node already bumped this
    // authored edit, so a following save must not bump a second time.
    const bool bump = prefab_save_revision_enabled() && !revision_bumped_;
    std::string contents = serialize();
    if (bump) {
        // Write the token that will be committed, so the file and the in-memory
        // asset stay in step. Nothing is committed until the write succeeds.
        Prefab preview = *this;
        preview.revision = revision + 1u;
        contents = preview.serialize();
    }
    if (!whale::core::write_file_atomic(
            path,
            std::span<const u8>(reinterpret_cast<const u8*>(contents.data()), contents.size()),
            error)) {
        return false;
    }
    if (bump) {
        ++revision;
        prefab_revision_detail::note_bump();
    }
    revision_bumped_ = false;
    return true;
}

bool Prefab::load(const std::filesystem::path& path, Prefab& out, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        set_error(error, "cannot open '" + path.string() + "'");
        return false;
    }
    const std::string contents{std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>()};
    if (!file.good() && !file.eof()) {
        set_error(error, "failed while reading '" + path.string() + "'");
        return false;
    }
    return parse(contents, out, error);
}

std::string prefab_refresh_status(const PrefabRefreshResult& result, usize instance_count) {
    std::string status =
        "Refreshed " + std::to_string(instance_count) + " prefab instance(s)";
    if (result.stale_count != 0) {
        status += ", " + std::to_string(result.stale_count) + " stale";
    }
    if (!result.conflicts.empty()) {
        status += ", " + std::to_string(result.conflicts.size()) + " conflict(s) kept";
    }
    return status;
}

bool Prefab::validate(std::string* error) const {
    if (nodes.empty()) {
        set_error(error, "prefab has no nodes");
        return false;
    }
    if (root_local_id == 0 || find(root_local_id) == nullptr) {
        set_error(error, "prefab root id is missing");
        return false;
    }
    std::unordered_set<u64> local_ids;
    std::unordered_set<u32> refs;
    for (const PrefabNode& node : nodes) {
        if (node.local_id == 0) {
            set_error(error, "prefab node has a zero local id");
            return false;
        }
        if (node.ref == 0) {
            set_error(error, "prefab node has a zero ref token");
            return false;
        }
        if (!local_ids.insert(node.local_id).second) {
            set_error(error, "duplicate prefab local id " + std::to_string(node.local_id));
            return false;
        }
        if (!refs.insert(node.ref).second) {
            set_error(error, "duplicate prefab ref token " + std::to_string(node.ref));
            return false;
        }
        for (const PrefabComponentData& component : node.components) {
            if (component.name.empty()) {
                set_error(error, "prefab component has an empty name");
                return false;
            }
        }
    }
    const PrefabNode* root_node = find(root_local_id);
    if (root_node->parent_local_id != 0) {
        set_error(error, "prefab root has a parent");
        return false;
    }
    for (const PrefabNode& node : nodes) {
        if (node.local_id == root_local_id) {
            continue;
        }
        if (node.parent_local_id == 0 || find(node.parent_local_id) == nullptr) {
            set_error(error, "prefab node " + std::to_string(node.local_id) +
                                 " has no valid parent");
            return false;
        }
        if (node.parent_local_id == node.local_id) {
            set_error(error, "prefab node parents itself");
            return false;
        }
    }
    if (next_local_id <= root_local_id) {
        set_error(error, "prefab next_local_id is behind an existing node");
        return false;
    }
    for (const PrefabNode& node : nodes) {
        if (node.local_id >= next_local_id) {
            set_error(error, "prefab next_local_id is behind node " + std::to_string(node.local_id));
            return false;
        }
        if (node.ref >= next_ref) {
            set_error(error, "prefab next_ref is behind node " + std::to_string(node.local_id));
            return false;
        }
    }
    return true;
}

bool Prefab::validate_nesting(const PrefabLibrary& library, std::string* error) const {
    if (!validate(error)) {
        return false;
    }
    std::set<asset::AssetId> visiting;
    std::function<bool(const Prefab&)> visit = [&](const Prefab& current) -> bool {
        if (!visiting.insert(current.id).second) {
            set_error(error, "nested prefab cycle through '" + current.name + "'");
            return false;
        }
        for (const PrefabNode& node : current.nodes) {
            if (!node.nested_asset.valid()) {
                continue;
            }
            if (node.nested_asset == current.id) {
                set_error(error, "prefab '" + current.name + "' nests itself");
                return false;
            }
            const Prefab* nested = library.find(node.nested_asset);
            if (nested == nullptr) {
                set_error(error, "nested prefab '" + asset_text(node.nested_asset) +
                                     "' is not loaded");
                return false;
            }
            if (!visit(*nested)) {
                return false;
            }
        }
        visiting.erase(current.id);
        return true;
    };
    return visit(*this);
}

// ---------------------------------------------------------------------------
// Prefab library
// ---------------------------------------------------------------------------

Prefab& PrefabLibrary::add(Prefab prefab) {
    if (!prefab.id.valid()) {
        prefab.id = asset::make_asset_id(prefab.name);
    }
    for (usize index = 0; index < prefabs_.size(); ++index) {
        if (prefabs_[index]->id == prefab.id || prefabs_[index]->name == prefab.name) {
            *prefabs_[index] = std::move(prefab);
            return *prefabs_[index];
        }
    }
    owned_.push_back(std::make_unique<Prefab>(std::move(prefab)));
    prefabs_.push_back(owned_.back().get());
    return *prefabs_.back();
}

void PrefabLibrary::clear() {
    prefabs_.clear();
    owned_.clear();
}

Prefab* PrefabLibrary::find(const asset::AssetId& id) {
    for (Prefab* prefab : prefabs_) {
        if (prefab->id == id) {
            return prefab;
        }
    }
    return nullptr;
}

const Prefab* PrefabLibrary::find(const asset::AssetId& id) const {
    for (const Prefab* prefab : prefabs_) {
        if (prefab->id == id) {
            return prefab;
        }
    }
    return nullptr;
}

Prefab* PrefabLibrary::find_by_name(std::string_view name) {
    for (Prefab* prefab : prefabs_) {
        if (prefab->name == name) {
            return prefab;
        }
    }
    return nullptr;
}

const Prefab* PrefabLibrary::find_by_name(std::string_view name) const {
    for (const Prefab* prefab : prefabs_) {
        if (prefab->name == name) {
            return prefab;
        }
    }
    return nullptr;
}

bool PrefabLibrary::load_directory(const std::filesystem::path& directory, std::string* error) {
    std::error_code code;
    if (!std::filesystem::is_directory(directory, code)) {
        set_error(error, "'" + directory.string() + "' is not a directory");
        return false;
    }
    usize failures = 0;
    std::filesystem::recursive_directory_iterator iterator(
        directory, std::filesystem::directory_options::skip_permission_denied, code);
    const std::filesystem::recursive_directory_iterator end;
    while (!code && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        if (entry.is_directory(code)) {
            const std::string name = entry.path().filename().string();
            if (!name.empty() && name.front() == '.') {
                iterator.disable_recursion_pending();
            }
        } else if (entry.is_regular_file(code) &&
                   entry.path().extension() == ".whaleprefab") {
            std::string file_error;
            if (!load_file(entry.path(), &file_error)) {
                ++failures;
                WHALE_LOG_WARN("editor.prefab", "skipping '{}': {}", entry.path().string(),
                             file_error);
            }
        }
        iterator.increment(code);
    }
    if (code) {
        set_error(error, "scanning '" + directory.string() + "' failed: " + code.message());
        return false;
    }
    if (failures != 0) {
        set_error(error, std::to_string(failures) + " prefab file(s) failed to load");
        return false;
    }
    return true;
}

bool PrefabLibrary::load_file(const std::filesystem::path& path, std::string* error) {
    Prefab prefab;
    if (!Prefab::load(path, prefab, error)) {
        return false;
    }
    add(std::move(prefab));
    return true;
}

bool PrefabLibrary::save_file(const std::filesystem::path& path, Prefab& prefab,
                              std::string* error) {
    if (!prefab.id.valid()) {
        prefab.id = asset::make_asset_id(prefab.name);
    }
    // Prefab::save owns the single non-procedural revision bump; do not bump
    // again here or a library save would advance the token twice.
    if (!prefab.save(path, error)) {
        return false;
    }
    add(std::move(prefab));
    return true;
}


} // namespace whale::editor
