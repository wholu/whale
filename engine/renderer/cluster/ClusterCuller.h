#pragma once

// GPU side of R2 light culling: owns the light buffer, the cluster range/index buffers, the light
// grid uniform, and the cluster_light_assign compute pass.
//
// Integration surface for R1: after record() the deferred/forward lighting pass can read
//   uniform_buffer()  - ClusterGridUniforms (std140)
//   light_buffer()    - ClusterLight[max_lights]
//   range_buffer()    - ClusterRange[cluster_count]
//   index_buffer()    - u32[index_capacity]
// The buffers are device-local storage buffers. A lighting pass creates its own descriptor set
// layout from cluster_culler_bindings() (read-only variants of bindings 0-2 and 4 are enough) and
// binds the handles. R2 itself never references a GBuffer type, so it merges independently of R1.
//
// record() uploads through host-visible staging buffers and issues the barriers itself. It must be
// called inside a command list; call readback() only between frames or from a test, because it
// submits and waits on the immediate queue.
//
// The culler owns one staging slot. A renderer with two frames in flight should create one culler
// per slot (the buffers are per-frame state), or pair it with its own fence before reusing the
// staging buffers. readback() is a debug/test path, not a per-frame one.

#include "cluster/ClusterGrid.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <span>

namespace whale::renderer::cluster {

// Descriptor bindings of the compute pipeline, set 0. The lighting pass can reuse the numbers.
inline constexpr u32 kClusterBindingUniforms = 0;
inline constexpr u32 kClusterBindingLights = 1;
inline constexpr u32 kClusterBindingAabbs = 2;
inline constexpr u32 kClusterBindingRanges = 3;
inline constexpr u32 kClusterBindingIndices = 4;
inline constexpr u32 kClusterBindingStats = 5;
inline constexpr u32 kClusterBindingCount = 6;
inline constexpr u32 kClusterGroupSize = 64;

struct ClusterCullerDesc {
    ClusterGridDesc grid;
    // SPIR-V of shaders/glsl/cluster_light_assign.comp (cluster_light_assign.comp.spv).
    std::span<const u8> compute_spirv;
    u32 max_lights = kMaxLights;
    u32 max_lights_per_cluster = kMaxLightsPerCluster;
    // 0 selects grid.cluster_count() * max_lights_per_cluster.
    u32 index_capacity = 0;
};

class ClusterCuller {
public:
    ClusterCuller(rhi::Device& device, const ClusterCullerDesc& desc);
    ~ClusterCuller();

    ClusterCuller(const ClusterCuller&) = delete;
    ClusterCuller& operator=(const ClusterCuller&) = delete;
    ClusterCuller(ClusterCuller&&) = delete;
    ClusterCuller& operator=(ClusterCuller&&) = delete;

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] const ClusterGridDesc& grid() const { return desc_.grid; }
    [[nodiscard]] u32 max_lights() const { return desc_.max_lights; }
    [[nodiscard]] u32 max_lights_per_cluster() const { return desc_.max_lights_per_cluster; }
    [[nodiscard]] u32 index_capacity() const { return desc_.index_capacity; }
    [[nodiscard]] const ClusterGridUniforms& uniforms() const { return uniforms_; }

    // Uploads lights and boxes, zeroes the counters, dispatches one invocation per cluster, and
    // leaves a Compute -> Graphics barrier behind. `aabbs` must hold at least cluster_count()
    // entries; extra entries are ignored. Returns false on a size or state error (nothing recorded).
    [[nodiscard]] bool record(rhi::CommandList& commands, std::span<const ClusterLight> lights,
                              std::span<const ClusterAabb> aabbs);

    // Copies the range/index/stats buffers back and waits. Spans may be larger than needed.
    // Returns false when the device is invalid, a span is too small, or a copy fails.
    [[nodiscard]] bool readback(std::span<ClusterRange> ranges, std::span<u32> indices, ClusterStats& stats);

    // Buffers for the lighting pass. Valid for the lifetime of the culler.
    [[nodiscard]] const rhi::Buffer& uniform_buffer() const { return *uniform_buffer_; }
    [[nodiscard]] const rhi::Buffer& light_buffer() const { return *light_buffer_; }
    [[nodiscard]] const rhi::Buffer& aabb_buffer() const { return *aabb_buffer_; }
    [[nodiscard]] const rhi::Buffer& range_buffer() const { return *range_buffer_; }
    [[nodiscard]] const rhi::Buffer& index_buffer() const { return *index_buffer_; }
    [[nodiscard]] const rhi::Buffer& stats_buffer() const { return *stats_buffer_; }

    // The compute descriptor set layout, for a lighting pass that wants the same binding numbers.
    [[nodiscard]] const rhi::DescriptorSetLayout& descriptor_layout() const { return *layout_; }

    // The bindings declared by descriptor_layout(); the same array is used by the compute pass.
    [[nodiscard]] static std::span<const rhi::DescriptorBinding> cluster_culler_bindings();

    // Bound workgroup count of the next dispatch (ceil(cluster_count / kClusterGroupSize)).
    [[nodiscard]] u32 dispatch_group_count() const;

private:
    rhi::Device* device_ = nullptr;
    ClusterCullerDesc desc_{};
    SliceMapping mapping_{};
    ClusterGridUniforms uniforms_{};
    bool valid_ = false;

    std::unique_ptr<rhi::Buffer> uniform_buffer_;
    std::unique_ptr<rhi::Buffer> light_buffer_;
    std::unique_ptr<rhi::Buffer> aabb_buffer_;
    std::unique_ptr<rhi::Buffer> range_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    std::unique_ptr<rhi::Buffer> stats_buffer_;

    std::unique_ptr<rhi::Buffer> light_staging_;
    std::unique_ptr<rhi::Buffer> aabb_staging_;
    std::unique_ptr<rhi::Buffer> stats_zero_;
    std::unique_ptr<rhi::Buffer> range_readback_;
    std::unique_ptr<rhi::Buffer> index_readback_;
    std::unique_ptr<rhi::Buffer> stats_readback_;

    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> descriptors_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer::cluster
