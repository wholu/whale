#ifndef WHALE_ATMOSPHERE_GLSL
#define WHALE_ATMOSPHERE_GLSL

// Physically based sky atmosphere shared by the visible sky pass, the sky-view LUT bake and the
// IBL environment bake. Model: Rayleigh + Mie + ozone single scattering, Earth radii in
// kilometres. The constants mirror engine/renderer/include/whale/renderer/Atmosphere.h; keep both
// sides in sync (tests cover the CPU side, the golden captures cover the GPU side).
//
// Sources consulted for the model:


//   resources/WickedEngine/WickedEngine/shaders/skyAtmosphere.hlsli
//   resources/B3DFramework/Data/Shaders/Skybox.bsl

#define WHALE_ATMO_PI 3.14159265358979323846
#define WHALE_ATMO_BOTTOM_RADIUS_KM 6360.0
#define WHALE_ATMO_TOP_RADIUS_KM 6420.0
#define WHALE_ATMO_RAYLEIGH_SCALE_HEIGHT_KM 8.0
#define WHALE_ATMO_MIE_SCALE_HEIGHT_KM 1.2
#define WHALE_ATMO_MIE_PHASE_G 0.8
#define WHALE_ATMO_OZONE_CENTER_KM 25.0
#define WHALE_ATMO_OZONE_HALF_WIDTH_KM 15.0
// Sun disk angular radius: 0.2665 degrees, the mean apparent radius of the sun.
#define WHALE_SUN_ANGULAR_RADIUS 0.0046512
#define WHALE_SUN_DISK_SCALE 3.0

const vec3 WHALE_RAYLEIGH_SCATTERING = vec3(5.802e-3, 13.558e-3, 33.100e-3);
const vec3 WHALE_MIE_SCATTERING = vec3(3.996e-3);
const vec3 WHALE_MIE_EXTINCTION = vec3(4.440e-3);
const vec3 WHALE_OZONE_ABSORPTION = vec3(0.650e-3, 1.881e-3, 0.085e-3);

struct AtmosphereMedium {
    vec3 scattering;
    vec3 extinction;
    vec3 rayleigh;
    vec3 mie;
};

AtmosphereMedium atmosphere_sample_medium(float height_km) {
    const float height = max(height_km, 0.0);
    const float density_rayleigh = exp(-height / WHALE_ATMO_RAYLEIGH_SCALE_HEIGHT_KM);
    const float density_mie = exp(-height / WHALE_ATMO_MIE_SCALE_HEIGHT_KM);
    const float ozone = max(1.0 - abs(height - WHALE_ATMO_OZONE_CENTER_KM) / WHALE_ATMO_OZONE_HALF_WIDTH_KM, 0.0);

    AtmosphereMedium medium;
    medium.rayleigh = WHALE_RAYLEIGH_SCATTERING * density_rayleigh;
    medium.mie = WHALE_MIE_SCATTERING * density_mie;
    medium.scattering = medium.rayleigh + medium.mie;
    medium.extinction = medium.scattering + WHALE_MIE_EXTINCTION * density_mie +
                        WHALE_OZONE_ABSORPTION * ozone;
    return medium;
}

float atmosphere_rayleigh_phase(float cos_theta) {
    return (3.0 / (16.0 * WHALE_ATMO_PI)) * (1.0 + cos_theta * cos_theta);
}

// Cornette-Shanks Mie phase, the variant used by WickedEngine and UE4.
float atmosphere_mie_phase(float g, float cos_theta) {
    const float g2 = g * g;
    const float k = (3.0 / (8.0 * WHALE_ATMO_PI)) * (1.0 - g2) / (2.0 + g2);
    const float denom = max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4);
    return k * (1.0 + cos_theta * cos_theta) / (denom * sqrt(denom));
}

// Nearest positive ray/sphere intersection, or -1. `origin` is relative to the planet centre.
float atmosphere_ray_sphere_nearest(vec3 origin, vec3 direction, float radius) {
    const float b = dot(origin, direction);
    const float c = dot(origin, origin) - radius * radius;
    const float discriminant = b * b - c;
    if (discriminant < 0.0) {
        return -1.0;
    }
    const float root = sqrt(discriminant);
    const float near_root = -b - root;
    if (near_root > 0.0) {
        return near_root;
    }
    const float far_root = -b + root;
    return far_root > 0.0 ? far_root : -1.0;
}

