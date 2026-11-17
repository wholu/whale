#include "whale/blueprint/Graph.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <format>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace whale::blueprint {

Node* Graph::find_node(Guid id) noexcept {
    for (Node& node : nodes) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

const Node* Graph::find_node(Guid id) const noexcept {
    for (const Node& node : nodes) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

Pin* Graph::find_pin(Guid id) noexcept {
    for (Node& node : nodes) {
        for (Pin& pin : node.pins) {
            if (pin.id == id) {
                return &pin;
            }
        }
    }
    return nullptr;
}

const Pin* Graph::find_pin(Guid id) const noexcept {
    for (const Node& node : nodes) {
        for (const Pin& pin : node.pins) {
            if (pin.id == id) {
                return &pin;
            }
        }
    }
    return nullptr;
}

Variable* Graph::find_variable(Guid id) noexcept {
    for (Variable& variable : variables) {
        if (variable.id == id) {
            return &variable;
        }
    }
    return nullptr;
}

const Variable* Graph::find_variable(Guid id) const noexcept {
    for (const Variable& variable : variables) {
        if (variable.id == id) {
            return &variable;
        }
    }
    return nullptr;
}

const Link* Graph::link_to(Guid input_pin) const noexcept {
    for (const Link& link : links) {
        if (link.to_pin == input_pin) {
            return &link;
        }
    }
    return nullptr;
}

std::vector<const Link*> Graph::links_from(Guid output_pin) const {
    std::vector<const Link*> result;
    for (const Link& link : links) {
        if (link.from_pin == output_pin) {
            result.push_back(&link);
        }
    }
    return result;
}

Guid Graph::allocate_guid() noexcept {
    if (next_guid == kInvalidGuid) {
        next_guid = 1;
    }
    while (next_guid == kInvalidGuid) {
        ++next_guid;
    }
    return next_guid++;
}

bool Graph::connect(Guid from_pin, Guid to_pin, std::string* error) {
    const Pin* source = find_pin(from_pin);
    const Pin* target = find_pin(to_pin);
    if (source == nullptr || target == nullptr) {
        if (error != nullptr) {
            *error = "link endpoint does not exist";
        }
        return false;
    }
    if (source->direction != PinDirection::Output || target->direction != PinDirection::Input) {
        if (error != nullptr) {
            *error = "links must run from an output pin to an input pin";
        }
        return false;
    }
    if (source->type != target->type) {
        if (error != nullptr) {
            *error = std::format("pin type mismatch: {} -> {}", pin_type_name(source->type),
                                 pin_type_name(target->type));
        }
        return false;
    }
    if (source->node == target->node) {
        if (error != nullptr) {
            *error = "a node cannot link to itself";
        }
        return false;
    }
    // An input pin accepts one link; replace any existing one. A missing link is
    // the normal case for the first connection, so disconnect() returning false is
    // not an error here.
    (void)disconnect(to_pin);
    Link link;
    link.id = allocate_guid();
    link.from_pin = from_pin;
    link.to_pin = to_pin;
    links.push_back(link);
    return true;
}

bool Graph::disconnect(Guid to_pin) {
    const auto before = links.size();
    std::erase_if(links, [to_pin](const Link& link) { return link.to_pin == to_pin; });
    return links.size() != before;
}

bool Graph::remove_node(Guid node) {
    const Node* existing = find_node(node);
    if (existing == nullptr) {
        return false;
    }
    std::vector<Guid> removed_pins;
    for (const Pin& pin : existing->pins) {
        removed_pins.push_back(pin.id);
    }
    const auto before = nodes.size();
    std::erase_if(nodes, [node](const Node& candidate) { return candidate.id == node; });
    if (nodes.size() == before) {
        return false;
    }
    std::erase_if(links, [&removed_pins](const Link& link) {
        return std::find(removed_pins.begin(), removed_pins.end(), link.from_pin) !=
                   removed_pins.end() ||
               std::find(removed_pins.begin(), removed_pins.end(), link.to_pin) !=
                   removed_pins.end();
    });
    return true;
}

const Pin* Graph::input_source(Guid input_pin) const noexcept {
    const Link* link = link_to(input_pin);
    if (link == nullptr) {
        return nullptr;
    }
    return find_pin(link->from_pin);
}

std::vector<Diagnostic> validate_graph(const Graph& graph) {
    std::vector<Diagnostic> diagnostics;
    const auto error = [&diagnostics](Guid node, Guid pin, std::string message) {
        diagnostics.push_back({DiagnosticSeverity::Error, node, pin, std::move(message)});
    };
    const auto warning = [&diagnostics](Guid node, Guid pin, std::string message) {
        diagnostics.push_back({DiagnosticSeverity::Warning, node, pin, std::move(message)});
    };

    if (graph.name.empty()) {
        warning(kInvalidGuid, kInvalidGuid, "graph has no name");
    }

    std::unordered_map<Guid, const Node*> nodes;
    std::unordered_map<Guid, const Pin*> pins;
    for (const Node& node : graph.nodes) {
        if (node.id == kInvalidGuid) {
            error(kInvalidGuid, kInvalidGuid, "node has a null GUID");
            continue;
        }
        if (!nodes.emplace(node.id, &node).second) {
            error(node.id, kInvalidGuid, std::format("duplicate node GUID {}", node.id));
        }
        for (const Pin& pin : node.pins) {
            if (pin.id == kInvalidGuid) {
                error(node.id, kInvalidGuid, "pin has a null GUID");
                continue;
            }
            if (pin.node != node.id) {
                error(node.id, pin.id, "pin owner does not match its node");
            }
            if (!pins.emplace(pin.id, &pin).second) {
                error(node.id, pin.id, std::format("duplicate pin GUID {}", pin.id));
            }
        }
    }

    std::unordered_set<Guid> variable_ids;
    std::unordered_set<std::string> variable_names;
    for (const Variable& variable : graph.variables) {
        if (variable.id == kInvalidGuid) {
            error(kInvalidGuid, kInvalidGuid, "variable has a null GUID");
            continue;
        }
        if (!variable_ids.insert(variable.id).second) {
            error(kInvalidGuid, kInvalidGuid, std::format("duplicate variable GUID {}", variable.id));
        }
        if (variable.name.empty()) {
            error(kInvalidGuid, kInvalidGuid, "variable has no name");
        } else if (!variable_names.insert(variable.name).second) {
            error(kInvalidGuid, kInvalidGuid,
                  std::format("duplicate variable name '{}'", variable.name));
        }
        if (variable.type == ValueType::None) {
            error(kInvalidGuid, kInvalidGuid,
                  std::format("variable '{}' has no value type", variable.name));
        }
        if (variable.default_value.type != variable.type &&
            variable.default_value.type != ValueType::None) {
            error(kInvalidGuid, kInvalidGuid,
                  std::format("variable '{}' default does not match its type", variable.name));
        }
    }

    std::unordered_set<Guid> link_ids;
    std::unordered_set<Guid> linked_inputs;
    for (const Link& link : graph.links) {
        if (link.id == kInvalidGuid) {
            error(kInvalidGuid, kInvalidGuid, "link has a null GUID");
        } else if (!link_ids.insert(link.id).second) {
            error(kInvalidGuid, kInvalidGuid, std::format("duplicate link GUID {}", link.id));
        }
        const auto from = pins.find(link.from_pin);
        const auto to = pins.find(link.to_pin);
        if (from == pins.end() || to == pins.end()) {
            error(kInvalidGuid, link.from_pin == kInvalidGuid ? link.to_pin : link.from_pin,
                  "link endpoint does not exist");
            continue;
        }
        if (from->second->direction != PinDirection::Output) {
            error(from->second->node, from->second->id, "link source is not an output pin");
        }
        if (to->second->direction != PinDirection::Input) {
            error(to->second->node, to->second->id, "link target is not an input pin");
        }
        if (from->second->type != to->second->type) {
            error(to->second->node, to->second->id,
                  std::format("link type mismatch: {} -> {}",
                              pin_type_name(from->second->type),
                              pin_type_name(to->second->type)));
        }
        if (!linked_inputs.insert(link.to_pin).second) {
            error(to->second->node, to->second->id, "input pin has more than one link");
        }
        if (from->second->node == to->second->node) {
            error(to->second->node, to->second->id, "node links to itself");
        }
    }

    for (const Node& node : graph.nodes) {
        switch (node.kind) {
        case NodeKind::Event:
            if (node.event_kind == EventKind::Custom && node.function.empty()) {
                error(node.id, kInvalidGuid, "custom event has no name");
            }
            break;
        case NodeKind::FunctionEntry:
            if (node.function.empty()) {
                error(node.id, kInvalidGuid, "function entry has no function name");
            }
            break;
        case NodeKind::FunctionResult:
            break;
        case NodeKind::Branch:
            if (node_pin(node, "condition", PinDirection::Input) == nullptr) {
                error(node.id, kInvalidGuid, "branch has no condition pin");
            }
            if (node_pin(node, "true", PinDirection::Output) == nullptr ||
                node_pin(node, "false", PinDirection::Output) == nullptr) {
                error(node.id, kInvalidGuid, "branch is missing an execution output");
            }
            break;
        case NodeKind::Sequence:
            if (node.pins.size() < 2) {
                error(node.id, kInvalidGuid, "sequence has no outputs");
            }
            break;
        case NodeKind::Compare:
        case NodeKind::Arithmetic:
            if (node_pin(node, "a", PinDirection::Input) == nullptr ||
                node_pin(node, "b", PinDirection::Input) == nullptr ||
                node_pin(node, "result", PinDirection::Output) == nullptr) {
                error(node.id, kInvalidGuid, "operator node is missing a pin");
            }
            break;
        case NodeKind::Call:
            if (node.function.empty()) {
                error(node.id, kInvalidGuid, "call node has no function name");
            }
            break;
        case NodeKind::VariableGet:
        case NodeKind::VariableSet:
            if (variable_ids.find(node.variable) == variable_ids.end()) {
                error(node.id, kInvalidGuid, "node references a variable that does not exist");
            }
            break;
        case NodeKind::Literal:
            if (node.literal.type == ValueType::None) {
                warning(node.id, kInvalidGuid, "literal has no value type");
            }
            break;
        }
    }

    if (graph.kind == GraphKind::Event) {
        bool has_event = false;
        std::unordered_set<std::string> event_keys;
        for (const Node& node : graph.nodes) {
            if (node.kind == NodeKind::FunctionEntry || node.kind == NodeKind::FunctionResult) {
                error(node.id, kInvalidGuid, "function nodes belong in a function graph");
            }
            if (node.kind != NodeKind::Event) {
                continue;
            }
            has_event = true;
            std::string key = event_kind_name(node.event_kind);
            if (node.event_kind == EventKind::Custom) {
                key += ':';
                key += node.function;
            }
            if (!event_keys.insert(key).second) {
                error(node.id, kInvalidGuid, std::format("duplicate {} event", key));
            }
            const std::vector<ValueType> payload = event_payload_types(node.event_kind);
            usize payload_pin = 0;
            for (const Pin& pin : node.pins) {
                if (pin.direction == PinDirection::Output && pin.type != PinType::Exec) {
                    if (payload_pin >= payload.size() ||
                        value_type_of(pin.type) != payload[payload_pin]) {
                        error(node.id, pin.id, "event payload pin does not match the event signature");
                    }
                    ++payload_pin;
                }
            }
        }
        if (!has_event) {
            error(kInvalidGuid, kInvalidGuid, "event graph has no event node");
        }
    } else {
        u32 entries = 0;
        u32 results = 0;
        for (const Node& node : graph.nodes) {
            if (node.kind == NodeKind::Event) {
                error(node.id, kInvalidGuid, "event nodes belong in an event graph");
            }
            if (node.kind == NodeKind::FunctionEntry) {
                ++entries;
            }
            if (node.kind == NodeKind::FunctionResult) {
                ++results;
            }
        }
        if (entries != 1) {
            error(kInvalidGuid, kInvalidGuid, "function graph needs exactly one entry node");
        }
        if (results != 1) {
            error(kInvalidGuid, kInvalidGuid, "function graph needs exactly one result node");
        }
    }

    // Exec-cycle and value-cycle detection. Exec cycles are always an authoring
    // error in V1; there are no loop nodes.
    std::unordered_map<Guid, const Node*> by_guid;
    for (const Node& node : graph.nodes) {
        by_guid[node.id] = &node;
    }
    std::unordered_set<Guid> visiting;
    std::unordered_set<Guid> visited;
    std::function<void(const Node&)> visit_exec = [&](const Node& node) {
        if (visited.contains(node.id)) {
            return;
        }
        if (!visiting.insert(node.id).second) {
            error(node.id, kInvalidGuid, "execution cycle detected");
            return;
        }
        for (const Pin& pin : node.pins) {
            if (pin.direction != PinDirection::Output || pin.type != PinType::Exec) {
                continue;
            }
            for (const Link* link : graph.links_from(pin.id)) {
                const Pin* target = graph.find_pin(link->to_pin);
                if (target == nullptr) {
                    continue;
                }
                const auto next = by_guid.find(target->node);
                if (next != by_guid.end()) {
                    visit_exec(*next->second);
                }
            }
        }
        visiting.erase(node.id);
        visited.insert(node.id);
    };
    for (const Node& node : graph.nodes) {
        visit_exec(node);
    }

    std::unordered_set<Guid> value_visiting;
    std::unordered_set<Guid> value_visited;
    std::function<void(const Node&)> visit_value = [&](const Node& node) {
        if (value_visited.contains(node.id)) {
            return;
        }
        if (!value_visiting.insert(node.id).second) {
            error(node.id, kInvalidGuid, "data cycle detected");
            return;
        }
        for (const Pin& pin : node.pins) {
            if (pin.direction != PinDirection::Input || pin.type == PinType::Exec) {
                continue;
            }
            const Link* link = graph.link_to(pin.id);
            if (link == nullptr) {
                continue;
            }
            const Pin* source = graph.find_pin(link->from_pin);
            if (source == nullptr) {
                continue;
            }
            const auto next = by_guid.find(source->node);
            if (next != by_guid.end()) {
                visit_value(*next->second);
            }
        }
        value_visiting.erase(node.id);
        value_visited.insert(node.id);
    };
    for (const Node& node : graph.nodes) {
        visit_value(node);
    }

    return diagnostics;
}

bool has_errors(const std::vector<Diagnostic>& diagnostics) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& diagnostic) {
        return diagnostic.severity == DiagnosticSeverity::Error;
    });
}

