#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>

// CPU mirror of the sky-atmosphere and height-fog model used by
// shaders/glsl/include/atmosphere.glsl. Distances in the atmosphere are kilometres; fog and
// world-space heights are metres. The constants here and the GLSL constants are a contract:
// a mismatch changes the visible sky without any shader compile error, so tests cover the
// numerical properties of this model.
namespace whale::renderer {

// Atmosphere medium sampled at a height. `scattering` is Rayleigh + Mie; `extinction` also
// includes Mie absorption and the ozone layer. Mirrors the `AtmosphereMedium` struct in
// shaders/glsl/include/atmosphere.glsl; both sides are a contract, so tests cover the
// numerical properties.
struct AtmosphereMedium {
    Vec3 scattering;
    Vec3 extinction;
    Vec3 rayleigh_scattering;
    Vec3 mie_scattering;
};

// Earth-like atmosphere, following the single-scattering parameterisation used by UE4's
// SkyAtmosphere and WickedEngine's skyAtmosphere.hlsli. Scattering/extinction are per kilometre.
struct AtmosphereParams {
    f32 bottom_radius_km = 6360.0f;
    f32 top_radius_km = 6420.0f;

    Vec3 rayleigh_scattering{5.802e-3f, 13.558e-3f, 33.100e-3f};
    f32 rayleigh_scale_height_km = 8.0f;

    Vec3 mie_scattering{3.996e-3f, 3.996e-3f, 3.996e-3f};
    Vec3 mie_extinction{4.440e-3f, 4.440e-3f, 4.440e-3f};
    f32 mie_scale_height_km = 1.2f;
    f32 mie_phase_g = 0.8f;

 // Ozone is a triangular layer centred at 25 km; it is the reason sunsets stay blue-violet
 // instead of turning pure red.
    Vec3 ozone_absorption{0.650e-3f, 1.881e-3f, 0.085e-3f};
    f32 ozone_center_km = 25.0f;
    f32 ozone_half_width_km = 15.0f;
};

// Result of evaluating a time of day. direction points *toward* the sun; color is the
// transmittance from the ground to the sun (already includes the reddening at the horizon).
struct SunLighting {
    Vec3 direction{0.0f, 1.0f, 0.0f};
    Vec3 color{1.0f, 1.0f, 1.0f};
 // Scalar used for sky radiance. Sky radiance is linear in `color * illuminance`.
    f32 illuminance = 0.0f;
 // the reference's `AtmosphereLightIlluminanceOuterSpace`: the same source before the
 // atmosphere attenuates it (VolumetricCloud.usf:620-624 consumes it when the
 // per-sample transmittance permutation is on).
    f32 outer_illuminance = 0.0f;
 // Scalar used for the directional light in the PBR pass.
    f32 direct_intensity = 0.0f;
    f32 elevation_degrees = 0.0f;
    f32 azimuth_degrees = 0.0f;
    f32 transmittance_luminance = 0.0f;

 // Manual exposure that keeps sunrise/sunset readable: EV100 0 at noon, negative (brighter)
 // when the sun is low. Auto exposure ignores this value.
    [[nodiscard]] f32 suggested_ev100() const { return std::log2(std::max(illuminance, 0.25f) / 18.0f); }

    [[nodiscard]] Vec3 sky_illuminance() const { return color * illuminance; }
};

// World convention for the sample: +X east, +Y up, +Z south. Noon in the northern hemisphere
// therefore puts the sun toward +Z and sunrise toward +X.
struct TimeOfDay {
    f32 hours = 10.0f; // [0, 24), 12 = solar noon
    f32 latitude_degrees = 35.0f;
    f32 declination_degrees = 0.0f; // 0 = equinox
    f32 peak_illuminance = 20.0f;
    f32 peak_direct_intensity = 2.8f;

