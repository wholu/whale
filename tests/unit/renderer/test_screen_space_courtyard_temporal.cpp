// test_screen_space_courtyard_temporal.cpp - Courtyard temporal and history readback.
//
// Split out of tests/unit/renderer/test_screen_space_courtyard.cpp by the
// module-layout split lane. The cases moved verbatim; the shared helpers now live in
// test_screen_space_courtyard_shared.h.

#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/renderer/ScreenSpace.h"
#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

// ---------------------------------------------------------------------------------------------
// Multi-frame GPU readback through a real SsrPass
// ---------------------------------------------------------------------------------------------
//
// These tests drive the cached FrameGraph once per frame with begin_frame()/end_frame() so the
// pass sees a real monotonically increasing Device::frame_index(). That is the only way to observe
// the temporal kRing rotation, the persistent-history handoff and the per-frame Hi-Z gate through
// the production descriptor sets and barriers instead of the standalone shader dispatch.


#include "test_screen_space_courtyard_shared.h"

TEST_CASE(screen_space_ssr_courtyard_temporal_readback) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::string readback_dir = "\"" + directory.string() + "\"";
    const ReadbackRun run = run_pbr_readback(
        directory, "--courtyard --deferred --ssr --headless --deterministic --no-taa "
                   "--validation --width 480 --height 270 --frames 4 --ssr-readback " +
                       readback_dir);
    if (run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_temporal_readback: %s\n",
                    run.log.c_str());
        std::filesystem::remove_all(directory);
        return;
    }
    if (run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard SSR temporal sample failed (exit %d):\n%s\n", run.exit_code,
                    run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    CourtyardReadback readback;
    std::string load_error;
    REQUIRE(load_courtyard_readback(directory, readback, load_error));
    REQUIRE(readback.temporal);
    REQUIRE(readback.has_normals);
    REQUIRE(readback.has_material);

    const auto sample_trace = [&readback](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrTemporalSample{readback_color(readback.trace, pixel),
                                           readback_confidence(readback.trace, pixel)};
    };
    const auto sample_history = [&readback](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrTemporalSample{readback_color(readback.history_read, pixel),
                                           readback_confidence(readback.history_read, pixel)};
    };

    u32 compared = 0;
    u32 accepted = 0;
    u32 output_mismatches = 0;
    u32 persistent_mismatches = 0;
    f32 maximum_color_error = 0.0f;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_persistent_color_error = 0.0f;
    f32 maximum_persistent_confidence_error = 0.0f;
    renderer::SsrTemporalSettings temporal = readback.settings.temporal;
    for (u32 y = 0; y < readback.half_height; ++y) {
        for (u32 x = 0; x < readback.half_width; ++x) {
            const usize pixel = static_cast<usize>(y) * readback.half_width + x;
            const u32 full_x = std::min(x * 2u + 1u, readback.width - 1u);
            const u32 full_y = std::min(y * 2u + 1u, readback.height - 1u);
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(readback.height)};
            const Vec2 velocity{
                from_half(readback.velocity[(static_cast<usize>(full_y) * readback.width +
                                             full_x) * 2u + 0u]),
                from_half(readback.velocity[(static_cast<usize>(full_y) * readback.width +
                                             full_x) * 2u + 1u])};
            const Vec2 previous_uv = uv - velocity;

            renderer::SsrTemporalInputs inputs;
            inputs.uv = uv;
            inputs.current = sample_trace(x, y);
            inputs.velocity = velocity;
            inputs.surface.depth =
                readback.depth[static_cast<usize>(full_y) * readback.width + full_x];
            inputs.surface.normal = readback_world_normal(readback, full_x, full_y);
            inputs.surface.roughness = readback_roughness(readback, full_x, full_y);
            const u32 previous_full_x = static_cast<u32>(std::clamp(
                static_cast<i32>(previous_uv.x * static_cast<f32>(readback.width)), 0,
                static_cast<i32>(readback.width) - 1));
            const u32 previous_full_y = static_cast<u32>(std::clamp(
                static_cast<i32>(previous_uv.y * static_cast<f32>(readback.height)), 0,
                static_cast<i32>(readback.height) - 1));
            inputs.reprojected.depth = readback.depth[static_cast<usize>(previous_full_y) *
                                                          readback.width +
                                                      previous_full_x];
            inputs.reprojected.normal =
                readback_world_normal(readback, previous_full_x, previous_full_y);
            inputs.reprojected.roughness =
                readback_roughness(readback, previous_full_x, previous_full_y);
            const u32 previous_half_x = static_cast<u32>(std::clamp(
                static_cast<i32>(previous_uv.x * static_cast<f32>(readback.half_width)), 0,
                static_cast<i32>(readback.half_width) - 1));
            const u32 previous_half_y = static_cast<u32>(std::clamp(
                static_cast<i32>(previous_uv.y * static_cast<f32>(readback.half_height)), 0,
                static_cast<i32>(readback.half_height) - 1));
            inputs.history = sample_history(previous_half_x, previous_half_y);
            for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
                for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                    const u32 tap_x = static_cast<u32>(std::clamp(
                        static_cast<i32>(x) + offset_x, 0,
                        static_cast<i32>(readback.half_width) - 1));
                    const u32 tap_y = static_cast<u32>(std::clamp(
                        static_cast<i32>(y) + offset_y, 0,
                        static_cast<i32>(readback.half_height) - 1));
                    inputs.neighbourhood[static_cast<usize>((offset_y + 1) * 3 + offset_x + 1)] =
                        sample_trace(tap_x, tap_y);
                }
            }
            inputs.near_plane = readback.view.near_plane;
            inputs.far_plane = readback.view.far_plane;
            inputs.history_valid = true;
            inputs.reset = readback.frame_reset;
            const renderer::SsrTemporalResult expected =
                renderer::ssr_temporal_accumulate(inputs, temporal);
            const Vec3 gpu_color = readback_color(readback.resolve_input, pixel);
            const f32 gpu_confidence = readback_confidence(readback.resolve_input, pixel);
            maximum_color_error =
                std::max({maximum_color_error, std::fabs(gpu_color.x - expected.color.x),
                          std::fabs(gpu_color.y - expected.color.y),
                          std::fabs(gpu_color.z - expected.color.z)});
            maximum_confidence_error =
                std::max(maximum_confidence_error,
                         std::fabs(gpu_confidence - expected.confidence));
            const Vec3 gpu_persistent_color = readback_color(readback.history_write, pixel);
            const f32 gpu_persistent_confidence =
                readback_confidence(readback.history_write, pixel);
            maximum_persistent_color_error =
                std::max({maximum_persistent_color_error,
                          std::fabs(gpu_persistent_color.x - expected.persistent.color.x),
                          std::fabs(gpu_persistent_color.y - expected.persistent.color.y),
                          std::fabs(gpu_persistent_color.z - expected.persistent.color.z)});
            maximum_persistent_confidence_error =
                std::max(maximum_persistent_confidence_error,
                         std::fabs(gpu_persistent_confidence -
                                   expected.persistent.confidence));
            if (expected.accepted) {
                ++accepted;
            }
            if (std::fabs(gpu_confidence - expected.confidence) > 2.0e-3f ||
                std::fabs(gpu_color.x - expected.color.x) > 2.0e-3f ||
                std::fabs(gpu_color.y - expected.color.y) > 2.0e-3f ||
                std::fabs(gpu_color.z - expected.color.z) > 2.0e-3f) {
                ++output_mismatches;
            }
            if (std::fabs(gpu_persistent_confidence - expected.persistent.confidence) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.x - expected.persistent.color.x) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.y - expected.persistent.color.y) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.z - expected.persistent.color.z) > 2.0e-3f) {
                ++persistent_mismatches;
            }
            ++compared;
        }
    }
    CHECK(compared == readback.half_width * readback.half_height);
    CHECK(accepted > 32u);
    CHECK(output_mismatches == 0u);
    CHECK(persistent_mismatches == 0u);
    CHECK(maximum_color_error < 2.0e-3f);
    CHECK(maximum_confidence_error < 2.0e-3f);
    CHECK(maximum_persistent_color_error < 2.0e-3f);
    CHECK(maximum_persistent_confidence_error < 2.0e-3f);

    std::printf("    courtyard temporal: %ux%u half, frame %llu slots %u->%u reset %d, compared %u, "
                "accepted %u, output mismatches %u, persistent mismatches %u\n",
                readback.half_width, readback.half_height,
                static_cast<unsigned long long>(readback.frame_index),
                readback.history_read_slot, readback.history_write_slot,
                readback.frame_reset ? 1 : 0, compared, accepted, output_mismatches,
                persistent_mismatches);
    std::printf("    courtyard temporal errors: resolve max colour %.3e confidence %.3e; "
                "persistent max colour %.3e confidence %.3e\n",
                static_cast<double>(maximum_color_error),
                static_cast<double>(maximum_confidence_error),
                static_cast<double>(maximum_persistent_color_error),
                static_cast<double>(maximum_persistent_confidence_error));
    std::filesystem::remove_all(directory);
}

