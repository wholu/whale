#pragma once

// The optional GPU particle demo: 100k sparks, 20k ribbon trails, soft smoke
// and a small light field, created and configured from the sample options.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged. The pass and the mesh SDF volume are owned by the
// caller because EmberPass is neither copyable nor movable and the CPU
// fallback keeps the SDF pointer for the whole run.

#include "PbrOptions.h"
#include "whale/ember/MeshSdf.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/ember/Ember.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <string>

namespace whale::pbr_sample {

// Creates the pass, the optional mesh SDF, and the four demo emitters. Returns
// true when the pass holds emitters; on failure the pass is destroyed and the
// caller treats the particle system as absent (a warning is logged either way).
[[nodiscard]] bool setup_ember_particles(whale::rhi::Device& device,
                                         const std::filesystem::path& shader_directory,
                                         const Options& options, whale::renderer::EmberPass& pass,
                                         whale::ember::MeshSdfVolume& sdf_demo, bool& sdf_ready);

// One frame of particle input. The camera and the lighting sets stay with the caller because the pass
// must not own anything that lives for the whole frame.
struct EmberFrameInputs {
    const Options& options;
    f32 delta_time = 0.0f;
    Vec3 sun_direction{0.0f, -1.0f, 0.0f};
    f32 sun_intensity = 0.0f;
    f32 exposure = 1.0f;
    Vec3 sun_color{1.0f, 1.0f, 1.0f};
    const rhi::DescriptorSet* ibl = nullptr;
    // The shadow set, or the paged receiver when UMBRA is on; the pass does not care which.
    const rhi::DescriptorSet* lighting_shadow = nullptr;
    bool umbra = false;
    bool shadows_enabled = false;
    bool ibl_enabled = false;
};

// The sorting, depth-collision and soft-fade view. Jittered projections would make the sort order
// flicker, so the caller passes the unjittered one.
[[nodiscard]] ember::GpuFrameView ember_frame_view(const renderer::Camera& camera, const Mat4& projection);

// Advances one frame: settings from the options, the lighting sets, then the simulation update.
void update_ember_frame(rhi::Device& device, const renderer::Camera& camera, const Mat4& projection,
                        const EmberFrameInputs& inputs, renderer::EmberPass& pass);

// The periodic stats line. Sampled every 120 frames because the counters only move that fast.
void log_ember_stats(const renderer::Camera& camera, const Mat4& projection, renderer::EmberPass& pass,
                     u32 rendered_frames);

} // namespace whale::pbr_sample
