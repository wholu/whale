// Property Matrix focus-reentry guard tests,

//
// Whale has no Slate inline rename editor or focus events. These cases drive
// the pure decision seam (begin_cell_edit plus the panel's headless `changed`
// helper) instead of faking a UI subsystem: ImGui's changed/deactivated arrival
// order is represented by explicit calls in frame order.

#include "whale/editor/EditorComponents.h"
#include "whale/editor/PropertyMatrix.h"
#include "whale/editor/PropertyMatrixPanel.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <array>
#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

void reset_reflection() {
    TypeRegistry& types = TypeRegistry::instance();
    types.clear();
    register_builtin_reflection(types);
}

u32 candidate_index(const PropertyMatrix& matrix, const char* name) {
    for (u32 index = 0; index < matrix.candidate_count(); ++index) {
        if (matrix.candidate(index).name == name) {
            return index;
        }
    }
    return PropertyMatrix::kInvalidRow;
}

u32 row_index_for(const PropertyMatrix& matrix, const char* name) {
    for (u32 index = 0; index < matrix.row_count(); ++index) {
        if (matrix.row(index).name == name) {
            return index;
        }
    }
    return PropertyMatrix::kInvalidRow;
}

Entity add_cell_entity(Scene& scene, const char* name, const Vec4& color, f32 roughness) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{name});
    scene.registry().emplace<EditorMaterialComponent>(entity);
    EditorMaterialComponent& material = scene.registry().get<EditorMaterialComponent>(entity);
    material.base_color = color;
    material.roughness = roughness;
    scene.transforms().set_local(entity, Vec3::zero(), Quat::identity(), Vec3::one());
    return entity;
}

template <typename T>
std::array<u8, sizeof(T)> snapshot(const T& value) {
    std::array<u8, sizeof(T)> bytes{};
    std::memcpy(bytes.data(), &value, bytes.size());
    return bytes;
}

template <typename T>
bool same_snapshot(const std::array<u8, sizeof(T)>& bytes, const T& value) {
    return std::memcmp(bytes.data(), &value, bytes.size()) == 0;
}

void check_color(const Vec4& actual, const Vec4& expected) {
    CHECK_NEAR(actual.x, expected.x, 1.0e-6f);
    CHECK_NEAR(actual.y, expected.y, 1.0e-6f);
    CHECK_NEAR(actual.z, expected.z, 1.0e-6f);
    CHECK_NEAR(actual.w, expected.w, 1.0e-6f);
}

struct Fixture {
    Scene scene;
    PropertyMatrix matrix;
    Entity entity_a = kInvalidEntity;
    Entity entity_b = kInvalidEntity;
    u32 color = PropertyMatrix::kInvalidRow;
    u32 roughness = PropertyMatrix::kInvalidRow;
    u32 row_a = PropertyMatrix::kInvalidRow;
    u32 row_b = PropertyMatrix::kInvalidRow;

    Fixture() {
        reset_reflection();
        entity_a = add_cell_entity(scene, "Cell A", {1.0f, 0.0f, 0.0f, 1.0f}, 0.10f);
        entity_b = add_cell_entity(scene, "Cell B", {0.0f, 1.0f, 0.0f, 1.0f}, 0.20f);
        const std::vector<Entity> selection{entity_a, entity_b};
        matrix = PropertyMatrix::build(scene.registry(), selection,
                                       type_id<EditorMaterialComponent>());
        color = candidate_index(matrix, "Base Color");
        roughness = candidate_index(matrix, "Roughness");
        row_a = row_index_for(matrix, "Cell A");
        row_b = row_index_for(matrix, "Cell B");
    }
};

// Saves and restores the process-wide switch/stats/observer around each case.
class ReentryGuard {
public:
    explicit ReentryGuard(bool enabled) : previous_(property_matrix_reentry_guard_enabled()) {
        reset_property_matrix_reentry_stats();
        set_property_matrix_reentry_guard(enabled);
    }
    ~ReentryGuard() {
        set_property_matrix_reentry_guard(previous_);
        reset_property_matrix_reentry_stats();
    }
    ReentryGuard(const ReentryGuard&) = delete;
    ReentryGuard& operator=(const ReentryGuard&) = delete;

private:
    bool previous_ = false;
};

int g_observer_calls = 0;
std::array<std::array<usize, 4>, 8> g_observer_args{};

