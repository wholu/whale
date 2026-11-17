#pragma once

// E8 live coding: edit a C# script inside the editor, build it, and hand the
// new assembly to the gameplay ALC runtime without restarting the editor.
//
// This header is deliberately independent of the scripting runtime so the
// compile/watcher state machine can be unit-tested headlessly. EditorLiveCoding
// (EditorLiveCoding.h) wires LiveCodingService to whale::gameplay::GameplayRuntime
// and to the native hot-restart fallback.
//
// Flow (mirrors the reference's LiveCoding compile states and the M17.3 ALC swap):
// poll() observes a source change -> debounce -> dotnet build on a worker
// thread -> diagnostics parsed -> a successful build publishes LiveCodingResult
// -> the editor asks GameplayRuntime::request_reload(), which loads a fresh
// collectible AssemblyLoadContext and swaps it at the next frame boundary.
//
// A change to a native source cannot be patched in-process. The service stops
// short of compiling and reports RestartRequired with a reason, and the editor
// offers NativeHotRestart: spawn a new editor process with the same command
// line, then exit the current one.

#include "whale/asset/FileWatcher.h"
#include "whale/asset/Hash.h"
#include "whale/core/Config.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

struct CompileDiagnostic {
    std::filesystem::path file;
    i32 line = 0;
    i32 column = 0;
    std::string code;
    std::string message;
    bool error = true;
};

enum class LiveCodingStatus : u8 {
 // configure() has not been called or failed.
    Disabled,
 // Watching for edits, no build in flight.
    Idle,
 // dotnet build is running.
    Compiling,
 // The last build succeeded and produced a different assembly.
    Succeeded,
 // The last build succeeded but the assembly did not change.
    UpToDate,
 // The last build failed; diagnostics hold the errors.
    Failed,
 // A native source changed (or the user asked): only a process restart can
 // apply the change.
    RestartRequired,
};

[[nodiscard]] const char* live_coding_status_name(LiveCodingStatus status) noexcept;

struct LiveCodingConfig {
 // C# project to build. Its AssemblyName must match the assembly the
 // gameplay runtime loads (LiveCodingConfig::assembly below).
    std::filesystem::path project;
 // Output of `dotnet build -o`.
    std::filesystem::path output_directory;
 // `-p:BaseIntermediateOutputPath`; kept out of the source tree.
    std::filesystem::path intermediate_directory;
 // The DLL produced inside output_directory. Required when the editor should
 // swap it into a running runtime; empty means compile-only.
    std::filesystem::path assembly;
 // dotnet host; a bare "dotnet" resolves through PATH in the shell.
    std::filesystem::path dotnet = "dotnet";
    std::string configuration = "Release";
 // Extra `-p:Name=Value` properties (for example WhaleGameplayDir).
    std::vector<std::string> properties;
 // C# files watched for edits. When empty and source_directory is set, the
 // service rescans that directory on every poll (bin/ and obj/ skipped).
    std::vector<std::filesystem::path> sources;
    std::filesystem::path source_directory;
 // Native sources watched for edits. A change here cannot be hot-patched.
    std::vector<std::filesystem::path> native_sources;
 // Coalesces the burst of writes an editor or formatter performs.
    f64 debounce_seconds = 0.35;
 // When false, only compile_now()/compile() build.
    bool auto_compile = true;
 // Keep the full MSBuild log rather than the tail.
    bool keep_full_log = false;

 // (opt-in, default OFF):
 // delete a build's stale outputs before rebuilding so a failed/interrupted
 // build cannot leave an unchanged assembly looking "up to date". Whale has
 // no UBT link script, so the analogue is a watched-source hash check plus
 // intermediate-only cleanup and a refusal to report UpToDate after an edit.
 // The currently loaded assembly is never deleted. When false, every new
 // counter stays zero and the v1 build path is byte-identical.
    bool stale_output_guard = false;
};

struct LiveCodingResult {
    std::filesystem::path assembly;
 // Monotonic per-service build serial; lets a consumer ignore a stale
 // result that another consumer already applied.
    u64 serial = 0;
    std::string summary;
};

// Builds a native restart command from the current process. Kept separate from
// the launcher so tests can assert the plan without spawning anything.
struct NativeRestartPlan {
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::filesystem::path working_directory;

    [[nodiscard]] bool valid() const noexcept { return !executable.empty(); }
 // Human-readable, quoted for display in the console and in tests.
    [[nodiscard]] std::string command_line() const;
};

[[nodiscard]] NativeRestartPlan make_native_restart_plan(
    const std::filesystem::path& executable, const std::vector<std::string>& arguments,
    const std::filesystem::path& working_directory);

using NativeRestartLauncher = std::function<bool(const NativeRestartPlan& plan, std::string& error)>;

// Start a detached replacement process. The caller is expected to quit the
// current process right after a successful launch.
[[nodiscard]] bool spawn_detached(const NativeRestartPlan& plan, std::string& error);

[[nodiscard]] NativeRestartLauncher default_native_restart_launcher();

// Stateless scan/watcher/build state machine. All methods are called on the
// editor's main thread; only the `dotnet build` child runs on a worker.
class LiveCodingService final {
public:
    LiveCodingService();
    ~LiveCodingService();

    LiveCodingService(const LiveCodingService&) = delete;
    LiveCodingService& operator=(const LiveCodingService&) = delete;

 // Validates the project/dotnet layout, seeds the watchers, and clears any
 // previous build state. Sources that do not exist yet are still watched.
    [[nodiscard]] bool configure(const LiveCodingConfig& config, std::string& error);

