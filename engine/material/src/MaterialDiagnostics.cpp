#include "whale/material/MaterialDiagnostics.h"

namespace whale::material {

const char* diagnostic_severity_name(DiagnosticSeverity severity) {
    switch (severity) {
    case DiagnosticSeverity::Error: return "error";
    case DiagnosticSeverity::Warning: return "warning";
    case DiagnosticSeverity::Info: return "info";
    }
    return "unknown";
}

const char* diagnostic_code_name(DiagnosticCode code) {
    switch (code) {
    case DiagnosticCode::None: return "none";
    case DiagnosticCode::InvalidGraph: return "invalid_graph";
    case DiagnosticCode::DuplicateNodeId: return "duplicate_node_id";
    case DiagnosticCode::UnknownNode: return "unknown_node";
    case DiagnosticCode::UnknownInput: return "unknown_input";
    case DiagnosticCode::Cycle: return "cycle";
    case DiagnosticCode::MissingInput: return "missing_input";
    case DiagnosticCode::TypeMismatch: return "type_mismatch";
    case DiagnosticCode::InvalidOutput: return "invalid_output";
    case DiagnosticCode::InvalidConstant: return "invalid_constant";
    case DiagnosticCode::ParameterTypeMismatch: return "parameter_type_mismatch";
    case DiagnosticCode::DuplicateParameter: return "duplicate_parameter";
    case DiagnosticCode::UnknownParameter: return "unknown_parameter";
    case DiagnosticCode::InvalidParameterName: return "invalid_parameter_name";
    case DiagnosticCode::StaticSwitchConflict: return "static_switch_conflict";
    case DiagnosticCode::StaticSwitchOverflow: return "static_switch_overflow";
    case DiagnosticCode::UnknownStaticSwitch: return "unknown_static_switch";
    case DiagnosticCode::UnknownCollection: return "unknown_collection";
    case DiagnosticCode::UnknownCollectionParameter: return "unknown_collection_parameter";
    case DiagnosticCode::ParameterBudgetExceeded: return "parameter_budget_exceeded";
    case DiagnosticCode::InvalidMask: return "invalid_mask";
    case DiagnosticCode::InvalidTextureInput: return "invalid_texture_input";
    case DiagnosticCode::UnusedNode: return "unused_node";
    case DiagnosticCode::EmptyGraph: return "empty_graph";
    }
    return "unknown";
}

std::string format_diagnostic(const MaterialDiagnostic& diagnostic) {
    std::string text = diagnostic_severity_name(diagnostic.severity);
    text += '[';
    text += diagnostic_code_name(diagnostic.code);
    text += ']';
    if (diagnostic.node != kInvalidNode) {
        text += " node " + std::to_string(diagnostic.node);
    }
    if (diagnostic.pin != kInvalidPin) {
        text += " pin " + std::to_string(diagnostic.pin);
    }
    if (!diagnostic.message.empty()) {
        text += ": ";
        text += diagnostic.message;
    }
    return text;
}

std::string format_diagnostics(const std::vector<MaterialDiagnostic>& diagnostics) {
    std::string text;
    for (const MaterialDiagnostic& diagnostic : diagnostics) {
        if (!text.empty()) {
            text += '\n';
        }
        text += format_diagnostic(diagnostic);
    }
    return text;
}

bool has_errors(const std::vector<MaterialDiagnostic>& diagnostics) {
    for (const MaterialDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == DiagnosticSeverity::Error) {
            return true;
        }
    }
    return false;
}

usize count_severity(const std::vector<MaterialDiagnostic>& diagnostics, DiagnosticSeverity severity) {
    usize count = 0;
    for (const MaterialDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == severity) {
            ++count;
        }
    }
    return count;
}

} // namespace whale::material
