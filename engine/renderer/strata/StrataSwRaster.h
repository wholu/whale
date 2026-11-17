#pragma once

// CPU reference for the Strata software raster / visibility buffer.
//
// The CPU implementation is the contract for shaders/glsl/strata_sw_raster.comp:
//
// * clip space is right-handed, [0, 1] depth, column vectors (v' = M * v)
// * screen space is Y down; a front face has positive area after the viewport map
// * pixel centres are sampled at (x + 0.5, y + 0.5)
// * an edge sample is inside when all three edge functions are >= 0; a sample exactly on
// an edge belongs to the triangle only when that edge is a top or left edge
// * depth is NDC z, clamped to [0, 1] and quantised to 24 bits
// * the visibility key is u64: depth24 in the high word, (triangle index + 1) in the low
// word. Smaller keys win, so a depth tie resolves to the smaller triangle index and the
// result is independent of dispatch or workgroup order
// * an empty pixel stores depth 0xFFFFFFFF and triangle id 0
//
// A triangle smaller than one pixel can miss every pixel centre. The documented fallback
// samples the triangle centroid once and writes that pixel; `stats.subpixel` counts it. The
// shader performs the same fallback per workgroup, so the two implementations agree. The
// fallback is gated on geometric coverage, not on surviving fragments: a triangle whose only
// covered centre is alpha-cut owns no pixel and does not retry at the opaque centroid.

#include "whale/asset/StrataFormat.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer::strata {

struct StrataSwTriangle;
struct StrataSwMaterial;

inline constexpr u32 kStrataSwEmptyDepth = 0xFFFFFFFFu;
inline constexpr u32 kStrataSwDepthMax = 0x00FFFFFFu; // 24 significant depth bits
inline constexpr u32 kStrataSwGroupSize = 64;

// Skin palette capacity shared with the mesh path. A palette is a fixed 128-entry table of
// model-space bone matrices; entries at or past `bone_count` read identity, matching the padded
// set-1 palette in shaders/glsl/include/skinning.glsl. The visibility pass stores at most
// kStrataSwMaxSkinPalettes palettes per upload and refers to them by index from each triangle;
// it never copies a palette into a triangle record.
inline constexpr u32 kStrataSwMaxSkinBones = 128;
inline constexpr u32 kStrataSwMaxSkinPalettes = 64;
inline constexpr u32 kStrataSwNoSkinPalette = 0xFFFFFFFFu;

// Compact skin-table layout shared by the upload path and the GPU shaders. The 256-byte
// TriangleRecord is unchanged; a parallel u32 side table maps each submitted triangle to its
// record in the (positional-only) 432-byte skin table. kStrataSwNoSkinRecord marks a static
// triangle, which never reads the side table or the skin table. A value outside the table is
// treated as absent as well, so a corrupt index falls back to the triangle record's baked bind
// positions instead of reading out of bounds. This predicate is the CPU mirror of the shader's
// `raw < skin_buffer.skins.length()` guard.
inline constexpr u32 kStrataSwNoSkinRecord = 0xFFFFFFFFu;

[[nodiscard]] constexpr u32 strata_sw_resolve_skin_record(u32 raw, u32 record_count) {
    return raw < record_count ? raw : kStrataSwNoSkinRecord;
}

// Bindless-style material index table. A triangle names a material by a plain u32; the only
// authority on whether that index is live is the uploaded table's size at lookup time. An index at
// or past the table resolves to `kStrataSwNoMaterial`, the mirror of the skin-record resolver, so
// no path can read outside the bound material table. This replaces any fixed-capacity assumption
// with an explicit, per-call bounds check; the table itself may hold as many records as uploaded.
inline constexpr u32 kStrataSwNoMaterial = 0xFFFFFFFFu;

[[nodiscard]] constexpr u32 strata_sw_resolve_material_index(u32 raw, u32 table_size) {
    return raw < table_size ? raw : kStrataSwNoMaterial;
}

// Per-material blend mode, resolved from the material table (StrataSwMaterial::blend_mode).
// Opaque is the v1 default and remains byte-identical: default-constructed materials carry 0.
// Masked is the alpha-cutout path (fragments below alpha_cutoff are discarded before depth/id).
// Translucent fragments are sorted back-to-front and alpha-composited by the CPU oracle
// `strata_sw_composite_transparent_cpu()`. The GPU visibility pass has NO equivalent: see the
// honest limitation note on that function and in docs/known-gaps.md.
enum class StrataSwBlendMode : u32 {
    Opaque = 0,
    Masked = 1,
    Translucent = 2,
};

// Resolves a material's blend mode. Mode 0 keeps v1 semantics: a material with the alpha-mask flag
// is a cutout, everything else is opaque, so legacy callers that never set blend_mode are
// unchanged. Explicit Masked/Translucent values win; an unknown value falls back to the flag-derived
// mode instead of indexing anything out of range.
[[nodiscard]] StrataSwBlendMode strata_sw_material_blend_mode(const StrataSwMaterial& material);

