#ifndef WHALE_CLOUD_NOISE_GLSL
#define WHALE_CLOUD_NOISE_GLSL

// Pseudo-volume sampling of the baked cloud noise flipbook.
//
// with the MipMode=0 /
// MipLevel=0 branch the reference's materials use for noise volumes:
//
// * the half-frame offset places the value at the slice centre,
// * `Tile1Dto2D` resolves the 1D frame index to the flipbook cell,
// * the current and next frames are bilinearly sampled and lerped by the Z phase.
//
// The project's RHI has no 3D textures, so the volume is a 2D flipbook. `NumFrames` must equal
// XYSize.x * XYSize.y; the repeat sampler then wraps the last frame's neighbour to the first
// tile (and the first frame's neighbour to the last tile), matching the reference's helper.
//
// `lattice_position` uses the same units as `cloud_shape_fbm` in cloud_field.glsl. `noise.yz`
// is XYSize (tiles across/down), `noise.w` is NumFrames; `domain` is the number of lattice units
// covered by one volume tile.

vec2 cloud_noise_tile_1d_to_2d(float xsize, float index) {
    vec2 xy = vec2(0.0);
    xy.y = floor(index / xsize);
    xy.x = index - xsize * xy.y;
    return xy;
}

vec4 cloud_noise_pseudo_volume(sampler2D noise_texture, vec3 in_pos, vec2 xy_size,
                               float num_frames) {
    const float z = in_pos.z - 0.5 / num_frames;
    const float z_frame = floor(z * num_frames);
    const float z_phase = fract(z * num_frames);

    const vec2 uv = fract(in_pos.xy) / xy_size;
    const vec2 current = cloud_noise_tile_1d_to_2d(xy_size.x, z_frame) / xy_size;
    const vec2 next = cloud_noise_tile_1d_to_2d(xy_size.x, z_frame + 1.0) / xy_size;

    const vec4 sample_a = textureLod(noise_texture, uv + current, 0.0);
    const vec4 sample_b = textureLod(noise_texture, uv + next, 0.0);
    return mix(sample_a, sample_b, z_phase);
}

float cloud_noise_sample(sampler2D noise_texture, vec3 lattice_position, vec4 noise,
                         float domain) {
    const vec3 in_pos = fract(lattice_position / max(domain, 1.0e-6));
    return cloud_noise_pseudo_volume(noise_texture, in_pos, noise.yz, noise.w).r;
}

#endif
