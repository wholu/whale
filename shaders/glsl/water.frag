#version 450
#extension GL_GOOGLE_include_directive : require

// Landscape sample water shading. Scene-linear style matching landscape.frag's direct
// LDR output. Colour = deep/shallow body mix by column depth, a fresnel mirror of the
// analytic sky along the reflected ray (include/sky_gradient.glsl — the same gradient
// the sky pass paints, so the mirror always matches what is actually above the
// surface), sun Blinn-Phong highlight on the wave normal, crest foam whitening from
// the vertex stage, all attenuated by the per-vertex depth factor and the camera fade.
// Alpha is the blend weight the pipeline's source-alpha compositing applies.
//
// The vertex stage displaces with the grid-safe waves only (wavelength above the
// ~5.3 m cell); this stage folds the sub-grid detail waves (first = vertex_waves in
// the buffer) into the normal per pixel, where there is no sampling grid to alias —
// that is what makes near-camera water read as choppy instead of flat.
#define WATER_SET 1
#include "cloud_slab.glsl"
#include "noise.glsl"
#include "shadow.glsl"
#include "sky_gradient.glsl"
#include "water.glsl"

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in float v_depth;
layout(location = 3) in float v_foam;
layout(location = 4) in float v_fade;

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

layout(push_constant) uniform WaterPush {
    float time;
    uint vertex_waves;
    uint detail_waves;
    float fade_end;
} push;

const float kWavesMaskDepth = 2.0;

// The horizon haze colour the far surface fades toward — the sky gradient's horizon band, kept
// as a constant because the fade direction is always nearly level.
const vec3 kHorizonHaze = vec3(0.74, 0.82, 0.92);

void main() {
    const vec3 view_dir = normalize(camera.camera_position_exposure.xyz - v_world_position);
    vec3 normal = normalize(v_normal);

    // Sub-grid chop: fold the detail waves' slopes into the interpolated vertex normal.
    // Same buffer, same attenuation constants as the vertex fold, so shore and fade
    // behaviour matches.
    if (push.detail_waves > 0u) {
        const WaterWaveSample detail =
            water_gerstner_waves(int(push.vertex_waves), int(push.detail_waves), -1,
                                 v_world_position.xz, push.time, v_depth, kWavesMaskDepth, 9.81);
        normal = normalize(normal + vec3(detail.slope_xz.x, 0.0, detail.slope_xz.y));
    }

    const vec3 to_light = normalize(lights.direction.xyz);

    // Body colour: deep water is a dark blue-green, shallows trend toward the silt tone
    // as the column thins.
    const float shallow = clamp(v_depth / 4.0, 0.0, 1.0);
    const vec3 deep_color = vec3(0.014, 0.050, 0.078);
    const vec3 shallow_color = vec3(0.050, 0.100, 0.100);
    vec3 color = mix(deep_color, shallow_color, shallow);

    // Sky fresnel: the reflected ray evaluates the same analytic gradient the sky pass paints,
    // so grazing views mirror the actual sky (glow and disk included) above the surface.
    const float facing = clamp(dot(normal, view_dir), 0.0, 1.0);
    const float fresnel = pow(1.0 - facing, 4.0);
    const vec3 reflected = reflect(-view_dir, normal);
    const vec3 mirror = sky_gradient(reflected, lights.direction.xyz, lights.color.rgb);
    color = mix(color, mirror, fresnel * 0.75);

    // Cloud shadows march the same slab the sky paints: the specular and the sun-facing
    // scatter dim under cloud cover while the sky mirror stays lit.
    const float cloud_shadow =
        cloud_slab_shadow(v_world_position, to_light, lights.time_params.x, CLOUD_COVERAGE);

    // Sun highlight on the wave normal, under the cascade shadows (the sky mirror stays lit).
    const vec3 half_dir = normalize(to_light + view_dir);
    const float specular = pow(clamp(dot(normal, half_dir), 0.0, 1.0), 220.0);
    const float cast_shadow = sample_shadow(v_world_position, normal,
                                            length(camera.camera_position_exposure.xyz -
                                                   v_world_position));
    color += lights.color.rgb * specular * 1.4 * cloud_shadow * cast_shadow;

    // Crest foam whitening (the mask already includes the noise breakup) plus the shoreline
    // ring: a thin band where the water column thins toward the shore, broken up by the same
    // noise field so the edge reads as lapping foam instead of a painted stripe.
    const float shore_ring = smoothstep(0.55, 0.08, v_depth);
    const float shore_breakup =
        0.55 + 0.45 * noise_fbm2(v_world_position.xz * 0.9 + lights.time_params.x * 0.12, 131.0, 3, 0.5, 2.0);
    const float foam = clamp(v_foam, 0.0, 1.0) * 0.85 + shore_ring * shore_breakup;
    color = mix(color, vec3(0.86, 0.90, 0.92), clamp(foam, 0.0, 1.0));

    // Blend the far surface into the horizon sky so the fade reads as distance haze
    // on the water itself. Alpha is a thin-film model: land columns (zero baked
    // depth) contribute nothing, the film ramps over the first metre of column, and
    // the camera fade folds in last.
    // Blend the far surface into the horizon haze so the fade reads as distance haze on the
    // water itself. Alpha is a thin-film model: land columns (zero baked depth) contribute
    // nothing, the film ramps over the first metre of column, and the camera fade folds in last.
    color = mix(kHorizonHaze, color, v_fade);
    const float alpha =
        0.82 * v_fade * smoothstep(0.0, 0.10, v_depth) * clamp(v_depth / 0.8, 0.0, 1.0);
    out_color = vec4(color, alpha);
}
