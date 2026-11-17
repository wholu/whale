#include "whale/material/ClosureModel.h"

#include <algorithm>
#include <cmath>

namespace whale::material {
namespace {

f32 finite_or(f32 value, f32 fallback) {
    return std::isfinite(value) ? value : fallback;
}

f32 clamp01(f32 value) {
    return std::clamp(finite_or(value, 0.0f), 0.0f, 1.0f);
}

Vec3 clamp01(const Vec3& value) {
    return {clamp01(value.x), clamp01(value.y), clamp01(value.z)};
}

f32 clamp_roughness(f32 roughness) {
    return std::clamp(finite_or(roughness, 0.5f), 0.045f, 1.0f);
}

f32 nonnegative(f32 value) {
    return std::max(finite_or(value, 0.0f), 0.0f);
}

Vec3 safe_normal(const Vec3& candidate, const Vec3& fallback) {
    const f32 squared = length_squared(candidate);
    if (!std::isfinite(squared) || squared <= 1.0e-12f) {
        return normalize(fallback);
    }
    return candidate / std::sqrt(squared);
}

f32 max_component(const Vec3& value) {
    return std::max({value.x, value.y, value.z});
}

ClosureComposite empty_composite(const Vec3& normal) {
    ClosureComposite composite;
    composite.normal = safe_normal(normal, Vec3{0.0f, 1.0f, 0.0f});
    composite.closures[0].normal = composite.normal;
    return composite;
}

} // namespace

const char* closure_type_name(ClosureType type) {
    switch (type) {
    case ClosureType::Diffuse: return "diffuse";
    case ClosureType::Specular: return "specular";
    case ClosureType::Transmission: return "transmission";
    case ClosureType::Clearcoat: return "clearcoat";
    case ClosureType::Custom: return "custom";
    }
    return "diffuse";
}

bool parse_closure_type(std::string_view name, ClosureType& out) {
    if (name == "diffuse") {
        out = ClosureType::Diffuse;
    } else if (name == "specular") {
        out = ClosureType::Specular;
    } else if (name == "transmission") {
        out = ClosureType::Transmission;
    } else if (name == "clearcoat") {
        out = ClosureType::Clearcoat;
    } else if (name == "custom") {
        out = ClosureType::Custom;
    } else {
        return false;
    }
    return true;
}

f32 closure_fresnel(f32 f0, f32 cos_theta) {
    const f32 m = std::max(1.0f - clamp01(cos_theta), 0.0f);
    const f32 m2 = m * m;
    return clamp01(f0 + (1.0f - f0) * (m2 * m2 * m));
}

f32 closure_ior_f0(f32 ior) {
    const f32 n = std::clamp(finite_or(ior, 1.5f), 1.0001f, 3.0f);
    const f32 r = (n - 1.0f) / (n + 1.0f);
    return clamp01(r * r);
}

Vec3 closure_effective_f0(const MaterialClosure& closure) {
    switch (closure.type) {
    case ClosureType::Diffuse:
        return {0.0f, 0.0f, 0.0f};
    case ClosureType::Specular: {
        const f32 metallic = clamp01(closure.metallic);
        return clamp01(Vec3{0.04f, 0.04f, 0.04f} +
                       (clamp01(closure.base_color) - Vec3{0.04f, 0.04f, 0.04f}) * metallic);
    }
    case ClosureType::Transmission:
    case ClosureType::Clearcoat: {
        const f32 f = closure_ior_f0(closure.ior);
        return {f, f, f};
    }
    case ClosureType::Custom:
        // The authored F0 is authoritative for a custom lobe. It is still clamped to a
        // physically meaningful reflectance.
        return clamp01(closure.f0);
    }
    return {0.0f, 0.0f, 0.0f};
}

ClosureComposite evaluate_closure_material(const ClosureMaterial& material,
                                           const Vec3& geometric_normal, const Vec3& view,
                                           f32 coverage_mask) {
    const u32 count = std::min(material.closure_count, kMaxClosureCount);
    if (count == 0) {
        return empty_composite(geometric_normal);
    }

    const Vec3 n = safe_normal(geometric_normal, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 v = safe_normal(view, n);
    const f32 no_v = clamp01(dot(n, v));
    const f32 mask = clamp01(coverage_mask);

    std::array<f32, kMaxClosureCount> raw{};
    f32 raw_total = 0.0f;
    for (u32 index = 0; index < count; ++index) {
        const MaterialClosure& closure = material.closures[index];
        f32 value = clamp01(closure.weight) * clamp01(closure.layer_mask);
        if (material.coverage_mask && index > 0) {
            value *= mask;
        }
        raw[index] = value;
        raw_total += value;
    }
    // Normalize only when the authored stack over-subscribes. An under-unity stack keeps its
    // authored energy rather than being boosted to 1.
    const f32 scale = raw_total > 1.0f ? 1.0f / raw_total : 1.0f;

    std::array<f32, kMaxClosureCount> weights{};
    for (u32 index = 0; index < count; ++index) {
        weights[index] = raw[index] * scale;
    }

    f32 coat_energy = 0.0f;
    for (u32 index = 0; index < count; ++index) {
        if (material.closures[index].type != ClosureType::Clearcoat) {
            continue;
        }
        const Vec3 f0 = closure_effective_f0(material.closures[index]);
        coat_energy += weights[index] *
                       std::max({closure_fresnel(f0.x, no_v), closure_fresnel(f0.y, no_v),
                                 closure_fresnel(f0.z, no_v)});
    }
    coat_energy = clamp01(coat_energy);
    const f32 attenuation = 1.0f - coat_energy;

    ClosureComposite composite = empty_composite(n);
    composite.closure_count = count;
    composite.coverage = std::min(1.0f, raw_total);
    composite.weight_sum = std::min(1.0f, raw_total);
    composite.coat_attenuation = attenuation;

    f32 roughness_sum = 0.0f;
    f32 roughness_weight = 0.0f;

    for (u32 index = 0; index < count; ++index) {
        const MaterialClosure& closure = material.closures[index];
        ClosureContribution& out = composite.closures[index];
        out.type = closure.type;
        out.raw_weight = raw[index];
        out.diffuse = clamp01(closure.base_color);
        out.normal = safe_normal(closure.normal, n);
        out.roughness = clamp_roughness(closure.roughness);
        out.metallic = clamp01(closure.metallic);
        out.ior = std::clamp(finite_or(closure.ior, 1.5f), 1.0001f, 3.0f);
        out.thickness = nonnegative(closure.thickness);
        out.emissive = clamp01(closure.emissive);
        out.f0 = closure_effective_f0(closure);

        switch (closure.type) {
        case ClosureType::Diffuse:
            out.transmission = 0.0f;
            out.clearcoat = 0.0f;
            out.weight = weights[index] * attenuation;
            break;
        case ClosureType::Specular:
        case ClosureType::Custom:
            out.transmission = 0.0f;
            out.clearcoat = 0.0f;
            out.weight = weights[index] * attenuation;
            break;
        case ClosureType::Transmission:
            out.transmission = 1.0f;
            out.clearcoat = 0.0f;
            out.weight = weights[index] * attenuation;
            break;
        case ClosureType::Clearcoat:
            out.transmission = 0.0f;
            out.clearcoat = 1.0f;
            out.weight = weights[index];
            break;
        }

        // Aggregates drive the ambient/IBL half and the debug views. Direct lighting uses the
        // per-closure records above.
        if (closure.type == ClosureType::Diffuse || closure.type == ClosureType::Transmission) {
            composite.diffuse += out.diffuse * out.weight;
        }
        if (closure.type == ClosureType::Specular || closure.type == ClosureType::Custom ||
            closure.type == ClosureType::Clearcoat) {
            composite.f0 += out.f0 * out.weight;
        }
        if (closure.type == ClosureType::Transmission) {
            composite.transmission += out.weight;
        }
        if (closure.type == ClosureType::Clearcoat) {
            composite.clearcoat += out.weight;
        }
        if (out.weight > 0.0f) {
            roughness_sum += out.roughness * out.weight;
            roughness_weight += out.weight;
        }
        composite.emissive += out.emissive * out.weight;
        composite.normal += out.normal * out.weight;
    }

    composite.normal = safe_normal(composite.normal, n);
    composite.diffuse = clamp01(composite.diffuse);
    composite.f0 = clamp01(composite.f0);
    composite.emissive = clamp01(composite.emissive);
    composite.transmission = clamp01(composite.transmission);
    composite.clearcoat = clamp01(composite.clearcoat);
    composite.roughness =
        roughness_weight > 0.0f ? clamp_roughness(roughness_sum / roughness_weight) : 1.0f;

    // Aggregate metallic is the fraction of energy allocated to a conductor-like closure. The
    // deferred IBL path uses it to choose the split-sum diffuse/specular weight.
    f32 metallic = 0.0f;
    for (u32 index = 0; index < count; ++index) {
        const ClosureContribution& out = composite.closures[index];
        if (out.type == ClosureType::Specular || out.type == ClosureType::Custom) {
            metallic += out.weight;
        }
    }
    composite.metallic = clamp01(metallic);
    return composite;
}

f32 closure_directional_albedo(const ClosureComposite& composite, f32 cos_theta) {
    const f32 no_v = std::clamp(finite_or(cos_theta, 1.0e-4f), 1.0e-4f, 1.0f);
    f32 total = 0.0f;
    for (u32 index = 0; index < composite.closure_count; ++index) {
        const ClosureContribution& closure = composite.closures[index];
        if (closure.weight <= 0.0f) {
            continue;
        }
        f32 albedo = 0.0f;
        switch (closure.type) {
        case ClosureType::Diffuse:
            albedo = max_component(clamp01(closure.diffuse));
            break;
        case ClosureType::Specular:
        case ClosureType::Clearcoat:
        case ClosureType::Custom:
            albedo = std::max({closure_fresnel(closure.f0.x, no_v),
                               closure_fresnel(closure.f0.y, no_v),
                               closure_fresnel(closure.f0.z, no_v)});
            break;
        case ClosureType::Transmission:
            // The dielectric interface reflects F and transmits 1 - F; the transmission lobe's
            // tint is clamped, so the worst case is exactly the closure weight.
            albedo = 1.0f;
            break;
        }
        total += closure.weight * albedo;
    }
    return total;
}

} // namespace whale::material
