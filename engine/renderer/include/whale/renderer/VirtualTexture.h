#pragma once

#include "whale/asset/VirtualTexture.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale::renderer {

// World-space mapping of the virtual-textured surface. The feedback pass
// reprojects the depth buffer onto this plane and rejects pixels outside the
// UV rectangle, so several surfaces can coexist in one scene.
struct VtexFeedbackPlane {
    Vec3 origin{0.0f, 0.0f, 0.0f}; // world position at UV (0,0)
    Vec3 axis_u{1.0f, 0.0f, 0.0f}; // world offset per one UV unit
    Vec3 axis_v{0.0f, 0.0f, 1.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    // Inclusive feedback rectangle in the plane's UV space. The material UV
    // transform may tile the product beyond [0,1], so the caller passes the
    // actual tiled extent.
    Vec2 uv_min{0.0f, 0.0f};
    Vec2 uv_max{1.0f, 1.0f};
};

struct VtexRuntimeOptions {
    u64 budget_bytes = asset::kVtexDefaultBudgetBytes;
    u32 max_uploads_per_frame = asset::kVtexDefaultUploadsPerFrame;
    u32 tile_pixels = 16;
    u32 atlas_slots = 0; // 0 = derived from the product and budget
    // Anisotropic tap budget (1..8). 1 reproduces the isotropic trilinear path.
    u32 max_aniso_taps = asset::kVtexMaxAnisoTaps;
    // --vtex-debug view id: 0 split, 1 sampled, 2 residency, 5 page heat map.
    u32 debug_view = 0;
};

// Resolved anisotropic budget written to the shader. Requests are clamped to
// [1, kVtexMaxAnisoTaps]; taps <= 1 disables the anisotropic path and reports
// max_aniso_log2 == 0, which reproduces the old isotropic trilinear sample.
struct VtexAnisoBudget {
    u32 taps = 1;
    f32 max_aniso_log2 = 0.0f;
    bool enabled = false;
};
[[nodiscard]] VtexAnisoBudget vtex_aniso_budget(u32 requested_taps);

// Device-side sparse virtual texture: physical BC7 atlas, Rgba8 page table,
// feedback compute pass, two-frame readback ring, and a per-frame staging ring
// for page uploads. The CPU residency model lives in asset::VtexResidency and
// is shared with the headless tests.
class VirtualTexture {
public:
    VirtualTexture();
    ~VirtualTexture();

    VirtualTexture(const VirtualTexture&) = delete;
    VirtualTexture& operator=(const VirtualTexture&) = delete;

    // `shared_layout` lets several surfaces share one descriptor-set layout so
    // pipelines built for one surface can bind another. The layout must come
    // from create_vtex_descriptor_set_layout(); null creates a private one.
    [[nodiscard]] bool create(rhi::Device& device, const asset::VirtualTextureAsset& asset,
                              const VtexRuntimeOptions& options, const std::filesystem::path& shader_dir,
                              std::string* error = nullptr,
                              const rhi::DescriptorSetLayout* shared_layout = nullptr);
    void destroy();

    [[nodiscard]] bool valid() const { return device_ != nullptr; }
    [[nodiscard]] const asset::VirtualTextureAsset& asset() const { return asset_; }
    [[nodiscard]] const asset::VtexStats& stats() const { return residency_.stats(); }
    [[nodiscard]] u32 atlas_width() const { return atlas_width_; }
    [[nodiscard]] u32 atlas_height() const { return atlas_height_; }
    [[nodiscard]] u32 atlas_pages_x() const { return residency_.atlas_pages_x(); }
    [[nodiscard]] u32 atlas_pages_y() const { return residency_.atlas_pages_y(); }

    [[nodiscard]] const rhi::Texture* page_table_texture() const { return page_table_.get(); }
    [[nodiscard]] const rhi::Texture* physical_texture() const { return atlas_.get(); }
    [[nodiscard]] const rhi::Buffer* params_buffer() const { return params_.get(); }
    [[nodiscard]] const rhi::Sampler* sampler() const { return sampler_.get(); }

    // Set 4 for a virtual-textured PBR draw: params UBO, page table, atlas.
    // The sample adds this layout to a copy of the PBR shader library whose
    // fragment modules are compiled with VIRTUAL_TEXTURE=1. The deferred
    // GBuffer permutation binds the same set at set 2.
    [[nodiscard]] const rhi::DescriptorSetLayout* descriptor_set_layout() const { return vtex_layout_; }
    [[nodiscard]] const rhi::DescriptorSet* descriptor_set() const { return vtex_set_.get(); }

    // Reads the feedback buffer copied two frames ago, deduplicates requests,
    // and plans this frame's page uploads. Call after Device::begin_frame().
    // depth/view_params are optional; when supplied they are bound to this
    // frame's feedback descriptor set so the compute pass can alternate the
    // two-frame ring without rebuilding the graph.
    void begin_frame(u64 frame, const rhi::Texture* depth = nullptr,
                     const rhi::Buffer* view_params = nullptr);

    // Writes staged pages and page-table rows into the frame command buffer.
    // Call before the graph executes; the atlas and table are left in
    // ShaderRead for the opaque pass.
    void record_uploads(rhi::CommandList& commands, u64 frame);

