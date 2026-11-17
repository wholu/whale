#include "whale/reflection/FieldAccess.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace whale::reflection {

bool is_integer_kind(FieldKind kind) noexcept {
    switch (kind) {
    case FieldKind::Int8:
    case FieldKind::Int16:
    case FieldKind::Int32:
    case FieldKind::Int64:
    case FieldKind::UInt8:
    case FieldKind::UInt16:
    case FieldKind::UInt32:
    case FieldKind::UInt64:
        return true;
    default:
        return false;
    }
}

bool is_signed_integer_kind(FieldKind kind) noexcept {
    return kind == FieldKind::Int8 || kind == FieldKind::Int16 || kind == FieldKind::Int32 ||
           kind == FieldKind::Int64;
}

bool is_float_kind(FieldKind kind) noexcept {
    return kind == FieldKind::Float || kind == FieldKind::Double;
}

namespace {

// Every accessor reads or writes `field.size` bytes through a type chosen from
// `field.kind`. A descriptor whose declared size disagrees with the kind (a
// hand-written serializer table, a mismatched bindgen mirror, or a layout that
// drifted from its registration) would make the accessor read or write outside
// the member, so the size is part of the contract, not just metadata.
[[nodiscard]] bool kind_size_matches(const FieldInfo& field) noexcept {
    switch (field.kind) {
    case FieldKind::Int8:
    case FieldKind::UInt8:
        return field.size == sizeof(i8);
    case FieldKind::Int16:
    case FieldKind::UInt16:
        return field.size == sizeof(i16);
    case FieldKind::Int32:
    case FieldKind::UInt32:
        return field.size == sizeof(i32);
    case FieldKind::Int64:
    case FieldKind::UInt64:
        return field.size == sizeof(i64);
    case FieldKind::Float:
        return field.size == sizeof(f32);
    case FieldKind::Double:
        return field.size == sizeof(f64);
    case FieldKind::Enum:
        return field.size == 1 || field.size == 2 || field.size == 4 || field.size == 8;
    case FieldKind::Entity:
        return field.size == sizeof(u32);
    case FieldKind::Asset:
        return field.size == sizeof(u64);
    default:
        return false;
    }
}

// A reflection setter never narrows silently: 300 into a u8 used to store 44,
// and a property panel or an automation binding then reported a value nobody
// asked for. Out-of-range input leaves the member untouched and returns false so
// the caller can surface the error. Enum payloads follow each writer's existing
// signedness (set_int() writes them signed, set_uint64() unsigned), so only
// truncation is rejected, not the accepted range.
template <typename Target>
[[nodiscard]] constexpr bool fits_signed(i64 value) noexcept {
    return value >= static_cast<i64>(std::numeric_limits<Target>::min()) &&
           value <= static_cast<i64>(std::numeric_limits<Target>::max());
}

template <typename Target>
[[nodiscard]] constexpr bool fits_unsigned(i64 value) noexcept {
    return value >= 0 &&
           static_cast<u64>(value) <= static_cast<u64>(std::numeric_limits<Target>::max());
}

template <typename Target>
[[nodiscard]] bool store_from_signed(void* address, i64 value) noexcept {
    if constexpr (std::is_signed_v<Target>) {
        if (!fits_signed<Target>(value)) {
            return false;
        }
    } else {
        if (!fits_unsigned<Target>(value)) {
            return false;
        }
    }
    const Target converted = static_cast<Target>(value);
    std::memcpy(address, &converted, sizeof(converted));
    return true;
}

template <typename Target>
[[nodiscard]] bool store_from_unsigned(void* address, u64 value) noexcept {
    if (value > static_cast<u64>(std::numeric_limits<Target>::max())) {
        return false;
    }
    const Target converted = static_cast<Target>(value);
    std::memcpy(address, &converted, sizeof(converted));
    return true;
}

} // namespace

bool get_bool(const void* object, const FieldInfo& field, bool& out) noexcept {
    if (field.kind != FieldKind::Bool || field.size != sizeof(bool)) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    std::memcpy(&out, address, sizeof(bool));
    return true;
}

bool set_bool(void* object, const FieldInfo& field, bool value) noexcept {
    if (field.kind != FieldKind::Bool || field.size != sizeof(bool)) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    std::memcpy(address, &value, sizeof(bool));
    return true;
}