void log_diagnostics(std::string_view category, const std::vector<Diagnostic>& diagnostics) {
    for (const Diagnostic& diagnostic : diagnostics) {
        const std::string prefix = diagnostic.node != kInvalidGuid
                                       ? std::format("node {}: ", diagnostic.node)
                                       : std::string{};
        switch (diagnostic.severity) {
        case DiagnosticSeverity::Info:
            WHALE_LOG_INFO(category, "{}{}", prefix, diagnostic.message);
            break;
        case DiagnosticSeverity::Warning:
            WHALE_LOG_WARN(category, "{}{}", prefix, diagnostic.message);
            break;
        case DiagnosticSeverity::Error:
            WHALE_LOG_ERROR(category, "{}{}", prefix, diagnostic.message);
            break;
        }
    }
}

Pin& add_pin(Graph& graph, Node& node, std::string name, PinType type, PinDirection direction,
             Literal default_value, bool required) {
    Pin pin;
    pin.id = graph.allocate_guid();
    pin.node = node.id;
    pin.name = std::move(name);
    pin.type = type;
    pin.direction = direction;
    pin.required = required;
    if (default_value.type == ValueType::None && type != PinType::Exec) {
        pin.default_value = Literal::zero_of(value_type_of(type));
    } else {
        pin.default_value = std::move(default_value);
    }
    node.pins.push_back(std::move(pin));
    return node.pins.back();
}

