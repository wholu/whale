#include "whale/editor/EditorComponents.h"
#include "whale/editor/reflect/Property.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cstddef>
#include <cstring>

using namespace whale;
using namespace whale::editor;

namespace {

const PropertyInfo* find_property(const TypeInfo& type, const char* name) {
    for (const PropertyInfo& property : type.properties) {
        if (property.name == name) {
            return &property;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE(editor_reflection_transform_offsets) {
    TypeRegistry& registry = TypeRegistry::instance();
    registry.clear();
    register_builtin_reflection(registry);

    const ReflectedComponentInfo* component = registry.component(type_id<TransformComponent>());
    REQUIRE(component != nullptr);
    REQUIRE(component->type_info != nullptr);
    const TypeInfo& type = *component->type_info;
    CHECK(type.size == sizeof(TransformComponent));
    CHECK(type.alignment == alignof(TransformComponent));

    const PropertyInfo* position = find_property(type, "Position");
    REQUIRE(position != nullptr);
    CHECK(position->offset ==
          static_cast<u32>(offsetof(TransformComponent, local) + offsetof(Transform, position)));
    CHECK(position->kind == PropertyKind::Vec3);

    const PropertyInfo* rotation = find_property(type, "Rotation");
    REQUIRE(rotation != nullptr);
    CHECK(rotation->offset ==
          static_cast<u32>(offsetof(TransformComponent, local) + offsetof(Transform, rotation)));
    CHECK(rotation->kind == PropertyKind::Quat);

    const PropertyInfo* scale = find_property(type, "Scale");
    REQUIRE(scale != nullptr);
    CHECK(scale->kind == PropertyKind::Vec3);
    CHECK(scale->min_value > 0.0f);
}

TEST_CASE(editor_reflection_component_ops) {
    TypeRegistry& registry = TypeRegistry::instance();
    registry.clear();
    register_builtin_reflection(registry);

    Scene scene;
    const Entity entity = scene.create_with_transform();
    const ReflectedComponentInfo* renderable = registry.component(type_id<RenderableComponent>());
    REQUIRE(renderable != nullptr);
    CHECK(!renderable->has(scene.registry(), entity));
    renderable->add(scene.registry(), entity);
    CHECK(renderable->has(scene.registry(), entity));
    void* payload = renderable->get(scene.registry(), entity);
    REQUIRE(payload != nullptr);
    static_cast<RenderableComponent*>(payload)->mesh = 7;
    CHECK(scene.registry().get<RenderableComponent>(entity).mesh == 7u);
    renderable->remove(scene.registry(), entity);
    CHECK(!renderable->has(scene.registry(), entity));

    const ReflectedComponentInfo* material = registry.component(type_id<EditorMaterialComponent>());
    REQUIRE(material != nullptr);
    material->add(scene.registry(), entity);
    REQUIRE(material->has(scene.registry(), entity));
    auto* authored = static_cast<EditorMaterialComponent*>(material->get(scene.registry(), entity));
    REQUIRE(authored != nullptr);
    authored->roughness = 0.2f;
    CHECK(scene.registry().get<EditorMaterialComponent>(entity).roughness == 0.2f);
}

TEST_CASE(editor_reflection_types_are_explicit) {
    TypeRegistry& registry = TypeRegistry::instance();
    registry.clear();
    register_builtin_reflection(registry);

    CHECK(registry.components().size() == 7);
    CHECK(registry.type(type_id<NameComponent>()) != nullptr);
    CHECK(registry.type(type_id<RenderableComponent>()) != nullptr);
    CHECK(registry.type(type_id<EditorMaterialComponent>()) != nullptr);
    CHECK(registry.type(type_id<DecalComponent>()) != nullptr);
    CHECK(registry.type(kInvalidComponentTypeId) == nullptr);

    // Tag components are empty and expose no properties.
    const ReflectedComponentInfo* hidden = nullptr;
    for (const ReflectedComponentInfo& info : registry.components()) {
        if (info.name == "Hidden") {
            hidden = &info;
        }
    }
    REQUIRE(hidden != nullptr);
    CHECK(hidden->type_info != nullptr);
    CHECK(hidden->type_info->properties.empty());
}

TEST_CASE(editor_reflection_decal_properties) {
    TypeRegistry& registry = TypeRegistry::instance();
    registry.clear();
    register_builtin_reflection(registry);

    const ReflectedComponentInfo* component = registry.component(type_id<DecalComponent>());
    REQUIRE(component != nullptr);
    REQUIRE(component->type_info != nullptr);
    const TypeInfo& type = *component->type_info;
    CHECK(type.size == sizeof(DecalComponent));

    const PropertyInfo* size = find_property(type, "Size");
    REQUIRE(size != nullptr);
    CHECK(size->offset == static_cast<u32>(offsetof(DecalComponent, size)));
    CHECK(size->kind == PropertyKind::Vec3);

    const PropertyInfo* roughness = find_property(type, "Roughness");
    REQUIRE(roughness != nullptr);
    CHECK(roughness->kind == PropertyKind::F32);
    CHECK(roughness->min_value == 0.0f);
    CHECK(roughness->max_value == 1.0f);

    const PropertyInfo* tint = find_property(type, "Tint");
    REQUIRE(tint != nullptr);
    CHECK(tint->kind == PropertyKind::ColorSrgb);

    Scene scene;
    const Entity entity = scene.create_with_transform();
    component->add(scene.registry(), entity);
    REQUIRE(component->has(scene.registry(), entity));
    auto* decal = static_cast<DecalComponent*>(component->get(scene.registry(), entity));
    REQUIRE(decal != nullptr);
    decal->volume = 1u;
    CHECK(scene.registry().get<DecalComponent>(entity).volume == 1u);
    component->remove(scene.registry(), entity);
    CHECK(!component->has(scene.registry(), entity));
}
