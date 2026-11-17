#ifndef WHALE_LAYERED_GLSL
#define WHALE_LAYERED_GLSL

// Lamina layered material evaluation. This is the GLSL twin of
// engine/renderer/src/LayeredMaterial.cpp; the operation order is intentionally identical so the
// CPU reference and the deferred shader agree within the parity tolerance used by the tests.
//
// The packed record layout is defined in engine/renderer/include/whale/renderer/LayeredMaterial.h.
// Callers that bind the buffer at another set/binding (the GPU parity test) define LAYERED_SET
// and LAYERED_BINDING before including this file.

#ifndef LAYERED_SET
#define LAYERED_SET 7
#endif
#ifndef LAYERED_BINDING
#define LAYERED_BINDING 0
#endif

const uint LAYERED_MAX_SLABS = 4;
const float LAYERED_PI = 3.14159265358979323846;
const uint LAYERED_BLEND_LINEAR = 0;
const uint LAYERED_BLEND_ADD = 1;
const uint LAYERED_BLEND_THIN_FILM = 2;

// header.w discriminates the two record interpretations. Both use the same 528-byte layout.
const uint LAYERED_FORM_SLABS = 0u;
const uint LAYERED_FORM_CLOSURES = 1u;
const uint LAYERED_CLOSURE_DIFFUSE = 0u;
const uint LAYERED_CLOSURE_SPECULAR = 1u;
const uint LAYERED_CLOSURE_TRANSMISSION = 2u;
const uint LAYERED_CLOSURE_CLEARCOAT = 3u;
const uint LAYERED_CLOSURE_CUSTOM = 4u;

struct LayeredSlabGpu {
    vec4 base_roughness;      // rgb base color, a roughness
    vec4 normal_metallic;     // xyz world normal, a metallic
    vec4 emissive_thickness;  // rgb emissive, a thickness (cm)
    vec4 coverage_ior_fuzz;   // x coverage, y ior, z sheen, w sheen roughness
    vec4 fuzz_color_thin;     // rgb sheen tint, a thin-film thickness (nm)
    vec4 thin_params;         // x thin-film ior, y blend mode, z coat normal blend, w reserved
    vec4 lobe_params;         // x clearcoat, y clearcoat roughness, z anisotropy, w transmission
    vec4 reserved;            // x coat ior (0 = not authored), yzw reserved
};

struct LayeredMaterialGpu {
    vec4 header; // x slab count, y material id, z coverage-mask flag, w reserved
    LayeredSlabGpu slabs[LAYERED_MAX_SLABS];
};

layout(set = LAYERED_SET, binding = LAYERED_BINDING, std430) readonly buffer LayeredMaterialBuffer {
    LayeredMaterialGpu materials[];
} layered_materials;

struct LayeredStack {
    vec3 diffuse;
    vec3 f0;
    vec3 emissive;
    vec3 normal;
    float roughness;
    float metallic;
    float coverage;
    float top_weight;
    float under_weight;
    uint slab_count;
    // Extended BSDF lobes, blended with the same coverage weights as the surface attributes.
    vec3 sheen_tint;
    vec3 coat_normal;
    float sheen;
    float sheen_roughness;
    float clearcoat;
    float clearcoat_roughness;
    float clearcoat_f0;
    float coat_normal_blend;
    float anisotropy;
    float transmission;
    float transmission_ior;
};

float layered_clamp01(float value) {
    return clamp(value, 0.0, 1.0);
}

vec3 layered_clamp01(vec3 value) {
    return clamp(value, vec3(0.0), vec3(1.0));
}

vec3 layered_mix(vec3 a, vec3 b, float t) {
    return a + (b - a) * t;
}

float layered_smoothstep(float edge0, float edge1, float value) {
    float t = layered_clamp01((value - edge0) / (edge1 - edge0));
    return t * t * (3.0 - 2.0 * t);
}

float layered_clamp_roughness(float roughness) {
    return clamp(roughness, 0.045, 1.0);
}