Node& add_event_node(Graph& graph, EventKind kind, std::string name, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Event;
    node.event_kind = kind;
    node.name = name.empty() ? event_kind_name(kind) : std::move(name);
    if (kind == EventKind::Custom) {
        node.function = node.name;
    }
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "then", PinType::Exec, PinDirection::Output);
    const std::vector<ValueType> payload = event_payload_types(kind);
    for (usize index = 0; index < payload.size(); ++index) {
        add_pin(graph, added, event_payload_name(kind, index), pin_type_of(payload[index]),
                PinDirection::Output);
    }
    return added;
}

Node& add_function_entry(Graph& graph, std::string name, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::FunctionEntry;
    node.function = std::move(name);
    node.name = node.function;
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "then", PinType::Exec, PinDirection::Output);
    return added;
}

Node& add_function_result(Graph& graph, PinType return_type, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::FunctionResult;
    node.name = "Return";
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "exec", PinType::Exec, PinDirection::Input);
    add_pin(graph, added, "return", return_type, PinDirection::Input,
            Literal::zero_of(value_type_of(return_type)), true);
    return added;
}

Node& add_branch(Graph& graph, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Branch;
    node.name = "Branch";
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "exec", PinType::Exec, PinDirection::Input);
    add_pin(graph, added, "condition", PinType::Bool, PinDirection::Input, Literal::of_bool(false));
    add_pin(graph, added, "true", PinType::Exec, PinDirection::Output);
    add_pin(graph, added, "false", PinType::Exec, PinDirection::Output);
    return added;
}

