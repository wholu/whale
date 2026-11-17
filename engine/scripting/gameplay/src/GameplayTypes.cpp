#include "whale/scripting/gameplay/GameplayTypes.h"

#include "whale/reflection/Reflection.h"

#include <string_view>

namespace whale::gameplay {
namespace {

// The scene owns TransformComponent and NameComponent, so they cannot carry an
// WHALE_REFLECT block without modifying engine/scene. Registering the exact same
// native types here keeps the generated accessors pointed at real storage:
// TransformComponent::local is an whale::Transform, and NameComponent is a single
// std::string.
void register_scene_storage() {
    reflection::TypeBuilder transform("Transform", sizeof(whale::Transform), alignof(whale::Transform),
                                      reflection::TypeFlags::Struct | reflection::TypeFlags::Component |
                                          reflection::TypeFlags::Serializable);
    transform.field<whale::Transform>("position", &whale::Transform::position);
    transform.field<whale::Transform>("rotation", &whale::Transform::rotation);
    transform.field<whale::Transform>("scale", &whale::Transform::scale);
    (void)reflection::register_type_or_log(std::move(transform));

    reflection::TypeBuilder name("Name", sizeof(whale::NameComponent), alignof(whale::NameComponent),
                                reflection::TypeFlags::Struct | reflection::TypeFlags::Component |
                                    reflection::TypeFlags::Serializable);
    name.field<whale::NameComponent>("name", &whale::NameComponent::name);
    (void)reflection::register_type_or_log(std::move(name));
}

} // namespace

void register_gameplay_types() {
    static const bool registered = [] {
        register_scene_storage();
        (void)SpinnerComponent::whale_reflection_type();
        (void)EntityHandle::whale_reflection_type();
        (void)PlayerIntent::whale_reflection_type();
        return true;
    }();
    (void)registered;
}

std::vector<const reflection::TypeInfo*> gameplay_types() {
    register_gameplay_types();
    std::vector<const reflection::TypeInfo*> result;
    for (const std::string_view name :
         {"EntityHandle", "Name", "PlayerIntent", "SpinnerComponent", "Transform"}) {
        if (const reflection::TypeInfo* type = reflection::registry().find_type(name)) {
            result.push_back(type);
        }
    }
    return result;
}

} // namespace whale::gameplay
