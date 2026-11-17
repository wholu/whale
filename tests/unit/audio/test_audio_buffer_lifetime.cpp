#include "test_framework.h"
#include "whale/audio/AudioBufferLifetime.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::audio;

TEST_CASE(audio_buffer_lifetime_disabled_recycles_immediately) {
    AudioBufferLifetimeGuard guard(false);
    auto row = guard.acquire(4u);
    CHECK(row.size() == 4u);
    guard.recycle(std::move(row));
    CHECK(guard.free_count() == 1u);
    CHECK(guard.poisoned_count() == 0u);
    // A reused row is zeroed, not poisoned.
    const auto reused = guard.acquire(4u);
    CHECK(reused.size() == 4u);
    for (f32 sample : reused) {
        CHECK_NEAR(sample, 0.0, 1.0e-9);
    }
}

TEST_CASE(audio_buffer_lifetime_poison_is_a_quiet_nan_with_payload) {
    const f32 poison = audio_poison_nan();
    CHECK(std::isnan(poison));
    u32 bits = 0;
    std::memcpy(&bits, &poison, sizeof(bits));
    CHECK(bits == 0x7FC0DEADu);
}

TEST_CASE(audio_buffer_lifetime_poisoned_rows_survive_one_sweep) {
    AudioBufferLifetimeGuard guard(true);
    {
        auto row = guard.acquire(8u);
        for (f32& sample : row) {
            sample = 0.5f;
        }
        guard.recycle(std::move(row));
    }
    CHECK(guard.poisoned_count() == 1u);
    CHECK(guard.free_count() == 0u);
    guard.sweep();
    // Still held through the next block: a stale pointer reads NaN, not freed memory.
    CHECK(guard.poisoned_count() == 1u);
    guard.sweep();
    CHECK(guard.poisoned_count() == 0u);
    // Poisoned rows are never returned to the free list.
    CHECK(guard.free_count() == 0u);
    CHECK(guard.acquire(8u).size() == 8u);
}

TEST_CASE(audio_buffer_lifetime_toggle_is_safe) {
    AudioBufferLifetimeGuard guard(false);
    guard.recycle(std::vector<f32>(4u, 1.0f));
    CHECK(guard.free_count() == 1u);
    guard.set_enabled(true);
    CHECK(guard.enabled());
    guard.recycle(std::vector<f32>(4u, 1.0f));
    CHECK(guard.poisoned_count() == 1u);
    guard.set_enabled(false);
    guard.sweep(); // no-op while disabled
    CHECK(guard.poisoned_count() == 1u);
}
