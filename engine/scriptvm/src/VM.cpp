#include "whale/scriptvm/VM.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <exception>
#include <format>
#include <utility>
#include <vector>

namespace whale::scriptvm {
namespace {

struct Frame {
    u32 function_index = 0;
    u32 pc = 0;
    u32 locals_base = 0;
    u32 stack_base = 0;
};

// Opt-in rebuild-safe dispatch.
// Everything borrowed from HostRegistry::find is copied into this scope object
// before the callback runs; a callback that calls add()/clear() can then never
// leave a dangling host pointer behind. This scope is Whale's stand-in for
// NumCallsInProgress guard; the generation is type-identity check.
struct PinnedHostCall {
    std::string name;
    std::vector<Type> parameters;
    Type return_type = Type::Unit;
    u64 generation = 0;
};

// was no code
// Whale has no RigVM property-type cache, so the "cheaper operand
// pass" is NOT ported — only the validated-input cache and host-external recheck.
constexpr u64 kExternalOffset = 14695981039346656037ull;
constexpr u64 kExternalPrime = 1099511628211ull;

u64 external_mix(u64 hash, u64 value) noexcept {
    hash ^= value;
    hash *= kExternalPrime;
    return hash;
}

// Hashes only the host functions the program actually calls, so adding an
// unrelated host changes the registry generation but not this signature hash.
[[nodiscard]] u64 host_externals_hash(const Program& program, const HostRegistry& hosts) noexcept {
    u64 hash = kExternalOffset;
    bool saw_host_call = false;
    for (const Function& function : program.functions) {
        for (const Instruction& instruction : function.code) {
            if (instruction.op != Op::CallHost) {
                continue;
            }
            saw_host_call = true;
            hash = external_mix(hash, 0x484f5348ull); // 'HOSH' marker
            hash = external_mix(hash, instruction.b); // arity the bytecode expects
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program.strings.size()) {
                return external_mix(hash, 0xdeadbeefull);
            }
            const std::string& name = program.strings[static_cast<usize>(instruction.imm)];
            hash = external_mix(hash, name.size());
            for (const char character : name) {
                hash = external_mix(hash, static_cast<u8>(character));
            }
            const HostFunction* host = hosts.find(name);
            if (host == nullptr) {
                return external_mix(hash, 0xfeedfaceull);
            }
            hash = external_mix(hash, host->parameters.size());
            for (const Type type : host->parameters) {
                hash = external_mix(hash, static_cast<u8>(type));
            }
            hash = external_mix(hash, static_cast<u8>(host->return_type));
        }
    }
    if (!saw_host_call) {
        hash = external_mix(hash, 0x4e4f4e45ull); // 'NONE' marker
    }
    return hash;
}

// The external half of validation: a changed registry must still satisfy every
// CallHost in the program. Mirrors the checks the interpreter performs at run
// time, but runs before the cache record is committed.
[[nodiscard]] bool check_host_externals(const Program& program, const HostRegistry& hosts,
                                        std::string& error) {
    error.clear();
    for (const Function& function : program.functions) {
        for (const Instruction& instruction : function.code) {
            if (instruction.op != Op::CallHost) {
                continue;
            }
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program.strings.size()) {
                error = std::format("host name index {} in '{}' is out of range", instruction.imm,
                                    function.name);
                return false;
            }
            const std::string& name = program.strings[static_cast<usize>(instruction.imm)];
            const HostFunction* host = hosts.find(name);
            if (host == nullptr) {
                error = std::format("host function '{}' is not registered", name);
                return false;
            }
            if (static_cast<usize>(instruction.b) != host->parameters.size()) {
                error = std::format("host '{}' expects {} argument(s), found {}", name,
                                    host->parameters.size(), instruction.b);
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] Value default_value(Type type) noexcept {
    switch (type) {
    case Type::I32:
        return Value::i32_value(0);
    case Type::F32:
        return Value::f32_bits(0);
    case Type::Bool:
        return Value::bool_value(false);
    case Type::String:
        return Value::string_value(0);
    case Type::Unit:
        break;
    }
    return Value::unit();
}

class Interpreter {
public:
    Interpreter(const Program& program, const HostRegistry& hosts, VmLimits limits)
        : program_(program), hosts_(hosts), limits_(limits) {
        frames_.reserve(limits_.call_depth);
        stack_.reserve(std::min(limits_.stack_values, 1024u));
    }

    [[nodiscard]] RunResult run(const Function& entry, std::span<const Value> arguments) {
        RunResult result;
        if (!start(entry, arguments, result)) {
            return result;
        }

        while (!frames_.empty() && !done_) {
            Frame& frame = frames_.back();
            const Function& function = program_.functions[frame.function_index];
            if (frame.pc >= function.code.size()) {
                fail(function, frame.pc, "function ran past the end of its code");
                break;
            }
            if (instructions_ >= limits_.instruction_budget) {
                status_ = RunStatus::BudgetExceeded;
                error_ = std::format("instruction budget {} exhausted", limits_.instruction_budget);
                break;
            }
            const Instruction instruction = function.code[frame.pc];
            const u32 pc = frame.pc;
            ++frame.pc;
            ++instructions_;
            if (!execute(function, frame, instruction, pc)) {
                break;
            }
        }

        result.status = status_;
        result.value = done_ ? return_value_ : Value::unit();
        result.instructions = instructions_;
        result.error = error_;
        return result;
    }

private:
    bool start(const Function& entry, std::span<const Value> arguments, RunResult& result) {
        if (arguments.size() != entry.parameters.size()) {
            result.status = RunStatus::ArgumentMismatch;
            result.error = std::format("entry '{}' expects {} argument(s), found {}", entry.name,
                                       entry.parameters.size(), arguments.size());
            return false;
        }
        for (usize index = 0; index < arguments.size(); ++index) {
            if (arguments[index].type != entry.parameters[index]) {
                result.status = RunStatus::ArgumentMismatch;
                result.error =
                    std::format("entry '{}' argument {} expects {}, found {}", entry.name, index + 1,
                                type_name(entry.parameters[index]), type_name(arguments[index].type));
                return false;
            }
        }
        if (!prepare_frame(static_cast<u32>(&entry - program_.functions.data()), arguments, 0)) {
            result.status = status_;
            result.error = error_;
            return false;
        }
        return true;
    }

    bool prepare_frame(u32 function_index, std::span<const Value> arguments, u32 caller_stack_base) {
        const Function& function = program_.functions[function_index];
        const usize locals_base = locals_.size();
        locals_.resize(locals_base + function.local_types.size());
        for (usize index = 0; index < function.local_types.size(); ++index) {
            locals_[locals_base + index] = default_value(function.local_types[index]);
        }
        for (usize index = 0; index < arguments.size(); ++index) {
            locals_[locals_base + index] = arguments[index];
        }
        Frame frame;
        frame.function_index = function_index;
        frame.pc = 0;
        frame.locals_base = static_cast<u32>(locals_base);
        frame.stack_base = caller_stack_base;
        frames_.push_back(frame);
        return true;
    }

    bool push(Value value) {
        if (stack_.size() >= limits_.stack_values) {
            status_ = RunStatus::RuntimeError;
            error_ = std::format("value stack limit {} exceeded", limits_.stack_values);
            return false;
        }
        stack_.push_back(value);
        return true;
    }

    bool pop(const Function& function, u32 pc, Value& value) {
        if (stack_.empty()) {
            return fail(function, pc, "value stack underflow");
        }
        value = stack_.back();
        stack_.pop_back();
        return true;
    }

    bool peek(const Function& function, u32 pc, Value& value) {
        if (stack_.empty()) {
            return fail(function, pc, "value stack underflow");
        }
        value = stack_.back();
        return true;
    }

    bool fail(const Function& function, u32 pc, std::string message) {
        status_ = RunStatus::RuntimeError;
        error_ = std::format("{}:{}: {}", function.name, pc, message);
        return false;
    }

    bool fail_host(const Function& function, u32 pc, std::string message) {
        status_ = RunStatus::HostNotFound;
        error_ = std::format("{}:{}: {}", function.name, pc, message);
        return false;
    }

    bool execute(const Function& function, Frame& frame, const Instruction& instruction, u32 pc) {
        switch (instruction.op) {
        case Op::Nop:
            return true;
        case Op::PushI32:
            return push(Value::i32_value(instruction.imm));
        case Op::PushF32:
            return push(Value::f32_bits(static_cast<u32>(instruction.imm)));
        case Op::PushBool:
            return push(Value::bool_value(instruction.imm != 0));
        case Op::PushString:
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program_.strings.size()) {
                return fail(function, pc, "string index is out of range");
            }
            return push(Value::string_value(static_cast<u32>(instruction.imm)));
        case Op::PushUnit:
            return push(Value::unit());
        case Op::LoadLocal:
            if (!local_slot(function, instruction, pc)) {
                return false;
            }
            return push(locals_[frame.locals_base + static_cast<u32>(instruction.imm)]);
        case Op::StoreLocal: {
            if (!local_slot(function, instruction, pc)) {
                return false;
            }
            Value value;
            if (!pop(function, pc, value)) {
                return false;
            }
            const Type expected = function.local_types[static_cast<usize>(instruction.imm)];
            if (value.type != expected) {
                return fail(function, pc,
                            std::format("cannot store {} into local #{} of type {}", type_name(value.type),
                                        instruction.imm, type_name(expected)));
            }
            locals_[frame.locals_base + static_cast<u32>(instruction.imm)] = value;
            return true;
        }
        case Op::Pop: {
            Value ignored;
            return pop(function, pc, ignored);
        }
        case Op::AddI32:
        case Op::SubI32:
        case Op::MulI32:
        case Op::DivI32:
        case Op::ModI32:
            return binary_i32(function, pc, instruction.op);
        case Op::AddF32:
        case Op::SubF32:
        case Op::MulF32:
        case Op::DivF32:
            return binary_f32(function, pc, instruction.op);
        case Op::NegI32: {
            Value value;
            if (!pop(function, pc, value)) {
                return false;
            }
            if (value.type != Type::I32) {
                return fail(function, pc, "neg_i32 requires i32");
            }
            const u32 raw = 0u - std::bit_cast<u32>(value.as_i32());
            return push(Value::i32_value(std::bit_cast<i32>(raw)));
        }
        case Op::NegF32: {
            Value value;
            if (!pop(function, pc, value)) {
                return false;
            }
            if (value.type != Type::F32) {
                return fail(function, pc, "neg_f32 requires f32");
            }
            return push(Value::f32_value(-value.as_f32()));
        }
        case Op::CmpEqI32:
        case Op::CmpNeI32:
        case Op::CmpLtI32:
        case Op::CmpLeI32:
        case Op::CmpGtI32:
        case Op::CmpGeI32:
            return compare_i32(function, pc, instruction.op);
        case Op::CmpEqF32:
        case Op::CmpNeF32:
        case Op::CmpLtF32:
        case Op::CmpLeF32:
        case Op::CmpGtF32:
        case Op::CmpGeF32:
            return compare_f32(function, pc, instruction.op);
        case Op::CmpEqBool:
        case Op::CmpNeBool:
            return compare_bool(function, pc, instruction.op);
        case Op::CmpEqString:
        case Op::CmpNeString:
        case Op::CmpLtString:
        case Op::CmpLeString:
        case Op::CmpGtString:
        case Op::CmpGeString:
            return compare_string(function, pc, instruction.op);
        case Op::Not: {
            Value value;
            if (!pop(function, pc, value)) {
                return false;
            }
            if (value.type != Type::Bool) {
                return fail(function, pc, "not requires bool");
            }
            return push(Value::bool_value(!value.as_bool()));
        }
        case Op::Jump:
            if (!set_pc(function, frame, instruction.imm, pc)) {
                return false;
            }
            return true;
        case Op::JumpIfFalse:
        case Op::JumpIfTrue: {
            Value value;
            if (!peek(function, pc, value)) {
                return false;
            }
            if (value.type != Type::Bool) {
                return fail(function, pc, "conditional jump requires bool");
            }
            const bool condition = value.as_bool();
            const bool jump = instruction.op == Op::JumpIfTrue ? condition : !condition;
            if (jump && !set_pc(function, frame, instruction.imm, pc)) {
                return false;
            }
            return true;
        }
        case Op::Call:
            return call(function, frame, instruction, pc);
        case Op::CallHost:
            return call_host(function, frame, instruction, pc);
        case Op::Return:
            return do_return(function, instruction, pc);
        case Op::Count:
            break;
        }
        return fail(function, pc, "unknown opcode");
    }

    bool local_slot(const Function& function, const Instruction& instruction, u32 pc) {
        if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= function.local_types.size()) {
            return fail(function, pc, "local slot is out of range");
        }
        return true;
    }

    bool set_pc(const Function& function, Frame& frame, i32 target, u32 pc) {
        if (target < 0 || static_cast<u32>(target) >= function.code.size()) {
            return fail(function, pc, "jump target is out of range");
        }
        frame.pc = static_cast<u32>(target);
        return true;
    }

    bool binary_i32(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::I32 || right.type != Type::I32) {
            return fail(function, pc, "integer arithmetic requires two i32 values");
        }
        const i32 lhs = left.as_i32();
        const i32 rhs = right.as_i32();
        u32 raw = 0;
        switch (op) {
        case Op::AddI32:
            raw = std::bit_cast<u32>(lhs) + std::bit_cast<u32>(rhs);
            break;
        case Op::SubI32:
            raw = std::bit_cast<u32>(lhs) - std::bit_cast<u32>(rhs);
            break;
        case Op::MulI32:
            raw = std::bit_cast<u32>(lhs) * std::bit_cast<u32>(rhs);
            break;
        case Op::DivI32: {
            if (rhs == 0) {
                return fail(function, pc, "integer division by zero");
            }
            const i64 quotient = static_cast<i64>(lhs) / static_cast<i64>(rhs);
            raw = static_cast<u32>(static_cast<u64>(quotient));
            break;
        }
        case Op::ModI32: {
            if (rhs == 0) {
                return fail(function, pc, "integer division by zero");
            }
            const i64 remainder = static_cast<i64>(lhs) % static_cast<i64>(rhs);
            raw = static_cast<u32>(static_cast<u64>(remainder));
            break;
        }
        default:
            return fail(function, pc, "unknown integer opcode");
        }
        return push(Value::i32_value(std::bit_cast<i32>(raw)));
    }

