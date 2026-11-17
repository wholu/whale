#version 450

// Composite of the Strata software-raster debug resolve. The vertex module emits top-left
// origin UVs, so no additional flip is needed.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D preview_texture;

void main() {
    out_color = texture(preview_texture, v_uv);
}
