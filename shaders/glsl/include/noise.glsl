#ifndef WHALE_NOISE_GLSL
#define WHALE_NOISE_GLSL

// Shared ALU noise library for surface textures. See docs/noise-library.md for the
// behaviour spec and provenance. No texture fetches, no state: every function is a
// pure function of its arguments and is legal inside divergent material evaluation.
//
// Ranges:
//   noise_hash01          [0, 1)
//   noise_value2/3        [0, 1)
//   noise_gradient2/3     [-1, 1]  (exactly 0 at integer lattice points)
//   noise_simplex3        [-1, 1]
//   noise_fbm             [-1, 1]  (normalised by the total amplitude)
//   noise_ridged          [0, 1]
//   noise_billow          [0, 1]
//   noise_wind_gust       [0, 1]
//
// The CPU mirror is tests/unit/renderer/test_noise_library.cpp; keep both
// statement-for-statement.

// ---------------------------------------------------------------------------
// Integer hash
// ---------------------------------------------------------------------------

// LCG step + two Feistel MAD rounds, top 16 bits out per lane. Signed coordinates
// are reinterpreted as unsigned first so negative lattice positions behave.
uvec3 noise_hash3(uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v >> 16u;
}

float noise_hash01(uvec3 v) {
    return float(noise_hash3(v).x) * (1.0 / 65536.0);
}

// ---------------------------------------------------------------------------
// Quintic ramp
// ---------------------------------------------------------------------------

float noise_ramp(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

float noise_ramp_derivative(float t) {
    return t * t * (t * (t * 30.0 - 60.0) + 30.0);
}

// ---------------------------------------------------------------------------
// Corner seeds
// ---------------------------------------------------------------------------

// Non-tiling corner seeds: dot(iv, primes), with offsets folded in algebraically.
// `iv` must be an integer-valued vector (floor of the evaluation point).
float noise_seed3(vec3 iv) {
    return dot(iv, vec3(19.0, 47.0, 101.0));
}

// Tiling corner seeds: wrap the lattice coordinate to [0, repeat) before the prime
// dot, so the pattern repeats seamlessly with period `repeat_size` per axis. A
// repeat_size component <= 0 means "no wrap on this axis".
vec3 noise_tile_wrap(vec3 iv, vec3 repeat_size) {
    return mix(iv, mod(iv, repeat_size), greaterThan(repeat_size, vec3(0.0)));
}

float noise_seed3_tiled(vec3 iv, vec3 repeat_size) {
    return dot(noise_tile_wrap(iv, repeat_size), vec3(19.0, 47.0, 101.0));
}

// ---------------------------------------------------------------------------
// Gradient noise
// ---------------------------------------------------------------------------

// Corner gradient direction from masked hash bits, mapped to [-1, 1] per axis, and
// the corner's contribution dot(direction, offset). One primitive serves 1D/2D/3D:
// pass vec3(v, 0, 0) / vec3(v, 0) and the masked z lane contributes nothing because
// the offset's z is 0.
float noise_gradient_corner(float seed, vec3 offset) {
    const uvec3 rand = noise_hash3(uvec3(uint(int(seed)), 0u, 0u));
    const vec3 direction = vec3(rand & uvec3(0x8000u, 0x4000u, 0x2000u)) *
                               vec3(1.0 / 0x4000, 1.0 / 0x2000, 1.0 / 0x1000) -
                           1.0;
    return dot(direction, offset);
}

float noise_gradient3(vec3 v, float seed) {
    const vec3 iv = floor(v);
    const vec3 fv = v - iv;
    const float seed000 = dot(iv, vec3(19.0, 47.0, 101.0)) + seed;

    const float n000 = noise_gradient_corner(seed000, fv);
    const float n100 = noise_gradient_corner(seed000 + 19.0, fv - vec3(1.0, 0.0, 0.0));
    const float n010 = noise_gradient_corner(seed000 + 47.0, fv - vec3(0.0, 1.0, 0.0));
    const float n110 = noise_gradient_corner(seed000 + 66.0, fv - vec3(1.0, 1.0, 0.0));
    const float n001 = noise_gradient_corner(seed000 + 101.0, fv - vec3(0.0, 0.0, 1.0));
    const float n101 = noise_gradient_corner(seed000 + 120.0, fv - vec3(1.0, 0.0, 1.0));
    const float n011 = noise_gradient_corner(seed000 + 148.0, fv - vec3(0.0, 1.0, 1.0));
    const float n111 = noise_gradient_corner(seed000 + 167.0, fv - vec3(1.0, 1.0, 1.0));

    const vec3 w = vec3(noise_ramp(fv.x), noise_ramp(fv.y), noise_ramp(fv.z));
    const float i = mix(mix(n000, n100, w.x), mix(n010, n110, w.x), w.y);
    const float j = mix(mix(n001, n101, w.x), mix(n011, n111, w.x), w.y);
    return mix(i, j, w.z);
}

float noise_gradient3_tiled(vec3 v, float seed, vec3 repeat_size) {
    const vec3 iv = floor(v);
    const vec3 fv = v - iv;
    const vec3 primes = vec3(19.0, 47.0, 101.0);
    const float seed000 = dot(noise_tile_wrap(iv, repeat_size), primes) + seed;

    // Corner offsets wrap too: the lattice point one period past an edge is the
    // point at the start, so each corner seed sees the wrapped coordinate while the
    // fractional offset stays unwrapped.
    const float n000 = noise_gradient_corner(seed000, fv);
    const float n100 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(1.0, 0.0, 0.0), repeat_size), primes) + seed, fv - vec3(1.0, 0.0, 0.0));
    const float n010 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(0.0, 1.0, 0.0), repeat_size), primes) + seed, fv - vec3(0.0, 1.0, 0.0));
    const float n110 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(1.0, 1.0, 0.0), repeat_size), primes) + seed, fv - vec3(1.0, 1.0, 0.0));
    const float n001 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(0.0, 0.0, 1.0), repeat_size), primes) + seed, fv - vec3(0.0, 0.0, 1.0));
    const float n101 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(1.0, 0.0, 1.0), repeat_size), primes) + seed, fv - vec3(1.0, 0.0, 1.0));
    const float n011 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(0.0, 1.0, 1.0), repeat_size), primes) + seed, fv - vec3(0.0, 1.0, 1.0));
    const float n111 = noise_gradient_corner(
        dot(noise_tile_wrap(iv + vec3(1.0, 1.0, 1.0), repeat_size), primes) + seed, fv - vec3(1.0, 1.0, 1.0));

    const vec3 w = vec3(noise_ramp(fv.x), noise_ramp(fv.y), noise_ramp(fv.z));
    const float i = mix(mix(n000, n100, w.x), mix(n010, n110, w.x), w.y);
    const float j = mix(mix(n001, n101, w.x), mix(n011, n111, w.x), w.y);
    return mix(i, j, w.z);
}

