#pragma once

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/reflection/Reflection.h"

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace whale::reflection {

// Primary template classifies unknown types as Custom. Engine modules and
// tests specialize it for domain handles (Entity, AssetHandle) or document
// types that should not be treated as opaque blobs.
template<typename T> struct FieldTypeTraits {
    static constexpr FieldKind kind = std::is_enum_v<T> ? FieldKind::Enum : FieldKind::Custom;
};

template<> struct FieldTypeTraits<bool> {
    static constexpr FieldKind kind = FieldKind::Bool;
};

template<> struct FieldTypeTraits<i8> {
    static constexpr FieldKind kind = FieldKind::Int8;
};

template<> struct FieldTypeTraits<i16> {
    static constexpr FieldKind kind = FieldKind::Int16;
};

template<> struct FieldTypeTraits<i32> {
    static constexpr FieldKind kind = FieldKind::Int32;
};

template<> struct FieldTypeTraits<i64> {
    static constexpr FieldKind kind = FieldKind::Int64;
};

template<> struct FieldTypeTraits<u8> {
    static constexpr FieldKind kind = FieldKind::UInt8;
};

template<> struct FieldTypeTraits<u16> {
    static constexpr FieldKind kind = FieldKind::UInt16;
};

template<> struct FieldTypeTraits<u32> {
    static constexpr FieldKind kind = FieldKind::UInt32;
};

template<> struct FieldTypeTraits<u64> {
    static constexpr FieldKind kind = FieldKind::UInt64;
};

template<> struct FieldTypeTraits<f32> {
    static constexpr FieldKind kind = FieldKind::Float;
};

template<> struct FieldTypeTraits<f64> {
    static constexpr FieldKind kind = FieldKind::Double;
};

template<> struct FieldTypeTraits<Vec2> {
    static constexpr FieldKind kind = FieldKind::Vec2;
};

template<> struct FieldTypeTraits<Vec3> {
    static constexpr FieldKind kind = FieldKind::Vec3;
};

template<> struct FieldTypeTraits<Vec4> {
    static constexpr FieldKind kind = FieldKind::Vec4;
};

template<> struct FieldTypeTraits<Quat> {
    static constexpr FieldKind kind = FieldKind::Quat;
};

template<> struct FieldTypeTraits<Mat4> {
    static constexpr FieldKind kind = FieldKind::Mat4;
};

template<> struct FieldTypeTraits<std::string> {
    static constexpr FieldKind kind = FieldKind::String;
};

template<typename T> [[nodiscard]] constexpr FieldKind field_kind() noexcept {
    using Value = std::remove_cv_t<std::remove_reference_t<T>>;
    return FieldTypeTraits<Value>::kind;
}

struct FieldOptions {
    FieldFlags flags = FieldFlags::Serialize;
    // Auto asks TypeBuilder to deduce the kind from the member type.
    FieldKind kind = FieldKind::Auto;
    std::string type_name;
    f64 range_min = 0.0;
    f64 range_max = 0.0;
    // Zero means "one element", or the array extent for array members.
    u32 element_count = 0;
};

[[nodiscard]] inline FieldOptions field_options() {
    return FieldOptions{};
}

[[nodiscard]] inline FieldOptions field_options(FieldOptions options) {
    return options;
}

[[nodiscard]] inline FieldOptions field_options(FieldFlags flags) {
    FieldOptions options;
    options.flags = flags;
    return options;
}

[[nodiscard]] inline FieldOptions field_options(FieldFlags flags, f64 range_min, f64 range_max) {
    FieldOptions options;
    options.flags = flags | FieldFlags::Range;
    options.range_min = range_min;
    options.range_max = range_max;
    return options;
}

[[nodiscard]] inline FieldOptions field_options_with_kind(FieldKind kind, FieldOptions options) {
    options.kind = kind;
    return options;
}

[[nodiscard]] inline FieldOptions field_options_with_type(std::string_view type_name, FieldOptions options) {
    options.type_name = std::string(type_name);
    return options;
}

// Offset of a member inside its owner. This uses a live default-constructed
// object instead of offsetof(), which is only standard for standard-layout
// types. Types with a deleted default constructor must use WHALE_FIELD_OFFSET.
template<typename T, typename M> [[nodiscard]] usize member_offset(M T::* member) {
    T instance{};
    const auto* object_address = std::addressof(instance);
    const auto* member_address = std::addressof(instance.*member);
    return static_cast<usize>(reinterpret_cast<const std::byte*>(member_address) -
                              reinterpret_cast<const std::byte*>(object_address));
}

[[nodiscard]] FieldInfo make_field_info(std::string name, usize offset, usize size, usize alignment,
                                        FieldKind kind, FieldOptions options);

// Accumulates metadata inside a reflected type declaration, then hands it to
// the registry. Builders are only used during startup registration.
class TypeBuilder {
public:
    TypeBuilder(std::string name, usize size, usize alignment, TypeFlags flags = TypeFlags::Struct);

    TypeBuilder& id(TypeId value) noexcept;
    TypeBuilder& flags(TypeFlags value) noexcept;
    TypeBuilder& base(std::string_view name);
    TypeBuilder& base(TypeId id, std::string_view name);
    TypeBuilder& enumerator(std::string name, i64 value);
    TypeBuilder& enumerators(std::initializer_list<EnumEntry> entries);
    TypeBuilder& enumerators(std::vector<EnumEntry> entries);
    TypeBuilder& add_field(FieldInfo field);

    template<typename T, typename M>
    TypeBuilder& field(const char* name, M T::* member, FieldOptions options = {}) {
        const FieldKind kind = options.kind == FieldKind::Auto ? field_kind<M>() : options.kind;
        return add_field(
            make_field_info(name, member_offset(member), sizeof(M), alignof(M), kind, std::move(options)));
    }

    // Array members carry the extent in element_count and the element size in
    // FieldInfo::size.
    template<typename T, typename E, usize N>
    TypeBuilder& field(const char* name, E (T::*member)[N], FieldOptions options = {}) {
        const FieldKind kind = options.kind == FieldKind::Auto ? field_kind<E>() : options.kind;
        if (options.element_count == 0) {
            options.element_count = static_cast<u32>(N);
        }
        return add_field(
            make_field_info(name, member_offset(member), sizeof(E), alignof(E), kind, std::move(options)));
    }

    // Escape hatch for types that cannot be default constructed or need an
    // offset that cannot be expressed by a member pointer.
    template<typename M> TypeBuilder& field_at(const char* name, usize offset, FieldOptions options = {}) {
        const FieldKind kind = options.kind == FieldKind::Auto ? field_kind<M>() : options.kind;
        return add_field(make_field_info(name, offset, sizeof(M), alignof(M), kind, std::move(options)));
    }

    [[nodiscard]] TypeInfo build() const;
    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] usize field_count() const noexcept { return fields_.size(); }

private:
    std::string name_;
    TypeId id_ = kInvalidTypeId;
    u32 size_ = 0;
    u32 alignment_ = 1;
    TypeFlags flags_ = TypeFlags::None;
    TypeId base_id_ = kInvalidTypeId;
    std::string base_name_;
    std::vector<FieldInfo> fields_;
    std::vector<EnumEntry> enumerators_;
};

