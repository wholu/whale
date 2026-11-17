#include "whale/editor/LiveCoding.h"

#include "whale/asset/Hash.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h defines min/max as macros; keep std::min/std::max usable below.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace whale::editor {
namespace {

[[nodiscard]] std::string quote(const std::string& value) {
    std::string quoted = "\"";
    for (char character : value) {
        if (character == '"') {
            quoted += '\\';
        }
        quoted += character;
    }
    quoted += '"';
    return quoted;
}

[[nodiscard]] bool read_file(const std::filesystem::path& path, std::string& contents) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    contents = stream.str();
    return true;
}

[[nodiscard]] bool hash_file(const std::filesystem::path& path, asset::Hash128& hash) {
    std::string bytes;
    if (!read_file(path, bytes)) {
        return false;
    }
    hash = asset::hash128(std::string_view(bytes));
    return true;
}

[[nodiscard]] std::string trim(std::string value) {
    const auto is_space = [](unsigned char character) { return std::isspace(character) != 0; };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(),
                                            [&](char character) { return !is_space(static_cast<unsigned char>(character)); }));
    value.erase(std::find_if(value.rbegin(), value.rend(),
                             [&](char character) { return !is_space(static_cast<unsigned char>(character)); })
                    .base(),
                value.end());
    return value;
}

[[nodiscard]] std::vector<CompileDiagnostic> parse_diagnostics(const std::string& output) {
    // Roslyn's canonical diagnostic line:
    //   C:\path\File.cs(12,5): error CS1002: ; expected
    // MSBuild task failures without a location are summarized but not listed
    // as source diagnostics.
    static const std::regex located(
        R"(^(.*?)\((\d+),(\d+)\)\s*:\s+(error|warning)\s+([A-Za-z]+[0-9]+)?\s*:?\s*(.*)$)");
    static const std::regex bare(
        R"(^(.*?)\s*:\s+(error|warning)\s+([A-Za-z]+[0-9]+)?\s*:?\s*(.*)$)");

    std::vector<CompileDiagnostic> diagnostics;
    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::smatch match;
        CompileDiagnostic diagnostic;
        if (std::regex_match(line, match, located)) {
            diagnostic.file = trim(match[1].str());
            diagnostic.line = std::atoi(match[2].str().c_str());
            diagnostic.column = std::atoi(match[3].str().c_str());
            diagnostic.error = match[4].str() == "error";
            diagnostic.code = match[5].str();
            diagnostic.message = trim(match[6].str());
        } else if (std::regex_match(line, match, bare)) {
            diagnostic.file = trim(match[1].str());
            diagnostic.error = match[2].str() == "error";
            diagnostic.code = match[3].str();
            diagnostic.message = trim(match[4].str());
        } else {
            continue;
        }
        if (diagnostic.message.empty() && diagnostic.code.empty()) {
            continue;
        }
        const bool duplicate = std::any_of(
            diagnostics.begin(), diagnostics.end(), [&](const CompileDiagnostic& existing) {
                return existing.file == diagnostic.file && existing.line == diagnostic.line &&
                       existing.code == diagnostic.code && existing.message == diagnostic.message;
            });
        if (!duplicate) {
            diagnostics.push_back(std::move(diagnostic));
        }
    }
    return diagnostics;
}

[[nodiscard]] int decode_exit_code(int code) {
#if defined(_WIN32)
    return code;
#else
    if (code == -1) {
        return -1;
    }
    if (WIFEXITED(code)) {
        return WEXITSTATUS(code);
    }
    return code == 0 ? 0 : -1;
#endif
}

// Lexical only: normalise separators and `..` without resolving symlinks or
// touching the filesystem, so a cleanup decision cannot be changed by a link
// target. Windows paths compare case-insensitively.
[[nodiscard]] std::filesystem::path absolute_lexical(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    return (error ? path : absolute).lexically_normal().make_preferred();
}

[[nodiscard]] bool lexically_contains(const std::filesystem::path& root,
                                      const std::filesystem::path& candidate) {
    if (root.empty() || candidate.empty()) {
        return false;
    }
    std::string base = absolute_lexical(root).string();
    const std::string child = absolute_lexical(candidate).string();
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    if (base.empty() || child.size() <= base.size()) {
        return false;
    }
    const auto equal = [](char left, char right) {
#if defined(_WIN32)
        return std::tolower(static_cast<unsigned char>(left)) ==
               std::tolower(static_cast<unsigned char>(right));
#else
        return left == right;
#endif
    };
    if (!std::equal(base.begin(), base.end(), child.begin(), equal)) {
        return false;
    }
    const char separator = child[base.size()];
    return separator == '/' || separator == '\\';
}

} // namespace

