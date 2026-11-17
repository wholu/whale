#version 450
#extension GL_GOOGLE_include_directive : require

#include "brdf.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec2 out_brdf;

layout(set = 0, binding = 0, std140) uniform BakeParams {
    vec4 face_size; // y = LUT size
    vec4 sun_direction_intensity;
    vec4 params;
} bake;

const uint kSamples = 1024u;

void main() {
    float NoV = clamp(v_uv.x, 1.0e-3, 1.0 - 1.0e-3);
    float roughness = clamp(v_uv.y, 0.0, 1.0);
    float r = clamp_roughness(roughness);
    float a2 = r * r * r * r;

    vec3 V = vec3(sqrt(max(1.0 - NoV * NoV, 0.0)), 0.0, NoV);
    vec3 N = vec3(0.0, 0.0, 1.0);

    float A = 0.0;
    float B = 0.0;
    for (uint i = 0; i < kSamples; ++i) {
        vec2 xi = hammersley_sequence(i, kSamples);
        vec3 H = importance_sample_ggx(xi, N, a2);
        vec3 L = normalize(2.0 * dot(V, H) * H - V);

        float NoL = saturate(L.z);
        float NoH = saturate(H.z);
        float VoH = saturate(dot(V, H));
        if (NoL > 0.0 && NoH > 0.0) {
            float Vis = V_SmithGGXCorrelated(NoV, NoL, a2);
            // G_Vis for the split-sum LUT, using the same height-correlated V as runtime.
            float G_vis = 4.0 * NoL * Vis * VoH / NoH;
            float m = 1.0 - VoH;
            float Fc = m * m * m * m * m;
            A += (1.0 - Fc) * G_vis;
            B += Fc * G_vis;
        }
    }

    out_brdf = vec2(A, B) / float(kSamples);
}