    bool binary_f32(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::F32 || right.type != Type::F32) {
            return fail(function, pc, "float arithmetic requires two f32 values");
        }
        const f32 lhs = left.as_f32();
        const f32 rhs = right.as_f32();
        switch (op) {
        case Op::AddF32:
            return push(Value::f32_value(lhs + rhs));
        case Op::SubF32:
            return push(Value::f32_value(lhs - rhs));
        case Op::MulF32:
            return push(Value::f32_value(lhs * rhs));
        case Op::DivF32:
            return push(Value::f32_value(lhs / rhs));
        default:
            return fail(function, pc, "unknown float opcode");
        }
    }

    bool compare_i32(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::I32 || right.type != Type::I32) {
            return fail(function, pc, "i32 comparison requires two i32 values");
        }
        const i32 lhs = left.as_i32();
        const i32 rhs = right.as_i32();
        bool result = false;
        switch (op) {
        case Op::CmpEqI32:
            result = lhs == rhs;
            break;
        case Op::CmpNeI32:
            result = lhs != rhs;
            break;
        case Op::CmpLtI32:
            result = lhs < rhs;
            break;
        case Op::CmpLeI32:
            result = lhs <= rhs;
            break;
        case Op::CmpGtI32:
            result = lhs > rhs;
            break;
        case Op::CmpGeI32:
            result = lhs >= rhs;
            break;
        default:
            break;
        }
        return push(Value::bool_value(result));
    }

    bool compare_f32(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::F32 || right.type != Type::F32) {
            return fail(function, pc, "f32 comparison requires two f32 values");
        }
        const f32 lhs = left.as_f32();
        const f32 rhs = right.as_f32();
        bool result = false;
        switch (op) {
        case Op::CmpEqF32:
            result = lhs == rhs;
            break;
        case Op::CmpNeF32:
            result = lhs != rhs;
            break;
        case Op::CmpLtF32:
            result = lhs < rhs;
            break;
        case Op::CmpLeF32:
            result = lhs <= rhs;
            break;
        case Op::CmpGtF32:
            result = lhs > rhs;
            break;
        case Op::CmpGeF32:
            result = lhs >= rhs;
            break;
        default:
            break;
        }
        return push(Value::bool_value(result));
    }

    bool compare_bool(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::Bool || right.type != Type::Bool) {
            return fail(function, pc, "bool comparison requires two bool values");
        }
        const bool equal = left.as_bool() == right.as_bool();
        return push(Value::bool_value(op == Op::CmpEqBool ? equal : !equal));
    }

    bool compare_string(const Function& function, u32 pc, Op op) {
        Value right;
        Value left;
        if (!pop(function, pc, right) || !pop(function, pc, left)) {
            return false;
        }
        if (left.type != Type::String || right.type != Type::String) {
            return fail(function, pc, "string comparison requires two string values");
        }
        if (left.as_string_index() >= program_.strings.size() ||
            right.as_string_index() >= program_.strings.size()) {
            return fail(function, pc, "string index is out of range");
        }
        const std::string& lhs = program_.strings[left.as_string_index()];
        const std::string& rhs = program_.strings[right.as_string_index()];
        bool result = false;
        switch (op) {
        case Op::CmpEqString:
            result = lhs == rhs;
            break;
        case Op::CmpNeString:
            result = lhs != rhs;
            break;
        case Op::CmpLtString:
            result = lhs < rhs;
            break;
        case Op::CmpLeString:
            result = lhs <= rhs;
            break;
        case Op::CmpGtString:
            result = lhs > rhs;
            break;
        case Op::CmpGeString:
            result = lhs >= rhs;
            break;
        default:
            break;
        }
        return push(Value::bool_value(result));
    }

    bool call(const Function& function, Frame& frame, const Instruction& instruction, u32 pc) {
        (void)frame;
        if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program_.functions.size()) {
            return fail(function, pc, "call target is out of range");
        }
        const Function& callee = program_.functions[static_cast<usize>(instruction.imm)];
        if (static_cast<usize>(instruction.b) != callee.parameters.size()) {
            return fail(function, pc,
                        std::format("call to '{}' passes {} argument(s), expected {}", callee.name,
                                    instruction.b, callee.parameters.size()));
        }
        if (stack_.size() < instruction.b) {
            return fail(function, pc, "not enough values on the stack for the call");
        }
        const u32 base = static_cast<u32>(stack_.size() - instruction.b);
        for (usize index = 0; index < callee.parameters.size(); ++index) {
            const Value& value = stack_[base + index];
            if (value.type != callee.parameters[index]) {
                return fail(function, pc,
                            std::format("call to '{}' argument {} expects {}, found {}", callee.name,
                                        index + 1, type_name(callee.parameters[index]),
                                        type_name(value.type)));
            }
        }
        if (frames_.size() >= limits_.call_depth) {
            status_ = RunStatus::CallDepthExceeded;
            error_ =
                std::format("{}:{}: call depth limit {} exceeded", function.name, pc, limits_.call_depth);
            return false;
        }

        std::vector<Value> arguments(stack_.begin() + base, stack_.end());
        stack_.resize(base);
        return prepare_frame(static_cast<u32>(instruction.imm), arguments, base);
    }

    bool call_host(const Function& function, Frame& frame, const Instruction& instruction, u32 pc) {
        (void)frame;
        if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program_.strings.size()) {
            return fail(function, pc, "host name index is out of range");
        }
        const std::string& name = program_.strings[static_cast<usize>(instruction.imm)];
        const HostFunction* host = hosts_.find(name);
        if (host == nullptr) {
            return fail_host(function, pc, std::format("host function '{}' is not registered", name));
        }
        if (static_cast<usize>(instruction.b) != host->parameters.size()) {
            return fail(function, pc,
                        std::format("host '{}' expects {} argument(s), found {}", name,
                                    host->parameters.size(), instruction.b));
        }
        if (stack_.size() < instruction.b) {
            return fail(function, pc, "not enough values on the stack for the host call");
        }
        const u32 base = static_cast<u32>(stack_.size() - instruction.b);
        for (usize index = 0; index < host->parameters.size(); ++index) {
            const Value& value = stack_[base + index];
            if (value.type != host->parameters[index]) {
                return fail(function, pc,
                            std::format("host '{}' argument {} expects {}, found {}", name, index + 1,
                                        type_name(host->parameters[index]), type_name(value.type)));
            }
            if (value.type == Type::String && value.as_string_index() >= program_.strings.size()) {
                return fail(function, pc, "host string argument index is out of range");
            }
        }

        std::vector<Value> arguments(stack_.begin() + base, stack_.end());
        HostCallContext context{std::span<const std::string>(program_.strings)};
        std::string host_error;
        Value returned = Value::unit();

        if (!host_rebuild_guard_enabled()) {
            // v1 dispatch, preserved byte-for-byte for the default-off switch:
            // no generation read, same error strings, same callback calls.
            try {
                returned = host->callback(context, std::span<const Value>(arguments), host_error);
            } catch (const std::exception& exception) {
                host_error = exception.what();
            } catch (...) {
                host_error = "unknown exception";
            }
            if (!host_error.empty()) {
                return fail(function, pc, std::format("host '{}' failed: {}", name, host_error));
            }
            if (returned.type != host->return_type) {
                return fail(function, pc,
                            std::format("host '{}' returned {}, expected {}", name, type_name(returned.type),
                                        type_name(host->return_type)));
            }
            stack_.resize(base);
            return push(returned);
        }

        // Opt-in guarded dispatch. Snapshot before the callback can invalidate
        // `host`; nothing below this point dereferences the borrowed pointer.
        const PinnedHostCall pinned{std::string(name), host->parameters, host->return_type,
                                    hosts_.generation()};
        try {
            returned = host->callback(context, std::span<const Value>(arguments), host_error);
        } catch (const std::exception& exception) {
            host_error = exception.what();
        } catch (...) {
            host_error = "unknown exception";
        }
        // A rebuild wins over any stale argument/signature error the callback
        // may have written, and no return value is committed or pushed.
        if (hosts_.generation() != pinned.generation) {
            return fail(function, pc, std::string(host_rebuild_error_message));
        }
        if (!host_error.empty()) {
            return fail(function, pc, std::format("host '{}' failed: {}", pinned.name, host_error));
        }
        if (returned.type != pinned.return_type) {
            return fail(function, pc,
                        std::format("host '{}' returned {}, expected {}", pinned.name,
                                    type_name(returned.type), type_name(pinned.return_type)));
        }
        // Whale's ValidateInternalState counterpart: re-check the binding
        // before committing. A rebuild normally trips the generation check
        // above; this keeps an unbound host from ever committing a value.
        if (hosts_.find(pinned.name) == nullptr) {
            return fail_host(function, pc,
                             std::format("host function '{}' is not registered", pinned.name));
        }
        stack_.resize(base);
        return push(returned);
    }

    bool do_return(const Function& function, const Instruction& instruction, u32 pc) {
        (void)instruction;
        Value value;
        if (!pop(function, pc, value)) {
            return false;
        }
        if (value.type != function.return_type) {
            return fail(function, pc,
                        std::format("function '{}' returns {}, expected {}", function.name,
                                    type_name(value.type), type_name(function.return_type)));
        }
        const Frame frame = frames_.back();
        frames_.pop_back();
        stack_.resize(frame.stack_base);
        locals_.resize(frame.locals_base);
        if (frames_.empty()) {
            return_value_ = value;
            done_ = true;
            return true;
        }
        return push(value);
    }

    const Program& program_;
    const HostRegistry& hosts_;
    VmLimits limits_;
    std::vector<Value> stack_;
    std::vector<Value> locals_;
    std::vector<Frame> frames_;
    u32 instructions_ = 0;
    bool done_ = false;
    Value return_value_ = Value::unit();
    RunStatus status_ = RunStatus::Ok;
    std::string error_;
};

} // namespace

