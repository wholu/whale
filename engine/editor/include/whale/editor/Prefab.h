#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"
#include "whale/core/Config.h"
#include "whale/math/Transform.h"
#include "whale/scene/Entity.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale {
class ComponentRegistry;
class Scene;
} // namespace whale

namespace whale::editor {

class PrefabScene;
class PrefabLibrary;
class SceneDocument;
class Selection;

// E2 prefab asset format. The default save version is 2; v1 files (no ref tokens,
// no nested-prefab records) load through the upgrader chain and are rewritten as v2.
inline constexpr u16 kPrefabFormatVersion = 2;
inline constexpr u16 kPrefabFormatMinVersion = 1;
inline constexpr std::string_view kPrefabMagic = format::kPrefab;

// One opaque, versioned component payload. The bytes come from the scene
// ComponentRegistry codec, so a prefab never duplicates component knowledge.
struct PrefabComponentData {
    std::string name;
    u32 version = 1;
    std::vector<u8> data;
};

// Stable local ID (u64) plus a dense u32 ref token. Component payloads may contain
// entity references; the runtime codec context is u32, so `ref` is what those
// references are remapped through. Refs are never reused when a node is removed,
// which keeps old payload references resolvable.
struct PrefabNode {
    u64 local_id = 0;
    u32 ref = 0;
    u64 parent_local_id = 0;
    std::string name;
    Transform local{};
 // Invalid asset id means this is an ordinary node. A valid id makes this node
 // the root of a nested prefab instance; its children come from that asset.
    asset::AssetId nested_asset{};
    std::vector<PrefabComponentData> components;
};



// parent trees' injected root decorators on every save. Whale has neither
// injected root decorators nor a KeepRebuildCounter token, so the save-revision
// token carried by Prefab::revision is the analogue. A the reference "procedural save"
// maps to Whale's load/parse/deserialize paths, which never bump it. The gate
// is process-wide, opt-in and defaults OFF; the prefab file format is unchanged.
struct PrefabRevisionStats {
    usize revision_bumps = 0;   // committed non-procedural revision bumps
    usize stale_instances = 0;  // stale placements observed during refresh
    usize procedural_skips = 0; // load/parse/deserialize paths (no bump)
};

// Internal hooks used by the prefab translation units; the public surface is
// the gate/stats accessors below. All counters are relaxed atomics so tests can
// snapshot and reset them without taking a lock.
namespace prefab_revision_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<usize>& bump_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline std::atomic<usize>& stale_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline std::atomic<usize>& procedural_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline void note_bump() noexcept {
    if (gate().load(std::memory_order_relaxed)) {
        bump_counter().fetch_add(1, std::memory_order_relaxed);
    }
}
inline void note_stale() noexcept {
    if (gate().load(std::memory_order_relaxed)) {
        stale_counter().fetch_add(1, std::memory_order_relaxed);
    }
}
inline void note_procedural() noexcept {
    if (gate().load(std::memory_order_relaxed)) {
        procedural_counter().fetch_add(1, std::memory_order_relaxed);
    }
}
} // namespace prefab_revision_detail

