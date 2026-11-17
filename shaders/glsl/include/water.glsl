#ifndef WHALE_WATER_GLSL
#define WHALE_WATER_GLSL

// Shared Gerstner wave model for water surfaces. See docs/water-waves.md for the
// behaviour spec and provenance. Engine convention is Y-up: horizontal displacement
// and wave phase live in XZ, vertical displacement in Y, gravity 9.81 m/s^2.
//
// Wave parameters live in one GPU-resident storage buffer, two vec4 words per wave.
// Every frame resolves from (position, time, buffer, count) alone: no host readback,
// no frame state, no atomics. The buffer layout, the two-word stride and the word
// offsets are computed by water_wave_word_base()/water_wave_word() so a test can pin
// the packing without a GPU.
//
// Layers:
//   * pure math: water_dispersion(), water_wave_phase(), water_add_wave(),
//     water_depth_attenuation(), water_reconstruct_normal(), water_foam_*() —
//     no buffer access, statement-mirrored by the CPU test,
//   * buffer wrapper: water_gerstner_waves() reads the storage buffer at the word
//     offsets and folds a band of waves through the pure math.
//
// The CPU mirror is tests/unit/renderer/test_water_waves.cpp; keep both
// statement-for-statement.

// The steepness threshold scaling the vertical slope term (metre convention).
const float WATER_STEEPNESS_THRESHOLD = 50.0;

#ifndef WATER_SET
#define WATER_SET 8
#endif

layout(set = WATER_SET, binding = 0, std430) readonly buffer WaterWaveData {
    // wave w occupies words w*2 and w*2+1:
    //   words[w*2+0] = (direction.x, direction.z, wavelength, amplitude)
    //   words[w*2+1] = (steepness, band id, 0, 0)
    vec4 words[];
} water_wave_data;

// One summed Gerstner field. `slope_xz` and `slope_up` are the accumulated slope
// terms before normal reconstruction; `wpo` is the total displacement in world
// space; `crest` carries the accumulated horizontal pinch for the foam proxy.
struct WaterWaveSample {
    vec2 slope_xz;
    float slope_up;
    vec3 wpo;
    float crest;
};

WaterWaveSample water_empty_sample() {
    WaterWaveSample field;
    field.slope_xz = vec2(0.0);
    field.slope_up = 0.0;
    field.wpo = vec3(0.0);
    field.crest = 0.0;
    return field;
}

// Word offsets of wave `wave_index` inside WaterWaveData. Two words per wave; the
// packing is the contract both stages and the CPU test rely on.
int water_wave_word_base(int wave_index) {
    return wave_index * 2;
}

// Deep-water dispersion: wave number k = 2*pi/lambda and phase speed omega =
// sqrt(k*g) from the deep-water relation.
vec2 water_dispersion(float wavelength, float gravity) {
    const float k = 2.0 * 3.14159265358979 / max(wavelength, 1.0e-4);
    return vec2(k, sqrt(k * gravity));
}

// Phase of one wave at the evaluation point: k * dot(D, P_xz) - omega * t.
float water_wave_phase(vec2 direction, float k, float speed, vec2 world_xz, float time) {
    return k * dot(direction, world_xz) - speed * time;
}

// Accumulates one wave into `field`. `direction` must be unit length in XZ.
//   horizontal WPO = -q * sin(phase) * D * A      (q = S / (k*A))
//   vertical WPO   =  cos(phase) * A
//   slope_xz      += sin(phase) * k * A * D
//   slope_up      += cos(phase) * S * saturate(A * threshold / wavelength)
//   crest         += S * max(cos(phase), 0)       (original foam proxy)
void water_add_wave(inout WaterWaveSample field, vec2 direction, float wavelength,
                    float amplitude, float steepness, vec2 world_xz, float time,
                    float gravity) {
    const vec2 dispersion = water_dispersion(wavelength, gravity);
    const float phase = water_wave_phase(direction, dispersion.x, dispersion.y, world_xz, time);
    const float sin_phase = sin(phase);
    const float cos_phase = cos(phase);

    const float k_a = amplitude * dispersion.x;
    const float q = steepness / max(k_a, 1.0e-6);

    field.wpo.xz += -q * sin_phase * direction * amplitude;
    field.wpo.y += cos_phase * amplitude;
    field.slope_xz += sin_phase * k_a * direction;
    field.slope_up += cos_phase * steepness *
                       min(amplitude * WATER_STEEPNESS_THRESHOLD / max(wavelength, 1.0e-4), 1.0);
    field.crest += steepness * max(cos_phase, 0.0);
}

