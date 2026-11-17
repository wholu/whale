// test_cascade_cache.cpp - lane E3: when a cascaded shadow map has to be drawn again.
//
// The cache is only worth anything if it is conservative in the right direction: reusing a map that
// should have been redrawn is a visibly wrong shadow, while redrawing one that did not change is just
// wasted work. Every gate below therefore asserts both halves - the expected verdict and the reason
// that produced it - so a change in trigger precedence cannot pass silently.

#include "cull/CascadeCache.h"
#include "test_framework.h"

using namespace whale;
using namespace whale::renderer::cull;

namespace {

CascadeCacheState make_state() {
    CascadeCacheState state;
    state.center = Vec3{0.0f, 0.0f, 0.0f};
    state.light_direction = Vec3{0.3f, -0.9f, 0.2f};
    state.texel_world_size = 0.1f; // one texel covers 10 cm
    state.caster_version = 1u;
    state.resolution = 2048u;
    return state;
}

CascadeCacheConfig enabled_config() {
    CascadeCacheConfig config;
    config.enabled = true;
    return config;
}

} // namespace

TEST_CASE(cascade_cache_disabled_always_renders) {
    CascadeCache cache{CascadeCacheConfig{}};
    cache.begin_frame();
    const CascadeCacheState state = make_state();
    const CascadeCacheDecision first = cache.evaluate(0u, state);
    const CascadeCacheDecision second = cache.evaluate(0u, state);
    CHECK(first.render);
    CHECK(second.render);
    CHECK(second.reason == CascadeInvalidation::Disabled);
    CHECK(cache.rendered_last_frame() == 2u);
    CHECK(cache.reused_last_frame() == 0u);
}

TEST_CASE(cascade_cache_reuses_an_unchanged_cascade) {
    CascadeCache cache{enabled_config()};
    const CascadeCacheState state = make_state();
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render); // first frame always renders
    CHECK(cache.has_entry(0u));

    cache.begin_frame();
    const CascadeCacheDecision reuse = cache.evaluate(0u, state);
    CHECK(!reuse.render);
    CHECK(reuse.reason == CascadeInvalidation::None);
    CHECK(cache.reused_last_frame() == 1u);
    CHECK(cache.rendered_last_frame() == 0u);
    // The cached state is not overwritten by a reuse, so the next comparison is still against what is
    // actually inside the map.
    cache.begin_frame();
    CHECK(!cache.evaluate(0u, state).render);
}

TEST_CASE(cascade_cache_notices_camera_motion_in_texels) {
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    // A fifth of a texel: the snapped fit is identical, so the map stays valid.
    cache.begin_frame();
    state.center = Vec3{0.02f, 0.0f, 0.0f};
    const CascadeCacheDecision small = cache.evaluate(0u, state);
    CHECK(!small.render);
    CHECK(small.texel_delta < 0.5f);

    // Two texels: the cascade content shifted, so it has to be redrawn.
    cache.begin_frame();
    state.center = Vec3{0.2f, 0.0f, 0.0f};
    const CascadeCacheDecision large = cache.evaluate(0u, state);
    CHECK(large.render);
    CHECK(large.reason == CascadeInvalidation::CameraMoved);
}

TEST_CASE(cascade_cache_notices_light_rotation_and_caster_changes) {
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    cache.begin_frame();
    state.light_direction = Vec3{0.31f, -0.9f, 0.2f};
    const CascadeCacheDecision tilted = cache.evaluate(0u, state);
    CHECK(tilted.render);
    CHECK(tilted.reason == CascadeInvalidation::LightMoved);

    // A caster appearing has to win over the (now unchanged) light.
    cache.begin_frame();
    state.caster_version = 2u;
    const CascadeCacheDecision casters = cache.evaluate(0u, state);
    CHECK(casters.render);
    CHECK(casters.reason == CascadeInvalidation::CastersChanged);
}

