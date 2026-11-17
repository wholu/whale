#include "AutomationTestSupport.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

namespace {

// The switch is process-wide; every test restores the previous value so no
// other test in the binary inherits strict validation.
struct StrictIntegerGuard {
    bool previous;

    explicit StrictIntegerGuard(bool enabled) : previous(strict_integer_validation_enabled()) {
        set_strict_integer_validation(enabled);
    }
    ~StrictIntegerGuard() { set_strict_integer_validation(previous); }
    StrictIntegerGuard(const StrictIntegerGuard&) = delete;
    StrictIntegerGuard& operator=(const StrictIntegerGuard&) = delete;
};

struct CountingHandler {
    int calls = 0;
    u64 value = 0;

    void operator()(u64 decoded) noexcept {
        ++calls;
        value = decoded;
    }
};

i64 response_error_number(const Json& response) {
    const Json* error = response.find("error");
    if (error == nullptr) {
        return 0;
    }
    const Json* numeric = error->find("code");
    return numeric == nullptr ? 0 : numeric->as_i64();
}

} // namespace

TEST_CASE(automation_json_roundtrip) {
    Json value = Json::object();
    value.set("text", "line\n\"quote\" caf\u00e9");
    value.set("integer", Json(static_cast<i64>(-42)));
    value.set("real", Json(1.5));
    value.set("flag", Json(true));
    Json array = Json::array();
    array.push(Json(1));
    array.push(Json(2));
    value.set("array", std::move(array));

    std::string error;
    const Json parsed = Json::parse(value.dump(), &error);
    CHECK(error.empty());
    CHECK(parsed == value);
    CHECK(parsed.find("integer")->as_i64() == -42);
    CHECK_NEAR(parsed.find("real")->as_number(), 1.5, 1.0e-9);

    const Json escaped = Json::parse("\"\\u00e9\\n\"", &error);
    CHECK(error.empty());
    CHECK(escaped.as_string() == "é\n");

    (void)Json::parse("{", &error);
    CHECK(!error.empty());
    (void)Json::parse("1 2", &error);
    CHECK(!error.empty());

    // Exactly 2^64 must not cast to u64; a double conversion would otherwise
    // pass an out-of-range guard and invoke undefined behaviour.
    const Json too_large = Json::parse("18446744073709551616", &error);
    CHECK(error.empty());
    CHECK(too_large.as_u64(77u) == 77u);
    const Json max_u64 = Json::parse("18446744073709551615", &error);
    CHECK(error.empty());
    CHECK(max_u64.as_u64(0u) == 0u); // stored as a double; must not fabricate 2^64
}

TEST_CASE(automation_protocol_auth_and_errors) {
    TempProject project;
    AutomationSession session(make_config(project));
    REQUIRE(session.open_initial(nullptr));

    const Json unauthorized = invoke(session, "revision", Json::object(), "");
    CHECK(error_code(unauthorized) == "unauthorized");

    const Json wrong_token = invoke(session, "revision", Json::object(), "wrong");
    CHECK(error_code(wrong_token) == "unauthorized");

    const Json revision = result_of(session, "revision");
    REQUIRE(revision.is_object());
    CHECK(revision.find("revision")->as_u64() >= 1u);

    const Json unknown = invoke(session, "no.such.method");
    CHECK(error_code(unknown) == "method_not_found");

    Json bad_params = Json::object();
    bad_params.set("params", "not-an-object");
    bad_params.set("method", "revision");
    bad_params.set("id", 1);
    bad_params.set("token", "test-token");
    Json bad_params_response;
    REQUIRE(session.handle_request(bad_params, bad_params_response));
    CHECK(error_code(bad_params_response) == "invalid_params");

    const std::string parse_error = session.handle_line("not json");
    std::string parse_message;
    const Json parsed_error = Json::parse(parse_error, &parse_message);
    CHECK(parse_message.empty());
    CHECK(error_code(parsed_error) == "parse_error");

    Json notification = make_request("revision");
    notification.as_object().erase(std::remove_if(notification.as_object().begin(),
                                                  notification.as_object().end(),
                                                  [](const auto& entry) { return entry.first == "id"; }),
                                   notification.as_object().end());
    Json notification_response;
    CHECK(!session.handle_request(notification, notification_response));
}

