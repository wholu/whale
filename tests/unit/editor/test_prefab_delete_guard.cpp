

// off by default, so these cases drive DeleteGuardOptions explicitly.

#include "whale/editor/Prefab.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <functional>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

Entity make_guard_entity(Scene& scene, std::string name) {
    const Entity entity = scene.create_with_transform();
    if (entity == kInvalidEntity) {
        return entity;
    }
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::move(name)});
    return entity;
}

Prefab compact_prefab(const std::string& name) {
    Scene scene;
    const Entity root = make_guard_entity(scene, "Root");
    const Entity child = make_guard_entity(scene, "Child");
    scene.transforms().set_local(child, Transform{Vec3{0.0f, 2.0f, 0.0f}, Quat::identity(),
                                                  Vec3::one()});
    if (!scene.set_parent(child, root)) {
        return {};
    }
    scene.transforms().resolve_all();
    return Prefab::capture(scene, root, scene.components(), name);
}

// Locally re-used fixtures from tests/unit/editor/test_prefab.cpp: PrefabLibrary,
// Scene, PrefabScene, SceneDocument, UndoStack and SceneSnapshotHistory.
struct GuardFixture {
    Scene scene;
    SceneDocument document{scene};
    UndoStack undo;
    SceneSnapshotHistory history{document, undo};
    PrefabLibrary library;
    PrefabScene prefabs{scene, &library};

    GuardFixture() {
        library.add(compact_prefab("Guard"));
        prefabs.register_document(document);
        document.mark_clean();
    }

    asset::AssetId id() const { return library.assets().front()->id; }
};

struct NestedFixture {
    Scene scene;
    SceneDocument document{scene};
    UndoStack undo;
    SceneSnapshotHistory history{document, undo};
    PrefabLibrary library;
    PrefabScene prefabs{scene, &library};
    Entity outer = kInvalidEntity;
    Entity nested = kInvalidEntity;
    Entity bulb = kInvalidEntity;

    NestedFixture() {
        Scene inner_scene;
        const Entity inner_root = make_guard_entity(inner_scene, "Lamp");
        const Entity inner_bulb = make_guard_entity(inner_scene, "Bulb");
        inner_scene.set_parent(inner_bulb, inner_root);
        inner_scene.transforms().resolve_all();
        library.add(Prefab::capture(inner_scene, inner_root, inner_scene.components(), "GuardLamp"));

        Scene authoring;
        PrefabScene authoring_prefabs(authoring, &library);
        const Entity base = make_guard_entity(authoring, "Base");
        const PrefabInstantiateResult placed =
            authoring_prefabs.instantiate(library.assets().front()->id);
        authoring.set_parent(placed.root, base);
        authoring.transforms().resolve_all();
        library.add(Prefab::capture(authoring, base, authoring.components(), "GuardPost",
                                    &authoring_prefabs));

        prefabs.register_document(document);
        const PrefabInstantiateResult result =
            prefabs.instantiate(library.find_by_name("GuardPost")->id);
        outer = result.root;
        nested = prefabs.entity_for(outer, 2u);
        bulb = prefabs.entity_for(nested, 2u);
        document.mark_clean();
    }
};

DeleteGuardOptions enabled_guard(PrefabScene* prefabs) {
    DeleteGuardOptions options;
    options.protect_prefab_roots = true;
    options.prefabs = prefabs;
    return options;
}

} // namespace

TEST_CASE(prefab_delete_guard_refuses_protected_root) {
    GuardFixture fixture;
    const PrefabInstantiateResult placed = fixture.prefabs.instantiate(fixture.id());
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const Entity child = fixture.prefabs.entity_for(root, 2u);
    REQUIRE(child != kInvalidEntity);
    REQUIRE(fixture.prefabs.is_instance_root(root));

    const std::function<bool(Entity)> veto = [&fixture](Entity entity) {
        return can_delete_entity(fixture.prefabs, entity);
    };
    std::string status;
    const usize removed =
        delete_subtree(fixture.scene, root, veto, enabled_guard(&fixture.prefabs));
    if (removed != 0u) {
        status = "Deleted Root";
    }

    CHECK(removed == 0u);
    CHECK(status.empty());
    CHECK(fixture.scene.registry().valid(root));
    CHECK(fixture.scene.registry().valid(child));
    CHECK(fixture.scene.hierarchy().parent(child) == root);
    CHECK(fixture.prefabs.instances().size() == 1u);
    CHECK(fixture.prefabs.find_instance(root) != nullptr);
    CHECK(fixture.prefabs.is_instance_root(root));
}