// Opt-in OIT-only material bit. It lives in `reserved1` (shader `pad1`, offset 88), a scalar no
// shipping shader reads, so every existing material record stays byte-identical and blend_mode
// keeps its existing meaning. An additive layer uses weight 1 regardless of depth and adds no
// revealage; its light still scales by (1 - T) / Norm in the resolve.
inline constexpr u32 kStrataSwMaterialOitAdditive = 1u << 0;

// True when a material contributes a translucent layer to the opt-in OIT paths.
// Only `StrataSwBlendMode::Translucent` does: the source-over compositor already
// treats a masked or opaque material as the nearest-wins background, and the OIT
// permutations now do the same rather than blending an opaque surface into the
// accumulation. A material that never set `blend_mode` resolves to Opaque (or
// Masked with the alpha-mask flag), so it is the background, not a layer.
//
// (AVBOIT per-material opt-out /
// weighted blended mode) and this predicate in Whale
// style: the accumulation gathers only what the material says is translucent, and
// everything else is the background the resolve composites over. No the reference code was
// copied and no `resources/` file was read.
[[nodiscard]] inline bool strata_sw_material_is_oit_layer(const StrataSwMaterial& material) {
    return strata_sw_material_blend_mode(material) == StrataSwBlendMode::Translucent;
}

// Derives the compact side table from the submission order: the nth positional (Skinned or
// WorldPositionOffset) triangle becomes record n, and every static triangle stores
// kStrataSwNoSkinRecord. `record_count` receives the compact table size (the positional count).
// The table has one entry per submitted triangle; only positional triangles are looked up by the
// shaders, so a fully static scene may upload a single never-read sentinel entry instead.
[[nodiscard]] std::vector<u32> strata_sw_build_skin_index_table(std::span<const StrataSwTriangle> triangles,
                                                                u32* record_count = nullptr);

// Per-triangle flags.
inline constexpr u32 kStrataSwTriangleDoubleSided = 1u << 0;
// `prev_position` carries a previous-frame vertex position and is used for velocity. It is in the
// same space as `position`: world for a static triangle, bind space for a skinned one.
inline constexpr u32 kStrataSwTrianglePreviousPosition = 1u << 1;
// The triangle's positions are bind-space and are skinned through `skin_palette` before the
// view-projection. Without the bit the positions are already in world space.
inline constexpr u32 kStrataSwTriangleSkinned = 1u << 2;
// Add `wpo_offset + wpo_corner[corner]` after skinning (world space). The previous frame adds the
// matching prev fields when the triangle also sets kStrataSwTrianglePreviousPosition. A per-corner
// variation represents a linear WPO field and bends the normal/tangent through the triangle's
// deformation gradient; a constant offset is a translation with no attribute effect.
inline constexpr u32 kStrataSwTriangleWorldPositionOffset = 1u << 3;

// One item's bone palette. `bones` is zero-initialised; call identity() to obtain the padded
// all-identity table. Only the first `bone_count` entries are uploaded, and the GPU pads the rest
// with identity. `bone_count` is the number of live entries; a joint index at or past it reads
// identity. A palette with `bone_count == 0` is therefore an all-identity blend, so the weighted
// sum scales the vertex by the imported weight sum, matching the padded mesh palette.
struct StrataSwSkinPalette {
    std::array<Mat4, kStrataSwMaxSkinBones> bones{};
    u32 bone_count = 0;

    [[nodiscard]] static StrataSwSkinPalette identity();
};

// Material bits used by the visibility raster and the GBuffer resolve. The values deliberately
// match the renderer's MaterialFlag bits so a page source can carry authored flags without a
// second table. Alpha-mask coverage is owned by the visibility raster; see
// strata_sw_alpha_test() and docs/strata-visibility-shading.md.
inline constexpr u32 kStrataSwMaterialAlphaMask = 1u << 0;
inline constexpr u32 kStrataSwMaterialDoubleSided = 1u << 1;
inline constexpr u32 kStrataSwMaterialNormalMap = 1u << 2;
inline constexpr u32 kStrataSwMaterialOcclusion = 1u << 4;
inline constexpr u32 kStrataSwMaterialNoShadow = 1u << 5;

// Sentinel for a material that has no texture in a channel. The resolve then uses the
// material's constant factors for that channel (see docs/strata-visibility-shading.md).
inline constexpr u32 kStrataSwNoTexture = 0xFFFFFFFFu;

enum class StrataSwTextureFormat : u32 {
    Rgba8Unorm = 0,
    Rgba8Srgb = 1,
};

// CPU mirror of a 2D material texture. `rgba` is row-major RGBA8; row 0 is v = 0, matching
// Device::upload_texture() and the sampled image origin. Sampling is bilinear at mip 0 with
// clamp-to-edge wraps; the GPU resolve uses its linear/repeat sampler, and the fixtures keep UVs
// inside [0, 1] at magnification so both evaluate the same footprint.
struct StrataSwTexture {
    u32 width = 0;
    u32 height = 0;
    StrataSwTextureFormat format = StrataSwTextureFormat::Rgba8Unorm;
    std::vector<u8> rgba;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u && rgba.size() == static_cast<usize>(width) * height * 4u;
    }
};