// Distance to the top of the atmosphere for an origin at radius r and vertical cosine mu.
float atmosphere_distance_to_top(float r, float mu) {
    const float b = r * mu;
    const float c = r * r - WHALE_ATMO_TOP_RADIUS_KM * WHALE_ATMO_TOP_RADIUS_KM;
    const float discriminant = b * b - c;
    if (discriminant < 0.0) {
        return -1.0;
    }
    return max(-b + sqrt(discriminant), 0.0);
}

// Ground-shadow test at radius r and vertical cosine mu. Returns true when the planet blocks the
// ray. Used by transmittance and by every sun sample in the sky integration.
bool atmosphere_ground_blocked(float r, float mu) {
    const float b = r * mu;
    const float c = r * r - WHALE_ATMO_BOTTOM_RADIUS_KM * WHALE_ATMO_BOTTOM_RADIUS_KM;
    const float discriminant = b * b - c;
    if (discriminant < 0.0) {
        return false;
    }
    const float root = sqrt(discriminant);
    return (-b - root) > 0.0 || (-b + root) > 0.0;
}

float atmosphere_height_at(float r, float mu, float t) {
    const float radial_sq = r * r + t * t + 2.0 * r * t * mu;
    return sqrt(max(radial_sq, 0.0)) - WHALE_ATMO_BOTTOM_RADIUS_KM;
}

// Analytic transmittance to the top of the atmosphere (no LUT). Steps are quadratically
// distributed so the dense layer near the camera is sampled well.
vec3 atmosphere_transmittance_analytic(float height_km, float mu, int steps) {
    const float r = WHALE_ATMO_BOTTOM_RADIUS_KM + max(height_km, 0.0);
    if (atmosphere_ground_blocked(r, mu)) {
        return vec3(0.0);
    }
    const float distance = atmosphere_distance_to_top(r, mu);
    if (distance <= 0.0) {
        return vec3(0.0);
    }

    vec3 optical_depth = vec3(0.0);
    float previous = 0.0;
    const int sample_count = max(steps, 1);
    for (int index = 0; index < sample_count; ++index) {
        const float u = float(index + 1) / float(sample_count);
        const float t = distance * u * u;
        const float dt = t - previous;
        const float mid = 0.5 * (previous + t);
        optical_depth += atmosphere_sample_medium(atmosphere_height_at(r, mu, mid)).extinction * dt;
        previous = t;
    }
    return exp(-optical_depth);
}

// Bruneton 2017 transmittance LUT parameterisation (the same one UE4 and WickedEngine use).
vec2 atmosphere_transmittance_lut_uv(float height_km, float mu) {
    const float bottom = WHALE_ATMO_BOTTOM_RADIUS_KM;
    const float top = WHALE_ATMO_TOP_RADIUS_KM;
    const float r = bottom + clamp(height_km, 0.0, top - bottom);
    const float h = sqrt(top * top - bottom * bottom);
    const float rho = sqrt(max(r * r - bottom * bottom, 0.0));
    const float discriminant = r * r * (mu * mu - 1.0) + top * top;
    const float d = max(-r * mu + sqrt(max(discriminant, 0.0)), 0.0);
    const float d_min = top - r;
    const float d_max = rho + h;
    return vec2((d - d_min) / max(d_max - d_min, 1.0e-6), rho / h);
}

void atmosphere_transmittance_lut_params(vec2 uv, out float height_km, out float mu) {
    const float bottom = WHALE_ATMO_BOTTOM_RADIUS_KM;
    const float top = WHALE_ATMO_TOP_RADIUS_KM;
    const float h = sqrt(top * top - bottom * bottom);
    const float rho = h * clamp(uv.y, 0.0, 1.0);
    height_km = sqrt(rho * rho + bottom * bottom) - bottom;

    const float d_min = top - (bottom + height_km);
    const float d_max = rho + h;
    const float d = d_min + clamp(uv.x, 0.0, 1.0) * (d_max - d_min);
    const float r = bottom + height_km;
    mu = d <= 0.0 ? 1.0 : (h * h - rho * rho - d * d) / (2.0 * r * d);
    mu = clamp(mu, -1.0, 1.0);
}

