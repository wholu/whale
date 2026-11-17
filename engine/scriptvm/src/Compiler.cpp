#include "whale/scriptvm/Compiler.h"

#include <algorithm>
#include <bit>
#include <format>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::scriptvm {
namespace {

struct Local {
    u32 slot = 0;
    Type type = Type::Unit;
};

struct FunctionSignature {
    std::string name;
    std::vector<Type> parameters;
    Type return_type = Type::Unit;
    u32 index = 0;
};

class Checker {
public:
    Checker(const HostRegistry& hosts, const std::vector<FunctionSignature>& signatures,
            std::unordered_map<std::string, u32>& function_index, std::vector<Diagnostic>& diagnostics)
        : hosts_(hosts), signatures_(signatures), function_index_(function_index), diagnostics_(diagnostics) {
    }

    bool check_function(FunctionDecl& function, const FunctionSignature& signature,
                        std::vector<Type>& local_types, u8& always_returns) {
        scopes_.clear();
        slots_ = 0;
        local_types_.clear();
        return_type_ = signature.return_type;
        function_name_ = function.name;

        if (signature.parameters.size() > kMaxParameters) {
            error(function.span,
                  std::format("function '{}' has more than {} parameters", function.name, kMaxParameters));
        }

        push_scope();
        for (usize index = 0; index < function.parameters.size(); ++index) {
            const Parameter& parameter = function.parameters[index];
            if (find_local(parameter.name) != nullptr) {
                error(parameter.span, std::format("duplicate parameter '{}'", parameter.name));
            }
            const u32 slot = allocate_slot(parameter.type);
            scopes_.back()[parameter.name] = Local{slot, parameter.type};
        }

        const bool body_returns = check_stmt(*function.body);
        pop_scope();

        if (return_type_ != Type::Unit && !body_returns) {
            error(function.span, std::format("function '{}' may fall off the end without returning '{}'",
                                             function.name, type_name(return_type_)));
        }

        local_types = std::move(local_types_);
        always_returns = body_returns ? 1 : 0;
        return true;
    }

private:
    void error(const Span& span, std::string message) {
        diagnostics_.push_back(Diagnostic{Severity::Error, span, std::move(message)});
    }

    void push_scope() { scopes_.emplace_back(); }
    void pop_scope() { scopes_.pop_back(); }

    const Local* find_local(std::string_view name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            const auto found = scope->find(std::string(name));
            if (found != scope->end()) {
                return &found->second;
            }
        }
        return nullptr;
    }

    u32 allocate_slot(Type type) {
        if (slots_ >= kMaxLocals) {
            error(Span{}, std::format("function '{}' exceeds the local slot limit", function_name_));
            return 0;
        }
        local_types_.push_back(type);
        return slots_++;
    }

    Type check_expr(Expr& expression) {
        switch (expression.kind) {
        case ExprKind::IntLiteral:
            expression.type = Type::I32;
            return expression.type;
        case ExprKind::FloatLiteral:
            expression.type = Type::F32;
            return expression.type;
        case ExprKind::BoolLiteral:
            expression.type = Type::Bool;
            return expression.type;
        case ExprKind::StringLiteral:
            expression.type = Type::String;
            return expression.type;
        case ExprKind::UnitLiteral:
            expression.type = Type::Unit;
            return expression.type;
        case ExprKind::Identifier: {
            const Local* local = find_local(expression.text);
            if (local == nullptr) {
                error(expression.span, std::format("unknown identifier '{}'", expression.text));
                expression.type = Type::Unit;
                return expression.type;
            }
            expression.slot = local->slot;
            expression.type = local->type;
            return expression.type;
        }
        case ExprKind::Unary: {
            const Type operand = check_expr(*expression.left);
            if (expression.unary == UnaryOp::Negate) {
                if (!is_numeric(operand)) {
                    error(expression.span,
                          std::format("unary '-' requires i32 or f32, found {}", type_name(operand)));
                    expression.type = Type::Unit;
                } else {
                    expression.type = operand;
                }
            } else {
                if (operand != Type::Bool) {
                    error(expression.span, std::format("'!' requires bool, found {}", type_name(operand)));
                    expression.type = Type::Unit;
                } else {
                    expression.type = Type::Bool;
                }
            }
            return expression.type;
        }
        case ExprKind::Binary:
            return check_binary(expression);
        case ExprKind::Call:
            return check_call(expression);
        }
        expression.type = Type::Unit;
        return expression.type;
    }

