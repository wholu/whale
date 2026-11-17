#include "lux/Lux.h"

#include "whale/core/Log.h"
#include "whale/renderer/IesAtlas.h"
#include "lux/LocalShadowAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace whale::renderer::lux {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kMinRoughness = 0.045f;

f32 saturate(f32 value) {
    return std::clamp(value, 0.0f, 1.0f);
}

f32 smoothstep(f32 edge0, f32 edge1, f32 value) {
    if (std::fabs(edge1 - edge0) < 1.0e-8f) {
        return value >= edge1 ? 1.0f : 0.0f;
    }
    const f32 t = saturate((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

f32 clamp_roughness(f32 roughness) {
    return std::clamp(roughness, kMinRoughness, 1.0f);
}

f32 d_ggx(f32 no_h, f32 alpha_squared) {
    const f32 d = no_h * no_h * (alpha_squared - 1.0f) + 1.0f;
    return alpha_squared / (kPi * d * d);
}

f32 v_smith_ggx_correlated(f32 no_v, f32 no_l, f32 alpha_squared) {
    const f32 lambda_v = no_l * std::sqrt(std::max(no_v * no_v * (1.0f - alpha_squared) + alpha_squared, 0.0f));
    const f32 lambda_l = no_v * std::sqrt(std::max(no_l * no_l * (1.0f - alpha_squared) + alpha_squared, 0.0f));
    return 0.5f / std::max(lambda_v + lambda_l, 1.0e-8f);
}

Vec3 f_schlick(const Vec3& f0, f32 voh) {
    const f32 m = std::max(1.0f - voh, 0.0f);
    const f32 m2 = m * m;
    const f32 f90 = saturate(50.0f * dot(f0, Vec3(0.33f, 0.33f, 0.33f)));
    return f0 + (Vec3(f90, f90, f90) - f0) * (m2 * m2 * m);
}

Vec3 evaluate_brdf(const Vec3& n, const Vec3& v, const Vec3& l, const Surface& surface,
                   const Vec3& f0) {
    const Vec3 to_light = v + l;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return Vec3::zero();
    }
    const Vec3 h = normalize(to_light);
    const f32 no_v = std::max(dot(n, v), 1.0e-4f);
    const f32 no_l = saturate(dot(n, l));
    const f32 no_h = saturate(dot(n, h));
    const f32 vo_h = saturate(dot(v, h));
    if (no_l <= 0.0f) {
        return Vec3::zero();
    }

    const f32 r = clamp_roughness(surface.roughness);
    const f32 alpha_squared = r * r * r * r;

    const f32 d = d_ggx(no_h, alpha_squared);
    const f32 vis = v_smith_ggx_correlated(no_v, no_l, alpha_squared);
    const Vec3 f = f_schlick(f0, vo_h);
    const Vec3 specular = f * (d * vis);

    const Vec3 f_no_v = f_schlick(f0, no_v);
    const Vec3 kd = (Vec3(1.0f, 1.0f, 1.0f) - f_no_v) * (1.0f - surface.metallic);
    const Vec3 diffuse = kd * surface.albedo * (1.0f / kPi);
    return diffuse + specular;
}

// Shared by the weight and the contribution so the estimator's importance target tracks the
// radiance it is sampling. Returns false when the light cannot reach the surface.
bool light_geometry(const Light& light, const Surface& surface, Vec3& l, Vec3& illuminance,
                    f32& no_l) {
    no_l = 0.0f;
    const f32 normal_length = std::sqrt(dot(surface.normal, surface.normal));
    if (!(normal_length > 1.0e-6f)) {
        return false;
    }
    const Vec3 normal = surface.normal / normal_length;
    if (light.type == static_cast<u32>(LightType::Directional)) {
        l = normalize(-light.direction);
        no_l = saturate(dot(normal, l));
        if (no_l <= 0.0f) {
            return false;
        }
        illuminance = light.color * light.intensity;
        return true;
    }

    const Vec3 to_light = light.position - surface.position;
    const f32 distance_squared = std::max(dot(to_light, to_light), 1.0e-4f);
    const f32 distance = std::sqrt(distance_squared);
    l = to_light / std::max(distance, 1.0e-4f);
    no_l = saturate(dot(normal, l));
    if (no_l <= 0.0f) {
        return false;
    }

    const f32 range = std::max(light.range, 1.0e-3f);
    if (distance >= range) {
        return false;
    }
    const f32 ratio = distance / range;
    f32 radial = saturate(1.0f - ratio * ratio * ratio * ratio);
    radial *= radial;

    f32 spot = 1.0f;
    if (light.type == static_cast<u32>(LightType::Spot)) {
        const f32 cos_angle = dot(-l, normalize(light.direction));
        spot = smoothstep(light.outer_cos, light.inner_cos, cos_angle);
        if (spot <= 0.0f) {
            return false;
        }
    }

    illuminance = light.color * (light.intensity * radial * spot / distance_squared);
    return true;
}

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

constexpr u32 kRegisterGroupSize = 8;

} // namespace

f32 luminance(const Vec3& value) {
    return 0.2126f * value.x + 0.7152f * value.y + 0.0722f * value.z;
}

namespace {

u32 key_mix(u32 key, u32 word) {
    key ^= word;
    key *= 16777619u;
    return key;
}

u32 key_float(u32 key, f32 value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    if (bits == 0x80000000u) {
        bits = 0u; // -0.0 and +0.0 are the same light.
    }
    return key_mix(key, bits);
}

u32 key_vec3(u32 key, const Vec3& value) {
    key = key_float(key, value.x);
    key = key_float(key, value.y);
    return key_float(key, value.z);
}

f32 canonical_visibility(std::span<const f32> visibility, u32 light_index) {
    if (light_index >= visibility.size()) {
        return 1.0f;
    }
    return std::max(visibility[light_index], 0.0f);
}

u32 fold_light_key(const Light& light, u32 seed) {
    u32 key = seed;
    key = key_vec3(key, light.position);
    key = key_vec3(key, light.direction);
    key = key_vec3(key, light.color);
    key = key_float(key, light.intensity);
    key = key_float(key, light.range);
    key = key_float(key, light.inner_cos);
    key = key_float(key, light.outer_cos);
    key = key_mix(key, light.type);
    key = key_mix(key, light.shadow_mask);
    key = key_mix(key, light.ies_profile);
    key = key_mix(key, light.light_function);
    key = key_float(key, light.light_function_fade);
    key = key_float(key, light.light_function_disabled_brightness);
    return key;
}

} // namespace

u64 light_key(const Light& light) {
    // Two independent 32-bit folds make a content-key collision negligible at the
    // advertised 4096-light scale. A 32-bit key could tie two distinct lights and
    // make the canonical order depend on the caller's array order again.
    const u64 low = fold_light_key(light, 2166136261u);
    const u64 high = fold_light_key(light, 0x9E3779B9u);
    return (high << 32u) | low;
}

std::vector<u32> canonical_light_order(std::span<const Light> lights) {
    std::vector<u32> order(lights.size());
    for (u32 index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::sort(order.begin(), order.end(), [lights](u32 a, u32 b) {
        const u64 key_a = light_key(lights[a]);
        const u64 key_b = light_key(lights[b]);
        return key_a != key_b ? key_a < key_b : a < b;
    });
    return order;
}

std::vector<u32> canonical_candidate_order(std::span<const Light> lights, std::span<const u32> candidates) {
    std::vector<u32> order;
    order.reserve(candidates.size());
    for (const u32 index : candidates) {
        if (index < lights.size()) {
            order.push_back(index);
        }
    }
    std::sort(order.begin(), order.end(), [lights](u32 a, u32 b) {
        const u64 key_a = light_key(lights[a]);
        const u64 key_b = light_key(lights[b]);
        return key_a != key_b ? key_a < key_b : a < b;
    });
    return order;
}

SampleTier clamp_sample_tier(u32 requested) {
    if (requested >= 8u) {
        return SampleTier::Eight;
    }
    if (requested >= 4u) {
        return SampleTier::Four;
    }
    if (requested >= 2u) {
        return SampleTier::Two;
    }
    return SampleTier::One;
}

SampleTierCost sample_tier_cost(SampleTier tier) {
    SampleTierCost cost;
    cost.tier = tier;
    cost.samples = static_cast<u32>(tier);
    cost.max_light_evaluations = cost.samples;
    cost.relative_cost = static_cast<f32>(cost.samples);
    cost.relative_error = 1.0f / std::sqrt(static_cast<f32>(cost.samples));
    return cost;
}

SampleTier budget_tier(u32 budget) {
    return clamp_sample_tier(budget);
}

std::vector<SampleSelection> select_importance_samples(std::span<const Light> lights,
                                                       std::span<const u32> candidates,
                                                       const Surface& surface, u32 budget, u32 seed,
                                                       u32 frame, u32 pixel) {
    const std::vector<u32> order = canonical_candidate_order(lights, candidates);
    const u32 candidate_count = static_cast<u32>(order.size());
    const u32 sample_count = std::min(std::max(budget, 1u), candidate_count);
    std::vector<SampleSelection> selection;
    if (candidate_count == 0 || sample_count == 0) {
        return selection;
    }
    selection.reserve(sample_count);

    if (sample_count >= candidate_count) {
        for (const u32 light_index : order) {
            selection.push_back(
                SampleSelection{light_index, light_weight(lights[light_index], surface), 1.0f, 0u});
        }
        return selection;
    }

    std::vector<f32> weights(candidate_count, 0.0f);
    f32 total_weight = 0.0f;
    for (u32 index = 0; index < candidate_count; ++index) {
        weights[index] = light_weight(lights[order[index]], surface);
        total_weight += weights[index];
    }
    if (total_weight <= 0.0f) {
        return selection;
    }

    // The stratum offsets use the canonical position, not the caller's list position. The
    // stratified walk is therefore identical under a permutation of the light array.
    u32 emitted = 0;
    f32 cumulative = 0.0f;
    const f32 stratum_mass = total_weight / static_cast<f32>(sample_count);
    for (u32 index = 0; index < candidate_count && emitted < sample_count; ++index) {
        cumulative += weights[index];
        while (emitted < sample_count) {
            const f32 offset =
                (static_cast<f32>(emitted) + rng_unit(seed, frame, pixel, emitted)) * stratum_mass;
            if (offset > cumulative) {
                break;
            }
            const f32 weight = weights[index];
            const f32 scale = weight > 0.0f ? total_weight / (static_cast<f32>(sample_count) * weight) : 0.0f;
            selection.push_back(SampleSelection{order[index], weight, scale, emitted});
            ++emitted;
        }
    }
    // Degenerate float tails: assign any remaining strata to the last candidate in canonical order,
    // matching the shader's tail guard.
    for (; emitted < sample_count; ++emitted) {
        const u32 light_index = order[candidate_count - 1u];
        const f32 weight = weights[candidate_count - 1u];
        const f32 scale = weight > 0.0f ? total_weight / (static_cast<f32>(sample_count) * weight) : 0.0f;
        selection.push_back(SampleSelection{light_index, weight, scale, emitted});
    }
    return selection;
}

f32 light_weight(const Light& light, const Surface& surface) {
    Vec3 l{};
    Vec3 illuminance{};
    f32 no_l = 0.0f;
    if (!light_geometry(light, surface, l, illuminance, no_l)) {
        return 0.0f;
    }

    const Vec3 f0 = Vec3(0.04f, 0.04f, 0.04f) * (1.0f - surface.metallic) + surface.albedo * surface.metallic;
    const f32 diffuse = luminance(surface.albedo) * (1.0f - surface.metallic) / kPi;
    // A deliberately loose specular upper bound: D*Vis peaks near 1/(4 alpha^2) but is multiplied
    // by a Fresnel term below one. 0.25 * (1 + F0) keeps glossy pixels sampled without making the
    // weight grow faster than the estimator can pay back.
    const f32 specular = 0.25f * (1.0f + luminance(f0));
    return std::max(luminance(illuminance) * no_l * (diffuse + specular), 0.0f);
}

Vec3 evaluate_light(const Light& light, const Surface& surface) {
    Vec3 l{};
    Vec3 illuminance{};
    f32 no_l = 0.0f;
    if (!light_geometry(light, surface, l, illuminance, no_l)) {
        return Vec3::zero();
    }
    const Vec3 v = normalize(surface.view);
    const Vec3 f0 = Vec3(0.04f, 0.04f, 0.04f) * (1.0f - surface.metallic) + surface.albedo * surface.metallic;
    return illuminance * no_l * evaluate_brdf(normalize(surface.normal), v, l, surface, f0);
}

u32 rng_hash(u32 seed, u32 frame, u32 pixel, u32 stratum) {
    // permuted-congruential integer mix. The same constants appear in lux_lighting.comp; tests pin the
    // sequence so a shader/CPU divergence is a caught regression rather than a silent reseed.
    u32 state = seed ^ (frame * 0x9E3779B9u) ^ (pixel * 0x85EBCA6Bu) ^ (stratum * 0xC2B2AE35u);
    state = state * 747796405u + 2891336453u;
    const u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

f32 rng_unit(u32 seed, u32 frame, u32 pixel, u32 stratum) {
    return static_cast<f32>(rng_hash(seed, frame, pixel, stratum)) * (1.0f / 4294967296.0f);
}

Vec3 estimate_analytic(std::span<const Light> lights, std::span<const u32> candidates,
                       const Surface& surface) {
    Vec3 result = Vec3::zero();
    for (const u32 index : candidates) {
        if (index < lights.size()) {
            result += evaluate_light(lights[index], surface);
        }
    }
    return result;
}

Vec3 estimate_stochastic(std::span<const Light> lights, std::span<const u32> candidates,
                         const Surface& surface, u32 budget, u32 seed, u32 frame, u32 pixel,
                         f32 firefly_clamp, EstimatorStats* stats, std::span<const f32> visibility) {
    // Canonical key order makes the sample stream independent of the caller's light-array order.
    const std::vector<u32> order = canonical_candidate_order(lights, candidates);
    const u32 candidate_count = static_cast<u32>(order.size());
    const u32 sample_count = std::min(std::max(budget, 1u), candidate_count);
    EstimatorStats local{};
    local.candidate_count = candidate_count;
    local.evaluated_count = sample_count;

    if (candidate_count == 0) {
        if (stats != nullptr) {
            *stats = local;
        }
        return Vec3::zero();
    }

    if (sample_count >= candidate_count) {
        // No budget pressure: evaluate every candidate exactly. This is both faster than
        // weighting and free of noise, and it makes clusters with few lights converge instantly.
        // With no visibility override keep the historical analytic order (and its bit-exact
        // result); visibility is applied per light in the same order.
        Vec3 exact = Vec3::zero();
        if (visibility.empty()) {
            exact = estimate_analytic(lights, order, surface);
        } else {
            for (const u32 light_index : order) {
                Vec3 contribution = evaluate_light(lights[light_index], surface);
                contribution *= canonical_visibility(visibility, light_index);
                exact += contribution;
            }
        }
        if (stats != nullptr) {
            *stats = local;
        }
        return exact;
    }

    f32 total_weight = 0.0f;
    for (const u32 light_index : order) {
        total_weight += light_weight(lights[light_index], surface);
    }
    local.total_weight = total_weight;
    if (total_weight <= 0.0f) {
        if (stats != nullptr) {
            *stats = local;
        }
        return Vec3::zero();
    }

    const std::vector<SampleSelection> selection =
        select_importance_samples(lights, candidates, surface, budget, seed, frame, pixel);
    const f32 sample_bound = firefly_clamp * total_weight / static_cast<f32>(sample_count);
    Vec3 result = Vec3::zero();
    for (const SampleSelection& sample : selection) {
        if (sample.weight <= 0.0f || sample.light_index >= lights.size()) {
            continue;
        }
        Vec3 contribution = evaluate_light(lights[sample.light_index], surface);
        contribution *= canonical_visibility(visibility, sample.light_index);
        contribution *= sample.scale;

        const f32 sample_luminance = luminance(contribution);
        if (sample_luminance > sample_bound && sample_luminance > 0.0f) {
            contribution *= sample_bound / sample_luminance;
            ++local.clamped_count;
        }
        result += contribution;
    }

    if (stats != nullptr) {
        *stats = local;
    }
    return result;
}

f32 temporal_alpha(f32 view_depth, f32 history_depth, f32 normal_dot, f32 motion_pixels, bool history_valid,
                   const TemporalParams& params) {
    // view_depth is a view-space distance in metres, not a normalized depth. A non-positive or
    // non-finite distance means the reprojection is unusable and the current frame wins.
    if (!history_valid || !std::isfinite(view_depth) || view_depth <= 0.0f) {
        return 1.0f;
    }
    const f32 depth_scale = std::max(std::max(view_depth, history_depth), 1.0e-3f);
    const f32 depth_delta = std::fabs(view_depth - history_depth) / depth_scale;
    if (depth_delta > params.depth_threshold || normal_dot < params.normal_threshold) {
        return std::max(params.base_alpha, params.disocclusion_alpha);
    }
    const f32 motion = saturate(motion_pixels / std::max(params.motion_threshold_px, 1.0e-3f));
    return std::max(params.base_alpha, params.disocclusion_alpha * motion * 0.5f);
}

Vec3 denoise_temporal(const Vec3& history, const Vec3& current, const Vec3& minimum, const Vec3& maximum,
                      f32 alpha, f32 scale) {
    const Vec3 extent = (maximum - minimum) * (0.5f * scale);
    const Vec3 center = (maximum + minimum) * 0.5f;
    const Vec3 lo = center - extent;
    const Vec3 hi = center + extent;
    const Vec3 clamped(std::clamp(history.x, lo.x, hi.x), std::clamp(history.y, lo.y, hi.y),
                       std::clamp(history.z, lo.z, hi.z));
    return clamped + (current - clamped) * saturate(alpha);
}

CandidateList gather_cluster_candidates(std::span<const cluster::ClusterLight> view_lights,
                                        const cluster::ClusterAabb& box, u32 max_lights) {
    CandidateList result;
    if (max_lights == 0) {
        max_lights = cluster::kMaxLightsPerCluster;
    }
    for (u32 index = 0; index < view_lights.size(); ++index) {
        if (!cluster::light_reaches_aabb(view_lights[index], box)) {
            continue;
        }
        if (result.count < max_lights && result.count < result.lights.size()) {
            result.lights[result.count++] = index;
        } else {
            ++result.dropped;
        }
    }
    return result;
}

Capabilities query_capabilities(const rhi::Device& device, bool cluster_module_present,
                                bool paged_atlas_present) {
    Capabilities capabilities;
    capabilities.compute = device.capabilities().compute;
    capabilities.cluster_module = cluster_module_present;
    capabilities.temporal_history = capabilities.compute;
    capabilities.paged_atlas = paged_atlas_present;
    return capabilities;
}

ShadowPath select_shadow_path(const Capabilities& capabilities, bool csm_available) {
    if (capabilities.paged_atlas) {
        return ShadowPath::PagedAtlas;
    }
    if (csm_available) {
        return ShadowPath::CascadedSun;
    }
    return ShadowPath::None;
}

Budget clamp_budget(u32 requested) {
    Budget budget;
    budget.lights_per_pixel = std::clamp(requested, 1u, kMaxBudget);
    return budget;
}

u32 sample_count_for(u32 candidate_count, const Budget& budget) {
    return std::min(candidate_count, budget.lights_per_pixel);
}

// ---------------------------------------------------------------------------------------------
// GPU pass
// ---------------------------------------------------------------------------------------------

LuxPass::LuxPass() = default;
LuxPass::~LuxPass() = default;

bool LuxPass::create(rhi::Device& device, const std::filesystem::path& lighting_shader,
                     const std::filesystem::path& resolve_shader, u32 slots) {
    destroy();
    if (!device.capabilities().compute) {
        WHALE_LOG_WARN("lux", "compute is unavailable; the lane keeps the plain deferred path");
        return false;
    }
    if (slots == 0) {
        WHALE_LOG_ERROR("lux", "the pass needs at least one frame slot");
        return false;
    }
    device_ = &device;
    slots_ = slots;

    static const rhi::DescriptorBinding lighting_frame_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding lighting_input_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding lighting_output_bindings[] = {
        {0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding lighting_shadow_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding resolve_frame_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding resolve_input_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding resolve_output_bindings[] = {
        {0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };

    lighting_frame_layout_ = device.create_descriptor_set_layout(lighting_frame_bindings);
    lighting_input_layout_ = device.create_descriptor_set_layout(lighting_input_bindings);
    lighting_output_layout_ = device.create_descriptor_set_layout(lighting_output_bindings);
    lighting_shadow_layout_ = device.create_descriptor_set_layout(lighting_shadow_bindings);
    resolve_frame_layout_ = device.create_descriptor_set_layout(resolve_frame_bindings);
    resolve_input_layout_ = device.create_descriptor_set_layout(resolve_input_bindings);
    resolve_output_layout_ = device.create_descriptor_set_layout(resolve_output_bindings);
    if (!lighting_frame_layout_ || !lighting_input_layout_ || !lighting_output_layout_ ||
        !lighting_shadow_layout_ || !resolve_frame_layout_ || !resolve_input_layout_ ||
        !resolve_output_layout_) {
        WHALE_LOG_ERROR("lux", "failed to create descriptor layouts");
        destroy();
        return false;
    }

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);
    if (!point_sampler_) {
        WHALE_LOG_ERROR("lux", "failed to create the point sampler");
        destroy();
        return false;
    }

    rhi::SamplerDesc ies_desc;
    ies_desc.linear = true;
    ies_desc.repeat = false; // clamp-to-edge keeps an atlas cell from wrapping into its neighbour
    ies_desc.mip_linear = false;
    ies_sampler_ = device.create_sampler(ies_desc);
    empty_ies_atlas_ = ies::create_ies_fallback_texture(device, "lux_ies_fallback");
    if (!ies_sampler_ || !empty_ies_atlas_) {
        WHALE_LOG_ERROR("lux", "failed to create the IES atlas defaults");
        destroy();
        return false;
    }

    rhi::SamplerDesc light_function_desc;
    light_function_desc.linear = true;
    light_function_desc.repeat = false;
    light_function_desc.mip_linear = false;
    light_function_sampler_ = device.create_sampler(light_function_desc);
    // The shader indexes records by the canonical light-buffer position, so the fallback must be
    // large enough for every possible cluster light. A zeroed record decodes to slot 0, which
    // returns multiplier 1.
    const std::vector<u8> zero_records(
        static_cast<usize>(cluster::kMaxLights) * sizeof(light_function::Record), 0u);
    empty_light_function_records_ =
        device.create_buffer(zero_records.data(), zero_records.size(), rhi::BufferUsage::Storage);
    empty_light_function_atlas_ =
        light_function::create_fallback_texture(device, "lux_light_function_fallback");
    if (!light_function_sampler_ || !empty_light_function_records_ || !empty_light_function_atlas_) {
        WHALE_LOG_ERROR("lux", "failed to create the light-function defaults");
        destroy();
        return false;
    }

    frame_buffers_.reserve(slots_);
    for (u32 slot = 0; slot < slots_; ++slot) {
        frame_buffers_.push_back(
            device.create_buffer(nullptr, sizeof(FrameParams), rhi::BufferUsage::Uniform));
        if (!frame_buffers_.back()) {
            WHALE_LOG_ERROR("lux", "failed to allocate a frame uniform block");
            destroy();
            return false;
        }
    }

    const std::array<u8, sizeof(LocalShadowUniformsGpu)> zero_uniforms{};
    const std::array<u8, sizeof(LocalShadowPageGpu)> zero_page{};
    const std::array<u8, sizeof(LocalShadowLightGpu)> zero_light{};
    empty_shadow_uniforms_ =
        device.create_buffer(zero_uniforms.data(), zero_uniforms.size(), rhi::BufferUsage::Uniform);
    empty_shadow_pages_ = device.create_buffer(zero_page.data(), zero_page.size(), rhi::BufferUsage::Storage);
    empty_shadow_lights_ =
        device.create_buffer(zero_light.data(), zero_light.size(), rhi::BufferUsage::Storage);
    rhi::TextureDesc atlas_desc;
    atlas_desc.width = 1;
    atlas_desc.height = 1;
    atlas_desc.format = rhi::TextureFormat::R32Float;
    atlas_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    atlas_desc.layers = 1;
    // local_shadow.glsl declares `sampler2DArray` unconditionally, so the default atlas must expose
    // an array view even though its dummy page is one layer. A 2D view here trips
    // VUID-vkCmdDispatch-viewType-07752 once per dispatch on the no-shadow-pages path.
    atlas_desc.arrayed = true;
    atlas_desc.name = "lux_local_shadow_atlas_empty";
    empty_shadow_atlas_ = device.create_texture(atlas_desc);
    const f32 zero_depth = 0.0f;
    if (!empty_shadow_uniforms_ || !empty_shadow_pages_ || !empty_shadow_lights_ || !empty_shadow_atlas_ ||
        !device.upload_texture(*empty_shadow_atlas_, &zero_depth, sizeof(zero_depth))) {
        WHALE_LOG_ERROR("lux", "failed to create the empty local-shadow defaults");
        destroy();
        return false;
    }

    const std::vector<u8> lighting_code = read_binary_file(lighting_shader);
    const std::vector<u8> resolve_code = read_binary_file(resolve_shader);
    if (lighting_code.empty() || resolve_code.empty()) {
        WHALE_LOG_ERROR("lux", "failed to read '{}' or '{}'", lighting_shader.string(),
                      resolve_shader.string());
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* lighting_layouts[] = {
        lighting_frame_layout_.get(), lighting_input_layout_.get(), lighting_output_layout_.get(),
        lighting_shadow_layout_.get()};
    rhi::ComputePipelineDesc lighting_desc;
    lighting_desc.spirv = lighting_code;
    lighting_desc.descriptor_layouts = lighting_layouts;
    lighting_desc.name = "lux.lighting";
    lighting_pipeline_ = device.create_compute_pipeline(lighting_desc);

    const rhi::DescriptorSetLayout* resolve_layouts[] = {
        resolve_frame_layout_.get(), resolve_input_layout_.get(), resolve_output_layout_.get()};
    rhi::ComputePipelineDesc resolve_desc;
    resolve_desc.spirv = resolve_code;
    resolve_desc.descriptor_layouts = resolve_layouts;
    resolve_desc.name = "lux.resolve";
    resolve_pipeline_ = device.create_compute_pipeline(resolve_desc);

    if (!lighting_pipeline_ || !resolve_pipeline_) {
        WHALE_LOG_ERROR("lux", "failed to create the lighting/resolve pipelines");
        destroy();
        return false;
    }
    return true;
}

void LuxPass::destroy() {
    destroy_history();
    sets_.clear();
    frame_buffers_.clear();
    empty_light_function_atlas_.reset();
    empty_light_function_records_.reset();
    empty_ies_atlas_.reset();
    empty_shadow_atlas_.reset();
    empty_shadow_lights_.reset();
    empty_shadow_pages_.reset();
    empty_shadow_uniforms_.reset();
    resolve_pipeline_.reset();
    lighting_pipeline_.reset();
    light_function_sampler_.reset();
    ies_sampler_.reset();
    point_sampler_.reset();
    resolve_output_layout_.reset();
    resolve_input_layout_.reset();
    resolve_frame_layout_.reset();
    lighting_shadow_layout_.reset();
    lighting_output_layout_.reset();
    lighting_input_layout_.reset();
    lighting_frame_layout_.reset();
    slots_ = 0;
    width_ = 0;
    height_ = 0;
    resolved_handle_ = FrameGraph::kInvalid;
    device_ = nullptr;
}

bool LuxPass::valid() const {
    return device_ != nullptr && lighting_pipeline_ != nullptr && resolve_pipeline_ != nullptr;
}

bool LuxPass::ensure_history(u32 width, u32 height) {
    if (width == 0 || height == 0) {
        return false;
    }
    if (width_ == width && height_ == height && history_[0] && history_[1]) {
        return true;
    }
    destroy_history();
    for (u32 slot = 0; slot < kHistorySlots; ++slot) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = slot == 0 ? "lux_history0" : "lux_history1";
        history_[slot] = device_->create_texture(desc);
        if (!history_[slot]) {
            destroy_history();
            return false;
        }
    }
    width_ = width;
    height_ = height;
    history_valid_ = false;
    return true;
}

void LuxPass::destroy_history() {
    history_[0].reset();
    history_[1].reset();
    width_ = 0;
    height_ = 0;
    history_valid_ = false;
}

void LuxPass::reset_history() {
    history_valid_ = false;
}

bool LuxPass::update_frame(u32 slot, const FrameParams& params) {
    if (!valid() || slot >= frame_buffers_.size() || !frame_buffers_[slot]) {
        return false;
    }
    return frame_buffers_[slot]->write(&params, sizeof(params));
}

TextureHandle LuxPass::add_to_graph(FrameGraph& graph, const GBufferTargets& gbuffer, TextureHandle lit,
                                    const LuxResources& resources) {
    resolved_handle_ = FrameGraph::kInvalid;
    if (!valid() || !gbuffer.valid() || lit == FrameGraph::kInvalid || !resources.valid()) {
        WHALE_LOG_ERROR("lux", "add_to_graph called without valid pipelines/resources");
        return FrameGraph::kInvalid;
    }
    if (resources.cluster_uniforms.size() > slots_) {
        WHALE_LOG_ERROR("lux", "{} resource slots exceed the {} pass slots", resources.cluster_uniforms.size(),
                      slots_);
        return FrameGraph::kInvalid;
    }
    if (!ensure_history(gbuffer.width, gbuffer.height)) {
        WHALE_LOG_ERROR("lux", "failed to allocate the temporal history textures");
        return FrameGraph::kInvalid;
    }

    rhi::Texture* albedo = graph.texture(gbuffer.albedo);
    rhi::Texture* normal = graph.texture(gbuffer.normal);
    rhi::Texture* material = graph.texture(gbuffer.material);
    rhi::Texture* depth = graph.texture(gbuffer.depth);
    rhi::Texture* velocity = graph.texture(gbuffer.velocity);
    rhi::Texture* lit_texture = graph.texture(lit);
    if (albedo == nullptr || normal == nullptr || material == nullptr || depth == nullptr ||
        velocity == nullptr || lit_texture == nullptr) {
        WHALE_LOG_ERROR("lux", "a GBuffer/lit handle did not resolve to a texture");
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc raw_desc;
    raw_desc.width = gbuffer.width;
    raw_desc.height = gbuffer.height;
    raw_desc.format = rhi::TextureFormat::Rgba16Float;
    raw_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc;
    raw_desc.name = "lux_raw";
    const TextureHandle raw = graph.create_texture(raw_desc);

    rhi::TextureDesc resolved_desc;
    resolved_desc.width = gbuffer.width;
    resolved_desc.height = gbuffer.height;
    resolved_desc.format = rhi::TextureFormat::Rgba16Float;
    resolved_desc.usage =
        rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc;
    resolved_desc.name = "lux_resolved";
    const TextureHandle resolved = graph.create_texture(resolved_desc);

    rhi::TextureDesc final_desc;
    final_desc.width = gbuffer.width;
    final_desc.height = gbuffer.height;
    final_desc.format = rhi::TextureFormat::Rgba16Float;
    final_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                       rhi::TextureUsage::TransferSrc;
    final_desc.name = "lux_lit";
    const TextureHandle final_lit = graph.create_texture(final_desc);
    if (raw == FrameGraph::kInvalid || resolved == FrameGraph::kInvalid ||
        final_lit == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("lux", "failed to allocate the lighting/resolve targets");
        return FrameGraph::kInvalid;
    }

    rhi::Texture* raw_texture = graph.texture(raw);
    rhi::Texture* resolved_texture = graph.texture(resolved);
    rhi::Texture* final_texture = graph.texture(final_lit);
    if (raw_texture == nullptr || resolved_texture == nullptr || final_texture == nullptr) {
        return FrameGraph::kInvalid;
    }

    const u32 history_handles[kHistorySlots] = {graph.import_texture(*history_[0]),
                                                graph.import_texture(*history_[1])};

    const u32 slots = static_cast<u32>(resources.cluster_uniforms.size());
    sets_.clear();
    sets_.resize(slots);
    for (u32 slot = 0; slot < slots; ++slot) {
        SlotSets& set = sets_[slot];
        set.lighting_frame = device_->create_descriptor_set(*lighting_frame_layout_);
        set.lighting_inputs = device_->create_descriptor_set(*lighting_input_layout_);
        set.lighting_output = device_->create_descriptor_set(*lighting_output_layout_);
        set.lighting_shadow = device_->create_descriptor_set(*lighting_shadow_layout_);
        set.resolve_frame = device_->create_descriptor_set(*resolve_frame_layout_);
        set.resolve_inputs = device_->create_descriptor_set(*resolve_input_layout_);
        set.resolve_output = device_->create_descriptor_set(*resolve_output_layout_);
        if (!set.lighting_frame || !set.lighting_inputs || !set.lighting_output || !set.lighting_shadow ||
            !set.resolve_frame || !set.resolve_inputs || !set.resolve_output) {
            WHALE_LOG_ERROR("lux", "failed to allocate descriptor sets for slot {}", slot);
            sets_.clear();
            return FrameGraph::kInvalid;
        }

        const rhi::Buffer* cluster_uniforms = resources.cluster_uniforms[slot];
        const rhi::Buffer* cluster_lights = resources.cluster_lights[slot];
        const rhi::Buffer* cluster_ranges = resources.cluster_ranges[slot];
        const rhi::Buffer* cluster_indices = resources.cluster_indices[slot];
        if (cluster_uniforms == nullptr || cluster_lights == nullptr || cluster_ranges == nullptr ||
            cluster_indices == nullptr) {
            WHALE_LOG_ERROR("lux", "slot {} has a null cluster buffer", slot);
            sets_.clear();
            return FrameGraph::kInvalid;
        }

        set.lighting_frame->write_uniform_buffer(0, *frame_buffers_[slot], sizeof(FrameParams));
        set.lighting_frame->write_uniform_buffer(1, *cluster_uniforms, cluster_uniforms->size());
        set.lighting_frame->write_storage_buffer(2, *cluster_lights);
        set.lighting_frame->write_storage_buffer(3, *cluster_ranges);
        set.lighting_frame->write_storage_buffer(4, *cluster_indices);
        const rhi::Texture* ies_atlas =
            resources.ies_atlas != nullptr ? resources.ies_atlas : empty_ies_atlas_.get();
        set.lighting_frame->write_combined_image_sampler(5, *ies_atlas, *ies_sampler_);
        const rhi::Buffer* light_function_records =
            !resources.light_function_records.empty() &&
                    slot < resources.light_function_records.size() &&
                    resources.light_function_records[slot] != nullptr
                ? resources.light_function_records[slot]
                : empty_light_function_records_.get();
        const rhi::Texture* light_function_atlas = resources.light_function_atlas != nullptr
                                                       ? resources.light_function_atlas
                                                       : empty_light_function_atlas_.get();
        set.lighting_frame->write_storage_buffer(6, *light_function_records);
        set.lighting_frame->write_combined_image_sampler(7, *light_function_atlas,
                                                         *light_function_sampler_);

        set.lighting_inputs->write_combined_image_sampler(0, *albedo, *point_sampler_);
        set.lighting_inputs->write_combined_image_sampler(1, *normal, *point_sampler_);
        set.lighting_inputs->write_combined_image_sampler(2, *material, *point_sampler_);
        set.lighting_inputs->write_combined_image_sampler(3, *depth, *point_sampler_);
        set.lighting_output->write_storage_image(0, *raw_texture);

        const rhi::Buffer* shadow_uniforms = resources.shadows.local_shadows &&
                                                     slot < resources.shadows.uniforms.size() &&
                                                     resources.shadows.uniforms[slot] != nullptr
                                                 ? resources.shadows.uniforms[slot]
                                                 : empty_shadow_uniforms_.get();
        const rhi::Buffer* shadow_pages = resources.shadows.local_shadows &&
                                                  slot < resources.shadows.pages.size() &&
                                                  resources.shadows.pages[slot] != nullptr
                                              ? resources.shadows.pages[slot]
                                              : empty_shadow_pages_.get();
        const rhi::Buffer* shadow_lights = resources.shadows.local_shadows &&
                                                   slot < resources.shadows.lights.size() &&
                                                   resources.shadows.lights[slot] != nullptr
                                               ? resources.shadows.lights[slot]
                                               : empty_shadow_lights_.get();
        const rhi::Texture* shadow_atlas =
            resources.shadows.local_shadows && resources.shadows.atlas != nullptr ? resources.shadows.atlas
                                                                                  : empty_shadow_atlas_.get();
        set.lighting_shadow->write_uniform_buffer(0, *shadow_uniforms, shadow_uniforms->size());
        set.lighting_shadow->write_storage_buffer(1, *shadow_pages);
        set.lighting_shadow->write_storage_buffer(2, *shadow_lights);
        set.lighting_shadow->write_combined_image_sampler(3, *shadow_atlas, *point_sampler_);

        set.resolve_frame->write_uniform_buffer(0, *frame_buffers_[slot], sizeof(FrameParams));
        set.resolve_inputs->write_combined_image_sampler(0, *raw_texture, *point_sampler_);
        set.resolve_inputs->write_combined_image_sampler(1, *history_[slot % kHistorySlots], *point_sampler_);
        set.resolve_inputs->write_combined_image_sampler(2, *depth, *point_sampler_);
        set.resolve_inputs->write_combined_image_sampler(3, *normal, *point_sampler_);
        set.resolve_inputs->write_combined_image_sampler(4, *velocity, *point_sampler_);
        set.resolve_inputs->write_combined_image_sampler(5, *lit_texture, *point_sampler_);
        set.resolve_output->write_storage_image(0, *resolved_texture);
        set.resolve_output->write_storage_image(1, *final_texture);
    }

    const std::array<TextureHandle, 4> gbuffer_reads = {gbuffer.albedo, gbuffer.normal, gbuffer.material,
                                                        gbuffer.depth};
    const std::array<TextureHandle, 1> raw_write = {raw};
    const u32 width = gbuffer.width;
    const u32 height = gbuffer.height;
    graph.add_compute_pass(
        "lux.lighting", gbuffer_reads, raw_write, [this, width, height](rhi::CommandList& commands) {
            if (sets_.empty()) {
                return;
            }
            const usize slot = static_cast<usize>(device_->frame_index() % static_cast<u64>(sets_.size()));
            SlotSets& set = sets_[slot];
            commands.bind_compute_pipeline(*lighting_pipeline_);
            commands.bind_compute_descriptor_set(0, *set.lighting_frame);
            commands.bind_compute_descriptor_set(1, *set.lighting_inputs);
            commands.bind_compute_descriptor_set(2, *set.lighting_output);
            commands.bind_compute_descriptor_set(3, *set.lighting_shadow);
            commands.dispatch((width + kRegisterGroupSize - 1) / kRegisterGroupSize,
                              (height + kRegisterGroupSize - 1) / kRegisterGroupSize, 1);
        });
    graph.add_pass_dependency("lux.lighting", "cluster.cull");
    if (resources.shadows.local_shadows && resources.shadows.atlas_handle != FrameGraph::kInvalid) {
        // Keep the imported atlas alive and order the local page render before the receiver.
        graph.add_read("lux.lighting", resources.shadows.atlas_handle);
        graph.add_pass_dependency("lux.lighting", "lux.shadow_render");
    }

    const std::array<TextureHandle, 6> resolve_reads = {raw,           history_handles[0], history_handles[1],
                                                        gbuffer.depth, gbuffer.normal,     lit};
    const std::array<TextureHandle, 2> resolve_writes = {resolved, final_lit};
    graph.add_compute_pass(
        "lux.resolve", resolve_reads, resolve_writes, [this, width, height](rhi::CommandList& commands) {
            if (sets_.empty()) {
                return;
            }
            const usize slot = static_cast<usize>(device_->frame_index() % static_cast<u64>(sets_.size()));
            SlotSets& set = sets_[slot];
            commands.bind_compute_pipeline(*resolve_pipeline_);
            commands.bind_compute_descriptor_set(0, *set.resolve_frame);
            commands.bind_compute_descriptor_set(1, *set.resolve_inputs);
            commands.bind_compute_descriptor_set(2, *set.resolve_output);
            commands.dispatch((width + kRegisterGroupSize - 1) / kRegisterGroupSize,
                              (height + kRegisterGroupSize - 1) / kRegisterGroupSize, 1);
        });
    graph.add_read("lux.resolve", gbuffer.velocity);

    // Both slots receive the resolved image. Reading slot (frame % 2) next frame is then correct
    // regardless of which frame the CPU is recording. These copies only feed the next frame, so
    // declare them as side effects: nothing in this graph samples the freshly written history,
    // and the resolve pass must still run before the history is overwritten.
    graph.add_copy_pass("lux.history0", resolved, history_handles[0]);
    graph.add_copy_pass("lux.history1", resolved, history_handles[1]);
    graph.add_side_effect(history_handles[0]);
    graph.add_side_effect(history_handles[1]);

    resolved_handle_ = resolved;
    history_valid_ = true;
    return final_lit;
}

} // namespace whale::renderer::lux
