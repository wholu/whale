#pragma once

// The R9 post stack: velocity motion blur, gather depth of field and colour
// grading, seeded from the sample options.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged. The passes live in a state struct because they are
// neither copyable nor movable and the frame loop reads them after setup.

#include "whale/renderer/ColorGrading.h"
#include "whale/renderer/DepthOfField.h"
#include "whale/renderer/MotionBlur.h"
#include "whale/rhi/Device.h"

#include <filesystem>

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct PostStackState {
    renderer::MotionBlurPass motion_blur_pass;
    renderer::DepthOfFieldPass dof_pass;
    renderer::ColorGradingPass grading_pass;
    renderer::MotionBlurSettings motion_blur_settings{};
    renderer::DepthOfFieldSettings dof_settings{};
    bool motion_blur_enabled = false;
    bool dof_enabled = false;
    bool grading_enabled = false;
};

// Creates the passes and seeds their settings. A creation failure disables that
// one effect with a warning instead of failing the sample, so the stack degrades
// gracefully on lavapipe and integrated GPUs.
void setup_post_stack(whale::rhi::Device& device, const std::filesystem::path& shader_directory,
                      const Options& options, bool rivet_enabled, PostStackState& state);

} // namespace whale::pbr_sample
