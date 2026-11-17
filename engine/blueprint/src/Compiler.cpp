#include "whale/blueprint/Compiler.h"

#include "whale/blueprint/GraphIO.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <unordered_map>

namespace whale::blueprint {
namespace {

constexpr char kCompileLogCategory[] = "blueprint.compile";
constexpr u32 kNoNode = std::numeric_limits<u32>::max();

u64 fnv1a(std::string_view text) {
    u64 hash = 0xcbf29ce484222325ull;
    for (const char c : text) {
        hash ^= static_cast<u8>(c);
        hash *= 0x100000001b3ull;
    }
    return hash;
}

class ChunkCompiler {
public:
    ChunkCompiler(const Graph& graph, const NativeLibrary& natives, Program& program,
                  CompileResult& result, const std::unordered_map<Guid, u32>& node_indices)
        : graph_(graph),
          natives_(natives),
          program_(program),
          result_(result),
          node_indices_(node_indices) {}

    void compile(u32 chunk_index, const Node& entry, std::vector<ValueType> parameter_types,
                 ValueType return_type) {
        chunk_index_ = chunk_index;
        entry_ = &entry;
        chunk_ = &program_.chunks[chunk_index];
        chunk_->parameter_count = static_cast<u32>(parameter_types.size());
        chunk_->parameter_types = std::move(parameter_types);
        chunk_->return_type = return_type;
        chunk_->begin = static_cast<u32>(program_.code.size());
        used_.fill(false);
        high_water_ = 0;
        for (u32 index = 0; index < chunk_->parameter_count; ++index) {
            if (index >= kMaxRegisters) {
                error(entry.id, kInvalidGuid, "too many function parameters");
                break;
            }
            used_[index] = true;
            high_water_ = std::max(high_water_, index + 1);
        }

        const Pin* then = node_pin(entry, "then", PinDirection::Output);
        if (then == nullptr) {
            error(entry.id, kInvalidGuid, "entry node has no execution output");
        } else {
            std::vector<Guid> path;
            compile_exec_output(*then, path);
        }
        emit(Op::End, 0, 0, 0, nullptr, 0);
        chunk_->end = static_cast<u32>(program_.code.size());
        chunk_->max_registers = static_cast<u16>(std::min<u32>(high_water_, kMaxRegisters));
        program_.max_registers = std::max(program_.max_registers, chunk_->max_registers);
        chunk_index_ = 0;
        chunk_ = nullptr;
        entry_ = nullptr;
    }

private:
    u32 node_index(const Node& node) const {
        const auto found = node_indices_.find(node.id);
        return found != node_indices_.end() ? found->second : kNoNode;
    }

    size_t emit(Op opcode, u8 dst, u8 a, u8 b, const Node* node, i32 imm) {
        Instruction instruction;
        instruction.opcode = opcode;
        instruction.dst = dst;
        instruction.a = a;
        instruction.b = b;
        instruction.imm = imm;
        program_.code.push_back(instruction);
        const u32 index = node != nullptr ? node_index(*node) : kNoNode;
        program_.code_nodes.push_back(index);
        return program_.code.size() - 1;
    }

    void patch(size_t position, i32 target) {
        if (position < program_.code.size()) {
            program_.code[position].imm = target;
        }
    }

    void error(Guid node, Guid pin, std::string message) {
        result_.diagnostics.push_back({DiagnosticSeverity::Error, node, pin, std::move(message)});
    }

    void warning(Guid node, Guid pin, std::string message) {
        result_.diagnostics.push_back(
            {DiagnosticSeverity::Warning, node, pin, std::move(message)});
    }

    u8 alloc_register(const Node& node) {
        for (u32 index = 0; index < kMaxRegisters; ++index) {
            if (!used_[index]) {
                used_[index] = true;
                high_water_ = std::max(high_water_, index + 1);
                return static_cast<u8>(index);
            }
        }
        error(node.id, kInvalidGuid, "out of VM registers (255 max)");
        return 0;
    }

