#include "whale/renderer/AtmosphereMultiScatter.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
// the reference hard-codes the sphere sample count and the 4*PI sphere solid angle in the
// multi-scattering LUT bake (SkyAtmosphere.usf:1258 and 1264-1280).
constexpr u32 kHighQualitySphereSamples = 64u;
constexpr f32 kSphereSolidAngle = 4.0f * kPi;
constexpr f32 kIsotropicPhase = 1.0f / kSphereSolidAngle;
// SkyAtmosphere.usf:405-415: the LUT bake's compute shader has no view data, so
// `SkyAtmosphereNoise` returns the constant DEFAULT_SAMPLE_OFFSET.
constexpr f32 kDefaultSampleOffset = 0.3f;

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

Vec3 component_exp(const Vec3& value) {
    return {std::exp(value.x), std::exp(value.y), std::exp(value.z)};
}

// Segment integral used by the reference's analytic in-scattering accumulation:
// `Sint = (S - S * SampleTransmittance) / max(Extinction, 1e-9)`, evaluated per channel so a
// channel with almost no extinction cannot blow the division up.
Vec3 integrate_segment(const Vec3& extinction, f32 dt) {
    const auto segment = [dt](f32 value) {
        const f32 safe = value > 1.0e-9f ? value : 1.0e-9f;
        return (1.0f - std::exp(-safe * dt)) / safe;
    };
    return Vec3(segment(extinction.x), segment(extinction.y), segment(extinction.z));
}

struct SingleScatteringTerm {
    Vec3 luminance{0.0f, 0.0f, 0.0f};          // the reference `L`
    Vec3 optical_depth_as_1{0.0f, 0.0f, 0.0f}; // the reference `MultiScatAs1`
};

// One cheap single-scattering evaluation with the exact settings the reference's LUT bake uses:
// `MieRayPhase = false` (isotropic 1/(4*PI) phase), a unit white illuminance
// (`OneIlluminance`), the fixed `SampleCountIni` march length and `Ground = true`.
//
// `direction` is the view direction, `light_direction` points toward the light and
// `start_radius_km` is the radius (not the height) of the trace start. Both are Y-up like the
// rest of this project; the atmosphere model is spherically symmetric so the axis is free.
SingleScatteringTerm integrate_single_scattering(const Vec3& direction, const Vec3& light_direction,
                                                 f32 start_radius_km, u32 sample_count,
                                                 const Vec3& ground_albedo,
                                                 const AtmosphereParams& atmosphere) {
    SingleScatteringTerm result;
    const f32 r = std::max(start_radius_km, atmosphere.bottom_radius_km + 1.0e-3f);
    const f32 mu = direction.y;

 // SkyAtmosphere.usf:504-536: tMax is the far top-atmosphere intersection, or the planet
 // ground intersection when the ray points down and hits it.
    f32 t_max = ray_top_distance(r, mu, atmosphere.top_radius_km);
    if (t_max <= 0.0f) {
        return result;
    }
    f32 t_ground = -1.0f;
    if (mu < 0.0f) {
        t_ground = ray_ground_distance(r, mu, atmosphere.bottom_radius_km);
        if (t_ground > 0.0f) {
            t_max = std::min(t_max, t_ground);
        }
    }

    const u32 count = std::max(sample_count, 1u);
    const f32 dt = t_max / static_cast<f32>(count);
    Vec3 throughput = Vec3::one();
    for (u32 index = 0; index < count; ++index) {
        const f32 t = t_max * (static_cast<f32>(index) + kDefaultSampleOffset) /
                      static_cast<f32>(count);
        const f32 height =
            atmosphere_height_at(r, mu, t, atmosphere.bottom_radius_km);
        const AtmosphereMedium medium = sample_atmosphere_medium(height, atmosphere);

 // SkyAtmosphere.usf:672-677: the light zenith angle is taken at the sample point, not at
 // the trace start.
        const Vec3 position = direction * t;
        const Vec3 up = normalize(Vec3(position.x, r + position.y, position.z));
        const f32 light_cos = dot(light_direction, up);
        const Vec3 transmittance_to_light =
            transmittance_to_top(std::max(height, 0.0f), light_cos, atmosphere);

 // S = OneIlluminance * (1 * TransmittanceToLight * Medium.Scattering * 1/(4*PI)).
        const Vec3 source = transmittance_to_light * (medium.scattering * kIsotropicPhase);
        result.luminance += throughput * (source * integrate_segment(medium.extinction, dt));

 // SkyAtmosphere.usf:799-800 (MULTI_SCATTERING_POWER_SERIE == 0).
        result.optical_depth_as_1 += throughput * medium.scattering * dt;

        throughput = throughput * component_exp(-(medium.extinction * dt));
        if (throughput.x + throughput.y + throughput.z < 1.0e-5f) {
            break;
        }
    }

 // SkyAtmosphere.usf:823-840: bounced light off the planet when the march stopped at the
 // ground. The LUT bake always sets `Ground = true`.
    if (t_ground > 0.0f && std::fabs(t_max - t_ground) < 1.0e-4f) {
        const Vec3 contact = direction * t_ground;
        const f32 contact_radius = std::sqrt(std::max(
            contact.x * contact.x + (r + contact.y) * (r + contact.y) +
                contact.z * contact.z,
            1.0e-6f));
        const Vec3 up{contact.x / contact_radius, (r + contact.y) / contact_radius,
                      contact.z / contact_radius};
        const f32 n_dot_l = std::max(dot(up, light_direction), 0.0f);
        const Vec3 ground_transmittance =
            transmittance_to_top(0.0f, n_dot_l, atmosphere);
        result.luminance += throughput * (ground_transmittance * ground_albedo) *
                            (n_dot_l / kPi);
    }
    return result;
}

