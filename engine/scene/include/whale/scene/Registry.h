#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/scene/ComponentTypeId.h"
#include "whale/scene/Entity.h"
#include "whale/scene/SparseSet.h"

#include <memory>
#include <type_traits>
#include <utility>

namespace whale {

class Registry;

template<typename Includes, typename Excludes> class View;

template<typename... Ts> struct TypeList;

template<typename... Ts> struct Exclude;

// Scene services that own hierarchy state register a hook so destroy can
// detach an entity and orphan its children *before* components disappear.
class DestroyHook {
public:
    virtual ~DestroyHook() = default;
    virtual void before_destroy(Entity entity, Registry& registry) = 0;
};

// Owns entity slots, the free list, component pools, and the structural
// version that views use to detect mutation.
class Registry {
public:
    struct Slot {
        u32 version = 0;
        bool live = false;
    };

    Registry() = default;
    ~Registry() = default;

    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;
    Registry(Registry&&) = delete;
    Registry& operator=(Registry&&) = delete;

    [[nodiscard]] Entity create() {
        u32 index = kEntityNoIndex;
        if (!free_list_.empty()) {
            index = free_list_.back();
            free_list_.pop_back();
        } else {
            WHALE_ASSERT(next_index_ <= kEntityMaxIndex, "entity index space exhausted");
            if (next_index_ > kEntityMaxIndex) {
                return kInvalidEntity;
            }
            index = next_index_++;
            if (index >= slots_.size()) {
                slots_.emplace_back();
            }
        }

        Slot& slot = slots_[index];
        WHALE_ASSERT(!slot.live, "free list handed out a live slot");
        if (slot.version == 0u) {
            slot.version = kEntityFirstVersion;
        }
        slot.live = true;
        ++live_count_;
        bump_structural_version();
        return pack_entity(index, slot.version);
    }

    bool destroy(Entity entity) {
        if (!valid(entity)) {
            return false;
        }
        if (hook_ != nullptr) {
            hook_->before_destroy(entity, *this);
        }

        // Remove from every pool, index-based because a hook may have grown
        // the pool table.
        for (usize pool_index = 0; pool_index < pools_.size(); ++pool_index) {
            SparseSet* pool = pools_[pool_index].get();
            if (pool != nullptr && pool->contains(entity)) {
                pool->remove(entity);
            }
        }

        Slot& slot = slots_[entity_index(entity)];
        slot.live = false;
        const u32 previous = slot.version;
        slot.version = next_entity_version(previous);
        if (previous == kEntityLastVersion && slot.version == kEntityFirstVersion) {
            WHALE_LOG_WARN("scene.registry",
                         "entity index {} recycled past the generation space; old handles may alias",
                         entity_index(entity));
        }
        free_list_.push_back(entity_index(entity));
        --live_count_;
        bump_structural_version();
        return true;
    }

    // Re-creates a destroyed entity with its original packed handle. Structural undo
    // snapshots use this so restored scenes keep the same entity ids; the slot version
    // is taken from the handle instead of being advanced again.
    bool restore(Entity entity) {
        if (entity == kInvalidEntity) {
            return false;
        }
        const u32 index = entity_index(entity);
        const u32 version = entity_version(entity);
        if (index > kEntityMaxIndex || version == 0u || version == kEntityVersionMask) {
            return false;
        }
        if (index >= slots_.size()) {
            slots_.resize(index + 1u);
        }
        Slot& slot = slots_[index];
        if (slot.live) {
            return false;
        }

        for (usize free_index = 0; free_index < free_list_.size(); ++free_index) {
            if (free_list_[free_index] != index) {
                continue;
            }
            for (usize move = free_index + 1; move < free_list_.size(); ++move) {
                free_list_[move - 1] = free_list_[move];
            }
            free_list_.pop_back();
            break;
        }

        slot.version = version;
        slot.live = true;
        if (index >= next_index_) {
            next_index_ = index + 1u;
        }
        ++live_count_;
        bump_structural_version();
        return true;
    }

