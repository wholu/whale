#include "AutomationTestSupport.h"

#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/Selection.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include <filesystem>
#include <fstream>
#include <string>

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

namespace {

struct AttachedEditor {
    Scene scene;
    editor::SceneDocument document{scene};
    editor::UndoStack undo;
    editor::Selection selection;
    editor::PlayState play_state;
    editor::PlaySession play{scene, play_state};

    AttachedEditor() {
        const Entity box = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(box, NameComponent{"Box"});
        scene.transforms().set_local(box, Vec3{0.0f, 1.0f, 0.0f}, Quat::identity(), Vec3::one());
    }
};

CaptureDisposition write_test_capture(const std::filesystem::path& path, CaptureCompletion& completion,
                                      std::string& error) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    static constexpr unsigned char kPngSignature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    file.write(reinterpret_cast<const char*>(kPngSignature), sizeof(kPngSignature));
    file.close();
    if (!file) {
        error = "cannot write the capture fixture";
        return CaptureDisposition::Failed;
    }
    completion.width = 1280;
    completion.height = 720;
    completion.bytes = sizeof(kPngSignature);
    return CaptureDisposition::Captured;
}

AutomationBindings make_bindings(AttachedEditor& editor) {
    AutomationBindings bindings;
    bindings.scene = &editor.scene;
    bindings.document = &editor.document;
    bindings.undo = &editor.undo;
    bindings.selection = &editor.selection;
    bindings.play = &editor.play;
    bindings.capture = write_test_capture;
    return bindings;
}

} // namespace

TEST_CASE(automation_attached_session_shares_editor_state) {
    TempProject project;
    AttachedEditor editor;
    AutomationSession session(make_config(project, true), make_bindings(editor));

    CHECK(session.attached());
    CHECK(&session.scene() == &editor.scene);
    CHECK(&session.document() == &editor.document);
    CHECK(&session.undo_stack() == &editor.undo);
    CHECK(&session.selection() == &editor.selection);
    CHECK(session.play_session() == &editor.play);
    CHECK(session.revision() == 1u);

    const Json state = result_of(session, "pie.state");
    REQUIRE(state.is_object());
    CHECK(state.find("available")->as_bool());
    CHECK(state.find("status")->as_string() == "stopped");

    Json create = Json::object();
    create.set("revision", Json(1));
    create.set("name", "From MCP");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    CHECK(created.find("revision")->as_u64() == 2u);
    CHECK(editor.document.dirty());
    CHECK(editor.undo.undo_size() == 1u);

    // A human inspector edit records on the shared stack. The automation
    // revision only moves when the frame hook observes the generation change.
    editor.undo.record("Human Rename", []() {}, []() {});
    CHECK(session.sync_external_edits());
    CHECK(session.revision() == 3u);
    CHECK(!session.sync_external_edits());

    Json stale = Json::object();
    stale.set("revision", Json(2));
    stale.set("name", "Stale Write");
    CHECK(error_code(invoke(session, "entity.create", stale)) == "conflict");

    Json current = Json::object();
    current.set("revision", Json(3));
    current.set("name", "After Human Edit");
    const Json applied = result_of(session, "entity.create", current);
    REQUIRE(applied.is_object());
    CHECK(applied.find("revision")->as_u64() == 4u);
}

