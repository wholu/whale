// test_screen_space_courtyard_trace.cpp - Courtyard trace and cone readback.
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


TEST_CASE(screen_space_ssr_courtyard_trace_resolve_readback) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::string readback_dir = "\"" + directory.string() + "\"";
    const ReadbackRun run = run_pbr_readback(
        directory, "--courtyard --deferred --ssr --ssr-no-temporal --headless --deterministic "
                   "--no-taa --validation --width 480 --height 270 --frames 1 --ssr-readback " +
                       readback_dir);
    if (run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_trace_resolve_readback: %s\n",
                    run.log.c_str());
        std::filesystem::remove_all(directory);
        return;
    }
    if (run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard SSR trace/resolve sample failed (exit %d):\n%s\n", run.exit_code,
                    run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    CourtyardReadback readback;
    std::string load_error;
    REQUIRE(load_courtyard_readback(directory, readback, load_error));
    REQUIRE(!readback.temporal);
    REQUIRE(readback.has_normals);

    const Mat4 inverse_projection = readback.view.inverse_projection();
    const auto sample_depth = [&readback](const Vec2& uv) -> f32 {
        const i32 x = std::clamp(static_cast<i32>(uv.x * static_cast<f32>(readback.width)), 0,
                                 static_cast<i32>(readback.width) - 1);
        const i32 y = std::clamp(static_cast<i32>(uv.y * static_cast<f32>(readback.height)), 0,
                                 static_cast<i32>(readback.height) - 1);
        return readback.depth[static_cast<usize>(y) * readback.width + static_cast<u32>(x)];
    };

    u32 compared = 0;
    u32 expected_hits = 0;
    u32 gpu_hits = 0;
    u32 hit_mismatches = 0;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_color_error = 0.0f;
    for (u32 y = 0; y < readback.half_height; ++y) {
        for (u32 x = 0; x < readback.half_width; ++x) {
            const u32 full_x = std::min(x * 2u + 1u, readback.width - 1u);
            const u32 full_y = std::min(y * 2u + 1u, readback.height - 1u);
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(readback.height)};
            const usize pixel = static_cast<usize>(y) * readback.half_width + x;
            const f32 gpu_confidence = readback_confidence(readback.trace, pixel);
            const f32 centre_depth =
                readback.depth[static_cast<usize>(full_y) * readback.width + full_x];
            const f32 roughness = readback_roughness(readback, full_x, full_y);
            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            Vec2 expected_uv{};
            if (centre_depth < renderer::kSsrSkyDepth && roughness < readback.settings.max_roughness) {
                const Vec3 world_normal = readback_world_normal(readback, full_x, full_y);
                const Vec3 view_normal =
                    normalize(readback.view.view.transform_direction(world_normal));
                if (dot(view_normal, view_normal) > 1.0e-8f) {
                    const Vec3 position =
                        test_view_position_from_depth(inverse_projection, uv, centre_depth);
                    const Vec3 view_direction =
                        dot(position, position) > 1.0e-12f
                            ? normalize(position)
                            : Vec3{0.0f, 0.0f, -1.0f};
                    Vec3 reflection =
                        view_direction - view_normal * (2.0f * dot(view_direction, view_normal));
                    if (dot(reflection, view_normal) < 0.0f) {
                        reflection =
                            reflection - view_normal * (2.0f * dot(reflection, view_normal));
                    }
                    const Vec3 origin =
                        position + view_normal * (readback.settings.thickness * 0.5f + 0.005f);
                    renderer::SsrSettings per_pixel = readback.settings;
                    per_pixel.material_roughness = roughness;
                    const renderer::SsrRayHit hit = renderer::trace_ssr_ray(
                        readback.view, per_pixel, origin, reflection, sample_depth);
                    expected_hit = hit.hit;
                    expected_confidence = hit.hit ? hit.confidence : 0.0f;
                    expected_uv = hit.uv;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (expected_hit != gpu_hit) {
                ++hit_mismatches;
            }
            maximum_confidence_error =
                std::max(maximum_confidence_error, std::fabs(gpu_confidence - expected_confidence));
            if (expected_hit && gpu_hit) {
                ++expected_hits;
                const Vec3 expected_color =
                    sample_scene_bilinear(readback.scene, readback.width, readback.height,
                                          expected_uv);
                const Vec3 gpu_color = readback_color(readback.trace, pixel);
                maximum_color_error =
                    std::max({maximum_color_error, std::fabs(gpu_color.x - expected_color.x),
                              std::fabs(gpu_color.y - expected_color.y),
                              std::fabs(gpu_color.z - expected_color.z)});
            }
            if (gpu_hit) {
                ++gpu_hits;
            }
            ++compared;
        }
    }
    CHECK(compared == readback.half_width * readback.half_height);
    CHECK(expected_hits > 32u);
    CHECK(hit_mismatches == 0u);
    CHECK(maximum_confidence_error < 2.0e-3f);
    CHECK(maximum_color_error < 5.0e-3f);

    const auto sample_reflection = [&readback](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrResolveTap{readback_color(readback.trace, pixel),
                                       readback_confidence(readback.trace, pixel)};
    };
    const auto sample_full_depth = [&readback](u32 x, u32 y) {
        return readback.depth[static_cast<usize>(y) * readback.width + x];
    };
    u32 resolve_total = 0;
    u32 resolve_compared = 0;
    u32 resolve_underflow = 0;
    u32 resolve_confident = 0;
    f32 maximum_resolve_color_error = 0.0f;
    f32 maximum_resolve_confidence_error = 0.0f;
    for (u32 y = 0; y < readback.height; ++y) {
        for (u32 x = 0; x < readback.width; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(readback.height)};
            const usize pixel = static_cast<usize>(y) * readback.width + x;
            const f32 gpu_confidence = readback_confidence(readback.reflection, pixel);
            if (resolve_maximum_tap_weight(readback, uv) < kResolveWeightFloor) {
                ++resolve_underflow;
                ++resolve_total;
                continue;
            }
            const renderer::SsrResolveResult expected = renderer::ssr_resolve_gather(
                uv, readback.width, readback.height, readback.half_width, readback.half_height,
                readback.settings.resolve_depth_threshold, readback.view.near_plane,
                readback.view.far_plane, sample_reflection, sample_full_depth);
            const Vec3 gpu_color = readback_color(readback.reflection, pixel);
            maximum_resolve_color_error =
                std::max({maximum_resolve_color_error, std::fabs(gpu_color.x - expected.color.x),
                          std::fabs(gpu_color.y - expected.color.y),
                          std::fabs(gpu_color.z - expected.color.z)});
            maximum_resolve_confidence_error =
                std::max(maximum_resolve_confidence_error,
                         std::fabs(gpu_confidence - expected.confidence));
            if (gpu_confidence > 0.0f) {
                ++resolve_confident;
            }
            ++resolve_compared;
            ++resolve_total;
        }
    }
    CHECK(resolve_total == readback.width * readback.height);
    CHECK(resolve_compared > 32u);
    CHECK(resolve_underflow < 32u);
    CHECK(resolve_confident > 32u);
    CHECK(maximum_resolve_color_error < 2.0e-3f);
    CHECK(maximum_resolve_confidence_error < 2.0e-3f);

    std::printf("    courtyard trace: %ux%u -> %ux%u half, compared %u, expected hits %u, "
                "gpu hits %u, mismatches %u, max confidence %.3e, max hit colour %.3e\n",
                readback.width, readback.height, readback.half_width, readback.half_height,
                compared, expected_hits, gpu_hits, hit_mismatches,
                static_cast<double>(maximum_confidence_error),
                static_cast<double>(maximum_color_error));
    std::printf("    courtyard resolve: total %u, compared %u, underflow-skipped %u, confident %u, "
                "max colour %.3e, max confidence %.3e\n",
                resolve_total, resolve_compared, resolve_underflow, resolve_confident,
                static_cast<double>(maximum_resolve_color_error),
                static_cast<double>(maximum_resolve_confidence_error));
    std::filesystem::remove_all(directory);
}