inline void set_prefab_save_revision_enabled(bool enabled) noexcept {
    prefab_revision_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool prefab_save_revision_enabled() noexcept {
    return prefab_revision_detail::gate().load(std::memory_order_relaxed);
}
[[nodiscard]] inline PrefabRevisionStats prefab_revision_stats() noexcept {
    return PrefabRevisionStats{
        prefab_revision_detail::bump_counter().load(std::memory_order_relaxed),
        prefab_revision_detail::stale_counter().load(std::memory_order_relaxed),
        prefab_revision_detail::procedural_counter().load(std::memory_order_relaxed)};
}
inline void reset_prefab_revision_stats() noexcept {
    prefab_revision_detail::bump_counter().store(0, std::memory_order_relaxed);
    prefab_revision_detail::stale_counter().store(0, std::memory_order_relaxed);
    prefab_revision_detail::procedural_counter().store(0, std::memory_order_relaxed);
}

struct Prefab {
    u16 version = kPrefabFormatVersion;
    std::string name;
    asset::AssetId id{};
 // Bumped whenever the authored data changes. Instances remember the revision
 // they last refreshed from so the editor can flag stale placements. Mutable
 // so a const save can commit the bump after the write actually succeeded.
    mutable u32 revision = 1;
    u64 root_local_id = 0;
    u64 next_local_id = 1;
    u32 next_ref = 1;
 // Preorder: every parent appears before its children.
    std::vector<PrefabNode> nodes;

    [[nodiscard]] const PrefabNode* find(u64 local_id) const;
    [[nodiscard]] PrefabNode* find(u64 local_id);
    [[nodiscard]] const PrefabNode* root() const;

 // Captures `root` and its descendants. Component entity references are written
 // through stable ref tokens; references escaping the captured set become null.
 // When `nested_scene` is supplied, a captured entity that is already the root of
 // a prefab instance becomes a nested-prefab node instead of being flattened.
    [[nodiscard]] static Prefab capture(Scene& scene, Entity root,
                                        const ComponentRegistry& components, std::string name,
                                        const PrefabScene* nested_scene = nullptr,
                                        const asset::AssetId& id = {},
                                        std::string* error = nullptr);

 // Adds a node under `parent_local_id` (0 means a second root, rejected by
 // validate()). Returns the new local ID, or 0 on failure.
    u64 add_node(u64 parent_local_id, std::string name, const Transform& local);
 // Removes the node and its descendants. Fails when the node is the root.
    bool remove_node(u64 local_id);

    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] static bool parse(std::string_view text, Prefab& out,
                                    std::string* error = nullptr);
    [[nodiscard]] bool save(const std::filesystem::path& path,
                            std::string* error = nullptr) const;
    [[nodiscard]] static bool load(const std::filesystem::path& path, Prefab& out,
                                   std::string* error = nullptr);

 // Structural validation: unique/local IDs, a single root, coherent parents,
 // unique refs, and non-empty component names.
    [[nodiscard]] bool validate(std::string* error = nullptr) const;
 // Nested-prefab validation against a library: every referenced asset exists and
 // the nesting graph is acyclic.
    [[nodiscard]] bool validate_nesting(const PrefabLibrary& library,
                                        std::string* error = nullptr) const;

private:
 // add_node/remove_node already bump `revision`; a following save must not
 // bump a second time. A successful save clears this latch.
    mutable bool revision_bumped_ = false;
};

// In-memory loaded prefab assets keyed by stable AssetId (and by name for the
// browser). Pointers stay valid while the library is alive.
class PrefabLibrary {
public:
    PrefabLibrary() = default;
    PrefabLibrary(const PrefabLibrary&) = delete;
    PrefabLibrary& operator=(const PrefabLibrary&) = delete;

 // Replaces an existing asset with the same id or name.
    Prefab& add(Prefab prefab);
    void clear();
    [[nodiscard]] usize size() const noexcept { return prefabs_.size(); }
    [[nodiscard]] const std::vector<Prefab*>& assets() const noexcept { return prefabs_; }

    [[nodiscard]] Prefab* find(const asset::AssetId& id);
    [[nodiscard]] const Prefab* find(const asset::AssetId& id) const;
    [[nodiscard]] Prefab* find_by_name(std::string_view name);
    [[nodiscard]] const Prefab* find_by_name(std::string_view name) const;

 // Loads every *.whaleprefab below `directory`. Missing directories are not an
 // error; a malformed file is reported and skipped.
    bool load_directory(const std::filesystem::path& directory, std::string* error = nullptr);
    bool load_file(const std::filesystem::path& path, std::string* error = nullptr);
    bool save_file(const std::filesystem::path& path, Prefab& prefab,
                   std::string* error = nullptr);

    [[nodiscard]] bool has_cycle(const Prefab& prefab, std::string* error = nullptr) const;

private:
    std::vector<std::unique_ptr<Prefab>> owned_;
    std::vector<Prefab*> prefabs_;
};

// ---------------------------------------------------------------------------
// Instances and overrides
// ---------------------------------------------------------------------------

// Sparse override key. `instance` is the instance root entity (for a nested
// instance, the nested instance root, not the outermost placement). `local_id` is
// the prefab-local stable id; `component`/`field` name the changed leaf. An empty
// field means the whole component payload is overridden.
struct PrefabOverrideKey {
    Entity instance = kInvalidEntity;
    u64 local_id = 0;
    std::string component;
    std::string field;

    [[nodiscard]] bool operator==(const PrefabOverrideKey&) const = default;
    [[nodiscard]] bool operator<(const PrefabOverrideKey& other) const;
};

struct PrefabOverride {
    PrefabOverrideKey key;
    std::vector<u8> value;
 // The prefab baseline captured when the override was made. Refresh compares
 // this against the current prefab value so a parent edit is reported as a
 // conflict instead of silently overwriting the placement.
    std::vector<u8> base;
    bool has_base = false;
};

struct PrefabComponentEdit {
    Entity instance = kInvalidEntity;
    u64 local_id = 0;
    std::string component;

    [[nodiscard]] bool operator==(const PrefabComponentEdit&) const = default;
    [[nodiscard]] bool operator<(const PrefabComponentEdit& other) const;
};

struct PrefabNodeEdit {
    Entity instance = kInvalidEntity;
    u64 local_id = 0;