    u8 alloc_range(const Node& node, u32 count) {
        if (count == 0) {
            return 0;
        }
        for (u32 start = 0; start + count <= kMaxRegisters; ++start) {
            bool free = true;
            for (u32 offset = 0; offset < count; ++offset) {
                if (used_[start + offset]) {
                    free = false;
                    break;
                }
            }
            if (!free) {
                continue;
            }
            for (u32 offset = 0; offset < count; ++offset) {
                used_[start + offset] = true;
            }
            high_water_ = std::max(high_water_, start + count);
            return static_cast<u8>(start);
        }
        error(node.id, kInvalidGuid, "out of VM registers (255 max)");
        return 0;
    }

    void release(u8 start, u32 count) {
        for (u32 offset = 0; offset < count; ++offset) {
            if (static_cast<u32>(start) + offset < kMaxRegisters) {
                used_[start + offset] = false;
            }
        }
    }

    void compile_exec_output(const Pin& output, std::vector<Guid>& path) {
        for (const Link* link : graph_.links_from(output.id)) {
            const Pin* target = graph_.find_pin(link->to_pin);
            if (target == nullptr) {
                continue;
            }
            const Node* node = graph_.find_node(target->node);
            if (node == nullptr) {
                continue;
            }
            compile_exec_node(*node, path);
        }
    }

    void compile_exec_node(const Node& node, std::vector<Guid>& path) {
        if (std::find(path.begin(), path.end(), node.id) != path.end()) {
            error(node.id, kInvalidGuid, "execution cycle reached during code generation");
            return;
        }
        path.push_back(node.id);
        const u32 index = node_index(node);
        emit(Op::Trace, 0, 0, 0, &node, static_cast<i32>(index));

        switch (node.kind) {
        case NodeKind::Branch:
            compile_branch(node, path);
            break;
        case NodeKind::Sequence: {
            for (const Pin& pin : node.pins) {
                if (pin.direction == PinDirection::Output && pin.type == PinType::Exec) {
                    compile_exec_output(pin, path);
                }
            }
            break;
        }
        case NodeKind::Call: {
            compile_call(node, std::nullopt);
            if (const Pin* then = node_pin(node, "then", PinDirection::Output)) {
                compile_exec_output(*then, path);
            }
            break;
        }
        case NodeKind::VariableSet: {
            const Pin* value = node_pin(node, "value", PinDirection::Input);
            const Variable* variable = graph_.find_variable(node.variable);
            if (value == nullptr || variable == nullptr) {
                error(node.id, kInvalidGuid, "variable set node is incomplete");
                break;
            }
            const u8 reg = alloc_register(node);
            compile_value(*value, reg);
            const u32 variable_index = variable_index_of(node.variable);
            emit(Op::StoreVar, 0, reg, 0, &node, static_cast<i32>(variable_index));
            release(reg, 1);
            if (const Pin* then = node_pin(node, "then", PinDirection::Output)) {
                compile_exec_output(*then, path);
            }
            break;
        }
        case NodeKind::FunctionResult: {
            const Pin* result = node_pin(node, "return", PinDirection::Input);
            if (result == nullptr) {
                emit(Op::Return, 0, 0xFF, 0, &node, 0);
            } else {
                const u8 reg = alloc_register(node);
                compile_value(*result, reg);
                emit(Op::Return, 0, reg, 0, &node, 0);
                release(reg, 1);
            }
            break;
        }
        case NodeKind::Event:
        case NodeKind::FunctionEntry:
            error(node.id, kInvalidGuid, "event/entry node cannot be an execution target");
            break;
        default:
            error(node.id, kInvalidGuid,
                  std::format("'{}' cannot be reached from an execution pin",
                              node_kind_name(node.kind)));
            break;
        }
        path.pop_back();
    }

