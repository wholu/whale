#include "whale/renderer/LightmapBake.h"

#include "LightmapBakeSupport.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer {
namespace {

constexpr f32 kBarycentricEpsilon = -1.0e-5f;
constexpr u32 kNoTriangle = LightmapBakeOutput::kNoTriangle;

[[nodiscard]] Vec3 interpolate(const Vec3 values[3], f32 w0, f32 w1, f32 w2) {
    return values[0] * w0 + values[1] * w1 + values[2] * w2;
}

[[nodiscard]] bool inside_triangle(const Vec2& p, const Vec2 uv[3], f32& w0, f32& w1, f32& w2) {
    const Vec2& a = uv[0];
    const Vec2& b = uv[1];
    const Vec2& c = uv[2];
    const f32 denominator = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
    if (std::abs(denominator) <= 1.0e-12f) {
        return false;
    }
    w0 = ((b.y - c.y) * (p.x - c.x) + (c.x - b.x) * (p.y - c.y)) / denominator;
    w1 = ((c.y - a.y) * (p.x - c.x) + (a.x - c.x) * (p.y - c.y)) / denominator;
    w2 = 1.0f - w0 - w1;
    return w0 >= kBarycentricEpsilon && w1 >= kBarycentricEpsilon && w2 >= kBarycentricEpsilon;
}

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite_vec(const Vec2& value) {
    return std::isfinite(value.x) && std::isfinite(value.y);
}

struct TexelRange {
    u32 x0 = 0;
    u32 y0 = 0;
    u32 x1 = 0;
    u32 y1 = 0;
    bool valid = false;
};

[[nodiscard]] TexelRange triangle_texel_range(const LightmapBakeTriangle& triangle, u32 width,
                                              u32 height) {
    TexelRange range;
    if (width == 0 || height == 0) {
        return range;
    }
    const Vec2& a = triangle.uv[0];
    const Vec2& b = triangle.uv[1];
    const Vec2& c = triangle.uv[2];
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(c)) {
        return range;
    }
    const f32 min_u = std::min({a.x, b.x, c.x});
    const f32 max_u = std::max({a.x, b.x, c.x});
    const f32 min_v = std::min({a.y, b.y, c.y});
    const f32 max_v = std::max({a.y, b.y, c.y});
    if (max_u < 0.0f || max_v < 0.0f || min_u > 1.0f || min_v > 1.0f) {
        return range;
    }

    const f32 scaled_min_x = std::floor(min_u * static_cast<f32>(width)) - 1.0f;
    const f32 scaled_max_x = std::ceil(max_u * static_cast<f32>(width)) + 1.0f;
    const f32 scaled_min_y = std::floor(min_v * static_cast<f32>(height)) - 1.0f;
    const f32 scaled_max_y = std::ceil(max_v * static_cast<f32>(height)) + 1.0f;

    range.x0 = static_cast<u32>(std::max(scaled_min_x, 0.0f));
    range.y0 = static_cast<u32>(std::max(scaled_min_y, 0.0f));
    range.x1 = static_cast<u32>(std::min(scaled_max_x, static_cast<f32>(width - 1)));
    range.y1 = static_cast<u32>(std::min(scaled_max_y, static_cast<f32>(height - 1)));
    range.valid = range.x0 <= range.x1 && range.y0 <= range.y1;
    return range;
}

[[nodiscard]] Vec3 sample_indirect(std::span<const LightmapBakeLight> lights,
                                   const LightmapRayTracer& tracer,
                                   const LightmapBakeSettings& settings, const Vec3& position,
                                   const Vec3& normal, u32 texel, Vec3& direction_sum,
                                   f32& luminance_sum) {
    if (!settings.bake_indirect || settings.samples == 0) {
        return Vec3{};
    }
    const detail::LightmapBasis basis = detail::make_lightmap_basis(normal);
    const u32 sample_count = std::max(settings.samples, 1u);
    const Vec3 origin = position + basis.normal * settings.ray_bias;
    Vec3 accumulated{};
    for (u32 sample = 0; sample < sample_count; ++sample) {
        detail::LightmapRng rng(detail::lightmap_sample_seed(settings.seed, texel, sample));
        const f32 r1 = rng.next_f32();
        const f32 r2 = rng.next_f32();
        const f32 radius = std::sqrt(r1);
        const f32 phi = 2.0f * detail::kLightmapPi * r2;
        const Vec3 local{radius * std::cos(phi), radius * std::sin(phi),
                         std::sqrt(std::max(0.0f, 1.0f - r1))};
        const Vec3 direction = normalize(basis.tangent * local.x + basis.bitangent * local.y +
                                         basis.normal * local.z);
        if (length_squared(direction) <= 0.0f) {
            continue;
        }

        Vec3 contribution{};
        const std::optional<LightmapBakeHit> hit =
            tracer.trace(origin, direction, detail::kLightmapLargeDistance);
        if (!hit.has_value()) {
            // `sky_irradiance` is already the cosine-weighted incident E of a fully unoccluded
            // hemisphere, so the estimator adds it once per sample.
            contribution = settings.sky_irradiance;
        } else {
            const Vec3 hit_normal = normalize(hit->normal);
            if (length_squared(hit_normal) > 0.0f) {
                // One diffuse bounce: L_o = albedo/pi * E_hit, and the cosine estimator for E
                // multiplies L_o by pi, leaving albedo * E_hit.
                const Vec3 hit_direct = detail::evaluate_lightmap_direct_directional(
                    lights, hit->position, hit_normal, tracer, settings.ray_bias, true, nullptr,
                    nullptr);
                contribution = hit->albedo * hit_direct;
            }
        }
        accumulated += contribution;
        const f32 weight = lightmap_luminance(contribution);
        direction_sum += direction * weight;
        luminance_sum += weight;
    }
    return accumulated / static_cast<f32>(sample_count);
}

