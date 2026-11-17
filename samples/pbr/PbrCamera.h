#pragma once

// The PBR sample's initial camera placement: per-scene home positions, the
// cloth and animation/IK overrides, the perspective projection, and the
// deterministic headless pan anchors.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/renderer/Camera.h"

#include "PbrOptions.h"

namespace whale::pbr_sample {

// Which scene the camera opens on. Every flag driving the choice is already
// resolved from the options by the caller.
struct CameraPlacement {
    bool strata_sw_ab = false;
    bool strata_hzb_demo = false;
    bool color_chart_scene = false;
    bool courtyard_scene = false;
    bool lamina_enabled = false;
    bool neutral_scene = false;
};

// Places the sample camera for the selected scene and returns the home state
// the deterministic headless pan and the motion-capture comparison use.
void place_sample_camera(whale::renderer::Camera& camera,
                         const CameraPlacement& placement, const Options& options,
                         whale::f32 color_chart_camera_z, whale::u32 neutral_camera_far,
                         whale::Vec3& out_home, whale::f32& out_home_yaw, whale::f32& out_home_pitch);

} // namespace whale::pbr_sample
