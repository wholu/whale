#include "whale/scriptvm/Parser.h"

#include <algorithm>
#include <bit>
#include <format>
#include <limits>
#include <utility>

namespace whale::scriptvm {
namespace {

constexpr u32 kMaxNesting = 192;
// An `else if` chain is linear, so it is parsed/checked/emitted without recursion (see parse_if).
// Its length still bounds the depth of the AST's recursive `unique_ptr` teardown, so it gets its
// own explicit, generous cap instead of an implementation-defined stack overflow.
constexpr u32 kMaxElseIfChain = 4096;

Span join_spans(const Span& first, const Span& last) noexcept {
    Span span = first;
    if (last.offset >= first.offset) {
        span.length = last.offset + last.length - first.offset;
    }
    return span;
}

class Parser {
public:
    explicit Parser(LexResult lexed)
        : tokens_(std::move(lexed.tokens)), diagnostics_(std::move(lexed.diagnostics)) {}

    ParseResult run() {
        while (!at_end()) {
            if (!check(TokenKind::KwFn)) {
                error(current().span, "expected 'fn' at module scope");
                while (!at_end() && !check(TokenKind::KwFn)) {
                    advance();
                }
                continue;
            }
            std::unique_ptr<FunctionDecl> function = parse_function();
            if (function != nullptr) {
                module_.functions.push_back(std::move(function));
            } else {
                while (!at_end() && !check(TokenKind::KwFn)) {
                    advance();
                }
            }
        }
        ParseResult result;
        result.module = std::move(module_);
        result.diagnostics = std::move(diagnostics_);
        return result;
    }

private:
    struct DepthGuard {
        Parser* parser;
        ~DepthGuard() { --parser->depth_; }
    };

    [[nodiscard]] bool at_end() const noexcept { return current().kind == TokenKind::End; }
    [[nodiscard]] const Token& current() const noexcept { return tokens_[index_]; }
    [[nodiscard]] const Token& peek(usize ahead = 1) const noexcept {
        const usize target = index_ + ahead;
        return target < tokens_.size() ? tokens_[target] : tokens_.back();
    }
    [[nodiscard]] bool check(TokenKind kind) const noexcept { return current().kind == kind; }

    const Token& advance() noexcept {
        const Token& token = tokens_[index_];
        if (index_ + 1 < tokens_.size()) {
            ++index_;
        }
        return token;
    }

    bool match(TokenKind kind) noexcept {
        if (check(kind)) {
            advance();
            return true;
        }
        return false;
    }

    void error(const Span& span, std::string message) {
        diagnostics_.push_back(Diagnostic{Severity::Error, span, std::move(message)});
    }

    bool expect(TokenKind kind, std::string_view what) {
        if (match(kind)) {
            return true;
        }
        error(current().span,
              std::string("expected ") + std::string(what) + ", found " + token_kind_name(current().kind));
        return false;
    }

    bool enter_depth(const Span& span) {
        if (depth_ >= kMaxNesting) {
            error(span, "expression or statement nesting is too deep");
            return false;
        }
        ++depth_;
        return true;
    }

    std::unique_ptr<FunctionDecl> parse_function() {
        auto function = std::make_unique<FunctionDecl>();
        function->span = current().span;
        advance(); // fn
        if (!check(TokenKind::Identifier)) {
            error(current().span, "expected a function name");
            return nullptr;
        }
        const Token& name = advance();
        function->name = name.text;
        function->span = name.span;

        if (!expect(TokenKind::LParen, "'('")) {
            return nullptr;
        }
        if (!check(TokenKind::RParen)) {
            for (;;) {
                if (!check(TokenKind::Identifier)) {
                    error(current().span, "expected a parameter name");
                    return nullptr;
                }
                Parameter parameter;
                parameter.name = advance().text;
                parameter.span = current().span;
                if (!expect(TokenKind::Colon, "':'")) {
                    return nullptr;
                }
                parameter.type = parse_type();
                function->parameters.push_back(std::move(parameter));
                if (!match(TokenKind::Comma)) {
                    break;
                }
            }
        }
        if (!expect(TokenKind::RParen, "')'")) {
            return nullptr;
        }

        if (match(TokenKind::Arrow)) {
            function->return_type = parse_type();
        }

        function->body = parse_block();
        if (function->body == nullptr) {
            return nullptr;
        }
        return function;
    }

