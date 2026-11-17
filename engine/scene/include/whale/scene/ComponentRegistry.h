#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/ComponentTypeId.h"
#include "whale/scene/Registry.h"

#include <functional>
#include <string>
#include <string_view>
#include <type_traits>

namespace whale {

// Serial id that means "this entity is not part of the document". Serial 0 is
// a valid id for the first entity, so a missing or excluded entity must never
// be written as 0: that would silently retarget the reference on load. Writers
// emit this sentinel (including extension authors using to_serial), and readers
// map it -- like any unknown serial -- to kInvalidEntity.
inline constexpr u32 kInvalidSerialEntity = 0xFFFFFFFFu;

// Entity fields inside component payloads are stored as serial ids and must
// be remapped on load. These contexts are the only sanctioned conversion.
struct ComponentWriteContext {
    std::function<u32(Entity)> to_serial;
};

struct ComponentReadContext {
    std::function<Entity(u32)> from_serial;
};

using ComponentSaveFn = void (*)(const void* value, BinaryWriter& writer,
                                 const ComponentWriteContext& context);
// Returns false on a malformed payload; the caller must not publish the
// component value in that case.
using ComponentLoadFn = bool (*)(BinaryReader& reader, u32 payload_size, void* value,
                                 const ComponentReadContext& context);

struct ComponentInfo {
    std::string name;
    u32 version = 1;
    usize size = 0;
    bool is_tag = false;
    ComponentTypeId type_id = kInvalidComponentTypeId;
    ComponentSaveFn save = nullptr;
    ComponentLoadFn load = nullptr;
    void (*create_pool)(Registry&) = nullptr;
};

// Maps stable component names to process-local type ids and serializers.
// Duplicate names assert; numeric ids are never written to disk.
class ComponentRegistry {
public:
    template<typename T>
    void register_component(std::string name, u32 version, ComponentSaveFn save, ComponentLoadFn load) {
        WHALE_ASSERT(!name.empty(), "component name must not be empty");
        WHALE_ASSERT(find(name) == nullptr, "duplicate component name");

        ComponentInfo info;
        info.name = std::move(name);
        info.version = version;
        info.size = sizeof(T);
        info.is_tag = std::is_empty_v<T>;
        info.type_id = type_id<T>();
        info.save = save;
        info.load = load;
        info.create_pool = +[](Registry& registry) { (void)registry.assure_pool<T>(); };
        infos_.push_back(std::move(info));
    }

    [[nodiscard]] const ComponentInfo* find(std::string_view name) const;
    [[nodiscard]] Array<const ComponentInfo*> all_sorted_by_name() const;

    [[nodiscard]] usize size() const noexcept { return infos_.size(); }

private:
    Array<ComponentInfo> infos_;
};

// Registers TransformComponent, NameComponent, RenderableComponent, and the
// visibility tags. Safe to call once per ComponentRegistry.
void register_scene_components(ComponentRegistry& registry);

} // namespace whale
