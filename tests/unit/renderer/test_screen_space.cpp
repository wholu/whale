#include "whale/math/Math.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "strata/StrataHzb.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"
#include "ScreenSpaceSupport.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

namespace {

[[nodiscard]] renderer::SsrTemporalInputs make_temporal_inputs() {
    renderer::SsrTemporalInputs inputs;
    inputs.uv = Vec2{0.5f, 0.5f};
    inputs.current = {{0.8f, 0.2f, 0.1f}, 1.0f};
    inputs.surface.depth = 0.5f;
    inputs.surface.normal = Vec3{0.0f, 0.0f, 1.0f};
    inputs.surface.roughness = 0.2f;
    inputs.reprojected = inputs.surface;
    inputs.history = {{0.1f, 0.5f, 0.9f}, 1.0f};
    inputs.neighbourhood.fill(inputs.current);
    return inputs;
}

} // namespace

TEST_CASE(screen_space_ssao_kernel_is_hemisphere) {
    const std::array<Vec3, renderer::kSsaoSampleCount> kernel = renderer::ssao_sample_kernel();
    f32 previous_length = 0.0f;
    for (const Vec3& sample : kernel) {
        CHECK(sample.z > 0.0f);
        const f32 sample_length = length(sample);
        CHECK(sample_length > 0.0f);
        CHECK(sample_length <= 1.0f + 1.0e-4f);
        CHECK(sample_length >= previous_length);
        previous_length = sample_length;
    }
    // Deterministic: the second call returns the same kernel.
    const std::array<Vec3, renderer::kSsaoSampleCount> again = renderer::ssao_sample_kernel();
    for (usize index = 0; index < kernel.size(); ++index) {
        CHECK_NEAR(kernel[index].x, again[index].x, 1.0e-6);
        CHECK_NEAR(kernel[index].y, again[index].y, 1.0e-6);
        CHECK_NEAR(kernel[index].z, again[index].z, 1.0e-6);
    }
}

TEST_CASE(screen_space_blue_noise_is_deterministic_and_uniform) {
    constexpr u32 size = 64;
    const std::vector<u8> first = renderer::generate_blue_noise(size);
    const std::vector<u8> second = renderer::generate_blue_noise(size);
    REQUIRE(first.size() == static_cast<usize>(size) * size);
    CHECK(first == second);

    std::array<u32, 256> histogram{};
    for (const u8 value : first) {
        ++histogram[value];
    }
    // Void-and-cluster produces a permutation of 0..count-1; the 8-bit mapping must therefore
    // fill every bucket exactly count/256 times.
    const u32 expected_count = static_cast<u32>(first.size()) / 256u;
    for (const u32 count : histogram) {
        CHECK(count == expected_count);
    }

    // The tile is toroidal: a one-pixel shift must not change the value distribution.
    std::vector<u8> shifted(first.size(), 0);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            shifted[y * size + x] = first[y * size + (x + 1u) % size];
        }
    }
    std::array<u32, 256> shifted_histogram{};
    for (const u8 value : shifted) {
        ++shifted_histogram[value];
    }
    CHECK(shifted_histogram == histogram);
}

TEST_CASE(screen_space_depth_linearization_matches_projection) {
    const renderer::ScreenSpaceView view = make_view();
    CHECK_NEAR(renderer::linearize_depth(0.0f, view.near_plane, view.far_plane), view.near_plane,
               1.0e-3);
    CHECK_NEAR(renderer::linearize_depth(1.0f, view.near_plane, view.far_plane), view.far_plane,
               1.0e-2);
    for (const f32 view_z : {-0.5f, -2.0f, -12.0f, -40.0f}) {
        const f32 depth = depth_at_view_z(view.projection, view_z);
        CHECK_NEAR(renderer::linearize_depth(depth, view.near_plane, view.far_plane), -view_z, 0.02f);
    }
}

TEST_CASE(screen_space_ssao_visibility_hemisphere) {
    const Vec3 position{0.0f, 0.0f, -5.0f};
    const Vec3 normal{0.0f, 0.0f, 1.0f}; // towards the camera
    const std::array<Vec3, 1> on_plane = {Vec3{0.2f, 0.0f, -5.0f}};
    CHECK_NEAR(renderer::ssao_visibility(position, normal, on_plane, 0.55f, 0.5f, 0.015f), 1.0f,
               1.0e-5);

    const std::array<Vec3, 1> in_front = {Vec3{0.2f, 0.0f, -4.7f}};
    const f32 occluded = renderer::ssao_visibility(position, normal, in_front, 0.55f, 0.5f, 0.015f);
    CHECK(occluded < 0.5f);

    const std::array<Vec3, 1> far_in_front = {Vec3{0.2f, 0.0f, -4.0f}};
    CHECK_NEAR(renderer::ssao_visibility(position, normal, far_in_front, 0.55f, 0.5f, 0.015f), 1.0f,
               1.0e-5);

    const std::array<Vec3, 1> behind = {Vec3{0.2f, 0.0f, -5.3f}};
    CHECK_NEAR(renderer::ssao_visibility(position, normal, behind, 0.55f, 0.5f, 0.015f), 1.0f,
               1.0e-5);
}

TEST_CASE(screen_space_ssao_bilateral_rejects_edges) {
    // Same surface: full weight.
    CHECK_NEAR(renderer::ssao_bilateral_weight(5.0f, 5.0f, 1.0f, 10.0f, 24.0f), 1.0f, 1.0e-5);
    // A one-meter depth step is rejected, which is what removes halos across silhouettes.
    CHECK(renderer::ssao_bilateral_weight(5.0f, 6.0f, 1.0f, 10.0f, 24.0f) < 1.0e-3f);
    // A normal step (dot 0) is rejected even at equal depth.
    CHECK(renderer::ssao_bilateral_weight(5.0f, 5.0f, 0.0f, 10.0f, 24.0f) < 1.0e-5f);
    // A small depth difference keeps a useful weight.
    const f32 small = renderer::ssao_bilateral_weight(5.0f, 5.02f, 0.995f, 10.0f, 24.0f);
    CHECK(small > 0.7f);
}

TEST_CASE(screen_space_ssr_hits_and_rejects) {
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings;
    settings.steps = 12;
    settings.refine_steps = 4;
    settings.max_distance = 10.0f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.1f;
    settings.max_roughness = 0.7f;
    settings.edge_fade = 0.02f;
    settings.distance_fade = 0.2f;

    // A plane at view z = -5: a ray from z = -2 down the view axis crosses it.
    const f32 plane_depth = depth_at_view_z(view.projection, -5.0f);
    const auto plane = [plane_depth](const Vec2&) { return plane_depth; };
    const renderer::SsrRayHit hit = renderer::trace_ssr_ray(
        view, settings, Vec3{0.0f, 0.0f, -2.0f}, Vec3{0.0f, 0.0f, -1.0f}, plane);
    CHECK(hit.hit);
    CHECK(hit.confidence > 0.0f);
    CHECK(hit.distance > 2.0f);
    CHECK(hit.distance < 4.5f);

    // A ray that never reaches the surface within the maximum distance misses.
    const f32 far_depth = depth_at_view_z(view.projection, -30.0f);
    const auto far_plane = [far_depth](const Vec2&) { return far_depth; };
    const renderer::SsrRayHit miss = renderer::trace_ssr_ray(
        view, settings, Vec3{0.0f, 0.0f, -2.0f}, Vec3{0.0f, 0.0f, -1.0f}, far_plane);
    CHECK(!miss.hit);

    // An occluder just in front of the origin is thicker than the tolerance: rejected, which is
    // the self-intersection guard.
    const f32 near_depth = depth_at_view_z(view.projection, -2.2f);
    const auto near_plane = [near_depth](const Vec2&) { return near_depth; };
    const renderer::SsrRayHit thick = renderer::trace_ssr_ray(
        view, settings, Vec3{0.0f, 0.0f, -2.0f}, Vec3{0.0f, 0.0f, -1.0f}, near_plane);
    CHECK(!thick.hit);

    // A ray pointing towards the camera is clipped at the near plane and then misses: the plane
    // stays behind the whole clipped segment. The shader traces this case rather than rejecting it.
    const renderer::SsrRayHit backwards = renderer::trace_ssr_ray(
        view, settings, Vec3{0.0f, 0.0f, -2.0f}, Vec3{0.0f, 0.0f, 1.0f}, plane);
    CHECK(!backwards.hit);
}

