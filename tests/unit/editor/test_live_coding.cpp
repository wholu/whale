// E8 live coding: edit -> dotnet build -> collectible ALC swap in the editor,
// plus the native hot-restart fallback.

#include "whale/editor/EditorLiveCoding.h"
#include "whale/editor/LiveCoding.h"
#include "whale/editor/PlaySession.h"
#include "whale/math/Quat.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"
#include "test_paths.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef WHALE_LIVE_CODING_TEST_PROJECT
#error "WHALE_LIVE_CODING_TEST_PROJECT must point at LiveCodingScript.csproj"
#endif

#ifndef WHALE_LIVE_CODING_TEST_DIR
#error "WHALE_LIVE_CODING_TEST_DIR must point at a writable test directory"
#endif

#ifndef WHALE_LIVE_CODING_TEST_DOTNET
#error "WHALE_LIVE_CODING_TEST_DOTNET must point at the dotnet host"
#endif

#ifndef WHALE_LIVE_CODING_TEST_GAMEPLAY_DIR
#error "WHALE_LIVE_CODING_TEST_GAMEPLAY_DIR must point at managed/Gameplay"
#endif

#ifndef WHALE_GAMEPLAY_TEST_BOOTSTRAP
#error "WHALE_GAMEPLAY_TEST_BOOTSTRAP must point at Whale.Gameplay.dll"
#endif

#ifndef WHALE_GAMEPLAY_TEST_RUNTIMECONFIG
#error "WHALE_GAMEPLAY_TEST_RUNTIMECONFIG must point at Whale.Gameplay.runtimeconfig.json"
#endif

using namespace whale;
using namespace whale::editor;

namespace {

constexpr const char* kScriptType = "LiveCodingScript.LiveBehaviour, LiveCodingScript";

std::filesystem::path fresh_directory(const char* name) {
    const std::filesystem::path directory =
        test::absolute_path(WHALE_LIVE_CODING_TEST_DIR) / name;
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    std::filesystem::create_directories(directory, error);
    return directory;
}

bool write_text(const std::filesystem::path& path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

// The stale-output guard is opt-in and default-off. Restore the caller's value
// on scope exit so an early REQUIRE cannot leak a gate into another case.
struct StaleOutputGateGuard {
    explicit StaleOutputGateGuard(LiveCodingConfig& config, bool enabled = true)
        : config_(&config), previous_(config.stale_output_guard) {
        config_->stale_output_guard = enabled;
    }
    ~StaleOutputGateGuard() { config_->stale_output_guard = previous_; }
    StaleOutputGateGuard(const StaleOutputGateGuard&) = delete;
    StaleOutputGateGuard& operator=(const StaleOutputGateGuard&) = delete;

private:
    LiveCodingConfig* config_;
    bool previous_;
};

std::filesystem::path copy_project(const std::filesystem::path& directory) {
    const std::filesystem::path project = directory / "LiveCodingScript.csproj";
    std::error_code error;
    std::filesystem::copy_file(test::absolute_path(WHALE_LIVE_CODING_TEST_PROJECT), project,
                               std::filesystem::copy_options::overwrite_existing, error);
    if (error) {
        std::printf("    failed to copy fixture project: %s\n", error.message().c_str());
    }
    return project;
}

LiveCodingConfig make_build_config(const std::filesystem::path& directory) {
    LiveCodingConfig config;
    config.project = directory / "LiveCodingScript.csproj";
    config.output_directory = directory / "bin";
    config.intermediate_directory = directory / "obj";
    config.assembly = config.output_directory / "LiveCodingScript.dll";
    config.dotnet = WHALE_LIVE_CODING_TEST_DOTNET;
    config.properties.push_back(std::string("WhaleGameplayDir=") +
                                test::absolute_string(WHALE_LIVE_CODING_TEST_GAMEPLAY_DIR));
    config.source_directory = directory;
    config.debounce_seconds = 0.2;
    return config;
}

// Variant 1: OnCreate authors Y=1 and OnUpdate climbs in Y.
constexpr const char* kSourceV1 = R"(using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace LiveCodingScript;

public sealed class LiveBehaviour : GameBehaviour
{
    public override void OnCreate(CreateContext context)
    {
        context.Transform.Position = new Vec3(0.0f, 1.0f, 0.0f);
    }

    public override void OnUpdate(UpdateContext context)
    {
        Vec3 position = context.Transform.Position;
        context.Transform.Position = new Vec3(position.X, position.Y + context.DeltaTime, position.Z);
    }
}
)";

// Variant 2: only Y differs, so X/Z and rotation prove native state survived.
constexpr const char* kSourceV2 = R"(using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace LiveCodingScript;

public sealed class LiveBehaviour : GameBehaviour
{
    public override void OnCreate(CreateContext context)
    {
        context.Transform.Position = new Vec3(context.Transform.Position.X, 2.0f,
                                              context.Transform.Position.Z);
    }

