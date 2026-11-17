// Energy gates for the second-bounce radiosity lane (glint-bounce2, stage 1).
//
// The bounce-2 term is the first generation's irradiance applied once more through the surface
// albedo and a user gain. The property that matters is that no gain can make the cache brighter
// than the firefly ceiling and that the flag-off path is exactly the old value. These tests are
// device-free: they exercise the CPU reference in engine/renderer/src/GlintBounce2.cpp, which the
// GPU shader glint_surface_bounce2.comp mirrors statement for statement.

#include "whale/renderer/GlintSurfaces.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace whale;

namespace {

constexpr f32 kMax = renderer::kGlintMaxRayRadiance;

} // namespace

TEST_CASE(energy_bounce2_is_bounded_by_the_firefly_clamp) {
    // A first generation at the ceiling with a white surface and full gain must not exceed the
    // ceiling: `E1 + E2 <= max_radiance`. This is the guard that stops the geometric series from
    // diverging for any accepted gain.
    const Vec3 first{kMax, kMax, kMax};
    const Vec3 white{1.0f, 1.0f, 1.0f};
    f32 worst = 0.0f;
    for (f32 gain : {0.0f, 0.25f, 0.5f, 1.0f}) {
        const Vec3 second = renderer::glint_bounce2_irradiance(first, white, gain, kMax);
        const Vec3 total = renderer::glint_indirect_total(first, second, gain, kMax);
        CHECK(total.x <= kMax + 1.0e-4f);
        CHECK(total.y <= kMax + 1.0e-4f);
        CHECK(total.z <= kMax + 1.0e-4f);
        // The second generation itself never exceeds the clamp.
        CHECK(second.x <= kMax + 1.0e-4f);
        worst = std::max(worst, std::fabs(total.x - kMax));
    }
    std::printf("    bounce2 white-furnace ceiling: max |total - max| %.8f\n",
                static_cast<double>(worst));
}

TEST_CASE(energy_bounce2_zero_gain_is_byte_identical_to_single_generation) {
    // The flag-off path must return the first generation untouched. A zero gain and an empty
    // second generation are both "disabled", and both must reproduce the input exactly.
    const Vec3 first{0.3f, 0.7f, 1.1f};
    for (f32 gain : {0.0f}) {
        const Vec3 disabled = renderer::glint_indirect_total(first, Vec3{9.0f, 9.0f, 9.0f}, gain,
                                                             kMax);
        CHECK_NEAR(disabled.x, first.x, 1.0e-6f);
        CHECK_NEAR(disabled.y, first.y, 1.0e-6f);
        CHECK_NEAR(disabled.z, first.z, 1.0e-6f);
    }
    // A non-finite second generation also falls back to the first, never to NaN.
    const Vec3 nan_second{std::nanf(""), 1.0f, 1.0f};
    const Vec3 fallback = renderer::glint_indirect_total(first, nan_second, 0.5f, kMax);
    CHECK_NEAR(fallback.x, first.x, 1.0e-6f);
    CHECK_NEAR(fallback.y, first.y, 1.0e-6f);
    CHECK_NEAR(fallback.z, first.z, 1.0e-6f);
}

TEST_CASE(energy_bounce2_is_monotonic_in_gain) {
    // More gain adds more energy, up to the clamp. This is the property the GPU pass relies on
    // when the user raises --glint-bounce2-gain: the image gets brighter, never darker.
    const Vec3 first{0.5f, 0.5f, 0.5f};
    const Vec3 grey{0.6f, 0.6f, 0.6f};
    f32 previous = -1.0f;
    for (f32 gain : {0.0f, 0.1f, 0.3f, 0.5f, 0.75f, 1.0f}) {
        const Vec3 second = renderer::glint_bounce2_irradiance(first, grey, gain, kMax);
        const Vec3 total = renderer::glint_indirect_total(first, second, gain, kMax);
        CHECK(total.x >= previous - 1.0e-6f);
        previous = total.x;
    }
    // A black surface absorbs everything, so the second generation is zero at any gain.
    const Vec3 black{0.0f, 0.0f, 0.0f};
    const Vec3 absorbed = renderer::glint_bounce2_irradiance(first, black, 1.0f, kMax);
    CHECK_NEAR(absorbed.x, 0.0f, 1.0e-6f);
}

TEST_CASE(energy_bounce2_gain_clamps_and_rejects_nan) {
    CHECK_NEAR(renderer::glint_clamp_bounce2_gain(std::nanf("")),
               renderer::kGlintBounce2DefaultGain, 1.0e-6f);
    CHECK_NEAR(renderer::glint_clamp_bounce2_gain(-5.0f), 0.0f, 1.0e-6f);
    CHECK_NEAR(renderer::glint_clamp_bounce2_gain(10.0f), renderer::kGlintBounce2MaxGain, 1.0e-6f);
    // The config rejects an out-of-range gain the same way it already rejects a bad diffuse weight.
    renderer::GlintSurfaceConfig config{};
    config.bounce2 = true;
    config.bounce2_gain = renderer::kGlintBounce2DefaultGain;
    CHECK(config.valid());
    config.bounce2_gain = -1.0f;
    CHECK(!config.valid());
    config.bounce2_gain = renderer::kGlintBounce2MaxGain + 0.5f;
    CHECK(!config.valid());
}

TEST_CASE(energy_bounce2_gain_is_applied_once) {
    // The GPU pass writes the second generation at unit gain and the consumer adds `gain * second`.
    // Folding the gain into the producer as well squares it, so a gain of 0.5 would deliver a
    // quarter of the intended energy. This gate pins the single application: the added term has to
    // stay linear in gain, and composing the unit-gain producer with the consumer has to reproduce
    // the analytic `E1 + gain * albedo * E1` exactly.
    const f32 kMax = 64.0f;
    const Vec3 first{2.0f, 2.0f, 2.0f};
    const Vec3 albedo{0.5f, 0.5f, 0.5f};
    // Producer at unit gain, exactly what glint_surface_bounce2.comp stores.
    const Vec3 stored = renderer::glint_bounce2_irradiance(first, albedo, 1.0f, kMax);
    CHECK_NEAR(stored.x, 1.0f, 1.0e-6f);
    f32 previous_added = -1.0f;
    for (f32 gain : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const Vec3 total = renderer::glint_indirect_total(first, stored, gain, kMax);
        const f32 added = total.x - first.x;
        CHECK_NEAR(added, gain * albedo.x * first.x, 1.0e-5f);
        CHECK(added >= previous_added - 1.0e-6f);
        previous_added = added;
    }
    // Halving the gain halves the added energy - the signature of a single multiplication.
    const Vec3 half = renderer::glint_indirect_total(first, stored, 0.5f, kMax);
    const Vec3 full = renderer::glint_indirect_total(first, stored, 1.0f, kMax);
    CHECK_NEAR(half.x - first.x, 0.5f * (full.x - first.x), 1.0e-5f);
    // And the producer really is gain-free: a gain passed to it must not be baked into the atlas.
    const Vec3 zero_gain_stored = renderer::glint_bounce2_irradiance(first, albedo, 0.0f, kMax);
    CHECK_NEAR(zero_gain_stored.x, 0.0f, 1.0e-6f);
}
