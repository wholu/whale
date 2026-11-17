// Mesh signed-distance volume sampling and push-out. The CPU mirror is
// build_mesh_sdf()/mesh_sdf_push_out() in engine/ember/src/MeshSdf.cpp.
//
// The volume is authored in mesh local space on the CPU. The renderer stores
// one descriptor per emitter (max eight) and a shared f32 voxel array. The
// particle update shader transforms the particle into local space, samples
// trilinearly, and pushes it along the local gradient.

#ifndef WHALE_MESH_SDF_GLSL
#define WHALE_MESH_SDF_GLSL

struct MeshSdfVolume {
    mat4 world_to_local;
    vec4 bounds_min; // xyz = min, w = x dimension
    vec4 bounds_max; // xyz = max, w = y dimension
    vec4 voxel;      // xyz = voxel size, w = z dimension
    vec4 params;     // x = clamped distance, y = 1 when live
    uvec4 data;      // x = float offset, y = voxel count, z/w = content hash
};

layout(set = 0, binding = 13) readonly buffer MeshSdfVolumeBlock {
    MeshSdfVolume mesh_sdf_volumes[];
};

layout(set = 0, binding = 14) readonly buffer MeshSdfDataBlock {
    float mesh_sdf_data[];
};

float whale_mesh_sdf_sample(uint index, vec3 local) {
    MeshSdfVolume volume = mesh_sdf_volumes[index];
    if (volume.params.y < 0.5 || volume.data.y == 0u) {
        return volume.params.x;
    }
    if (any(isnan(local)) || any(isinf(local))) {
        return volume.params.x;
    }
    if (any(lessThan(local, volume.bounds_min.xyz)) ||
        any(greaterThan(local, volume.bounds_max.xyz))) {
        return volume.params.x;
    }

    vec3 dims = vec3(volume.bounds_min.w, volume.bounds_max.w, volume.voxel.w);
    vec3 g = clamp((local - volume.bounds_min.xyz) / volume.voxel.xyz - vec3(0.5),
                   vec3(0.0), dims - vec3(1.0));
    ivec3 i0 = ivec3(floor(g));
    ivec3 i1 = min(i0 + ivec3(1), ivec3(dims) - ivec3(1));
    vec3 f = g - vec3(i0);

    uint dx = uint(dims.x);
    uint dy = uint(dims.y);
    uint base = volume.data.x + uint(i0.z) * dx * dy + uint(i0.y) * dx + uint(i0.x);
    float c000 = mesh_sdf_data[base];
    float c100 = mesh_sdf_data[base + 1u];
    float c010 = mesh_sdf_data[base + dx];
    float c110 = mesh_sdf_data[base + dx + 1u];
    uint slice = dx * dy;
    float c001 = mesh_sdf_data[base + slice];
    float c101 = mesh_sdf_data[base + slice + 1u];
    float c011 = mesh_sdf_data[base + slice + dx];
    float c111 = mesh_sdf_data[base + slice + dx + 1u];

    float c00 = mix(c000, c100, f.x);
    float c10 = mix(c010, c110, f.x);
    float c01 = mix(c001, c101, f.x);
    float c11 = mix(c011, c111, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}

vec3 whale_mesh_sdf_gradient(uint index, vec3 local) {
    MeshSdfVolume volume = mesh_sdf_volumes[index];
    vec3 h = max(volume.voxel.xyz, vec3(1.0e-6));
    float dx = whale_mesh_sdf_sample(index, local + vec3(h.x, 0.0, 0.0)) -
               whale_mesh_sdf_sample(index, local - vec3(h.x, 0.0, 0.0));
    float dy = whale_mesh_sdf_sample(index, local + vec3(0.0, h.y, 0.0)) -
               whale_mesh_sdf_sample(index, local - vec3(0.0, h.y, 0.0));
    float dz = whale_mesh_sdf_sample(index, local + vec3(0.0, 0.0, h.z)) -
               whale_mesh_sdf_sample(index, local - vec3(0.0, 0.0, h.z));
    return vec3(dx / (2.0 * h.x), dy / (2.0 * h.y), dz / (2.0 * h.z));
}

bool whale_mesh_sdf_push(uint index, mat4 local_to_world, inout vec3 position,
                       inout vec3 velocity, float restitution, float friction) {
    MeshSdfVolume volume = mesh_sdf_volumes[index];
    if (volume.params.y < 0.5 || volume.data.y == 0u) {
        return false;
    }
    vec3 local = (volume.world_to_local * vec4(position, 1.0)).xyz;
    float distance = whale_mesh_sdf_sample(index, local);
    if (!(distance < 0.0)) {
        return false;
    }

    vec3 gradient = whale_mesh_sdf_gradient(index, local);
    if (dot(gradient, gradient) < 1.0e-12) {
        gradient = local - (volume.bounds_min.xyz + volume.bounds_max.xyz) * 0.5;
        if (dot(gradient, gradient) < 1.0e-12) {
            gradient = vec3(0.0, 1.0, 0.0);
        }
    }
    vec3 local_normal = normalize(gradient);
    vec3 local_position = local + local_normal * (-distance);
    vec3 world_normal = normalize((local_to_world * vec4(local_normal, 0.0)).xyz);
    if (dot(world_normal, world_normal) < 1.0e-12) {
        return false;
    }

    float bounce = clamp(restitution, 0.0, 1.0);
    float keep = 1.0 - clamp(friction, 0.0, 1.0);
    float normal_velocity = dot(velocity, world_normal);
    if (normal_velocity < 0.0) {
        velocity -= world_normal * ((1.0 + bounce) * normal_velocity);
    }
    vec3 normal_part = world_normal * dot(velocity, world_normal);
    velocity = normal_part + (velocity - normal_part) * keep;

    position = (local_to_world * vec4(local_position, 1.0)).xyz;
    return true;
}

// --- Opt-in bounded sparse narrow band --------------------------------------


// an additive sampler for a CPU-PACKED FLAT sparse band; the host packs it once
// in EmberPass::set_emitters(). CPU oracle: sample_conservative() and
// mesh_sdf_push_out() on MeshSdfNarrowBand (engine/ember/src/MeshSdf.cpp).
// Honest limit: there is no GPU BUILDER and no dirty-volume recook here; those
// would need ray query / build=true and remain an open gap.
//
// Bindings 13/14 above stay byte-for-byte identical; this section only adds
// 15 (headers) and 16 (word-addressed keys + records) to the same compute set.

struct MeshSdfNarrowHeader {
    mat4 world_to_local;  // world -> mesh local, taken from the dense entry
    vec4 bounds_min;      // xyz = bounds min, w = dims.x
    vec4 voxel;           // xyz = voxel size, w = dims.z
    vec4 params;          // x = max_distance sentinel, y = live, z = dims.y, w = base error
    uvec4 ranges;         // x = key word offset, y = key count, z = record word offset, w = record count
    uvec4 content_hash;   // x/y = hash low/high (dedup metadata)
};

layout(set = 0, binding = 15, std430) readonly buffer MeshSdfNarrowHeaderBlock {
    MeshSdfNarrowHeader mesh_sdf_narrow_headers[];
};

// One u32 payload array: 2 words per table key (key, record) and 12 words per
// record (coord.xyz + pad, distance + error + pad + pad, normal.xyz + pad).
// Header offsets are u32 WORD offsets, so no 64-bit or extension types are used.
layout(set = 0, binding = 16, std430) readonly buffer MeshSdfNarrowPayloadBlock {
    uint mesh_sdf_narrow_payload[];
};

uint whale_mesh_sdf_narrow_key(uvec3 cell) {
    // 6 bits per axis (resolution <= 64). The CPU key uses 21 bits per axis,
    // but both orders are lexicographic (z, y, x), so binary search is the same.
    return cell.x | (cell.y << 6u) | (cell.z << 12u);
}

bool whale_mesh_sdf_narrow_find(uint index, uvec3 cell, out uint record) {
    record = 0u;
    MeshSdfNarrowHeader header = mesh_sdf_narrow_headers[index];
    if (header.params.y < 0.5 || header.ranges.y == 0u) {
        return false;
    }
    const uint key = whale_mesh_sdf_narrow_key(cell);
    uint lo = 0u;
    uint hi = header.ranges.y;
    while (lo < hi) {
        const uint mid = lo + ((hi - lo) >> 1u);
        if (mesh_sdf_narrow_payload[header.ranges.x + mid * 2u] < key) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo >= header.ranges.y) {
        return false;
    }
    const uint key_word = header.ranges.x + lo * 2u;
    if (mesh_sdf_narrow_payload[key_word] != key) {
        return false;
    }
    record = mesh_sdf_narrow_payload[key_word + 1u];
    const uint record_word = header.ranges.z + record * 12u;
    if (mesh_sdf_narrow_payload[record_word] != cell.x ||
        mesh_sdf_narrow_payload[record_word + 1u] != cell.y ||
        mesh_sdf_narrow_payload[record_word + 2u] != cell.z) {
        record = 0u;
        return false;
    }
    return true;
}

float whale_mesh_sdf_narrow_record_distance(uint record_word) {
    return uintBitsToFloat(mesh_sdf_narrow_payload[record_word + 4u]);
}

bool whale_mesh_sdf_narrow_cell(uint index, vec3 local, out uvec3 cell) {
    cell = uvec3(0u);
    const MeshSdfNarrowHeader header = mesh_sdf_narrow_headers[index];
    if (header.params.y < 0.5 || header.ranges.y == 0u ||
        any(isnan(local)) || any(isinf(local))) {
        return false;
    }
    const vec3 relative = (local - header.bounds_min.xyz) / max(header.voxel.xyz, vec3(1.0e-6));
    if (any(lessThan(relative, vec3(0.0))) || any(isnan(relative)) || any(isinf(relative))) {
        return false;
    }
    const vec3 floored = floor(relative);
    const vec3 dims = vec3(header.bounds_min.w, header.params.z, header.voxel.w);
    if (any(greaterThanEqual(floored, dims))) {
        return false;
    }
    cell = uvec3(floored);
    return true;
}

// Conservative interval [d - err, d + err] for a stored cell. Unstored,
// out-of-bounds and non-finite queries return the finite max_distance sentinel
// in BOTH lanes (no collision), matching CPU sample_conservative().
vec2 whale_mesh_sdf_narrow_sample(uint index, vec3 local) {
    const float sentinel = mesh_sdf_narrow_headers[index].params.x;
    uvec3 cell;
    if (!whale_mesh_sdf_narrow_cell(index, local, cell)) {
        return vec2(sentinel);
    }
    uint record;
    if (!whale_mesh_sdf_narrow_find(index, cell, record)) {
        return vec2(sentinel);
    }
    const uint word = mesh_sdf_narrow_headers[index].ranges.z + record * 12u;
    const float distance = uintBitsToFloat(mesh_sdf_narrow_payload[word + 4u]);
    const float error = uintBitsToFloat(mesh_sdf_narrow_payload[word + 5u]);
    return vec2(distance - error, distance + error);
}

bool whale_mesh_sdf_narrow_neighbor(uint index, ivec3 cell, out float distance) {
    distance = 0.0;
    const MeshSdfNarrowHeader header = mesh_sdf_narrow_headers[index];
    const ivec3 dims = ivec3(int(header.bounds_min.w), int(header.params.z), int(header.voxel.w));
    if (any(lessThan(cell, ivec3(0))) || any(greaterThanEqual(cell, dims))) {
        return false;
    }
    uint record;
    if (!whale_mesh_sdf_narrow_find(index, uvec3(cell), record)) {
        return false;
    }
    distance = whale_mesh_sdf_narrow_record_distance(header.ranges.z + record * 12u);
    return true;
}

// Conservative push-out: penetration uses d - err, never raw d, so a fast
// particle cannot tunnel through a wall thinner than one voxel. Mirrors the CPU
// mesh_sdf_push_out(MeshSdfNarrowBand, ...) including the sparse central
// difference with a per-axis fallback to the stored per-voxel normal.
bool whale_mesh_sdf_narrow_push(uint index, mat4 local_to_world, inout vec3 position,
                                inout vec3 velocity, float restitution, float friction,
                                out vec3 out_normal) {
    out_normal = vec3(0.0);
    const MeshSdfNarrowHeader header = mesh_sdf_narrow_headers[index];
    if (header.params.y < 0.5 || header.ranges.y == 0u ||
        any(isnan(position)) || any(isinf(position)) ||
        any(isnan(velocity)) || any(isinf(velocity))) {
        return false;
    }
    vec3 local = (header.world_to_local * vec4(position, 1.0)).xyz;
    uvec3 cell;
    if (!whale_mesh_sdf_narrow_cell(index, local, cell)) {
        return false;
    }
    uint record;
    if (!whale_mesh_sdf_narrow_find(index, cell, record)) {
        return false;
    }
    const uint word = header.ranges.z + record * 12u;
    const float distance = uintBitsToFloat(mesh_sdf_narrow_payload[word + 4u]) -
                           uintBitsToFloat(mesh_sdf_narrow_payload[word + 5u]);
    if (!(distance < 0.0)) {
        return false;
    }
    const vec3 fallback = vec3(uintBitsToFloat(mesh_sdf_narrow_payload[word + 8u]),
                               uintBitsToFloat(mesh_sdf_narrow_payload[word + 9u]),
                               uintBitsToFloat(mesh_sdf_narrow_payload[word + 10u]));
    const ivec3 center = ivec3(cell);
    vec3 gradient = vec3(0.0);
    float lower = 0.0;
    float upper = 0.0;
    if (whale_mesh_sdf_narrow_neighbor(index, center - ivec3(1, 0, 0), lower) &&
        whale_mesh_sdf_narrow_neighbor(index, center + ivec3(1, 0, 0), upper)) {
        gradient.x = (upper - lower) * 0.5 / max(header.voxel.x, 1.0e-6);
    } else {
        gradient.x = fallback.x;
    }
    if (whale_mesh_sdf_narrow_neighbor(index, center - ivec3(0, 1, 0), lower) &&
        whale_mesh_sdf_narrow_neighbor(index, center + ivec3(0, 1, 0), upper)) {
        gradient.y = (upper - lower) * 0.5 / max(header.voxel.y, 1.0e-6);
    } else {
        gradient.y = fallback.y;
    }
    if (whale_mesh_sdf_narrow_neighbor(index, center - ivec3(0, 0, 1), lower) &&
        whale_mesh_sdf_narrow_neighbor(index, center + ivec3(0, 0, 1), upper)) {
        gradient.z = (upper - lower) * 0.5 / max(header.voxel.z, 1.0e-6);
    } else {
        gradient.z = fallback.z;
    }
    if (any(isnan(gradient)) || any(isinf(gradient)) || dot(gradient, gradient) <= 1.0e-12) {
        gradient = fallback;
    }
    vec3 local_normal = normalize(gradient);
    if (any(isnan(local_normal)) || dot(local_normal, local_normal) <= 1.0e-12) {
        return false;
    }
    const vec3 local_position = local + local_normal * (-distance);
    const vec3 world_normal = normalize((local_to_world * vec4(local_normal, 0.0)).xyz);
    if (any(isnan(world_normal)) || any(isinf(world_normal)) ||
        dot(world_normal, world_normal) <= 1.0e-12) {
        return false;
    }
    const float bounce = clamp(restitution, 0.0, 1.0);
    const float keep = 1.0 - clamp(friction, 0.0, 1.0);
    const float normal_velocity = dot(velocity, world_normal);
    if (normal_velocity < 0.0) {
        velocity -= world_normal * ((1.0 + bounce) * normal_velocity);
    }
    const vec3 normal_part = world_normal * dot(velocity, world_normal);
    velocity = normal_part + (velocity - normal_part) * keep;
    position = (local_to_world * vec4(local_position, 1.0)).xyz;
    out_normal = world_normal;
    return true;
}

#endif
