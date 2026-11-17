#version 450
#extension GL_GOOGLE_include_directive : require

#include "atmosphere.glsl"

// One-shot bake of the Bruneton transmittance LUT. The texture is RGBA16F and stores
// sqrt(transmittance) to keep precision near the horizon. The size must match
// SkyAtmospherePassDesc::transmittance_* in engine/renderer/include/whale/renderer/Sky.h.
const vec2 kLutSize = vec2(256.0, 64.0);

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main() {
    const vec2 uv = gl_FragCoord.xy / kLutSize;
    float height_km = 0.0;
    float mu = 1.0;
    atmosphere_transmittance_lut_params(uv, height_km, mu);

    const float radius = WHALE_ATMO_BOTTOM_RADIUS_KM + height_km;
    vec3 transmittance = vec3(0.0);
    if (!atmosphere_ground_blocked(radius, mu)) {
        transmittance = atmosphere_transmittance_analytic(height_km, mu, 40);
    }
    out_color = vec4(sqrt(max(transmittance, vec3(0.0))), 1.0);
}
