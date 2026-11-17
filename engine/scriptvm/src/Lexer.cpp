#include "whale/scriptvm/Lexer.h"

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

namespace whale::scriptvm {
namespace {

struct Keyword {
    std::string_view text;
    TokenKind kind;
};

constexpr std::array<Keyword, 16> kKeywords{{
    {"fn", TokenKind::KwFn},
    {"let", TokenKind::KwLet},
    {"if", TokenKind::KwIf},
    {"else", TokenKind::KwElse},
    {"while", TokenKind::KwWhile},
    {"return", TokenKind::KwReturn},
    {"true", TokenKind::KwTrue},
    {"false", TokenKind::KwFalse},
    {"nan", TokenKind::KwNan},
    {"inf", TokenKind::KwInf},
    {"i32", TokenKind::KwI32},
    {"f32", TokenKind::KwF32},
    {"bool", TokenKind::KwBool},
    {"string", TokenKind::KwString},
    {"unit", TokenKind::KwUnit},
    {"", TokenKind::End},
}};

bool is_alpha(char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_';
}

bool is_digit(char value) noexcept {
    return value >= '0' && value <= '9';
}

bool is_alnum(char value) noexcept {
    return is_alpha(value) || is_digit(value);
}

class Lexer {
public:
    explicit Lexer(std::string_view source) : source_(source) {}

    LexResult run() {
        while (!at_end()) {
            skip_space_and_comments();
            if (at_end()) {
                break;
            }
            const u32 start_offset = static_cast<u32>(position_);
            const u32 start_line = line_;
            const u32 start_column = column_;
            const char value = peek();

            if (is_alpha(value)) {
                lex_identifier(start_offset, start_line, start_column);
            } else if (is_digit(value) || (value == '.' && is_digit(peek(1)))) {
                lex_number(start_offset, start_line, start_column);
            } else if (value == '"') {
                lex_string(start_offset, start_line, start_column);
            } else {
                lex_punctuation(start_offset, start_line, start_column);
            }
        }

        Token end;
        end.kind = TokenKind::End;
        end.span = make_span(static_cast<u32>(position_), line_, column_);
        result_.tokens.push_back(std::move(end));
        return std::move(result_);
    }

private:
    [[nodiscard]] bool at_end() const noexcept { return position_ >= source_.size(); }

    [[nodiscard]] char peek(usize ahead = 0) const noexcept {
        const usize index = position_ + ahead;
        return index < source_.size() ? source_[index] : '\0';
    }

    char advance() noexcept {
        const char value = source_[position_++];
        if (value == '\n') {
            ++line_;
            column_ = 1;
        } else {
            ++column_;
        }
        return value;
    }

    [[nodiscard]] Span make_span(u32 offset, u32 line, u32 column) const noexcept {
        Span span;
        span.offset = offset;
        span.length = static_cast<u32>(position_) - offset;
        span.line = line;
        span.column = column;
        return span;
    }

    void error(Span span, std::string message) {
        result_.diagnostics.push_back(Diagnostic{Severity::Error, span, std::move(message)});
    }

    void skip_space_and_comments() {
        for (;;) {
            while (!at_end()) {
                const char value = peek();
                if (value == ' ' || value == '\t' || value == '\r' || value == '\n') {
                    advance();
                } else {
                    break;
                }
            }
            if (peek() != '/' || at_end()) {
                return;
            }
            const char next = peek(1);
            if (next == '/') {
                while (!at_end() && peek() != '\n') {
                    advance();
                }
                continue;
            }
            if (next == '*') {
                const u32 start_offset = static_cast<u32>(position_);
                const u32 start_line = line_;
                const u32 start_column = column_;
                advance();
                advance();
                bool closed = false;
                while (!at_end()) {
                    if (peek() == '*' && peek(1) == '/') {
                        advance();
                        advance();
                        closed = true;
                        break;
                    }
                    advance();
                }
                if (!closed) {
                    error(make_span(start_offset, start_line, start_column), "unterminated block comment");
                }
                continue;
            }
            return;
        }
    }

    void lex_identifier(u32 start_offset, u32 start_line, u32 start_column) {
        while (!at_end() && is_alnum(peek())) {
            advance();
        }
        Token token;
        token.kind = TokenKind::Identifier;
        token.span = make_span(start_offset, start_line, start_column);
        token.text = std::string(source_.substr(start_offset, token.span.length));
        for (const Keyword& keyword : kKeywords) {
            if (keyword.kind != TokenKind::End && keyword.text == token.text) {
                token.kind = keyword.kind;
                break;
            }
        }
        result_.tokens.push_back(std::move(token));
    }

