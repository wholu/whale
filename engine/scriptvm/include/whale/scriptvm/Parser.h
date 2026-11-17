#pragma once

#include "whale/scriptvm/Ast.h"
#include "whale/scriptvm/Lexer.h"

#include <string_view>
#include <vector>

namespace whale::scriptvm {

struct ParseResult {
    Module module;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept;
};

// Parses a complete Elan module. Lexer diagnostics are included in the result;
// the parser recovers at statement and function boundaries so a single run can
// report more than one syntax error.
[[nodiscard]] ParseResult parse(std::string_view source);

[[nodiscard]] const char* unary_op_name(UnaryOp op) noexcept;
[[nodiscard]] const char* binary_op_name(BinaryOp op) noexcept;

} // namespace whale::scriptvm
