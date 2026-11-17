// (CanDuplicateEntity legality


// read-only is an opt-in predicate. Nested-instance inherited-child renaming
// has no literal shallow-copy equivalent and is documented as a limit below.

#include "whale/editor/Prefab.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/Selection.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <string>
#include <utility>

using namespace whale;
using namespace whale::editor;

namespace {

// Local copies of the fixtures in test_prefab.cpp (kept local so this file can be
// registered independently).
Entity make_entity(Scene& scene, std::string name, const Transform& local) {
    const Entity entity = scene.create_with_transform();
    if (entity == kInvalidEntity) {
        return entity;
    }
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::move(name)});
    scene.transforms().set_local(entity, local);
    return entity;
}

// The panel's copy helper requires a renderable source; ordinary fixture nodes do
// not carry one, so success-path entities use this variant.
Entity make_copyable(Scene& scene, std::string name, Entity parent) {
    const Entity entity = make_entity(scene, std::move(name), Transform{});
    if (entity != kInvalidEntity) {
        RenderableComponent renderable;
        renderable.mesh = 1u;
        scene.registry().emplace<RenderableComponent>(entity, renderable);
        if (parent != kInvalidEntity) {
            scene.set_parent(entity, parent);
        }
    }
    return entity;
}

Prefab compact_prefab(const std::string& name) {
    Scene scene;
    const Entity root = make_entity(scene, "Root", Transform{});
    const Entity child = make_entity(scene, "Child", Transform{Vec3{0.0f, 2.0f, 0.0f},
                                                                Quat::identity(), Vec3::one()});
    scene.set_parent(child, root);
    RenderableComponent renderable;
    renderable.mesh = 4u;
    renderable.material = 2u;
    scene.registry().emplace<RenderableComponent>(child, renderable);
    scene.transforms().resolve_all();

    return Prefab::capture(scene, root, scene.components(), name);
}

struct DupFixture {
    explicit DupFixture(PrefabLibrary* library = nullptr)
        : prefabs(scene, library), document(scene), history(document, undo) {}

    Scene scene;
    PrefabScene prefabs;
    SceneDocument document;
    UndoStack undo;
    SceneSnapshotHistory history;
    Selection selection;
    std::string status;
};

// Mirrors duplicate_selected() with the panel's public seam so the funnel's
// no-op contract is observable: guard first, history/copy/dirty/selection after.
Entity duplicate_transaction(DupFixture& fixture, Entity source, DuplicateGuardOptions options) {
    std::string reason;
    if (!can_duplicate_entity(fixture.scene, fixture.prefabs, source, &reason, options)) {
        return kInvalidEntity;
    }
    fixture.history.begin("Duplicate Entity");
    const Entity created = duplicate_entity_basic(fixture.scene, source, " Copy");
    if (created == kInvalidEntity) {
        fixture.history.cancel();
        return kInvalidEntity;
    }
    (void)fixture.history.commit();
    fixture.document.mark_dirty();
    fixture.selection.set(created);
    fixture.status = "Duplicated entity";
    return created;
}

} // namespace

TEST_CASE(entity_duplication_allowed_copy_with_guard_off_and_on) {
    // Guard off: legacy behavior is byte-identical (no funnel lookup).
    {
        DupFixture fixture;
        const Entity root = make_entity(fixture.scene, "Root", Transform{});
        const Entity child = make_copyable(fixture.scene, "Child", root);
        REQUIRE(child != kInvalidEntity);

        std::string reason = "untouched";
        CHECK(can_duplicate_entity(fixture.scene, fixture.prefabs, child, &reason,
                                   DuplicateGuardOptions{}));
        CHECK(reason == "untouched");

        const Entity copy = duplicate_transaction(fixture, child, DuplicateGuardOptions{});
        REQUIRE(copy != kInvalidEntity);
        CHECK(fixture.scene.registry().live_count() == 3u);
        CHECK(fixture.undo.undo_size() == 1u);
        CHECK(fixture.document.dirty());
        CHECK(fixture.selection.active() == copy);
        CHECK(fixture.status == "Duplicated entity");
        CHECK(fixture.scene.registry().get<NameComponent>(copy).name == "Child Copy");
    }

    // Guard on, ordinary child: same result with an empty reason.
    {
        DupFixture fixture;
        const Entity root = make_entity(fixture.scene, "Root", Transform{});
        const Entity child = make_copyable(fixture.scene, "Child", root);
        REQUIRE(child != kInvalidEntity);

        DuplicateGuardOptions options;
        options.enabled = true;
        std::string reason;
        CHECK(can_duplicate_entity(fixture.scene, fixture.prefabs, child, &reason, options));
        CHECK(reason.empty());

        const Entity copy = duplicate_transaction(fixture, child, options);
        REQUIRE(copy != kInvalidEntity);
        CHECK(fixture.scene.registry().live_count() == 3u);
        CHECK(fixture.undo.undo_size() == 1u);
        CHECK(fixture.document.dirty());
        CHECK(fixture.selection.active() == copy);
        CHECK(fixture.scene.registry().get<NameComponent>(copy).name == "Child Copy");
    }
}

