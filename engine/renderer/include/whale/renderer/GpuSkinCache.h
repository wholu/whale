#pragma once

// GPU skin cache: one compute pass evaluates a skinned vertex stream into
// position/normal/tangent cache buffers. The palette is a storage-buffer array
// of bind-pose-relative skinning matrices, so the same mesh can be drawn with a
// different pose per instance without touching the input vertex buffer.
//
// Contract:
//   * input vertices are in bind pose and carry four joint indices/weights,
//   * palette[i] maps bind space to animated space for joint i,
//   * output is sum(weight_i * palette[joint_i] * bind_vertex) / sum(weight_i),
//   * normal and tangent directions are normalised after the blend and tangent.w
//     keeps the source handedness multiplied by sign(det(palette rotation)),
//   * a vertex whose weights sum to zero passes through unchanged (normalised),
//   * a joint index outside the uploaded palette behaves as identity.
//
// Palettes hold at most kGpuSkinMaxBones matrices. Indices past the uploaded
// count read identity, which keeps a partially filled palette safe.
//
// The facade owns a device-local input buffer and host-visible palette/output
// buffers. Host visibility is deliberate: the CPU fallback writes the same
// cache buffers, and tests/debug tools can read them without a staging copy.
// A shipping path that never falls back can move the outputs to device-local
// storage without changing the shader or descriptor layout.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

inline constexpr u32 kGpuSkinMaxBones = 256;
inline constexpr u32 kGpuSkinInfluences = 4;
inline constexpr u32 kGpuSkinWorkgroupSize = 64;

// Descriptor bindings of gpu_skin_cache.comp (set 0).
inline constexpr u32 kGpuSkinBindingVertices = 0;
inline constexpr u32 kGpuSkinBindingPalette = 1;
inline constexpr u32 kGpuSkinBindingPositions = 2;
inline constexpr u32 kGpuSkinBindingNormals = 3;
inline constexpr u32 kGpuSkinBindingTangents = 4;
inline constexpr u32 kGpuSkinBindingCount = 5;

// One bind-pose vertex in the std430 stream consumed by the compute shader:
// five 16-byte records, 80 bytes total. `tangent.w` is the glTF handedness sign.
struct GpuSkinVertex {
    Vec4 position{0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 normal{0.0f, 1.0f, 0.0f, 0.0f};
    Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    std::array<u32, kGpuSkinInfluences> joints{};
    Vec4 weights{1.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuSkinVertex) == 80, "GpuSkinVertex must match the std430 shader record");

struct GpuSkinPushConstants {
    u32 vertex_offset = 0;
    u32 vertex_count = 0;
    u32 bone_count = 0;
    u32 reserved = 0;
};
static_assert(sizeof(GpuSkinPushConstants) == 16, "skin push constants must stay one 16-byte block");

struct GpuSkinCacheDesc {
    std::span<const GpuSkinVertex> vertices;
    // SPIR-V of shaders/glsl/gpu_skin_cache.comp (gpu_skin_cache.comp.spv).
    std::span<const u8> compute_spirv;
    u32 instance_capacity = 1;
    // When the device has no compute queue, or pipeline creation fails, record()
    // evaluates the CPU reference and uploads it into the cache buffers.
    bool allow_cpu_fallback = true;
};

// CPU reference output. Length equals the input vertex count.
struct GpuSkinCpuOutput {
    std::vector<Vec4> positions;
    std::vector<Vec4> normals;
    std::vector<Vec4> tangents;
};

// Deterministic mirror of gpu_skin_cache.comp. Tested independently and used by
// the fallback path. `palette` may be any length up to kGpuSkinMaxBones.
[[nodiscard]] GpuSkinCpuOutput evaluate_skin_cpu(std::span<const GpuSkinVertex> vertices,
                                                 std::span<const Mat4> palette);

class GpuSkinCache {
public:
    GpuSkinCache();
    ~GpuSkinCache();

    GpuSkinCache(const GpuSkinCache&) = delete;
    GpuSkinCache& operator=(const GpuSkinCache&) = delete;
    GpuSkinCache(GpuSkinCache&&) = delete;
    GpuSkinCache& operator=(GpuSkinCache&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const GpuSkinCacheDesc& desc);
    void destroy();

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] bool uses_cpu_fallback() const { return cpu_fallback_; }
    [[nodiscard]] u32 vertex_count() const { return vertex_count_; }
    [[nodiscard]] u32 instance_capacity() const { return static_cast<u32>(instances_.size()); }

    // Uploads a palette into one instance slot and identity-pads the remainder of
    // the 256-entry storage array. More than kGpuSkinMaxBones matrices fail.
    [[nodiscard]] bool update_palette(u32 instance, std::span<const Mat4> palette);

    // Records the skin dispatch into an existing command list and leaves a
    // compute -> graphics barrier behind. A zero `vertex_count` skips nothing;
    // pass `count = 0` with `first_vertex = 0` to evaluate every vertex.
    [[nodiscard]] bool record(rhi::CommandList& commands, u32 instance, u32 first_vertex = 0,
                              u32 vertex_count = 0);

    [[nodiscard]] const rhi::Buffer& position_buffer(u32 instance) const;
    [[nodiscard]] const rhi::Buffer& normal_buffer(u32 instance) const;
    [[nodiscard]] const rhi::Buffer& tangent_buffer(u32 instance) const;
    [[nodiscard]] const rhi::Buffer& palette_buffer(u32 instance) const;

    // Graphics-side view of one instance slot. The layout exposes bindings 2-4
    // (positions/normals/tangents) to the vertex stage and the remaining bindings
    // to compute, so it fits the four guaranteed per-stage storage-buffer slots.
    // Bind descriptor_set(instance) at the set index that the SKIN_CACHE vertex
    // module was compiled with (4 in the forward PBR layout, 2 in shadow depth).
    [[nodiscard]] const rhi::DescriptorSetLayout& descriptor_layout() const;
    [[nodiscard]] const rhi::DescriptorSet& descriptor_set(u32 instance) const;

    // Submits a host-read barrier and waits, then reads the three cache arrays.
    // Debug/test path only; it submits an immediate command list.
    [[nodiscard]] bool read_cache(u32 instance, std::span<Vec4> positions, std::span<Vec4> normals,
                                  std::span<Vec4> tangents);

private:
    struct Instance {
        std::unique_ptr<rhi::Buffer> palette;
        std::unique_ptr<rhi::Buffer> positions;
        std::unique_ptr<rhi::Buffer> normals;
        std::unique_ptr<rhi::Buffer> tangents;
        std::unique_ptr<rhi::DescriptorSet> descriptors;
        std::vector<Mat4> cpu_palette;
        u32 bone_count = 0;
    };

    [[nodiscard]] bool record_cpu(rhi::CommandList& commands, Instance& instance, u32 first_vertex,
                                  u32 vertex_count);

    rhi::Device* device_ = nullptr;
    bool valid_ = false;
    bool cpu_fallback_ = false;
    u32 vertex_count_ = 0;

    std::vector<GpuSkinVertex> cpu_vertices_;
    std::vector<Instance> instances_;

    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer
