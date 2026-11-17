#version 450

// Nine-tap golden-angle gather at half resolution. A sample only contributes when its own CoC
// reaches the tap distance, so sharp foreground never bleeds into a blurred background
// (Godot bokeh_dof.glsl `smoothstep(radius - 0.5, radius + 0.5, limit)`).

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform GatherParams {
    vec4 info; // half width, half height, max CoC pixels at half resolution, unused
} params;

layout(set = 0, binding = 1) uniform sampler2D color_coc_texture;

const int kTaps = 9;
const float kGoldenAngle = 2.39996323;

void main() {
    const vec4 center = texture(color_coc_texture, v_uv);
    const float center_radius = abs(center.a) * params.info.z;
    if (center_radius < 0.5) {
        out_color = center;
        return;
    }

    const vec2 texel = 1.0 / params.info.xy;
    vec3 accum = center.rgb;
    float total = 1.0;

    for (int index = 0; index < kTaps; ++index) {
        const float radius = sqrt((float(index) + 0.5) / float(kTaps));
        const float angle = float(index) * kGoldenAngle;
        const vec2 direction = vec2(cos(angle), sin(angle));
        const float tap_radius = radius * center_radius;
        const vec2 uv = v_uv + direction * radius * center_radius * texel;

        const vec4 sample_color = texture(color_coc_texture, uv);
        const float sample_radius = abs(sample_color.a) * params.info.z;
        const float limit = min(sample_radius, center_radius);
        const float weight = smoothstep(tap_radius - 0.5, tap_radius + 0.5, limit);
        accum += sample_color.rgb * weight;
        total += weight;
    }

    out_color = vec4(accum / total, center.a);
}
