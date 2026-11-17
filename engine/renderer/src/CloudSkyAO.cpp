#include "whale/renderer/CloudSkyAO.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kKilometreToMetre = 1000.0f;
constexpr f32 kMetreToKilometre = 0.001f;
constexpr f32 kPi = 3.14159265358979323846f;
// the reference hard-codes a 4x4 loop in the SkyAO permutation (VolumetricCloud.usf:2033-2060).
constexpr f32 kSkyAOSamplesPerAxis = 4.0f;
constexpr f32 kSkyAOSampleCount = kSkyAOSamplesPerAxis * kSkyAOSamplesPerAxis;

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

// VolumetricCloudRendering.cpp:1833-1836: floor((value + 0.5 * grid) / grid) * grid.
f32 snap_to_grid(f32 value, f32 grid) {
    if (!(grid > 0.0f)) {
        return value;
    }
    return std::floor((value + 0.5f * grid) / grid) * grid;
}

struct BilinearTexel {
    f32 front_depth_km = 0.0f;
    f32 mean_extinction = 0.0f;
    f32 max_optical_depth = 0.0f;
};

// Bilinear fetch with an edge clamp. the reference's TStaticSamplerState<SF_Bilinear> defaults to wrap, but
// the AO offsets are a few kilometres inside a 150 km map, so clamp is equivalent for the
// supported shell and avoids a hard wrap seam at the map border.
BilinearTexel bilinear_sample(std::span<const CloudShadowTexel> map, u32 resolution, f32 u,
                              f32 v) {
    const f32 x = saturate(u) * static_cast<f32>(resolution) - 0.5f;
    const f32 y = saturate(v) * static_cast<f32>(resolution) - 0.5f;
 // saturate() passes a NaN through (both clamp comparisons fail), and the
 // static_cast<i32> below is undefined for a NaN or out-of-range coordinate. The
 // sibling sampler in CloudShadow.cpp guards the same way; return the zero texel
 // (a finite fallback) instead of casting.
    if (!(x >= -0.5f && x <= static_cast<f32>(resolution) - 0.5f && y >= -0.5f &&
          y <= static_cast<f32>(resolution) - 0.5f)) {
        return {};
    }
    const f32 x_floor = std::floor(x);
    const f32 y_floor = std::floor(y);
    const f32 tx = x - x_floor;
    const f32 ty = y - y_floor;

    const auto clamp_index = [resolution](f32 value) {
        return std::clamp(static_cast<i32>(value), 0, static_cast<i32>(resolution) - 1);
    };
    const i32 x0 = clamp_index(x_floor);
    const i32 y0 = clamp_index(y_floor);
    const i32 x1 = clamp_index(x_floor + 1.0f);
    const i32 y1 = clamp_index(y_floor + 1.0f);
    const auto fetch = [&map, resolution](i32 x, i32 y) -> const CloudShadowTexel& {
        return map[static_cast<usize>(y) * resolution + static_cast<usize>(x)];
    };

    const CloudShadowTexel& t00 = fetch(x0, y0);
    const CloudShadowTexel& t10 = fetch(x1, y0);
    const CloudShadowTexel& t01 = fetch(x0, y1);
    const CloudShadowTexel& t11 = fetch(x1, y1);
    const auto bilerp = [tx, ty](f32 c00, f32 c10, f32 c01, f32 c11) {
        const f32 top = c00 + (c10 - c00) * tx;
        const f32 bottom = c01 + (c11 - c01) * tx;
        return top + (bottom - top) * ty;
    };

    BilinearTexel result;
    result.front_depth_km =
        bilerp(t00.front_depth_km, t10.front_depth_km, t01.front_depth_km, t11.front_depth_km);
    result.mean_extinction =
        bilerp(t00.mean_extinction, t10.mean_extinction, t01.mean_extinction,
               t11.mean_extinction);
    result.max_optical_depth =
        bilerp(t00.max_optical_depth, t10.max_optical_depth, t01.max_optical_depth,
               t11.max_optical_depth);
    return result;
}

} // namespace

u32 cloud_sky_ao_resolution(f32 resolution_scale, u32 max_resolution) {
    if (!(resolution_scale > 0.0f) || max_resolution == 0) {
        return 0;
    }
 // VolumetricCloudRendering.cpp:462: int32(512.0f * scale), then min with the cvar.
    const f32 scaled = 512.0f * resolution_scale;
    const u32 base = scaled >= 1.0f ? static_cast<u32>(scaled) : 0;
    return std::min(base, max_resolution);
}