    Type check_binary(Expr& expression) {
        const Type left = check_expr(*expression.left);
        const Type right = check_expr(*expression.right);
        const BinaryOp op = expression.binary;

        switch (op) {
        case BinaryOp::Add:
        case BinaryOp::Subtract:
        case BinaryOp::Multiply:
        case BinaryOp::Divide:
        case BinaryOp::Modulo:
            if (!is_numeric(left) || !is_numeric(right)) {
                error(expression.span, std::format("operator '{}' requires numeric operands, found {} and {}",
                                                   binary_op_name(op), type_name(left), type_name(right)));
                expression.type = Type::Unit;
                return expression.type;
            }
            if (left != right) {
                error(expression.span, std::format("operator '{}' requires matching types, found {} and {}",
                                                   binary_op_name(op), type_name(left), type_name(right)));
                expression.type = Type::Unit;
                return expression.type;
            }
            if (op == BinaryOp::Modulo && left != Type::I32) {
                error(expression.span, "'%' is only defined for i32");
                expression.type = Type::Unit;
                return expression.type;
            }
            if ((op == BinaryOp::Divide || op == BinaryOp::Modulo) && left == Type::I32) {
                i32 divisor = 0;
                if (literal_i32(*expression.right, divisor) && divisor == 0) {
                    error(expression.right->span, "integer division by zero");
                }
            }
            expression.type = left;
            return expression.type;

        case BinaryOp::And:
        case BinaryOp::Or:
            if (left != Type::Bool || right != Type::Bool) {
                error(expression.span, std::format("operator '{}' requires bool operands, found {} and {}",
                                                   binary_op_name(op), type_name(left), type_name(right)));
                expression.type = Type::Unit;
            } else {
                expression.type = Type::Bool;
            }
            return expression.type;

        case BinaryOp::Equal:
        case BinaryOp::NotEqual:
            if (left != right || left == Type::Unit) {
                error(expression.span,
                      std::format("operator '{}' requires matching non-unit types, found {} and {}",
                                  binary_op_name(op), type_name(left), type_name(right)));
                expression.type = Type::Unit;
            } else {
                expression.type = Type::Bool;
            }
            return expression.type;

        case BinaryOp::Less:
        case BinaryOp::LessEqual:
        case BinaryOp::Greater:
        case BinaryOp::GreaterEqual:
            if (left != right || (left != Type::I32 && left != Type::F32 && left != Type::String)) {
                error(expression.span,
                      std::format("operator '{}' requires matching i32, f32 or string operands, "
                                  "found {} and {}",
                                  binary_op_name(op), type_name(left), type_name(right)));
                expression.type = Type::Unit;
            } else {
                expression.type = Type::Bool;
            }
            return expression.type;
        }
        expression.type = Type::Unit;
        return expression.type;
    }

    Type check_call(Expr& expression) {
        std::vector<Type> argument_types;
        argument_types.reserve(expression.args.size());
        for (const ExprPtr& argument : expression.args) {
            argument_types.push_back(check_expr(*argument));
        }

        const auto user = function_index_.find(expression.text);
        if (user != function_index_.end()) {
            const FunctionSignature& signature = signatures_[user->second];
            expression.call_kind = Expr::CallKind::User;
            expression.call_target = signature.index;
            check_signature(expression, "function", signature.parameters, signature.return_type,
                            argument_types);
            return signature.return_type;
        }

        const HostFunction* host = hosts_.find(expression.text);
        if (host != nullptr) {
            expression.call_kind = Expr::CallKind::Host;
            expression.call_target = 0;
            check_signature(expression, "host function", host->parameters, host->return_type, argument_types);
            return host->return_type;
        }

        error(expression.span, std::format("unknown function '{}'", expression.text));
        expression.type = Type::Unit;
        return expression.type;
    }