TEST_CASE(screen_space_ssr_towards_camera_reflection_is_traced) {
    // The shader clips and traces reflections with `reflection.z > 0`; it does not reject them.
    // The CPU prelude mirrors that after the z-reject removal. This case fails on the old oracle
    // before it even reaches the march.
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrSettings settings;
    settings.steps = 32;
    settings.refine_steps = 6;
    // Keep the segment short so the linear UV chord stays on screen while the reflection points
    // towards the camera. A longer ray leaves the screen chord before its 3D crossing.
    settings.max_distance = 1.2f;
    settings.thickness = 0.35f;
    settings.material_roughness = 0.1f;
    settings.max_roughness = 0.7f;
    settings.edge_fade = 0.0f;
    settings.distance_fade = 0.0f;

    const Vec3 origin{0.0f, 0.0f, -2.0f};
    const Vec3 normal = normalize(Vec3{0.5f, 0.0f, 0.8660254f});
    const Vec3 view_direction = normalize(origin);
    Vec3 reflection = view_direction - normal * (2.0f * dot(view_direction, normal));
    if (dot(reflection, normal) < 0.0f) {
        reflection = reflection - normal * (2.0f * dot(reflection, normal));
    }
    reflection = normalize(reflection);
    REQUIRE(reflection.z > 0.0f);

    // A surface at z = -1.5 lies between the origin and the near-plane clip, so the ray crosses it.
    const f32 plane_depth = depth_at_view_z(view.projection, -1.5f);
    const auto sample_depth = [plane_depth](const Vec2&) { return plane_depth; };
    const renderer::SsrRayHit hit =
        renderer::trace_ssr_ray(view, settings, origin, reflection, sample_depth);
    CHECK(hit.hit);
    CHECK(hit.distance > 0.0f);
    CHECK(hit.distance < 2.0f);
}

TEST_CASE(screen_space_ssr_edge_fade) {
    CHECK_NEAR(renderer::ssr_edge_fade(0.0f, 0.05f), 0.0f, 1.0e-6);
    CHECK_NEAR(renderer::ssr_edge_fade(0.05f, 0.05f), 1.0f, 1.0e-6);
    CHECK_NEAR(renderer::ssr_edge_fade(0.5f, 0.05f), 1.0f, 1.0e-6);
    const f32 half = renderer::ssr_edge_fade(0.025f, 0.05f);
    CHECK(half > 0.0f);
    CHECK(half < 1.0f);
}

