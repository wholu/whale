#version 450
#extension GL_GOOGLE_include_directive : require

#include "sky.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BakeParams {
    vec4 face_size;               // x = face, y = size, z/w unused
    vec4 sun_direction_intensity; // xyz = direction, w = intensity
    vec4 params;                  // rgb = sun color
} bake;

void main() {
    uint face = uint(bake.face_size.x + 0.5);
    vec3 direction = normalize(cube_face_direction(face, v_uv));
    vec3 color = procedural_sky(direction, normalize(bake.sun_direction_intensity.xyz), bake.params.rgb,
                                bake.sun_direction_intensity.w);
    out_color = vec4(color, 1.0);
}