    void lex_number(u32 start_offset, u32 start_line, u32 start_column) {
        bool is_float = false;
        if (peek() == '.') {
            is_float = true;
            advance();
            while (is_digit(peek())) {
                advance();
            }
        } else {
            while (is_digit(peek())) {
                advance();
            }
            if (peek() == '.') {
                is_float = true;
                advance();
                while (is_digit(peek())) {
                    advance();
                }
            }
        }

        if (peek() == 'e' || peek() == 'E') {
            const usize mark = position_;
            const u32 mark_column = column_;
            advance();
            if (peek() == '+' || peek() == '-') {
                advance();
            }
            if (!is_digit(peek())) {
                // Keep the exponent in the literal only when it is well formed so
                // `1e` reports a useful diagnostic instead of a stray identifier.
                position_ = mark;
                column_ = mark_column;
            } else {
                is_float = true;
                while (is_digit(peek())) {
                    advance();
                }
            }
        }

        const Span span = make_span(start_offset, start_line, start_column);
        const std::string_view text = source_.substr(span.offset, span.length);
        Token token;
        token.span = span;
        token.text = std::string(text);

        if (is_float) {
            f64 parsed = 0.0;
            const auto conversion = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (conversion.ec == std::errc::result_out_of_range) {
                error(span, "float literal is out of range");
                return;
            }
            if (conversion.ec != std::errc() || conversion.ptr != text.data() + text.size()) {
                error(span, "malformed float literal");
                return;
            }
            const f32 narrowed = static_cast<f32>(parsed);
            if (std::isinf(narrowed) && std::isfinite(parsed)) {
                error(span, "float literal is out of range for f32");
                return;
            }
            token.kind = TokenKind::FloatLiteral;
            token.float_bits = std::bit_cast<u32>(narrowed);
        } else {
            i64 parsed = 0;
            const auto conversion = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (conversion.ec == std::errc::result_out_of_range ||
                parsed > static_cast<i64>(std::numeric_limits<i32>::max())) {
                error(span, "integer literal is out of range for i32");
                return;
            }
            if (conversion.ec != std::errc() || conversion.ptr != text.data() + text.size()) {
                error(span, "malformed integer literal");
                return;
            }
            token.kind = TokenKind::IntLiteral;
            token.int_value = static_cast<i32>(parsed);
        }
        result_.tokens.push_back(std::move(token));
    }

    void lex_string(u32 start_offset, u32 start_line, u32 start_column) {
        advance(); // opening quote
        std::string decoded;
        bool terminated = false;
        while (!at_end()) {
            const char value = advance();
            if (value == '"') {
                terminated = true;
                break;
            }
            if (value == '\n') {
                break;
            }
            if (value != '\\') {
                decoded.push_back(value);
                continue;
            }
            if (at_end()) {
                break;
            }
            const char escape = advance();
            switch (escape) {
            case '\\':
                decoded.push_back('\\');
                break;
            case '"':
                decoded.push_back('"');
                break;
            case 'n':
                decoded.push_back('\n');
                break;
            case 'r':
                decoded.push_back('\r');
                break;
            case 't':
                decoded.push_back('\t');
                break;
            case '0':
                decoded.push_back('\0');
                break;
            default:
                error(make_span(static_cast<u32>(position_ - 2), line_, column_ > 1 ? column_ - 1 : 1),
                      std::string("unknown escape sequence '\\") + escape + "'");
                decoded.push_back(escape);
                break;
            }
        }
        if (!terminated) {
            error(make_span(start_offset, start_line, start_column), "unterminated string literal");
        }

        Token token;
        token.kind = TokenKind::StringLiteral;
        token.span = make_span(start_offset, start_line, start_column);
        token.text = std::move(decoded);
        result_.tokens.push_back(std::move(token));
    }