const char* live_coding_status_name(LiveCodingStatus status) noexcept {
    switch (status) {
    case LiveCodingStatus::Disabled:
        return "disabled";
    case LiveCodingStatus::Idle:
        return "idle";
    case LiveCodingStatus::Compiling:
        return "compiling";
    case LiveCodingStatus::Succeeded:
        return "succeeded";
    case LiveCodingStatus::UpToDate:
        return "up to date";
    case LiveCodingStatus::Failed:
        return "failed";
    case LiveCodingStatus::RestartRequired:
        return "restart required";
    }
    return "unknown";
}

std::string NativeRestartPlan::command_line() const {
    std::string line = quote(executable.string());
    for (const std::string& argument : arguments) {
        line += ' ';
        line += quote(argument);
    }
    return line;
}

NativeRestartPlan make_native_restart_plan(const std::filesystem::path& executable,
                                           const std::vector<std::string>& arguments,
                                           const std::filesystem::path& working_directory) {
    NativeRestartPlan plan;
    plan.executable = executable;
    plan.arguments = arguments;
    plan.working_directory = working_directory;
    return plan;
}

NativeRestartLauncher default_native_restart_launcher() {
    return [](const NativeRestartPlan& plan, std::string& error) {
        return spawn_detached(plan, error);
    };
}

