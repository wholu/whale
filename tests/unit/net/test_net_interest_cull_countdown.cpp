// Per-connection cull countdown, keyed by stable NetId so a destroyed object's
// holdover cannot leak into a new object that reuses the same dense slot.
//
// Iris NetObjectGridFilter,
// TestGridFilter.cpp:422-423): an object stays relevant for
// FrameCountBeforeCulling frames after leaving the cull distance, and the frame
// it was last in range counts as frame one

#include "whale/net/NetInterest.h"

#include "test_framework.h"

#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

} // namespace

TEST_CASE(net_interest_cull_countdown_holds_for_n_frames_including_last_in_range) {
    InterestSettings settings;
    settings.radius = 50.0f;
    settings.leave_radius = 60.0f;
    settings.frames_before_cull = 3u;

    InterestCullTracker tracker;
    tracker.configure(settings); // opt in through the session-level config
    CHECK(tracker.frames_before_cull() == 3u);

    const NetId id(1u, 1u);
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);

    // Frame 0: the entity is in range (distance == radius). This is the last
    // in-range frame and counts as frame one of the holdover.
    const InterestEntity in_range{id, Vec3(50.0f, 0.0f, 0.0f)};
    CHECK(interest_relevant(in_range, view, settings, /*known=*/true, false, false, tracker));
    CHECK(tracker.countdown(id) == 3u);
    CHECK(tracker.is_present(id));

    // The view moves far past the leave radius in one step.
    view.position = Vec3(-200.0f, 0.0f, 0.0f); // distance = 250 > leave_radius
    const InterestEntity out_of_range{id, Vec3(50.0f, 0.0f, 0.0f)};
    // The v1 spatial predicate culls immediately without a tracker.
    CHECK(!interest_relevant(out_of_range, view, settings, true, false, false));
    CHECK(tracker.countdown(id) == 3u);

    // Frame 1: still relevant, countdown 2.
    tracker.note_tick();
    CHECK(tracker.countdown(id) == 2u);
    CHECK(interest_relevant(out_of_range, view, settings, true, false, false, tracker));
    CHECK(!tracker.is_present(id));
    CHECK(tracker.was_present_last_tick(id));

    // Frame 2: still relevant, countdown 1.
    tracker.note_tick();
    CHECK(tracker.countdown(id) == 1u);
    CHECK(interest_relevant(out_of_range, view, settings, true, false, false, tracker));

    // Frame 3: countdown expired, culled. Frames 0,1,2 were relevant (three),
    // frame 3 is the first culled frame - the in-range frame was counted.
    tracker.note_tick();
    CHECK(tracker.countdown(id) == 0u);
    CHECK(!interest_relevant(out_of_range, view, settings, true, false, false, tracker));
    CHECK(tracker.active_countdowns() == 0u);
}

TEST_CASE(net_interest_cull_countdown_does_not_survive_index_reuse) {
    InterestSettings settings;
    settings.radius = 50.0f;
    settings.leave_radius = 60.0f;

    InterestCullTracker tracker;
    tracker.set_frames_before_cull(3u);
    CHECK(tracker.frames_before_cull() == 3u);

    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    const NetId a(1u, 1u);

    // A is in dense slot 1, is in range, then leaves with a live countdown.
    const InterestEntity a_in{a, Vec3(50.0f, 0.0f, 0.0f)};
    CHECK(interest_relevant(a_in, view, settings, /*known=*/true, false, false, tracker));
    view.position = Vec3(-200.0f, 0.0f, 0.0f);
    const InterestEntity a_out{a, Vec3(50.0f, 0.0f, 0.0f)};
    tracker.note_tick();
    CHECK(interest_relevant(a_out, view, settings, true, false, false, tracker));
    CHECK(tracker.countdown(a) == 2u);

    // B is spawned into the *same* dense slot but a new generation. Because the
    // countdown is keyed by the stable NetId (slot + generation), B cannot
    // inherit A's remaining frames even before any explicit cleanup.
    const NetId b(1u, 2u);
    const InterestEntity b_out{b, Vec3(50.0f, 0.0f, 0.0f)};
    CHECK(b.slot == a.slot);
    CHECK(b.generation != a.generation);
    CHECK(!interest_relevant(b_out, view, settings, true, false, false, tracker));
    CHECK(tracker.countdown(b) == 0u);
    // A's countdown is untouched by the unrelated B query.
    CHECK(tracker.countdown(a) == 2u);

    // A is destroyed and the owner clears its stable id. A re-add with the
    // identical NetId must also start from zero.
    tracker.forget(a);
    CHECK(tracker.countdown(a) == 0u);
    CHECK(tracker.active_countdowns() == 0u);
    tracker.note_tick(); // would have ticked A's stale countdown had it survived
    CHECK(!interest_relevant(a_out, view, settings, true, false, false, tracker));
    CHECK(tracker.countdown(a) == 0u);
}

TEST_CASE(net_interest_cull_countdown_off_matches_spatial_only) {
    InterestSettings settings;
    settings.radius = 50.0f;
    settings.leave_radius = 60.0f;
    // frames_before_cull stays at its default 0.

    InterestCullTracker tracker; // default 0 as well
    CHECK(tracker.frames_before_cull() == 0u);

    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    const std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(10.0f, 0.0f, 0.0f)},  // inside radius
        InterestEntity{NetId(2u, 1u), Vec3(55.0f, 0.0f, 0.0f)},  // known, inside leave radius
        InterestEntity{NetId(3u, 1u), Vec3(500.0f, 0.0f, 0.0f)}, // far outside
    };

    // Across several ticks the tracker-owning call agrees with the pure spatial
    // call, and never accumulates any holdover state.
    for (u32 frame = 0u; frame < 5u; ++frame) {
        if (frame > 0u) {
            tracker.note_tick();
        }
        for (const InterestEntity& entity : entities) {
            CHECK(interest_relevant(entity, view, settings, /*known=*/true, false, false, tracker) ==
                  interest_relevant(entity, view, settings, true, false, false));
        }
    }
    CHECK(tracker.active_countdowns() == 0u);
    CHECK(tracker.frame_token() == 4u);

    // Setting the session field alone does not change any spatial-only entry
    // point: grid and brute force ignore it unless a tracker opts in.
    settings.frames_before_cull = 3u;
    InterestGrid grid;
    grid.rebuild(entities, settings);
    std::vector<NetId> from_grid;
    grid.query(view, settings, from_grid);
    const std::vector<NetId> brute = interest_query_bruteforce(entities, view, settings);
    CHECK(from_grid == brute);
    CHECK(from_grid == std::vector<NetId>{NetId(1u, 1u)});

    // An unconfigured tracker remains inert even when the session field is set.
    CHECK(interest_relevant(entities[2], view, settings, true, false, false, tracker) ==
          interest_relevant(entities[2], view, settings, true, false, false));
}
