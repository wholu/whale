#include "whale/rhi/MobileVulkan.h"
#include "test_framework.h"

#include <string_view>

using namespace whale;

TEST_CASE(mobile_vulkan_probe_defaults) {
    rhi::DeviceCapabilities caps;
    caps.device_class = rhi::DeviceClass::Integrated;
    caps.max_multiview_view_count = 2;

    const rhi::MobileVulkanReport report = rhi::probe_mobile_vulkan(caps);
    CHECK(report.supported);
    CHECK(!report.stereo_capable());
    CHECK(report.texture_compression == rhi::MobileTextureCompression::None);
    CHECK(report.device_class == rhi::DeviceClass::Integrated);
    CHECK(std::string_view(rhi::to_string(report.texture_compression)) == "none");
}

TEST_CASE(mobile_vulkan_probe_texture_profiles) {
    rhi::DeviceCapabilities caps;
    caps.bc = true;
    rhi::MobileVulkanReport report = rhi::probe_mobile_vulkan(caps);
    CHECK(report.supported);
    CHECK(report.texture_compression == rhi::MobileTextureCompression::Bc7);

    caps.astc = true;
    report = rhi::probe_mobile_vulkan(caps);
    CHECK(report.texture_compression == rhi::MobileTextureCompression::Astc);
    CHECK(std::string_view(rhi::to_string(report.texture_compression)) == "astc");

    // The strict mobile profile needs ASTC even when BC7 is available.
    rhi::MobileVulkanRequirements requirements;
    requirements.require_astc = true;
    caps.astc = false;
    report = rhi::probe_mobile_vulkan(caps, requirements);
    CHECK(!report.supported);
    CHECK(std::string_view(report.reason) == "ASTC texture compression is not supported");
}

TEST_CASE(mobile_vulkan_probe_multiview) {
    rhi::DeviceCapabilities caps;
    caps.multiview = true;
    caps.max_multiview_view_count = 3;

    rhi::MobileVulkanRequirements requirements;
    requirements.require_multiview = true;
    requirements.min_multiview_views = 2;
    rhi::MobileVulkanReport report = rhi::probe_mobile_vulkan(caps, requirements);
    CHECK(report.supported);
    CHECK(report.stereo_capable());

    requirements.min_multiview_views = 4;
    report = rhi::probe_mobile_vulkan(caps, requirements);
    CHECK(!report.supported);
    CHECK(std::string_view(report.reason) == "not enough multiview views");

    caps.multiview = false;
    requirements.min_multiview_views = 2;
    report = rhi::probe_mobile_vulkan(caps, requirements);
    CHECK(!report.supported);
    CHECK(std::string_view(report.reason) == "multiview is not supported");
    CHECK(!report.stereo_capable());
}