vec3 layered_safe_normal(vec3 candidate, vec3 fallback) {
    float squared = dot(candidate, candidate);
    if (squared <= 1.0e-12) {
        return normalize(fallback);
    }
    return candidate * inversesqrt(squared);
}

vec3 layered_slab_diffuse(LayeredSlabGpu slab) {
    return layered_clamp01(slab.base_roughness.rgb);
}

vec3 layered_slab_f0(LayeredSlabGpu slab) {
    float metallic = layered_clamp01(slab.normal_metallic.a);
    // Sheen is a real Charlie lobe now; it is no longer folded into F0.
    return layered_clamp01(layered_mix(vec3(0.04), layered_slab_diffuse(slab), metallic));
}

// Dielectric coat F0 from an authored IOR. Same conversion as lobe.glsl
// lobe_clearcoat_f0() / ClosureModel.cpp closure_ior_f0(), and the CPU slab_coat_f0():
//   F0 = ((ior - 1) / (ior + 1))^2
// The 0 sentinel means "not authored" and keeps the exact pre-lane 0.04 for byte-identical
// captures. See resources/WickedEngine/WickedEngine/shaders/brdf.hlsli:79-82 (iorToF0).
float layered_clearcoat_f0(float ior) {
    if (!(ior > 0.0)) {
        return 0.04;
    }
    float n = clamp(ior, 1.0001, 3.0);
    float r = (n - 1.0) / (n + 1.0);
    return r * r;
}

float layered_slab_coat_f0(LayeredSlabGpu slab) {
    return layered_clearcoat_f0(slab.reserved.x);
}

float layered_slab_roughness(LayeredSlabGpu slab) {
    return layered_clamp_roughness(slab.base_roughness.a);
}

// Airy reflectance of a lossless film between air and an effective dielectric under-layer.
float layered_thin_film_wavelength(float thickness_nm, float film_ior, float cos_theta,
                                   float under_f0, float wavelength_nm) {
    float n2 = clamp(film_ior, 1.01, 3.0);
    float cos_i = clamp(cos_theta, 0.0, 1.0);
    float sin2_t = (1.0 - cos_i * cos_i) / (n2 * n2);
    float cos_t = sqrt(max(1.0 - sin2_t, 0.0));
    float r12 = (1.0 - n2) / (1.0 + n2);
    r12 *= r12;

    float base_medium = clamp(under_f0, 0.0, 0.95);
    float root = sqrt(base_medium);
    float n3 = max((1.0 + root) / max(1.0 - root, 1.0e-4), 1.0);
    float r23 = (n2 - n3) / (n2 + n3);
    r23 *= r23;

    float opd = 2.0 * n2 * max(thickness_nm, 0.0) * cos_t;
    float phase = 2.0 * LAYERED_PI * opd / max(wavelength_nm, 1.0);
    float amplitude = 2.0 * sqrt(max(r12 * r23, 0.0)) * cos(phase);
    float denominator = max(1.0 + r12 * r23 + amplitude, 1.0e-6);
    return layered_clamp01((r12 + r23 + amplitude) / denominator);
}

vec3 layered_thin_film_rgb(float thickness_nm, float film_ior, float cos_theta, vec3 under_f0) {
    return vec3(layered_thin_film_wavelength(thickness_nm, film_ior, cos_theta, under_f0.r, 680.0),
                layered_thin_film_wavelength(thickness_nm, film_ior, cos_theta, under_f0.g, 550.0),
                layered_thin_film_wavelength(thickness_nm, film_ior, cos_theta, under_f0.b, 450.0));
}

LayeredStack layered_empty_stack(vec3 normal, uint slab_count) {
    LayeredStack result;
    result.diffuse = vec3(0.0);
    result.f0 = vec3(0.0);
    result.emissive = vec3(0.0);
    result.normal = layered_safe_normal(normal, vec3(0.0, 1.0, 0.0));
    result.roughness = 1.0;
    result.metallic = 0.0;
    result.coverage = 0.0;
    result.top_weight = 0.0;
    result.under_weight = 0.0;
    result.slab_count = slab_count;
    result.sheen_tint = vec3(1.0);
    result.coat_normal = result.normal;
    result.sheen = 0.0;
    result.sheen_roughness = 0.5;
    result.clearcoat = 0.0;
    result.clearcoat_roughness = 0.1;
    result.clearcoat_f0 = 0.04;
    result.coat_normal_blend = 0.0;
    result.anisotropy = 0.0;
    result.transmission = 0.0;
    result.transmission_ior = 1.5;
    return result;
}

