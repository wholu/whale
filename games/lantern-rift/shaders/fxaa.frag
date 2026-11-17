#version 450

// Anti-aliasing, applied to the graded image.
//
// This is the edge-directed blend that FXAA made standard: find the local luma contrast, work out whether the edge
// is more horizontal or vertical, then walk along it to find where it ends and blend the two sides. It costs two
// extra texture reads on most pixels and removes the staircase that made every railing, blade and roof edge look
// unfinished at 960x540.
//
// It runs on the graded image on purpose. Resolving before the tone curve would need the curve to be applied to the
// blend as well; after grading the image is already in display space, which is where the eye judges an edge.

layout(push_constant) uniform Push {
    vec4 texel;  // x 1/width, y 1/height, z unused, w unused
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_image;

layout(location = 0) out vec4 out_color;

float luma(vec3 colour) {
    return dot(colour, vec3(0.299, 0.587, 0.114));
}

void main() {
    // gl_FragCoord is in pixels of the destination; the source has the same size.
    const vec2 uv = gl_FragCoord.xy * pc.texel.xy;
    const vec2 texel = pc.texel.xy;

    vec3 centre_rgb = texture(u_image, uv).rgb;
    const float centre = luma(centre_rgb);

    const float north = luma(texture(u_image, uv + vec2(0.0, texel.y)).rgb);
    const float south = luma(texture(u_image, uv - vec2(0.0, texel.y)).rgb);
    const float west = luma(texture(u_image, uv - vec2(texel.x, 0.0)).rgb);
    const float east = luma(texture(u_image, uv + vec2(texel.x, 0.0)).rgb);

    const float north_south = abs(north - south);
    const float east_west = abs(east - west);
    const float strongest = max(north_south, east_west);

    // A minimum contrast keeps flat sky from being "sharpened" into noise.
    const float minimum = 0.022;
    if (strongest < minimum) {
        out_color = vec4(centre_rgb, 1.0);
        return;
    }

    // Two diagonal taps decide which way the edge runs.
    const float north_east = luma(texture(u_image, uv + vec2(texel.x, texel.y)).rgb);
    const float south_west = luma(texture(u_image, uv - vec2(texel.x, texel.y)).rgb);
    const float north_west = luma(texture(u_image, uv + vec2(-texel.x, texel.y)).rgb);
    const float south_east = luma(texture(u_image, uv + vec2(texel.x, -texel.y)).rgb);

    const bool horizontal = north_south >= east_west;
    const float gradient_a = horizontal ? north_south : east_west;
    const float gradient_b = horizontal ? east_west : north_south;
    const bool is_diagonal = abs(north_east + south_west - north_west - south_east) > 0.12 * gradient_a;

    // Walk along the edge in both directions until the luma stops matching, and blend by how far the two sides
    // agree: a long straight edge blends a lot, a corner blends almost nothing.
    const vec2 step_direction = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);
    float forward = 0.0;
    float backward = 0.0;
    for (int tap = 1; tap <= 6; ++tap) {
        const float scale = float(tap);
        forward += luma(texture(u_image, uv + step_direction * scale).rgb);
        backward += luma(texture(u_image, uv - step_direction * scale).rgb);
    }
    const float average = (forward + backward) / 12.0;
    const float balance = clamp(abs(average - centre) / max(gradient_a, 1e-4), 0.0, 1.0);

    vec3 blended = centre_rgb;
    if (!is_diagonal) {
        // Blend the two pixels across the edge, weighted by which side the centre pixel sits on.
        const vec3 across_a = horizontal ? texture(u_image, uv + vec2(0.0, texel.y)).rgb
                                         : texture(u_image, uv + vec2(texel.x, 0.0)).rgb;
        const vec3 across_b = horizontal ? texture(u_image, uv - vec2(0.0, texel.y)).rgb
                                         : texture(u_image, uv - vec2(texel.x, 0.0)).rgb;
        const float weight = clamp((north + south + east + west) / 4.0 - centre, -0.35, 0.35);
        const float mix_factor = 0.78 * balance * (0.55 + abs(weight) * 1.6);
        blended = mix(blended, (across_a + across_b) * 0.5, mix_factor);
    } else {
        // A diagonal edge gets the average of the four corners instead: averaging across it would smear the corner.
        const vec3 corners = (texture(u_image, uv + vec2(texel.x, texel.y)).rgb +
                              texture(u_image, uv - vec2(texel.x, texel.y)).rgb +
                              texture(u_image, uv + vec2(-texel.x, texel.y)).rgb +
                              texture(u_image, uv + vec2(texel.x, -texel.y)).rgb) * 0.25;
        blended = mix(blended, corners, 0.55 * balance);
    }

    out_color = vec4(blended, 1.0);
}
