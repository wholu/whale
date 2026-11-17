#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cmath>
#include <string>

using namespace whale;
using namespace whale::editor;

namespace {

Entity make_entity(Scene& scene, const std::string& name, const Vec3& position) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{name});
    RenderableComponent renderable;
    renderable.mesh = 1;
    scene.registry().emplace<RenderableComponent>(entity, renderable);
    EditorMaterialComponent material;
    material.base_color = {0.8f, 0.4f, 0.2f, 1.0f};
    material.roughness = 0.45f;
    scene.registry().emplace<EditorMaterialComponent>(entity, material);
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    return entity;
}

Entity find_named(Scene& scene, const std::string& name) {
    for (Entity entity : scene.registry().entities()) {
        const NameComponent* component = scene.registry().try_get<NameComponent>(entity);
        if (component != nullptr && component->name == name) {
            return entity;
        }
    }
    return kInvalidEntity;
}

const TransformComponent* transform_of(Scene& scene, Entity entity) {
    return scene.registry().try_get<TransformComponent>(entity);
}

} // namespace

TEST_CASE(play_session_restores_edit_world_exactly) {
    Scene edit;
    const Entity root = make_entity(edit, "Root", {1.0f, 2.0f, 3.0f});
    const Entity child = make_entity(edit, "Child", {0.0f, 1.0f, 0.0f});
    REQUIRE(edit.set_parent(child, root));
    edit.transforms().resolve_all();

    const Array<Entity> before_entities = edit.registry().entities();
    const usize before_count = edit.registry().live_count();
    const Transform root_before = transform_of(edit, root)->local;
    const Transform child_before = transform_of(edit, child)->local;
    const f32 roughness_before =
        edit.registry().try_get<EditorMaterialComponent>(root)->roughness;

    PlayState state;
    PlaySession session(edit, state);
    bool ticked = false;
    session.tick = [&ticked](Scene& play, f32 delta) {
        CHECK(delta > 0.0f);
        ticked = true;
        const Entity play_root = find_named(play, "Root");
        const Entity play_child = find_named(play, "Child");
        REQUIRE(play_root != kInvalidEntity);
        REQUIRE(play_child != kInvalidEntity);
        play.transforms().set_local(play_root, {9.0f, 9.0f, 9.0f}, Quat::identity(),
                                    Vec3(2.0f));
        if (EditorMaterialComponent* material =
                play.registry().try_get<EditorMaterialComponent>(play_root)) {
            material->roughness = 0.9f;
        }
        (void)play.destroy(play_child);
        const Entity spawned = play.create_with_transform();
        play.registry().emplace<NameComponent>(spawned, NameComponent{"Spawned"});
        play.transforms().set_local(spawned, {5.0f, 5.0f, 5.0f}, Quat::identity(), Vec3::one());
    };

    session.play();
    CHECK(session.playing());
    CHECK(state.playing);
    CHECK(state.available);
    CHECK(state.session == &session);
    REQUIRE(session.play_scene() != nullptr);
    CHECK(session.play_scene()->registry().live_count() == before_count);
    CHECK(find_named(*session.play_scene(), "Root") != kInvalidEntity);
    const Entity play_child = find_named(*session.play_scene(), "Child");
    const Entity play_root = find_named(*session.play_scene(), "Root");
    REQUIRE(play_child != kInvalidEntity);
    CHECK(session.play_scene()->hierarchy().parent(play_child) == play_root);

    session.update(1.0f / 60.0f);
    CHECK(ticked);
    // The play tick mutated the clone; the edit world only received the preview.
    CHECK_NEAR(transform_of(edit, root)->local.position.x, 9.0f, 1.0e-4f);
    CHECK_NEAR(edit.registry().try_get<EditorMaterialComponent>(root)->roughness, 0.9f, 1.0e-4f);
    CHECK(find_named(edit, "Child") != kInvalidEntity);
    CHECK(find_named(*session.play_scene(), "Spawned") != kInvalidEntity);
    CHECK(find_named(*session.play_scene(), "Child") == kInvalidEntity);

    session.stop();
    CHECK(!session.active());
    CHECK(session.play_scene() == nullptr);
    CHECK(!state.playing);
    CHECK(!state.paused);

    // Entity count, handles, hierarchy, transforms and component values are restored.
    CHECK(edit.registry().live_count() == before_count);
    const Array<Entity> after_entities = edit.registry().entities();
    REQUIRE(after_entities.size() == before_entities.size());
    for (usize index = 0; index < before_entities.size(); ++index) {
        CHECK(after_entities[index] == before_entities[index]);
    }
    CHECK(edit.registry().valid(root));
    CHECK(edit.registry().valid(child));
    CHECK(edit.hierarchy().parent(child) == root);
    CHECK_NEAR(transform_of(edit, root)->local.position.x, root_before.position.x, 1.0e-4f);
    CHECK_NEAR(transform_of(edit, root)->local.position.y, root_before.position.y, 1.0e-4f);
    CHECK_NEAR(transform_of(edit, root)->local.position.z, root_before.position.z, 1.0e-4f);
    CHECK_NEAR(transform_of(edit, root)->local.scale.x, root_before.scale.x, 1.0e-4f);
    CHECK_NEAR(transform_of(edit, child)->local.position.y, child_before.position.y, 1.0e-4f);
    CHECK_NEAR(edit.registry().try_get<EditorMaterialComponent>(root)->roughness,
               roughness_before, 1.0e-4f);
    CHECK(find_named(edit, "Spawned") == kInvalidEntity);
    const NameComponent* child_name = edit.registry().try_get<NameComponent>(child);
    REQUIRE(child_name != nullptr);
    CHECK(child_name->name == "Child");
}

