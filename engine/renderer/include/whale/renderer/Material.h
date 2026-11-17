#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/BindlessTextures.h"
#include "whale/renderer/SkinPalette.h"
#include "whale/rhi/Device.h"

#include <cstddef>
#include <memory>
#include <span>

namespace whale::renderer {

// Per-draw std140 block. One record per (mesh, material, node). Offsets are part of the shader
// contract in shaders/glsl/include/material.glsl.
struct MaterialUniforms {
    alignas(16) Mat4 model;
    alignas(16) Mat4 normal_matrix;
    // Previous frame's model matrix for motion vectors. Static geometry sets this equal to model.
    alignas(16) Mat4 prev_model;
    alignas(16) Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f}; // linear RGBA, A = opacity
    alignas(16) Vec4 emissive{0.0f, 0.0f, 0.0f, 1.0f};   // rgb * emissive strength
    alignas(16) Vec4 params{0.0f, 1.0f, 1.0f, 1.0f};     // metallic, roughness, normalScale, AO
    f32 alpha_cutoff = 0.5f;
    u32 flags = 0;
    // Lamina-lite layered material id (0 = single-layer PBR). Occupies the former pad slot so
    // the 336-byte UBO contract and every existing permutation stay unchanged.
    f32 layered_index = 0.0f;
    // Authored clearcoat IOR for the forward PBR lobe. 0 means "not authored": the shader keeps
    // the exact pre-lane dielectric default 0.04 so existing materials and captures stay
    // byte-identical. This reuses the former pad slot; the 432-byte UBO layout is unchanged.
    f32 clearcoat_ior = 0.0f;
    alignas(16) Vec4 uv_transform{0.0f, 0.0f, 1.0f, 1.0f};
    // Stylized/toon controls. The defaults are inert: PBR materials never read them, and a toon
    // material can be authored without touching the block by using the defaults below.
    alignas(16) Vec4 toon_params{0.90f, 0.02f, 0.18f, 24.0f}; // spec threshold, ramp width, rim, rim power
    alignas(16) Vec4 toon_shadow_tint{0.35f, 0.40f, 0.55f, 0.0f};    // rgb shadow tint, a reserved
    alignas(16) Vec4 toon_outline_color{0.04f, 0.03f, 0.05f, 0.35f}; // rgb reserved, a = hair shift
    alignas(16) Vec4 toon_skin_tint{1.00f, 0.82f, 0.76f, 0.0f};      // rgb tint, a = blend strength
    // Visage facial-rig lane. These are inert for PBR and for the existing toon path.
    // eye_params: x = iris radius, y = pupil radius, z = limbal ring width, w = parallax depth
    // (0 disables parallax, the Intel UHD fallback).
    alignas(16) Vec4 eye_params{0.19f, 0.075f, 0.055f, 0.35f};
    // hair_params: x = strand tangent shift, y = secondary lobe gain, z = shadow opacity,
    // w = depth-sort bias in metres.
    alignas(16) Vec4 hair_params{0.06f, 0.12f, 0.85f, 0.0f};
    // Extended BSDF lobes. Inert until the matching MaterialFlag bit is set.
    // lobe_params: x = clearcoat, y = clearcoat roughness, z = sheen, w = sheen roughness.
    alignas(16) Vec4 lobe_params{0.0f, 0.10f, 0.0f, 0.50f};
    // lobe_params2: x = anisotropy (-1..1), y = transmission, z = coat normal blend,
    // w = transmission IOR.
    alignas(16) Vec4 lobe_params2{0.0f, 0.0f, 0.0f, 1.50f};
    // Bindless material path. `texture_indices` holds the array slots for base/normal/ORM/
    // emissive and `bindless_params.x` is the live array capacity (0 on the per-material path,
    // which is also the shader's "bindings 1/2/3/4 are valid" signal). y carries the optional
    // toon-ramp slot. The fields are appended so every earlier offset and the fallback path stay
    // byte-identical.
    alignas(16) u32 texture_indices[4] = {0u, 0u, 0u, 0u};
    alignas(16) u32 bindless_params[4] = {0u, 0u, 0u, 0u};
    // Lightmap preprocessing contract, appended so every earlier offset and permutation stays
    // byte-identical. `lightmap_uv_transform` is xy = atlas offset, zw = atlas scale.
    // `lightmap_params`: x = data index + 1 (0 = no lightmap), y = quality (1 = HQ),
    // z = flags (reserved), w = coverage.
    alignas(16) Vec4 lightmap_uv_transform{0.0f, 0.0f, 1.0f, 1.0f};
    alignas(16) Vec4 lightmap_params{0.0f, 1.0f, 0.0f, 0.0f};
};

