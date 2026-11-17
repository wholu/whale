#version 450
#extension GL_GOOGLE_include_directive : require

// Landscape sample sky: one fullscreen triangle evaluating the analytic sky gradient along the
// per-pixel world ray, then ray-marching the volumetric cloud slab (include/cloud_slab.glsl) and
// compositing the clouds over the gradient. The camera basis comes in through push constants
// (CPU derives it from the view matrix), the march time rides the unused fourth slot; the sun
// direction and colour come from the shared lights uniform. Drawn first, depth-tested against the
// cleared far plane with writes off, so every following geometry pass covers it.

#include "sky_gradient.glsl"
#include "cloud_slab.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

layout(set = 0, binding = 1, std140) uniform Lights {
    vec4 direction;  // xyz = surface-to-light direction
    vec4 color;      // rgb = light colour * intensity
    vec4 ambient;    // rgb ambient / sky fill
    vec4 time_params; // x = seconds since start (cloud march/wind)
} lights;

layout(push_constant) uniform SkyPush {
    vec4 right;    // xyz = camera right axis, w = tan(half fov x)
    vec4 up;       // xyz = camera up axis, w = tan(half fov y)
    vec4 forward;  // xyz = camera forward axis, w = march time (seconds)
} push;

// Henyey-Greenstein phase for the silver-lining forward scatter.
float cloud_phase(float cos_angle) {
    const float g = 0.35;
    const float g2 = g * g;
    const float denom = 1.0 + g2 - 2.0 * g * cos_angle;
    return (1.0 - g2) / (4.0 * 3.14159265 * denom * sqrt(max(denom, 1.0e-4)));
}

void main() {
    // v_uv is top-left origin; the negative-height viewport puts v_uv.y = 0 at the screen top,
    // so the Y-up NDC coordinate is 1 - 2 * v_uv.y (zenith at the top, horizon at the bottom).
    const vec2 ndc = vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0);
    const vec3 direction = normalize(push.forward.xyz + push.right.xyz * (ndc.x * push.right.w) +
                                     push.up.xyz * (ndc.y * push.up.w));
    const vec3 origin = camera.camera_position_exposure.xyz;
    const vec3 sun_direction = normalize(lights.direction.xyz);
    const float time = push.forward.w;

    const vec3 sky = sky_gradient(direction, sun_direction, lights.color.rgb);

    // Cloud slab march. Rays that never climb into the slab (looking down) skip straight to the
    // gradient; the terrain covers those pixels anyway.
    vec3 cloud_color = vec3(0.0);
    float transmittance = 1.0;
    if (direction.y > 0.02) {
        const float t_enter = (CLOUD_SLAB_BASE - origin.y) / direction.y;
        const float t_exit = min((CLOUD_SLAB_TOP - origin.y) / direction.y, 16000.0);
        if (t_exit > t_enter) {
            const float range = t_exit - t_enter;
            // Adaptive step count: near-vertical rays cross the thin slab in few long steps,
            // grazing rays need many short ones to stay under the noise wavelength.
            const int steps = int(clamp(range / 260.0, 18.0, 40.0));
            const float step_length = range / float(steps);
            // Per-pixel jitter hides the banding a uniform step grid would show.
            const float jitter = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
            const float phase = cloud_phase(dot(direction, sun_direction)) * 3.14159265;
            for (int step = 0; step < steps; ++step) {
                const float t = t_enter + (float(step) + jitter) * step_length;
                const vec3 sample_position = origin + direction * t;
                const float density = cloud_slab_density(sample_position, time, CLOUD_COVERAGE, t);
                if (density > 0.004) {
                    // Energy-conserving front-to-back integration: each step contributes its
                    // lit radiance weighted by the extinction it removes from the ray. Denser
                    // samples darken through the local sun transmittance instead of marching a
                    // second ray per sample.
                    const float extinction = density * step_length * 0.0016;
                    // Art-tuned body lighting: interiors go grey-blue, sun-facing edges go
                    // near-white, and the HG phase adds the silver lining at forward angles.
                    const float light_slope = exp(-density * 1.5);
                    const float phase_glow = min(phase * 3.14159265, 1.6) * 0.5 + 0.5;
                    const vec3 lit = mix(vec3(0.34, 0.38, 0.45),
                                         lights.color.rgb * 1.25 * phase_glow, light_slope) +
                                     lights.ambient.rgb * 0.45;
                    cloud_color += lit * extinction * transmittance;
                    transmittance *= exp(-extinction);
                    if (transmittance < 0.02) {
                        transmittance = 0.0;
                        break;
                    }
                }
            }
            cloud_color = clamp(cloud_color, vec3(0.0), vec3(8.0));
        }
    }

    const vec3 combined = sky * transmittance + cloud_color;
    out_color = vec4(combined, 1.0);
}
