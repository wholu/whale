#include "whale/core/Log.h"
#include "whale/reflection/Reflection.h"

#include <algorithm>
#include <bit>
#include <format>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace whale::reflection {
namespace {

constexpr u64 kFnvOffsetBasis = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

[[nodiscard]] constexpr u64 mix_byte(u64 hash, u8 value) noexcept {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

[[nodiscard]] u64 mix_u64(u64 hash, u64 value) noexcept {
    for (u32 index = 0; index < 8; ++index) {
        hash = mix_byte(hash, static_cast<u8>((value >> (index * 8u)) & 0xFFu));
    }
    return hash;
}

[[nodiscard]] u64 mix_string(u64 hash, std::string_view value) noexcept {
    hash = mix_u64(hash, value.size());
    for (const char character : value) {
        hash = mix_byte(hash, static_cast<u8>(character));
    }
    return hash;
}

[[nodiscard]] bool is_valid_field_kind(FieldKind kind) noexcept {
    return kind != FieldKind::Auto && static_cast<u8>(kind) <= static_cast<u8>(FieldKind::Custom);
}

// Fixed-width kinds must agree with their C++ representation. Custom and enum
// fields carry their own size, which enum validation constrains separately.
[[nodiscard]] u32 fixed_size_for_kind(FieldKind kind) noexcept {
    switch (kind) {
    case FieldKind::Bool:
        return sizeof(bool);
    case FieldKind::Int8:
    case FieldKind::UInt8:
        return 1;
    case FieldKind::Int16:
    case FieldKind::UInt16:
        return 2;
    case FieldKind::Int32:
    case FieldKind::UInt32:
        return 4;
    case FieldKind::Int64:
    case FieldKind::UInt64:
        return 8;
    case FieldKind::Float:
        return 4;
    case FieldKind::Double:
        return 8;
    case FieldKind::Vec2:
        return 8;
    case FieldKind::Vec3:
        return 12;
    case FieldKind::Vec4:
        return 16;
    case FieldKind::Quat:
        return 16;
    case FieldKind::Mat4:
        return 64;
    case FieldKind::String:
        return sizeof(std::string);
    case FieldKind::Entity:
        return 4;
    case FieldKind::Asset:
        return 8;
    default:
        return 0;
    }
}

[[nodiscard]] bool validate_type(TypeInfo& type, RegistrationError& error, std::string& message) {
    const auto fail = [&](RegistrationError code, std::string text) {
        error = code;
        message = std::move(text);
        return false;
    };

    if (type.name.empty()) {
        return fail(RegistrationError::InvalidName, "type name must not be empty");
    }

    type.id = type.id == kInvalidTypeId ? hash_type_name(type.name) : type.id;
    if (type.id == kInvalidTypeId) {
        return fail(RegistrationError::InvalidName, "type id resolved to the invalid value");
    }

    if (type.size == 0) {
        return fail(RegistrationError::InvalidSize, std::format("type '{}' has zero size", type.name));
    }

    if (!std::has_single_bit(type.alignment)) {
        return fail(RegistrationError::InvalidAlignment,
                    std::format("type '{}' alignment {} is not a power of two", type.name, type.alignment));
    }

    if (type.size % type.alignment != 0) {
        return fail(RegistrationError::InvalidAlignment,
                    std::format("type '{}' size {} is not a multiple of alignment {}", type.name, type.size,
                                type.alignment));
    }

    const u32 category_count = static_cast<u32>(has_flag(type.flags, TypeFlags::Struct)) +
                               static_cast<u32>(has_flag(type.flags, TypeFlags::Class)) +
                               static_cast<u32>(has_flag(type.flags, TypeFlags::Enum));
    if (category_count == 0) {
        return fail(RegistrationError::InvalidFlags,
                    std::format("type '{}' must be a struct, class, or enum", type.name));
    }
    if (category_count > 1) {
        return fail(RegistrationError::InvalidFlags,
                    std::format("type '{}' has conflicting struct/class/enum flags", type.name));
    }

    if (type.base_id == type.id) {
        return fail(RegistrationError::InvalidFlags,
                    std::format("type '{}' cannot be its own base", type.name));
    }

    if (type.is_enum()) {
        if (type.size != 1 && type.size != 2 && type.size != 4 && type.size != 8) {
            return fail(RegistrationError::InvalidEnum,
                        std::format("enum '{}' has unsupported size {}", type.name, type.size));
        }
        if (!type.fields.empty()) {
            return fail(RegistrationError::InvalidEnum,
                        std::format("enum '{}' must not declare fields", type.name));
        }

        std::unordered_set<std::string> entry_names;
        for (const EnumEntry& entry : type.enumerators) {
            if (entry.name.empty()) {
                return fail(RegistrationError::InvalidEnum,
                            std::format("enum '{}' has an unnamed entry", type.name));
            }
            if (!entry_names.insert(entry.name).second) {
                return fail(RegistrationError::InvalidEnum,
                            std::format("enum '{}' has duplicate entry '{}'", type.name, entry.name));
            }
        }
    } else {
        if (!type.enumerators.empty()) {
            return fail(RegistrationError::InvalidEnum,
                        std::format("non-enum type '{}' declares enumerators", type.name));
        }

        std::unordered_set<std::string> field_names;
        for (const FieldInfo& field : type.fields) {
            if (field.name.empty()) {
                return fail(RegistrationError::InvalidField,
                            std::format("type '{}' has an unnamed field", type.name));
            }
            if (!field_names.insert(field.name).second) {
                return fail(RegistrationError::DuplicateField,
                            std::format("type '{}' has duplicate field '{}'", type.name, field.name));
            }
            if (field.size == 0) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' has zero size", type.name, field.name));
            }
            if (field.element_count == 0) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' has zero elements", type.name, field.name));
            }
            if (!std::has_single_bit(field.alignment)) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' alignment {} is not a power of two", type.name,
                                        field.name, field.alignment));
            }
            if (!is_valid_field_kind(field.kind)) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' has an invalid kind", type.name, field.name));
            }
            const u32 fixed_size = fixed_size_for_kind(field.kind);
            if (fixed_size != 0 && field.size != fixed_size) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' kind {} requires size {}, got {}", type.name,
                                        field.name, field_kind_name(field.kind), fixed_size, field.size));
            }
            if (field.kind == FieldKind::Enum && field.size != 1 && field.size != 2 && field.size != 4 &&
                field.size != 8) {
                return fail(RegistrationError::InvalidField,
                            std::format("enum field '{}::{}' has unsupported size {}", type.name, field.name,
                                        field.size));
            }
            if (has_flag(field.flags, FieldFlags::Range) && field.range_min > field.range_max) {
                return fail(RegistrationError::InvalidRange,
                            std::format("field '{}::{}' has an inverted range [{}, {}]", type.name,
                                        field.name, field.range_min, field.range_max));
            }

            const u64 total_size = static_cast<u64>(field.size) * static_cast<u64>(field.element_count);
            const u64 offset = static_cast<u64>(field.offset);
            if (offset > type.size || total_size > static_cast<u64>(type.size) - offset) {
                return fail(RegistrationError::InvalidField,
                            std::format("field '{}::{}' spans [{}, {}) outside type size {}", type.name,
                                        field.name, offset, offset + total_size, type.size));
            }
        }
    }

    error = RegistrationError::None;
    return true;
}

} // namespace

