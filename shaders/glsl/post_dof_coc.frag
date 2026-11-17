#version 450

// Half-resolution depth-of-field prepass: box-downsample colour and store the signed,
// normalised circle of confusion in alpha. The CoC equation mirrors PostReference.cpp
// dof_coc_normalized() and the reference DepthOfFieldCommon.ush.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CocParams {
    vec4 depth_params; // focal distance, focal region, near transition, far transition
    vec4 lens_params;  // aperture, max CoC pixels, near plane, far plane
} params;

layout(set = 0, binding = 1) uniform sampler2D source_texture;
layout(set = 0, binding = 2) uniform sampler2D depth_texture;

// Forward-Z projection: depth 0 is the near plane, 1 the far plane.
float linearize_depth(float depth01) {
    const float near_plane = params.lens_params.z;
    const float far_plane = max(params.lens_params.w, near_plane + 1.0e-5);
    const float ndc = 2.0 * clamp(depth01, 0.0, 1.0) - 1.0;
    return (2.0 * near_plane * far_plane) / (far_plane + near_plane - ndc * (far_plane - near_plane));
}

void main() {
    const vec3 color = texture(source_texture, v_uv).rgb;

    ivec2 depth_pixel = ivec2(gl_FragCoord.xy) * 2;
    depth_pixel = clamp(depth_pixel, ivec2(0), textureSize(depth_texture, 0) - ivec2(1));
    const float scene_depth = linearize_depth(texelFetch(depth_texture, depth_pixel, 0).r);

    const float focal = max(params.depth_params.x, 1.0e-3);
    float depth = max(scene_depth, 1.0e-3);
    if (depth > focal) {
        depth = focal + max(0.0, depth - focal - max(params.depth_params.y, 0.0));
    }
    const float transition = depth < focal ? max(params.depth_params.z, 1.0e-3)
                                           : max(params.depth_params.w, 1.0e-3);
    const float ramp = clamp(abs(depth - focal) / transition, 0.0, 1.0);
    const float coc = clamp(max(params.lens_params.x, 0.0) * 2.0 *
                                abs(1.0 - focal / depth) * ramp,
                            0.0, 1.0);
    out_color = vec4(color, scene_depth < focal ? -coc : coc);
}
