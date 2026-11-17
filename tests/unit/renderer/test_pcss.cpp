#include "whale/renderer/Pcss.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::renderer;

namespace {

struct LookupState {
    f32 depth = 1.0f;
    u32 calls = 0;
    f32 last_x = 0.0f;
    f32 last_y = 0.0f;
};

f32 constant_lookup(void* user, f32 offset_x, f32 offset_y) {
    auto* state = static_cast<LookupState*>(user);
    ++state->calls;
    state->last_x = offset_x;
    state->last_y = offset_y;
    return state->depth;
}

PcssSettings enabled_settings() {
    PcssSettings settings;
    settings.enabled = true;
    settings.light_size = 0.5f;
    settings.max_penumbra = 32.0f;
    settings.blocker_samples = 16;
    settings.filter_samples = 16;
    return settings;
}

PcssQuery query(f32 receiver_depth, f32 texel_world = 0.1f) {
    PcssQuery value;
    value.receiver_depth = receiver_depth;
    value.texel_world_size = texel_world;
    value.depth_range = 1.0f;
    value.n_dot_l = 1.0f;
    value.mapped = true;
    return value;
}

} // namespace

TEST_CASE(pcss_full_shadow_returns_zero) {
    LookupState state;
    state.depth = 0.1f; // every blocker is between the receiver and the light

    const PcssResult result =
        pcss_shadow_cpu(query(0.8f), enabled_settings(), constant_lookup, &state);
    CHECK(result.blockers == 16);
    CHECK_NEAR(result.visibility, 0.0f, 1.0e-6f);
    CHECK(!result.lit);
}

TEST_CASE(pcss_fully_lit_returns_one) {
    LookupState state;
    state.depth = 1.0f; // no caster

    const PcssResult result =
        pcss_shadow_cpu(query(0.5f), enabled_settings(), constant_lookup, &state);
    CHECK(result.blockers == 0u);
    CHECK_NEAR(result.visibility, 1.0f, 1.0e-6f);
    CHECK(result.lit);
    // The blocker search still runs; it must not fall through to an uninitialized value.
    CHECK(state.calls == 16u);
}

TEST_CASE(pcss_penumbra_grows_with_receiver_blocker_distance) {
    LookupState state;
    state.depth = 0.2f; // fixed blocker plane

    const PcssSettings settings = enabled_settings();
    f32 previous = -1.0f;
    for (f32 receiver = 0.3f; receiver <= 0.75f; receiver += 0.05f) {
        const PcssResult result =
            pcss_shadow_cpu(query(receiver), settings, constant_lookup, &state);
        CHECK(result.blockers == settings.blocker_samples);
        CHECK(result.penumbra_texels >= previous);
        CHECK(result.penumbra_texels > previous);
        previous = result.penumbra_texels;
    }
    // Contact distance (receiver almost on the blocker) stays below one texel and uses the sharp
    // center comparison instead of a blurred filter.
    const PcssResult contact =
        pcss_shadow_cpu(query(0.2001f), settings, constant_lookup, &state);
    CHECK(contact.penumbra_texels < 1.0f);
}

TEST_CASE(pcss_sample_counts_are_clamped_and_deterministic) {
    LookupState state;
    state.depth = 0.2f;

    PcssSettings settings = enabled_settings();
    settings.blocker_samples = 4096;
    settings.filter_samples = 4096;
    const PcssResult result =
        pcss_shadow_cpu(query(0.9f), settings, constant_lookup, &state);
    CHECK(result.blockers == kPcssMaxSamples);
    CHECK(state.calls <= 2u * kPcssMaxSamples);

    // Zero samples still produce one deterministic center lookup rather than a divide by zero.
    settings.blocker_samples = 0;
    settings.filter_samples = 0;
    LookupState zero;
    zero.depth = 0.2f;
    const PcssResult first =
        pcss_shadow_cpu(query(0.9f), settings, constant_lookup, &zero);
    const PcssResult second =
        pcss_shadow_cpu(query(0.9f), settings, constant_lookup, &zero);
    CHECK(first.blockers == 1u);
    CHECK_NEAR(first.visibility, second.visibility, 0.0f);
    CHECK_NEAR(first.penumbra_texels, second.penumbra_texels, 0.0f);
    CHECK(std::isfinite(first.visibility));

    // The disk tap sequence is a pure function of index and count.
    for (u32 index = 0; index < kPcssMaxSamples; ++index) {
        const Vec2 a = pcss_tap(index, 8);
        const Vec2 b = pcss_tap(index, 8);
        CHECK_NEAR(a.x, b.x, 0.0f);
        CHECK_NEAR(a.y, b.y, 0.0f);
        CHECK(length_squared(a) <= 1.0f + 1.0e-6f);
    }
}

