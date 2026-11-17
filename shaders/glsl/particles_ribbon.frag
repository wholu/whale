#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 3) uniform sampler2D scene_depth;

layout(location = 0) in float v_across;
layout(location = 1) in vec4 v_color;
layout(location = 2) in float v_view_depth;
layout(location = 3) in float v_soft;
layout(location = 4) in float v_order;
layout(location = 5) in float v_along;

layout(location = 0) out vec4 out_color;

void main() {
    float edge = abs(v_across);
    float along_fade = smoothstep(0.0, 0.35, 1.0 - v_along);
    float coverage = (1.0 - edge * edge) * along_fade;
    vec2 screen_uv = gl_FragCoord.xy * frame.screen.zw;

    if (frame.misc.x > 0.5) {
        out_color = vec4(vec3(0.2, 0.8 + 0.2 * (1.0 - v_order), 1.0) * 1.4, coverage);
        return;
    }

    float scene = whale_linear_depth(textureLod(scene_depth, screen_uv, 0.0).r,
                                   frame.near_far.x, frame.near_far.y);
    if (v_view_depth > scene) {
        discard;
    }
    float fade = v_soft > 0.0 ? clamp((scene - v_view_depth) / v_soft, 0.0, 1.0) : 1.0;
    out_color = vec4(v_color.rgb, v_color.a * coverage * fade);
}
