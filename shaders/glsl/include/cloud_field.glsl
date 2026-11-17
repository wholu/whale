#ifndef WHALE_CLOUD_FIELD_GLSL
#define WHALE_CLOUD_FIELD_GLSL

// Shared procedural cloud density field and planet-shell intersection.
//
// Both the view-ray trace (`volumetric_cloud.comp`) and the light-space shadow trace
// reaches the same property through the cloud material graph: the shadow pass calls
// `VolumetricCloudCalcPixelMaterialInputs` and `SampleExtinctionCoefficients` for every shadow
// sample (VolumetricCloud.usf:1921-1945), exactly the material evaluation the view pass uses.
//
// Units: world positions and densities are metres; layer altitudes and planet radius are
// kilometres, matching the reference's `CloudLayerCenterKm` / `BottomRadiusKm` / `TopRadiusKm` contract.

#include "cloud_noise.glsl"

struct CloudField {
    vec4 layer; // planet radius km, bottom altitude km, layer height km, density 1/m
    vec4 shape; // coverage, shape scale 1/m, detail scale 1/m, erosion
    vec2 wind;  // horizontal drift, metres per second (x, z)
 // x mode (0 = procedural fBm, 1 = baked flipbook), y/z XYSize (tiles across/down),
 // w NumFrames. The flipbook fields are only read when mode is 1.
    vec4 noise;
 // x domain: noise-lattice units covered by one flipbook tile.
    vec4 noise_scale;
};

float cloud_saturate(float value) { return clamp(value, 0.0, 1.0); }

float cloud_hash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float cloud_value_noise(vec3 p) {
    const vec3 cell = floor(p);
    const vec3 f = fract(p);
    const vec3 blend = f * f * (3.0 - 2.0 * f);
    const float c000 = cloud_hash13(cell + vec3(0.0, 0.0, 0.0));
    const float c100 = cloud_hash13(cell + vec3(1.0, 0.0, 0.0));
    const float c010 = cloud_hash13(cell + vec3(0.0, 1.0, 0.0));
    const float c110 = cloud_hash13(cell + vec3(1.0, 1.0, 0.0));
    const float c001 = cloud_hash13(cell + vec3(0.0, 0.0, 1.0));
    const float c101 = cloud_hash13(cell + vec3(1.0, 0.0, 1.0));
    const float c011 = cloud_hash13(cell + vec3(0.0, 1.0, 1.0));
    const float c111 = cloud_hash13(cell + vec3(1.0, 1.0, 1.0));
    const float x00 = mix(c000, c100, blend.x);
    const float x10 = mix(c010, c110, blend.x);
    const float x01 = mix(c001, c101, blend.x);
    const float x11 = mix(c011, c111, blend.x);
    const float y0 = mix(x00, x10, blend.y);
    const float y1 = mix(x01, x11, blend.y);
    return mix(y0, y1, blend.z);
}

float cloud_shape_fbm(vec3 p) {
    float sum = 0.0;
    float amplitude = 0.5;
    for (int octave = 0; octave < 4; ++octave) {
        sum += cloud_value_noise(p) * amplitude;
        p = p * 2.03 + vec3(1.7, 9.2, 3.4);
        amplitude *= 0.5;
    }
    return sum;
}

bool cloud_ray_sphere(vec3 origin, vec3 dir, vec3 center, float radius, out float t_near,
                      out float t_far) {
    const vec3 offset = origin - center;
    const float b = dot(offset, dir);
    const float c = dot(offset, offset) - radius * radius;
    const float discriminant = b * b - c;
    if (discriminant < 0.0) {
        return false;
    }
    const float root = sqrt(discriminant);
    t_near = -b - root;
    t_far = -b + root;
    return true;
}

// Mirrors the tTop2/tBottom2 min/max selection in VolumetricCloud.usf:502-535.
bool cloud_shell_range(vec3 origin_km, vec3 dir, vec4 layer, out float t_min_km,
                       out float t_max_km) {
    const float planet_radius = layer.x;
    const float bottom_radius = planet_radius + layer.y;
    const float top_radius = bottom_radius + layer.z;
    const vec3 center = vec3(0.0, -planet_radius, 0.0);

    float top_near = 0.0;
    float top_far = 0.0;
    if (!cloud_ray_sphere(origin_km, dir, center, top_radius, top_near, top_far)) {
        return false;
    }
    float bottom_near = 0.0;
    float bottom_far = 0.0;
    if (cloud_ray_sphere(origin_km, dir, center, bottom_radius, bottom_near, bottom_far)) {
        const bool top_in_front = top_near > 0.0 && top_far > 0.0;
        const bool bottom_in_front = bottom_near > 0.0 && bottom_far > 0.0;
        float temp_top = top_in_front ? min(top_near, top_far) : max(top_near, top_far);
        const float temp_bottom = bottom_in_front ? min(bottom_near, bottom_far)
                                                  : max(bottom_near, bottom_far);
        if (bottom_in_front) {
            temp_top = max(0.0, min(top_near, top_far));
        }
        t_min_km = min(temp_bottom, temp_top);
        t_max_km = max(temp_bottom, temp_top);
    } else {
        t_min_km = top_near;
        t_max_km = top_far;
    }
    return t_max_km > t_min_km;
}

