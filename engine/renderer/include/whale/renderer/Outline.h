#pragma once

#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/OutlineEdge.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>

namespace whale::renderer {

struct OutlineSettings {
    OutlineMode mode = OutlineMode::Depth;
    f32 width = 2.0f;       // pixel radius of the Sobel taps and mask dilation
    f32 threshold = 0.05f;  // relative linear-depth difference
    // Reconstructed-normal crease threshold. 0 keeps the legacy depth-only edge; the sample
    // enables it only when a style profile asks for it.
    f32 normal_threshold = 0.0f;
    Vec3 color{0.035f, 0.025f, 0.045f};
    f32 near_plane = 0.1f;
    f32 far_plane = 200.0f;
    // Needed to reconstruct view-space positions from depth for the normal term.
    f32 tan_half_fov_y = 0.577350f;
    f32 aspect = 1.777778f;
    bool enabled = true;
};

// Screen-space outline. Two edge sources share one fullscreen pass:
//   * a depth edge (3x3 Laplacian plus an optional reconstructed-normal crease term), and
//   * an object mask ("stencil") dilation: toon/NPR objects write coverage into a single-
//     channel mask, then this pass dilates it by `outline_width` pixels.
// The pass writes solid outline color into the HDR/velocity MRT. Unlike an inverted hull,
// this handles open meshes (courtyard ground, walls) without expanding their silhouette toward
// the camera.
class OutlinePass {
public:
    OutlinePass();
    ~OutlinePass();

    OutlinePass(const OutlinePass&) = delete;
    OutlinePass& operator=(const OutlinePass&) = delete;
    OutlinePass(OutlinePass&&) = delete;
    OutlinePass& operator=(OutlinePass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& fragment_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Adds toon.outline after the opaque pass. `mask` is the object mask produced by
    // OutlineMaskPass; it may be kInvalid for a depth-only profile. `enabled` may point at a
    // runtime toggle and is read during recording. `width`/`height` default to 0, which keeps
    // the swapchain extent (pre-render-scale behavior).
    void add_to_graph(FrameGraph& graph, TextureHandle color, TextureHandle velocity,
                      TextureHandle depth, TextureHandle mask, const OutlineSettings& settings,
                      const bool* enabled, u32 width = 0, u32 height = 0);

private:
    // Per-slot parameter ring. Three covers the maximum RHI frames in flight.
    static constexpr u32 kRing = 3;

    struct Params {
        alignas(16) Vec4 color{0.035f, 0.025f, 0.045f, 1.0f};
        // x = pixel width, y = relative depth threshold, z = near plane, w = far plane
        alignas(16) Vec4 params{2.0f, 0.05f, 0.1f, 200.0f};
        // x = normal threshold (0 = depth only), y = mode, z = tan(fov/2), w = aspect
        alignas(16) Vec4 edge{0.0f, 1.0f, 0.577350f, 1.777778f};
        alignas(16) Vec4 reserved{0.0f, 0.0f, 0.0f, 0.0f};
    };
    static_assert(sizeof(Params) == 64);

    void record(rhi::CommandList& commands, const OutlineSettings& settings, u32 width, u32 height);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> depth_sampler_;
    std::unique_ptr<rhi::Sampler> mask_sampler_;
    std::unique_ptr<rhi::Texture> empty_mask_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::array<std::shared_ptr<rhi::Buffer>, kRing> params_buffers_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> sets_{};
};

// Per-object object-mask pass. Toon/NPR materials are drawn with a trivial fragment stage into
// a single-channel target while the opaque depth buffer rejects hidden fragments, so the mask
// contains only visible stylized surfaces. A software mask is used instead of a hardware
// stencil attachment because the v1 RHI has no stencil state; the dilation is identical.
class OutlineMaskPass {
public:
    OutlineMaskPass();
    ~OutlineMaskPass();

    OutlineMaskPass(const OutlineMaskPass&) = delete;
    OutlineMaskPass& operator=(const OutlineMaskPass&) = delete;
    OutlineMaskPass(OutlineMaskPass&&) = delete;
    OutlineMaskPass& operator=(OutlineMaskPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& static_vertex_shader,
                              const std::filesystem::path& skinned_vertex_shader,
                              const std::filesystem::path& skin_cache_vertex_shader,
                              const std::filesystem::path& fragment_shader,
                              const rhi::DescriptorSetLayout& camera_layout,
                              const rhi::DescriptorSetLayout& material_layout,
                              const rhi::DescriptorSetLayout* skin_cache_layout);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Static, palette-skinned and GPU-skin-cache variants. Returns null for an absent variant.
    [[nodiscard]] rhi::Pipeline* pipeline(bool skinned, bool skin_cache) const;

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::Pipeline> static_pipeline_;
    std::unique_ptr<rhi::Pipeline> skinned_pipeline_;
    std::unique_ptr<rhi::Pipeline> skin_cache_pipeline_;
};

} // namespace whale::renderer