const char* run_status_name(RunStatus status) noexcept {
    switch (status) {
    case RunStatus::Ok:
        return "ok";
    case RunStatus::RuntimeError:
        return "runtime error";
    case RunStatus::BudgetExceeded:
        return "budget exceeded";
    case RunStatus::CallDepthExceeded:
        return "call depth exceeded";
    case RunStatus::EntryNotFound:
        return "entry not found";
    case RunStatus::ArgumentMismatch:
        return "argument mismatch";
    case RunStatus::HostNotFound:
        return "host not found";
    case RunStatus::BadProgram:
        return "bad program";
    }
    return "?";
}

RunResult VM::run(std::string_view entry, std::span<const Value> arguments, VmLimits limits) const {
    RunResult result;
    if (program_ == nullptr) {
        result.status = RunStatus::BadProgram;
        result.error = "no program bound";
        return result;
    }
    std::string verify_error;
    if (!validation_cache_enabled()) {
        // Default-off path keeps the original sticky `verified` decision: same
        // verification, same error, same fast path. The counted seam only adds
        // an observable counter for tests.
        if (!program_->verified && !verify_program_counted(*program_, verify_error)) {
            result.status = RunStatus::BadProgram;
            result.error = std::format("invalid program: {}", verify_error);
            return result;
        }
    } else {
        const u64 program_hash = validation_input_hash(*program_);
        const u64 externals_hash = host_externals_hash(*program_, *hosts_);
        const u64 generation = hosts_->generation();
        const bool previously_validated = program_->validation_cache_valid;
        const u64 stored_program_hash = cached_program_hash(*program_);
        const u64 stored_externals_hash = cached_externals_hash(*program_);
        const u64 stored_generation = cached_host_generation(*program_);
        const bool program_hit = previously_validated && stored_program_hash == program_hash;
        const bool host_hit = previously_validated && stored_generation == generation &&
                              stored_externals_hash == externals_hash;

        if (!program_hit) {
            // Clear the stored hash on a miss and write nothing until both
            // verification and the host recheck (if needed) have succeeded.
            program_->validation_program_hash = 0;
            program_->validation_externals_hash = 0;
            program_->validation_host_generation = 0;
            program_->validation_cache_valid = false;
            if (!verify_program_counted(*program_, verify_error)) {
                result.status = RunStatus::BadProgram;
                result.error = std::format("invalid program: {}", verify_error);
                return result;
            }
        }
        if (!host_hit) {
            note_externals_recheck();
            std::string externals_error;
            if (!check_host_externals(*program_, *hosts_, externals_error)) {
                result.status = RunStatus::HostNotFound;
                result.error = std::format("host signature changed: {}", externals_error);
                return result;
            }
            // Reject a changed referenced-host signature before committing the
            // new record. An unrelated generation bump that leaves the called
            // hosts' signatures identical passes the recheck and is re-captured.
            // generation 0 means no host was ever captured (e.g. a cache seeded
            // by deserialisation), so there is no prior signature to compare.
            if (previously_validated && stored_generation != 0 && stored_generation != generation &&
                stored_externals_hash != externals_hash) {
                result.status = RunStatus::HostNotFound;
                result.error = "host signature changed since validation; recompile and retry";
                return result;
            }
        }
        if (!program_hit || !host_hit) {
            program_->validation_program_hash = program_hash;
            program_->validation_externals_hash = externals_hash;
            program_->validation_host_generation = generation;
            program_->validation_cache_valid = true;
        }
    }
    const Function* function = program_->find(entry);
    if (function == nullptr) {
        result.status = RunStatus::EntryNotFound;
        result.error = std::format("entry function '{}' not found", entry);
        return result;
    }
    if (limits.stack_values == 0) {
        limits.stack_values = 1;
    }
    if (limits.call_depth == 0) {
        limits.call_depth = 1;
    }
    Interpreter interpreter(*program_, *hosts_, limits);
    return interpreter.run(*function, arguments);
}

} // namespace whale::scriptvm