    public override void OnUpdate(UpdateContext context)
    {
        // No motion in variant 2.
    }
}
)";

constexpr const char* kBrokenSource = R"(using Whale.Gameplay;
using Whale.Scripting.Generated;

namespace LiveCodingScript;

public sealed class LiveBehaviour : GameBehaviour
{
    public override void OnUpdate(UpdateContext context)
    {
        this is not C#;
    }
}
)";

struct SceneFixture {
    Scene scene;
    Entity entity = kInvalidEntity;

    SceneFixture() {
        entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity, NameComponent{"LiveCube"});
        scene.transforms().set_local(entity, Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(), Vec3{1.0f, 1.0f, 1.0f});
        scene.transforms().resolve_all();
    }
};

TransformComponent& transform_of(Scene& scene, Entity entity) {
    return scene.registry().get<TransformComponent>(entity);
}

bool contains(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(live_coding_reports_roslyn_diagnostics) {
    const std::filesystem::path directory = fresh_directory("diagnostics");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kBrokenSource));

    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(make_build_config(directory), error));

    CHECK(!service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Failed);
    CHECK(service.has_errors());
    CHECK(!service.diagnostics().empty());
    CHECK(contains(service.compiler_output(), "error"));

    bool saw_roslyn_error = false;
    for (const CompileDiagnostic& diagnostic : service.diagnostics()) {
        if (diagnostic.error && diagnostic.code.rfind("CS", 0) == 0) {
            saw_roslyn_error = true;
            CHECK(diagnostic.line > 0);
            CHECK(contains(diagnostic.file.filename().string(), "Behaviour.cs"));
        }
    }
    CHECK(saw_roslyn_error);
    CHECK(!service.take_result().has_value());
}

TEST_CASE(live_coding_native_change_requires_restart) {
    const std::filesystem::path directory = fresh_directory("native");
    REQUIRE(copy_project(directory) != std::filesystem::path{});

    const std::filesystem::path native = directory / "NativeNote.cpp";
    REQUIRE(write_text(native, "int one = 1;\n"));

    LiveCodingConfig config = make_build_config(directory);
    config.native_sources.push_back(native);
    config.sources.clear();
    config.auto_compile = false;

    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));

    CHECK(!service.poll(0.0, error));
    CHECK(!service.restart_required());

    REQUIRE(write_text(native, "int two = 2;\nint three = 3;\n"));
    CHECK(service.poll(1.0, error));
    CHECK(service.restart_required());
    CHECK(service.status() == LiveCodingStatus::RestartRequired);
    CHECK(service.restart_source() == native);
    CHECK(contains(service.restart_reason(), "NativeNote.cpp"));
    CHECK(contains(service.status_line(), "restart required"));

    service.clear_restart_required();
    CHECK(!service.restart_required());
    CHECK(service.status() == LiveCodingStatus::Idle);
}

