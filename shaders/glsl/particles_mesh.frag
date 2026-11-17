#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 3) uniform sampler2D scene_depth;

layout(location = 0) in vec3 v_world;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec4 v_color;
layout(location = 3) in float v_view_depth;
layout(location = 4) in float v_soft;
layout(location = 5) in float v_order;

layout(location = 0) out vec4 out_color;

void main() {
    vec2 screen_uv = gl_FragCoord.xy * frame.screen.zw;
    float scene = whale_linear_depth(textureLod(scene_depth, screen_uv, 0.0).r,
                                   frame.near_far.x, frame.near_far.y);
    if (v_view_depth > scene) {
        discard;
    }
    float fade = v_soft > 0.0 ? clamp((scene - v_view_depth) / v_soft, 0.0, 1.0) : 1.0;

    if (frame.misc.x > 0.5) {
        out_color = vec4(vec3(0.3, 0.7 + 0.3 * (1.0 - v_order), 1.0), 1.0);
        return;
    }

    float ndotl = max(dot(normalize(v_normal), -normalize(frame.sun.xyz)), 0.0);
    float light = 0.30 + 0.70 * ndotl;
    out_color = vec4(v_color.rgb * light * frame.sun.w, v_color.a * fade);
}