Node& add_sequence(Graph& graph, u32 branches, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Sequence;
    node.name = "Sequence";
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "exec", PinType::Exec, PinDirection::Input);
    for (u32 index = 0; index < std::max(1u, branches); ++index) {
        add_pin(graph, added, std::format("then_{}", index), PinType::Exec, PinDirection::Output);
    }
    return added;
}

Node& add_compare(Graph& graph, CompareOp op, PinType operand_type, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Compare;
    node.compare_op = op;
    node.pure = true;
    node.name = compare_op_name(op);
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "a", operand_type, PinDirection::Input,
            Literal::zero_of(value_type_of(operand_type)), true);
    add_pin(graph, added, "b", operand_type, PinDirection::Input,
            Literal::zero_of(value_type_of(operand_type)), true);
    add_pin(graph, added, "result", PinType::Bool, PinDirection::Output);
    return added;
}

Node& add_arithmetic(Graph& graph, ArithmeticOp op, PinType operand_type, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Arithmetic;
    node.arithmetic_op = op;
    node.pure = true;
    node.name = arithmetic_op_name(op);
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "a", operand_type, PinDirection::Input,
            Literal::zero_of(value_type_of(operand_type)), true);
    add_pin(graph, added, "b", operand_type, PinDirection::Input,
            Literal::zero_of(value_type_of(operand_type)), true);
    add_pin(graph, added, "result", operand_type, PinDirection::Output);
    return added;
}