TEST_CASE(pcss_outside_or_unmapped_is_lit) {
    LookupState state;
    state.depth = 0.0f; // would be a hard shadow if sampled

    PcssQuery outside = query(0.9f);
    outside.mapped = false;
    const PcssResult result =
        pcss_shadow_cpu(outside, enabled_settings(), constant_lookup, &state);
    CHECK_NEAR(result.visibility, 1.0f, 0.0f);
    CHECK(result.lit);
    CHECK(state.calls == 0u);

    // No lookup at all also cannot manufacture a shadow.
    const PcssResult null_result =
        pcss_shadow_cpu(query(0.9f), enabled_settings(), nullptr, &state);
    CHECK_NEAR(null_result.visibility, 1.0f, 0.0f);
}

TEST_CASE(pcss_disabled_matches_the_old_hard_test) {
    PcssSettings settings = enabled_settings();
    settings.enabled = false;

    const f32 receivers[] = {0.2f, 0.5f, 0.75f, 0.95f};
    const f32 depths[] = {0.1f, 0.4f, 0.8f, 1.0f};
    for (const f32 receiver : receivers) {
        for (const f32 depth : depths) {
            LookupState state;
            state.depth = depth;
            const PcssResult result =
                pcss_shadow_cpu(query(receiver), settings, constant_lookup, &state);
            const f32 expected = pcss_hard_visibility(receiver, depth);
            CHECK_NEAR(result.visibility, expected, 0.0f);
            CHECK(state.calls == 1u);
            CHECK_NEAR(state.last_x, 0.0f, 0.0f);
            CHECK_NEAR(state.last_y, 0.0f, 0.0f);
        }
    }
}

TEST_CASE(pcss_degenerate_light_size_does_not_divide_by_zero) {
    LookupState state;
    state.depth = 0.0f;

    PcssSettings settings = enabled_settings();
    settings.light_size = 0.0f;
    PcssQuery degenerate = query(1.0f, 0.0f);
    degenerate.depth_range = 0.0f;
    degenerate.n_dot_l = 0.0f;

    const PcssResult result =
        pcss_shadow_cpu(degenerate, settings, constant_lookup, &state);
    CHECK(std::isfinite(result.visibility));
    CHECK(std::isfinite(result.penumbra_texels));
    CHECK(result.penumbra_texels >= 0.0f);
    // Degenerate softness collapses to the sharp center comparison.
    CHECK_NEAR(result.visibility, 0.0f, 1.0e-6f);

    // A zero blocker plane also terminates without producing infinity.
    LookupState zero_blocker;
    zero_blocker.depth = 0.0f;
    settings.light_size = 0.5f;
    const PcssResult zero_result =
        pcss_shadow_cpu(query(1.0f, 0.1f), settings, constant_lookup, &zero_blocker);
    CHECK(std::isfinite(zero_result.penumbra_texels));
    CHECK(zero_result.penumbra_texels <= settings.max_penumbra);
}

TEST_CASE(pcss_receiver_plane_bias_grows_at_grazing_angles) {
    const f32 facing = pcss_receiver_plane_bias(1.0f, 0.02f, 10.0f);
    const f32 grazing = pcss_receiver_plane_bias(0.1f, 0.02f, 10.0f);
    CHECK_NEAR(facing, 0.0f, 1.0e-7f);
    CHECK(grazing > facing);
    CHECK(std::isfinite(pcss_receiver_plane_bias(0.0f, 0.02f, 10.0f)));
    CHECK_NEAR(pcss_receiver_plane_bias(0.5f, 0.02f, 0.0f), 0.0f, 0.0f);
}