// Shadow-specific shell selection. Unlike the view trace this keeps the reference's under-layer early-out:
// when the bottom shell is not in front of the origin, the light ray starts inside or under the
// layer, so the shadow pass writes zeros and skips the march (VolumetricCloud.usf:1861-1898).
// Returns 0 = no top-shell hit, 1 = under the layer, 2 = trace [t_min_km, t_max_km].
int cloud_shadow_shell_range(vec3 origin_km, vec3 dir, vec4 layer, out float t_min_km,
                             out float t_max_km) {
    const float planet_radius = layer.x;
    const float bottom_radius = planet_radius + layer.y;
    const float top_radius = bottom_radius + layer.z;
    const vec3 center = vec3(0.0, -planet_radius, 0.0);
    t_min_km = 0.0;
    t_max_km = 0.0;

    float top_near = 0.0;
    float top_far = 0.0;
    if (!cloud_ray_sphere(origin_km, dir, center, top_radius, top_near, top_far)) {
        return 0;
    }

    float bottom_near = 0.0;
    float bottom_far = 0.0;
    if (cloud_ray_sphere(origin_km, dir, center, bottom_radius, bottom_near, bottom_far)) {
        const bool top_in_front = top_near > 0.0 && top_far > 0.0;
        const bool bottom_in_front = bottom_near > 0.0 && bottom_far > 0.0;
        float temp_top = top_in_front ? min(top_near, top_far) : max(top_near, top_far);
        const float temp_bottom = bottom_in_front ? min(bottom_near, bottom_far)
                                                  : max(bottom_near, bottom_far);
        if (!bottom_in_front) {
            return 1;
        }
 // Guard against the camera or the highest top-layer intersection.
        temp_top = max(0.0, min(top_near, top_far));
        t_min_km = min(temp_bottom, temp_top);
        t_max_km = max(temp_bottom, temp_top);
    } else {
 // Only the top shell was hit: its span is the whole trace range.
        t_min_km = top_near;
        t_max_km = top_far;
    }
    return 2;
}

// Shape/detail source. Procedural mode keeps the original fBm exactly; texture mode samples the
// baked flipbook with the reference's PseudoVolumeTexture convention. Both branches describe the same
// lattice, so the view and shadow traces can switch source without changing their contract.
float cloud_shape_field(vec3 lattice_position, CloudField field, sampler2D noise_texture) {
    if (field.noise.x > 0.5) {
        return cloud_noise_sample(noise_texture, lattice_position, field.noise,
                                  field.noise_scale.x);
    }
    return cloud_shape_fbm(lattice_position);
}

// Extinction per metre. Deterministic; `time` only translates the wind offset. Mirrors the
// view-trace field one-for-one; the shadow trace deliberately samples this same function.
float cloud_field_density(vec3 position, CloudField field, float time,
                          sampler2D noise_texture) {
    const float planet_radius_m = field.layer.x * 1000.0;
    const vec3 planet_center = vec3(0.0, -planet_radius_m, 0.0);
    const float altitude_m = length(position - planet_center) - planet_radius_m;
    const float altitude = (altitude_m - field.layer.y * 1000.0) / (field.layer.z * 1000.0);
    if (altitude <= 0.0 || altitude >= 1.0) {
        return 0.0;
    }
    const float coverage = cloud_saturate(field.shape.x);
    if (coverage <= 0.0 || field.layer.w <= 0.0) {
        return 0.0;
    }

    vec3 shape_position = position * field.shape.y;
    shape_position.x += field.wind.x * time * field.shape.y;
    shape_position.z += field.wind.y * time * field.shape.y;
    const float shape = cloud_shape_field(shape_position, field, noise_texture);
    const float base = cloud_saturate((shape - (1.0 - coverage)) / max(coverage, 0.05));
    const float profile =
        smoothstep(0.0, 0.10, altitude) * (1.0 - smoothstep(0.62, 1.0, altitude));
    const float detail = cloud_shape_field(position * field.shape.z + vec3(17.0, 5.0, 11.0),
                                           field, noise_texture) *
                         field.shape.w * (1.0 - altitude);
    return field.layer.w * profile * cloud_saturate(base - detail);
}

#endif
