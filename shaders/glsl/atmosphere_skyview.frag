#version 450
#extension GL_GOOGLE_include_directive : require

#include "atmosphere_skyview_multiscatter.glsl"

// Per-frame sky-view LUT. It is parameterised by camera height and sun direction only (not by
// camera orientation), so a 192x104 LUT replaces a per-pixel atmosphere march. The size must
// match SkyAtmospherePassDesc::skyview_* in engine/renderer/include/whale/renderer/Sky.h.
const vec2 kLutSize = vec2(192.0, 104.0);

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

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
    vec4 sky_params;
    vec4 sun_color;
} view;

// Set 1 is shared with the visible sky pass, so the same layout serves both
// (engine/renderer/include/whale/renderer/Sky.h): 0 transmittance LUT, 1 sky-view LUT,
// 2/3 cloud SkyAO map + block, 4/5 multiple-scattering LUT + block.
// The two blocks come from the includes: `cloud_sky_ao.glsl` declares 2/3 and
// `atmosphere_multiscatter.glsl` the sample helpers; binding 4/5 are declared here because the
// block is also used by the bake compute shader.
layout(set = 1, binding = 0) uniform sampler2D transmittance_lut;
layout(set = 1, binding = 4) uniform sampler2D multiscatter_lut;

layout(set = 1, binding = 5, std140) uniform MultiScatterUniforms {
    vec4 params; // x lut sample count, y high quality, z multi scattering factor, w unused
    vec4 albedo; // rgb ground albedo, w unused
} ms;

void main() {
    const vec2 uv = gl_FragCoord.xy / kLutSize;
    const vec3 sun_dir = normalize(view.sky_params.yzw);
    const vec3 sun_illuminance =
        max(view.sun_color.rgb, vec3(0.0)) * max(view.sky_params.x, 0.0);
    const float camera_height_km =
        max(camera.camera_position_exposure.y, 0.0) * 0.001 + 0.001;
    const float view_radius = WHALE_ATMO_BOTTOM_RADIUS_KM + camera_height_km;

    const vec3 direction = atmosphere_skyview_direction(uv, view_radius, sun_dir);

 // the reference couples the SkyAO consumer to the multiple-scattering term: its SkyView LUT bake sets
 // `MULTISCATTERING_APPROX_SAMPLING_ENABLED = 1` unconditionally
 // (SkyAtmosphereRendering.cpp:1071), and `SAMPLE_CLOUD_SKYAO` multiplies
 // `MultiScatteredLuminance0` (SkyAtmosphere.usf:745-749). With a zero factor there is no
 // carrier term, so `--no-cloud-sky-ao-multiscatter` drops the AO too, exactly like the reference.
    const bool sky_ao_enabled = cloud_sky_ao.params.z > 0.0;
    const float multiscatter_factor = ms.params.z;

    vec3 color = vec3(0.0);
    if (uv.y < 0.5) {
        if (multiscatter_factor > 0.0) {
 // the reference's march: single scattering plus the multiple-scattering transfer, with the SkyAO
 // visibility applied at every atmosphere sample (SkyAtmosphere.usf:745-755).
            color = atmosphere_skyview_raymarch_multiscatter(
                transmittance_lut, multiscatter_lut, direction, sun_dir, sun_illuminance,
                camera_height_km, 28, multiscatter_factor, sky_ao_enabled,
                camera.camera_position_exposure.xyz);
        } else {
            color = atmosphere_sky_raymarch_lut(transmittance_lut, direction, sun_dir,
                                                sun_illuminance, camera_height_km, 28);
        }
    } else {
 // Ground half of the LUT: below the geometric horizon the ray hits the planet. The
 // visible sky pass is depth-tested, so this is only used for uncovered pixels.
        color = vec3(0.004, 0.0045, 0.005);
    }
    out_color = vec4(max(color, vec3(0.0)), 1.0);
}