TypeId hash_type_name(std::string_view name) noexcept {
    u64 hash = kFnvOffsetBasis;
    for (const char character : name) {
        hash = mix_byte(hash, static_cast<u8>(character));
    }
    return hash == kInvalidTypeId ? 1 : hash;
}

u64 compute_schema_hash(const TypeInfo& type) noexcept {
    u64 hash = kFnvOffsetBasis;
    hash = mix_string(hash, type.name);
    hash = mix_u64(hash, type.size);
    hash = mix_u64(hash, type.alignment);
    hash = mix_u64(hash, static_cast<u32>(type.flags));
    hash = mix_u64(hash, type.base_id);
    hash = mix_string(hash, type.base_name);

    hash = mix_u64(hash, type.fields.size());
    for (const FieldInfo& field : type.fields) {
        hash = mix_string(hash, field.name);
        hash = mix_string(hash, field.type_name);
        hash = mix_u64(hash, field.offset);
        hash = mix_u64(hash, field.size);
        hash = mix_u64(hash, field.alignment);
        hash = mix_u64(hash, field.element_count);
        hash = mix_u64(hash, static_cast<u8>(field.kind));
        hash = mix_u64(hash, static_cast<u32>(field.flags));
        hash = mix_u64(hash, std::bit_cast<u64>(field.range_min));
        hash = mix_u64(hash, std::bit_cast<u64>(field.range_max));
    }

    hash = mix_u64(hash, type.enumerators.size());
    for (const EnumEntry& entry : type.enumerators) {
        hash = mix_string(hash, entry.name);
        hash = mix_u64(hash, static_cast<u64>(entry.value));
    }

    return hash;
}