TEST_CASE(live_coding_native_restart_plan_is_testable) {
    const NativeRestartPlan plan = make_native_restart_plan(
        "C:/Program Files/whale/whale_editor.exe", {"--frame", "2"}, "C:/work tree");
    CHECK(plan.valid());
    CHECK(contains(plan.command_line(), "\"C:/Program Files/whale/whale_editor.exe\""));
    CHECK(contains(plan.command_line(), "\"--frame\" \"2\""));

    const std::filesystem::path directory = fresh_directory("restart");
    REQUIRE(copy_project(directory) != std::filesystem::path{});

    SceneFixture fixture;
    PlayState state;
    PlaySession play(fixture.scene, state);

    EditorLiveCodingConfig config;
    config.build = make_build_config(directory);
    config.restart_plan = plan;
    bool launched = false;
    NativeRestartPlan launched_plan;
    config.restart_launcher = [&](const NativeRestartPlan& candidate, std::string& launch_error) {
        launched = true;
        launched_plan = candidate;
        launch_error.clear();
        return true;
    };

    EditorLiveCoding live;
    std::string error;
    REQUIRE(live.configure(config, play, error));
    REQUIRE(live.restart_native(error));
    CHECK(launched);
    CHECK(launched_plan.executable == plan.executable);
    CHECK(launched_plan.arguments == plan.arguments);
    CHECK(live.take_restart_request());
    CHECK(!live.take_restart_request());
}

TEST_CASE(editor_live_coding_swaps_script_and_preserves_entity) {
    const std::filesystem::path directory = fresh_directory("swap");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));

    SceneFixture fixture;
    PlayState state;
    PlaySession play(fixture.scene, state);

    EditorLiveCodingConfig config;
    config.build = make_build_config(directory);
    config.bootstrap_assembly = test::absolute_path(WHALE_GAMEPLAY_TEST_BOOTSTRAP);
    config.runtime_config = test::absolute_path(WHALE_GAMEPLAY_TEST_RUNTIMECONFIG);
    config.script_type = kScriptType;
    config.restart_plan =
        make_native_restart_plan("whale_editor.exe", {}, std::filesystem::current_path());

    EditorLiveCoding live;
    std::string error;
    REQUIRE(live.configure(config, play, error));

    // The first build is explicit (the Scripts > Compile action).
    REQUIRE(live.compile_now(error));
    CHECK(live.service().status() == LiveCodingStatus::Succeeded);
    CHECK(std::filesystem::exists(live.service().assembly()));

    play.play();
    REQUIRE(play.active());
    const Entity play_entity = play.play_entity(fixture.entity);
    REQUIRE(play_entity != kInvalidEntity);

    live.poll(0.0, fixture.entity);
    play.update(0.0f);
    REQUIRE(live.runtime_active());
    CHECK_NEAR(transform_of(*play.play_scene(), play_entity).local.position.y, 1.0f, 0.001f);

    play.update(0.5f);
    CHECK_NEAR(transform_of(*play.play_scene(), play_entity).local.position.y, 1.5f, 0.001f);

    const Quat authored_rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.7f);
    Transform authored = transform_of(*play.play_scene(), play_entity).local;
    authored.position = Vec3{0.25f, 1.5f, 0.75f};
    authored.rotation = authored_rotation;
    play.play_scene()->transforms().set_local(play_entity, authored);

    // Edit in the "editor": rewrite the source and let the watcher drive a
    // debounced background build, exactly as the editor frame loop does.
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV2));
    live.poll(2.0, fixture.entity);
    live.poll(2.4, fixture.entity); // debounce elapsed -> async build starts
    REQUIRE(live.service().wait(180.0, error));
    CHECK(live.service().status() == LiveCodingStatus::Succeeded);
    CHECK(live.service().diagnostics().empty());

    // Publish the build; the next play tick commits the pending generation.
    live.poll(3.0, fixture.entity);
    play.update(0.0f);

    CHECK(live.runtime_active());
    const TransformComponent& after = transform_of(*play.play_scene(), play_entity);
    CHECK_NEAR(after.local.position.y, 2.0f, 0.001f);
    CHECK_NEAR(after.local.position.x, 0.25f, 0.001f);
    CHECK_NEAR(after.local.position.z, 0.75f, 0.001f);
    CHECK_NEAR(after.local.rotation.y, authored_rotation.y, 0.0001f);
    CHECK_NEAR(after.local.rotation.w, authored_rotation.w, 0.0001f);
    CHECK(!live.reload_log().empty());
    CHECK(contains(live.reload_log().back(), "hot reload"));
    CHECK(live.service().successful_builds() >= 2);

    // Stopping PIE releases the ALC before the play scene is destroyed.
    play.stop();
    CHECK(!live.runtime_active());

    // Authoring state in the edit world was restored, not replaced by the swap.
    CHECK(fixture.scene.registry().valid(fixture.entity));
    CHECK_NEAR(transform_of(fixture.scene, fixture.entity).local.position.y, 0.0f, 0.001f);
}


