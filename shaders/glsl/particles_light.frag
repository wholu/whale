#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 3) uniform sampler2D scene_depth;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in float v_view_depth;
layout(location = 3) in float v_soft;
layout(location = 4) in float v_intensity;

layout(location = 0) out vec4 out_color;

void main() {
    vec2 centered = v_uv * 2.0 - 1.0;
    float radius = dot(centered, centered);
    if (radius > 1.0) {
        discard;
    }
    float coverage = pow(smoothstep(1.0, 0.0, radius), 2.0);
    vec2 screen_uv = gl_FragCoord.xy * frame.screen.zw;
    float scene = whale_linear_depth(textureLod(scene_depth, screen_uv, 0.0).r,
                                   frame.near_far.x, frame.near_far.y);
    if (v_view_depth > scene) {
        discard;
    }
    float fade = v_soft > 0.0 ? clamp((scene - v_view_depth) / v_soft, 0.0, 1.0) : 1.0;
    out_color = vec4(v_color.rgb * v_intensity, v_color.a * coverage * fade);
}