// Transmittance LUT stores sqrt(transmittance) to keep precision near the horizon.
vec3 atmosphere_sample_transmittance_lut(sampler2D lut, float height_km, float mu) {
    const float r = WHALE_ATMO_BOTTOM_RADIUS_KM + max(height_km, 0.0);
    if (atmosphere_ground_blocked(r, mu)) {
        return vec3(0.0);
    }
    const vec3 encoded = texture(lut, atmosphere_transmittance_lut_uv(height_km, mu)).rgb;
    return encoded * encoded;
}

// Single scattering along a view ray, using the analytic transmittance for the sun. Used by the
// IBL cube bake, where no LUT is bound.
vec3 atmosphere_sky_raymarch(vec3 world_dir, vec3 sun_dir, vec3 sun_illuminance,
                             float camera_height_km, int steps) {
    const vec3 dir = normalize(world_dir);
    const float r = WHALE_ATMO_BOTTOM_RADIUS_KM + max(camera_height_km, 0.0);
    float distance = atmosphere_distance_to_top(r, dir.y);
    if (distance <= 0.0) {
        return vec3(0.0);
    }
    if (dir.y < 0.0) {
        const float ground = atmosphere_ray_sphere_nearest(vec3(0.0, r, 0.0), dir,
                                                           WHALE_ATMO_BOTTOM_RADIUS_KM);
        if (ground > 0.0) {
            distance = min(distance, ground);
        }
    }

    const float cos_sun = dot(dir, sun_dir);
    const float phase_rayleigh = atmosphere_rayleigh_phase(cos_sun);
    const float phase_mie = atmosphere_mie_phase(WHALE_ATMO_MIE_PHASE_G, cos_sun);
    const int sample_count = max(steps, 1);

    vec3 scatter = vec3(0.0);
    vec3 view_transmittance = vec3(1.0);
    float previous = 0.0;
    for (int index = 0; index < sample_count; ++index) {
        const float u = float(index + 1) / float(sample_count);
        const float t = distance * u * u;
        const float dt = t - previous;
        const float mid = 0.5 * (previous + t);
        previous = t;

        const float sample_height = atmosphere_height_at(r, dir.y, mid);
        const AtmosphereMedium medium = atmosphere_sample_medium(sample_height);
        const vec3 up = normalize(vec3(dir.x * mid, r + dir.y * mid, dir.z * mid));
        const float sun_mu = dot(up, sun_dir);
        const vec3 sun_transmittance = atmosphere_transmittance_analytic(sample_height, sun_mu,
                                                                         max(sample_count / 3, 6));
        const vec3 phase = medium.rayleigh * phase_rayleigh + medium.mie * phase_mie;
        scatter += view_transmittance * phase * sun_transmittance * sun_illuminance * dt;
        view_transmittance *= exp(-medium.extinction * dt);
        if (view_transmittance.x + view_transmittance.y + view_transmittance.z < 1.0e-5) {
            break;
        }
    }
    return scatter;
}

