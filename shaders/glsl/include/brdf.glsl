#ifndef WHALE_BRDF_GLSL
#define WHALE_BRDF_GLSL

const float PI = 3.14159265358979323846;
const float MIN_ROUGHNESS = 0.045;

float saturate(float value) {
    return clamp(value, 0.0, 1.0);
}

vec3 saturate(vec3 value) {
    return clamp(value, vec3(0.0), vec3(1.0));
}

float clamp_roughness(float r) {
    return clamp(r, MIN_ROUGHNESS, 1.0);
}

// GGX normal distribution. a2 is alpha^2 = roughness^4.
float D_GGX(float NoH, float a2) {
    float d = NoH * NoH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

// Height-correlated Smith GGX visibility (Heitz), already divided by 4*NoL*NoV.
float V_SmithGGXCorrelated(float NoV, float NoL, float a2) {
    float lambda_v = NoL * sqrt(max(NoV * NoV * (1.0 - a2) + a2, 0.0));
    float lambda_l = NoV * sqrt(max(NoL * NoL * (1.0 - a2) + a2, 0.0));
    return 0.5 / max(lambda_v + lambda_l, 1.0e-8);
}

vec3 F_Schlick(vec3 F0, float VoH) {
    float m = max(1.0 - VoH, 0.0);
    float m2 = m * m;
    float f90 = saturate(50.0 * dot(F0, vec3(0.33)));
    return F0 + (f90 - F0) * (m2 * m2 * m);
}

float F_Schlick1(float F0, float VoH) {
    float m = max(1.0 - VoH, 0.0);
    float m2 = m * m;
    return F0 + (1.0 - F0) * (m2 * m2 * m);
}

uint radical_inverse_vdc(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return bits;
}

vec2 hammersley_sequence(uint i, uint count) {
    return vec2(float(i) / float(count), float(radical_inverse_vdc(i)) * 2.3283064365386963e-10);
}

vec3 importance_sample_ggx(vec2 xi, vec3 N, float a2) {
    float phi = 2.0 * PI * xi.x;
    float cos_theta = sqrt(max((1.0 - xi.y) / (1.0 + (a2 - 1.0) * xi.y), 0.0));
    float sin_theta = sqrt(max(1.0 - cos_theta * cos_theta, 0.0));
    vec3 h = vec3(cos(phi) * sin_theta, sin(phi) * sin_theta, cos_theta);

    vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(up, N));
    vec3 bitangent = cross(N, tangent);
    return normalize(tangent * h.x + bitangent * h.y + N * h.z);
}

// Stable tangent frame used by the anisotropic lobe when the mesh has no tangent attribute
// (the deferred path). Forward passes pass the interpolation tangent instead.
vec3 brdf_tangent(vec3 N) {
    vec3 axis = abs(N.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(axis, N));
}

// Shared Lambert + GGX body. pbr.frag, deferred_light.comp and lobe.glsl all call this so the
// default material path cannot drift between the forward and deferred renderers.
vec3 evaluate_brdf_standard(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic,
                            float roughness) {
    vec3 to_light = V + L;
    if (dot(to_light, to_light) < 1.0e-8) {
        return vec3(0.0);
    }
    vec3 H = normalize(to_light);
    float NoV = max(dot(N, V), 1.0e-4);
    float NoL = saturate(dot(N, L));
    float NoH = saturate(dot(N, H));
    float VoH = saturate(dot(V, H));
    if (NoL <= 0.0) {
        return vec3(0.0);
    }

    float r = clamp_roughness(roughness);
    float a2 = r * r * r * r;

    float D = D_GGX(NoH, a2);
    float Vis = V_SmithGGXCorrelated(NoV, NoL, a2);
    vec3 F = F_Schlick(F0, VoH);
    vec3 specular = D * Vis * F;

    vec3 f_no_v = F_Schlick(F0, NoV);
    vec3 kD = (1.0 - f_no_v) * (1.0 - metallic);
    vec3 diffuse = kD * albedo / PI;
    return diffuse + specular;
}

#endif