LayeredStack layered_composite_slab(LayeredStack under, LayeredSlabGpu slab, float coverage,
                                    float no_v) {
    LayeredStack result = under;
    float ct = layered_clamp01(coverage);
    float cb = layered_clamp01(under.coverage);

    vec3 diffuse = layered_slab_diffuse(slab);
    vec3 f0 = layered_slab_f0(slab);
    float roughness = layered_slab_roughness(slab);
    float metallic = layered_clamp01(slab.normal_metallic.a);
    vec3 normal = layered_safe_normal(slab.normal_metallic.xyz, under.normal);
    uint mode = uint(max(slab.thin_params.y, 0.0) + 0.5);

    float sheen = layered_clamp01(slab.coverage_ior_fuzz.z);
    vec3 sheen_tint = layered_clamp01(slab.fuzz_color_thin.rgb);
    float sheen_roughness = layered_clamp_roughness(slab.coverage_ior_fuzz.w);
    float clearcoat = layered_clamp01(slab.lobe_params.x);
    float clearcoat_roughness = layered_clamp_roughness(slab.lobe_params.y);
    float clearcoat_f0 = layered_slab_coat_f0(slab);
    float anisotropy = clamp(slab.lobe_params.z, -1.0, 1.0);
    float transmission = layered_clamp01(slab.lobe_params.w);
    float coat_normal_blend = layered_clamp01(slab.thin_params.z);
    float transmission_ior = clamp(slab.coverage_ior_fuzz.y, 1.0, 3.0);
    float wt = 0.0;
    float wu = 0.0;

    if (mode == LAYERED_BLEND_LINEAR) {
        float total = ct + (1.0 - ct) * cb;
        if (total < 1.0e-6) {
            return layered_empty_stack(under.normal, under.slab_count);
        }
        wt = ct / total;
        wu = ((1.0 - ct) * cb) / total;
        result.diffuse = layered_clamp01(diffuse * wt + under.diffuse * wu);
        result.f0 = layered_clamp01(f0 * wt + under.f0 * wu);
        result.metallic = layered_clamp01(metallic * wt + under.metallic * wu);
        result.roughness = layered_clamp_roughness(roughness * wt + under.roughness * wu);
        result.normal = layered_safe_normal(normal * wt + under.normal * wu, under.normal);
        result.emissive = under.emissive * wu + slab.emissive_thickness.rgb * wt;
        result.coverage = total;
        result.top_weight = wt;
        result.under_weight = wu;
    } else if (mode == LAYERED_BLEND_ADD) {
        float denominator = max(1.0, ct + cb);
        wt = ct / denominator;
        wu = cb / denominator;
        result.diffuse = layered_clamp01(diffuse * wt + under.diffuse * wu);
        result.f0 = layered_clamp01(f0 * wt + under.f0 * wu);
        result.metallic = layered_clamp01(metallic * wt + under.metallic * wu);
        result.roughness = layered_clamp_roughness(roughness * wt + under.roughness * wu);
        result.normal = layered_safe_normal(normal * wt + under.normal * wu, under.normal);
        result.emissive = under.emissive + slab.emissive_thickness.rgb * ct;
        result.coverage = min(1.0, ct + cb);
        result.top_weight = wt;
        result.under_weight = wu;
    } else if (mode == LAYERED_BLEND_THIN_FILM) {
        float total = ct + (1.0 - ct) * cb;
        if (total < 1.0e-6) {
            return layered_empty_stack(under.normal, under.slab_count);
        }
        float fade = layered_smoothstep(0.0, 20.0, max(slab.fuzz_color_thin.a, 0.0));
        vec3 reflectance = layered_thin_film_rgb(slab.fuzz_color_thin.a, slab.thin_params.x, no_v,
                                                 under.f0) *
                           fade;
        vec3 r = layered_clamp01(reflectance);
        vec3 transmittance = vec3(1.0) - r;
        vec3 tint = layered_clamp01(slab.base_roughness.rgb);
        vec3 film_diffuse = under.diffuse * transmittance * tint;
        vec3 film_f0;
        float denom_r = max(1.0 - r.r * under.f0.r, 1.0e-4);
        float denom_g = max(1.0 - r.g * under.f0.g, 1.0e-4);
        float denom_b = max(1.0 - r.b * under.f0.b, 1.0e-4);
        film_f0.r = layered_clamp01(r.r + transmittance.r * transmittance.r * under.f0.r / denom_r);
        film_f0.g = layered_clamp01(r.g + transmittance.g * transmittance.g * under.f0.g / denom_g);
        film_f0.b = layered_clamp01(r.b + transmittance.b * transmittance.b * under.f0.b / denom_b);
        float film_roughness =
            layered_clamp_roughness(under.roughness + (roughness - under.roughness) * 0.5);
        wt = ct / total;
        wu = ((1.0 - ct) * cb) / total;
        result.diffuse = layered_clamp01(film_diffuse * wt + under.diffuse * wu);
        result.f0 = layered_clamp01(film_f0 * wt + under.f0 * wu);
        result.metallic = layered_clamp01(under.metallic * wu);
        result.roughness = layered_clamp_roughness(film_roughness * wt + under.roughness * wu);
        result.normal = layered_safe_normal(normal * wt + under.normal * wu, under.normal);
        result.emissive = under.emissive + slab.emissive_thickness.rgb * ct;
        result.coverage = total;
        result.top_weight = wt;
        result.under_weight = wu;
    }
    result.sheen = layered_clamp01(sheen * wt + under.sheen * wu);
    result.sheen_tint = layered_clamp01(sheen_tint * wt + under.sheen_tint * wu);
    result.sheen_roughness =
        layered_clamp_roughness(sheen_roughness * wt + under.sheen_roughness * wu);
    result.clearcoat = layered_clamp01(clearcoat * wt + under.clearcoat * wu);
    result.clearcoat_roughness =
        layered_clamp_roughness(clearcoat_roughness * wt + under.clearcoat_roughness * wu);
    result.clearcoat_f0 = layered_clamp01(clearcoat_f0 * wt + under.clearcoat_f0 * wu);
    result.coat_normal_blend =
        layered_clamp01(coat_normal_blend * wt + under.coat_normal_blend * wu);
    result.coat_normal = layered_safe_normal(normal * wt + under.coat_normal * wu,
                                             under.coat_normal);
    result.anisotropy = clamp(anisotropy * wt + under.anisotropy * wu, -1.0, 1.0);
    result.transmission = layered_clamp01(transmission * wt + under.transmission * wu);
    result.transmission_ior =
        clamp(transmission_ior * wt + under.transmission_ior * wu, 1.0, 3.0);
    result.slab_count = max(result.slab_count, under.slab_count);
    return result;
}

