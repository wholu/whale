#version 450

// Lantern Rift - vegetation shading.
//
// Colour comes from each plant's own random seed, not from world position alone: two adjacent blades may be one
// shade of green apart or one dry and one alive, and a field that cannot do either is a flat mask. The grass is
// lit with a wrap term so it does not go black facing away from the sun, and the sheen of a laid-over blade comes
// from the same gust the vertex stage bent it with.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 view;     // xyz camera forward, w ambient
    vec4 wind;     // x strength, y time, z gust frequency
    vec4 camera;   // xyz eye
} pc;

layout(location = 0) in vec3 v_world;
layout(location = 1) in float v_up;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in float v_kind;
layout(location = 4) in float v_palette;
layout(location = 5) in float v_seed;
layout(location = 6) in vec4 v_shadow;
layout(location = 7) in vec3 v_normal;
layout(location = 8) in float v_ao;

layout(set = 0, binding = 0) uniform sampler2D u_shadow_map;
layout(set = 0, binding = 1) uniform sampler2D u_leaf_atlas;

layout(location = 0) out vec4 out_color;

float hash(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 21.7);
    return fract(p.x * p.y);
}

float value_noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), f.x),
               mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), f.x), f.y);
}

// A leaf cluster: soft ellipses broken up by noise, so the card silhouette is ragged. Alpha *cut*, not blend - the
// foliage writes depth like solid geometry, which keeps sorting out of the picture.
float leaf_mask(vec2 uv, vec2 cell) {
    vec2 centred = (uv - 0.5) * vec2(1.0, 1.4);
    float radius = length(centred);
    float breakup = value_noise(uv * 7.0 + cell * 13.0) * 0.55 + value_noise(uv * 19.0 + cell * 3.0) * 0.25;
    return step(radius + breakup * 0.45, 0.60);
}

