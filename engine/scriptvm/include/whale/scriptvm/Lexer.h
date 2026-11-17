#pragma once

#include "whale/scriptvm/Types.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::scriptvm {

enum class TokenKind : u8 {
    End = 0,
    Identifier,
    IntLiteral,
    FloatLiteral,
    StringLiteral,
    KwFn,
    KwLet,
    KwIf,
    KwElse,
    KwWhile,
    KwReturn,
    KwTrue,
    KwFalse,
    KwNan,
    KwInf,
    KwI32,
    KwF32,
    KwBool,
    KwString,
    KwUnit,
    LParen,
    RParen,
    LBrace,
    RBrace,
    Comma,
    Colon,
    Semicolon,
    Arrow,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Bang,
    Equal,
    EqEq,
    NotEq,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    AndAnd,
    OrOr,
};

[[nodiscard]] const char* token_kind_name(TokenKind kind) noexcept;

struct Token {
    TokenKind kind = TokenKind::End;
    Span span;
    // Identifier text or the decoded bytes of a string literal.
    std::string text;
    i32 int_value = 0;
    u32 float_bits = 0;
};

struct LexResult {
    std::vector<Token> tokens;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
};

// Lexes UTF-8 source. Comments are `//` and non-nested `/* ... */`. Numeric
// literals are decimal only; `nan` and `inf` are reserved f32 literals. Every
// token carries a 1-based line/column and a byte offset.
[[nodiscard]] LexResult lex(std::string_view source);

} // namespace whale::scriptvm
