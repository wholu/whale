#include "PbrPost.h"

#include "whale/core/Log.h"

namespace whale::pbr_sample {

void setup_post_stack(rhi::Device& device, const std::filesystem::path& shader_directory,
                      const Options& options, bool rivet_enabled, PostStackState& state) {
    state.motion_blur_enabled = options.post.enabled(renderer::PostStackEffect::MotionBlur);
    state.dof_enabled = options.post.enabled(renderer::PostStackEffect::DepthOfField);
    state.grading_enabled = options.post.enabled(renderer::PostStackEffect::Grading);
    if (rivet_enabled && (state.motion_blur_enabled || state.dof_enabled)) {
        // Both passes size their targets and texel fetches from the device extent while reading
        // the scene depth/velocity, which Rivet renders at the reduced internal extent. They need
        // their own render-scale plumbing; v1 disables them rather than sampling out of bounds.
        WHALE_LOG_WARN("app",
                     "Rivet renders the scene at reduced resolution: motion blur and DoF are disabled");
        state.motion_blur_enabled = false;
        state.dof_enabled = false;
    }

    if (state.motion_blur_enabled) {
        state.motion_blur_settings.shutter = options.post.motion_blur_shutter;
        state.motion_blur_settings.max_pixels = options.post.motion_blur_max_pixels;
        if (!state.motion_blur_pass.create(device, shader_directory / "fullscreen.vert.spv",
                                           shader_directory / "post_motion_blur_tile.frag.spv",
                                           shader_directory / "post_motion_blur.frag.spv")) {
            WHALE_LOG_WARN("app", "motion blur disabled: pass creation failed");
            state.motion_blur_enabled = false;
        }
    }

    if (state.dof_enabled) {
        state.dof_settings.focal_distance = options.post.dof_focal_distance;
        state.dof_settings.focal_region = options.post.dof_focal_region;
        state.dof_settings.near_transition = options.post.dof_near_transition;
        state.dof_settings.far_transition = options.post.dof_far_transition;
        state.dof_settings.aperture = options.post.dof_aperture;
        state.dof_settings.focal_length_mm = options.post.dof_focal_length_mm;
        state.dof_settings.max_coc_pixels = options.post.dof_max_coc_pixels;
        if (!state.dof_pass.create(device, shader_directory / "fullscreen.vert.spv",
                                   shader_directory / "post_dof_coc.frag.spv",
                                   shader_directory / "post_dof_gather.frag.spv",
                                   shader_directory / "post_dof_composite.frag.spv")) {
            WHALE_LOG_WARN("app", "depth of field disabled: pass creation failed");
            state.dof_enabled = false;
        }
    }

    if (state.grading_enabled) {
        renderer::ColorGradingParams grading_params;
        grading_params.exposure = options.post.grade_exposure;
        grading_params.contrast = options.post.grade_contrast;
        grading_params.saturation = options.post.grade_saturation;
        grading_params.gamma = options.post.grade_gamma;
        grading_params.gain = options.post.grade_gain;
        grading_params.white_balance = {options.post.grade_white_balance_r,
                                        options.post.grade_white_balance_g,
                                        options.post.grade_white_balance_b};
        if (!state.grading_pass.create(device, shader_directory / "fullscreen.vert.spv",
                                       shader_directory / "post_grade.frag.spv") ||
            !state.grading_pass.set_params(grading_params)) {
            WHALE_LOG_WARN("app", "colour grading disabled: pass creation failed");
            state.grading_enabled = false;
        }
    }
}

} // namespace whale::pbr_sample