Node& add_call(Graph& graph, std::string function, std::vector<PinType> parameter_types,
               PinType return_type, bool pure, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Call;
    node.function = function;
    node.name = function;
    node.pure = pure;
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    if (!pure) {
        add_pin(graph, added, "exec", PinType::Exec, PinDirection::Input);
        add_pin(graph, added, "then", PinType::Exec, PinDirection::Output);
    }
    for (usize index = 0; index < parameter_types.size(); ++index) {
        add_pin(graph, added, std::format("arg{}", index), parameter_types[index],
                PinDirection::Input, Literal::zero_of(value_type_of(parameter_types[index])),
                true);
    }
    if (return_type != PinType::Exec) {
        add_pin(graph, added, "return", return_type, PinDirection::Output);
    }
    return added;
}

Node& add_variable_get(Graph& graph, Guid variable, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::VariableGet;
    node.variable = variable;
    node.pure = true;
    const Variable* definition = graph.find_variable(variable);
    node.name = definition != nullptr ? definition->name : "Get";
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "value", definition != nullptr ? pin_type_of(definition->type)
                                                         : PinType::Int,
            PinDirection::Output);
    return added;
}

Node& add_variable_set(Graph& graph, Guid variable, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::VariableSet;
    node.variable = variable;
    const Variable* definition = graph.find_variable(variable);
    node.name = definition != nullptr ? std::format("Set {}", definition->name) : "Set";
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "exec", PinType::Exec, PinDirection::Input);
    add_pin(graph, added, "then", PinType::Exec, PinDirection::Output);
    add_pin(graph, added, "value",
            definition != nullptr ? pin_type_of(definition->type) : PinType::Int,
            PinDirection::Input, Literal::zero_of(definition != nullptr ? definition->type
                                                                       : ValueType::Int),
            true);
    return added;
}

