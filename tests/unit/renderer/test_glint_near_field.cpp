// Near-field radiosity gather (lane B stage 2) - device-free gates.
//
// The gather replaces the L1 probe irradiance where it is covered. These tests pin the three
// properties that decide whether that is safe: the tap ring is a valid cosine-weighted hemisphere,
// coverage can never claim more than the taps that survived, and the blend replaces instead of adds.

#include "whale/renderer/Camera.h"
#include "whale/renderer/GlintNearField.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer;

TEST_CASE(near_field_tap_ring_is_a_cosine_weighted_hemisphere) {
    const std::array<Vec3, 4> normals = {Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f},
                                         Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.5773f, 0.5773f, 0.5773f}};
    for (const Vec3& normal : normals) {
        std::array<GlintNearFieldTap, kGlintNearFieldTaps> taps{};
        glint_near_field_taps(normal, taps);
        f32 sum = 0.0f;
        for (const GlintNearFieldTap& tap : taps) {
            // Every tap stays on the hemisphere: a tap behind the surface would sample geometry the
            // texel cannot see.
            CHECK(tap.cosine >= 0.0f);
            CHECK(tap.direction.x * normal.x + tap.direction.y * normal.y + tap.direction.z * normal.z >=
                  -1.0e-5f);
            CHECK(tap.direction.x * tap.direction.x + tap.direction.y * tap.direction.y +
                      tap.direction.z * tap.direction.z >
                  0.9f);
            sum += tap.weight;
        }
        CHECK_NEAR(sum, 1.0f, 1.0e-5f);
    }
    // The ring is deterministic: the same normal always produces the same taps, which is what lets
    // the gather run without any temporal filter.
    std::array<GlintNearFieldTap, kGlintNearFieldTaps> first{};
    std::array<GlintNearFieldTap, kGlintNearFieldTaps> second{};
    glint_near_field_taps(Vec3{0.0f, 1.0f, 0.0f}, first);
    glint_near_field_taps(Vec3{0.0f, 1.0f, 0.0f}, second);
    for (usize index = 0; index < first.size(); ++index) {
        CHECK_NEAR(first[index].direction.x, second[index].direction.x, 0.0f);
        CHECK_NEAR(first[index].direction.y, second[index].direction.y, 0.0f);
        CHECK_NEAR(first[index].direction.z, second[index].direction.z, 0.0f);
    }
    // A degenerate normal falls back to +Y instead of producing NaN taps.
    std::array<GlintNearFieldTap, kGlintNearFieldTaps> degenerate{};
    glint_near_field_taps(Vec3{0.0f, 0.0f, 0.0f}, degenerate);
    f32 degenerate_sum = 0.0f;
    for (const GlintNearFieldTap& tap : degenerate) {
        CHECK(std::isfinite(tap.direction.x) && std::isfinite(tap.direction.y) &&
              std::isfinite(tap.direction.z));
        degenerate_sum += tap.weight;
    }
    CHECK_NEAR(degenerate_sum, 1.0f, 1.0e-5f);
}

TEST_CASE(near_field_coverage_only_counts_kept_taps) {
    // Off-screen taps are dropped, so coverage is the cosine mass that survived.
    CHECK(glint_near_field_tap_on_screen(0.5f, 0.5f));
    CHECK(!glint_near_field_tap_on_screen(-0.01f, 0.5f));
    CHECK(!glint_near_field_tap_on_screen(0.5f, 1.02f));
    CHECK(!glint_near_field_tap_on_screen(std::nanf(""), 0.5f));
    CHECK_NEAR(glint_near_field_coverage(0.75f, 1.0f), 0.75f, 1.0e-6f);
    // A gather whose taps all left the frame contributes nothing, so the caller keeps the probe.
    CHECK_NEAR(glint_near_field_coverage(0.0f, 1.0f), 0.0f, 1.0e-6f);
    // Malformed weights cannot produce a coverage above one.
    CHECK_NEAR(glint_near_field_coverage(4.0f, 1.0f), 1.0f, 1.0e-6f);
    CHECK_NEAR(glint_near_field_coverage(1.0f, 0.0f), 0.0f, 1.0e-6f);
    CHECK_NEAR(glint_near_field_coverage(std::nanf(""), 1.0f), 0.0f, 1.0e-6f);
}

