#include "whale/renderer/CloudShadow.h"

#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kKilometreToMetre = 1000.0f;
constexpr f32 kMetreToKilometre = 0.001f;

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

f32 snap_to_grid(f32 value, f32 grid) {
    if (!(grid > 0.0f)) {
        return value;
    }
    return std::floor((value + 0.5f * grid) / grid) * grid;
}

// the reference's SnapComponentToPixelGrid (VolumetricCloudRendering.cpp:1753-1758): the half resolution is
// halved again because the component is already in NDC.
f32 snap_component_to_pixel_grid(f32 component, u32 resolution) {
    const f32 half_resolution = static_cast<f32>(resolution) * 0.25f;
    if (!(half_resolution > 0.0f)) {
        return component;
    }
    return std::round(component * half_resolution) / half_resolution;
}



// default in-range bilinear path below is unchanged byte-for-byte.
//
// UV = 1 addresses the last texel (extent - 1), never row == extent.
static inline f32 cloud_uv_nearest(f32 uv, u32 extent) {
    if (!std::isfinite(uv) || extent == 0) {
        return 0.0f;
    }
    return std::clamp(uv * static_cast<f32>(extent), 0.0f,
                      static_cast<f32>(extent) - 1.0f);
}

// GetTiledUV Wrap: a non-finite UV collapses to 0; otherwise wrap into [0, 1).
static inline f32 cloud_uv_wrap(f32 uv) {
    return std::isfinite(uv) ? uv - std::floor(uv) : 0.0f;
}

// GetTiledUV Clamp: NaN -> 0, +/-Inf -> the clamped edge, all other values pass through.
static inline f32 cloud_uv_clamp(f32 uv) {
    if (std::isnan(uv)) {
        return 0.0f;
    }
    if (uv <= 0.0f) { // Also catches -Inf.
        return 0.0f;
    }
    if (uv >= 1.0f) { // Also catches +Inf.
        return 1.0f;
    }
    return uv;
}


// positive `value < lo || value > hi` check would wrongly let it through.
static inline bool cloud_uv_coords_valid(f32 x, f32 y, f32 lo, f32 hi) {
    return !(!(x >= lo && x <= hi) || !(y >= lo && y <= hi));
}

struct BilinearTexel {
    f32 front_depth_km = 0.0f;
    f32 mean_extinction = 0.0f;
    f32 max_optical_depth = 0.0f;
};