bool spawn_detached(const NativeRestartPlan& plan, std::string& error) {
    error.clear();
    if (!plan.valid()) {
        error = "native restart plan has no executable";
        return false;
    }
    if (!std::filesystem::exists(plan.executable)) {
        error = "native restart executable does not exist: " + plan.executable.string();
        return false;
    }

#if defined(_WIN32)
    // CommandLineToArgvW expects argv[0] to be the program name; CreateProcessW
    // accepts a full command line with the quoted executable first.
    std::string command = plan.command_line();
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::string working = plan.working_directory.empty()
                                    ? std::filesystem::current_path().string()
                                    : plan.working_directory.string();
    const BOOL created = CreateProcessA(plan.executable.string().c_str(), mutable_command.data(),
                                        nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr,
                                        working.c_str(), &startup, &process);
    if (!created) {
        error = "CreateProcess failed for " + plan.executable.string();
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        if (!plan.working_directory.empty()) {
            if (chdir(plan.working_directory.c_str()) != 0) {
                _exit(127);
            }
        }
        std::vector<std::string> storage;
        storage.reserve(plan.arguments.size() + 1);
        storage.push_back(plan.executable.string());
        storage.insert(storage.end(), plan.arguments.begin(), plan.arguments.end());
        std::vector<char*> argv;
        argv.reserve(storage.size() + 1);
        for (std::string& argument : storage) {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        execv(plan.executable.c_str(), argv.data());
        _exit(127);
    }
    return true;
#endif
}

LiveCodingService::LiveCodingService() : script_watcher_(asset::FileWatcherConfig{true}),
                                         native_watcher_(asset::FileWatcherConfig{true}) {}

LiveCodingService::~LiveCodingService() {
    if (build_.valid()) {
        build_.wait();
    }
}

bool LiveCodingService::configure(const LiveCodingConfig& config, std::string& error) {
    error.clear();
    if (build_.valid()) {
        build_.wait();
    }
    build_ = {};
    build_running_ = false;

    if (config.project.empty()) {
        error = "live coding requires a C# project (.csproj)";
        return false;
    }
    if (config.dotnet.empty()) {
        error = "live coding requires a dotnet executable";
        return false;
    }
    if (config.output_directory.empty()) {
        error = "live coding requires an output directory";
        return false;
    }
    if (config.debounce_seconds < 0.0) {
        error = "live coding debounce must not be negative";
        return false;
    }

    config_ = config;
    if (config_.assembly.empty()) {
        config_.assembly = config_.output_directory /
                           (config_.project.stem().string() + ".dll");
    }
    if (config_.intermediate_directory.empty()) {
        config_.intermediate_directory = config_.output_directory / ".obj";
    }

    script_watcher_.clear();
    native_watcher_.clear();
    watched_sources_.clear();
    for (const std::filesystem::path& source : config_.sources) {
        script_watcher_.watch(source);
        watched_sources_.push_back(source);
    }
    for (const std::filesystem::path& native : config_.native_sources) {
        native_watcher_.watch(native);
    }
    if (!config_.source_directory.empty()) {
        refresh_sources();
    }

    configured_ = true;
    status_ = LiveCodingStatus::Idle;
    pending_since_ = -1.0;
    output_.clear();
    diagnostics_.clear();
    result_.reset();
    restart_reason_.clear();
    restart_source_.clear();
    forced_rebuilds_ = 0;
    silent_up_to_date_drops_ = 0;
    cleanup_refusals_ = 0;
    last_success_source_hash_ = {};
    last_success_hash_valid_ = false;
    pending_source_hash_ = {};
    pending_source_hash_changed_ = false;
    WHALE_LOG_INFO("live-coding", "watching '{}' ({} source, {} native file(s))",
                 config_.project.string(), config_.sources.size(),
                 config_.native_sources.size());
    return true;
}

void LiveCodingService::refresh_sources() {
    if (config_.source_directory.empty()) {
        return;
    }
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(
        config_.source_directory, std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
        const std::filesystem::directory_entry& entry = *iterator;
        if (entry.is_directory(error)) {
            const std::string name = entry.path().filename().string();
            if (name == "bin" || name == "obj" || name == ".git" || name == ".vs") {
                iterator.disable_recursion_pending();
            }
            continue;
        }
        if (entry.path().extension() != ".cs") {
            continue;
        }
        if (!script_watcher_.watching(entry.path())) {
            script_watcher_.watch(entry.path());
            watched_sources_.push_back(entry.path());
        }
    }
}

bool LiveCodingService::poll(f64 now_seconds, std::string& error) {
    error.clear();
    if (!configured_) {
        return false;
    }

    bool changed = false;

    // A finished worker build is finalized before new edits are considered, so
    // a stale pending flag cannot start a second build for the same change.
    if (build_.valid() && build_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        BuildOutcome outcome = build_.get();
        build_ = {};
        build_running_ = false;
        finish_build(std::move(outcome));
        changed = true;
    }

    for (const asset::FileChange& change : native_watcher_.poll()) {
        if (change.kind == asset::FileChangeKind::Removed) {
            continue;
        }
        restart_source_ = change.path;
        restart_reason_ = "native source changed: " + change.path.filename().string();
        status_ = LiveCodingStatus::RestartRequired;
        pending_since_ = -1.0;
        WHALE_LOG_WARN("live-coding", "{}; a process restart is required", restart_reason_);
        changed = true;
    }

    if (!config_.source_directory.empty()) {
        refresh_sources();
    }

    bool script_changed = false;
    for (const asset::FileChange& change : script_watcher_.poll()) {
        // An editor saving via temp-file replace reports Removed+Added. Only the
        // completed file matters; the debounce coalesces the pair.
        if (change.kind == asset::FileChangeKind::Removed) {
            continue;
        }
        WHALE_LOG_INFO("live-coding", "source changed: {}", change.path.filename().string());
        script_changed = true;
    }
    if (script_changed) {
        pending_since_ = now_seconds;
        if (status_ != LiveCodingStatus::Compiling &&
            status_ != LiveCodingStatus::RestartRequired) {
            status_ = LiveCodingStatus::Idle;
            changed = true;
        }
    }

    if (config_.auto_compile && !build_running_ && pending_since_ >= 0.0 &&
        status_ != LiveCodingStatus::RestartRequired &&
        now_seconds - pending_since_ >= config_.debounce_seconds) {
        start_build_locked();
        changed = true;
    }
    return changed;
}

asset::Hash128 LiveCodingService::watched_source_hash() const {
    asset::Hasher hasher;
    std::vector<std::filesystem::path> sources = watched_sources_;
    std::sort(sources.begin(), sources.end());
    for (const std::filesystem::path& source : sources) {
        const std::string identity = absolute_lexical(source).generic_string();
        hasher.update(identity);
        hasher.update_u64(static_cast<u64>(identity.size()));
        std::string bytes;
        if (read_file(source, bytes)) {
            hasher.update_u64(1);
            hasher.update_u64(static_cast<u64>(bytes.size()));
            hasher.update(bytes);
        } else {
            hasher.update_u64(0); // missing source: distinct from an empty one
        }
    }
    hasher.update_u64(static_cast<u64>(sources.size()));
    return hasher.finish();
}

std::string LiveCodingService::last_successful_source_hash_hex() const {
    if (!last_success_hash_valid_) {
        return {};
    }
    return last_success_source_hash_.hex();
}

std::string LiveCodingService::watched_source_hash_hex() const {
    return watched_source_hash().hex();
}


// UBT link script, so instead of deleting a link script's outputs we drop only
// Whale-owned intermediates beneath intermediate_directory. The loaded
// assembly is never a candidate: if any path escapes the two owned directories
// (or the assembly sits inside the tree we would prune), the whole cleanup is
// refused and nothing is deleted.
void LiveCodingService::drop_stale_intermediates() {
    namespace fs = std::filesystem;
    const auto refuse = [this](const char* reason) {
        ++cleanup_refusals_;
        WHALE_LOG_WARN("live-coding", "stale-output cleanup refused: {}", reason);
    };

    const fs::path output = config_.output_directory;
    const fs::path intermediate = config_.intermediate_directory;
    const fs::path assembly = config_.assembly;
    if (output.empty() || intermediate.empty() || assembly.empty()) {
        refuse("empty output, intermediate or assembly path");
        return;
    }
    // Windows safety: the DLL the editor/runtime has loaded must never be in
    // the tree we prune, even when that tree is a configured directory.
    if (lexically_contains(intermediate, assembly)) {
        refuse("loaded assembly is inside intermediate_directory");
        return;
    }
    if (!lexically_contains(output, assembly) && !lexically_contains(intermediate, assembly)) {
        refuse("loaded assembly is outside output_directory and intermediate_directory");
        return;
    }

    std::error_code error;
    if (!fs::exists(intermediate, error) || error) {
        return; // no Whale-owned intermediates to drop yet
    }
    std::vector<fs::path> candidates;
    fs::recursive_directory_iterator iterator(intermediate, fs::directory_options::none, error);
    const fs::recursive_directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
        const fs::directory_entry& entry = *iterator;
        const fs::path candidate = entry.path();
        const bool inside_owned =
            lexically_contains(intermediate, candidate) &&
            (lexically_contains(output, candidate) || lexically_contains(intermediate, candidate));
        const bool is_assembly = lexically_contains(candidate, assembly) ||
                                 lexically_contains(assembly, candidate) ||
                                 absolute_lexical(candidate) == absolute_lexical(assembly);
        const bool is_link = entry.is_symlink(error);
        if (!inside_owned || is_assembly || is_link || error) {
            refuse("candidate escaped the Whale-owned directories");
            return; // all-or-nothing: delete no path after a refusal
        }
        candidates.push_back(candidate);
    }
    if (error) {
        refuse("cannot enumerate intermediate_directory");
        return;
    }
    // Deepest paths first so directories become empty and are removed too.
    std::sort(candidates.begin(), candidates.end(), [](const fs::path& left, const fs::path& right) {
        return left.string().size() > right.string().size();
    });
    for (const fs::path& candidate : candidates) {
        std::error_code remove_error;
        (void)fs::remove(candidate, remove_error);
        if (remove_error) {
            WHALE_LOG_WARN("live-coding", "could not drop stale intermediate '{}': {}",
                           candidate.string(), remove_error.message());
        }
    }
}

