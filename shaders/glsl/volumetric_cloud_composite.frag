#version 450

// Full-resolution composite of the half-resolution cloud trace. The depth-aware soft blend
// mirrors GetCloudLuminanceTransmittanceOverFog in
// the cloud
// contribution is weighted by how far the opaque surface is behind the cloud front, so cloud
// edges do not bleed over foreground geometry.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CloudUniforms {
    vec4 camera_position;  // xyz, time seconds
    vec4 camera_forward;   // xyz, tan_half_fov
    vec4 camera_right;     // xyz * tan_half_fov * aspect
    vec4 camera_up;        // xyz * tan_half_fov
    vec4 sun_direction;    // xyz (toward sun), illuminance
    vec4 sun_color;        // rgb, phase g
    vec4 albedo;           // rgb
    vec4 layer;            // planet radius km, bottom altitude km, layer height km, density
    vec4 shape;            // coverage, shape scale, detail scale, erosion
    vec4 phase;            // phase g2, phase blend, multi-scatter contribution, ms extinction
    vec4 multi;            // ms phase factor, ambient, bottom visibility, octave count
    vec4 tracing;          // tracing max m, shadow distance m, sample min, sample max
    vec4 sampling;         // sample count distance m, shadow steps, stop transmittance, start m
    vec4 grid;             // trace width, trace height, full width, full height
    vec4 misc;             // near plane, far plane, wind x, wind z
} cloud;

layout(set = 0, binding = 1) uniform sampler2D scene_depth;
layout(set = 0, binding = 2) uniform sampler2D scene_color;
layout(set = 0, binding = 3) uniform sampler2D cloud_color;
layout(set = 0, binding = 4) uniform sampler2D cloud_depth;

const float SOFT_BLEND_M = 50.0;

float saturate(float value) { return clamp(value, 0.0, 1.0); }

float scene_distance_m(vec2 uv) {
    const float depth = texture(scene_depth, uv).r;
    if (depth >= 0.999999) {
 // Sky pixels have no finite surface: let the cloud front decide the blend.
        return 1.0e9;
    }
    const float near_plane = max(cloud.misc.x, 1.0e-4);
    const float far_plane = max(cloud.misc.y, near_plane + 1.0e-4);
    const float view_z =
        (near_plane * far_plane) / max(far_plane - depth * (far_plane - near_plane), 1.0e-6);
 // the reference compares the cloud front against the Euclidean distance to the sampled world position
 // (VolumetricCloudCommon.ush:97-98), so convert the linear view depth to ray distance.
    const vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const vec3 ray = normalize(cloud.camera_forward.xyz + cloud.camera_right.xyz * ndc.x +
                               cloud.camera_up.xyz * ndc.y);
    return view_z / max(dot(ray, cloud.camera_forward.xyz), 1.0e-4);
}

void main() {
    const vec3 scene = max(texture(scene_color, v_uv).rgb, vec3(0.0));
    const float front_depth_m = texture(cloud_depth, v_uv).r * cloud.tracing.x;
    if (front_depth_m <= 0.0) {
        out_color = vec4(scene, 1.0);
        return;
    }

    const float surface_distance_m = scene_distance_m(v_uv);
    const float inside = surface_distance_m - front_depth_m;
    if (inside <= 0.0) {
        out_color = vec4(scene, 1.0);
        return;
    }

    const float blend = saturate(inside / SOFT_BLEND_M);
    const vec4 cloud_data = texture(cloud_color, v_uv);
    const vec3 cloud_rgb = max(cloud_data.rgb, vec3(0.0)) * blend;
    const float cloud_transmittance = mix(1.0, clamp(cloud_data.a, 0.0, 1.0), blend);
    out_color = vec4(cloud_rgb + scene * cloud_transmittance, 1.0);
}
