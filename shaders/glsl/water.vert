#version 450
#extension GL_GOOGLE_include_directive : require

// Landscape sample water surface. The mesh is a static CPU-built grid over the terrain
// footprint with a per-vertex water-column depth baked at setup (the water level is
// static; the waves are not). Every frame resolves displacement, slopes and foam inputs
// from (position, time, wave buffer) alone — no per-frame host data, matching
// docs/water-waves.md. WATER_SET is 1: set 0 is the shared camera/lighting pair, set 1
// binding 0 is the packed wave buffer (two vec4 words per wave).
#define WATER_SET 1
#include "noise.glsl"
#include "water.glsl"

layout(location = 0) in vec3 in_position; // xyz, y = plane level
layout(location = 1) in float in_depth;   // baked water-column depth (metres)

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out float v_depth;
layout(location = 3) out float v_foam;
layout(location = 4) out float v_fade;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

layout(push_constant) uniform WaterPush {
    float time;
    uint vertex_waves;  // grid-safe waves the vertex stage displaces with
    uint detail_waves;  // sub-grid waves reserved for the fragment-stage normal
    float fade_end;     // camera distance where it is fully gone
} push;

// The water body's wave fade-out mask (docs/water-waves.md defaults): a constant for
// the whole surface, so only the baked column depth drives the shore attenuation.
const float kWavesMaskDepth = 2.0;
const float kWavesFadeStart = 900.0;

void main() {
    const vec2 world_xz = in_position.xz;

    const WaterWaveSample field =
        water_gerstner_waves(0, int(push.vertex_waves), -1, world_xz, push.time, in_depth,
                             kWavesMaskDepth, 9.81);
    const vec3 world = in_position + field.wpo;
    v_world_position = world;
    v_normal = water_reconstruct_normal(field);
    v_depth = in_depth;
    // Crest foam. The crest proxy sums per-wave S * max(cos, 0), so the threshold
    // scales with the wave table: this table's steepness values sum to ~3.0, giving
    // a typical field around 1.0, so foam appears only when crests align above ~1.6
    // (the library default 0.55 would flood the whole surface at this count).
    v_foam = water_foam_mask(field, world_xz, push.time, 1.6, 0.4, 91.0);

    const float distance_to_camera = length(camera.camera_position_exposure.xyz - world);
    v_fade = smoothstep(push.fade_end, kWavesFadeStart, distance_to_camera);
    gl_Position = camera.view_projection * vec4(world, 1.0);
}