// Evaluates the stack for material `id` (1..127) and one view direction. `coverage_mask`
// multiplies the coverage of slabs 1..N; pass the GBuffer albedo alpha when the record's header
// mask flag is set, otherwise 1.0.
LayeredStack layered_compose(uint id, vec3 geometric_normal, vec3 view, float coverage_mask) {
    if (id == 0u || id > 127u) {
        return layered_empty_stack(geometric_normal, 0u);
    }
    LayeredMaterialGpu material = layered_materials.materials[id];
    uint count = uint(clamp(material.header.x, 0.0, float(LAYERED_MAX_SLABS)) + 0.5);
    if (count == 0u) {
        return layered_empty_stack(geometric_normal, 0u);
    }

    vec3 n = layered_safe_normal(geometric_normal, vec3(0.0, 1.0, 0.0));
    vec3 v = layered_safe_normal(view, n);
    float no_v = layered_clamp01(dot(n, v));
    float mask = layered_clamp01(coverage_mask);

    LayeredStack composite;
    LayeredSlabGpu bottom = material.slabs[0];
    composite.diffuse = layered_slab_diffuse(bottom);
    composite.f0 = layered_slab_f0(bottom);
    composite.metallic = layered_clamp01(bottom.normal_metallic.a);
    composite.roughness = layered_slab_roughness(bottom);
    composite.normal = layered_safe_normal(bottom.normal_metallic.xyz, n);
    composite.emissive = layered_clamp01(bottom.emissive_thickness.rgb);
    composite.coverage = layered_clamp01(bottom.coverage_ior_fuzz.x);
    composite.top_weight = 1.0;
    composite.under_weight = 0.0;
    composite.slab_count = 1u;
    composite.sheen = layered_clamp01(bottom.coverage_ior_fuzz.z);
    composite.sheen_tint = layered_clamp01(bottom.fuzz_color_thin.rgb);
    composite.sheen_roughness = layered_clamp_roughness(bottom.coverage_ior_fuzz.w);
    composite.clearcoat = layered_clamp01(bottom.lobe_params.x);
    composite.clearcoat_roughness = layered_clamp_roughness(bottom.lobe_params.y);
    composite.clearcoat_f0 = layered_slab_coat_f0(bottom);
    composite.anisotropy = clamp(bottom.lobe_params.z, -1.0, 1.0);
    composite.transmission = layered_clamp01(bottom.lobe_params.w);
    composite.transmission_ior = clamp(bottom.coverage_ior_fuzz.y, 1.0, 3.0);
    composite.coat_normal_blend = layered_clamp01(bottom.thin_params.z);
    composite.coat_normal = layered_safe_normal(bottom.normal_metallic.xyz, n);

    for (uint index = 1u; index < count; ++index) {
        LayeredSlabGpu slab = material.slabs[index];
        float coverage = layered_clamp01(slab.coverage_ior_fuzz.x) * mask;
        composite = layered_composite_slab(composite, slab, coverage, no_v);
        composite.slab_count = index + 1u;
        if (composite.coverage <= 0.0) {
            break;
        }
    }
    return composite;
}

