#pragma once

#include "whale/core/Config.h"
#include "whale/scene/ComponentTypeId.h"
#include "whale/scene/Entity.h"

#include <deque>
#include <span>
#include <string_view>
#include <vector>

namespace whale {
class Registry;
} // namespace whale

namespace whale::editor {

// Property kinds supported by the inspector's generic table. This is intentionally a
// small closed set: no code generation, no RTTI, no UHT-style header tooling.
enum class PropertyKind : u8 {
    Bool,
    I32,
    U32,
    F32,
    Vec2,
    Vec3,
    Vec4,
    Quat,
    ColorSrgb,
    String,
    Enum,
};

enum PropertyFlags : u32 {
    PropertyReadOnly = 1u << 0,
    PropertyDrag = 1u << 1,
};

struct PropertyInfo {
    // Explicit constructor keeps the long-standing positional initializers readable while
    // allowing the optional enum/units metadata to grow without tripping
    // -Wmissing-field-initializers at every call site.
    constexpr PropertyInfo() = default;
    constexpr PropertyInfo(std::string_view property_name, u32 property_offset,
                           PropertyKind property_kind, u32 property_flags = 0,
                           f32 property_min = 0.0f, f32 property_max = 0.0f,
                           f32 property_step = 0.01f,
                           std::string_view property_category = "General",
                           std::string_view property_tooltip = {},
                           u32 property_enum_count = 0,
                           const std::string_view* property_enum_names = nullptr,
                           std::string_view property_units = {})
        : name(property_name),
          offset(property_offset),
          kind(property_kind),
          flags(property_flags),
          min_value(property_min),
          max_value(property_max),
          step(property_step),
          category(property_category),
          tooltip(property_tooltip),
          enum_count(property_enum_count),
          enum_names(property_enum_names),
          units(property_units) {}

    std::string_view name;
    // Byte offset from the component base. Nested structs fold their inner offset in.
    u32 offset = 0;
    PropertyKind kind = PropertyKind::F32;
    u32 flags = 0;
    f32 min_value = 0.0f;
    f32 max_value = 0.0f;
    f32 step = 0.01f;
    std::string_view category = "General";
    std::string_view tooltip;
    u32 enum_count = 0; // Enum only: caller supplies names through enum_names()
    // Enum only: enum_count entries, indexed by the stored value.
    const std::string_view* enum_names = nullptr;
    // Optional display suffix ("m", "deg", "s"). The inspector appends it to the label.
    std::string_view units;
};

struct TypeInfo {
    std::string_view name;
    u32 size = 0;
    u32 alignment = 1;
    std::vector<PropertyInfo> properties;
};

// One reflected component plus the type-erased operations the inspector needs. The ECS
// pools stay type-erased; these thunks are the only bridge between a type id and a pool.
struct ReflectedComponentInfo {
    ComponentTypeId type = kInvalidComponentTypeId;
    std::string_view name;
    bool addable = true;
    bool removable = true;
    const TypeInfo* type_info = nullptr;
    void* (*get)(Registry& registry, Entity entity) = nullptr;
    bool (*has)(Registry& registry, Entity entity) = nullptr;
    void (*add)(Registry& registry, Entity entity) = nullptr;
    void (*remove)(Registry& registry, Entity entity) = nullptr;
};

// Process-wide registry. Registration happens once from register_builtin_reflection(),
// which is called explicitly (never from static initializers) to avoid dead stripping.
class TypeRegistry {
public:
    static TypeRegistry& instance();

    const TypeInfo* register_type(TypeInfo info);
    void register_component(ReflectedComponentInfo info);

    [[nodiscard]] const TypeInfo* type(ComponentTypeId id) const;
    [[nodiscard]] const ReflectedComponentInfo* component(ComponentTypeId id) const;
    [[nodiscard]] const std::vector<ReflectedComponentInfo>& components() const { return components_; }
    [[nodiscard]] const std::deque<TypeInfo>& types() const { return types_; }

    void clear();

private:
    std::deque<TypeInfo> types_;
    std::vector<ReflectedComponentInfo> components_;
};

// Registers Transform, Name, Renderable, the visibility tags, and the editor's
// EditorMaterialComponent. Safe to call repeatedly, but only the first call does work.
void register_builtin_reflection(TypeRegistry& registry);

} // namespace whale::editor
