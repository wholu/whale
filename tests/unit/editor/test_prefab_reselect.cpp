// keep the editor
// selection consistent when a prefab instance's root is replaced by reinstance.
// Whale has no typed-element selection set / TEDS columns and no GIsReinstancing
// or level outer chain, so the single Selection store is remapped at the same
// remap-before-destroy choke instead. No synthetic level object is created.

#include "whale/editor/Prefab.h"
#include "whale/editor/Selection.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <algorithm>
#include <string>
#include <utility>

using namespace whale;
using namespace whale::editor;

namespace {

struct ReselectGuard {
    explicit ReselectGuard(bool enabled) {
        set_prefab_reselect_enabled(enabled);
        reset_selection_remap_stats();
    }
    ~ReselectGuard() {
        set_prefab_reselect_enabled(false);
        reset_selection_remap_stats();
    }
    ReselectGuard(const ReselectGuard&) = delete;
    ReselectGuard& operator=(const ReselectGuard&) = delete;
};

Prefab make_prefab(const std::string& name, bool with_child) {
    Scene scene;
    const Entity root = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(root, NameComponent{"Root"});
    if (with_child) {
        const Entity child = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(child, NameComponent{"Child"});
        CHECK(scene.set_parent(child, root));
    }
    scene.transforms().resolve_all();
    return Prefab::capture(scene, root, scene.components(), name);
}

// Models a recompile that retires the old root node and publishes a fresh one.
// Refs/local ids are never reused; surviving children are reparented.
void replace_root(Prefab& prefab) {
    const u64 old_root = prefab.root_local_id;
    const u64 new_root = prefab.next_local_id++;
    const u32 new_ref = prefab.next_ref++;

    PrefabNode fresh;
    fresh.local_id = new_root;
    fresh.ref = new_ref;
    fresh.name = "Root";
    prefab.nodes.insert(prefab.nodes.begin(), fresh);
    for (PrefabNode& node : prefab.nodes) {
        if (node.local_id != new_root && node.parent_local_id == old_root) {
            node.parent_local_id = new_root;
        }
    }
    prefab.nodes.erase(std::remove_if(prefab.nodes.begin(), prefab.nodes.end(),
                                      [old_root](const PrefabNode& node) {
                                          return node.local_id == old_root;
                                      }),
                       prefab.nodes.end());
    prefab.root_local_id = new_root;
}

void remove_node(Prefab& prefab, u64 local_id) {
    prefab.nodes.erase(std::remove_if(prefab.nodes.begin(), prefab.nodes.end(),
                                      [local_id](const PrefabNode& node) {
                                          return node.local_id == local_id;
                                      }),
                       prefab.nodes.end());
}

} // namespace

TEST_CASE(prefab_reselect_gate_off_leaves_selection_stale_until_prune) {
    ReselectGuard guard(false);
    PrefabLibrary library;
    Prefab& stored = library.add(make_prefab("GateOffReselect", true));
    const asset::AssetId id = stored.id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity old_root = placed.root;
    const Entity bystander = scene.create_with_transform();
    REQUIRE(bystander != kInvalidEntity);
    selection.set(old_root);
    selection.add(bystander);

    replace_root(*library.find(id));
    const PrefabRefreshResult result = prefabs.refresh_instance(old_root);
    CHECK(result.refreshed);
    CHECK(!result.removed.empty());
    CHECK(!scene.registry().valid(old_root));

    CHECK(selection.size() == 2u);
    CHECK(selection.contains(old_root));
    CHECK(selection.contains(bystander));
    // add() makes the bystander active; the stale old root stays in the set.
    CHECK(selection.active() == bystander);
    const SelectionRemapStats stats = selection_remap_stats();
    CHECK(stats.remaps == 0u);
    CHECK(stats.removals == 0u);

    selection.prune(scene.registry());
    CHECK(selection.size() == 1u);
    CHECK(!selection.contains(old_root));
    CHECK(selection.active() == bystander);
}