TEST_CASE(automation_pie_state_machine_capture_and_edits) {
    TempProject project;
    AttachedEditor editor;
    AutomationSession session(make_config(project, true), make_bindings(editor));

    Json play = Json::object();
    play.set("revision", Json(1));
    const Json playing = result_of(session, "pie.play", play);
    REQUIRE(playing.is_object());
    CHECK(playing.find("status")->as_string() == "playing");
    CHECK(playing.find("applied")->as_bool());
    CHECK(editor.play.playing());
    CHECK(playing.find("revision")->as_u64() == 2u);
    CHECK(session.revision() == 2u);

    Json step = Json::object();
    step.set("revision", Json(session.revision()));
    const Json stepped = result_of(session, "pie.step", step);
    REQUIRE(stepped.is_object());
    CHECK(stepped.find("status")->as_string() == "paused");
    CHECK(stepped.find("play_time")->as_number() > 0.0);
    CHECK(editor.play.paused());
    CHECK(stepped.find("revision")->as_u64() == 3u);

    Json escape = Json::object();
    escape.set("revision", Json(session.revision()));
    escape.set("path", "../escape.png");
    CHECK(error_code(invoke(session, "pie.capture", escape)) == "invalid_path");

    Json protected_path = Json::object();
    protected_path.set("revision", Json(session.revision()));
    protected_path.set("path", "assets/shot.png");
    CHECK(error_code(invoke(session, "pie.capture", protected_path)) == "read_only_path");

    Json wrong_extension = Json::object();
    wrong_extension.set("revision", Json(session.revision()));
    wrong_extension.set("path", "captures/shot.jpg");
    CHECK(error_code(invoke(session, "pie.capture", wrong_extension)) == "invalid_path");

    Json capture = Json::object();
    capture.set("revision", Json(session.revision()));
    capture.set("path", "captures/frame.png");
    const Json captured = result_of(session, "pie.capture", capture);
    REQUIRE(captured.is_object());
    CHECK(captured.find("captured")->as_bool());
    CHECK(captured.find("path")->as_string() == "captures/frame.png");
    CHECK(std::filesystem::exists(project.root / "captures/frame.png"));

    const Json resource = result_of(session, "pie.capture.read");
    REQUIRE(resource.is_object());
    CHECK(resource.find("encoding")->as_string() == "base64");
    CHECK(resource.find("size")->as_u64() == 8u);
    CHECK(!resource.find("data")->as_string().empty());

    Json stop = Json::object();
    stop.set("revision", Json(session.revision()));
    const Json stopped = result_of(session, "pie.stop", stop);
    REQUIRE(stopped.is_object());
    CHECK(stopped.find("status")->as_string() == "stopped");
    CHECK(stopped.find("applied")->as_bool());
    CHECK(!editor.play.active());
    CHECK(stopped.find("revision")->as_u64() == 4u);
    CHECK(session.revision() == 4u);

    // A write while paused stops PIE first, then applies to the authored
    // document and records one ordinary undo entry.
    Json resume = Json::object();
    resume.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "pie.play", resume).is_object());
    CHECK(editor.play.playing());

    // A write while PIE is active is rejected without touching the session.
    const Entity box = editor.scene.registry().entities()[0];
    Json update = Json::object();
    update.set("revision", Json(session.revision()));
    update.set("entity", Json(box));
    update.set("name", "Paused Edit");
    const Json blocked = invoke(session, "entity.update", update);
    CHECK(error_code(blocked) == "pie_active");
    CHECK(editor.play.playing());

    // Selection is part of the same authored-write contract.
    Json select = Json::object();
    select.set("revision", Json(session.revision()));
    Json ids = Json::array();
    ids.push(Json(box));
    select.set("entities", ids);
    CHECK(error_code(invoke(session, "selection.set", select)) == "pie_active");
    CHECK(editor.play.playing());

    Json stop_play = Json::object();
    stop_play.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "pie.stop", stop_play).is_object());
    CHECK(!editor.play.active());

    update.set("revision", Json(session.revision()));
    const Json updated = result_of(session, "entity.update", update);
    REQUIRE(updated.is_object());
    CHECK(updated.find("revision")->as_u64() == 7u);
    CHECK(editor.undo.undo_size() == 1u);

    Json undo_params = Json::object();
    undo_params.set("revision", Json(session.revision()));
    const Json undone = result_of(session, "undo", undo_params);
    REQUIRE(undone.is_object());
    CHECK(undone.find("revision")->as_u64() == 8u);
}

TEST_CASE(automation_headless_session_has_no_pie_or_capture) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));
    CHECK(!session.attached());

    const Json state = result_of(session, "pie.state");
    REQUIRE(state.is_object());
    CHECK(!state.find("available")->as_bool());
    CHECK(state.find("status")->as_string() == "unavailable");

    Json play = Json::object();
    play.set("revision", Json(1));
    CHECK(error_code(invoke(session, "pie.play", play)) == "pie_unavailable");

    Json capture = Json::object();
    capture.set("revision", Json(1));
    CHECK(error_code(invoke(session, "pie.capture", capture)) == "capture_unavailable");

    // The headless scene path keeps working unchanged.
    Json create = Json::object();
    create.set("revision", Json(1));
    create.set("name", "Headless Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    CHECK(created.find("revision")->as_u64() == 2u);
}