TEST_CASE(screen_space_ssr_resolve_uses_confidence_weighting) {
    // Odd extents exercise the representative mapping: 13x9 full over 7x5 half. Every tap is a
    // miss (IBL fallback colour 0.5, confidence 0) except the centre, which is a white hit.
    constexpr u32 kFullWidth = 13;
    constexpr u32 kFullHeight = 9;
    constexpr u32 kHalfWidth = 7;
    constexpr u32 kHalfHeight = 5;
    std::vector<renderer::SsrResolveTap> taps(
        static_cast<usize>(kHalfWidth) * kHalfHeight, renderer::SsrResolveTap{{0.5f, 0.5f, 0.5f}, 0.0f});
    std::vector<f32> depth(static_cast<usize>(kFullWidth) * kFullHeight, 0.5f);

    const auto sample_reflection = [&taps](u32 x, u32 y) {
        return taps[static_cast<usize>(y) * kHalfWidth + x];
    };
    const auto sample_depth = [&depth](u32 x, u32 y) {
        return depth[static_cast<usize>(y) * kFullWidth + x];
    };
    const Vec2 uv{0.5f, 0.5f};
    const auto gather = [&]() {
        return renderer::ssr_resolve_gather(uv, kFullWidth, kFullHeight, kHalfWidth, kHalfHeight,
                                            0.2f, 0.1f, 100.0f, sample_reflection, sample_depth);
    };

    // The centre half tap is (3, 2) for uv (0.5, 0.5). Its hit must not be diluted by the eight
    // surrounding miss taps: a plain bilinear average would give 0.75, the confidence-weighted
    // gather returns the hit colour.
    taps[2u * kHalfWidth + 3u] = renderer::SsrResolveTap{{1.0f, 1.0f, 1.0f}, 1.0f};
    const renderer::SsrResolveResult hit = gather();
    CHECK_NEAR(hit.color.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(hit.color.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(hit.color.z, 1.0f, 1.0e-6f);
    // All nine depth weights are 1, so the alpha is the weight-normalised confidence.
    CHECK_NEAR(hit.confidence, 1.0f / 9.0f, 1.0e-6f);

    // All-miss: no tap credits a hit, so the resolved colour is black and the confidence is 0.
    taps[2u * kHalfWidth + 3u] = renderer::SsrResolveTap{{0.5f, 0.5f, 0.5f}, 0.0f};
    const renderer::SsrResolveResult all_miss = gather();
    CHECK_NEAR(all_miss.color.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(all_miss.color.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(all_miss.color.z, 0.0f, 1.0e-6f);
    CHECK_NEAR(all_miss.confidence, 0.0f, 1.0e-6f);

    // A bright confident tap at a different depth is rejected by the bilateral weight. Its
    // representative full pixel is min(2 * 4 + 1, 12) = 9, min(2 * 2 + 1, 8) = 5.
    taps[2u * kHalfWidth + 3u] = renderer::SsrResolveTap{{1.0f, 1.0f, 1.0f}, 1.0f};
    taps[2u * kHalfWidth + 4u] = renderer::SsrResolveTap{{0.0f, 0.0f, 0.0f}, 1.0f};
    depth[5u * kFullWidth + 9u] = 0.999f; // far surface (linear depth ~50 m vs ~0.2 m)
    const renderer::SsrResolveResult rejected = gather();
    CHECK_NEAR(rejected.color.x, 1.0f, 1.0e-6f);
    // Removing the rejected tap's confidence must not change the result.
    taps[2u * kHalfWidth + 4u].confidence = 0.0f;
    const renderer::SsrResolveResult without = gather();
    CHECK_NEAR(rejected.color.x, without.color.x, 1.0e-6f);
    CHECK_NEAR(rejected.confidence, without.confidence, 1.0e-6f);
}

TEST_CASE(screen_space_ssr_resolve_tap_mapping_is_coverage_exact) {
    // The shader uses `min(2 * half_tap + 1, full_max)`, not a scaled UV fetch. Odd extents are
    // where a naive scale-and-truncate would pick the left/top neighbour.
    const std::array<u32, 2> origin = renderer::ssr_resolve_tap_pixel(0, 0, 13, 9);
    CHECK(origin[0] == 1u);
    CHECK(origin[1] == 1u);
    const std::array<u32, 2> middle = renderer::ssr_resolve_tap_pixel(5, 3, 13, 9);
    CHECK(middle[0] == 11u);
    CHECK(middle[1] == 7u);
    // The last half tap clamps to the last full column/row rather than 13/9.
    const std::array<u32, 2> last = renderer::ssr_resolve_tap_pixel(6, 4, 13, 9);
    CHECK(last[0] == 12u);
    CHECK(last[1] == 8u);
    // Same rule at a common even extent (half 160x90 over 320x180).
    const std::array<u32, 2> even = renderer::ssr_resolve_tap_pixel(159, 89, 320, 180);
    CHECK(even[0] == 319u);
    CHECK(even[1] == 179u);
}

TEST_CASE(screen_space_ssr_temporal_first_frame_resets) {
    const renderer::SsrTemporalSettings settings;
    renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.neighbourhood.fill({{0.0f, 0.0f, 0.0f}, 1.0f});
    inputs.reset = true;
    const renderer::SsrTemporalResult reset = renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(!reset.accepted);
    CHECK_NEAR(reset.color.x, inputs.current.color.x, 1.0e-6);
    CHECK_NEAR(reset.color.y, inputs.current.color.y, 1.0e-6);
    CHECK_NEAR(reset.color.z, inputs.current.color.z, 1.0e-6);
    CHECK_NEAR(reset.confidence, inputs.current.confidence, 1.0e-6);

    inputs.reset = false;
    const renderer::SsrTemporalResult blended =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(blended.accepted);
    CHECK(blended.color.x != inputs.current.color.x);
}

TEST_CASE(screen_space_ssr_max_frames_accumulated_matches_expected) {
    // Exact GetMaxFramesAccumulated:
    //   lerp(2, MaxFrames, saturate(Roughness / 0.05f)), truncated to uint.
    namespace r = renderer;
    CHECK(r::ssr_max_frames_accumulated(16u, 0.0f) == 2u);    // mirror -> 2 frames
    CHECK(r::ssr_max_frames_accumulated(16u, 0.025f) == 9u);   // halfway -> ~9
    CHECK(r::ssr_max_frames_accumulated(16u, 0.05f) == 16u);   // ramp complete
    CHECK(r::ssr_max_frames_accumulated(16u, 0.8f) == 16u);    // saturated
    CHECK(r::ssr_max_frames_accumulated(16u, 1.0f) == 16u);
    CHECK(r::ssr_max_frames_accumulated(4u, 0.02f) == 2u);     // small budget
    CHECK(r::ssr_max_frames_accumulated(1u, 0.0f) == 2u);      // <2 clamped to 2
    CHECK(r::ssr_max_frames_accumulated(0u, 0.0f) == 2u);
    CHECK(r::ssr_max_frames_accumulated(16u, std::numeric_limits<f32>::quiet_NaN()) == 2u);
    // Monotonic and bounded for a dense roughness sweep.
    u32 previous = 1u;
    for (u32 step = 0; step <= 100u; ++step) {
        const f32 roughness = static_cast<f32>(step) / 100.0f * 0.1f;
        const u32 value = r::ssr_max_frames_accumulated(12u, roughness);
        CHECK(value >= 2u);
        CHECK(value <= 12u);
        CHECK(value >= previous);
        previous = value;
    }
}

TEST_CASE(screen_space_ssr_temporal_pcg_jitter_is_stateless_and_opt_in) {
    // v2 opt-in stateless path jitter; v1 R2 remains the default.
    const auto r2 = renderer::ssr_temporal_jitter(1u);
    const auto v1_overload =
        renderer::ssr_temporal_jitter(1u, 4u, 9u, 2u, 0u, 1u, false);
    CHECK(v1_overload.x == r2.x);
    CHECK(v1_overload.y == r2.y);

    const auto jitter = renderer::ssr_temporal_jitter(1u, 4u, 9u, 2u, 0u, 1u, true);
    CHECK(jitter.x >= -0.5f);
    CHECK(jitter.x < 0.5f);
    CHECK(jitter.y >= -0.5f);
    CHECK(jitter.y < 0.5f);
    // Stateless: the same tile/frame/bounce reproduces the same jitter.
    const auto again = renderer::ssr_temporal_jitter(1u, 4u, 9u, 2u, 0u, 1u, true);
    CHECK(jitter.x == again.x);
    CHECK(jitter.y == again.y);
    // A different frame changes the stream.
    const auto other = renderer::ssr_temporal_jitter(1u, 4u, 9u, 3u, 0u, 1u, true);
    CHECK(jitter.x != other.x || jitter.y != other.y);
}

TEST_CASE(screen_space_ssr_hiz_cell_budget_ceiling_raised_to_128) {
    // v2 closes the hard HZB limit gap: the shader/CPU ceiling is 128 while the
    // default stays 64 so existing captures are unchanged.
    static_assert(renderer::kSsrHzbMaxCells == 128u);
    static_assert(renderer::kSsrHzbDefaultCells == 64u);
    static_assert(renderer::SsrSettings{}.hiz_max_cells == 64u);
    CHECK(renderer::ssr_hiz_cell_budget(0u) == 1u);
    CHECK(renderer::ssr_hiz_cell_budget(1u) == 1u);
    CHECK(renderer::ssr_hiz_cell_budget(64u) == 64u);
    CHECK(renderer::ssr_hiz_cell_budget(100u) == 100u);
    CHECK(renderer::ssr_hiz_cell_budget(128u) == 128u);
    CHECK(renderer::ssr_hiz_cell_budget(1000u) == 128u);
}

TEST_CASE(screen_space_ssr_cone_physical_lobe_narrows_glossy_footprint) {
    // GetSpecularLobeHalfAngle wiring: at low roughness the physical lobe
    // focuses the cone more than the v1 linear term; at roughness 1 the normalized
    // lobe reaches the same budget so the v1 radius is preserved. The default off
    // keeps the footprint byte-identical.
    renderer::ScreenSpaceView view;
    view.width = 720;
    view.height = 720;
    renderer::SsrSettings settings;
    settings.cone_base_radius = 1.0f;
    settings.cone_roughness_radius = 6.0f;
    settings.cone_distance_radius = 4.0f;

    settings.material_roughness = 0.05f;
    settings.cone_physical_lobe = false;
    const auto linear = renderer::ssr_cone_footprint(view, settings, 0.0f);
    settings.cone_physical_lobe = true;
    const auto physical = renderer::ssr_cone_footprint(view, settings, 0.0f);
    CHECK(physical.radius_uv < linear.radius_uv);

    settings.material_roughness = 1.0f;
    settings.cone_physical_lobe = false;
    const auto linear_max = renderer::ssr_cone_footprint(view, settings, 0.0f);
    settings.cone_physical_lobe = true;
    const auto physical_max = renderer::ssr_cone_footprint(view, settings, 0.0f);
    CHECK_NEAR(physical_max.radius_uv, linear_max.radius_uv, 1.0e-6);

    // Distance and base terms are unaffected by the lobe mode.
    settings.cone_physical_lobe = false;
    const auto with_distance = renderer::ssr_cone_footprint(view, settings, 0.5f);
    CHECK(with_distance.radius_uv > linear_max.radius_uv);
}

TEST_CASE(screen_space_ssr_temporal_frame_cap_tapers_history) {
    namespace r = renderer;
    r::SsrTemporalSettings settings;
    settings.max_frames_accumulated = 8u;
    settings.history_alpha = 0.8f;
    settings.roughness_boost = 0.0f;

    // Mirror surface: cap resolves to 2 frames. Feed persistent history back so
    // `frames` climbs; at the cap the history weight is zero and the resolve is
    // exactly the fresh current sample (no ghosting from stale mirror history).
    r::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.surface.roughness = 0.0f;
    inputs.reprojected.roughness = 0.0f;
    inputs.current = {{0.2f, 0.2f, 0.2f}, 1.0f};
    inputs.history = {{0.9f, 0.9f, 0.9f}, 1.0f};
    inputs.history.frames = 0u;
    r::SsrTemporalResult frame1 = r::ssr_temporal_accumulate(inputs, settings);
    REQUIRE(frame1.accepted);
    CHECK(frame1.persistent.frames == 1u);
    CHECK(frame1.color.x > 0.2f); // history still contributes

    inputs.history = frame1.persistent;
    r::SsrTemporalResult frame2 = r::ssr_temporal_accumulate(inputs, settings);
    REQUIRE(frame2.accepted);
    CHECK(frame2.persistent.frames == 2u); // capped at 2 for a mirror

    inputs.history = frame2.persistent;
    r::SsrTemporalResult frame3 = r::ssr_temporal_accumulate(inputs, settings);
    REQUIRE(frame3.accepted);
    CHECK(frame3.persistent.frames == 2u);
    CHECK_NEAR(frame3.color.x, 0.2f, 1.0e-6f); // stale history fully tapered out

    // Rough surface: cap resolves to the full 8-frame budget, so history keeps
    // contributing well past the mirror's 2-frame cutoff.
    r::SsrTemporalInputs rough = make_temporal_inputs();
    rough.surface.roughness = 0.5f;
    rough.reprojected.roughness = 0.5f;
    rough.current = {{0.2f, 0.2f, 0.2f}, 1.0f};
    rough.history = {{0.9f, 0.9f, 0.9f}, 1.0f};
    rough.history.frames = 5u;
    const r::SsrTemporalResult rough_frame = r::ssr_temporal_accumulate(rough, settings);
    REQUIRE(rough_frame.accepted);
    CHECK(rough_frame.persistent.frames == 6u);
    CHECK(rough_frame.color.x > 0.2f); // still accumulating

    // v1 (disabled) is bit-identical regardless of the stored frame counter.
    r::SsrTemporalSettings v1;
    r::SsrTemporalInputs a = make_temporal_inputs();
    r::SsrTemporalInputs b = a;
    b.history.frames = 999u;
    const r::SsrTemporalResult ra = r::ssr_temporal_accumulate(a, v1);
    const r::SsrTemporalResult rb = r::ssr_temporal_accumulate(b, v1);
    CHECK_NEAR(ra.color.x, rb.color.x, 0.0f);
    CHECK_NEAR(ra.confidence, rb.confidence, 0.0f);
}

TEST_CASE(screen_space_ssr_temporal_box_clamp) {
    renderer::SsrTemporalSettings settings;
    settings.history_alpha = 0.88f;
    settings.roughness_boost = 0.0f;
    renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.surface.roughness = 0.0f;
    inputs.reprojected.roughness = 0.0f;
    inputs.current = {{0.5f, 0.5f, 0.5f}, 1.0f};
    inputs.history = {{1.0f, 1.0f, 1.0f}, 1.0f};
    inputs.neighbourhood.fill({{0.4f, 0.4f, 0.4f}, 0.0f});
    inputs.neighbourhood[4] = {{0.5f, 0.5f, 0.5f}, 1.0f};
    inputs.neighbourhood[5] = {{0.6f, 0.6f, 0.6f}, 1.0f};

    const renderer::SsrTemporalResult result =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(result.accepted);
    CHECK(result.clamped);
    // Box is [0.5, 0.6]; history clamps to 0.6. Blend: (0.5 + 0.6 * 0.88) / 1.88.
    const f32 expected = (0.5f + 0.6f * 0.88f) / 1.88f;
    CHECK_NEAR(result.color.x, expected, 1.0e-5);
    CHECK_NEAR(result.color.y, expected, 1.0e-5);
    CHECK(result.confidence >= 1.0f);

    // A history already inside the box is not marked clamped.
    inputs.history = {{0.55f, 0.55f, 0.55f}, 1.0f};
    const renderer::SsrTemporalResult inside =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(inside.accepted);
    CHECK(!inside.clamped);
    CHECK_NEAR(inside.color.x, (0.5f + 0.55f * 0.88f) / 1.88f, 1.0e-5);
}

TEST_CASE(screen_space_ssr_temporal_rejects_disocclusion) {
    const renderer::ScreenSpaceView view = make_view();
    renderer::SsrTemporalSettings settings;
    renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.surface.depth = depth_at_view_z(view.projection, -5.0f);
    inputs.reprojected.depth = inputs.surface.depth;
    CHECK(renderer::ssr_temporal_reject(inputs, settings) == renderer::SsrTemporalReject::None);

    inputs.reset = true;
    CHECK(renderer::ssr_temporal_reject(inputs, settings) == renderer::SsrTemporalReject::Reset);
    inputs.reset = false;

    // Off-screen reprojection.
    inputs.velocity = Vec2{0.6f, 0.0f};
    CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
          renderer::SsrTemporalReject::Offscreen);
    // Large but on-screen motion.
    inputs.velocity = Vec2{0.30f, 0.0f};
    CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
          renderer::SsrTemporalReject::Velocity);
    inputs.velocity = Vec2{};

    // Depth mismatch (5 m vs 20 m).
    inputs.reprojected.depth = depth_at_view_z(view.projection, -20.0f);
    CHECK(renderer::ssr_temporal_reject(inputs, settings) == renderer::SsrTemporalReject::Depth);
    inputs.reprojected.depth = inputs.surface.depth;

    // Normal mismatch.
    inputs.reprojected.normal = Vec3{0.0f, 0.0f, -1.0f};
    CHECK(renderer::ssr_temporal_reject(inputs, settings) == renderer::SsrTemporalReject::Normal);
    inputs.reprojected.normal = inputs.surface.normal;

    // Material/roughness change.
    inputs.reprojected.roughness = 0.6f;
    CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
          renderer::SsrTemporalReject::Roughness);
    inputs.reprojected.roughness = inputs.surface.roughness;

    // Missing history.
    inputs.history_valid = false;
    CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
          renderer::SsrTemporalReject::NoHistory);
    inputs.history_valid = true;
    inputs.history.confidence = 0.0f;
    CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
          renderer::SsrTemporalReject::NoHistory);
}