float noise_gradient2(vec2 v, float seed) {
    return noise_gradient3(vec3(v, 0.0), seed);
}

float noise_gradient2_tiled(vec2 v, float seed, vec2 repeat_size) {
    return noise_gradient3_tiled(vec3(v, 0.0), seed, vec3(repeat_size, 0.0));
}

// ---------------------------------------------------------------------------
// Value noise
// ---------------------------------------------------------------------------

float noise_value3(vec3 v, float seed) {
    const vec3 iv = floor(v);
    const vec3 fv = v - iv;
    const float seed000 = dot(iv, vec3(19.0, 47.0, 101.0)) + seed;

    const float c000 = noise_hash01(uvec3(uint(int(seed000)), 0u, 0u));
    const float c100 = noise_hash01(uvec3(uint(int(seed000 + 19.0)), 0u, 0u));
    const float c010 = noise_hash01(uvec3(uint(int(seed000 + 47.0)), 0u, 0u));
    const float c110 = noise_hash01(uvec3(uint(int(seed000 + 66.0)), 0u, 0u));
    const float c001 = noise_hash01(uvec3(uint(int(seed000 + 101.0)), 0u, 0u));
    const float c101 = noise_hash01(uvec3(uint(int(seed000 + 120.0)), 0u, 0u));
    const float c011 = noise_hash01(uvec3(uint(int(seed000 + 148.0)), 0u, 0u));
    const float c111 = noise_hash01(uvec3(uint(int(seed000 + 167.0)), 0u, 0u));

    const vec3 w = vec3(noise_ramp(fv.x), noise_ramp(fv.y), noise_ramp(fv.z));
    const float i = mix(mix(c000, c100, w.x), mix(c010, c110, w.x), w.y);
    const float j = mix(mix(c001, c101, w.x), mix(c011, c111, w.x), w.y);
    return mix(i, j, w.z);
}

float noise_value2(vec2 v, float seed) {
    return noise_value3(vec3(v, 0.0), seed);
}

// ---------------------------------------------------------------------------
// Simplex noise
// ---------------------------------------------------------------------------