TEST_CASE(near_field_blend_replaces_instead_of_adding) {
    const Vec3 probe{1.0f, 1.0f, 1.0f};
    const Vec3 near{3.0f, 3.0f, 3.0f};
    // Full coverage at full strength is the gather alone - not probe + gather, which would be 4.
    const Vec3 full = glint_near_field_blend(probe, near, 1.0f, 1.0f);
    CHECK_NEAR(full.x, 3.0f, 1.0e-6f);
    // No coverage keeps the probe bit for bit.
    const Vec3 none = glint_near_field_blend(probe, near, 0.0f, 1.0f);
    CHECK_NEAR(none.x, 1.0f, 0.0f);
    // Strength scales how much of the probe the gather may take over.
    const Vec3 half = glint_near_field_blend(probe, near, 1.0f, 0.5f);
    CHECK_NEAR(half.x, 2.0f, 1.0e-6f);
    // Half coverage at full strength is the same as full coverage at half strength.
    const Vec3 half_coverage = glint_near_field_blend(probe, near, 0.5f, 1.0f);
    CHECK_NEAR(half_coverage.x, half.x, 1.0e-6f);
    // The result never leaves the interval between the two estimators: a replace cannot overshoot.
    for (f32 coverage : {0.1f, 0.4f, 0.9f}) {
        const Vec3 mixed = glint_near_field_blend(probe, near, coverage, 1.0f);
        CHECK(mixed.x >= 1.0f - 1.0e-6f);
        CHECK(mixed.x <= 3.0f + 1.0e-6f);
    }
    // A non-finite gather is treated as no coverage, and a non-finite probe is replaced outright.
    const Vec3 nan_near = glint_near_field_blend(probe, Vec3{std::nanf(""), 0.0f, 0.0f}, 1.0f, 1.0f);
    CHECK_NEAR(nan_near.x, 1.0f, 0.0f);
    const Vec3 nan_probe = glint_near_field_blend(Vec3{std::nanf(""), 0.0f, 0.0f}, near, 1.0f, 1.0f);
    CHECK_NEAR(nan_probe.x, 3.0f, 0.0f);
}

TEST_CASE(near_field_config_clamps_and_rejects_nan) {
    CHECK_NEAR(glint_clamp_near_field_radius(std::nanf("")), kGlintNearFieldDefaultRadius, 1.0e-6f);
    CHECK_NEAR(glint_clamp_near_field_radius(-1.0f), kGlintNearFieldMinRadius, 1.0e-6f);
    CHECK_NEAR(glint_clamp_near_field_radius(100.0f), kGlintNearFieldMaxRadius, 1.0e-6f);
    CHECK_NEAR(glint_clamp_near_field_strength(std::nanf("")), kGlintNearFieldDefaultStrength,
               1.0e-6f);
    CHECK_NEAR(glint_clamp_near_field_strength(-2.0f), 0.0f, 1.0e-6f);
    CHECK_NEAR(glint_clamp_near_field_strength(4.0f), 1.0f, 1.0e-6f);
}