// Registers a builder and logs validation failures. Used by the macros below.
[[nodiscard]] const TypeInfo* register_type_or_log(TypeBuilder builder);

template<typename T> [[nodiscard]] const TypeInfo* register_reflected() {
    static const TypeInfo* type = register_type_or_log(T::whale_reflection_builder());
    return type;
}

template<typename E>
[[nodiscard]] const TypeInfo* register_reflected_enum(std::string_view name, std::vector<EnumEntry> entries) {
    TypeBuilder builder(std::string(name), sizeof(E), alignof(E), TypeFlags::Enum);
    builder.enumerators(std::move(entries));
    return register_type_or_log(std::move(builder));
}

} // namespace whale::reflection

#define WHALE_DETAIL_CONCAT_INNER(left, right) left##right
#define WHALE_DETAIL_CONCAT(left, right) WHALE_DETAIL_CONCAT_INNER(left, right)

// Declares the metadata builder inside a struct or class. Put it in a public
// section. The field list may also contain WHALE_TYPE_FLAGS and WHALE_BASE.
#define WHALE_REFLECT(Type, ...)                                                                               \
    static ::whale::reflection::TypeBuilder whale_reflection_builder() {                                         \
        ::whale::reflection::TypeBuilder builder(#Type, sizeof(Type), alignof(Type),                           \
                                               ::whale::reflection::TypeFlags::Struct);                        \
        __VA_ARGS__;                                                                                         \
        return builder;                                                                                      \
    }                                                                                                        \
    static const ::whale::reflection::TypeInfo* whale_reflection_type() {                                        \
        return ::whale::reflection::register_reflected<Type>();                                                \
    }

