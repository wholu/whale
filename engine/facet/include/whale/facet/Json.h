#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::facet::json {

// A pair whose second element is Value cannot be instantiated while Value is still
// incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet. Pattern
// copied from engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward declaration
// plus a whale::Array member, which both STLs accept while the element is incomplete.
// Member and field names stay `object` / `first` / `second`, so no call site changes.
struct Member;

// Minimal JSON value used by the .whaleui asset format. The parser accepts
// comments and trailing commas so authored files can be annotated. Object keys
// keep insertion order, which keeps save -> load -> save stable.
struct Value {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string text;
    std::vector<Value> array;
    whale::Array<Member> object;

    [[nodiscard]] static Value make_null() { return {}; }
    [[nodiscard]] static Value make_bool(bool value) {
        Value result;
        result.type = Type::Bool;
        result.boolean = value;
        return result;
    }
    [[nodiscard]] static Value make_number(f64 value) {
        Value result;
        result.type = Type::Number;
        result.number = value;
        return result;
    }
    [[nodiscard]] static Value make_string(std::string value) {
        Value result;
        result.type = Type::String;
        result.text = std::move(value);
        return result;
    }
    [[nodiscard]] static Value make_array() {
        Value result;
        result.type = Type::Array;
        return result;
    }
    [[nodiscard]] static Value make_object() {
        Value result;
        result.type = Type::Object;
        return result;
    }

    [[nodiscard]] bool is_null() const { return type == Type::Null; }
    [[nodiscard]] bool is_bool() const { return type == Type::Bool; }
    [[nodiscard]] bool is_number() const { return type == Type::Number; }
    [[nodiscard]] bool is_string() const { return type == Type::String; }
    [[nodiscard]] bool is_array() const { return type == Type::Array; }
    [[nodiscard]] bool is_object() const { return type == Type::Object; }

    [[nodiscard]] const Value* find(std::string_view key) const;
    [[nodiscard]] Value* find(std::string_view key);
    [[nodiscard]] const Value& at(std::string_view key) const;
    void set(std::string key, Value value);

    [[nodiscard]] std::string string_or(std::string fallback = {}) const {
        return is_string() ? text : std::move(fallback);
    }
    [[nodiscard]] f64 number_or(f64 fallback = 0.0) const { return is_number() ? number : fallback; }
    [[nodiscard]] f32 float_or(f32 fallback = 0.0f) const {
        return is_number() ? static_cast<f32>(number) : fallback;
    }
    [[nodiscard]] bool bool_or(bool fallback = false) const {
        return is_bool() ? boolean : fallback;
    }
};

// Defined after Value is complete, so both fields are complete types.
struct Member {
    std::string first;
    Value second;
};

[[nodiscard]] bool parse(std::string_view text, Value& out, std::string* error = nullptr);
[[nodiscard]] std::string write(const Value& value, int indent = 2);

} // namespace whale::facet::json
