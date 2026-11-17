#version 450
#extension GL_GOOGLE_include_directive : require

#include "brdf.glsl"
#include "sky.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BakeParams {
    vec4 face_size;
    vec4 sun_direction_intensity;
    vec4 params;
} bake;

layout(set = 0, binding = 1) uniform samplerCube sky_cube;

const uint kSamples = 256u;

void main() {
    uint face = uint(bake.face_size.x + 0.5);
    vec3 N = normalize(cube_face_direction(face, v_uv));

    vec3 up = abs(N.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
    vec3 tangent = normalize(cross(up, N));
    vec3 bitangent = cross(N, tangent);

    vec3 sum = vec3(0.0);
    for (uint i = 0; i < kSamples; ++i) {
        vec2 xi = hammersley_sequence(i, kSamples);
        // Cosine-weighted hemisphere: pdf = cos(theta)/PI, so the average is (1/PI) * integral.
        float phi = 2.0 * PI * xi.x;
        float cos_theta = sqrt(max(1.0 - xi.y, 0.0));
        float sin_theta = sqrt(xi.y);
        vec3 local = vec3(cos(phi) * sin_theta, sin(phi) * sin_theta, cos_theta);
        vec3 direction = tangent * local.x + bitangent * local.y + N * local.z;
        sum += textureLod(sky_cube, direction, 0.0).rgb;
    }

    out_color = vec4(sum / float(kSamples), 1.0);
}
