#include "test_framework.h"
#include "whale/renderer/FirstPlanTracker.h"

using namespace whale;
using namespace whale::renderer;

TEST_CASE(renderer_first_plan_tracker_is_per_entry_not_global) {
    FirstPlanTracker tracker;
    // Two entries planned in the same frame: each is independently first.
    CHECK(tracker.plan(1u, 10u));
    CHECK(tracker.plan(2u, 10u));
    CHECK(!tracker.is_first_plan(1u, 10u));
    CHECK(!tracker.is_first_plan(2u, 10u));
    CHECK(tracker.tracked_entries() == 2u);

    // A second plan for entry 1 in the same frame is NOT first (global flag
    // would have said false for entry 2 too — the bug this pins down).
    CHECK(!tracker.plan(1u, 10u));
    CHECK(tracker.plan(2u, 11u)); // next frame -> first again
    CHECK(tracker.is_first_plan(1u, 11u));
}

TEST_CASE(renderer_first_plan_tracker_forget_and_clear) {
    FirstPlanTracker tracker;
    CHECK(tracker.plan(7u, 1u));
    CHECK(!tracker.plan(7u, 1u));
    tracker.forget(7u);
    CHECK(tracker.tracked_entries() == 0u);
    CHECK(tracker.plan(7u, 1u));
    tracker.clear();
    CHECK(tracker.tracked_entries() == 0u);
    CHECK(tracker.plan(7u, 1u));
}
