#include "whale/editor/SceneEdit.h"

#include "whale/core/Log.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/Prefab.h"
#include "whale/editor/SceneDocument.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <string_view>
#include <utility>

namespace whale::editor {

namespace {

// The guard is opt-in and process-wide, matching the automation layer's existing
// pattern for switches whose config header is outside this change set. Both start
// unset, so the plain two-argument delete path is untouched until a host opts in.
std::atomic<bool> g_prefab_root_delete_guard{false};
std::atomic<PrefabScene*> g_guard_prefab_scene{nullptr};

// Duplication guard is opt-in too. Both start unset, so the panel's existing
// duplicate paths never consult the funnel until a host explicitly enables it.
std::atomic<bool> g_entity_duplicate_guard{false};
std::atomic<PrefabScene*> g_duplicate_guard_prefab_scene{nullptr};

} // namespace

void set_prefab_root_delete_guard(bool enabled, PrefabScene* prefabs) noexcept {
    if (prefabs != nullptr) {
        g_guard_prefab_scene.store(prefabs, std::memory_order_relaxed);
    }
    g_prefab_root_delete_guard.store(enabled, std::memory_order_relaxed);
}

bool prefab_root_delete_guard_enabled() noexcept {
    return g_prefab_root_delete_guard.load(std::memory_order_relaxed);
}

PrefabScene* prefab_root_delete_guard_scene() noexcept {
    return g_guard_prefab_scene.load(std::memory_order_relaxed);
}

void set_entity_duplicate_guard(bool enabled, PrefabScene* prefabs) noexcept {
    if (prefabs != nullptr) {
        g_duplicate_guard_prefab_scene.store(prefabs, std::memory_order_relaxed);
    }
    g_entity_duplicate_guard.store(enabled, std::memory_order_relaxed);
}

bool entity_duplicate_guard_enabled() noexcept {
    return g_entity_duplicate_guard.load(std::memory_order_relaxed);
}

PrefabScene* entity_duplicate_guard_scene() noexcept {
    return g_duplicate_guard_prefab_scene.load(std::memory_order_relaxed);
}

// (CanDuplicateEntity legality funnel)
// was Whale has no "level" or read-only package:

// opt-in predicate. Nested-instance inherited-child rename has no literal equivalent
// because the Whale copy is a shallow copy; that is a documented limit.
bool can_duplicate_entity(Scene& scene, const PrefabScene& prefabs, Entity entity,
                          std::string* reason, const DuplicateGuardOptions& options) {
    // Default-off: the guard is not consulted at all, so existing callers are
    // byte-identical (no lookups, no reason mutation).
    if (!options.enabled) {
        return true;
    }

    const auto refuse = [reason](const char* message) {
        if (reason != nullptr) {
            *reason = message;
        }
        return false;
    };

    // 1. A dead handle has no scene presence at all.
    if (!scene.registry().valid(entity)) {
        return refuse("invalid entity handle cannot be duplicated");
    }
    // 2. Whale has no "level" destination: a root has no parent to copy into.
    if (scene.hierarchy().parent(entity) == kInvalidEntity) {
        return refuse("root entity has no destination parent");
    }
    // 3. An instance root is Whale's class-default analogue: it exists only as a
    //    placement, so duplicating it would create an unbound lookalike.
    if (prefabs.is_instance_root(entity)) {
        return refuse("prefab class default (instance root) cannot be duplicated");
    }
    // 4. Any other node bound to an instance is a derived descendant.
    if (prefabs.is_instanced(entity)) {
        return refuse("derived / instanced descendant cannot be duplicated");
    }
    // 5. Whale has no read-only package; hosts opt in with an explicit predicate.
    if (options.is_editable && !options.is_editable(entity)) {
        return refuse("read-only entity cannot be duplicated");
    }
    return true;
}

Entity duplicate_entity_basic(Scene& scene, Entity source, std::string_view name_suffix) {
    if (!scene.registry().valid(source)) {
        return kInvalidEntity;
    }
    const TransformComponent* source_transform =
        scene.registry().try_get<TransformComponent>(source);
    const RenderableComponent* source_renderable =
        scene.registry().try_get<RenderableComponent>(source);
    if (source_renderable == nullptr) {
        return kInvalidEntity;
    }
    const NameComponent* source_name = scene.registry().try_get<NameComponent>(source);
    const EditorMaterialComponent* source_material =
        scene.registry().try_get<EditorMaterialComponent>(source);

    const Vec3 position = source_transform != nullptr
                              ? source_transform->local.position + Vec3(0.5f, 0.0f, 0.5f)
                              : Vec3(0.0f, 0.5f, 0.0f);
    const Vec4 color = source_material != nullptr ? source_material->base_color
                                                  : Vec4(0.8f, 0.8f, 0.85f, 1.0f);
    const std::string name = source_name != nullptr
                                 ? source_name->name + std::string(name_suffix)
                                 : std::string("Entity") + std::string(name_suffix);

    const Entity created = scene.create_with_transform();
    if (created == kInvalidEntity) {
        return kInvalidEntity;
    }
    scene.registry().emplace<NameComponent>(created, NameComponent{name});
    RenderableComponent renderable;
    renderable.mesh = source_renderable->mesh;
    scene.registry().emplace<RenderableComponent>(created, renderable);
    EditorMaterialComponent material;
    material.base_color = color;
    scene.registry().emplace<EditorMaterialComponent>(created, material);
    scene.transforms().set_local(created, position, Quat::identity(), Vec3::one());

    // The original panel helper overwrote the offset spawn position with the
    // source local transform whenever one was present; keep that exact behavior.
    if (source_transform != nullptr) {
        scene.transforms().set_local(created, source_transform->local);
    }
    if (source_material != nullptr) {
        if (EditorMaterialComponent* copy_material =
                scene.registry().try_get<EditorMaterialComponent>(created)) {
            *copy_material = *source_material;
        }
    }
    return created;
}

bool can_delete_entity(const PrefabScene& prefabs, Entity entity) {
    // An instance root has no independent lifetime: unpack it first if the placement
    // really should become ordinary scene content.
    if (prefabs.is_instance_root(entity)) {
        return false;
    }
    // A nested root belongs to a mounted host instance. Deleting it alone would leave
    // the host's local-id binding pointing at a dead handle.
    const PrefabInstance* owner = prefabs.find_instance_containing(entity);
    if (owner != nullptr && owner->root == entity &&
        prefabs.find_instance(owner->parent_instance) != nullptr) {
        return false;
    }
    return true;
}

std::vector<Entity> collect_subtree(Scene& scene, Entity root) {
    std::vector<Entity> result;
    if (!scene.registry().valid(root)) {
        return result;
    }

    // Iterative preorder so a deep chain cannot overflow the stack.
    std::vector<Entity> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const Entity entity = stack.back();
        stack.pop_back();
        if (!scene.registry().valid(entity)) {
            continue;
        }
        result.push_back(entity);
        std::vector<Entity> children;
        for (Entity child = scene.hierarchy().first_child(entity); child != kInvalidEntity;
             child = scene.hierarchy().next_sibling(child)) {
            children.push_back(child);
        }
        for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator) {
            stack.push_back(*iterator);
        }
    }
    return result;
}