TEST_CASE(screen_space_ssr_temporal_blend_is_roughness_aware) {
    renderer::SsrTemporalSettings settings;
    renderer::SsrTemporalInputs smooth = make_temporal_inputs();
    smooth.current = {{0.5f, 0.5f, 0.5f}, 1.0f};
    smooth.history = {{1.0f, 1.0f, 1.0f}, 1.0f};
    smooth.surface.roughness = 0.0f;
    smooth.reprojected.roughness = 0.0f;
    for (renderer::SsrTemporalSample& tap : smooth.neighbourhood) {
        tap = {{0.0f, 0.0f, 0.0f}, 1.0f};
    }
    smooth.neighbourhood[0] = {{1.0f, 1.0f, 1.0f}, 1.0f};
    renderer::SsrTemporalInputs rough = smooth;
    rough.surface.roughness = 0.7f;
    rough.reprojected.roughness = 0.7f;

    const renderer::SsrTemporalResult smooth_result =
        renderer::ssr_temporal_accumulate(smooth, settings);
    const renderer::SsrTemporalResult rough_result =
        renderer::ssr_temporal_accumulate(rough, settings);
    CHECK(smooth_result.accepted);
    CHECK(rough_result.accepted);
    // Rougher surfaces retain more history, so the result is closer to the history colour.
    CHECK(rough_result.color.x > smooth_result.color.x);
    CHECK(rough_result.color.x <= 1.0f + 1.0e-5f);

    // A roughness change above the threshold is a material change and rejects history.
    rough.reprojected.roughness = 0.1f;
    CHECK(renderer::ssr_temporal_reject(rough, settings) ==
          renderer::SsrTemporalReject::Roughness);
}

TEST_CASE(screen_space_ssr_temporal_is_deterministic) {
    // Sample zero is the unjittered centre.
    CHECK_NEAR(renderer::ssr_temporal_jitter(0).x, 0.0f, 1.0e-6);
    CHECK_NEAR(renderer::ssr_temporal_jitter(0).y, 0.0f, 1.0e-6);
    for (u32 index = 0; index < 32; ++index) {
        const Vec2 first = renderer::ssr_temporal_jitter(index);
        const Vec2 second = renderer::ssr_temporal_jitter(index);
        CHECK_NEAR(first.x, second.x, 1.0e-7);
        CHECK_NEAR(first.y, second.y, 1.0e-7);
        CHECK(first.x >= -0.5f);
        CHECK(first.x <= 0.5f);
        CHECK(first.y >= -0.5f);
        CHECK(first.y <= 0.5f);
    }

    const renderer::SsrTemporalSettings settings;
    const renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    const renderer::SsrTemporalResult first =
        renderer::ssr_temporal_accumulate(inputs, settings);
    const renderer::SsrTemporalResult second =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK_NEAR(first.color.x, second.color.x, 1.0e-7);
    CHECK_NEAR(first.color.y, second.color.y, 1.0e-7);
    CHECK_NEAR(first.color.z, second.color.z, 1.0e-7);
    CHECK_NEAR(first.confidence, second.confidence, 1.0e-7);
}

TEST_CASE(screen_space_ssr_camera_cut_detects) {
    const Mat4 previous = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f},
                                           {0.0f, 1.0f, 0.0f});
    CHECK(!renderer::ssr_camera_cut(previous, previous, 45.0f, 100.0f));
    // A two-degree turn is not a cut.
    const Mat4 small =
        Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.05f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    CHECK(!renderer::ssr_camera_cut(previous, small, 45.0f, 100.0f));
    // A 90-degree turn is.
    const Mat4 turn = Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                                       {0.0f, 1.0f, 0.0f});
    CHECK(renderer::ssr_camera_cut(previous, turn, 45.0f, 100.0f));
    // A teleport over the distance threshold is.
    const Mat4 jump = Mat4::look_at_rh({0.0f, 0.0f, -200.0f}, {0.0f, 0.0f, -201.0f},
                                       {0.0f, 1.0f, 0.0f});
    CHECK(renderer::ssr_camera_cut(previous, jump, 45.0f, 100.0f));
    CHECK(!renderer::ssr_camera_cut(previous, jump, 45.0f, 0.0f));
}

TEST_CASE(screen_space_ssr_camera_cut_detects_compound_turns) {
    const auto view = [](f32 yaw_degrees, f32 pitch_degrees) {
        const f32 yaw = radians(yaw_degrees);
        const f32 pitch = radians(pitch_degrees);
        const Vec3 forward{std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                           -std::cos(yaw) * std::cos(pitch)};
        return Mat4::look_at_rh(Vec3{0.0f, 0.0f, 0.0f}, forward, Vec3{0.0f, 1.0f, 0.0f});
    };
    // A yaw-only rotation of 60 degrees is a cut.
    CHECK(renderer::ssr_camera_cut(view(0.0f, 0.0f), view(60.0f, 0.0f), 45.0f, 100.0f));
    // A yaw+pitch turn whose total angle is 60 degrees must also be a cut. Reading the wrong
    // matrix column under-reports this as ~41 degrees.
    CHECK(renderer::ssr_camera_cut(view(45.0f, 0.0f), view(45.0f, 60.0f), 45.0f, 100.0f));
    CHECK(!renderer::ssr_camera_cut(view(45.0f, 0.0f), view(45.0f, 30.0f), 45.0f, 100.0f));
    // A pure roll keeps the forward vector but must still discard history.
    const Mat4 rolled = Mat4::rotation_z(radians(180.0f)) * view(0.0f, 0.0f);
    CHECK(renderer::ssr_camera_cut(view(0.0f, 0.0f), rolled, 45.0f, 100.0f));
}