// Bilinear RGBA8 fetch with repeat addressing. RGB of an Rgba8Srgb texture is decoded to linear
// before filtering, matching Vulkan's Texel Decode -> Texel Filtering order. Returns (1, 1, 1, 1)
// for an invalid texture.
[[nodiscard]] Vec4 strata_sw_sample_texture(const StrataSwTexture& texture, Vec2 uv);

// One triangle in world space. Positions are transformed by the supplied view-projection; the
// attribute arrays are interpolated in the resolve stage. Attributes default to a valid, flat
// surface so callers that only exercise visibility (the synthetic preview scene) still produce a
// defined GBuffer rather than garbage.
struct StrataSwTriangle {
    Vec3 position[3]{};
    Vec3 normal[3]{{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}};
    Vec2 uv[3]{};
 // xyz tangent, w handedness (+1/-1), matching MeshVertex::tangent.
    Vec4 tangent[3]{{1.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}};
 // Previous-frame vertex position per corner, in the same space as `position` (world, or bind
 // space when kStrataSwTriangleSkinned is set). Ignored unless the triangle sets
 // kStrataSwTrianglePreviousPosition and a previous view was supplied; the resolve then treats
 // the primitive as static.
    Vec3 prev_position[3]{};
 // Per-corner linear-blend influences, used only with kStrataSwTriangleSkinned. `joints` holds
 // four indices (rounded and clamped to 127, exactly like skinning.glsl); `weights` is the
 // matching blend. Weights are the imported values and are not renormalised here, matching the
 // mesh path. A joint outside the palette's `bone_count` reads identity.
    Vec4 skin_joints[3]{};
    Vec4 skin_weights[3]{{1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
 // World-space world-position offset, added after skinning. `wpo_prev_offset` is the previous
 // frame's offset and is read only when the triangle also flagged kStrataSwTrianglePreviousPosition.
 //
 // The constant part lives in `wpo_offset`; `wpo_corner` adds a per-corner variation so an
 // affine WPO field (the common bend/twist/ripple case) can be represented on one triangle.
 // The effective offset at corner k is `wpo_offset + wpo_corner[k]`; zero corner values keep
 // the historical constant-offset behaviour. The attribute stage derives the triangle's
 // deformation gradient from the three effective offsets, so a spatially varying WPO now bends
 // the normal and tangent instead of translating them rigidly.
    Vec3 wpo_offset{};
    Vec3 wpo_prev_offset{};
    Vec3 wpo_corner[3]{};
    Vec3 wpo_prev_corner[3]{};
 // Current and previous palette indices. kStrataSwNoSkinPalette disables skinning for that
 // frame; a previous index of kStrataSwNoSkinPalette reuses the current palette, which is the
 // equivalent used by pbr.vert (it skins both frames with the live palette).
    u32 skin_palette = kStrataSwNoSkinPalette;
    u32 prev_skin_palette = kStrataSwNoSkinPalette;
 // Cluster that owns the triangle. The preview resolve uses it for the cluster view.
    u32 cluster_id = 0;
 // RGB8 debug colour. The resolve pass divides by 255.
    u32 color = 0x00FFFFFFu;
    u32 flags = 0;
 // Index into the resolve material table. Out-of-range ids resolve to the documented default
 // material instead of reading outside the table.
    u32 material_id = 0;
};

// Material factors and texture references used by the visibility raster and GBuffer resolve. This
// is the CPU mirror of the GPU material record. `params` keeps the legacy constant layout:
// x metallic, y roughness, z reserved (not read by the GBuffer), w opacity (unused by the GBuffer).
// The texture slots are the channel's texture index: on the CPU an index into the texture span
// passed to strata_sw_rasterize_cpu()/strata_sw_resolve_gbuffer_cpu(); on the GPU a descriptor-array
// slot returned by StrataSwPass::set_textures(). kStrataSwNoTexture selects the constant fallback.
//
// Alpha masking is a raster contract, not a resolve one. When kStrataSwMaterialAlphaMask is set
// and `alpha_texture` names a valid texture, the raster samples that texture's alpha channel at
// the perspective-correct, UV-transformed fragment coordinate and discards fragments whose alpha
// is below `alpha_cutoff` (the same "< cutoff" branch as pbr.frag). A clear flag, a missing or
// out-of-range slot, or an invalid texture payload leaves the material fully opaque.
struct StrataSwMaterial {
    Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
 // x metallic, y roughness, z reserved (not read by the GBuffer), w opacity.
    Vec4 params{0.0f, 1.0f, 1.0f, 1.0f};
 // Applied to UVs exactly like MaterialUniforms::uv_transform: uv * zw + xy. The alpha test
 // uses the same transformed UV as the GBuffer texture channels.
    Vec4 uv_transform{0.0f, 0.0f, 1.0f, 1.0f};
    u32 albedo_texture = kStrataSwNoTexture;
    u32 normal_texture = kStrataSwNoTexture;
    u32 orm_texture = kStrataSwNoTexture;
 // Alpha-mask channel, reusing the same texture table and its 15 usable slots. Sampling the
 // albedo payload is allowed, and the sample fixtures bind the same alpha payload to both.
    u32 alpha_texture = kStrataSwNoTexture;
 // MaterialFlag-style bits (kStrataSwMaterialAlphaMask / DoubleSided / NormalMap / Occlusion /
 // NoShadow).
    u32 flags = 0;
 // Packed GBuffer material-flags byte (bit 0 no-shadow, bits 1..7 layered id).
    u32 gbuffer_flags = 0;
 // Tangent-space normal XY scale, matching MaterialUniforms::params.z.
    f32 normal_scale = 1.0f;
 // Occlusion strength, matching MaterialUniforms::params.w.
    f32 occlusion_strength = 1.0f;
 // Authored range [0, 1]; a fragment whose sampled alpha is below the cutoff is discarded. The
 // value is used unclamped so a value below 0 keeps everything and a value above 1 keeps
 // nothing, mirroring pbr.frag's comparison instead of inventing a second rule.
    f32 alpha_cutoff = 0.5f;
 // Per-material blend mode (StrataSwBlendMode), reusing the former reserved pad scalar at
 // offset 84. The GPU shaders read this slot as an unread `pad0` float, so writing 0 (the
 // default, v1 opaque) leaves every uploaded byte identical; only an explicit Masked or
 // Translucent value changes it, and the GPU still ignores it. Keeps the record a multiple of
 // 16 bytes so the std430 array stride matches the shader MaterialRecord.
    u32 blend_mode = 0;
    u32 reserved1 = 0;
    u32 reserved2 = 0;
};
static_assert(sizeof(StrataSwMaterial) == 96, "material record must match the shader layout");
static_assert(offsetof(StrataSwMaterial, blend_mode) == 84,
              "blend_mode must stay on the unread pad0 scalar of the shader MaterialRecord");

// True when a fragment at the transformed UV survives the material's alpha test.
// * the alpha-mask flag clear -> true
// * alpha slot missing/out of range/invalid -> true (fully opaque, never a missing pixel)
// * otherwise `!(sample.a < cutoff)`, so alpha == cutoff passes and NaN passes, matching the
// mesh path's `if (base.a < alpha_cutoff) discard;` branch
// `uv` is the interpolated (untransformed) texture coordinate; the material's uv_transform is
// applied here so the raster and the GBuffer resolve sample the same texel.
[[nodiscard]] bool strata_sw_alpha_test(const StrataSwMaterial& material,
                                        std::span<const StrataSwTexture> textures, Vec2 uv);

struct StrataSwView {
    Mat4 view_projection = Mat4::identity();
 // Previous-frame view-projection for velocity. Ignored unless has_previous_view is set.
    Mat4 prev_view_projection = Mat4::identity();
    bool has_previous_view = false;
    u32 width = 0;
    u32 height = 0;
    bool backface_cull = true;
    bool subpixel_fallback = true;
};

struct StrataSwStats {
    u32 triangles = 0;       // submitted triangles
    u32 culled = 0;          // degenerate, backface, clipped or invalid-screen
    u32 clipped = 0;         // clip w <= 1e-6 or non-finite clip position on at least one vertex
    u32 invalid = 0;         // finite clip but non-finite or |screen| > 1e7 after projection
    u32 pixels_tested = 0;   // CPU pixel-centre samples evaluated
    u32 fragments = 0;       // GPU fragment writes attempted (0 for the CPU reference)
    u32 covered = 0;         // non-empty pixels after the depth test
    u32 subpixel = 0;        // triangles that used the centroid fallback
    u32 alpha_discarded = 0; // fragments discarded by the alpha-mask cutoff
    u64 bytes = 0;           // reference image bytes (keys + cluster)
};

struct StrataSwImage {
    u32 width = 0;
    u32 height = 0;
 // Packed visibility key per pixel; see strata_sw_pack_key().
    std::vector<u64> keys;
 // cluster_id + 1 per pixel, 0 when empty.
    std::vector<u32> cluster;
    StrataSwStats stats;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u && keys.size() == static_cast<usize>(width) * height &&
               cluster.size() == keys.size();
    }
    [[nodiscard]] u64 key_at(u32 x, u32 y) const { return keys[static_cast<usize>(y) * width + x]; }
    [[nodiscard]] u32 cluster_at(u32 x, u32 y) const { return cluster[static_cast<usize>(y) * width + x]; }
};

// Resolved deferred GBuffer pixel. The channels mirror engine/renderer/include/whale/renderer/
// GBuffer.h exactly; values are linear and unquantised here, and a GPU readback compares against
// the target formats (sRGB albedo, UNORM material, half-float normal/velocity).
struct StrataSwGbufferPixel {
    Vec4 albedo{0.0f, 0.0f, 0.0f, 0.0f};   // rgb base colour, a opacity
    Vec4 normal{0.0f, 0.0f, 0.0f, 0.0f};   // xyz world normal, a front-facing sign
    Vec4 material{0.0f, 0.0f, 0.0f, 0.0f}; // r roughness, g metallic, b AO, a flags/255
    Vec2 velocity{0.0f, 0.0f};
    f32 depth = 1.0f;
};

struct StrataSwGbufferStats {
    u32 pixels = 0;
    u32 covered = 0;
    u32 empty = 0;
    u32 subpixel = 0;         // pixels resolved with the centroid fallback
    u32 backface = 0;         // pixels on a double-sided backface whose normal/tangent flipped
    u32 missing_triangle = 0; // key names a triangle not in the resolve list
    u32 missing_material = 0; // material id out of range; default material used
    u32 textured = 0;         // covered pixels that sampled at least one channel texture
 // Pixels where the channel's texture was absent or out of range and the constant factor
 // was used. Normal counts only when the material sets kStrataSwMaterialNormalMap.
    u32 missing_albedo = 0;
    u32 missing_normal = 0;
    u32 missing_orm = 0;
};

struct StrataSwGbuffer {
    u32 width = 0;
    u32 height = 0;
    std::vector<StrataSwGbufferPixel> pixels;
    StrataSwGbufferStats stats;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u && pixels.size() == static_cast<usize>(width) * height;
    }
    [[nodiscard]] const StrataSwGbufferPixel& at(u32 x, u32 y) const {
        return pixels[static_cast<usize>(y) * width + x];
    }
};