TEST_CASE(automation_capabilities_lists_tools) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    const Json capabilities = result_of(session, "automation.capabilities");
    REQUIRE(capabilities.is_object());
    CHECK(capabilities.find("protocol")->as_string() == "whale.automation/1");
    CHECK(capabilities.find("write_enabled")->as_bool());
    const Json* tools = capabilities.find("tools");
    REQUIRE(tools != nullptr);
    REQUIRE(tools->is_array());
    CHECK(tools->as_array().size() >= 20u);

    bool saw_write = false;
    bool saw_read = false;
    for (const Json& tool : tools->as_array()) {
        if (tool.find("name")->as_string() == "entity.create") {
            saw_write = tool.find("write")->as_bool();
        }
        if (tool.find("name")->as_string() == "scene.snapshot") {
            saw_read = !tool.find("write")->as_bool();
        }
    }
    CHECK(saw_write);
    CHECK(saw_read);
}

TEST_CASE(automation_write_requires_flag) {
    TempProject project;
    AutomationSession session(make_config(project, false));
    REQUIRE(session.open_initial(nullptr));

    Json params = Json::object();
    params.set("revision", Json(1));
    params.set("name", "Box");
    const Json response = invoke(session, "entity.create", params);
    CHECK(error_code(response) == "forbidden");
    CHECK(session.scene().registry().live_count() == 0u);

    const Json capabilities = result_of(session, "automation.capabilities");
    CHECK(!capabilities.find("write_enabled")->as_bool());
}

TEST_CASE(automation_revision_snapshot_history) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(1));
    create.set("name", "Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    CHECK(created.find("revision")->as_u64() == 2u);

    Json snapshot_current = Json::object();
    snapshot_current.set("revision", Json(2));
    const Json current = result_of(session, "scene.snapshot", snapshot_current);
    REQUIRE(current.is_object());
    CHECK(current.find("snapshot")->find("entities")->as_array().size() == 1u);

    Json snapshot_old = Json::object();
    snapshot_old.set("revision", Json(1));
    const Json old = result_of(session, "scene.snapshot", snapshot_old);
    REQUIRE(old.is_object());
    CHECK(old.find("snapshot")->find("entities")->as_array().empty());

    Json snapshot_missing = Json::object();
    snapshot_missing.set("revision", Json(0));
    const Json missing = invoke(session, "scene.snapshot", snapshot_missing);
    CHECK(error_code(missing) == "revision_unavailable");
}

TEST_CASE(automation_path_containment) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json open_outside = Json::object();
    open_outside.set("path", "../escape.whalescene");
    open_outside.set("revision", Json(session.revision()));
    CHECK(error_code(invoke(session, "scene.open", open_outside)) == "invalid_path");

    Json open_absolute = Json::object();
    open_absolute.set("path", "C:/Windows/win.ini");
    open_absolute.set("force", Json(true));
    open_absolute.set("revision", Json(session.revision()));
    CHECK(error_code(invoke(session, "scene.open", open_absolute)) == "invalid_path");

    Json save_assets = Json::object();
    save_assets.set("revision", Json(1));
    save_assets.set("path", "assets/scene.whalescene");
    CHECK(error_code(invoke(session, "scene.save", save_assets)) == "read_only_path");

    Json save_outside = Json::object();
    save_outside.set("revision", Json(1));
    save_outside.set("path", "../../escape.whalescene");
    CHECK(error_code(invoke(session, "scene.save", save_outside)) == "invalid_path");

    Json validate_outside = Json::object();
    validate_outside.set("path", "C:/Windows/win.ini");
    CHECK(error_code(invoke(session, "asset.validate", validate_outside)) == "invalid_path");

    CHECK(!std::filesystem::exists(project.root / "assets" / "scene.whalescene"));
}

