#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::profiling::json {

// A pair whose second element is Value cannot be instantiated while Value is still
// incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet. Pattern
// copied from engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward declaration
// plus a whale::Array member, which both STLs accept while the element is incomplete.
// Member and field names stay `object` / `first` / `second`, so no call site changes.
struct Member;

// Minimal, dependency-free JSON value used for benchmark results.
//
// The benchmark only needs its own schema, so this deliberately omits a DOM API, schema
// validation, and pretty-printing controls. Object members keep insertion order, which is what
// makes repeated runs byte-identical apart from the measured values.
struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string string;
    std::vector<Value> array;
    whale::Array<Member> object;

    // Declared here, defined after Member: iterating the object list needs Member
    // complete, which it is not while Value is still being defined.
    Value& set(std::string key, Value value);

    Value() = default;
    explicit Value(bool value) : type(Type::Bool), boolean(value) {}
    explicit Value(f64 value) : type(Type::Number), number(value) {}
    explicit Value(i64 value) : type(Type::Number), number(static_cast<f64>(value)) {}
    explicit Value(u64 value) : type(Type::Number), number(static_cast<f64>(value)) {}
    explicit Value(int value) : type(Type::Number), number(static_cast<f64>(value)) {}
    explicit Value(u32 value) : type(Type::Number), number(static_cast<f64>(value)) {}
    explicit Value(std::string value) : type(Type::String), string(std::move(value)) {}
    explicit Value(const char* value) : type(Type::String), string(value) {}

    static Value make_array() {
        Value value;
        value.type = Type::Array;
        return value;
    }
    static Value make_object() {
        Value value;
        value.type = Type::Object;
        return value;
    }

    Value& push(Value value) {
        type = Type::Array;
        array.push_back(std::move(value));
        return *this;
    }

    [[nodiscard]] const Value* find(std::string_view key) const;
    [[nodiscard]] const Value* at(usize index) const;
    [[nodiscard]] f64 as_number(f64 fallback = 0.0) const {
        return type == Type::Number ? number : fallback;
    }
    [[nodiscard]] u64 as_u64(u64 fallback = 0) const;
    [[nodiscard]] bool as_bool(bool fallback = false) const {
        return type == Type::Bool ? boolean : fallback;
    }
    [[nodiscard]] std::string_view as_string(std::string_view fallback = {}) const {
        return type == Type::String ? std::string_view(string) : fallback;
    }
};

// Defined after Value is complete, so both fields are complete types.
struct Member {
    std::string first;
    Value second;
};

// `inline` because this header is included by several translation units.
inline Value& Value::set(std::string key, Value value) {
    type = Type::Object;
    object.emplace_back(std::move(key), std::move(value));
    return *this;
}

[[nodiscard]] std::string escape(std::string_view text);
[[nodiscard]] std::string dump(const Value& value, int indent = 2);
[[nodiscard]] bool parse(std::string_view text, Value& out, std::string& error);

} // namespace whale::profiling::json
