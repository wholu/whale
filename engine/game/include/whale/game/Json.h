#pragma once

#include "whale/core/Config.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::game::json {

// Small, dependency-free JSON DOM used by settings, save games, and scene
// import. It intentionally supports only the subset those documents need, but
// parses/prints valid JSON and keeps object insertion order so round-trips are
// stable.
class Value {
public:
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Value() = default;

    static Value make_null() { return {}; }
    static Value make_bool(bool value);
    static Value make_number(f64 value);
    static Value make_string(std::string value);
    static Value make_array();
    static Value make_object();

    [[nodiscard]] Type type() const noexcept { return type_; }
    [[nodiscard]] bool is_null() const noexcept { return type_ == Type::Null; }
    [[nodiscard]] bool is_bool() const noexcept { return type_ == Type::Bool; }
    [[nodiscard]] bool is_number() const noexcept { return type_ == Type::Number; }
    [[nodiscard]] bool is_string() const noexcept { return type_ == Type::String; }
    [[nodiscard]] bool is_array() const noexcept { return type_ == Type::Array; }
    [[nodiscard]] bool is_object() const noexcept { return type_ == Type::Object; }

    [[nodiscard]] bool boolean_or(bool fallback) const noexcept;
    [[nodiscard]] f64 number_or(f64 fallback) const noexcept;
    [[nodiscard]] std::string string_or(std::string fallback) const;
    [[nodiscard]] f32 f32_or(f32 fallback) const noexcept;
    [[nodiscard]] u32 u32_or(u32 fallback) const noexcept;
    [[nodiscard]] i64 i64_or(i64 fallback) const noexcept;

    [[nodiscard]] const std::vector<Value>& array() const noexcept { return array_; }
    [[nodiscard]] std::vector<Value>& array() noexcept { return array_; }
    [[nodiscard]] const std::vector<std::pair<std::string, Value>>& object() const noexcept {
        return object_;
    }
    [[nodiscard]] std::vector<std::pair<std::string, Value>>& object() noexcept { return object_; }

    [[nodiscard]] const Value* find(std::string_view key) const noexcept;
    [[nodiscard]] Value* find(std::string_view key) noexcept;
    // Inserts a member, replacing an existing key in place so the printed order
    // matches the document order.
    void set(std::string key, Value value);
    void push(Value value);

private:
    Type type_ = Type::Null;
    bool boolean_ = false;
    f64 number_ = 0.0;
    std::string string_;
    std::vector<Value> array_;
    std::vector<std::pair<std::string, Value>> object_;
};

[[nodiscard]] bool parse(std::string_view text, Value& out, std::string* error = nullptr);
[[nodiscard]] std::string stringify(const Value& value, int indent = 2);

// Reads a whole text file. Returns false when the file cannot be opened.
[[nodiscard]] bool read_text_file(const std::string& path, std::string& out, std::string* error = nullptr);
[[nodiscard]] bool write_text_file(const std::string& path, std::string_view text, std::string* error = nullptr);

} // namespace whale::game::json
