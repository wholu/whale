#include "whale/renderer/GBuffer.h"

#include "whale/core/Log.h"

namespace whale::renderer {

GBufferTextureDescs gbuffer_texture_descs(u32 width, u32 height) {
    // TransferSrc keeps the GBuffer readable by diagnostic/readback paths (the courtyard SSR
    // production readback dumps depth/normal/material/velocity). It does not change the graph's
    // sampling or attachment use.
    constexpr rhi::TextureUsage color_usage = rhi::TextureUsage::ColorAttachment |
                                              rhi::TextureUsage::Sampled |
                                              rhi::TextureUsage::TransferSrc;
    GBufferTextureDescs descs;
    descs.albedo.width = width;
    descs.albedo.height = height;
    descs.albedo.format = GBufferFormats::kAlbedo;
    descs.albedo.usage = color_usage;
    descs.albedo.name = "gbuffer_albedo";

    descs.normal.width = width;
    descs.normal.height = height;
    descs.normal.format = GBufferFormats::kNormal;
    descs.normal.usage = color_usage;
    descs.normal.name = "gbuffer_normal";

    descs.material.width = width;
    descs.material.height = height;
    descs.material.format = GBufferFormats::kMaterial;
    descs.material.usage = color_usage;
    descs.material.name = "gbuffer_material";

    descs.velocity.width = width;
    descs.velocity.height = height;
    descs.velocity.format = GBufferFormats::kVelocity;
    descs.velocity.usage = color_usage;
    descs.velocity.name = "gbuffer_velocity";

    descs.depth.width = width;
    descs.depth.height = height;
    descs.depth.format = GBufferFormats::kDepth;
    descs.depth.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled |
                        rhi::TextureUsage::TransferSrc;
    descs.depth.name = "gbuffer_depth";
    return descs;
}

Vec3 gbuffer_world_normal(const Mat4& normal_matrix, const Vec3& local_normal) {
    return normalize(normal_matrix.transform_direction(local_normal));
}

Vec2 gbuffer_velocity(const Mat4& view_projection, const Mat4& prev_view_projection,
                      const Mat4& model, const Mat4& prev_model, const Vec3& local_position) {
    const Vec4 current_clip = view_projection * (model * Vec4(local_position, 1.0f));
    const Vec4 previous_clip = prev_view_projection * (prev_model * Vec4(local_position, 1.0f));
    if (current_clip.w <= 1.0e-5f || previous_clip.w <= 1.0e-5f) {
        return {0.0f, 0.0f};
    }
    const Vec2 current_ndc = {current_clip.x / current_clip.w, current_clip.y / current_clip.w};
    const Vec2 previous_ndc = {previous_clip.x / previous_clip.w,
                               previous_clip.y / previous_clip.w};
    const Vec2 delta = current_ndc - previous_ndc;
    return {delta.x * 0.5f, delta.y * -0.5f};
}

GBufferAttributes gbuffer_surface(const MaterialUniforms& uniforms, const Vec3& local_normal,
                                  const Vec4& orm, const Vec4& base_texture) {
    GBufferAttributes result;
    result.albedo = {uniforms.base_color.x * base_texture.x,
                     uniforms.base_color.y * base_texture.y,
                     uniforms.base_color.z * base_texture.z};
    result.opacity = uniforms.base_color.w * base_texture.w;
    result.world_normal = gbuffer_world_normal(uniforms.normal_matrix, local_normal);
    result.roughness = clamp(uniforms.params.y * orm.y, 0.0f, 1.0f);
    result.metallic = clamp(uniforms.params.x * orm.z, 0.0f, 1.0f);
    if ((uniforms.flags & MaterialFlagOcclusion) != 0) {
        result.ao = clamp(1.0f + uniforms.params.w * (orm.x - 1.0f), 0.0f, 1.0f);
    }
    if ((uniforms.flags & MaterialFlagNoShadow) != 0) {
        result.flags |= static_cast<u32>(GBufferMaterialFlag::NoShadow);
    }
    return result;
}

f32 gbuffer_emissive_luminance(const MaterialUniforms& uniforms, const Vec4& emissive_texture) {
    // Mirrors gbuffer.frag: the factor and the map multiply, then the Rec.709 luminance is what the
    // normal target's alpha channel carries. A non-emitter returns 0 so the packed value is 0 and
    // the deferred pass adds nothing.
    if ((uniforms.flags & MaterialFlagEmissive) == 0) {
        return 0.0f;
    }
    const Vec3 emitted{uniforms.emissive.x * emissive_texture.x,
                       uniforms.emissive.y * emissive_texture.y,
                       uniforms.emissive.z * emissive_texture.z};
    const f32 luminance = 0.2126f * emitted.x + 0.7152f * emitted.y + 0.0722f * emitted.z;
    return luminance > 0.0f ? luminance : 0.0f;
}

bool gbuffer_formats_supported(const rhi::Device& device) {
    const std::array<rhi::TextureFormat, GBufferFormats::kColorTargetCount> formats =
        GBufferFormats::color_formats();
    for (const rhi::TextureFormat format : formats) {
        if (!device.texture_format_supported(format)) {
            WHALE_LOG_WARN("gbuffer", "format '{}' is not sampleable on this device",
                         rhi::texture_format_name(format));
            return false;
        }
    }
    if (!device.texture_format_supported(GBufferFormats::kDepth)) {
        WHALE_LOG_WARN("gbuffer", "depth format '{}' is not sampleable on this device",
                     rhi::texture_format_name(GBufferFormats::kDepth));
        return false;
    }
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        WHALE_LOG_WARN("gbuffer", "deferred lighting needs compute and storage images");
        return false;
    }
    return true;
}

GBufferTargets add_gbuffer_targets(FrameGraph& graph, u32 width, u32 height) {
    GBufferTargets targets;
    const GBufferTextureDescs descs = gbuffer_texture_descs(width, height);
    targets.albedo = graph.create_texture(descs.albedo);
    targets.normal = graph.create_texture(descs.normal);
    targets.material = graph.create_texture(descs.material);
    targets.velocity = graph.create_texture(descs.velocity);
    targets.depth = graph.create_texture(descs.depth);
    targets.width = width;
    targets.height = height;
    if (!targets.valid()) {
        WHALE_LOG_ERROR("gbuffer", "failed to create one or more GBuffer targets");
        return {};
    }
    return targets;
}

} // namespace whale::renderer
