#version 450
#extension GL_GOOGLE_include_directive : require

#include "atmosphere.glsl"
#include "cloud_sky_ao.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;
layout(location = 1) out vec2 out_velocity;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure;
} camera;

layout(set = 0, binding = 2, std140) uniform ViewParams {
    mat4 inv_view_projection;
    vec4 debug_flags;
    vec4 sky_params; // x = intensity, yzw = direction to sun
    vec4 sun_color;  // rgb = sun illuminance, linear
} view;

// R10 atmosphere LUTs. Binding 0 is the Bruneton transmittance LUT (sqrt encoded, RGBA16F);
// binding 1 is the per-frame sky-view LUT (RGBA16F).
layout(set = 1, binding = 0) uniform sampler2D transmittance_lut;
layout(set = 1, binding = 1) uniform sampler2D skyview_lut;

void main() {
    vec2 ndc = vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0);
    vec4 far_point = view.inv_view_projection * vec4(ndc, 1.0, 1.0);
    vec3 direction = normalize(far_point.xyz / far_point.w - camera.camera_position_exposure.xyz);

    const vec3 sun_dir = normalize(view.sky_params.yzw);
    const float intensity = max(view.sky_params.x, 0.0);
    const vec3 sun_illuminance = max(view.sun_color.rgb, vec3(0.0)) * intensity;
    const float camera_height_km = max(camera.camera_position_exposure.y, 0.0) * 0.001 + 0.001;

    const float view_radius = WHALE_ATMO_BOTTOM_RADIUS_KM + camera_height_km;
    const bool intersects_ground =
        atmosphere_ray_sphere_nearest(vec3(0.0, view_radius, 0.0), direction,
                                      WHALE_ATMO_BOTTOM_RADIUS_KM) > 0.0;
    const vec2 lut_uv = atmosphere_skyview_uv(direction, view_radius, sun_dir, intersects_ground);
    vec3 color = max(texture(skyview_lut, lut_uv).rgb, vec3(0.0));

 // Cloud SkyAO and multiple scattering are applied *inside* the sky-view bake, at every
 // atmosphere sample, exactly like the reference does (SkyAtmosphere.usf:745-755). This pass therefore
 // only samples the LUT: multiplying again here would double-apply the visibility.

 // The LUT resolution cannot resolve the 0.53 degree sun; add it analytically with the same
 // transmittance that reddens the disk at sunset.
    color += atmosphere_sun_disk(direction, sun_dir, sun_illuminance, transmittance_lut,
                                 camera_height_km);

 // Break 8-bit banding in the large, smooth sky gradient. The amplitude is about one
 // display-space LSB at mid grey and is invisible as noise after tonemapping.
    const float dither = atmosphere_dither(gl_FragCoord.xy) - 0.5;
    color *= 1.0 + dither * 0.0035;

    out_color = vec4(max(color, vec3(0.0)), 1.0);
    out_velocity = vec2(0.0);
}
