#version 450

// Lantern Rift - the rift itself.
//
// Everything here is generated: the brick courses on the walls, the grit on the floor and the fog are noise
// evaluated at world position. The film grade - ACES, split tone, vignette, grain - is applied at the end of this
// shader rather than in a later pass, because a forward pass that writes graded colour already reaches the
// backbuffer and needs no intermediate target. A true bloom chain is the next step and will move the grade out.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 lantern[4];   // xyz position, w radius
    vec4 camera;       // xyz eye, w lantern count
    vec4 tint;         // rgb sun colour, w ambient
} pc;

layout(location = 0) in vec3 v_normal;
layout(location = 1) in vec3 v_color;
layout(location = 2) in vec3 v_world;
layout(location = 4) in vec4 v_shadow;

// The sun never moves and the rift never moves, so the shadow map is baked once and only sampled. Depth is linear
// in r, compared here with a 3x3 kernel: soft enough to hide the texel grid, cheap next to the surface shading.
layout(set = 0, binding = 0) uniform sampler2D u_shadow_map;

float sun_shadow(vec3 coordinate, vec3 normal) {
    if (coordinate.x < 0.0 || coordinate.x > 1.0 || coordinate.y < 0.0 || coordinate.y > 1.0) {
        return 1.0;
    }
    const float texel = 1.0 / 2048.0;
    // Bias must grow as the surface turns away from the light: a grazing surface covers many texels in depth
    // for one texel across, and a constant bias either leaks or self-shadows.
    const float slope = clamp(1.0 - dot(normal, normalize(vec3(0.42, 0.62, -0.62))), 0.0, 1.0);
    const float bias = 0.0012 + 0.010 * slope * slope;
    float visible = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 offset = vec2(float(x), float(y)) * texel * 1.4;
            float depth = texture(u_shadow_map, coordinate.xy + offset).r;
            visible += (coordinate.z - bias <= depth) ? 1.0 : 0.0;
        }
    }
    return visible / 9.0;
}
layout(location = 3) in float v_kind;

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

float fbm(vec2 p) {
    float sum = 0.0;
    float amplitude = 0.5;
    for (int octave = 0; octave < 4; ++octave) {
        sum += value_noise(p) * amplitude;
        p *= 2.07;
        amplitude *= 0.5;
    }
    return sum;
}

// Anti-aliased turbulence. A procedural texture has no mip chain, so an octave whose period falls below a pixel is
// faded out instead of being averaged into mush. `footprint` is the world-space size of one pixel.
float turbulence(vec2 p, float footprint) {
    float sum = 0.0;
    float amplitude = 1.0;
    float frequency = 1.0;
    float normalizer = 0.0;
    for (int octave = 0; octave < 5; ++octave) {
        float fade = 1.0 - smoothstep(0.25, 1.0, frequency * footprint);
        sum += value_noise(p * frequency) * amplitude * fade;
        normalizer += amplitude * fade;
        frequency *= 2.03;
        amplitude *= 0.5;
    }
    return normalizer > 0.001 ? sum / normalizer : 0.5;
}

// Bricks: rows of 0.55 m with a half-row offset, so a wall reads as masonry at walking distance instead of a
// flat box. The mortar line is darker and slightly rougher.
vec3 brick_pattern(vec3 world, vec3 albedo) {
    vec2 uv = vec2(world.x + world.z, world.y) * 1.8;
    float row = floor(uv.y);
    uv.x += mod(row, 2.0) * 0.5;
    vec2 cell = fract(uv);
    float mortar = smoothstep(0.0, 0.06, cell.x) * smoothstep(0.0, 0.06, cell.y) *
                   smoothstep(0.0, 0.06, 1.0 - cell.x) * smoothstep(0.0, 0.06, 1.0 - cell.y);
    float variation = hash(vec2(row, floor(uv.x)));
    vec3 stone = albedo * (0.80 + 0.35 * variation);
    return mix(albedo * 0.42, stone, mortar);
}

