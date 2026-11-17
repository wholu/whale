#ifndef WHALE_CLOUD_SKY_AO_GLSL
#define WHALE_CLOUD_SKY_AO_GLSL

// Cloud SkyAO receiver for the visible sky pass.
//
// Mirrors GetCloudVolumetricShadow (VolumetricCloudCommon.ush:54-68) against the filtered map
// written by shaders/glsl/cloud_sky_ao_filter.comp. The project uses standard [0, 1] depth, so
// `saturate(ndc.z)` replaces the reference's `saturate(1 - ndc.z)`.
//
// the reference's active SkyAO consumer multiplies MultiScatteredLuminance0 inside the sky-atmosphere
// integration (SkyAtmosphere.usf:745-749). This project's atmosphere has single scattering only,
// so the caller applies the visibility to the whole sky-view radiance. The strength is already
// baked into the traced optical depth, which is why this helper has no receiver-side strength
// lerp (unlike sample_cloud_shadow in cloud_shadow.glsl).
//
// Disabled path: the host binds a 1x1 white texture and a zeroed block, so `params.z` is zero and
// every invocation returns 1 before touching the matrix or the map.
//
// std140 layout shared with renderer::SkyAOUniforms in engine/renderer/include/whale/renderer/Sky.h.
layout(set = 1, binding = 2) uniform sampler2D cloud_sky_ao_map;

layout(set = 1, binding = 3, std140) uniform CloudSkyAOUniforms {
    mat4 world_to_light_clip;
    vec4 params; // x far depth km, y strength, z enabled, w unused
} cloud_sky_ao;

float sample_cloud_sky_ao(vec3 world_position) {
    if (!(cloud_sky_ao.params.z > 0.0)) {
        return 1.0;
    }

    const vec4 clip = cloud_sky_ao.world_to_light_clip * vec4(world_position, 1.0);
    if (abs(clip.w) <= 1.0e-8) {
        return 1.0;
    }
    const vec3 ndc = clip.xyz / clip.w;
 // CloudShadowWorldSpaceToUv (VolumetricCloudCommon.ush:40-48).
    const vec2 uv = vec2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
    const vec3 data = texture(cloud_sky_ao_map, uv).rgb;

    const float sample_depth_km = clamp(ndc.z, 0.0, 1.0) * cloud_sky_ao.params.x;
    float optical_depth =
        data.y * (max(0.0, sample_depth_km - data.x) * 1000.0);
    optical_depth = min(data.z, optical_depth);
    return clamp(exp(-optical_depth), 0.0, 1.0);
}

#endif
