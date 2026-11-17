#pragma once

#include "whale/blueprint/Types.h"

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::blueprint {

using InstanceId = u64;
class VM;
inline constexpr u32 kMaxCallDepth = 16;
inline constexpr u32 kMaxRegisters = 255;
inline constexpr u32 kDefaultInstructionBudget = 10000;

// Register bytecode. The document shape is `u16 opcode`, `u8 dst/a/b`,
// `i32 imm`; the concrete struct is padded to 12 bytes for aligned access.
enum class Op : u16 {
    Nop = 0,
    LoadConst,
    Move,
    CopyVar,
    StoreVar,
    Add,
    Subtract,
    Multiply,
    Divide,
    CompareEqual,
    CompareNotEqual,
    CompareLess,
    CompareLessEqual,
    CompareGreater,
    CompareGreaterEqual,
    Not,
    Jump,
    JumpIfFalse,
    CallNative,
    CallGraph,
    Return,
    Trace,
    End,
};

struct Instruction {
    Op opcode = Op::Nop;
    u8 dst = 0;
    u8 a = 0;
    u8 b = 0;
    u8 reserved = 0;
    i32 imm = 0;
};

static_assert(sizeof(Instruction) == 12, "instruction layout is part of the bytecode contract");
static_assert(sizeof(Op) == 2);

struct Chunk {
    std::string name;
    bool is_event = true;
    EventKind event_kind = EventKind::BeginPlay;
    std::string custom_name;
    u32 begin = 0;
    u32 end = 0;
    u32 parameter_count = 0;
    std::vector<ValueType> parameter_types;
    ValueType return_type = ValueType::None;
    u16 max_registers = 0;
};

struct VariableDef {
    Guid id = kInvalidGuid;
    std::string name;
    ValueType type = ValueType::Int;
    Value default_value;
    bool exposed = true;
};

struct Program {
    GraphKind kind = GraphKind::Event;
    std::string name;
    u64 hash = 0;
    std::vector<Instruction> code;
    // Source node index for each instruction. The debugger maps an instruction
    // back to its node without a side table.
    std::vector<u32> code_nodes;
    std::vector<Chunk> chunks;
    std::vector<Value> constants;
    std::vector<std::string> strings;
    std::vector<VariableDef> variables;
    std::vector<Guid> node_guids;
    u16 max_registers = 0;

    [[nodiscard]] const Chunk* find_event(EventKind kind, std::string_view custom) const noexcept;
    [[nodiscard]] Guid node_guid(u32 node_index) const noexcept;
    [[nodiscard]] const std::string& string_at(u32 index) const noexcept;
};

struct NativeFunction {
    std::string name;
    std::vector<ValueType> parameter_types;
    ValueType return_type = ValueType::None;
    bool pure = false;
    std::function<Value(const Value* args, u32 count)> callback;
};

class NativeLibrary {
public:
    bool add(std::string name, std::vector<ValueType> parameter_types, ValueType return_type,
             bool pure, std::function<Value(const Value* args, u32 count)> callback);
    [[nodiscard]] const NativeFunction* find(std::string_view name) const noexcept;
    [[nodiscard]] u32 find_index(std::string_view name) const noexcept;
    [[nodiscard]] const NativeFunction& at(u32 index) const;
    [[nodiscard]] usize size() const noexcept { return functions_.size(); }
    void clear();

private:
    // unique_ptr keeps references stable when the host registers more functions
    // after a program has been compiled.
    std::vector<std::unique_ptr<NativeFunction>> functions_;
};

enum class VmResult : u8 {
    Completed = 0,
    Paused,
    BudgetExceeded,
    Error,
    NoEntry,
    Disabled,
};

[[nodiscard]] const char* vm_result_name(VmResult result) noexcept;

struct VmSummary {
    VmResult result = VmResult::NoEntry;
    u32 instructions = 0;
    std::string error;

    [[nodiscard]] bool completed() const noexcept { return result == VmResult::Completed; }
};

struct FrameInfo {
    u32 chunk = 0;
    u32 pc = 0;
    std::string name;
};

// Called before every instruction. Returning true pauses the VM at the current
// instruction; the debugger inspects registers/variables through the accessors.
using DebugHook = std::function<bool(const VM&)>;

class VM {
public:
    explicit VM(InstanceId id = 0) : id_(id) {}

    [[nodiscard]] InstanceId id() const noexcept { return id_; }

    void bind(std::shared_ptr<const Program> program, const NativeLibrary* library);
    void unbind();
    [[nodiscard]] const std::shared_ptr<const Program>& program() const noexcept { return program_; }
    [[nodiscard]] const NativeLibrary* library() const noexcept { return library_; }

    void reset_variables();
    void set_variable_value(u32 index, Value value);
    [[nodiscard]] const Value* variable_value(u32 index) const noexcept;
    [[nodiscard]] const std::vector<Value>& variable_values() const noexcept { return variables_; }
    [[nodiscard]] std::vector<Value>& variable_values() noexcept { return variables_; }

    [[nodiscard]] bool begin_event(EventKind kind, std::string_view custom, const Value* args,
                                   u32 count);
    [[nodiscard]] bool begin_function(u32 chunk, const Value* args, u32 count);

    // Runs until completion, a breakpoint pause, or the instruction budget.
    // A paused VM keeps its frames and can be resumed by calling run() again.
    VmSummary run(const DebugHook& hook = {}, u32 instruction_budget = kDefaultInstructionBudget);

    [[nodiscard]] bool paused() const noexcept { return paused_; }
    [[nodiscard]] u32 instructions_executed() const noexcept { return instructions_; }

    [[nodiscard]] u32 current_chunk() const noexcept;
    [[nodiscard]] u32 current_pc() const noexcept;
    [[nodiscard]] u32 current_node_index() const noexcept;
    [[nodiscard]] Guid current_node() const noexcept;
    [[nodiscard]] u32 frame_count() const noexcept { return frame_count_; }
    [[nodiscard]] FrameInfo frame_info(u32 index) const;
    // Returns the node that led into the current node, used by the editor's
    // execution-wire highlight.
    [[nodiscard]] Guid previous_node() const noexcept { return previous_node_; }
    // Result of the most recent function/event frame that returned to depth 0.
    [[nodiscard]] Value last_return_value() const noexcept { return last_return_; }

    void clear_frames() noexcept;

private:
    struct Frame {
        u32 chunk = 0;
        u32 pc = 0;
        u32 base = 0;
        u8 return_register = 0xFF;
        bool has_return = false;
    };

    [[nodiscard]] Value& reg(u32 index) noexcept { return registers_[index]; }
    [[nodiscard]] const Value& reg(u32 index) const noexcept { return registers_[index]; }
    [[nodiscard]] bool push_frame(u32 chunk, const Value* args, u32 count, u8 return_register,
                                  bool has_return);
    void fail(std::string message);
    [[nodiscard]] bool binary_numeric(Op op, u8 dst, u8 a, u8 b);

    InstanceId id_ = 0;
    std::shared_ptr<const Program> program_;
    const NativeLibrary* library_ = nullptr;
    std::vector<Value> variables_;
    std::vector<Value> registers_;
    std::array<Frame, kMaxCallDepth> frames_{};
    u32 frame_count_ = 0;
    u32 instructions_ = 0;
    bool paused_ = false;
    std::string error_;
    Guid previous_node_ = kInvalidGuid;
    Value last_return_ = Value::none();
};

} // namespace whale::blueprint
