#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 1) readonly buffer Emitters { EmitterDesc emitters[]; };
layout(set = 0, binding = 2) readonly buffer State { Particle state[]; };
layout(set = 0, binding = 6) readonly buffer RibbonList { uint ribbon_list[]; };

layout(location = 0) out float v_across;
layout(location = 1) out vec4 v_color;
layout(location = 2) out float v_view_depth;
layout(location = 3) out float v_soft;
layout(location = 4) out float v_order;
layout(location = 5) out float v_along;

void main() {
    uint particle_index = uint(gl_VertexIndex) / 6u;
    uint corner = uint(gl_VertexIndex) % 6u;
    uint slot = ribbon_list[particle_index];
    Particle p = state[slot];
    EmitterDesc desc = emitters[p.ids.y];

    vec3 head = p.position_age.xyz;
    vec3 velocity = p.velocity_life.xyz;
    float speed = length(velocity);
    vec3 direction = speed > 1.0e-4 ? velocity / speed : vec3(0.0, 0.0, -1.0);
    float length_scale = clamp(speed * 0.10, 0.08, 0.9);
    vec3 tail = head - direction * length_scale;
    vec3 to_eye = normalize(frame.camera.xyz - head);
    vec3 side = normalize(cross(direction, to_eye));
    if (any(isnan(side)) || length(side) < 1.0e-4) {
        side = vec3(1.0, 0.0, 0.0);
    }
    float width = max(0.002, desc.trail_width);
    vec3 corners[4] = vec3[](tail - side * width, tail + side * width, head - side * width,
                             head + side * width);
    uint indices[6] = uint[](0u, 1u, 2u, 2u, 1u, 3u);
    vec3 world = corners[indices[corner]];

    vec4 clip = frame.projection * (frame.view * vec4(world, 1.0));
    gl_Position = clip;
    bool right = (corner == 1u || corner == 3u);
    v_across = right ? 1.0 : -1.0;
    v_along = (corner >= 2u) ? 1.0 : 0.0;
    v_color = p.color;
    v_view_depth = clip.w;
    v_soft = desc.soft_distance;
    v_order = float(particle_index) / max(1.0, frame.misc.y);
}