CloudShadowFrame build_cloud_sky_ao_frame(const Vec3& camera_m, const CloudLayerParams& layer,
                                          const CloudSkyAOSettings& settings) {
    CloudShadowFrame frame;
    if (!cloud_layer_valid(layer) || !(settings.extent_km > 0.0f) ||
        !std::isfinite(settings.extent_km) || settings.resolution == 0) {
        return frame;
    }

    const f32 planet_radius_km = layer.planet_radius_km;
    const Vec3 planet_center_km{0.0f, -planet_radius_km, 0.0f};
    const Vec3 camera_km = camera_m * kMetreToKilometre;
    Vec3 planet_to_camera = normalize(camera_km - planet_center_km);
    if (length_squared(planet_to_camera) <= 0.0f) {
        planet_to_camera = Vec3::unit_y();
    }

 // VolumetricCloudRendering.cpp:1827-1830: the look-at point is the planet surface under the
 // camera, then snapped to the world-size grid (1833-1836).
    Vec3 look_at_m = (planet_center_km + planet_to_camera * planet_radius_km) *
                     kKilometreToMetre;
    const f32 snap_m = settings.snap_km * kKilometreToMetre;
    look_at_m.x = snap_to_grid(look_at_m.x, snap_m);
    look_at_m.y = snap_to_grid(look_at_m.y, snap_m);
    look_at_m.z = snap_to_grid(look_at_m.z, snap_m);

 // VolumetricCloudRendering.cpp:1841-1843: the direction points from the surface toward the
 // planet centre, i.e. down toward the ground when the light plane sits above the clouds.
    Vec3 trace_direction = planet_center_km * kKilometreToMetre - look_at_m;
    trace_direction = normalize(trace_direction);
    if (length_squared(trace_direction) <= 0.0f) {
        trace_direction = Vec3{0.0f, -1.0f, 0.0f};
    }

 // VolumetricCloudRendering.cpp:1812-1819.
    const f32 extent_m = settings.extent_km * kKilometreToMetre;
    const f32 volume_depth_range_m =
        (layer.bottom_altitude_km + layer.layer_height_km) * kKilometreToMetre + snap_m;
    const f32 far_plane_m = 2.0f * volume_depth_range_m;
    const Vec3 light_position_m = look_at_m - trace_direction * volume_depth_range_m;

 // VolumetricCloudRendering.cpp:1845-1846: fall back to the forward axis when the trace is
 // nearly parallel to world up. The project is Y-up, so use +Z like the sun-shadow frame.
    const Vec3 up = std::fabs(trace_direction.y) > 0.99f ? Vec3::unit_z() : Vec3::unit_y();
    const Mat4 view = Mat4::look_at_rh(light_position_m, look_at_m, up);
    const Mat4 projection =
        Mat4::ortho_rh_zo(-extent_m, extent_m, -extent_m, extent_m, 0.0f, far_plane_m);
    const Mat4 world_to_light_clip = projection * view;

    frame.world_to_light_clip = world_to_light_clip;
    frame.light_clip_to_world = world_to_light_clip.inverse();
    frame.light_direction = trace_direction;
    frame.look_at_m = look_at_m;
    frame.light_position_m = light_position_m;
    frame.far_depth_km = far_plane_m * kMetreToKilometre;
    frame.extent_km = settings.extent_km;
    frame.sample_count = std::max(settings.trace_sample_count, 1.0f);
    frame.strength = std::max(settings.strength, 0.0f);
    frame.depth_bias_km = 0.0f;
    frame.resolution = settings.resolution;
    frame.valid = true;
    return frame;
}

CloudSkyAOFilterConstants
make_cloud_sky_ao_filter_constants(const CloudLayerParams& layer,
                                   const CloudSkyAOSettings& settings) {
    CloudSkyAOFilterConstants constants;
    constants.resolution = settings.resolution;
    constants.extent_km = settings.extent_km;
 // VolumetricCloudRendering.cpp:1922-1941.
    constants.layer_start_height_km = layer.bottom_altitude_km;
    constants.aperture_scale_mul = std::clamp(settings.aperture_scale, 0.0f, 1.0f);
    constants.aperture_scale_add = 1.0f - constants.aperture_scale_mul;
    return constants;
}

Vec3 uniform_sample_hemisphere(f32 u, f32 v) {
 // MonteCarlo.ush:234-246, kept in the filter's local Z-up space: x/y are the horizontal map
 // axes and z is the cosine-weighted elevation. The Y-up mapping happens in the consumer.
    const f32 phi = 2.0f * kPi * u;
    const f32 cos_theta = saturate(v);
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    return Vec3{sin_theta * std::cos(phi), sin_theta * std::sin(phi), cos_theta};
}

