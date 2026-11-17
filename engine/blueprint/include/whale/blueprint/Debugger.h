#pragma once

#include "whale/blueprint/VM.h"

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace whale::blueprint {

struct VariableView {
    Guid id = kInvalidGuid;
    std::string name;
    ValueType type = ValueType::None;
    std::string value;
};

struct WatchView {
    std::string expression;
    bool found = false;
    std::string value;
};

struct FrameView {
    std::string chunk;
    u32 pc = 0;
};

struct DebuggerState {
    bool enabled = true;
    bool paused = false;
    bool pause_all_armed = false;
    InstanceId instance = 0;
    Guid node = kInvalidGuid;
    Guid previous_node = kInvalidGuid;
    u32 chunk = 0;
    u32 pc = 0;
    u32 instructions = 0;
    std::string entry_name;
    std::string status;
    std::vector<VariableView> variables;
    std::vector<WatchView> watches;
    std::vector<FrameView> frames;
};

// Node/instruction breakpoints, pause-one/pause-all, step, continue, locals and
// watches. The debugger is a policy object: the VM calls handle() before each
// instruction and pauses in place, so frames and registers survive a resume.
class Debugger {
public:
    void set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept { return state_.enabled; }

    void set_node_breakpoint(Guid node, bool enabled);
    void toggle_node_breakpoint(Guid node);
    [[nodiscard]] bool has_node_breakpoint(Guid node) const noexcept;
    void set_instruction_breakpoint(u32 chunk, u32 pc, bool enabled);
    void toggle_instruction_breakpoint(u32 chunk, u32 pc);
    void clear_breakpoints();
    [[nodiscard]] usize node_breakpoint_count() const noexcept {
        return node_breakpoints_.size();
    }

    // Arms pause-all; the first instruction executed after arming pauses.
    void pause_all();
    [[nodiscard]] bool pause_all_armed() const noexcept { return state_.pause_all_armed; }
    // Resume the paused instance at the current instruction.
    void resume();
    // Execute exactly one instruction and pause at the next.
    void step();
    [[nodiscard]] bool paused() const noexcept { return state_.paused; }
    [[nodiscard]] InstanceId paused_instance() const noexcept { return state_.instance; }

    // Called by the runtime when a new event/function entry begins, so node
    // suppression and previous-node tracking reset without disturbing a resume.
    void on_run_start(InstanceId instance);
    // VM hook. Returns true when the VM must stop before executing the current
    // instruction.
    [[nodiscard]] bool handle(const VM& vm);
    // Called by the runtime when a run ends without pausing.
    void notify_finished(InstanceId instance, VmResult result, std::string_view error);

    void add_watch(std::string name);
    void remove_watch(std::string_view name);
    [[nodiscard]] const std::vector<std::string>& watch_names() const noexcept {
        return watch_names_;
    }

    [[nodiscard]] const DebuggerState& state() const noexcept { return state_; }
    [[nodiscard]] DebuggerState& state() noexcept { return state_; }

private:
    void capture(const VM& vm);
    void refresh_watches(const VM& vm);

    DebuggerState state_;
    std::unordered_set<Guid> node_breakpoints_;
    std::unordered_set<u64> instruction_breakpoints_;
    std::vector<std::string> watch_names_;
    Guid last_node_ = kInvalidGuid;
    // Node breakpoint already reported during this run; expression instructions
    // of the same node revisit a different source node, so the suppression lives
    // until the run ends rather than until the next instruction.
    Guid suppress_node_ = kInvalidGuid;
    bool stepping_ = false;
    bool skip_once_ = false;
    bool pause_all_hit_ = false;
};

} // namespace whale::blueprint