BilinearTexel bilinear_sample(std::span<const CloudShadowTexel> map, u32 resolution, f32 u,
                              f32 v) {
    const f32 x = saturate(u) * static_cast<f32>(resolution) - 0.5f;
    const f32 y = saturate(v) * static_cast<f32>(resolution) - 0.5f;
 // never index map[] with a non-finite or out-of-range pixel coordinate.
 // The -0.5 texel-centre offset makes the valid span [-0.5, resolution - 0.5]; a NaN fails the
 // negated test and takes the all-zero (invalid, finite) fallback.
    if (!cloud_uv_coords_valid(x, y, -0.5f, static_cast<f32>(resolution) - 0.5f)) {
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

CloudShadowFrame build_cloud_shadow_frame(const Vec3& camera_m, const Vec3& sun_direction,
                                          const CloudLayerParams& layer,
                                          const CloudShadowSettings& settings) {
    CloudShadowFrame frame;
    if (!cloud_layer_valid(layer) || !(settings.extent_km > 0.0f) ||
        !std::isfinite(settings.extent_km) || settings.resolution == 0) {
        return frame;
    }

    const Vec3 sun = safe_light_direction(sun_direction);
    const Vec3 light_direction = -sun;
    const f32 planet_radius_km = layer.planet_radius_km;
    const Vec3 planet_center_km{0.0f, -planet_radius_km, 0.0f};
    const Vec3 camera_km = camera_m * kMetreToKilometre;
    Vec3 planet_to_camera = normalize(camera_km - planet_center_km);
    if (length_squared(planet_to_camera) <= 0.0f) {
        planet_to_camera = Vec3::unit_y();
    }

 // The look-at point is the planet surface under the camera
 // (VolumetricCloudRendering.cpp:1725-1729).
    Vec3 look_at_m = (planet_center_km + planet_to_camera * planet_radius_km) *
                     kKilometreToMetre;
    const f32 snap_m = settings.snap_km * kKilometreToMetre;
    look_at_m.x = snap_to_grid(look_at_m.x, snap_m);
    look_at_m.y = snap_to_grid(look_at_m.y, snap_m);
    look_at_m.z = snap_to_grid(look_at_m.z, snap_m);

    const f32 extent_m = settings.extent_km * kKilometreToMetre;
    const f32 light_distance_m = extent_m * 2.0f;
    const f32 far_plane_m = light_distance_m * 2.0f;
    const Vec3 light_position_m = look_at_m - light_direction * light_distance_m;

 // the reference falls back to the forward vector when the light is nearly parallel to world up
 // (VolumetricCloudRendering.cpp:1706). Y-up project: use +Z as the perpendicular fallback.
    const Vec3 up = std::fabs(light_direction.y) > 0.99f ? Vec3::unit_z() : Vec3::unit_y();
    const Mat4 view = Mat4::look_at_rh(light_position_m, look_at_m, up);
    const Mat4 projection =
        Mat4::ortho_rh_zo(-extent_m, extent_m, -extent_m, extent_m, 0.0f, far_plane_m);
    Mat4 world_to_light_clip = projection * view;

 // Snap the world origin to the shadow-map pixel grid to avoid shimmering
 // (VolumetricCloudRendering.cpp:1745-1771). The offset lives in clip/NDC space, so it is
 // applied on the left of the view-projection.
    if (settings.snap_to_pixel_grid) {
        const Vec4 origin = world_to_light_clip * Vec4(0.0f, 0.0f, 0.0f, 1.0f);
        if (std::fabs(origin.w) > 1.0e-8f) {
            const f32 inverse_w = 1.0f / origin.w;
            const f32 ndc_x = origin.x * inverse_w;
            const f32 ndc_y = origin.y * inverse_w;
            const f32 snapped_x = snap_component_to_pixel_grid(ndc_x, settings.resolution);
            const f32 snapped_y = snap_component_to_pixel_grid(ndc_y, settings.resolution);
            const Vec3 offset{snapped_x - ndc_x, snapped_y - ndc_y, 0.0f};
            world_to_light_clip = Mat4::translation(offset) * world_to_light_clip;
        }
    }

 // More samples when the sun is near the horizon
 // (VolumetricCloudRendering.cpp:1780-1786).
    const f32 base_samples =
        std::clamp(16.0f * settings.sample_count_scale, 4.0f, settings.max_sample_count);
    const f32 horizon_multiplier = std::max(settings.horizon_sample_multiplier - 1.0f, 0.0f);
    const f32 sun_altitude = std::fabs(dot(planet_to_camera, sun));
    const f32 horizon_factor = saturate(0.2f / std::max(sun_altitude, 1.0e-6f));
    const f32 sample_count = base_samples + horizon_multiplier * base_samples * horizon_factor;

    frame.world_to_light_clip = world_to_light_clip;
    frame.light_clip_to_world = world_to_light_clip.inverse();
    frame.light_direction = light_direction;
    frame.look_at_m = look_at_m;
    frame.light_position_m = light_position_m;
    frame.far_depth_km = far_plane_m * kMetreToKilometre;
    frame.extent_km = settings.extent_km;
    frame.sample_count = sample_count;
    frame.strength = std::max(settings.strength, 0.0f);
    frame.depth_bias_km = settings.depth_bias_km;
    frame.resolution = settings.resolution;
    frame.valid = true;
    return frame;
}

CloudShadowRange cloud_shadow_range(const Vec3& origin_km, const Vec3& direction,
                                    const CloudLayerParams& layer) {
    CloudShadowRange result;
    if (!cloud_layer_valid(layer)) {
        return result;
    }
    const Vec3 ray = normalize(direction);
    if (length_squared(ray) <= 0.0f) {
        return result;
    }

    const f32 planet_radius = layer.planet_radius_km;
    const f32 bottom_radius = planet_radius + layer.bottom_altitude_km;
    const f32 top_radius = bottom_radius + layer.layer_height_km;
    const Vec3 center{0.0f, -planet_radius, 0.0f};

 // VolumetricCloud.usf:1861-1898.
    const CloudSphereHit top = ray_sphere_hit(origin_km, ray, center, top_radius);
    if (!top.hit) {
        result.kind = CloudShadowRangeKind::Miss;
        return result;
    }
    const CloudSphereHit bottom = ray_sphere_hit(origin_km, ray, center, bottom_radius);
    if (!bottom.hit) {
        result.kind = CloudShadowRangeKind::Trace;
        result.t_min_km = top.near_distance;
        result.t_max_km = top.far_distance;
        return result;
    }

    const bool top_in_front = top.near_distance > 0.0f && top.far_distance > 0.0f;
    const bool bottom_in_front =
        bottom.near_distance > 0.0f && bottom.far_distance > 0.0f;
    f32 temp_top = top_in_front ? std::min(top.near_distance, top.far_distance)
                                : std::max(top.near_distance, top.far_distance);
    const f32 temp_bottom = bottom_in_front
                                ? std::min(bottom.near_distance, bottom.far_distance)
                                : std::max(bottom.near_distance, bottom.far_distance);
    if (!bottom_in_front) {
 // Inside under the cloud layer: the reference skips shadow evaluation and writes zeros
 // (VolumetricCloud.usf:1876-1881).
        result.kind = CloudShadowRangeKind::UnderLayer;
        return result;
    }
    temp_top = std::max(0.0f, std::min(top.near_distance, top.far_distance));

    result.kind = CloudShadowRangeKind::Trace;
    result.t_min_km = std::min(temp_bottom, temp_top);
    result.t_max_km = std::max(temp_bottom, temp_top);
    return result;
}

CloudShadowTexel trace_cloud_shadow_texel(const CloudShadowFrame& frame,
                                          const CloudLayerParams& layer, f32 u, f32 v,
                                          f32 time_s) {
    CloudShadowTexel texel;
    if (!frame.valid) {
        return texel;
    }

 // CloudShadowUvToWorldSpace with the project's standard [0, 1] depth: the shadow near plane
 // is 0, not the reference's reversed-Z 1 (VolumetricCloudCommon.ush:26-33).
    const Vec3 ndc{u * 2.0f - 1.0f, 1.0f - v * 2.0f, 0.0f};
    const Vec3 near_world = frame.light_clip_to_world.transform_point(ndc);
    const Vec3 origin_km = near_world * kMetreToKilometre;

    const CloudShadowRange range = cloud_shadow_range(origin_km, frame.light_direction, layer);
    if (range.kind == CloudShadowRangeKind::Miss) {
 // No top-shell intersection: the reference writes far depth (VolumetricCloud.usf:1896).
        texel.front_depth_km = frame.far_depth_km;
        return texel;
    }
    if (range.kind == CloudShadowRangeKind::UnderLayer) {
 // Under-layer early-out writes (0, 0, 0) (VolumetricCloud.usf:1879).
        return texel;
    }

    const f32 t_min_m = std::max(range.t_min_km, 0.0f) * kKilometreToMetre;
    const f32 t_max_m = std::max(range.t_max_km, 0.0f) * kKilometreToMetre;
    const f32 shadow_length_m = t_max_m - t_min_m;
    if (!(shadow_length_m > 0.0f)) {
        texel.front_depth_km = t_max_m * kMetreToKilometre;
        return texel;
    }

    const f32 sample_count = std::max(frame.sample_count, 1.0f);
    const f32 inverse_count = 1.0f / sample_count;
    const f32 dt_m = shadow_length_m * inverse_count;
    const f32 default_far_depth_m = frame.far_depth_km * kKilometreToMetre;
    const Vec3 world_on_layer = near_world + frame.light_direction * t_min_m;

    f32 near_depth_m = default_far_depth_m;
    f32 extinction_acc = 0.0f;
    f32 max_optical_depth = 0.0f;
    f32 medium_count = 0.0f;
 // the reference uses a linear distribution for the shadow trace (VolumetricCloud.usf:1920-1945):
 // ShadowT starts at 0.5, so no sample sits exactly on the shell entry.
    for (f32 shadow_t = 0.5f; shadow_t < sample_count; shadow_t += 1.0f) {
        const f32 sample_t = shadow_length_m * (shadow_t * inverse_count);
        const Vec3 sample_position = world_on_layer + frame.light_direction * sample_t;
        const f32 density = cloud_density_at(sample_position, layer, time_s);
        const bool medium = density > 0.0f;
        if (medium) {
            near_depth_m = std::min(near_depth_m, sample_t);
            medium_count += 1.0f;
        }
        extinction_acc += density;
        max_optical_depth += density * dt_m;
    }

 // VolumetricCloud.usf:1948-1954. The mean is over the samples that contain medium, not over
 // every sample in the ray.
    texel.mean_extinction =
        frame.strength * extinction_acc / std::max(1.0f, medium_count);
    texel.max_optical_depth = frame.strength * max_optical_depth;
    const bool no_hit = near_depth_m == default_far_depth_m;
    const f32 front_depth_km =
        no_hit ? t_max_m * kMetreToKilometre
               : (t_min_m + near_depth_m) * kMetreToKilometre;
    texel.front_depth_km = std::max(0.0f, front_depth_km + frame.depth_bias_km);
    return texel;
}

std::vector<CloudShadowTexel> render_cloud_shadow_map(const CloudShadowFrame& frame,
                                                      const CloudLayerParams& layer,
                                                      f32 time_s) {
    std::vector<CloudShadowTexel> map;
    if (!frame.valid || frame.resolution == 0) {
        return map;
    }
    const u32 resolution = frame.resolution;
    map.resize(static_cast<usize>(resolution) * resolution);
    const f32 inverse_resolution = 1.0f / static_cast<f32>(resolution);
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const f32 u = (static_cast<f32>(x) + 0.5f) * inverse_resolution;
            const f32 v = (static_cast<f32>(y) + 0.5f) * inverse_resolution;
            map[static_cast<usize>(y) * resolution + x] =
                trace_cloud_shadow_texel(frame, layer, u, v, time_s);
        }
    }
    return map;
}

