#pragma once

#include "whale/core/Config.h"
#include "whale/scene/Entity.h"
#include "whale/scene/Registry.h"

#include <array>

namespace whale {

template<typename... Ts> struct TypeList {};

template<typename... Ts> struct Exclude {};

template<typename... Ts> [[nodiscard]] constexpr Exclude<Ts...> exclude() noexcept {
    return {};
}

// Iterates the entities that own every include and no exclude.
//
// Pools are resolved at begin(), never cached across frames, so a pool that
// appears after a view was constructed cannot be silently skipped. The
// smallest include pool leads; ties break on component type id. Mutating the
// registry (add/remove/destroy/clear) while iterating asserts in debug builds
// and must be deferred through CommandBuffer.
template<typename Includes, typename Excludes> class View;

template<typename... IncludeTypes, typename... ExcludeTypes>
class View<TypeList<IncludeTypes...>, TypeList<ExcludeTypes...>> {
public:
    static constexpr usize kIncludeCount = sizeof...(IncludeTypes);
    static constexpr usize kExcludeCount = sizeof...(ExcludeTypes);

    static_assert(kIncludeCount > 0, "a view needs at least one included component");

    View() = default;
    explicit View(Registry& registry) : registry_(&registry) {}

    [[nodiscard]] usize size_hint() {
        resolve();
        return leader_ != nullptr ? leader_->size() : 0;
    }

    [[nodiscard]] bool empty() { return size_hint() == 0; }

    class iterator {
    public:
        iterator() = default;

        [[nodiscard]] Entity operator*() const {
            WHALE_ASSERT(view_ != nullptr && index_ < view_->leader_->size(),
                       "dereferencing a bad view iterator");
            return view_->leader_->entity_at(index_);
        }

        iterator& operator++() {
            WHALE_ASSERT(view_ != nullptr, "incrementing an empty iterator");
            WHALE_ASSERT(view_->registry_->structural_version() == view_->snapshot_,
                       "structural change during view iteration");
            ++index_;
            skip();
            return *this;
        }

        [[nodiscard]] bool operator==(const iterator& other) const noexcept {
            return view_ == other.view_ && index_ == other.index_;
        }

        [[nodiscard]] usize index() const noexcept { return index_; }

    private:
        friend class View;

        iterator(View* view, usize index) : view_(view), index_(index) { skip(); }

        void skip() {
            if (view_ == nullptr || view_->leader_ == nullptr) {
                index_ = 0;
                return;
            }
            const usize count = view_->leader_->size();
            while (index_ < count) {
                if (view_->matches(view_->leader_->entity_at(index_))) {
                    return;
                }
                ++index_;
            }
        }

        View* view_ = nullptr;
        usize index_ = 0;
    };

    [[nodiscard]] iterator begin() {
        resolve();
        snapshot_ = registry_->structural_version();
        return iterator(this, 0);
    }

    [[nodiscard]] iterator end() {
        resolve();
        return iterator(this, leader_ != nullptr ? leader_->size() : 0);
    }

private:
    void resolve() {
        if (resolved_) {
            return;
        }
        resolved_ = true;
        WHALE_ASSERT(registry_ != nullptr, "view has no registry");

        usize slot = 0;
        ((include_pools_[slot] = registry_->pool<IncludeTypes>(),
          include_ids_[slot] = type_id<IncludeTypes>(), ++slot),
         ...);
        slot = 0;
        ((exclude_pools_[slot] = registry_->pool<ExcludeTypes>(), ++slot), ...);

        leader_ = nullptr;
        for (usize index = 0; index < kIncludeCount; ++index) {
            SparseSet* candidate = include_pools_[index];
            if (candidate == nullptr) {
                leader_ = nullptr;
                return;
            }
            if (leader_ == nullptr || candidate->size() < leader_->size() ||
                (candidate->size() == leader_->size() && include_ids_[index] < include_ids_[leader_index_])) {
                leader_ = candidate;
                leader_index_ = index;
            }
        }
    }

    [[nodiscard]] bool matches(Entity entity) const {
        if (!registry_->valid(entity)) {
            return false;
        }
        for (SparseSet* component_pool : include_pools_) {
            if (component_pool == nullptr || !component_pool->contains(entity)) {
                return false;
            }
        }
        for (SparseSet* component_pool : exclude_pools_) {
            if (component_pool != nullptr && component_pool->contains(entity)) {
                return false;
            }
        }
        return true;
    }

    Registry* registry_ = nullptr;
    std::array<SparseSet*, kIncludeCount> include_pools_{};
    std::array<SparseSet*, kExcludeCount> exclude_pools_{};
    std::array<ComponentTypeId, kIncludeCount> include_ids_{};
    SparseSet* leader_ = nullptr;
    usize leader_index_ = 0;
    bool resolved_ = false;
    u64 snapshot_ = 0;
};

template<typename... Ts> View<TypeList<Ts...>, TypeList<>> Registry::view() {
    return View<TypeList<Ts...>, TypeList<>>(*this);
}

template<typename... Includes, typename... Excludes>
View<TypeList<Includes...>, TypeList<Excludes...>> Registry::view(Exclude<Excludes...>) {
    return View<TypeList<Includes...>, TypeList<Excludes...>>(*this);
}

} // namespace whale