// Called for every build (poll/compile/compile_now). With the gate off it is a
// no-op, which keeps the v1 path byte-identical.
void LiveCodingService::prepare_build() {
    pending_source_hash_ = {};
    pending_source_hash_changed_ = false;
    if (!config_.stale_output_guard) {
        return;
    }
    pending_source_hash_ = watched_source_hash();
    if (!last_success_hash_valid_ || pending_source_hash_ == last_success_source_hash_) {
        return;
    }
    pending_source_hash_changed_ = true;
    WHALE_LOG_INFO("live-coding",
                   "watched sources changed since the last successful build; forcing a clean rebuild");
    // The counter is incremented by finish_build() only when the forced build
    // really rebuilt the assembly; a compile error that forced cleanup is not
    // itself a rebuild.
    drop_stale_intermediates();
}

void LiveCodingService::start_build_locked() {
    prepare_build();
    pending_since_ = -1.0;
    status_ = LiveCodingStatus::Compiling;
    diagnostics_.clear();
    WHALE_LOG_INFO("live-coding", "building '{}'", config_.project.filename().string());
    build_running_ = true;
    build_ = std::async(std::launch::async, [this]() { return run_build(); });
}

LiveCodingService::BuildOutcome LiveCodingService::run_build() {
    BuildOutcome outcome;
    const auto start = std::chrono::steady_clock::now();

    std::error_code error;
    std::filesystem::create_directories(config_.output_directory, error);
    if (error) {
        outcome.failure = "cannot create output directory: " + error.message();
        return outcome;
    }
    std::filesystem::create_directories(config_.intermediate_directory, error);
    if (error) {
        outcome.failure = "cannot create intermediate directory: " + error.message();
        return outcome;
    }

    asset::Hash128 before{};
    const bool had_assembly = hash_file(config_.assembly, before);

    const std::filesystem::path log_path = config_.intermediate_directory / "live-coding-build.log";
    (void)std::filesystem::remove(log_path, error);

    std::string command = build_command();
#if defined(_WIN32)
    // std::system hands the line to cmd.exe /c, which strips the outermost pair of
    // quotes. Wrap the whole command so the quoted dotnet path survives (the PATH
    // host usually lives under "C:/Program Files/...").
    command = "\"" + command + "\"";
#endif
    const int raw_code = std::system(command.c_str());
    outcome.exit_code = decode_exit_code(raw_code);

    std::string log;
    if (read_file(log_path, log)) {
        outcome.output = std::move(log);
    } else if (outcome.exit_code != 0) {
        outcome.output = "dotnet build failed before producing a log";
    }
    outcome.diagnostics = parse_diagnostics(outcome.output);

    asset::Hash128 after{};
    outcome.assembly_exists = hash_file(config_.assembly, after);
    outcome.assembly_changed = outcome.assembly_exists && (!had_assembly || !(after == before));

    if (outcome.exit_code != 0) {
        outcome.failure = "dotnet build failed (exit code " + std::to_string(outcome.exit_code) + ")";
    } else if (!outcome.assembly_exists) {
        outcome.failure = "build succeeded but did not produce " + config_.assembly.string();
    }

    outcome.seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    return outcome;
}