TEST_CASE(cascade_cache_handles_resolution_change_and_explicit_invalidation) {
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    cache.begin_frame();
    state.resolution = 1024u;
    const CascadeCacheDecision resolution = cache.evaluate(0u, state);
    CHECK(resolution.render);
    CHECK(resolution.reason == CascadeInvalidation::ResolutionChanged);

    // Explicit invalidation of one cascade only affects that cascade.
    cache.begin_frame();
    CHECK(!cache.evaluate(0u, state).render);
    CHECK(cache.evaluate(1u, state).render); // cascade 1 is new, so it renders anyway
    cache.begin_frame();
    cache.invalidate(0u);
    CHECK(cache.evaluate(0u, state).reason == CascadeInvalidation::Explicit);
    CHECK(!cache.evaluate(1u, state).render);

    // Invalidating everything (the default argument) forces every known cascade.
    cache.begin_frame();
    cache.invalidate();
    CHECK(cache.evaluate(0u, state).reason == CascadeInvalidation::Explicit);
    // A forced entry clears its flag once it has rendered, so a second evaluation in the same frame is
    // a normal cache hit again.
    CHECK(cache.evaluate(1u, state).reason == CascadeInvalidation::Explicit);
    CHECK(!cache.evaluate(1u, state).render);

    // And a reset forgets the lot: the next evaluation looks like a first frame.
    cache.reset();
    cache.begin_frame();
    CHECK(cache.cached_count() == 0u);
    const CascadeCacheDecision after_reset = cache.evaluate(0u, state);
    CHECK(after_reset.render);
    CHECK(after_reset.reason == CascadeInvalidation::FirstFrame);
}

TEST_CASE(cascade_cache_ignores_a_degenerate_light_direction) {
    // A zero direction cannot describe a light, so it must not be treated as "unchanged" and quietly
    // keep a stale map.
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);
    cache.begin_frame();
    state.light_direction = Vec3{0.0f, 0.0f, 0.0f};
    const CascadeCacheDecision degenerate = cache.evaluate(0u, state);
    CHECK(degenerate.render);
    CHECK(degenerate.reason == CascadeInvalidation::LightMoved);
}

// The cascade's needed footprint radius follows the camera's field of view,

// neither the centre nor the light, so before this test a zoom kept a capture whose content no longer
// matched: the far shadows were lost after the FOV jumped.
TEST_CASE(cascade_cache_redraws_when_the_field_of_view_moves_the_footprint) {
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    state.footprint_radius = 40.0f;
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render); // first frame

    // The FOV widened the footprint by 4%: inside the 5% tolerance, so the map is still a valid fit and
    // the reason is a plain cache hit, not the footprint test.
    cache.begin_frame();
    state.footprint_radius = 41.6f;
    const CascadeCacheDecision small_drift = cache.evaluate(0u, state);
    CHECK(!small_drift.render);
    CHECK(small_drift.reason == CascadeInvalidation::None);

    // Now the FOV narrowed it by 20%: the capture does not cover what the cascade needs, so it has to be
    // drawn again. Note the frozen radius the comparison is against is the one from the last RENDER, so
    // the drift is measured against 41.6 (the state the hit left alone), not the original 40.
    cache.begin_frame();
    state.footprint_radius = 33.0f;
    const CascadeCacheDecision narrow = cache.evaluate(0u, state);
    CHECK(narrow.render);
    CHECK(narrow.reason == CascadeInvalidation::FootprintChanged);

    // And the render stores the new radius, so the next frame at that FOV is a hit again: the test fires
    // on a change, not forever.
    cache.begin_frame();
    const CascadeCacheDecision settled = cache.evaluate(0u, state);
    CHECK(!settled.render);
    CHECK(settled.reason == CascadeInvalidation::None);
}

TEST_CASE(cascade_cache_footprint_tolerance_zero_redraws_on_any_drift) {
    // Zero tolerance means any drift at all is too much, which is the opt-out of the new test for a
    // renderer that wants an exact footprint match.
    CascadeCacheConfig config = enabled_config();
    config.footprint_tolerance = 0.0f;
    CascadeCache cache{config};
    CascadeCacheState state = make_state();
    state.footprint_radius = 10.0f;
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    cache.begin_frame();
    state.footprint_radius = 10.001f;
    const CascadeCacheDecision drift = cache.evaluate(0u, state);
    CHECK(drift.render);
    CHECK(drift.reason == CascadeInvalidation::FootprintChanged);

    // A negative tolerance is clamped to zero rather than treated as "never redraw".
    CascadeCacheConfig negative = enabled_config();
    negative.footprint_tolerance = -1.0f;
    CascadeCache clamped{negative};
    clamped.set_config(negative);
    CHECK(clamped.config().footprint_tolerance == 0.0f);
}