// the opt-in guard off, the v1 path must still call an unchanged assembly
// "up to date", publish no result, and leave every new counter at zero.
TEST_CASE(live_coding_stale_output_gate_off_parity) {
    const std::filesystem::path directory = fresh_directory("stale_gate_off");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));

    LiveCodingConfig config = make_build_config(directory);
    StaleOutputGateGuard gate(config, false);
    CHECK(!config.stale_output_guard);

    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    REQUIRE(service.take_result().has_value());

    // No watched-source edit: the stale fixture is still reported UpToDate.
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::UpToDate);
    CHECK(!service.take_result().has_value());
    CHECK(service.forced_rebuilds() == 0);
    CHECK(service.silent_up_to_date_drops() == 0);
    CHECK(service.cleanup_refusals() == 0);
}

// A failed build does not bless its source stamp. A later edit must be
// detected, force one clean rebuild, and publish a fresh serial.
TEST_CASE(live_coding_stale_output_forces_rebuild_after_failed_build) {
    const std::filesystem::path directory = fresh_directory("stale_forced");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));

    LiveCodingConfig config = make_build_config(directory);
    StaleOutputGateGuard gate(config);
    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    const std::optional<LiveCodingResult> first = service.take_result();
    REQUIRE(first.has_value());
    const std::string assembly_v1 = read_bytes(service.assembly());
    CHECK(!service.last_successful_source_hash_hex().empty());

    // A real compile error keeps the v1 Failed path and publishes nothing.
    REQUIRE(write_text(directory / "Behaviour.cs", kBrokenSource));
    CHECK(!service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Failed);
    CHECK(service.has_errors());
    CHECK(!service.take_result().has_value());

    // Edit after the failure -> hash differs from the last successful build.
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV2));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.forced_rebuilds() == 1);
    CHECK(read_bytes(service.assembly()) != assembly_v1);
    const std::optional<LiveCodingResult> recovered = service.take_result();
    REQUIRE(recovered.has_value());
    CHECK(recovered->serial > first->serial);
}

// A watched sidecar file changes the source stamp but is not a C# compilation
// input, so the assembly cannot change. That silent up-to-date must be dropped.
TEST_CASE(live_coding_stale_output_rejects_silent_up_to_date) {
    const std::filesystem::path directory = fresh_directory("stale_silent");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));
    REQUIRE(write_text(directory / "notes.txt", "one\n"));

    LiveCodingConfig config = make_build_config(directory);
    config.sources.push_back(directory / "notes.txt");
    StaleOutputGateGuard gate(config);
    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    const std::optional<LiveCodingResult> first = service.take_result();
    REQUIRE(first.has_value());

    // Only the watched stamp changes; dotnet has no new input to compile.
    REQUIRE(write_text(directory / "notes.txt", "two\n"));
    CHECK(!service.compile_now(error));
    CHECK(service.status() != LiveCodingStatus::UpToDate);
    CHECK(service.status() == LiveCodingStatus::Failed);
    CHECK(service.silent_up_to_date_drops() == 1);
    CHECK(!service.take_result().has_value());
    bool saw_stale_diagnostic = false;
    for (const CompileDiagnostic& diagnostic : service.diagnostics()) {
        if (diagnostic.code == "STALE" && contains(diagnostic.message, "stale outputs")) {
            saw_stale_diagnostic = true;
        }
    }
    CHECK(saw_stale_diagnostic);

    // A later clean build that really changes the assembly recovers.
    const u64 builds_before_retry = service.successful_builds();
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV2));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.successful_builds() == builds_before_retry + 1);
    const std::optional<LiveCodingResult> recovered = service.take_result();
    REQUIRE(recovered.has_value());
    CHECK(recovered->serial > first->serial);
}