// World-space corner position after the optional skinning and world-position-offset stages. This
// is the CPU mirror of the visibility raster's vertex stage. `previous` selects the previous-frame
// vertex position, palette and offset and follows these rules:
//
// * unskinned, no WPO, PreviousPosition clear -> `position[corner]`
// * unskinned, no WPO, PreviousPosition set -> `prev_position[corner]` (the legacy static pair)
// * unskinned, WPO -> the current or previous vertex position plus
// the matching uniform + per-corner offset
// * skinned -> linear blend of the current or previous vertex
// position through the current or previous palette
// (a missing previous index reuses the current
// palette, the pbr.vert convention), then the
// matching uniform + per-corner WPO offset
// * skinned or WPO with PreviousPosition clear -> identical to the current position
//
// A missing or out-of-range palette leaves the vertex position unchanged, so the fallback is the
// static path instead of garbage. A present palette with `bone_count == 0` is an all-identity
// blend: the result is the vertex position scaled by the weight sum, matching the mesh path's
// padded palette.
[[nodiscard]] Vec3 strata_sw_skin_position(const StrataSwTriangle& triangle, u32 corner,
                                           std::span<const StrataSwSkinPalette> palettes, bool previous);

// Optional deformation of the corner normal/tangent, the attribute half of the same vertex stage.
// These helpers are the CPU mirror of `deform_normal()` / `deform_tangent()` and `triangle_jacobian()`
// in shaders/glsl/strata_sw_gbuffer.frag and are evaluated by strata_sw_resolve_gbuffer_cpu().
// `previous` selects the previous vertex position, palette and per-corner WPO using the same rule as
// strata_sw_skin_position(): `prev_skin_palette`, or the current palette when that index is
// kStrataSwNoSkinPalette; a missing previous-position flag collapses to the current frame. The
// GBuffer resolve shades with the current frame only, exactly like pbr.vert (which has a single
// v_normal); the previous form exists for tests and for callers that replay the vertex stage.
//
// Deformation rule. Let b_i be the three bind corners and d_i the three deformed corners produced by
// strata_sw_skin_position() (skin palette + per-corner WPO). These helpers build the unique affine
// map J with
//
// J * (b_1 - b_0) = d_1 - d_0, J * (b_2 - b_0) = d_2 - d_0,
//
// and the third axis carried by the deformed plane normal. Then
//
// * normal = normalize(cofactor(J) * bind_normal)
// * tangent = normalize(J * bind_tangent), handedness w copied unchanged
//
// cofactor(J) is det(J) * inverse-transpose(J). For a rigid bone (rotation, det = +1) J is exactly
// the palette's upper-left 3x3, matching pbr.vert's `mat3(skin) * in_normal`. For non-uniform bone
// scale it is the inverse-transpose direction, which keeps a normal perpendicular to the deformed
// surface; the tangent follows the surface parameter gradient (J * t), so a stretched surface
// stretches its tangent and a single uniform basis matches pbr.vert's `mat3(skin) * in_tangent.xyz`.
// For differing per-corner influences or a linear per-corner WPO field, J matches all three deformed
// vertices: it is exact for the piecewise-linear surface over the triangle, not a per-corner average
// that can tilt the implied bitangent away from the surface. A constant WPO is a translation and
// therefore leaves J at the identity. The determinant is intentionally not divided out: it keeps the
// cofactor finite for a singular (zero-scale) basis and carries the winding flip a mirroring
// deformation produces. The handedness is never reflected, matching pbr.vert, which also copies
// in_tangent.w unchanged.
//
// Fallbacks, chosen so a deformed attribute is always finite and unit length:
// * a static triangle, a constant-WPO-only triangle, or a missing/out-of-range palette without a
// per-corner WPO field returns the bind attribute exactly as stored (the static path stays
// byte-identical and a translation has no gradient)
// * a collinear or non-finite triangle returns the per-corner blended basis when a palette exists,
// then the normalized bind normal (or (0, 0, 1)), and the normalized bind tangent (or a zero
// xyz); the resolve then applies its existing orthogonal-tangent fallback, so the shaded
// attribute is still finite and normalized
[[nodiscard]] Vec3 strata_sw_skin_normal(const StrataSwTriangle& triangle, u32 corner,
                                         std::span<const StrataSwSkinPalette> palettes, bool previous);