    [[nodiscard]] SunLighting evaluate(const AtmosphereParams& atmosphere = {}) const;
};

// Height fog: density falls exponentially from the ground. `density` is extinction per metre at
// y = 0; `height_m` is the scale height; `max_distance_m` bounds the froxel march.
struct HeightFogParams {
    f32 density = 0.0015f;
    f32 height_m = 120.0f;
    f32 start_m = 0.5f;
    f32 max_distance_m = 300.0f;
    f32 anisotropy = 0.6f;
    Vec3 albedo{0.72f, 0.78f, 0.88f};
    f32 ambient = 0.06f;
};

// Low-resolution froxel volume. The volume is stored as an atlas of 2D slices so it can use the
// engine's 2D-only texture RHI: slice s lives in tile (s % columns, s / columns).
struct FroxelGrid {
    u32 width = 160;
    u32 height = 90;
    u32 slices = 64;
    u32 tile_columns = 8;
    u32 tile_rows = 8;
    f32 near_m = 0.5f;
    f32 far_m = 300.0f;

    [[nodiscard]] bool valid() const {
        return width > 0 && height > 0 && slices > 0 && slices <= tile_columns * tile_rows && far_m > near_m;
    }
    [[nodiscard]] u32 atlas_width() const { return tile_columns * width; }
    [[nodiscard]] u32 atlas_height() const { return tile_rows * height; }
 // Far edge of slice `slice`, in metres. Slice 0 starts at near_m.
    [[nodiscard]] f32 slice_boundary(u32 slice) const;
 // Continuous slice coordinate for a view distance. 0 = near plane, slices = far plane.
    [[nodiscard]] f32 slice_coordinate(f32 distance_m) const;
    [[nodiscard]] Vec2 atlas_uv(f32 x, f32 y, f32 slice) const;
};

// Cornette-Shanks Mie phase (the variant used by WickedEngine and UE4), normalised so the
// integral over the sphere is 1.
[[nodiscard]] f32 rayleigh_phase(f32 cos_theta);
[[nodiscard]] f32 mie_phase_cornette_shanks(f32 g, f32 cos_theta);

// Transmittance from a point at `height_km` to the top of the atmosphere along a ray whose
// cosine with the local up vector is `cos_zenith`. Returns zero when the planet occludes the sun.
[[nodiscard]] Vec3 transmittance_to_top(f32 height_km, f32 cos_zenith,
                                        const AtmosphereParams& atmosphere = {}, u32 steps = 32);

// Bruneton's transmittance LUT mapping (same parameterisation as UE4/WickedEngine).
[[nodiscard]] Vec2 transmittance_lut_uv(f32 height_km, f32 cos_zenith,
                                        const AtmosphereParams& atmosphere = {});
void transmittance_lut_params(Vec2 uv, const AtmosphereParams& atmosphere, f32& height_km, f32& cos_zenith);

// Planet-centred height of a point at distance `t` along a ray that leaves radius `r` with
// vertical cosine `mu`, in kilometres above the planet surface.
[[nodiscard]] f32 atmosphere_height_at(f32 r, f32 mu, f32 t, f32 bottom_radius);

// Ray/sphere distances used by the atmosphere march. Negative means "no intersection".
[[nodiscard]] f32 ray_top_distance(f32 r, f32 mu, f32 top_radius);
[[nodiscard]] f32 ray_ground_distance(f32 r, f32 mu, f32 bottom_radius);

// Returns the atmosphere medium at `height_km` above the planet surface.
[[nodiscard]] AtmosphereMedium sample_atmosphere_medium(f32 height_km,
                                                       const AtmosphereParams& atmosphere = {});

// CPU reference single-scattering integration. Used by tests and golden-image sanity checks;
// the GPU path uses the same equations but with fewer steps.
[[nodiscard]] Vec3 reference_sky_radiance(const Vec3& direction, const SunLighting& sun,
                                          const AtmosphereParams& atmosphere = {},
                                          f32 camera_height_km = 0.002f, u32 steps = 32);

// Analytic optical depth of exponential height fog from `height_m` along a ray with vertical
// component `dir_y`, over `distance_m`. Negative dir_y is allowed (looking down); the integral
// is clamped at the ground by the caller when needed.
[[nodiscard]] f32 height_fog_optical_depth(f32 height_m, f32 dir_y, f32 distance_m,
                                           const HeightFogParams& fog = {});

} // namespace whale::renderer
