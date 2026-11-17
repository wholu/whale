#include <stdexcept>

#include "whale/core/Memory.h"
#include "test_framework.h"

using namespace whale;

TEST_CASE(arena_alignment_and_allocation) {
    Arena arena(1024, 64);
    CHECK(arena.used() == 0);
    CHECK(arena.capacity() == 1024);

    void* first = arena.allocate(16, 16);
    REQUIRE(first != nullptr);
    CHECK(reinterpret_cast<usize>(first) % 16 == 0);
    CHECK(arena.used() >= 16);

    auto* value = arena.create<int>(42);
    REQUIRE(value != nullptr);
    CHECK(*value == 42);
    CHECK(arena.owns(value));

    arena.reset();
    CHECK(arena.used() == 0);

    void* after_reset = arena.allocate(32, 32);
    REQUIRE(after_reset != nullptr);
    CHECK(reinterpret_cast<usize>(after_reset) % 32 == 0);
}

TEST_CASE(arena_overflow_returns_null) {
    Arena arena(128, 16);
    CHECK(arena.allocate(64, 16) != nullptr);
    CHECK(arena.allocate(64, 16) != nullptr);
    CHECK(arena.allocate(64, 16) == nullptr);
}

TEST_CASE(frame_allocator_double_buffers) {
    FrameAllocator frames(256, 64);

    frames.begin_frame();
    auto* first = frames.create<int>(1);
    REQUIRE(first != nullptr);
    CHECK(*first == 1);
    const usize first_used = frames.used();
    CHECK(first_used > 0);

    frames.begin_frame();
    auto* second = frames.create<int>(2);
    REQUIRE(second != nullptr);
    CHECK(*second == 2);
    CHECK(first != second);
    CHECK(frames.used() > 0);
}

TEST_CASE(arena_rejects_invalid_alignment) {
    Arena arena(128, 16);
    CHECK(arena.allocate(16, 0) == nullptr);
    CHECK(arena.allocate(16, 3) == nullptr);

    bool threw = false;
    try {
        Arena invalid(64, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

TEST_CASE(alignment_helpers) {
    CHECK(is_power_of_two(1));
    CHECK(is_power_of_two(64));
    CHECK(!is_power_of_two(0));
    CHECK(!is_power_of_two(3));
    CHECK(align_up(17, 16) == 32);
    CHECK(align_up(16, 16) == 16);
}
