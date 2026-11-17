#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 1) readonly buffer Emitters { EmitterDesc emitters[]; };
layout(set = 0, binding = 2) readonly buffer State { Particle state[]; };
layout(set = 0, binding = 7) readonly buffer LightList { uint light_list[]; };

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out float v_view_depth;
layout(location = 3) out float v_soft;
layout(location = 4) out float v_intensity;

void main() {
    uint particle_index = uint(gl_VertexIndex) / 6u;
    uint corner = uint(gl_VertexIndex) % 6u;
    uint slot = light_list[particle_index];
    Particle p = state[slot];
    EmitterDesc desc = emitters[p.ids.y];

    vec2 offsets[6] = vec2[](
        vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
        vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    vec2 offset = offsets[corner];

    vec3 right = normalize(vec3(frame.view[0][0], frame.view[1][0], frame.view[2][0]));
    vec3 up = normalize(vec3(frame.view[0][1], frame.view[1][1], frame.view[2][1]));
    float half_size = max(0.0, p.params.x) * 0.5 * 3.0;
    vec3 world = p.position_age.xyz + (right * offset.x + up * offset.y) * half_size;

    vec4 clip = frame.projection * (frame.view * vec4(world, 1.0));
    gl_Position = clip;
    v_uv = offset * 0.5 + 0.5;
    v_color = p.color;
    v_view_depth = clip.w;
    v_soft = desc.soft_distance;
    v_intensity = desc.light_intensity;
}
