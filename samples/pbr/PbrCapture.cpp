// Capture finalisation: read the recorded frame back, measure it, then write or compare it.
//
// Split out of main() because the frame is already finished here - nothing in this file records a
// pass or touches the graph. The readback buffer, the offscreen target and the golden settings all
// arrive through CaptureInputs so this module needs no frame-loop state.

#include "PbrCapture.h"

#include "whale/core/Log.h"

#include "whale/renderer/ColorPipeline.h"

#include <algorithm>
#include <string>
#include <vector>

namespace whale::pbr_sample {

int capture_frame(const CaptureInputs& inputs) {
    int exit_code = 0;
    std::vector<u8> pixels;
    const u32 frame_width = inputs.device.width();
    const u32 frame_height = inputs.device.height();
    const u64 size = static_cast<u64>(frame_width) * frame_height * 4;
    if (inputs.recorded && inputs.capture_buffer && inputs.capture_buffer->size() >= size) {
        pixels.resize(static_cast<usize>(size));
        if (inputs.capture_buffer->read(pixels.data(), size)) {
            const rhi::TextureFormat output_format = inputs.offscreen_target != nullptr
                                                         ? inputs.offscreen_target->format()
                                                         : inputs.device.swapchain_format();
            const golden::Image actual =
                capture_to_image(pixels, frame_width, frame_height, is_bgra_format(output_format));

            if (inputs.color_chart) {
                renderer::color::DisplayChainSettings chain;
                chain.op = inputs.tonemap_operator;
                chain.display_exposure = inputs.options.tonemap_exposure;
                chain.white_point = inputs.options.tonemap_white_point;
                chain.dither = inputs.options.tonemap_dither;
                const Mat4 view_projection = inputs.view_projection;
                const std::span<const renderer::color::ColorChartPatch> patches =
                    renderer::color::color_chart_patches();
                f64 delta_sum = 0.0;
                f64 delta_max = 0.0;
                f32 channel_max = 0.0f;
                u32 measured = 0;
                for (u32 index = 0; index < renderer::color::kColorChartPatchCount; ++index) {
                    const u32 column = index % 6u;
                    const u32 row = index / 6u;
                    const Vec3 world{(static_cast<f32>(column) - 2.5f) * kColorChartSpacing,
                                     (1.5f - static_cast<f32>(row)) * kColorChartSpacing, 0.0f};
                    const Vec4 clip = view_projection * Vec4(world, 1.0f);
                    if (clip.w <= 1.0e-5f) {
                        continue;
                    }
                    const Vec3 ndc{clip.x / clip.w, clip.y / clip.w, clip.z / clip.w};
                    const i32 pixel_x =
                        static_cast<i32>((ndc.x * 0.5f + 0.5f) * static_cast<f32>(frame_width));
                    const i32 pixel_y =
                        static_cast<i32>((0.5f - ndc.y * 0.5f) * static_cast<f32>(frame_height));
                    if (pixel_x < 0 || pixel_y < 0 || pixel_x >= static_cast<i32>(frame_width) ||
                        pixel_y >= static_cast<i32>(frame_height)) {
                        continue;
                    }
                    const usize offset =
                        (static_cast<usize>(pixel_y) * frame_width + static_cast<usize>(pixel_x)) * 4u;
                    const Vec3 captured{static_cast<f32>(actual.rgba[offset + 0]) / 255.0f,
                                        static_cast<f32>(actual.rgba[offset + 1]) / 255.0f,
                                        static_cast<f32>(actual.rgba[offset + 2]) / 255.0f};
                    const Vec3 expected =
                        renderer::color::evaluate_display(chain, patches[index].linear, inputs.exposure);
                    const f32 delta =
                        renderer::color::delta_e_2000(renderer::color::lab_from_srgb(captured),
                                                      renderer::color::lab_from_srgb(expected));
                    delta_sum += static_cast<f64>(delta);
                    delta_max = std::max(delta_max, static_cast<f64>(delta));
                    channel_max =
                        std::max(channel_max, std::max(captured.x, std::max(captured.y, captured.z)));
                    ++measured;
                }
                if (measured > 0) {
                    WHALE_LOG_INFO("color",
                                   "chart {}: {} patches, DeltaE2000 mean {:.3f} max {:.3f}, "
                                   "peak channel {:.3f}",
                                   renderer::color::tonemap_operator_name(chain.op), measured,
                                   delta_sum / static_cast<f64>(measured), delta_max, channel_max);
                } else {
                    WHALE_LOG_WARN("color", "chart patches were not visible in the capture");
                }
            }

            if (inputs.ghost_object) {
                const GhostMeasurement ghost = measure_ghost(actual);
                if (ghost.valid) {
                    WHALE_LOG_INFO("rivet",
                                   "ghosting: {} px ({} object px, {:.3f}% of area), trail {} px",
                                   ghost.ghost_pixels, ghost.object_pixels, ghost.ratio * 100.0f,
                                   ghost.trail_pixels);
                } else {
                    WHALE_LOG_WARN("rivet", "ghosting: moving object not found in the capture");
                }
            }

            if (!inputs.options.dump_frame.empty()) {
                std::string error;
                if (golden::write_png(inputs.options.dump_frame, actual.width, actual.height, actual.rgba, false,
                                      &error)) {
                    WHALE_LOG_INFO("app", "wrote frame to '{}'", inputs.options.dump_frame);
                } else {
                    WHALE_LOG_ERROR("app", "failed to write '{}': {}", inputs.options.dump_frame, error);
                    exit_code = 1;
                }
            }

            if (inputs.options.update_golden) {
                std::string error;
                if (golden::write_png(inputs.options.golden_reference, actual.width, actual.height, actual.rgba,
                                      false, &error)) {
                    WHALE_LOG_INFO("app", "updated golden reference '{}'", inputs.options.golden_reference);
                } else {
                    WHALE_LOG_ERROR("app", "failed to update '{}': {}", inputs.options.golden_reference, error);
                    exit_code = 1;
                }
            } else if (!inputs.options.golden_reference.empty()) {
                golden::Image reference;
                std::string error;
                if (!golden::load_png(inputs.options.golden_reference, reference, &error)) {
                    WHALE_LOG_ERROR("app", "failed to load golden reference '{}': {}",
                                    inputs.options.golden_reference, error);
                    exit_code = 1;
                } else {
                    golden::CompareOptions compare_options;
                    compare_options.channel_tolerance = inputs.options.pixel_tolerance;
                    compare_options.max_bad_pixel_ratio = inputs.options.max_bad_pixel_ratio;
                    compare_options.min_ssim = inputs.options.min_ssim;
                    const golden::CompareResult result =
                        golden::compare(reference, actual, compare_options);
                    const std::string report = golden::format_report(result, compare_options);
                    if (result.passed) {
                        WHALE_LOG_INFO("golden", "{}", report);
                    } else {
                        WHALE_LOG_ERROR("golden", "{}", report);
                        exit_code = 2;
                    }
                    if (!inputs.options.diff_output.empty()) {
                        std::string diff_error;
                        if (!golden::write_diff_png(inputs.options.diff_output, result, &diff_error)) {
                            WHALE_LOG_ERROR("app", "failed to write diff '{}': {}", inputs.options.diff_output,
                                            diff_error);
                        } else {
                            WHALE_LOG_INFO("golden", "diff image '{}'", inputs.options.diff_output);
                        }
                    }
                }
            }
        } else {
            WHALE_LOG_ERROR("app", "failed to read the capture buffer");
            exit_code = 1;
        }
    } else {
        WHALE_LOG_ERROR("app", "failed to capture the frame");
        exit_code = 1;
    }    return exit_code;
}

} // namespace whale::pbr_sample