const char* field_kind_name(FieldKind kind) noexcept {
    switch (kind) {
    case FieldKind::Auto:
        return "auto";
    case FieldKind::Bool:
        return "bool";
    case FieldKind::Int8:
        return "int8";
    case FieldKind::Int16:
        return "int16";
    case FieldKind::Int32:
        return "int32";
    case FieldKind::Int64:
        return "int64";
    case FieldKind::UInt8:
        return "uint8";
    case FieldKind::UInt16:
        return "uint16";
    case FieldKind::UInt32:
        return "uint32";
    case FieldKind::UInt64:
        return "uint64";
    case FieldKind::Float:
        return "float";
    case FieldKind::Double:
        return "double";
    case FieldKind::Vec2:
        return "vec2";
    case FieldKind::Vec3:
        return "vec3";
    case FieldKind::Vec4:
        return "vec4";
    case FieldKind::Quat:
        return "quat";
    case FieldKind::Mat4:
        return "mat4";
    case FieldKind::String:
        return "string";
    case FieldKind::Entity:
        return "entity";
    case FieldKind::Asset:
        return "asset";
    case FieldKind::Enum:
        return "enum";
    case FieldKind::Custom:
        return "custom";
    }
    return "unknown";
}

const char* registration_error_name(RegistrationError error) noexcept {
    switch (error) {
    case RegistrationError::None:
        return "none";
    case RegistrationError::InvalidName:
        return "invalid-name";
    case RegistrationError::InvalidSize:
        return "invalid-size";
    case RegistrationError::InvalidAlignment:
        return "invalid-alignment";
    case RegistrationError::InvalidFlags:
        return "invalid-flags";
    case RegistrationError::InvalidField:
        return "invalid-field";
    case RegistrationError::DuplicateField:
        return "duplicate-field";
    case RegistrationError::DuplicateType:
        return "duplicate-type";
    case RegistrationError::TypeIdCollision:
        return "type-id-collision";
    case RegistrationError::InvalidEnum:
        return "invalid-enum";
    case RegistrationError::InvalidRange:
        return "invalid-range";
    }
    return "unknown";
}

RegistrationResult Registry::register_type(TypeInfo type) {
    RegistrationError error = RegistrationError::None;
    std::string message;
    if (!validate_type(type, error, message)) {
        return RegistrationResult{error, nullptr, std::move(message)};
    }

    type.schema_hash = compute_schema_hash(type);

    std::unique_lock lock(mutex_);

    if (const auto name_it = by_name_.find(type.name); name_it != by_name_.end()) {
        const TypeInfo& existing = *name_it->second;
        if (existing.id == type.id && existing.schema_hash == type.schema_hash) {
            // Same type registered again from another translation unit.
            return RegistrationResult{RegistrationError::None, &existing, {}};
        }
        return RegistrationResult{
            RegistrationError::DuplicateType,
            nullptr,
            std::format("type '{}' is already registered with a different layout or id", type.name),
        };
    }

    if (const auto id_it = by_id_.find(type.id); id_it != by_id_.end()) {
        return RegistrationResult{
            RegistrationError::TypeIdCollision,
            nullptr,
            std::format("type id {} for '{}' collides with '{}'", type.id, type.name, id_it->second->name),
        };
    }

    auto owned = std::make_unique<TypeInfo>(std::move(type));
    const TypeInfo* pointer = owned.get();
    types_.push_back(std::move(owned));
    by_name_.emplace(pointer->name, pointer);
    by_id_.emplace(pointer->id, pointer);
    return RegistrationResult{RegistrationError::None, pointer, {}};
}

