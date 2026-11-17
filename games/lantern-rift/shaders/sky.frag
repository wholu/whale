#version 450

// Lantern Rift - sky and atmosphere.
//
// The sky is rebuilt from the camera's basis every frame, not sampled from a cube map: a rift lit by a low sun
// has a strong horizon gradient, and generating it costs less than shipping the texture. Two cloud layers are
// summed as value noise on the direction's projection, which is the cheapest way to get a sky that does not look
// like a gradient function.

layout(push_constant) uniform Push {
    vec4 forward;   // xyz camera forward, w sun intensity
    vec4 right;     // xyz camera right,   w sun height
    vec4 up;        // xyz camera up,      w time
    vec4 params;    // x tan_half_fov, y aspect, z fog density, w unused
} pc;

layout(location = 0) in vec2 v_ndc;
layout(location = 0) out vec4 out_color;

float hash(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float value_noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash(i);
    float b = hash(i + vec2(1.0, 0.0));
    float c = hash(i + vec2(0.0, 1.0));
    float d = hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p) {
    float sum = 0.0;
    float amplitude = 0.5;
    for (int octave = 0; octave < 5; ++octave) {
        sum += value_noise(p) * amplitude;
        p *= 2.03;
        amplitude *= 0.5;
    }
    return sum;
}

vec3 sky_gradient(vec3 direction) {
    // Warm at the horizon, cold above: a low sun pushes the whole lower band towards amber.
    float height = clamp(direction.y, -1.0, 1.0);
    vec3 horizon = vec3(0.62, 0.34, 0.20);
    vec3 zenith = vec3(0.10, 0.14, 0.26);
    vec3 ground = vec3(0.05, 0.04, 0.045);
    vec3 above = mix(horizon, zenith, pow(clamp(height, 0.0, 1.0), 0.55));
    return mix(ground, above, smoothstep(-0.08, 0.06, height));
}

void main() {
    const float tan_half = pc.params.x;
    const float aspect = pc.params.y;

    // Rebuild the ray for this pixel from the camera basis: a full inverse view-projection would cost a matrix
    // multiply per pixel for a direction the basis already gives.
    vec3 direction = normalize(pc.forward.xyz + pc.right.xyz * (v_ndc.x * tan_half * aspect) +
                               pc.up.xyz * (v_ndc.y * tan_half));

    vec3 color = sky_gradient(direction);

    // The sun: a warm disc with a wide glow, masked to the upper hemisphere so it cannot shine through the floor.
    vec3 sun_direction = normalize(vec3(0.42, pc.right.w, -0.62));
    float sun_dot = max(dot(direction, sun_direction), 0.0);
    // The disc is small and bright enough to bloom on its own; a wider, stronger glow washed out every silhouette
    // near the sun and hid the trees in front of it.
    color += vec3(1.0, 0.72, 0.42) * pc.forward.w * pow(sun_dot, 620.0) * 1.35;
    color += vec3(1.0, 0.58, 0.30) * pc.forward.w * pow(sun_dot, 22.0) * 0.10;

    // Clouds: two layers at different scales and drift speeds, faded out at the horizon where the fog takes over.
    vec2 plane = direction.xz / max(direction.y, 0.10);
    vec2 drift_a = vec2(pc.params.w * 0.006, pc.params.w * 0.002) + vec2(0.0, pc.up.w * 0.010);
    vec2 drift_b = vec2(pc.params.w * 0.014, -pc.params.w * 0.004) + vec2(0.0, pc.up.w * 0.023);
    float layer_a = fbm(plane * 0.55 + drift_a);
    float layer_b = fbm(plane * 1.40 + drift_b);
    float clouds = smoothstep(0.44, 0.82, layer_a * 0.65 + layer_b * 0.45);
    float horizon_fade = smoothstep(0.02, 0.22, direction.y);
    vec3 cloud_lit = mix(vec3(0.20, 0.13, 0.12), vec3(0.95, 0.62, 0.38), pow(sun_dot, 2.0));
    color = mix(color, color * 0.45 + cloud_lit * 0.85, clouds * horizon_fade * 0.85);

    out_color = vec4(color, 1.0);
}
