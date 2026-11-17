// Shared rename policy, from commit

// default OFF. Every case restores the previous switch state on scope exit, so
// neither these cases nor any other test can leak the setting.

#include "whale/core/NameValidation.h"

#include "../automation/AutomationTestSupport.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <string>
#include <string_view>
#include <utility>

using namespace whale;
using namespace whale::editor;
using namespace whale::automation;
using namespace automation_test;

namespace {

// Local editor fixture reusing the Scene / SceneDocument / UndoStack /
// SceneSnapshotHistory layout from tests/unit/editor/test_prefab_delete_guard.cpp.
struct RenameFixture {
    Scene scene;
    SceneDocument document{scene};
    UndoStack undo;
    SceneSnapshotHistory history{document, undo};
    Entity entity = kInvalidEntity;

    RenameFixture() {
        entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity, NameComponent{"Old"});
        document.mark_clean();
    }

    [[nodiscard]] std::string name() const {
        const NameComponent* component = scene.registry().try_get<NameComponent>(entity);
        return component == nullptr ? std::string() : component->name;
    }
};

// The inspector seam: InputText has already written `proposed` into the component
// and deactivation commits it. This drives exactly the same core::commit_rename
// helper as InspectorPanel::draw_name; only the borrowed owner differs (the panel
// borrows its EditorContext, this test borrows the fixture).
bool ui_commit_rename(RenameFixture& fixture, std::string_view proposed) {
    NameComponent* component = fixture.scene.registry().try_get<NameComponent>(fixture.entity);
    const std::string before = component->name;
    std::string detail;
    return core::commit_rename(
        before, proposed,
        [component](std::string_view value) { component->name = std::string(value); },
        [component, &before]() { component->name = before; },
        [&fixture](std::string_view old_value, std::string_view accepted) {
            const std::string old_name(old_value);
            const std::string after(accepted);
            fixture.undo.record("Rename", [&fixture, old_name]() {
                if (NameComponent* name =
                        fixture.scene.registry().try_get<NameComponent>(fixture.entity)) {
                    name->name = old_name;
                }
            }, [&fixture, after]() {
                if (NameComponent* name =
                        fixture.scene.registry().try_get<NameComponent>(fixture.entity)) {
                    name->name = after;
                }
            });
        },
        [&fixture]() { fixture.document.mark_dirty(); },
        &detail);
}

class ValidationGuard {
public:
    explicit ValidationGuard(bool enabled) : previous_(core::name_validation_enabled()) {
        core::set_name_validation_enabled(enabled);
    }
    ~ValidationGuard() { core::set_name_validation_enabled(previous_); }
    ValidationGuard(const ValidationGuard&) = delete;
    ValidationGuard& operator=(const ValidationGuard&) = delete;

private:
    bool previous_;
};

// Local automation fixture reusing automation_test's TempProject / config /
// invoke helpers, with a committed "Old" name to rename.
struct AutomationFixture {
    TempProject project;
    AutomationSession session{make_config(project, true)};
    Entity entity = kInvalidEntity;

    AutomationFixture() {
        if (!session.open_initial(nullptr)) {
            return;
        }
        Json create = Json::object();
        create.set("revision", Json(1));
        create.set("name", "Old");
        const Json created = result_of(session, "entity.create", create);
        if (!created.is_object()) {
            return;
        }
        entity = created.find("entity")->as_u32();
    }

    [[nodiscard]] std::string name() const {
        const NameComponent* component =
            session.scene().registry().try_get<NameComponent>(entity);
        return component == nullptr ? std::string() : component->name;
    }

    // top_level=true goes through entity.update (set_entity_fields), false through
    // component.set -> apply_component_fields. Both are entity-update write paths.
    [[nodiscard]] Json write_name(std::string_view value, bool top_level) {
        Json params = Json::object();
        params.set("revision", Json(static_cast<i64>(session.revision())));
        params.set("entity", Json(entity));
        if (top_level) {
            params.set("name", std::string(value));
            return invoke(session, "entity.update", params);
        }
        params.set("component", "NameComponent");
        Json name_value = Json::object();
        name_value.set("name", std::string(value));
        params.set("value", std::move(name_value));
        return invoke(session, "component.set", params);
    }
};

} // namespace

TEST_CASE(name_validation_empty_rejected_at_both_entry_points) {
    // Assert the shipped default before this case enables the guard.
    CHECK(!core::name_validation_enabled());
    ValidationGuard guard(true);
    CHECK(core::name_validation_enabled());

    RenameFixture ui;
    REQUIRE(ui.entity != kInvalidEntity);
    CHECK(!ui_commit_rename(ui, ""));
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.undo_size() == 0u);
    CHECK(ui.undo.generation() == 0u);
    CHECK(!ui.document.dirty());

    AutomationFixture api;
    REQUIRE(api.entity != kInvalidEntity);
    const bool dirty_before = api.session.document().dirty();
    const Json response = api.write_name("", true);
    CHECK(error_code(response) == "invalid_argument");
    CHECK(error_field(response) == "name");
    CHECK(api.name() == "Old");
    CHECK(api.session.document().dirty() == dirty_before);

    // Default-off parity: the historical automation gate already rejected empty.
    {
        ValidationGuard legacy(false);
        CHECK(!core::name_validation_enabled());
        const Json off_response = api.write_name("", true);
        CHECK(error_code(off_response) == "invalid_argument");
        CHECK(error_field(off_response) == "name");
        CHECK(api.name() == "Old");
    }
}