// Single scattering using the precomputed transmittance LUT. Used by the sky-view LUT bake.
vec3 atmosphere_sky_raymarch_lut(sampler2D transmittance_lut, vec3 world_dir, vec3 sun_dir,
                                 vec3 sun_illuminance, float camera_height_km, int steps) {
    const vec3 dir = normalize(world_dir);
    const float r = WHALE_ATMO_BOTTOM_RADIUS_KM + max(camera_height_km, 0.0);
    float distance = atmosphere_distance_to_top(r, dir.y);
    if (distance <= 0.0) {
        return vec3(0.0);
    }
    if (dir.y < 0.0) {
        const float ground = atmosphere_ray_sphere_nearest(vec3(0.0, r, 0.0), dir,
                                                           WHALE_ATMO_BOTTOM_RADIUS_KM);
        if (ground > 0.0) {
            distance = min(distance, ground);
        }
    }

    const float cos_sun = dot(dir, sun_dir);
    const float phase_rayleigh = atmosphere_rayleigh_phase(cos_sun);
    const float phase_mie = atmosphere_mie_phase(WHALE_ATMO_MIE_PHASE_G, cos_sun);
    const int sample_count = max(steps, 1);

    vec3 scatter = vec3(0.0);
    vec3 view_transmittance = vec3(1.0);
    float previous = 0.0;
    for (int index = 0; index < sample_count; ++index) {
        const float u = float(index + 1) / float(sample_count);
        const float t = distance * u * u;
        const float dt = t - previous;
        const float mid = 0.5 * (previous + t);
        previous = t;

        const float sample_height = atmosphere_height_at(r, dir.y, mid);
        const AtmosphereMedium medium = atmosphere_sample_medium(sample_height);
        const vec3 up = normalize(vec3(dir.x * mid, r + dir.y * mid, dir.z * mid));
        const float sun_mu = dot(up, sun_dir);
        const vec3 sun_transmittance =
            atmosphere_sample_transmittance_lut(transmittance_lut, sample_height, sun_mu);
        const vec3 phase = medium.rayleigh * phase_rayleigh + medium.mie * phase_mie;
        scatter += view_transmittance * phase * sun_transmittance * sun_illuminance * dt;
        view_transmittance *= exp(-medium.extinction * dt);
        if (view_transmittance.x + view_transmittance.y + view_transmittance.z < 1.0e-5) {
            break;
        }
    }
    return scatter;
}

// Sun disk with a soft edge and limb darkening. Added analytically on top of the LUT sky so the
// low-resolution sky-view LUT cannot clip or alias the sun.
vec3 atmosphere_sun_disk(vec3 world_dir, vec3 sun_dir, vec3 sun_illuminance,
                         sampler2D transmittance_lut, float camera_height_km) {
    const vec3 dir = normalize(world_dir);
    const float cos_angle = dot(dir, normalize(sun_dir));
    const float cos_radius = cos(WHALE_SUN_ANGULAR_RADIUS);
    if (cos_angle <= cos_radius) {
        return vec3(0.0);
    }
    const float sin_angle = sqrt(max(1.0 - cos_angle * cos_angle, 0.0));
    const float sin_radius = sqrt(max(1.0 - cos_radius * cos_radius, 0.0));
    const float limb = 0.55 + 0.45 * sqrt(max(1.0 - (sin_angle / sin_radius) * (sin_angle / sin_radius), 0.0));
    const float edge = smoothstep(cos_radius, cos_radius + 4.0e-6, cos_angle);
    const vec3 transmittance = atmosphere_sample_transmittance_lut(
        transmittance_lut, camera_height_km, normalize(sun_dir).y);
    return sun_illuminance * transmittance * (WHALE_SUN_DISK_SCALE * limb * edge);
}

vec3 atmosphere_sun_disk_analytic(vec3 world_dir, vec3 sun_dir, vec3 sun_illuminance,
                                  float camera_height_km) {
    const vec3 dir = normalize(world_dir);
    const vec3 sun = normalize(sun_dir);
    const float cos_angle = dot(dir, sun);
    const float cos_radius = cos(WHALE_SUN_ANGULAR_RADIUS);
    if (cos_angle <= cos_radius) {
        return vec3(0.0);
    }
    const float sin_angle = sqrt(max(1.0 - cos_angle * cos_angle, 0.0));
    const float sin_radius = sqrt(max(1.0 - cos_radius * cos_radius, 0.0));
    const float limb = 0.55 + 0.45 * sqrt(max(1.0 - (sin_angle / sin_radius) * (sin_angle / sin_radius), 0.0));
    const float edge = smoothstep(cos_radius, cos_radius + 4.0e-6, cos_angle);
    const vec3 transmittance = atmosphere_transmittance_analytic(camera_height_km, sun.y, 24);
    return sun_illuminance * transmittance * (WHALE_SUN_DISK_SCALE * limb * edge);
}

