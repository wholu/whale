#include "test_framework.h"
#include "whale/core/DeterministicRng.h"

#include <cmath>
#include <vector>

using namespace whale;

TEST_CASE(core_deterministic_rng_is_reproducible_and_snapshottable) {
    // Same seed yields the same stream; the mixer is not std-lib dependent.
    DeterministicRng first(12345u);
    DeterministicRng second(12345u);
    std::vector<u64> a;
    std::vector<u64> b;
    for (int i = 0; i < 32; ++i) {
        a.push_back(first.next_u64());
        b.push_back(second.next_u64());
    }
    CHECK(a == b);

    // A zero seed is mapped to 1 rather than collapsing to a constant stream.
    DeterministicRng zero(0u);
    CHECK(zero.state() == 1u);
    const u64 z0 = zero.next_u64();
    DeterministicRng one(1u);
    CHECK(z0 == one.next_u64());
}

TEST_CASE(core_deterministic_rng_snapshot_restore_replays_exactly) {
    DeterministicRng rng(987654321u);
    for (int i = 0; i < 7; ++i) {
        (void)rng.next_u64();
    }
    const u64 saved = rng.snapshot();

    std::vector<u64> expected;
    for (int i = 0; i < 24; ++i) {
        expected.push_back(rng.next_u64());
    }
    const u64 final_state = rng.state();

    // Rewind and replay from the captured checkpoint.
    rng.restore(saved);
    CHECK(rng.state() == saved);
    for (u64 value : expected) {
        CHECK(rng.next_u64() == value);
    }
    CHECK(rng.state() == final_state);
}

TEST_CASE(core_deterministic_rng_ranges_and_streams_are_bounded) {
    DeterministicRng rng(42u);
    bool saw_low = false;
    bool saw_high = false;
    for (int i = 0; i < 4096; ++i) {
        const f64 value = rng.next_f64();
        CHECK(value >= 0.0);
        CHECK(value < 1.0);
        const u32 roll = rng.next_range(3u, 7u);
        CHECK(roll >= 3u);
        CHECK(roll <= 7u);
        saw_low = saw_low || roll == 3u;
        saw_high = saw_high || roll == 7u;
    }
    CHECK(saw_low);
    CHECK(saw_high);
    CHECK(rng.next_range(9u, 9u) == 9u);
    CHECK(rng.next_range(9u, 2u) == 9u);

    const DeterministicRng child_a = DeterministicRng::fork(1u);
    const DeterministicRng child_b = DeterministicRng::fork(2u);
    CHECK(child_a.state() != child_b.state());
    // Fork is deterministic for a given tag.
    CHECK(DeterministicRng::fork(1u).state() == child_a.state());
}
