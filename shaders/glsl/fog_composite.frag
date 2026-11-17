#version 450

// Composite of the low-resolution volumetric fog atlas. Reads scene depth, rebuilds the view
// ray, samples the cumulative in-scattering/transmittance of the froxel slice that contains the
// fragment depth, and applies it to the HDR scene. Sky pixels (depth == far) are left untouched.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform FogUniforms {
    vec4 camera_position;
    vec4 camera_forward;   // xyz, tan_half_fov
    vec4 camera_right;     // xyz * tan_half_fov * aspect
    vec4 camera_up;        // xyz * tan_half_fov
    vec4 sun_direction;    // xyz, illuminance
    vec4 sun_color;        // rgb, mie phase g
    vec4 fog_params;       // density, scale height, max distance, near
    vec4 fog_scatter;      // albedo rgb, anisotropy
    vec4 grid;             // width, height, slices, noise scale
    vec4 atlas;            // tile columns, tile rows, tile width, tile height
    vec4 misc;             // near plane, far plane, ambient, enabled
    vec4 lfv_params;       // tile pixel size, tiles x, tiles y, max per tile
    vec4 lfv_misc;         // global start, enabled, max density, record count
    vec4 filtering;        // x froxel filtering quality, yzw reserved
} fog;

layout(set = 0, binding = 1) uniform sampler2D scene_depth;
layout(set = 0, binding = 2) uniform sampler2D fog_atlas;
layout(set = 0, binding = 3) uniform sampler2D scene_color;

vec4 fetch_froxel(ivec2 coord, int slice) {
    const ivec2 tile_size = ivec2(int(fog.atlas.z), int(fog.atlas.w));
    const ivec2 grid_size = ivec2(int(fog.grid.x), int(fog.grid.y));
    const ivec2 clamped = clamp(coord, ivec2(0), grid_size - ivec2(1));
    const int columns = int(fog.atlas.x);
    const ivec2 tile = ivec2(slice % columns, slice / columns);
    return texelFetch(fog_atlas, tile * tile_size + clamped, 0);
}

// Bilinear fetch inside one atlas tile. texelFetch avoids bleeding across neighbouring slices.
vec4 sample_slice(vec2 grid_position, int slice) {
    const ivec2 base = ivec2(floor(grid_position));
    const vec2 fraction = fract(grid_position);
    const vec4 c00 = fetch_froxel(base, slice);
    const vec4 c10 = fetch_froxel(base + ivec2(1, 0), slice);
    const vec4 c01 = fetch_froxel(base + ivec2(0, 1), slice);
    const vec4 c11 = fetch_froxel(base + ivec2(1, 1), slice);
    const vec4 x0 = mix(c00, c10, fraction.x);
    const vec4 x1 = mix(c01, c11, fraction.x);
    return mix(x0, x1, fraction.y);
}

// Trilinear lookup at a fractional slice coordinate: the two bilinear slice taps
// blended by the fraction, the analogue of what the reference's 3D hardware sampler does when
// SampleVolumetricFog is handed a fractional third coordinate.
vec4 sample_slice_z(vec2 grid_position, float slice_z) {
    const float clamped = clamp(slice_z, 0.0, fog.grid.z - 1.0);
    const int slice0 = int(floor(clamped));
    const int slice1 = min(slice0 + 1, int(fog.grid.z) - 1);
    return mix(sample_slice(grid_position, slice0), sample_slice(grid_position, slice1),
               fract(clamped));
}

// Two-tap reduction of the cubic B-spline weights along one axis. Returns
// (g0, g1, h0, h1): the outer weight pair folded onto the tap at h0 with weight g0 and
// the inner pair onto the tap at h1 with weight g1. The pair is exact for anything
// linear (g0 + g1 == 1 and g0*h0 + g1*h1 == position), which is the property the cubic
// rungs are verified against in the unit tests.
//
// `grid_position` and the slice coordinate use the same convention: a texel centre sits