TEST_CASE(automation_scene_save_refuses_to_overwrite_non_scene) {
    TempProject project;
    // The forged file passes the extension rule; the overwrite guard is the
    // full parse inside SceneDocument::save_as.
    std::string forged = "{\"note\": \"mentions format and whalescene tokens\", ";
    forged += std::string(600, 'x');
    forged += "}";
    project.write_file("scenes/forged.whalescene", forged);

    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json save = Json::object();
    save.set("revision", Json(session.revision()));
    save.set("path", "scenes/forged.whalescene");
    const Json refused = invoke(session, "scene.save", save);
    CHECK(error_code(refused) == "io_error");
    const Json* error = refused.find("error");
    REQUIRE(error != nullptr);
    const Json* message = error->find("message");
    REQUIRE(message != nullptr);
    CHECK(message->as_string().find("not an whalescene") != std::string::npos);

    // The refused save leaves the forged file byte-for-byte untouched.
    CHECK(project.read_file("scenes/forged.whalescene") == forged);
}

TEST_CASE(automation_invalid_component_and_nan_rejected) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(1));
    create.set("name", "Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const Entity entity = created.find("entity")->as_u32();

    Json position = Json::array();
    position.push(Json(1.0));
    position.push(Json(std::numeric_limits<double>::quiet_NaN()));
    position.push(Json(3.0));
    Json value = Json::object();
    value.set("position", std::move(position));
    Json set_nan = Json::object();
    set_nan.set("revision", Json(2));
    set_nan.set("entity", Json(entity));
    set_nan.set("component", "TransformComponent");
    set_nan.set("value", std::move(value));
    const Json nan_response = invoke(session, "component.set", set_nan);
    CHECK(error_code(nan_response) == "invalid_argument");
    CHECK(error_field(nan_response) == "position");

    Json zero_rotation = Json::array();
    zero_rotation.push(Json(0.0));
    zero_rotation.push(Json(0.0));
    zero_rotation.push(Json(0.0));
    zero_rotation.push(Json(0.0));
    Json rotation_value = Json::object();
    rotation_value.set("rotation", std::move(zero_rotation));
    Json set_rotation = Json::object();
    set_rotation.set("revision", Json(2));
    set_rotation.set("entity", Json(entity));
    set_rotation.set("component", "TransformComponent");
    set_rotation.set("value", std::move(rotation_value));
    CHECK(error_field(invoke(session, "component.set", set_rotation)) == "rotation");

    Json unknown_value = Json::object();
    unknown_value.set("teleport", Json(true));
    Json set_unknown = Json::object();
    set_unknown.set("revision", Json(2));
    set_unknown.set("entity", Json(entity));
    set_unknown.set("component", "TransformComponent");
    set_unknown.set("value", std::move(unknown_value));
    CHECK(error_code(invoke(session, "component.set", set_unknown)) == "unknown_field");

    Json set_component = Json::object();
    set_component.set("revision", Json(2));
    set_component.set("entity", Json(entity));
    set_component.set("component", "NoSuchComponent");
    set_component.set("value", Json::object());
    CHECK(error_code(invoke(session, "component.set", set_component)) == "unsupported_component");

    Json getter = Json::object();
    getter.set("entity", Json(entity));
    getter.set("component", "TransformComponent");
    const Json unchanged = result_of(session, "component.get", getter);
    REQUIRE(unchanged.is_object());
    CHECK(unchanged.find("value")->find("position")->as_array()[1].as_number() == 0.0);
    CHECK(session.revision() == 2u);
}

TEST_CASE(automation_open_dirty_guard) {
    TempProject project;
    AutomationConfig config = make_config(project, true);
    config.scene_path = "scenes/base.whalescene";
    AutomationSession session(std::move(config));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(1));
    create.set("name", "Box");
    REQUIRE(result_of(session, "entity.create", create).is_object());
    CHECK(session.document().dirty());

    Json open = Json::object();
    open.set("path", "scenes/base.whalescene");
    open.set("revision", Json(session.revision()));
    CHECK(error_code(invoke(session, "scene.open", open)) == "dirty_document");

    open.set("force", Json(true));
    const Json opened = result_of(session, "scene.open", open);
    REQUIRE(opened.is_object());
    CHECK(opened.find("entity_count")->as_u64() == 0u);
    CHECK(!session.document().dirty());
}

