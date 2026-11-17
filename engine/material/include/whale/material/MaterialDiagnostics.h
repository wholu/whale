#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"
#include "whale/material/MaterialGraph.h"

namespace whale::material {

enum class DiagnosticSeverity : u8 {
    Error,
    Warning,
    Info,
};

enum class DiagnosticCode : u8 {
    None = 0,
    InvalidGraph,
    DuplicateNodeId,
    UnknownNode,
    UnknownInput,
    Cycle,
    MissingInput,
    TypeMismatch,
    InvalidOutput,
    InvalidConstant,
    ParameterTypeMismatch,
    DuplicateParameter,
    UnknownParameter,
    InvalidParameterName,
    StaticSwitchConflict,
    StaticSwitchOverflow,
    UnknownStaticSwitch,
    UnknownCollection,
    UnknownCollectionParameter,
    ParameterBudgetExceeded,
    InvalidMask,
    InvalidTextureInput,
    UnusedNode,
    EmptyGraph,
};

struct MaterialDiagnostic {
    DiagnosticSeverity severity = DiagnosticSeverity::Error;
    DiagnosticCode code = DiagnosticCode::None;
    NodeId node = kInvalidNode;
    PinId pin = kInvalidPin;
    std::string message;
};

[[nodiscard]] const char* diagnostic_severity_name(DiagnosticSeverity severity);
[[nodiscard]] const char* diagnostic_code_name(DiagnosticCode code);
// "error[cycle] node 7 pin 22: ..."
[[nodiscard]] std::string format_diagnostic(const MaterialDiagnostic& diagnostic);
[[nodiscard]] std::string format_diagnostics(const std::vector<MaterialDiagnostic>& diagnostics);
[[nodiscard]] bool has_errors(const std::vector<MaterialDiagnostic>& diagnostics);
[[nodiscard]] usize count_severity(const std::vector<MaterialDiagnostic>& diagnostics,
                                   DiagnosticSeverity severity);

} // namespace whale::material