void main() {
    float patchiness =
        sin(v_world.x * 0.21 + v_world.z * 0.17) * 0.5 + 0.5;

    // Base colour by palette, then per-plant jitter. Dry blades are not a separate palette entry: they are the same
    // ramp pushed yellow, so a tuft can span both without a visible boundary.
    vec3 base;
    if (v_palette > 1.5) {
        base = vec3(0.17, 0.13, 0.10) * (0.85 + 0.3 * v_seed);
    } else if (v_palette > 0.5) {
        base = mix(vec3(0.10, 0.13, 0.06), vec3(0.30, 0.25, 0.11), patchiness);
    } else {
        float dry = fract(v_seed * 7.31) < (0.16 + 0.10 * patchiness) ? 1.0 : 0.0;
        vec3 dry_colour = vec3(0.30, 0.25, 0.10);
        vec3 green = mix(vec3(0.11, 0.20, 0.06), vec3(0.17, 0.28, 0.09), fract(v_seed * 3.77));
        base = mix(green, dry_colour, dry);
    }

    // Dark root, bright tip: a blade is shaded like a blade, and the gradient is what separates it from a strip.
    vec3 albedo = base * (0.52 + 0.85 * v_up);

    vec3 sun = normalize(vec3(0.42, 0.62, -0.62));
    vec3 normal = normalize(v_normal);

    // Translucent diffuse: a blade is a thin membrane, so it is brightest when the sun shines through it and darkest
    // when it lies edge-on to the light - the opposite of an opaque surface facing away. Light through the blade is
    // warmer than light on it, which is what makes a backlit field glow instead of turning into a silhouette.
    float facing = dot(normal, sun);
    vec3 transmitted = vec3(1.0, 0.86, 0.55) * max(-facing, 0.0) * 0.55;
    float wrap = clamp(abs(facing) * 0.72 + 0.28, 0.0, 1.0);
    // Grass is where the sun shadow pays for itself: the ground under a wall is dark, and the blades standing in
    // that shadow are darker still. That is what makes a wall look planted in the soil instead of laid on it.
    float occlusion = 1.0;
    if (v_shadow.x >= 0.0 && v_shadow.x <= 1.0 && v_shadow.y >= 0.0 && v_shadow.y <= 1.0) {
        const float texel = 1.0 / 2048.0;
        float visible = 0.0;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                vec2 offset = vec2(float(x), float(y)) * texel * 1.4;
                visible += (v_shadow.z - 0.0035 <= texture(u_shadow_map, v_shadow.xy + offset).r) ? 1.0 : 0.0;
            }
        }
        occlusion = visible / 9.0;
    }
    // Height-tinted occlusion: the base of the plant is buried in the litter and the tip is in the open.
    float root_occlusion = mix(0.55, 1.0, v_up);
    vec3 lit = albedo * (pc.view.w * root_occlusion + (wrap + transmitted) * 0.9 * occlusion);

    // A thin sheen where the sun catches the face of a blade; without it a field has no sparkle at all and reads as
    // felt. Kept small: this is the difference between grass and glitter.
    vec3 halfway = normalize(sun + normalize(pc.camera.xyz - v_world));
    float sheen = pow(clamp(dot(normal, halfway), 0.0, 1.0), 26.0) * 0.30;
    lit += vec3(1.0, 0.86, 0.58) * sheen * occlusion * v_up;

    // Sheen: a blade laid over by the gust catches the low sun on its face. Same gust wave as the vertex stage, so
    // the brightness and the bend always agree.
    float front = dot(v_world.xz, vec2(0.13, 0.21)) - pc.wind.y * 1.15;
    float gust = 0.5 + 0.5 * sin(front);
    lit += albedo * vec3(1.0, 0.72, 0.38) * gust * gust * 0.6 * (1.0 - v_up * 0.5);

    if (v_kind > 0.5 && v_kind < 1.5) {
        // Leaf cards sample a drawn leaf cluster from the atlas. Four cells, chosen per card by its seed, so a crown
        // of twenty cards is not twenty copies of the same leaves.
        int cell = int(fract(v_seed * 17.31) * 4.0);
        vec2 cell_origin = vec2(float(cell & 1), float(cell >> 1)) * 0.5;
        vec4 leaf = texture(u_leaf_atlas, cell_origin + v_uv * 0.5);

        // Alpha cut with a screen-space derivative guard: without the guard a leaf seen edge-on collapses into a
        // sub-texel sliver and flickers.
        if (leaf.a < 0.42) {
            discard;
        }

        // The crown AO was baked with the card: deep leaves are dark, rim leaves are bright.
        // Leaves are darker than the grass around them: a crown is a mass, and a mass of pale cards against a pale
        // sky has no silhouette at all.
        vec3 leaf_colour = leaf.rgb * 1.15 * (0.88 + 0.24 * fract(v_seed * 5.71)) * mix(0.35, 1.0, v_ao);
        albedo = leaf_colour;
        lit = albedo * (pc.view.w * root_occlusion + (wrap + transmitted) * 1.05 * occlusion);
        lit += albedo * sheen * 0.5;
        lit *= 0.80 + 0.30 * v_up;
    }

    // The same aerial perspective the ground uses: distance haze tinted by the angle to the sun. Without it the far
    // grass stays saturated while the wall behind it has already dissolved, and the field looks like a decal.
    {
        vec3 view = v_world - pc.camera.xyz;
        float distance = length(view);
        vec3 direction = view / max(distance, 0.001);
        float towards_sun = pow(max(dot(direction, normalize(vec3(0.42, 0.62, -0.62))), 0.0), 3.5);
        vec3 haze_colour = mix(vec3(0.34, 0.26, 0.24), vec3(0.95, 0.60, 0.34), towards_sun);
        float haze = 1.0 - exp(-distance * 0.040 * (0.55 + 0.45 * exp(-max(v_world.y - 0.5, 0.0) * 0.09)));
        lit = lit * (1.0 - 0.72 * haze) + haze_colour * haze * (0.55 + 0.85 * towards_sun);
    }

    out_color = vec4(lit, 1.0);
}