static_assert(sizeof(MaterialUniforms) == 464, "MaterialUniforms must match the 464-byte UBO");
static_assert(offsetof(MaterialUniforms, model) == 0);
static_assert(offsetof(MaterialUniforms, normal_matrix) == 64);
static_assert(offsetof(MaterialUniforms, prev_model) == 128);
static_assert(offsetof(MaterialUniforms, base_color) == 192);
static_assert(offsetof(MaterialUniforms, emissive) == 208);
static_assert(offsetof(MaterialUniforms, params) == 224);
static_assert(offsetof(MaterialUniforms, alpha_cutoff) == 240);
static_assert(offsetof(MaterialUniforms, flags) == 244);
static_assert(offsetof(MaterialUniforms, layered_index) == 248);
static_assert(offsetof(MaterialUniforms, clearcoat_ior) == 252);
static_assert(offsetof(MaterialUniforms, uv_transform) == 256);
static_assert(offsetof(MaterialUniforms, toon_params) == 272);
static_assert(offsetof(MaterialUniforms, toon_shadow_tint) == 288);
static_assert(offsetof(MaterialUniforms, toon_outline_color) == 304);
static_assert(offsetof(MaterialUniforms, toon_skin_tint) == 320);
static_assert(offsetof(MaterialUniforms, eye_params) == 336);
static_assert(offsetof(MaterialUniforms, hair_params) == 352);
static_assert(offsetof(MaterialUniforms, lobe_params) == 368);
static_assert(offsetof(MaterialUniforms, lobe_params2) == 384);
static_assert(offsetof(MaterialUniforms, texture_indices) == 400);
static_assert(offsetof(MaterialUniforms, bindless_params) == 416);
static_assert(offsetof(MaterialUniforms, lightmap_uv_transform) == 432);
static_assert(offsetof(MaterialUniforms, lightmap_params) == 448);

// Lightmap UV prepass authoring helper. `data_index` is the lightmap record index in the scene
// data buffer; the target stores (index + 1) so 0 remains the "no lightmap" sentinel.
inline void set_material_lightmap(MaterialUniforms& uniforms, const Vec4& uv_transform, u32 data_index,
                                  bool high_quality, bool coverage) {
    uniforms.lightmap_uv_transform = uv_transform;
    uniforms.lightmap_params =
        Vec4(static_cast<f32>(data_index + 1u), high_quality ? 1.0f : 0.0f, 0.0f, coverage ? 1.0f : 0.0f);
}

// Index order in MaterialUniforms::texture_indices.
enum MaterialTextureSlot : u32 {
    MaterialTextureBase = 0,
    MaterialTextureNormal = 1,
    MaterialTextureOrm = 2,
    MaterialTextureEmissive = 3,
};

// Writes the per-material bindless slots into the UBO. This is the only place the CPU side packs
// the array indices; the shader decodes the same order.
inline void set_material_texture_slots(MaterialUniforms& uniforms, const BindlessMaterialTextures& slots) {
    uniforms.texture_indices[MaterialTextureBase] = slots.base;
    uniforms.texture_indices[MaterialTextureNormal] = slots.normal;
    uniforms.texture_indices[MaterialTextureOrm] = slots.orm;
    uniforms.texture_indices[MaterialTextureEmissive] = slots.emissive;
    uniforms.bindless_params[0] = slots.capacity;
    uniforms.bindless_params[1] = slots.toon_ramp;
}

[[nodiscard]] inline u32 material_texture_slot(const MaterialUniforms& uniforms, u32 slot) {
    return slot < 4 ? uniforms.texture_indices[slot] : kInvalidBindlessSlot;
}

enum MaterialFlags : u32 {
    MaterialFlagAlphaMask = 1u << 0,
    MaterialFlagDoubleSided = 1u << 1,
    MaterialFlagNormalMap = 1u << 2,
    MaterialFlagEmissive = 1u << 3,
    MaterialFlagOcclusion = 1u << 4,
    MaterialFlagNoShadow = 1u << 5,
    // Runtime material style bits. Stylized materials are created with the TOON fragment
    // permutation; hair/skin are style sub-flags that only switch code inside that permutation.
    MaterialFlagToon = 1u << 6,
    MaterialFlagHair = 1u << 7,
    MaterialFlagSkin = 1u << 8,
    // Marks a layered material whose GBuffer albedo alpha carries a spatial coverage mask.
    MaterialFlagLayeredCoverageMask = 1u << 9,
    // Face-lane style sub-flags. Eye selects the parallax-iris/sclera path;
    // Unlit bypasses lighting for debug panels and UI cards.
    MaterialFlagEye = 1u << 10,
    MaterialFlagUnlit = 1u << 11,
    // Hybrid style: keep the cel diffuse ramp but evaluate a continuous PBR specular lobe
    // instead of the thresholded cel highlight. Only read inside the TOON permutation.
    MaterialFlagToonPbrSpecular = 1u << 12,
    // Extended BSDF lobes. Each bit enables one lobe and selects the MATERIAL_LOBES fragment
    // permutation family (the four bits collapse to one module to keep the PSO count bounded).
    MaterialFlagClearcoat = 1u << 13,
    MaterialFlagSheen = 1u << 14,
    MaterialFlagAnisotropy = 1u << 15,
    MaterialFlagTransmission = 1u << 16,
    // Visage face-lane sub-flags. Tooth selects enamel/dentine shading; Lip
    // selects the warmer, glossier mouth surface. The face fragment shader
    // branches on these; PBR permutations ignore them.
    MaterialFlagTooth = 1u << 17,
    MaterialFlagLip = 1u << 18,
};

