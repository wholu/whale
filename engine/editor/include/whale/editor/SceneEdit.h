#pragma once

#include "whale/editor/UndoStack.h"
#include "whale/scene/Entity.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

class PrefabScene;
class SceneDocument;

// Opt-in configuration for the guarded delete path. `protect_prefab_roots` defaults to
// false so every existing two-argument caller keeps its exact behavior. `prefabs`, when
// supplied, is the ledger pruned when a destroyed subtree owned instance records.
struct DeleteGuardOptions {
    bool protect_prefab_roots = false;
    PrefabScene* prefabs = nullptr;
};

// Prefab-root delete veto. Instance roots are the analogue of an authored class default
// object: the placement exists in the world only while edited in place, so it is not a
// removable scene entity. Nested instance roots stay protected while their host instance
// is still mounted; ordinary entities (including instanced non-root nodes) are deletable.
[[nodiscard]] bool can_delete_entity(const PrefabScene& prefabs, Entity entity);

// Process-wide opt-in switch, following the existing opt-in gate convention used by the
// automation layer for config fields whose headers are outside a change set. Default off;
// the optional ledger pointer lets callers without a direct PrefabScene binding (notably
// automation) consult the same veto. Nothing here changes the editor's document format.
void set_prefab_root_delete_guard(bool enabled, PrefabScene* prefabs = nullptr) noexcept;
[[nodiscard]] bool prefab_root_delete_guard_enabled() noexcept;
[[nodiscard]] PrefabScene* prefab_root_delete_guard_scene() noexcept;

// Opt-in configuration for the guarded duplication path. `enabled` defaults to false
// so every existing caller skips the funnel and stays byte-identical. `is_editable`
// is the optional read-only predicate: a false result refuses the copy.
struct DuplicateGuardOptions {
    bool enabled = false;
    std::function<bool(Entity)> is_editable;
};

// (CanDuplicateEntity legality funnel)


// refused; a prefab instance root is the class-default analogue and an instanced

//
// Short-circuiting funnel (the FIRST failure fills `reason`):
//   1. invalid handle
//   2. root / no destination parent
//   3. prefab class-default / instance root
//   4. derived / instanced descendant
// 5. `is_editable` returning false
// With `options.enabled == false` the guard is not consulted: returns true and leaves
// `reason` untouched. `reason` may be null when the caller only needs the verdict.
[[nodiscard]] bool can_duplicate_entity(Scene& scene, const PrefabScene& prefabs, Entity entity,
                                        std::string* reason,
                                        const DuplicateGuardOptions& options = {});

// Headless-testable copy seam shared by the hierarchy panel and tests. Preserves the
// original shallow-copy semantics exactly: name + `name_suffix`, the source local
// transform, the renderable mesh, and the editor material payload. The copy is a root
// with no parent; no prefab-ledger, GPU, history, or selection bookkeeping happens
// here. nested-instance inherited-child rename has no literal Whale equivalent
// (there are no instanced-child rename overrides in the copy path), so that case is a
// documented limit rather than a behavior this seam tries to emulate.
[[nodiscard]] Entity duplicate_entity_basic(Scene& scene, Entity source,
                                            std::string_view name_suffix = " Copy");

// Process-wide opt-in gate following the delete-guard convention. Default off; the
// optional prefab pointer lets hosts without a direct PrefabScene binding consult the
// same funnel. Nothing here changes the document format, ABI, or wire data.
void set_entity_duplicate_guard(bool enabled, PrefabScene* prefabs = nullptr) noexcept;
[[nodiscard]] bool entity_duplicate_guard_enabled() noexcept;
[[nodiscard]] PrefabScene* entity_duplicate_guard_scene() noexcept;

// Preorder list (root first) of an entity and every descendant. Empty when the root is
// not live. Used by the delete confirmation count and by delete_subtree().
[[nodiscard]] std::vector<Entity> collect_subtree(Scene& scene, Entity root);

// Destroys the root and all descendants, children first. No child is promoted to a root.
// Returns the number of entities removed.
usize delete_subtree(Scene& scene, Entity root);

// Guarded overloads. With `options.protect_prefab_roots == false` or an empty callback
// they delegate to the original path byte-for-byte. When enabled, every selected subtree
// is filtered through `can_delete` before ANY entity is destroyed: a refused entity and
// all of its descendants stay live, and an ancestor of a refused entity is skipped too so
// a protected subtree is never orphaned. If nothing survives the filter, zero entities
// are touched, so callers committing history only on a non-zero result record nothing.
usize delete_subtree(Scene& scene, Entity root,
                     const std::function<bool(Entity)>& can_delete,
                     DeleteGuardOptions options = {});
usize delete_subtree(Scene& scene, std::span<const Entity> roots,
                     const std::function<bool(Entity)>& can_delete,
                     DeleteGuardOptions options = {});

// Snapshot-based structural undo. A full document snapshot is cheap for editor-sized
// scenes and is the only way to restore exact entity handles, hierarchy sibling order,
// and every component payload after a delete or reparent.
class SceneSnapshotHistory {
public:
    SceneSnapshotHistory(SceneDocument& document, UndoStack& undo);

    void begin(std::string name);
    // Records before/after only when at least one mutation changed the document.
    bool commit();
    void cancel();

    [[nodiscard]] bool active() const noexcept { return active_; }

private:
    SceneDocument* document_ = nullptr;
    UndoStack* undo_ = nullptr;
    std::string name_;
    std::string before_;
    bool active_ = false;
};

} // namespace whale::editor
