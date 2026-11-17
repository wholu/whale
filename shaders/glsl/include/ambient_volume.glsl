#ifndef WHALE_AMBIENT_VOLUME_GLSL
#define WHALE_AMBIENT_VOLUME_GLSL

// AmbientVolume local ambient zones. Clean-room implementation of the box/sphere local ambient
// contract described in docs/ambient-volumes.md; no engine shader text, identifier or constant
// is shared with resources/.
//
// The caller declares the parameter block and the culling grid, because the set index differs
// between deferred lighting (set 8) and forward PBR (set 6):
//
//   layout(set = N, binding = 0, std140) uniform AmbientVolumeParams {
//       vec4 grid_min;
//       vec4 grid_max;
//       uvec4 grid_resolution;   // xyz = voxels per axis, w unused
//       uvec4 counts;            // x = volume count, y = enabled, z = max per voxel,
//                                // w = grid stride (max per voxel + 1)
//       vec4 records[448];       // 64 volumes * 7 vec4 rows
//   } ambient_volumes;
//   layout(set = N, binding = 1, std430) readonly buffer AmbientVolumeGrid {
//       uint voxels[];
//   } ambient_volume_grid;
//
// Record row layout (14 floats of real data + 2 reserved):
//   0..2  world -> unit volume rows (surface at |axis| = 1)
//   3     xyz = half_extent / soft_transition, w = flags
//   4     rgb = diffuse tint, w = per-view distance fade
//   5     rgb = specular tint, w = priority
//   6     rgb = local radiance E/pi, w = soft transition distance
//
// Coverage math (our own formulation, documented in docs/ambient-volumes.md):
//   box:    saturate(min_axis((1 - |unit|) * half_extent_axis / soft))
//   sphere: saturate((1 - |unit|) * length(falloff * unit) / max(|unit|, 1e-5))
// Both are linear ramps measured in world units from the inset surface, so coverage is monotone
// along any ray from the centre and reaches exactly 0 at the volume surface.

const uint AMBIENT_VOLUME_FLAG_SPHERE = 1u;
const uint AMBIENT_VOLUME_FLAG_ALPHA_BLEND = 2u;
const uint AMBIENT_VOLUME_FLAG_RADIANCE = 4u;
const uint AMBIENT_VOLUME_RECORD_VEC4 = 7u;

struct AmbientVolumeSample {
    vec3 diffuse_tint;
    vec3 specular_tint;
    vec3 radiance;        // composited replacement target, E/pi
    float radiance_weight; // 0 = keep the sky/Glint ambient, 1 = fully replaced
    float coverage;        // highest blended coverage (debug)
    uint volume;           // highest-priority covering volume, or 0xFFFFFFFF
    uint considered;       // grid entries considered (debug)
    bool inside_grid;
};

AmbientVolumeSample ambient_volume_default_sample() {
    AmbientVolumeSample result;
    result.diffuse_tint = vec3(1.0);
    result.specular_tint = vec3(1.0);
    result.radiance = vec3(0.0);
    result.radiance_weight = 0.0;
    result.coverage = 0.0;
    result.volume = 0xFFFFFFFFu;
    result.considered = 0u;
    result.inside_grid = false;
    return result;
}

vec4 ambient_volume_record(uint index, uint row) {
    return ambient_volumes.records[index * AMBIENT_VOLUME_RECORD_VEC4 + row];
}

vec3 ambient_volume_unit_position(uint index, vec3 world) {
    return vec3(dot(vec4(world, 1.0), ambient_volume_record(index, 0u)),
                dot(vec4(world, 1.0), ambient_volume_record(index, 1u)),
                dot(vec4(world, 1.0), ambient_volume_record(index, 2u)));
}

