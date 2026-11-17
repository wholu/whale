#pragma once

// Editor-side owner for the Blueprint-lite demo document. The runtime, VM and
// debugger live in whale_blueprint (graphics-free); this class only adds the file
// path, the demo natives, and the play/debug controls the panel drives.

#include "whale/blueprint/Debugger.h"
#include "whale/blueprint/Graph.h"
#include "whale/blueprint/Runtime.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::editor {

struct BlueprintVariableRow {
    std::string name;
    std::string type;
    std::string value;
};

class BlueprintSession {
public:
    BlueprintSession();

    // Loads the demo door graph, compiles it, spawns one instance and fires
    // BeginPlay. Does not run Tick.
    void load_demo();
    // Documentation/smoke state: load, BeginPlay, break on the decrement node,
    // and run one tick so the panel opens paused with locals and a highlight.
    void prepare_debug_demo();

    [[nodiscard]] bool save(std::string* error = nullptr);
    [[nodiscard]] bool load(std::string* error = nullptr);
    // Hot reload: recompile the authoring graph and swap the live program,
    // preserving matching variables. Returns false and keeps the old program on
    // a compile error. When compile readiness is opted in, reload_asset() also
    // refreshes the side table; no extra compile is performed either way.
    [[nodiscard]] bool compile();

    // Opt-in, read-only compile readiness. Default off: while off, status()
    // returns the exact legacy string and these queries are no-ops.
    void set_compile_readiness_enabled(bool enabled) noexcept {
        runtime_.set_compile_readiness_enabled(enabled);
    }
    [[nodiscard]] bool compile_readiness_enabled() const noexcept {
        return runtime_.compile_readiness_enabled();
    }
    // Uses the session's authoring graph hash, so unsaved edits are reflected
    // without compiling or mutating the runtime.
    [[nodiscard]] blueprint::CompileReadiness compile_readiness() const;
    // Change a variable default and hot reload, demonstrating schema-preserving
    // swaps without touching live values.
    void bump_gold_default();

    void begin_play();
    void tick(f32 delta_seconds);
    void resume(bool step);
    void reset_runtime_state();

    [[nodiscard]] blueprint::Graph& graph() noexcept { return graph_; }
    [[nodiscard]] const blueprint::Graph& graph() const noexcept { return graph_; }
    [[nodiscard]] blueprint::Runtime& runtime() noexcept { return runtime_; }
    [[nodiscard]] const blueprint::Runtime& runtime() const noexcept { return runtime_; }
    [[nodiscard]] blueprint::Debugger& debugger() noexcept { return debugger_; }
    [[nodiscard]] const blueprint::Debugger& debugger() const noexcept { return debugger_; }
    [[nodiscard]] u64 asset_id() const noexcept { return asset_id_; }
    [[nodiscard]] blueprint::InstanceId instance_id() const noexcept { return instance_id_; }
    [[nodiscard]] const blueprint::Program* program() const noexcept;

    [[nodiscard]] const std::vector<blueprint::Diagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }
    [[nodiscard]] const blueprint::ReloadReport& last_reload() const noexcept {
        return last_reload_;
    }
    [[nodiscard]] std::string status() const;
    void set_status(std::string status) { status_ = std::move(status); }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    void mark_dirty() noexcept { dirty_ = true; }

    [[nodiscard]] blueprint::Guid selected_node() const noexcept { return selected_node_; }
    void select_node(blueprint::Guid node) noexcept { selected_node_ = node; }

    [[nodiscard]] std::vector<BlueprintVariableRow> variables() const;
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] int open_calls() const noexcept { return open_calls_; }
    [[nodiscard]] int closed_calls() const noexcept { return closed_calls_; }
    [[nodiscard]] f64 last_delta() const noexcept { return last_delta_; }
    // True when the VM is paused at a breakpoint (or step) rather than idle.
    [[nodiscard]] bool paused() const noexcept { return debugger_.paused(); }

private:
    void bind_asset();
    void register_natives();
    void set_report(const blueprint::RunReport& report);

    blueprint::Graph graph_;
    blueprint::Runtime runtime_;
    blueprint::Debugger debugger_;
    u64 asset_id_ = 0;
    blueprint::InstanceId instance_id_ = 0;
    std::vector<blueprint::Diagnostic> diagnostics_;
    blueprint::ReloadReport last_reload_;
    std::filesystem::path path_ = std::filesystem::path(".whale") / "blueprint_demo.whalebp";
    std::string status_ = "Blueprint idle";
    blueprint::Guid selected_node_ = blueprint::kInvalidGuid;
    bool dirty_ = false;
    int open_calls_ = 0;
    int closed_calls_ = 0;
    f64 last_delta_ = 0.0;
};

} // namespace whale::editor
