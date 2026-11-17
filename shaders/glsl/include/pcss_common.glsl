#ifndef WHALE_PCSS_COMMON_GLSL
#define WHALE_PCSS_COMMON_GLSL

// Shared PCSS tap and bias math for every shadow receiver. The functions are pure and work in
// shadow-texel units, so the cascaded, paged-atlas and Lux local-light paths run the same filter.

const int PCSS_MAX_SAMPLES = 32;
const float PCSS_GOLDEN_ANGLE = 2.399963229728653;

// Unit-disk tap, mirrored by pcss_tap() in engine/renderer/src/Pcss.cpp.
vec2 pcss_disk_tap(int index, int count) {
    int total = max(count, 1);
    float fraction = (float(index) + 0.5) / float(total);
    float radius = sqrt(fraction);
    float angle = float(index) * PCSS_GOLDEN_ANGLE;
    return vec2(cos(angle), sin(angle)) * radius;
}

// Receiver-plane-aware bias in normalized light-space depth. Grazing receivers get a larger
// offset, which removes acne without moving contact shadows away from their caster.
float pcss_plane_bias(float n_dot_l, float slope_bias, float depth_range) {
    if (depth_range <= 1.0e-5 || slope_bias <= 0.0) {
        return 0.0;
    }
    float cosine = clamp(n_dot_l, 0.05, 1.0);
    return slope_bias * (1.0 - cosine) / cosine / depth_range;
}

#endif
