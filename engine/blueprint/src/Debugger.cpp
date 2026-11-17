#include "whale/blueprint/Debugger.h"

#include <algorithm>
#include <format>

namespace whale::blueprint {
namespace {

u64 instruction_key(u32 chunk, u32 pc) {
    return (static_cast<u64>(chunk) << 32) | static_cast<u64>(pc);
}

} // namespace

void Debugger::set_enabled(bool enabled) {
    state_.enabled = enabled;
    if (!enabled) {
        state_.paused = false;
        state_.pause_all_armed = false;
        pause_all_hit_ = false;
        stepping_ = false;
        skip_once_ = false;
    }
}

void Debugger::set_node_breakpoint(Guid node, bool enabled) {
    if (node == kInvalidGuid) {
        return;
    }
    if (enabled) {
        node_breakpoints_.insert(node);
    } else {
        node_breakpoints_.erase(node);
    }
}

void Debugger::toggle_node_breakpoint(Guid node) {
    set_node_breakpoint(node, !has_node_breakpoint(node));
}

bool Debugger::has_node_breakpoint(Guid node) const noexcept {
    return node_breakpoints_.contains(node);
}

void Debugger::set_instruction_breakpoint(u32 chunk, u32 pc, bool enabled) {
    if (enabled) {
        instruction_breakpoints_.insert(instruction_key(chunk, pc));
    } else {
        instruction_breakpoints_.erase(instruction_key(chunk, pc));
    }
}

void Debugger::toggle_instruction_breakpoint(u32 chunk, u32 pc) {
    const u64 key = instruction_key(chunk, pc);
    if (instruction_breakpoints_.contains(key)) {
        instruction_breakpoints_.erase(key);
    } else {
        instruction_breakpoints_.insert(key);
    }
}

void Debugger::clear_breakpoints() {
    node_breakpoints_.clear();
    instruction_breakpoints_.clear();
}

void Debugger::pause_all() {
    state_.pause_all_armed = true;
    pause_all_hit_ = false;
    state_.status = "pause all armed";
}

void Debugger::resume() {
    if (!state_.paused) {
        return;
    }
    state_.paused = false;
    stepping_ = false;
    skip_once_ = true;
    state_.status = "running";
}

void Debugger::step() {
    if (!state_.paused) {
        return;
    }
    state_.paused = false;
    stepping_ = true;
    skip_once_ = true;
    state_.status = "stepping";
}

void Debugger::on_run_start(InstanceId instance) {
    state_.instance = instance;
    state_.previous_node = kInvalidGuid;
    last_node_ = kInvalidGuid;
    suppress_node_ = kInvalidGuid;
    skip_once_ = false;
    stepping_ = false;
}

bool Debugger::handle(const VM& vm) {
    if (!state_.enabled || vm.program() == nullptr) {
        return false;
    }
    const Guid node = vm.current_node();
    const bool entered = node != kInvalidGuid && node != last_node_;
    if (entered) {
        state_.previous_node = last_node_;
        last_node_ = node;
    }
    if (skip_once_) {
        skip_once_ = false;
        return false;
    }

    bool hit = false;
    std::string reason;
    if (stepping_) {
        hit = true;
        reason = "step";
    } else if (state_.pause_all_armed && !pause_all_hit_) {
        hit = true;
        reason = "pause all";
    } else {
        // Node breakpoints fire on node entry, not on every instruction the
        // node lowers to, so continue does not stop repeatedly inside one node.
        if (entered && node != suppress_node_ && node_breakpoints_.contains(node)) {
            hit = true;
            reason = "node breakpoint";
        }
        if (!hit && instruction_breakpoints_.contains(
                        instruction_key(vm.current_chunk(), vm.current_pc()))) {
            hit = true;
            reason = "instruction breakpoint";
        }
    }

    if (!hit) {
        return false;
    }

    capture(vm);
    state_.paused = true;
    state_.status = reason;
    if (reason == "node breakpoint") {
        suppress_node_ = node;
    }
    stepping_ = false;
    skip_once_ = false;
    if (state_.pause_all_armed) {
        pause_all_hit_ = true;
    }
    return true;
}

void Debugger::capture(const VM& vm) {
    const std::shared_ptr<const Program>& program = vm.program();
    if (program == nullptr) {
        return;
    }
    state_.instance = vm.id();
    state_.node = vm.current_node();
    state_.chunk = vm.current_chunk();
    state_.pc = vm.current_pc();
    state_.instructions = vm.instructions_executed();
    state_.paused = true;
    if (state_.chunk < program->chunks.size()) {
        state_.entry_name = program->chunks[state_.chunk].name;
    }
    state_.variables.clear();
    state_.variables.reserve(program->variables.size());
    const std::vector<Value>& values = vm.variable_values();
    for (usize index = 0; index < program->variables.size(); ++index) {
        const VariableDef& definition = program->variables[index];
        VariableView view;
        view.id = definition.id;
        view.name = definition.name;
        view.type = definition.type;
        view.value = index < values.size() ? value_to_string(values[index], program->strings)
                                           : std::string{"<missing>"};
        state_.variables.push_back(std::move(view));
    }
    state_.frames.clear();
    for (u32 index = 0; index < vm.frame_count(); ++index) {
        const FrameInfo info = vm.frame_info(index);
        state_.frames.push_back({info.name, info.pc});
    }
    refresh_watches(vm);
}

void Debugger::refresh_watches(const VM& vm) {
    state_.watches.clear();
    const std::shared_ptr<const Program>& program = vm.program();
    if (program == nullptr) {
        return;
    }
    const std::vector<Value>& values = vm.variable_values();
    for (const std::string& name : watch_names_) {
        WatchView watch;
        watch.expression = name;
        for (usize index = 0; index < program->variables.size(); ++index) {
            if (program->variables[index].name != name) {
                continue;
            }
            watch.found = true;
            watch.value = index < values.size()
                              ? value_to_string(values[index], program->strings)
                              : std::string{"<missing>"};
            break;
        }
        state_.watches.push_back(std::move(watch));
    }
}

void Debugger::notify_finished(InstanceId instance, VmResult result, std::string_view error) {
    if (result == VmResult::Paused) {
        return;
    }
    if (state_.instance == instance) {
        state_.paused = false;
    }
    if (result == VmResult::Completed) {
        state_.status = std::format("instance {} completed", instance);
    } else if (result == VmResult::BudgetExceeded) {
        state_.status = std::format("instance {} watchdog: {}", instance, error);
    } else if (result == VmResult::Error) {
        state_.status = std::format("instance {} error: {}", instance, error);
    } else if (result == VmResult::NoEntry) {
        state_.status = std::format("instance {} has no entry", instance);
    }
}

void Debugger::add_watch(std::string name) {
    if (name.empty()) {
        return;
    }
    if (std::find(watch_names_.begin(), watch_names_.end(), name) != watch_names_.end()) {
        return;
    }
    watch_names_.push_back(std::move(name));
}

void Debugger::remove_watch(std::string_view name) {
    std::erase_if(watch_names_,
                  [name](const std::string& candidate) { return candidate == name; });
    std::erase_if(state_.watches,
                  [name](const WatchView& view) { return view.expression == name; });
}

} // namespace whale::blueprint