// SampleVolumetricFogFiltered), in Whale's coordinates.
vec4 cubic_taps(float position) {
    const float floor_position = floor(position);
    const float f = position - floor_position;
    const float one_minus = 1.0 - f;
    const float w0 = one_minus * one_minus * one_minus / 6.0;
    const float w1 = 2.0 / 3.0 - 0.5 * f * f * (2.0 - f);
    const float w2 = 2.0 / 3.0 - 0.5 * one_minus * one_minus * (1.0 + f);
    const float w3 = f * f * f / 6.0;
    const float g0 = w0 + w1;
    const float g1 = w2 + w3;
    return vec4(g0, g1, floor_position - w0 / g0, floor_position + 1.0 + w3 / g1);
}

// Bicubic: cubic in XY, and Z sampled at the original depth coordinate - the second half
// of the bug fix, where the shared prerequisite block used to overwrite the first Z
// sample position before the bicubic branch could claim it.
vec4 sample_bicubic(vec2 grid_position, float slice_z) {
    const vec4 tx = cubic_taps(grid_position.x);
    const vec4 ty = cubic_taps(grid_position.y);
    const vec4 row00 = sample_slice_z(vec2(tx.z, ty.z), slice_z);
    const vec4 row10 = sample_slice_z(vec2(tx.w, ty.z), slice_z);
    const vec4 x0 = mix(row10, row00, tx.x);
    const vec4 row01 = sample_slice_z(vec2(tx.z, ty.w), slice_z);
    const vec4 row11 = sample_slice_z(vec2(tx.w, ty.w), slice_z);
    const vec4 x1 = mix(row11, row01, tx.x);
    return mix(x1, x0, ty.x);
}

// Tricubic: cubic in XY and Z. Every axis derives its own tap pair and no axis
// overwrites another's position, so the Z planes are the cubic ones. pre-fix code
// set the first Z position from the raw depth coordinate in the shared block, which
// pinned one Z plane to the un-filtered depth while the other stayed cubic; with this
// ordering that composition simply does not exist.
vec4 sample_tricubic(vec2 grid_position, float slice_z) {
    const vec4 tx = cubic_taps(grid_position.x);
    const vec4 ty = cubic_taps(grid_position.y);
    const vec4 tz = cubic_taps(slice_z);
    const vec4 row00 = sample_slice_z(vec2(tx.z, ty.z), tz.z);
    const vec4 row10 = sample_slice_z(vec2(tx.w, ty.z), tz.z);
    const vec4 x0 = mix(row10, row00, tx.x);
    const vec4 row01 = sample_slice_z(vec2(tx.z, ty.w), tz.z);
    const vec4 row11 = sample_slice_z(vec2(tx.w, ty.w), tz.z);
    const vec4 x1 = mix(row11, row01, tx.x);
    const vec4 plane0 = mix(x1, x0, ty.x);
    const vec4 col00 = sample_slice_z(vec2(tx.z, ty.z), tz.w);
    const vec4 col10 = sample_slice_z(vec2(tx.w, ty.z), tz.w);
    const vec4 y0 = mix(col10, col00, tx.x);
    const vec4 col01 = sample_slice_z(vec2(tx.z, ty.w), tz.w);
    const vec4 col11 = sample_slice_z(vec2(tx.w, ty.w), tz.w);
    const vec4 y1 = mix(col11, col01, tx.x);
    const vec4 plane1 = mix(y1, y0, ty.x);
    return mix(plane1, plane0, tz.x);
}

// Analytic exponential height-fog integral, used when storage images are unavailable.
float mie_phase(float g, float cos_theta) {
    const float g2 = g * g;
    const float k = (3.0 / (8.0 * 3.14159265358979323846)) * (1.0 - g2) / (2.0 + g2);
    const float denom = max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4);
    return k * (1.0 + cos_theta * cos_theta) / (denom * sqrt(denom));
}

