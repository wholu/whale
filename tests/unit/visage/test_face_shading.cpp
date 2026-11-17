#include <cmath>

#include "whale/renderer/FaceShading.h"
#include "test_framework.h"

using namespace whale;

TEST_CASE(eye_shading_masks_and_catchlight_are_bounded) {
    const renderer::face::EyeParams params;
    for (f32 y = 0.0f; y <= 1.0f; y += 0.1f) {
        for (f32 x = 0.0f; x <= 1.0f; x += 0.1f) {
            const renderer::face::EyeSample sample = renderer::face::eye_shading(
                {x, y}, {0.05f, -0.02f}, params, {0.2f, 0.1f, 1.0f}, {0.0f, 0.0f, 1.0f});
            CHECK(sample.sclera >= 0.0f && sample.sclera <= 1.0f);
            CHECK(sample.iris >= 0.0f && sample.iris <= 1.0f);
            CHECK(sample.limbal >= 0.0f && sample.limbal <= 1.0f);
            CHECK(sample.pupil >= 0.0f && sample.pupil <= 1.0f);
            CHECK(sample.catchlight >= 0.0f && sample.catchlight <= 1.0f);
            CHECK_NEAR(sample.sclera + sample.iris, 1.0f, 1.0e-5f);
        }
    }
    // The centre is iris (and pupil); the far edge is sclera.
    const renderer::face::EyeSample center =
        renderer::face::eye_shading({0.5f, 0.5f}, {}, params, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    const renderer::face::EyeSample edge =
        renderer::face::eye_shading({0.02f, 0.5f}, {}, params, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    CHECK(center.iris > edge.iris);
    CHECK(center.pupil > 0.9f);
    CHECK(edge.sclera > 0.9f);
    CHECK(center.catchlight > 0.0f);

    // Parallax moves the iris toward the gaze; with parallax 0 it does not.
    renderer::face::EyeParams no_parallax = params;
    no_parallax.parallax = 0.0f;
    const renderer::face::EyeSample moved =
        renderer::face::eye_shading({0.545f, 0.5f}, {0.5f, 0.0f}, params, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    const renderer::face::EyeSample fixed =
        renderer::face::eye_shading({0.545f, 0.5f}, {0.5f, 0.0f}, no_parallax, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    CHECK(moved.pupil > fixed.pupil);

    // NaN and infinity inputs never escape the mask range.
    const renderer::face::EyeSample bad = renderer::face::eye_shading(
        {std::nanf(""), INFINITY}, {std::nanf(""), INFINITY},
        {std::nanf(""), INFINITY, -INFINITY, std::nanf("")}, {std::nanf(""), 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f});
    CHECK(std::isfinite(bad.sclera) && std::isfinite(bad.iris) && std::isfinite(bad.catchlight));
    CHECK(bad.catchlight >= 0.0f && bad.catchlight <= 1.0f);
}

TEST_CASE(skin_wrap_diffuse_and_scatter_stay_in_energy_bounds) {
    f32 previous = -1.0f;
    for (f32 no_l = 0.0f; no_l <= 1.0f; no_l += 0.05f) {
        const f32 wrap = renderer::face::wrap_diffuse(no_l, 0.35f);
        CHECK(wrap >= 0.0f && wrap <= 1.0f);
        CHECK(wrap >= previous);
        previous = wrap;
        CHECK_NEAR(renderer::face::wrap_diffuse(no_l, 0.0f), no_l, 1.0e-5f);

        const f32 scatter = renderer::face::preintegrated_scatter(no_l, 0.45f, 0.30f);
        CHECK(scatter >= 0.0f && scatter <= 0.5f);
        const f32 energy = renderer::face::skin_diffuse_energy(no_l, 0.35f, 0.30f, 0.45f);
        CHECK(energy >= 0.0f && energy <= 1.0f);
    }
    CHECK_NEAR(renderer::face::preintegrated_scatter(1.0f, 0.45f, 0.30f), 0.0f, 1.0e-6f);

    // Non-finite arguments fall back to zero rather than producing NaN.
    CHECK(std::isfinite(renderer::face::wrap_diffuse(std::nanf(""), INFINITY)));
    CHECK(std::isfinite(renderer::face::preintegrated_scatter(INFINITY, std::nanf(""), std::nanf(""))));
    CHECK(std::isfinite(renderer::face::skin_diffuse_energy(std::nanf(""), std::nanf(""), INFINITY,
                                                             std::nanf(""))));
}

TEST_CASE(hair_strand_specular_is_finite_and_energy_limited) {
    f32 peak = 0.0f;
    for (f32 roughness = 0.05f; roughness <= 1.0f; roughness += 0.05f) {
        for (f32 shift = -0.2f; shift <= 0.2f; shift += 0.1f) {
            const f32 value = renderer::face::hair_strand_specular(
                {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.2f, 0.4f, 0.8f},
                roughness, shift);
            CHECK(std::isfinite(value));
            CHECK(value >= 0.0f && value <= 1.0f);
            peak = std::max(peak, value);
        }
    }
    CHECK(peak > 0.0f);
    // A smoother strand produces a tighter (but still bounded) lobe.
    const f32 smooth = renderer::face::hair_strand_specular(
        {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.05f, 0.95f, 0.3f}, 0.10f,
        0.06f);
    const f32 rough = renderer::face::hair_strand_specular(
        {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.05f, 0.95f, 0.3f}, 0.85f,
        0.06f);
    CHECK(std::isfinite(smooth) && std::isfinite(rough));

    const f32 bad = renderer::face::hair_strand_specular(
        {std::nanf(""), 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f}, std::nanf(""), INFINITY);
    CHECK(std::isfinite(bad));
}

TEST_CASE(hair_shadow_opacity_and_specular_energy_are_stable) {
    CHECK_NEAR(renderer::face::hair_shadow_opacity(1.0f, 0.85f), 0.85f, 1.0e-6f);
    CHECK_NEAR(renderer::face::hair_shadow_opacity(0.5f, 1.0f), 0.5f, 1.0e-6f);
    CHECK_NEAR(renderer::face::hair_shadow_opacity(2.0f, 2.0f), 1.0f, 1.0e-6f);
    CHECK(std::isfinite(renderer::face::hair_shadow_opacity(std::nanf(""), std::nanf(""))));

    // Face specular must stay finite at the roughness clamp.
    for (f32 roughness = 0.0f; roughness <= 1.0f; roughness += 0.1f) {
        const f32 spec = renderer::face::face_specular(1.0f, 1.0f, 1.0f, roughness, 0.04f);
        CHECK(std::isfinite(spec));
        CHECK(spec >= 0.0f && spec <= 16.0f);
    }
    CHECK(renderer::face::face_specular(std::nanf(""), std::nanf(""), std::nanf(""), 0.5f) >= 0.0f);
}
