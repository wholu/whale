#version 450

// Per-item depth stage for the instanced shadow pipeline gate
// (`tests/unit/renderer/test_shadow_pipeline_instanced.cpp`).
//
// The gate builds two pipelines from one description: the per-item one, whose model matrix
// comes from the material block, and the instanced one, whose model matrix arrives as four
// per-instance columns. Each pipeline has its own attribute set, so each needs its own
// module: a stage that consumes a location its pipeline does not declare is
// VUID-VkGraphicsPipelineCreateInfo-Input-07904, and a stage that ignores a location its
// pipeline does declare is the opposite warning. Sharing one module is what made this gate
// noisy; two modules make both variants valid.
//
// This one consumes exactly the per-item locations (0 and 2). It deliberately reads no push
// constant or descriptor, because the gate only asserts which pipeline object comes back -
// it never draws, so a resource block here would only add a range to keep in sync.

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;

void main() {
    gl_Position = vec4(in_position, 1.0) + vec4(in_uv, 0.0, 0.0);
}