    [[nodiscard]] bool operator==(const PrefabNodeEdit&) const = default;
    [[nodiscard]] bool operator<(const PrefabNodeEdit& other) const;
};

struct PrefabInstance {
    Entity root = kInvalidEntity;
    asset::AssetId asset{};
 // Nested instances point at the instance that hosts their root node.
    Entity parent_instance = kInvalidEntity;
    u64 parent_local_id = 0;
    u32 applied_revision = 0;
 // Local id -> scene entity for this prefab level (including nested roots).
    std::unordered_map<u64, Entity> nodes;
};

struct PrefabConflict {
    PrefabOverrideKey key;
    std::string reason;
};

struct PrefabInstantiateResult {
    Entity root = kInvalidEntity;
    std::vector<Entity> created;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return root != kInvalidEntity; }
    explicit operator bool() const noexcept { return ok(); }
};

struct PrefabRefreshResult {
    std::vector<Entity> created;
    std::vector<Entity> removed;
    std::vector<PrefabConflict> conflicts;
    std::vector<std::string> errors;
 // True when the prefab asset was found and the binding was refreshed.
    bool refreshed = false;
 // Advisory: the asset revision advanced under this placement. Stale never
 // removes an entity or an override; conflicts are still reported separately
 // and overrides still win. A second refresh at the same revision clears it.
    bool stale = false;
    usize stale_count = 0;
};

// Editor-facing status line for a refresh. The stale segment appears only when
// a placement was observed stale; the gate is off by default so the ordinary
// status text is unchanged.
[[nodiscard]] std::string prefab_refresh_status(const PrefabRefreshResult& result,
                                                usize instance_count);

// What "Apply to prefab" would touch. The editor shows this before writing; there
// is no automatic push from an instance to its asset.
struct PrefabApplyPlan {
    std::vector<Entity> affected_instances;
    usize override_count = 0;
};



// editor selection set consistent when a prefab instance's root object was
// replaced by reinstancing. Whale has no typed-element selection set or TEDS
// columns and no GIsReinstancing / level outer chain, so literal parity is
// impossible: the single Selection store is made consistent at the same
// remap-before-destroy choke, with no synthetic level object. The gate is
// process-wide, opt-in and defaults OFF; no wire/ABI/save/sidecar change.
namespace prefab_reselect_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
} // namespace prefab_reselect_detail

