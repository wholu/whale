#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/scene/Entity.h"

#include <cstddef>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

namespace whale {

inline constexpr u32 kSparsePageShift = 12;
inline constexpr u32 kSparsePageSize = 1u << kSparsePageShift;
inline constexpr u32 kSparsePageMask = kSparsePageSize - 1u;
inline constexpr u32 kSparseEmptyCell = 0xFFFFFFFFu;

// Base storage for one component type.
//
// A sparse cell packs (dense_index, entity generation) using the Entity
// layout, so membership and the dense position cost one load and a recycled
// slot cannot be mistaken for its previous owner.
//
// Invariants:
//  - dense_.size() == payload size (the payload lives in ComponentPool<T>).
//  - For every dense slot i, cell(dense_[i]) == pack_entity(i, version).
//  - A cell is either empty (0xFFFFFFFF) or equal to a live dense entry.
//  - Removal is swap-and-pop; addresses are not stable across structural
//    changes. There are no tombstones in M8.
class SparseSet {
public:
    SparseSet() = default;
    virtual ~SparseSet() { release_pages(); }

    SparseSet(const SparseSet&) = delete;
    SparseSet& operator=(const SparseSet&) = delete;
    SparseSet(SparseSet&&) = delete;
    SparseSet& operator=(SparseSet&&) = delete;

    [[nodiscard]] bool contains(Entity entity) const noexcept {
        const usize index = entity_index(entity);
        const usize page_index = index >> kSparsePageShift;
        if (page_index >= pages_.size()) {
            return false;
        }
        const u32* page = pages_[page_index].get();
        if (page == nullptr) {
            return false;
        }
        const u32 cell = page[index & kSparsePageMask];
        if (cell == kSparseEmptyCell || cell_version(cell) != entity_version(entity)) {
            return false;
        }
        WHALE_ASSERT(entity_version(entity) != 0u, "generation 0 must never be stored");
        WHALE_ASSERT(cell_dense_index(cell) < dense_.size(), "sparse cell points past the dense array");
        WHALE_ASSERT(dense_[cell_dense_index(cell)] == entity, "sparse cell and dense array disagree");
        return true;
    }

    [[nodiscard]] usize size() const noexcept { return dense_.size(); }
    [[nodiscard]] bool empty() const noexcept { return dense_.empty(); }
    [[nodiscard]] const Entity* entities() const noexcept { return dense_.data(); }

    [[nodiscard]] Entity entity_at(usize slot) const {
        WHALE_ASSERT(slot < dense_.size(), "dense index out of range");
        return dense_[slot];
    }

    // Returns kNoSlot when the entity is absent or carries a stale generation.
    [[nodiscard]] usize index_of(Entity entity) const noexcept {
        const usize index = entity_index(entity);
        const usize page_index = index >> kSparsePageShift;
        if (page_index >= pages_.size()) {
            return kEntityNoIndex;
        }
        const u32* page = pages_[page_index].get();
        if (page == nullptr) {
            return kEntityNoIndex;
        }
        const u32 cell = page[index & kSparsePageMask];
        if (cell == kSparseEmptyCell || cell_version(cell) != entity_version(entity)) {
            return kEntityNoIndex;
        }
        return cell_dense_index(cell);
    }

    void reserve(usize capacity) { dense_.reserve(capacity); }

    // Swap-and-pop. The moved entity's cell is updated before the removed
    // cell is cleared; otherwise the moved payload would become invisible.
    bool remove(Entity entity) {
        const usize index = entity_index(entity);
        const usize page_index = index >> kSparsePageShift;
        if (page_index >= pages_.size()) {
            return false;
        }
        u32* page = pages_[page_index].get();
        if (page == nullptr) {
            return false;
        }
        u32& cell = page[index & kSparsePageMask];
        if (cell == kSparseEmptyCell || cell_version(cell) != entity_version(entity)) {
            return false;
        }

        const usize removed = cell_dense_index(cell);
        const usize last = dense_.size() - 1;
        WHALE_ASSERT(removed <= last, "dense index out of range");
        WHALE_ASSERT(dense_[removed] == entity, "sparse cell and dense array disagree");

        if (removed != last) {
            const Entity moved = dense_[last];
            dense_[removed] = moved;
            cell_at(entity_index(moved)) = pack_entity(static_cast<u32>(removed), entity_version(moved));
            swap_payload(removed, last);
        }

        pop_payload();
        dense_.pop_back();
        cell = kSparseEmptyCell;
        return true;
    }

    virtual void clear() {
        release_pages();
        dense_.clear();
    }

    // Registers the entity and default-constructs its payload. Used by
    // serialization, which resolves the pool from a runtime type id.
    virtual void* emplace_default(Entity entity) = 0;

    // Pointer to the payload at a dense slot, or nullptr for tag components.
    [[nodiscard]] virtual const void* raw_at(usize slot) const = 0;

    [[nodiscard]] const void* raw_of(Entity entity) const {
        const usize slot = index_of(entity);
        return slot == kEntityNoIndex ? nullptr : raw_at(slot);
    }

protected:
    [[nodiscard]] static u32 cell_dense_index(u32 cell) noexcept { return cell & kEntityIndexMask; }
    [[nodiscard]] static u32 cell_version(u32 cell) noexcept {
        return (cell >> kEntityIndexBits) & kEntityVersionMask;
    }