    void lex_punctuation(u32 start_offset, u32 start_line, u32 start_column) {
        const char value = advance();
        TokenKind kind = TokenKind::End;
        bool matched = true;
        switch (value) {
        case '(':
            kind = TokenKind::LParen;
            break;
        case ')':
            kind = TokenKind::RParen;
            break;
        case '{':
            kind = TokenKind::LBrace;
            break;
        case '}':
            kind = TokenKind::RBrace;
            break;
        case ',':
            kind = TokenKind::Comma;
            break;
        case ':':
            kind = TokenKind::Colon;
            break;
        case ';':
            kind = TokenKind::Semicolon;
            break;
        case '+':
            kind = TokenKind::Plus;
            break;
        case '-':
            if (peek() == '>') {
                advance();
                kind = TokenKind::Arrow;
            } else {
                kind = TokenKind::Minus;
            }
            break;
        case '*':
            kind = TokenKind::Star;
            break;
        case '/':
            kind = TokenKind::Slash;
            break;
        case '%':
            kind = TokenKind::Percent;
            break;
        case '!':
            if (peek() == '=') {
                advance();
                kind = TokenKind::NotEq;
            } else {
                kind = TokenKind::Bang;
            }
            break;
        case '=':
            if (peek() == '=') {
                advance();
                kind = TokenKind::EqEq;
            } else {
                kind = TokenKind::Equal;
            }
            break;
        case '<':
            if (peek() == '=') {
                advance();
                kind = TokenKind::LessEqual;
            } else {
                kind = TokenKind::Less;
            }
            break;
        case '>':
            if (peek() == '=') {
                advance();
                kind = TokenKind::GreaterEqual;
            } else {
                kind = TokenKind::Greater;
            }
            break;
        case '&':
            if (peek() == '&') {
                advance();
                kind = TokenKind::AndAnd;
            } else {
                matched = false;
            }
            break;
        case '|':
            if (peek() == '|') {
                advance();
                kind = TokenKind::OrOr;
            } else {
                matched = false;
            }
            break;
        default:
            matched = false;
            break;
        }

        if (!matched) {
            error(make_span(start_offset, start_line, start_column),
                  std::string("unexpected character '") + value + "'");
            return;
        }

        Token token;
        token.kind = kind;
        token.span = make_span(start_offset, start_line, start_column);
        result_.tokens.push_back(std::move(token));
    }

    std::string_view source_;
    usize position_ = 0;
    u32 line_ = 1;
    u32 column_ = 1;
    LexResult result_;
};

} // namespace

const char* token_kind_name(TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::End:
        return "end of input";
    case TokenKind::Identifier:
        return "identifier";
    case TokenKind::IntLiteral:
        return "integer literal";
    case TokenKind::FloatLiteral:
        return "float literal";
    case TokenKind::StringLiteral:
        return "string literal";
    case TokenKind::KwFn:
        return "'fn'";
    case TokenKind::KwLet:
        return "'let'";
    case TokenKind::KwIf:
        return "'if'";
    case TokenKind::KwElse:
        return "'else'";
    case TokenKind::KwWhile:
        return "'while'";
    case TokenKind::KwReturn:
        return "'return'";
    case TokenKind::KwTrue:
        return "'true'";
    case TokenKind::KwFalse:
        return "'false'";
    case TokenKind::KwNan:
        return "'nan'";
    case TokenKind::KwInf:
        return "'inf'";
    case TokenKind::KwI32:
        return "'i32'";
    case TokenKind::KwF32:
        return "'f32'";
    case TokenKind::KwBool:
        return "'bool'";
    case TokenKind::KwString:
        return "'string'";
    case TokenKind::KwUnit:
        return "'unit'";
    case TokenKind::LParen:
        return "'('";
    case TokenKind::RParen:
        return "')'";
    case TokenKind::LBrace:
        return "'{'";
    case TokenKind::RBrace:
        return "'}'";
    case TokenKind::Comma:
        return "','";
    case TokenKind::Colon:
        return "':'";
    case TokenKind::Semicolon:
        return "';'";
    case TokenKind::Arrow:
        return "'->'";
    case TokenKind::Plus:
        return "'+'";
    case TokenKind::Minus:
        return "'-'";
    case TokenKind::Star:
        return "'*'";
    case TokenKind::Slash:
        return "'/'";
    case TokenKind::Percent:
        return "'%'";
    case TokenKind::Bang:
        return "'!'";
    case TokenKind::Equal:
        return "'='";
    case TokenKind::EqEq:
        return "'=='";
    case TokenKind::NotEq:
        return "'!='";
    case TokenKind::Less:
        return "'<'";
    case TokenKind::LessEqual:
        return "'<='";
    case TokenKind::Greater:
        return "'>'";
    case TokenKind::GreaterEqual:
        return "'>='";
    case TokenKind::AndAnd:
        return "'&&'";
    case TokenKind::OrOr:
        return "'||'";
    }
    return "?";
}

LexResult lex(std::string_view source) {
    if (source.size() > 4u * 1024u * 1024u) {
        LexResult result;
        Diagnostic diagnostic;
        diagnostic.severity = Severity::Error;
        diagnostic.span = Span{0, static_cast<u32>(source.size()), 1, 1};
        diagnostic.message = "source exceeds the 4 MiB limit";
        result.diagnostics.push_back(std::move(diagnostic));
        // Every lex result must end with the End token: the parser indexes tokens_[0]
        // unconditionally, so a rejection that returns no tokens at all crashes it.
        Token end;
        end.kind = TokenKind::End;
        end.span = Span{0, 0, 1, 1};
        result.tokens.push_back(std::move(end));
        return result;
    }
    Lexer lexer(source);
    return lexer.run();
}

} // namespace whale::scriptvm
