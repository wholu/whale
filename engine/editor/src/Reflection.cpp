#include "whale/editor/reflect/Property.h"

#include "whale/editor/EditorComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/RenderPacket.h"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace whale::editor {
namespace {

template<typename T, typename Getter>
void fill_component_ops(ReflectedComponentInfo& info, Getter getter) {
    info.type = type_id<T>();
    info.get = getter;
    info.has = [](Registry& registry, Entity entity) { return registry.has<T>(entity); };
    info.add = [](Registry& registry, Entity entity) {
        if (entity == kInvalidEntity || !registry.valid(entity) || registry.has<T>(entity)) {
            return;
        }
        if constexpr (std::is_empty_v<T>) {
            registry.emplace<T>(entity);
        } else {
            registry.emplace<T>(entity);
        }
    };
    info.remove = [](Registry& registry, Entity entity) { (void)registry.remove<T>(entity); };
}

template<typename T>
void fill_component_ops(ReflectedComponentInfo& info) {
    if constexpr (std::is_empty_v<T>) {
        fill_component_ops<T>(info, [](Registry&, Entity) -> void* { return nullptr; });
    } else {
        fill_component_ops<T>(info, [](Registry& registry, Entity entity) -> void* {
            return registry.try_get<T>(entity);
        });
    }
}

TypeInfo make_type(std::string_view name, u32 size, u32 alignment,
                   std::vector<PropertyInfo> properties) {
    TypeInfo info;
    info.name = name;
    info.size = size;
    info.alignment = alignment;
    info.properties = std::move(properties);
    return info;
}

} // namespace

TypeRegistry& TypeRegistry::instance() {
    static TypeRegistry registry;
    return registry;
}

const TypeInfo* TypeRegistry::register_type(TypeInfo info) {
    types_.push_back(std::move(info));
    return &types_.back();
}

void TypeRegistry::register_component(ReflectedComponentInfo info) {
    components_.push_back(std::move(info));
}

const TypeInfo* TypeRegistry::type(ComponentTypeId id) const {
    for (const ReflectedComponentInfo& info : components_) {
        if (info.type == id) {
            return info.type_info;
        }
    }
    return nullptr;
}

const ReflectedComponentInfo* TypeRegistry::component(ComponentTypeId id) const {
    for (const ReflectedComponentInfo& info : components_) {
        if (info.type == id) {
            return &info;
        }
    }
    return nullptr;
}

void TypeRegistry::clear() {
    components_.clear();
    types_.clear();
}