    [[nodiscard]] bool valid(Entity entity) const noexcept {
        if (entity == kInvalidEntity) {
            return false;
        }
        const usize index = entity_index(entity);
        if (index >= slots_.size()) {
            return false;
        }
        const Slot& slot = slots_[index];
        return slot.live && slot.version != 0u && slot.version == entity_version(entity);
    }

    [[nodiscard]] u32 current(Entity entity) const noexcept {
        const usize index = entity_index(entity);
        return index < slots_.size() ? slots_[index].version : 0u;
    }

    [[nodiscard]] usize live_count() const noexcept { return live_count_; }
    [[nodiscard]] usize slot_count() const noexcept { return slots_.size(); }
    [[nodiscard]] u64 structural_version() const noexcept { return structural_version_; }
    void bump_structural_version() noexcept { ++structural_version_; }

    void set_destroy_hook(DestroyHook* hook) noexcept { hook_ = hook; }

    void reserve_entities(usize count) {
        slots_.reserve(count);
        free_list_.reserve(count);
    }

    // Defined in View.h, after View is complete.
    template<typename... Ts> [[nodiscard]] View<TypeList<Ts...>, TypeList<>> view();

    template<typename... Includes, typename... Excludes>
    [[nodiscard]] View<TypeList<Includes...>, TypeList<Excludes...>> view(Exclude<Excludes...>);

    // Live entities in ascending index order. Deterministic by construction.
    [[nodiscard]] Array<Entity> entities() const {
        Array<Entity> result;
        result.reserve(live_count_);
        for (usize index = 0; index < slots_.size(); ++index) {
            const Slot& slot = slots_[index];
            if (slot.live) {
                result.push_back(pack_entity(static_cast<u32>(index), slot.version));
            }
        }
        return result;
    }

    template<typename Function> void each_entity(Function&& function) const {
        for (usize index = 0; index < slots_.size(); ++index) {
            const Slot& slot = slots_[index];
            if (slot.live) {
                function(pack_entity(static_cast<u32>(index), slot.version));
            }
        }
    }

    // ---- Pools -----------------------------------------------------------

    template<typename T> [[nodiscard]] ComponentPool<T>& assure_pool() {
        const ComponentTypeId id = type_id<T>();
        if (id >= pools_.size()) {
            pools_.resize(id + 1u);
        }
        if (pools_[id] == nullptr) {
            pools_[id] = std::make_unique<ComponentPool<T>>();
        }
        return static_cast<ComponentPool<T>&>(*pools_[id]);
    }

    template<typename T> [[nodiscard]] ComponentPool<T>* pool() noexcept {
        const ComponentTypeId id = type_id<T>();
        return id < pools_.size() ? static_cast<ComponentPool<T>*>(pools_[id].get()) : nullptr;
    }

    template<typename T> [[nodiscard]] const ComponentPool<T>* pool() const noexcept {
        const ComponentTypeId id = type_id<T>();
        return id < pools_.size() ? static_cast<const ComponentPool<T>*>(pools_[id].get()) : nullptr;
    }

    [[nodiscard]] SparseSet* pool_by_id(ComponentTypeId id) noexcept {
        return id < pools_.size() ? pools_[id].get() : nullptr;
    }

    [[nodiscard]] const SparseSet* pool_by_id(ComponentTypeId id) const noexcept {
        return id < pools_.size() ? pools_[id].get() : nullptr;
    }

    template<typename T> [[nodiscard]] bool has(Entity entity) const noexcept {
        const ComponentPool<T>* component_pool = pool<T>();
        return component_pool != nullptr && component_pool->contains(entity);
    }

    template<typename T, typename... Args>
        requires(!std::is_empty_v<T>)
    T& emplace(Entity entity, Args&&... args) {
        WHALE_ASSERT(valid(entity), "emplace on an invalid entity");
        ComponentPool<T>& component_pool = assure_pool<T>();
        WHALE_ASSERT(!component_pool.contains(entity), "component already present");
        T& payload = component_pool.emplace(entity, std::forward<Args>(args)...);
        bump_structural_version();
        return payload;
    }