    void check_signature(Expr& expression, std::string_view kind, const std::vector<Type>& parameters,
                         Type return_type, const std::vector<Type>& arguments) {
        if (arguments.size() != parameters.size()) {
            error(expression.span, std::format("{} '{}' expects {} argument(s), found {}", kind,
                                               expression.text, parameters.size(), arguments.size()));
        } else {
            for (usize index = 0; index < arguments.size(); ++index) {
                if (arguments[index] != parameters[index]) {
                    error(expression.args[index]->span,
                          std::format("{} '{}' argument {} expects {}, found {}", kind, expression.text,
                                      index + 1, type_name(parameters[index]), type_name(arguments[index])));
                }
            }
        }
        expression.type = return_type;
    }

    static bool literal_i32(const Expr& expression, i32& out) {
        if (expression.kind == ExprKind::IntLiteral) {
            out = expression.int_literal;
            return true;
        }
        if (expression.kind == ExprKind::Unary && expression.unary == UnaryOp::Negate &&
            expression.left != nullptr && expression.left->kind == ExprKind::IntLiteral) {
            const i32 value = expression.left->int_literal;
            if (value != std::numeric_limits<i32>::min()) {
                out = -value;
                return true;
            }
        }
        return false;
    }

    bool check_stmt(Stmt& statement) {
        switch (statement.kind) {
        case StmtKind::Block: {
            push_scope();
            bool returns = false;
            for (StmtPtr& child : statement.statements) {
                if (check_stmt(*child)) {
                    returns = true;
                }
            }
            pop_scope();
            return returns;
        }
        case StmtKind::Let: {
            const Type initializer = check_expr(*statement.expr);
            if (initializer != statement.declared_type) {
                error(statement.span,
                      std::format("cannot initialise '{}' of type {} with {}", statement.name,
                                  type_name(statement.declared_type), type_name(initializer)));
            }
            if (find_local(statement.name) != nullptr) {
                error(statement.span, std::format("duplicate local '{}'", statement.name));
            }
            const u32 slot = allocate_slot(statement.declared_type);
            scopes_.back()[statement.name] = Local{slot, statement.declared_type};
            statement.slot = slot;
            return false;
        }
        case StmtKind::Assign: {
            const Type value = check_expr(*statement.expr);
            const Local* local = find_local(statement.name);
            if (local == nullptr) {
                error(statement.span, std::format("unknown identifier '{}'", statement.name));
                return false;
            }
            statement.slot = local->slot;
            if (value != local->type) {
                error(statement.span, std::format("cannot assign {} to '{}' of type {}", type_name(value),
                                                  statement.name, type_name(local->type)));
            }
            return false;
        }
        case StmtKind::Expr:
            check_expr(*statement.expr);
            return false;
        case StmtKind::If: {
            // Walk the `else if` chain iteratively: a chain is linear in the source, and
            // recursing once per link overflowed the stack for long chains before any
            // diagnostic could be reported. Only the bodies (real nesting) recurse.
            bool all_branches_return = true;
            const Stmt* link = &statement;
            for (;;) {
                const Type condition = check_expr(*link->condition);
                if (condition != Type::Bool) {
                    error(link->condition->span,
                          std::format("if condition must be bool, found {}", type_name(condition)));
                }
                if (!check_stmt(*link->body)) {
                    all_branches_return = false;
                }
                if (link->else_branch == nullptr) {
                    all_branches_return = false;
                    break;
                }
                if (link->else_branch->kind != StmtKind::If) {
                    if (!check_stmt(*link->else_branch)) {
                        all_branches_return = false;
                    }
                    break;
                }
                link = link->else_branch.get();
            }
            return all_branches_return;
        }
        case StmtKind::While: {
            const Type condition = check_expr(*statement.condition);
            if (condition != Type::Bool) {
                error(statement.condition->span,
                      std::format("while condition must be bool, found {}", type_name(condition)));
            }
            check_stmt(*statement.body);
            return false;
        }
        case StmtKind::Return: {
            if (statement.expr == nullptr) {
                if (return_type_ != Type::Unit) {
                    error(statement.span, std::format("function '{}' must return '{}'", function_name_,
                                                      type_name(return_type_)));
                }
            } else {
                const Type value = check_expr(*statement.expr);
                if (value != return_type_) {
                    error(statement.expr->span, std::format("return expects {}, found {}",
                                                            type_name(return_type_), type_name(value)));
                }
            }
            return true;
        }
        }
        return false;
    }

