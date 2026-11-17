#pragma once

#include "whale/core/Features.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/MobileVulkan.h"

#include <array>

namespace whale::renderer {

enum class RenderPath : u8 { ForwardDesktop = 0, ForwardMobile };

[[nodiscard]] const char* to_string(RenderPath value);

// Settings for the forward-only mobile path. Defaults favor bandwidth and
// fill-rate over the existing desktop path: one cascade, one directional light,
// small local-light count, no HDR or MSAA.
struct MobileForwardConfig {
    bool depth_prepass = true;
    // Vulkan can combine the final tonemap into a subpass when there is no MSAA,
    // no HDR target, and no translucent pass reading scene color.
    bool subpass_tonemap = false;
    bool hdr = false;
    u32 msaa_samples = 1;
    u32 max_directional_lights = 1;
    u32 max_local_lights = 8;
    u32 max_shadow_cascades = 1;
    // Submit both eyes in one multiview pass. Requires the vr_stereo feature and a
    // multiview-capable device; the stub does not record the draws yet.
    bool multiview = false;
};

enum class MobilePass : u8 { DepthPrepass = 0, Opaque, Sky, Translucent, Tonemap };

[[nodiscard]] const char* to_string(MobilePass value);

struct MobileFramePlan {
    std::array<MobilePass, 5> passes{};
    u32 pass_count = 0;
    bool subpass_tonemap = false;
    bool multiview = false;
};

// Pure CPU pass list. It exists so the forward ordering and subpass rules are
// testable before a full mobile port records any commands.
[[nodiscard]] MobileFramePlan plan_mobile_frame(const MobileForwardConfig& config, bool has_sky,
                                                bool has_translucent);

struct MobileForwardStatus {
    FeatureStatus feature;
    rhi::MobileVulkanReport vulkan;
    bool config_valid = true;
    const char* config_error = "";

    [[nodiscard]] bool enabled() const {
        return feature.enabled() && vulkan.supported && config_valid;
    }

    [[nodiscard]] const char* reason() const {
        if (!feature.requested) {
            return "mobile renderer not requested";
        }
        if (!feature.compiled_in) {
            return "mobile renderer not compiled in";
        }
        if (!config_valid) {
            return config_error;
        }
        if (!vulkan.supported) {
            return vulkan.reason;
        }
        return "enabled";
    }
};

// Gates the stub on the same three-way rule as every optional capability, plus a
// device-level Vulkan profile probe and configuration validation.
[[nodiscard]] MobileForwardStatus
evaluate_mobile_forward(const FeatureFlags& flags, const CompiledFeatures& compiled,
                        const rhi::DeviceCapabilities& device,
                        const MobileForwardConfig& config = {});

// Defaults to the existing desktop path unless the mobile stub is fully enabled.
[[nodiscard]] RenderPath select_render_path(const MobileForwardStatus& status);

// CPU-only stub. initialize() validates flags, device support, and configuration,
// and plan_frame() describes what the forward path would record. submit_frame()
// deliberately reports failure so a caller falls back to the desktop path; no GPU
// command is ever recorded here.
class MobileForwardRenderer {
public:
    MobileForwardStatus initialize(const FeatureFlags& flags, const CompiledFeatures& compiled,
                                   const rhi::DeviceCapabilities& device,
                                   const MobileForwardConfig& config = {});
    void shutdown();

    [[nodiscard]] bool active() const;
    [[nodiscard]] RenderPath path() const;
    [[nodiscard]] const MobileForwardConfig& config() const;
    [[nodiscard]] const MobileForwardStatus& status() const;
    [[nodiscard]] MobileFramePlan plan_frame(bool has_sky, bool has_translucent) const;

    // Always false until the full mobile port lands.
    [[nodiscard]] bool submit_frame() const { return false; }

private:
    MobileForwardStatus status_{};
    MobileForwardConfig config_{};
};

} // namespace whale::renderer
