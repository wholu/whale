// Scoped transaction-buffer isolation for automation/editor tests.
// FScopedTestTransactionBuffer,


#include "AutomationTestSupport.h"
#include "whale/editor/UndoStack.h"

#include <memory>
#include <string>
#include <string_view>

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

TEST_CASE(automation_scoped_undo_preserves_user_undo_redo_and_generation) {
    editor::UndoStack user;
    int value = 0;
    user.record("user-a", [&value]() { value -= 1; }, [&value]() { value += 1; });
    value = 1;
    user.record("user-b", [&value]() { value -= 10; }, [&value]() { value += 10; });
    value = 11;
    REQUIRE(user.undo()); // user-b moves to the redo stack
    CHECK(value == 1);

    const usize undo_size = user.undo_size();
    const usize redo_size = user.redo_size();
    const u64 generation = user.generation();
    const std::string undo_name(user.undo_name());
    const std::string redo_name(user.redo_name());

    {
        editor::ScopedUndoIsolation scope(user);
        REQUIRE(scope.active());
        CHECK(scope.reason() == "active");
        scope.private_stack().record("test-op", []() {}, []() {});
        CHECK(scope.private_stack().undo_size() == 1u);
        REQUIRE(user.undo()); // hits the private buffer, not the user's entries
        CHECK(scope.private_stack().undo_size() == 0u);
        CHECK(scope.private_stack().redo_size() == 1u);
    }

    CHECK(user.undo_size() == undo_size);
    CHECK(user.redo_size() == redo_size);
    CHECK(user.generation() == generation);
    CHECK(std::string(user.undo_name()) == undo_name);
    CHECK(std::string(user.redo_name()) == redo_name);
    // The user's redo still replays after the private buffer was discarded.
    REQUIRE(user.redo());
    CHECK(value == 11);
}

TEST_CASE(automation_scoped_undo_routes_every_operation_into_the_private_buffer) {
    editor::UndoStack user;
    int user_calls = 0;
    user.record("user", [&user_calls]() { ++user_calls; }, [&user_calls]() { ++user_calls; });
    const u64 generation = user.generation();

    {
        editor::ScopedUndoIsolation scope(user);
        int calls = 0;
        scope.private_stack().record("private", [&calls]() { ++calls; }, [&calls]() { ++calls; });
        // Queries on the live stack resolve to the private buffer while active.
        CHECK(user.undo_name() == "private");
        // The private buffer starts at generation 0; one record brings it to 1.
        CHECK(user.generation() == scope.private_stack().generation());
        REQUIRE(user.undo());
        CHECK(calls == 1);
        CHECK(user_calls == 0);
        REQUIRE(user.redo());
        CHECK(calls == 2);
        CHECK(user_calls == 0);
        scope.private_stack().clear();
        CHECK(scope.private_stack().undo_size() == 0u);
        CHECK(scope.private_stack().redo_size() == 0u);
    }

    CHECK(user_calls == 0);
    CHECK(user.undo_size() == 1u);
    CHECK(user.undo_name() == "user");
    CHECK(user.generation() == generation);
}

TEST_CASE(automation_scoped_undo_early_release_drops_closures_and_is_idempotent) {
    editor::UndoStack user;
    int drops = 0;
    {
        editor::ScopedUndoIsolation scope(user);
        {
            auto token = std::shared_ptr<char>(new char(0), [&drops](char* value) {
                ++drops;
                delete value;
            });
            scope.private_stack().record("temp", [token]() {}, []() {});
            CHECK(drops == 0);
        }
        scope.release();
        CHECK(!scope.active());
        CHECK(scope.reason() == "released");
        CHECK(drops == 1); // the retained undo closure was discarded
        const u64 generation = user.generation();
        scope.release();
        CHECK(drops == 1);
        CHECK(user.generation() == generation);
        CHECK(user.undo_size() == 0u);
    }
    CHECK(drops == 1); // the destructor is a no-op after an early release
}

TEST_CASE(automation_scoped_undo_refuses_to_install_while_applying) {
    editor::UndoStack user;
    bool attempted = false;
    user.record("outer", [&]() {
        editor::ScopedUndoIsolation refused(user);
        attempted = true;
        CHECK(!refused.active());
        CHECK(refused.reason().find("applying") != std::string_view::npos);
    }, []() {});
    const u64 generation = user.generation();

    REQUIRE(user.undo());
    CHECK(attempted);
    CHECK(user.undo_size() == 0u);
    CHECK(user.redo_size() == 1u);
    CHECK(user.generation() == generation + 1);
}