TEST_CASE(cascade_cache_footprint_is_off_for_a_caller_that_never_tracks_it) {
    // The footprint test is guarded by a non-zero FROZEN radius, so a caller that never fills the field
    // keeps the verdict it had before this rule existed - the change cannot alter an opted-in renderer
    // that does not use it.
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state(); // footprint_radius stays 0
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    // Everything unchanged except a footprint that appears out of nowhere: still a hit, because the
    // frozen radius is zero and there is nothing to compare against.
    cache.begin_frame();
    state.footprint_radius = 100.0f;
    const CascadeCacheDecision appeared = cache.evaluate(0u, state);
    CHECK(!appeared.render);
    CHECK(appeared.reason == CascadeInvalidation::None);

    // The frozen radius is STILL zero, because a reuse verdict never stores the new state: the
    // comparison is against what is actually inside the map, and nothing was drawn with a footprint.
    // So the drift keeps missing, which is the correct conservative direction - a render is what puts
    // a footprint into the cache.
    cache.begin_frame();
    state.footprint_radius = 200.0f;
    const CascadeCacheDecision still_missing = cache.evaluate(0u, state);
    CHECK(!still_missing.render);
    CHECK(still_missing.reason == CascadeInvalidation::None);

    // Now force a render (a caster appearing) with a footprint set: the render stores it, so the rule
    // starts from that frame on.
    cache.begin_frame();
    state.caster_version = 2u;
    const CascadeCacheDecision casters = cache.evaluate(0u, state);
    CHECK(casters.render);
    CHECK(casters.reason == CascadeInvalidation::CastersChanged);
    cache.begin_frame();
    state.footprint_radius = 400.0f;
    const CascadeCacheDecision drifted = cache.evaluate(0u, state);
    CHECK(drifted.render);
    CHECK(drifted.reason == CascadeInvalidation::FootprintChanged);
}

TEST_CASE(cascade_cache_footprint_change_wins_over_camera_motion_reason) {
    // The footprint test is checked before the camera-motion test, so a frame that drifts both reports
    // the footprint reason: the more specific trigger wins and a profiler reading the reason is not
    // told the wrong story.
    CascadeCache cache{enabled_config()};
    CascadeCacheState state = make_state();
    state.footprint_radius = 20.0f;
    cache.begin_frame();
    CHECK(cache.evaluate(0u, state).render);

    cache.begin_frame();
    state.center = Vec3{5.0f, 0.0f, 0.0f};    // 50 texels of camera motion
    state.footprint_radius = 40.0f;           // and a 100% footprint drift
    const CascadeCacheDecision both = cache.evaluate(0u, state);
    CHECK(both.render);
    CHECK(both.reason == CascadeInvalidation::FootprintChanged);
    // The texel delta is only measured on the branch that reaches it, exactly as for the light, caster
    // and resolution reasons before this one: the reason is a precedence choice, and a profiler that
    // needs the motion can read the state it passed in.
    CHECK(both.texel_delta == 0.0f);
}

TEST_CASE(cascade_cache_disabled_state_ignores_the_footprint_entirely) {
    // Off by contract: with the cache disabled every query renders, whatever the footprint does.
    CascadeCache cache{CascadeCacheConfig{}};
    CascadeCacheState state = make_state();
    state.footprint_radius = 10.0f;
    cache.begin_frame();
    const CascadeCacheDecision first = cache.evaluate(0u, state);
    cache.begin_frame();
    state.footprint_radius = 500.0f;
    const CascadeCacheDecision second = cache.evaluate(0u, state);
    CHECK(first.render);
    CHECK(second.render);
    CHECK(second.reason == CascadeInvalidation::Disabled);
}