void count_replacement(usize old_row, usize old_column, usize new_row, usize new_column) {
    if (g_observer_calls < static_cast<int>(g_observer_args.size())) {
        g_observer_args[static_cast<usize>(g_observer_calls)] = {old_row, old_column, new_row,
                                                                 new_column};
    }
    ++g_observer_calls;
}

} // namespace

TEST_CASE(property_matrix_reentry_gate_off_parity) {
    ReentryGuard guard(false);
    Fixture fixture;
    REQUIRE(fixture.matrix.valid());
    REQUIRE(fixture.matrix.editable());
    REQUIRE(fixture.color != PropertyMatrix::kInvalidRow);
    REQUIRE(fixture.roughness != PropertyMatrix::kInvalidRow);
    REQUIRE(fixture.row_a != PropertyMatrix::kInvalidRow);

    UndoStack undo;
    CHECK(static_cast<bool>(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color)));
    CHECK(fixture.matrix.editing());
    const Vec4 replacement{0.5f, 0.25f, 0.1f, 1.0f};
    CHECK(fixture.matrix.write_cell_value(fixture.matrix.candidate(fixture.color), &replacement) ==
          2);

    // Legacy behavior: any begin while an edit is live is a silent false,
    // including a same-cell focus regain and a stale different-cell begin.
    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::Refused);
    CHECK(fixture.matrix.begin_cell_edit(fixture.row_b, fixture.roughness) ==
          CellEditDecision::Refused);
    CHECK(fixture.matrix.edit_row() == fixture.row_a);
    CHECK(fixture.matrix.edit_column() == fixture.color);
    CHECK(undo.undo_size() == 0);

    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 1);
    CHECK(undo.undo_name() == "Set Base Color on 2 entities");
    check_color(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color,
                replacement);

    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 0);
    CHECK(stats.same_cell_reentries == 0);
    CHECK(stats.stale_replacements == 0);
    CHECK(stats.refusals == 0);
}

TEST_CASE(property_matrix_reentry_gated_same_cell_preserves_transaction) {
    ReentryGuard guard(true);
    Fixture fixture;
    UndoStack undo;
    const auto before =
        snapshot(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a));

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::Started);
    const Vec4 first{0.4f, 0.1f, 0.1f, 1.0f};
    CHECK(fixture.matrix.write_cell_value(fixture.matrix.candidate(fixture.color), &first) == 2);

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::ReenteredSame);
    CHECK(fixture.matrix.editing());
    CHECK(fixture.matrix.edit_row() == fixture.row_a);
    CHECK(fixture.matrix.edit_column() == fixture.color);
    CHECK(fixture.matrix.edit_target_count() == 2);
    CHECK(undo.undo_size() == 0);

    // The reentry wrote into the SAME transaction: the baseline still undoes
    // back to the original bytes, and the final value is the second write.
    const Vec4 second{0.8f, 0.2f, 0.3f, 1.0f};
    CHECK(fixture.matrix.write_cell_value(fixture.matrix.candidate(fixture.color), &second) == 2);
    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 1);
    check_color(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color,
                second);
    check_color(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_b).base_color,
                second);
    REQUIRE(undo.undo());
    CHECK(same_snapshot(before,
                        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a)));

    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 1);
    CHECK(stats.same_cell_reentries == 1);
    CHECK(stats.stale_replacements == 0);
    CHECK(stats.refusals == 0);
}

TEST_CASE(property_matrix_reentry_gated_stale_replacement_restores_baseline) {
    ReentryGuard guard(true);
    Fixture fixture;
    SceneDocument document(fixture.scene);
    UndoStack undo;
    const auto before_a =
        snapshot(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a));
    const auto before_b =
        snapshot(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_b));

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::Started);
    Vec4 partial{0.6f, 0.0f, 0.0f, 1.0f};
    CHECK(fixture.matrix.write_cell_lanes(fixture.matrix.candidate(fixture.color), 0x1u,
                                          &partial) == 2);
    CHECK(!same_snapshot(
        before_a, fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a)));

    // No deactivated arrived: the stale gesture is cancelled, not committed.
    CHECK(document.dirty() == false);
    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.roughness) ==
          CellEditDecision::ReplacedStale);
    CHECK(fixture.matrix.editing());
    CHECK(fixture.matrix.edit_row() == fixture.row_a);
    CHECK(fixture.matrix.edit_column() == fixture.roughness);
    CHECK(same_snapshot(before_a,
                        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a)));
    CHECK(same_snapshot(before_b,
                        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_b)));
    CHECK(undo.undo_size() == 0);
    CHECK(document.dirty() == false);

    const f32 new_roughness = 0.9f;
    CHECK(fixture.matrix.write_cell_value(fixture.matrix.candidate(fixture.roughness),
                                          &new_roughness) == 2);
    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 1);
    CHECK(undo.undo_name() == "Set Roughness on 2 entities");

    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 1);
    CHECK(stats.same_cell_reentries == 0);
    CHECK(stats.stale_replacements == 1);
    CHECK(stats.refusals == 0);
}

