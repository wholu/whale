#version 450
#extension GL_GOOGLE_include_directive : require

// Deferred decal projection (R4). Reconstructs the world position of the GBuffer surface under
// each decal-volume pixel, rejects points outside the box/sphere volume, samples the atlas and
// writes albedo/normal/roughness/metallic into the DBuffer. DeferredLightingPass blends these
// attributes over the GBuffer before shading, which is why no lighting code lives here.
//
// The volume rasterisation only bounds the pixels that can be affected: the perspective
// projection of a convex volume contains every visible surface point inside it, and the
// per-fragment inside test rejects the rest.

#include "octahedral.glsl"

layout(location = 0) flat in uint v_decal_index;
layout(location = 1) in vec4 v_clip;

layout(location = 0) out vec4 out_albedo;   // rgb albedo (linear), a coverage
layout(location = 1) out vec4 out_normal;   // rg octahedral world normal, b roughness, a coverage
layout(location = 2) out vec4 out_material; // r metallic, a coverage

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure; // xyz = position, w = exposure
} camera;

layout(set = 0, binding = 2, std140) uniform ViewParams {
    mat4 inv_view_projection;
    vec4 debug_flags;
    vec4 sky_params;
    vec4 sun_color;
} view;

struct DecalGpu {
    mat4 world_to_decal;
    mat4 decal_to_world;
    vec4 atlas_rect;
    vec4 tint;
    vec4 params;  // x roughness, y metallic, z normal strength, w volume
    vec4 params2; // x sort order, y fade
};

layout(set = 1, binding = 0, std140) uniform DecalBlock {
    vec4 info;
    vec4 viewport;
    DecalGpu decals[64];
} decal;

layout(set = 1, binding = 1) uniform sampler2D decal_albedo_atlas;
layout(set = 1, binding = 2) uniform sampler2D decal_normal_atlas;
layout(set = 1, binding = 3) uniform sampler2D scene_depth;

// Tangent frame from screen-space derivatives of the world position and decal UV (the decal
// has no authored tangent space of its own; local XY is the atlas plane).
mat3 decal_tangent_frame(vec3 n, vec3 position, vec2 uv) {
    vec3 dp1 = dFdx(position);
    vec3 dp2 = dFdy(position);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, n);
    vec3 dp1perp = cross(n, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
    float inverse_max = inversesqrt(max(dot(tangent, tangent), dot(bitangent, bitangent)));
    return mat3(tangent * inverse_max, bitangent * inverse_max, n);
}

void main() {
    const DecalGpu record = decal.decals[v_decal_index];

    // v_clip is perspective-correct interpolated clip space, so its own xy/w is the fragment
    // NDC regardless of the negative viewport used by the scene passes. Deriving the texel from
    // NDC (instead of gl_FragCoord) keeps the depth lookup independent of the API's framebuffer
    // Y origin: the scene passes flip Y with a negative viewport, so NDC +Y is texture row 0.
    vec2 ndc = v_clip.xy / v_clip.w;
    vec2 size = vec2(textureSize(scene_depth, 0));
    vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    ivec2 pixel = ivec2(clamp(uv * size, vec2(0.0), size - vec2(1.0)));
    if (pixel.x < 0 || pixel.y < 0 || pixel.x >= int(size.x) || pixel.y >= int(size.y)) {
        discard;
    }
    float depth = texelFetch(scene_depth, pixel, 0).r;
    if (depth >= 0.999999) {
        // Background: nothing to project onto.
        discard;
    }

    vec4 world_h = view.inv_view_projection * vec4(ndc, depth, 1.0);
    vec3 world = world_h.xyz / world_h.w;

    vec3 local = (record.world_to_decal * vec4(world, 1.0)).xyz;
    if (any(lessThan(local, vec3(-0.5))) || any(greaterThan(local, vec3(0.5)))) {
        discard;
    }
    if (record.params.w > 0.5 && dot(local, local) > 0.25) {
        discard;
    }

    vec2 decal_uv = local.xy + 0.5;
    vec2 atlas_uv = decal_uv * record.atlas_rect.zw + record.atlas_rect.xy;
    vec4 albedo = texture(decal_albedo_atlas, atlas_uv);
    float coverage = albedo.a * record.tint.a * record.params2.y;
    if (coverage <= 0.002) {
        discard;
    }

    vec3 geometric_normal = normalize(cross(dFdy(world), dFdx(world)));
    if (dot(geometric_normal, camera.camera_position_exposure.xyz - world) < 0.0) {
        geometric_normal = -geometric_normal;
    }

    vec3 tangent_normal = texture(decal_normal_atlas, atlas_uv).xyz * 2.0 - 1.0;
    tangent_normal.xy *= record.params.z;
    tangent_normal.z = sqrt(max(1.0 - dot(tangent_normal.xy, tangent_normal.xy), 0.0));
    vec3 normal = normalize(decal_tangent_frame(geometric_normal, world, decal_uv) * tangent_normal);

    out_albedo = vec4(albedo.rgb * record.tint.rgb, coverage);
    out_normal = vec4(octahedral_encode(normal), record.params.x, coverage);
    out_material = vec4(record.params.y, 0.0, 0.0, coverage);
}