    void compile_branch(const Node& node, std::vector<Guid>& path) {
        const Pin* condition = node_pin(node, "condition", PinDirection::Input);
        const Pin* true_pin = node_pin(node, "true", PinDirection::Output);
        const Pin* false_pin = node_pin(node, "false", PinDirection::Output);
        if (condition == nullptr || true_pin == nullptr || false_pin == nullptr) {
            error(node.id, kInvalidGuid, "branch node is incomplete");
            return;
        }
        const u8 condition_reg = alloc_register(node);
        compile_value(*condition, condition_reg);
        const size_t jump_if_false = emit(Op::JumpIfFalse, 0, condition_reg, 0, &node, 0);
        release(condition_reg, 1);

        compile_exec_output(*true_pin, path);
        const bool has_false = !graph_.links_from(false_pin->id).empty();
        size_t jump_over_false = std::numeric_limits<size_t>::max();
        if (has_false) {
            jump_over_false = emit(Op::Jump, 0, 0, 0, &node, 0);
        }
        const auto false_target = static_cast<i32>(program_.code.size());
        if (has_false) {
            compile_exec_output(*false_pin, path);
        }
        patch(jump_if_false, false_target);
        if (jump_over_false != std::numeric_limits<size_t>::max()) {
            patch(jump_over_false, static_cast<i32>(program_.code.size()));
        }
    }

    u32 variable_index_of(Guid id) const {
        for (usize index = 0; index < program_.variables.size(); ++index) {
            if (program_.variables[index].id == id) {
                return static_cast<u32>(index);
            }
        }
        return 0;
    }

    u32 intern_string(const std::string& text) {
        for (usize index = 0; index < program_.strings.size(); ++index) {
            if (program_.strings[index] == text) {
                return static_cast<u32>(index);
            }
        }
        program_.strings.push_back(text);
        return static_cast<u32>(program_.strings.size() - 1);
    }

    Value intern_value(Value value) {
        for (usize index = 0; index < program_.constants.size(); ++index) {
            const Value& existing = program_.constants[index];
            if (existing.type != value.type) {
                continue;
            }
            switch (value.type) {
            case ValueType::None:
                return existing;
            case ValueType::Bool:
            case ValueType::Int:
                if (existing.data.i == value.data.i) {
                    return existing;
                }
                break;
            case ValueType::Float:
                if (existing.data.f == value.data.f) {
                    return existing;
                }
                break;
            case ValueType::String:
                if (existing.data.string_index == value.data.string_index) {
                    return existing;
                }
                break;
            }
        }
        program_.constants.push_back(value);
        return value;
    }

    Value intern_literal(const Literal& literal) {
        switch (literal.type) {
        case ValueType::None:
            return intern_value(Value::none());
        case ValueType::Bool:
            return intern_value(Value::boolean(literal.boolean));
        case ValueType::Int:
            return intern_value(Value::integer(literal.integer));
        case ValueType::Float:
            return intern_value(Value::real(literal.number));
        case ValueType::String:
            return intern_value(Value::string(intern_string(literal.string)));
        }
        return intern_value(Value::none());
    }

    void compile_value(const Pin& input, u8 destination) {
        const Link* link = graph_.link_to(input.id);
        if (link == nullptr) {
            Literal literal = input.default_value;
            if (literal.type == ValueType::None && input.type != PinType::Exec) {
                literal = Literal::zero_of(value_type_of(input.type));
            }
            const Value constant = intern_literal(literal);
            const i32 constant_index = static_cast<i32>(
                std::find_if(program_.constants.begin(), program_.constants.end(),
                             [&constant](const Value& candidate) {
                                 if (candidate.type != constant.type) {
                                     return false;
                                 }
                                 switch (constant.type) {
                                 case ValueType::None:
                                     return true;
                                 case ValueType::Bool:
                                 case ValueType::Int:
                                     return candidate.data.i == constant.data.i;
                                 case ValueType::Float:
                                     return candidate.data.f == constant.data.f;
                                 case ValueType::String:
                                     return candidate.data.string_index ==
                                            constant.data.string_index;
                                 }
                                 return false;
                             }) -
                program_.constants.begin());
            emit(Op::LoadConst, destination, 0, 0, nullptr, constant_index);
            return;
        }
        const Pin* source = graph_.find_pin(link->from_pin);
        if (source == nullptr) {
            error(input.node, input.id, "value link source is missing");
            return;
        }
        const Node* node = graph_.find_node(source->node);
        if (node == nullptr) {
            error(input.node, input.id, "value link source node is missing");
            return;
        }
        compile_source(*node, *source, destination);
    }