    void push_dense(Entity entity) {
        const usize slot = dense_.size();
        WHALE_ASSERT(slot <= kEntityMaxIndex, "dense array exceeds the entity index space");
        WHALE_ASSERT(entity_version(entity) != 0u, "cannot store an invalid generation");
        u32* page = assure_page(entity_index(entity));
        dense_.emplace_back(entity);
        page[entity_index(entity) & kSparsePageMask] =
            pack_entity(static_cast<u32>(slot), entity_version(entity));
    }

    // Undo push_dense after a failed payload construction.
    void rollback_dense(Entity entity) noexcept {
        cell_at(entity_index(entity)) = kSparseEmptyCell;
        dense_.pop_back();
    }

    [[nodiscard]] u32& cell_at(usize index) {
        u32* page = assure_page(index);
        return page[index & kSparsePageMask];
    }

    [[nodiscard]] u32* assure_page(usize index) {
        const usize page_index = index >> kSparsePageShift;
        if (page_index >= pages_.size()) {
            pages_.resize(page_index + 1);
        }
        std::unique_ptr<u32[]>& page = pages_[page_index];
        if (page == nullptr) {
            page = std::make_unique<u32[]>(kSparsePageSize);
            for (u32& cell : std::span<u32>(page.get(), kSparsePageSize)) {
                cell = kSparseEmptyCell;
            }
        }
        return page.get();
    }

    virtual void swap_payload(usize destination, usize source) = 0;
    virtual void pop_payload() = 0;

private:
    void release_pages() noexcept {
        for (std::unique_ptr<u32[]>& page : pages_) {
            page.reset();
        }
        pages_.clear();
    }

    Array<std::unique_ptr<u32[]>> pages_;
    Array<Entity> dense_;
};

template<typename T> class ComponentPool final : public SparseSet {
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "Component payloads must be nothrow move constructible");
    static_assert(std::is_nothrow_move_assignable_v<T>, "Component payloads must be nothrow move assignable");

public:
    static constexpr bool is_tag = std::is_empty_v<T>;

    template<typename... Args>
        requires(!is_tag)
    T& emplace(Entity entity, Args&&... args) {
        WHALE_ASSERT(entity_version(entity) != 0u, "cannot emplace on an invalid entity");
        WHALE_ASSERT(!contains(entity), "component already present");
        push_dense(entity);
        try {
            payload_.emplace_back(std::forward<Args>(args)...);
        } catch (...) {
            rollback_dense(entity);
            throw;
        }
        return payload_.back();
    }

    template<typename... Args>
        requires(is_tag)
    void emplace(Entity entity, Args&&...) {
        static_assert(sizeof...(Args) == 0, "tag components take no constructor arguments");
        WHALE_ASSERT(entity_version(entity) != 0u, "cannot emplace on an invalid entity");
        WHALE_ASSERT(!contains(entity), "component already present");
        push_dense(entity);
    }

    [[nodiscard]] T* try_get(Entity entity) {
        const usize slot = index_of(entity);
        return slot == kEntityNoIndex ? nullptr : &payload_[slot];
    }

    [[nodiscard]] const T* try_get(Entity entity) const {
        const usize slot = index_of(entity);
        return slot == kEntityNoIndex ? nullptr : &payload_[slot];
    }

    [[nodiscard]] T& get(Entity entity) {
        T* payload = try_get(entity);
        WHALE_ASSERT(payload != nullptr, "component not present");
        return *payload;
    }

    [[nodiscard]] const T& get(Entity entity) const {
        const T* payload = try_get(entity);
        WHALE_ASSERT(payload != nullptr, "component not present");
        return *payload;
    }

    [[nodiscard]] T* data() noexcept {
        if constexpr (is_tag) {
            return nullptr;
        } else {
            return payload_.data();
        }
    }

    template<typename Function> bool patch(Entity entity, Function&& function) {
        if constexpr (is_tag) {
            if (!contains(entity)) {
                return false;
            }
            function();
            return true;
        } else {
            T* payload = try_get(entity);
            if (payload == nullptr) {
                return false;
            }
            function(*payload);
            return true;
        }
    }

    void reserve(usize capacity) {
        SparseSet::reserve(capacity);
        if constexpr (!is_tag) {
            payload_.reserve(capacity);
        }
    }

    void clear() override {
        if constexpr (!is_tag) {
            payload_.clear();
        }
        SparseSet::clear();
    }

    void* emplace_default(Entity entity) override {
        if constexpr (is_tag) {
            emplace(entity);
            return nullptr;
        } else {
            return &emplace(entity);
        }
    }

    [[nodiscard]] const void* raw_at(usize slot) const override {
        if constexpr (is_tag) {
            (void)slot;
            return nullptr;
        } else {
            WHALE_ASSERT(slot < payload_.size(), "dense index out of range");
            return &payload_[slot];
        }
    }

private:
    void swap_payload(usize destination, usize source) override {
        if constexpr (!is_tag) {
            payload_[destination] = std::move(payload_[source]);
        } else {
            (void)destination;
            (void)source;
        }
    }

    void pop_payload() override {
        if constexpr (!is_tag) {
            payload_.pop_back();
        }
    }

    Array<T> payload_;
};

} // namespace whale