// --- sky-view LUT parameterisation -----------------------------------------------------------
// u is the azimuth relative to the sun (0.5 = toward the sun), so the wrap seam always sits at
// the anti-sun azimuth where the sky varies slowest. v follows UE4: the upper half covers the
// sky above the geometric horizon with extra texels near it; the lower half covers the ground.

vec3 atmosphere_skyview_basis(vec3 sun_dir) {
    const vec3 sun = normalize(sun_dir);
    vec3 horizontal = vec3(sun.x, 0.0, sun.z);
    const float length_sq = dot(horizontal, horizontal);
    horizontal = length_sq > 1.0e-6 ? horizontal * inversesqrt(length_sq) : vec3(1.0, 0.0, 0.0);
    return horizontal;
}

vec3 atmosphere_skyview_direction(vec2 uv, float view_height_km, vec3 sun_dir) {
    const float bottom = WHALE_ATMO_BOTTOM_RADIUS_KM;
    const float horizon_cos = sqrt(max(view_height_km * view_height_km - bottom * bottom, 0.0)) /
                              view_height_km;
    const float beta = acos(clamp(horizon_cos, -1.0, 1.0));
    const float zenith_horizon_angle = WHALE_ATMO_PI - beta;

    float zenith_angle = 0.0;
    if (uv.y < 0.5) {
        float coord = 2.0 * uv.y;
        coord = 1.0 - coord;
        coord *= coord;
        coord = 1.0 - coord;
        zenith_angle = zenith_horizon_angle * coord;
    } else {
        float coord = uv.y * 2.0 - 1.0;
        coord *= coord;
        zenith_angle = zenith_horizon_angle + beta * coord;
    }

    const float sin_zenith = sqrt(max(1.0 - cos(zenith_angle) * cos(zenith_angle), 0.0));
    const float cos_zenith = cos(zenith_angle);
    const float longitude = (uv.x - 0.5) * 2.0 * WHALE_ATMO_PI;
    const vec3 forward = atmosphere_skyview_basis(sun_dir);
    const vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), forward));
    return normalize(forward * (cos(longitude) * sin_zenith) +
                     right * (sin(longitude) * sin_zenith) + vec3(0.0, 1.0, 0.0) * cos_zenith);
}

vec2 atmosphere_skyview_uv(vec3 world_dir, float view_height_km, vec3 sun_dir,
                           bool intersect_ground) {
    const vec3 dir = normalize(world_dir);
    const float bottom = WHALE_ATMO_BOTTOM_RADIUS_KM;
    const float cos_zenith = clamp(dir.y, -1.0, 1.0);
    const float horizon_cos = sqrt(max(view_height_km * view_height_km - bottom * bottom, 0.0)) /
                              view_height_km;
    const float beta = acos(clamp(horizon_cos, -1.0, 1.0));
    const float zenith_horizon_angle = WHALE_ATMO_PI - beta;

    float v = 0.0;
    if (!intersect_ground) {
        float coord = acos(clamp(cos_zenith, -1.0, 1.0)) / max(zenith_horizon_angle, 1.0e-4);
        coord = 1.0 - coord;
        coord = sqrt(max(abs(coord), 0.0));
        coord = 1.0 - coord;
        v = coord * 0.5;
    } else {
        float coord = (acos(clamp(cos_zenith, -1.0, 1.0)) - zenith_horizon_angle) / max(beta, 1.0e-4);
        coord = sqrt(max(abs(coord), 0.0));
        v = coord * 0.5 + 0.5;
    }

    const vec3 forward = atmosphere_skyview_basis(sun_dir);
    const vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), forward));
    const float longitude = atan(dot(dir, right), dot(dir, forward));
    float u = longitude / (2.0 * WHALE_ATMO_PI) + 0.5;
    u = u - floor(u);
    return vec2(u, clamp(v, 0.0, 1.0));
}

// Interleaved gradient noise used to break 8-bit banding in wide sky gradients without a texture.
float atmosphere_dither(vec2 pixel) {
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

#endif