TEST_CASE(entity_duplication_root_is_refused_with_no_mutation) {
    DupFixture fixture;
    const Entity root = make_entity(fixture.scene, "Lonely", Transform{});
    REQUIRE(root != kInvalidEntity);
    fixture.selection.set(root);

    DuplicateGuardOptions options;
    options.enabled = true;
    std::string reason;
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, root, &reason, options));
    CHECK(reason.find("root") != std::string::npos);

    const usize live_before = fixture.scene.registry().live_count();
    const usize undo_before = fixture.undo.undo_size();
    const bool dirty_before = fixture.document.dirty();
    const Entity selection_before = fixture.selection.active();

    CHECK(duplicate_transaction(fixture, root, options) == kInvalidEntity);
    CHECK(fixture.scene.registry().live_count() == live_before);
    CHECK(fixture.undo.undo_size() == undo_before);
    CHECK(fixture.document.dirty() == dirty_before);
    CHECK(fixture.selection.active() == selection_before);
    CHECK(fixture.status.empty());
    CHECK(!fixture.history.active());
}

TEST_CASE(entity_duplication_prefab_instance_root_is_refused) {
    PrefabLibrary library;
    library.add(compact_prefab("RootCopy"));
    const asset::AssetId id = library.assets().front()->id;

    DupFixture fixture(&library);
    const Entity host = make_entity(fixture.scene, "Host", Transform{});
    const PrefabInstantiateResult placed = fixture.prefabs.instantiate(id, Transform{}, host);
    REQUIRE(placed.ok());
    // Give the instance a parent so the earlier root step does not short-circuit;
    // the "class default" step must be the one that refuses it.
    REQUIRE(fixture.scene.hierarchy().parent(placed.root) == host);
    REQUIRE(fixture.prefabs.is_instance_root(placed.root));

    DuplicateGuardOptions options;
    options.enabled = true;
    std::string reason;
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, placed.root, &reason, options));
    CHECK(reason.find("class default") != std::string::npos);

    const usize instances_before = fixture.prefabs.instances().size();
    const usize live_before = fixture.scene.registry().live_count();
    const usize undo_before = fixture.undo.undo_size();
    const bool dirty_before = fixture.document.dirty();
    fixture.selection.set(placed.root);
    const Entity selection_before = fixture.selection.active();

    CHECK(duplicate_transaction(fixture, placed.root, options) == kInvalidEntity);
    CHECK(fixture.prefabs.instances().size() == instances_before);
    CHECK(fixture.scene.registry().live_count() == live_before);
    CHECK(fixture.undo.undo_size() == undo_before);
    CHECK(fixture.document.dirty() == dirty_before);
    CHECK(fixture.selection.active() == selection_before);
    CHECK(fixture.status.empty());
}

TEST_CASE(entity_duplication_instanced_descendant_is_refused) {
    PrefabLibrary library;
    library.add(compact_prefab("InnerCopy"));
    const asset::AssetId inner_id = library.assets().front()->id;

    // Nested-instance safety: author an outer prefab holding one inner placement.
    Scene authoring;
    PrefabScene authoring_prefabs(authoring, &library);
    const Entity base = make_entity(authoring, "Base", Transform{});
    const PrefabInstantiateResult nested =
        authoring_prefabs.instantiate(inner_id, Transform{}, base);
    REQUIRE(nested.ok());
    library.add(Prefab::capture(authoring, base, authoring.components(), "OuterCopy",
                                &authoring_prefabs));
    const asset::AssetId outer_id = library.find_by_name("OuterCopy")->id;

    DupFixture fixture(&library);
    const PrefabInstantiateResult placed = fixture.prefabs.instantiate(outer_id);
    REQUIRE(placed.ok());
    const Entity nested_root = fixture.prefabs.entity_for(placed.root, 2u);
    REQUIRE(nested_root != kInvalidEntity);
    REQUIRE(fixture.prefabs.is_instance_root(nested_root));
    const Entity inherited_child = fixture.prefabs.entity_for(nested_root, 2u);
    REQUIRE(inherited_child != kInvalidEntity);
    REQUIRE(fixture.scene.hierarchy().parent(inherited_child) == nested_root);
    REQUIRE(fixture.prefabs.is_instanced(inherited_child));

    DuplicateGuardOptions options;
    options.enabled = true;
    std::string reason;

    // A nested instance root is a class default and is refused before the copy.
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, nested_root, &reason, options));
    CHECK(reason.find("class default") != std::string::npos);

    // An inherited child is derived and is refused too. additionally renames
    // inherited children when copying into a new instance; Whale's copy is shallow
    // and has no inherited-child rename override, so there is no literal equivalent.
    reason.clear();
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, inherited_child, &reason,
                                options));
    CHECK(reason.find("derived") != std::string::npos);

    const usize live_before = fixture.scene.registry().live_count();
    const usize undo_before = fixture.undo.undo_size();
    const bool dirty_before = fixture.document.dirty();
    const usize instances_before = fixture.prefabs.instances().size();
    fixture.selection.set(inherited_child);
    const Entity selection_before = fixture.selection.active();

    CHECK(duplicate_transaction(fixture, inherited_child, options) == kInvalidEntity);
    CHECK(fixture.scene.registry().live_count() == live_before);
    CHECK(fixture.undo.undo_size() == undo_before);
    CHECK(fixture.document.dirty() == dirty_before);
    CHECK(fixture.prefabs.instances().size() == instances_before);
    CHECK(fixture.selection.active() == selection_before);
    CHECK(fixture.status.empty());
}