// Tangent xyz plus handedness; see strata_sw_skin_normal() for the shared rules.
[[nodiscard]] Vec4 strata_sw_skin_tangent(const StrataSwTriangle& triangle, u32 corner,
                                          std::span<const StrataSwSkinPalette> palettes, bool previous);

// CPU reference for the visibility -> GBuffer resolve (shaders/glsl/strata_sw_gbuffer.frag).
//
// Rules:
// * empty key (triangle 0) -> albedo/normal/material/velocity zero, depth 1.0
// * triangle id 0 is the empty sentinel and is ignored; an id outside the resolve
// list -> the empty pixel values plus stats.missing_triangle; no stale record is read
// * a material id outside the table -> a white, roughness-1 default plus
// stats.missing_material
// * attributes are perspective-correct; a winner pixel whose centre lies outside the triangle
// is the documented centroid fallback and uses the centroid barycentrics
// * depth comes from the 24-bit visibility key, so it is quantised (see
// strata_sw_key_depth); the mesh GBuffer stores exact NDC z
// * textures are sampled in gbuffer.frag order: base colour (sRGB), then ORM, then the
// tangent-space normal map using the interpolated tangent basis. A missing channel texture
// falls back to the material constants and increments the matching stats counter
// * a double-sided backface flips the interpolated normal and tangent, matching gbuffer.frag
// * current/previous corner positions come from strata_sw_skin_position(): static triangles keep
// the old position/prev_position bytes, skinned triangles blend the current/previous vertex
// positions through the current/previous palettes, and WPO triangles add the matching
// uniform + per-corner world-space offset
// * a positional triangle with a valid palette and/or a per-corner WPO field deforms each corner
// normal/tangent through the triangle-space deformation gradient before interpolation
// (strata_sw_skin_normal/tangent); static triangles and constant-WPO triangles use the recorded
// bytes unchanged. Handedness is interpolated unchanged.
// * a linear WPO field is exact over the triangle; a higher-frequency field is reduced to its
// three corner samples (the documented piecewise-linear contract)
// * velocity is per-corner 0.5 * (current_ndc - previous_ndc) * (1, -1), interpolated with the
// same perspective weights as pbr.vert writes v_velocity. Previous NDC uses
// view.prev_view_projection and the previous vertex position (skinned or not) when flagged;
// otherwise the primitive is static and only the camera contributes. Without
// has_previous_view the result is zero even when PreviousPosition is set
[[nodiscard]] StrataSwGbuffer
strata_sw_resolve_gbuffer_cpu(const StrataSwImage& image, std::span<const StrataSwTriangle> triangles,
                              std::span<const StrataSwMaterial> materials, const StrataSwView& view,
                              std::span<const StrataSwTexture> textures = {},
                              std::span<const StrataSwSkinPalette> skin_palettes = {});

