#pragma once

#include "whale/scriptvm/Bytecode.h"
#include "whale/scriptvm/Host.h"

#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace whale::scriptvm {

enum class RunStatus : u8 {
    Ok = 0,
    RuntimeError,
    BudgetExceeded,
    CallDepthExceeded,
    EntryNotFound,
    ArgumentMismatch,
    HostNotFound,
    BadProgram,
};

[[nodiscard]] const char* run_status_name(RunStatus status) noexcept;

struct VmLimits {
    u32 instruction_budget = 100'000;
    u32 call_depth = 64;
    u32 stack_values = 4096;
};

struct RunResult {
    RunStatus status = RunStatus::BadProgram;
    Value value = Value::unit();
    u32 instructions = 0;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return status == RunStatus::Ok; }
};

// Stack VM over an immutable Program. Each run is independent and deterministic:
// no clock, no threads, no allocation observable by the script. Every operand is
// bounds checked and every value carries its type, so malformed bytecode fails
// with a RuntimeError instead of touching out-of-range memory.
class VM {
public:
    VM(std::shared_ptr<const Program> program, const HostRegistry& hosts)
        : program_(std::move(program)), hosts_(&hosts) {}

    [[nodiscard]] RunResult run(std::string_view entry, std::span<const Value> arguments,
                                VmLimits limits = {}) const;

private:
    std::shared_ptr<const Program> program_;
    const HostRegistry* hosts_ = nullptr;
};

} // namespace whale::scriptvm
