#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Material.h"
#include "whale/rhi/Device.h"

#include <array>

namespace whale::renderer {

// R1 GBuffer contract. The raster pass writes four color attachments plus depth:
//
//   attachment 0  albedo    Rgba8Srgb   rgb = base color (linear, sRGB encoded), a = opacity
//   attachment 1  normal    Rgba16Float rgb = world-space normal, a = 1 for front faces
//   attachment 2  material  Rgba8Unorm  r = roughness, g = metallic, b = AO, a = flags / 255
//   attachment 3  velocity  Rg16Float   screen-space motion vector
//   depth         depth     Depth32Float
//
// `GBufferMaterialFlag` documents the 8-bit flags byte. Only bit 0 is consumed in R1.
enum class GBufferMaterialFlag : u32 {
    None = 0,
    NoShadow = 1u << 0,
    // Bits 1..7 carry the layered-material id (S1). Id 0 is the single-layer PBR path, so a frame
    // without layered materials writes exactly the R1 flags byte.
    LayeredIdShift = 1,
    LayeredIdMask = 0x7fu,
};

// CPU mirror of the gbuffer.frag flags packing. Tests assert that a zero id reproduces the R1
// byte and that ids round-trip.
[[nodiscard]] constexpr u32 pack_gbuffer_material_flags(bool no_shadow, u32 layered_id) {
    u32 packed = no_shadow ? static_cast<u32>(GBufferMaterialFlag::NoShadow) : 0u;
    constexpr u32 kMask = static_cast<u32>(GBufferMaterialFlag::LayeredIdMask);
    const u32 clamped = layered_id > kMask ? kMask : layered_id;
    packed |= clamped << static_cast<u32>(GBufferMaterialFlag::LayeredIdShift);
    return packed & 0xffu;
}

[[nodiscard]] constexpr u32 gbuffer_layered_material_id(u32 packed_flags) {
    return (packed_flags & 0xffu) >> static_cast<u32>(GBufferMaterialFlag::LayeredIdShift);
}

struct GBufferFormats {
    static constexpr u32 kColorTargetCount = 4;
    static constexpr rhi::TextureFormat kAlbedo = rhi::TextureFormat::Rgba8Srgb;
    static constexpr rhi::TextureFormat kNormal = rhi::TextureFormat::Rgba16Float;
    static constexpr rhi::TextureFormat kMaterial = rhi::TextureFormat::Rgba8Unorm;
    static constexpr rhi::TextureFormat kVelocity = rhi::TextureFormat::Rg16Float;
    static constexpr rhi::TextureFormat kDepth = rhi::TextureFormat::Depth32Float;

    // Emissive transport rides in the normal target's alpha channel, which no consumer reads. The
    // forward and deferred paths both shade `emissive` today; before this lane the deferred GBuffer
    // dropped it because there was no attachment left (docs/deferred.md section 4). The alpha
    // channel stores the *relative luminance* of the emissive term at a fixed scale, biased by one
    // unit so the facing sign survives: `+(1 + luminance/scale)` for a front face and the negation
    // for a back face. A non-emitter therefore encodes to exactly +1 / -1, which is the pre-D1
    // facing sign, so every consumer that only wants the facing keeps working unchanged.
    // Luminance alone is enough because the lighting pass only needs the magnitude of the emitted
    // term; a coloured emitter is recovered by scaling the surface albedo's hue, which is the same
    // approximation the layered path uses for slab emission.
    static constexpr f32 kEmissiveScale = 32.0f;