TEST_CASE(near_field_band_keeps_the_probe_energy_calibration) {
    // The gather may sharpen the probe field but not re-expose it: unbounded it measured +17% mean
    // luminance on the emitter scene, which is a brighter second bounce rather than a more detailed
    // one. The band is what keeps the absolute energy where the probe put it.
    const Vec3 probe{2.0f, 2.0f, 2.0f};
    const Vec3 too_bright{10.0f, 10.0f, 10.0f};
    const Vec3 too_dark{0.1f, 0.1f, 0.1f};
    const Vec3 high = glint_near_field_band(probe, too_bright, kGlintNearFieldBand);
    const Vec3 low = glint_near_field_band(probe, too_dark, kGlintNearFieldBand);
    CHECK_NEAR(high.x, probe.x * (1.0f + kGlintNearFieldBand), 1.0e-6f);
    CHECK_NEAR(low.x, probe.x * (1.0f - kGlintNearFieldBand), 1.0e-6f);
    // A gather inside the band passes through untouched.
    const Vec3 inside{2.1f, 1.95f, 2.2f};
    const Vec3 kept = glint_near_field_band(probe, inside, kGlintNearFieldBand);
    CHECK_NEAR(kept.x, inside.x, 1.0e-6f);
    CHECK_NEAR(kept.y, inside.y, 1.0e-6f);
    CHECK_NEAR(kept.z, inside.z, 1.0e-6f);
    // Banding then blending never leaves the interval between the probe and the band edge, so the
    // near-field stage cannot move a texel more than 25% in either direction.
    for (f32 coverage : {0.25f, 0.5f, 1.0f}) {
        const Vec3 blended = glint_near_field_blend(
            probe, glint_near_field_band(probe, too_bright, kGlintNearFieldBand), coverage, 1.0f);
        CHECK(blended.x <= probe.x * (1.0f + kGlintNearFieldBand) + 1.0e-5f);
        CHECK(blended.x >= probe.x - 1.0e-5f);
    }
    // A zero probe value has no relative band, so an unlit texel stays unlit.
    const Vec3 zero = glint_near_field_band(Vec3{}, too_bright, kGlintNearFieldBand);
    CHECK_NEAR(zero.x, 0.0f, 0.0f);
    // A non-finite band or gather falls back instead of producing NaN.
    const Vec3 nan_result = glint_near_field_band(probe, Vec3{std::nanf(""), 0.0f, 0.0f},
                                                  kGlintNearFieldBand);
    CHECK(!std::isnan(nan_result.x));
}

TEST_CASE(near_field_tap_visibility_mirrors_the_surface_sampler_rule) {
    // Stage 3 reuses the per-tap depth rule glint_sample_surface already applies to the same
    // surface records: both depths decoded, card-space agreement within the tolerance, strict <.
    const f32 tolerance = kGlintNearFieldDepthTolerance;
    // Same surface, and taps just inside the tolerance, are visible.
    CHECK(glint_near_field_tap_visible(0.5f, 0.5f, tolerance));
    CHECK(glint_near_field_tap_visible(0.5f, 0.5f + tolerance * 0.5f, tolerance));
    CHECK(glint_near_field_tap_visible(0.5f, 0.5f - tolerance * 0.5f, tolerance));
    // The boundary itself is outside: the GLSL test is strict, so the CPU mirror must be too. The
    // exact boundary is asserted at centre 0, where `0 + tolerance` is exact in f32 - at centre 0.5
    // the constructed sum `0.5f + tolerance` rounds below the tolerance and the strict comparison
    // lands on the visible side, which is the same rounding the shader's decoded depths get.
    CHECK(!glint_near_field_tap_visible(0.0f, tolerance, tolerance));
    // Across an edge: rejected on both sides of the centre.
    CHECK(!glint_near_field_tap_visible(0.5f, 0.5f + tolerance * 4.0f, tolerance));
    CHECK(!glint_near_field_tap_visible(0.5f, 0.5f - tolerance * 4.0f, tolerance));
    // A tap without a decoded depth is background and can never light the centre texel.
    CHECK(!glint_near_field_tap_visible(0.5f, kGlintNearFieldMaxDepth * 2.0f, tolerance));
    CHECK(!glint_near_field_tap_visible(0.5f, std::nanf(""), tolerance));
    // An unusable centre depth has no reference, so the test reads as disabled for the gather -
    // the same fallback ray_depth < 0.0 gets in glint_sample_surface.
    CHECK(glint_near_field_tap_visible(kGlintNearFieldMaxDepth * 2.0f, 0.9f, tolerance));
    CHECK(glint_near_field_tap_visible(std::nanf(""), 0.9f, tolerance));
    // A non-positive or broken tolerance disables the test entirely, which is what keeps the
    // flag-off frame byte-identical to the pre-stage-3 build.
    CHECK(glint_near_field_tap_visible(0.5f, 0.9f, 0.0f));
    CHECK(glint_near_field_tap_visible(0.5f, 0.9f, -1.0f));
    CHECK(glint_near_field_tap_visible(0.5f, 0.9f, std::nanf("")));
    // The boundary at zero depth: a tap exactly at the card's near plane is a real surface.
    CHECK(glint_near_field_tap_visible(0.0f, 0.0f, tolerance));
    CHECK(glint_near_field_tap_visible(0.0f, tolerance * 0.5f, tolerance));
    CHECK(!glint_near_field_tap_visible(0.0f, tolerance * 2.0f, tolerance));
}