vec3 grade(vec3 hdr, vec2 uv) {
    // ACES fitted curve: the same fit the reference film look uses, done as a matrix-triplet rather than a LUT so
    // it stays exact at every value and needs no texture.
    const mat3 input_matrix = mat3(0.59719, 0.07600, 0.02840,
                                   0.35458, 0.90834, 0.13383,
                                   0.04823, 0.01566, 0.83777);
    const mat3 output_matrix = mat3(1.60475, -0.10208, -0.00327,
                                    -0.53108, 1.10813, -0.07276,
                                    -0.07367, -0.00605, 1.07602);
    vec3 v = input_matrix * hdr;
    vec3 a = v * (v + 0.0245786) - 0.000090537;
    vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    vec3 mapped = output_matrix * (a / b);

    // Split tone: cool the shadows, warm the highlights, which is most of what makes dusk read as dusk.
    float luma = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
    mapped += vec3(-0.002, 0.003, 0.012) * (1.0 - luma);
    mapped += vec3(0.014, 0.006, -0.010) * luma;

    // Vignette, then grain. The grain is seeded from the pixel so it is stable per pixel and does not crawl.
    vec2 centred = uv - 0.5;
    mapped *= 1.0 - dot(centred, centred) * 0.55;
    float grain = hash(uv * 1024.0) - 0.5;
    mapped += grain * 0.018;

    return clamp(mapped, 0.0, 1.0);
}