void dilate_bake(LightmapBakeOutput& output, u32 passes) {
    if (passes == 0 || output.width == 0 || output.height == 0) {
        return;
    }
    const u32 width = output.width;
    const u32 height = output.height;
    for (u32 pass = 0; pass < passes; ++pass) {
        std::vector<Vec3> irradiance = output.irradiance;
        std::vector<Vec4> sh = output.sh;
        std::vector<u8> coverage = output.coverage;
        bool changed = false;
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const u32 index = y * width + x;
                if (coverage[index] != 0) {
                    continue;
                }
                Vec3 color_sum{};
                Vec4 sh_sum{};
                u32 count = 0;
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) {
                            continue;
                        }
                        const i32 nx = static_cast<i32>(x) + dx;
                        const i32 ny = static_cast<i32>(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= static_cast<i32>(width) ||
                            ny >= static_cast<i32>(height)) {
                            continue;
                        }
                        const u32 neighbour = static_cast<u32>(ny) * width +
                                              static_cast<u32>(nx);
                        if (coverage[neighbour] == 0) {
                            continue;
                        }
                        color_sum += irradiance[neighbour];
                        sh_sum = sh_sum + sh[neighbour];
                        ++count;
                    }
                }
                if (count == 0) {
                    continue;
                }
                output.irradiance[index] = color_sum / static_cast<f32>(count);
                output.sh[index] = sh_sum * (1.0f / static_cast<f32>(count));
                output.coverage[index] = 1;
                changed = true;
            }
        }
        if (!changed) {
            break;
        }
    }
}

} // namespace

Vec3 evaluate_lightmap_direct(std::span<const LightmapBakeLight> lights, const Vec3& position,
                              const Vec3& normal, const LightmapRayTracer& tracer, f32 ray_bias,
                              bool include_stationary) {
    return detail::evaluate_lightmap_direct_directional(lights, position, normal, tracer,
                                                        ray_bias, include_stationary, nullptr,
                                                        nullptr);
}

LightmapBakeOutput bake_lightmap(std::span<const LightmapBakeTriangle> triangles,
                                 std::span<const LightmapBakeLight> lights,
                                 const LightmapRayTracer& tracer,
                                 const LightmapBakeSettings& settings) {
    LightmapBakeOutput output;
    output.width = settings.width;
    output.height = settings.height;
    output.sample_count = std::max(settings.samples, 1u);
    if (settings.width == 0 || settings.height == 0) {
        return output;
    }

    const usize texel_count = static_cast<usize>(settings.width) * settings.height;
    output.irradiance.assign(texel_count, Vec3{});
    output.sh.assign(texel_count,
                     Vec4{0.0f, 0.0f, 0.0f, kLightmapDefaultDirectionality});
    output.coverage.assign(texel_count, 0);
    output.triangle_index.assign(texel_count, kNoTriangle);

    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const LightmapBakeTriangle& triangle = triangles[triangle_index];
        const TexelRange range =
            triangle_texel_range(triangle, settings.width, settings.height);
        if (!range.valid) {
            continue;
        }
        if (!finite_vec(triangle.position[0]) || !finite_vec(triangle.position[1]) ||
            !finite_vec(triangle.position[2]) || !finite_vec(triangle.normal[0]) ||
            !finite_vec(triangle.normal[1]) || !finite_vec(triangle.normal[2])) {
            continue;
        }

        for (u32 y = range.y0; y <= range.y1; ++y) {
            for (u32 x = range.x0; x <= range.x1; ++x) {
                const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(settings.width),
                              (static_cast<f32>(y) + 0.5f) / static_cast<f32>(settings.height)};
                f32 w0 = 0.0f;
                f32 w1 = 0.0f;
                f32 w2 = 0.0f;
                if (!inside_triangle(uv, triangle.uv, w0, w1, w2)) {
                    continue;
                }
                const usize index = static_cast<usize>(y) * settings.width + x;
                if (output.coverage[index] != 0) {
                    continue;
                }
                const Vec3 position = interpolate(triangle.position, w0, w1, w2);
                const Vec3 normal = normalize(interpolate(triangle.normal, w0, w1, w2));
                if (length_squared(normal) <= 0.0f) {
                    continue;
                }

                Vec3 direction_sum{};
                f32 luminance_sum = 0.0f;
                Vec3 direct{};
                if (settings.bake_direct) {
                    direct = detail::evaluate_lightmap_direct_directional(
                        lights, position, normal, tracer, settings.ray_bias, false,
                        &direction_sum, &luminance_sum);
                }
                const Vec3 indirect = sample_indirect(lights, tracer, settings, position, normal,
                                                      static_cast<u32>(index), direction_sum,
                                                      luminance_sum);
                const Vec3 irradiance = direct + indirect;
                output.irradiance[index] = irradiance;
                const Vec3 incoming =
                    luminance_sum > 0.0f ? normalize(direction_sum) : Vec3{};
                output.sh[index] = lightmap_sh_from_direction(incoming);
                output.coverage[index] = 1;
                output.triangle_index[index] = static_cast<u32>(triangle_index);
            }
        }
    }

    dilate_bake(output, settings.dilation);
    return output;
}

} // namespace whale::renderer