TEST_CASE(screen_space_ssr_temporal_miss_consumes_no_history) {
    renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.current = {{0.2f, 0.2f, 0.2f}, 0.0f}; // IBL fallback, no hit
    inputs.history = {{1.0f, 0.0f, 0.0f}, 1.0f};
    inputs.neighbourhood.fill(inputs.current);
    renderer::SsrTemporalSettings settings;
    const renderer::SsrTemporalResult miss =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(!miss.accepted);
    CHECK(miss.confidence == 0.0f);
    CHECK_NEAR(miss.color.x, 0.2f, 1.0e-6f);
    // The resolve input is a miss, but the persistent history keeps the last valid sample so an
    // alternating hit/miss pixel does not restart accumulation.
    CHECK_NEAR(miss.persistent.color.x, inputs.history.color.x, 1.0e-6f);
    CHECK_NEAR(miss.persistent.confidence, inputs.history.confidence, 1.0e-6f);

    // A hit in a neighbour tap does not resurrect a miss either: the miss colour is not a
    // reflection sample and the composite must not blend it over the lit scene.
    inputs.neighbourhood[0] = {{0.9f, 0.1f, 0.1f}, 1.0f};
    const renderer::SsrTemporalResult miss_with_hit_neighbour =
        renderer::ssr_temporal_accumulate(inputs, settings);
    CHECK(!miss_with_hit_neighbour.accepted);
    CHECK(miss_with_hit_neighbour.confidence == 0.0f);
}

TEST_CASE(screen_space_ssr_temporal_rejects_a_degenerate_normal) {
    const renderer::SsrTemporalSettings settings{};
    const Vec3 invalid[] = {
        Vec3{0.0f, 0.0f, 0.0f},
        // Below the shader's 1e-12 squared-length threshold; normalizing it would accept a
        // direction the GPU rejects.
        Vec3{1.0e-7f, 0.0f, 0.0f},
        Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 1.0f},
        Vec3{std::numeric_limits<f32>::infinity(), 0.0f, 1.0f},
        Vec3{0.0f, -std::numeric_limits<f32>::infinity(), 1.0f},
    };
    for (const Vec3& normal : invalid) {
        renderer::SsrTemporalInputs inputs = make_temporal_inputs();
        inputs.reprojected.normal = normal;
        CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
              renderer::SsrTemporalReject::Normal);

        inputs = make_temporal_inputs();
        inputs.surface.normal = normal;
        CHECK(renderer::ssr_temporal_reject(inputs, settings) ==
              renderer::SsrTemporalReject::Normal);
    }

    // The rule is positional, not a side effect of a positive normal_rejection threshold: a
    // threshold of zero must not admit a degenerate normal on either side.
    renderer::SsrTemporalSettings permissive = settings;
    permissive.normal_rejection = 0.0f;
    renderer::SsrTemporalInputs inputs = make_temporal_inputs();
    inputs.reprojected.normal = Vec3{0.0f, 0.0f, 0.0f};
    CHECK(renderer::ssr_temporal_reject(inputs, permissive) ==
          renderer::SsrTemporalReject::Normal);
}

TEST_CASE(screen_space_ssr_history_slots_and_miss_handoff) {
    // The pass reads slot `frame % 3` and writes `(slot + 1) % 3`. The helper is the same code
    // path record_temporal() uses; the ring is three textures, so read and write never alias.
    for (u64 frame = 0; frame < 8u; ++frame) {
        const renderer::SsrHistorySlots slots = renderer::ssr_history_slots(frame);
        CHECK(slots.read == static_cast<u32>(frame % 3u));
        CHECK(slots.write == static_cast<u32>((frame + 1u) % 3u));
        CHECK(slots.read != slots.write);
    }

    // Frame 1 reads what frame 0 wrote; frame 2 reads what frame 1 wrote. A miss on frame 1 must
    // forward the persistent history (not the fallback colour) into the slot frame 2 reads.
    const renderer::SsrHistorySlots frame0 = renderer::ssr_history_slots(0u);
    const renderer::SsrHistorySlots frame1 = renderer::ssr_history_slots(1u);
    const renderer::SsrHistorySlots frame2 = renderer::ssr_history_slots(2u);
    REQUIRE(frame1.read == frame0.write);
    REQUIRE(frame2.read == frame1.write);
    REQUIRE(frame0.read == frame2.write);

    const renderer::SsrTemporalSettings settings;
    renderer::SsrTemporalInputs first = make_temporal_inputs();
    const renderer::SsrTemporalResult first_result =
        renderer::ssr_temporal_accumulate(first, settings);
    REQUIRE(first_result.accepted);

    renderer::SsrTemporalInputs second = make_temporal_inputs();
    second.current = {{0.2f, 0.2f, 0.2f}, 0.0f}; // IBL fallback miss
    second.history = first_result.persistent;
    second.neighbourhood.fill(second.current);
    const renderer::SsrTemporalResult second_result =
        renderer::ssr_temporal_accumulate(second, settings);
    CHECK(!second_result.accepted);
    CHECK_NEAR(second_result.persistent.color.x, first_result.persistent.color.x, 1.0e-6f);
    CHECK_NEAR(second_result.persistent.color.y, first_result.persistent.color.y, 1.0e-6f);
    CHECK_NEAR(second_result.persistent.color.z, first_result.persistent.color.z, 1.0e-6f);
    CHECK_NEAR(second_result.persistent.confidence, first_result.persistent.confidence, 1.0e-6f);

    renderer::SsrTemporalInputs third = make_temporal_inputs();
    third.history = second_result.persistent;
    const renderer::SsrTemporalResult third_result =
        renderer::ssr_temporal_accumulate(third, settings);
    CHECK(third_result.accepted);
    CHECK(third_result.confidence > 0.0f);
}

TEST_CASE(screen_space_passes_register_in_graph) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_passes_register_in_graph");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_passes_register_in_graph: no compute/storage images\n");
        return;
    }

    rhi::TextureDesc depth_desc;
    depth_desc.width = 32;
    depth_desc.height = 32;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    depth_desc.name = "screen_space_test_depth";
    auto depth = device.create_texture(depth_desc);
    REQUIRE(depth != nullptr);

    rhi::TextureDesc color_desc;
    color_desc.width = 32;
    color_desc.height = 32;
    color_desc.format = rhi::TextureFormat::Rgba16Float;
    color_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    color_desc.name = "screen_space_test_color";
    auto color = device.create_texture(color_desc);
    REQUIRE(color != nullptr);

    rhi::TextureDesc velocity_desc;
    velocity_desc.width = 32;
    velocity_desc.height = 32;
    velocity_desc.format = rhi::TextureFormat::Rg16Float;
    velocity_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    velocity_desc.name = "screen_space_test_velocity";
    auto velocity = device.create_texture(velocity_desc);
    REQUIRE(velocity != nullptr);

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsaoPass ssao;
    REQUIRE(ssao.create(device, shaders / "ssao.comp.spv", shaders / "ssao_blur.comp.spv"));
    renderer::SsrPass ssr;
    REQUIRE(ssr.create(device, shaders / "ssr_trace.comp.spv", shaders / "ssr_resolve.frag.spv",
                       shaders / "fullscreen.vert.spv", shaders / "ssr_temporal.comp.spv"));
    renderer::ScreenSpaceComposite composite;
    REQUIRE(composite.create(device, shaders / "fullscreen.vert.spv",
                             shaders / "screen_space_composite.frag.spv"));

    renderer::FrameGraph graph(device);
    const renderer::TextureHandle depth_handle = graph.import_texture(*depth);
    const renderer::TextureHandle color_handle = graph.import_texture(*color);
    const renderer::TextureHandle velocity_handle = graph.import_texture(*velocity);
    CHECK(depth_handle != renderer::FrameGraph::kInvalid);
    CHECK(color_handle != renderer::FrameGraph::kInvalid);
    CHECK(velocity_handle != renderer::FrameGraph::kInvalid);

    renderer::ScreenSpaceView view;
    view.view = Mat4::identity();
    view.projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = 32;
    view.height = 32;

    renderer::SsaoInputs ssao_inputs;
    ssao_inputs.depth = depth_handle;
    const renderer::TextureHandle ao =
        ssao.add_to_graph(graph, ssao_inputs, view, renderer::SsaoSettings{});
    CHECK(ao != renderer::FrameGraph::kInvalid);

    renderer::SsrInputs ssr_inputs;
    ssr_inputs.depth = depth_handle;
    ssr_inputs.scene_color = color_handle;
    ssr_inputs.velocity = velocity_handle;
    const renderer::TextureHandle reflection =
        ssr.add_to_graph(graph, ssr_inputs, view, renderer::SsrSettings{});
    CHECK(reflection != renderer::FrameGraph::kInvalid);

    renderer::ScreenSpaceCompositeInputs composite_inputs;
    composite_inputs.scene_color = color_handle;
    composite_inputs.depth = depth_handle;
    composite_inputs.ao = ao;
    composite_inputs.reflection = reflection;
    const renderer::TextureHandle output = composite.add_to_graph(
        graph, composite_inputs, view, renderer::ScreenSpaceCompositeSettings{});
    CHECK(output != renderer::FrameGraph::kInvalid);

    // The composite target is not presented by this test; a side effect keeps the chain live.
    graph.add_side_effect(output);
    graph.compile();
    CHECK(graph.live_pass_count() >= 6);
}

