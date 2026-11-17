#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/RenderScale.h"
#include "whale/rhi/Device.h"

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::renderer {

class Profiler;

using TextureHandle = u32;

// Minimal render dependency graph.
//
// Passes declare one read and one write resource; the graph culls passes that do not contribute
// to an imported (presented) resource, orders the rest, and inserts layout transitions.
// Liveness is a fixed point, so a consumer may be declared before the producer of a transient;
// the producer still becomes live and is ordered first. Persistent (imported) resources keep
// declaration-order versioning because an earlier read samples the previous frame. Transients
// are allocated once per graph and reused across frames. Aliasing is intentionally absent in v1.
class FrameGraph {
public:
    static constexpr TextureHandle kInvalid = 0;
    static constexpr TextureHandle kBackbuffer = 1;

    explicit FrameGraph(rhi::Device& device);
    ~FrameGraph();

    FrameGraph(const FrameGraph&) = delete;
    FrameGraph& operator=(const FrameGraph&) = delete;

    struct RasterTargets {
        TextureHandle color = kInvalid;
        // Optional MRT attachments (offscreen only; the backbuffer is single-target): up to four
        // color attachments in order. The deferred GBuffer uses albedo/normal/material/velocity.
        // Slots must be contiguous: color1 before color2 before color3. A gap is rejected by
        // validate_raster_targets() instead of reaching begin_rendering_mrt() with a null view.
        TextureHandle color1 = kInvalid;
        TextureHandle color2 = kInvalid;
        TextureHandle color3 = kInvalid;
        TextureHandle depth = kInvalid;
        bool load_color = false;
        bool load_depth = false;
        rhi::ClearColor clear{};
        f32 clear_depth = 1.0f;
    };

    // Structural attachment contract shared by add_raster_pass() and add_indirect_pass().
    // Returns false and fills `error` (when non-null) for a non-contiguous color chain, an MRT
    // request on the single-target backbuffer, or a texture bound twice (including as depth).
    // Resource-handle validity is checked separately by the graph, which owns the table.
    [[nodiscard]] static bool validate_raster_targets(const RasterTargets& targets,
                                                      std::string* error = nullptr);

    // Resolution separation. Scene passes render at `render_extent(output, render_scale)` while
    // the presented/UI stage keeps the device extent. Default 1.0 keeps every existing graph
    // byte-identical. The graph only exposes the extents; the caller creates its scene targets
    // with them so a single graph can hold both the low-resolution scene and the full-resolution
    // interface.
    void set_render_scale(f32 scale);
    [[nodiscard]] f32 render_scale() const { return render_scale_; }
    [[nodiscard]] Extent2D scene_extent() const;
    [[nodiscard]] u32 scene_width() const { return scene_extent().width; }
    [[nodiscard]] u32 scene_height() const { return scene_extent().height; }

    [[nodiscard]] TextureHandle import_backbuffer();
    // Registers an externally owned texture (e.g. a persistent shadow array). The graph does not
    // own it and does not consider it a final output: passes writing it are kept only when a live
    // pass declares it through add_read().
    [[nodiscard]] TextureHandle import_texture(rhi::Texture& texture);
    [[nodiscard]] TextureHandle create_texture(const rhi::TextureDesc& desc);

    // Resolves an owned (transient) or imported texture for pass setup code.
    [[nodiscard]] rhi::Texture* texture(TextureHandle handle);
    [[nodiscard]] const rhi::Texture* texture(TextureHandle handle) const;

    void add_clear_pass(std::string_view name, TextureHandle target, const rhi::ClearColor& color);
    void add_copy_pass(std::string_view name, TextureHandle source, TextureHandle destination);
    // Depth-only raster pass into one layer of a sampled depth array. `load_existing=false`
    // clears that layer to `clear_depth` (1.0 by convention); later cascades load. The graph
    // treats the whole array as one resource, so consecutive cascade passes are ordered by
    // write-after-write dependencies and must be declared in cascade order.
    void add_depth_pass(std::string_view name, TextureHandle target, u32 layer, bool load_existing,
                        f32 clear_depth, std::function<void(rhi::CommandList&)> execute);
    // Depth-array pass for a dynamically sized set of layers (paged shadow atlas). The graph
    // transitions the whole array to DepthAttachment and calls execute() once; the callback owns
    // the per-layer begin_depth_rendering()/end_rendering() pairs because the layer list changes
    // every frame without rebuilding the graph.
    void add_depth_array_pass(std::string_view name, TextureHandle target,
                              std::function<void(rhi::CommandList&)> execute);
    void add_raster_pass(std::string_view name, TextureHandle target, bool load_existing,
                         const rhi::ClearColor& clear, std::function<void(rhi::CommandList&)> execute);
    // Multi-attachment raster pass. color may be the backbuffer or a transient; depth may be
    // kInvalid. All reads declared through the graph are transitioned to ShaderRead before the
    // pass executes.
    void add_raster_pass(std::string_view name, const RasterTargets& targets,
                         std::function<void(rhi::CommandList&)> execute);
    // Raster pass whose execute() records indirect draws. Identical semantics to
    // add_raster_pass(); the type is kept distinct so DOT output labels the pass.
    void add_indirect_pass(std::string_view name, const RasterTargets& targets,
                           std::function<void(rhi::CommandList&)> execute);
    // Compute pass. `reads` are transitioned to ShaderRead and `writes` to General before
    // execute(). Storage-image writes participate in the same versioning/WAR/WAW logic as
    // raster color targets; storage buffers are external and need an explicit
    // CommandList::buffer_barrier()/compute_to_graphics_barrier() in the callback.
    void add_compute_pass(std::string_view name, std::span<const TextureHandle> reads,
                          std::span<const TextureHandle> writes,
                          std::function<void(rhi::CommandList&)> execute);
    // Orders `pass_name` after `depends_on` when the passes share no texture (for example a
    // compute pass that fills an indirect buffer consumed by an indirect raster pass).
    void add_pass_dependency(std::string_view pass_name, std::string_view depends_on);
    // Declares additional sampled reads for a raster pass (e.g. a post-process source texture).
    void add_read(std::string_view pass_name, TextureHandle read);
    // Keeps the writer of a persistent resource alive even though nothing samples it this frame
    // (e.g. a temporal history copy that only feeds the next frame).
    void add_side_effect(TextureHandle resource);

    // Points the imported backbuffer handle at the frame's acquired image.
    void set_backbuffer(rhi::Texture& texture);

    // Culls dead passes and computes the execution order.
    void compile();

    // Optional GPU/CPU timing: execute() brackets the graph and every live pass.
    void set_profiler(Profiler* profiler) { profiler_ = profiler; }

    // Records the compiled passes and leaves the backbuffer in Present layout.
    void execute(rhi::CommandList& commands);

    // Writes a Graphviz DOT file with pass/resource nodes and dependency edges.
    void dump_dot(std::string_view path) const;

    [[nodiscard]] u32 pass_count() const { return static_cast<u32>(passes_.size()); }
    // Declaration-order pass names. A caller that has to describe the frame it just built (a phase plan, a
    // dependency report, an editor view) reads them here instead of keeping a parallel list that can drift.
    [[nodiscard]] std::vector<std::string> pass_names() const {
        std::vector<std::string> names;
        names.reserve(passes_.size());
        for (const Pass& pass : passes_) {
            names.push_back(pass.name);
        }
        return names;
    }
    [[nodiscard]] u32 live_pass_count() const { return static_cast<u32>(order_.size()); }
    // Compiled pass indices in execution order (valid after compile()). Used by tests and the
    // DOT dump; the indices are declaration order, not pass names.
    [[nodiscard]] std::span<const u32> execution_order() const {
        return {order_.data(), order_.size()};
    }

private:
    enum class PassType : u8 { Clear, Copy, Raster, Depth, DepthArray, Indirect, Compute };

    struct Resource {
        TextureHandle handle = kInvalid;
        bool imported = false;
        rhi::TextureDesc desc{};
        std::unique_ptr<rhi::Texture> owned;
        rhi::Texture* external = nullptr;
    };

    struct Pass {
        std::string name;
        PassType type = PassType::Clear;
        std::vector<TextureHandle> reads;
        std::vector<TextureHandle> writes;
        std::vector<std::string> depends_on;
        TextureHandle read = kInvalid; // copy source (v1)
        TextureHandle write = kInvalid;
        TextureHandle write1 = kInvalid;
        TextureHandle write2 = kInvalid;
        TextureHandle write3 = kInvalid;
        TextureHandle depth = kInvalid;
        u32 depth_layer = 0;
        bool load_existing = false;
        bool load_depth = false;
        rhi::ClearColor clear{};
        f32 clear_depth = 1.0f;
        std::function<void(rhi::CommandList&)> execute;
        bool live = false;
    };

    [[nodiscard]] bool is_valid(TextureHandle handle) const;
    [[nodiscard]] Resource& resource(TextureHandle handle);
    [[nodiscard]] const Resource& resource(TextureHandle handle) const;

    rhi::Device& device_;
    f32 render_scale_ = 1.0f;
    std::vector<Resource> resources_;
    std::vector<Pass> passes_;
    std::vector<u32> order_;
    std::vector<TextureHandle> side_effects_;
    rhi::Texture* backbuffer_ = nullptr;
    Profiler* profiler_ = nullptr;
};

} // namespace whale::renderer
