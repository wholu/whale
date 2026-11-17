#pragma once

#include "whale/core/Features.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Camera.h"
#include "whale/rhi/Device.h"

#include <array>

namespace whale::renderer {

enum class Eye : u8 { Left = 0, Right = 1 };

inline constexpr u32 kEyeCount = 2;

[[nodiscard]] const char* to_string(Eye value);

struct StereoConfig {
    // Center-to-center distance between the pupils, in meters.
    f32 interpupillary_distance = 0.064f;
    // Vertical offset applied to both eyes, in meters. Useful for a standing rig.
    f32 eye_height_offset = 0.0f;
    // Keeps the pair available for debugging the mono path.
    bool force_mono = false;
};

struct StereoView {
    Eye eye = Eye::Left;
    bool valid = false;
    Vec3 position{};
    Mat4 view{};
    Mat4 projection{};
    Mat4 view_projection{};
};

struct StereoViews {
    std::array<StereoView, kEyeCount> views{};
    u32 view_count = 0;
    bool stereo = false;
    Vec3 head_position{};
};

// Builds parallel-eye cameras from a mono camera: both eyes share the mono
// orientation (no toe-in) and are offset along the camera's right vector. Pure CPU
// math, so headless tests cover the rig without a Vulkan device.
[[nodiscard]] StereoViews compute_stereo_views(const Camera& camera, f32 aspect_ratio,
                                               const StereoConfig& config = {});

struct StereoStatus {
    FeatureStatus feature;
    bool multiview = false;
    u32 max_views = 0;
    StereoConfig config{};

    [[nodiscard]] bool enabled() const {
        return feature.enabled() && multiview && max_views >= kEyeCount;
    }

    [[nodiscard]] const char* reason() const {
        if (!feature.requested) {
            return "vr stereo not requested";
        }
        if (!feature.compiled_in) {
            return "vr stereo not compiled in";
        }
        if (!multiview) {
            return "multiview is not supported";
        }
        if (max_views < kEyeCount) {
            return "not enough multiview views";
        }
        return "enabled";
    }
};

[[nodiscard]] StereoStatus evaluate_stereo(const FeatureFlags& flags,
                                           const CompiledFeatures& compiled,
                                           const rhi::DeviceCapabilities& device,
                                           const StereoConfig& config = {});

} // namespace whale::renderer
