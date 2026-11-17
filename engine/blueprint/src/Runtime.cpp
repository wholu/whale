#include "whale/blueprint/Runtime.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <format>

namespace whale::blueprint {
namespace {

constexpr char kRuntimeLogCategory[] = "blueprint.runtime";

struct ReloadValues {
    std::vector<Value> values;
    u32 preserved = 0;
    u32 reset = 0;
    std::vector<std::string> warnings;
};

ReloadValues match_reload_values(const Program* previous, const std::vector<Value>& old_values,
                                 const Program& next) {
    ReloadValues result;
    result.values.reserve(next.variables.size());
    for (const VariableDef& definition : next.variables) {
        result.values.push_back(definition.default_value);
    }
    if (previous == nullptr) {
        result.reset = static_cast<u32>(next.variables.size());
        return result;
    }
    for (usize new_index = 0; new_index < next.variables.size(); ++new_index) {
        const VariableDef& definition = next.variables[new_index];
        usize old_index = previous->variables.size();
        for (usize index = 0; index < previous->variables.size(); ++index) {
            if (previous->variables[index].id == definition.id) {
                old_index = index;
                break;
            }
        }
        if (old_index == previous->variables.size()) {
            for (usize index = 0; index < previous->variables.size(); ++index) {
                if (previous->variables[index].name == definition.name &&
                    previous->variables[index].type == definition.type) {
                    old_index = index;
                    break;
                }
            }
        }
        if (old_index < previous->variables.size() && old_index < old_values.size() &&
            old_values[old_index].type == definition.type) {
            result.values[new_index] = old_values[old_index];
            ++result.preserved;
        } else {
            ++result.reset;
            if (old_index < previous->variables.size()) {
                result.warnings.push_back(
                    std::format("variable '{}' changed type; reset to default", definition.name));
            } else {
                result.warnings.push_back(
                    std::format("new variable '{}' initialized to default", definition.name));
            }
        }
    }
    for (const VariableDef& old_definition : previous->variables) {
        const bool still_exists =
            std::any_of(next.variables.begin(), next.variables.end(),
                        [&old_definition](const VariableDef& candidate) {
                            if (candidate.id == old_definition.id) {
                                return true;
                            }
                            return candidate.name == old_definition.name &&
                                   candidate.type == old_definition.type;
                        });
        if (!still_exists) {
            result.warnings.push_back(
                std::format("variable '{}' was removed", old_definition.name));
        }
    }
    return result;
}

} // namespace

u64 Runtime::add_asset(std::string name, Graph graph) {
    auto asset = std::make_unique<BlueprintAsset>();
    asset->id = next_asset_id_++;
    asset->name = name.empty() ? graph.name : std::move(name);
    asset->hash = hash_graph(graph);
    const auto cached = cache_.find(asset->hash);
    if (cached != cache_.end()) {
        asset->program = cached->second;
        asset->generation = 1;
    } else {
        CompileResult compiled = compile_graph(graph, natives_);
        asset->diagnostics = compiled.diagnostics;
        asset->hash = compiled.hash;
        if (compiled.ok) {
            asset->program = compiled.program;
            cache_.emplace(compiled.hash, compiled.program);
        } else {
            log_diagnostics(kRuntimeLogCategory, compiled.diagnostics);
        }
    }
    asset->graph = std::move(graph);
    const u64 id = asset->id;
    if (readiness_enabled_) {
        CompileReadinessState state;
        state.authored_hash = asset->hash;
        state.compiled_hash = asset->program != nullptr ? asset->program->hash : 0;
        state.last_compile_ok = asset->program != nullptr;
        state.has_program = asset->program != nullptr;
        write_readiness(id, state);
    }
    assets_.push_back(std::move(asset));
    return id;
}

BlueprintAsset* Runtime::find_asset(u64 id) noexcept {
    for (const std::unique_ptr<BlueprintAsset>& asset : assets_) {
        if (asset->id == id) {
            return asset.get();
        }
    }
    return nullptr;
}

const BlueprintAsset* Runtime::find_asset(u64 id) const noexcept {
    for (const std::unique_ptr<BlueprintAsset>& asset : assets_) {
        if (asset->id == id) {
            return asset.get();
        }
    }
    return nullptr;
}

CompileReadiness Runtime::evaluate_readiness(const ReadinessEntry& entry,
                                             u64 authored_hash) const noexcept {
    const CompileReadinessState& state = entry.state;
    if (!state.has_program) {
        return CompileReadiness::Excluded;
    }
    // Stale outranks a latched failure: an edit after the last good compile is
    // reported as Stale even though the previous attempt failed. A failed
    // reload does not advance the accepted authoring hash, so a pure failure
    // still has authored_hash == compiled_hash and lands in Failed.
    if (state.authored_hash != state.compiled_hash || authored_hash != state.compiled_hash) {
        return CompileReadiness::Stale;
    }
    if (!state.last_compile_ok) {
        return CompileReadiness::Failed;
    }
    return CompileReadiness::UpToDate;
}

void Runtime::write_readiness(u64 id, const CompileReadinessState& state) {
    readiness_[id].state = state;
}

void Runtime::note_authored_graph(u64 id, const Graph& graph) {
    if (!readiness_enabled_) {
        return;
    }
    auto entry = readiness_.find(id);
    if (entry == readiness_.end()) {
        return;
    }
    // Record the edit only. No compile, no bind, no program/generation change,
    // no diagnostics change. The asset's authored graph is left alone so the
    // last-good-program semantics of reload_asset remain intact.
    entry->second.state.authored_hash = hash_graph(graph);
}

CompileReadiness Runtime::compile_state(u64 id) const {
    if (!readiness_enabled_) {
        return CompileReadiness::Excluded;
    }
    const auto entry = readiness_.find(id);
    if (entry == readiness_.end()) {
        return CompileReadiness::Excluded;
    }
    const BlueprintAsset* asset = find_asset(id);
    if (asset == nullptr || asset->program == nullptr) {
        return CompileReadiness::Excluded;
    }
    return evaluate_readiness(entry->second, hash_graph(asset->graph));
}

CompileReadiness Runtime::compile_state(u64 id, u64 authored_hash) const noexcept {
    if (!readiness_enabled_) {
        return CompileReadiness::Excluded;
    }
    const auto entry = readiness_.find(id);
    if (entry == readiness_.end()) {
        return CompileReadiness::Excluded;
    }
    const BlueprintAsset* asset = find_asset(id);
    if (asset == nullptr || asset->program == nullptr) {
        return CompileReadiness::Excluded;
    }
    return evaluate_readiness(entry->second, authored_hash);
}

CompileReadinessSummary Runtime::compile_state_summary() const {
    CompileReadinessSummary summary;
    if (!readiness_enabled_) {
        return summary;
    }
    const auto rank = [](CompileReadiness state) -> int {
        switch (state) {
        case CompileReadiness::Stale:
            return 4;
        case CompileReadiness::Failed:
            return 3;
        case CompileReadiness::UpToDate:
            return 2;
        case CompileReadiness::Excluded:
        case CompileReadiness::Compiling:
            return 1; // Compiling is unreachable in Whale.
        }
        return 1;
    };
    for (const std::unique_ptr<BlueprintAsset>& asset : assets_) {
        const CompileReadiness state = compile_state(asset->id);
        switch (state) {
        case CompileReadiness::UpToDate:
            ++summary.counts.up_to_date;
            break;
        case CompileReadiness::Stale:
            ++summary.counts.stale;
            break;
        case CompileReadiness::Failed:
            ++summary.counts.failed;
            break;
        case CompileReadiness::Excluded:
            ++summary.counts.excluded;
            break;
        case CompileReadiness::Compiling:
            break; // Unreachable in Whale.
        }
        if (rank(state) > rank(summary.worst)) {
            summary.worst = state;
        }
    }
    return summary;
}

bool Runtime::compile_readiness_state(u64 id, CompileReadinessState& out) const noexcept {
    if (!readiness_enabled_) {
        return false;
    }
    const auto entry = readiness_.find(id);
    if (entry == readiness_.end()) {
        return false;
    }
    out = entry->second.state;
    return true;
}

ReloadReport Runtime::reload_asset(u64 id, Graph graph) {
    ++reload_count_;
    ReloadReport report;
    BlueprintAsset* asset = find_asset(id);
    if (asset == nullptr) {
        report.diagnostics.push_back(
            {DiagnosticSeverity::Error, kInvalidGuid, kInvalidGuid, "asset does not exist"});
        return report;
    }
    report.old_hash = asset->hash;
    report.new_hash = hash_graph(graph);
    std::shared_ptr<const Program> next;
    const auto cached = cache_.find(report.new_hash);
    if (cached != cache_.end()) {
        next = cached->second;
        report.from_cache = true;
    } else {
        CompileResult compiled = compile_graph(graph, natives_);
        report.diagnostics = compiled.diagnostics;
        if (!compiled.ok || compiled.program == nullptr) {
            log_diagnostics(kRuntimeLogCategory, compiled.diagnostics);
            if (readiness_enabled_) {
                const auto entry = readiness_.find(id);
                if (entry != readiness_.end()) {
                    // Latch the failure. The last-good program and graph are
                    // untouched, so the rejected edit is not the authored hash.
                    entry->second.state.last_compile_ok = false;
                    entry->second.state.authored_hash = entry->second.state.compiled_hash;
                }
            }
            return report;
        }
        next = compiled.program;
        cache_.emplace(report.new_hash, next);
    }

    for (const std::unique_ptr<BlueprintInstance>& instance : instances_) {
        if (instance->asset_id != id || instance->vm.program() == nullptr) {
            continue;
        }
        const std::shared_ptr<const Program> previous_program = instance->vm.program();
        const std::vector<Value> old_values = instance->vm.variable_values();
        ReloadValues matched =
            match_reload_values(previous_program.get(), old_values, *next);
        if (debugger_ != nullptr && debugger_->paused() &&
            debugger_->paused_instance() == instance->id) {
            const bool was_enabled = debugger_->enabled();
            debugger_->set_enabled(false);
            debugger_->set_enabled(was_enabled);
        }
        instance->vm.bind(next, &natives_);
        ++bind_count_;
        for (usize index = 0; index < matched.values.size(); ++index) {
            instance->vm.set_variable_value(static_cast<u32>(index), matched.values[index]);
        }
        report.preserved_values += matched.preserved;
        report.reset_values += matched.reset;
        report.warnings.insert(report.warnings.end(), matched.warnings.begin(),
                               matched.warnings.end());
    }

    asset->graph = std::move(graph);
    asset->program = next;
    asset->hash = report.new_hash;
    asset->diagnostics = report.diagnostics;
    ++asset->generation;
    if (readiness_enabled_) {
        CompileReadinessState state;
        state.authored_hash = report.new_hash;
        state.compiled_hash = next->hash;
        state.last_compile_ok = true;
        state.has_program = true;
        write_readiness(id, state);
    }
    report.ok = true;
    for (const std::string& warning : report.warnings) {
        WHALE_LOG_WARN(kRuntimeLogCategory, "reload '{}': {}", asset->name, warning);
    }
    return report;
}

InstanceId Runtime::spawn(u64 asset_id, std::string name) {
    BlueprintAsset* asset = find_asset(asset_id);
    if (asset == nullptr || asset->program == nullptr) {
        return 0;
    }
    auto instance = std::make_unique<BlueprintInstance>();
    instance->id = next_instance_id_++;
    instance->asset_id = asset_id;
    instance->name = name.empty() ? std::format("{}.{}", asset->name, instance->id)
                                  : std::move(name);
    instance->vm = VM(instance->id);
    instance->vm.bind(asset->program, &natives_);
    const InstanceId id = instance->id;
    instances_.push_back(std::move(instance));
    return id;
}

bool Runtime::destroy_instance(InstanceId id) {
    const auto before = instances_.size();
    std::erase_if(instances_, [id](const std::unique_ptr<BlueprintInstance>& instance) {
        return instance->id == id;
    });
    return instances_.size() != before;
}

BlueprintInstance* Runtime::find_instance(InstanceId id) noexcept {
    for (const std::unique_ptr<BlueprintInstance>& instance : instances_) {
        if (instance->id == id) {
            return instance.get();
        }
    }
    return nullptr;
}

const BlueprintInstance* Runtime::find_instance(InstanceId id) const noexcept {
    for (const std::unique_ptr<BlueprintInstance>& instance : instances_) {
        if (instance->id == id) {
            return instance.get();
        }
    }
    return nullptr;
}

RunReport Runtime::run_event(BlueprintInstance& instance, EventKind kind, std::string_view custom,
                             const Value* args, u32 count) {
    RunReport report;
    const BlueprintAsset* asset = find_asset(instance.asset_id);
    if (asset == nullptr || asset->program == nullptr || instance.disabled) {
        return report;
    }
    const std::shared_ptr<const Program>& program = instance.vm.program();
    if (program == nullptr || program->find_event(kind, custom) == nullptr) {
        return report;
    }
    if (debugger_ != nullptr && debugger_->paused() &&
        debugger_->paused_instance() == instance.id) {
        // A paused instance keeps its frame; the next tick must not restart it.
        report.paused = true;
        return report;
    }
    if (!instance.vm.begin_event(kind, custom, args, count)) {
        return report;
    }
    if (debugger_ != nullptr) {
        debugger_->on_run_start(instance.id);
    }
    ++report.instances;
    const DebugHook hook = [this](const VM& vm) {
        return debugger_ != nullptr && debugger_->handle(vm);
    };
    const VmSummary summary = instance.vm.run(hook);
    report.instructions += summary.instructions;
    switch (summary.result) {
    case VmResult::Completed:
        ++report.completed;
        break;
    case VmResult::Paused:
        report.paused = true;
        break;
    case VmResult::BudgetExceeded:
        report.watchdog = true;
        instance.disabled = true;
        ++instance.watchdog_trips;
        report.errors.push_back(summary.error);
        break;
    case VmResult::Error:
        report.errors.push_back(summary.error);
        break;
    case VmResult::NoEntry:
        break;
    case VmResult::Disabled:
        break;
    }
    if (debugger_ != nullptr) {
        debugger_->notify_finished(instance.id, summary.result, summary.error);
    }
    return report;
}

RunReport Runtime::dispatch(EventKind kind, const Value* args, u32 count, InstanceId target) {
    RunReport report;
    for (const std::unique_ptr<BlueprintInstance>& instance : instances_) {
        if (target != 0 && instance->id != target) {
            continue;
        }
        const RunReport partial = run_event(*instance, kind, {}, args, count);
        report.instances += partial.instances;
        report.completed += partial.completed;
        report.instructions += partial.instructions;
        report.watchdog = report.watchdog || partial.watchdog;
        report.errors.insert(report.errors.end(), partial.errors.begin(), partial.errors.end());
        if (partial.paused) {
            report.paused = true;
            break;
        }
    }
    return report;
}

RunReport Runtime::dispatch_custom(std::string_view name, const Value* args, u32 count,
                                   InstanceId target) {
    RunReport report;
    for (const std::unique_ptr<BlueprintInstance>& instance : instances_) {
        if (target != 0 && instance->id != target) {
            continue;
        }
        const RunReport partial = run_event(*instance, EventKind::Custom, name, args, count);
        report.instances += partial.instances;
        report.completed += partial.completed;
        report.instructions += partial.instructions;
        report.watchdog = report.watchdog || partial.watchdog;
        report.errors.insert(report.errors.end(), partial.errors.begin(), partial.errors.end());
        if (partial.paused) {
            report.paused = true;
            break;
        }
    }
    return report;
}

RunReport Runtime::begin_play() {
    return dispatch(EventKind::BeginPlay);
}

RunReport Runtime::tick(f32 delta_seconds) {
    const Value delta = Value::real(delta_seconds);
    return dispatch(EventKind::Tick, &delta, 1);
}

RunReport Runtime::resume_paused(bool step) {
    RunReport report;
    if (debugger_ == nullptr || !debugger_->paused()) {
        return report;
    }
    BlueprintInstance* instance = find_instance(debugger_->paused_instance());
    if (instance == nullptr || !instance->vm.paused()) {
        return report;
    }
    if (step) {
        debugger_->step();
    } else {
        debugger_->resume();
    }
    const DebugHook hook = [this](const VM& vm) {
        return debugger_ != nullptr && debugger_->handle(vm);
    };
    const VmSummary summary = instance->vm.run(hook);
    report.instances = 1;
    report.instructions = summary.instructions;
    switch (summary.result) {
    case VmResult::Completed:
        report.completed = 1;
        break;
    case VmResult::Paused:
        report.paused = true;
        break;
    case VmResult::BudgetExceeded:
        report.watchdog = true;
        instance->disabled = true;
        ++instance->watchdog_trips;
        report.errors.push_back(summary.error);
        break;
    case VmResult::Error:
        report.errors.push_back(summary.error);
        break;
    case VmResult::NoEntry:
    case VmResult::Disabled:
        break;
    }
    debugger_->notify_finished(instance->id, summary.result, summary.error);
    return report;
}

bool Runtime::call_function(InstanceId id, const Value* args, u32 count, Value& out,
                            std::string* error) {
    BlueprintInstance* instance = find_instance(id);
    if (instance == nullptr || instance->vm.program() == nullptr) {
        if (error != nullptr) {
            *error = "instance does not exist";
        }
        return false;
    }
    if (debugger_ != nullptr && debugger_->paused() &&
        debugger_->paused_instance() == instance->id) {
        if (error != nullptr) {
            *error = "instance is paused at a breakpoint";
        }
        return false;
    }
    const std::shared_ptr<const Program>& program = instance->vm.program();
    if (program->kind != GraphKind::Function || program->chunks.empty()) {
        if (error != nullptr) {
            *error = "instance is not a function graph";
        }
        return false;
    }
    u32 chunk = program->chunks.size();
    for (usize index = 0; index < program->chunks.size(); ++index) {
        if (!program->chunks[index].is_event) {
            chunk = static_cast<u32>(index);
            break;
        }
    }
    if (chunk >= program->chunks.size()) {
        if (error != nullptr) {
            *error = "function chunk does not exist";
        }
        return false;
    }
    if (!instance->vm.begin_function(chunk, args, count)) {
        if (error != nullptr) {
            *error = "failed to enter the function";
        }
        return false;
    }
    if (debugger_ != nullptr) {
        debugger_->on_run_start(id);
    }
    const DebugHook hook = [this](const VM& vm) {
        return debugger_ != nullptr && debugger_->handle(vm);
    };
    const VmSummary summary = instance->vm.run(hook);
    if (debugger_ != nullptr) {
        debugger_->notify_finished(id, summary.result, summary.error);
    }
    if (summary.result != VmResult::Completed) {
        if (error != nullptr) {
            *error = summary.error.empty() ? vm_result_name(summary.result) : summary.error;
        }
        return false;
    }
    out = instance->vm.last_return_value();
    return true;
}

void Runtime::clear_program_cache() {
    cache_.clear();
}

void Runtime::clear() {
    instances_.clear();
    assets_.clear();
    cache_.clear();
    readiness_.clear();
    next_asset_id_ = 1;
    next_instance_id_ = 1;
    reload_count_ = 0;
    bind_count_ = 0;
}

} // namespace whale::blueprint