// (Ness rename-safe bindings);
// the coupled rules below are, no code copied.
RegistrationResult Registry::register_type_rebind(TypeInfo type, const TypeInfo* previous) {
    RegistrationError error = RegistrationError::None;
    std::string message;
    if (!validate_type(type, error, message)) {
        return RegistrationResult{error, nullptr, std::move(message)};
    }
    type.schema_hash = compute_schema_hash(type);

    std::unique_lock lock(mutex_);

    // (b) Native/builtin descriptors are immutable on this path: never rename
    // or duplicate one, so its by_name_/by_id_ bindings are never dropped.
    // Whale's primitives live in FieldKind rather than this registry;
    // TypeFlags::Native marks descriptors the rule guards.
    if (has_flag(type.flags, TypeFlags::Native)) {
        if (const auto it = by_name_.find(type.name);
            it != by_name_.end() && it->second->id == type.id &&
            it->second->schema_hash == type.schema_hash) {
            return RegistrationResult{RegistrationError::None, it->second, {}};
        }
        return RegistrationResult{
            RegistrationError::InvalidFlags,
            nullptr,
            std::format("native type '{}' cannot be rebound", type.name),
        };
    }

    // (a) Exact same struct/enum already bound under the requested name/id:
    // no-op. Do not rebind and do not duplicate.
    if (const auto it = by_name_.find(type.name); it != by_name_.end()) {
        const TypeInfo& existing = *it->second;
        if (existing.id == type.id && existing.schema_hash == type.schema_hash) {
            return RegistrationResult{RegistrationError::None, &existing, {}};
        }
    }
    if (const auto it = by_id_.find(type.id); it != by_id_.end()) {
        const TypeInfo& existing = *it->second;
        if (existing.name == type.name && existing.schema_hash == type.schema_hash) {
            return RegistrationResult{RegistrationError::None, &existing, {}};
        }
    }

    // (b) Refuse before mutating state if a native owner would have to be
    // renamed or duplicated. A blocked rebind leaves all bindings untouched.
    if (previous != nullptr && has_flag(previous->flags, TypeFlags::Native)) {
        return RegistrationResult{
            RegistrationError::InvalidFlags,
            nullptr,
            std::format("native type '{}' cannot be renamed", previous->name),
        };
    }
    if (const auto it = by_name_.find(type.name);
        it != by_name_.end() && it->second != previous && has_flag(it->second->flags, TypeFlags::Native)) {
        return RegistrationResult{
            RegistrationError::DuplicateType,
            nullptr,
            std::format("type '{}' is bound to native type '{}'", type.name, it->second->name),
        };
    }
    if (const auto it = by_id_.find(type.id);
        it != by_id_.end() && it->second != previous && has_flag(it->second->flags, TypeFlags::Native)) {
        return RegistrationResult{
            RegistrationError::TypeIdCollision,
            nullptr,
            std::format("type id {} for '{}' is bound to native type '{}'", type.id, type.name,
                        it->second->name),
        };
    }

    // Drops a type's coupled name+id lookup entries only. types_ ownership is
    // untouched, so previously returned const TypeInfo* stay valid.
    const auto drop_bindings = [this](const TypeInfo* owner) {
        if (owner == nullptr || has_flag(owner->flags, TypeFlags::Native)) {
            return;
        }
        if (const auto it = by_name_.find(owner->name); it != by_name_.end() && it->second == owner) {
            by_name_.erase(it);
        }
        if (const auto it = by_id_.find(owner->id); it != by_id_.end() && it->second == owner) {
            by_id_.erase(it);
        }
    };

    // (c) Retirement rename: a different live type may still own the requested
    // name or id. Retire that owner's stale name+id bindings first.
    if (const auto it = by_name_.find(type.name); it != by_name_.end() && it->second != previous) {
        drop_bindings(it->second);
    }
    if (const auto it = by_id_.find(type.id); it != by_id_.end() && it->second != previous) {
        drop_bindings(it->second);
    }

    // (d) Normal rename: the incoming type may still hold its old name/id
    // binding. Drop its own stale entries too (no-op when unbound).
    drop_bindings(previous);

    // Dependency declarations are out of scope: this registry stores no
    // dependency edges, so none are removed here.
    auto owned = std::make_unique<TypeInfo>(std::move(type));
    const TypeInfo* pointer = owned.get();
    types_.push_back(std::move(owned));
    by_name_.emplace(pointer->name, pointer);
    by_id_.emplace(pointer->id, pointer);
    return RegistrationResult{RegistrationError::None, pointer, {}};
}

const TypeInfo* Registry::find_type(std::string_view name) const {
    std::shared_lock lock(mutex_);
    const auto iterator = by_name_.find(std::string(name));
    return iterator == by_name_.end() ? nullptr : iterator->second;
}

const TypeInfo* Registry::find_type(TypeId id) const {
    std::shared_lock lock(mutex_);
    const auto iterator = by_id_.find(id);
    return iterator == by_id_.end() ? nullptr : iterator->second;
}

std::vector<const TypeInfo*> Registry::types() const {
    std::shared_lock lock(mutex_);
    std::vector<const TypeInfo*> result;
    result.reserve(types_.size());
    for (const std::unique_ptr<TypeInfo>& type : types_) {
        result.push_back(type.get());
    }
    std::sort(result.begin(), result.end(), [](const TypeInfo* left, const TypeInfo* right) {
        if (left->name != right->name) {
            return left->name < right->name;
        }
        return left->id < right->id;
    });
    return result;
}

usize Registry::type_count() const {
    std::shared_lock lock(mutex_);
    return types_.size();
}

Registry& registry() {
    static Registry instance;
    return instance;
}

} // namespace whale::reflection
