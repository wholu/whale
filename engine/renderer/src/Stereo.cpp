#include "whale/renderer/Stereo.h"

namespace whale::renderer {

const char* to_string(Eye value) {
    switch (value) {
    case Eye::Left:
        return "left";
    case Eye::Right:
        return "right";
    }
    return "unknown";
}

StereoViews compute_stereo_views(const Camera& camera, f32 aspect_ratio,
                                 const StereoConfig& config) {
    StereoViews result;
    result.head_position = camera.position();

    if (config.force_mono) {
        StereoView& view = result.views[0];
        view.eye = Eye::Left;
        view.valid = true;
        view.position = camera.position();
        view.view = camera.view();
        view.projection = camera.projection(aspect_ratio);
        view.view_projection = camera.view_projection(aspect_ratio);
        result.view_count = 1;
        result.stereo = false;
        return result;
    }

    const f32 half_ipd = config.interpupillary_distance * 0.5f;
    const Vec3 eye_offset = Vec3::unit_y() * config.eye_height_offset;
    const Vec3 right = camera.right();

    for (u32 index = 0; index < kEyeCount; ++index) {
        const Eye eye = index == 0 ? Eye::Left : Eye::Right;
        // Parallel eyes: only the position moves. Yawing each eye inward would
        // introduce the toe-in distortion that VR compositors expect to correct.
        const f32 side = eye == Eye::Left ? -half_ipd : half_ipd;
        Camera eye_camera = camera;
        eye_camera.set_position(camera.position() + right * side + eye_offset);

        StereoView& view = result.views[index];
        view.eye = eye;
        view.valid = true;
        view.position = eye_camera.position();
        view.view = eye_camera.view();
        view.projection = eye_camera.projection(aspect_ratio);
        view.view_projection = eye_camera.view_projection(aspect_ratio);
    }

    result.view_count = kEyeCount;
    result.stereo = true;
    return result;
}

StereoStatus evaluate_stereo(const FeatureFlags& flags, const CompiledFeatures& compiled,
                             const rhi::DeviceCapabilities& device, const StereoConfig& config) {
    StereoStatus status;
    status.config = config;
    status.multiview = device.multiview;
    status.max_views = device.max_multiview_view_count;
    const bool device_supported =
        device.multiview && device.max_multiview_view_count >= kEyeCount;
    status.feature = FeatureStatus::make(flags.vr_stereo, compiled.vr_stereo, device_supported);
    return status;
}

} // namespace whale::renderer
