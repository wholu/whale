#pragma once

#include "whale/core/Config.h"

#include <cstddef>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::reflection {

// Stable, process-independent type identifier. It is the 64-bit FNV-1a hash of
// the fully qualified type name, so the same name produces the same number on
// every run and platform. It is never written where a process-local id is
// expected (see ComponentTypeId).
using TypeId = u64;

inline constexpr TypeId kInvalidTypeId = 0;

enum class TypeFlags : u32 {
    None = 0,
    Struct = 1u << 0,
    Class = 1u << 1,
    Enum = 1u << 2,
    Component = 1u << 3,
    Serializable = 1u << 4,
    EditorOnly = 1u << 5,
    Abstract = 1u << 6,
    // Native/reflection builtin descriptor. The opt-in rebind path never
    // renames or duplicates a type carrying this flag, so its lookups survive.
    // Whale's field-level builtins are FieldKind values, not registry entries.
    Native = 1u << 7,
};

[[nodiscard]] constexpr TypeFlags operator|(TypeFlags left, TypeFlags right) noexcept {
    return static_cast<TypeFlags>(static_cast<u32>(left) | static_cast<u32>(right));
}

[[nodiscard]] constexpr TypeFlags operator&(TypeFlags left, TypeFlags right) noexcept {
    return static_cast<TypeFlags>(static_cast<u32>(left) & static_cast<u32>(right));
}

constexpr TypeFlags& operator|=(TypeFlags& left, TypeFlags right) noexcept {
    left = left | right;
    return left;
}

[[nodiscard]] constexpr bool has_flag(TypeFlags value, TypeFlags flag) noexcept {
    return (static_cast<u32>(value) & static_cast<u32>(flag)) == static_cast<u32>(flag);
}

// Struct, Class, and Enum are mutually exclusive categories. A builder defaults
// to Struct; setting a category through TypeBuilder::flags() replaces it.
inline constexpr TypeFlags kTypeCategoryMask = TypeFlags::Struct | TypeFlags::Class | TypeFlags::Enum;

enum class FieldFlags : u32 {
    None = 0,
    Serialize = 1u << 0,
    Editor = 1u << 1,
    ReadOnly = 1u << 2,
    Range = 1u << 3,
    Transient = 1u << 4,
};

[[nodiscard]] constexpr FieldFlags operator|(FieldFlags left, FieldFlags right) noexcept {
    return static_cast<FieldFlags>(static_cast<u32>(left) | static_cast<u32>(right));
}

[[nodiscard]] constexpr FieldFlags operator&(FieldFlags left, FieldFlags right) noexcept {
    return static_cast<FieldFlags>(static_cast<u32>(left) & static_cast<u32>(right));
}

constexpr FieldFlags& operator|=(FieldFlags& left, FieldFlags right) noexcept {
    left = left | right;
    return left;
}

[[nodiscard]] constexpr bool has_flag(FieldFlags value, FieldFlags flag) noexcept {
    return (static_cast<u32>(value) & static_cast<u32>(flag)) == static_cast<u32>(flag);
}

// The storage kind of a field. `Auto` is only valid on FieldOptions; it asks the
// builder to deduce the kind from the C++ member type.
enum class FieldKind : u8 {
    Auto = 0,
    Bool,
    Int8,
    Int16,
    Int32,
    Int64,
    UInt8,
    UInt16,
    UInt32,
    UInt64,
    Float,
    Double,
    Vec2,
    Vec3,
    Vec4,
    Quat,
    Mat4,
    String,
    Entity,
    Asset,
    Enum,
    Custom,
};

struct FieldInfo {
    std::string name;
    // Optional source type name for custom/enum/entity/asset fields.
    std::string type_name;
    u32 offset = 0;
    u32 size = 0;
    u32 alignment = 1;
    u32 element_count = 1;
    FieldKind kind = FieldKind::Custom;
    FieldFlags flags = FieldFlags::None;
    f64 range_min = 0.0;
    f64 range_max = 0.0;

    [[nodiscard]] bool has_flag(FieldFlags flag) const noexcept { return reflection::has_flag(flags, flag); }

    [[nodiscard]] usize byte_size() const noexcept {
        return static_cast<usize>(size) * static_cast<usize>(element_count);
    }

    [[nodiscard]] void* address(void* object) const noexcept {
        if (object == nullptr) {
            return nullptr;
        }
        return static_cast<std::byte*>(object) + offset;
    }