bool get_int(const void* object, const FieldInfo& field, i64& out) noexcept {
    if (!kind_size_matches(field)) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    switch (field.kind) {
    case FieldKind::Int8: {
        i8 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::Int16: {
        i16 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::Int32: {
        i32 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::Int64: {
        i64 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::UInt8: {
        u8 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<i64>(value);
        return true;
    }
    case FieldKind::UInt16: {
        u16 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<i64>(value);
        return true;
    }
    case FieldKind::UInt32: {
        u32 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<i64>(value);
        return true;
    }
    case FieldKind::UInt64: {
        u64 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<i64>(value);
        return true;
    }
    case FieldKind::Enum: {
        switch (field.size) {
        case 1: {
            i8 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 2: {
            i16 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 4: {
            i32 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 8: {
            i64 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        default:
            return false;
        }
    }
    default:
        return false;
    }
}

bool set_int(void* object, const FieldInfo& field, i64 value) noexcept {
    if (!kind_size_matches(field)) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    switch (field.kind) {
    case FieldKind::Int8:
        return store_from_signed<i8>(address, value);
    case FieldKind::Int16:
        return store_from_signed<i16>(address, value);
    case FieldKind::Int32:
        return store_from_signed<i32>(address, value);
    case FieldKind::Int64:
        return store_from_signed<i64>(address, value);
    case FieldKind::UInt8:
        return store_from_signed<u8>(address, value);
    case FieldKind::UInt16:
        return store_from_signed<u16>(address, value);
    case FieldKind::UInt32:
        return store_from_signed<u32>(address, value);
    case FieldKind::UInt64:
        return store_from_signed<u64>(address, value);
    case FieldKind::Enum:
        switch (field.size) {
        case 1:
            return store_from_signed<i8>(address, value);
        case 2:
            return store_from_signed<i16>(address, value);
        case 4:
            return store_from_signed<i32>(address, value);
        case 8:
            return store_from_signed<i64>(address, value);
        default:
            return false;
        }
    default:
        return false;
    }
}

bool get_uint64(const void* object, const FieldInfo& field, u64& out) noexcept {
    if (!kind_size_matches(field)) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    switch (field.kind) {
    case FieldKind::Int8: {
        i8 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<u64>(value);
        return true;
    }
    case FieldKind::Int16: {
        i16 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<u64>(value);
        return true;
    }
    case FieldKind::Int32: {
        i32 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<u64>(value);
        return true;
    }
    case FieldKind::Int64: {
        i64 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = static_cast<u64>(value);
        return true;
    }
    case FieldKind::UInt8: {
        u8 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::UInt16: {
        u16 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::UInt32: {
        u32 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::UInt64: {
        u64 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::Enum: {
        switch (field.size) {
        case 1: {
            u8 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 2: {
            u16 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 4: {
            u32 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        case 8: {
            u64 value = 0;
            std::memcpy(&value, address, sizeof(value));
            out = value;
            return true;
        }
        default:
            return false;
        }
    }
    case FieldKind::Entity: {
        if (field.size != sizeof(u32)) {
            return false;
        }
        u32 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    case FieldKind::Asset: {
        if (field.size != sizeof(u64)) {
            return false;
        }
        u64 value = 0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    default:
        return false;
    }
}

bool set_uint64(void* object, const FieldInfo& field, u64 value) noexcept {
    if (!kind_size_matches(field)) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    switch (field.kind) {
    case FieldKind::Int8:
        return store_from_unsigned<i8>(address, value);
    case FieldKind::Int16:
        return store_from_unsigned<i16>(address, value);
    case FieldKind::Int32:
        return store_from_unsigned<i32>(address, value);
    case FieldKind::Int64:
        return store_from_unsigned<i64>(address, value);
    case FieldKind::UInt8:
        return store_from_unsigned<u8>(address, value);
    case FieldKind::UInt16:
        return store_from_unsigned<u16>(address, value);
    case FieldKind::UInt32:
        return store_from_unsigned<u32>(address, value);
    case FieldKind::UInt64:
        return store_from_unsigned<u64>(address, value);
    case FieldKind::Enum:
        switch (field.size) {
        case 1:
            return store_from_unsigned<u8>(address, value);
        case 2:
            return store_from_unsigned<u16>(address, value);
        case 4:
            return store_from_unsigned<u32>(address, value);
        case 8:
            return store_from_unsigned<u64>(address, value);
        default:
            return false;
        }
    case FieldKind::Entity:
        if (field.size != sizeof(u32)) {
            return false;
        }
        return store_from_unsigned<u32>(address, value);
    case FieldKind::Asset:
        if (field.size != sizeof(u64)) {
            return false;
        }
        return store_from_unsigned<u64>(address, value);
    default:
        return false;
    }
}

bool get_float(const void* object, const FieldInfo& field, f64& out) noexcept {
    if ((field.kind == FieldKind::Float && field.size != sizeof(f32)) ||
        (field.kind == FieldKind::Double && field.size != sizeof(f64))) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    if (field.kind == FieldKind::Float) {
        f32 value = 0.0f;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    if (field.kind == FieldKind::Double) {
        f64 value = 0.0;
        std::memcpy(&value, address, sizeof(value));
        out = value;
        return true;
    }
    return false;
}

bool set_float(void* object, const FieldInfo& field, f64 value) noexcept {
    if ((field.kind == FieldKind::Float && field.size != sizeof(f32)) ||
        (field.kind == FieldKind::Double && field.size != sizeof(f64))) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    if (field.kind == FieldKind::Float) {
        const f32 converted = static_cast<f32>(value);
        // A finite f64 beyond the f32 range saturates to infinity, which is a
        // silent corruption of the authored value: report it instead.
        if (std::isfinite(value) && !std::isfinite(converted)) {
            return false;
        }
        std::memcpy(address, &converted, sizeof(converted));
        return true;
    }
    if (field.kind == FieldKind::Double) {
        const f64 converted = value;
        std::memcpy(address, &converted, sizeof(converted));
        return true;
    }
    return false;
}

namespace {

template<typename T>
bool get_typed(const void* object, const FieldInfo& field, FieldKind kind, T& out) noexcept {
    if (field.kind != kind || field.size != sizeof(T)) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    std::memcpy(&out, address, sizeof(T));
    return true;
}

template<typename T>
bool set_typed(void* object, const FieldInfo& field, FieldKind kind, const T& value) noexcept {
    if (field.kind != kind || field.size != sizeof(T)) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    std::memcpy(address, &value, sizeof(T));
    return true;
}

} // namespace

bool get_vec2(const void* object, const FieldInfo& field, Vec2& out) noexcept {
    return get_typed(object, field, FieldKind::Vec2, out);
}

bool set_vec2(void* object, const FieldInfo& field, const Vec2& value) noexcept {
    return set_typed(object, field, FieldKind::Vec2, value);
}

bool get_vec3(const void* object, const FieldInfo& field, Vec3& out) noexcept {
    return get_typed(object, field, FieldKind::Vec3, out);
}

bool set_vec3(void* object, const FieldInfo& field, const Vec3& value) noexcept {
    return set_typed(object, field, FieldKind::Vec3, value);
}

bool get_vec4(const void* object, const FieldInfo& field, Vec4& out) noexcept {
    return get_typed(object, field, FieldKind::Vec4, out);
}

bool set_vec4(void* object, const FieldInfo& field, const Vec4& value) noexcept {
    return set_typed(object, field, FieldKind::Vec4, value);
}

bool get_quat(const void* object, const FieldInfo& field, Quat& out) noexcept {
    return get_typed(object, field, FieldKind::Quat, out);
}

bool set_quat(void* object, const FieldInfo& field, const Quat& value) noexcept {
    return set_typed(object, field, FieldKind::Quat, value);
}

bool get_mat4(const void* object, const FieldInfo& field, Mat4& out) noexcept {
    return get_typed(object, field, FieldKind::Mat4, out);
}

bool set_mat4(void* object, const FieldInfo& field, const Mat4& value) noexcept {
    return set_typed(object, field, FieldKind::Mat4, value);
}

bool get_string(const void* object, const FieldInfo& field, std::string& out) {
    if (field.kind != FieldKind::String || field.size != sizeof(std::string)) {
        return false;
    }
    const void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    out = *static_cast<const std::string*>(address);
    return true;
}

bool set_string(void* object, const FieldInfo& field, std::string_view value) {
    if (field.kind != FieldKind::String || field.size != sizeof(std::string)) {
        return false;
    }
    void* address = field.address(object);
    if (address == nullptr) {
        return false;
    }
    *static_cast<std::string*>(address) = std::string(value);
    return true;
}

usize visit_fields(const TypeInfo& type, void* object, void* context, FieldVisitor visitor,
                   FieldFlags required) {
    if (visitor == nullptr) {
        return 0;
    }
    usize visited = 0;
    for (const FieldInfo& field : type.fields) {
        if (!has_flag(field.flags, required)) {
            continue;
        }
        ++visited;
        if (!visitor(context, type, field, field.address(object))) {
            break;
        }
    }
    return visited;
}

usize visit_fields(const TypeInfo& type, const void* object, void* context, ConstFieldVisitor visitor,
                   FieldFlags required) {
    if (visitor == nullptr) {
        return 0;
    }
    usize visited = 0;
    for (const FieldInfo& field : type.fields) {
        if (!has_flag(field.flags, required)) {
            continue;
        }
        ++visited;
        if (!visitor(context, type, field, field.address(object))) {
            break;
        }
    }
    return visited;
}

} // namespace whale::reflection
