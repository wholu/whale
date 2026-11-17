#include "PbrAtmosphere.h"

#include "PbrSampleUtils.h"

#include "whale/core/Log.h"

namespace whale::pbr_sample {

bool setup_atmosphere(rhi::Device& device, const std::filesystem::path& shader_directory,
                      const rhi::DescriptorSetLayout& camera_layout, const Options& options,
                      AtmosphereSetup& state) {
    // R10 sky: transmittance LUT (one-shot bake), per-frame sky-view LUT, and the visible sky.
    state.sky_vertex_code = read_binary_file(shader_directory / "fullscreen.vert.spv");
    if (state.sky_vertex_code.empty()) {
        WHALE_LOG_ERROR("app", "failed to read the fullscreen vertex shader");
        return false;
    }
    {
        std::string sky_error;
        if (!state.sky.create(device, shader_directory, camera_layout, {}, &sky_error)) {
            WHALE_LOG_ERROR("app", "sky atmosphere setup failed: {}", sky_error);
            return false;
        }
        if (!state.sky.bake_transmittance(device, &sky_error)) {
            WHALE_LOG_ERROR("app", "sky transmittance bake failed: {}", sky_error);
            return false;
        }
    }

    state.fog_grid.far_m = options.fog_distance;
    if (options.fog) {
        std::string fog_error;
        if (!state.fog_pass.create(device, shader_directory, state.fog_grid, &fog_error)) {
            WHALE_LOG_WARN("app", "fog disabled: {}", fog_error);
        }
    }
    return true;
}

} // namespace whale::pbr_sample
