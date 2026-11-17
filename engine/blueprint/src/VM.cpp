#include "whale/blueprint/VM.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <limits>
#include <type_traits>

namespace whale::blueprint {
namespace {

constexpr char kVmLogCategory[] = "blueprint.vm";

bool is_numeric(ValueType type) noexcept {
    return type == ValueType::Bool || type == ValueType::Int || type == ValueType::Float;
}

bool compare_values(Op op, const Value& left, const Value& right, const Program& program,
                    bool& ok) {
    ok = true;
    if (left.type == ValueType::String || right.type == ValueType::String) {
        if (left.type != ValueType::String || right.type != ValueType::String) {
            if (op == Op::CompareEqual || op == Op::CompareNotEqual) {
                const bool equal = false;
                return op == Op::CompareEqual ? equal : !equal;
            }
            ok = false;
            return false;
        }
        const std::string& lhs = program.string_at(left.as_string_index());
        const std::string& rhs = program.string_at(right.as_string_index());
        switch (op) {
        case Op::CompareEqual:
            return lhs == rhs;
        case Op::CompareNotEqual:
            return lhs != rhs;
        case Op::CompareLess:
            return lhs < rhs;
        case Op::CompareLessEqual:
            return lhs <= rhs;
        case Op::CompareGreater:
            return lhs > rhs;
        case Op::CompareGreaterEqual:
            return lhs >= rhs;
        default:
            break;
        }
        ok = false;
        return false;
    }
    if (left.type == ValueType::None || right.type == ValueType::None) {
        const bool equal = left.type == right.type;
        if (op == Op::CompareEqual) {
            return equal;
        }
        if (op == Op::CompareNotEqual) {
            return !equal;
        }
        ok = false;
        return false;
    }
    if (!is_numeric(left.type) || !is_numeric(right.type)) {
        ok = false;
        return false;
    }
    if (left.type == ValueType::Float || right.type == ValueType::Float) {
        const f64 lhs = left.as_float();
        const f64 rhs = right.as_float();
        switch (op) {
        case Op::CompareEqual:
            return lhs == rhs;
        case Op::CompareNotEqual:
            return lhs != rhs;
        case Op::CompareLess:
            return lhs < rhs;
        case Op::CompareLessEqual:
            return lhs <= rhs;
        case Op::CompareGreater:
            return lhs > rhs;
        case Op::CompareGreaterEqual:
            return lhs >= rhs;
        default:
            break;
        }
    } else {
        const i64 lhs = left.as_int();
        const i64 rhs = right.as_int();
        switch (op) {
        case Op::CompareEqual:
            return lhs == rhs;
        case Op::CompareNotEqual:
            return lhs != rhs;
        case Op::CompareLess:
            return lhs < rhs;
        case Op::CompareLessEqual:
            return lhs <= rhs;
        case Op::CompareGreater:
            return lhs > rhs;
        case Op::CompareGreaterEqual:
            return lhs >= rhs;
        default:
            break;
        }
    }
    ok = false;
    return false;
}

// Register operands are u8 offsets into a frame sized by Program::max_registers, and
// reg() indexes the register file without checking. The compiler is the only producer of
// a Program today, but the VM already validates constant, variable, native and jump
// indices per instruction; checking registers once at bind keeps that contract for a
// hand-built program or a compiler regression instead of writing past the register file.
[[nodiscard]] bool register_operands_in_range(const Program& program) {
    const u32 limit = std::max<u32>(program.max_registers, 1);
    const auto in_range = [limit](u8 index) { return index < limit; };
    for (const Chunk& chunk : program.chunks) {
        if (chunk.begin > chunk.end || chunk.end > program.code.size()) {
            return false;
        }
        for (u32 pc = chunk.begin; pc < chunk.end; ++pc) {
            const Instruction& instruction = program.code[pc];
            switch (instruction.opcode) {
            case Op::Nop:
            case Op::End:
            case Op::Trace:
            case Op::Jump:
                break;
            case Op::LoadConst:
            case Op::CopyVar:
            case Op::CallNative:
            case Op::CallGraph:
                if (!in_range(instruction.dst)) {
                    return false;
                }
                break;
            case Op::Move:
            case Op::Not:
                if (!in_range(instruction.dst) || !in_range(instruction.a)) {
                    return false;
                }
                break;
            case Op::StoreVar:
            case Op::JumpIfFalse:
                if (!in_range(instruction.a)) {
                    return false;
                }
                break;
            case Op::Add:
            case Op::Subtract:
            case Op::Multiply:
            case Op::Divide:
            case Op::CompareEqual:
            case Op::CompareNotEqual:
            case Op::CompareLess:
            case Op::CompareLessEqual:
            case Op::CompareGreater:
            case Op::CompareGreaterEqual:
                if (!in_range(instruction.dst) || !in_range(instruction.a) ||
                    !in_range(instruction.b)) {
                    return false;
                }
                break;
            case Op::Return:
                if (instruction.a != 0xFF && !in_range(instruction.a)) {
                    return false;
                }
                break;
            }
        }
    }
    return true;
}

} // namespace

const char* vm_result_name(VmResult result) noexcept {
    switch (result) {
    case VmResult::Completed:
        return "completed";
    case VmResult::Paused:
        return "paused";
    case VmResult::BudgetExceeded:
        return "budget_exceeded";
    case VmResult::Error:
        return "error";
    case VmResult::NoEntry:
        return "no_entry";
    case VmResult::Disabled:
        return "disabled";
    }
    return "error";
}

const Chunk* Program::find_event(EventKind kind, std::string_view custom) const noexcept {
    for (const Chunk& chunk : chunks) {
        if (!chunk.is_event || chunk.event_kind != kind) {
            continue;
        }
        if (kind == EventKind::Custom && chunk.custom_name != custom) {
            continue;
        }
        return &chunk;
    }
    return nullptr;
}

Guid Program::node_guid(u32 node_index) const noexcept {
    return node_index < node_guids.size() ? node_guids[node_index] : kInvalidGuid;
}

const std::string& Program::string_at(u32 index) const noexcept {
    static const std::string empty;
    return index < strings.size() ? strings[index] : empty;
}

bool NativeLibrary::add(std::string name, std::vector<ValueType> parameter_types,
                        ValueType return_type, bool pure,
                        std::function<Value(const Value* args, u32 count)> callback) {
    if (name.empty() || !callback || find(name) != nullptr) {
        return false;
    }
    auto function = std::make_unique<NativeFunction>();
    function->name = std::move(name);
    function->parameter_types = std::move(parameter_types);
    function->return_type = return_type;
    function->pure = pure;
    function->callback = std::move(callback);
    functions_.push_back(std::move(function));
    return true;
}

const NativeFunction* NativeLibrary::find(std::string_view name) const noexcept {
    for (const std::unique_ptr<NativeFunction>& function : functions_) {
        if (function->name == name) {
            return function.get();
        }
    }
    return nullptr;
}

u32 NativeLibrary::find_index(std::string_view name) const noexcept {
    for (usize index = 0; index < functions_.size(); ++index) {
        if (functions_[index]->name == name) {
            return static_cast<u32>(index);
        }
    }
    return static_cast<u32>(functions_.size());
}

const NativeFunction& NativeLibrary::at(u32 index) const {
    WHALE_ASSERT(index < functions_.size(), "native function index out of range");
    return *functions_[index];
}

void NativeLibrary::clear() {
    functions_.clear();
}

void VM::bind(std::shared_ptr<const Program> program, const NativeLibrary* library) {
    program_ = std::move(program);
    library_ = library;
    clear_frames();
    variables_.clear();
    registers_.clear();
    instructions_ = 0;
    paused_ = false;
    error_.clear();
    last_return_ = Value::none();
    if (program_ == nullptr) {
        return;
    }
    if (!register_operands_in_range(*program_)) {
        WHALE_LOG_ERROR(kVmLogCategory,
                        "refused a program whose register operands exceed max_registers ({})",
                        static_cast<u32>(program_->max_registers));
        program_ = nullptr;
        return;
    }
    const u32 max_registers = std::max<u32>(program_->max_registers, 1);
    variables_.reserve(program_->variables.size());
    for (const VariableDef& definition : program_->variables) {
        variables_.push_back(definition.default_value);
    }
    registers_.assign(static_cast<usize>(max_registers) * (kMaxCallDepth + 1), Value{});
}

void VM::unbind() {
    program_.reset();
    library_ = nullptr;
    clear_frames();
    variables_.clear();
    registers_.clear();
    instructions_ = 0;
    paused_ = false;
    error_.clear();
    last_return_ = Value::none();
}

void VM::reset_variables() {
    if (program_ == nullptr) {
        variables_.clear();
        return;
    }
    variables_.resize(program_->variables.size());
    for (usize index = 0; index < program_->variables.size(); ++index) {
        variables_[index] = program_->variables[index].default_value;
    }
}

void VM::set_variable_value(u32 index, Value value) {
    if (index < variables_.size()) {
        variables_[index] = value;
    }
}

const Value* VM::variable_value(u32 index) const noexcept {
    return index < variables_.size() ? &variables_[index] : nullptr;
}

bool VM::begin_event(EventKind kind, std::string_view custom, const Value* args, u32 count) {
    if (program_ == nullptr) {
        return false;
    }
    const Chunk* chunk = program_->find_event(kind, custom);
    if (chunk == nullptr) {
        return false;
    }
    const u32 chunk_index = static_cast<u32>(chunk - program_->chunks.data());
    clear_frames();
    instructions_ = 0;
    paused_ = false;
    error_.clear();
    previous_node_ = kInvalidGuid;
    last_return_ = Value::none();
    return push_frame(chunk_index, args, count, 0xFF, false);
}

bool VM::begin_function(u32 chunk, const Value* args, u32 count) {
    if (program_ == nullptr || chunk >= program_->chunks.size() ||
        program_->chunks[chunk].is_event) {
        return false;
    }
    clear_frames();
    instructions_ = 0;
    paused_ = false;
    error_.clear();
    previous_node_ = kInvalidGuid;
    last_return_ = Value::none();
    return push_frame(chunk, args, count, 0xFF, false);
}

bool VM::push_frame(u32 chunk_index, const Value* args, u32 count, u8 return_register,
                    bool has_return) {
    if (program_ == nullptr || chunk_index >= program_->chunks.size()) {
        fail("call target does not exist");
        return false;
    }
    if (frame_count_ >= kMaxCallDepth) {
        fail(std::format("call depth cap {} exceeded", kMaxCallDepth));
        return false;
    }
    const Chunk& chunk = program_->chunks[chunk_index];
    const u32 stride = std::max<u32>(program_->max_registers, 1);
    const u32 base = frame_count_ * stride;
    if (static_cast<usize>(base) + stride > registers_.size()) {
        fail("register file is too small for the call frame");
        return false;
    }
    for (u32 index = 0; index < stride; ++index) {
        registers_[base + index] = Value{};
    }
    const u32 copied = std::min(count, chunk.parameter_count);
    for (u32 index = 0; index < copied; ++index) {
        registers_[base + index] = args[index];
    }
    Frame& frame = frames_[frame_count_];
    frame.chunk = chunk_index;
    frame.pc = chunk.begin;
    frame.base = base;
    frame.return_register = return_register;
    frame.has_return = has_return;
    ++frame_count_;
    return true;
}

void VM::fail(std::string message) {
    error_ = std::move(message);
    paused_ = false;
    clear_frames();
}

void VM::clear_frames() noexcept {
    frame_count_ = 0;
    for (Frame& frame : frames_) {
        frame = Frame{};
    }
}

u32 VM::current_chunk() const noexcept {
    return frame_count_ == 0 ? 0 : frames_[frame_count_ - 1].chunk;
}

u32 VM::current_pc() const noexcept {
    return frame_count_ == 0 ? 0 : frames_[frame_count_ - 1].pc;
}

u32 VM::current_node_index() const noexcept {
    if (program_ == nullptr || frame_count_ == 0) {
        return 0;
    }
    const u32 pc = current_pc();
    if (pc < program_->code_nodes.size()) {
        return program_->code_nodes[pc];
    }
    return program_->code_nodes.empty() ? 0 : program_->code_nodes.back();
}

Guid VM::current_node() const noexcept {
    if (program_ == nullptr) {
        return kInvalidGuid;
    }
    return program_->node_guid(current_node_index());
}

FrameInfo VM::frame_info(u32 index) const {
    FrameInfo info;
    if (program_ == nullptr || index >= frame_count_) {
        return info;
    }
    const Frame& frame = frames_[index];
    info.chunk = frame.chunk;
    info.pc = frame.pc;
    if (frame.chunk < program_->chunks.size()) {
        info.name = program_->chunks[frame.chunk].name;
    }
    return info;
}

bool VM::binary_numeric(Op op, u8 dst, u8 a, u8 b) {
    const Value& left = reg(a);
    const Value& right = reg(b);
    if (!is_numeric(left.type) || !is_numeric(right.type)) {
        fail(std::format("arithmetic on non-numeric values ({} and {})",
                         value_type_name(left.type), value_type_name(right.type)));
        return false;
    }
    if (left.type == ValueType::Float || right.type == ValueType::Float) {
        const f64 lhs = left.as_float();
        const f64 rhs = right.as_float();
        if (op == Op::Divide && rhs == 0.0) {
            fail("division by zero");
            return false;
        }
        f64 result = 0.0;
        switch (op) {
        case Op::Add:
            result = lhs + rhs;
            break;
        case Op::Subtract:
            result = lhs - rhs;
            break;
        case Op::Multiply:
            result = lhs * rhs;
            break;
        case Op::Divide:
            result = lhs / rhs;
            break;
        default:
            fail("invalid arithmetic opcode");
            return false;
        }
        reg(dst) = Value::real(result);
        return true;
    }
    const i64 lhs = left.as_int();
    const i64 rhs = right.as_int();
    if (op == Op::Divide) {
        if (rhs == 0) {
            fail("division by zero");
            return false;
        }
        // INT64_MIN / -1 is the one quotient the hardware does not return: it traps
        // (SIGFPE on x86) and takes the whole process down, so a blueprint holding
        // those two literals would crash the game instead of reporting an error.
        if (lhs == std::numeric_limits<i64>::min() && rhs == -1) {
            fail("integer division overflow");
            return false;
        }
    }
    // Int arithmetic wraps at 64 bits. Computing through unsigned keeps that
    // behaviour (what the two's-complement result has always been) without the
    // signed overflow, which is undefined and lets the optimiser assume it never
    // happens.
    using Unsigned = std::make_unsigned_t<i64>;
    const Unsigned ulhs = static_cast<Unsigned>(lhs);
    const Unsigned urhs = static_cast<Unsigned>(rhs);
    i64 result = 0;
    switch (op) {
    case Op::Add:
        result = static_cast<i64>(ulhs + urhs);
        break;
    case Op::Subtract:
        result = static_cast<i64>(ulhs - urhs);
        break;
    case Op::Multiply:
        result = static_cast<i64>(ulhs * urhs);
        break;
    case Op::Divide:
        result = lhs / rhs;
        break;
    default:
        fail("invalid arithmetic opcode");
        return false;
    }
    reg(dst) = Value::integer(result);
    return true;
}

VmSummary VM::run(const DebugHook& hook, u32 instruction_budget) {
    VmSummary summary;
    if (frame_count_ == 0) {
        summary.result = VmResult::NoEntry;
        return summary;
    }
    if (program_ == nullptr) {
        summary.result = VmResult::Error;
        summary.error = "VM has no program";
        return summary;
    }
    paused_ = false;
    error_.clear();
    u32 last_node = current_node_index();
    while (frame_count_ > 0) {
        Frame& frame = frames_[frame_count_ - 1];
        const Chunk& chunk = program_->chunks[frame.chunk];
        if (frame.pc >= chunk.end) {
            // Falling off the end behaves like an implicit return.
            const u8 return_register = frame.return_register;
            const bool has_return = frame.has_return;
            --frame_count_;
            if (frame_count_ == 0) {
                last_return_ = Value::none();
            } else if (has_return && return_register != 0xFF) {
                Frame& caller = frames_[frame_count_ - 1];
                if (return_register < program_->max_registers) {
                    registers_[caller.base + return_register] = Value{};
                }
            }
            continue;
        }
        const Instruction instruction = program_->code[frame.pc];
        const u32 node_index =
            frame.pc < program_->code_nodes.size() ? program_->code_nodes[frame.pc] : last_node;
        if (node_index != last_node) {
            previous_node_ = program_->node_guid(last_node);
            last_node = node_index;
        }
        if (hook && hook(*this)) {
            paused_ = true;
            summary.result = VmResult::Paused;
            summary.instructions = instructions_;
            return summary;
        }
        paused_ = false;
        ++instructions_;
        if (instructions_ > instruction_budget) {
            fail(std::format("instruction budget {} exceeded", instruction_budget));
            summary.result = VmResult::BudgetExceeded;
            summary.instructions = instructions_;
            summary.error = error_;
            WHALE_LOG_WARN(kVmLogCategory, "{} (chunk {})", error_, chunk.name);
            return summary;
        }
        switch (instruction.opcode) {
        case Op::Nop:
            ++frame.pc;
            break;
        case Op::LoadConst:
            if (instruction.imm < 0 ||
                static_cast<usize>(instruction.imm) >= program_->constants.size()) {
                fail("constant index out of range");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            reg(frame.base + instruction.dst) =
                program_->constants[static_cast<usize>(instruction.imm)];
            ++frame.pc;
            break;
        case Op::Move:
            reg(frame.base + instruction.dst) = reg(frame.base + instruction.a);
            ++frame.pc;
            break;
        case Op::CopyVar:
            if (instruction.imm < 0 ||
                static_cast<usize>(instruction.imm) >= variables_.size()) {
                fail("variable index out of range");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            reg(frame.base + instruction.dst) =
                variables_[static_cast<usize>(instruction.imm)];
            ++frame.pc;
            break;
        case Op::StoreVar:
            if (instruction.imm < 0 ||
                static_cast<usize>(instruction.imm) >= variables_.size()) {
                fail("variable index out of range");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            variables_[static_cast<usize>(instruction.imm)] = reg(frame.base + instruction.a);
            ++frame.pc;
            break;
        case Op::Add:
        case Op::Subtract:
        case Op::Multiply:
        case Op::Divide:
            if (!binary_numeric(instruction.opcode, frame.base + instruction.dst,
                                frame.base + instruction.a, frame.base + instruction.b)) {
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            ++frame.pc;
            break;
        case Op::CompareEqual:
        case Op::CompareNotEqual:
        case Op::CompareLess:
        case Op::CompareLessEqual:
        case Op::CompareGreater:
        case Op::CompareGreaterEqual: {
            bool ok = false;
            const bool result =
                compare_values(instruction.opcode, reg(frame.base + instruction.a),
                               reg(frame.base + instruction.b), *program_, ok);
            if (!ok) {
                fail("comparison between incompatible values");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            reg(frame.base + instruction.dst) = Value::boolean(result);
            ++frame.pc;
            break;
        }
        case Op::Not:
            reg(frame.base + instruction.dst) =
                Value::boolean(!reg(frame.base + instruction.a).truthy());
            ++frame.pc;
            break;
        case Op::Jump:
            if (instruction.imm < 0 ||
                static_cast<usize>(instruction.imm) >= program_->code.size()) {
                fail("jump target out of range");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            frame.pc = static_cast<u32>(instruction.imm);
            break;
        case Op::JumpIfFalse:
            if (!reg(frame.base + instruction.a).truthy()) {
                if (instruction.imm < 0 ||
                    static_cast<usize>(instruction.imm) >= program_->code.size()) {
                    fail("jump target out of range");
                    summary.result = VmResult::Error;
                    summary.error = error_;
                    summary.instructions = instructions_;
                    return summary;
                }
                frame.pc = static_cast<u32>(instruction.imm);
            } else {
                ++frame.pc;
            }
            break;
        case Op::CallNative: {
            if (library_ == nullptr ||
                static_cast<u32>(instruction.imm) >= library_->size()) {
                fail("native function index out of range");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            const NativeFunction& function = library_->at(static_cast<u32>(instruction.imm));
            const u32 argument_base = frame.base + instruction.a;
            if (static_cast<usize>(argument_base) + instruction.b > registers_.size()) {
                fail("native call argument range out of bounds");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            Value result = Value::none();
            try {
                result = function.callback(registers_.data() + argument_base, instruction.b);
            } catch (const std::exception& exception) {
                fail(std::format("native '{}' threw: {}", function.name, exception.what()));
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            if (function.return_type != ValueType::None) {
                reg(frame.base + instruction.dst) = result;
            }
            ++frame.pc;
            break;
        }
        case Op::CallGraph: {
            const u32 target = static_cast<u32>(instruction.imm);
            if (target >= program_->chunks.size() || program_->chunks[target].is_event) {
                fail("graph call target does not exist");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            const u32 argument_base = frame.base + instruction.a;
            if (static_cast<usize>(argument_base) + instruction.b > registers_.size()) {
                fail("graph call argument range out of bounds");
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            frame.pc += 1;
            Value arguments[255];
            const u32 count = std::min<u32>(instruction.b, 255);
            for (u32 index = 0; index < count; ++index) {
                arguments[index] = registers_[argument_base + index];
            }
            if (!push_frame(target, arguments, count, instruction.dst, true)) {
                summary.result = VmResult::Error;
                summary.error = error_;
                summary.instructions = instructions_;
                return summary;
            }
            break;
        }
        case Op::Return:
        case Op::End: {
            Value result = Value::none();
            if (instruction.opcode == Op::Return && instruction.a != 0xFF) {
                result = reg(frame.base + instruction.a);
            }
            const u8 return_register = frame.return_register;
            const bool has_return = frame.has_return;
            --frame_count_;
            if (frame_count_ == 0) {
                last_return_ = result;
            } else if (has_return && return_register != 0xFF) {
                Frame& caller = frames_[frame_count_ - 1];
                if (return_register < program_->max_registers) {
                    registers_[caller.base + return_register] = result;
                }
            }
            break;
        }
        case Op::Trace:
            ++frame.pc;
            break;
        }
    }
    summary.result = VmResult::Completed;
    summary.instructions = instructions_;
    return summary;
}

} // namespace whale::blueprint