TEST_CASE(entity_duplication_first_failure_reason_wins) {
    DuplicateGuardOptions options;
    options.enabled = true;

    // Invalid handle combined with root/instanced flags: invalid wins.
    DupFixture fixture;
    std::string reason = "sentinel";
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, kInvalidEntity, &reason,
                                options));
    CHECK(reason.find("invalid") != std::string::npos);

    PrefabLibrary library;
    library.add(compact_prefab("Precedence"));
    const asset::AssetId id = library.assets().front()->id;
    DupFixture guarded(&library);

    // Top-level instance root: root + class default + instanced at once. Root
    // (the earlier funnel step) must be the reason.
    const PrefabInstantiateResult top = guarded.prefabs.instantiate(id);
    REQUIRE(top.ok());
    REQUIRE(guarded.scene.hierarchy().parent(top.root) == kInvalidEntity);
    REQUIRE(guarded.prefabs.is_instanced(top.root));
    reason.clear();
    CHECK(!can_duplicate_entity(guarded.scene, guarded.prefabs, top.root, &reason, options));
    CHECK(reason.find("root") != std::string::npos);
    CHECK(reason.find("class default") == std::string::npos);

    // Nested instance root with a parent: class default + instanced at once. The
    // class-default step must win over the derived step.
    const Entity host = make_entity(guarded.scene, "Host", Transform{});
    const PrefabInstantiateResult nested = guarded.prefabs.instantiate(id, Transform{}, host);
    REQUIRE(nested.ok());
    reason.clear();
    CHECK(!can_duplicate_entity(guarded.scene, guarded.prefabs, nested.root, &reason, options));
    CHECK(reason.find("class default") != std::string::npos);
    CHECK(reason.find("derived") == std::string::npos);
}

TEST_CASE(entity_duplication_read_only_predicate_is_opt_in) {
    DupFixture fixture;
    const Entity root = make_entity(fixture.scene, "Root", Transform{});
    const Entity child = make_copyable(fixture.scene, "Child", root);
    REQUIRE(child != kInvalidEntity);
    fixture.selection.set(child);

    DuplicateGuardOptions options;
    options.enabled = true;
    options.is_editable = [](Entity) { return false; };
    std::string reason;
    CHECK(!can_duplicate_entity(fixture.scene, fixture.prefabs, child, &reason, options));
    CHECK(reason.find("read-only") != std::string::npos);

    const usize live_before = fixture.scene.registry().live_count();
    const usize undo_before = fixture.undo.undo_size();
    const bool dirty_before = fixture.document.dirty();
    const Entity selection_before = fixture.selection.active();
    CHECK(duplicate_transaction(fixture, child, options) == kInvalidEntity);
    CHECK(fixture.scene.registry().live_count() == live_before);
    CHECK(fixture.undo.undo_size() == undo_before);
    CHECK(fixture.document.dirty() == dirty_before);
    CHECK(fixture.selection.active() == selection_before);
    CHECK(fixture.status.empty());

    // Flipping the predicate allows the copy with no residue from the refusal.
    options.is_editable = [](Entity) { return true; };
    reason.clear();
    CHECK(can_duplicate_entity(fixture.scene, fixture.prefabs, child, &reason, options));
    CHECK(reason.empty());
    const Entity copy = duplicate_transaction(fixture, child, options);
    REQUIRE(copy != kInvalidEntity);
    CHECK(fixture.scene.registry().live_count() == live_before + 1u);
    CHECK(fixture.undo.undo_size() == undo_before + 1u);
    CHECK(fixture.document.dirty());
    CHECK(fixture.selection.active() == copy);
    CHECK(fixture.scene.registry().get<NameComponent>(copy).name == "Child Copy");
    CHECK(fixture.status == "Duplicated entity");
}