// ---------------------------------------------------------------------------------------------
// Closure form (header.w == LAYERED_FORM_CLOSURES). The CPU twin is
// material::evaluate_closure_material in engine/material/src/ClosureModel.cpp. Combine contract:
// raw weights are capped to 1, scaled down only when the authored sum over-subscribes, and the
// clearcoat energy attenuates every non-coat closure. See docs/lamina-closures.md.

float layered_closure_fresnel(float f0, float cos_theta) {
    float m = max(1.0 - layered_clamp01(cos_theta), 0.0);
    float m2 = m * m;
    return layered_clamp01(f0 + (1.0 - f0) * (m2 * m2 * m));
}

float layered_closure_ior_f0(float ior) {
    float n = clamp(ior, 1.0001, 3.0);
    float r = (n - 1.0) / (n + 1.0);
    return layered_clamp01(r * r);
}

vec3 layered_closure_effective_f0(uint type, vec3 base_color, float metallic, float ior,
                                  vec3 authored_f0) {
    if (type == LAYERED_CLOSURE_SPECULAR) {
        float m = layered_clamp01(metallic);
        return layered_clamp01(layered_mix(vec3(0.04), layered_clamp01(base_color), m));
    }
    if (type == LAYERED_CLOSURE_TRANSMISSION || type == LAYERED_CLOSURE_CLEARCOAT) {
        float f = layered_closure_ior_f0(ior);
        return vec3(f);
    }
    if (type == LAYERED_CLOSURE_CUSTOM) {
        return layered_clamp01(authored_f0);
    }
    return vec3(0.0);
}

struct ClosureLobe {
    uint type;
    float weight;
    float raw_weight;
    vec3 diffuse;
    vec3 f0;
    vec3 normal;
    float roughness;
    float metallic;
    float ior;
    float transmission;
    float clearcoat;
    float thickness;
    vec3 emissive;
};