    void compile_source(const Node& node, const Pin& source, u8 destination) {
        switch (node.kind) {
        case NodeKind::Literal: {
            const Value constant = intern_literal(node.literal);
            const i32 constant_index = static_cast<i32>(
                std::find_if(program_.constants.begin(), program_.constants.end(),
                             [&constant](const Value& candidate) {
                                 if (candidate.type != constant.type) {
                                     return false;
                                 }
                                 switch (constant.type) {
                                 case ValueType::None:
                                     return true;
                                 case ValueType::Bool:
                                 case ValueType::Int:
                                     return candidate.data.i == constant.data.i;
                                 case ValueType::Float:
                                     return candidate.data.f == constant.data.f;
                                 case ValueType::String:
                                     return candidate.data.string_index ==
                                            constant.data.string_index;
                                 }
                                 return false;
                             }) -
                program_.constants.begin());
            emit(Op::LoadConst, destination, 0, 0, &node, constant_index);
            break;
        }
        case NodeKind::VariableGet: {
            const u32 variable_index = variable_index_of(node.variable);
            emit(Op::CopyVar, destination, 0, 0, &node, static_cast<i32>(variable_index));
            break;
        }
        case NodeKind::Compare: {
            const Pin* a = node_pin(node, "a", PinDirection::Input);
            const Pin* b = node_pin(node, "b", PinDirection::Input);
            if (a == nullptr || b == nullptr) {
                error(node.id, kInvalidGuid, "comparison node is incomplete");
                break;
            }
            compile_value(*a, destination);
            const u8 temp = alloc_register(node);
            compile_value(*b, temp);
            Op opcode = Op::CompareEqual;
            switch (node.compare_op) {
            case CompareOp::Equal:
                opcode = Op::CompareEqual;
                break;
            case CompareOp::NotEqual:
                opcode = Op::CompareNotEqual;
                break;
            case CompareOp::Less:
                opcode = Op::CompareLess;
                break;
            case CompareOp::LessEqual:
                opcode = Op::CompareLessEqual;
                break;
            case CompareOp::Greater:
                opcode = Op::CompareGreater;
                break;
            case CompareOp::GreaterEqual:
                opcode = Op::CompareGreaterEqual;
                break;
            }
            emit(opcode, destination, destination, temp, &node, 0);
            release(temp, 1);
            break;
        }
        case NodeKind::Arithmetic: {
            const Pin* a = node_pin(node, "a", PinDirection::Input);
            const Pin* b = node_pin(node, "b", PinDirection::Input);
            if (a == nullptr || b == nullptr) {
                error(node.id, kInvalidGuid, "arithmetic node is incomplete");
                break;
            }
            compile_value(*a, destination);
            const u8 temp = alloc_register(node);
            compile_value(*b, temp);
            Op opcode = Op::Add;
            switch (node.arithmetic_op) {
            case ArithmeticOp::Add:
                opcode = Op::Add;
                break;
            case ArithmeticOp::Subtract:
                opcode = Op::Subtract;
                break;
            case ArithmeticOp::Multiply:
                opcode = Op::Multiply;
                break;
            case ArithmeticOp::Divide:
                opcode = Op::Divide;
                break;
            }
            emit(opcode, destination, destination, temp, &node, 0);
            release(temp, 1);
            break;
        }
        case NodeKind::Call:
            compile_call(node, destination);
            break;
        case NodeKind::Event:
        case NodeKind::FunctionEntry: {
            u32 parameter = 0;
            bool found = false;
            for (const Pin& pin : node.pins) {
                if (pin.direction != PinDirection::Output || pin.type == PinType::Exec) {
                    continue;
                }
                if (pin.id == source.id) {
                    found = true;
                    break;
                }
                ++parameter;
            }
            if (!found) {
                error(node.id, source.id, "event parameter pin could not be resolved");
                break;
            }
            emit(Op::Move, destination, static_cast<u8>(parameter), 0, &node, 0);
            break;
        }
        default:
            error(node.id, source.id,
                  std::format("'{}' is not a value-producing node",
                              node_kind_name(node.kind)));
            break;
        }
    }

