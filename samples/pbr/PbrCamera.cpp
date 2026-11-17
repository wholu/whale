#include "PbrCamera.h"

#include "whale/core/Config.h"
#include "whale/math/Math.h"

#include <algorithm>

namespace whale::pbr_sample {

void place_sample_camera(renderer::Camera& camera, const CameraPlacement& placement,
                         const Options& options, f32 color_chart_camera_z,
                         u32 neutral_camera_far, Vec3& out_home, f32& out_home_yaw,
                         f32& out_home_pitch) {
    if (placement.strata_sw_ab) {
        // Frame the deterministic visibility A/B grid head-on.
        camera.set_position({0.0f, 0.10f, 3.0f});
        camera.set_orientation(0.0f, 0.0f);
    } else if (placement.strata_hzb_demo) {
        // Fixed view of the repair demo: the wall sweeps across the centre of the frame.
        camera.set_position({0.0f, 1.60f, 12.0f});
        camera.set_orientation(0.0f, 0.0f);
    } else if (placement.color_chart_scene) {
        camera.set_position({0.0f, 0.0f, color_chart_camera_z});
        camera.set_orientation(0.0f, 0.0f);
    } else if (placement.courtyard_scene) {
        camera.set_position({0.0f, 1.70f, 12.8f});
        camera.set_orientation(0.0f, -0.035f);
    } else if (placement.lamina_enabled) {
        camera.set_position({0.0f, 2.10f, 7.60f});
        camera.set_orientation(0.0f, -0.12f);
    } else if (placement.neutral_scene) {
        // Fixed cross-engine view: position and orientation are mirrored by the glTF exporter.
        camera.set_position({0.0f, 2.40f, 8.00f});
        camera.set_orientation(0.0f, -0.16f);
    } else {
        camera.set_position({0.0f, 6.4f, 14.0f});
        camera.set_orientation(0.0f, -0.44f);
    }
    if (options.cloth) {
        // The cape hangs on the character's back, so the cloth demo starts on a
        // rear three-quarter view instead of the front-facing default.
        const f32 character_x = placement.courtyard_scene ? 0.0f : 3.2f;
        const f32 character_z = placement.courtyard_scene ? 8.5f : 8.2f;
        camera.set_position({character_x + 1.65f, 1.80f, character_z - 3.05f});
        camera.set_orientation(-2.64f, -0.14f);
    }
    if (options.anim_ik || options.anim_foot) {
        // Frame the animated character so the raised hand/foot is legible.
        const f32 character_x = placement.courtyard_scene ? 0.0f : 3.2f;
        const f32 character_z = placement.courtyard_scene ? 8.5f : 8.2f;
        camera.set_position({character_x, 1.35f, character_z + 3.1f});
        camera.set_orientation(0.0f, -0.12f);
    }
    camera.set_perspective(55.0f, 0.1f, placement.neutral_scene ? neutral_camera_far : 200.0f);

    // Deterministic headless pan used by the world-selection motion capture. It moves the camera
    // sideways and turns it toward the authored courtyard focus; the Glint selection follows
    // through its normal per-frame update.
    out_home = camera.position();
    out_home_yaw = camera.yaw();
    out_home_pitch = camera.pitch();
}

} // namespace whale::pbr_sample