float height_fog_optical_depth(vec3 direction, float distance) {
    const float scale_height = max(fog.fog_params.y, 1.0);
    const float base_height = max(fog.camera_position.y, 0.0);
    const float base_density = fog.fog_params.x * exp(-base_height / scale_height);
    float clamped = distance;
    if (direction.y < 0.0) {
        clamped = min(clamped, base_height / max(-direction.y, 1.0e-5));
    }
    if (clamped <= 0.0) {
        return 0.0;
    }
    if (abs(direction.y) < 1.0e-4) {
        return base_density * clamped;
    }
    const float factor = scale_height / direction.y;
    return base_density * factor * (1.0 - exp(-direction.y * clamped / scale_height));
}

void main() {
    const vec3 scene = max(texture(scene_color, v_uv).rgb, vec3(0.0));
    if (fog.misc.w < 0.5) {
        out_color = vec4(scene, 1.0);
        return;
    }

    const float depth = texture(scene_depth, v_uv).r;
    if (depth >= 0.999999) {
        out_color = vec4(scene, 1.0);
        return;
    }

    const vec2 ndc = vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0);
    const vec3 direction =
        normalize(fog.camera_forward.xyz + fog.camera_right.xyz * ndc.x + fog.camera_up.xyz * ndc.y);
    const float near_plane = max(fog.misc.x, 1.0e-4);
    const float far_plane = max(fog.misc.y, near_plane + 1.0e-4);
    const float view_z = (near_plane * far_plane) / max(far_plane - depth * (far_plane - near_plane), 1.0e-6);
    const float distance = view_z / max(dot(direction, fog.camera_forward.xyz), 1.0e-4);

    const float near_fog = max(fog.fog_params.w, 1.0e-3);
    if (distance <= near_fog) {
        out_color = vec4(scene, 1.0);
        return;
    }

    vec3 fog_rgb = vec3(0.0);
    float transmittance = 1.0;
    if (fog.misc.w > 1.5) {
 // Analytic height-fog fallback (no froxel atlas bound).
        const float optical_depth = height_fog_optical_depth(direction, distance);
        transmittance = exp(-optical_depth);
        const float phase = mie_phase(fog.sun_color.w, dot(direction, normalize(fog.sun_direction.xyz)));
        const vec3 sun_amount = max(fog.sun_color.rgb, vec3(0.0)) * fog.sun_direction.w *
                                (phase * 0.12) + vec3(max(fog.misc.z, 0.0));
        fog_rgb = max(fog.fog_scatter.rgb, vec3(0.0)) * sun_amount * (1.0 - transmittance);
    } else {
        const float far_fog = max(fog.fog_params.z, near_fog + 1.0);
        const float slice_coordinate =
            log(clamp(distance, near_fog, far_fog) / near_fog) / log(far_fog / near_fog) * fog.grid.z;
        const float clamped_coordinate = clamp(slice_coordinate, 0.0, fog.grid.z - 1.0);

        const vec2 grid_position = v_uv * vec2(fog.grid.x, fog.grid.y) - 0.5;
 // Froxel filtering quality. The default rung 0 keeps the original trilinear
 // composite byte for byte; the cubic rungs are opt-in.
        vec4 value;
        if (fog.filtering.x > 1.5) {
            value = sample_tricubic(grid_position, clamped_coordinate);
        } else if (fog.filtering.x > 0.5) {
            value = sample_bicubic(grid_position, clamped_coordinate);
        } else {
            const int slice0 = int(floor(clamped_coordinate));
            const int slice1 = min(slice0 + 1, int(fog.grid.z) - 1);
            value = mix(sample_slice(grid_position, slice0), sample_slice(grid_position, slice1),
                        fract(clamped_coordinate));
        }
        fog_rgb = max(value.rgb, vec3(0.0));
        transmittance = clamp(value.a, 0.0, 1.0);
    }

 // The fog is intentionally low frequency; a sub-LSB dither keeps 8-bit output from banding.
    const float dither =
        fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
    fog_rgb *= 1.0 + dither * 0.004;

    out_color = vec4(scene * transmittance + fog_rgb, 1.0);
}

