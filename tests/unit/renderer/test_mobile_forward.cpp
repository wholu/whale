#include "whale/renderer/MobileForwardRenderer.h"
#include "test_framework.h"

#include <string_view>

using namespace whale;

namespace {

rhi::DeviceCapabilities mobile_device() {
    rhi::DeviceCapabilities caps;
    caps.device_class = rhi::DeviceClass::Integrated;
    caps.astc = true;
    caps.bc = true;
    caps.multiview = true;
    caps.max_multiview_view_count = 2;
    return caps;
}

} // namespace

TEST_CASE(mobile_forward_desktop_is_unchanged) {
    const FeatureFlags desktop;
    const CompiledFeatures compiled;
    const renderer::MobileForwardStatus status =
        renderer::evaluate_mobile_forward(desktop, compiled, mobile_device());

    CHECK(!status.enabled());
    CHECK(std::string_view(status.reason()) == "mobile renderer not requested");
    CHECK(renderer::select_render_path(status) == renderer::RenderPath::ForwardDesktop);
}

TEST_CASE(mobile_forward_requires_request_compile_and_device) {
    const CompiledFeatures compiled;
    const FeatureFlags flags = FeatureFlags::mobile();
    const renderer::MobileForwardStatus status =
        renderer::evaluate_mobile_forward(flags, compiled, mobile_device());

    if (compiled.mobile_renderer) {
        CHECK(status.enabled());
        CHECK(renderer::select_render_path(status) == renderer::RenderPath::ForwardMobile);
        CHECK(std::string_view(status.reason()) == "enabled");
    } else {
        CHECK(!status.enabled());
        CHECK(std::string_view(status.reason()) == "mobile renderer not compiled in");
        CHECK(renderer::select_render_path(status) == renderer::RenderPath::ForwardDesktop);
    }

    // A capable device is still not enough when the caller does not ask for the path.
    const renderer::MobileForwardStatus unrequested = renderer::evaluate_mobile_forward(
        FeatureFlags::desktop(), compiled, mobile_device());
    CHECK(!unrequested.enabled());
}

TEST_CASE(mobile_forward_vulkan_mobile_requires_astc) {
    rhi::DeviceCapabilities caps = mobile_device();
    caps.astc = false;
    caps.bc = true;

    const renderer::MobileForwardStatus status =
        renderer::evaluate_mobile_forward(FeatureFlags::mobile(), CompiledFeatures{}, caps);
    CHECK(!status.enabled());
    CHECK(!status.vulkan.supported);
    CHECK(std::string_view(status.vulkan.reason) == "ASTC texture compression is not supported");
}

TEST_CASE(mobile_forward_multiview_requirement) {
    rhi::DeviceCapabilities caps = mobile_device();
    caps.multiview = false;

    const FeatureFlags flags = FeatureFlags::mobile();
    const renderer::MobileForwardStatus mono =
        renderer::evaluate_mobile_forward(flags, CompiledFeatures{}, caps);
    // A mono mobile path tolerates a device without multiview.
    CHECK(mono.vulkan.supported);

    renderer::MobileForwardConfig config;
    config.multiview = true;
    const renderer::MobileForwardStatus stereo =
        renderer::evaluate_mobile_forward(flags, CompiledFeatures{}, caps, config);
    CHECK(!stereo.vulkan.supported);
    CHECK(std::string_view(stereo.vulkan.reason) == "multiview is not supported");
}

TEST_CASE(mobile_forward_config_validation) {
    renderer::MobileForwardConfig config;
    config.msaa_samples = 3;
    renderer::MobileForwardStatus status =
        renderer::evaluate_mobile_forward(FeatureFlags::mobile(), CompiledFeatures{},
                                          mobile_device(), config);
    CHECK(!status.config_valid);
    CHECK(!status.enabled());
    CHECK(std::string_view(status.config_error) == "unsupported mobile MSAA sample count");

    config = {};
    config.max_directional_lights = 0;
    status = renderer::evaluate_mobile_forward(FeatureFlags::mobile(), CompiledFeatures{},
                                               mobile_device(), config);
    CHECK(!status.config_valid);
    CHECK(std::string_view(status.config_error) == "mobile path needs at least one directional light slot");

    config = {};
    config.max_shadow_cascades = 5;
    status = renderer::evaluate_mobile_forward(FeatureFlags::mobile(), CompiledFeatures{},
                                               mobile_device(), config);
    CHECK(!status.config_valid);
    CHECK(std::string_view(status.config_error) == "mobile path supports at most four shadow cascades");
}

TEST_CASE(mobile_frame_plan_ordering) {
    renderer::MobileForwardConfig config;
    renderer::MobileFramePlan plan = renderer::plan_mobile_frame(config, false, false);
    REQUIRE(plan.pass_count == 3);
    CHECK(plan.passes[0] == renderer::MobilePass::DepthPrepass);
    CHECK(plan.passes[1] == renderer::MobilePass::Opaque);
    CHECK(plan.passes[2] == renderer::MobilePass::Tonemap);
    CHECK(!plan.subpass_tonemap);

    plan = renderer::plan_mobile_frame(config, true, true);
    REQUIRE(plan.pass_count == 5);
    CHECK(plan.passes[2] == renderer::MobilePass::Sky);
    CHECK(plan.passes[3] == renderer::MobilePass::Translucent);
    CHECK(plan.passes[4] == renderer::MobilePass::Tonemap);

    config.depth_prepass = false;
    plan = renderer::plan_mobile_frame(config, true, false);
    REQUIRE(plan.pass_count == 3);
    CHECK(plan.passes[0] == renderer::MobilePass::Opaque);
    CHECK(plan.passes[1] == renderer::MobilePass::Sky);
    CHECK(plan.passes[2] == renderer::MobilePass::Tonemap);
}

TEST_CASE(mobile_frame_plan_subpass_rules) {
    renderer::MobileForwardConfig config;
    config.subpass_tonemap = true;

    renderer::MobileFramePlan plan = renderer::plan_mobile_frame(config, true, false);
    CHECK(plan.subpass_tonemap);

    // MSAA, HDR, or a translucent pass that samples scene color all force a
    // separate tonemap pass.
    config.msaa_samples = 4;
    CHECK(!renderer::plan_mobile_frame(config, true, false).subpass_tonemap);

    config.msaa_samples = 1;
    config.hdr = true;
    CHECK(!renderer::plan_mobile_frame(config, true, false).subpass_tonemap);

    config.hdr = false;
    CHECK(!renderer::plan_mobile_frame(config, true, true).subpass_tonemap);
}

TEST_CASE(mobile_forward_renderer_stub_lifecycle) {
    renderer::MobileForwardRenderer renderer;
    CHECK(!renderer.active());
    CHECK(renderer.submit_frame() == false);

    const renderer::MobileForwardStatus status =
        renderer.initialize(FeatureFlags::mobile(), CompiledFeatures{}, mobile_device());
    CHECK(renderer.status().enabled() == status.enabled());
    CHECK(renderer.active() == status.enabled());
    CHECK(renderer.submit_frame() == false);
    CHECK(renderer.plan_frame(true, false).pass_count >= 3);

    renderer.shutdown();
    CHECK(!renderer.active());
}
