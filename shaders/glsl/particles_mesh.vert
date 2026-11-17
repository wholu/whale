#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 1) readonly buffer Emitters { EmitterDesc emitters[]; };
layout(set = 0, binding = 2) readonly buffer State { Particle state[]; };
layout(set = 0, binding = 5) readonly buffer MeshList { uint mesh_list[]; };

layout(location = 0) out vec3 v_world;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec4 v_color;
layout(location = 3) out float v_view_depth;
layout(location = 4) out float v_soft;
layout(location = 5) out float v_order;

const vec3 kCorners[8] = vec3[](
    vec3(-0.5, -0.5, -0.5), vec3(0.5, -0.5, -0.5), vec3(0.5, 0.5, -0.5), vec3(-0.5, 0.5, -0.5),
    vec3(-0.5, -0.5, 0.5), vec3(0.5, -0.5, 0.5), vec3(0.5, 0.5, 0.5), vec3(-0.5, 0.5, 0.5));

const uint kIndices[36] = uint[](
    0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
    0u, 1u, 5u, 0u, 5u, 4u, 3u, 6u, 2u, 3u, 7u, 6u,
    0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u);

void main() {
    uint instance = uint(gl_VertexIndex) / 36u;
    uint corner = uint(gl_VertexIndex) % 36u;
    uint slot = mesh_list[instance];
    Particle p = state[slot];
    EmitterDesc desc = emitters[p.ids.y];

    vec3 local = kCorners[kIndices[corner]];
    float c = cos(p.params.y);
    float s = sin(p.params.y);
    vec3 rotated = vec3(local.x * c + local.z * s, local.y, -local.x * s + local.z * c);
    float scale = max(0.001, p.params.x);
    vec3 world = p.position_age.xyz + rotated * scale;

    vec4 clip = frame.projection * (frame.view * vec4(world, 1.0));
    gl_Position = clip;
    v_world = world;
    v_normal = normalize(vec3(rotated.x, rotated.y, rotated.z));
    v_color = p.color;
    v_view_depth = clip.w;
    v_soft = desc.soft_distance;
    v_order = float(instance) / max(1.0, frame.misc.y);
}