TEST_CASE(automation_revision_must_be_an_integer) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    // JSON numbers are doubles; 1.5 must not truncate to revision 1 and pass the
    // conflict gate.
    Json write = Json::object();
    write.set("revision", Json(1.5));
    write.set("name", "Fractional");
    CHECK(error_code(invoke(session, "entity.create", write)) == "invalid_argument");

    write.set("revision", Json(0));
    CHECK(error_code(invoke(session, "entity.create", write)) == "invalid_argument");

    write.set("revision", Json(session.revision()));
    CHECK(result_of(session, "entity.create", write).is_object());
}

TEST_CASE(automation_entity_ids_must_be_integers) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(session.revision()));
    create.set("name", "Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const u32 entity = created.find("entity")->as_u32();

    Json update = Json::object();
    update.set("revision", Json(session.revision()));
    update.set("entity", Json(static_cast<f64>(entity) + 0.5));
    update.set("name", "Fractional");
    CHECK(error_code(invoke(session, "entity.update", update)) == "invalid_argument");

    Json erase = Json::object();
    erase.set("revision", Json(session.revision()));
    erase.set("entity", Json(static_cast<f64>(entity) + 0.5));
    CHECK(error_code(invoke(session, "entity.delete", erase)) == "invalid_argument");
}

TEST_CASE(automation_entity_ids_must_be_integers_everywhere) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(session.revision()));
    create.set("name", "Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const u32 entity = created.find("entity")->as_u32();
    const f64 fractional = static_cast<f64>(entity) + 0.5;

    // Every handler that takes an entity id parses it as an integer; a fractional value must not
    // truncate to a real id.
    const auto rejected = [&](const char* method, Json params) {
        params.set("revision", Json(session.revision()));
        params.set("entity", Json(fractional));
        return error_code(invoke(session, method, params)) == "invalid_argument";
    };

    CHECK(rejected("component.get", Json::object()));
    Json set = Json::object();
    set.set("component", "TransformComponent");
    set.set("value", Json::object());
    CHECK(rejected("component.set", set));
    CHECK(rejected("light.update", Json::object()));
    CHECK(rejected("material.assign", Json::object()));

    Json selection = Json::object();
    Json ids = Json::array();
    ids.push(Json(fractional));
    selection.set("entities", ids);
    selection.set("revision", Json(session.revision()));
    CHECK(error_code(invoke(session, "selection.set", selection)) == "invalid_argument");
}

TEST_CASE(automation_selection_active_may_be_cleared) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    Json create = Json::object();
    create.set("revision", Json(session.revision()));
    create.set("name", "Box");
    const Json created = result_of(session, "entity.create", create);
    REQUIRE(created.is_object());
    const u32 entity = created.find("entity")->as_u32();

    Json params = Json::object();
    params.set("revision", Json(session.revision()));
    Json ids = Json::array();
    ids.push(Json(entity));
    params.set("entities", ids);
    // 0 is kInvalidEntity. For a non-empty selection, Selection::add makes the last selected
    // entity active; the parser accepts 0 rather than treating it as a bad id.
    params.set("active", Json(0));
    const Json applied = result_of(session, "selection.set", params);
    REQUIRE(applied.is_object());
    CHECK(session.selection().active() == entity);
    REQUIRE(session.selection().entities().size() == 1u);
    CHECK(session.selection().entities()[0] == entity);

    // An empty selection with active 0 clears both the list and the active entity.
    Json cleared_params = Json::object();
    cleared_params.set("revision", Json(session.revision()));
    cleared_params.set("entities", Json::array());
    cleared_params.set("active", Json(0));
    REQUIRE(result_of(session, "selection.set", cleared_params).is_object());
    CHECK(session.selection().entities().empty());
    CHECK(session.selection().active() == 0u);

    // A fractional active id must not truncate to the entity id.
    params.set("revision", Json(session.revision()));
    params.set("active", Json(static_cast<f64>(entity) + 0.5));
    CHECK(error_code(invoke(session, "selection.set", params)) == "invalid_argument");
}