Node& add_literal(Graph& graph, Literal literal, f32 x, f32 y) {
    Node node;
    node.id = graph.allocate_guid();
    node.kind = NodeKind::Literal;
    node.literal = literal;
    node.pure = true;
    node.name = literal.to_string();
    node.x = x;
    node.y = y;
    graph.nodes.push_back(std::move(node));
    Node& added = graph.nodes.back();
    add_pin(graph, added, "value", pin_type_of(literal.type), PinDirection::Output);
    return added;
}

Variable& add_variable(Graph& graph, std::string name, ValueType type, Literal default_value) {
    Variable variable;
    variable.id = graph.allocate_guid();
    variable.name = std::move(name);
    variable.type = type;
    if (default_value.type == ValueType::None) {
        variable.default_value = Literal::zero_of(type);
    } else {
        variable.default_value = std::move(default_value);
    }
    graph.variables.push_back(std::move(variable));
    return graph.variables.back();
}

Pin* node_pin(Node& node, std::string_view name, PinDirection direction) noexcept {
    for (Pin& pin : node.pins) {
        if (pin.name == name && pin.direction == direction) {
            return &pin;
        }
    }
    return nullptr;
}

const Pin* node_pin(const Node& node, std::string_view name, PinDirection direction) noexcept {
    for (const Pin& pin : node.pins) {
        if (pin.name == name && pin.direction == direction) {
            return &pin;
        }
    }
    return nullptr;
}