TEST_CASE(play_session_clone_is_independent) {
    Scene edit;
    const Entity root = make_entity(edit, "Root", {0.0f, 0.0f, 0.0f});
    edit.transforms().resolve_all();
    (void)root;

    PlayState state;
    PlaySession session(edit, state);
    session.play();
    REQUIRE(session.play_scene() != nullptr);

    Scene* play = session.play_scene();
    const Entity play_root = find_named(*play, "Root");
    REQUIRE(play_root != kInvalidEntity);
    NameComponent* play_name = play->registry().try_get<NameComponent>(play_root);
    REQUIRE(play_name != nullptr);
    play_name->name = "RenamedInPlay";

    CHECK(find_named(*play, "RenamedInPlay") != kInvalidEntity);
    CHECK(find_named(edit, "RenamedInPlay") == kInvalidEntity);
    CHECK(find_named(edit, "Root") != kInvalidEntity);

    session.stop();
    CHECK(find_named(edit, "Root") != kInvalidEntity);
    CHECK(find_named(edit, "RenamedInPlay") == kInvalidEntity);
}

TEST_CASE(play_session_never_touches_undo) {
    Scene edit;
    (void)make_entity(edit, "Actor", {0.0f, 0.0f, 0.0f});
    edit.transforms().resolve_all();

    UndoStack undo;
    int value = 0;
    undo.record("pre-existing",
                [&value]() { --value; },
                [&value]() { ++value; });
    value = 1;

    PlayState state;
    PlaySession session(edit, state);
    session.play();
    session.update(1.0f / 60.0f);
    session.pause();
    session.step();
    session.resume();
    session.update(1.0f / 30.0f);
    session.stop();

    CHECK(undo.undo_size() == 1);
    CHECK(undo.redo_size() == 0);
    CHECK(undo.can_undo());
    CHECK(undo.undo_name() == "pre-existing");
    CHECK(value == 1);
}

TEST_CASE(play_session_step_and_time_scale) {
    Scene edit;
    (void)make_entity(edit, "Actor", {0.0f, 0.0f, 0.0f});

    PlayState state;
    PlaySession session(edit, state);
    CHECK(!state.playing);
    CHECK(!state.paused);
    CHECK(state.available);
    CHECK(state.session == &session);

    session.set_time_scale(2.0f);
    CHECK_NEAR(session.time_scale(), 2.0f, 1.0e-6f);
    session.play();
    CHECK(session.playing());
    session.pause();
    CHECK(session.paused());
    CHECK(state.paused);

    const f64 before_step = session.play_time();
    session.step();
    CHECK(session.paused());
    CHECK_NEAR(session.play_time(), before_step + 2.0 / 60.0, 1.0e-5);

    const f64 before_update = session.play_time();
    session.resume();
    CHECK(session.playing());
    session.update(0.5f);
    CHECK_NEAR(session.play_time(), before_update + 1.0, 1.0e-5);

    session.stop();
    CHECK(!session.active());
    CHECK(!state.playing);
    CHECK(!state.paused);
    CHECK_NEAR(session.play_time(), 0.0, 1.0e-9);

    // A time scale is clamped at zero instead of rewinding the play world.
    session.set_time_scale(-3.0f);
    CHECK_NEAR(session.time_scale(), 0.0f, 1.0e-6f);
}