std::vector<CloudShadowTexel> filter_cloud_sky_ao(std::span<const CloudShadowTexel> src,
                                                  u32 resolution,
                                                  const CloudSkyAOFilterConstants& constants) {
    std::vector<CloudShadowTexel> out;
    if (resolution == 0 || !(constants.extent_km > 0.0f) ||
        src.size() < static_cast<usize>(resolution) * resolution) {
        return out;
    }

 // VolumetricCloudRendering.cpp:1966-1967. the reference divides the half-extent by the resolution even
 // though the ortho box is two half-extents wide; this is ported verbatim so the CPU filter and
 // cloud_sky_ao_filter.comp agree.
    const f32 extent_m = constants.extent_km * kKilometreToMetre;
    const f32 texel_world_size_m = extent_m / static_cast<f32>(resolution);
    if (!(texel_world_size_m > 0.0f)) {
        return out;
    }
    const f32 layer_start_height_m = constants.layer_start_height_km * kKilometreToMetre;
    const f32 inverse_resolution = 1.0f / static_cast<f32>(resolution);
 // UVOffset = WorldOffset * (1 / texelWorldSize) * (1 / resolution).
    const f32 world_to_uv = 1.0f / (texel_world_size_m * static_cast<f32>(resolution));

    out.resize(static_cast<usize>(resolution) * resolution);
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const f32 center_u = (static_cast<f32>(x) + 0.5f) * inverse_resolution;
            const f32 center_v = (static_cast<f32>(y) + 0.5f) * inverse_resolution;

            f32 depth_sum = 0.0f;
            f32 extinction_sum = 0.0f;
            f32 transmittance_sum = 0.0f;
 // VolumetricCloud.usf:2033-2058. U and V advance by 1 while the loop bound is 4, so
 // the two inner coordinates take the values 0.125, 1.125, 2.125 and 3.125.
            for (f32 sample_u = 0.5f / kSkyAOSamplesPerAxis;
                 sample_u < kSkyAOSamplesPerAxis; sample_u += 1.0f) {
                for (f32 sample_v = 0.5f / kSkyAOSamplesPerAxis;
                     sample_v < kSkyAOSamplesPerAxis; sample_v += 1.0f) {
                    const f32 zeta_u = sample_u / kSkyAOSamplesPerAxis;
                    const f32 zeta_v =
                        constants.aperture_scale_add +
                        constants.aperture_scale_mul * (sample_v / kSkyAOSamplesPerAxis);
                    const Vec3 direction = uniform_sample_hemisphere(zeta_u, zeta_v);
                    const f32 horizontal_scale =
                        layer_start_height_m / std::max(1.0e-7f, direction.z);
                    const f32 offset_u = direction.x * horizontal_scale * world_to_uv;
                    const f32 offset_v = direction.y * horizontal_scale * world_to_uv;

                    const BilinearTexel data = bilinear_sample(
                        src, resolution, center_u + offset_u, center_v + offset_v);
                    depth_sum += data.front_depth_km;
                    extinction_sum += data.mean_extinction;
                    transmittance_sum += std::exp(-data.max_optical_depth);
                }
            }

 // VolumetricCloud.usf:2061-2064. The depth/extinction are linear averages; the optical
 // depth is reconstructed from the average transmittance, so a fully opaque hemisphere
 // saturates to 100 rather than -log(0).
            CloudShadowTexel texel;
            texel.front_depth_km = depth_sum / kSkyAOSampleCount;
            texel.mean_extinction = extinction_sum / kSkyAOSampleCount;
            texel.max_optical_depth =
                transmittance_sum > 0.0f
                    ? -std::log(transmittance_sum / kSkyAOSampleCount)
                    : 100.0f;
            out[static_cast<usize>(y) * resolution + x] = texel;
        }
    }
    return out;
}

CloudShadowSample sample_cloud_sky_ao(const CloudShadowFrame& frame,
                                      std::span<const CloudShadowTexel> map,
                                      const Vec3& world_m) {
    CloudShadowSample result;
    if (!frame.valid || frame.resolution == 0 ||
        map.size() < static_cast<usize>(frame.resolution) * frame.resolution) {
        return result;
    }

    const Vec4 clip = frame.world_to_light_clip * Vec4(world_m, 1.0f);
    if (std::fabs(clip.w) <= 1.0e-8f) {
        return result;
    }
    const f32 inverse_w = 1.0f / clip.w;
    const Vec3 ndc = clip.xyz() * inverse_w;
    const f32 u = 0.5f + 0.5f * ndc.x;
    const f32 v = 0.5f - 0.5f * ndc.y;

    const BilinearTexel texel = bilinear_sample(map, frame.resolution, u, v);
    result.front_depth_km = texel.front_depth_km;
    result.mean_extinction = texel.mean_extinction;
    result.max_optical_depth = texel.max_optical_depth;

 // VolumetricCloudCommon.ush:63-66 with the project's standard [0, 1] depth in place of the reference's
 // reversed-Z `saturate(1 - z)`.
    result.sample_depth_km = saturate(ndc.z) * frame.far_depth_km;
    f32 optical_depth =
        texel.mean_extinction * std::max(0.0f, result.sample_depth_km - texel.front_depth_km) *
        kKilometreToMetre;
    optical_depth = std::min(texel.max_optical_depth, optical_depth);
    result.optical_depth = optical_depth;

 // SkyAO has no receiver-side strength lerp; strength is baked into the traced optical depth.
    result.visibility = saturate(std::exp(-optical_depth));
    return result;
}

f32 cloud_sky_ao_visibility(const CloudShadowFrame& frame,
                            std::span<const CloudShadowTexel> map,
                            const Vec3& world_m) {
    return sample_cloud_sky_ao(frame, map, world_m).visibility;
}

} // namespace whale::renderer