// Depth attenuation: waves erase as a function of water depth, not camera distance.
// `mask_depth` is the water body's fade-out mask (the reference halves it inside the
// exponential) and `wave_count` is the body's wave count, so a body with no waves
// erases everything (a flat pool) rather than producing a NaN path.
float water_depth_attenuation(float depth, float mask_depth, float wave_count) {
    const float strength = exp(-max(depth, 0.0) / max(mask_depth * 0.5, 1.0e-4));
    return clamp(1.0 - strength, 0.0, 1.0) * clamp(wave_count, 0.0, 1.0);
}

// Folds the wave list over one frequency band. Waves are ordered low -> middle ->
// high; `band` selects the matching waves (0 low, 1 middle, 2 high, or -1 for every
// wave) so a segmented water mesh can take the low-frequency set in a coarse pass
// and the full set near the camera. The body-level depth attenuation is computed
// from the full list count and applied once, so the three band sums re-add linearly
// into the unfiltered sum.
WaterWaveSample water_gerstner_waves(int first, int count, int band, vec2 world_xz, float time,
                                     float depth, float mask_depth, float gravity) {
    WaterWaveSample field = water_empty_sample();

    for (int index = 0; index < count; ++index) {
        const int base = water_wave_word_base(first + index);
        const vec4 shape = water_wave_data.words[base];      // dir.x, dir.z, wavelength, amplitude
        const vec4 drive = water_wave_data.words[base + 1];  // steepness, band, 0, 0

        if (band >= 0 && int(drive.y) != band) {
            continue;
        }

        water_add_wave(field, normalize(shape.xy), shape.z, shape.w, drive.x, world_xz, time,
                       gravity);
    }

    const float attenuation = water_depth_attenuation(depth, mask_depth, float(count));
    field.slope_xz *= attenuation;
    field.slope_up *= attenuation;
    field.wpo *= attenuation;
    field.crest *= attenuation;
    return field;
}

// Reconstructs the surface normal from the summed slopes: the up slot is
// `1 - slope_up`, horizontal slots carry the accumulated slope. A flat sea
// reconstructs to (0, 1, 0) exactly.
vec3 water_reconstruct_normal(WaterWaveSample field) {
    return normalize(vec3(field.slope_xz.x, 1.0 - field.slope_up, field.slope_xz.y));
}

// Crest foam proxy: the accumulated horizontal pinch of the summed waves. Per wave
// q * k * A equals the steepness parameter, and the pinch peaks at the crest, so
// the proxy sums S * max(cos(phase), 0); values approaching the wave count mark
// cusps. Original addition (no foam contract was adopted from the reference tree).
float water_foam_crest(WaterWaveSample field) {
    return field.crest;
}

// Foam mask: crest proxy under a smooth threshold, broken up by a noise field so
// the mask forms filaments instead of flooding the whole crest ring. Requires
// include/noise.glsl; `noise_seed` isolates the field from other noise consumers.
float water_foam_mask(WaterWaveSample field, vec2 world_xz, float time, float threshold,
                      float smoothness, float noise_seed) {
    const float crest = water_foam_crest (field);
    const float edge = smoothstep(threshold - smoothness, threshold + smoothness, crest);
    const float breakup = 0.5 + 0.5 * noise_fbm2(world_xz * 0.35 + time * 0.05, noise_seed, 3, 0.5, 2.0);
    return edge * breakup;
}

#endif