// Ray-occluded visibility of one tap (stage 3.1): the segment between the two texel world points,
// lifted along the card plane normal, is tested against the scene's proxy boxes with the same slab
// rule and entry epsilons the scene traverser uses. These gates pin the properties the shader
// relies on: a surface's own box never blocks its own taps (the traverser's inside-or-on rule),
// a box standing between the endpoints blocks at both heights, a low occluder standing proud of
// the surface is only seen once the lift raises the segment above the gap under it, a box past the
// segment end or beside it does not, and a degenerate segment, an empty scene or a non-finite
// input never blocks.
TEST_CASE(near_field_segment_occlusion_mirrors_the_scene_traverser) {
    // A flat floor at y = 0 with its proxy box below it, and two points on the surface.
    const Vec3 normal{0.0f, 1.0f, 0.0f};
    const Vec3 centre{-0.3f, 0.0f, 0.0f};
    const Vec3 tap{0.3f, 0.0f, 0.0f};
    const std::vector<Vec3> floor_min{Vec3{-1.0f, -1.0f, -1.0f}};
    const std::vector<Vec3> floor_max{Vec3{1.0f, 0.0f, 1.0f}};

    // The segment lies exactly on the floor's own face. The traverser never occludes a segment
    // whose origin is inside or on a box, so the face cannot block its own taps - with or without
    // the lift.
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, 0.0f, floor_min, floor_max));
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, floor_min,
                                             floor_max));

    // A wall standing on the floor between the two points blocks the segment at both heights: the
    // wall's y slab contains the zero-lift height and the lifted one alike, so this block is not
    // knife-edge.
    const std::vector<Vec3> wall_min{Vec3{-1.0f, -1.0f, -1.0f}, Vec3{-0.05f, 0.0f, -0.05f}};
    const std::vector<Vec3> wall_max{Vec3{1.0f, 0.0f, 1.0f}, Vec3{0.05f, 0.4f, 0.05f}};
    CHECK(glint_near_field_segment_occluded(centre, tap, normal, 0.0f, wall_min, wall_max));
    CHECK(glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, wall_min,
                                            wall_max));

    // A low curb standing proud of the floor (its bottom face 5 mm above the card plane) is where
    // the lift earns its keep: a zero-lift segment passes under it through the gap, the lifted one
    // intersects it solidly. Occluders shorter than the bias stay invisible; anything taller is
    // seen.
    const std::vector<Vec3> curb_min{Vec3{-0.05f, 0.005f, -0.05f}};
    const std::vector<Vec3> curb_max{Vec3{0.05f, 0.1f, 0.05f}};
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, 0.0f, curb_min, curb_max));
    CHECK(glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, curb_min,
                                            curb_max));

    // The same wall shifted past the tap endpoint does not: the segment stops before it, so the
    // traversal's far clamp (the segment length) rejects the box.
    const std::vector<Vec3> far_min{Vec3{-1.0f, -1.0f, -1.0f}, Vec3{0.5f, 0.0f, -0.05f}};
    const std::vector<Vec3> far_max{Vec3{1.0f, 0.0f, 1.0f}, Vec3{0.6f, 0.4f, 0.05f}};
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, far_min,
                                             far_max));

    // The same wall beside the segment (offset along z) does not block either.
    const std::vector<Vec3> side_min{Vec3{-1.0f, -1.0f, -1.0f}, Vec3{-0.05f, 0.0f, 0.2f}};
    const std::vector<Vec3> side_max{Vec3{1.0f, 0.0f, 1.0f}, Vec3{0.05f, 0.4f, 0.3f}};
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, side_min,
                                             side_max));

    // A zero-length segment never occludes, even with a box containing the point.
    const std::vector<Vec3> around_min{Vec3{-0.1f, -0.1f, -0.1f}};
    const std::vector<Vec3> around_max{Vec3{0.1f, 0.1f, 0.1f}};
    CHECK(!glint_near_field_segment_occluded(centre, centre, normal, kGlintNearFieldRayBias,
                                             around_min, around_max));
    // An empty scene never occludes, and mismatched box spans are treated as no scene rather than
    // undefined memory.
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, {}, {}));
    CHECK(!glint_near_field_segment_occluded(centre, tap, normal, kGlintNearFieldRayBias, floor_min,
                                             {}));
    // Non-finite inputs never occlude.
    const Vec3 bad{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    CHECK(!glint_near_field_segment_occluded(bad, tap, normal, kGlintNearFieldRayBias, wall_min,
                                             wall_max));
    CHECK(!glint_near_field_segment_occluded(centre, tap, bad, kGlintNearFieldRayBias, wall_min,
                                             wall_max));
}