TEST_CASE(prefab_reselect_maps_replaced_root_and_preserves_order) {
    ReselectGuard guard(true);
    PrefabLibrary library;
    Prefab& stored = library.add(make_prefab("RootReselect", true));
    const asset::AssetId id = stored.id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity old_root = placed.root;
    const Entity bystander = scene.create_with_transform();
    REQUIRE(bystander != kInvalidEntity);
    selection.set(old_root);
    selection.add(bystander);

    replace_root(stored);
    const PrefabRefreshResult result = prefabs.refresh_instance(old_root);
    REQUIRE(result.refreshed);
    REQUIRE(!result.created.empty());
    const Entity new_root = result.created.front();
    REQUIRE(new_root != kInvalidEntity);
    CHECK(new_root != old_root);
    CHECK(scene.registry().valid(new_root));
    CHECK(!scene.registry().valid(old_root));

    CHECK(selection.size() == 2u);
    CHECK(selection.contains(new_root));
    CHECK(!selection.contains(old_root));
    CHECK(selection.contains(bystander));
    CHECK(selection.active() == bystander); // replace() preserves the prior active entry
    CHECK(selection.entities().front() == new_root);
    CHECK(selection.entities().back() == bystander);
    const SelectionRemapStats stats = selection_remap_stats();
    CHECK(stats.remaps == 1u);
    CHECK(stats.removals == 0u);
}

TEST_CASE(prefab_reselect_removes_destroyed_child_and_falls_back_to_survivor) {
    ReselectGuard guard(true);
    PrefabLibrary library;
    Prefab& stored = library.add(make_prefab("ChildDropReselect", true));
    const asset::AssetId id = stored.id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const Entity child = prefabs.entity_for(root, 2);
    REQUIRE(child != kInvalidEntity);
    selection.set(root);
    selection.add(child);
    CHECK(selection.active() == child);

    remove_node(stored, 2);
    const PrefabRefreshResult result = prefabs.refresh_instance(root);
    CHECK(result.refreshed);
    CHECK(!result.removed.empty());
    CHECK(!scene.registry().valid(child));

    CHECK(selection.size() == 1u);
    CHECK(selection.contains(root));
    CHECK(!selection.contains(child));
    CHECK(selection.active() == root);
    const SelectionRemapStats stats = selection_remap_stats();
    CHECK(stats.remaps == 0u);
    CHECK(stats.removals == 1u);
}

TEST_CASE(prefab_reselect_nested_refresh_remaps_selected_instance_once) {
    ReselectGuard guard(true);
    PrefabLibrary library;
    library.add(make_prefab("InnerReselect", false));
    const asset::AssetId inner_id = library.find_by_name("InnerReselect")->id;

    Prefab outer;
    outer.name = "OuterReselect";
    outer.id = asset::make_asset_id(outer.name);
    const u64 outer_root_id = outer.add_node(0, "OuterRoot", Transform{});
    const u64 nested_id = outer.add_node(outer_root_id, "Nested", Transform{});
    outer.root_local_id = outer_root_id;
    outer.find(nested_id)->nested_asset = inner_id;
    REQUIRE(outer.validate());
    library.add(std::move(outer));

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(asset::make_asset_id("OuterReselect"));
    REQUIRE(placed.ok());
    const Entity nested = prefabs.entity_for(placed.root, nested_id);
    REQUIRE(nested != kInvalidEntity);
    REQUIRE(prefabs.find_instance(nested) != nullptr);
    selection.set(nested);

    Prefab& inner = *library.find(inner_id);
    replace_root(inner);
    const PrefabRefreshResult result = prefabs.refresh_instance(placed.root);
    REQUIRE(result.refreshed);
    REQUIRE(!result.created.empty());
    const Entity replacement = result.created.front();
    REQUIRE(replacement != kInvalidEntity);
    CHECK(replacement != nested);
    CHECK(scene.registry().valid(replacement));
    CHECK(!scene.registry().valid(nested));

    CHECK(selection.size() == 1u);
    CHECK(selection.contains(replacement));
    CHECK(!selection.contains(nested));
    CHECK(selection.active() == replacement);
    const SelectionRemapStats stats = selection_remap_stats();
    CHECK(stats.remaps == 1u);
    CHECK(stats.removals == 0u);
}