// Decodes quantized geometry pages through asset::decode_strata_geometry_page() and appends one
// StrataSwTriangle per source triangle. Positions and normals are placed by `model` /
// `normal_matrix`; UVs and tangent handedness are decoded values. `materials` supplies the
// authored double-sided bit; a page whose cluster material id is outside the span is still
// emitted so the resolve can apply its documented default material. Returns false only when the
// page list or a requested page is structurally invalid; bad individual indices are skipped and
// counted in `skipped_triangles`. The call is transactional for `out`: pages decode into a local
// list that is appended only when every requested page succeeds, so a later-page failure leaves
// `out` unchanged. On failure `stats` reports the pages completed before the failure (including
// `missing_pages`) and `error` names the cause.
struct StrataSwGeometryStats {
    u32 pages = 0;
    u32 triangles = 0;
    u32 skipped_triangles = 0;
    u32 missing_pages = 0;
 // Triangles emitted with bind-space positions and per-corner influences.
    u32 skinned_triangles = 0;
};

[[nodiscard]] bool
strata_sw_append_geometry_pages(const asset::StrataAsset& asset, std::span<const u32> page_ids,
                                const Mat4& model, std::span<const StrataSwMaterial> materials,
                                std::vector<StrataSwTriangle>& out, StrataSwGeometryStats* stats = nullptr,
                                std::string* error = nullptr, const Mat4* prev_model = nullptr);

[[nodiscard]] constexpr u32 strata_sw_quantize_depth(f32 ndc_z) {
 // NaN takes the first branch and becomes 0, which is the nearest representable depth.
    if (!(ndc_z > 0.0f)) {
        return 0u;
    }
    if (ndc_z >= 1.0f) {
        return kStrataSwDepthMax;
    }
    return static_cast<u32>(ndc_z * static_cast<f32>(kStrataSwDepthMax) + 0.5f);
}