usize delete_subtree(Scene& scene, Entity root) {
    const std::vector<Entity> entities = collect_subtree(scene, root);
    usize removed = 0;
    for (auto iterator = entities.rbegin(); iterator != entities.rend(); ++iterator) {
        if (scene.registry().valid(*iterator) && scene.destroy(*iterator)) {
            ++removed;
        }
    }
    return removed;
}

usize delete_subtree(Scene& scene, Entity root,
                     const std::function<bool(Entity)>& can_delete,
                     DeleteGuardOptions options) {
    if (!options.protect_prefab_roots || !can_delete) {
        return delete_subtree(scene, root);
    }
    const std::vector<Entity> roots{root};
    return delete_subtree(scene, std::span<const Entity>(roots.data(), roots.size()), can_delete,
                          options);
}

usize delete_subtree(Scene& scene, std::span<const Entity> roots,
                     const std::function<bool(Entity)>& can_delete,
                     DeleteGuardOptions options) {
    if (!options.protect_prefab_roots || !can_delete) {
        usize removed = 0;
        for (Entity root : roots) {
            removed += delete_subtree(scene, root);
        }
        return removed;
    }

    // Union of every selected subtree, deduplicated: the veto runs over the whole
    // batch before the first destroy, so a refused handle can never be half-deleted.
    std::vector<Entity> candidates;
    for (Entity root : roots) {
        for (Entity entity : collect_subtree(scene, root)) {
            if (std::find(candidates.begin(), candidates.end(), entity) == candidates.end()) {
                candidates.push_back(entity);
            }
        }
    }

    std::vector<Entity> allowed;
    std::vector<Entity> refused;
    for (Entity entity : candidates) {
        // A protected subtree must stay intact: skip an ancestor of a refused
        // entity too, otherwise its children would be orphaned as new roots.
        bool under_refused = false;
        Entity cursor = scene.hierarchy().parent(entity);
        for (usize hops = 0; cursor != kInvalidEntity && hops <= candidates.size(); ++hops) {
            if (std::find(refused.begin(), refused.end(), cursor) != refused.end()) {
                under_refused = true;
                break;
            }
            cursor = scene.hierarchy().parent(cursor);
        }
        if (!under_refused && can_delete(entity)) {
            allowed.push_back(entity);
        } else {
            refused.push_back(entity);
        }
    }

    if (allowed.empty()) {
        return 0;
    }

    usize removed = 0;
    for (auto iterator = allowed.rbegin(); iterator != allowed.rend(); ++iterator) {
        if (scene.registry().valid(*iterator) && scene.destroy(*iterator)) {
            ++removed;
        }
    }

    PrefabScene* prefabs = options.prefabs;
    if (prefabs == nullptr) {
        prefabs = prefab_root_delete_guard_scene();
    }
    if (prefabs != nullptr) {
        for (Entity entity : allowed) {
            if (prefabs->find_instance(entity) != nullptr) {
                // unpack() reuses remove_instance_records(), the same ledger cleanup
                // the refresh path applies to destroyed nodes. It also prunes nested
                // records, so no dead root can linger as an instance root.
                (void)prefabs->unpack(entity);
            }
        }
    }
    return removed;
}

SceneSnapshotHistory::SceneSnapshotHistory(SceneDocument& document, UndoStack& undo)
    : document_(&document), undo_(&undo) {}

void SceneSnapshotHistory::begin(std::string name) {
    if (active_) {
        return;
    }
    name_ = std::move(name);
    before_ = document_->snapshot();
    active_ = true;
}

bool SceneSnapshotHistory::commit() {
    if (!active_) {
        return false;
    }
    active_ = false;
    std::string after = document_->snapshot();
    if (after == before_) {
        return false;
    }

    SceneDocument* document = document_;
    const std::string before = before_;
    const std::string after_snapshot = after;
    undo_->record(
        name_,
        [document, before]() {
            std::string error;
            if (!document->restore(before, &error)) {
                WHALE_LOG_ERROR("editor", "failed to restore scene snapshot: {}", error);
            }
        },
        [document, after_snapshot]() {
            std::string error;
            if (!document->restore(after_snapshot, &error)) {
                WHALE_LOG_ERROR("editor", "failed to restore scene snapshot: {}", error);
            }
        });
    before_.clear();
    return true;
}

void SceneSnapshotHistory::cancel() {
    active_ = false;
    before_.clear();
    name_.clear();
}

} // namespace whale::editor
