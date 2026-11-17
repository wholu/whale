#include "PbrSceneComposite.h"

namespace whale::pbr_sample {

namespace {

// The HDR scene is stored with the engine's Y-up convention, so every fullscreen composite (fog,
// clouds, tonemap) renders with a negative-height viewport. Keeping the three lines in one helper
// stops the convention from drifting between the passes.
void set_fullscreen_y_up(rhi::CommandList& commands, u32 width, u32 height) {
    commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width), -static_cast<f32>(height));
    commands.set_scissor(0, 0, width, height);
}

} // namespace

SceneCompositeResult record_scene_composite(const SceneCompositeInputs& inputs) {
    SceneCompositeResult result;
    result.scene_color = inputs.scene_color;

 // The fog composite runs on the fully lit scene (after the screen-space composite) so that fog
 // attenuates reflections and AO as well.
    if (inputs.fog.valid()) {
        rhi::TextureDesc fog_color_desc;
        fog_color_desc.width = inputs.width;
        fog_color_desc.height = inputs.height;
        fog_color_desc.format = rhi::TextureFormat::Rgba16Float;
        fog_color_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        fog_color_desc.name = "scene_color_fog";
        const renderer::TextureHandle fog_color = inputs.graph.create_texture(fog_color_desc);

        renderer::TextureHandle fog_atlas_handle = renderer::FrameGraph::kInvalid;
        if (inputs.fog.volumetric_supported()) {
            fog_atlas_handle = inputs.graph.import_texture(*inputs.fog.atlas());
            const renderer::TextureHandle fog_writes[] = {fog_atlas_handle};
            inputs.graph.add_compute_pass("fog.volume", {}, fog_writes, [inputs](rhi::CommandList& commands) {
                const u32 frame =
                    static_cast<u32>(inputs.device.frame_index() % inputs.device.frames_in_flight());
                inputs.fog.record_volume(commands, frame);
            });
        }

        renderer::FrameGraph::RasterTargets fog_targets;
        fog_targets.color = fog_color;
        fog_targets.load_color = false;
        fog_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
        inputs.graph.add_raster_pass("fog.composite", fog_targets, [inputs](rhi::CommandList& commands) {
            const u32 frame =
                static_cast<u32>(inputs.device.frame_index() % inputs.device.frames_in_flight());
            set_fullscreen_y_up(commands, inputs.width, inputs.height);
            inputs.fog.record_composite(commands, frame);
        });
 // The composite samples the pre-fog scene colour and depth; the graph inserts the
 // attachment -> ShaderRead barriers.
        inputs.graph.add_read("fog.composite", inputs.scene_color);
        inputs.graph.add_read("fog.composite", inputs.depth);
        if (fog_atlas_handle != renderer::FrameGraph::kInvalid) {
            inputs.graph.add_read("fog.composite", fog_atlas_handle);
        }
        result.scene_color = fog_color;
    }

 // Opt-in reference-style cloud shell. The half-resolution trace writes premultiplied
 // scattering/transmittance plus a normalised front depth; the full-resolution composite runs
 // over the sky as well as geometry (clouds are part of the sky), unlike the fog composite.
    if (inputs.clouds.valid()) {
        result.cloud_input = result.scene_color;
        const renderer::TextureHandle cloud_color_handle =
            inputs.graph.import_texture(*inputs.clouds.cloud_color());
        const renderer::TextureHandle cloud_depth_handle =
            inputs.graph.import_texture(*inputs.clouds.cloud_depth());
        const renderer::TextureHandle cloud_writes[] = {cloud_color_handle, cloud_depth_handle};
        inputs.graph.add_compute_pass("clouds.trace", {}, cloud_writes, [inputs](rhi::CommandList& commands) {
            const u32 frame =
                static_cast<u32>(inputs.device.frame_index() % inputs.device.frames_in_flight());
            inputs.clouds.record_trace(commands, frame);
        });
 // The trace samples the opaque scene depth to clamp the march to geometry.
        inputs.graph.add_read("clouds.trace", inputs.depth);

        rhi::TextureDesc cloud_composite_desc;
        cloud_composite_desc.width = inputs.width;
        cloud_composite_desc.height = inputs.height;
        cloud_composite_desc.format = rhi::TextureFormat::Rgba16Float;
        cloud_composite_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        cloud_composite_desc.name = "scene_color_clouds";
        const renderer::TextureHandle cloud_composite = inputs.graph.create_texture(cloud_composite_desc);

        renderer::FrameGraph::RasterTargets cloud_targets;
        cloud_targets.color = cloud_composite;
        cloud_targets.load_color = false;
        cloud_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
        inputs.graph.add_raster_pass("clouds.composite", cloud_targets, [inputs](rhi::CommandList& commands) {
            const u32 frame =
                static_cast<u32>(inputs.device.frame_index() % inputs.device.frames_in_flight());
            set_fullscreen_y_up(commands, inputs.width, inputs.height);
            inputs.clouds.record_composite(commands, frame);
        });
        inputs.graph.add_read("clouds.composite", result.scene_color);
        inputs.graph.add_read("clouds.composite", inputs.depth);
        inputs.graph.add_read("clouds.composite", cloud_color_handle);
        inputs.graph.add_read("clouds.composite", cloud_depth_handle);
        result.scene_color = cloud_composite;
    }
    return result;
}

} // namespace whale::pbr_sample