float ambient_volume_coverage_at(uint index, vec3 world) {
    vec4 falloff_flags = ambient_volume_record(index, 3u);
    vec3 falloff = falloff_flags.xyz;
    uint flags = uint(falloff_flags.w + 0.5);
    vec3 unit = ambient_volume_unit_position(index, world);
    float coverage = 0.0;
    if ((flags & AMBIENT_VOLUME_FLAG_SPHERE) == 0u) {
        vec3 distance_to_face = vec3(1.0) - abs(unit);
        if (all(greaterThan(distance_to_face, vec3(0.0)))) {
            coverage = saturate(min(distance_to_face.x * falloff.x,
                                    min(distance_to_face.y * falloff.y,
                                        distance_to_face.z * falloff.z)));
        }
    } else {
        float length_sq = dot(unit, unit);
        if (length_sq < 1.0) {
            float unit_length = sqrt(length_sq);
            if (unit_length <= 1.0e-5) {
                coverage = saturate(min(falloff.x, min(falloff.y, falloff.z)));
            } else {
                coverage = saturate((1.0 - unit_length) * length(falloff * unit) /
                                    max(unit_length, 1.0e-5));
            }
        }
    }
    // The distance fade was folded into the record when the view prepared the volume.
    return coverage * saturate(ambient_volume_record(index, 4u).w);
}

uint ambient_volume_voxel_index(vec3 world) {
    vec3 extent = max(ambient_volumes.grid_max.xyz - ambient_volumes.grid_min.xyz, vec3(1.0e-6));
    vec3 uv = (world - ambient_volumes.grid_min.xyz) / extent;
    vec3 clamped = clamp(uv, vec3(0.0), vec3(0.999999));
    uvec3 resolution = ambient_volumes.grid_resolution.xyz;
    uvec3 voxel = min(uvec3(clamped * vec3(resolution)), resolution - uvec3(1u));
    return voxel.x + voxel.y * resolution.x + voxel.z * resolution.x * resolution.y;
}

// Returns the local ambient result. Callers must still multiply their ambient by the tints and
// blend the radiance target by radiance_weight; this keeps the replacement explicit and avoids
// double counting with the sky IBL or the Glint probe field.
AmbientVolumeSample sample_ambient_volumes(vec3 world) {
    AmbientVolumeSample result = ambient_volume_default_sample();
    if (ambient_volumes.counts.y == 0u || ambient_volumes.counts.x == 0u) {
        return result;
    }
    if (any(lessThan(world, ambient_volumes.grid_min.xyz)) ||
        any(greaterThan(world, ambient_volumes.grid_max.xyz))) {
        return result;
    }
    result.inside_grid = true;
    uint stride = max(ambient_volumes.counts.w, 1u);
    uint voxel = ambient_volume_voxel_index(world);
    uint stored_count = ambient_volume_grid.voxels[voxel * stride];
    uint count = min(stored_count, ambient_volumes.counts.z);
    result.considered = count;
    // Slot 0 is the count; slots 1..count are priority-descending, so walking backwards applies
    // the lowest-priority volume first and leaves the highest on top.
    for (uint slot = count; slot > 0u; --slot) {
        uint index = ambient_volume_grid.voxels[voxel * stride + slot];
        if (index >= ambient_volumes.counts.x) {
            continue;
        }
        float coverage = ambient_volume_coverage_at(index, world);
        if (coverage <= 0.0) {
            continue;
        }
        vec4 diffuse_fade = ambient_volume_record(index, 4u);
        vec4 specular_priority = ambient_volume_record(index, 5u);
        uint flags = uint(ambient_volume_record(index, 3u).w + 0.5);
        if ((flags & AMBIENT_VOLUME_FLAG_ALPHA_BLEND) != 0u) {
            result.diffuse_tint = mix(result.diffuse_tint, diffuse_fade.rgb, coverage);
            result.specular_tint = mix(result.specular_tint, specular_priority.rgb, coverage);
        } else {
            result.diffuse_tint *= mix(vec3(1.0), diffuse_fade.rgb, coverage);
            result.specular_tint *= mix(vec3(1.0), specular_priority.rgb, coverage);
        }
        if ((flags & AMBIENT_VOLUME_FLAG_RADIANCE) != 0u) {
            result.radiance = mix(result.radiance, ambient_volume_record(index, 6u).rgb, coverage);
            result.radiance_weight += (1.0 - result.radiance_weight) * coverage;
        }
        if (coverage > result.coverage) {
            result.coverage = coverage;
        }
        // The list is walked lowest priority first, so the last covering volume is the
        // highest-priority one even when two volumes have identical coverage.
        result.volume = index;
    }
    return result;
}

#endif
