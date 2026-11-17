#pragma once

#include "whale/core/Array.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::cooker {

// Minimal JSON reader for the source manifest. It intentionally supports only
// the value types the manifest uses (objects, arrays, strings, numbers, bools,
// null) so the cooker has no third-party parser dependency.
// Forward declaration so the member below can hold the element type while JsonValue is still
// incomplete; the definition follows JsonValue, at namespace scope rather than inside the
// class (a declaration inside the class names a DIFFERENT, nested type).
struct JsonMember;

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;

    // A pair whose second element is JsonValue cannot be instantiated while JsonValue is
    // still incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet:
    // "incomplete type 'std::pair<std::basic_string<char>, JsonValue>' used in type trait
    // expression". The pattern here is the one this module already uses in
    // engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward declaration plus a
    // whale::Array member, which both STLs accept while the element is incomplete.
    // The member and field names stay `object` / `first` / `second`, so no call site changes.
    whale::Array<JsonMember> object;

    [[nodiscard]] const JsonValue* find(std::string_view key) const;
    [[nodiscard]] bool is_object() const { return type == Type::Object; }
    [[nodiscard]] bool is_array() const { return type == Type::Array; }
    [[nodiscard]] bool is_string() const { return type == Type::String; }
    [[nodiscard]] bool is_number() const { return type == Type::Number; }
    [[nodiscard]] bool is_bool() const { return type == Type::Bool; }
};
// Defined after JsonValue is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    JsonValue second;
};


[[nodiscard]] bool parse_json(std::string_view text, JsonValue& value, std::string* error = nullptr);

} // namespace whale::cooker
