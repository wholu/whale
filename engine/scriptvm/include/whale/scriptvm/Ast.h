#pragma once

#include "whale/scriptvm/Types.h"

#include <memory>
#include <string>
#include <vector>

namespace whale::scriptvm {

enum class UnaryOp : u8 {
    Negate = 0,
    Not,
};

enum class BinaryOp : u8 {
    Add = 0,
    Subtract,
    Multiply,
    Divide,
    Modulo,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    And,
    Or,
};

enum class ExprKind : u8 {
    IntLiteral = 0,
    FloatLiteral,
    BoolLiteral,
    StringLiteral,
    UnitLiteral,
    Identifier,
    Unary,
    Binary,
    Call,
};

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
    ExprKind kind = ExprKind::UnitLiteral;
    Span span;
    i32 int_literal = 0;
    u32 float_bits = 0;
    bool bool_literal = false;
    std::string text;
    UnaryOp unary = UnaryOp::Negate;
    BinaryOp binary = BinaryOp::Add;
    ExprPtr left;
    ExprPtr right;
    std::vector<ExprPtr> args;

    // Filled by the type checker. `call_target` is an index into the module's
    // function table or the host registry depending on `call_kind`; `slot` is
    // the resolved local slot for an identifier.
    enum class CallKind : u8 { None = 0, User, Host };
    Type type = Type::Unit;
    CallKind call_kind = CallKind::None;
    u32 call_target = 0;
    u32 slot = 0;
};

enum class StmtKind : u8 {
    Let = 0,
    Assign,
    Expr,
    If,
    While,
    Return,
    Block,
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct Stmt {
    StmtKind kind = StmtKind::Block;
    Span span;
    std::string name;
    Type declared_type = Type::Unit;
    u32 slot = 0;                    // resolved local slot for let / assignment
    ExprPtr expr;                    // let initializer, assignment value, expression, return value
    ExprPtr condition;               // if / while
    std::vector<StmtPtr> statements; // block statements
    StmtPtr body;                    // if / while nested block
    StmtPtr else_branch;             // optional else block / else-if
};

struct Parameter {
    std::string name;
    Type type = Type::Unit;
    Span span;
};

struct FunctionDecl {
    std::string name;
    Span span;
    std::vector<Parameter> parameters;
    Type return_type = Type::Unit;
    StmtPtr body;
};

struct Module {
    std::vector<std::unique_ptr<FunctionDecl>> functions;
};

} // namespace whale::scriptvm