TEST_CASE(automation_strict_integer_default_off_parity) {
    const StrictIntegerGuard guard(false);
    CHECK(!strict_integer_validation_enabled());

    CountingHandler handler;
    std::vector<IntegerDiagnostic> diagnostics;
    // v1 never rejected this: the raw decode is handed to the handler before
    // the extraction site applies its own narrowing/clamping.
    const Json value = Json::parse("3e9");
    (void)validate_integer_argument(value, IntegerFieldSpec::u64("limit"), handler, diagnostics);
    CHECK(handler.calls == 1);
    CHECK(handler.value == 3000000000ull);
    CHECK(diagnostics.empty());

    TempProject project;
    AutomationSession session(make_config(project));
    REQUIRE(session.open_initial(nullptr));
    Json params = Json::object();
    params.set("limit", Json(3000000000.0));
    const Json accepted = invoke(session, "entity.list", params);
    CHECK(accepted.find("error") == nullptr);
    CHECK(accepted.find("result") != nullptr);
}

TEST_CASE(automation_strict_integer_u32_rejection) {
    const StrictIntegerGuard guard(true);
    CHECK(strict_integer_validation_enabled());

    CountingHandler handler;
    std::vector<IntegerDiagnostic> diagnostics;
    // 3e9 fits u32; use a value above u32::max so the type-range check fires.
    const Json value = Json::parse("5000000000");
    (void)validate_integer_argument(value, IntegerFieldSpec::u32("limit"), handler, diagnostics);
    CHECK(handler.calls == 0);
    REQUIRE(diagnostics.size() == 1u);
    CHECK(diagnostics[0].field == "limit");
    CHECK(diagnostics[0].kind == "u32");
    CHECK(diagnostics[0].path == "limit");
    const Json diagnostic = diagnostics[0].to_json();
    CHECK(diagnostic.find("field")->as_string() == "limit");
    CHECK(diagnostic.find("kind")->as_string() == "u32");

    TempProject project;
    AutomationSession session(make_config(project));
    REQUIRE(session.open_initial(nullptr));
    const u64 revision_before = session.revision();
    Json params = Json::object();
    params.set("lines", Json(5000000000.0)); // log.tail/lines is u32
    const Json rejected = invoke(session, "log.tail", params);
    CHECK(response_error_number(rejected) == -32000);
    CHECK(error_code(rejected) == "out_of_bounds");
    CHECK(error_field(rejected) == "lines");
    CHECK(rejected.find("result") == nullptr); // the handler never ran
    CHECK(session.revision() == revision_before);
}

TEST_CASE(automation_strict_integer_u32_boundary) {
    const StrictIntegerGuard guard(true);

    CountingHandler accepted;
    std::vector<IntegerDiagnostic> accepted_diagnostics;
    (void)validate_integer_argument(Json(4294967295.0), IntegerFieldSpec::u32("limit"), accepted,
                                    accepted_diagnostics);
    CHECK(accepted.calls == 1);
    CHECK(accepted.value == 4294967295ull);
    CHECK(accepted_diagnostics.empty());

    CountingHandler rejected;
    std::vector<IntegerDiagnostic> rejected_diagnostics;
    (void)validate_integer_argument(Json(4294967296.0), IntegerFieldSpec::u32("limit"), rejected,
                                    rejected_diagnostics);
    CHECK(rejected.calls == 0);
    REQUIRE(rejected_diagnostics.size() == 1u);
    CHECK(rejected_diagnostics[0].field == "limit");
    CHECK(rejected_diagnostics[0].message.find("u32") != std::string::npos);
}