TEST_CASE(prefab_delete_guard_filters_mixed_selection_before_destroying) {
    GuardFixture fixture;
    const PrefabInstantiateResult placed = fixture.prefabs.instantiate(fixture.id());
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const Entity instanced_child = fixture.prefabs.entity_for(root, 2u);
    REQUIRE(instanced_child != kInvalidEntity);
    const Entity ordinary = make_guard_entity(fixture.scene, "Ordinary");
    REQUIRE(ordinary != kInvalidEntity);

    const std::vector<Entity> selected{root, ordinary, instanced_child};
    const std::function<bool(Entity)> veto = [&fixture](Entity entity) {
        return can_delete_entity(fixture.prefabs, entity);
    };
    const usize removed =
        delete_subtree(fixture.scene, selected, veto, enabled_guard(&fixture.prefabs));

    CHECK(removed == 1u);
    CHECK(!fixture.scene.registry().valid(ordinary));
    CHECK(fixture.scene.registry().valid(root));
    CHECK(fixture.scene.registry().valid(instanced_child));
    CHECK(fixture.scene.hierarchy().parent(instanced_child) == root);
    CHECK(fixture.prefabs.instances().size() == 1u);
    CHECK(fixture.prefabs.find_instance(root) != nullptr);
}

TEST_CASE(prefab_delete_guard_all_refused_has_no_transaction) {
    GuardFixture fixture;
    const PrefabInstantiateResult placed = fixture.prefabs.instantiate(fixture.id());
    REQUIRE(placed.ok());
    const Entity root = placed.root;
    const std::string before = fixture.document.snapshot();
    const std::string ledger_before = fixture.prefabs.serialize(
        [](Entity entity) { return static_cast<u32>(entity); });

    const std::function<bool(Entity)> veto = [](Entity) { return false; };
    fixture.history.begin("Delete Entity");
    const usize removed =
        delete_subtree(fixture.scene, root, veto, enabled_guard(&fixture.prefabs));
    const bool committed = fixture.history.commit();

    CHECK(removed == 0u);
    CHECK(!committed);
    CHECK(!fixture.undo.can_undo());
    CHECK(!fixture.document.dirty());
    CHECK(fixture.document.snapshot() == before);
    CHECK(fixture.prefabs.serialize([](Entity entity) {
              return static_cast<u32>(entity);
          }) == ledger_before);
    CHECK(fixture.scene.registry().valid(root));
    CHECK(fixture.prefabs.instances().size() == 1u);
}

TEST_CASE(prefab_delete_guard_prunes_nested_instance_on_allowed_delete) {
    NestedFixture fixture;
    REQUIRE(fixture.outer != kInvalidEntity);
    REQUIRE(fixture.nested != kInvalidEntity);
    REQUIRE(fixture.bulb != kInvalidEntity);
    REQUIRE(fixture.prefabs.find_instance(fixture.nested) != nullptr);

    // An explicit allow-all veto exercises a permitted subtree that owns a nested
    // instance record; can_delete_entity() itself would protect that nested root.
    const std::function<bool(Entity)> veto = [](Entity) { return true; };
    const usize removed =
        delete_subtree(fixture.scene, fixture.nested, veto, enabled_guard(&fixture.prefabs));

    CHECK(removed == 2u); // nested instance root + its single Bulb
    CHECK(!fixture.scene.registry().valid(fixture.nested));
    CHECK(!fixture.scene.registry().valid(fixture.bulb));
    CHECK(fixture.prefabs.find_instance(fixture.nested) == nullptr);
    CHECK(fixture.prefabs.find_instance(fixture.bulb) == nullptr);
    CHECK(fixture.prefabs.instances().size() == 1u);
    CHECK(fixture.prefabs.find_instance(fixture.outer) != nullptr);
    CHECK(fixture.scene.registry().valid(fixture.outer));

    // A later refresh may re-instantiate the authored nested node, but it must
    // never resurrect the destroyed handle as a live instance root.
    const PrefabRefreshResult refreshed = fixture.prefabs.refresh_all();
    CHECK(refreshed.refreshed);
    CHECK(refreshed.errors.empty());
    CHECK(fixture.prefabs.find_instance(fixture.nested) == nullptr);
    CHECK(!fixture.prefabs.is_instance_root(fixture.nested));
}

