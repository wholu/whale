#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 1) readonly buffer Emitters { EmitterDesc emitters[]; };
layout(set = 0, binding = 2) readonly buffer State { Particle state[]; };
layout(set = 0, binding = 3) uniform sampler2D scene_depth;
layout(set = 0, binding = 4) readonly buffer SpriteList { uint sprite_list[]; };

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out float v_view_depth;
layout(location = 3) out float v_soft;
layout(location = 4) out float v_order;
#if defined(WHALE_PARTICLE_LIT)
layout(location = 5) out vec3 v_world_position;
layout(location = 6) out float v_lit;
layout(location = 7) out float v_emissive;
#endif

void main() {
    uint particle_index = uint(gl_VertexIndex) / 6u;
    uint corner = uint(gl_VertexIndex) % 6u;
    uint slot = sprite_list[particle_index];
    Particle p = state[slot];
    EmitterDesc desc = emitters[p.ids.y];

    vec2 offsets[6] = vec2[](
        vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
        vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    vec2 offset = offsets[corner];

    vec3 right = normalize(vec3(frame.view[0][0], frame.view[1][0], frame.view[2][0]));
    vec3 up = normalize(vec3(frame.view[0][1], frame.view[1][1], frame.view[2][1]));
    float c = cos(p.params.y);
    float s = sin(p.params.y);
    vec2 rotated = vec2(offset.x * c - offset.y * s, offset.x * s + offset.y * c);
    float half_size = max(0.0, p.params.x) * 0.5;
    vec3 world = p.position_age.xyz + (right * rotated.x + up * rotated.y) * half_size;

    vec4 clip = frame.projection * (frame.view * vec4(world, 1.0));
    gl_Position = clip;
    v_uv = offset * 0.5 + 0.5;
    v_color = p.color;
    v_view_depth = clip.w;
    v_soft = desc.soft_distance;
    v_order = float(particle_index) / max(1.0, frame.misc.y);
#if defined(WHALE_PARTICLE_LIT)
    v_world_position = world;
    v_lit = clamp(desc.lit_weight, 0.0, 1.0);
    v_emissive = max(desc.emissive, 0.0);
#endif
}
