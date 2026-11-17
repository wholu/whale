#pragma once

// The R3 screen-space effects: SSAO, SSR and the composite, seeded from the
// sample options.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged. The passes live in a state struct because they are
// neither copyable nor movable and the frame loop reads them after setup.

#include "PbrOptions.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/rhi/Device.h"

#include <filesystem>

namespace whale::pbr_sample {

struct ScreenSpaceSetup {
    renderer::SsaoSettings ssao_settings{};
    renderer::SsrSettings ssr_settings{};
    renderer::ScreenSpaceCompositeSettings screen_space_settings{};
    renderer::SsaoPass ssao_pass;
    renderer::SsrPass ssr_pass;
    renderer::ScreenSpaceComposite screen_space_composite;
};

// Seeds the settings and creates the passes. A creation failure warns and
// continues without that effect, so lavapipe and integrated GPUs degrade
// gracefully.
void setup_screen_space_effects(whale::rhi::Device& device, const std::filesystem::path& shader_directory,
                                const Options& options, ScreenSpaceSetup& state);

// The frame registration for SSAO, SSR and their composite. Split out of the frame loop because
// the three passes share one view and one set of source handles; a caller that recorded them
// separately would have to repeat the view construction three times.
struct ScreenSpaceFrameInputs {
    renderer::FrameGraph& graph;
    const Options& options;
    renderer::ScreenSpaceView view;
    renderer::TextureHandle hdr = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle depth = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle velocity = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle gbuffer_normals = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle gbuffer_material = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle fallback_ibl = renderer::FrameGraph::kInvalid;
    f32 fallback_max_lod = 0.0f;
    // Min/max depth pyramid, already resolved for this frame. Invalid runs the linear march.
    renderer::SsrHzbInput hzb{};
    // Glint's L2 reflections replace SSR when they are on, so the trace must stand down.
    bool glint_reflections = false;
};

// `source` is the image the next stage should read: the composite output when either effect ran,
// otherwise the caller's HDR colour unchanged. The readback handles are diagnostics only; they
// record graph handles and add no pass.
struct ScreenSpaceFrameResult {
    renderer::TextureHandle source = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ao = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle reflection = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle readback_depth = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle readback_normals = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle readback_material = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle readback_velocity = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle readback_scene = renderer::FrameGraph::kInvalid;
    renderer::SsrHzbLayout readback_hzb_layout{};
};

[[nodiscard]] ScreenSpaceFrameResult record_screen_space(ScreenSpaceSetup& setup,
                                                         const ScreenSpaceFrameInputs& inputs);

} // namespace whale::pbr_sample