TEST_CASE(screen_space_ssr_courtyard_cone_trace_readback) {
    const std::filesystem::path directory = make_readback_temp_directory();
    const std::string readback_dir = "\"" + directory.string() + "\"";
    const ReadbackRun run = run_pbr_readback(
        directory, "--courtyard --deferred --ssr-cone --ssr-no-temporal --headless "
                   "--deterministic --no-taa --validation --width 480 --height 270 --frames 1 "
                   "--ssr-readback " + readback_dir);
    if (run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_cone_trace_readback: %s\n",
                    run.log.c_str());
        std::filesystem::remove_all(directory);
        return;
    }
    if (run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard cone sample failed (exit %d):\n%s\n", run.exit_code,
                    run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    CourtyardReadback readback;
    std::string load_error;
    REQUIRE(load_courtyard_readback(directory, readback, load_error));
    REQUIRE(readback.cone_enabled);
    REQUIRE(!readback.temporal);
    REQUIRE(readback.has_normals);

    const Mat4 inverse_projection = readback.view.inverse_projection();
    const auto sample_depth = [&readback](const Vec2& uv) -> f32 {
        const i32 x = std::clamp(static_cast<i32>(uv.x * static_cast<f32>(readback.width)), 0,
                                 static_cast<i32>(readback.width) - 1);
        const i32 y = std::clamp(static_cast<i32>(uv.y * static_cast<f32>(readback.height)), 0,
                                 static_cast<i32>(readback.height) - 1);
        return readback.depth[static_cast<usize>(y) * readback.width + static_cast<u32>(x)];
    };
    const auto view_normal = [&readback](u32 x, u32 y) {
        return normalize(readback.view.view.transform_direction(readback_world_normal(readback, x, y)));
    };
    renderer::SsrTileSampleInputs tile_inputs;
    tile_inputs.sample_depth = [&readback](u32 x, u32 y) {
        return readback.depth[static_cast<usize>(y) * readback.width + x];
    };
    tile_inputs.sample_view_normal = view_normal;
    tile_inputs.sample_velocity = [&readback](u32 x, u32 y) {
        const usize index = (static_cast<usize>(y) * readback.width + x) * 2u;
        return Vec2{from_half(readback.velocity[index]), from_half(readback.velocity[index + 1u])};
    };

    u32 compared = 0;
    u32 class_mismatches = 0;
    u32 sky_tiles = 0;
    u32 planar_tiles = 0;
    u32 complex_tiles = 0;
    u32 expected_hits = 0;
    u32 gpu_hits = 0;
    u32 hit_mismatches = 0;
    u32 colour_over_tolerance = 0;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_colour_error = 0.0f;
    for (u32 y = 0; y < readback.half_height; ++y) {
        for (u32 x = 0; x < readback.half_width; ++x) {
            const u32 full_x = std::min(x * 2u + 1u, readback.width - 1u);
            const u32 full_y = std::min(y * 2u + 1u, readback.height - 1u);
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(readback.height)};
            const usize pixel = static_cast<usize>(y) * readback.half_width + x;
            const renderer::SsrTileStats stats = renderer::ssr_tile_stats(
                readback.view, full_x / renderer::kSsrTileSize, full_y / renderer::kSsrTileSize,
                tile_inputs);
            const renderer::SsrTileClass expected_class =
                renderer::ssr_classify_tile(stats, readback.settings);
            const u32 gpu_class = readback.classification[pixel * 4u + 0u];
            if (gpu_class != static_cast<u32>(expected_class)) {
                ++class_mismatches;
            }
            if (expected_class == renderer::SsrTileClass::Sky) {
                ++sky_tiles;
            } else if (expected_class == renderer::SsrTileClass::Planar) {
                ++planar_tiles;
            } else {
                ++complex_tiles;
            }

            const f32 gpu_confidence = readback_confidence(readback.trace, pixel);
            const f32 centre_depth =
                readback.depth[static_cast<usize>(full_y) * readback.width + full_x];
            const f32 roughness = readback_roughness(readback, full_x, full_y);
            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            Vec2 expected_uv{};
            if (centre_depth < renderer::kSsrSkyDepth && roughness < readback.settings.max_roughness) {
                const Vec3 normal = view_normal(full_x, full_y);
                if (dot(normal, normal) > 1.0e-8f) {
                    const Vec3 position =
                        test_view_position_from_depth(inverse_projection, uv, centre_depth);
                    const Vec3 view_direction =
                        dot(position, position) > 1.0e-12f ? normalize(position)
                                                           : Vec3{0.0f, 0.0f, -1.0f};
                    Vec3 reflection =
                        view_direction - normal * (2.0f * dot(view_direction, normal));
                    if (dot(reflection, normal) < 0.0f) {
                        reflection = reflection - normal * (2.0f * dot(reflection, normal));
                    }
                    const Vec3 origin = position + normal * (readback.settings.thickness * 0.5f + 0.005f);
                    renderer::SsrSettings per_pixel = readback.settings;
                    per_pixel.material_roughness = roughness;
                    const renderer::SsrRayHit hit = renderer::trace_ssr_ray_cone(
                        readback.view, per_pixel, readback.hzb_layout, expected_class, origin,
                        reflection, sample_depth, {});
                    expected_hit = hit.hit;
                    expected_confidence = hit.hit ? hit.confidence : 0.0f;
                    expected_uv = hit.uv;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (expected_hit != gpu_hit) {
                ++hit_mismatches;
            } else {
                maximum_confidence_error = std::max(
                    maximum_confidence_error, std::fabs(gpu_confidence - expected_confidence));
            }
            if (expected_hit && gpu_hit) {
                ++expected_hits;
                const Vec3 expected_color = sample_scene_bilinear(
                    readback.scene, readback.width, readback.height, expected_uv);
                const Vec3 gpu_color = readback_color(readback.trace, pixel);
                const f32 colour_error =
                    std::max({std::fabs(gpu_color.x - expected_color.x),
                              std::fabs(gpu_color.y - expected_color.y),
                              std::fabs(gpu_color.z - expected_color.z)});
                maximum_colour_error = std::max(maximum_colour_error, colour_error);
                if (colour_error > 5.0e-3f) {
                    ++colour_over_tolerance;
                }
            }
            if (gpu_hit) {
                ++gpu_hits;
            }
            ++compared;
        }
    }
    CHECK(compared == readback.half_width * readback.half_height);
    CHECK(sky_tiles > 0u);
    CHECK(planar_tiles > 0u);
    CHECK(complex_tiles > 0u);
    CHECK(expected_hits > 32u);
    CHECK(class_mismatches == 0u);
    // The cone path widens the acceptance band, so a handful of pixels on a thickness boundary can
    // flip when the GPU and CPU evaluate the f32 footprint at a slightly different texel. They are
    // counted and capped; the agreed-pixel confidence and colour are the parity gate.
    CHECK(hit_mismatches <= 16u);
    CHECK(maximum_confidence_error < 2.0e-3f);
    CHECK(maximum_colour_error < 5.0e-3f);
    std::printf("    courtyard cone: %ux%u -> %ux%u half, tiles %u sky / %u planar / %u complex, "
                "class mismatches %u, hits %u GPU / %u oracle, hit mismatches %u, max "
                "confidence %.3e, max colour %.3e (%u over 5e-3)\n",
                readback.width, readback.height, readback.half_width, readback.half_height,
                sky_tiles, planar_tiles, complex_tiles, class_mismatches, gpu_hits, expected_hits,
                hit_mismatches, static_cast<double>(maximum_confidence_error),
                static_cast<double>(maximum_colour_error), colour_over_tolerance);
    std::filesystem::remove_all(directory);

    // Temporal resolve/history must remain valid on the cone path. Run four deterministic frames
    // with accumulation enabled and replay the existing temporal oracle on the recorded trace.
    const std::filesystem::path temporal_directory = make_readback_temp_directory();
    const ReadbackRun temporal_run = run_pbr_readback(
        temporal_directory,
        "--courtyard --deferred --ssr-cone --headless --deterministic --no-taa --validation "
        "--width 480 --height 270 --frames 4 --ssr-readback \"" +
            temporal_directory.string() + "\"");
    if (temporal_run.outcome != ReadbackOutcome::Skipped) {
        REQUIRE(temporal_run.outcome == ReadbackOutcome::Ok);
        CourtyardReadback temporal;
        REQUIRE(load_courtyard_readback(temporal_directory, temporal, load_error));
        REQUIRE(temporal.cone_enabled);
        REQUIRE(temporal.temporal);
        const CourtyardTemporalComparison temporal_comparison = compare_courtyard_temporal(temporal);
        CHECK(temporal_comparison.compared == temporal.half_width * temporal.half_height);
        CHECK(temporal_comparison.accepted > 32u);
        CHECK(temporal_comparison.output_mismatches == 0u);
        CHECK(temporal_comparison.persistent_mismatches == 0u);
        std::printf("    courtyard cone temporal: accepted %u, output mismatches %u, persistent "
                    "mismatches %u, max colour %.3e/%.3e, max confidence %.3e/%.3e\n",
                    temporal_comparison.accepted, temporal_comparison.output_mismatches,
                    temporal_comparison.persistent_mismatches,
                    static_cast<double>(temporal_comparison.maximum_color_error),
                    static_cast<double>(temporal_comparison.maximum_persistent_color_error),
                    static_cast<double>(temporal_comparison.maximum_confidence_error),
                    static_cast<double>(temporal_comparison.maximum_persistent_confidence_error));
    }
    std::filesystem::remove_all(temporal_directory);
}

TEST_CASE(screen_space_ssr_courtyard_hiz_trace_resolve_readback) {
    const std::filesystem::path hiz_directory = make_readback_temp_directory();
    const std::filesystem::path linear_directory = make_readback_temp_directory();
    const std::string base =
        "--courtyard --deferred --ssr-hiz --ssr-no-temporal --headless --deterministic "
        "--no-taa --validation --width 480 --height 270 --frames 1";
    const ReadbackRun hiz_run = run_pbr_readback(
        hiz_directory, base + " --ssr-readback \"" + hiz_directory.string() + "\"");
    if (hiz_run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_hiz_trace_resolve_readback: %s\n",
                    hiz_run.log.c_str());
        std::filesystem::remove_all(hiz_directory);
        std::filesystem::remove_all(linear_directory);
        return;
    }
    if (hiz_run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard Hi-Z sample failed (exit %d):\n%s\n", hiz_run.exit_code,
                    hiz_run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(hiz_directory);
        std::filesystem::remove_all(linear_directory);
        return;
    }
    CourtyardReadback hiz;
    std::string load_error;
    REQUIRE(load_courtyard_readback(hiz_directory, hiz, load_error));
    REQUIRE(hiz.hzb_present);
    REQUIRE(hiz.has_normals);
    REQUIRE(hiz.has_material);
    REQUIRE(!hiz.temporal);
    CHECK(hiz.hzb_trace_active);
    CHECK(hiz.hzb_build_ready);
    CHECK(hiz.hzb_slot == hiz.frame_index % hiz.hzb_slot_count);

    // The dump is the buffer the frame consumed, not a re-created pyramid. Rebuild the same
    // half-resolution min/max pyramid from the recorded depth and require the same texels.
    renderer::strata::StrataHzbBuildOptions hzb_options;
    hzb_options.half_mip0 = hiz.hzb_half_mip0;
    const renderer::strata::StrataHzbPyramid expected_hzb =
        renderer::strata::strata_hzb_build_cpu(hiz.width, hiz.height, hiz.depth, hzb_options);
    REQUIRE(expected_hzb.valid());
    REQUIRE(expected_hzb.texel_count() * 2u == hiz.hzb.size());
    f32 worst_hzb_min = 0.0f;
    f32 worst_hzb_max = 0.0f;
    u32 complete_cells = 0;
    u32 unknown_cells = 0;
    for (usize index = 0; index < expected_hzb.texel_count(); ++index) {
        worst_hzb_min =
            std::max(worst_hzb_min, std::fabs(hiz.hzb[index * 2u] - expected_hzb.min_depth[index]));
        worst_hzb_max =
            std::max(worst_hzb_max, std::fabs(hiz.hzb[index * 2u + 1u] - expected_hzb.max_depth[index]));
        if (hiz.hzb[index * 2u + 1u] > 0.0f) {
            ++complete_cells;
        } else {
            ++unknown_cells;
        }
    }
    CHECK(worst_hzb_min <= 1.0e-6f);
    CHECK(worst_hzb_max <= 1.0e-6f);
    CHECK(complete_cells > 0u);
    CHECK(unknown_cells > 0u);

    const CourtyardTraceComparison hiz_oracle = compare_courtyard_trace(hiz, true);
    CHECK(hiz_oracle.compared == hiz.half_width * hiz.half_height);
    CHECK(hiz_oracle.expected_hits > 32u);
    // One thickness-boundary texel can still flip because the CPU prelude and the shader round
    // the f32 view/projection chain differently (measured: 1 of 32,400 half texels). Agreed
    // classifications must match tightly.
    CHECK(hiz_oracle.hit_mismatches <= 1u);
    CHECK(hiz_oracle.confidence_errors_over_2m3_agreed == 0u);
    CHECK(hiz_oracle.maximum_confidence_error_agreed < 2.0e-3f);
    // Colour is a bilinear sample of the HDR scene at the refined hit UV. The CPU and GPU agree on
    // the hit parameter (confidence above), but a sub-texel UV shift at a high-frequency edge moves
    // the sampled colour. Bound the affected count and the absolute HDR error instead of claiming
    // bit parity: measured 30 of 368 agreed hits over 5e-3 and a 4.63e-2 maximum.
    CHECK(hiz_oracle.color_errors_over_5m3 * 4u < hiz_oracle.expected_hits);
    CHECK(hiz_oracle.maximum_color_error < 1.0e-1f);

    const CourtyardResolveComparison hiz_resolve = compare_courtyard_resolve(hiz);
    CHECK(hiz_resolve.total == hiz.width * hiz.height);
    CHECK(hiz_resolve.compared > 32u);
    CHECK(hiz_resolve.underflow < 32u);
    CHECK(hiz_resolve.confident > 32u);
    CHECK(hiz_resolve.maximum_color_error < 2.0e-3f);
    CHECK(hiz_resolve.maximum_confidence_error < 2.0e-3f);

    // Same sample, same frame, same GBuffer: the only difference is that the readback diagnostic
    // reports frame_ready=false, so SsrPass must take the linear branch.
    const ReadbackRun linear_run = run_pbr_readback(
        linear_directory, base + " --ssr-readback-force-linear --ssr-readback \"" +
                              linear_directory.string() + "\"");
    if (linear_run.outcome == ReadbackOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP screen_space_ssr_courtyard_hiz_trace_resolve_readback: %s\n",
                    linear_run.log.c_str());
        std::filesystem::remove_all(hiz_directory);
        std::filesystem::remove_all(linear_directory);
        return;
    }
    if (linear_run.outcome == ReadbackOutcome::Failed) {
        std::printf("    courtyard forced-linear sample failed (exit %d):\n%s\n",
                    linear_run.exit_code, linear_run.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(hiz_directory);
        std::filesystem::remove_all(linear_directory);
        return;
    }
    CourtyardReadback linear;
    REQUIRE(load_courtyard_readback(linear_directory, linear, load_error));
    REQUIRE(linear.hzb_present);
    CHECK(linear.hzb_build_ready);
    CHECK(!linear.hzb_trace_active);
    // The option is still on; only the per-frame producer gate reported failure.
    CHECK(linear.settings.hiz_enabled);
    CHECK(linear.frame_index == hiz.frame_index);
    CHECK(linear.depth == hiz.depth);
    CHECK(linear.normals == hiz.normals);
    CHECK(linear.material == hiz.material);
    CHECK(linear.scene == hiz.scene);
    CHECK(linear.velocity == hiz.velocity);
    CHECK(linear.hzb == hiz.hzb);

    const CourtyardTraceComparison linear_oracle = compare_courtyard_trace(linear, false);
    CHECK(linear_oracle.expected_hits > 32u);
    CHECK(linear_oracle.hit_mismatches == 0u);
    CHECK(linear_oracle.maximum_confidence_error_agreed < 2.0e-3f);
    CHECK(linear_oracle.color_errors_over_5m3 == 0u);
    CHECK(linear_oracle.maximum_color_error < 5.0e-3f);
    const CourtyardResolveComparison linear_resolve = compare_courtyard_resolve(linear);
    CHECK(linear_resolve.underflow < 32u);
    CHECK(linear_resolve.confident > 32u);
    CHECK(linear_resolve.maximum_color_error < 2.0e-3f);
    CHECK(linear_resolve.maximum_confidence_error < 2.0e-3f);

    // The production Hi-Z trace must actually differ from the forced-linear trace on this GBuffer.
    u32 differing_texels = 0;
    u32 hit_mask_mismatches = 0;
    u32 hiz_hits = 0;
    u32 linear_hits = 0;
    f32 maximum_confidence_delta = 0.0f;
    f32 maximum_color_delta = 0.0f;
    for (u32 y = 0; y < hiz.half_height; ++y) {
        for (u32 x = 0; x < hiz.half_width; ++x) {
            const usize pixel = static_cast<usize>(y) * hiz.half_width + x;
            const Vec3 hiz_color = readback_color(hiz.trace, pixel);
            const Vec3 linear_color = readback_color(linear.trace, pixel);
            const f32 hiz_confidence = readback_confidence(hiz.trace, pixel);
            const f32 linear_confidence = readback_confidence(linear.trace, pixel);
            if (hiz_confidence > 0.0f) {
                ++hiz_hits;
            }
            if (linear_confidence > 0.0f) {
                ++linear_hits;
            }
            if ((hiz_confidence > 0.0f) != (linear_confidence > 0.0f)) {
                ++hit_mask_mismatches;
            }
            const f32 confidence_delta = std::fabs(hiz_confidence - linear_confidence);
            const f32 color_delta =
                std::max({std::fabs(hiz_color.x - linear_color.x),
                          std::fabs(hiz_color.y - linear_color.y),
                          std::fabs(hiz_color.z - linear_color.z)});
            maximum_confidence_delta = std::max(maximum_confidence_delta, confidence_delta);
            maximum_color_delta = std::max(maximum_color_delta, color_delta);
            if (confidence_delta > 0.0f || color_delta > 0.0f) {
                ++differing_texels;
            }
        }
    }
    CHECK(hiz_hits > 32u);
    CHECK(linear_hits > 32u);
    CHECK(differing_texels > 0u);
    CHECK(differing_texels < hiz.half_width * hiz.half_height);
    CHECK(hit_mask_mismatches < hiz.half_width * hiz.half_height / 2u);

    std::printf("    courtyard Hi-Z: %ux%u over %ux%u mip 0, %u levels (%s), slot %u/%u, trace %s\n",
                hiz.width, hiz.height, hiz.hzb_mip0_width, hiz.hzb_mip0_height, hiz.hzb_levels,
                hiz.hzb_half_mip0 ? "half" : "full", hiz.hzb_slot, hiz.hzb_slot_count,
                hiz.hzb_trace_active ? "Hi-Z" : "linear");
    std::printf("    courtyard Hi-Z HZB: %u complete / %u unknown cells, worst min %.3e max %.3e\n",
                complete_cells, unknown_cells, static_cast<double>(worst_hzb_min),
                static_cast<double>(worst_hzb_max));
    std::printf("    courtyard Hi-Z oracle: compared %u, expected hits %u, gpu hits %u, "
                "mismatches %u, max confidence %.3e (agreed %.3e, %u over 2e-3), "
                "max hit colour %.3e (%u over 5e-3)\n",
                hiz_oracle.compared, hiz_oracle.expected_hits, hiz_oracle.gpu_hits,
                hiz_oracle.hit_mismatches,
                static_cast<double>(hiz_oracle.maximum_confidence_error),
                static_cast<double>(hiz_oracle.maximum_confidence_error_agreed),
                hiz_oracle.confidence_errors_over_2m3_agreed,
                static_cast<double>(hiz_oracle.maximum_color_error),
                hiz_oracle.color_errors_over_5m3);
    std::printf("    courtyard Hi-Z oracle witness: mismatch (%u,%u) gpu %.4f expect %.4f; "
                "worst colour (%u,%u) uv (%.4f,%.4f) expect (%.4f,%.4f,%.4f) gpu "
                "(%.4f,%.4f,%.4f)\n",
                hiz_oracle.mismatch_x, hiz_oracle.mismatch_y,
                static_cast<double>(hiz_oracle.mismatch_gpu_confidence),
                static_cast<double>(hiz_oracle.mismatch_expected_confidence),
                hiz_oracle.worst_color_x, hiz_oracle.worst_color_y,
                static_cast<double>(hiz_oracle.worst_expected_uv.x),
                static_cast<double>(hiz_oracle.worst_expected_uv.y),
                static_cast<double>(hiz_oracle.worst_expected_color.x),
                static_cast<double>(hiz_oracle.worst_expected_color.y),
                static_cast<double>(hiz_oracle.worst_expected_color.z),
                static_cast<double>(hiz_oracle.worst_gpu_color.x),
                static_cast<double>(hiz_oracle.worst_gpu_color.y),
                static_cast<double>(hiz_oracle.worst_gpu_color.z));
    std::printf("    courtyard Hi-Z resolve: total %u, compared %u, underflow-skipped %u, "
                "confident %u, max colour %.3e, max confidence %.3e\n",
                hiz_resolve.total, hiz_resolve.compared, hiz_resolve.underflow,
                hiz_resolve.confident, static_cast<double>(hiz_resolve.maximum_color_error),
                static_cast<double>(hiz_resolve.maximum_confidence_error));
    std::printf("    courtyard Hi-Z vs forced linear: differing %u, hit-mask %u, "
                "max confidence delta %.3e, max colour delta %.3e\n",
                differing_texels, hit_mask_mismatches,
                static_cast<double>(maximum_confidence_delta),
                static_cast<double>(maximum_color_delta));
    std::printf("    courtyard forced-linear oracle: expected hits %u, gpu hits %u, mismatches %u, "
                "max confidence %.3e, max colour %.3e; resolve max colour %.3e confidence %.3e\n",
                linear_oracle.expected_hits, linear_oracle.gpu_hits,
                linear_oracle.hit_mismatches,
                static_cast<double>(linear_oracle.maximum_confidence_error),
                static_cast<double>(linear_oracle.maximum_color_error),
                static_cast<double>(linear_resolve.maximum_color_error),
                static_cast<double>(linear_resolve.maximum_confidence_error));
    std::filesystem::remove_all(hiz_directory);
    std::filesystem::remove_all(linear_directory);
}