// A genuine no-change build keeps the v1 UpToDate outcome even with the guard
// on: no forced rebuild, no silent drop, no published result.
TEST_CASE(live_coding_stale_output_true_no_change_stays_up_to_date) {
    const std::filesystem::path directory = fresh_directory("stale_no_change");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));

    LiveCodingConfig config = make_build_config(directory);
    StaleOutputGateGuard gate(config);
    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.take_result().has_value());
    const u64 builds_before = service.successful_builds();

    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::UpToDate);
    CHECK(!service.take_result().has_value());
    CHECK(service.forced_rebuilds() == 0);
    CHECK(service.silent_up_to_date_drops() == 0);
    CHECK(service.cleanup_refusals() == 0);
    CHECK(service.successful_builds() == builds_before + 1);
}

// Compile errors are unchanged by the gate: Failed with diagnostics and no
// result; fixing the source publishes a fresh serial.
TEST_CASE(live_coding_stale_output_compile_error_recovers) {
    const std::filesystem::path directory = fresh_directory("stale_compile_error");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));

    LiveCodingConfig config = make_build_config(directory);
    StaleOutputGateGuard gate(config);
    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    const std::optional<LiveCodingResult> first = service.take_result();
    REQUIRE(first.has_value());

    REQUIRE(write_text(directory / "Behaviour.cs", kBrokenSource));
    CHECK(!service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Failed);
    CHECK(!service.diagnostics().empty());
    CHECK(service.has_errors());
    CHECK(!service.take_result().has_value());

    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV2));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.diagnostics().empty());
    const std::optional<LiveCodingResult> recovered = service.take_result();
    REQUIRE(recovered.has_value());
    CHECK(recovered->serial > first->serial);
}

// Windows safety: when a configured output path lands inside the intermediate
// cleanup tree, containment refuses the cleanup, deletes nothing, and the
// build itself still follows the gate-off path.
TEST_CASE(live_coding_stale_output_refuses_out_of_scope_cleanup) {
    const std::filesystem::path directory = fresh_directory("stale_containment");
    REQUIRE(copy_project(directory) != std::filesystem::path{});
    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV1));
    REQUIRE(std::filesystem::create_directories(directory / "bin"));
    REQUIRE(write_text(directory / "bin" / "keep.txt", "must survive\n"));

    LiveCodingConfig config = make_build_config(directory);
    // The loaded assembly is now a descendant of intermediate_directory, so a
    // recursive prune would reach it. Cleanup must refuse instead. Keep the
    // real dotnet output path intact so the build itself still succeeds.
    config.intermediate_directory = config.output_directory;
    StaleOutputGateGuard gate(config);
    LiveCodingService service;
    std::string error;
    REQUIRE(service.configure(config, error));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.take_result().has_value());

    REQUIRE(write_text(directory / "Behaviour.cs", kSourceV2));
    REQUIRE(service.compile_now(error));
    CHECK(service.status() == LiveCodingStatus::Succeeded);
    CHECK(service.cleanup_refusals() == 1);
    CHECK(std::filesystem::exists(directory / "bin" / "keep.txt"));
    // Gate-off behavior is preserved: the real edit still publishes a result.
    CHECK(service.take_result().has_value());
}
