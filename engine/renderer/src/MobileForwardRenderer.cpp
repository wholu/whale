#include "whale/renderer/MobileForwardRenderer.h"

namespace whale::renderer {
namespace {

const char* validate_config(const MobileForwardConfig& config) {
    switch (config.msaa_samples) {
    case 1:
    case 2:
    case 4:
    case 8:
        break;
    default:
        return "unsupported mobile MSAA sample count";
    }
    if (config.max_directional_lights == 0) {
        return "mobile path needs at least one directional light slot";
    }
    if (config.max_directional_lights > 4) {
        return "mobile path supports at most four directional lights";
    }
    if (config.max_local_lights > 64) {
        return "mobile path supports at most 64 local lights";
    }
    if (config.max_shadow_cascades > 4) {
        return "mobile path supports at most four shadow cascades";
    }
    return nullptr;
}

void append_pass(MobileFramePlan& plan, MobilePass pass) {
    if (plan.pass_count < plan.passes.size()) {
        plan.passes[plan.pass_count++] = pass;
    }
}

} // namespace

const char* to_string(RenderPath value) {
    switch (value) {
    case RenderPath::ForwardDesktop:
        return "forward-desktop";
    case RenderPath::ForwardMobile:
        return "forward-mobile";
    }
    return "unknown";
}

const char* to_string(MobilePass value) {
    switch (value) {
    case MobilePass::DepthPrepass:
        return "depth-prepass";
    case MobilePass::Opaque:
        return "opaque";
    case MobilePass::Sky:
        return "sky";
    case MobilePass::Translucent:
        return "translucent";
    case MobilePass::Tonemap:
        return "tonemap";
    }
    return "unknown";
}

MobileFramePlan plan_mobile_frame(const MobileForwardConfig& config, bool has_sky,
                                  bool has_translucent) {
    MobileFramePlan plan;
    if (config.depth_prepass) {
        append_pass(plan, MobilePass::DepthPrepass);
    }
    append_pass(plan, MobilePass::Opaque);
    if (has_sky) {
        append_pass(plan, MobilePass::Sky);
    }
    if (has_translucent) {
        append_pass(plan, MobilePass::Translucent);
    }

    // Inline tonemap is only legal when the color target is resolved, single-sample,
    // and no later pass reads scene color. Translucency reads it, so it disables the
    // subpass and the tonemap becomes a normal pass.
    plan.subpass_tonemap =
        config.subpass_tonemap && config.msaa_samples == 1 && !config.hdr && !has_translucent;
    append_pass(plan, MobilePass::Tonemap);
    plan.multiview = config.multiview;
    return plan;
}

MobileForwardStatus evaluate_mobile_forward(const FeatureFlags& flags,
                                            const CompiledFeatures& compiled,
                                            const rhi::DeviceCapabilities& device,
                                            const MobileForwardConfig& config) {
    MobileForwardStatus status;
    const char* config_error = validate_config(config);
    status.config_valid = config_error == nullptr;
    status.config_error = status.config_valid ? "" : config_error;

    rhi::MobileVulkanRequirements requirements;
    // The strict texture profile is opt-in through vulkan_mobile; stereo always
    // needs multiview.
    requirements.require_astc = flags.vulkan_mobile;
    requirements.require_multiview = config.multiview || flags.vr_stereo;
    status.vulkan = rhi::probe_mobile_vulkan(device, requirements);
    status.feature = FeatureStatus::make(flags.mobile_renderer, compiled.mobile_renderer,
                                         status.vulkan.supported);
    return status;
}

RenderPath select_render_path(const MobileForwardStatus& status) {
    return status.enabled() ? RenderPath::ForwardMobile : RenderPath::ForwardDesktop;
}

MobileForwardStatus MobileForwardRenderer::initialize(const FeatureFlags& flags,
                                                      const CompiledFeatures& compiled,
                                                      const rhi::DeviceCapabilities& device,
                                                      const MobileForwardConfig& config) {
    config_ = config;
    status_ = evaluate_mobile_forward(flags, compiled, device, config_);
    return status_;
}

void MobileForwardRenderer::shutdown() {
    config_ = {};
    status_ = {};
}

bool MobileForwardRenderer::active() const {
    return status_.enabled();
}

RenderPath MobileForwardRenderer::path() const {
    return select_render_path(status_);
}

const MobileForwardConfig& MobileForwardRenderer::config() const {
    return config_;
}

const MobileForwardStatus& MobileForwardRenderer::status() const {
    return status_;
}

MobileFramePlan MobileForwardRenderer::plan_frame(bool has_sky, bool has_translucent) const {
    return plan_mobile_frame(config_, has_sky, has_translucent);
}

} // namespace whale::renderer