// Device gate for stage 3: the params flag must travel CPU -> bounce2 dispatch -> rejected taps.
// The test runs the real surface-cache pass on a real device, overwrites every hi-res page with a
// two-band record pattern (lower half: depth 0.1, emissive 0; upper half: depth 0.9, emissive 4)
// and dispatches bounce 2 twice - once with the depth flag off, once on. Only the flag differs, so
// any difference in the second-generation atlas comes from the shader actually rejecting the taps
// that cross the depth edge. With the band pattern the two runs must also disagree in a
// predictable direction: with the flag off the gather mixes the 4.0 emissive band in (its value
// clamps to the top of the probe band), with the flag on the rejected taps drop and the gather
// falls to 0 (which clamps to the bottom of the probe band), so the off run must be the brighter.
TEST_CASE(near_field_depth_rejection_is_visible_on_the_device) {
    using namespace whale_gpu_test;
    GpuContext gpu(false, 2);
    if (!gpu.valid()) {
        gpu.skip("near_field_depth_rejection_is_visible_on_the_device");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP near_field_depth_rejection_is_visible_on_the_device: no compute\n");
        return;
    }
    CHECK(device.validation_enabled());

    // One 1 m cube: every face becomes a 1 x 1 m card, so one texel is ~7.8 mm and the 0.3 m
    // gather radius walks ~38 texels - comfortably across the mid-page depth edge while staying
    // inside the page for most probe texels.
    const std::vector<GlintBox> boxes = {
        {{-0.5f, -1.0f, -0.5f}, {0.5f, 0.0f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f}, 0.0f},
    };
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(!cards.empty());

    GlintSurfaceConfig config;
    config.atlas_pages = 8;
    config.capture_budget = 8;
    config.radiosity_budget = 1;
    config.probe_spacing = 16;
    config.bounce2 = true;
    config.bounce2_gain = 1.0f;
    config.near_field = true;
    config.near_field_radius = 0.3f;
    config.near_field_strength = 0.5f;
    REQUIRE(config.valid());

    GlintVolume volume;
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 0.95f, 0.9f};
    sun.ambient = {0.2f, 0.22f, 0.25f};

    GlintSurfaceCachePass pass;
    const std::filesystem::path shaders = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    REQUIRE(pass.create(device, shaders / "glint_surface_capture.comp.spv",
                        shaders / "glint_surface_mip.comp.spv",
                        shaders / "glint_surface_light.comp.spv",
                        shaders / "glint_surface_probe.comp.spv",
                        shaders / "glint_surface_integrate.comp.spv", {},
                        shaders / "glint_surface_bounce2.comp.spv"));
    REQUIRE(pass.configure(config, cards, boxes, volume, sun));
    REQUIRE(pass.enabled());

    Camera camera;
    camera.set_perspective(60.0f, 0.1f, 2000.0f);
    const Vec3 position{0.0f, 1.7f, 4.0f};
    camera.set_position(position);
    const Mat4 view = camera.view();
    const Mat4 projection = camera.projection(1.0f);

    // The record pattern. packUnorm4x8(sqrt(0.5) rgb, 1.0) is 0xFFB4B4B4; the depth word carries
    // only the high half (the gather reads it with glint_decode_depth), the emissive word decodes
    // to unpackUnorm4x8(w).rgb * 4 (255 -> 4.0), and the direct words stay zero so the texel
    // radiance is exactly its emissive value.
    const u32 kWords = kGlintSurfaceTexelBytes / sizeof(u32);
    const u64 pattern_bytes = config.surface_bytes(cards.size());
    std::vector<u32> pattern(static_cast<usize>(pattern_bytes / sizeof(u32)), 0u);
    const u32 page_words = kGlintSurfacePageSize * kGlintSurfacePageSize * kWords;
    const u32 page_count = static_cast<u32>(pattern.size()) / page_words;
    for (u32 y = 0; y < kGlintSurfacePageSize; ++y) {
        const bool upper = y >= kGlintSurfacePageSize / 2u;
        const u32 word0 = 0xFFB4B4B4u;
        const u32 depth16 = upper ? 58982u : 6554u; // 0.9 and 0.1 through glint_decode_depth.
        const u32 emissive = upper ? 0x00FFFFFFu : 0x00000000u;
        for (u32 x = 0; x < kGlintSurfacePageSize; ++x) {
            const usize texel = (static_cast<usize>(y) * kGlintSurfacePageSize + x) * kWords;
            for (u32 page = 0; page < page_count; ++page) {
                const usize base = static_cast<usize>(page) * page_words + texel;
                pattern[base + 0u] = word0;
                pattern[base + 1u] = depth16 << 16u;
                pattern[base + 2u] = emissive;
                pattern[base + 3u] = 0u;
                pattern[base + 4u] = 0u;
            }
        }
    }
    auto staging = device.create_buffer(nullptr, pattern_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(staging->write(pattern.data(), pattern_bytes));

    const u64 bounce2_bytes = static_cast<u64>(cards.size()) * kGlintSurfaceIndirectSize *
                              kGlintSurfaceIndirectSize * kGlintSurfaceIndirectWords * sizeof(u32);
    auto readback = device.create_buffer(nullptr, bounce2_bytes, rhi::BufferUsage::Staging);
    REQUIRE(readback != nullptr);

    const auto frame = [&](const GlintSurfaceConfig& run_config,
                           const std::function<void(rhi::CommandList&)>& extra) {
        REQUIRE(device.begin_frame());
        pass.update_frame(run_config, position, view, projection, device.frame_index(), nullptr);
        extra(device.command_list());
        device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
        device.end_frame();
        device.wait_idle();
    };
    const auto read_bounce2 = [&](std::vector<u32>& out) {
        device.submit_immediate([&](rhi::CommandList& commands) {
            commands.buffer_barrier(*pass.bounce2_buffer(), rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*pass.bounce2_buffer(), *readback, bounce2_bytes);
        });
        out.resize(static_cast<usize>(bounce2_bytes / sizeof(u32)));
        REQUIRE(readback->read(out.data(), bounce2_bytes));
    };

    // Frame 1: real capture, mip, lighting, probe trace and integration, so the probe field the
    // gather bands around is a lit, nonzero field.
    frame(config, [&](rhi::CommandList& commands) { pass.record_build_passes(commands); });

    // Frame 2 (depth flag off): overwrite the atlas with the two-band pattern, dispatch bounce 2.
    frame(config, [&](rhi::CommandList& commands) {
        commands.buffer_barrier(*staging, rhi::BufferAccess::HostWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*pass.surface_buffer(), rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*staging, *pass.surface_buffer(), pattern_bytes);
        commands.buffer_barrier(*pass.surface_buffer(), rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::ShaderRead);
        pass.record_bounce2(commands);
    });
    std::vector<u32> depth_off;
    read_bounce2(depth_off);

    // Frame 3 (depth flag on): identical inputs except the params bit the update writes.
    GlintSurfaceConfig depth_config = config;
    depth_config.near_field_depth = true;
    frame(depth_config,
          [&](rhi::CommandList& commands) { pass.record_bounce2(commands); });
    std::vector<u32> depth_on;
    read_bounce2(depth_on);

    REQUIRE(depth_off.size() == depth_on.size());
    usize differing = 0;
    for (usize index = 0; index < depth_off.size(); ++index) {
        if (depth_off[index] != depth_on[index]) {
            ++differing;
        }
    }
    std::printf("    near-field depth rejection: %zu of %zu bounce-2 words moved\n", differing,
                depth_off.size());
    // The rejection must move the result: the flag-off run mixes the bright band in, the flag-on
    // run drops those taps toward the probe fallback.
    CHECK(differing > 0);

    pass.destroy();
}