void LiveCodingService::finish_build(BuildOutcome outcome) {
    output_ = std::move(outcome.output);
    diagnostics_ = std::move(outcome.diagnostics);
    last_build_seconds_ = outcome.seconds;
    if (!config_.keep_full_log) {
        constexpr usize kLogTail = 64 * 1024;
        if (output_.size() > kLogTail) {
            output_ = output_.substr(output_.size() - kLogTail);
        }
    }

    if (!outcome.failure.empty()) {
        status_ = LiveCodingStatus::Failed;
        WHALE_LOG_ERROR("live-coding", "{}", outcome.failure);
        for (const CompileDiagnostic& diagnostic : diagnostics_) {
            if (diagnostic.error) {
                WHALE_LOG_ERROR("live-coding", "{}:{},{}: {} {}",
                              diagnostic.file.filename().string(), diagnostic.line,
                              diagnostic.column, diagnostic.code, diagnostic.message);
            }
        }
        return;
    }

    ++successful_builds_;
    if (!outcome.assembly_changed) {
        // analogue: an unchanged assembly is only "up to date"
        // when no edit happened since the build we last blessed. Otherwise the
        // output is stale -- never publish a result or claim UpToDate.
        if (config_.stale_output_guard && pending_source_hash_changed_) {
            ++silent_up_to_date_drops_;
            CompileDiagnostic stale;
            stale.code = "STALE";
            stale.message =
                "stale outputs: watched sources changed since the last successful build "
                "but the assembly did not change; refusing to report up to date";
            diagnostics_.push_back(std::move(stale));
            status_ = LiveCodingStatus::Failed;
            WHALE_LOG_WARN("live-coding", "{}", diagnostics_.back().message);
            return;
        }
        status_ = LiveCodingStatus::UpToDate;
        WHALE_LOG_INFO("live-coding", "build succeeded; assembly is unchanged");
        return;
    }

    if (config_.stale_output_guard) {
        last_success_source_hash_ = pending_source_hash_;
        last_success_hash_valid_ = true;
        if (pending_source_hash_changed_) {
            ++forced_rebuilds_;
        }
    }
    ++serial_;
    result_ = LiveCodingResult{config_.assembly, serial_,
                               "built " + config_.assembly.filename().string()};
    status_ = LiveCodingStatus::Succeeded;
    WHALE_LOG_INFO("live-coding", "build succeeded in {:.2f}s; assembly ready for reload",
                 outcome.seconds);
}