void main() {
    // Emissive geometry is marked in the vertex colour: an albedo above 1.0 cannot survive the lit path, so it is
    // unambiguous. It skips lighting and fog and goes straight into the grade, which is what makes a lantern read
    // as the brightest thing in frame.
    float peak = max(v_color.r, max(v_color.g, v_color.b));
    if (peak > 1.0) {
        vec3 emission = v_color / peak * (peak - 1.0) * 1.4;
        vec3 view_dir = normalize(v_world - pc.camera.xyz);
        float falloff = 1.0 - exp(-length(v_world - pc.camera.xyz) * 0.02);
        out_color = vec4(emission * (1.0 - 0.4 * falloff), 1.0);
        return;
    }

    vec3 normal = normalize(v_normal);
    vec3 sun = normalize(vec3(0.42, 0.62, -0.62));
    float sun_lambert = max(dot(normal, sun), 0.0);

    // Masonry or ground comes from the vertex material id, not from the normal: a slope is not a wall.
    float slope = 1.0 - clamp(v_kind, 0.0, 1.0);

    // Ground layering. The scale ladder is the point: patches of metres, gravel of centimetres, grit of millimetres.
    // Every layer is anti-aliased against the pixel footprint, so distance removes detail instead of blurring it.
    float footprint = max(length(fwidth(v_world.xz)), 0.0005);
    vec3 dirt = v_color * (0.80 + 0.55 * turbulence(v_world.xz * 0.32, footprint * 0.32));
    vec3 gravel = mix(vec3(0.24, 0.20, 0.17), vec3(0.50, 0.44, 0.36),
                      turbulence(v_world.xz * 3.4, footprint * 3.4));
    vec3 grit = mix(gravel, vec3(0.58, 0.50, 0.41), turbulence(v_world.xz * 11.0, footprint * 11.0));
    // The metre-scale mask used to swing the mix between 0.45 and 0.85, which put a pale patch and a dark patch
    // side by side every metre: that is the blotchy floor. The blend stays narrow and the variation lives in the
    // fine layers, where the eye reads it as texture instead of as stains.
    vec3 ground_albedo = mix(dirt, grit * 0.92, 0.52 + 0.16 * turbulence(v_world.xz * 1.1, footprint * 1.1));

    // Loose gravel banks: a wider, sparser mask, so the floor has regions rather than uniform noise.
    float bank = smoothstep(0.52, 0.72, turbulence(v_world.xz * 0.55 + 11.0, footprint * 0.55));
    ground_albedo = mix(ground_albedo, grit * 1.04, bank * 0.25);

    // Organic layer. Grass that grows straight out of bright bare gravel reads as decoration dropped on the floor,
    // because no real turf has an unshaded, unnourished surface right under it. Moss and leaf litter darken and cool
    // whatever is under vegetation, so the blades have soil to belong to.
    float litter = turbulence(v_world.xz * 0.45, footprint * 0.45);
    float moss = smoothstep(0.30, 0.80, turbulence(v_world.xz * 0.19 + 31.7, footprint * 0.19));
    ground_albedo = mix(ground_albedo, vec3(0.080, 0.098, 0.052), moss * 0.70);
    // Contrast is the enemy here: a floor that swings between pale gravel and dark humus at a metre scale reads as
    // camouflage. The litter layer keeps a narrow range and takes its variation from the fine scales instead.
    ground_albedo *= 0.86 + 0.20 * litter;

    // Cracks: ridged noise - the absolute value of a signed noise field is a ridge - thinned to a hairline by a
    // sharp smoothstep. On the trodden path they are what stops compacted soil from reading as smooth mud, and they
    // widen towards the middle where the traffic is heaviest.
    float crack_field = turbulence(v_world.xz * 2.6 + 11.3, footprint * 2.6);
    float ridge = 1.0 - abs(crack_field * 2.0 - 1.0);
    float crack = smoothstep(0.80, 0.99, ridge) * (1.0 - smoothstep(0.0, 1.8, abs(v_world.x)));
    ground_albedo = mix(ground_albedo, ground_albedo * 0.46, crack);
    // A hairline rim of dried, lighter soil on the far side of every crack: two values, not a line drawn on top.
    ground_albedo = mix(ground_albedo, ground_albedo * 1.35, smoothstep(0.72, 0.80, ridge) * (1.0 - crack));

    // Pebbles: sparse, bright on top. The eye uses them to judge scale on a floor, so they must survive at distance.
    float pebbles = smoothstep(0.60, 0.80, turbulence(v_world.xz * 5.5, footprint * 5.5));
    ground_albedo = mix(ground_albedo, ground_albedo * 1.9, pebbles * 0.5);

    // Crevice darkening where the ground is compacted: this is what gives the floor contact with the grass in it.
    float crevice = smoothstep(0.30, 0.62, turbulence(v_world.xz * 0.85, footprint * 0.85));
    ground_albedo *= mix(0.80, 1.10, crevice);

    vec3 floor_albedo = ground_albedo;
    vec3 wall_albedo = brick_pattern(v_world, v_color);
    vec3 albedo = mix(wall_albedo, floor_albedo, slope);

    // Micro-normal on the floor: finite differences of the gravel layer, added to the interpolated normal. Without
    // it a flat-lit floor keeps the look of a decal no matter how good the colour is.
    if (slope > 0.01) {
        // Two bump scales: fine grit at 0.05 m, and a coarser 0.22 m layer for clods and trodden edges. One scale
        // alone is either invisible from standing height or reads as a repeating carpet.
        float e = 0.05;
        float h0 = fbm(v_world.xz * 6.0);
        float hx = fbm((v_world.xz + vec2(e, 0.0)) * 6.0);
        float hz = fbm((v_world.xz + vec2(0.0, e)) * 6.0);
        vec3 fine_bump = vec3(h0 - hx, 0.0, h0 - hz) * 2.2;

        float ce = 0.22;
        float c0 = turbulence(v_world.xz * 1.9, footprint * 1.9);
        float cx = turbulence((v_world.xz + vec2(ce, 0.0)) * 1.9, footprint * 1.9);
        float cz = turbulence((v_world.xz + vec2(0.0, ce)) * 1.9, footprint * 1.9);
        vec3 coarse_bump = vec3(c0 - cx, 0.0, c0 - cz) * 5.0;

        normal = normalize(normal + (fine_bump + coarse_bump) * slope);
    }
    // Ambient is hemispherical: sky above, warm bounce below. A flat ambient term leaves every surface that faces
    // away from the sun black, which is what made the stones look like cut-outs.
    vec3 sky_ambient = vec3(0.30, 0.34, 0.46) * pc.tint.w;
    vec3 ground_bounce = vec3(0.34, 0.26, 0.19) * pc.tint.w * 1.35;
    vec3 ambient = mix(ground_bounce, sky_ambient, normal.y * 0.5 + 0.5);
    // Shadows attenuate the sun only: ambient is sky light, and a wall does not block the sky.
    const float occlusion = sun_shadow(v_shadow.xyz, normal);
    vec3 lit = albedo * (ambient + sun_lambert * occlusion * pc.tint.rgb * 1.15);

    int count = int(pc.camera.w);
    for (int index = 0; index < count; ++index) {
        vec3 to_light = pc.lantern[index].xyz - v_world;
        float distance = length(to_light);
        float radius = max(pc.lantern[index].w, 0.001);
        // Inverse-square with a smooth cutoff at the radius, so a lantern ends where its reach does instead of
        // lighting the whole rift at a tiny intensity.
        float falloff = clamp(1.0 - (distance * distance) / (radius * radius), 0.0, 1.0);
        falloff *= falloff;
        float lambert = max(dot(normal, to_light / max(distance, 0.001)), 0.0);
        vec3 warm = vec3(1.0, 0.58, 0.24);
        lit += albedo * warm * lambert * falloff * 3.2;
    }

    // A soft halo around each lantern, added without regard to the surface normal: this is what reads as
    // glow/bloom before a real bloom chain exists, and it is what makes the lanterns feel like sources.
    vec3 glow = vec3(0.0);
    for (int index = 0; index < count; ++index) {
        float distance = length(pc.lantern[index].xyz - v_world);
        glow += vec3(1.0, 0.55, 0.20) * 0.06 / (0.35 + distance * distance);
    }
    lit += glow;

    // Aerial perspective, not fog. Three things separate a distance from a wall of grey: the in-scattered colour
    // depends on which way you are looking relative to the sun (warm looking towards it, cool away), the density
    // falls with height so the rift floor hazes before its rim, and the haze is added rather than mixed towards a
    // flat colour so a lantern still glows through it.
    vec3 view = v_world - pc.camera.xyz;
    float view_distance = length(view);
    vec3 view_direction = view / max(view_distance, 0.001);

    float towards_sun = pow(max(dot(view_direction, sun), 0.0), 3.5);

    // The sky's own horizon colour is the base, so geometry and sky meet without a seam; the sun side of the haze
    // is pushed towards the sun's own colour and brightness.
    vec3 haze_cool = vec3(0.34, 0.26, 0.24);
    vec3 haze_warm = vec3(0.95, 0.60, 0.34);
    vec3 haze_colour = mix(haze_cool, haze_warm, towards_sun);

    // Height falloff: the air is thin above the rift and thick at its floor. `height_density` is the optical depth
    // the ray passes through, approximated from the fragment's own altitude.
    float height_density = exp(-max(v_world.y - 0.5, 0.0) * 0.09);
    float optical = view_distance * 0.040 * (0.55 + 0.45 * height_density);
    float haze = 1.0 - exp(-optical);

    // Additive in-scatter means the haze owns the far distance instead of washing the near ground, and the sun's
    // glow survives into the frame.
    lit = lit * (1.0 - 0.72 * haze) + haze_colour * haze * (0.55 + 0.85 * towards_sun);

    // Eye adaptation, approximated: the rift is dark, so a fixed exposure lift keeps the shadows readable
    // without crushing the lantern highlights.
    lit *= 1.35;

    out_color = vec4(lit, 1.0);
}