    void compile_call(const Node& node, const std::optional<u8>& destination) {
        const NativeFunction* native = natives_.find(node.function);
        if (native == nullptr) {
            error(node.id, kInvalidGuid,
                  std::format("unknown native function '{}'", node.function));
            return;
        }
        std::vector<const Pin*> arguments;
        const Pin* return_pin = nullptr;
        for (const Pin& pin : node.pins) {
            if (pin.direction == PinDirection::Input && pin.type != PinType::Exec) {
                arguments.push_back(&pin);
            } else if (pin.direction == PinDirection::Output && pin.name == "return") {
                return_pin = &pin;
            }
        }
        if (arguments.size() != native->parameter_types.size()) {
            error(node.id, kInvalidGuid,
                  std::format("'{}' expects {} arguments, node has {}", native->name,
                              native->parameter_types.size(), arguments.size()));
            return;
        }
        for (usize index = 0; index < arguments.size(); ++index) {
            if (arguments[index]->type != pin_type_of(native->parameter_types[index])) {
                error(node.id, arguments[index]->id,
                      std::format("'{}' argument {} expects {}, node has {}", native->name, index,
                                  value_type_name(native->parameter_types[index]),
                                  pin_type_name(arguments[index]->type)));
            }
        }
        if (native->return_type == ValueType::None) {
            if (return_pin != nullptr) {
                warning(node.id, return_pin->id,
                        std::format("'{}' returns nothing; return pin is ignored", native->name));
            }
        } else if (return_pin == nullptr ||
                   return_pin->type != pin_type_of(native->return_type)) {
            error(node.id, return_pin != nullptr ? return_pin->id : kInvalidGuid,
                  std::format("'{}' return type does not match the node", native->name));
        }

        u8 destination_register = 0;
        u8 allocated_return = 0;
        bool return_allocated = false;
        if (native->return_type != ValueType::None) {
            if (destination.has_value()) {
                destination_register = *destination;
            } else {
                allocated_return = alloc_register(node);
                destination_register = allocated_return;
                return_allocated = true;
            }
        }
        const u8 argument_base =
            alloc_range(node, static_cast<u32>(arguments.size()));
        for (usize index = 0; index < arguments.size(); ++index) {
            compile_value(*arguments[index], static_cast<u8>(argument_base + index));
        }
        emit(Op::CallNative, destination_register, argument_base,
             static_cast<u8>(arguments.size()), &node,
             static_cast<i32>(natives_.find_index(native->name)));
        release(argument_base, static_cast<u32>(arguments.size()));
        if (return_allocated) {
            release(allocated_return, 1);
        }
    }

