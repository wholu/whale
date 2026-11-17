#include "whale/blueprint/Types.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <system_error>

namespace whale::blueprint {
namespace {

std::string format_float(f64 value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                      std::chars_format::general, 9);
    if (result.ec == std::errc{}) {
        return std::string(buffer, result.ptr);
    }
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return std::string(buffer);
}

} // namespace

const char* value_type_name(ValueType type) noexcept {
    switch (type) {
    case ValueType::None:
        return "none";
    case ValueType::Bool:
        return "bool";
    case ValueType::Int:
        return "int";
    case ValueType::Float:
        return "float";
    case ValueType::String:
        return "string";
    }
    return "none";
}

bool value_type_from_name(std::string_view name, ValueType& out) noexcept {
    for (u8 index = 0; index <= static_cast<u8>(ValueType::String); ++index) {
        const auto type = static_cast<ValueType>(index);
        if (name == value_type_name(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

Value Value::boolean(bool value) noexcept {
    Value result;
    result.type = ValueType::Bool;
    result.data.i = value ? 1 : 0;
    return result;
}

Value Value::integer(i64 value) noexcept {
    Value result;
    result.type = ValueType::Int;
    result.data.i = value;
    return result;
}

Value Value::real(f64 value) noexcept {
    Value result;
    result.type = ValueType::Float;
    result.data.f = value;
    return result;
}

Value Value::string(u32 index) noexcept {
    Value result;
    result.type = ValueType::String;
    result.data.string_index = index;
    return result;
}

bool Value::truthy() const noexcept {
    switch (type) {
    case ValueType::Bool:
    case ValueType::Int:
        return data.i != 0;
    case ValueType::Float:
        return data.f != 0.0;
    case ValueType::String:
        return true;
    case ValueType::None:
        break;
    }
    return false;
}

i64 Value::as_int() const noexcept {
    switch (type) {
    case ValueType::Bool:
    case ValueType::Int:
        return data.i;
    case ValueType::Float:
        return static_cast<i64>(data.f);
    case ValueType::String:
    case ValueType::None:
        break;
    }
    return 0;
}

f64 Value::as_float() const noexcept {
    switch (type) {
    case ValueType::Bool:
    case ValueType::Int:
        return static_cast<f64>(data.i);
    case ValueType::Float:
        return data.f;
    case ValueType::String:
    case ValueType::None:
        break;
    }
    return 0.0;
}

bool Value::as_bool() const noexcept {
    return truthy();
}

u32 Value::as_string_index() const noexcept {
    return type == ValueType::String ? data.string_index : 0u;
}

Literal Literal::none() {
    return {};
}

Literal Literal::of_bool(bool value) {
    Literal result;
    result.type = ValueType::Bool;
    result.boolean = value;
    return result;
}

Literal Literal::of_int(i64 value) {
    Literal result;
    result.type = ValueType::Int;
    result.integer = value;
    return result;
}

Literal Literal::of_float(f64 value) {
    Literal result;
    result.type = ValueType::Float;
    result.number = value;
    return result;
}

Literal Literal::of_string(std::string value) {
    Literal result;
    result.type = ValueType::String;
    result.string = std::move(value);
    return result;
}

Literal Literal::zero_of(ValueType type) {
    switch (type) {
    case ValueType::Bool:
        return of_bool(false);
    case ValueType::Int:
        return of_int(0);
    case ValueType::Float:
        return of_float(0.0);
    case ValueType::String:
        return of_string(std::string{});
    case ValueType::None:
        break;
    }
    return none();
}

bool Literal::parse(std::string_view text, ValueType type, Literal& out) {
    out = zero_of(type);
    out.string.clear();
    switch (type) {
    case ValueType::None:
        return text.empty() || text == "none";
    case ValueType::Bool:
        if (text == "true" || text == "1") {
            out.boolean = true;
            return true;
        }
        if (text == "false" || text == "0") {
            out.boolean = false;
            return true;
        }
        return false;
    case ValueType::Int: {
        i64 value = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            return false;
        }
        out.integer = value;
        return true;
    }
    case ValueType::Float: {
        if (text.empty()) {
            return false;
        }
        std::string owned(text);
        char* end = nullptr;
        const f64 value = std::strtod(owned.c_str(), &end);
        if (end != owned.c_str() + owned.size()) {
            return false;
        }
        out.number = value;
        return true;
    }
    case ValueType::String:
        out.string.assign(text);
        return true;
    }
    return false;
}

std::string Literal::to_string() const {
    switch (type) {
    case ValueType::None:
        return "none";
    case ValueType::Bool:
        return boolean ? "true" : "false";
    case ValueType::Int:
        return std::to_string(integer);
    case ValueType::Float:
        return format_float(number);
    case ValueType::String:
        return string;
    }
    return "none";
}

const char* pin_type_name(PinType type) noexcept {
    switch (type) {
    case PinType::Exec:
        return "exec";
    case PinType::Bool:
        return "bool";
    case PinType::Int:
        return "int";
    case PinType::Float:
        return "float";
    case PinType::String:
        return "string";
    }
    return "exec";
}

bool pin_type_from_name(std::string_view name, PinType& out) noexcept {
    for (u8 index = 0; index <= static_cast<u8>(PinType::String); ++index) {
        const auto type = static_cast<PinType>(index);
        if (name == pin_type_name(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

ValueType value_type_of(PinType type) noexcept {
    switch (type) {
    case PinType::Bool:
        return ValueType::Bool;
    case PinType::Int:
        return ValueType::Int;
    case PinType::Float:
        return ValueType::Float;
    case PinType::String:
        return ValueType::String;
    case PinType::Exec:
        break;
    }
    return ValueType::None;
}

PinType pin_type_of(ValueType type) noexcept {
    switch (type) {
    case ValueType::Bool:
        return PinType::Bool;
    case ValueType::Int:
        return PinType::Int;
    case ValueType::Float:
        return PinType::Float;
    case ValueType::String:
        return PinType::String;
    case ValueType::None:
        break;
    }
    return PinType::Exec;
}

const char* pin_direction_name(PinDirection direction) noexcept {
    return direction == PinDirection::Input ? "in" : "out";
}

bool pin_direction_from_name(std::string_view name, PinDirection& out) noexcept {
    if (name == "in") {
        out = PinDirection::Input;
        return true;
    }
    if (name == "out") {
        out = PinDirection::Output;
        return true;
    }
    return false;
}

const char* graph_kind_name(GraphKind kind) noexcept {
    return kind == GraphKind::Event ? "event" : "function";
}

bool graph_kind_from_name(std::string_view name, GraphKind& out) noexcept {
    if (name == "event") {
        out = GraphKind::Event;
        return true;
    }
    if (name == "function") {
        out = GraphKind::Function;
        return true;
    }
    return false;
}

const char* event_kind_name(EventKind kind) noexcept {
    switch (kind) {
    case EventKind::BeginPlay:
        return "begin_play";
    case EventKind::Tick:
        return "tick";
    case EventKind::Interact:
        return "interact";
    case EventKind::TriggerEnter:
        return "trigger_enter";
    case EventKind::TriggerExit:
        return "trigger_exit";
    case EventKind::Timer:
        return "timer";
    case EventKind::Custom:
        return "custom";
    case EventKind::Count:
        break;
    }
    return "custom";
}

bool event_kind_from_name(std::string_view name, EventKind& out) noexcept {
    for (u8 index = 0; index < static_cast<u8>(EventKind::Count); ++index) {
        const auto kind = static_cast<EventKind>(index);
        if (name == event_kind_name(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

std::vector<ValueType> event_payload_types(EventKind kind) {
    switch (kind) {
    case EventKind::Tick:
        return {ValueType::Float};
    case EventKind::Interact:
    case EventKind::TriggerEnter:
    case EventKind::TriggerExit:
        return {ValueType::Int};
    case EventKind::Timer:
        return {ValueType::Float};
    case EventKind::BeginPlay:
    case EventKind::Custom:
    case EventKind::Count:
        break;
    }
    return {};
}

const char* event_payload_name(EventKind kind, usize index) noexcept {
    switch (kind) {
    case EventKind::Tick:
        return index == 0 ? "DeltaSeconds" : "";
    case EventKind::Interact:
        return index == 0 ? "Instigator" : "";
    case EventKind::TriggerEnter:
    case EventKind::TriggerExit:
        return index == 0 ? "OtherEntity" : "";
    case EventKind::Timer:
        return index == 0 ? "Elapsed" : "";
    case EventKind::BeginPlay:
    case EventKind::Custom:
    case EventKind::Count:
        break;
    }
    return "";
}

const char* node_kind_name(NodeKind kind) noexcept {
    switch (kind) {
    case NodeKind::Event:
        return "event";
    case NodeKind::FunctionEntry:
        return "function_entry";
    case NodeKind::FunctionResult:
        return "function_result";
    case NodeKind::Branch:
        return "branch";
    case NodeKind::Sequence:
        return "sequence";
    case NodeKind::Compare:
        return "compare";
    case NodeKind::Arithmetic:
        return "arithmetic";
    case NodeKind::Call:
        return "call";
    case NodeKind::VariableGet:
        return "variable_get";
    case NodeKind::VariableSet:
        return "variable_set";
    case NodeKind::Literal:
        return "literal";
    }
    return "event";
}

bool node_kind_from_name(std::string_view name, NodeKind& out) noexcept {
    for (u8 index = 0; index <= static_cast<u8>(NodeKind::Literal); ++index) {
        const auto kind = static_cast<NodeKind>(index);
        if (name == node_kind_name(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

const char* compare_op_name(CompareOp op) noexcept {
    switch (op) {
    case CompareOp::Equal:
        return "equal";
    case CompareOp::NotEqual:
        return "not_equal";
    case CompareOp::Less:
        return "less";
    case CompareOp::LessEqual:
        return "less_equal";
    case CompareOp::Greater:
        return "greater";
    case CompareOp::GreaterEqual:
        return "greater_equal";
    }
    return "equal";
}

bool compare_op_from_name(std::string_view name, CompareOp& out) noexcept {
    for (u8 index = 0; index <= static_cast<u8>(CompareOp::GreaterEqual); ++index) {
        const auto op = static_cast<CompareOp>(index);
        if (name == compare_op_name(op)) {
            out = op;
            return true;
        }
    }
    return false;
}

const char* arithmetic_op_name(ArithmeticOp op) noexcept {
    switch (op) {
    case ArithmeticOp::Add:
        return "add";
    case ArithmeticOp::Subtract:
        return "subtract";
    case ArithmeticOp::Multiply:
        return "multiply";
    case ArithmeticOp::Divide:
        return "divide";
    }
    return "add";
}

bool arithmetic_op_from_name(std::string_view name, ArithmeticOp& out) noexcept {
    for (u8 index = 0; index <= static_cast<u8>(ArithmeticOp::Divide); ++index) {
        const auto op = static_cast<ArithmeticOp>(index);
        if (name == arithmetic_op_name(op)) {
            out = op;
            return true;
        }
    }
    return false;
}

const char* diagnostic_severity_name(DiagnosticSeverity severity) noexcept {
    switch (severity) {
    case DiagnosticSeverity::Info:
        return "info";
    case DiagnosticSeverity::Warning:
        return "warning";
    case DiagnosticSeverity::Error:
        return "error";
    }
    return "error";
}

std::string value_to_string(const Value& value, const std::vector<std::string>& strings) {
    switch (value.type) {
    case ValueType::None:
        return "none";
    case ValueType::Bool:
        return value.data.i != 0 ? "true" : "false";
    case ValueType::Int:
        return std::to_string(value.data.i);
    case ValueType::Float:
        return format_float(value.data.f);
    case ValueType::String:
        if (value.data.string_index < strings.size()) {
            return strings[value.data.string_index];
        }
        return "<string?>";
    }
    return "none";
}

} // namespace whale::blueprint
