#pragma once

#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>

#include "whale/core/Config.h"

namespace whale {

[[nodiscard]] constexpr bool is_power_of_two(usize value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr usize align_up(usize value, usize alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
}

// Bump allocator over a single contiguous block.
//
// - Allocation is O(1) and never frees individual objects.
// - reset() invalidates every allocation at once.
// - Intended for assets, per-frame scratch data, and short-lived tooling state.
// - Not thread-safe. One Arena belongs to one thread at a time.
class Arena {
public:
    explicit Arena(usize capacity, usize alignment = 64) : capacity_(capacity) {
        if (capacity == 0 || !is_power_of_two(alignment)) {
            throw std::invalid_argument("Arena requires non-zero capacity and power-of-two alignment");
        }
        if (capacity > std::numeric_limits<usize>::max() - alignment) {
            throw std::bad_alloc();
        }

        raw_ = std::malloc(capacity + alignment);
        if (raw_ == nullptr) {
            throw std::bad_alloc();
        }

        const auto address = reinterpret_cast<usize>(raw_);
        base_ = reinterpret_cast<std::byte*>(align_up(address, alignment));
        current_ = base_;
        end_ = base_ + capacity;
    }

    ~Arena() { std::free(raw_); }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    Arena(Arena&&) = delete;
    Arena& operator=(Arena&&) = delete;

    // Returns nullptr when the arena is exhausted. Callers that cannot continue should assert.
    [[nodiscard]] void* allocate(usize size, usize alignment = 16) noexcept {
        if (size == 0 || !is_power_of_two(alignment)) {
            return nullptr;
        }

        const auto address = reinterpret_cast<usize>(current_);
        const usize alignment_mask = alignment - 1;
        const usize padding = (alignment - (address & alignment_mask)) & alignment_mask;
        const usize available = static_cast<usize>(end_ - current_);
        if (padding > available || size > available - padding) {
            return nullptr;
        }

        auto* aligned = current_ + padding;
        current_ = aligned + size;
        return aligned;
    }

    template <typename T, typename... Args>
    [[nodiscard]] T* create(Args&&... args) {
        void* memory = allocate(sizeof(T), alignof(T));
        if (memory == nullptr) {
            return nullptr;
        }
        return ::new (memory) T(std::forward<Args>(args)...);
    }

    // Does not run destructors for objects created with create<T>().
    void reset() noexcept { current_ = base_; }

    [[nodiscard]] usize used() const noexcept {
        return static_cast<usize>(current_ - base_);
    }
    [[nodiscard]] usize capacity() const noexcept { return capacity_; }
    [[nodiscard]] usize remaining() const noexcept { return capacity_ - used(); }
    [[nodiscard]] bool owns(const void* pointer) const noexcept {
        const auto address = reinterpret_cast<usize>(pointer);
        return address >= reinterpret_cast<usize>(base_) && address < reinterpret_cast<usize>(end_);
    }

private:
    void* raw_ = nullptr;
    std::byte* base_ = nullptr;
    std::byte* current_ = nullptr;
    std::byte* end_ = nullptr;
    usize capacity_ = 0;
};

// Double-buffered arena for per-frame data.
//
// begin_frame() resets the older buffer and makes it current, so data allocated during the
// previous frame stays valid until the end of the current one. This is the minimum required
// for a render thread that consumes last frame's snapshot while the game thread writes the next.
//
// Not thread-safe. The owning thread calls begin_frame(); no other thread may allocate.
class FrameAllocator {
public:
    explicit FrameAllocator(usize per_frame_capacity, usize alignment = 64)
        : arenas_{Arena(per_frame_capacity, alignment), Arena(per_frame_capacity, alignment)} {}

    void begin_frame() noexcept {
        index_ ^= 1u;
        arenas_[index_].reset();
    }

    [[nodiscard]] void* allocate(usize size, usize alignment = 16) noexcept {
        return arenas_[index_].allocate(size, alignment);
    }

    template <typename T, typename... Args>
    [[nodiscard]] T* create(Args&&... args) {
        return arenas_[index_].create<T>(std::forward<Args>(args)...);
    }

    [[nodiscard]] usize used() const noexcept { return arenas_[index_].used(); }
    [[nodiscard]] usize capacity() const noexcept { return arenas_[index_].capacity(); }
    [[nodiscard]] Arena& current() noexcept { return arenas_[index_]; }

private:
    Arena arenas_[2];
    u32 index_ = 0;
};

} // namespace whale