TEST_CASE(property_matrix_reentry_gated_refusal_preserves_state) {
    ReentryGuard guard(true);
    Fixture fixture;
    UndoStack undo;

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::Started);
    Vec4 partial{0.7f, 0.0f, 0.0f, 1.0f};
    CHECK(fixture.matrix.write_cell_lanes(fixture.matrix.candidate(fixture.color), 0x1u,
                                          &partial) == 2);
    const auto partial_bytes =
        snapshot(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a));

    // Invalid row/candidate refusals leave the live edit and its baseline alone.
    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, PropertyMatrix::kInvalidRow) ==
          CellEditDecision::Refused);
    CHECK(fixture.matrix.begin_cell_edit(PropertyMatrix::kInvalidRow, fixture.color) ==
          CellEditDecision::Refused);
    CHECK(fixture.matrix.editing());
    CHECK(fixture.matrix.edit_row() == fixture.row_a);
    CHECK(fixture.matrix.edit_column() == fixture.color);
    CHECK(same_snapshot(
        partial_bytes, fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a)));
    CHECK(undo.undo_size() == 0);
    CHECK(property_matrix_reentry_stats().refusals == 2);

    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 1);

    // A read-only matrix refuses without opening anything.
    {
        reset_reflection();
        Scene scene;
        const Entity readable = add_cell_entity(scene, "Has It", {}, 0.5f);
        const Entity missing = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(missing, NameComponent{"Missing"});
        const std::vector<Entity> selection{readable, missing};
        PropertyMatrix readonly =
            PropertyMatrix::build(scene.registry(), selection, type_id<EditorMaterialComponent>());
        REQUIRE(readonly.valid());
        CHECK(!readonly.editable());
        CHECK(readonly.begin_cell_edit(0, 0) == CellEditDecision::Refused);
        CHECK(!readonly.editing());
        CHECK(property_matrix_reentry_stats().refusals == 3);
    }

    // Empty targets: a cached has_component flag whose component disappeared
    // before bind() makes the target set empty.
    {
        Fixture empty;
        CHECK(empty.scene.registry().remove<EditorMaterialComponent>(empty.entity_a));
        CHECK(empty.scene.registry().remove<EditorMaterialComponent>(empty.entity_b));
        CHECK(empty.matrix.begin_cell_edit(empty.row_a, empty.color) ==
              CellEditDecision::Refused);
        CHECK(!empty.matrix.editing());
        CHECK(property_matrix_reentry_stats().refusals == 4);
    }

    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 1);
    CHECK(stats.same_cell_reentries == 0);
    CHECK(stats.stale_replacements == 0);
    CHECK(stats.refusals == 4);
}