    const HostRegistry& hosts_;
    const std::vector<FunctionSignature>& signatures_;
    std::unordered_map<std::string, u32>& function_index_;
    std::vector<Diagnostic>& diagnostics_;
    std::vector<std::unordered_map<std::string, Local>> scopes_;
    std::vector<Type> local_types_;
    u32 slots_ = 0;
    Type return_type_ = Type::Unit;
    std::string function_name_;
};

class Emitter {
public:
    Emitter(Program& program, std::unordered_map<std::string, u32>& string_index, Function& function)
        : program_(program), string_index_(string_index), function_(function) {}

    void emit_function(const FunctionDecl& declaration, bool always_returns) {
        emit_stmt(*declaration.body);
        if (declaration.return_type == Type::Unit && !always_returns) {
            emit(Op::PushUnit, 0, 0, declaration.span.line);
            emit(Op::Return, 0, 0, declaration.span.line);
        }
        // Trailing padding. `patch()` points a forward jump at `code.size()` (the very end of the
        // body), which is one past the last instruction whenever nothing follows the statement it
        // closes - e.g. an `if`/`else` whose branches all return, as the last statement of a
        // function (a non-`unit` function gets no trailing `push_unit; return`). The verifier
        // rejects a jump target equal to the code size, so valid programs failed to compile with
        // "jump target N is out of range". One reachable-in-encoding `nop` gives every such jump a
        // real instruction to land on; it is never executed by a verified program.
        emit(Op::Nop, 0, 0, declaration.span.line);
    }

private:
    u32 emit(Op op, i32 imm = 0, u16 b = 0, u32 line = 0) {
        function_.code.push_back(Instruction{op, 0, b, imm});
        function_.lines.push_back(line);
        return static_cast<u32>(function_.code.size() - 1);
    }

    void patch(u32 index) { function_.code[index].imm = static_cast<i32>(function_.code.size()); }

    u32 intern(std::string text) {
        const auto found = string_index_.find(text);
        if (found != string_index_.end()) {
            return found->second;
        }
        const u32 index = static_cast<u32>(program_.strings.size());
        program_.strings.push_back(text);
        string_index_.emplace(std::move(text), index);
        return index;
    }

    void emit_stmt(const Stmt& statement) {
        switch (statement.kind) {
        case StmtKind::Block:
            for (const StmtPtr& child : statement.statements) {
                emit_stmt(*child);
            }
            break;

        case StmtKind::Let:
        case StmtKind::Assign:
            emit_expr(*statement.expr);
            emit(Op::StoreLocal, static_cast<i32>(statement.slot), 0, statement.span.line);
            break;

        case StmtKind::Expr:
            emit_expr(*statement.expr);
            emit(Op::Pop, 0, 0, statement.span.line);
            break;

        case StmtKind::If: {
            // Emit an `else if` chain iteratively (one pass per link) instead of recursing, so a
            // long chain costs no C++ stack. Each link gets its own end-of-if jump, patched once
            // the whole chain has been emitted; the bytecode shape is the same as the recursive
            // form produced for short chains.
            std::vector<u32> end_jumps;
            const Stmt* link = &statement;
            for (;;) {
                emit_expr(*link->condition);
                const u32 false_jump = emit(Op::JumpIfFalse, 0, 0, link->span.line);
                emit(Op::Pop, 0, 0, link->span.line);
                emit_stmt(*link->body);
                end_jumps.push_back(emit(Op::Jump, 0, 0, link->span.line));
                patch(false_jump);
                emit(Op::Pop, 0, 0, link->span.line);
                if (link->else_branch == nullptr) {
                    break;
                }
                if (link->else_branch->kind != StmtKind::If) {
                    emit_stmt(*link->else_branch);
                    break;
                }
                link = link->else_branch.get();
            }
            for (const u32 end_jump : end_jumps) {
                patch(end_jump);
            }
            break;
        }

        case StmtKind::While: {
            const u32 start = static_cast<u32>(function_.code.size());
            emit_expr(*statement.condition);
            const u32 exit_jump = emit(Op::JumpIfFalse, 0, 0, statement.span.line);
            emit(Op::Pop, 0, 0, statement.span.line);
            emit_stmt(*statement.body);
            emit(Op::Jump, static_cast<i32>(start), 0, statement.span.line);
            patch(exit_jump);
            emit(Op::Pop, 0, 0, statement.span.line);
            break;
        }

        case StmtKind::Return:
            if (statement.expr != nullptr) {
                emit_expr(*statement.expr);
            } else {
                emit(Op::PushUnit, 0, 0, statement.span.line);
            }
            emit(Op::Return, 0, 0, statement.span.line);
            break;
        }
    }