    Type parse_type() {
        Type type = Type::Unit;
        switch (current().kind) {
        case TokenKind::KwUnit:
            type = Type::Unit;
            break;
        case TokenKind::KwI32:
            type = Type::I32;
            break;
        case TokenKind::KwF32:
            type = Type::F32;
            break;
        case TokenKind::KwBool:
            type = Type::Bool;
            break;
        case TokenKind::KwString:
            type = Type::String;
            break;
        default:
            error(current().span, std::string("expected a type (i32, f32, bool, string, unit), found ") +
                                      token_kind_name(current().kind));
            return Type::Unit;
        }
        advance();
        return type;
    }

    StmtPtr parse_block() {
        auto block = std::make_unique<Stmt>();
        block->kind = StmtKind::Block;
        block->span = current().span;
        if (!expect(TokenKind::LBrace, "'{'")) {
            return nullptr;
        }
        while (!at_end() && !check(TokenKind::RBrace)) {
            StmtPtr statement = parse_statement();
            if (statement == nullptr) {
                while (!at_end() && !check(TokenKind::RBrace) && !check(TokenKind::Semicolon)) {
                    advance();
                }
                match(TokenKind::Semicolon);
                continue;
            }
            block->statements.push_back(std::move(statement));
        }
        expect(TokenKind::RBrace, "'}'");
        return block;
    }

    StmtPtr parse_statement() {
        const Span start = current().span;
        if (!enter_depth(start)) {
            if (!at_end()) {
                advance();
            }
            return nullptr;
        }
        DepthGuard guard{this};

        switch (current().kind) {
        case TokenKind::LBrace:
            return parse_block();
        case TokenKind::KwLet:
            return parse_let();
        case TokenKind::KwIf:
            return parse_if();
        case TokenKind::KwWhile:
            return parse_while();
        case TokenKind::KwReturn:
            return parse_return();
        case TokenKind::Identifier:
            if (peek().kind == TokenKind::Equal) {
                auto statement = std::make_unique<Stmt>();
                statement->kind = StmtKind::Assign;
                statement->span = start;
                statement->name = advance().text;
                advance(); // =
                statement->expr = parse_expression();
                expect(TokenKind::Semicolon, "';'");
                return statement;
            }
            [[fallthrough]];
        default:
            break;
        }

        auto statement = std::make_unique<Stmt>();
        statement->kind = StmtKind::Expr;
        statement->span = start;
        statement->expr = parse_expression();
        if (!expect(TokenKind::Semicolon, "';'")) {
            if (statement->expr == nullptr) {
                return nullptr;
            }
        }
        return statement;
    }

    StmtPtr parse_let() {
        auto statement = std::make_unique<Stmt>();
        statement->kind = StmtKind::Let;
        statement->span = current().span;
        advance(); // let
        if (!check(TokenKind::Identifier)) {
            error(current().span, "expected a variable name after 'let'");
            return nullptr;
        }
        statement->name = advance().text;
        if (!expect(TokenKind::Colon, "':'")) {
            return nullptr;
        }
        statement->declared_type = parse_type();
        if (!expect(TokenKind::Equal, "'='")) {
            return nullptr;
        }
        statement->expr = parse_expression();
        if (!expect(TokenKind::Semicolon, "';'")) {
            return nullptr;
        }
        return statement;
    }

    StmtPtr parse_if() {
        // `else if` is a linear chain in the source, so it is parsed iteratively. Recursing here
        // (the obvious `else_branch = parse_if()`) added one C++ frame per `else` with depth_
        // unchanged - the block forms are guarded through parse_statement, but this path was not -
        // so a chain of a few thousand `else if` clauses overflowed the parser stack and killed
        // the process before any diagnostic could be produced.
        auto head = std::make_unique<Stmt>();
        head->kind = StmtKind::If;
        head->span = current().span;
        Stmt* current_if = head.get();
        u32 link_count = 0;
        for (;;) {
            if (++link_count > kMaxElseIfChain) {
                // Refusing here keeps the AST's recursive teardown bounded; the diagnostic is a
                // normal source error, not a crash.
                error(current().span, std::format("else-if chain is longer than {} links",
                                                  kMaxElseIfChain));
                return nullptr;
            }
            current_if->kind = StmtKind::If;
            current_if->span = current().span;
            advance(); // if
            if (!expect(TokenKind::LParen, "'('")) {
                return nullptr;
            }
            current_if->condition = parse_expression();
            if (!expect(TokenKind::RParen, "')'")) {
                return nullptr;
            }
            current_if->body = parse_block();
            if (current_if->body == nullptr) {
                return nullptr;
            }
            if (!match(TokenKind::KwElse)) {
                break;
            }
            if (!check(TokenKind::KwIf)) {
                current_if->else_branch = parse_block();
                break;
            }
            // `else if`: build the nested statement in place and continue the loop. The chain
            // stays flat on the C++ stack; only real nesting (blocks, expressions) is counted.
            auto nested = std::make_unique<Stmt>();
            current_if->else_branch = std::move(nested);
            current_if = current_if->else_branch.get();
        }
        return head;
    }