    // Attachment-order format list for rhi::PipelineDesc.
    [[nodiscard]] static constexpr std::array<rhi::TextureFormat, kColorTargetCount> color_formats() {
        return {kAlbedo, kNormal, kMaterial, kVelocity};
    }
};

// Texture descriptors (including usage flags) for every GBuffer target. Exposed for validation
// tests that must not require a device.
struct GBufferTextureDescs {
    rhi::TextureDesc albedo;
    rhi::TextureDesc normal;
    rhi::TextureDesc material;
    rhi::TextureDesc velocity;
    rhi::TextureDesc depth;
};

[[nodiscard]] GBufferTextureDescs gbuffer_texture_descs(u32 width, u32 height);

// Packs the emitted luminance and the facing into the normal target's alpha channel. The encoding
// is symmetric with gbuffer_decode_emissive(); both mirror the packing in shaders/glsl/gbuffer.frag
// and the decode in shaders/glsl/deferred_light.comp. A non-finite or negative luminance maps to 0
// so an authoring mistake cannot poison the alpha channel with NaN. The magnitude carries a one-unit
// bias, so a non-emitter packs to exactly +1 / -1 and the facing sign is never lost.
[[nodiscard]] constexpr f32 gbuffer_encode_emissive(f32 luminance, bool front_facing) {
    const f32 magnitude = luminance > 0.0f ? luminance : 0.0f;
    const f32 scaled = magnitude / GBufferFormats::kEmissiveScale;
    const f32 clamped = scaled > 1.0f ? 1.0f : scaled;
    const f32 packed = 1.0f + clamped;
    return front_facing ? packed : -packed;
}

// Recovers the emitted luminance from the packed alpha. The one-unit bias is removed first, so a
// non-emitter (|alpha| == 1) decodes to 0.
[[nodiscard]] constexpr f32 gbuffer_decode_emissive(f32 packed_alpha) {
    const f32 magnitude = packed_alpha < 0.0f ? -packed_alpha : packed_alpha;
    const f32 excess = magnitude - 1.0f;
    return excess > 0.0f ? excess * GBufferFormats::kEmissiveScale : 0.0f;
}

// The facing the alpha channel carries. A non-emitter still reports its facing, which is what the
// pre-D1 sign meant and what the software-raster parity tests read.
[[nodiscard]] constexpr bool gbuffer_decode_front_facing(f32 packed_alpha) {
    return packed_alpha >= 0.0f;
}

// Device-side support for the sampled half of the contract. Color-attachment support is checked
// by texture creation; this catches devices without sampled RGBA16F or a sampled D32.
[[nodiscard]] bool gbuffer_formats_supported(const rhi::Device& device);

// CPU reference for the attribute math in shaders/glsl/pbr.vert and gbuffer.frag. A Strata
// indirect draw uses those same vertex/fragment modules and the same material block as a mesh
// draw, so the GBuffer contents are defined by this contract rather than by the draw command.
// Tests pin the conventions here; the shaders remain authoritative.
struct GBufferAttributes {
    Vec3 albedo{};
    f32 opacity = 1.0f;
    Vec3 world_normal{};
    f32 roughness = 1.0f;
    f32 metallic = 0.0f;
    f32 ao = 1.0f;
    u32 flags = 0;
    // Emitted luminance carried in the normal target's alpha channel. 0 for a non-emitter, which
    // is bit-identical to the pre-D1 front-facing sign of +1 at the scale in
    // GBufferFormats::kEmissiveScale once decoded, so the deferred lighting pass adds nothing.
    f32 emissive_luminance = 0.0f;
};

// Inverse-transpose transform followed by renormalisation. A non-uniform model scale must use
// the material normal matrix, not the model matrix, or the normal tilts towards the stretched axis.
[[nodiscard]] Vec3 gbuffer_world_normal(const Mat4& normal_matrix, const Vec3& local_normal);

// Screen-space velocity in UV units, matching pbr.vert: 0.5 * (ndc - prev_ndc) * (1, -1). Pass the
// camera's unjittered view-projection as `view_projection`, exactly as pbr.vert does; the Y flip
// exists because the scene passes use a negative-height viewport. Returns zero when either
// clip-space W is non-positive.
[[nodiscard]] Vec2 gbuffer_velocity(const Mat4& view_projection,
                                    const Mat4& prev_view_projection, const Mat4& model,
                                    const Mat4& prev_model, const Vec3& local_position);

// Decodes gbuffer.frag's surface attributes from the material block and the sampled textures.
// `orm` is R = AO, G = roughness, B = metallic; `base_texture` is the sampled base colour. The
// model matrix is deliberately not part of albedo: placement is a vertex-stage transform only.
[[nodiscard]] GBufferAttributes gbuffer_surface(const MaterialUniforms& uniforms,
                                                const Vec3& local_normal, const Vec4& orm,
                                                const Vec4& base_texture);

// Emitted luminance for the single-layer deferred path: the material emissive factor times the
// sampled emissive map, reduced to luminance exactly like gbuffer.frag does. A material without
// MATERIAL_FLAG_EMISSIVE returns 0 so the deferred pass adds nothing and the frame is unchanged.
[[nodiscard]] f32 gbuffer_emissive_luminance(const MaterialUniforms& uniforms,
                                             const Vec4& emissive_texture);

struct GBufferTargets {
    TextureHandle albedo = FrameGraph::kInvalid;
    TextureHandle normal = FrameGraph::kInvalid;
    TextureHandle material = FrameGraph::kInvalid;
    TextureHandle velocity = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;
    u32 width = 0;
    u32 height = 0;

    [[nodiscard]] bool valid() const {
        return albedo != FrameGraph::kInvalid && normal != FrameGraph::kInvalid &&
               material != FrameGraph::kInvalid && velocity != FrameGraph::kInvalid &&
               depth != FrameGraph::kInvalid;
    }
};

// Allocates the four color targets and depth from the graph. Returns targets with kInvalid
// handles when any allocation fails.
[[nodiscard]] GBufferTargets add_gbuffer_targets(FrameGraph& graph, u32 width, u32 height);

} // namespace whale::renderer
