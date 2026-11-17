#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

bool near(f32 a, f32 b) {
    return std::abs(a - b) < 1.0e-5f;
}

Entity make(Scene& scene, std::string name, const Vec3& position) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::move(name)});
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    return entity;
}

} // namespace

TEST_CASE(editor_delete_subtree_removes_children_and_undo_restores_exact_ids) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    SceneSnapshotHistory history(document, undo);

    const Entity root = make(scene, "root", {1.0f, 0.0f, 0.0f});
    const Entity child = make(scene, "child", {0.0f, 2.0f, 0.0f});
    const Entity grandchild = make(scene, "grandchild", {0.0f, 0.0f, 3.0f});
    const Entity sibling = make(scene, "sibling", {-1.0f, 0.0f, 0.0f});
    REQUIRE(scene.set_parent(child, root));
    REQUIRE(scene.set_parent(grandchild, child));
    scene.transforms().resolve_all();

    const std::vector<Entity> before_ids = {root, child, grandchild, sibling};
    const Transform root_transform = scene.registry().get<TransformComponent>(root).local;
    const Transform child_transform = scene.registry().get<TransformComponent>(child).local;
    const Transform grandchild_transform = scene.registry().get<TransformComponent>(grandchild).local;

    const std::vector<Entity> subtree = collect_subtree(scene, root);
    CHECK(subtree.size() == 3u);
    CHECK(subtree[0] == root);

    history.begin("Delete Entity");
    CHECK(delete_subtree(scene, root) == 3u);
    REQUIRE(history.commit());
    CHECK(scene.registry().live_count() == 1u);
    CHECK(scene.registry().valid(sibling));
    CHECK(!scene.registry().valid(root));
    CHECK(!scene.registry().valid(child));
    CHECK(!scene.registry().valid(grandchild));

    REQUIRE(undo.undo());
    CHECK(scene.registry().live_count() == 4u);
    for (const Entity id : before_ids) {
        CHECK(scene.registry().valid(id));
    }
    CHECK(scene.hierarchy().parent(child) == root);
    CHECK(scene.hierarchy().parent(grandchild) == child);
    CHECK(scene.hierarchy().parent(root) == kInvalidEntity);
    CHECK(near(scene.registry().get<TransformComponent>(root).local.position.x,
               root_transform.position.x));
    CHECK(near(scene.registry().get<TransformComponent>(child).local.position.y,
               child_transform.position.y));
    CHECK(near(scene.registry().get<TransformComponent>(grandchild).local.position.z,
               grandchild_transform.position.z));
    CHECK(scene.transforms().world_matrix(grandchild).m[12] == 1.0f);

    REQUIRE(undo.redo());
    CHECK(scene.registry().live_count() == 1u);
    CHECK(!scene.registry().valid(root));
}

TEST_CASE(editor_structural_create_duplicate_and_reparent_undo) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    SceneSnapshotHistory history(document, undo);

    const Entity parent = make(scene, "parent", {5.0f, 0.0f, 0.0f});
    const Entity child = make(scene, "child", {2.0f, 0.0f, 0.0f});
    scene.transforms().resolve_all();

    history.begin("Create Entity");
    const Entity created = make(scene, "created", {0.0f, 4.0f, 0.0f});
    REQUIRE(history.commit());
    REQUIRE(undo.undo());
    CHECK(!scene.registry().valid(created));
    REQUIRE(undo.redo());
    CHECK(scene.registry().valid(created));
    CHECK(scene.registry().get<NameComponent>(created).name == "created");

    history.begin("Duplicate Entity");
    const Entity copy = make(scene, "child Copy", {2.0f, 0.0f, 0.0f});
    REQUIRE(history.commit());
    REQUIRE(undo.undo());
    CHECK(!scene.registry().valid(copy));
    CHECK(scene.registry().valid(child));

    history.begin("Reparent Entity");
    REQUIRE(scene.set_parent_preserve_world(child, parent));
    REQUIRE(history.commit());
    CHECK(scene.hierarchy().parent(child) == parent);
    CHECK(near(scene.registry().get<TransformComponent>(child).local.position.x, -3.0f));

    REQUIRE(undo.undo());
    CHECK(scene.hierarchy().parent(child) == kInvalidEntity);
    CHECK(near(scene.registry().get<TransformComponent>(child).local.position.x, 2.0f));
}

TEST_CASE(editor_snapshot_history_skips_noop_edits) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    SceneSnapshotHistory history(document, undo);
    (void)make(scene, "entity", {0.0f, 0.0f, 0.0f});

    history.begin("No-op");
    CHECK(!history.commit());
    CHECK(!undo.can_undo());
}
