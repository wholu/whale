#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/CloudShadow.h"
#include "whale/renderer/CloudShadowFilter.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// Per-frame inputs for the cloud-shadow filter chain.
struct CloudShadowFilterParams {
 // Current frame's trace frame, used for the temporal reprojection.
    const CloudShadowFrame* frame = nullptr;
 // Previous frame's frame, valid when `has_history`.
    const CloudShadowFrame* previous_frame = nullptr;
 // the reference's `TemporalFiltering.NewFrameWeight`: 1.0 keeps the current trace.
    f32 new_frame_weight = 1.0f;
    bool has_history = false;
 // v2 new-data gate. Whale traces the shadow map at full resolution, so every texel has new
 // data and the default true keeps the GPU gate structurally true. A caller that traces at a
 // lower resolution can set this false to make texels without a new trace sample take pure
 // reprojected history. Ignored unless CloudShadowFilterSettings::temporal_validity_enabled is
 // set before create().
    bool has_new_data = true;
};

// Optional spatial/temporal filter of the volumetric cloud shadow map.
//
// Mirrors chain (VolumetricCloudRendering.cpp:1976-2088):
// * the trace writes the map,
// * the temporal pass reprojects the previous frame's map and blends it
// (VolumetricCloud.usf:2165-2220),
// * each spatial iteration gathers a 2x2 quad at half the input resolution
// (VolumetricCloud.usf:2067-2086).
//
// the reference's defaults are 1 spatial iteration and a temporal new-frame weight of 1.0, which makes the
// temporal blend an identity; the pass is opt-in with the cloud-shadow lane and `output()` falls
// back to the raw trace map when both stages are disabled.
class CloudShadowFilterPass {
public:
    static constexpr u32 kFramesInFlight = 3;
 // the reference clamps `r.VolumetricCloud.ShadowMap.SpatialFiltering` to [0, 4]
 // (VolumetricCloudRendering.cpp:1982).
    static constexpr u32 kMaxSpatialIterations = 4;

    CloudShadowFilterPass();
    ~CloudShadowFilterPass();

    CloudShadowFilterPass(const CloudShadowFilterPass&) = delete;
    CloudShadowFilterPass& operator=(const CloudShadowFilterPass&) = delete;
    CloudShadowFilterPass(CloudShadowFilterPass&&) = delete;
    CloudShadowFilterPass& operator=(CloudShadowFilterPass&&) = delete;

 // `settings` selects the iterations and the temporal weight; `resolution` is the trace
 // resolution the pass filters.
    [[nodiscard]] bool create(rhi::Device& device,
                              const std::filesystem::path& shader_directory, u32 resolution,
                              const CloudShadowFilterSettings& settings,
                              std::string* error = nullptr);

 // Reallocates the halving targets and the history when the trace resolution changes. Safe to
 // call every graph rebuild; returns true immediately when the resolution is unchanged.
    [[nodiscard]] bool resize(rhi::Device& device, u32 resolution,
                              std::string* error = nullptr);

    [[nodiscard]] bool valid() const { return spatial_pipeline_ != nullptr; }
 // True when at least one filter stage runs.
    [[nodiscard]] bool active() const;
    [[nodiscard]] bool temporal_active() const;
    [[nodiscard]] u32 trace_resolution() const { return resolution_; }
 // Edge of the map the receiver binds.
    [[nodiscard]] u32 output_resolution() const;
    [[nodiscard]] const CloudShadowFilterSettings& settings() const { return settings_; }

 // The map the receiver must bind. Stable across frames so a graph import can name it: the
 // last spatial target, or the raw trace map when no stage runs.
    [[nodiscard]] rhi::Texture* output();

 // Sets the trace map and refreshes the descriptor bindings; call before the first record.
    void set_source(rhi::Device& device, rhi::Texture* trace_map);

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // Writes the per-frame uniform blocks and refreshes the frame-slot bindings. `frame` is the
 // caller's frame slot modulo kFramesInFlight.
    void update(u32 frame, const CloudShadowFilterParams& params);

    void record(rhi::CommandList& commands, u32 frame);

private:
    [[nodiscard]] bool create_stage_resources(rhi::Device& device, u32 resolution,
                                              std::string* error);
    void release_stage_resources();

    u32 resolution_ = 0;
    u32 frames_in_flight_ = 0;
    CloudShadowFilterSettings settings_{};

    rhi::Texture* source_ = nullptr;
 // True once the trace map has been bound into the temporal/spatial-input descriptors; keeps
 // set_source() from rewriting descriptors on every call.
    bool bound_ = false;

    std::unique_ptr<rhi::Sampler> map_sampler_;
    std::unique_ptr<rhi::DescriptorSetLayout> spatial_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> temporal_layout_;
    std::unique_ptr<rhi::Pipeline> spatial_pipeline_;
    std::unique_ptr<rhi::Pipeline> temporal_pipeline_;

 // One halving target per spatial iteration; iteration i writes index i and reads index i-1
 // (or the trace map for i = 0).
    std::array<std::unique_ptr<rhi::Texture>, kMaxSpatialIterations> spatial_targets_{};
    std::array<u32, kMaxSpatialIterations> spatial_resolutions_{};
 // Iteration 0 reads a per-slot source when the temporal stage runs, so it owns one descriptor
 // set per frame slot; later iterations read the shared previous target and keep a single set.
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> spatial_input_sets_{};
    std::array<std::unique_ptr<rhi::DescriptorSet>, kMaxSpatialIterations> spatial_sets_{};
    std::array<std::unique_ptr<rhi::Buffer>, kMaxSpatialIterations> spatial_uniforms_{};

 // Per frame slot: the previous frame's map and a dedicated output. The output is copied into
 // the history after the dispatch, so no descriptor ever needs a mid-frame rebind.
    struct TemporalSlot {
        std::unique_ptr<rhi::Buffer> uniforms;
        std::unique_ptr<rhi::DescriptorSet> set;
        std::unique_ptr<rhi::Texture> output;
        std::unique_ptr<rhi::Texture> history;
        bool has_content = false;
    };
    std::array<TemporalSlot, kFramesInFlight> temporal_{};
};

} // namespace whale::renderer
