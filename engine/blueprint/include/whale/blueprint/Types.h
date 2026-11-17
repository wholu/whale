#pragma once

#include "whale/core/Config.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace whale::blueprint {

// Stable identifiers. Nodes, pins, links and variables all draw from the same
// monotonically increasing space so a GUID is unique inside one graph and stays
// valid across save/load and hot reload.
using Guid = u64;
inline constexpr Guid kInvalidGuid = 0;

// Value types carried by data pins and VM registers. `None` is the implicit
// null value used by an unconnected optional pin.
enum class ValueType : u8 {
    None = 0,
    Bool,
    Int,
    Float,
    String,
};

[[nodiscard]] const char* value_type_name(ValueType type) noexcept;
[[nodiscard]] bool value_type_from_name(std::string_view name, ValueType& out) noexcept;

// Register-machine value. Strings are stored as indices into the program string
// pool, never as owning std::string, so stepping the VM never allocates. The
// struct is 16 bytes and trivially copyable.
struct Value {
    ValueType type = ValueType::None;
    u8 reserved[3] = {};
    union {
        i64 i;
        f64 f;
        u32 string_index;
    } data{};

    [[nodiscard]] static Value none() noexcept { return {}; }
    [[nodiscard]] static Value boolean(bool value) noexcept;
    [[nodiscard]] static Value integer(i64 value) noexcept;
    [[nodiscard]] static Value real(f64 value) noexcept;
    [[nodiscard]] static Value string(u32 index) noexcept;

    [[nodiscard]] bool truthy() const noexcept;
    [[nodiscard]] i64 as_int() const noexcept;
    [[nodiscard]] f64 as_float() const noexcept;
    [[nodiscard]] bool as_bool() const noexcept;
    [[nodiscard]] u32 as_string_index() const noexcept;
};

static_assert(sizeof(Value) == 16, "VM values must stay cache friendly");
static_assert(std::is_trivially_copyable_v<Value>);

// Authoring-time literal. Unlike Value, strings own their text; the compiler
// interns them into the program string pool.
struct Literal {
    ValueType type = ValueType::None;
    bool boolean = false;
    i64 integer = 0;
    f64 number = 0.0;
    std::string string;

    [[nodiscard]] static Literal none();
    [[nodiscard]] static Literal of_bool(bool value);
    [[nodiscard]] static Literal of_int(i64 value);
    [[nodiscard]] static Literal of_float(f64 value);
    [[nodiscard]] static Literal of_string(std::string value);
    [[nodiscard]] static Literal zero_of(ValueType type);
    // Parses the canonical text form written by to_string(). Returns false for
    // an empty or malformed value.
    [[nodiscard]] static bool parse(std::string_view text, ValueType type, Literal& out);
    [[nodiscard]] std::string to_string() const;
};

enum class PinType : u8 {
    Exec = 0,
    Bool,
    Int,
    Float,
    String,
};

[[nodiscard]] const char* pin_type_name(PinType type) noexcept;
[[nodiscard]] bool pin_type_from_name(std::string_view name, PinType& out) noexcept;
[[nodiscard]] ValueType value_type_of(PinType type) noexcept;
[[nodiscard]] PinType pin_type_of(ValueType type) noexcept;

enum class PinDirection : u8 {
    Input = 0,
    Output,
};

[[nodiscard]] const char* pin_direction_name(PinDirection direction) noexcept;
[[nodiscard]] bool pin_direction_from_name(std::string_view name, PinDirection& out) noexcept;

enum class GraphKind : u8 {
    Event = 0,
    Function,
};

[[nodiscard]] const char* graph_kind_name(GraphKind kind) noexcept;
[[nodiscard]] bool graph_kind_from_name(std::string_view name, GraphKind& out) noexcept;

// V1 event set from docs/design/editor-tools-spec.md section 7.
enum class EventKind : u8 {
    BeginPlay = 0,
    Tick,
    Interact,
    TriggerEnter,
    TriggerExit,
    Timer,
    Custom,
    Count,
};

[[nodiscard]] const char* event_kind_name(EventKind kind) noexcept;
[[nodiscard]] bool event_kind_from_name(std::string_view name, EventKind& out) noexcept;
// Payload types passed in registers at event entry: Tick gets DeltaSeconds,
// Interact/Trigger get an entity handle, Timer gets elapsed seconds.
[[nodiscard]] std::vector<ValueType> event_payload_types(EventKind kind);
[[nodiscard]] const char* event_payload_name(EventKind kind, usize index) noexcept;

enum class NodeKind : u8 {
    Event = 0,
    FunctionEntry,
    FunctionResult,
    Branch,
    Sequence,
    Compare,
    Arithmetic,
    Call,
    VariableGet,
    VariableSet,
    Literal,
};

[[nodiscard]] const char* node_kind_name(NodeKind kind) noexcept;
[[nodiscard]] bool node_kind_from_name(std::string_view name, NodeKind& out) noexcept;

enum class CompareOp : u8 {
    Equal = 0,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
};

[[nodiscard]] const char* compare_op_name(CompareOp op) noexcept;
[[nodiscard]] bool compare_op_from_name(std::string_view name, CompareOp& out) noexcept;

enum class ArithmeticOp : u8 {
    Add = 0,
    Subtract,
    Multiply,
    Divide,
};

[[nodiscard]] const char* arithmetic_op_name(ArithmeticOp op) noexcept;
[[nodiscard]] bool arithmetic_op_from_name(std::string_view name, ArithmeticOp& out) noexcept;

enum class DiagnosticSeverity : u8 {
    Info = 0,
    Warning,
    Error,
};

[[nodiscard]] const char* diagnostic_severity_name(DiagnosticSeverity severity) noexcept;

struct Diagnostic {
    DiagnosticSeverity severity = DiagnosticSeverity::Error;
    Guid node = kInvalidGuid;
    Guid pin = kInvalidGuid;
    std::string message;
};

// Renders a Value for the debugger. Strings resolve through the supplied pool.
[[nodiscard]] std::string value_to_string(const Value& value,
                                          const std::vector<std::string>& strings);

} // namespace whale::blueprint