TEST_CASE(automation_live_endpoint_pie_lifecycle_over_socket) {
    TempProject project;
    AttachedEditor editor;
    AutomationSession session(make_config(project, true), make_bindings(editor));

    ServerOptions options;
    options.port = 0;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 5000, &error));

    const Json state = call_line(client, request_line(make_request("pie.state")));
    REQUIRE(state.is_object());
    CHECK(state.find("result")->find("available")->as_bool());

    Json play = Json::object();
    play.set("revision", Json(1));
    const Json playing = call_line(client, request_line(make_request("pie.play", play)));
    REQUIRE(playing.is_object());
    CHECK(playing.find("result")->find("status")->as_string() == "playing");
    u64 revision = playing.find("result")->find("revision")->as_u64();

    Json step = Json::object();
    step.set("revision", Json(revision));
    const Json stepped = call_line(client, request_line(make_request("pie.step", step)));
    REQUIRE(stepped.is_object());
    CHECK(stepped.find("result")->find("status")->as_string() == "paused");
    revision = stepped.find("result")->find("revision")->as_u64();

    Json capture = Json::object();
    capture.set("revision", Json(revision));
    capture.set("path", "captures/socket.png");
    const Json captured = call_line(client, request_line(make_request("pie.capture", capture)));
    REQUIRE(captured.is_object());
    CHECK(captured.find("result")->find("captured")->as_bool());

    Json stop = Json::object();
    stop.set("revision", Json(revision));
    const Json stopped = call_line(client, request_line(make_request("pie.stop", stop)));
    REQUIRE(stopped.is_object());
    CHECK(stopped.find("result")->find("status")->as_string() == "stopped");

    running.stop.store(true);
    if (running.pump_thread.joinable()) {
        running.pump_thread.join();
    }
    running.server.stop();
    CHECK(running.server.pending() == 0u);
}

TEST_CASE(automation_scene_open_is_a_gated_write) {
    TempProject project;
    AttachedEditor editor;

    // Read-only endpoint: opening replaces the live document, so it is a write.
    AutomationSession read_only(make_config(project, false), make_bindings(editor));
    Json open = Json::object();
    open.set("path", "scenes/base.whalescene");
    open.set("force", true);
    CHECK(error_code(invoke(read_only, "scene.open", open)) == "forbidden");

    AutomationSession writable(make_config(project, true), make_bindings(editor));
    Json no_revision = Json::object();
    no_revision.set("path", "scenes/base.whalescene");
    CHECK(error_code(invoke(writable, "scene.open", no_revision)) == "invalid_argument");

    Json stale = Json::object();
    stale.set("path", "scenes/base.whalescene");
    stale.set("revision", Json(999));
    CHECK(error_code(invoke(writable, "scene.open", stale)) == "conflict");

    Json fresh = Json::object();
    fresh.set("path", "scenes/base.whalescene");
    fresh.set("revision", Json(writable.revision()));
    fresh.set("force", true);
    const Json result = result_of(writable, "scene.open", fresh);
    REQUIRE(result.is_object());
    CHECK(result.find("revision")->as_u64() == writable.revision());
}

TEST_CASE(automation_pie_control_honors_dry_run_and_bumps_revision) {
    TempProject project;
    AttachedEditor editor;
    AutomationSession session(make_config(project, true), make_bindings(editor));

    Json probe = Json::object();
    probe.set("revision", Json(session.revision()));
    probe.set("dry_run", Json(true));
    const Json dry = result_of(session, "pie.play", probe);
    REQUIRE(dry.is_object());
    CHECK(!dry.find("applied")->as_bool());
    CHECK(dry.find("dry_run")->as_bool());
    CHECK(editor.play.status() == editor::PlayStatus::Stopped);
    CHECK(session.revision() == 1u);

    // A real control changes what scene reads report, so the revision advances.
    Json play = Json::object();
    play.set("revision", Json(session.revision()));
    const Json started = result_of(session, "pie.play", play);
    REQUIRE(started.is_object());
    CHECK(started.find("applied")->as_bool());
    CHECK(editor.play.status() == editor::PlayStatus::Playing);
    CHECK(session.revision() == 2u);

    Json step = Json::object();
    step.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "pie.step", step).is_object());
    CHECK(session.revision() == 3u);

    Json stop = Json::object();
    stop.set("revision", Json(session.revision()));
    REQUIRE(result_of(session, "pie.stop", stop).is_object());
    CHECK(session.revision() == 4u);
    CHECK(editor.play.status() == editor::PlayStatus::Stopped);
}

// Opt-in external-change detection,
// ). Whale has no config/INI watcher, so these tests
// drive the content-hash decision contract directly through the frame seam.

