#include "whale/renderer/Shadow.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::renderer {

ShadowUniforms build_shadow_uniforms(std::span<const ShadowCascade> cascades,
                                     const ShadowSettings& settings,
                                     const Vec3& light_travel_direction) {
    ShadowUniforms uniforms;
    const usize count = std::min<usize>(cascades.size(), kMaxShadowCascades);
    for (usize index = 0; index < count; ++index) {
        uniforms.view_proj[index] = cascades[index].view_proj;
        uniforms.split[index] = {cascades[index].split_near, cascades[index].split_far,
                                 cascades[index].fade_start, cascades[index].texel_world_size};
    }
    uniforms.params = {static_cast<f32>(count), settings.normal_bias, settings.constant_bias,
                       static_cast<f32>(settings.resolution)};
    uniforms.light = {light_travel_direction.x, light_travel_direction.y,
                      light_travel_direction.z, settings.pcss ? 1.0f : 0.0f};
    uniforms.pcss = {settings.pcss_light_size, settings.pcss_max_penumbra,
                     settings.pcss_receiver_slope_bias, 0.0f};
    uniforms.pcss_samples = {static_cast<f32>(settings.pcss_blocker_samples),
                             static_cast<f32>(settings.pcss_filter_samples), 0.0f, 0.0f};
    return uniforms;
}

ShadowPipelineCache::ShadowPipelineCache() = default;
ShadowPipelineCache::~ShadowPipelineCache() = default;

bool ShadowPipelineCache::create(rhi::Device& device, const ShadowPipelineDesc& desc) {
    if (desc.vertex_spirv.empty() || desc.shadow_layout == nullptr || desc.material_layout == nullptr) {
        WHALE_LOG_ERROR("shadow", "shadow pipeline requires a vertex shader and two set layouts");
        return false;
    }
    device_ = &device;
    desc_ = desc;
    cache_.clear();
    return true;
}

rhi::Pipeline* ShadowPipelineCache::get(bool alpha_mask, bool two_sided, bool skinned,
                                        bool skin_cache, bool instanced) {
    const u32 key = (alpha_mask ? 1u : 0u) | (two_sided ? 2u : 0u) | (skinned ? 4u : 0u) |
                    (skin_cache ? 8u : 0u) | (instanced ? 16u : 0u);
    const auto existing = cache_.find(key);
    if (existing != cache_.end()) {
        return existing->second.get();
    }
    if (device_ == nullptr) {
        return nullptr;
    }
    if (alpha_mask && desc_.alpha_fragment_spirv.empty()) {
        WHALE_LOG_ERROR("shadow", "alpha-mask caster requested without a mask fragment shader");
        return nullptr;
    }
    if (skinned && desc_.skinned_vertex_spirv.empty()) {
        WHALE_LOG_ERROR("shadow", "skinned caster requested without a skinned vertex shader");
        return nullptr;
    }
    if (skin_cache && (desc_.skin_cache_vertex_spirv.empty() || desc_.skin_cache_layout == nullptr)) {
        WHALE_LOG_ERROR("shadow", "cache caster requested without a cache vertex shader or layout");
        return nullptr;
    }
    if (instanced && desc_.instanced_vertex_spirv.empty()) {
        WHALE_LOG_ERROR("shadow", "instanced caster requested without an instanced vertex shader");
        return nullptr;
    }

    const rhi::DescriptorSetLayout* layouts[] = {desc_.shadow_layout, desc_.material_layout,
                                                 desc_.skin_cache_layout};
    const std::span<const rhi::DescriptorSetLayout*> layout_span =
        skin_cache ? std::span<const rhi::DescriptorSetLayout*>(layouts, 3)
                   : std::span<const rhi::DescriptorSetLayout*>(layouts, 2);
    rhi::PipelineDesc pipeline_desc;
    if (instanced) {
        // The GPU-driven module carries the transform in instance attributes, so it never pairs with
        // the skin palette or the skin cache: those casters stay on the per-item path.
        pipeline_desc.vertex_spirv = desc_.instanced_vertex_spirv;
        pipeline_desc.attributes = desc_.attributes;
        pipeline_desc.instance_attributes = desc_.instance_attributes;
        pipeline_desc.instance_stride = desc_.instance_stride;
    } else if (skin_cache) {
        pipeline_desc.vertex_spirv = desc_.skin_cache_vertex_spirv;
        pipeline_desc.attributes = desc_.attributes;
    } else if (skinned) {
        pipeline_desc.vertex_spirv = desc_.skinned_vertex_spirv;
        pipeline_desc.attributes = desc_.skinned_attributes.empty() ? desc_.attributes
                                                                    : desc_.skinned_attributes;
    } else {
        pipeline_desc.vertex_spirv = desc_.vertex_spirv;
        pipeline_desc.attributes = desc_.attributes;
    }
    pipeline_desc.fragment_spirv = alpha_mask ? desc_.alpha_fragment_spirv : std::span<const u8>{};
    pipeline_desc.descriptor_layouts = layout_span;
    pipeline_desc.vertex_stride = desc_.vertex_stride;
    pipeline_desc.depth_test = true;
    pipeline_desc.depth_write = true;
    pipeline_desc.depth_attachment = true;
    pipeline_desc.depth_format = rhi::TextureFormat::Depth32Float;
    pipeline_desc.depth_compare = rhi::CompareOp::LessOrEqual;
    pipeline_desc.depth_only = true;
    pipeline_desc.color_attachment_count = 0;
    // Front-face culling (render back faces) is a per-renderer policy; the default renders front
    // faces of closed geometry to keep contact shadows tight.
    pipeline_desc.cull_back_faces = !two_sided && !desc_.cull_front_faces;
    pipeline_desc.cull_front_faces = !two_sided && desc_.cull_front_faces;
    // The forward pass renders with a negative viewport height and treats clockwise framebuffer
    // triangles as front faces. The depth pass uses a positive viewport, so the same world-space
    // winding (clockwise in NDC) is still clockwise in framebuffer space.
    pipeline_desc.front_face_clockwise = true;
    pipeline_desc.depth_bias_enable = true;
    pipeline_desc.depth_bias_constant = 0.0f;
    pipeline_desc.depth_bias_slope = desc_.slope_bias;
    pipeline_desc.push_constant_size = desc_.per_page_matrix ? sizeof(Mat4) : 0u;
    pipeline_desc.debug_name = desc_.per_page_matrix ? "shadow_depth_per_page" : "shadow_depth";

    auto pipeline = device_->create_pipeline(pipeline_desc);
    if (!pipeline) {
        WHALE_LOG_ERROR("shadow", "failed to create shadow pipeline (masked={}, two_sided={})", alpha_mask,
                      two_sided);
        return nullptr;
    }
    rhi::Pipeline* result = pipeline.get();
    cache_.emplace(key, std::move(pipeline));
    return result;
}

void ShadowPipelineCache::clear() {
    cache_.clear();
}

} // namespace whale::renderer
