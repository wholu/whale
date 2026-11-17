#version 450
#extension GL_GOOGLE_include_directive : require

#include "brdf.glsl"
#include "sky.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BakeParams {
    vec4 face_size; // x = face, y = size, z = roughness
    vec4 sun_direction_intensity;
    vec4 params;
} bake;

layout(set = 0, binding = 1) uniform samplerCube sky_cube;

// Normalized estimator (Godot): sum(L*NoL) / sum(NoL). A constant environment therefore stays
// exactly 1 at every mip, which is the white-furnace property. Source mips are not prefiltered;
// the sky cube has a single level and all samples read level 0.
const uint kSamples = 256u;

void main() {
    uint face = uint(bake.face_size.x + 0.5);
    vec3 N = normalize(cube_face_direction(face, v_uv));
    float roughness = clamp(bake.face_size.z, 0.0, 1.0);

    if (roughness < 1.0e-3) {
        out_color = vec4(textureLod(sky_cube, N, 0.0).rgb, 1.0);
        return;
    }

    float r = clamp_roughness(roughness);
    float a2 = r * r * r * r;

    vec3 sum = vec3(0.0);
    float weight = 0.0;
    for (uint i = 0; i < kSamples; ++i) {
        vec2 xi = hammersley_sequence(i, kSamples);
        vec3 H = importance_sample_ggx(xi, N, a2);
        vec3 L = normalize(2.0 * dot(N, H) * H - N);
        float NoL = saturate(dot(N, L));
        if (NoL > 0.0) {
            sum += textureLod(sky_cube, L, 0.0).rgb * NoL;
            weight += NoL;
        }
    }

    out_color = vec4(sum / max(weight, 1.0e-4), 1.0);
}