 // Advances the state machine using a caller-supplied monotonic clock in
 // seconds. Detects source/native edits, starts a debounced background build,
 // and finalizes a finished build. Returns true when the published state
 // changed. error is set only for an operational failure (missing dotnet or
 // project), never for a compile failure; those live in diagnostics().
    [[nodiscard]] bool poll(f64 now_seconds, std::string& error);

 // Blocks until the build finishes (waiting for an in-flight build first).
 // Used by tools, the editor's explicit Compile action, and tests.
    [[nodiscard]] bool compile_now(std::string& error);

 // Starts a background build immediately, ignoring the debounce. Returns
 // false with error when a build is already running or the config is invalid.
    [[nodiscard]] bool compile(std::string& error);

 // Blocks until the in-flight build completes (or timeout). Tests use this
 // instead of sleeping.
    [[nodiscard]] bool wait(double timeout_seconds, std::string& error);

    void cancel();

 // A successful build whose output differs from the last one observed. The
 // caller consumes it exactly once.
    [[nodiscard]] std::optional<LiveCodingResult> take_result();

    [[nodiscard]] LiveCodingStatus status() const noexcept { return status_; }
    [[nodiscard]] bool compiling() const noexcept { return status_ == LiveCodingStatus::Compiling; }
    [[nodiscard]] bool configured() const noexcept { return configured_; }
    [[nodiscard]] const LiveCodingConfig& config() const noexcept { return config_; }
    [[nodiscard]] const std::vector<CompileDiagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }
    [[nodiscard]] const std::string& compiler_output() const noexcept { return output_; }
    [[nodiscard]] const std::filesystem::path& assembly() const noexcept { return config_.assembly; }
    [[nodiscard]] u64 successful_builds() const noexcept { return successful_builds_; }
 // Opt-in stale-output guard counters (all zero when the gate is off).
 // forced_rebuilds counts forced clean builds that actually rebuilt the
 // assembly; a failed compile that only forced cleanup does not count.
    [[nodiscard]] u64 forced_rebuilds() const noexcept { return forced_rebuilds_; }
    [[nodiscard]] u64 silent_up_to_date_drops() const noexcept {
        return silent_up_to_date_drops_;
    }
    [[nodiscard]] u64 cleanup_refusals() const noexcept { return cleanup_refusals_; }
 // Watched-source-set stamp captured by the last build that really changed
 // the assembly; empty until the guard has seen such a build.
    [[nodiscard]] std::string last_successful_source_hash_hex() const;
 // Current watched-source-set stamp, exposed for diagnostics.
    [[nodiscard]] std::string watched_source_hash_hex() const;
    [[nodiscard]] f64 last_build_seconds() const noexcept { return last_build_seconds_; }
    [[nodiscard]] const std::string& restart_reason() const noexcept { return restart_reason_; }
 // True while a native edit (or an explicit request) needs a process restart.
    [[nodiscard]] bool restart_required() const noexcept {
        return status_ == LiveCodingStatus::RestartRequired;
    }
 // Clears the restart state after the editor acted on it (or the user
 // dismissed it) so the watcher does not fire again for the same edit.
    void clear_restart_required();
 // Native edit detected by the watcher that caused RestartRequired.
    [[nodiscard]] const std::filesystem::path& restart_source() const noexcept {
        return restart_source_;
    }

 // Forces RestartRequired for a tool-driven reason (a failed in-process swap,
 // for example).
    void require_restart(std::string reason);

 // Diagnostics helpers exposed for the editor UI.
    [[nodiscard]] bool has_errors() const noexcept;
    [[nodiscard]] std::string status_line() const;

private:
    struct BuildOutcome {
        i32 exit_code = -1;
        bool assembly_exists = false;
        bool assembly_changed = false;
        std::string output;
        std::vector<CompileDiagnostic> diagnostics;
        f64 seconds = 0.0;
        std::string failure;
    };

    void refresh_sources();
    void prepare_build();
    void drop_stale_intermediates();
    [[nodiscard]] asset::Hash128 watched_source_hash() const;
    void start_build_locked();
    void finish_build(BuildOutcome outcome);
    [[nodiscard]] BuildOutcome run_build();
    [[nodiscard]] std::string build_command() const;

    LiveCodingConfig config_;
    asset::FileWatcher script_watcher_;
    asset::FileWatcher native_watcher_;
 // Mirrors the watcher's set so the source stamp is computed without
 // reaching into FileWatcher's private state.
    std::vector<std::filesystem::path> watched_sources_;
    bool configured_ = false;
    f64 pending_since_ = -1.0;

    LiveCodingStatus status_ = LiveCodingStatus::Disabled;
    std::string output_;
    std::vector<CompileDiagnostic> diagnostics_;
    std::optional<LiveCodingResult> result_;
    std::future<BuildOutcome> build_;
    bool build_running_ = false;
    u64 serial_ = 0;
    u64 successful_builds_ = 0;
    f64 last_build_seconds_ = 0.0;
    std::string restart_reason_;
    std::filesystem::path restart_source_;

 // Stale-output guard state. Only touched when config_.stale_output_guard.
    u64 forced_rebuilds_ = 0;
    u64 silent_up_to_date_drops_ = 0;
    u64 cleanup_refusals_ = 0;
    asset::Hash128 last_success_source_hash_{};
    bool last_success_hash_valid_ = false;
    asset::Hash128 pending_source_hash_{};
    bool pending_source_hash_changed_ = false;
};

} // namespace whale::editor
