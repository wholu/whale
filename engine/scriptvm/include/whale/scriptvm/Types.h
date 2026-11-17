#pragma once

#include "whale/core/Config.h"

#include <bit>
#include <span>
#include <string>
#include <string_view>

namespace whale::scriptvm {

// Elan is a small statically typed language. Values carry their runtime type so
// the VM can reject malformed bytecode even when it did not come from our
// compiler. The tag fits in one byte and the payload is 32 bits, keeping a
// value at 8 bytes.
enum class Type : u8 {
    Unit = 0,
    I32,
    F32,
    Bool,
    String,
};

[[nodiscard]] const char* type_name(Type type) noexcept;
[[nodiscard]] bool type_from_name(std::string_view name, Type& out) noexcept;
[[nodiscard]] bool is_valid_type(u8 raw) noexcept;
[[nodiscard]] bool is_numeric(Type type) noexcept;

// Source location shared by the lexer, parser and type checker. Lines and
// columns are 1-based; offset and length are byte counts into the UTF-8 source.
struct Span {
    u32 offset = 0;
    u32 length = 0;
    u32 line = 0;
    u32 column = 0;
};

enum class Severity : u8 {
    Error = 0,
    Warning,
};

struct Diagnostic {
    Severity severity = Severity::Error;
    Span span;
    std::string message;
};

// A register-free value: strings are indices into a program's string pool.
// `data` holds the i32/f32 bit pattern, a 0/1 boolean or a string index.
struct Value {
    Type type = Type::Unit;
    u32 data = 0;

    [[nodiscard]] static Value unit() noexcept { return {}; }
    [[nodiscard]] static Value i32_value(i32 value) noexcept {
        Value result;
        result.type = Type::I32;
        result.data = std::bit_cast<u32>(value);
        return result;
    }
    [[nodiscard]] static Value f32_value(f32 value) noexcept {
        Value result;
        result.type = Type::F32;
        result.data = std::bit_cast<u32>(value);
        return result;
    }
    [[nodiscard]] static Value f32_bits(u32 bits) noexcept {
        Value result;
        result.type = Type::F32;
        result.data = bits;
        return result;
    }
    [[nodiscard]] static Value bool_value(bool value) noexcept {
        Value result;
        result.type = Type::Bool;
        result.data = value ? 1u : 0u;
        return result;
    }
    [[nodiscard]] static Value string_value(u32 index) noexcept {
        Value result;
        result.type = Type::String;
        result.data = index;
        return result;
    }

    [[nodiscard]] i32 as_i32() const noexcept { return std::bit_cast<i32>(data); }
    [[nodiscard]] f32 as_f32() const noexcept { return std::bit_cast<f32>(data); }
    [[nodiscard]] bool as_bool() const noexcept { return data != 0; }
    [[nodiscard]] u32 as_string_index() const noexcept { return data; }
};

static_assert(sizeof(Value) == 8, "Elan values stay at 8 bytes");
static_assert(std::is_trivially_copyable_v<Value>);

// Renders a value for diagnostics and CLI output. String values resolve through
// the supplied pool; a missing pool renders the index as `<string#N>`.
[[nodiscard]] std::string value_to_string(const Value& value, std::span<const std::string> strings = {});

[[nodiscard]] std::string quote_string(std::string_view text);

} // namespace whale::scriptvm