// The GBuffer normal is world-space; SSAO's kernel and reconstructed fallback are view-space.
// A rotated view therefore has to rotate the sampled normal. The existing GPU checks use an
// identity view, where "do not rotate" and "rotate" are indistinguishable, so this test uses a
// 90-degree camera and compares the actual AO against the CPU visibility oracle and against the
// identity-view (unrotated) result.
TEST_CASE(screen_space_ssao_rotated_view_normal_gpu_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssao_rotated_view_normal_gpu_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf(
            "    SKIP screen_space_ssao_rotated_view_normal_gpu_cpu: no compute/storage images\n");
        return;
    }

    constexpr u32 kSize = 64;
    constexpr u32 kHalf = 32;
    const auto make_texture = [&](rhi::TextureFormat format, const char* name) {
        rhi::TextureDesc desc;
        desc.width = kSize;
        desc.height = kSize;
        desc.format = format;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return device.create_texture(desc);
    };
    auto depth = make_texture(rhi::TextureFormat::R32Float, "ssao_rotated_depth");
    auto raw_normals = make_texture(rhi::TextureFormat::Rgba16Float, "ssao_rotated_normals");
    auto encoded_normals =
        make_texture(rhi::TextureFormat::Rgba16Float, "ssao_rotated_normals_encoded");
    auto view_normals = make_texture(rhi::TextureFormat::Rgba16Float, "ssao_view_normals");
    REQUIRE(depth != nullptr);
    REQUIRE(raw_normals != nullptr);
    REQUIRE(encoded_normals != nullptr);
    REQUIRE(view_normals != nullptr);

    const Mat4 projection = Mat4::perspective_rh_zo(radians(60.0f), 1.0f, 0.1f, 100.0f);
    // Left half: an occluder 0.6 m in front of the shaded plane. Right half: the plane itself.
    const f32 occluder_depth = depth_at_view_z(projection, -4.4f);
    const f32 plane_depth = depth_at_view_z(projection, -5.0f);
    std::vector<f32> depth_data(static_cast<usize>(kSize) * kSize, plane_depth);
    std::vector<u16> raw_normal_data(static_cast<usize>(kSize) * kSize * 4u);
    std::vector<u16> encoded_normal_data(static_cast<usize>(kSize) * kSize * 4u);
    std::vector<u16> view_normal_data(static_cast<usize>(kSize) * kSize * 4u);
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const usize pixel = static_cast<usize>(y) * kSize + x;
            depth_data[pixel] = x < kSize / 2u ? occluder_depth : plane_depth;
            // A world-space plane normal +Y. The 90-degree X view rotation maps it to view-space
            // +Z (towards the camera); an unrotated shader instead sees a normal perpendicular to
            // the view axis. `view_normals` holds the expected post-rotation value for the parity
            // run.
            raw_normal_data[pixel * 4u + 0u] = to_half(0.0f);
            raw_normal_data[pixel * 4u + 1u] = to_half(1.0f);
            raw_normal_data[pixel * 4u + 2u] = to_half(0.0f);
            raw_normal_data[pixel * 4u + 3u] = to_half(1.0f);
            encoded_normal_data[pixel * 4u + 0u] = to_half(0.5f);
            encoded_normal_data[pixel * 4u + 1u] = to_half(1.0f);
            encoded_normal_data[pixel * 4u + 2u] = to_half(0.5f);
            encoded_normal_data[pixel * 4u + 3u] = to_half(1.0f);
            view_normal_data[pixel * 4u + 0u] = to_half(0.0f);
            view_normal_data[pixel * 4u + 1u] = to_half(0.0f);
            view_normal_data[pixel * 4u + 2u] = to_half(1.0f);
            view_normal_data[pixel * 4u + 3u] = to_half(1.0f);
        }
    }
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*raw_normals, raw_normal_data.data(),
                                  raw_normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*encoded_normals, encoded_normal_data.data(),
                                  encoded_normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*view_normals, view_normal_data.data(),
                                  view_normal_data.size() * sizeof(u16)));

    renderer::ScreenSpaceView rotated;
    rotated.view = Mat4::rotation_x(radians(90.0f));
    rotated.projection = projection;
    rotated.near_plane = 0.1f;
    rotated.far_plane = 100.0f;
    rotated.width = kSize;
    rotated.height = kSize;
    renderer::ScreenSpaceView identity = rotated;
    identity.view = Mat4::identity();

    // The CPU oracle states the contract the shader must implement: the rotated (view-space)
    // normal faces the occluder, the world normal does not. `ssao_visibility` consumes view space.
    const Vec3 view_position{0.0f, 0.0f, -5.0f};
    const std::array<Vec3, 1> occluder = {Vec3{0.0f, 0.0f, -4.6f}};
    const f32 view_normal_visibility =
        renderer::ssao_visibility(view_position, Vec3{0.0f, 0.0f, 1.0f}, occluder, 0.55f, 0.5f,
                                  0.015f);
    const f32 world_normal_visibility =
        renderer::ssao_visibility(view_position, Vec3{0.0f, 1.0f, 0.0f}, occluder, 0.55f, 0.5f,
                                  0.015f);
    CHECK(view_normal_visibility < 0.2f);
    CHECK(world_normal_visibility > 0.99f);

    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsaoPass ssao;
    REQUIRE(ssao.create(device, shaders / "ssao.comp.spv", shaders / "ssao_blur.comp.spv"));

    renderer::SsaoSettings settings;
    settings.radius = 0.55f;
    settings.intensity = 1.0f;
    settings.bias = 0.015f;
    settings.thickness = 0.5f;
    settings.power = 1.0f;

    const auto run_ssao = [&](const renderer::ScreenSpaceView& view, rhi::Texture& normals,
                              bool encoded) -> std::vector<u8> {
        renderer::FrameGraph graph(device);
        renderer::SsaoInputs inputs;
        inputs.depth = graph.import_texture(*depth);
        inputs.normals = graph.import_texture(normals);
        inputs.normals_encoded = encoded;
        const renderer::TextureHandle ao = ssao.add_to_graph(graph, inputs, view, settings);
        CHECK(ao != renderer::FrameGraph::kInvalid);
        if (ao == renderer::FrameGraph::kInvalid) {
            return {};
        }
        graph.add_side_effect(ao);
        graph.compile();
        CHECK(device.begin_frame());
        graph.set_backbuffer(device.backbuffer());
        graph.execute(device.command_list());
        device.end_frame();
        device.wait_idle();

        rhi::Texture* target = graph.texture(ao);
        CHECK(target != nullptr);
        const u64 bytes = static_cast<u64>(kHalf) * kHalf * 4u;
        auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
        CHECK(staging != nullptr);
        if (target == nullptr || staging == nullptr) {
            return {};
        }
        CHECK(device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*target, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*target, *staging);
        }));
        std::vector<u8> pixels(static_cast<usize>(bytes), 0u);
        CHECK(staging->read(pixels.data(), bytes));
        return pixels;
    };

    const std::vector<u8> rotated_pixels = run_ssao(rotated, *raw_normals, false);
    // The reference for "the shader rotated correctly": the same view-space normal supplied
    // directly to an identity view. The world-normal run is the bug case.
    const std::vector<u8> view_parity_pixels = run_ssao(identity, *view_normals, false);
    const std::vector<u8> identity_pixels = run_ssao(identity, *raw_normals, false);
    const std::vector<u8> encoded_pixels = run_ssao(rotated, *encoded_normals, true);

    // Average a few half-res columns immediately right of the depth step, where the kernel
    // reaches the occluder.
    const auto average_column = [&](const std::vector<u8>& pixels) {
        f64 sum = 0.0;
        u32 count = 0;
        for (u32 y = 0; y < kHalf; ++y) {
            for (u32 x = 16; x <= 19; ++x) {
                const usize index = (static_cast<usize>(y) * kHalf + x) * 4u;
                sum += static_cast<f64>(pixels[index]) / 255.0;
                ++count;
            }
        }
        return static_cast<f32>(sum / static_cast<f64>(count));
    };
    const f32 rotated_average = average_column(rotated_pixels);
    const f32 view_parity_average = average_column(view_parity_pixels);
    const f32 identity_average = average_column(identity_pixels);
    const f32 encoded_average = average_column(encoded_pixels);
    std::printf(
        "    SSAO rotated-view AO: rotated %.4f, view-space reference %.4f, "
        "identity world-normal %.4f, encoded %.4f\n",
        static_cast<double>(rotated_average), static_cast<double>(view_parity_average),
        static_cast<double>(identity_average), static_cast<double>(encoded_average));

    // Rotating the sampled world normal into view space must reproduce the explicit view-space
    // normal run. Using the world normal unrotated does not.
    CHECK_NEAR(rotated_average, view_parity_average, 2.0f / 255.0f);
    CHECK(std::fabs(rotated_average - identity_average) > 0.05f);
    CHECK_NEAR(encoded_average, rotated_average, 2.0f / 255.0f);
}