    StmtPtr parse_while() {
        auto statement = std::make_unique<Stmt>();
        statement->kind = StmtKind::While;
        statement->span = current().span;
        advance(); // while
        if (!expect(TokenKind::LParen, "'('")) {
            return nullptr;
        }
        statement->condition = parse_expression();
        if (!expect(TokenKind::RParen, "')'")) {
            return nullptr;
        }
        statement->body = parse_block();
        if (statement->body == nullptr) {
            return nullptr;
        }
        return statement;
    }

    StmtPtr parse_return() {
        auto statement = std::make_unique<Stmt>();
        statement->kind = StmtKind::Return;
        statement->span = current().span;
        advance(); // return
        if (!check(TokenKind::Semicolon)) {
            statement->expr = parse_expression();
        }
        if (!expect(TokenKind::Semicolon, "';'")) {
            return nullptr;
        }
        return statement;
    }

    ExprPtr parse_expression() { return parse_binary(1); }

    ExprPtr parse_binary(int minimum_precedence) {
        const Span start = current().span;
        if (!enter_depth(start)) {
            if (!at_end()) {
                advance();
            }
            return nullptr;
        }
        DepthGuard guard{this};

        ExprPtr left = parse_unary();
        if (left == nullptr) {
            return nullptr;
        }
        for (;;) {
            const int precedence = binary_precedence(current().kind);
            if (precedence < minimum_precedence) {
                break;
            }
            BinaryOp op = BinaryOp::Add;
            if (!binary_from_token(current().kind, op)) {
                break;
            }
            const Span op_span = advance().span;
            ExprPtr right = parse_binary(precedence + 1);
            if (right == nullptr) {
                error(op_span, "expected an expression after the operator");
                return left;
            }
            auto binary = std::make_unique<Expr>();
            binary->kind = ExprKind::Binary;
            binary->span = join_spans(left->span, right->span);
            binary->binary = op;
            binary->left = std::move(left);
            binary->right = std::move(right);
            left = std::move(binary);
        }
        return left;
    }

    ExprPtr parse_unary() {
        if (check(TokenKind::Minus) || check(TokenKind::Bang)) {
            const Token& token = advance();
            ExprPtr operand = parse_binary(7);
            if (operand == nullptr) {
                error(token.span, "expected an operand after the unary operator");
                return nullptr;
            }
            auto unary = std::make_unique<Expr>();
            unary->kind = ExprKind::Unary;
            unary->span = join_spans(token.span, operand->span);
            unary->unary = token.kind == TokenKind::Minus ? UnaryOp::Negate : UnaryOp::Not;
            unary->left = std::move(operand);
            return unary;
        }
        return parse_primary();
    }

