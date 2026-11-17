#include "test_framework.h"
#include "whale/audio/PendingReleaseSlotPool.h"

using namespace whale;
using namespace whale::audio;

TEST_CASE(audio_pending_release_slot_pool_guards_same_frame_reallocation) {
    PendingReleaseSlotPool pool(4u, true);
    const i32 first = pool.allocate();
    REQUIRE(first == 0);
    pool.free_slot(first);
    CHECK(!pool.is_allocated(first));
    CHECK(pool.is_release_pending(first));

    // A same-frame allocation must NOT get the slot whose release is queued.
    const i32 second = pool.allocate();
    REQUIRE(second >= 0);
    CHECK(second != first);
    CHECK(pool.is_allocated(second));

    // Running the stale release against the new slot must be harmless.
    pool.complete_release(first);
    CHECK(!pool.is_release_pending(first));
    CHECK(pool.is_allocated(second)); // new allocation survived
}

TEST_CASE(audio_pending_release_slot_pool_reuses_after_release_completes) {
    PendingReleaseSlotPool pool(1u, true);
    const i32 slot = pool.allocate();
    REQUIRE(slot == 0);
    pool.free_slot(slot);
    CHECK(pool.allocate() == -1); // still pending
    CHECK(pool.allocation_failures() == 1u);
    pool.complete_release(slot);
    CHECK(pool.releases_completed() == 1u);
    CHECK(pool.allocate() == 0); // reusable now
}

TEST_CASE(audio_pending_release_slot_pool_disabled_keeps_legacy_behavior) {
    PendingReleaseSlotPool pool(1u, false);
    CHECK(pool.allocate() == 0);
    pool.free_slot(0);
    CHECK(!pool.is_release_pending(0));
    CHECK(pool.allocate() == 0); // immediate reuse, v1 semantics
    pool.complete_release(0);    // harmless
    CHECK(pool.releases_completed() == 0u);
}

TEST_CASE(audio_pending_release_slot_pool_rejects_bad_slots) {
    PendingReleaseSlotPool pool(2u, true);
    CHECK(!pool.valid(-1));
    CHECK(!pool.valid(2));
    pool.free_slot(-1);
    pool.free_slot(99);
    pool.complete_release(-1);
    pool.complete_release(99);
    CHECK(pool.allocated_count() == 0u);
    const i32 slot = pool.allocate();
    REQUIRE(slot == 0);
    pool.free_slot(slot);
    pool.free_slot(slot); // double free is a no-op
    CHECK(pool.allocated_count() == 0u);
}
