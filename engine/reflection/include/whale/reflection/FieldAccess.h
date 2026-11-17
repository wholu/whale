#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/reflection/Reflection.h"

#include <string>
#include <string_view>

namespace whale::reflection {

[[nodiscard]] bool is_integer_kind(FieldKind kind) noexcept;
[[nodiscard]] bool is_signed_integer_kind(FieldKind kind) noexcept;
[[nodiscard]] bool is_float_kind(FieldKind kind) noexcept;

// Generic access. Callers are responsible for passing the correct object type;
// the helpers below re-check the field kind and element size before touching
// memory.
[[nodiscard]] inline void* field_address(void* object, const FieldInfo& field) noexcept {
    return field.address(object);
}

[[nodiscard]] inline const void* field_address(const void* object, const FieldInfo& field) noexcept {
    return field.address(object);
}

[[nodiscard]] bool get_bool(const void* object, const FieldInfo& field, bool& out) noexcept;
[[nodiscard]] bool set_bool(void* object, const FieldInfo& field, bool value) noexcept;

// Signed and unsigned integrals are converted through i64. get_int() accepts
// every integer kind; get_uint64() also accepts Entity and Asset handles.
// The setters reject a value that does not fit the member's kind instead of
// truncating it: set_int(-1) on a UInt32 field and set_int(300) on a UInt8 field
// both return false and leave the member untouched, so a property panel or an
// automation binding never reports a value nobody asked for. set_float() likewise
// rejects a finite f64 that would saturate a Float member to infinity.
[[nodiscard]] bool get_int(const void* object, const FieldInfo& field, i64& out) noexcept;
[[nodiscard]] bool set_int(void* object, const FieldInfo& field, i64 value) noexcept;
[[nodiscard]] bool get_uint64(const void* object, const FieldInfo& field, u64& out) noexcept;
[[nodiscard]] bool set_uint64(void* object, const FieldInfo& field, u64 value) noexcept;

[[nodiscard]] bool get_float(const void* object, const FieldInfo& field, f64& out) noexcept;
[[nodiscard]] bool set_float(void* object, const FieldInfo& field, f64 value) noexcept;

[[nodiscard]] bool get_vec2(const void* object, const FieldInfo& field, Vec2& out) noexcept;
[[nodiscard]] bool set_vec2(void* object, const FieldInfo& field, const Vec2& value) noexcept;
[[nodiscard]] bool get_vec3(const void* object, const FieldInfo& field, Vec3& out) noexcept;
[[nodiscard]] bool set_vec3(void* object, const FieldInfo& field, const Vec3& value) noexcept;
[[nodiscard]] bool get_vec4(const void* object, const FieldInfo& field, Vec4& out) noexcept;
[[nodiscard]] bool set_vec4(void* object, const FieldInfo& field, const Vec4& value) noexcept;
[[nodiscard]] bool get_quat(const void* object, const FieldInfo& field, Quat& out) noexcept;
[[nodiscard]] bool set_quat(void* object, const FieldInfo& field, const Quat& value) noexcept;
[[nodiscard]] bool get_mat4(const void* object, const FieldInfo& field, Mat4& out) noexcept;
[[nodiscard]] bool set_mat4(void* object, const FieldInfo& field, const Mat4& value) noexcept;

// std::string fields own memory, so these helpers copy instead of returning a
// pointer. They are not noexcept. A null field content is never produced; a
// missing/incorrect field simply returns false.
[[nodiscard]] bool get_string(const void* object, const FieldInfo& field, std::string& out);
[[nodiscard]] bool set_string(void* object, const FieldInfo& field, std::string_view value);

// Serializer-agnostic iteration. The callback returns false to stop early.
using FieldVisitor = bool (*)(void* context, const TypeInfo& owner, const FieldInfo& field, void* data);
using ConstFieldVisitor = bool (*)(void* context, const TypeInfo& owner, const FieldInfo& field,
                                   const void* data);

// Visits fields in declaration order. `required` filters on FieldFlags, for
// example FieldFlags::Serialize for a binary writer or FieldFlags::Editor for a
// property panel. Returns the number of fields visited.
[[nodiscard]] usize visit_fields(const TypeInfo& type, void* object, void* context, FieldVisitor visitor,
                                 FieldFlags required = FieldFlags::None);
[[nodiscard]] usize visit_fields(const TypeInfo& type, const void* object, void* context,
                                 ConstFieldVisitor visitor, FieldFlags required = FieldFlags::None);

// Allocation-free template form for in-process writers and tests.
template<typename Function>
usize for_each_field(const TypeInfo& type, void* object, Function&& function,
                     FieldFlags required = FieldFlags::None) {
    usize visited = 0;
    for (const FieldInfo& field : type.fields) {
        if (!has_flag(field.flags, required)) {
            continue;
        }
        function(field, field.address(object));
        ++visited;
    }
    return visited;
}

template<typename Function>
usize for_each_field(const TypeInfo& type, const void* object, Function&& function,
                     FieldFlags required = FieldFlags::None) {
    usize visited = 0;
    for (const FieldInfo& field : type.fields) {
        if (!has_flag(field.flags, required)) {
            continue;
        }
        function(field, field.address(object));
        ++visited;
    }
    return visited;
}

} // namespace whale::reflection