TEST_CASE(screen_space_ssr_courtyard_hiz_multiframe_readback) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::string readback_dir = "\"" + directory.string() + "\"";
    // The trailing five of six real courtyard frames, with the sample's existing deterministic
    // frame-indexed camera pan so the velocity buffer is a real reprojection and not a synthetic
    // constant. Hi-Z and temporal accumulation are both on: this is the production wiring.
    const ReadbackRun run = run_pbr_readback(
        directory, "--courtyard --deferred --ssr-hiz --headless --deterministic --no-taa --validation "
                   "--width 480 --height 270 --frames 6 --glint-world-motion 0.25 --ssr-readback " +
                       readback_dir + " --ssr-readback-frames 5");
    if (run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_hiz_multiframe_readback: %s\n", run.log.c_str());
        std::filesystem::remove_all(directory);
        return;
    }
    if (run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard Hi-Z multiframe sample failed (exit %d):\n%s\n", run.exit_code,
                    run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    CourtyardMultiFrame sequence;
    std::string load_error;
    REQUIRE(load_courtyard_multiframe(directory, sequence, load_error));
    REQUIRE(sequence.frames.size() >= 3u);
    const u32 frame_count = static_cast<u32>(sequence.frames.size());
    const CourtyardReadback& first = sequence.frames.front();
    REQUIRE(first.width == 480u);
    REQUIRE(first.height == 270u);
    const u32 half_pixels = first.half_width * first.half_height;

    // (a) Consecutive frame indices, the kRing history mapping and the Strata HZB ring all have
    // to advance together. No slot is recomputed from a filename: every value comes from the
    // pass accessors the frame actually used.
    std::vector<u32> hzb_slots;
    for (u32 frame = 0; frame < frame_count; ++frame) {
        const CourtyardReadback& readback = sequence.frames[frame];
        CHECK(readback.width == first.width);
        CHECK(readback.height == first.height);
        REQUIRE(readback.temporal);
        REQUIRE(readback.has_normals);
        REQUIRE(readback.has_material);
        REQUIRE(readback.hzb_present);
        CHECK(readback.hzb_build_ready);
        CHECK(readback.hzb_trace_active);
        CHECK(readback.settings.hiz_enabled);
        CHECK(readback.hzb_half_mip0);
        CHECK(readback.hzb_mip0_width == (readback.width + 1u) / 2u);
        CHECK(readback.hzb_mip0_height == (readback.height + 1u) / 2u);
        REQUIRE(readback.hzb_slot_count >= 2u);
        CHECK(readback.hzb_slot == readback.frame_index % readback.hzb_slot_count);
        const renderer::SsrHistorySlots slots = renderer::ssr_history_slots(readback.frame_index);
        CHECK(readback.history_read_slot == slots.read);
        CHECK(readback.history_write_slot == slots.write);
        hzb_slots.push_back(readback.hzb_slot);
        if (frame > 0u) {
            const CourtyardReadback& previous = sequence.frames[frame - 1u];
            CHECK(readback.frame_index == previous.frame_index + 1u);
            CHECK(readback.history_read_slot == previous.history_write_slot);
            CHECK(readback.hzb_slot != previous.hzb_slot);
        }
    }
    std::sort(hzb_slots.begin(), hzb_slots.end());
    hzb_slots.erase(std::unique(hzb_slots.begin(), hzb_slots.end()), hzb_slots.end());
    CHECK(hzb_slots.size() >= 2u);

    // The dump is the exact pyramid slot the trace consumed. Rebuild it from the same frame's
    // depth and compare every cell; then replay the CPU Hi-Z trace on those bytes.
    struct FrameReport {
        u32 gpu_hits = 0;
        u32 oracle_hits = 0;
        u32 trace_mismatches = 0;
        u32 stale_hzb_mismatches = 0;
        u32 hzb_swap_confidence_differences = 0;
        u32 complete_cells = 0;
        u32 unknown_cells = 0;
        f32 hzb_min_error = 0.0f;
        f32 hzb_max_error = 0.0f;
        f32 trace_confidence_error = 0.0f;
        f32 trace_color_error = 0.0f;
        f32 stale_confidence_error = 0.0f;
        f32 max_hzb_swap_confidence_delta = 0.0f;
        CourtyardResolveComparison resolve;
        CourtyardTemporalComparison temporal;
        CourtyardHistoryComparison handoff;
        bool handoff_checked = false;
    };
    std::vector<FrameReport> reports(frame_count);

    for (u32 frame = 0; frame < frame_count; ++frame) {
        const CourtyardReadback& readback = sequence.frames[frame];
        FrameReport& report = reports[frame];

        renderer::strata::StrataHzbBuildOptions hzb_options;
        hzb_options.half_mip0 = readback.hzb_half_mip0;
        const renderer::strata::StrataHzbPyramid expected_hzb = renderer::strata::strata_hzb_build_cpu(
            readback.width, readback.height, readback.depth, hzb_options);
        REQUIRE(expected_hzb.valid());
        REQUIRE(expected_hzb.texel_count() * 2u == readback.hzb.size());
        for (usize index = 0; index < expected_hzb.texel_count(); ++index) {
            report.hzb_min_error = std::max(
                report.hzb_min_error, std::fabs(readback.hzb[index * 2u] - expected_hzb.min_depth[index]));
            report.hzb_max_error = std::max(report.hzb_max_error, std::fabs(readback.hzb[index * 2u + 1u] -
                                                                            expected_hzb.max_depth[index]));
            if (readback.hzb[index * 2u + 1u] > 0.0f) {
                ++report.complete_cells;
            } else {
                ++report.unknown_cells;
            }
        }
        CHECK(report.hzb_min_error <= 1.0e-6f);
        CHECK(report.hzb_max_error <= 1.0e-6f);
        CHECK(report.complete_cells > 0u);
        CHECK(report.unknown_cells > 0u);

        std::vector<f32> current_expected_confidence;
        const CourtyardTraceComparison trace = compare_courtyard_trace(
            readback, true, nullptr, nullptr, readback.trace_jitter, &current_expected_confidence);
        report.gpu_hits = trace.gpu_hits;
        report.oracle_hits = trace.expected_hits;
        report.trace_mismatches = trace.hit_mismatches;
        report.trace_confidence_error = trace.maximum_confidence_error_agreed;
        report.trace_color_error = trace.maximum_color_error;
        CHECK(trace.compared == half_pixels);
        CHECK(trace.expected_hits > 32u);
        // A real moving camera and the R2 jitter move the surface sample by up to one full-res
        // texel, so a few rays classify at the thickness boundary differently on CPU and GPU.
        // Bound those separately; every agreed classification must match tightly below.
        CHECK(trace.hit_mismatches * 1000u < trace.compared);
        CHECK(trace.confidence_errors_over_2m3_agreed == 0u);
        CHECK(trace.maximum_confidence_error_agreed < 2.0e-3f);
        CHECK(trace.color_errors_over_5m3 * 2u < trace.expected_hits);
        CHECK(trace.maximum_color_error < 1.5e-1f);

        // (c) Prove the trace consumed *this* frame's pyramid. The dumped HZB equals the CPU build
        // of this frame's depth above; here the same GBuffer/depth are replayed with the farthest
        // captured frame's HZB. The oracle's ray outcome must change, so a different frame's
        // pyramid cannot explain the trace that matched the GPU on these bytes.
        const u32 far_frame = (frame_count - 1u - frame) > frame ? frame_count - 1u : 0u;
        if (far_frame != frame) {
            const CourtyardReadback& far = sequence.frames[far_frame];
            std::vector<f32> stale_expected_confidence;
            const CourtyardTraceComparison stale = compare_courtyard_trace(
                readback, true, &far.hzb, &far.hzb_layout, readback.trace_jitter, &stale_expected_confidence);
            report.stale_hzb_mismatches = stale.hit_mismatches;
            report.stale_confidence_error = stale.maximum_confidence_error_agreed;
            REQUIRE(stale_expected_confidence.size() == current_expected_confidence.size());
            for (usize texel = 0; texel < current_expected_confidence.size(); ++texel) {
                const f32 delta =
                    std::fabs(current_expected_confidence[texel] - stale_expected_confidence[texel]);
                report.max_hzb_swap_confidence_delta = std::max(report.max_hzb_swap_confidence_delta, delta);
                if (delta > 1.0e-4f) {
                    ++report.hzb_swap_confidence_differences;
                }
            }
            CHECK(report.hzb_swap_confidence_differences > 0u);
        }

        // Temporal accumulation is the resolve input in this mode; the raw trace is not.
        report.resolve = compare_courtyard_resolve(readback, &readback.resolve_input);
        CHECK(report.resolve.total == readback.width * readback.height);
        CHECK(report.resolve.compared > 32u);
        CHECK(report.resolve.underflow < 32u);
        CHECK(report.resolve.confident > 32u);
        CHECK(report.resolve.maximum_color_error < 2.0e-3f);
        CHECK(report.resolve.maximum_confidence_error < 2.0e-3f);

        report.temporal = compare_courtyard_temporal(readback);
        CHECK(report.temporal.compared == half_pixels);
        CHECK(report.temporal.accepted > 32u);
        CHECK(report.temporal.output_mismatches == 0u);
        CHECK(report.temporal.persistent_mismatches == 0u);
        CHECK(report.temporal.maximum_color_error < 2.0e-3f);
        CHECK(report.temporal.maximum_confidence_error < 2.0e-3f);
        CHECK(report.temporal.maximum_persistent_color_error < 2.0e-3f);
        CHECK(report.temporal.maximum_persistent_confidence_error < 2.0e-3f);

        // (b) Cross-frame persistence: the GPU history_read slot of this frame is the CPU
        // persistent value the previous frame's oracle wrote, texel for texel.
        if (frame > 0u) {
            report.handoff =
                compare_persistent_to_history(reports[frame - 1u].temporal.persistent, readback.history_read);
            report.handoff_checked = true;
            CHECK(report.handoff.compared == half_pixels);
            CHECK(report.handoff.mismatches == 0u);
            CHECK(report.handoff.maximum_confidence_error < 2.0e-3f);
            CHECK(report.handoff.maximum_color_error < 2.0e-3f);
        }
    }

    // (b) A witness that hits, misses, then hits again in consecutive frames. The miss must
    // resolve at confidence 0 while its persistent slot keeps the pre-miss value; the recovery
    // must resume from that value instead of restarting. Every value below is GPU readback and
    // is also covered per pixel by the temporal oracle replay above.
    const auto trace_alpha = [&](u32 frame, u32 x, u32 y) {
        return readback_confidence(sequence.frames[frame].trace,
                                   static_cast<usize>(y) * first.half_width + x);
    };
    const auto resolve_alpha = [&](u32 frame, u32 x, u32 y) {
        return readback_confidence(sequence.frames[frame].resolve_input,
                                   static_cast<usize>(y) * first.half_width + x);
    };
    const auto history_read_alpha = [&](u32 frame, u32 x, u32 y) {
        return readback_confidence(sequence.frames[frame].history_read,
                                   static_cast<usize>(y) * first.half_width + x);
    };
    const auto history_write_alpha = [&](u32 frame, u32 x, u32 y) {
        return readback_confidence(sequence.frames[frame].history_write,
                                   static_cast<usize>(y) * first.half_width + x);
    };

    u32 witness_frame = frame_count;
    u32 witness_x = first.half_width;
    u32 witness_y = first.half_height;
    for (u32 frame = 0; frame + 2u < frame_count && witness_frame == frame_count; ++frame) {
        for (u32 y = 0; y < first.half_height && witness_frame == frame_count; ++y) {
            for (u32 x = 0; x < first.half_width; ++x) {
                if (trace_alpha(frame, x, y) > 0.05f && trace_alpha(frame + 1u, x, y) <= 0.0f &&
                    trace_alpha(frame + 2u, x, y) > 0.05f && resolve_alpha(frame + 1u, x, y) <= 1.0e-4f &&
                    history_write_alpha(frame + 1u, x, y) > 0.05f &&
                    history_read_alpha(frame + 2u, x, y) > 0.05f &&
                    resolve_alpha(frame + 2u, x, y) >= history_read_alpha(frame + 2u, x, y) - 1.0e-3f) {
                    witness_frame = frame;
                    witness_x = x;
                    witness_y = y;
                    break;
                }
            }
        }
    }
    REQUIRE(witness_frame + 2u < frame_count);
    REQUIRE(witness_x < first.half_width);
    REQUIRE(witness_y < first.half_height);

    const f32 trace_before = trace_alpha(witness_frame, witness_x, witness_y);
    const f32 miss_resolve = resolve_alpha(witness_frame + 1u, witness_x, witness_y);
    const f32 miss_persistent = history_write_alpha(witness_frame + 1u, witness_x, witness_y);
    const f32 recovered_trace = trace_alpha(witness_frame + 2u, witness_x, witness_y);
    const f32 recovered = resolve_alpha(witness_frame + 2u, witness_x, witness_y);
    const usize witness_pixel = static_cast<usize>(witness_y) * first.half_width + witness_x;
    CHECK(miss_resolve <= 1.0e-4f);
    CHECK(miss_persistent > 0.05f);
    CHECK(trace_before > 0.05f);
    CHECK(recovered > miss_persistent - 1.0e-3f);
    CHECK(recovered > 0.05f);
    // The CPU oracle agrees that the miss keeps its history and the recovery accepts.
    CHECK(reports[witness_frame + 1u].temporal.persistent[witness_pixel].confidence > 0.05f);
    CHECK(reports[witness_frame + 2u].temporal.persistent[witness_pixel].confidence >
          miss_persistent - 1.0e-3f);

    for (u32 frame = 0; frame < frame_count; ++frame) {
        const CourtyardReadback& readback = sequence.frames[frame];
        const FrameReport& report = reports[frame];
        std::printf("    courtyard Hi-Z multiframe %u/%u: frame %llu hzb slot %u/%u "
                    "(%u complete / %u unknown, max %.3e/%.3e), jitter (%.3f,%.3f)\n",
                    frame, frame_count, static_cast<unsigned long long>(readback.frame_index),
                    readback.hzb_slot, readback.hzb_slot_count, report.complete_cells, report.unknown_cells,
                    static_cast<double>(report.hzb_min_error), static_cast<double>(report.hzb_max_error),
                    static_cast<double>(readback.trace_jitter.x),
                    static_cast<double>(readback.trace_jitter.y));
        std::printf("        trace: hits %u gpu / %u oracle, mismatches %u (other-frame HZB %u), "
                    "max confidence %.3e (other-frame HZB %.3e), max colour %.3e\n",
                    report.gpu_hits, report.oracle_hits, report.trace_mismatches, report.stale_hzb_mismatches,
                    static_cast<double>(report.trace_confidence_error),
                    static_cast<double>(report.stale_confidence_error),
                    static_cast<double>(report.trace_color_error));
        std::printf("        HZB swap: %u texels change expected confidence, max delta %.3e\n",
                    report.hzb_swap_confidence_differences,
                    static_cast<double>(report.max_hzb_swap_confidence_delta));
        std::printf("        resolve: confident %u, underflow %u, non-finite %u, max colour %.3e, "
                    "max confidence %.3e at (%u,%u) gpu %.4f expect %.4f (tap weight %.3e)\n",
                    report.resolve.confident, report.resolve.underflow, report.resolve.non_finite,
                    static_cast<double>(report.resolve.maximum_color_error),
                    static_cast<double>(report.resolve.maximum_confidence_error),
                    report.resolve.worst_confidence_x, report.resolve.worst_confidence_y,
                    static_cast<double>(report.resolve.worst_gpu_confidence),
                    static_cast<double>(report.resolve.worst_expected_confidence),
                    static_cast<double>(report.resolve.worst_max_weight));
        std::printf("        temporal: accepted %u, output mismatches %u, persistent mismatches %u, "
                    "max colour %.3e/%.3e, max confidence %.3e/%.3e, handoff %u/%u max %.3e/%.3e\n",
                    report.temporal.accepted, report.temporal.output_mismatches,
                    report.temporal.persistent_mismatches,
                    static_cast<double>(report.temporal.maximum_color_error),
                    static_cast<double>(report.temporal.maximum_persistent_color_error),
                    static_cast<double>(report.temporal.maximum_confidence_error),
                    static_cast<double>(report.temporal.maximum_persistent_confidence_error),
                    report.handoff_checked ? report.handoff.mismatches : 0u,
                    report.handoff_checked ? report.handoff.compared : 0u,
                    static_cast<double>(report.handoff.maximum_color_error),
                    static_cast<double>(report.handoff.maximum_confidence_error));
        std::printf("        history slots %u->%u, frame_reset %d\n", readback.history_read_slot,
                    readback.history_write_slot, readback.frame_reset ? 1 : 0);
    }
    std::printf("    courtyard Hi-Z multiframe witness (%u,%u) at frame %u/%llu: trace %.4f -> miss "
                "(resolve %.4f, persistent %.4f) -> trace %.4f resolve %.4f\n",
                witness_x, witness_y, witness_frame,
                static_cast<unsigned long long>(sequence.frame_indices[witness_frame]), trace_before,
                miss_resolve, miss_persistent, recovered_trace, recovered);
    std::filesystem::remove_all(directory);
}

