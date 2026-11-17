#pragma once

#include <functional>
#include <type_traits>
#include <utility>
#include <vector>

#include "whale/core/Config.h"

namespace whale {

// Open-addressing hash map with linear probing.
//
// - Power-of-two capacity, load factor kept below 0.7.
// - Erase leaves a tombstone; tombstones are cleared on rehash.
// - Keys and values must be default constructible, copy/move assignable (M0 constraint).
// - Iteration order is unspecified and changes on rehash.
template <typename Key,
          typename Value,
          typename Hash = std::hash<Key>,
          typename Equal = std::equal_to<Key>>
class HashMap {
public:
    explicit HashMap(usize initial_capacity = 16) { rehash(round_up_power_of_two(initial_capacity)); }

    void clear() {
        for (Slot& slot : slots_) {
            slot = Slot{};
        }
        size_ = 0;
        tombstones_ = 0;
    }

    [[nodiscard]] usize size() const noexcept { return size_; }
    [[nodiscard]] usize capacity() const noexcept { return slots_.size(); }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    [[nodiscard]] bool contains(const Key& key) const { return find(key) != nullptr; }

    [[nodiscard]] Value* find(const Key& key) {
        const isize index = find_index(key);
        return index >= 0 ? &slots_[static_cast<usize>(index)].value : nullptr;
    }

    [[nodiscard]] const Value* find(const Key& key) const {
        const isize index = find_index(key);
        return index >= 0 ? &slots_[static_cast<usize>(index)].value : nullptr;
    }

    [[nodiscard]] Value& operator[](const Key& key) {
        if (Value* existing = find(key)) {
            return *existing;
        }
        ensure_capacity_for_insert();
        return insert_new(key, Value{});
    }

    void insert_or_assign(const Key& key, const Value& value) { insert_or_assign_impl(key, value); }
    void insert_or_assign(const Key& key, Value&& value) {
        insert_or_assign_impl(key, std::move(value));
    }

    bool erase(const Key& key) {
        const isize index = find_index(key);
        if (index < 0) {
            return false;
        }
        Slot& slot = slots_[static_cast<usize>(index)];
        slot.key = Key{};
        slot.value = Value{};
        slot.state = kTombstone;
        --size_;
        ++tombstones_;
        return true;
    }

    template <typename Function>
    void for_each(Function&& function) {
        for (Slot& slot : slots_) {
            if (slot.state == kUsed) {
                function(slot.key, slot.value);
            }
        }
    }

private:
    enum : u8 { kEmpty = 0, kUsed = 1, kTombstone = 2 };

    struct Slot {
        Key key{};
        Value value{};
        u8 state = kEmpty;
    };

    [[nodiscard]] static usize round_up_power_of_two(usize value) noexcept {
        usize result = 8;
        while (result < value) {
            result *= 2;
        }
        return result;
    }

    [[nodiscard]] usize home_index(const Key& key) const noexcept {
        const usize hash = static_cast<usize>(Hash{}(key));
        // fmix64-style finalizer: cheap and good enough for integer/pointer keys.
        const usize mixed = hash ^ (hash >> 33);
        return mixed & (slots_.size() - 1);
    }

    [[nodiscard]] isize find_index(const Key& key) const noexcept {
        if (slots_.empty()) {
            return -1;
        }
        const usize mask = slots_.size() - 1;
        usize index = home_index(key);
        for (usize probe = 0; probe < slots_.size(); ++probe) {
            const Slot& slot = slots_[index];
            if (slot.state == kEmpty) {
                return -1;
            }
            if (slot.state == kUsed && Equal{}(slot.key, key)) {
                return static_cast<isize>(index);
            }
            index = (index + 1) & mask;
        }
        return -1;
    }

    void ensure_capacity_for_insert() {
        if ((size_ + tombstones_ + 1) * 10 >= slots_.size() * 7) {
            rehash(slots_.size() * 2);
        }
    }

    template <typename V>
    void insert_or_assign_impl(const Key& key, V&& value) {
        if (Value* existing = find(key)) {
            *existing = std::forward<V>(value);
            return;
        }
        ensure_capacity_for_insert();
        Value& inserted = insert_new(key, std::forward<V>(value));
        (void)inserted;
    }

    template <typename V>
    Value& insert_new(const Key& key, V&& value) {
        const usize mask = slots_.size() - 1;
        usize index = home_index(key);
        isize tombstone = -1;

        for (usize probe = 0; probe < slots_.size(); ++probe) {
            Slot& slot = slots_[index];
            if (slot.state == kTombstone && tombstone < 0) {
                tombstone = static_cast<isize>(index);
            }
            if (slot.state == kEmpty) {
                const usize target = tombstone >= 0 ? static_cast<usize>(tombstone) : index;
                Slot& destination = slots_[target];
                destination.key = key;
                destination.value = std::forward<V>(value);
                destination.state = kUsed;
                ++size_;
                if (tombstone >= 0) {
                    --tombstones_;
                }
                return destination.value;
            }
            index = (index + 1) & mask;
        }

        // No empty slot (should be prevented by the load factor); grow and retry.
        rehash(slots_.size() * 2);
        return insert_new(key, std::forward<V>(value));
    }

    void rehash(usize new_capacity) {
        std::vector<Slot> old = std::move(slots_);
        slots_.clear();
        slots_.resize(new_capacity);
        size_ = 0;
        tombstones_ = 0;

        for (Slot& slot : old) {
            if (slot.state == kUsed) {
                insert_new(slot.key, std::move(slot.value));
            }
        }
    }

    std::vector<Slot> slots_;
    usize size_ = 0;
    usize tombstones_ = 0;
};

} // namespace whale
