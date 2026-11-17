#include "whale/fuzz/AllocationLimit.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>

// Sanitizer runtimes provide their own global new/delete interception. Defining
// replacements in the same link replaces the interceptors, so the deterministic
// byte budget is disabled for ASan builds; use --memory-limit-mb plus an OS
// limit there, or run the plain harness.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define WHALE_FUZZ_ASAN_BUILD 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(WHALE_FUZZ_ASAN_BUILD)
#define WHALE_FUZZ_ASAN_BUILD 1
#endif

#if !defined(WHALE_FUZZ_ASAN_BUILD)

namespace {

struct AllocationHeader {
    void* base = nullptr;
    std::size_t size = 0;
};

constexpr std::size_t kHeaderSize = sizeof(AllocationHeader);
constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();

std::atomic<std::size_t> g_limit{kNoLimit};
std::atomic<std::size_t> g_used{0};
std::atomic<std::size_t> g_peak{0};
std::atomic<bool> g_hit{false};

void note_peak(std::size_t used) {
    std::size_t peak = g_peak.load(std::memory_order_relaxed);
    while (used > peak && !g_peak.compare_exchange_weak(peak, used, std::memory_order_relaxed)) {
    }
}

void release(std::size_t size) {
    g_used.fetch_sub(size, std::memory_order_relaxed);
}

[[noreturn]] void deny() {
    g_hit.store(true, std::memory_order_relaxed);
    throw std::bad_alloc();
}

void* allocate(std::size_t size, std::size_t alignment, bool nothrow) {
    if (size == 0) {
        size = 1;
    }
    const std::size_t limit = g_limit.load(std::memory_order_relaxed);
    std::size_t used = g_used.load(std::memory_order_relaxed);
    for (;;) {
        if (limit != kNoLimit && (size > limit || used > limit - size)) {
            g_hit.store(true, std::memory_order_relaxed);
            if (nothrow) {
                return nullptr;
            }
            deny();
        }
        if (g_used.compare_exchange_weak(used, used + size, std::memory_order_relaxed)) {
            break;
        }
    }
    note_peak(used + size);

    if (alignment < alignof(AllocationHeader)) {
        alignment = alignof(AllocationHeader);
    }
    const std::size_t overhead = kHeaderSize + alignment - 1;
    if (size > std::numeric_limits<std::size_t>::max() - overhead) {
        release(size);
        if (nothrow) {
            return nullptr;
        }
        throw std::bad_alloc();
    }

    void* const raw = std::malloc(size + overhead);
    if (raw == nullptr) {
        release(size);
        if (nothrow) {
            return nullptr;
        }
        throw std::bad_alloc();
    }

    const auto start = reinterpret_cast<std::uintptr_t>(raw) + kHeaderSize;
    const auto aligned = (start + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
    auto* header = reinterpret_cast<AllocationHeader*>(aligned - kHeaderSize);
    header->base = raw;
    header->size = size;
    return reinterpret_cast<void*>(aligned);
}

void deallocate(void* pointer) noexcept {
    if (pointer == nullptr) {
        return;
    }
    auto* header = reinterpret_cast<AllocationHeader*>(static_cast<char*>(pointer) - kHeaderSize);
    release(header->size);
    std::free(header->base);
}

constexpr std::size_t kDefaultAlignment =
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
    __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
    alignof(std::max_align_t);
#endif

} // namespace

void* operator new(std::size_t size) {
    return allocate(size, kDefaultAlignment, false);
}

void* operator new[](std::size_t size) {
    return allocate(size, kDefaultAlignment, false);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return allocate(size, kDefaultAlignment, true);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return allocate(size, kDefaultAlignment, true);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment), false);
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment), false);
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return allocate(size, static_cast<std::size_t>(alignment), true);
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return allocate(size, static_cast<std::size_t>(alignment), true);
}

void operator delete(void* pointer) noexcept {
    deallocate(pointer);
}

void operator delete[](void* pointer) noexcept {
    deallocate(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    deallocate(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    deallocate(pointer);
}

void operator delete(void* pointer, std::align_val_t) noexcept {
    deallocate(pointer);
}

void operator delete[](void* pointer, std::align_val_t) noexcept {
    deallocate(pointer);
}

void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept {
    deallocate(pointer);
}

void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept {
    deallocate(pointer);
}

namespace whale::fuzz {

void set_allocation_limit(usize bytes) {
    g_limit.store(bytes == 0 ? kNoLimit : static_cast<std::size_t>(bytes), std::memory_order_relaxed);
}

usize allocation_limit() {
    const std::size_t limit = g_limit.load(std::memory_order_relaxed);
    return limit == kNoLimit ? 0 : limit;
}

bool allocation_limit_hit() {
    return g_hit.load(std::memory_order_relaxed);
}

void clear_allocation_limit_hit() {
    g_hit.store(false, std::memory_order_relaxed);
}

usize allocation_used() {
    return g_used.load(std::memory_order_relaxed);
}

usize allocation_peak() {
    return g_peak.load(std::memory_order_relaxed);
}

void reset_allocation_peak() {
    g_peak.store(g_used.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

} // namespace whale::fuzz

#else

namespace whale::fuzz {

void set_allocation_limit(usize) {}

usize allocation_limit() {
    return 0;
}

bool allocation_limit_hit() {
    return false;
}

void clear_allocation_limit_hit() {}

usize allocation_used() {
    return 0;
}

usize allocation_peak() {
    return 0;
}

void reset_allocation_peak() {}

} // namespace whale::fuzz

#endif