// Golden determinism gate for the capture modes used as committed image evidence. The
// temporal accumulator historically produced small cross-process variants in the SSR
// reflection region (see section 9.1 of docs/screen-space.md); the current tree measures
// five byte-identical processes per mode, but only the no-temporal modes are gated here.
// `--ssr-no-temporal` removes the cross-frame history, so running it twice in fresh
// processes must produce the same PNG bytes.
TEST_CASE(screen_space_ssr_no_temporal_capture_is_byte_identical) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::string base =
        "--courtyard --deferred --headless --deterministic --width 1280 --height 720 "
        "--frames 4 --no-taa --validation --dump-frame ";
    const auto capture = [&](const char* name, const char* mode, u32 run_index,
                             std::filesystem::path& image, std::string& log) {
        const std::filesystem::path run_directory =
            directory / (std::string(name) + "-" + std::to_string(run_index));
        image = run_directory / "capture.png";
        const ReadbackRun run =
            run_pbr_readback(run_directory, std::string(mode) + " " + base + "\"" +
                                                 image.string() + "\"");
        log = run.log;
        return run.outcome;
    };

    for (const char* mode : {"--ssr --ssr-no-temporal", "--ssr-hiz --ssr-no-temporal"}) {
        const char* name = std::strstr(mode, "hiz") != nullptr ? "hiz" : "linear";
        std::filesystem::path image_a;
        std::filesystem::path image_b;
        std::string log_a;
        std::string log_b;
        const ReadbackOutcome first = capture(name, mode, 0, image_a, log_a);
        if (first == ReadbackOutcome::Skipped) {
            test::count_gpu_skip();
            std::printf("    SKIP screen_space_ssr_no_temporal_capture_is_byte_identical (%s): %s\n",
                        name, log_a.c_str());
            std::filesystem::remove_all(directory);
            return;
        }
        if (first == ReadbackOutcome::Failed) {
            std::printf("    %s no-temporal capture failed:\n%s\n", name, log_a.c_str());
            CHECK(false);
            std::filesystem::remove_all(directory);
            return;
        }
        const ReadbackOutcome second = capture(name, mode, 1, image_b, log_b);
        if (second != ReadbackOutcome::Ok) {
            std::printf("    %s no-temporal capture (second process) failed:\n%s\n", name,
                        log_b.c_str());
            CHECK(second == ReadbackOutcome::Ok);
            std::filesystem::remove_all(directory);
            return;
        }

        const std::string bytes_a = read_text_file(image_a);
        const std::string bytes_b = read_text_file(image_b);
        CHECK(!bytes_a.empty());
        CHECK(bytes_a.size() == bytes_b.size());
        CHECK(bytes_a == bytes_b);
        std::printf("    %s no-temporal capture: %zu / %zu bytes, identical %d\n", name,
                    bytes_a.size(), bytes_b.size(), bytes_a == bytes_b ? 1 : 0);
    }
    std::filesystem::remove_all(directory);
}