CloudShadowSample sample_cloud_shadow(const CloudShadowFrame& frame,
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


 // documented finite fallback (visibility 1, zero depths/extinction) with no map[] access.
    if (!cloud_uv_coords_valid(u, v, 0.0f, 1.0f) || !std::isfinite(ndc.z)) {
        return result;
    }

    const BilinearTexel texel = bilinear_sample(map, frame.resolution, u, v);
    result.front_depth_km = texel.front_depth_km;
    result.mean_extinction = texel.mean_extinction;
    result.max_optical_depth = texel.max_optical_depth;

 // CloudShadowCommon.ush:63-66, with the project's standard depth instead of reversed Z.
    result.sample_depth_km = saturate(ndc.z) * frame.far_depth_km;
    f32 optical_depth =
        texel.mean_extinction * std::max(0.0f, result.sample_depth_km - texel.front_depth_km) *
        kKilometreToMetre;
    optical_depth = std::min(texel.max_optical_depth, optical_depth);
    result.optical_depth = optical_depth;

    const f32 visibility = saturate(std::exp(-optical_depth));
 // DeferredLightPixelShaders.usf:203 applies strength a second time at the receiver.
    result.visibility = 1.0f + (visibility - 1.0f) * std::max(frame.strength, 0.0f);
    return result;
}

// Test-only accessors for the opt-in UV helpers above. Not part of the public renderer API and
// not declared in CloudShadow.h; declared only in tests/unit/renderer/test_cloud_shadow_uv_clamp.cpp.
namespace cloud_shadow_uv_test {
f32 nearest(f32 uv, u32 extent) { return cloud_uv_nearest(uv, extent); }
f32 wrap(f32 uv) { return cloud_uv_wrap(uv); }
f32 clamp_uv(f32 uv) { return cloud_uv_clamp(uv); }
bool coords_valid(f32 x, f32 y, f32 lo, f32 hi) {
    return cloud_uv_coords_valid(x, y, lo, hi);
}
} // namespace cloud_shadow_uv_test

} // namespace whale::renderer