// Adds one field. Optional arguments are a FieldFlags value, a FieldFlags value
// followed by (min, max), or a complete FieldOptions object.
#define WHALE_FIELD(Type, member, ...)                                                                         \
    builder.field<Type>(#member, &Type::member, ::whale::reflection::field_options(__VA_ARGS__))

// Adds a field with an explicit FieldKind, for Entity/Asset/custom handles whose
// C++ type does not carry a trait.
#define WHALE_FIELD_AS(Type, member, field_kind_value, ...)                                                    \
    builder.field<Type>(#member, &Type::member,                                                              \
                        ::whale::reflection::field_options_with_kind(                                          \
                            (field_kind_value), ::whale::reflection::field_options(__VA_ARGS__)))

// Adds a field with an explicit source type name, useful for custom structs and
// enums shown in editors or bindgen manifests.
#define WHALE_FIELD_TYPE(Type, member, type_name_value, ...)                                                   \
    builder.field<Type>(#member, &Type::member,                                                              \
                        ::whale::reflection::field_options_with_type(                                          \
                            #type_name_value, ::whale::reflection::field_options(__VA_ARGS__)))

// Adds a field at a literal byte offset for non-default-constructible owners.
#define WHALE_FIELD_OFFSET(Type, member, offset_value, ...)                                                    \
    builder.field_at<decltype(Type::member)>(#member, (offset_value),                                        \
                                             ::whale::reflection::field_options(__VA_ARGS__))

#define WHALE_TYPE_FLAGS(...) builder.flags(__VA_ARGS__)
#define WHALE_BASE(BaseType) builder.base(#BaseType)

// Namespace-scope registrar. Anonymous namespace gives each translation unit an
// independent static object; register_reflected() makes duplicate registration
// idempotent. The Type may be qualified; only the line number is pasted.
#define WHALE_REGISTER_TYPE(Type)                                                                              \
    namespace {                                                                                              \
    [[maybe_unused]] const bool WHALE_DETAIL_CONCAT(whale_reflection_registered_, __LINE__) =                    \
        (::whale::reflection::register_reflected<Type>() != nullptr);                                          \
    }

#define WHALE_ENUM_VALUE(Type, Value)                                                                          \
    ::whale::reflection::EnumEntry {                                                                           \
        #Value, static_cast<::whale::i64>(Type::Value)                                                         \
    }

// Namespace-scope enum registration:
//   WHALE_ENUM(Color, WHALE_ENUM_VALUE(Color, Red), WHALE_ENUM_VALUE(Color, Blue))
// Values are stored as i64 so signed and unsigned underlying types share one
// representation.
#define WHALE_ENUM(Type, ...)                                                                                  \
    [[maybe_unused]] static const ::whale::reflection::TypeInfo* WHALE_DETAIL_CONCAT(whale_enum_info_,             \
                                                                                 __LINE__)() {               \
        static const ::whale::reflection::TypeInfo* info =                                                     \
            ::whale::reflection::register_reflected_enum<Type>(#Type, {__VA_ARGS__});                          \
        return info;                                                                                         \
    }                                                                                                        \
    [[maybe_unused]] static const bool WHALE_DETAIL_CONCAT(whale_enum_registered_, __LINE__) =                   \
        (WHALE_DETAIL_CONCAT(whale_enum_info_, __LINE__)() != nullptr)
