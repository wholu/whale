// GlintClamps.cpp - The parameter clamps and the ambient blend.
//
// Split out of engine/renderer/src/Glint.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSupport.h.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


#include "GlintSupport.h"

namespace whale::renderer {


bool glint_hzb_traverse_cpu(const GlintHzb& hzb, Vec2 start_uv, Vec2 end_uv, f32 start_depth,
                            f32 end_depth, f32 thickness, f32& out_t, u32& out_steps) {
    out_t = 1.0f;
    out_steps = 0;
    if (hzb.levels.empty() || hzb.width == 0u || hzb.height == 0u) {
        return false;
    }
    const Vec2 start{start_uv.x * static_cast<f32>(hzb.width),
                     start_uv.y * static_cast<f32>(hzb.height)};
    const Vec2 end{end_uv.x * static_cast<f32>(hzb.width),
                   end_uv.y * static_cast<f32>(hzb.height)};
    const Vec2 delta = end - start;
    const f32 length_px = std::sqrt(delta.x * delta.x + delta.y * delta.y);
    if (!(length_px > 1.0e-3f)) {
        return false;
    }
    u32 level = 0u;
    f32 t = 0.0f;
    const f32 step = 1.0f / length_px;
    bool inside = true;
    while (out_steps < kGlintHzbMaxSteps && t < 1.0f && inside) {
        ++out_steps;
        const Vec2 position{start.x + delta.x * t, start.y + delta.y * t};
        if (position.x < 0.0f || position.y < 0.0f || position.x >= static_cast<f32>(hzb.width) ||
            position.y >= static_cast<f32>(hzb.height)) {
            inside = false;
            break;
        }
        const f32 cell = static_cast<f32>(1u << level);
        const u32 x = static_cast<u32>(position.x / cell);
        const u32 y = static_cast<u32>(position.y / cell);
        const f32 maximum = hzb_fetch(hzb, level, x, y);
        const f32 ray_depth = start_depth + (end_depth - start_depth) * t;
        // A zero maximum is an empty cell; the ray cannot hit it. At a coarse level, a potential
        // overlap means descend; only a level-0 cell whose actual depth brackets the ray is a hit.
        const bool potential = maximum > 0.0f && ray_depth <= maximum + thickness;
        if (potential && level > 0u) {
            --level;
            continue;
        }
        if (potential && level == 0u && ray_depth >= maximum - thickness) {
            out_t = t;
            return true;
        }
        // Advance by one cell at the current level. The previous half-cell step plus a 64-step
        // budget stopped short of geometry ~80 px away, which read as a false miss.
        t += step * std::max(cell, 1.0f);
        if (level + 1u < hzb.levels.size()) {
            ++level;
        }
    }
    return false;
}

bool glint_screen_trace_bruteforce_cpu(std::span<const f32> depth, u32 width, u32 height,
                                       Vec2 start_uv, Vec2 end_uv, f32 start_depth,
                                       f32 end_depth, f32 thickness, f32& out_t) {
    out_t = 1.0f;
    if (width == 0u || height == 0u || depth.size() < static_cast<usize>(width) * height) {
        return false;
    }
    const f32 length_uv = length(end_uv - start_uv) * static_cast<f32>(
                              width > height ? width : height);
    const u32 steps = std::max(static_cast<u32>(length_uv * 2.0f), 8u);
    for (u32 index = 1; index <= steps; ++index) {
        const f32 t = static_cast<f32>(index) / static_cast<f32>(steps);
        const Vec2 uv = start_uv + (end_uv - start_uv) * t;
        if (uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f) {
            break;
        }
        const u32 x = std::min(static_cast<u32>(uv.x * static_cast<f32>(width)), width - 1u);
        const u32 y = std::min(static_cast<u32>(uv.y * static_cast<f32>(height)), height - 1u);
        const f32 sample = depth[static_cast<usize>(y) * width + x];
        const f32 ray_depth = start_depth + (end_depth - start_depth) * t;
        if (sample > 0.0f && sample < 1.0f && ray_depth <= sample + thickness &&
            ray_depth >= sample - 0.5f) {
            out_t = t;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// CPU ray tracing and reference update
// ---------------------------------------------------------------------------------------------

bool glint_box_intersect(const GlintBox& box, const Vec3& origin, const Vec3& direction,
                         f32 max_distance, f32& out_distance, Vec3& out_normal) {
    f32 t_min = 0.0f;
    f32 t_max = max_distance;
    i32 axis = -1;
    f32 axis_sign = 1.0f;
    const f32 o[3] = {origin.x, origin.y, origin.z};
    const f32 d[3] = {direction.x, direction.y, direction.z};
    const f32 lo[3] = {box.min.x, box.min.y, box.min.z};
    const f32 hi[3] = {box.max.x, box.max.y, box.max.z};
    for (i32 i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1.0e-8f) {
            if (o[i] < lo[i] || o[i] > hi[i]) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / d[i];
        f32 t0 = (lo[i] - o[i]) * inverse;
        f32 t1 = (hi[i] - o[i]) * inverse;
        f32 sign = -1.0f;
        if (t0 > t1) {
            std::swap(t0, t1);
            sign = 1.0f;
        }
        if (t0 > t_min) {
            t_min = t0;
            axis = i;
            axis_sign = sign;
        }
        t_max = std::min(t_max, t1);
        if (t_min > t_max) {
            return false;
        }
    }
    if (axis < 0 || t_min <= 0.0f) {
        return false;
    }
    out_distance = t_min;
    out_normal = Vec3::zero();
    if (axis == 0) {
        out_normal.x = axis_sign;
    } else if (axis == 1) {
        out_normal.y = axis_sign;
    } else {
        out_normal.z = axis_sign;
    }
    return true;
}

bool glint_occluded(std::span<const GlintBox> boxes, const Vec3& origin, const Vec3& direction,
                    f32 max_distance) {
    for (const GlintBox& box : boxes) {
        f32 distance = 0.0f;
        Vec3 normal;
        if (glint_box_intersect(box, origin, direction, max_distance, distance, normal) &&
            distance > 1.0e-4f) {
            return true;
        }
    }
    return false;
}

Vec3 glint_clamp_ray_radiance(const Vec3& radiance, f32 limit) {
    const f32 safe_limit = glint_clamp_ray_radiance(limit);
    return {std::clamp(radiance.x, 0.0f, safe_limit), std::clamp(radiance.y, 0.0f, safe_limit),
            std::clamp(radiance.z, 0.0f, safe_limit)};
}

Vec3 glint_trace_radiance_cpu(const GlintBox& box, const Vec3& normal, const GlintSun& sun,
                              const Vec3& albedo) {
    const f32 no_l = std::max(dot(normal, safe_light_direction(sun.direction)), 0.0f);
    const Vec3 radiance = albedo * (sun.ambient + sun.color * (no_l / kPi)) + albedo * box.emissive;
    return glint_clamp_ray_radiance(radiance, kGlintMaxRayRadiance);
}

GlintProbeUpdate glint_update_probe_cpu(const GlintVolume& volume,
                                        std::span<const GlintRaySample> rays,
                                        std::span<const Vec3> previous_irradiance,
                                        std::span<const Vec2> previous_moments,
                                        const Vec3& previous_offset, u32 frame_index) {
    GlintProbeUpdate result;
    result.offset = previous_offset;

    const u32 irradiance_count = kGlintIrradianceTexels * kGlintIrradianceTexels;
    const u32 depth_count = kGlintDepthTexels * kGlintDepthTexels;
    std::vector<Vec3> irradiance_sum(irradiance_count, Vec3::zero());
    std::vector<f32> irradiance_weight(irradiance_count, 0.0f);
    std::vector<f32> depth_sum(depth_count, 0.0f);
    std::vector<f32> depth_squared_sum(depth_count, 0.0f);
    std::vector<f32> depth_weight(depth_count, 0.0f);

    for (const GlintRaySample& ray : rays) {
        const Vec3 direction = normalize(ray.direction);
        // Irradiance: tent splat with a cosine lobe around the texel centre.
        const Vec2 encoded = glint_octahedral_encode(direction);
        const f32 px = (encoded.x * 0.5f + 0.5f) * static_cast<f32>(kGlintIrradianceTexels) - 0.5f;
        const f32 py = (encoded.y * 0.5f + 0.5f) * static_cast<f32>(kGlintIrradianceTexels) - 0.5f;
        const i32 base_x = static_cast<i32>(std::floor(px));
        const i32 base_y = static_cast<i32>(std::floor(py));
        for (i32 oy = 0; oy <= 1; ++oy) {
            for (i32 ox = 0; ox <= 1; ++ox) {
                const i32 x = base_x + ox;
                const i32 y = base_y + oy;
                if (x < 0 || y < 0 || x >= static_cast<i32>(kGlintIrradianceTexels) ||
                    y >= static_cast<i32>(kGlintIrradianceTexels)) {
                    continue;
                }
                const f32 tx = 1.0f - std::fabs(px - static_cast<f32>(x));
                const f32 ty = 1.0f - std::fabs(py - static_cast<f32>(y));
                const f32 tent = std::max(0.0f, tx) * std::max(0.0f, ty);
                if (tent <= 0.0f) {
                    continue;
                }
                const Vec3 texel_direction = glint_octahedral_texel_direction(
                    static_cast<u32>(x), static_cast<u32>(y), kGlintIrradianceTexels);
                const f32 cosine = std::max(dot(direction, texel_direction), 0.0f);
                const f32 weight = tent * cosine;
                if (weight <= 0.0f) {
                    continue;
                }
                const usize index = static_cast<usize>(y) * kGlintIrradianceTexels +
                                    static_cast<usize>(x);
                irradiance_sum[index] += ray.radiance * weight;
                irradiance_weight[index] += weight;
            }
        }

        // Depth moments: tent splat of the distance.
        const f32 dpx = (encoded.x * 0.5f + 0.5f) * static_cast<f32>(kGlintDepthTexels) - 0.5f;
        const f32 dpy = (encoded.y * 0.5f + 0.5f) * static_cast<f32>(kGlintDepthTexels) - 0.5f;
        const i32 dbase_x = static_cast<i32>(std::floor(dpx));
        const i32 dbase_y = static_cast<i32>(std::floor(dpy));
        const f32 distance = ray.hit ? ray.distance : volume.max_distance;
        for (i32 oy = 0; oy <= 1; ++oy) {
            for (i32 ox = 0; ox <= 1; ++ox) {
                const i32 x = dbase_x + ox;
                const i32 y = dbase_y + oy;
                if (x < 0 || y < 0 || x >= static_cast<i32>(kGlintDepthTexels) ||
                    y >= static_cast<i32>(kGlintDepthTexels)) {
                    continue;
                }
                const f32 tx = 1.0f - std::fabs(dpx - static_cast<f32>(x));
                const f32 ty = 1.0f - std::fabs(dpy - static_cast<f32>(y));
                const f32 weight = std::max(0.0f, tx) * std::max(0.0f, ty);
                if (weight <= 0.0f) {
                    continue;
                }
                const usize index = static_cast<usize>(y) * kGlintDepthTexels +
                                    static_cast<usize>(x);
                depth_sum[index] += distance * weight;
                depth_squared_sum[index] += distance * distance * weight;
                depth_weight[index] += weight;
            }
        }
    }

    for (u32 index = 0; index < irradiance_count; ++index) {
        const f32 weight = irradiance_weight[index];
        Vec3 current = weight > 1.0e-6f ? irradiance_sum[index] / weight : Vec3::zero();
        const usize previous_index = static_cast<usize>(index);
        const Vec3 previous = previous_index < previous_irradiance.size()
                                  ? previous_irradiance[previous_index]
                                  : Vec3::zero();
        if (frame_index > 0 && previous_index < previous_irradiance.size() && weight > 1.0e-6f) {
            const f32 alpha = glint_hysteresis_alpha(
                volume.hysteresis, (previous.x + previous.y + previous.z) / 3.0f,
                (current.x + current.y + current.z) / 3.0f);
            current = previous + (current - previous) * alpha;
        } else if (weight <= 1.0e-6f) {
            current = previous;
        }
        result.irradiance[index] = current;
    }

    for (u32 index = 0; index < depth_count; ++index) {
        const f32 weight = depth_weight[index];
        Vec2 current{};
        if (weight > 1.0e-6f) {
            current = Vec2{depth_sum[index] / weight, depth_squared_sum[index] / weight};
        } else if (index < previous_moments.size()) {
            current = previous_moments[index];
        }
        if (frame_index > 0 && index < previous_moments.size() && weight > 1.0e-6f) {
            const Vec2 previous = previous_moments[index];
            current = previous + (current - previous) * 0.2f;
        }
        result.moments[index] = current;
    }
    return result;
}

GlintStochasticCorner glint_stochastic_trilinear_corner(f32 tx, f32 ty, f32 tz,
                                                        f32 random) noexcept {
    const f32 w[8] = {(1.0f - tx) * (1.0f - ty) * (1.0f - tz), tx * (1.0f - ty) * (1.0f - tz),
                      (1.0f - tx) * ty * (1.0f - tz),           tx * ty * (1.0f - tz),
                      (1.0f - tx) * (1.0f - ty) * tz,           tx * (1.0f - ty) * tz,
                      (1.0f - tx) * ty * tz,                    tx * ty * tz};
    f32 total = 0.0f;
    for (u32 i = 0; i < 8u; ++i) {
        total += w[i];
    }
    const f32 r = std::clamp(random, 0.0f, 1.0f) * total;
    f32 consumed = 0.0f;
    for (u32 i = 0; i < 8u; ++i) {
        consumed += w[i];
        if (r <= consumed && w[i] > 0.0f) {
            return GlintStochasticCorner{i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u};
        }
    }
    return GlintStochasticCorner{1u, 1u, 1u};
}

namespace {

[[nodiscard]] u32 reverse_bits32(u32 value) noexcept {
    value = ((value & 0x55555555u) << 1u) | ((value >> 1u) & 0x55555555u);
    value = ((value & 0x33333333u) << 2u) | ((value >> 2u) & 0x33333333u);
    value = ((value & 0x0F0F0F0Fu) << 4u) | ((value >> 4u) & 0x0F0F0F0Fu);
    value = ((value & 0x00FF00FFu) << 8u) | ((value >> 8u) & 0x00FF00FFu);
    return (value << 16u) | (value >> 16u);
}

} // namespace

Vec2 glint_hammersley16(u32 index, u32 num_samples, u32 scramble_x,
                            u32 scramble_y) noexcept {
    if (num_samples == 0u) {
        return Vec2{};
    }
    const f32 e1 = std::fmod(static_cast<f32>(index) / static_cast<f32>(num_samples) +
                                 static_cast<f32>(scramble_x & 0xFFFFu) / 65536.0f,
                             1.0f);
    const u32 reversed_high = reverse_bits32(index) >> 16u;
    const f32 e2 = static_cast<f32>(reversed_high ^ (scramble_y & 0xFFFFu)) / 65536.0f;
    return Vec2{e1, e2};
}

Vec2 glint_r2_sequence(u32 index) noexcept {
    constexpr f64 kPhi = 1.324717957244746;
    constexpr f64 kA0 = 1.0 / kPhi;
    constexpr f64 kA1 = 1.0 / (kPhi * kPhi);
    const f64 x = kA0 * static_cast<f64>(index);
    const f64 y = kA1 * static_cast<f64>(index);
    return Vec2{static_cast<f32>(x - std::floor(x)), static_cast<f32>(y - std::floor(y))};
}

u32 glint_probe_max_frames(u32 base, f32 update_speed, bool editing) noexcept {
    // round(Base / sqrt(clamp(Speed, 0.5, 8)) * (Editing ? 0.5: 1)).
    const f32 speed = std::isfinite(update_speed) ? std::clamp(update_speed, 0.5f, 8.0f) : 1.0f;
    const f32 scale = editing ? 0.5f : 1.0f;
    const f32 value = static_cast<f32>(base) / std::sqrt(speed) * scale;
    const u32 result = static_cast<u32>(std::floor(value + 0.5f));
    return std::max(result, 1u);
}

Vec3 glint_rand3d_pcg16(i32 x, i32 y, i32 z) noexcept {
    // Rand3DPCG16: LCG then three MAD Feistel rounds, top 16 bits.
    u32 vx = static_cast<u32>(x);
    u32 vy = static_cast<u32>(y);
    u32 vz = static_cast<u32>(z);
    vx = vx * 1664525u + 1013904223u;
    vy = vy * 1664525u + 1013904223u;
    vz = vz * 1664525u + 1013904223u;
    vx += vy * vz;
    vy += vz * vx;
    vz += vx * vy;
    vx += vy * vz;
    vy += vz * vx;
    vz += vx * vy;
    return {static_cast<f32>(vx >> 16u), static_cast<f32>(vy >> 16u),
            static_cast<f32>(vz >> 16u)};
}

Vec3 glint_path_random16(u32 tile_x, u32 tile_y, u32 dimension,
                             u32 frame_index, u32 bounce_index, u32 max_bounces) noexcept {
    // GetPathRandomSeed = int3(TileCoord, FirstDimension + Dimension),
    // FirstDimension = (FrameIndex * MaxBounces + BounceIndex) * PATH_RANDOM_NUM_DIMENSIONS.

    // with a fixed three, which is what Rand3DPCG16 returns.
    constexpr u32 kPathRandomNumDimensions = 3u;
    const u32 first_dimension =
        (frame_index * std::max(max_bounces, 1u) + bounce_index) * kPathRandomNumDimensions;
    const Vec3 bits = glint_rand3d_pcg16(
        static_cast<i32>(tile_x), static_cast<i32>(tile_y),
        static_cast<i32>(first_dimension + dimension));
    return {std::fmin(bits.x / 65536.0f, 0.99999f), std::fmin(bits.y / 65536.0f, 0.99999f),
            std::fmin(bits.z / 65536.0f, 0.99999f)};
}

f32 glint_weighted_blended_weight(f32 depth, f32 depth_start, f32 exponent) noexcept {
    if (!(depth_start > 0.0f) || !std::isfinite(depth_start) || !std::isfinite(depth) ||
        !std::isfinite(exponent)) {
        return 1.0f;
    }
    constexpr f32 kMinTransmittance = 1.0f / 255.0f;
    const f32 relative = std::max(depth / depth_start, 1.0f);
    return std::max(std::pow(relative, -exponent), kMinTransmittance);
}

f32 glint_specular_dominant_dir_factor(f32 roughness) noexcept {
    if (!std::isfinite(roughness)) {
        return 0.0f;
    }
    const f32 r = std::clamp(roughness, 0.0f, 1.0f);
    const f32 s = 1.0f - r;
    return s * (std::sqrt(s) + r);
}

f32 glint_specular_lobe_half_angle(f32 roughness) noexcept {
    // AtanFast((Pow2(Roughness) * 0.75) / (1 - 0.75)) == atan(3 * r^2).
    // Non-finite roughness maps to 0 (a degenerate lobe), matching a clamped input.
    if (!std::isfinite(roughness)) {
        return 0.0f;
    }
    const f32 r = std::clamp(roughness, 0.0f, 1.0f);
    return std::atan(3.0f * r * r);
}

Vec2 glint_cosine_sample_inverse(const Vec3& direction) noexcept {
    const f32 length_sq = dot(direction, direction);
    if (!std::isfinite(length_sq) || length_sq < 1.0e-12f) {
        return Vec2{};
    }
    const Vec3 unit = direction / std::sqrt(length_sq);
    const f32 cos_theta = std::clamp(unit.z, -1.0f, 1.0f);
    const f32 phi = std::atan2(-unit.y, -unit.x) + kPi;
    const f32 u = std::fmod(phi / (2.0f * kPi) + 1.0f, 1.0f);
    return Vec2{u, cos_theta * cos_theta};
}

GlintStochasticCornerPair glint_two_stochastic_corners(f32 tx, f32 ty, f32 tz,
                                                          f32 random) noexcept {
    const f32 r = std::clamp(random, 0.0f, 1.0f);
    return GlintStochasticCornerPair{glint_stochastic_trilinear_corner(tx, ty, tz, r * 0.5f),
                                     glint_stochastic_trilinear_corner(tx, ty, tz, (r + 1.0f) * 0.5f)};
}

GlintParallaxResult glint_sphere_parallax(const Vec3& sample_position,
                                             const Vec3& world_direction,
                                             const Vec3& probe_position, f32 radius) noexcept {
    GlintParallaxResult result;
    result.direction = world_direction;
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(world_direction.x) ||
        !std::isfinite(world_direction.y) || !std::isfinite(world_direction.z)) {
        return result;
    }
    const Vec3 oc = sample_position - probe_position;
    const f32 b = dot(oc, world_direction);
    const f32 c = dot(oc, oc) - radius * radius;
    const f32 discriminant = b * b - c;
    if (!std::isfinite(discriminant) || discriminant < 0.0f) {
        return result; // no hit: keep the original direction
    }
    const f32 t = -b + std::sqrt(discriminant);
    if (!(t > 0.0f)) {
        return result;
    }
    const Vec3 intersection = sample_position + world_direction * t;
    const Vec3 reprojected = intersection - probe_position;
    const f32 denominator = radius * dot(reprojected, world_direction);
    if (!(std::fabs(denominator) > 1.0e-8f)) {
        return result; // grazing / degenerate: avoid division blow-up
    }
    result.direction = reprojected;
    result.correction = (t * t) / denominator;
    result.hit = true;
    if (!std::isfinite(result.correction) || result.correction <= 0.0f) {
        result.correction = 1.0f;
    }
    return result;
}

GlintFieldSample glint_sample_field_cpu(const GlintVolume& volume, const Vec3& position,
                                        const Vec3& normal, std::span<const Vec3> irradiance,
                                        std::span<const Vec2> moments,
                                        std::span<const Vec3> probe_offsets,
                                        std::span<const u8> probe_validity,
                                        std::span<const u8> probe_stale, f32 stochastic_random) {
    GlintFieldSample result{};
    if (!volume.valid()) {
        return result;
    }
    // Every comparison below is ordered, and a NaN fails both sides of each one: without this
    // guard a non-finite position passed the "outside the volume" test and reached the f32->i32
    // conversion that builds the stencil base, which is undefined for a value the int cannot hold.
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
        return result;
    }
    const Vec3 extent_max = volume.origin + volume.extent;
    if (position.x < volume.origin.x || position.y < volume.origin.y ||
        position.z < volume.origin.z || position.x > extent_max.x || position.y > extent_max.y ||
        position.z > extent_max.z) {
        return result;
    }
    const Vec3 step = volume.spacing();
    const Vec3 coordinate{(position.x - volume.origin.x) / step.x - 0.5f,
                          (position.y - volume.origin.y) / step.y - 0.5f,
                          (position.z - volume.origin.z) / step.z - 0.5f};
    const f32 fx = std::floor(coordinate.x);
    const f32 fy = std::floor(coordinate.y);
    const f32 fz = std::floor(coordinate.z);
    const i32 base_x = std::clamp(static_cast<i32>(fx), 0,
                                  static_cast<i32>(volume.dims[0]) - 2);
    const i32 base_y = std::clamp(static_cast<i32>(fy), 0,
                                  static_cast<i32>(volume.dims[1]) - 2);
    const i32 base_z = std::clamp(static_cast<i32>(fz), 0,
                                  static_cast<i32>(volume.dims[2]) - 2);
    // The corner clamp and the fractional coordinate must agree. Recomputing the fraction from
    // the clamped base makes the sample at the volume min/max use the border probes instead of
    // interpolating from an off-by-one corner.
    const f32 tx = std::clamp(coordinate.x - static_cast<f32>(base_x), 0.0f, 1.0f);
    const f32 ty = std::clamp(coordinate.y - static_cast<f32>(base_y), 0.0f, 1.0f);
    const f32 tz = std::clamp(coordinate.z - static_cast<f32>(base_z), 0.0f, 1.0f);

    // Normalised position inside the volume, used for the side/top edge fade. The bottom face
    // sits on the ground plane, so it is not faded.
    const Vec3 local{(position.x - volume.origin.x) / volume.extent.x,
                     (position.y - volume.origin.y) / volume.extent.y,
                     (position.z - volume.origin.z) / volume.extent.z};
    const f32 edge_distance =
        std::min({local.x, 1.0f - local.x, 1.0f - local.y, local.z, 1.0f - local.z});
    const f32 edge_span = std::max(kGlintEdgeFade, 1.0e-4f);
    const f32 edge_t = std::clamp(edge_distance / edge_span, 0.0f, 1.0f);
    result.edge_fade = edge_t * edge_t * (3.0f - 2.0f * edge_t);

    Vec3 sum = Vec3::zero();
    f32 total_weight = 0.0f;
    f32 valid_trilinear = 0.0f;
    f32 total_trilinear = 0.0f;
    f32 visibility_support = 0.0f;
    // The irradiance octahedron stores E/pi per incoming direction, so it is sampled along the
    // shading normal for every probe. The depth moments are sampled along the probe-to-pixel
    // direction. Swapping the two roles makes the field return the surface's own radiance.
    const Vec3 irradiance_direction = normalize(normal);
    const GlintStochasticCorner chosen =
        stochastic_random >= 0.0f
            ? glint_stochastic_trilinear_corner(tx, ty, tz, stochastic_random)
            : GlintStochasticCorner{2u, 2u, 2u}; // 2 = all corners (v1 path)
    for (u32 oz = chosen.z == 2u ? 0u : chosen.z; oz <= (chosen.z == 2u ? 1u : chosen.z); ++oz) {
        for (u32 oy = chosen.y == 2u ? 0u : chosen.y; oy <= (chosen.y == 2u ? 1u : chosen.y); ++oy) {
            for (u32 ox = chosen.x == 2u ? 0u : chosen.x; ox <= (chosen.x == 2u ? 1u : chosen.x); ++ox) {
                const f32 weight_x = ox == 0 ? 1.0f - tx : tx;
                const f32 weight_y = oy == 0 ? 1.0f - ty : ty;
                const f32 weight_z = oz == 0 ? 1.0f - tz : tz;
                const f32 trilinear = weight_x * weight_y * weight_z;
                total_trilinear += trilinear;
                const u32 probe = volume.index(static_cast<u32>(base_x + static_cast<i32>(ox)),
                                               static_cast<u32>(base_y + static_cast<i32>(oy)),
                                               static_cast<u32>(base_z + static_cast<i32>(oz)));
                if (!probe_stale.empty() &&
                    (probe >= probe_stale.size() || probe_stale[probe] != 0)) {
                    continue;
                }
                if (!probe_validity.empty() &&
                    (probe >= probe_validity.size() || probe_validity[probe] == 0)) {
                    continue;
                }
                const Vec3 probe_position = volume.position(probe) +
                                            (probe < probe_offsets.size() ? probe_offsets[probe]
                                                                          : Vec3{});
                const Vec3 to_probe = probe_position - position;
                const f32 distance = length(to_probe);
                if (distance <= 1.0e-5f) {
                    continue;
                }
                // Count the probe as valid only after the degenerate-distance rejection, matching
                // the shader's ordering (depth-alpha test precedes the valid_trilinear sum).
                valid_trilinear += trilinear;
                const Vec3 direction = -to_probe / distance;
                const Vec2 depth_sample =
                    sample_octahedral_rg(moments, probe, kGlintDepthTexels, direction);
                const f32 biased_distance = distance * (1.0f - volume.depth_bias);
                const f32 visibility =
                    glint_chebyshev_visibility(depth_sample.x, depth_sample.y, biased_distance);
                visibility_support += trilinear * visibility;
                const f32 normal_weight = glint_probe_normal_weight(to_probe, normal);
                f32 weight = trilinear * normal_weight * visibility;
                weight = glint_weight_crush(weight);
                if (weight <= 1.0e-4f) {
                    continue;
                }
                const Vec3 irradiance_sample =
                    sample_octahedral_rgb(irradiance, probe, kGlintIrradianceTexels,
                                          irradiance_direction);
                sum += irradiance_sample * weight;
                total_weight += weight;
                ++result.probes_used;
            }
        }
    }
    result.valid_fraction =
        total_trilinear > 1.0e-5f ? std::clamp(valid_trilinear / total_trilinear, 0.0f, 1.0f) : 0.0f;
    result.confidence = std::clamp(visibility_support / std::max(kGlintFullSupport, 1.0e-4f), 0.0f,
                                   1.0f);
    result.weight = total_weight;
    if (total_weight > 1.0e-5f) {
        result.irradiance = sum / total_weight;
    }
    // No usable weighted average (every corner crushed by visibility) must fall back exactly,
    // not blend a zero probe term into the IBL.
    const f32 normalisation_gate = total_weight > 1.0e-5f ? 1.0f : 0.0f;
    result.coverage =
        result.valid_fraction * result.edge_fade * result.confidence * normalisation_gate;
    return result;
}

f32 glint_clamp_intensity(f32 intensity) {
    if (!(intensity == intensity)) {
        return kGlintDefaultIntensity;
    }
    return std::clamp(intensity, kGlintMinIntensity, kGlintMaxIntensity);
}

f32 glint_clamp_ray_radiance(f32 max_radiance) {
    if (!(max_radiance > 0.0f)) {
        return kGlintMaxRayRadiance;
    }
    return max_radiance;
}

f32 glint_clamp_tightness(f32 expand) {
    if (!(expand == expand)) {
        return kGlintClampExpand;
    }
    return std::clamp(expand, 0.0f, 1.0f);
}

GlintAmbientBlend glint_blend_diffuse_ambient(bool enabled, f32 intensity,
                                              const Vec3& probe_irradiance, f32 coverage,
                                              const Vec3& ibl_diffuse, const Vec3& albedo,
                                              const Vec3& kd, f32 ao) {
    GlintAmbientBlend result{ibl_diffuse, 0.0f};
    if (!enabled) {
        return result;
    }
    // Reject non-finite radiance before it reaches the blend: a single bad probe must fall back
    // to the IBL instead of poisoning the pixel (and later showing up as the magenta NaN view).
    const Vec3 probe = probe_irradiance * glint_clamp_intensity(intensity);
    if (!(probe.x == probe.x) || !(probe.y == probe.y) || !(probe.z == probe.z) ||
        std::fabs(probe.x) > 1.0e6f || std::fabs(probe.y) > 1.0e6f ||
        std::fabs(probe.z) > 1.0e6f) {
        return result;
    }
    const f32 blend = std::clamp(coverage, 0.0f, 1.0f);
    if (blend <= 0.0f) {
        return result;
    }
    const Vec3 probe_diffuse = albedo * kd *
                               Vec3{std::max(probe.x, 0.0f), std::max(probe.y, 0.0f),
                                    std::max(probe.z, 0.0f)} *
                               ao;
    // Replacement, not addition: the probe field is an estimate of the same diffuse ambient
    // integral the IBL cube evaluates, so the two must never be summed.
    result.diffuse = ibl_diffuse + (probe_diffuse - ibl_diffuse) * blend;
    result.coverage = blend;
    return result;
}

// ---------------------------------------------------------------------------------------------
// GPU pass
// ---------------------------------------------------------------------------------------------

} // namespace whale::renderer