// Deterministic 64-direction sphere sample set standing in for the reference's `UniformSphereSamplesBuffer`
// (which is a precomputed GPU buffer this project does not have). Hammersley (u, v) points give
// a well-distributed, reproducible set with the same count.
Vec3 sphere_sample(u32 index) {
    const f32 u =
        std::fmod(static_cast<f32>(index) * 0.6180339887498949f, 1.0f);
    const f32 v = (static_cast<f32>(index) + 0.5f) / static_cast<f32>(kHighQualitySphereSamples);
    const f32 cos_theta = v * 2.0f - 1.0f;
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const f32 phi = 2.0f * kPi * u;
    return {sin_theta * std::cos(phi), cos_theta, sin_theta * std::sin(phi)};
}

} // namespace

std::vector<MultiScatterLutTexel> bake_multi_scatter_lut(const MultiScatterLutParams& params,
                                                         const AtmosphereMultiScatterSettings& settings) {
    std::vector<MultiScatterLutTexel> lut;
    if (!params.valid()) {
        return lut;
    }
    const u32 sample_count = static_cast<u32>(std::max(settings.lut_sample_count, 1.0f));
    const f32 height_range = params.atmosphere.top_radius_km - params.atmosphere.bottom_radius_km;
    lut.resize(params.texel_count());

    for (u32 y = 0; y < params.height; ++y) {
 // SkyAtmosphere.usf:1241-1244: the y axis is the normalised radius inside the shell.
        const f32 height_fraction = (static_cast<f32>(y) + 0.5f) * params.inv_height();
        const f32 start_radius =
            params.atmosphere.bottom_radius_km + height_fraction * std::max(height_range, 0.0f);

        for (u32 x = 0; x < params.width; ++x) {
 // SkyAtmosphere.usf:1254-1259: the x axis is the light zenith cosine in [-1, 1].
            const f32 u = (static_cast<f32>(x) + 0.5f) * params.inv_width();
            const f32 cos_light_zenith = saturate(u) * 2.0f - 1.0f;
            const Vec3 light_direction{0.0f, cos_light_zenith,
                                       std::sqrt(std::max(0.0f, 1.0f - cos_light_zenith *
                                                                           cos_light_zenith))};

            Vec3 integrated_illuminance = Vec3::zero();
            Vec3 multi_scat_as_1 = Vec3::zero();
            if (settings.high_quality) {
 // SkyAtmosphere.usf:1264-1280: one march per sphere direction, averaged over
 // 4*PI.
                for (u32 sample = 0; sample < kHighQualitySphereSamples; ++sample) {
                    const SingleScatteringTerm term = integrate_single_scattering(
                        sphere_sample(sample), light_direction, start_radius, sample_count,
                        params.ground_albedo, params.atmosphere);
                    integrated_illuminance += term.luminance;
                    multi_scat_as_1 += term.optical_depth_as_1;
                }
                const f32 inverse = 1.0f / static_cast<f32>(kHighQualitySphereSamples);
                integrated_illuminance = integrated_illuminance * (kSphereSolidAngle * inverse);
                multi_scat_as_1 = multi_scat_as_1 * inverse;
            } else {
 // SkyAtmosphere.usf:1283-1293: straight up and straight down, averaged.
                const SingleScatteringTerm top = integrate_single_scattering(
                    Vec3::unit_y(), light_direction, start_radius, sample_count,
                    params.ground_albedo, params.atmosphere);
                const SingleScatteringTerm bottom = integrate_single_scattering(
                    -Vec3::unit_y(), light_direction, start_radius, sample_count,
                    params.ground_albedo, params.atmosphere);
                integrated_illuminance =
                    (top.luminance + bottom.luminance) * (kSphereSolidAngle * 0.5f);
                multi_scat_as_1 = (top.optical_depth_as_1 + bottom.optical_depth_as_1) * 0.5f;
            }

            MultiScatterLutTexel texel;
            texel.transfer = integrated_illuminance * kIsotropicPhase;
            texel.optical_depth_as_1 = multi_scat_as_1;
            lut[static_cast<usize>(y) * params.width + x] = texel;
        }
    }
    return lut;
}