    const Graph& graph_;
    const NativeLibrary& natives_;
    Program& program_;
    CompileResult& result_;
    const std::unordered_map<Guid, u32>& node_indices_;
    Chunk* chunk_ = nullptr;
    const Node* entry_ = nullptr;
    u32 chunk_index_ = 0;
    std::array<bool, kMaxRegisters> used_{};
    u32 high_water_ = 0;
};

} // namespace

u64 hash_graph(const Graph& graph) {
    return fnv1a(graph_to_json(graph));
}

CompileResult compile_graph(const Graph& graph, const NativeLibrary& natives) {
    CompileResult result;
    result.hash = hash_graph(graph);
    result.diagnostics = validate_graph(graph);
    if (has_errors(result.diagnostics)) {
        return result;
    }

    auto program = std::make_shared<Program>();
    program->kind = graph.kind;
    program->name = graph.name;
    program->hash = result.hash;
    program->node_guids.reserve(graph.nodes.size());
    for (const Node& node : graph.nodes) {
        program->node_guids.push_back(node.id);
    }
    for (const Variable& variable : graph.variables) {
        VariableDef definition;
        definition.id = variable.id;
        definition.name = variable.name;
        definition.type = variable.type;
        definition.exposed = variable.exposed;
        switch (variable.type) {
        case ValueType::Bool:
            definition.default_value = Value::boolean(variable.default_value.boolean);
            break;
        case ValueType::Int:
            definition.default_value = Value::integer(variable.default_value.integer);
            break;
        case ValueType::Float:
            definition.default_value = Value::real(variable.default_value.number);
            break;
        case ValueType::String: {
            u32 string_index = 0;
            bool found = false;
            for (usize index = 0; index < program->strings.size(); ++index) {
                if (program->strings[index] == variable.default_value.string) {
                    string_index = static_cast<u32>(index);
                    found = true;
                    break;
                }
            }
            if (!found) {
                program->strings.push_back(variable.default_value.string);
                string_index = static_cast<u32>(program->strings.size() - 1);
            }
            definition.default_value = Value::string(string_index);
            break;
        }
        case ValueType::None:
            definition.default_value = Value::none();
            break;
        }
        program->variables.push_back(std::move(definition));
    }

    std::unordered_map<Guid, u32> node_indices;
    for (usize index = 0; index < graph.nodes.size(); ++index) {
        node_indices.emplace(graph.nodes[index].id, static_cast<u32>(index));
    }

    std::vector<const Node*> entries;
    if (graph.kind == GraphKind::Event) {
        for (const Node& node : graph.nodes) {
            if (node.kind == NodeKind::Event) {
                entries.push_back(&node);
            }
        }
    } else {
        for (const Node& node : graph.nodes) {
            if (node.kind == NodeKind::FunctionEntry) {
                entries.push_back(&node);
            }
        }
    }

    program->chunks.reserve(entries.size());
    for (const Node* entry : entries) {
        Chunk chunk;
        chunk.is_event = graph.kind == GraphKind::Event;
        if (chunk.is_event) {
            chunk.event_kind = entry->event_kind;
            chunk.custom_name = entry->event_kind == EventKind::Custom ? entry->function
                                                                       : std::string{};
            chunk.name = entry->event_kind == EventKind::Custom
                             ? std::format("custom:{}", entry->function)
                             : event_kind_name(entry->event_kind);
            chunk.parameter_types = event_payload_types(entry->event_kind);
        } else {
            chunk.name = entry->function;
            for (const Pin& pin : entry->pins) {
                if (pin.direction == PinDirection::Output && pin.type != PinType::Exec) {
                    chunk.parameter_types.push_back(value_type_of(pin.type));
                }
            }
            for (const Node& node : graph.nodes) {
                if (node.kind != NodeKind::FunctionResult) {
                    continue;
                }
                const Pin* return_pin = node_pin(node, "return", PinDirection::Input);
                if (return_pin != nullptr) {
                    chunk.return_type = value_type_of(return_pin->type);
                }
            }
        }
        chunk.parameter_count = static_cast<u32>(chunk.parameter_types.size());
        program->chunks.push_back(std::move(chunk));
    }

    ChunkCompiler compiler(graph, natives, *program, result, node_indices);
    for (usize index = 0; index < entries.size(); ++index) {
        const Node& entry = *entries[index];
        Chunk& chunk = program->chunks[index];
        compiler.compile(static_cast<u32>(index), entry, chunk.parameter_types,
                         chunk.return_type);
    }

    if (has_errors(result.diagnostics)) {
        return result;
    }
    result.program = program;
    result.ok = true;
    if (!result.diagnostics.empty()) {
        log_diagnostics(kCompileLogCategory, result.diagnostics);
    }
    return result;
}

} // namespace whale::blueprint