bool LiveCodingService::compile_now(std::string& error) {
    error.clear();
    if (!configured_) {
        error = "live coding is not configured";
        return false;
    }
    if (build_running_) {
        if (!wait(-1.0, error)) {
            return false;
        }
    }
    status_ = LiveCodingStatus::Compiling;
    diagnostics_.clear();
    pending_since_ = -1.0;
    prepare_build();
    BuildOutcome outcome = run_build();
    finish_build(std::move(outcome));
    if (status_ == LiveCodingStatus::Failed) {
        error = diagnostics_.empty()
                    ? "C# build failed"
                    : "C# build failed with " + std::to_string(diagnostics_.size()) + " diagnostic(s)";
        return false;
    }
    return true;
}

bool LiveCodingService::compile(std::string& error) {
    error.clear();
    if (!configured_) {
        error = "live coding is not configured";
        return false;
    }
    if (build_running_) {
        error = "a C# build is already running";
        return false;
    }
    start_build_locked();
    return true;
}

bool LiveCodingService::wait(double timeout_seconds, std::string& error) {
    error.clear();
    if (!build_.valid()) {
        return true;
    }
    if (timeout_seconds < 0.0) {
        build_.wait();
    } else {
        const auto timeout = std::chrono::duration<f64>(std::max(timeout_seconds, 0.0));
        if (build_.wait_for(timeout) != std::future_status::ready) {
            error = "timed out waiting for the C# build";
            return false;
        }
    }
    BuildOutcome outcome = build_.get();
    build_ = {};
    build_running_ = false;
    finish_build(std::move(outcome));
    if (status_ == LiveCodingStatus::Failed) {
        error = "C# build failed";
        return false;
    }
    return true;
}

void LiveCodingService::cancel() {
    // dotnet cannot be interrupted portably once spawned. Dropping the result
    // is the safe half of cancellation: the old ALC keeps running.
    if (build_.valid()) {
        build_.wait();
        (void)build_.get();
        build_ = {};
        build_running_ = false;
        status_ = LiveCodingStatus::Idle;
        pending_since_ = -1.0;
    }
}

std::optional<LiveCodingResult> LiveCodingService::take_result() {
    std::optional<LiveCodingResult> result = std::move(result_);
    result_.reset();
    return result;
}

void LiveCodingService::clear_restart_required() {
    if (status_ != LiveCodingStatus::RestartRequired) {
        return;
    }
    status_ = LiveCodingStatus::Idle;
    restart_reason_.clear();
    restart_source_.clear();
}

void LiveCodingService::require_restart(std::string reason) {
    restart_reason_ = std::move(reason);
    restart_source_.clear();
    status_ = LiveCodingStatus::RestartRequired;
    pending_since_ = -1.0;
}

bool LiveCodingService::has_errors() const noexcept {
    return std::any_of(diagnostics_.begin(), diagnostics_.end(),
                       [](const CompileDiagnostic& diagnostic) { return diagnostic.error; });
}

std::string LiveCodingService::status_line() const {
    switch (status_) {
    case LiveCodingStatus::Disabled:
        return "live coding: disabled";
    case LiveCodingStatus::Idle:
        return "live coding: idle";
    case LiveCodingStatus::Compiling:
        return "live coding: compiling...";
    case LiveCodingStatus::Succeeded:
        return "live coding: reloading (" + std::to_string(successful_builds_) + " build(s))";
    case LiveCodingStatus::UpToDate:
        return "live coding: up to date";
    case LiveCodingStatus::Failed:
        return "live coding: failed (" +
               std::to_string(static_cast<u64>(std::count_if(
                   diagnostics_.begin(), diagnostics_.end(),
                   [](const CompileDiagnostic& diagnostic) { return diagnostic.error; }))) +
               " error(s))";
    case LiveCodingStatus::RestartRequired:
        return "live coding: restart required - " + restart_reason_;
    }
    return "live coding: unknown";
}

std::string LiveCodingService::build_command() const {
    std::string command = quote(config_.dotnet.string());
    command += " build ";
    command += quote(config_.project.string());
    command += " -c ";
    command += quote(config_.configuration);
    command += " --nologo -o ";
    command += quote(config_.output_directory.string());
    command += " ";
    command += quote("-p:BaseIntermediateOutputPath=" +
                     (config_.intermediate_directory.string() + "/"));
    for (const std::string& property : config_.properties) {
        command += " ";
        command += quote("-p:" + property);
    }
    command += " > ";
    command += quote((config_.intermediate_directory / "live-coding-build.log").string());
    command += " 2>&1";
    return command;
}

} // namespace whale::editor
