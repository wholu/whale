#include "PbrMultiScatter.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::pbr_sample {

renderer::AtmosphereMultiScatterSettings map_multi_scatter_settings(const Options& options) {
    renderer::AtmosphereMultiScatterSettings settings;
 // The lane follows the SkyAO gate: with the clouds off there is no carrier term, matching the reference
 // where `r.VolumetricCloud.SkyAO > 0` also requires the cloud system.
    settings.enabled = options.cloud_sky_ao_multiscatter && options.cloud_sky_ao;
    settings.high_quality = options.cloud_sky_ao_multiscatter_high_quality;
    settings.lut_sample_count =
        static_cast<whale::f32>(std::clamp(options.cloud_sky_ao_multiscatter_samples, 1u, 64u));
    settings.multi_scattering_factor =
        std::clamp(options.cloud_sky_ao_multiscatter_factor, 0.0f, 100.0f);
    return settings;
}

bool setup_multi_scatter(whale::rhi::Device& device,
                        const std::filesystem::path& shader_directory,
                        const Options& options, renderer::SkyAtmospherePass& sky,
                        MultiScatterSetup& state) {
    state.settings = map_multi_scatter_settings(options);

    state.active = false;
    if (!state.settings.enabled) {
 // The sky pass owns the disabled-path fallback (black 1x1 + zeroed block).
        sky.set_multiscatter_lut(nullptr);
        sky.update_multiscatter(make_multi_scatter_uniforms(options, state));
        WHALE_LOG_INFO("app", "atmosphere multi-scattering disabled: single-scattering march only");
        return true;
    }

    std::string error;
    if (!state.pass.create(device, shader_directory, state.settings, &error)) {
        WHALE_LOG_WARN("app", "atmosphere multi-scattering disabled: {}", error);
        state.settings.enabled = false;
        sky.set_multiscatter_lut(nullptr);
        sky.update_multiscatter(make_multi_scatter_uniforms(options, state));
        return true;
    }

 // The LUT is a light-independent transfer, so one immediate bake is enough: unlike the cloud
 // maps it does not depend on the camera, the sun or the clouds.
    if (!state.pass.bake(device, &error)) {
        WHALE_LOG_WARN("app", "atmosphere multi-scattering disabled: {}", error);
        state.settings.enabled = false;
        sky.set_multiscatter_lut(nullptr);
        sky.update_multiscatter(make_multi_scatter_uniforms(options, state));
        return true;
    }
    state.active = true;
    sky.set_multiscatter_lut(state.pass.lut());
    sky.update_multiscatter(make_multi_scatter_uniforms(options, state));
    WHALE_LOG_INFO("app",
                 "atmosphere multi-scattering enabled: {}^2 LUT, {} samples per axis, "
                 "factor {:.2f}, {} path",
                 state.pass.lut() != nullptr ? 32u : 0u, state.settings.lut_sample_count,
                 state.settings.multi_scattering_factor,
                 state.settings.high_quality ? "64-direction sphere" : "two-direction");
    return true;
}

bool update_multi_scatter(whale::rhi::Device& device, const Options& options,
                          renderer::SkyAtmospherePass& sky, MultiScatterSetup& state) {
    if (!state.active) {
        return true;
    }
    std::string error;
    if (!state.pass.update(device, state.settings, &error)) {
        WHALE_LOG_WARN("app", "atmosphere multi-scattering update failed: {}", error);
        return false;
    }
    sky.update_multiscatter(make_multi_scatter_uniforms(options, state));
    return true;
}

renderer::MultiScatterUniforms make_multi_scatter_uniforms(const Options& options,
                                                           const MultiScatterSetup& state) {
    renderer::MultiScatterUniforms uniforms{};
 // The bake pass owns the LUT's own values; this block only carries the settings the march
 // needs at sample time. A zero factor is the disabled path: the shader's term vanishes.
    const whale::f32 factor =
        state.active ? std::clamp(options.cloud_sky_ao_multiscatter_factor, 0.0f, 100.0f) : 0.0f;
    uniforms.params = whale::Vec4(std::max(state.settings.lut_sample_count, 1.0f),
                                state.settings.high_quality ? 1.0f : 0.0f, factor, 0.0f);
 // the reference's default `Atmosphere.GroundAlbedo`, 0.4 linear (SkyAtmosphereComponent.cpp:89). The
 // bake pass rewrites its own block with the same value, so both sides agree.
    uniforms.albedo = whale::Vec4(0.4f, 0.4f, 0.4f, 0.0f);
    return uniforms;
}

} // namespace whale::pbr_sample
