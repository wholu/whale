#include "whale/editor/BlueprintSession.h"

#include "whale/blueprint/Compiler.h"
#include "whale/blueprint/Graph.h"
#include "whale/blueprint/GraphIO.h"

#include <format>

namespace whale::editor {

BlueprintSession::BlueprintSession() {
    register_natives();
    runtime_.set_debugger(&debugger_);
}

void BlueprintSession::register_natives() {
    runtime_.natives().add(
        "door.open", {blueprint::ValueType::Float}, blueprint::ValueType::None, false,
        [this](const blueprint::Value* args, u32 count) {
            ++open_calls_;
            last_delta_ = count > 0 ? args[0].as_float() : 0.0;
            return blueprint::Value::none();
        });
    runtime_.natives().add("door.closed", {}, blueprint::ValueType::None, false,
                           [this](const blueprint::Value*, u32) {
                               ++closed_calls_;
                               return blueprint::Value::none();
                           });
}

void BlueprintSession::load_demo() {
    runtime_.clear();
    debugger_ = blueprint::Debugger{};
    runtime_.set_debugger(&debugger_);
    graph_ = blueprint::build_demo_door_graph();
    bind_asset();
    open_calls_ = 0;
    closed_calls_ = 0;
    last_delta_ = 0.0;
    dirty_ = false;
    selected_node_ = blueprint::kInvalidGuid;
    for (const blueprint::Node& node : graph_.nodes) {
        if (node.kind == blueprint::NodeKind::VariableSet && node.x > 900.0f) {
            selected_node_ = node.id;
            break;
        }
    }
    if (selected_node_ == blueprint::kInvalidGuid && !graph_.nodes.empty()) {
        selected_node_ = graph_.nodes.front().id;
    }
    status_ = instance_id_ != 0 ? "Blueprint demo loaded" : "Blueprint demo failed to compile";
}

void BlueprintSession::prepare_debug_demo() {
    load_demo();
    if (instance_id_ == 0) {
        return;
    }
    begin_play();
    debugger_.add_watch("Gold");
    debugger_.add_watch("DoorOpen");
    for (const blueprint::Node& node : graph_.nodes) {
        if (node.kind == blueprint::NodeKind::VariableSet && node.x > 900.0f) {
            selected_node_ = node.id;
            debugger_.set_node_breakpoint(node.id, true);
            break;
        }
    }
    tick(1.0f / 60.0f);
    if (debugger_.paused()) {
        status_ = std::format("Paused at breakpoint ({}), Gold={}", debugger_.state().status,
                              debugger_.state().variables.empty()
                                  ? std::string{"?"}
                                  : debugger_.state().variables[0].value);
    }
}

void BlueprintSession::bind_asset() {
    asset_id_ = runtime_.add_asset("BP_CourtyardDoor", graph_);
    const blueprint::BlueprintAsset* asset = runtime_.find_asset(asset_id_);
    diagnostics_ = asset != nullptr ? asset->diagnostics : std::vector<blueprint::Diagnostic>{};
    if (asset == nullptr || asset->program == nullptr) {
        instance_id_ = 0;
        return;
    }
    instance_id_ = runtime_.spawn(asset_id_, "Door");
}

void BlueprintSession::begin_play() {
    if (instance_id_ == 0) {
        bind_asset();
    }
    if (instance_id_ == 0) {
        status_ = "Blueprint has no runnable program";
        return;
    }
    // Clear a breakpoint pause so BeginPlay starts from a clean frame; the
    // breakpoints themselves stay armed.
    if (debugger_.paused()) {
        const bool was_enabled = debugger_.enabled();
        debugger_.set_enabled(false);
        debugger_.set_enabled(was_enabled);
    }
    const blueprint::RunReport report = runtime_.begin_play();
    set_report(report);
    if (!report.paused && !report.watchdog && report.errors.empty()) {
        status_ = "BeginPlay complete: Gold=3, DoorOpen=true";
    }
}

void BlueprintSession::tick(f32 delta_seconds) {
    if (instance_id_ == 0) {
        return;
    }
    const blueprint::RunReport report = runtime_.tick(delta_seconds);
    set_report(report);
    if (!report.paused && !report.watchdog && report.errors.empty()) {
        status_ = std::format("Tick: door.open={} door.closed={}", open_calls_, closed_calls_);
    }
}

void BlueprintSession::resume(bool step) {
    if (!debugger_.paused()) {
        begin_play();
        tick(1.0f / 60.0f);
        return;
    }
    const blueprint::RunReport report = runtime_.resume_paused(step);
    set_report(report);
}

void BlueprintSession::set_report(const blueprint::RunReport& report) {
    if (report.paused) {
        status_ = std::format("Paused: {}", debugger_.state().status);
    } else if (report.watchdog) {
        status_ = "Watchdog exceeded 10k instructions; instance disabled";
    } else if (!report.errors.empty()) {
        status_ = std::format("VM error: {}", report.errors.front());
    } else if (report.completed > 0) {
        status_ = std::format("Ran {} instance(s), {} instructions", report.completed,
                              report.instructions);
    }
}

blueprint::CompileReadiness BlueprintSession::compile_readiness() const {
    // Read-only: hash_graph is a pure serialization and the Runtime overload
    // only inspects its side table. No compile, reload, bind or diagnostics.
    const blueprint::CompileReadiness from_host =
        runtime_.compile_state(asset_id_, blueprint::hash_graph(graph_));
    // After a failed reload the editor still holds the rejected edit while the
    // runtime kept the last-good graph. Report the latched failure in that case.
    if (from_host == blueprint::CompileReadiness::Stale) {
        const blueprint::CompileReadiness from_asset = runtime_.compile_state(asset_id_);
        if (from_asset == blueprint::CompileReadiness::Failed) {
            return from_asset;
        }
    }
    return from_host;
}

std::string BlueprintSession::status() const {
    if (!compile_readiness_enabled() || asset_id_ == 0) {
        return status_;
    }
    const blueprint::CompileReadiness state = compile_readiness();
    if (state == blueprint::CompileReadiness::Excluded) {
        return status_;
    }
    return std::format("{} [{}]", status_,
                       std::string(blueprint::compile_readiness_name(state)));
}

bool BlueprintSession::compile() {
    if (asset_id_ == 0) {
        bind_asset();
        dirty_ = false;
        return instance_id_ != 0;
    }
    // Exactly one reload. With readiness opted in, reload_asset() updates its
    // side table as part of this same call; there is no second compile.
    last_reload_ = runtime_.reload_asset(asset_id_, graph_);
    diagnostics_ = last_reload_.diagnostics;
    if (!last_reload_.ok) {
        status_ = diagnostics_.empty() ? "Hot reload failed" : "Hot reload failed: " +
                                                                 diagnostics_.front().message;
        return false;
    }
    const blueprint::BlueprintAsset* asset = runtime_.find_asset(asset_id_);
    if (instance_id_ == 0 || runtime_.find_instance(instance_id_) == nullptr) {
        instance_id_ = asset != nullptr ? runtime_.spawn(asset_id_, "Door") : 0;
        if (instance_id_ != 0) {
            (void)runtime_.begin_play();
        }
    }
    dirty_ = false;
    status_ = std::format("Hot reload ok: {} preserved, {} reset", last_reload_.preserved_values,
                          last_reload_.reset_values);
    return true;
}

void BlueprintSession::bump_gold_default() {
    for (blueprint::Variable& variable : graph_.variables) {
        if (variable.name != "Gold") {
            continue;
        }
        variable.default_value.integer += 1;
        mark_dirty();
        if (compile()) {
            status_ = std::format("Hot reload: Gold default {} (live values preserved)",
                                  variable.default_value.integer);
        }
        return;
    }
}

void BlueprintSession::reset_runtime_state() {
    if (asset_id_ == 0) {
        load_demo();
        return;
    }
    if (instance_id_ != 0) {
        (void)runtime_.destroy_instance(instance_id_);
    }
    instance_id_ = runtime_.spawn(asset_id_, "Door");
    if (instance_id_ != 0) {
        begin_play();
    }
}

bool BlueprintSession::save(std::string* error) {
    std::error_code code;
    std::filesystem::create_directories(path_.parent_path(), code);
    if (!blueprint::save_graph(path_, graph_, error)) {
        return false;
    }
    dirty_ = false;
    status_ = std::format("Saved {}", path_.string());
    return true;
}

bool BlueprintSession::load(std::string* error) {
    blueprint::Graph loaded;
    if (!blueprint::load_graph(path_, loaded, error)) {
        return false;
    }
    runtime_.clear();
    debugger_ = blueprint::Debugger{};
    runtime_.set_debugger(&debugger_);
    graph_ = std::move(loaded);
    bind_asset();
    if (instance_id_ != 0) {
        begin_play();
    }
    dirty_ = false;
    status_ = instance_id_ != 0 ? std::format("Loaded {}", path_.string())
                                : "Loaded graph but compilation failed";
    return instance_id_ != 0;
}

const blueprint::Program* BlueprintSession::program() const noexcept {
    const blueprint::BlueprintAsset* asset = runtime_.find_asset(asset_id_);
    return asset != nullptr ? asset->program.get() : nullptr;
}

std::vector<BlueprintVariableRow> BlueprintSession::variables() const {
    std::vector<BlueprintVariableRow> rows;
    if (debugger_.paused()) {
        for (const blueprint::VariableView& view : debugger_.state().variables) {
            rows.push_back({view.name, blueprint::value_type_name(view.type), view.value});
        }
        return rows;
    }
    const blueprint::BlueprintInstance* instance = runtime_.find_instance(instance_id_);
    const blueprint::Program* program_ptr = program();
    if (instance == nullptr || program_ptr == nullptr) {
        return rows;
    }
    const std::vector<blueprint::Value>& values = instance->vm.variable_values();
    for (usize index = 0; index < program_ptr->variables.size(); ++index) {
        const blueprint::VariableDef& definition = program_ptr->variables[index];
        rows.push_back({definition.name, blueprint::value_type_name(definition.type),
                        index < values.size()
                            ? blueprint::value_to_string(values[index], program_ptr->strings)
                            : std::string{"<missing>"}});
    }
    return rows;
}

} // namespace whale::editor
