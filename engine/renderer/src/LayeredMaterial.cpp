#include "whale/renderer/LayeredMaterial.h"

#include "whale/renderer/PbrMath.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

f32 clamp01(f32 value) {
    return std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, 1.0f);
}

Vec3 clamp01(const Vec3& value) {
    return {clamp01(value.x), clamp01(value.y), clamp01(value.z)};
}

Vec3 mix(const Vec3& a, const Vec3& b, f32 t) {
    return a + (b - a) * t;
}

f32 smoothstep(f32 edge0, f32 edge1, f32 value) {
    const f32 t = clamp01((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

f32 clamp_roughness(f32 roughness) {
    return std::clamp(std::isfinite(roughness) ? roughness : 0.5f, 0.045f, 1.0f);
}

// clamp01()/clamp_roughness() already refuse a non-finite input. These two fields feed the same
// shader terms - the anisotropic T row and the transmission F0 - and a bare std::clamp passes NaN
// straight through, because it only compares and every comparison with NaN is false, so one NaN
// lobe turned the whole composite (and the packed GPU slab) into NaN.
f32 clamp_finite(f32 value, f32 low, f32 high, f32 fallback) {
    return std::clamp(std::isfinite(value) ? value : fallback, low, high);
}

f32 fresnel_schlick_bound(f32 f0, f32 cos_theta) {
    const f32 m = std::max(1.0f - cos_theta, 0.0f);
    const f32 m2 = m * m;
    return f0 + (1.0f - f0) * (m2 * m2 * m);
}

Vec3 safe_normal(const Vec3& candidate, const Vec3& fallback) {
    const f32 squared = length_squared(candidate);
    if (!std::isfinite(squared) || squared <= 1.0e-12f) {
        return normalize(fallback);
    }
    return candidate / std::sqrt(squared);
}

Vec3 slab_diffuse(const LayeredSlab& slab) {
    return clamp01(slab.base_color);
}

Vec3 slab_f0(const LayeredSlab& slab) {
    const f32 metallic = clamp01(slab.metallic);
    // Sheen is a real Charlie lobe now; it is no longer folded into F0.
    return clamp01(mix(Vec3{0.04f, 0.04f, 0.04f}, slab_diffuse(slab), metallic));
}

f32 slab_roughness(const LayeredSlab& slab) {
    return clamp_roughness(slab.roughness);
}

// Same conversion and sentinel as pbr::clearcoat_f0() (forward) and closure_ior_f0() (closure):
// 0 / non-positive / NaN means "not authored" and keeps the literal 0.04.
f32 slab_coat_f0(const LayeredSlab& slab) {
    return pbr::clearcoat_f0(slab.coat_ior);
}

LayeredComposite empty_composite(const Vec3& normal, u32 slab_count) {
    LayeredComposite result;
    result.normal = safe_normal(normal, Vec3{0.0f, 1.0f, 0.0f});
    result.f0 = Vec3{0.0f, 0.0f, 0.0f};
    result.coverage = 0.0f;
    result.top_weight = 0.0f;
    result.under_weight = 0.0f;
    result.slab_count = slab_count;
    result.sheen = 0.0f;
    result.clearcoat = 0.0f;
    result.clearcoat_f0 = 0.04f;
    result.anisotropy = 0.0f;
    result.transmission = 0.0f;
    result.coat_normal = result.normal;
    return result;
}

// Combines the current stack with one slab. Kept in one place so the packed and unpacked CPU
// entry points (and the GLSL twin) implement exactly the same steps.
LayeredComposite composite_slab(const LayeredComposite& under, const LayeredSlab& slab, f32 coverage,
                                f32 no_v) {
    LayeredComposite result = under;
    const f32 ct = clamp01(coverage);
    const f32 cb = clamp01(under.coverage);

    const Vec3 diffuse = slab_diffuse(slab);
    const Vec3 f0 = slab_f0(slab);
    const f32 roughness = slab_roughness(slab);
    const f32 metallic = clamp01(slab.metallic);
    const Vec3 normal = safe_normal(slab.normal, under.normal);
    const f32 sheen = clamp01(slab.fuzz);
    const Vec3 sheen_tint = clamp01(slab.fuzz_color);
    const f32 sheen_roughness = clamp_roughness(slab.fuzz_roughness);
    const f32 clearcoat = clamp01(slab.clearcoat);
    const f32 clearcoat_roughness = clamp_roughness(slab.clearcoat_roughness);
    const f32 clearcoat_f0 = slab_coat_f0(slab);
    const f32 coat_normal_blend = clamp01(slab.coat_normal_blend);
    const f32 anisotropy = clamp_finite(slab.anisotropy, -1.0f, 1.0f, 0.0f);
    const f32 transmission = clamp01(slab.transmission);
    const f32 transmission_ior = clamp_finite(slab.ior, 1.0f, 3.0f, 1.50f);

    f32 wt = 0.0f;
    f32 wu = 0.0f;

    switch (slab.blend) {
    case SlabBlendMode::LinearBlend: {
        const f32 total = ct + (1.0f - ct) * cb;
        if (total < 1.0e-6f) {
            return empty_composite(under.normal, under.slab_count);
        }
        wt = ct / total;
        wu = ((1.0f - ct) * cb) / total;
        result.diffuse = clamp01(diffuse * wt + under.diffuse * wu);
        result.f0 = clamp01(f0 * wt + under.f0 * wu);
        result.metallic = clamp01(metallic * wt + under.metallic * wu);
        result.roughness = clamp_roughness(roughness * wt + under.roughness * wu);
        result.normal = safe_normal(normal * wt + under.normal * wu, under.normal);
        result.emissive = under.emissive * wu + slab.emissive * wt;
        result.coverage = total;
        result.top_weight = wt;
        result.under_weight = wu;
        break;
    }
    case SlabBlendMode::Add: {
        const f32 denominator = std::max(1.0f, ct + cb);
        wt = ct / denominator;
        wu = cb / denominator;
        result.diffuse = clamp01(diffuse * wt + under.diffuse * wu);
        result.f0 = clamp01(f0 * wt + under.f0 * wu);
        result.metallic = clamp01(metallic * wt + under.metallic * wu);
        result.roughness = clamp_roughness(roughness * wt + under.roughness * wu);
        result.normal = safe_normal(normal * wt + under.normal * wu, under.normal);
        // Additive layers contribute emission on top of the weighted reflectance.
        result.emissive = under.emissive + slab.emissive * ct;
        result.coverage = std::min(1.0f, ct + cb);
        result.top_weight = wt;
        result.under_weight = wu;
        break;
    }
    case SlabBlendMode::ThinFilm: {
        const f32 total = ct + (1.0f - ct) * cb;
        if (total < 1.0e-6f) {
            return empty_composite(under.normal, under.slab_count);
        }
        // Fade the film in over the first 20 nm. At zero thickness the stack is untouched, which
        // avoids the singular phase at d == 0 and matches the reference behaviour of a vanishing
        // film layer.
        const f32 fade = smoothstep(0.0f, 20.0f, std::max(slab.thin_film_nm, 0.0f));
        const Vec3 reflectance =
            thin_film_reflectance_rgb(slab.thin_film_nm, slab.thin_film_ior, no_v, under.f0) * fade;
        const Vec3 r = clamp01(reflectance);
        const Vec3 transmittance{1.0f - r.x, 1.0f - r.y, 1.0f - r.z};
        // Non-absorbing film with an optional absorption tint from the slab's base color.
        const Vec3 tint = clamp01(slab.base_color);
        const Vec3 film_diffuse{under.diffuse.x * transmittance.x * tint.x,
                                under.diffuse.y * transmittance.y * tint.y,
                                under.diffuse.z * transmittance.z * tint.z};
        Vec3 film_f0;
        const f32 rf0[3] = {r.x, r.y, r.z};
        const f32 tf0[3] = {transmittance.x, transmittance.y, transmittance.z};
        const f32 uf0[3] = {under.f0.x, under.f0.y, under.f0.z};
        f32 channel_f0[3]{};
        for (u32 channel = 0; channel < 3; ++channel) {
            // Sum of the direct film reflection and the multiply-reflected under-layer term.
            const f32 denominator = std::max(1.0f - rf0[channel] * uf0[channel], 1.0e-4f);
            channel_f0[channel] = clamp01(rf0[channel] + tf0[channel] * tf0[channel] *
                                                           uf0[channel] / denominator);
        }
        film_f0 = {channel_f0[0], channel_f0[1], channel_f0[2]};
        const f32 film_roughness =
            clamp_roughness(under.roughness + (roughness - under.roughness) * 0.5f);
        wt = ct / total;
        wu = ((1.0f - ct) * cb) / total;
        result.diffuse = clamp01(film_diffuse * wt + under.diffuse * wu);
        result.f0 = clamp01(film_f0 * wt + under.f0 * wu);
        result.metallic = clamp01(under.metallic * wu);
        result.roughness = clamp_roughness(film_roughness * wt + under.roughness * wu);
        result.normal = safe_normal(normal * wt + under.normal * wu, under.normal);
        result.emissive = under.emissive + slab.emissive * ct;
        result.coverage = total;
        result.top_weight = wt;
        result.under_weight = wu;
        break;
    }
    default:
        break;
    }
    // Extended lobes follow the same coverage weights as the surface attributes. This keeps a
    // partially covered coat from increasing the energy of the covered fraction.
    result.sheen = clamp01(sheen * wt + under.sheen * wu);
    result.sheen_tint = clamp01(sheen_tint * wt + under.sheen_tint * wu);
    result.sheen_roughness =
        clamp_roughness(sheen_roughness * wt + under.sheen_roughness * wu);
    result.clearcoat = clamp01(clearcoat * wt + under.clearcoat * wu);
    result.clearcoat_roughness =
        clamp_roughness(clearcoat_roughness * wt + under.clearcoat_roughness * wu);
    result.clearcoat_f0 = clamp01(clearcoat_f0 * wt + under.clearcoat_f0 * wu);
    result.coat_normal_blend = clamp01(coat_normal_blend * wt + under.coat_normal_blend * wu);
    result.coat_normal = safe_normal(normal * wt + under.coat_normal * wu, under.coat_normal);
    result.anisotropy =
        clamp_finite(anisotropy * wt + under.anisotropy * wu, -1.0f, 1.0f, 0.0f);
    result.transmission = clamp01(transmission * wt + under.transmission * wu);
    result.transmission_ior =
        clamp_finite(transmission_ior * wt + under.transmission_ior * wu, 1.0f, 3.0f, 1.50f);
    result.slab_count = std::max(result.slab_count, under.slab_count);
    return result;
}

} // namespace

f32 thin_film_reflectance_wavelength(f32 thickness_nm, f32 film_ior, f32 cos_theta,
                                     f32 under_f0, f32 wavelength_nm) {
    const f32 n2 = std::clamp(film_ior, 1.01f, 3.0f);
    const f32 cos_i = std::clamp(cos_theta, 0.0f, 1.0f);
    const f32 sin2_t = (1.0f - cos_i * cos_i) / (n2 * n2);
    const f32 cos_t = std::sqrt(std::max(1.0f - sin2_t, 0.0f));
    f32 r12 = (1.0f - n2) / (1.0f + n2);
    r12 *= r12;

    const f32 base_medium = std::clamp(under_f0, 0.0f, 0.95f);
    const f32 root = std::sqrt(base_medium);
    const f32 n3 = std::max((1.0f + root) / std::max(1.0f - root, 1.0e-4f), 1.0f);
    f32 r23 = (n2 - n3) / (n2 + n3);
    r23 *= r23;

    const f32 opd = 2.0f * n2 * std::max(thickness_nm, 0.0f) * cos_t;
    const f32 phase = 2.0f * kPi * opd / std::max(wavelength_nm, 1.0f);
    const f32 amplitude = 2.0f * std::sqrt(std::max(r12 * r23, 0.0f)) * std::cos(phase);
    const f32 denominator = std::max(1.0f + r12 * r23 + amplitude, 1.0e-6f);
    return clamp01((r12 + r23 + amplitude) / denominator);
}

Vec3 thin_film_reflectance_rgb(f32 thickness_nm, f32 film_ior, f32 cos_theta,
                               const Vec3& under_f0) {
    // Representative wavelengths: red 680 nm, green 550 nm, blue 450 nm.
    return {thin_film_reflectance_wavelength(thickness_nm, film_ior, cos_theta, under_f0.x, 680.0f),
            thin_film_reflectance_wavelength(thickness_nm, film_ior, cos_theta, under_f0.y, 550.0f),
            thin_film_reflectance_wavelength(thickness_nm, film_ior, cos_theta, under_f0.z, 450.0f)};
}

LayeredMaterialGpu pack_layered_material(u32 id, const LayeredMaterial& material) {
    LayeredMaterialGpu packed{};
    const u32 count = std::min(material.slab_count, kMaxLayeredSlabs);
    packed.header = Vec4(static_cast<f32>(count), static_cast<f32>(std::min(id, kMaxLayeredMaterialId)),
                         material.coverage_mask ? 1.0f : 0.0f, kLayeredFormSlabs);
    for (u32 index = 0; index < kMaxLayeredSlabs; ++index) {
        const LayeredSlab& slab = material.slabs[index];
        LayeredSlabGpu& gpu = packed.slabs[index];
        const Vec3 color = clamp01(slab.base_color);
        // Preserve a zero normal: both the CPU and GPU composite paths read it as "use the
        // geometric normal". Normalizing here would force every slab to +Y.
        const Vec3 normal = slab.normal;
        const Vec3 emissive = clamp01(slab.emissive);
        const Vec3 fuzz_color = clamp01(slab.fuzz_color);
        gpu.base_roughness = Vec4(color, clamp_roughness(slab.roughness));
        gpu.normal_metallic = Vec4(normal, clamp01(slab.metallic));
        gpu.emissive_thickness = Vec4(emissive, std::max(slab.thickness, 0.0f));
        gpu.coverage_ior_fuzz = Vec4(clamp01(slab.coverage), std::clamp(slab.ior, 1.0f, 3.0f),
                                     clamp01(slab.fuzz), clamp_roughness(slab.fuzz_roughness));
        gpu.fuzz_color_thin =
            Vec4(fuzz_color, std::clamp(slab.thin_film_nm, 0.0f, 2000.0f));
        gpu.thin_params = Vec4(std::clamp(slab.thin_film_ior, 1.01f, 3.0f),
                               static_cast<f32>(static_cast<u32>(slab.blend)),
                               clamp01(slab.coat_normal_blend), 0.0f);
        gpu.lobe_params = Vec4(clamp01(slab.clearcoat), clamp_roughness(slab.clearcoat_roughness),
                               clamp_finite(slab.anisotropy, -1.0f, 1.0f, 0.0f),
                               clamp01(slab.transmission));
        // Keep 0 as the explicit "not authored" sentinel; authored values are clamped to the
        // physical dielectric range so the packed record and the CPU/GPU conversion agree.
        const f32 coat_ior = slab.coat_ior > 0.0f
                                 ? std::clamp(slab.coat_ior, 1.0001f, 3.0f)
                                 : 0.0f;
        gpu.reserved = Vec4(coat_ior, 0.0f, 0.0f, 0.0f);
    }
    return packed;
}

LayeredMaterial unpack_layered_material(const LayeredMaterialGpu& packed) {
    LayeredMaterial material;
    material.slab_count =
        std::min(static_cast<u32>(std::max(packed.header.x, 0.0f) + 0.5f), kMaxLayeredSlabs);
    material.coverage_mask = packed.header.z > 0.5f;
    for (u32 index = 0; index < kMaxLayeredSlabs; ++index) {
        const LayeredSlabGpu& gpu = packed.slabs[index];
        LayeredSlab& slab = material.slabs[index];
        slab.base_color = gpu.base_roughness.xyz();
        slab.roughness = gpu.base_roughness.w;
        slab.normal = gpu.normal_metallic.xyz();
        slab.metallic = gpu.normal_metallic.w;
        slab.emissive = gpu.emissive_thickness.xyz();
        slab.thickness = gpu.emissive_thickness.w;
        slab.coverage = gpu.coverage_ior_fuzz.x;
        slab.ior = gpu.coverage_ior_fuzz.y;
        slab.fuzz = gpu.coverage_ior_fuzz.z;
        slab.fuzz_roughness = gpu.coverage_ior_fuzz.w;
        slab.fuzz_color = gpu.fuzz_color_thin.xyz();
        slab.thin_film_nm = gpu.fuzz_color_thin.w;
        slab.thin_film_ior = gpu.thin_params.x;
        slab.coat_normal_blend = clamp01(gpu.thin_params.z);
        slab.clearcoat = clamp01(gpu.lobe_params.x);
        slab.clearcoat_roughness = clamp_roughness(gpu.lobe_params.y);
        slab.anisotropy = clamp_finite(gpu.lobe_params.z, -1.0f, 1.0f, 0.0f);
        slab.transmission = clamp01(gpu.lobe_params.w);
        slab.coat_ior = gpu.reserved.x > 0.0f ? std::clamp(gpu.reserved.x, 1.0001f, 3.0f) : 0.0f;
        const u32 mode = static_cast<u32>(std::max(gpu.thin_params.y, 0.0f) + 0.5f);
        slab.blend = static_cast<SlabBlendMode>(std::min(mode, 2u));
    }
    return material;
}

LayeredMaterialGpu pack_closure_material(u32 id, const material::ClosureMaterial& material) {
    LayeredMaterialGpu packed{};
    const u32 count = std::min(material.closure_count, material::kMaxClosureCount);
    packed.header =
        Vec4(static_cast<f32>(count), static_cast<f32>(std::min(id, kMaxLayeredMaterialId)),
             material.coverage_mask ? 1.0f : 0.0f, kLayeredFormClosures);
    for (u32 index = 0; index < material::kMaxClosureCount; ++index) {
        const material::MaterialClosure& closure = material.closures[index];
        LayeredSlabGpu& gpu = packed.slabs[index];
        const f32 ior = std::clamp(std::isfinite(closure.ior) ? closure.ior : 1.5f, 1.0001f, 3.0f);
        gpu.base_roughness = Vec4(clamp01(closure.base_color), ior);
        // Preserve a zero normal: both the CPU and GPU closure paths read it as "use the
        // geometric normal".
        gpu.normal_metallic = Vec4(closure.normal, clamp01(closure.metallic));
        const f32 thickness =
            std::isfinite(closure.thickness) ? std::max(closure.thickness, 0.0f) : 0.0f;
        gpu.emissive_thickness = Vec4(clamp01(closure.emissive), thickness);
        gpu.coverage_ior_fuzz = Vec4(clamp01(closure.layer_mask), clamp01(closure.weight),
                                     static_cast<f32>(static_cast<u32>(closure.type)),
                                     clamp_roughness(closure.roughness));
        gpu.fuzz_color_thin = Vec4(clamp01(closure.f0), 0.0f);
        gpu.thin_params = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        gpu.lobe_params = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        gpu.reserved = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return packed;
}

material::ClosureMaterial unpack_closure_material(const LayeredMaterialGpu& packed) {
    material::ClosureMaterial material;
    material.closure_count =
        std::min(static_cast<u32>(std::max(packed.header.x, 0.0f) + 0.5f),
                 material::kMaxClosureCount);
    material.coverage_mask = packed.header.z > 0.5f;
    for (u32 index = 0; index < material::kMaxClosureCount; ++index) {
        const LayeredSlabGpu& gpu = packed.slabs[index];
        material::MaterialClosure& closure = material.closures[index];
        closure.base_color = gpu.base_roughness.xyz();
        closure.ior = std::clamp(gpu.base_roughness.w, 1.0001f, 3.0f);
        closure.normal = gpu.normal_metallic.xyz();
        closure.metallic = clamp01(gpu.normal_metallic.w);
        closure.emissive = gpu.emissive_thickness.xyz();
        closure.thickness = std::max(gpu.emissive_thickness.w, 0.0f);
        closure.layer_mask = clamp01(gpu.coverage_ior_fuzz.x);
        closure.weight = clamp01(gpu.coverage_ior_fuzz.y);
        const u32 type = static_cast<u32>(std::max(gpu.coverage_ior_fuzz.z, 0.0f) + 0.5f);
        closure.type = static_cast<material::ClosureType>(
            std::min(type, static_cast<u32>(material::ClosureType::Custom)));
        closure.roughness = clamp_roughness(gpu.coverage_ior_fuzz.w);
        closure.f0 = gpu.fuzz_color_thin.xyz();
    }
    return material;
}

bool layered_record_is_closure(const LayeredMaterialGpu& packed) {
    return packed.header.w > 0.5f;
}

material::ClosureComposite evaluate_closure_composite(const LayeredMaterialGpu& packed,
                                                      const Vec3& geometric_normal,
                                                      const Vec3& view, f32 coverage_mask) {
    return material::evaluate_closure_material(unpack_closure_material(packed), geometric_normal,
                                               view, coverage_mask);
}

LayeredComposite evaluate_layered_material(const LayeredMaterialGpu& packed,
                                           const Vec3& geometric_normal, const Vec3& view,
                                           f32 coverage_mask) {
    return evaluate_layered_material(unpack_layered_material(packed), geometric_normal, view,
                                     coverage_mask);
}

LayeredComposite evaluate_layered_material(const LayeredMaterial& material,
                                           const Vec3& geometric_normal, const Vec3& view,
                                           f32 coverage_mask) {
    const u32 count = std::min(material.slab_count, kMaxLayeredSlabs);
    WHALE_ASSERT(count <= kMaxLayeredSlabs, "layered slab count exceeds the packed capacity");
    if (count == 0) {
        return empty_composite(geometric_normal, 0);
    }
    const Vec3 n = safe_normal(geometric_normal, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 v = safe_normal(view, n);
    const f32 no_v = clamp01(dot(n, v));

    LayeredComposite composite;
    const LayeredSlab& bottom = material.slabs[0];
    composite.diffuse = slab_diffuse(bottom);
    composite.f0 = slab_f0(bottom);
    composite.metallic = clamp01(bottom.metallic);
    composite.roughness = slab_roughness(bottom);
    composite.normal = safe_normal(bottom.normal, n);
    composite.emissive = clamp01(bottom.emissive);
    composite.coverage = clamp01(bottom.coverage);
    composite.top_weight = 1.0f;
    composite.under_weight = 0.0f;
    composite.slab_count = 1;
    composite.sheen = clamp01(bottom.fuzz);
    composite.sheen_tint = clamp01(bottom.fuzz_color);
    composite.sheen_roughness = clamp_roughness(bottom.fuzz_roughness);
    composite.clearcoat = clamp01(bottom.clearcoat);
    composite.clearcoat_roughness = clamp_roughness(bottom.clearcoat_roughness);
    composite.clearcoat_f0 = slab_coat_f0(bottom);
    composite.coat_normal_blend = clamp01(bottom.coat_normal_blend);
    composite.coat_normal = safe_normal(bottom.normal, n);
    composite.anisotropy = clamp_finite(bottom.anisotropy, -1.0f, 1.0f, 0.0f);
    composite.transmission = clamp01(bottom.transmission);
    composite.transmission_ior = clamp_finite(bottom.ior, 1.0f, 3.0f, 1.50f);

    const f32 mask = clamp01(coverage_mask);
    for (u32 index = 1; index < count; ++index) {
        const LayeredSlab& slab = material.slabs[index];
        const f32 coverage = clamp01(slab.coverage) * mask;
        composite = composite_slab(composite, slab, coverage, no_v);
        composite.slab_count = index + 1;
        if (composite.coverage <= 0.0f) {
            break;
        }
    }
    return composite;
}

f32 layered_directional_albedo(const LayeredComposite& composite, f32 cos_theta) {
    const f32 no_v = std::clamp(cos_theta, 1.0e-4f, 1.0f);
    const f32 f[3] = {fresnel_schlick_bound(composite.f0.x, no_v),
                      fresnel_schlick_bound(composite.f0.y, no_v),
                      fresnel_schlick_bound(composite.f0.z, no_v)};
    const f32 d[3] = {composite.diffuse.x, composite.diffuse.y, composite.diffuse.z};
    const f32 kd[3] = {(1.0f - f[0]) * (1.0f - composite.metallic),
                       (1.0f - f[1]) * (1.0f - composite.metallic),
                       (1.0f - f[2]) * (1.0f - composite.metallic)};
    const f32 r[3] = {d[0] * kd[0] + f[0], d[1] * kd[1] + f[1], d[2] * kd[2] + f[2]};

    // Conservative per-lobe budget: each step is a convex mix between the previous reflectance
    // and the lobe's worst-case white-furnace albedo (1). This is the same bound reported by
    // docs/material-lobes.md and keeps the lamina gate meaningful with the new lobes enabled.
    f32 sheen = clamp01(composite.sheen) *
                std::max({composite.sheen_tint.x, composite.sheen_tint.y, composite.sheen_tint.z});
    const f32 coat = clamp01(composite.clearcoat) * fresnel_schlick_bound(composite.clearcoat_f0,
                                                                         no_v);
    const f32 n_ior = clamp_finite(composite.transmission_ior, 1.0001f, 3.0f, 1.50f);
    const f32 ior_f0 = ((n_ior - 1.0f) / (n_ior + 1.0f)) * ((n_ior - 1.0f) / (n_ior + 1.0f));
    const f32 trans = clamp01(composite.transmission) *
                      (1.0f - fresnel_schlick_bound(ior_f0, no_v));

    f32 result = 0.0f;
    for (u32 channel = 0; channel < 3; ++channel) {
        f32 value = r[channel];
        if (sheen > 0.0f) {
            value = value * (1.0f - sheen) + sheen;
        }
        if (coat > 0.0f) {
            value = value * (1.0f - coat) + coat;
        }
        if (trans > 0.0f) {
            value = value * (1.0f - trans) + trans;
        }
        result = std::max(result, value);
    }
    return result;
}

LayeredMaterialLibrary::LayeredMaterialLibrary() {
    records_.push_back(LayeredMaterialGpu{}); // Reserved id 0: single-layer PBR.
}

u32 LayeredMaterialLibrary::add(const LayeredMaterial& material) {
    if (material.slab_count == 0) {
        return 0;
    }
    const u32 id = static_cast<u32>(records_.size());
    if (id > kMaxLayeredMaterialId) {
        return 0;
    }
    WHALE_ASSERT(id <= kMaxLayeredMaterialId, "layered material id exceeds the 7-bit GBuffer id");
    records_.push_back(pack_layered_material(id, material));
    return id;
}

u32 LayeredMaterialLibrary::add(const material::ClosureMaterial& material) {
    if (material.closure_count == 0) {
        return 0;
    }
    const u32 id = static_cast<u32>(records_.size());
    if (id > kMaxLayeredMaterialId) {
        return 0;
    }
    WHALE_ASSERT(id <= kMaxLayeredMaterialId, "layered material id exceeds the 7-bit GBuffer id");
    records_.push_back(pack_closure_material(id, material));
    return id;
}

void LayeredMaterialLibrary::clear() {
    records_.clear();
    records_.push_back(LayeredMaterialGpu{});
}

} // namespace whale::renderer
