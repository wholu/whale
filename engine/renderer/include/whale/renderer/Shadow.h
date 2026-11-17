#pragma once

#include "whale/math/ShadowCascade.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <span>
#include <unordered_map>

namespace whale::renderer {

// std140 shadow block shared by shadow_depth.vert and pbr.frag. Keep the four mat4s first so the
// array is naturally aligned.
struct ShadowUniforms {
    alignas(16) Mat4 view_proj[kMaxShadowCascades]{};
    alignas(16) Vec4 split[kMaxShadowCascades]{}; // near, far, fade_start, texel_world_size
    alignas(16) Vec4 params{};                    // count, normal_bias, constant_bias, resolution
    alignas(16) Vec4 light{};                     // xyz travel direction, w = PCSS enabled
    alignas(16) Vec4 pcss{};                      // light size m, max penumbra texels, slope bias m
    alignas(16) Vec4 pcss_samples{};              // blocker samples, filter samples
};

static_assert(sizeof(ShadowUniforms) == 384, "ShadowUniforms must match the std140 UBO layout");
static_assert(offsetof(ShadowUniforms, split) == 256);
static_assert(offsetof(ShadowUniforms, params) == 320);
static_assert(offsetof(ShadowUniforms, light) == 336);
static_assert(offsetof(ShadowUniforms, pcss) == 352);
static_assert(offsetof(ShadowUniforms, pcss_samples) == 368);

[[nodiscard]] ShadowUniforms build_shadow_uniforms(
    std::span<const ShadowCascade> cascades, const ShadowSettings& settings,
    const Vec3& light_travel_direction = Vec3{0.0f, -1.0f, 0.0f});

// One shadow-casting range. The material owns the model matrix and the texture used by the
// alpha-mask depth permutation.
struct ShadowCaster {
    const Mesh* mesh = nullptr;
    u32 submesh = 0;
    const Material* material = nullptr;
    bool two_sided = false;
    bool alpha_mask = false;
    bool cast_shadow = true;
    bool receive_shadow = true;
};

struct ShadowPipelineDesc {
    std::span<const u8> vertex_spirv;
    // Optional skinned vertex module selected by ShadowPipelineCache::get(..., true).
    std::span<const u8> skinned_vertex_spirv;
    // Optional GPU-skin-cache vertex module selected by get(..., false, true). It
    // reads the cache buffers at gl_VertexIndex and needs `skin_cache_layout` as
    // the next set after shadow/material.
    std::span<const u8> skin_cache_vertex_spirv;
    std::span<const u8> alpha_fragment_spirv; // empty selects the no-fragment opaque variant
    std::span<const rhi::VertexAttribute> attributes;
    // Optional skinned attribute list (locations 0,2,4,5). Empty reuses attributes.
    std::span<const rhi::VertexAttribute> skinned_attributes;
    // Optional GPU-driven vertex module. It takes the model matrix from per-instance attributes
    // instead of the material block, which is what lets one indirect draw carry a different transform
    // per caster (firstInstance selects the model row). Requested through get(..., instanced=true).
    std::span<const u8> instanced_vertex_spirv;
    std::span<const rhi::VertexAttribute> instance_attributes;
    u32 instance_stride = 0;
    const rhi::DescriptorSetLayout* shadow_layout = nullptr;
    const rhi::DescriptorSetLayout* material_layout = nullptr;
    // Required when a cache pipeline is requested; the cache module was compiled
    // with this layout at set 2.
    const rhi::DescriptorSetLayout* skin_cache_layout = nullptr;
    u32 vertex_stride = 0;
    bool cull_front_faces = false;
    // Raster slope bias only; the constant part lives in the receiver (normal offset + constant).
    f32 slope_bias = 1.5f;
    // Paged shadow pages pass their per-page view-projection as a 64-byte push constant instead
    // of the per-cascade UBO (the page list is dynamic and cannot use a fixed descriptor slot).
    bool per_page_matrix = false;
};

// Caches the opaque/masked x single/two-sided depth pipelines. Keyed by variant only because all
// variants share the same depth format and layouts.
class ShadowPipelineCache {
public:
    ShadowPipelineCache();
    ~ShadowPipelineCache();

    ShadowPipelineCache(const ShadowPipelineCache&) = delete;
    ShadowPipelineCache& operator=(const ShadowPipelineCache&) = delete;
    ShadowPipelineCache(ShadowPipelineCache&&) = delete;
    ShadowPipelineCache& operator=(ShadowPipelineCache&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const ShadowPipelineDesc& desc);
    [[nodiscard]] rhi::Pipeline* get(bool alpha_mask, bool two_sided, bool skinned = false,
                                     bool skin_cache = false, bool instanced = false);
    void clear();
    [[nodiscard]] u32 pipeline_count() const { return static_cast<u32>(cache_.size()); }

private:
    rhi::Device* device_ = nullptr;
    ShadowPipelineDesc desc_{};
    std::unordered_map<u32, std::unique_ptr<rhi::Pipeline>> cache_;
};

} // namespace whale::renderer