struct ClosureStack {
    uint closure_count;
    ClosureLobe lobes[LAYERED_MAX_SLABS];
    vec3 diffuse;
    vec3 f0;
    vec3 normal;
    vec3 emissive;
    float roughness;
    float metallic;
    float transmission;
    float clearcoat;
    float coverage;
    float weight_sum;
    float coat_attenuation;
};

ClosureStack layered_closure_empty(vec3 normal) {
    ClosureStack result;
    result.closure_count = 0u;
    result.diffuse = vec3(0.0);
    result.f0 = vec3(0.0);
    result.normal = layered_safe_normal(normal, vec3(0.0, 1.0, 0.0));
    result.emissive = vec3(0.0);
    result.roughness = 1.0;
    result.metallic = 0.0;
    result.transmission = 0.0;
    result.clearcoat = 0.0;
    result.coverage = 0.0;
    result.weight_sum = 0.0;
    result.coat_attenuation = 1.0;
    for (uint index = 0u; index < LAYERED_MAX_SLABS; ++index) {
        result.lobes[index].type = LAYERED_CLOSURE_DIFFUSE;
        result.lobes[index].weight = 0.0;
        result.lobes[index].raw_weight = 0.0;
        result.lobes[index].diffuse = vec3(0.0);
        result.lobes[index].f0 = vec3(0.0);
        result.lobes[index].normal = result.normal;
        result.lobes[index].roughness = 1.0;
        result.lobes[index].metallic = 0.0;
        result.lobes[index].ior = 1.5;
        result.lobes[index].transmission = 0.0;
        result.lobes[index].clearcoat = 0.0;
        result.lobes[index].thickness = 0.0;
        result.lobes[index].emissive = vec3(0.0);
    }
    return result;
}