TEST_CASE(automation_strict_integer_fractional_truncates) {
    const StrictIntegerGuard guard(true);

    CountingHandler handler;
    std::vector<IntegerDiagnostic> diagnostics;

    // truncated integer; it is not an out-of-bounds diagnostic.
    (void)validate_integer_argument(Json::parse("1.9"), IntegerFieldSpec::u32("limit"), handler,
                                    diagnostics);
    CHECK(handler.calls == 1);
    CHECK(handler.value == 1ull);
    CHECK(diagnostics.empty());

    // A numeric string is not accepted at this boundary even when it looks
    // like an integer.
    CountingHandler string_handler;
    std::vector<IntegerDiagnostic> string_diagnostics;
    (void)validate_integer_argument(Json("1"), IntegerFieldSpec::u32("limit"), string_handler,
                                    string_diagnostics);
    CHECK(string_handler.calls == 0);
    REQUIRE(string_diagnostics.size() == 1u);
    CHECK(string_diagnostics[0].message.find("JSON number") != std::string::npos);
}

TEST_CASE(automation_strict_integer_array_element_path) {
    const StrictIntegerGuard guard(true);

    Json params = Json::object();
    Json ids = Json::array();
    ids.push(Json(1));
    ids.push(Json(5000000000.0));
    params.set("ids", std::move(ids));

    const std::vector<IntegerFieldSpec> specs = {IntegerFieldSpec::u32("ids[]")};
    const std::vector<IntegerDiagnostic> diagnostics = validate_integer_arguments(params, specs);
    REQUIRE(diagnostics.size() == 1u);
    CHECK(diagnostics[0].path == "ids[1]");
    CHECK(diagnostics[0].field == "ids");
    CHECK(diagnostics[0].kind == "u32");

    CountingHandler handler;
    std::vector<IntegerDiagnostic> one_shot;
    const Json::Array& array = params.find("ids")->as_array();
    (void)validate_integer_argument(array[1], IntegerFieldSpec::u32("ids[1]"), handler, one_shot);
    CHECK(handler.calls == 0);
    REQUIRE(one_shot.size() == 1u);
    CHECK(one_shot[0].path == "ids[1]");

    TempProject project;
    AutomationSession session(make_config(project));
    REQUIRE(session.open_initial(nullptr));
    const u64 revision_before = session.revision();
    Json selection = Json::object();
    selection.set("revision", Json(revision_before));
    Json entities = Json::array();
    entities.push(Json(1));
    entities.push(Json(5000000000.0));
    selection.set("entities", std::move(entities));
    const Json rejected = invoke(session, "selection.set", selection);
    CHECK(error_code(rejected) == "out_of_bounds");
    CHECK(session.revision() == revision_before);
    CHECK(session.selection().entities().empty());
    const Json* error = rejected.find("error");
    REQUIRE(error != nullptr);
    const Json* data = error->find("data");
    REQUIRE(data != nullptr);
    const Json* emitted = data->find("diagnostics");
    REQUIRE(emitted != nullptr);
    REQUIRE(emitted->is_array());
    REQUIRE(emitted->as_array().size() == 1u);
    CHECK(emitted->as_array()[0].find("path")->as_string() == "entities[1]");
}

TEST_CASE(automation_strict_integer_declared_bounds_and_u64_identity) {
    const StrictIntegerGuard guard(true);

    // Declared bounds win over the type range as the effective contract, and
    // their numbers are what the diagnostic reports.
    const IntegerFieldSpec bounded = IntegerFieldSpec::u32("count").bounded(0, 10);
    CountingHandler handler;
    std::vector<IntegerDiagnostic> diagnostics;
    (void)validate_integer_argument(Json(3000000000.0), bounded, handler, diagnostics);
    CHECK(handler.calls == 0);
    REQUIRE(diagnostics.size() == 1u);
    CHECK(diagnostics[0].message.find("from 0 to 10") != std::string::npos);

    // 2^63 is above i64::max; the existing as_u64 decode keeps it exact.
    CountingHandler wide;
    std::vector<IntegerDiagnostic> wide_diagnostics;
    const Json exact = Json::parse("9223372036854775808");
    (void)validate_integer_argument(exact, IntegerFieldSpec::u64("bytes"), wide, wide_diagnostics);
    CHECK(wide.calls == 1);
    CHECK(wide.value == 9223372036854775808ull);
    CHECK(wide_diagnostics.empty());
}