TEST_CASE(name_validation_length_boundary_at_ui_seam) {
    ValidationGuard guard(true);
    RenameFixture ui;
    REQUIRE(ui.entity != kInvalidEntity);

    CHECK(!ui_commit_rename(ui, "a\nb"));
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.undo_size() == 0u);

    const std::string too_long(257u, 'x');
    CHECK(!ui_commit_rename(ui, too_long));
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.undo_size() == 0u);

    const std::string exact(256u, 'y');
    CHECK(ui_commit_rename(ui, exact));
    CHECK(ui.name() == exact);
    CHECK(ui.undo.undo_size() == 1u);
    CHECK(ui.document.dirty());

    AutomationFixture api;
    REQUIRE(api.entity != kInvalidEntity);
    const Json response = api.write_name(too_long, true);
    CHECK(error_code(response) == "invalid_argument");
    CHECK(error_field(response) == "name");
    CHECK(api.name() == "Old");
}

TEST_CASE(name_validation_reserved_none_rejected_at_both_entry_points) {
    ValidationGuard guard(true);

    RenameFixture ui;
    REQUIRE(ui.entity != kInvalidEntity);
    CHECK(!ui_commit_rename(ui, core::kReservedNoneName));
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.undo_size() == 0u);
    CHECK(!ui.document.dirty());

    AutomationFixture api;
    REQUIRE(api.entity != kInvalidEntity);
    const bool dirty_before = api.session.document().dirty();
    const Json top_level = api.write_name("None", true);
    CHECK(error_code(top_level) == "invalid_argument");
    CHECK(error_field(top_level) == "name");
    CHECK(api.name() == "Old");
    CHECK(api.session.document().dirty() == dirty_before);

    const Json component = api.write_name("None", false);
    CHECK(error_code(component) == "invalid_argument");
    CHECK(error_field(component) == "name");
    CHECK(api.name() == "Old");

    // Default-off parity: "None" was an ordinary name before this opt-in guard.
    {
        ValidationGuard legacy(false);
        RenameFixture legacy_ui;
        CHECK(ui_commit_rename(legacy_ui, "None"));
        CHECK(legacy_ui.name() == "None");
        CHECK(legacy_ui.undo.undo_size() == 1u);
        const Json legacy_update = api.write_name("None", true);
        CHECK(legacy_update.is_object());
        CHECK(api.name() == "None");
    }
}

TEST_CASE(name_validation_refusal_is_a_true_no_op) {
    ValidationGuard guard(true);
    RenameFixture ui;
    REQUIRE(ui.entity != kInvalidEntity);

    const std::string with_control("Bad\x01Name");
    CHECK(!ui_commit_rename(ui, with_control));
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.undo_size() == 0u);
    CHECK(ui.undo.generation() == 0u);
    CHECK(!ui.document.dirty());

    // A refused rename must not disturb an existing history either.
    CHECK(ui_commit_rename(ui, "Kept"));
    CHECK(ui.undo.undo_size() == 1u);
    CHECK(!ui_commit_rename(ui, with_control));
    CHECK(ui.name() == "Kept");
    CHECK(ui.undo.undo_size() == 1u);
    CHECK(ui.undo.undo_name() == "Rename");
    CHECK(ui.document.dirty());

    // Default-off parity: the inspector historically accepted every string.
    {
        ValidationGuard legacy(false);
        RenameFixture legacy_ui;
        CHECK(ui_commit_rename(legacy_ui, with_control));
        CHECK(legacy_ui.name() == with_control);
        CHECK(legacy_ui.undo.undo_size() == 1u);
    }
}

TEST_CASE(name_validation_accepted_rename_records_exactly_one_undo_entry) {
    ValidationGuard guard(true);
    RenameFixture ui;
    REQUIRE(ui.entity != kInvalidEntity);

    CHECK(ui_commit_rename(ui, "Fresh"));
    CHECK(ui.undo.undo_size() == 1u);
    CHECK(ui.undo.redo_size() == 0u);
    CHECK(ui.undo.undo_name() == "Rename");
    CHECK(ui.document.dirty());

    REQUIRE(ui.undo.undo());
    CHECK(ui.name() == "Old");
    CHECK(ui.undo.can_redo());
    CHECK(ui.undo.redo_name() == "Rename");
    REQUIRE(ui.undo.redo());
    CHECK(ui.name() == "Fresh");
    CHECK(ui.undo.undo_size() == 1u);
}

TEST_CASE(name_validation_direct_set_rejects_bad_string) {
    ValidationGuard guard(true);
    std::string detail;

    CHECK(!core::validate_rename("None", detail));
    CHECK(!detail.empty());
    CHECK(core::validate_rename("Ordinary", detail));
    CHECK(!core::name_allowed("a\nb", detail));
    CHECK(!core::name_allowed(std::string(257u, 'z'), detail));

    AutomationFixture api;
    REQUIRE(api.entity != kInvalidEntity);
    const Json top_level = api.write_name("None", true);
    CHECK(error_code(top_level) == "invalid_argument");
    CHECK(error_field(top_level) == "name");
    const Json direct_set = api.write_name("", false);
    CHECK(error_code(direct_set) == "invalid_argument");
    CHECK(error_field(direct_set) == "name");
    CHECK(api.name() == "Old");
}