    // Adds the feedback compute pass. `depth` must be the opaque depth target.
    // The per-frame ViewParams buffer is bound by begin_frame(). Returns the
    // pass name or nullptr when feedback cannot run (unsupported format).
    [[nodiscard]] const char* add_feedback_pass(FrameGraph& graph, TextureHandle depth,
                                                const VtexFeedbackPlane& plane, u32 screen_width,
                                                u32 screen_height);

    // Fullscreen page-residency heat map (mip 0) plus the sampled virtual
    // texture. Used by --vtex-debug.
    [[nodiscard]] bool add_debug_pass(FrameGraph& graph, TextureHandle color);

    // Writes a one-line residency summary when stats change or every 60 frames.
    void log_stats(u64 frame, bool force);

private:
    struct GpuParams {
        Vec4 atlas_params;          // atlas width, atlas height, atlas pages x, page size
        Vec4 table_params;          // max pages x, mip count, tail mip, table rows
        Vec4 fallback;              // linear rgba
        Vec4 stats;                 // resident pages, resident MB, hit rate, budget MB
        Vec4 feedback_plane_origin; // xyz origin, w tile pixels
        Vec4 feedback_plane_u;      // xyz axis per one UV unit
        Vec4 feedback_plane_v;
        Vec4 feedback_plane_normal;
        Vec4 feedback_target;       // xy feedback pixels, zw screen pixels
        Vec4 feedback_plane_bounds; // uv min xy, uv max zw
        Vec4 aniso_params;          // max taps, max aniso log2, enabled, unused
        Vec4 debug_params;          // view id, heat rows, heat mips, unused
        Vec4 mip_info[32];          // width, height, pages x, pages y
        Vec4 mip_meta[32];          // table row offset, first physical page, virtual offset, page count
    };

    [[nodiscard]] bool create_feedback_pipelines(std::string* error);
    [[nodiscard]] bool recreate_feedback(u32 screen_width, u32 screen_height, std::string* error);
    void update_params();
    void upload_page_table(std::vector<u8>& bytes) const;
    void bind_feedback_set(u32 slot, const rhi::Texture& depth, const rhi::Buffer& view_params);

    rhi::Device* device_ = nullptr;
    asset::VirtualTextureAsset asset_;
    VtexRuntimeOptions options_{};
    asset::VtexResidency residency_{};
    std::filesystem::path shader_dir_;

    std::unique_ptr<rhi::Texture> atlas_;
    std::unique_ptr<rhi::Texture> page_table_;
    std::unique_ptr<rhi::Buffer> params_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Sampler> page_table_sampler_;
    std::unique_ptr<rhi::DescriptorSetLayout> vtex_layout_owned_;
    const rhi::DescriptorSetLayout* vtex_layout_ = nullptr;
    std::unique_ptr<rhi::DescriptorSet> vtex_set_;
    std::vector<std::unique_ptr<rhi::Buffer>> upload_staging_;
    std::vector<std::unique_ptr<rhi::Buffer>> page_table_staging_;
    std::vector<asset::VtexUpload> uploads_;
    std::vector<asset::VtexUpload> pending_uploads_;
    u32 atlas_width_ = 0;
    u32 atlas_height_ = 0;
    u32 page_table_width_ = 0;
    u32 page_table_height_ = 0;
    u32 page_table_bytes_ = 0;
    u32 upload_capacity_ = 0;
    bool page_table_dirty_ = true;

    // Feedback: one texture/buffer per frame in a two-frame ring. Frame N
    // reads the requests recorded on frame N-2.
    std::unique_ptr<rhi::Pipeline> feedback_pipeline_;
    std::unique_ptr<rhi::DescriptorSetLayout> feedback_layout_;
    std::unique_ptr<rhi::Sampler> feedback_sampler_;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> feedback_set_;
    std::vector<std::unique_ptr<rhi::Texture>> feedback_texture_;
    std::vector<std::unique_ptr<rhi::Buffer>> feedback_staging_;
    u32 feedback_width_ = 0;
    u32 feedback_height_ = 0;
    u32 feedback_bytes_ = 0;
    // Feedback/upload staging ring depth, set from Device::frames_in_flight() by create(). Frame N
    // reads the requests recorded by frame N-ring_frames_, whose slot fence begin_frame() waited.
    u32 ring_frames_ = 2;
    u32 feedback_screen_width_ = 0;
    u32 feedback_screen_height_ = 0;
    VtexFeedbackPlane feedback_plane_{};
    bool feedback_created_ = false;

    // Debug pass.
    std::unique_ptr<rhi::Pipeline> debug_pipeline_;
    std::unique_ptr<rhi::DescriptorSet> debug_set_;

    u64 current_frame_ = 0;
    u64 last_log_frame_ = 0;
    u32 last_resident_pages_ = 0;
    bool have_frame_ = false;
};

// Descriptor-set layout shared by every virtual-textured surface. Pipelines
// built with this layout are compatible across surfaces, so a deferred
// permutation can bind surface A's set to a pipeline built for surface B.
[[nodiscard]] std::unique_ptr<rhi::DescriptorSetLayout>
create_vtex_descriptor_set_layout(rhi::Device& device);

// True when the device can sample the product's page codec. The loader uses
// this to pick the ASTC product when it is available and fall back to the BC7
// sibling otherwise; create() enforces the same check.
[[nodiscard]] bool vtex_format_supported(const rhi::Device& device,
                                         const asset::VirtualTextureAsset& asset);

} // namespace whale::renderer
