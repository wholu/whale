#ifndef WHALE_CLOUD_SHADOW_GLSL
#define WHALE_CLOUD_SHADOW_GLSL

// Volumetric cloud shadow receiver.
//
// Set 3 is reserved for shadows. Bindings 4 and 5 are shared by both the CSM and UMBRA
// permutations declared in shadow.glsl:
// * binding 4: bilinear cloud shadow map written by shaders/glsl/cloud_shadow_map.comp,
// * binding 5: 240-byte CloudShadowUniforms block (renderer::CloudShadowUniforms).
//
// lighting (DeferredLightPixelShaders.usf:203). the reference stores reversed-Z in the shadow map; this
// project uses standard [0, 1] depth, so `saturate(clip.z)` replaces `saturate(1 - clip.z)`.
//
// When clouds/cloud shadows are off the host binds a 1x1 white texture and a zeroed block:
// `params.y` is zero, so every invocation returns 1 before touching the matrix or texture.
// That keeps the disabled path a descriptor-level no-op without a shader permutation.

layout(set = 3, binding = 4) uniform sampler2D cloud_shadow_map;

layout(set = 3, binding = 5, std140) uniform CloudShadowUniforms {
    mat4 world_to_light_clip;
    mat4 light_clip_to_world;
    vec4 layer;  // planet radius km, bottom altitude km, layer height km, density 1/m
    vec4 shape;  // coverage, shape scale 1/m, detail scale 1/m, erosion
    vec4 light;  // xyz travel direction, w far depth km
    vec4 params; // x sample count, y strength, z depth bias km, w time seconds
    vec4 wind;   // x wind x, y wind z, z resolution, w enabled
 // Flipbook mode/dimensions and domain, shared with the view trace's UBO. The receiver does
 // not sample the noise volume, but the block layout must match renderer::CloudShadowUniforms.
    vec4 noise;
    vec4 noise_scale;
} cloud_shadow;

// Returns the fraction of the directional sun that reaches `world_position` (metres).
float sample_cloud_shadow(vec3 world_position) {
    const float strength = cloud_shadow.params.y;
    if (!(strength > 0.0)) {
        return 1.0;
    }

    const vec4 clip = cloud_shadow.world_to_light_clip * vec4(world_position, 1.0);
    if (abs(clip.w) <= 1.0e-8) {
        return 1.0;
    }
    const vec3 ndc = clip.xyz / clip.w;
 // CloudShadowWorldSpaceToUv (VolumetricCloudCommon.ush:40-48).
    const vec2 uv = vec2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
    const vec3 data = texture(cloud_shadow_map, uv).rgb;

    const float sample_depth_km = clamp(ndc.z, 0.0, 1.0) * cloud_shadow.light.w;
    float optical_depth =
        data.y * (max(0.0, sample_depth_km - data.x) * 1000.0);
    optical_depth = min(data.z, optical_depth);
    const float visibility = clamp(exp(-optical_depth), 0.0, 1.0);

 // DeferredLightPixelShaders.usf:203 applies the strength a second time at the receiver.
    return mix(1.0, visibility, strength);
}

#endif