    [[nodiscard]] const void* address(const void* object) const noexcept {
        if (object == nullptr) {
            return nullptr;
        }
        return static_cast<const std::byte*>(object) + offset;
    }
};

struct EnumEntry {
    std::string name;
    i64 value = 0;
};

// Reflection metadata. Functions, events, attributes, and editor metadata are
// deliberately left to M17.2; this milestone owns layout and lookup only.
struct TypeInfo {
    TypeId id = kInvalidTypeId;
    std::string name;
    u32 size = 0;
    u32 alignment = 1;
    TypeFlags flags = TypeFlags::None;
    TypeId base_id = kInvalidTypeId;
    std::string base_name;
    std::vector<FieldInfo> fields;
    std::vector<EnumEntry> enumerators;
    u64 schema_hash = 0;

    [[nodiscard]] bool is_enum() const noexcept { return reflection::has_flag(flags, TypeFlags::Enum); }

    [[nodiscard]] bool is_struct() const noexcept {
        return reflection::has_flag(flags, TypeFlags::Struct) ||
               reflection::has_flag(flags, TypeFlags::Class) ||
               reflection::has_flag(flags, TypeFlags::Component);
    }

    [[nodiscard]] bool has_flag(TypeFlags flag) const noexcept { return reflection::has_flag(flags, flag); }

    [[nodiscard]] const FieldInfo* find_field(std::string_view field_name) const noexcept {
        for (const FieldInfo& field : fields) {
            if (field.name == field_name) {
                return &field;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const EnumEntry* find_enumerator(std::string_view entry_name) const noexcept {
        for (const EnumEntry& entry : enumerators) {
            if (entry.name == entry_name) {
                return &entry;
            }
        }
        return nullptr;
    }
};

enum class RegistrationError : u8 {
    None = 0,
    InvalidName,
    InvalidSize,
    InvalidAlignment,
    InvalidFlags,
    InvalidField,
    DuplicateField,
    DuplicateType,
    TypeIdCollision,
    InvalidEnum,
    InvalidRange,
};

struct RegistrationResult {
    RegistrationError error = RegistrationError::None;
    const TypeInfo* type = nullptr;
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return error == RegistrationError::None; }
    explicit operator bool() const noexcept { return ok(); }
};

// FNV-1a over the exact UTF-8 bytes. Zero is reserved for "invalid", so a hash
// that lands on zero is remapped to one.
[[nodiscard]] TypeId hash_type_name(std::string_view name) noexcept;

// Deterministic hash over name, layout, base type, fields in declaration order,
// and enum entries. Bindgen uses this as the per-type schema identity.
[[nodiscard]] u64 compute_schema_hash(const TypeInfo& type) noexcept;

[[nodiscard]] const char* field_kind_name(FieldKind kind) noexcept;
[[nodiscard]] const char* registration_error_name(RegistrationError error) noexcept;

// Thread-safe process-wide registry. Metadata is owned by the registry and
// never removed, so pointers returned by find_type() stay valid for the life of
// the process. Registration is idempotent for an identical name and schema,
// which makes one registrar per translation unit safe.
class Registry {
public:
    Registry() = default;
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;
    Registry(Registry&&) = delete;
    Registry& operator=(Registry&&) = delete;

    [[nodiscard]] RegistrationResult register_type(TypeInfo type);

    // Opt-in, default-off rename-safe path.

    // `previous` must be a pointer
    // previously returned by this registry (or nullptr when the incoming type
    // has no live stale binding). Ordinary register_type() is unchanged.
    [[nodiscard]] RegistrationResult register_type_rebind(TypeInfo type, const TypeInfo* previous = nullptr);

    [[nodiscard]] const TypeInfo* find_type(std::string_view name) const;
    [[nodiscard]] const TypeInfo* find_type(TypeId id) const;

    // Sorted by name, then id. Allocation happens on each call; the returned
    // pointers remain valid after the lock is released.
    [[nodiscard]] std::vector<const TypeInfo*> types() const;
    [[nodiscard]] usize type_count() const;

private:
    mutable std::shared_mutex mutex_;
    std::vector<std::unique_ptr<TypeInfo>> types_;
    std::unordered_map<std::string, const TypeInfo*> by_name_;
    std::unordered_map<TypeId, const TypeInfo*> by_id_;
};

[[nodiscard]] Registry& registry();

} // namespace whale::reflection