TEST_CASE(automation_scoped_undo_nesting_restores_lifo_and_diagnoses_out_of_order) {
    editor::UndoStack user;
    user.record("user", []() {}, []() {});
    const u64 generation = user.generation();

    {
        editor::ScopedUndoIsolation outer(user);
        outer.private_stack().record("outer", []() {}, []() {});
        {
            editor::ScopedUndoIsolation inner(user);
            inner.private_stack().record("inner", []() {}, []() {});
            CHECK(user.undo_name() == "inner");
        }
        CHECK(user.undo_name() == "outer");
        CHECK(outer.active());
    }
    CHECK(user.undo_name() == "user");
    CHECK(user.generation() == generation);

    {
        editor::ScopedUndoIsolation first(user);
        editor::ScopedUndoIsolation second(user);
        first.release();
        CHECK(!first.active());
        CHECK(first.reason().find("out of order") != std::string_view::npos);
        CHECK(second.active());
        second.private_stack().record("after", []() {}, []() {});
        CHECK(user.undo_name() == "after");
        second.release();
        CHECK(second.reason() == "released");
    }
    CHECK(user.undo_name() == "user");
    CHECK(user.undo_size() == 1u);
    CHECK(user.generation() == generation);
}

TEST_CASE(automation_scoped_undo_clear_and_generation_rebase) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
    editor::UndoStack& user = session.undo_stack();
    user.record("user-edit", []() {}, []() {});
    const u64 generation = user.generation();
    // Adopt the user's generation as the external-edit baseline.
    REQUIRE(session.sync_external_edits());
    const u64 revision = session.revision();

    {
        auto scope = session.isolate_undo();
        REQUIRE(scope.active());
        // A real automation write records into the private buffer and calls
        // remember_undo_generation(), so the observed generation now tracks the
        // private buffer rather than the user's stack.
        Json create = Json::object();
        create.set("name", "IsolatedBox");
        create.set("revision", Json(session.revision()));
        const Json created = result_of(session, "entity.create", create);
        REQUIRE(created.is_object());
        CHECK(created.find("revision")->as_u64() == revision + 1);
        CHECK(scope.private_stack().undo_size() == 1u);
        // Queries on the live stack track the private buffer's generation while scoped.
        CHECK(user.generation() == scope.private_stack().generation());
        scope.private_stack().clear();
        CHECK(scope.private_stack().undo_size() == 0u);
        CHECK(scope.private_stack().redo_size() == 0u);
    }

    CHECK(user.generation() == generation);
    CHECK(user.undo_size() == 1u);
    CHECK(user.undo_name() == "user-edit");
    // Re-based on restore: the test-induced bump must not look like a human edit.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision + 1);
}

// Opt-in content detector
// ). While an undo closure applies or a session isolation guard owns
// a private buffer, any scene change is self-induced and must not bump. On
// restore the fingerprint is re-based onto the user's scene.
TEST_CASE(automation_external_content_is_suppressed_while_applying_or_isolated) {
    TempProject project;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching);
    REQUIRE(session.open_initial(nullptr));
    editor::UndoStack& undo = session.undo_stack();
    undo.record("baseline", []() {}, []() {});
    REQUIRE(session.sync_external_edits()); // adopt the user's generation
    const u64 revision = session.revision();

    // A direct mutation under an active isolation guard looks external by
    // content, but the guard suppresses detection entirely.
    {
        auto scope = session.isolate_undo();
        REQUIRE(scope.active());
        (void)session.scene().create_with_transform();
        CHECK(!session.sync_external_edits());
        CHECK(session.revision() == revision);
    }
    // On restore, the hook re-bases both baselines onto the user's scene.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision);

    // While an undo closure is applying, even a generation change plus a scene
    // mutation must not be reported as an external edit.
    bool saw_external = true;
    undo.record("applying-probe",
                [&]() {
                    (void)session.scene().create_with_transform();
                    saw_external = session.sync_external_edits();
                },
                []() {});
    REQUIRE(undo.undo());
    CHECK(!saw_external);
    CHECK(session.revision() == revision);
}

// Requirement 3: undo/redo restores also re-base the stored fingerprint, so a
// scene restored to a previously seen state is not mistaken for a new external
// edit at the next seam.
TEST_CASE(automation_external_content_fingerprint_rebases_after_undo_redo) {
    TempProject project;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching);
    REQUIRE(session.open_initial(nullptr));

    const u64 revision = session.revision();
    Json create = Json::object();
    create.set("revision", Json(revision));
    create.set("name", "Undo Baseline");
    REQUIRE(result_of(session, "entity.create", create).is_object());
    const u64 after_write = session.revision();

    Json undo_params = Json::object();
    undo_params.set("revision", Json(after_write));
    REQUIRE(result_of(session, "undo", undo_params).is_object());
    CHECK(session.revision() == after_write + 1u);
    // The restored scene is re-based; no second bump even though it may equal an
    // older state that was already fingerprinted.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == after_write + 1u);

    Json redo_params = Json::object();
    redo_params.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "redo", redo_params).is_object());
    const u64 after_redo = session.revision();
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == after_redo);
}