void register_builtin_reflection(TypeRegistry& registry) {
    if (!registry.components().empty()) {
        return;
    }

    const TypeInfo* transform_type = registry.register_type(make_type(
        "TransformComponent", sizeof(TransformComponent), alignof(TransformComponent),
        {
            {"Position", static_cast<u32>(offsetof(TransformComponent, local) + offsetof(Transform, position)),
             PropertyKind::Vec3, PropertyDrag, 0.0f, 0.0f, 0.01f, "Transform", "Local translation (m)"},
            {"Rotation", static_cast<u32>(offsetof(TransformComponent, local) + offsetof(Transform, rotation)),
             PropertyKind::Quat, PropertyDrag, 0.0f, 0.0f, 0.01f, "Transform", "Local rotation"},
            {"Scale", static_cast<u32>(offsetof(TransformComponent, local) + offsetof(Transform, scale)),
             PropertyKind::Vec3, PropertyDrag, 0.0001f, 0.0f, 0.01f, "Transform", "Local scale"},
        }));

    // NameComponent holds std::string and is not standard-layout, so offsetof is not
    // well-formed. `name` is the first (and only) member.
    const TypeInfo* name_type = registry.register_type(
        make_type("NameComponent", sizeof(NameComponent), alignof(NameComponent),
                  {{"Name", 0u, PropertyKind::String, 0, 0.0f, 0.0f, 0.0f, "Name", "Display name"}}));

    const TypeInfo* renderable_type = registry.register_type(
        make_type("RenderableComponent", sizeof(RenderableComponent), alignof(RenderableComponent),
                  {{"Mesh", static_cast<u32>(offsetof(RenderableComponent, mesh)), PropertyKind::U32, 0,
                    0.0f, 0.0f, 1.0f, "Renderable", "Index into the editor mesh palette"},
                   {"Flags", static_cast<u32>(offsetof(RenderableComponent, flags)), PropertyKind::U32,
                    PropertyReadOnly, 0.0f, 0.0f, 1.0f, "Renderable", "Runtime render flags"}}));

    const TypeInfo* material_type = registry.register_type(make_type(
        "EditorMaterialComponent", sizeof(EditorMaterialComponent), alignof(EditorMaterialComponent),
        {
            {"Base Color", static_cast<u32>(offsetof(EditorMaterialComponent, base_color)),
             PropertyKind::ColorSrgb, 0, 0.0f, 1.0f, 0.01f, "Material", "Display-referred base color"},
            {"Metallic", static_cast<u32>(offsetof(EditorMaterialComponent, metallic)), PropertyKind::F32,
             0, 0.0f, 1.0f, 0.01f, "Material", "Metalness"},
            {"Roughness", static_cast<u32>(offsetof(EditorMaterialComponent, roughness)),
             PropertyKind::F32, 0, 0.0f, 1.0f, 0.01f, "Material", "Perceptual roughness"},
            {"Emissive", static_cast<u32>(offsetof(EditorMaterialComponent, emissive_strength)),
             PropertyKind::F32, 0, 0.0f, 100.0f, 0.05f, "Material", "Emissive intensity"},
        }));

    const TypeInfo* tag_type = registry.register_type(make_type("Tag", 0, 1, {}));

    const TypeInfo* decal_type = registry.register_type(make_type(
        "DecalComponent", sizeof(DecalComponent), alignof(DecalComponent),
        {
            {"Size", static_cast<u32>(offsetof(DecalComponent, size)), PropertyKind::Vec3,
             PropertyDrag, 0.01f, 0.0f, 0.01f, "Decal", "Full volume extent (m)"},
            {"Volume", static_cast<u32>(offsetof(DecalComponent, volume)), PropertyKind::U32, 0,
             0.0f, 1.0f, 1.0f, "Decal", "0 = box, 1 = sphere"},
            {"Tint", static_cast<u32>(offsetof(DecalComponent, tint)), PropertyKind::ColorSrgb, 0,
             0.0f, 1.0f, 0.01f, "Decal", "Linear tint; alpha is opacity"},
            {"Atlas Offset", static_cast<u32>(offsetof(DecalComponent, atlas_offset)),
             PropertyKind::Vec2, 0, 0.0f, 1.0f, 0.001f, "Decal", "UV offset in the atlas"},
            {"Atlas Scale", static_cast<u32>(offsetof(DecalComponent, atlas_scale)),
             PropertyKind::Vec2, 0, 0.0f, 1.0f, 0.001f, "Decal", "UV scale in the atlas"},
            {"Roughness", static_cast<u32>(offsetof(DecalComponent, roughness)), PropertyKind::F32,
             0, 0.0f, 1.0f, 0.01f, "Decal", "Replaces the receiver roughness"},
            {"Metallic", static_cast<u32>(offsetof(DecalComponent, metallic)), PropertyKind::F32,
             0, 0.0f, 1.0f, 0.01f, "Decal", "Replaces the receiver metallic"},
            {"Normal Strength", static_cast<u32>(offsetof(DecalComponent, normal_strength)),
             PropertyKind::F32, 0, 0.0f, 4.0f, 0.01f, "Decal", "Tangent normal amplitude"},
            {"Max Distance", static_cast<u32>(offsetof(DecalComponent, max_distance)),
             PropertyKind::F32, 0, 0.0f, 1000.0f, 1.0f, "Decal", "Cull distance (m)"},
            {"Fade Distance", static_cast<u32>(offsetof(DecalComponent, fade_distance)),
             PropertyKind::F32, 0, 0.0f, 1000.0f, 0.5f, "Decal", "Fade band before max distance"},
            {"Sort Order", static_cast<u32>(offsetof(DecalComponent, sort_order)),
             PropertyKind::U32, 0, 0.0f, 0.0f, 1.0f, "Decal", "Higher values composite later"},
            {"Visible", static_cast<u32>(offsetof(DecalComponent, visible)), PropertyKind::Bool, 0,
             0.0f, 0.0f, 0.0f, "Decal", "Authoring visibility toggle"},
        }));

    ReflectedComponentInfo transform;
    transform.name = "Transform";
    transform.type_info = transform_type;
    transform.addable = false;
    transform.removable = false;
    fill_component_ops<TransformComponent>(transform);
    registry.register_component(std::move(transform));

    ReflectedComponentInfo name;
    name.name = "Name";
    name.type_info = name_type;
    name.addable = true;
    name.removable = true;
    fill_component_ops<NameComponent>(name);
    registry.register_component(std::move(name));

    ReflectedComponentInfo renderable;
    renderable.name = "Renderable";
    renderable.type_info = renderable_type;
    fill_component_ops<RenderableComponent>(renderable);
    registry.register_component(std::move(renderable));

    ReflectedComponentInfo material;
    material.name = "Editor Material";
    material.type_info = material_type;
    fill_component_ops<EditorMaterialComponent>(material);
    registry.register_component(std::move(material));

    ReflectedComponentInfo decal;
    decal.name = "Decal";
    decal.type_info = decal_type;
    fill_component_ops<DecalComponent>(decal);
    registry.register_component(std::move(decal));

    ReflectedComponentInfo visible;
    visible.name = "Visible";
    visible.type_info = tag_type;
    fill_component_ops<VisibleTag>(visible);
    registry.register_component(std::move(visible));

    ReflectedComponentInfo hidden;
    hidden.name = "Hidden";
    hidden.type_info = tag_type;
    fill_component_ops<HiddenTag>(hidden);
    registry.register_component(std::move(hidden));
}

} // namespace whale::editor
