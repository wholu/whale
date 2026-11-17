#pragma once

#include "whale/audio/AudioTypes.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace whale {

// Single-producer/single-consumer bounded queue. The producer and consumer
// indices live on separate cache lines. Only trivially copyable payloads are
// allowed: the audio callback must never run a destructor or allocate.
template<typename T, usize Capacity>
    requires(Capacity > 0 && (Capacity & (Capacity - 1)) == 0)
class SpscRing {
public:
    static_assert(std::is_trivially_copyable_v<T>, "realtime ring payload must be trivially copyable");

    SpscRing() = default;
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    [[nodiscard]] static constexpr usize capacity() noexcept { return Capacity; }

    [[nodiscard]] usize size() const noexcept {
        const usize head = head_.load(std::memory_order_acquire);
        const usize tail = tail_.load(std::memory_order_acquire);
        return head - tail;
    }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] bool full() const noexcept { return size() == Capacity; }

    // Producer only.
    bool push(const T& value) noexcept {
        const usize head = head_.load(std::memory_order_relaxed);
        const usize tail = tail_.load(std::memory_order_acquire);
        if (head - tail >= Capacity) {
            return false;
        }
        slots_[head & kMask] = value;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer only.
    bool pop(T& value) noexcept {
        const usize tail = tail_.load(std::memory_order_relaxed);
        const usize head = head_.load(std::memory_order_acquire);
        if (tail == head) {
            return false;
        }
        value = slots_[tail & kMask];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    void clear_consumer() noexcept {
        const usize head = head_.load(std::memory_order_acquire);
        tail_.store(head, std::memory_order_release);
    }

private:
    static constexpr usize kMask = Capacity - 1;

    alignas(64) std::atomic<usize> head_{0};
    alignas(64) std::atomic<usize> tail_{0};
    alignas(64) std::array<T, Capacity> slots_{};
};

} // namespace whale