inline void set_prefab_reselect_enabled(bool enabled) noexcept {
    prefab_reselect_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool prefab_reselect_enabled() noexcept {
    return prefab_reselect_detail::gate().load(std::memory_order_relaxed);
}

// Owns all prefab placement state for one scene. The class is UI-free and
// graphics-free; SceneDocument snapshots include its ledger through a text
// extension, so structural undo restores entities *and* instance metadata exactly.
class PrefabScene {
public:
    explicit PrefabScene(Scene& scene, PrefabLibrary* library = nullptr);

    [[nodiscard]] Scene& scene() noexcept { return scene_; }
    [[nodiscard]] const Scene& scene() const noexcept { return scene_; }
    void set_library(PrefabLibrary* library) noexcept { library_ = library; }
    [[nodiscard]] PrefabLibrary* library() noexcept { return library_; }
    [[nodiscard]] const PrefabLibrary* library() const noexcept { return library_; }

 // Optional editor selection host. Headless prefab scenes stay unbound and
 // every reselection hook is a no-op. Defined in Prefab.cpp.
    void set_selection(Selection* selection) noexcept;

 // Registers the scene document text extension. Call once per document.
    void register_document(SceneDocument& document);
    void unregister_document(SceneDocument& document);

 // Drops every instance/override record without touching scene entities.
    void clear();

    [[nodiscard]] const std::vector<PrefabInstance>& instances() const noexcept {
        return instances_;
    }
    [[nodiscard]] const PrefabInstance* find_instance(Entity root) const;
    [[nodiscard]] const PrefabInstance* find_instance_containing(Entity entity) const;
    [[nodiscard]] bool is_instance_root(Entity entity) const;
    [[nodiscard]] bool is_instanced(Entity entity) const;

 // Path of stable local IDs from the outermost instance to this node:
 // (outer local ID, inner local ID, ...).
    [[nodiscard]] std::vector<u64> path_to(Entity instance_root, u64 local_id) const;
    [[nodiscard]] Entity entity_for(Entity instance_root, u64 local_id) const;

    [[nodiscard]] PrefabInstantiateResult instantiate(const asset::AssetId& asset,
                                                     const Transform& placement = {},
                                                     Entity parent = kInvalidEntity);
    [[nodiscard]] PrefabInstantiateResult instantiate(const Prefab& prefab,
                                                     const Transform& placement = {},
                                                     Entity parent = kInvalidEntity);

 // Removes the instance record (and nested records) while keeping every entity,
 // component, and override-applied value. Returns the number of records removed.
    usize unpack(Entity instance_root);

 // ---- Overrides -------------------------------------------------------
    [[nodiscard]] const std::vector<PrefabOverride>& overrides() const noexcept {
        return overrides_;
    }
    [[nodiscard]] const PrefabOverride* find_override(const PrefabOverrideKey& key) const;
    bool set_override(const PrefabOverrideKey& key, std::span<const u8> value,
                      std::span<const u8> base, bool has_base,
                      std::string* error = nullptr);
 // Diffs one leaf against the prefab baseline and records/clears the override.
    bool capture_override(Entity instance_root, u64 local_id, std::string_view component,
                          std::string_view field, std::string* error = nullptr);
 // Diffs every node and component of one instance. Returns the number of keys
 // stored after the diff (0 means the instance matches its prefab apart from the
 // placed root transform).
    usize capture_overrides(Entity instance_root, std::string* error = nullptr);
 // Restores only this key, never the whole component or instance.
    bool revert_override(const PrefabOverrideKey& key, std::string* error = nullptr);
    usize revert_overrides(Entity instance_root);

    [[nodiscard]] const std::vector<PrefabComponentEdit>& added_components() const noexcept {
        return added_components_;
    }
    [[nodiscard]] const std::vector<PrefabComponentEdit>& removed_components() const noexcept {
        return removed_components_;
    }
    [[nodiscard]] const std::vector<PrefabNodeEdit>& removed_nodes() const noexcept {
        return removed_nodes_;
    }

 // ---- Refresh ---------------------------------------------------------
 // Re-applies prefab data to one instance. Root placement (local transform) is
 // preserved. Overridden leaves are never overwritten; changed baselines are
 // reported through result.conflicts.
    PrefabRefreshResult refresh_instance(Entity instance_root);
    PrefabRefreshResult refresh_all();

 // Lists every instance that would be affected by writing this instance's
 // non-overridden data back to its prefab asset.
    [[nodiscard]] PrefabApplyPlan plan_apply(Entity instance_root) const;

 // ---- Persistence -----------------------------------------------------
 // Deterministic line-oriented text carried by a SceneTextExtension. Entity
 // references are scene serial ids.
    [[nodiscard]] std::string serialize(const std::function<u32(Entity)>& to_serial) const;
    bool deserialize(std::string_view text, const std::function<Entity(u32)>& from_serial,
                     std::string* error = nullptr);

private:
    PrefabInstantiateResult instantiate_internal(const Prefab& prefab, const Transform& placement,
                                                 Entity parent, Entity reuse_root,
                                                 Entity parent_instance, u64 parent_local_id,
                                                 std::vector<asset::AssetId>& stack);
    PrefabRefreshResult refresh_instance_internal(Entity instance_root,
                                                  std::vector<asset::AssetId>& stack);
    void remove_instance_records(Entity instance_root);
    [[nodiscard]] PrefabInstance* find_instance_mut(Entity root);
    [[nodiscard]] const Prefab* prefab_for(const PrefabInstance& instance) const;
    [[nodiscard]] const PrefabNode* prefab_node_for(const PrefabInstance& instance,
                                                    u64 local_id) const;
    [[nodiscard]] Entity node_entity(const PrefabInstance& instance, u64 local_id) const;
    [[nodiscard]] std::vector<u8> current_component_payload(const PrefabInstance& instance,
                                                            Entity entity,
                                                            const PrefabComponentData& component);
    bool apply_component_payload(const PrefabInstance& instance, Entity entity,
                                 const PrefabComponentData& component);
    bool apply_override(const PrefabOverride& override_record, std::string* error);
    void sort_ledgers();

    Scene& scene_;
    PrefabLibrary* library_ = nullptr;
    std::vector<PrefabInstance> instances_;
    std::vector<PrefabOverride> overrides_;
    std::vector<PrefabComponentEdit> added_components_;
    std::vector<PrefabComponentEdit> removed_components_;
    std::vector<PrefabNodeEdit> removed_nodes_;
    Selection* selection_ = nullptr;
};

// Field names used by transform overrides. Exposed so the inspector can present
// one row per changed channel and tests can address a single key.
inline constexpr std::string_view kTransformComponentName = "TransformComponent";
inline constexpr std::string_view kNameComponentName = "NameComponent";
inline constexpr std::string_view kTransformPositionFields[] = {"position.x", "position.y",
                                                               "position.z"};
inline constexpr std::string_view kTransformRotationFields[] = {"rotation.x", "rotation.y",
                                                               "rotation.z", "rotation.w"};
inline constexpr std::string_view kTransformScaleFields[] = {"scale.x", "scale.y", "scale.z"};

} // namespace whale::editor