    void emit_expr(const Expr& expression) {
        switch (expression.kind) {
        case ExprKind::IntLiteral:
            emit(Op::PushI32, expression.int_literal, 0, expression.span.line);
            break;
        case ExprKind::FloatLiteral:
            emit(Op::PushF32, std::bit_cast<i32>(expression.float_bits), 0, expression.span.line);
            break;
        case ExprKind::BoolLiteral:
            emit(Op::PushBool, expression.bool_literal ? 1 : 0, 0, expression.span.line);
            break;
        case ExprKind::StringLiteral:
            emit(Op::PushString, static_cast<i32>(intern(expression.text)), 0, expression.span.line);
            break;
        case ExprKind::UnitLiteral:
            emit(Op::PushUnit, 0, 0, expression.span.line);
            break;
        case ExprKind::Identifier:
            emit(Op::LoadLocal, static_cast<i32>(expression.slot), 0, expression.span.line);
            break;

        case ExprKind::Unary:
            emit_expr(*expression.left);
            if (expression.unary == UnaryOp::Negate) {
                emit(expression.type == Type::F32 ? Op::NegF32 : Op::NegI32, 0, 0, expression.span.line);
            } else {
                emit(Op::Not, 0, 0, expression.span.line);
            }
            break;

        case ExprKind::Binary: {
            if (expression.binary == BinaryOp::And || expression.binary == BinaryOp::Or) {
                emit_expr(*expression.left);
                const u32 short_jump =
                    emit(expression.binary == BinaryOp::And ? Op::JumpIfFalse : Op::JumpIfTrue, 0, 0,
                         expression.span.line);
                emit(Op::Pop, 0, 0, expression.span.line);
                emit_expr(*expression.right);
                patch(short_jump);
                break;
            }

            emit_expr(*expression.left);
            emit_expr(*expression.right);
            emit(binary_opcode(expression), 0, 0, expression.span.line);
            break;
        }

        case ExprKind::Call: {
            for (const ExprPtr& argument : expression.args) {
                emit_expr(*argument);
            }
            const auto argument_count = static_cast<u16>(expression.args.size());
            if (expression.call_kind == Expr::CallKind::User) {
                emit(Op::Call, static_cast<i32>(expression.call_target), argument_count,
                     expression.span.line);
            } else if (expression.call_kind == Expr::CallKind::Host) {
                emit(Op::CallHost, static_cast<i32>(intern(expression.text)), argument_count,
                     expression.span.line);
            } else {
                emit(Op::PushUnit, 0, 0, expression.span.line);
            }
            break;
        }
        }
    }

    static Op binary_opcode(const Expr& expression) {
        const Type type = expression.left->type;
        switch (expression.binary) {
        case BinaryOp::Add:
            return type == Type::F32 ? Op::AddF32 : Op::AddI32;
        case BinaryOp::Subtract:
            return type == Type::F32 ? Op::SubF32 : Op::SubI32;
        case BinaryOp::Multiply:
            return type == Type::F32 ? Op::MulF32 : Op::MulI32;
        case BinaryOp::Divide:
            return type == Type::F32 ? Op::DivF32 : Op::DivI32;
        case BinaryOp::Modulo:
            return Op::ModI32;
        case BinaryOp::Equal:
            if (type == Type::I32) {
                return Op::CmpEqI32;
            }
            if (type == Type::F32) {
                return Op::CmpEqF32;
            }
            if (type == Type::Bool) {
                return Op::CmpEqBool;
            }
            return Op::CmpEqString;
        case BinaryOp::NotEqual:
            if (type == Type::I32) {
                return Op::CmpNeI32;
            }
            if (type == Type::F32) {
                return Op::CmpNeF32;
            }
            if (type == Type::Bool) {
                return Op::CmpNeBool;
            }
            return Op::CmpNeString;
        case BinaryOp::Less:
            if (type == Type::I32) {
                return Op::CmpLtI32;
            }
            if (type == Type::F32) {
                return Op::CmpLtF32;
            }
            return Op::CmpLtString;
        case BinaryOp::LessEqual:
            if (type == Type::I32) {
                return Op::CmpLeI32;
            }
            if (type == Type::F32) {
                return Op::CmpLeF32;
            }
            return Op::CmpLeString;
        case BinaryOp::Greater:
            if (type == Type::I32) {
                return Op::CmpGtI32;
            }
            if (type == Type::F32) {
                return Op::CmpGtF32;
            }
            return Op::CmpGtString;
        case BinaryOp::GreaterEqual:
            if (type == Type::I32) {
                return Op::CmpGeI32;
            }
            if (type == Type::F32) {
                return Op::CmpGeF32;
            }
            return Op::CmpGeString;
        case BinaryOp::And:
        case BinaryOp::Or:
            break;
        }
        return Op::Nop;
    }