TEST_CASE(automation_external_content_edit_is_detected_and_checkpointed) {
    TempProject project;
    AttachedEditor editor;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching, make_bindings(editor));

    const u64 revision = session.revision();
    const auto before_snapshot = session.snapshot_at(revision);
    REQUIRE(before_snapshot.has_value());
    const std::string before = *before_snapshot;

    // A direct scene mutation records no undo entry, so v1's generation
    // pre-check cannot observe it at all.
    const Entity box = editor.scene.registry().entities()[0];
    editor.scene.registry().get<NameComponent>(box).name = "Externally Renamed";

    CHECK(session.sync_external_edits());
    CHECK(session.revision() == revision + 1u);
    // bump_revision() checkpoints fresh JSON for the new revision; the prior
    // revision's snapshot is retained unchanged (derived-state rebuild).
    CHECK(session.snapshot_at(revision) == before);
    CHECK(session.snapshot_at(session.revision()) == editor.document.snapshot());

    // Detection refreshed the stored fingerprint immediately: no second bump.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision + 1u);
}

TEST_CASE(automation_external_content_burst_coalesces_into_one_bump) {
    TempProject project;
    AttachedEditor editor;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching, make_bindings(editor));

    const u64 revision = session.revision();
    const Entity box = editor.scene.registry().entities()[0];
    // Two external mutations before a single frame seam.
    editor.scene.registry().get<NameComponent>(box).name = "Burst One";
    editor.scene.transforms().set_local(box, Vec3{4.0f, 5.0f, 6.0f}, Quat::identity(), Vec3::one());

    CHECK(session.sync_external_edits());
    CHECK(session.revision() == revision + 1u); // exactly one bump for the burst
    // The stored fingerprint is the final snapshot, so the next seam is quiet.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision + 1u);
}

TEST_CASE(automation_own_write_does_not_look_like_external_content_edit) {
    TempProject project;
    AttachedEditor editor;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching, make_bindings(editor));

    const u64 revision = session.revision();
    Json create = Json::object();
    create.set("revision", Json(revision));
    create.set("name", "Own Write Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    CHECK(created.find("revision")->as_u64() == revision + 1u);
    // The write's own record()/remember_undo_generation() re-based both baselines.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision + 1u);

    // A separate human history change still bumps exactly once via the fast path.
    editor.undo.record("Human Rename", []() {}, []() {});
    CHECK(session.sync_external_edits());
    CHECK(session.revision() == revision + 2u);
    CHECK(!session.sync_external_edits());
}

TEST_CASE(automation_external_content_detector_is_opt_in) {
    TempProject project;
    AttachedEditor editor;
    AutomationConfig config = make_config(project, true);
    CHECK(!config.watch_external_content_edits); // default OFF, v1 behavior
    AutomationSession session(config, make_bindings(editor));

    const u64 revision = session.revision();
    const Entity box = editor.scene.registry().entities()[0];
    editor.scene.registry().get<NameComponent>(box).name = "Invisible To V1";
    // No fingerprint is computed: a direct mutation is invisible, as in v1.
    CHECK(!session.sync_external_edits());
    CHECK(session.revision() == revision);
    // The generation path is unchanged when the opt-in is off.
    editor.undo.record("Human", []() {}, []() {});
    CHECK(session.sync_external_edits());
    CHECK(session.revision() == revision + 1u);
}

TEST_CASE(automation_external_content_bump_drives_write_conflict) {
    TempProject project;
    AttachedEditor editor;
    AutomationConfig watching = make_config(project, true);
    watching.watch_external_content_edits = true;
    AutomationSession session(watching, make_bindings(editor));

    const u64 old_revision = session.revision();
    const Entity box = editor.scene.registry().entities()[0];
    editor.scene.registry().get<NameComponent>(box).name = "External Before Write";
    REQUIRE(session.sync_external_edits());
    const u64 new_revision = session.revision();
    REQUIRE(new_revision == old_revision + 1u);

    Json stale = Json::object();
    stale.set("revision", Json(old_revision));
    stale.set("name", "Stale Write");
    CHECK(error_code(invoke(session, "entity.create", stale)) == "conflict");

    Json fresh = Json::object();
    fresh.set("revision", Json(new_revision));
    fresh.set("name", "Fresh Write");
    const Json applied = result_of(session, "entity.create", fresh);
    REQUIRE(applied.is_object());
    CHECK(applied.find("revision")->as_u64() == new_revision + 1u);
}