// triangle ID is 1-based; 0 means empty.
[[nodiscard]] constexpr u64 strata_sw_pack_key(u32 depth24, u32 triangle_id) {
    return (static_cast<u64>(depth24) << 32u) | static_cast<u64>(triangle_id);
}

[[nodiscard]] constexpr u32 strata_sw_key_depth(u64 key) {
    return static_cast<u32>(key >> 32u);
}

[[nodiscard]] constexpr u32 strata_sw_key_triangle(u64 key) {
    return static_cast<u32>(key & 0xFFFFFFFFu);
}

[[nodiscard]] constexpr u64 strata_sw_empty_key() {
    return strata_sw_pack_key(kStrataSwEmptyDepth, 0u);
}

// Clear-only image. Returns an empty image for a zero extent.
[[nodiscard]] StrataSwImage strata_sw_clear_image(u32 width, u32 height);

// Rasterises every triangle into a cleared image. Output order is deterministic and only
// depends on the triangle list and view, never on iteration order inside the rasteriser.
//
// `materials`/`textures` are optional so existing visibility-only callers keep working. When
// supplied, a fragment whose material sets kStrataSwMaterialAlphaMask and whose alpha slot is a
// valid texture is discarded before the depth/id atomic writes when its sampled alpha is below
// `alpha_cutoff`. The cutout therefore owns no pixel at all; the GBuffer resolve never sees it.
// Opaque materials never sample a texture and keep the byte-identical fill/depth/tie rules.
[[nodiscard]] StrataSwImage strata_sw_rasterize_cpu(std::span<const StrataSwTriangle> triangles,
                                                    const StrataSwView& view,
                                                    std::span<const StrataSwMaterial> materials = {},
                                                    std::span<const StrataSwTexture> textures = {},
                                                    std::span<const StrataSwSkinPalette> skin_palettes = {});

// ---- Opt-in transparent material path (CPU / software oracle only) --------------------------------
//
// HONEST LIMITATION: this is a CPU reference composite. The GPU visibility pass
// (StrataSwPass + shaders/glsl/strata_sw_{raster,resolve,gbuffer}.*) still resolves only the single
// nearest fragment per pixel; it has no per-pixel transparent list and no back-to-front sort. What
// it does have is the opt-in weighted-blended OIT permutation below, with the same fixed-point
// accumulation and the same textured alpha rule as this oracle, verified device-byte-for-byte. A
// fragment-list / exact ordering permutation stays open. Callers that need exact source-over
// compositing use this CPU oracle. See docs/known-gaps.md ("transparent/bindless Strata runtime").

// One composited pixel. `color` is straight (non-premultiplied) RGBA from the "source-over"
// composite of surviving fragments. `top_triangle` is the 1-based id of the nearest fragment that
// contributed (opaque winner or nearest translucent), 0 for a clear pixel; `depth` is its 24-bit
// quantised depth converted to [0, 1].
struct StrataSwCompositePixel {
    Vec4 color{0.0f, 0.0f, 0.0f, 0.0f};
    u32 top_triangle = 0u;
    f32 depth = 1.0f;
};

struct StrataSwCompositeStats {
    u32 triangles = 0;              // submitted triangles
    u32 used_materials = 0;         // distinct in-range material ids referenced by triangles
    u32 opaque_fragments = 0;       // rasterised opaque/masked fragments (pre depth-test)
    u32 transparent_fragments = 0;  // rasterised translucent fragments (pre depth-test)
    u32 alpha_discarded = 0;        // masked fragments discarded below alpha_cutoff
    u32 oob_material_fallbacks = 0; // triangles whose material id was out of range
    u32 covered = 0;                // pixels with a non-clear composite
};

struct StrataSwComposite {
    u32 width = 0;
    u32 height = 0;
    std::vector<StrataSwCompositePixel> pixels;
    StrataSwCompositeStats stats;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u &&
               pixels.size() == static_cast<usize>(width) * height;
    }
    [[nodiscard]] const StrataSwCompositePixel& at(u32 x, u32 y) const {
        return pixels[static_cast<usize>(y) * width + x];
    }
};

[[nodiscard]] StrataSwComposite strata_sw_clear_composite(u32 width, u32 height);

// Back-to-front CPU compositor. Every triangle's material is resolved through the bounds-checked
// bindless lookup; OOB ids use a default opaque material and increment
// stats.oob_material_fallbacks. Opaque/masked fragments form the per-pixel background (nearest
// wins, same depth/tie rules as the visibility raster); translucent fragments in front of that
// background are sorted far-to-near and alpha-composited with the Porter-Duff "source-over" rule.
// The sort is deterministic: depth descending, then triangle id descending on a tie (so the v1
// tie winner is drawn last and ends on top). This function is the opt-in: callers that do not call
// it keep the byte-identical v1 visibility path in strata_sw_rasterize_cpu().
[[nodiscard]] StrataSwComposite
strata_sw_composite_transparent_cpu(std::span<const StrataSwTriangle> triangles,
                                    std::span<const StrataSwMaterial> materials,
                                    const StrataSwView& view,
                                    std::span<const StrataSwTexture> textures = {},
                                    std::span<const StrataSwSkinPalette> skin_palettes = {});