TEST_CASE(prefab_reselect_select_none_and_other_instance_do_not_restore_old) {
    ReselectGuard guard(true);
    PrefabLibrary library;
    Prefab& stored = library.add(make_prefab("InvariantReselect", false));
    const asset::AssetId id = stored.id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity old_root = placed.root;
    selection.set(old_root);

    replace_root(stored);
    const PrefabRefreshResult first_refresh = prefabs.refresh_instance(old_root);
    REQUIRE(first_refresh.refreshed);
    REQUIRE(!first_refresh.created.empty());
    const Entity new_root = first_refresh.created.front();
    REQUIRE(new_root != kInvalidEntity);
    CHECK(selection.contains(new_root));

    // "Select None": the replacement handle is cleared and stays cleared.
    selection.clear();
    CHECK(selection.empty());
    CHECK(selection.active() == kInvalidEntity);

    // Selecting another instance must not bring the old handle back, even when
    // the first placement is refreshed again.
    const PrefabInstantiateResult other = prefabs.instantiate(id);
    REQUIRE(other.ok());
    selection.set(other.root);
    CHECK(selection.size() == 1u);
    CHECK(selection.contains(other.root));
    CHECK(!selection.contains(new_root));
    CHECK(selection.active() == other.root);

    const SelectionRemapStats before = selection_remap_stats();
    CHECK(before.remaps == 1u);
    const PrefabRefreshResult again = prefabs.refresh_instance(new_root);
    // A second refresh through a replaced root handle is not supported by this
    // API; the invariant is only that it cannot resurrect the old selection.
    (void)again;
    const SelectionRemapStats after = selection_remap_stats();
    CHECK(after.remaps == before.remaps);
    CHECK(after.removals == before.removals);
    CHECK(!selection.contains(new_root));
    CHECK(selection.active() == other.root);
}

TEST_CASE(prefab_reselect_unchanged_refreshes_are_idempotent) {
    ReselectGuard guard(true);
    PrefabLibrary library;
    Prefab& stored = library.add(make_prefab("IdempotentReselect", false));
    const asset::AssetId id = stored.id;

    Scene scene;
    PrefabScene prefabs(scene, &library);
    Selection selection;
    prefabs.set_selection(&selection);

    const PrefabInstantiateResult placed = prefabs.instantiate(id);
    REQUIRE(placed.ok());
    const Entity old_root = placed.root;
    selection.set(old_root);

    replace_root(stored);
    const PrefabRefreshResult first_refresh = prefabs.refresh_instance(old_root);
    REQUIRE(first_refresh.refreshed);
    REQUIRE(!first_refresh.created.empty());
    const Entity new_root = first_refresh.created.front();
    REQUIRE(new_root != kInvalidEntity);
    const SelectionRemapStats first = selection_remap_stats();
    CHECK(first.remaps == 1u);

    reset_selection_remap_stats();
    const PrefabRefreshResult second = prefabs.refresh_instance(new_root);
    (void)second;
    SelectionRemapStats stats = selection_remap_stats();
    CHECK(stats.remaps == 0u);
    CHECK(stats.removals == 0u);

    const PrefabRefreshResult third = prefabs.refresh_instance(new_root);
    (void)third;
    stats = selection_remap_stats();
    CHECK(stats.remaps == 0u);
    CHECK(stats.removals == 0u);

    CHECK(selection.size() == 1u);
    CHECK(selection.contains(new_root));
    CHECK(selection.active() == new_root);
}