// McEwan-style tetrahedral simplex: skew with 1/3, unskew with 1/6, corner order by
// step tests, radius-based weights under the quartic with the 1024/375 normaliser.
float noise_simplex3(vec3 v, float seed) {
    const vec3 tet = floor(v + (v.x + v.y + v.z) / 3.0);
    const vec3 base = tet - (tet.x + tet.y + tet.z) / 6.0;
    const vec3 f = v - base;

    const vec3 g = step(f.yzx, f.xyz);
    const vec3 h = 1.0 - g.zxy;
    const vec3 a1 = min(g, h) - 1.0 / 6.0;
    const vec3 a2 = max(g, h) - 1.0 / 3.0;

    const vec3 corners[4] = vec3[4](base, base + a1, base + a2, base + 0.5);

    const float scale = 1024.0 / 375.0;
    float sum = 0.0;
    for (int index = 0; index < 4; ++index) {
        const vec3 offset = v - corners[index];
        const float d = dot(offset, offset);
        const float s = clamp(2.0 * d, 0.0, 1.0);
        const float weight = (scale + s * (-3.0 * scale + s * (3.0 * scale - s * scale)));
        // Corners sit on a 1/6 lattice (skew is along x=y=z), so 6 * corner is an
        // integer in exact math; the +0.5-before-floor pins the floating-point
        // rounding of either side. Without it, a fractional corner seed would
        // truncate and the field would step between cells.
        const float seed_i = dot(floor(corners[index] * 6.0 + 0.5), vec3(19.0, 47.0, 101.0)) + seed;
        sum += weight * noise_gradient_corner(seed_i, offset);
    }
    return sum;
}

// ---------------------------------------------------------------------------
// Composers
// ---------------------------------------------------------------------------

// Sum of gradient octaves, amplitude gain^i, frequency lacunarity^i, normalised by
// the total amplitude so the result stays in the gradient-noise range for any
// octave count.
float noise_fbm(vec3 p, float seed, int octaves, float gain, float lacunarity) {
    float sum = 0.0;
    float amplitude = 1.0;
    float total = 0.0;
    for (int octave = 0; octave < octaves; ++octave) {
        sum += noise_gradient3(p, seed + float(octave)) * amplitude;
        total += amplitude;
        p *= lacunarity;
        amplitude *= gain;
    }
    return sum / max(total, 1.0e-6);
}

float noise_fbm2(vec2 p, float seed, int octaves, float gain, float lacunarity) {
    return noise_fbm(vec3(p, 0.0), seed, octaves, gain, lacunarity);
}

// Ridged multifractal: each octave is (1 - |n|)^2 accumulated, range [0, 1]. Sharp
// ridge lines for rock crests and snow scarring.
float noise_ridged(vec3 p, float seed, int octaves, float gain, float lacunarity) {
    float sum = 0.0;
    float amplitude = 1.0;
    float total = 0.0;
    for (int octave = 0; octave < octaves; ++octave) {
        const float n = 1.0 - abs(noise_gradient3(p, seed + float(octave)));
        sum += n * n * amplitude;
        total += amplitude;
        p *= lacunarity;
        amplitude *= gain;
    }
    return sum / max(total, 1.0e-6);
}

// Billow: each octave is |n| accumulated, range [0, 1]. Rounded lumps for moss and
// scaling crust.
float noise_billow(vec3 p, float seed, int octaves, float gain, float lacunarity) {
    float sum = 0.0;
    float amplitude = 1.0;
    float total = 0.0;
    for (int octave = 0; octave < octaves; ++octave) {
        sum += abs(noise_gradient3(p, seed + float(octave))) * amplitude;
        total += amplitude;
        p *= lacunarity;
        amplitude *= gain;
    }
    return sum / max(total, 1.0e-6);
}

// Domain warp: three offset fbm fields offset the evaluation point before the
// caller's own noise, turning straight features into flow lines. The result is the
// warped point, not a noise value.
vec3 noise_warp(vec3 p, float seed, float amount, int octaves) {
    const float warp_seed = seed + 977.0;
    const vec3 offsets = vec3(0.0, 123.456, 456.123);
    return p + amount * vec3(noise_fbm(p + offsets.xyy, warp_seed, octaves, 0.5, 2.0),
                             noise_fbm(p + offsets.yzx, warp_seed, octaves, 0.5, 2.0),
                             noise_fbm(p + offsets.zzx, warp_seed, octaves, 0.5, 2.0));
}

// Wind gust over a terrain patch: a 2D fbm field scrolled along the wind direction
// and folded once, [0, 1]. `wind_dir` need not be normalised; the scroll speed is
// `dot(wind_dir, wind_dir)` scaled by the caller's `speed` in the caller's units.
float noise_wind_gust(vec2 world_xz, float time, vec2 wind_dir, float speed, float scale,
                      float seed) {
    const vec2 scrolled = world_xz * scale - wind_dir * (time * speed);
    const float field = noise_fbm2(scrolled, seed, 3, 0.5, 2.0);
    return clamp(0.5 + 0.5 * field, 0.0, 1.0);
}

#endif