inline constexpr u32 kMaterialFlagLobeMask =
    MaterialFlagClearcoat | MaterialFlagSheen | MaterialFlagAnisotropy | MaterialFlagTransmission;

// Shader permutation bits (set 1 UBO flags are runtime; the PSO key is narrower).
enum ShaderPermutationBits : u32 {
    ShaderPermutationAlphaMask = 1u << 0,
    ShaderPermutationNormalMap = 1u << 1,
    ShaderPermutationDoubleSided = 1u << 2,
    // Fragment permutation bit: cel/toon lighting path.
    ShaderPermutationToon = 1u << 3,
    // Selects the skinned vertex module; fragment permutations mask this bit.
    ShaderPermutationSkinned = 1u << 4,
    // Lobe feature bits. ShaderLibrary collapses the four into one MATERIAL_LOBES fragment
    // module, selected when any of them is set.
    ShaderPermutationClearcoat = 1u << 5,
    ShaderPermutationSheen = 1u << 6,
    ShaderPermutationAnisotropy = 1u << 7,
    ShaderPermutationTransmission = 1u << 8,
};

inline constexpr u32 kShaderPermutationLobeMask = ShaderPermutationClearcoat | ShaderPermutationSheen |
                                                  ShaderPermutationAnisotropy | ShaderPermutationTransmission;

struct MaterialTextures {
    const rhi::Texture* base_color = nullptr; // sRGB
    const rhi::Texture* normal = nullptr;     // linear
    const rhi::Texture* orm = nullptr;        // linear: R=AO, G=roughness, B=metallic
    const rhi::Texture* emissive = nullptr;   // sRGB
    // Optional 1D cel ramp (linear). Null falls back to base_color; toon materials should pass a
    // real LUT so the ramp toggle has a visible effect.
    const rhi::Texture* toon_ramp = nullptr;
};

// Owns the per-draw UBO and set 1. All four texture slots must be valid; callers pass 1x1
// defaults for absent maps.
class Material {
public:
    Material();
    ~Material();

    Material(const Material&) = delete;
    Material& operator=(const Material&) = delete;
    Material(Material&&) = delete;
    Material& operator=(Material&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const rhi::DescriptorSetLayout& layout,
                              const MaterialUniforms& uniforms, const MaterialTextures& textures,
                              const rhi::Sampler& sampler,
                              // Optional shared array. The table must outlive this material; the
                              // destructor releases the slots it acquired.
                              BindlessTextureTable* bindless = nullptr,
                              // v2 opt-in: second palette at set 1 binding 7 for the
                              // previous-frame Strata page velocity permutation. The layout
                              // must declare binding 7; off by default.
                              bool with_prev_palette = false);
    [[nodiscard]] bool update(const MaterialUniforms& uniforms);
    // Uploads the 128-model-space-matrix palette. Static materials keep the
    // identity palette written by create().
    [[nodiscard]] bool update_palette(std::span<const Mat4> matrices);
    // v2 prev-palette slot (only when created with with_prev_palette = true).
    [[nodiscard]] bool update_prev_palette(std::span<const Mat4> matrices);
    [[nodiscard]] const Mat4& debug_read_prev_palette(u32 index) const noexcept;
    [[nodiscard]] bool valid() const;
    [[nodiscard]] const rhi::DescriptorSet& descriptor_set() const;
    [[nodiscard]] u32 permutation() const;
    // The block this material last uploaded. GPU-driven draws copy it into a per-item table instead of
    // binding one descriptor set per draw, so the values have to be readable on the CPU side.
    [[nodiscard]] const MaterialUniforms& uniforms() const { return uniforms_copy_; }
    // True when this material owns slots in the shared texture array and samples through the
    // bindless indices. False on the per-material descriptor-set path.
    [[nodiscard]] bool bindless() const { return bindless_ != nullptr; }
    [[nodiscard]] const BindlessMaterialTextures& bindless_textures() const { return bindless_textures_; }

private:
    std::unique_ptr<rhi::Buffer> uniforms_;
    std::unique_ptr<SkinPalette> palette_;
    std::unique_ptr<SkinPalette> prev_palette_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    u32 permutation_ = 0;
    MaterialUniforms uniforms_copy_{};
    BindlessTextureTable* bindless_ = nullptr;
    BindlessMaterialTextures bindless_textures_{};
};

// Inverse-transpose of the upper-left 3x3, stored as a mat4 (translation is ignored).
[[nodiscard]] Mat4 normal_matrix(const Mat4& model);

[[nodiscard]] u32 shader_permutation(u32 material_flags);

} // namespace whale::renderer