    Program& program_;
    std::unordered_map<std::string, u32>& string_index_;
    Function& function_;
};

} // namespace

CompileResult compile_source(std::string_view source, const HostRegistry& hosts, CompileOptions options) {
    (void)options;
    CompileResult result;
    ParseResult parsed = parse(source);
    if (!parsed.ok()) {
        result.diagnostics = std::move(parsed.diagnostics);
        return result;
    }

    Module& module = parsed.module;
    if (module.functions.size() > kMaxFunctions) {
        result.diagnostics.push_back(
            Diagnostic{Severity::Error, {}, std::format("module has more than {} functions", kMaxFunctions)});
        return result;
    }

    std::vector<FunctionSignature> signatures;
    std::unordered_map<std::string, u32> function_index;
    for (usize index = 0; index < module.functions.size(); ++index) {
        FunctionDecl& declaration = *module.functions[index];
        if (function_index.contains(declaration.name)) {
            result.diagnostics.push_back(Diagnostic{
                Severity::Error, declaration.span, std::format("duplicate function '{}'", declaration.name)});
            continue;
        }
        FunctionSignature signature;
        signature.name = declaration.name;
        signature.return_type = declaration.return_type;
        signature.index = static_cast<u32>(signatures.size());
        for (const Parameter& parameter : declaration.parameters) {
            signature.parameters.push_back(parameter.type);
        }
        function_index.emplace(signature.name, signature.index);
        signatures.push_back(std::move(signature));
    }
    if (function_index.size() != module.functions.size()) {
        return result;
    }

    std::vector<u8> always_returns(module.functions.size(), 0);
    std::vector<std::vector<Type>> local_types(module.functions.size());
    Checker checker(hosts, signatures, function_index, result.diagnostics);
    for (usize index = 0; index < module.functions.size(); ++index) {
        checker.check_function(*module.functions[index], signatures[index], local_types[index],
                               always_returns[index]);
    }

    const bool has_errors =
        std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == Severity::Error; });
    if (has_errors) {
        return result;
    }

    auto program = std::make_shared<Program>();
    program->strings.push_back("");
    std::unordered_map<std::string, u32> string_index;
    string_index.emplace("", 0);

    for (usize index = 0; index < module.functions.size(); ++index) {
        const FunctionDecl& declaration = *module.functions[index];
        Function function;
        function.name = declaration.name;
        function.return_type = declaration.return_type;
        for (const Parameter& parameter : declaration.parameters) {
            function.parameters.push_back(parameter.type);
        }
        function.local_types = std::move(local_types[index]);
        Emitter emitter(*program, string_index, function);
        emitter.emit_function(declaration, always_returns[index]);
        program->functions.push_back(std::move(function));
    }

    // Function names live in the string pool so the serialized form can refer
    // to them by index, exactly like every other symbol.
    for (const Function& function : program->functions) {
        if (!string_index.contains(function.name)) {
            const u32 index = static_cast<u32>(program->strings.size());
            program->strings.push_back(function.name);
            string_index.emplace(function.name, index);
        }
    }

    std::string verify_error;
    if (!verify_program(*program, verify_error)) {
        result.diagnostics.push_back(Diagnostic{
            Severity::Error, {}, std::format("internal bytecode verification failed: {}", verify_error)});
        return result;
    }
    program->verified = true;

    result.program = std::move(program);
    return result;
}

} // namespace whale::scriptvm