MultiScatterLutTexel sample_multi_scatter_lut(std::span<const MultiScatterLutTexel> lut,
                                              const MultiScatterLutParams& params,
                                              f32 light_zenith_cos, f32 height_km) {
    MultiScatterLutTexel result;
    if (!params.valid() || lut.size() < params.texel_count()) {
        return result;
    }
 // the reference applies no sub-range UV transform in the LUT (SkyAtmosphere.usf:393-397).
    const f32 height_range = params.atmosphere.top_radius_km - params.atmosphere.bottom_radius_km;
    const f32 x = saturate(light_zenith_cos * 0.5f + 0.5f) * static_cast<f32>(params.width) - 0.5f;
    const f32 y = saturate((height_km - params.atmosphere.bottom_radius_km) /
                           std::max(height_range, 1.0e-9f)) *
                  static_cast<f32>(params.height) - 0.5f;

    const auto fetch = [&lut, &params](f32 u, f32 v) -> const MultiScatterLutTexel& {
        const i32 ix = std::clamp(static_cast<i32>(std::floor(u)), 0,
                                  static_cast<i32>(params.width) - 1);
        const i32 iy = std::clamp(static_cast<i32>(std::floor(v)), 0,
                                  static_cast<i32>(params.height) - 1);
        return lut[static_cast<usize>(iy) * params.width + static_cast<usize>(ix)];
    };
    const auto mix = [](f32 c00, f32 c10, f32 c01, f32 c11, f32 u, f32 v) {
        const f32 top = c00 + (c10 - c00) * u;
        const f32 bottom = c01 + (c11 - c01) * u;
        return top + (bottom - top) * v;
    };

    const f32 x0 = std::floor(x);
    const f32 y0 = std::floor(y);
    const f32 tx = x - x0;
    const f32 ty = y - y0;
    const MultiScatterLutTexel& t00 = fetch(x0, y0);
    const MultiScatterLutTexel& t10 = fetch(x0 + 1.0f, y0);
    const MultiScatterLutTexel& t01 = fetch(x0, y0 + 1.0f);
    const MultiScatterLutTexel& t11 = fetch(x0 + 1.0f, y0 + 1.0f);
 // Bilinear interpolation, one channel at a time.
    const Vec3 t00_rgb = t00.transfer;
    const Vec3 t10_rgb = t10.transfer;
    const Vec3 t01_rgb = t01.transfer;
    const Vec3 t11_rgb = t11.transfer;
    const Vec3 d00_rgb = t00.optical_depth_as_1;
    const Vec3 d10_rgb = t10.optical_depth_as_1;
    const Vec3 d01_rgb = t01.optical_depth_as_1;
    const Vec3 d11_rgb = t11.optical_depth_as_1;
    const auto mix3 = [&mix](const Vec3& c00, const Vec3& c10, const Vec3& c01, const Vec3& c11,
                             f32 u, f32 v) {
        return Vec3(mix(c00.x, c10.x, c01.x, c11.x, u, v), mix(c00.y, c10.y, c01.y, c11.y, u, v),
                    mix(c00.z, c10.z, c01.z, c11.z, u, v));
    };
    result.transfer = mix3(t00_rgb, t10_rgb, t01_rgb, t11_rgb, tx, ty);
    result.optical_depth_as_1 = mix3(d00_rgb, d10_rgb, d01_rgb, d11_rgb, tx, ty);
    return result;
}

Vec3 multi_scattered_luminance(const MultiScatterLutTexel& texel,
                               const AtmosphereMultiScatterSettings& settings) {
 // SkyAtmosphere.usf:1332-1338: L = InScatteredLuminance * (1 + r + r^2 + r^3 + r^4).
    const Vec3 r = texel.optical_depth_as_1;
    const Vec3 r2 = r * r;
    const Vec3 r3 = r2 * r;
    const Vec3 r4 = r2 * r2;
    return texel.transfer * (Vec3::one() + r + r2 + r3 + r4) * settings.multi_scattering_factor;
}

Vec3 multi_scatter_sample_source(const MultiScatterLutTexel& texel,
                                 const AtmosphereMedium& medium, const Vec3& sun_illuminance,
                                 f32 sky_ao_visibility,
                                 const AtmosphereMultiScatterSettings& settings) {
 // SkyAtmosphere.usf:745-755: the SkyAO visibility multiplies the multi-scattered luminance
 // *before* it enters the in-scattering sum, and the illuminance scales the whole sum outside
 // the loop.
    const Vec3 luminance = multi_scattered_luminance(texel, settings);
    return sun_illuminance * (luminance * medium.scattering) * std::max(sky_ao_visibility, 0.0f);
}

} // namespace whale::renderer
