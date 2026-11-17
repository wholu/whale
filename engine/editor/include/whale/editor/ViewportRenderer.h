#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/CloudShadowFallback.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/Tonemap.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>

namespace whale::renderer {
class AmbientVolumeField;
class Camera;
class ShaderLibrary;
class Pipeline;
} // namespace whale::renderer

namespace whale::editor {

class EditorScene;

// Renders the editor world through FrameGraph into an Rgba8Unorm texture that ImGui
// displays with Image(). The target is recreated only on a real pixel-size change; the
// previous graph is retired after a device idle so in-flight submissions stay valid.
class ViewportRenderer {
public:
    static constexpr u32 kFramesInFlight = 2;

    ViewportRenderer();
    ~ViewportRenderer();

    ViewportRenderer(const ViewportRenderer&) = delete;
    ViewportRenderer& operator=(const ViewportRenderer&) = delete;

    [[nodiscard]] bool initialize(rhi::Device& device, const std::filesystem::path& shader_directory,
                                  EditorScene& scene);
    void destroy();

    // Rebuilds the graph when the requested pixel size changed. Safe to call outside a
    // frame (it waits for the device before retiring the old target). The loop calls it
    // with the previous frame's requested size, so ImGui never references a dead texture.
    [[nodiscard]] bool prepare(u32 width, u32 height);

    // Records the graph. `width`/`height` are pixels, not points.
    void render(rhi::CommandList& commands, const renderer::Camera& camera, u32 width, u32 height);

    [[nodiscard]] rhi::Texture* texture() const;
    [[nodiscard]] u32 width() const { return width_; }
    [[nodiscard]] u32 height() const { return height_; }
    [[nodiscard]] u32 pass_count() const;

private:
    struct CameraUniforms {
        alignas(16) Mat4 view;
        alignas(16) Mat4 projection;
        alignas(16) Mat4 view_projection;
        alignas(16) Mat4 prev_view_projection;
        alignas(16) Mat4 view_projection_unjittered;
        alignas(16) Vec4 position_exposure;
    };
    struct GpuLight {
        alignas(16) Vec4 position_range;
        alignas(16) Vec4 color_intensity;
        alignas(16) Vec4 direction_type;
        alignas(16) Vec4 spot_params;
    };
    struct LightUniforms {
        alignas(16) Vec4 direction;
        alignas(16) Vec4 color;
        alignas(16) Vec4 ambient;
        alignas(16) Vec4 counts;
        GpuLight lights[8];
    };
    struct ViewParams {
        alignas(16) Mat4 inv_view_projection;
        alignas(16) Vec4 debug_flags;
        alignas(16) Vec4 sky_params;
        alignas(16) Vec4 sun_color;
    };
    struct FrameResources {
        std::unique_ptr<rhi::Buffer> camera;
        std::unique_ptr<rhi::Buffer> lights;
        std::unique_ptr<rhi::Buffer> view;
        std::unique_ptr<rhi::DescriptorSet> set;
    };

    [[nodiscard]] bool create_static_resources(const std::filesystem::path& shader_directory);
    [[nodiscard]] bool build_graph(u32 width, u32 height);
    void update_uniforms(const renderer::Camera& camera, u32 width, u32 height);
    void draw_sky_view(rhi::CommandList& commands);
    void draw_sky(rhi::CommandList& commands);
    void draw_opaque(rhi::CommandList& commands);

    rhi::Device* device_ = nullptr;
    EditorScene* scene_ = nullptr;
    std::filesystem::path shader_directory_;

    std::unique_ptr<rhi::DescriptorSetLayout> camera_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> ibl_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_layout_;
    // Forward pbr.frag reserves set 4/5 for VTEX/bindless permutations and
    // binds the AmbientVolume field at set 6. The viewport has neither VTEX nor
    // bindless, but the pipeline layout must still declare every set the shader
    // module names, so sets 4/5 are empty and set 6 is a disabled field
    // (counts.x == 0 samples the identity).
    std::unique_ptr<rhi::DescriptorSetLayout> empty_layout_;
    std::unique_ptr<renderer::AmbientVolumeField> ambient_volumes_;
    std::unique_ptr<rhi::Sampler> ibl_sampler_;
    std::unique_ptr<rhi::Sampler> lut_sampler_;
    std::unique_ptr<rhi::Sampler> shadow_sampler_;
    std::unique_ptr<rhi::Sampler> raw_shadow_sampler_;

    // Set-3 bindings 4/5 are the cloud shadow map and its receiver block. The editor has no
    // cloud pass, so it always binds the white/zero fallback.
    renderer::CloudShadowFallback cloud_shadow_fallback_;

    std::unique_ptr<rhi::Texture> shadow_texture_;
    std::unique_ptr<rhi::Texture> ibl_cube_;
    std::unique_ptr<rhi::Texture> ibl_lut_;
    std::unique_ptr<rhi::Texture> exposure_texture_;
    std::unique_ptr<rhi::Texture> bloom_fallback_;
    std::unique_ptr<rhi::Buffer> shadow_uniforms_;
    std::unique_ptr<rhi::DescriptorSet> ibl_set_;
    std::unique_ptr<rhi::DescriptorSet> shadow_set_;
    std::array<FrameResources, kFramesInFlight> frames_;

    std::unique_ptr<renderer::ShaderLibrary> shaders_;
    renderer::SkyAtmospherePass sky_;
    renderer::TonemapPass tonemap_;

    std::unique_ptr<renderer::FrameGraph> graph_;
    renderer::TextureHandle viewport_handle_ = renderer::FrameGraph::kInvalid;
    u32 width_ = 0;
    u32 height_ = 0;
    u32 pending_width_ = 0;
    u32 pending_height_ = 0;
    u32 pending_stable_frames_ = 0;
    u32 last_draw_calls_ = 0;
};

} // namespace whale::editor