TEST_CASE(screen_space_ssr_temporal_gpu_cpu_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssr_temporal_gpu_cpu_parity");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_temporal_gpu_cpu_parity: no compute/storage images\n");
        return;
    }

    constexpr u32 kFull = 16;
    constexpr u32 kHalf = 8;
    constexpr u32 kHalfPixels = kHalf * kHalf;
    constexpr u32 kFullPixels = kFull * kFull;

    const auto make_texture = [&](u32 width, u32 height, rhi::TextureFormat format,
                                  rhi::TextureUsage usage, const char* name) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = usage;
        desc.name = name;
        return device.create_texture(desc);
    };
    auto trace = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_temporal_parity_trace");
    auto history = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                "ssr_temporal_parity_history");
    auto depth = make_texture(kFull, kFull, rhi::TextureFormat::R32Float,
                              rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                              "ssr_temporal_parity_depth");
    auto velocity_tex = make_texture(kFull, kFull, rhi::TextureFormat::Rg16Float,
                                     rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                     "ssr_temporal_parity_velocity");
    auto normals = make_texture(kFull, kFull, rhi::TextureFormat::Rgba16Float,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                "ssr_temporal_parity_normal");
    auto material = make_texture(kFull, kFull, rhi::TextureFormat::Rgba8Unorm,
                                 rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                                 "ssr_temporal_parity_material");
    auto output = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                               rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                                   rhi::TextureUsage::TransferSrc,
                               "ssr_temporal_parity_output");
    auto persistent = make_texture(kHalf, kHalf, rhi::TextureFormat::Rgba16Float,
                                   rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                                       rhi::TextureUsage::TransferSrc,
                                   "ssr_temporal_parity_persistent");
    REQUIRE(trace != nullptr);
    REQUIRE(history != nullptr);
    REQUIRE(depth != nullptr);
    REQUIRE(velocity_tex != nullptr);
    REQUIRE(normals != nullptr);
    REQUIRE(material != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(persistent != nullptr);

    std::vector<u16> trace_data(kHalfPixels * 4u);
    std::vector<u16> history_data(kHalfPixels * 4u);
    std::vector<f32> depth_data(kFullPixels, 0.5f);
    std::vector<u16> velocity_data(kFullPixels * 2u, 0);
    std::vector<u16> normal_data(kFullPixels * 4u);
    std::vector<u8> material_data(kFullPixels * 4u);
    for (u32 y = 0; y < kHalf; ++y) {
        for (u32 x = 0; x < kHalf; ++x) {
            const usize index = (static_cast<usize>(y) * kHalf + x) * 4u;
            trace_data[index + 0u] = to_half(static_cast<f32>(x) / 7.0f);
            trace_data[index + 1u] = to_half(static_cast<f32>(y) / 7.0f);
            trace_data[index + 2u] = to_half(0.5f);
            // Pixel (0,0) is a trace miss: confidence 0 with a fallback colour. The accumulator
            // must keep it at confidence 0 even though the history and neighbours are hits.
            trace_data[index + 3u] = to_half((x == 0u && y == 0u) ? 0.0f : 1.0f);
            history_data[index + 0u] = to_half(0.2f);
            history_data[index + 1u] = to_half(0.4f);
            history_data[index + 2u] = to_half(0.6f);
            history_data[index + 3u] = to_half(1.0f);
        }
    }
    for (u32 index = 0; index < kFullPixels; ++index) {
        normal_data[index * 4u + 0u] = to_half(0.0f);
        normal_data[index * 4u + 1u] = to_half(0.0f);
        normal_data[index * 4u + 2u] = to_half(1.0f);
        normal_data[index * 4u + 3u] = to_half(1.0f);
        material_data[index * 4u + 0u] = 51u; // 0.2 roughness
        material_data[index * 4u + 1u] = 0u;
        material_data[index * 4u + 2u] = 255u;
        material_data[index * 4u + 3u] = 0u;
    }
    // Half pixel (0,0) is the trace miss and must keep zero velocity so it reaches the miss
    // branch; an off-screen velocity would reject it earlier. Half pixel (1,0) covers the
    // off-screen case instead.
    velocity_data[(1u * kFull + 3u) * 2u + 0u] = to_half(1.0f);
    // Half pixel (2,2): motion above the velocity threshold but still on screen.
    velocity_data[(5u * kFull + 5u) * 2u + 0u] = to_half(0.26f);
    // Pixel 2: move one full-res texel left onto a different depth.
    velocity_data[(1u * kFull + 5u) * 2u + 0u] = to_half(1.0f / kFull);
    depth_data[1u * kFull + 4u] = 0.7f;
    // Pixel 3: move one full-res texel left onto a different normal.
    velocity_data[(1u * kFull + 7u) * 2u + 0u] = to_half(1.0f / kFull);
    normal_data[(1u * kFull + 6u) * 4u + 0u] = to_half(1.0f);
    normal_data[(1u * kFull + 6u) * 4u + 2u] = to_half(0.0f);
    // Pixel 4: move one full-res texel left onto a different roughness.
    velocity_data[(1u * kFull + 9u) * 2u + 0u] = to_half(1.0f / kFull);
    material_data[(1u * kFull + 8u) * 4u + 0u] = 200u;
    // A zero normal must take the same rejection path on both sides. Use a pixel with zero
    // velocity and no earlier rejection so the normal rule is actually the one that fires.
    for (u32 component = 0u; component < 3u; ++component) {
        normal_data[(13u * kFull + 13u) * 4u + component] = to_half(0.0f);
    }

    REQUIRE(device.upload_texture(*trace, trace_data.data(), trace_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*history, history_data.data(), history_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*depth, depth_data.data(), depth_data.size() * sizeof(f32)));
    REQUIRE(device.upload_texture(*velocity_tex, velocity_data.data(),
                                  velocity_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*normals, normal_data.data(), normal_data.size() * sizeof(u16)));
    REQUIRE(device.upload_texture(*material, material_data.data(), material_data.size()));

    struct TemporalParityParams {
        Vec4 viewport;
        Vec4 params0;
        Vec4 params1;
        Vec4 params2;
        Vec4 params3;
    };
    static_assert(sizeof(TemporalParityParams) == 80);

    TemporalParityParams params{};
    params.viewport = Vec4(static_cast<f32>(kFull), static_cast<f32>(kFull),
                           static_cast<f32>(kHalf), static_cast<f32>(kHalf));
    params.params0 = Vec4(0.88f, 1.0f, 0.08f, 0.90f);
    params.params1 = Vec4(0.12f, 0.25f, 0.0f, 0.08f);
    params.params2 = Vec4(0.1f, 200.0f, 1.0f, 1.0f);
    params.params3 = Vec4(0.70f, 0.22f, 0.0f, 0.0f);
    auto uniform = device.create_buffer(&params, sizeof(params), rhi::BufferUsage::Uniform);
    REQUIRE(uniform != nullptr);

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    auto point_sampler = device.create_sampler(point_desc);
    REQUIRE(point_sampler != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_uniform_buffer(0, *uniform, sizeof(params));
    set->write_combined_image_sampler(1, *trace, *point_sampler);
    set->write_combined_image_sampler(2, *history, *point_sampler);
    set->write_combined_image_sampler(3, *depth, *point_sampler);
    set->write_combined_image_sampler(4, *velocity_tex, *point_sampler);
    set->write_combined_image_sampler(5, *normals, *point_sampler);
    set->write_combined_image_sampler(6, *material, *point_sampler);
    set->write_storage_image(7, *output);
    set->write_storage_image(8, *persistent);

    const std::filesystem::path shader_path = effect_shader_dir() / "ssr_temporal.comp.spv";
    std::ifstream shader_file(shader_path, std::ios::binary | std::ios::ate);
    REQUIRE(static_cast<bool>(shader_file));
    const std::streamsize shader_size = shader_file.tellg();
    std::vector<u8> spirv(static_cast<usize>(shader_size));
    shader_file.seekg(0, std::ios::beg);
    shader_file.read(reinterpret_cast<char*>(spirv.data()), shader_size);
    REQUIRE(shader_file.good() || shader_file.eof());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "ssr-temporal-parity";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u64 readback_bytes = static_cast<u64>(kHalfPixels) * 4u * sizeof(u16);
    auto staging = device.create_buffer(nullptr, readback_bytes, rhi::BufferUsage::Staging);
    auto staging_persistent =
        device.create_buffer(nullptr, readback_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(staging_persistent != nullptr);

    const auto run = [&](f32 clamp_scale) {
        params.params0.y = clamp_scale;
        (void)uniform->write(&params, sizeof(params));
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*output, rhi::TextureLayout::General);
            commands.transition(*persistent, rhi::TextureLayout::General);
            commands.bind_compute_pipeline(*pipeline);
            commands.bind_compute_descriptor_set(0, *set);
            commands.dispatch(1);
            commands.transition(*output, rhi::TextureLayout::TransferSrc);
            commands.transition(*persistent, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*output, *staging);
            commands.copy_texture_to_buffer(*persistent, *staging_persistent);
        });
        CHECK(submitted);
        std::vector<u16> captured(kHalfPixels * 4u);
        std::vector<u16> persistent_captured(kHalfPixels * 4u);
        CHECK(staging->read(captured.data(), readback_bytes));
        CHECK(staging_persistent->read(persistent_captured.data(), readback_bytes));
        return std::pair<std::vector<u16>, std::vector<u16>>{std::move(captured),
                                                             std::move(persistent_captured)};
    };

    const auto full_index = [](u32 x, u32 y) { return y * kFull + x; };
    const auto half_index = [](u32 x, u32 y) { return y * kHalf + x; };
    const auto sanitize = [](i32 value, i32 maximum) { return std::clamp(value, 0, maximum); };

    const auto compare = [&](f32 clamp_scale) {
        const auto [captured, persistent_captured] = run(clamp_scale);
        f32 maximum_error = 0.0f;
        for (u32 y = 0; y < kHalf; ++y) {
            for (u32 x = 0; x < kHalf; ++x) {
                renderer::SsrTemporalInputs inputs;
                inputs.uv = Vec2{(static_cast<f32>(x) * 2.0f + 1.5f) / static_cast<f32>(kFull),
                                 (static_cast<f32>(y) * 2.0f + 1.5f) / static_cast<f32>(kFull)};
                const u32 current_x = x * 2u + 1u;
                const u32 current_y = y * 2u + 1u;
                const usize current_trace = half_index(x, y) * 4u;
                inputs.current.color = {
                    from_half(trace_data[current_trace + 0u]),
                    from_half(trace_data[current_trace + 1u]),
                    from_half(trace_data[current_trace + 2u])};
                inputs.current.confidence = from_half(trace_data[current_trace + 3u]);
                const usize current_full = full_index(current_x, current_y);
                inputs.surface.depth = depth_data[current_full];
                inputs.surface.normal = {from_half(normal_data[current_full * 4u + 0u]),
                                         from_half(normal_data[current_full * 4u + 1u]),
                                         from_half(normal_data[current_full * 4u + 2u])};
                inputs.surface.roughness =
                    static_cast<f32>(material_data[current_full * 4u + 0u]) / 255.0f;
                inputs.velocity = {from_half(velocity_data[current_full * 2u + 0u]),
                                   from_half(velocity_data[current_full * 2u + 1u])};

                const Vec2 previous_uv = inputs.uv - inputs.velocity;
                const i32 previous_x =
                    sanitize(static_cast<i32>(previous_uv.x * kFull), static_cast<i32>(kFull) - 1);
                const i32 previous_y =
                    sanitize(static_cast<i32>(previous_uv.y * kFull), static_cast<i32>(kFull) - 1);
                const usize previous_full =
                    full_index(static_cast<u32>(previous_x), static_cast<u32>(previous_y));
                inputs.reprojected.depth = depth_data[previous_full];
                inputs.reprojected.normal = {from_half(normal_data[previous_full * 4u + 0u]),
                                             from_half(normal_data[previous_full * 4u + 1u]),
                                             from_half(normal_data[previous_full * 4u + 2u])};
                inputs.reprojected.roughness =
                    static_cast<f32>(material_data[previous_full * 4u + 0u]) / 255.0f;
                const i32 history_x =
                    sanitize(static_cast<i32>(previous_uv.x * kHalf), static_cast<i32>(kHalf) - 1);
                const i32 history_y =
                    sanitize(static_cast<i32>(previous_uv.y * kHalf), static_cast<i32>(kHalf) - 1);
                const usize history_pixel =
                    half_index(static_cast<u32>(history_x), static_cast<u32>(history_y)) * 4u;
                inputs.history.color = {from_half(history_data[history_pixel + 0u]),
                                        from_half(history_data[history_pixel + 1u]),
                                        from_half(history_data[history_pixel + 2u])};
                inputs.history.confidence = from_half(history_data[history_pixel + 3u]);

                for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
                    for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                        const i32 tap_x =
                            sanitize(static_cast<i32>(x) + offset_x, static_cast<i32>(kHalf) - 1);
                        const i32 tap_y =
                            sanitize(static_cast<i32>(y) + offset_y, static_cast<i32>(kHalf) - 1);
                        const usize tap = half_index(static_cast<u32>(tap_x),
                                                     static_cast<u32>(tap_y)) * 4u;
                        renderer::SsrTemporalSample& sample = inputs.neighbourhood
                            [static_cast<usize>((offset_y + 1) * 3 + offset_x + 1)];
                        sample.color = {from_half(trace_data[tap + 0u]),
                                        from_half(trace_data[tap + 1u]),
                                        from_half(trace_data[tap + 2u])};
                        sample.confidence = from_half(trace_data[tap + 3u]);
                    }
                }

                renderer::SsrTemporalSettings settings;
                settings.clamp_scale = clamp_scale;
                const renderer::SsrTemporalResult expected =
                    renderer::ssr_temporal_accumulate(inputs, settings);
                const usize output_index = half_index(x, y) * 4u;
                maximum_error =
                    std::max({maximum_error,
                              std::fabs(expected.color.x - from_half(captured[output_index + 0u])),
                              std::fabs(expected.color.y - from_half(captured[output_index + 1u])),
                              std::fabs(expected.color.z - from_half(captured[output_index + 2u])),
                              std::fabs(expected.confidence -
                                        from_half(captured[output_index + 3u])),
                              std::fabs(expected.persistent.color.x -
                                        from_half(persistent_captured[output_index + 0u])),
                              std::fabs(expected.persistent.color.y -
                                        from_half(persistent_captured[output_index + 1u])),
                              std::fabs(expected.persistent.color.z -
                                        from_half(persistent_captured[output_index + 2u])),
                              std::fabs(expected.persistent.confidence -
                                        from_half(persistent_captured[output_index + 3u]))});
            }
        }
        CHECK(maximum_error < 2.0e-3f);
    };

    compare(1.0f);
    compare(200.0f);
}

TEST_CASE(screen_space_ssao_requires_depth) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("screen_space_ssao_requires_depth");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        return;
    }
    const std::filesystem::path shaders = effect_shader_dir();
    renderer::SsaoPass ssao;
    if (!ssao.create(device, shaders / "ssao.comp.spv", shaders / "ssao_blur.comp.spv")) {
        return;
    }
    renderer::FrameGraph graph(device);
    renderer::SsaoInputs inputs;
    const renderer::TextureHandle result =
        ssao.add_to_graph(graph, inputs, make_view(), renderer::SsaoSettings{});
    CHECK(result == renderer::FrameGraph::kInvalid);
    CHECK(graph.pass_count() == 0);
}
