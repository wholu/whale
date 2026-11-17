#version 450

// Screen-space outline. Two edge sources share this pass:
//   * depth edge: 3x3 Laplacian on linear depth at a configurable pixel radius, plus an
//     optional reconstructed-normal crease term. `edge.x == 0` keeps the legacy depth-only
//     behaviour exactly.
//   * object mask ("stencil"): the toon/NPR object coverage is dilated by `params.x` pixels
//     with a Chebyshev ring. Pixels already inside the mask are never painted.
// `edge.y` selects depth (1), mask (2) or both (3).
layout(location = 0) in vec2 v_uv;

layout(location = 0) out vec4 out_color;
layout(location = 1) out vec2 out_velocity;

layout(set = 0, binding = 0, std140) uniform OutlineParams {
    vec4 color;
    // x = pixel width, y = relative depth threshold, z = near plane, w = far plane
    vec4 params;
    // x = normal threshold (0 = off), y = mode, z = tan(fov/2), w = aspect
    vec4 edge;
    vec4 reserved;
} outline;

layout(set = 0, binding = 1) uniform sampler2D depth_texture;
layout(set = 0, binding = 2) uniform sampler2D mask_texture;

float linear_depth(vec2 uv) {
    float depth = texture(depth_texture, uv).r;
    if (depth >= 0.999999) {
        return 1.0e6;
    }
    float near_plane = max(outline.params.z, 1.0e-4);
    float far_plane = max(outline.params.w, near_plane + 1.0e-4);
    return (near_plane * far_plane) / (far_plane - depth * (far_plane - near_plane));
}

// View-space reconstruction used only by the normal term. The fullscreen UV matches the scene
// textures, so a perspective unprojection from depth is enough; no normal target is needed.
vec3 view_position(vec2 uv) {
    float z = linear_depth(uv);
    if (z >= 1.0e5) {
        z = max(outline.params.w, 1.0);
    }
    vec2 ndc = uv * 2.0 - 1.0;
    float tan_half = max(outline.edge.z, 1.0e-4);
    float aspect = max(outline.edge.w, 1.0e-4);
    return vec3(ndc.x * z * tan_half * aspect, ndc.y * z * tan_half, -z);
}

float normal_edge(vec2 uv, vec2 texel) {
    vec3 center = view_position(uv);
    vec3 right = view_position(uv + vec2(texel.x, 0.0));
    vec3 left = view_position(uv - vec2(texel.x, 0.0));
    vec3 up = view_position(uv + vec2(0.0, texel.y));
    vec3 down = view_position(uv - vec2(0.0, texel.y));
    vec3 a = cross(right - center, up - center);
    vec3 b = cross(left - center, down - center);
    float la = length(a);
    float lb = length(b);
    if (la < 1.0e-6 || lb < 1.0e-6) {
        return 0.0;
    }
    return clamp(1.0 - dot(a / la, b / lb), 0.0, 2.0);
}

bool depth_edge(vec2 uv, vec2 texel) {
    float center = linear_depth(uv);
    if (center >= 1.0e5) {
        return false;
    }

    float d00 = linear_depth(uv + vec2(-texel.x, -texel.y));
    float d10 = linear_depth(uv + vec2(0.0, -texel.y));
    float d20 = linear_depth(uv + vec2(texel.x, -texel.y));
    float d01 = linear_depth(uv + vec2(-texel.x, 0.0));
    float d21 = linear_depth(uv + vec2(texel.x, 0.0));
    float d02 = linear_depth(uv + vec2(-texel.x, texel.y));
    float d12 = linear_depth(uv + vec2(0.0, texel.y));
    float d22 = linear_depth(uv + vec2(texel.x, texel.y));

    // Laplacian on linear depth. A first-derivative Sobel also fires on the ground plane near
    // the horizon, where the depth slope is steep but continuous; the second derivative is zero
    // on any flat/sloped plane and only reacts to a real depth discontinuity or corner.
    float laplacian = abs(d00 + d10 + d20 + d01 + d21 + d02 + d12 + d22 - 8.0 * center) /
                      max(center, 1.0e-4);
    if (laplacian >= max(outline.params.y, 1.0e-5)) {
        return true;
    }
    if (outline.edge.x > 0.0 && normal_edge(uv, texel) >= outline.edge.x) {
        return true;
    }
    return false;
}

bool mask_edge(vec2 uv) {
    if (texture(mask_texture, uv).r > 0.5) {
        // Inside the object: never paint the body with its own outline.
        return false;
    }
    int radius = int(ceil(max(outline.params.x, 0.5)));
    vec2 inv_size = 1.0 / vec2(textureSize(mask_texture, 0));
    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            vec2 offset = vec2(float(x), float(y)) * inv_size;
            if (texture(mask_texture, uv + offset).r > 0.5) {
                return true;
            }
        }
    }
    return false;
}

void main() {
    // The pass renders with the same negative viewport as the scene, so v_uv already matches
    // the scene textures.
    vec2 uv = v_uv;
    vec2 texel = outline.params.x / vec2(textureSize(depth_texture, 0));
    int mode = int(outline.edge.y + 0.5);
    bool edge = false;
    if (mode == 1 || mode == 3) {
        edge = depth_edge(uv, texel);
    }
    if (!edge && (mode == 2 || mode == 3)) {
        edge = mask_edge(uv);
    }
    if (!edge) {
        discard;
    }

    out_color = vec4(outline.color.rgb, 1.0);
    out_velocity = vec2(0.0);
}
