#pragma once

#include "whale/blueprint/Types.h"

#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace whale::blueprint {

struct Pin {
    Guid id = kInvalidGuid;
    Guid node = kInvalidGuid;
    std::string name;
    PinType type = PinType::Exec;
    PinDirection direction = PinDirection::Input;
    Literal default_value;
    bool required = false;
};

struct Node {
    Guid id = kInvalidGuid;
    NodeKind kind = NodeKind::Event;
    std::string name;
    // Native function for Call nodes, custom event name for Event nodes, and
    // function name for FunctionEntry nodes.
    std::string function;
    EventKind event_kind = EventKind::BeginPlay;
    CompareOp compare_op = CompareOp::Equal;
    ArithmeticOp arithmetic_op = ArithmeticOp::Add;
    Guid variable = kInvalidGuid;
    Literal literal;
    bool pure = false;
    f32 x = 0.0f;
    f32 y = 0.0f;
    // Deques keep node/pin/variable references stable while a graph is being
    // authored, which the factories and the editor canvas rely on.
    std::deque<Pin> pins;
};

struct Link {
    Guid id = kInvalidGuid;
    Guid from_pin = kInvalidGuid;
    Guid to_pin = kInvalidGuid;
};

struct Variable {
    Guid id = kInvalidGuid;
    std::string name;
    ValueType type = ValueType::Int;
    Literal default_value;
    bool exposed = true;
};

// Authoring graph. Runtime code never walks this structure: Compiler turns it
// into register bytecode and the VM executes only that program.
struct Graph {
    static constexpr u32 kFormatVersion = 1;

    Guid id = kInvalidGuid;
    u32 format_version = kFormatVersion;
    GraphKind kind = GraphKind::Event;
    std::string name;
    u64 next_guid = 1;
    std::deque<Node> nodes;
    std::vector<Link> links;
    std::deque<Variable> variables;

    [[nodiscard]] Node* find_node(Guid id) noexcept;
    [[nodiscard]] const Node* find_node(Guid id) const noexcept;
    [[nodiscard]] Pin* find_pin(Guid id) noexcept;
    [[nodiscard]] const Pin* find_pin(Guid id) const noexcept;
    [[nodiscard]] Variable* find_variable(Guid id) noexcept;
    [[nodiscard]] const Variable* find_variable(Guid id) const noexcept;
    [[nodiscard]] const Link* link_to(Guid input_pin) const noexcept;
    [[nodiscard]] std::vector<const Link*> links_from(Guid output_pin) const;

    // Allocates a unique GUID in this graph. Layout-only edits never renumber
    // existing identifiers.
    [[nodiscard]] Guid allocate_guid() noexcept;

    // Connects two pins. An input pin accepts one link; connecting again
    // replaces the previous link. Type and direction mismatches are rejected.
    [[nodiscard]] bool connect(Guid from_pin, Guid to_pin, std::string* error = nullptr);
    [[nodiscard]] bool disconnect(Guid to_pin);
    [[nodiscard]] bool remove_node(Guid node);

    // Input pin feeding this value pin, or null when unconnected.
    [[nodiscard]] const Pin* input_source(Guid input_pin) const noexcept;
};

// Structure-level validation that does not need the native registry. Compiler
// appends its own diagnostics for native calls and code generation.
[[nodiscard]] std::vector<Diagnostic> validate_graph(const Graph& graph);
[[nodiscard]] bool has_errors(const std::vector<Diagnostic>& diagnostics);
void log_diagnostics(std::string_view category, const std::vector<Diagnostic>& diagnostics);

// --- Node factories -------------------------------------------------------
// Each factory adds standard pins so the editor and compiler agree on names.

Pin& add_pin(Graph& graph, Node& node, std::string name, PinType type, PinDirection direction,
             Literal default_value = Literal::none(), bool required = false);

Node& add_event_node(Graph& graph, EventKind kind, std::string name, f32 x, f32 y);
Node& add_function_entry(Graph& graph, std::string name, f32 x, f32 y);
Node& add_function_result(Graph& graph, PinType return_type, f32 x, f32 y);
Node& add_branch(Graph& graph, f32 x, f32 y);
Node& add_sequence(Graph& graph, u32 branches, f32 x, f32 y);
Node& add_compare(Graph& graph, CompareOp op, PinType operand_type, f32 x, f32 y);
Node& add_arithmetic(Graph& graph, ArithmeticOp op, PinType operand_type, f32 x, f32 y);
Node& add_call(Graph& graph, std::string function, std::vector<PinType> parameter_types,
               PinType return_type, bool pure, f32 x, f32 y);
Node& add_variable_get(Graph& graph, Guid variable, f32 x, f32 y);
Node& add_variable_set(Graph& graph, Guid variable, f32 x, f32 y);
Node& add_literal(Graph& graph, Literal literal, f32 x, f32 y);

Variable& add_variable(Graph& graph, std::string name, ValueType type,
                       Literal default_value = Literal::none());

[[nodiscard]] Pin* node_pin(Node& node, std::string_view name, PinDirection direction) noexcept;
[[nodiscard]] const Pin* node_pin(const Node& node, std::string_view name,
                                  PinDirection direction) noexcept;

// Emits the demo "Door" event graph used by the editor screenshot and manual
// smoke test: BeginPlay sets Gold, Tick branches on Gold > 0 and calls a native,
// then decrements the variable.
[[nodiscard]] Graph build_demo_door_graph();

} // namespace whale::blueprint
