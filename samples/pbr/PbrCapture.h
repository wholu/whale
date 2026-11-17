// Capture finalisation: read back the recorded frame, measure it, then write or compare it.
//
// Split out of main() because the frame is already finished here - nothing in this path records a
// pass or touches the frame graph. Everything it needs arrives through CaptureInputs, so it needs
// no frame-loop state and can be exercised from a test.
#pragma once

#include "PbrOptions.h"

#include "PbrSceneTypes.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/rhi/Device.h"

namespace whale::pbr_sample {

struct CaptureInputs {
    const Options& options;
    rhi::Device& device;
    // Staging buffer the last frame was copied into. May be null when the capture was dropped.
    rhi::Buffer* capture_buffer = nullptr;
    // Null on a visible swapchain run; its format decides the channel order of the readback.
    rhi::Texture* offscreen_target = nullptr;
    // True when the loop actually copied a frame into `capture_buffer`.
    bool recorded = false;
    // `--color-chart`: measure every patch against the display chain instead of only writing the
    // image. Needs the view-projection and the exposure the chart was rendered with.
    bool color_chart = false;
    bool ghost_object = false;
    Mat4 view_projection{};
    // Metered exposure the frame was rendered with; the chart expects the same value it was lit by.
    f32 exposure = 1.0f;
    renderer::color::TonemapOperator tonemap_operator = renderer::color::TonemapOperator::Aces;
};

// 0 when the frame was written or matched, 1 for a readback or file failure, 2 for a golden
// mismatch. Same values the frame loop used before the split.
[[nodiscard]] int capture_frame(const CaptureInputs& inputs);

} // namespace whale::pbr_sample