    template<typename T, typename... Args>
        requires(std::is_empty_v<T>)
    void emplace(Entity entity, Args&&...) {
        static_assert(sizeof...(Args) == 0, "tag components take no constructor arguments");
        WHALE_ASSERT(valid(entity), "emplace on an invalid entity");
        ComponentPool<T>& component_pool = assure_pool<T>();
        WHALE_ASSERT(!component_pool.contains(entity), "component already present");
        component_pool.emplace(entity);
        bump_structural_version();
    }

    template<typename T, typename... Args>
        requires(!std::is_empty_v<T>)
    T& emplace_or_replace(Entity entity, Args&&... args) {
        WHALE_ASSERT(valid(entity), "emplace_or_replace on an invalid entity");
        if (has<T>(entity)) {
            remove<T>(entity);
        }
        return emplace<T>(entity, std::forward<Args>(args)...);
    }

    template<typename T>
        requires(std::is_empty_v<T>)
    void emplace_or_replace(Entity entity) {
        WHALE_ASSERT(valid(entity), "emplace_or_replace on an invalid entity");
        if (has<T>(entity)) {
            return;
        }
        emplace<T>(entity);
    }

    template<typename T>
        requires(!std::is_empty_v<T>)
    [[nodiscard]] T* try_get(Entity entity) noexcept {
        ComponentPool<T>* component_pool = pool<T>();
        return component_pool == nullptr ? nullptr : component_pool->try_get(entity);
    }

    template<typename T>
        requires(!std::is_empty_v<T>)
    [[nodiscard]] const T* try_get(Entity entity) const noexcept {
        const ComponentPool<T>* component_pool = pool<T>();
        return component_pool == nullptr ? nullptr : component_pool->try_get(entity);
    }

    template<typename T>
        requires(!std::is_empty_v<T>)
    [[nodiscard]] T& get(Entity entity) {
        T* payload = try_get<T>(entity);
        WHALE_ASSERT(payload != nullptr, "component not present");
        return *payload;
    }

    template<typename T>
        requires(!std::is_empty_v<T>)
    [[nodiscard]] const T& get(Entity entity) const {
        const T* payload = try_get<T>(entity);
        WHALE_ASSERT(payload != nullptr, "component not present");
        return *payload;
    }

    template<typename T> bool remove(Entity entity) {
        ComponentPool<T>* component_pool = pool<T>();
        if (component_pool == nullptr || !component_pool->remove(entity)) {
            return false;
        }
        bump_structural_version();
        return true;
    }

    // Structural-version-neutral hook for edit-in-place. If the payload holds
    // a transform, call TransformSystem::mark_transform_dirty afterwards.
    template<typename T, typename Function>
        requires(!std::is_empty_v<T>)
    bool patch(Entity entity, Function&& function) {
        ComponentPool<T>* component_pool = pool<T>();
        return component_pool != nullptr && component_pool->patch(entity, std::forward<Function>(function));
    }

    // Destroys every live entity, preserving slot generations so handles from
    // before the clear stay invalid, then leaves the (empty) pools in place.
    void clear() {
        const Array<Entity> live = entities();
        for (Entity entity : live) {
            destroy(entity);
        }
        bump_structural_version();
    }

    // Exchanges all entity/component storage with another registry. The
    // destroy hook stays with this object (it points at the owning Scene).
    void swap_contents(Registry& other) noexcept {
        using std::swap;
        swap(slots_, other.slots_);
        swap(free_list_, other.free_list_);
        swap(pools_, other.pools_);
        swap(next_index_, other.next_index_);
        swap(live_count_, other.live_count_);
        swap(structural_version_, other.structural_version_);
    }

private:
    Array<Slot> slots_;
    Array<u32> free_list_;
    Array<std::unique_ptr<SparseSet>> pools_;
    u32 next_index_ = 0;
    usize live_count_ = 0;
    u64 structural_version_ = 0;
    DestroyHook* hook_ = nullptr;
};

} // namespace whale