    ExprPtr parse_primary() {
        const Token& token = current();
        switch (token.kind) {
        case TokenKind::IntLiteral: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::IntLiteral;
            expression->span = token.span;
            expression->int_literal = token.int_value;
            advance();
            return expression;
        }
        case TokenKind::FloatLiteral: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::FloatLiteral;
            expression->span = token.span;
            expression->float_bits = token.float_bits;
            advance();
            return expression;
        }
        case TokenKind::KwTrue:
        case TokenKind::KwFalse: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::BoolLiteral;
            expression->span = token.span;
            expression->bool_literal = token.kind == TokenKind::KwTrue;
            advance();
            return expression;
        }
        case TokenKind::KwNan:
        case TokenKind::KwInf: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::FloatLiteral;
            expression->span = token.span;
            const f32 number = token.kind == TokenKind::KwNan ? std::numeric_limits<f32>::quiet_NaN()
                                                              : std::numeric_limits<f32>::infinity();
            expression->float_bits = std::bit_cast<u32>(number);
            advance();
            return expression;
        }
        case TokenKind::StringLiteral: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::StringLiteral;
            expression->span = token.span;
            expression->text = token.text;
            advance();
            return expression;
        }
        case TokenKind::Identifier: {
            auto expression = std::make_unique<Expr>();
            expression->kind = ExprKind::Identifier;
            expression->span = token.span;
            expression->text = token.text;
            advance();
            if (match(TokenKind::LParen)) {
                expression->kind = ExprKind::Call;
                if (!check(TokenKind::RParen)) {
                    for (;;) {
                        ExprPtr argument = parse_expression();
                        if (argument == nullptr) {
                            return expression;
                        }
                        expression->args.push_back(std::move(argument));
                        if (!match(TokenKind::Comma)) {
                            break;
                        }
                    }
                }
                const Span close = current().span;
                if (expect(TokenKind::RParen, "')'")) {
                    expression->span = join_spans(token.span, close);
                }
            }
            return expression;
        }
        case TokenKind::LParen: {
            const Span open = token.span;
            advance();
            if (match(TokenKind::RParen)) {
                auto expression = std::make_unique<Expr>();
                expression->kind = ExprKind::UnitLiteral;
                expression->span = join_spans(open, tokens_[index_ - 1].span);
                return expression;
            }
            ExprPtr inner = parse_expression();
            if (!expect(TokenKind::RParen, "')'")) {
                return inner;
            }
            return inner;
        }
        default:
            error(token.span, std::string("expected an expression, found ") + token_kind_name(token.kind));
            if (!at_end()) {
                advance();
            }
            return nullptr;
        }
    }

    static int binary_precedence(TokenKind kind) noexcept {
        switch (kind) {
        case TokenKind::OrOr:
            return 1;
        case TokenKind::AndAnd:
            return 2;
        case TokenKind::EqEq:
        case TokenKind::NotEq:
            return 3;
        case TokenKind::Less:
        case TokenKind::LessEqual:
        case TokenKind::Greater:
        case TokenKind::GreaterEqual:
            return 4;
        case TokenKind::Plus:
        case TokenKind::Minus:
            return 5;
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent:
            return 6;
        default:
            return 0;
        }
    }

    static bool binary_from_token(TokenKind kind, BinaryOp& out) noexcept {
        switch (kind) {
        case TokenKind::Plus:
            out = BinaryOp::Add;
            return true;
        case TokenKind::Minus:
            out = BinaryOp::Subtract;
            return true;
        case TokenKind::Star:
            out = BinaryOp::Multiply;
            return true;
        case TokenKind::Slash:
            out = BinaryOp::Divide;
            return true;
        case TokenKind::Percent:
            out = BinaryOp::Modulo;
            return true;
        case TokenKind::EqEq:
            out = BinaryOp::Equal;
            return true;
        case TokenKind::NotEq:
            out = BinaryOp::NotEqual;
            return true;
        case TokenKind::Less:
            out = BinaryOp::Less;
            return true;
        case TokenKind::LessEqual:
            out = BinaryOp::LessEqual;
            return true;
        case TokenKind::Greater:
            out = BinaryOp::Greater;
            return true;
        case TokenKind::GreaterEqual:
            out = BinaryOp::GreaterEqual;
            return true;
        case TokenKind::AndAnd:
            out = BinaryOp::And;
            return true;
        case TokenKind::OrOr:
            out = BinaryOp::Or;
            return true;
        default:
            return false;
        }
    }

    std::vector<Token> tokens_;
    std::vector<Diagnostic> diagnostics_;
    usize index_ = 0;
    u32 depth_ = 0;
    Module module_;
};

} // namespace

const char* unary_op_name(UnaryOp op) noexcept {
    switch (op) {
    case UnaryOp::Negate:
        return "-";
    case UnaryOp::Not:
        return "!";
    }
    return "?";
}

const char* binary_op_name(BinaryOp op) noexcept {
    switch (op) {
    case BinaryOp::Add:
        return "+";
    case BinaryOp::Subtract:
        return "-";
    case BinaryOp::Multiply:
        return "*";
    case BinaryOp::Divide:
        return "/";
    case BinaryOp::Modulo:
        return "%";
    case BinaryOp::Equal:
        return "==";
    case BinaryOp::NotEqual:
        return "!=";
    case BinaryOp::Less:
        return "<";
    case BinaryOp::LessEqual:
        return "<=";
    case BinaryOp::Greater:
        return ">";
    case BinaryOp::GreaterEqual:
        return ">=";
    case BinaryOp::And:
        return "&&";
    case BinaryOp::Or:
        return "||";
    }
    return "?";
}

bool ParseResult::ok() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(),
                        [](const Diagnostic& diagnostic) { return diagnostic.severity == Severity::Error; });
}

ParseResult parse(std::string_view source) {
    LexResult lexed = lex(source);
    Parser parser(std::move(lexed));
    return parser.run();
}

} // namespace whale::scriptvm
