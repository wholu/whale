#include "whale/rhi/MobileVulkan.h"

namespace whale::rhi {

const char* to_string(MobileTextureCompression value) {
    switch (value) {
    case MobileTextureCompression::None:
        return "none";
    case MobileTextureCompression::Bc7:
        return "bc7";
    case MobileTextureCompression::Astc:
        return "astc";
    }
    return "unknown";
}

MobileVulkanReport probe_mobile_vulkan(const DeviceCapabilities& capabilities,
                                       const MobileVulkanRequirements& requirements) {
    MobileVulkanReport report;
    report.astc = capabilities.astc;
    report.bc = capabilities.bc;
    report.multiview = capabilities.multiview;
    report.max_multiview_views = capabilities.max_multiview_view_count;
    report.device_class = capabilities.device_class;

    if (report.astc) {
        report.texture_compression = MobileTextureCompression::Astc;
    } else if (report.bc) {
        report.texture_compression = MobileTextureCompression::Bc7;
    }

    if (requirements.require_astc && !report.astc) {
        report.reason = "ASTC texture compression is not supported";
        return report;
    }
    if (requirements.require_multiview) {
        if (!report.multiview) {
            report.reason = "multiview is not supported";
            return report;
        }
        if (report.max_multiview_views < requirements.min_multiview_views) {
            report.reason = "not enough multiview views";
            return report;
        }
    }

    report.supported = true;
    report.reason = "supported";
    return report;
}

} // namespace whale::rhi
