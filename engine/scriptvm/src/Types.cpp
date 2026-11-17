#include "whale/scriptvm/Types.h"

#include <cmath>
#include <cstdio>
#include <format>

namespace whale::scriptvm {
namespace {

bool is_printable_ascii(unsigned char value) noexcept {
    return value >= 0x20 && value < 0x7F;
}

} // namespace

const char* type_name(Type type) noexcept {
    switch (type) {
    case Type::Unit:
        return "unit";
    case Type::I32:
        return "i32";
    case Type::F32:
        return "f32";
    case Type::Bool:
        return "bool";
    case Type::String:
        return "string";
    }
    return "?";
}

bool type_from_name(std::string_view name, Type& out) noexcept {
    if (name == "unit") {
        out = Type::Unit;
    } else if (name == "i32") {
        out = Type::I32;
    } else if (name == "f32") {
        out = Type::F32;
    } else if (name == "bool") {
        out = Type::Bool;
    } else if (name == "string") {
        out = Type::String;
    } else {
        return false;
    }
    return true;
}

bool is_valid_type(u8 raw) noexcept {
    return raw <= static_cast<u8>(Type::String);
}

bool is_numeric(Type type) noexcept {
    return type == Type::I32 || type == Type::F32;
}

std::string quote_string(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char raw : text) {
        const auto value = static_cast<unsigned char>(raw);
        switch (raw) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\0':
            out += "\\0";
            break;
        default:
            if (is_printable_ascii(value)) {
                out.push_back(raw);
            } else {
                out += std::format("\\x{:02x}", static_cast<unsigned>(value));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string value_to_string(const Value& value, std::span<const std::string> strings) {
    switch (value.type) {
    case Type::Unit:
        return "unit";
    case Type::I32:
        return std::format("{}", value.as_i32());
    case Type::F32: {
        const f32 number = value.as_f32();
        if (std::isnan(number)) {
            return "nan";
        }
        if (std::isinf(number)) {
            return number < 0.0f ? "-inf" : "inf";
        }
        return std::format("{:.9g}", static_cast<f64>(number));
    }
    case Type::Bool:
        return value.as_bool() ? "true" : "false";
    case Type::String:
        if (value.as_string_index() < strings.size()) {
            return quote_string(strings[value.as_string_index()]);
        }
        return std::format("<string#{}>", value.as_string_index());
    }
    return "<invalid>";
}

} // namespace whale::scriptvm