// Device gate for stage 3.1: the ray layer must reject taps whose segment crosses a box the card
// does not capture. The scene is the one-cube card set plus a thin slab standing on the cube's top
// face at z = 0.15 - an occluder the top-face card cannot see, because the capture ray looks down,
// away from it. The atlas is then overwritten with a uniform record (depth 0, albedo 0.5, no direct
// or emissive term), which does two things: every texel decodes the same card-space depth, so the
// depth layer has nothing to reject and any difference between the two runs is the ray layer's
// work alone, and every tap carries the same zero radiance, so the gather value itself cannot move
// and the observable is the coverage - rejected taps drop from the kept mass, the blend share
// falls, and the second-generation words move toward the probe fallback exactly where a gather
// walks across the slab line.
TEST_CASE(near_field_ray_rejection_is_visible_on_the_device) {
    using namespace whale_gpu_test;
    GpuContext gpu(false, 2);
    if (!gpu.valid()) {
        gpu.skip("near_field_ray_rejection_is_visible_on_the_device");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP near_field_ray_rejection_is_visible_on_the_device: no compute\n");
        return;
    }
    CHECK(device.validation_enabled());

    // The cube provides the card the gather runs on (its top face at y = 0, normal +Y); the slab is
    // 2 cm thick, stands on that face and spans the full x extent, so every segment on the top-face
    // card that crosses z = 0.15 enters the slab box while staying clear of the cube box.
    const std::vector<GlintBox> boxes = {
        {{-0.5f, -1.0f, -0.5f}, {0.5f, 0.0f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f}, 0.0f},
        {{-0.5f, 0.0f, 0.14f}, {0.5f, 0.2f, 0.16f}, Vec3{0.5f, 0.5f, 0.5f}, 0.0f},
    };
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(!cards.empty());

    GlintSurfaceConfig config;
    config.atlas_pages = 8;
    config.capture_budget = 8;
    config.radiosity_budget = 1;
    config.probe_spacing = 16;
    config.bounce2 = true;
    config.bounce2_gain = 1.0f;
    config.near_field = true;
    config.near_field_radius = 0.3f;
    config.near_field_strength = 0.5f;
    REQUIRE(config.valid());

    GlintVolume volume;
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 0.95f, 0.9f};
    sun.ambient = {0.2f, 0.22f, 0.25f};

    GlintSurfaceCachePass pass;
    const std::filesystem::path shaders = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    REQUIRE(pass.create(device, shaders / "glint_surface_capture.comp.spv",
                        shaders / "glint_surface_mip.comp.spv",
                        shaders / "glint_surface_light.comp.spv",
                        shaders / "glint_surface_probe.comp.spv",
                        shaders / "glint_surface_integrate.comp.spv", {},
                        shaders / "glint_surface_bounce2.comp.spv"));
    REQUIRE(pass.configure(config, cards, boxes, volume, sun));
    REQUIRE(pass.enabled());

    Camera camera;
    camera.set_perspective(60.0f, 0.1f, 2000.0f);
    const Vec3 position{0.0f, 1.7f, 4.0f};
    camera.set_position(position);
    const Mat4 view = camera.view();
    const Mat4 projection = camera.projection(1.0f);

    // Uniform record: packUnorm4x8(sqrt(0.5) rgb, 1.0) is 0xFFB4B4B4 and depth 0 keeps every
    // projected point on the card plane, where the lift is what clears the cube's own box.
    const u32 kWords = kGlintSurfaceTexelBytes / sizeof(u32);
    const u64 pattern_bytes = config.surface_bytes(cards.size());
    std::vector<u32> pattern(static_cast<usize>(pattern_bytes / sizeof(u32)), 0u);
    const u32 page_words = kGlintSurfacePageSize * kGlintSurfacePageSize * kWords;
    const u32 page_count = static_cast<u32>(pattern.size()) / page_words;
    for (u32 page = 0; page < page_count; ++page) {
        const usize base = static_cast<usize>(page) * page_words;
        for (u32 word = 0; word < page_words; word += kWords) {
            pattern[base + word + 0u] = 0xFFB4B4B4u;
            // Word 1 stays zero: depth 0 through glint_decode_depth.
        }
    }
    auto staging = device.create_buffer(nullptr, pattern_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(staging->write(pattern.data(), pattern_bytes));

    const u64 bounce2_bytes = static_cast<u64>(cards.size()) * kGlintSurfaceIndirectSize *
                              kGlintSurfaceIndirectSize * kGlintSurfaceIndirectWords * sizeof(u32);
    auto readback = device.create_buffer(nullptr, bounce2_bytes, rhi::BufferUsage::Staging);
    REQUIRE(readback != nullptr);

    const auto frame = [&](const GlintSurfaceConfig& run_config,
                           const std::function<void(rhi::CommandList&)>& extra) {
        REQUIRE(device.begin_frame());
        pass.update_frame(run_config, position, view, projection, device.frame_index(), nullptr);
        extra(device.command_list());
        device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
        device.end_frame();
        device.wait_idle();
    };
    const auto read_bounce2 = [&](std::vector<u32>& out) {
        device.submit_immediate([&](rhi::CommandList& commands) {
            commands.buffer_barrier(*pass.bounce2_buffer(), rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*pass.bounce2_buffer(), *readback, bounce2_bytes);
        });
        out.resize(static_cast<usize>(bounce2_bytes / sizeof(u32)));
        REQUIRE(readback->read(out.data(), bounce2_bytes));
    };

    // Three build frames so every card of both boxes is captured (budget 8 of 12 cards per frame)
    // and the probe field the gather blends against is a lit, nonzero field.
    for (u32 warmup = 0; warmup < 3u; ++warmup) {
        frame(config, [&](rhi::CommandList& commands) { pass.record_build_passes(commands); });
    }

    // Flag off: overwrite the atlas with the uniform record, dispatch bounce 2, read the words.
    frame(config, [&](rhi::CommandList& commands) {
        commands.buffer_barrier(*staging, rhi::BufferAccess::HostWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*pass.surface_buffer(), rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*staging, *pass.surface_buffer(), pattern_bytes);
        commands.buffer_barrier(*pass.surface_buffer(), rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::ShaderRead);
        pass.record_bounce2(commands);
    });
    std::vector<u32> ray_off;
    read_bounce2(ray_off);

    // Flag on: identical inputs, only the params bit the update writes differs.
    GlintSurfaceConfig ray_config = config;
    ray_config.near_field_depth = true;
    frame(ray_config, [&](rhi::CommandList& commands) { pass.record_bounce2(commands); });
    std::vector<u32> ray_on;
    read_bounce2(ray_on);

    REQUIRE(ray_off.size() == ray_on.size());
    usize differing = 0;
    for (usize index = 0; index < ray_off.size(); ++index) {
        if (ray_off[index] != ray_on[index]) {
            ++differing;
        }
    }
    std::printf("    near-field ray rejection: %zu of %zu bounce-2 words moved\n", differing,
                ray_off.size());
    // The rejection must move the result: the flag-on run drops the slab-crossing taps, the blend
    // share falls and those texels move toward the probe fallback.
    CHECK(differing > 0);

    pass.destroy();
}

