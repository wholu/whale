#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <array>
#include <string>
#include <string_view>

namespace whale::material {

// Lamina closure authoring. A material is up to four weighted BSDF closures. The model is a
// bounded subset of a general closure tree: there is no operator graph and no horizontal mixing.
// Closures are stored in authored order and evaluated deterministically.
//
// Combine contract:
//   raw_i    = saturate(weight_i) * saturate(layer_mask_i) [* coverage_mask for i > 0]
//   scale    = min(1, 1 / sum(raw_i))                 -- never boosts
//   w_i      = raw_i * scale                          -- sum(w_i) <= 1
//   coatE    = saturate(sum over clearcoat closures of w_i * F_clearcoat)
//   non-coat w_i *= (1 - coatE)                        -- coat shadows the base
// The per-closure albedo is <= 1, so the combined directional albedo is <= 1. The exact
// equations, including Fresnel/transmission rules, are in docs/lamina-closures.md.
inline constexpr u32 kMaxClosureCount = 4;

enum class ClosureType : u32 {
    Diffuse = 0,
    Specular = 1,
    Transmission = 2,
    Clearcoat = 3,
    Custom = 4,
};

[[nodiscard]] const char* closure_type_name(ClosureType type);
[[nodiscard]] bool parse_closure_type(std::string_view name, ClosureType& out);

// One authored closure. `f0` is only read by Custom; Specular derives F0 from
// mix(0.04, base_color, metallic), Transmission and Clearcoat derive it from `ior`.
struct MaterialClosure {
    ClosureType type = ClosureType::Diffuse;
    f32 weight = 1.0f;
    Vec3 base_color{0.80f, 0.80f, 0.80f};
    f32 metallic = 0.0f;
    f32 roughness = 0.50f;
    f32 ior = 1.50f;
    Vec3 f0{0.04f, 0.04f, 0.04f};
    // World space in this lite model. Zero falls back to the geometric normal.
    Vec3 normal{0.0f, 0.0f, 0.0f};
    // Layer thickness in centimetres. Transmission uses it as an informational attenuation
    // length; the current thin-surface tint has no volumetric transport.
    f32 thickness = 0.0f;
    // Scalar layer mask, 0..1. Multiplies the authored weight.
    f32 layer_mask = 1.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
};

struct ClosureMaterial {
    u32 closure_count = 0;
    std::array<MaterialClosure, kMaxClosureCount> closures{};
    // When true the GBuffer albedo alpha multiplies the layer masks of closures 1..N.
    bool coverage_mask = false;
};

// One evaluated closure after weight normalization and clearcoat attenuation.
struct ClosureContribution {
    ClosureType type = ClosureType::Diffuse;
    // Effective multiplier applied to the closure BRDF by the lighting pass.
    f32 weight = 0.0f;
    // Weight before normalization/attenuation (diagnostics and debug views).
    f32 raw_weight = 0.0f;
    Vec3 diffuse{0.0f, 0.0f, 0.0f};
    Vec3 f0{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 roughness = 1.0f;
    f32 metallic = 0.0f;
    f32 ior = 1.50f;
    f32 transmission = 0.0f;
    f32 clearcoat = 0.0f;
    f32 thickness = 0.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
};

// Closed-form composite used by the IBL half of the deferred pass and by debug views. Direct
// lights evaluate every closure independently; these aggregates are only for ambient terms and
// reporting, and they remain within [0, 1] for the reflected channels.
struct ClosureComposite {
    u32 closure_count = 0;
    std::array<ClosureContribution, kMaxClosureCount> closures{};
    Vec3 diffuse{0.0f, 0.0f, 0.0f};
    Vec3 f0{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 roughness = 1.0f;
    f32 metallic = 0.0f;
    f32 transmission = 0.0f;
    f32 clearcoat = 0.0f;
    f32 coverage = 0.0f;
    f32 weight_sum = 0.0f;
    f32 coat_attenuation = 1.0f;
};

// Schlick Fresnel bound, identical to the one in LayeredMaterial.cpp and layered.glsl.
[[nodiscard]] f32 closure_fresnel(f32 f0, f32 cos_theta);
// F0 of a pure dielectric interface.
[[nodiscard]] f32 closure_ior_f0(f32 ior);
// F0 actually used by the closure. Custom uses the authored `f0`; every other type derives it.
[[nodiscard]] Vec3 closure_effective_f0(const MaterialClosure& closure);

// Deterministic CPU reference. The GLSL twin is `layered_closure_compose` in layered.glsl.
[[nodiscard]] ClosureComposite evaluate_closure_material(const ClosureMaterial& material,
                                                          const Vec3& geometric_normal,
                                                          const Vec3& view,
                                                          f32 coverage_mask = 1.0f);

// Sum of the per-closure directional albedo. For a valid combine this stays <= 1 + epsilon.
[[nodiscard]] f32 closure_directional_albedo(const ClosureComposite& composite, f32 cos_theta);

} // namespace whale::material
