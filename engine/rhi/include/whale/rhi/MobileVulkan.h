#pragma once

#include "whale/core/Config.h"
#include "whale/rhi/Device.h"

namespace whale::rhi {

// Policy knobs for the mobile-oriented Vulkan profile. The engine does not ship a
// separate mobile backend yet; this structure decides whether a device exposes the
// features the forward mobile stub would need.
struct MobileVulkanRequirements {
    // ASTC is requested by FeatureFlags::vulkan_mobile because it is the texture
    // format the mobile content path would target.
    bool require_astc = false;
    // Stereo rendering needs the core Vulkan 1.1 multiview feature.
    bool require_multiview = false;
    u32 min_multiview_views = 2;
};

enum class MobileTextureCompression : u8 { None = 0, Bc7, Astc };

[[nodiscard]] const char* to_string(MobileTextureCompression value);

// CPU-only verdict over DeviceCapabilities. It never touches a Vulkan handle, so
// unit tests can construct synthetic capability sets without a GPU.
struct MobileVulkanReport {
    bool supported = false;
    bool astc = false;
    bool bc = false;
    bool multiview = false;
    u32 max_multiview_views = 0;
    DeviceClass device_class = DeviceClass::Other;
    MobileTextureCompression texture_compression = MobileTextureCompression::None;
    const char* reason = "not probed";

    [[nodiscard]] bool stereo_capable() const {
        return multiview && max_multiview_views >= 2;
    }
};

[[nodiscard]] MobileVulkanReport
probe_mobile_vulkan(const DeviceCapabilities& capabilities,
                    const MobileVulkanRequirements& requirements = {});

} // namespace whale::rhi