Graph build_demo_door_graph() {
    Graph graph;
    graph.kind = GraphKind::Event;
    graph.name = "BP_CourtyardDoor";
    graph.id = graph.allocate_guid();

    Variable& gold = add_variable(graph, "Gold", ValueType::Int, Literal::of_int(3));
    Variable& open = add_variable(graph, "DoorOpen", ValueType::Bool, Literal::of_bool(false));

    Node& begin = add_event_node(graph, EventKind::BeginPlay, "BeginPlay", 30.0f, 40.0f);
    Node& set_gold = add_variable_set(graph, gold.id, 270.0f, 40.0f);
    Node& set_open = add_variable_set(graph, open.id, 520.0f, 40.0f);
    Node& gold_literal = add_literal(graph, Literal::of_int(3), 30.0f, 150.0f);
    Node& open_literal = add_literal(graph, Literal::of_bool(true), 270.0f, 150.0f);
    (void)graph.connect(node_pin(gold_literal, "value", PinDirection::Output)->id,
                  node_pin(set_gold, "value", PinDirection::Input)->id);
    (void)graph.connect(node_pin(begin, "then", PinDirection::Output)->id,
                  node_pin(set_gold, "exec", PinDirection::Input)->id);
    (void)graph.connect(node_pin(set_gold, "then", PinDirection::Output)->id,
                  node_pin(set_open, "exec", PinDirection::Input)->id);
    (void)graph.connect(node_pin(open_literal, "value", PinDirection::Output)->id,
                  node_pin(set_open, "value", PinDirection::Input)->id);

    Node& tick = add_event_node(graph, EventKind::Tick, "Tick", 30.0f, 270.0f);
    Node& branch = add_branch(graph, 330.0f, 270.0f);
    Node& get_gold = add_variable_get(graph, gold.id, 60.0f, 420.0f);
    Node& zero = add_literal(graph, Literal::of_int(0), 60.0f, 520.0f);
    Node& compare = add_compare(graph, CompareOp::Greater, PinType::Int, 250.0f, 430.0f);
    Node& tick_call =
        add_call(graph, "door.open", {PinType::Float}, PinType::Exec, false, 630.0f, 180.0f);
    node_pin(tick_call, "arg0", PinDirection::Input)->name = "DeltaSeconds";
    Node& get_gold_again = add_variable_get(graph, gold.id, 560.0f, 330.0f);
    Node& one = add_literal(graph, Literal::of_int(1), 560.0f, 430.0f);
    Node& subtract = add_arithmetic(graph, ArithmeticOp::Subtract, PinType::Int, 760.0f, 350.0f);
    Node& set_gold_again = add_variable_set(graph, gold.id, 980.0f, 190.0f);
    Node& idle_call = add_call(graph, "door.closed", {}, PinType::Exec, false, 630.0f, 500.0f);

    (void)graph.connect(node_pin(tick, "then", PinDirection::Output)->id,
                  node_pin(branch, "exec", PinDirection::Input)->id);
    (void)graph.connect(node_pin(compare, "result", PinDirection::Output)->id,
                  node_pin(branch, "condition", PinDirection::Input)->id);
    (void)graph.connect(node_pin(get_gold, "value", PinDirection::Output)->id,
                  node_pin(compare, "a", PinDirection::Input)->id);
    (void)graph.connect(node_pin(zero, "value", PinDirection::Output)->id,
                  node_pin(compare, "b", PinDirection::Input)->id);
    (void)graph.connect(node_pin(branch, "true", PinDirection::Output)->id,
                  node_pin(tick_call, "exec", PinDirection::Input)->id);
    (void)graph.connect(node_pin(tick, "DeltaSeconds", PinDirection::Output)->id,
                  node_pin(tick_call, "DeltaSeconds", PinDirection::Input)->id);
    (void)graph.connect(node_pin(tick_call, "then", PinDirection::Output)->id,
                  node_pin(set_gold_again, "exec", PinDirection::Input)->id);
    (void)graph.connect(node_pin(get_gold_again, "value", PinDirection::Output)->id,
                  node_pin(subtract, "a", PinDirection::Input)->id);
    (void)graph.connect(node_pin(one, "value", PinDirection::Output)->id,
                  node_pin(subtract, "b", PinDirection::Input)->id);
    (void)graph.connect(node_pin(subtract, "result", PinDirection::Output)->id,
                  node_pin(set_gold_again, "value", PinDirection::Input)->id);
    (void)graph.connect(node_pin(branch, "false", PinDirection::Output)->id,
                  node_pin(idle_call, "exec", PinDirection::Input)->id);
    return graph;
}

} // namespace whale::blueprint
