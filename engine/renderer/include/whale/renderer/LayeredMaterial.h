#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/material/ClosureModel.h"

#include <array>
#include <cstddef>
#include <span>
#include <vector>

// Layered materials (Lamina). The model is deliberately smaller than a
// closure tree: an ordered stack of at most four slabs, one blend operator per boundary, and a
// single-lobe composite that the deferred lighting pass can evaluate from a packed buffer.
//
// The default renderer path is unchanged: a material with `layered_index == 0` is the existing
// single-layer PBR material. See docs/lamina.md for the equations, budgets and fallbacks.
namespace whale::renderer {

inline constexpr u32 kMaxLayeredSlabs = 4;
// The GBuffer flags byte carries the id in bits 1..7.
inline constexpr u32 kMaxLayeredMaterialId = 127;
// header.w discriminates the two record interpretations that share the same 528-byte layout.
inline constexpr f32 kLayeredFormSlabs = 0.0f;
inline constexpr f32 kLayeredFormClosures = 1.0f;

enum class SlabBlendMode : u32 {
    // Vertical layering with uncorrelated coverage (alpha over). Energy conserving.
    LinearBlend = 0,
    // Bounded additive blend: coverage-weighted sum normalised by max(1, sum).
    Add = 1,
    // The slab is a thin dielectric film over the stack below (Airy reflectance).
    ThinFilm = 2,
};

// One homogeneous slab. Values are authored in linear space. `normal` is world space in this
// lite model (the deferred GBuffer has no per-slab tangent frames); zero falls back to the
// geometric normal.
struct LayeredSlab {
    Vec3 base_color{0.80f, 0.80f, 0.80f};
    // Zero means "use the geometric normal" (the deferred GBuffer has no per-slab tangent frame).
    Vec3 normal{0.0f, 0.0f, 0.0f};
    f32 roughness = 0.50f;
    f32 metallic = 0.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    // Layer thickness in centimetres. Informational only; kept so the packed record is
    // forward compatible with transmission/shadow work.
    f32 thickness = 0.0f;
    f32 ior = 1.50f;
    // Fraction of the pixel covered by this slab, 0..1. Zero disables the layer.
    f32 coverage = 1.0f;
    // Sheen: Charlie retroreflective lobe. `fuzz` is the weight, `fuzz_color` the tint and
    // `fuzz_roughness` the sheen roughness. Zero weight keeps the pre-lane composite numbers.
    f32 fuzz = 0.0f;
    Vec3 fuzz_color{0.50f, 0.50f, 0.50f};
    f32 fuzz_roughness = 0.50f;
    // Thin-film parameters. `thin_film_nm == 0` disables the interference tint.
    f32 thin_film_nm = 0.0f;
    f32 thin_film_ior = 1.45f;
    // Clearcoat: a secondary GGX lobe over the slab. `coat_normal_blend` mixes the slab normal
    // into the coat normal (0 = shading normal, 1 = the slab's authored normal).
    f32 clearcoat = 0.0f;
    f32 clearcoat_roughness = 0.10f;
    // Authored coat IOR. 0 means "not authored": the slab path keeps the exact pre-lane
    // dielectric F0 0.04; authored values use ((ior-1)/(ior+1))^2 like the forward and closure
    // paths. Packed into reserved.x so the 128-byte slab stride is unchanged.
    f32 coat_ior = 0.0f;
    f32 coat_normal_blend = 0.0f;
    // Anisotropy in [-1, 1] and thin-surface transmission in [0, 1].
    f32 anisotropy = 0.0f;
    f32 transmission = 0.0f;
    // How this slab blends over the stack underneath. Ignored for slab 0.
    SlabBlendMode blend = SlabBlendMode::LinearBlend;
};

struct LayeredMaterial {
    // 1..4. A zero count packs to an empty record and is treated as single-layer PBR by callers.
    u32 slab_count = 1;
    std::array<LayeredSlab, kMaxLayeredSlabs> slabs{};
    // When true the GBuffer albedo alpha carries a spatial coverage mask that multiplies the
    // coverage of slabs 1..N (the base slab stays fully covered).
    bool coverage_mask = false;
};

// std430 record consumed by shaders/glsl/include/layered.glsl. Eight vec4s per slab plus a
// header keep the layout free of padding surprises. Field order is the shader contract:
//   slab[0] rgb base color, a roughness
//   slab[1] xyz world normal, a metallic
//   slab[2] rgb emissive, a thickness (cm)
//   slab[3] x coverage, y ior, z sheen amount, w sheen roughness
//   slab[4] rgb sheen tint, a thin-film thickness (nm)
//   slab[5] x thin-film ior, y blend mode (as float), z coat normal blend, w reserved
//   slab[6] x clearcoat, y clearcoat roughness, z anisotropy, w transmission
//   slab[7] x coat IOR (0 = not authored, exact 0.04 dielectric default), yzw reserved
struct LayeredSlabGpu {
    Vec4 base_roughness;
    Vec4 normal_metallic;
    Vec4 emissive_thickness;
    Vec4 coverage_ior_fuzz;
    Vec4 fuzz_color_thin;
    Vec4 thin_params;
    Vec4 lobe_params;
    Vec4 reserved;
};

struct LayeredMaterialGpu {
    // x slab count, y material id, z coverage-mask flag, w reserved.
    Vec4 header;
    std::array<LayeredSlabGpu, kMaxLayeredSlabs> slabs{};
};

static_assert(sizeof(LayeredSlabGpu) == 128, "LayeredSlabGpu must stay an eight-vec4 record");
static_assert(offsetof(LayeredSlabGpu, lobe_params) == 96);
static_assert(offsetof(LayeredSlabGpu, reserved) == 112);
static_assert(sizeof(LayeredMaterialGpu) == 528, "LayeredMaterialGpu must stay 528 bytes");
static_assert(offsetof(LayeredMaterialGpu, slabs) == 16);
static_assert(offsetof(LayeredMaterialGpu, slabs) + sizeof(LayeredSlabGpu) == 144);
static_assert(offsetof(LayeredMaterialGpu, slabs) + 2 * sizeof(LayeredSlabGpu) == 272);
static_assert(offsetof(LayeredMaterialGpu, slabs) + 3 * sizeof(LayeredSlabGpu) == 400);

// Packed result of evaluating the stack for one view direction. `top_weight` and `under_weight`
// are the visible surface fractions of the last slab and everything below it; they sum to 1 for
// a covered pixel and drive `--lamina-debug`.
struct LayeredComposite {
    Vec3 diffuse{0.0f, 0.0f, 0.0f};
    Vec3 f0{0.04f, 0.04f, 0.04f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 roughness = 1.0f;
    f32 metallic = 0.0f;
    f32 coverage = 0.0f;
    f32 top_weight = 0.0f;
    f32 under_weight = 0.0f;
    u32 slab_count = 0;
    // Extended BSDF lobes, blended with the same coverage weights as the surface attributes.
    Vec3 sheen_tint{1.0f, 1.0f, 1.0f};
    Vec3 coat_normal{0.0f, 1.0f, 0.0f};
    f32 sheen = 0.0f;
    f32 sheen_roughness = 0.50f;
    f32 clearcoat = 0.0f;
    f32 clearcoat_roughness = 0.10f;
    // Blended authoring result: 0.04 when no slab authored a coat IOR.
    f32 clearcoat_f0 = 0.04f;
    f32 coat_normal_blend = 0.0f;
    f32 anisotropy = 0.0f;
    f32 transmission = 0.0f;
    f32 transmission_ior = 1.50f;
};

// Packs a material as the GPU record with the given id (1..127). Out-of-range values are
// clamped; an empty material packs a header with slab_count == 0.
[[nodiscard]] LayeredMaterialGpu pack_layered_material(u32 id, const LayeredMaterial& material);

// Inverse of pack_layered_material. Used by tests to prove the packed layout round-trips.
[[nodiscard]] LayeredMaterial unpack_layered_material(const LayeredMaterialGpu& packed);

// Closure-form packing. header.w is kLayeredFormClosures and each of the four slab records is
// reinterpreted as one closure. The record size and every other field offset are unchanged.
//
//   base_roughness      rgb base color, a ior
//   normal_metallic     xyz world normal, a metallic
//   emissive_thickness  rgb emissive, a thickness (cm)
//   coverage_ior_fuzz   x layer mask, y weight, z closure type, w roughness
//   fuzz_color_thin     rgb explicit F0 (Custom), a reserved
//   thin_params         reserved
//   lobe_params         reserved
//   reserved            reserved
[[nodiscard]] LayeredMaterialGpu pack_closure_material(
    u32 id, const material::ClosureMaterial& material);

[[nodiscard]] material::ClosureMaterial unpack_closure_material(
    const LayeredMaterialGpu& packed);

// True when the record was written by pack_closure_material.
[[nodiscard]] bool layered_record_is_closure(const LayeredMaterialGpu& packed);

// CPU reference for the packed closure record. Shares the evaluation with
// material::evaluate_closure_material.
[[nodiscard]] material::ClosureComposite evaluate_closure_composite(
    const LayeredMaterialGpu& packed, const Vec3& geometric_normal, const Vec3& view,
    f32 coverage_mask = 1.0f);

// CPU reference evaluation. The GLSL twin is `layered_compose` in layered.glsl and must match
// within the parity tolerance used by the tests.
[[nodiscard]] LayeredComposite evaluate_layered_material(const LayeredMaterial& material,
                                                         const Vec3& geometric_normal,
                                                         const Vec3& view,
                                                         f32 coverage_mask = 1.0f);

// Packed-buffer variant used by the GPU parity tests and by callers that already hold the
// uploaded record.
[[nodiscard]] LayeredComposite evaluate_layered_material(const LayeredMaterialGpu& packed,
                                                         const Vec3& geometric_normal,
                                                         const Vec3& view,
                                                         f32 coverage_mask = 1.0f);

// Thin-film reflectance for one wavelength. Public so the hue-shift test can sweep the visible
// spectrum without duplicating the Airy formula. `under_f0` is the under-layer reflectance used
// for the film/under-layer interface.
[[nodiscard]] f32 thin_film_reflectance_wavelength(f32 thickness_nm, f32 film_ior, f32 cos_theta,
                                                   f32 under_f0, f32 wavelength_nm);

// RGB twin of the above (680/550/450 nm samples), matching the shader.
[[nodiscard]] Vec3 thin_film_reflectance_rgb(f32 thickness_nm, f32 film_ior, f32 cos_theta,
                                             const Vec3& under_f0);

// Energy bound used by the white-furnace test: diffuse * kD + Fresnel. For a white stack this
// must stay <= 1 + eps, which is the energy-conservation gate for the composite.
[[nodiscard]] f32 layered_directional_albedo(const LayeredComposite& composite, f32 cos_theta);

// Owns the per-frame std430 storage buffer contents. Index 0 is a reserved empty record so a
// material id of 0 means "single-layer PBR" in the GBuffer flags byte.
class LayeredMaterialLibrary {
public:
    LayeredMaterialLibrary();

    // Returns the 1-based material id, or 0 when the library is full or the material is empty.
    u32 add(const LayeredMaterial& material);
    // Closure form. Both overloads share the reserved id 0 and the same packed record size.
    u32 add(const material::ClosureMaterial& material);

    [[nodiscard]] u32 count() const { return static_cast<u32>(records_.size() - 1u); }
    [[nodiscard]] std::span<const LayeredMaterialGpu> records() const { return records_; }
    [[nodiscard]] const void* data() const { return records_.data(); }
    [[nodiscard]] usize bytes() const { return records_.size() * sizeof(LayeredMaterialGpu); }
    void clear();

private:
    std::vector<LayeredMaterialGpu> records_;
};

} // namespace whale::renderer