TEST_CASE(prefab_delete_guard_step_out_after_delete_is_safe) {
    NestedFixture fixture;
    REQUIRE(fixture.nested != kInvalidEntity);
    const Entity dead_root = fixture.nested;

    const std::function<bool(Entity)> veto = [](Entity) { return true; };
    const usize removed =
        delete_subtree(fixture.scene, dead_root, veto, enabled_guard(&fixture.prefabs));
    CHECK(removed > 0u);

    // The dead handle must not re-enter the ledger via a later step-out/refresh.
    CHECK(fixture.prefabs.unpack(dead_root) == 0u);
    CHECK(!fixture.prefabs.is_instance_root(dead_root));
    CHECK(fixture.prefabs.find_instance(dead_root) == nullptr);
    CHECK(!fixture.scene.registry().valid(dead_root));
    CHECK(fixture.prefabs.refresh_all().errors.empty());
}

TEST_CASE(prefab_delete_guard_default_off_matches_plain_delete_and_undo) {
    GuardFixture guarded;
    GuardFixture plain;
    const PrefabInstantiateResult a = guarded.prefabs.instantiate(guarded.id());
    const PrefabInstantiateResult b = plain.prefabs.instantiate(plain.id());
    REQUIRE(a.ok());
    REQUIRE(b.ok());
    CHECK(a.root == b.root);
    const Entity child_a = guarded.prefabs.entity_for(a.root, 2u);
    const Entity child_b = plain.prefabs.entity_for(b.root, 2u);
    REQUIRE(child_a == child_b);

    // Even a veto that refuses everything is ignored while the opt-in is off.
    const std::function<bool(Entity)> veto = [](Entity) { return false; };
    DeleteGuardOptions off;
    CHECK(!off.protect_prefab_roots);
    guarded.history.begin("Delete Entity");
    const usize removed_guarded = delete_subtree(guarded.scene, a.root, veto, off);
    const usize removed_plain = delete_subtree(plain.scene, b.root);
    CHECK(removed_guarded == removed_plain);
    CHECK(!guarded.scene.registry().valid(a.root));
    CHECK(!guarded.scene.registry().valid(child_a));
    CHECK(guarded.prefabs.instances().size() == plain.prefabs.instances().size());

    REQUIRE(guarded.history.commit());
    REQUIRE(guarded.undo.undo());
    CHECK(guarded.scene.registry().valid(a.root));
    CHECK(guarded.scene.registry().valid(child_a));
    CHECK(guarded.prefabs.find_instance(a.root) != nullptr);
    CHECK(guarded.prefabs.entity_for(a.root, 2u) == child_a);
    CHECK(guarded.prefabs.is_instance_root(a.root));
    CHECK(guarded.scene.hierarchy().parent(child_a) == a.root);

    REQUIRE(guarded.undo.redo());
    CHECK(!guarded.scene.registry().valid(a.root));
    CHECK(!guarded.scene.registry().valid(child_a));
    // The plain path has no undo/redo history, so its ledger cannot be compared
    // after the guarded path's redo. Original off-path parity is checked above
    // (removed_guarded == removed_plain and equal instance counts at deletion).
}
