#version 450

// Deferred decal volume rasterisation. The unit cube is expanded from gl_VertexIndex, so the pass
// needs no vertex or index buffer and submits every visible decal with one instanced draw.

layout(location = 0) flat out uint v_decal_index;
layout(location = 1) out vec4 v_clip;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure; // xyz = position, w = exposure
} camera;

struct DecalGpu {
    mat4 world_to_decal;
    mat4 decal_to_world;
    vec4 atlas_rect; // xy = uv offset, zw = uv scale
    vec4 tint;       // rgb tint, a opacity
    vec4 params;     // x roughness, y metallic, z normal strength, w volume (0 box, 1 sphere)
    vec4 params2;    // x sort order, y fade
};

layout(set = 1, binding = 0, std140) uniform DecalBlock {
    vec4 info;     // x = visible count
    vec4 viewport; // xy = 1 / size, zw = size
    DecalGpu decals[64];
} decal;

const vec3 kCorners[8] = vec3[8](
    vec3(-0.5, -0.5, -0.5), vec3(0.5, -0.5, -0.5),
    vec3(-0.5, 0.5, -0.5), vec3(0.5, 0.5, -0.5),
    vec3(-0.5, -0.5, 0.5), vec3(0.5, -0.5, 0.5),
    vec3(-0.5, 0.5, 0.5), vec3(0.5, 0.5, 0.5));

const int kIndices[36] = int[36](
    4, 5, 6, 6, 5, 7,
    1, 0, 3, 3, 0, 2,
    0, 4, 2, 2, 4, 6,
    5, 1, 7, 7, 1, 3,
    0, 1, 4, 4, 1, 5,
    2, 6, 3, 3, 6, 7);

void main() {
    const uint index = gl_InstanceIndex;
    v_decal_index = index;
    if (index >= uint(decal.info.x + 0.5) || gl_VertexIndex >= 36) {
        // Degenerate triangle outside the guard band; unused instances cost no pixels.
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    const DecalGpu record = decal.decals[index];
    const vec3 local = kCorners[kIndices[gl_VertexIndex]];
    const vec4 world = record.decal_to_world * vec4(local, 1.0);
    gl_Position = camera.view_projection * world;
    v_clip = gl_Position;
}