TEST_CASE(property_matrix_reentry_panel_changed_deactivated_order) {
    ReentryGuard guard(true);
    Fixture fixture;
    SceneDocument document(fixture.scene);
    UndoStack undo;
    const PropertyInfo& color_property = fixture.matrix.candidate(fixture.color);
    const PropertyInfo& roughness_property = fixture.matrix.candidate(fixture.roughness);

    // Frame 1: `changed` on cell A before any `deactivated`.
    Vec4 scratch =
        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color;
    scratch.x = 0.7f;
    bool dirty = false;
    CHECK(editor::detail::apply_property_matrix_changed(fixture.matrix, undo, fixture.row_a, fixture.color,
                                                color_property, 0x1u, &scratch, dirty) ==
          CellEditDecision::Started);
    CHECK(dirty);
    document.mark_dirty();
    CHECK(undo.undo_size() == 0);

    // Frames 2 and 3: focus regains on the same cell still arrive as `changed`
    // before `deactivated`. They must reuse the one transaction.
    scratch = fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color;
    scratch.x = 0.8f;
    dirty = false;
    CHECK(editor::detail::apply_property_matrix_changed(fixture.matrix, undo, fixture.row_a, fixture.color,
                                                color_property, 0x1u, &scratch, dirty) ==
          CellEditDecision::ReenteredSame);
    CHECK(dirty);
    scratch = fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color;
    scratch.x = 0.9f;
    dirty = false;
    CHECK(editor::detail::apply_property_matrix_changed(fixture.matrix, undo, fixture.row_a, fixture.color,
                                                color_property, 0x1u, &scratch, dirty) ==
          CellEditDecision::ReenteredSame);
    CHECK(dirty);
    CHECK(undo.undo_size() == 0);
    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 1);
    CHECK_NEAR(
        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_a).base_color.x,
        0.9f, 1.0e-6f);

    // A different cell's `changed` arrives with no prior `deactivated`: the
    // stale partial edit is replaced without recording an undo entry.
    f32 roughness = 0.6f;
    dirty = false;
    CHECK(editor::detail::apply_property_matrix_changed(fixture.matrix, undo, fixture.row_a,
                                                fixture.roughness, roughness_property, 0x1u,
                                                &roughness, dirty) == CellEditDecision::Started);
    CHECK(dirty);
    CHECK(undo.undo_size() == 1);

    Vec4 other =
        fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_b).base_color;
    other.y = 0.3f;
    dirty = false;
    CHECK(editor::detail::apply_property_matrix_changed(fixture.matrix, undo, fixture.row_b, fixture.color,
                                                color_property, 0x2u, &other, dirty) ==
          CellEditDecision::ReplacedStale);
    CHECK(dirty);
    CHECK(undo.undo_size() == 1);
    CHECK_NEAR(fixture.scene.registry().get<EditorMaterialComponent>(fixture.entity_b).roughness,
               0.2f, 1.0e-6f); // stale roughness write rolled back
    CHECK(fixture.matrix.edit_row() == fixture.row_b);
    CHECK(fixture.matrix.edit_column() == fixture.color);
    REQUIRE(fixture.matrix.finish_cell_edit(undo));
    CHECK(undo.undo_size() == 2);

    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 2);
    CHECK(stats.same_cell_reentries == 2);
    CHECK(stats.stale_replacements == 1);
    CHECK(stats.refusals == 0);
}

TEST_CASE(property_matrix_reentry_observer_and_reset) {
    ReentryGuard guard(true);
    Fixture fixture;
    UndoStack undo;
    g_observer_calls = 0;
    g_observer_args = {};
    set_property_matrix_reentry_observer(&count_replacement);
    CHECK(property_matrix_reentry_observer() == &count_replacement);

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::Started);
    const Vec4 first{0.3f, 0.2f, 0.1f, 1.0f};
    CHECK(fixture.matrix.write_cell_value(fixture.matrix.candidate(fixture.color), &first) == 2);
    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.color) ==
          CellEditDecision::ReenteredSame);
    CHECK(g_observer_calls == 0);

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_a, fixture.roughness) ==
          CellEditDecision::ReplacedStale);
    CHECK(g_observer_calls == 1);
    CHECK(g_observer_args[0][0] == fixture.row_a);
    CHECK(g_observer_args[0][1] == fixture.color);
    CHECK(g_observer_args[0][2] == fixture.row_a);
    CHECK(g_observer_args[0][3] == fixture.roughness);

    CHECK(fixture.matrix.begin_cell_edit(fixture.row_b, fixture.roughness) ==
          CellEditDecision::ReplacedStale);
    CHECK(g_observer_calls == 2);
    CHECK(g_observer_args[1][0] == fixture.row_a);
    CHECK(g_observer_args[1][1] == fixture.roughness);
    CHECK(g_observer_args[1][2] == fixture.row_b);
    CHECK(g_observer_args[1][3] == fixture.roughness);
    CHECK(property_matrix_reentry_stats().stale_replacements == 2);

    reset_property_matrix_reentry_stats();
    const PropertyMatrixReentryStats& stats = property_matrix_reentry_stats();
    CHECK(stats.started == 0);
    CHECK(stats.same_cell_reentries == 0);
    CHECK(stats.stale_replacements == 0);
    CHECK(stats.refusals == 0);
    CHECK(property_matrix_reentry_observer() == nullptr);
    CHECK(g_observer_calls == 2); // reset does not retroactively un-fire episodes
    fixture.matrix.cancel_cell_edit();
}