ClosureStack layered_closure_compose(uint id, vec3 geometric_normal, vec3 view,
                                     float coverage_mask) {
    if (id == 0u || id > 127u) {
        return layered_closure_empty(geometric_normal);
    }
    LayeredMaterialGpu material = layered_materials.materials[id];
    uint count = uint(clamp(material.header.x, 0.0, float(LAYERED_MAX_SLABS)) + 0.5);
    if (count == 0u) {
        return layered_closure_empty(geometric_normal);
    }

    vec3 n = layered_safe_normal(geometric_normal, vec3(0.0, 1.0, 0.0));
    vec3 v = layered_safe_normal(view, n);
    float no_v = layered_clamp01(dot(n, v));
    float mask = layered_clamp01(coverage_mask);
    bool masked = material.header.z > 0.5;

    float raw[LAYERED_MAX_SLABS];
    float raw_total = 0.0;
    for (uint index = 0u; index < count; ++index) {
        LayeredSlabGpu slab = material.slabs[index];
        float value = layered_clamp01(slab.coverage_ior_fuzz.y) *
                      layered_clamp01(slab.coverage_ior_fuzz.x);
        if (masked && index > 0u) {
            value *= mask;
        }
        raw[index] = value;
        raw_total += value;
    }
    float scale = raw_total > 1.0 ? 1.0 / raw_total : 1.0;

    float weights[LAYERED_MAX_SLABS];
    for (uint index = 0u; index < count; ++index) {
        weights[index] = raw[index] * scale;
    }

    float coat_energy = 0.0;
    for (uint index = 0u; index < count; ++index) {
        LayeredSlabGpu slab = material.slabs[index];
        uint type = uint(clamp(slab.coverage_ior_fuzz.z, 0.0, 4.0) + 0.5);
        if (type != LAYERED_CLOSURE_CLEARCOAT) {
            continue;
        }
        float ior = clamp(slab.base_roughness.a, 1.0001, 3.0);
        vec3 f0 = layered_closure_effective_f0(type, slab.base_roughness.rgb,
                                               slab.normal_metallic.a, ior,
                                               slab.fuzz_color_thin.rgb);
        coat_energy += weights[index] *
                       max(layered_closure_fresnel(f0.r, no_v),
                           max(layered_closure_fresnel(f0.g, no_v),
                               layered_closure_fresnel(f0.b, no_v)));
    }
    coat_energy = layered_clamp01(coat_energy);
    float attenuation = 1.0 - coat_energy;

    ClosureStack result = layered_closure_empty(n);
    result.closure_count = count;
    result.coverage = min(1.0, raw_total);
    result.weight_sum = min(1.0, raw_total);
    result.coat_attenuation = attenuation;
    float roughness_sum = 0.0;
    float roughness_weight = 0.0;
    float metallic_total = 0.0;

    for (uint index = 0u; index < count; ++index) {
        LayeredSlabGpu slab = material.slabs[index];
        ClosureLobe lobe;
        lobe.type = uint(clamp(slab.coverage_ior_fuzz.z, 0.0, 4.0) + 0.5);
        lobe.raw_weight = raw[index];
        lobe.diffuse = layered_clamp01(slab.base_roughness.rgb);
        lobe.normal = layered_safe_normal(slab.normal_metallic.xyz, n);
        lobe.roughness = layered_clamp_roughness(slab.coverage_ior_fuzz.w);
        lobe.metallic = layered_clamp01(slab.normal_metallic.a);
        lobe.ior = clamp(slab.base_roughness.a, 1.0001, 3.0);
        lobe.thickness = max(slab.emissive_thickness.a, 0.0);
        lobe.emissive = layered_clamp01(slab.emissive_thickness.rgb);
        lobe.f0 = layered_closure_effective_f0(lobe.type, lobe.diffuse, lobe.metallic, lobe.ior,
                                               slab.fuzz_color_thin.rgb);
        lobe.transmission = 0.0;
        lobe.clearcoat = 0.0;
        if (lobe.type == LAYERED_CLOSURE_TRANSMISSION) {
            lobe.transmission = 1.0;
            lobe.weight = weights[index] * attenuation;
        } else if (lobe.type == LAYERED_CLOSURE_CLEARCOAT) {
            lobe.clearcoat = 1.0;
            lobe.weight = weights[index];
        } else {
            lobe.weight = weights[index] * attenuation;
        }
        result.lobes[index] = lobe;

        if (lobe.type == LAYERED_CLOSURE_DIFFUSE || lobe.type == LAYERED_CLOSURE_TRANSMISSION) {
            result.diffuse += lobe.diffuse * lobe.weight;
        }
        if (lobe.type == LAYERED_CLOSURE_SPECULAR || lobe.type == LAYERED_CLOSURE_CUSTOM ||
            lobe.type == LAYERED_CLOSURE_CLEARCOAT) {
            result.f0 += lobe.f0 * lobe.weight;
        }
        if (lobe.type == LAYERED_CLOSURE_TRANSMISSION) {
            result.transmission += lobe.weight;
        }
        if (lobe.type == LAYERED_CLOSURE_CLEARCOAT) {
            result.clearcoat += lobe.weight;
        }
        if (lobe.weight > 0.0) {
            roughness_sum += lobe.roughness * lobe.weight;
            roughness_weight += lobe.weight;
        }
        if (lobe.type == LAYERED_CLOSURE_SPECULAR || lobe.type == LAYERED_CLOSURE_CUSTOM) {
            metallic_total += lobe.weight;
        }
        result.emissive += lobe.emissive * lobe.weight;
        result.normal += lobe.normal * lobe.weight;
    }

    result.normal = layered_safe_normal(result.normal, n);
    result.diffuse = layered_clamp01(result.diffuse);
    result.f0 = layered_clamp01(result.f0);
    result.emissive = layered_clamp01(result.emissive);
    result.transmission = layered_clamp01(result.transmission);
    result.clearcoat = layered_clamp01(result.clearcoat);
    result.metallic = layered_clamp01(metallic_total);
    result.roughness = roughness_weight > 0.0
                           ? layered_clamp_roughness(roughness_sum / roughness_weight)
                           : 1.0;
    return result;
}

#endif