// ---- Opt-in weighted-blended OIT accumulation + resolve (CPU oracle) ------------------------------
//


// shaders/glsl/include/strata_sw_oit.glsl; it is NOT the back-to-front source-over compositor above.
//
// The device has no float atomics, so both sides accumulate u32 fixed point (Q16.16, 2^16 per
// unit) and saturate with an overflow count. w(z) = clamp(DepthStart / z, Floor, 1) ^ Exponent;
// sum(C*w), sum(a*w) and sum(-log(1-a)) are per-pixel; resolve is
// C = Accum * (1 - T) / Norm + Background * T, T = exp(-Reveal),
// with Norm > 0 as the ONLY guard (no epsilon that drops a lone low-opacity layer). C is the
// premultiplied layer colour (rgb * alpha), so Accum/Norm is the weighted average of straight
// colours; only weight ratios matter. Additive layers (kStrataSwMaterialOitAdditive) use weight 1
// and skip revealage, so they scale by the same (1 - T) / Norm factor.
//

// opaque/transparent split (every submitted triangle contributes one blended layer), no textured
// alpha and no skinned/WPO vertex stage in this subset. `view.backface_cull` is honoured; a
// sub-pixel centroid fallback is included to mirror the raster's documented rule.

struct StrataSwOitConfig {
    f32 depth_start = 0.05f;
    f32 exponent = 2.0f;
    f32 weight_floor = 1.0f / 255.0f;
    Vec4 background{0.0f, 0.0f, 0.0f, 0.0f};
 // Opt-in alpha inversion for the translucency composite
 // 7bc8c788cfdc, Composure "Add Invert Alpha to the Translucency pass",

 // its RGB is left alone, so a pass whose alpha carries occlusion rather than
 // coverage can be consumed as the other convention without re-rendering. Off
 // by default, which keeps every existing output byte-identical.
    bool invert_alpha = false;
};

struct StrataSwOitStats {
    u32 accumulated_fragments = 0; // covered OIT fragments (including centroid fallbacks)
    u32 overflow_saturates = 0;    // u32 fixed-point adds that saturated
};

// Shared between the CPU oracle and StrataSwPass::readback(): one packed RGBA8 word per pixel
// (0xAABBGGRR) followed by the two counters. Keeping one layout makes parity checks exact.
struct StrataSwOitTarget {
    u32 width = 0;
    u32 height = 0;
    std::vector<u32> pixels_rgba8;
    StrataSwOitStats stats;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u &&
               pixels_rgba8.size() == static_cast<usize>(width) * height;
    }
    [[nodiscard]] u32 at(u32 x, u32 y) const { return pixels_rgba8[static_cast<usize>(y) * width + x]; }
    [[nodiscard]] Vec4 color_at(u32 x, u32 y) const {
        const u32 word = at(x, y);
        return {static_cast<f32>(word & 0xFFu) / 255.0f,
                static_cast<f32>((word >> 8u) & 0xFFu) / 255.0f,
                static_cast<f32>((word >> 16u) & 0xFFu) / 255.0f,
                static_cast<f32>((word >> 24u) & 0xFFu) / 255.0f};
    }
};

[[nodiscard]] StrataSwOitTarget strata_sw_composite_weighted_blended_cpu(
    std::span<const StrataSwTriangle> triangles, std::span<const StrataSwMaterial> materials,
    std::span<const StrataSwTexture> textures, const StrataSwView& view,
    const StrataSwOitConfig& config = {});

// Exact-ordering weighted-free variant of the opt-in OIT path, and the CPU
// counterpart of the device permutation in
// shaders/glsl/strata_sw_oit_exact_{accum,resolve}.comp. Every submitted triangle
// contributes one translucent layer, collected per pixel, sorted far-to-near and
// composited back-to-front source-over over the background. Unlike the weighted
// variant this one is order-exact rather than an approximation, and its layer colour
// can sample textures with the same rule as the source-over path.
[[nodiscard]] StrataSwOitTarget strata_sw_composite_exact_order_cpu(
    std::span<const StrataSwTriangle> triangles, std::span<const StrataSwMaterial> materials,
    std::span<const StrataSwTexture> textures, const StrataSwView& view,
    const StrataSwOitConfig& config = {});

// Deterministic synthetic micro-triangle scene in clip space. `cells_x * cells_y` quads are
// emitted per layer, two triangles each; every `triangles_per_cluster` triangles share a
// cluster id. The layers sit at different depth and overlap, which exercises the depth test,
// the tie-break and the cluster view. Positions are already in clip space, so callers can
// rasterise them with an identity view-projection.
[[nodiscard]] std::vector<StrataSwTriangle>
strata_sw_synthetic_scene(u32 cells_x, u32 cells_y, u32 layers = 3u, u32 triangles_per_cluster = 8u);

} // namespace whale::renderer::strata
