#version 450

// Planar reflection receiver.
//
// The capture is screen-aligned with the main view: the mirrored view is post-multiplied by the
// mirror matrix and the x/y/w projection rows are untouched, so an on-plane receiver samples the
// reflected radiance at its own main-screen UV. Off-plane receivers optionally offset the lookup
// along the mirrored reflection vector (the reference's virtual-sphere approximation) before the
// main projection. The result is faded by plane distance, in-plane extents, normal angle and
// roughness, then blended over the lit HDR scene. Alpha from the prefilter is the coverage mask.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform PlanarCompositeParams {
    vec4 plane;                       // xyz = unit normal, w = plane distance
    vec4 camera_position;             // xyz = main camera origin
    mat4 main_view_projection;        // main camera; the capture shares its x/y/w rows
    mat4 inverse_view_projection;     // main camera
    vec4 fade0;                       // x = distance scale, y = distance offset, z = normal distortion
    vec4 axis_x;                      // xyz = in-plane axis, w = extent
    vec4 axis_y;                      // xyz = in-plane axis, w = extent
    vec4 fade1;                       // x = angle scale, y = angle offset, z/w = roughness ramp
    vec4 origin_strength;             // xyz = fade origin, w = composite strength
    vec4 screen;                      // x = width, y = height, z = 1/width, w = 1/height
    vec4 flags;                       // x = has normals, y = has material, z = encoded normals
} p;

layout(set = 0, binding = 1) uniform sampler2D reflection_tex;
layout(set = 0, binding = 2) uniform sampler2D scene_depth;
layout(set = 0, binding = 3) uniform sampler2D scene_normals;
layout(set = 0, binding = 4) uniform sampler2D scene_material;
layout(set = 0, binding = 5) uniform sampler2D scene_color;

vec3 safe_normal(vec3 value, vec3 fallback) {
    const float squared = dot(value, value);
    return squared > 1.0e-12 ? value * inversesqrt(squared) : fallback;
}

vec3 world_from_depth(vec2 uv, float depth) {
    const vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const vec4 world = p.inverse_view_projection * vec4(ndc, depth, 1.0);
    return world.xyz / max(abs(world.w), 1.0e-6);
}

void main() {
    const vec4 scene = texture(scene_color, v_uv);
    const float depth = texture(scene_depth, v_uv).r;
    if (depth >= 0.999999) {
        out_color = scene;
        return;
    }

    const vec3 world = world_from_depth(v_uv, depth);

    vec3 normal;
    if (p.flags.x > 0.5) {
        normal = texture(scene_normals, v_uv).rgb;
        if (p.flags.z > 0.5) {
            normal = normal * 2.0 - 1.0;
        }
        normal = safe_normal(normal, vec3(0.0, 1.0, 0.0));
    } else {
        normal = safe_normal(cross(dFdx(world), dFdy(world)), vec3(0.0, 1.0, 0.0));
    }
    const vec3 camera_to_world = world - p.camera_position.xyz;
    if (dot(normal, camera_to_world) > 0.0) {
        normal = -normal;
    }

    const float roughness = p.flags.y > 0.5
        ? texture(scene_material, v_uv).r
        : p.flags.w;

    const float plane_distance = dot(p.plane.xyz, world) - p.plane.w;
    const float distance_fade =
        1.0 - clamp(abs(plane_distance) * p.fade0.x + p.fade0.y, 0.0, 1.0);

    const vec3 from_origin = world - p.origin_strength.xyz;
    const float axis_distance_x = abs(dot(from_origin, normalize(p.axis_x.xyz)));
    const float axis_distance_y = abs(dot(from_origin, normalize(p.axis_y.xyz)));
    const float extent_fade_x = clamp((p.axis_x.w - axis_distance_x) * p.fade0.x, 0.0, 1.0);
    const float extent_fade_y = clamp((p.axis_y.w - axis_distance_y) * p.fade0.x, 0.0, 1.0);
    const float extent_fade = extent_fade_x * extent_fade_y;

    const float angle_fade =
        clamp(dot(p.plane.xyz, normal) * p.fade1.x + p.fade1.y, 0.0, 1.0);
    const float roughness_fade =
        1.0 - clamp((roughness - p.fade1.z) * p.fade1.w, 0.0, 1.0);
    const float fade = distance_fade * extent_fade * angle_fade * roughness_fade;

    // Mirror the camera vector and the surface normal into capture space, reflect off the
    // mirrored normal, then offset the receiver. Zero strength reduces to the main-screen UV,
    // which is exact for a receiver on the reflection plane.
    vec3 lookup_world = world;
    if (p.fade0.z > 0.0) {
        const vec3 camera_vector = normalize(world - p.camera_position.xyz);
        const vec3 mirrored_camera_vector = reflect(camera_vector, -p.plane.xyz);
        const vec3 mirrored_normal = reflect(normal, p.plane.xyz);
        const vec3 mirrored_reflection = reflect(mirrored_camera_vector, mirrored_normal);
        lookup_world = world + mirrored_reflection * p.fade0.z;
    }

    const vec4 clip = p.main_view_projection * vec4(lookup_world, 1.0);
    const float inverse_w = 1.0 / max(clip.w, 1.0e-6);
    const vec2 reflection_uv =
        vec2(clip.x * inverse_w * 0.5 + 0.5, 0.5 - clip.y * inverse_w * 0.5);
    const bool inside = clip.w > 0.0 && reflection_uv.x >= 0.0 &&
                        reflection_uv.x <= 1.0 && reflection_uv.y >= 0.0 &&
                        reflection_uv.y <= 1.0;
    const vec4 reflection =
        inside ? texture(reflection_tex, reflection_uv) : vec4(0.0);

    const float coverage = clamp(reflection.a, 0.0, 1.0);
    const float weight =
        inside ? coverage * fade * p.origin_strength.w : 0.0;
    out_color = vec4(mix(scene.rgb, reflection.rgb, clamp(weight, 0.0, 1.0)), scene.a);
}
