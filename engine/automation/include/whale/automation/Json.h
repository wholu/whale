#pragma once

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::automation {

// Small JSON DOM shared by the automation endpoint and its tests. The scene
// serializer keeps its own private parser; this one is public so requests,
// responses, and scene snapshots use one representation.
class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool value);
    Json(int value);
    Json(u32 value);
    Json(i64 value);
    Json(u64 value);
    Json(double value);
    Json(const char* value);
    Json(std::string value);

    [[nodiscard]] static Json array();
    [[nodiscard]] static Json object();

    // Returns a null value and sets `error` when the text is not one complete
    // JSON document. The parser rejects trailing data, control bytes in
    // strings, and nesting deeper than 128 levels.
    [[nodiscard]] static Json parse(std::string_view text, std::string* error = nullptr);

    [[nodiscard]] Type type() const noexcept { return type_; }
    [[nodiscard]] bool is_null() const noexcept { return type_ == Type::Null; }
    [[nodiscard]] bool is_bool() const noexcept { return type_ == Type::Bool; }
    [[nodiscard]] bool is_number() const noexcept { return type_ == Type::Number; }
    [[nodiscard]] bool is_string() const noexcept { return type_ == Type::String; }
    [[nodiscard]] bool is_array() const noexcept { return type_ == Type::Array; }
    [[nodiscard]] bool is_object() const noexcept { return type_ == Type::Object; }

    [[nodiscard]] bool as_bool(bool fallback = false) const noexcept;
    [[nodiscard]] double as_number(double fallback = 0.0) const noexcept;
    [[nodiscard]] i64 as_i64(i64 fallback = 0) const noexcept;
    [[nodiscard]] u64 as_u64(u64 fallback = 0) const noexcept;
    [[nodiscard]] u32 as_u32(u32 fallback = 0) const noexcept;
    [[nodiscard]] const std::string& as_string() const noexcept;
    [[nodiscard]] std::string& as_string() noexcept;
    [[nodiscard]] const Array& as_array() const noexcept;
    [[nodiscard]] Array& as_array() noexcept;
    [[nodiscard]] const Object& as_object() const noexcept;
    [[nodiscard]] Object& as_object() noexcept;

    [[nodiscard]] const Json* find(std::string_view key) const noexcept;
    [[nodiscard]] Json* find(std::string_view key) noexcept;
    // Creates an object when the value is not one already.
    Json& operator[](std::string_view key);
    void set(std::string key, Json value);
    void push(Json value);

    // Compact serialization. Non-finite numbers become null so the output is
    // always valid JSON.
    [[nodiscard]] std::string dump() const;

    [[nodiscard]] bool operator==(const Json& other) const noexcept;

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    bool integer_ = false;
    i64 integer_value_ = 0;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

// ---------------------------------------------------------------------------
// Opt-in strict integer argument validation.
//
// (EnforceDeclaredBounds also rejects

// copied. Whale has no UProperty/ClampMin reflection, so a declared [min,max]
// range is an explicit per-field spec in the dispatch table instead. There is
// no enum-underlying-type analogue in this DOM, so none is faked.
//
// The process-wide switch defaults to OFF: with it off every response is the
// byte-identical v1 response and no validation work is performed.
// ---------------------------------------------------------------------------

void set_strict_integer_validation(bool enabled) noexcept;
[[nodiscard]] bool strict_integer_validation_enabled() noexcept;

enum class IntegerKind { U32, U64, I64 };

// One declared integer argument. `path` is both the lookup key in the params
// object and the JSON path reported in a diagnostic ("limit", "ids[1]").
// A path ending in "[]" means "every element of that array"; the validator
// expands it to "name[index]" paths. `field()` is the top-level name without
// an index (e.g. "ids" for "ids[1]").
struct IntegerFieldSpec {
    IntegerKind kind = IntegerKind::U64;
    std::string path;
    bool has_bounds = false;
    ::whale::i64 min = 0;
    ::whale::u64 max = 0;

    [[nodiscard]] std::string field() const;
    [[nodiscard]] const char* kind_name() const noexcept;

    [[nodiscard]] static IntegerFieldSpec u32(std::string path);
    [[nodiscard]] static IntegerFieldSpec u64(std::string path);
    [[nodiscard]] static IntegerFieldSpec i64(std::string path);
    [[nodiscard]] IntegerFieldSpec bounded(::whale::i64 lower, ::whale::u64 upper) const;
};

// Exactly one diagnostic per offending field: field, kind, message, and path.
struct IntegerDiagnostic {
    std::string field;
    std::string kind;
    std::string message;
    std::string path;

    [[nodiscard]] Json to_json() const;
};

// Decodes one value against one spec. With the switch off this is the legacy
// v1 decode (the value the extraction sites used before narrowing) and never
// reports a diagnostic. With it on the type range is checked before narrowing,
// then any declared bounds; numeric strings and non-finite values are rejected.
[[nodiscard]] bool check_integer_argument(const Json& value, const IntegerFieldSpec& spec, u64& out,
                                          IntegerDiagnostic& diagnostic);

// One-shot pre-write validator. The handler is invoked exactly once, and only
// when the argument is acceptable, so a rejected request never runs it. At
// most one diagnostic is emitted, for the offending field.
template <typename Handler>
[[nodiscard]] bool validate_integer_argument(const Json& value, const IntegerFieldSpec& spec,
                                             Handler&& handler,
                                             std::vector<IntegerDiagnostic>& diagnostics) {
    u64 decoded = 0;
    IntegerDiagnostic diagnostic;
    if (!check_integer_argument(value, spec, decoded, diagnostic)) {
        diagnostics.push_back(std::move(diagnostic));
        return false;
    }
    std::forward<Handler>(handler)(decoded);
    return true;
}

// Pre-write pass over a method's field specs. Missing fields are skipped;
// "name[]" specs expand to one check per element with a "name[index]" path.
// The caller rejects before dispatching to any handler.
[[nodiscard]] std::vector<IntegerDiagnostic> validate_integer_arguments(
    const Json& params, std::span<const IntegerFieldSpec> specs);

} // namespace whale::automation
