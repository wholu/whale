#pragma once

// The fog and cloud composites: both replace the lit HDR scene with a fullscreen pass, so they are
// registered together and the caller only has to know which handle to read next.
//
// The passes themselves are owned by their own modules (PbrAtmosphere, PbrClouds); this unit owns
// the frame-graph registration, the two intermediate colour targets and the read edges.

#include "PbrSceneTypes.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/VolumetricCloudPass.h"
#include "whale/renderer/VolumetricFog.h"
#include "whale/rhi/Device.h"

namespace whale::pbr_sample {

struct SceneCompositeInputs {
    renderer::FrameGraph& graph;
    // The pass recording lambdas resolve the frame slot when the graph executes, exactly as they
    // did inline, so they read the device's frame index instead of a cached value.
    rhi::Device& device;
    // Either pass may be invalid; a disabled effect leaves the scene colour untouched.
    renderer::VolumetricFogPass& fog;
    renderer::VolumetricCloudPass& clouds;
    // The lit scene the composites start from (already through the screen-space composite).
    renderer::TextureHandle scene_color = renderer::FrameGraph::kInvalid;
    // Opaque scene depth: the fog composite reads it, and the cloud trace clamps its march to it.
    renderer::TextureHandle depth = renderer::FrameGraph::kInvalid;
    u32 width = 0;
    u32 height = 0;
};

struct SceneCompositeResult {
    // The colour the next stage should read: cloud composite, else fog composite, else the input.
    renderer::TextureHandle scene_color = renderer::FrameGraph::kInvalid;
    // The pre-cloud scene. The cloud composite samples it after the graph has compiled, so the
    // caller needs the handle even though it is not the last written target.
    renderer::TextureHandle cloud_input = renderer::FrameGraph::kInvalid;
};

[[nodiscard]] SceneCompositeResult record_scene_composite(const SceneCompositeInputs& inputs);

} // namespace whale::pbr_sample
