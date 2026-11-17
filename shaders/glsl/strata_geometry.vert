#version 450

#ifdef SKINNING
#extension GL_GOOGLE_include_directive : require
// Set 1 binding 5, the same 128-bone palette pbr_skinned.vert uses. The page
// geometry descriptor set is set 7, so the two never collide.
#include "skinning.glsl"
#endif

// Strata page-geometry vertex stage. Decodes one quantized vertex record from
// the resident geometry pool and writes the same varyings as pbr.vert, so the
// unchanged pbr fragment modules shade page geometry.
//
// The draw is one instanced, non-indexed draw for the whole material batch:
//   gl_InstanceIndex -> visible[] -> cluster -> page -> resident slot
//   gl_VertexIndex   -> page-local index -> page-local vertex
// A page miss, a slot mismatch or a vertex past cluster.index_count emits a
// degenerate clip position instead of reading unrelated memory.

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_tangent;
layout(location = 4) out float v_view_depth;
layout(location = 5) out vec2 v_velocity;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure;
} camera;

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float pad0;
    float pad1;
    vec4 uv_transform;
} material;

layout(set = 7, binding = 0) readonly buffer GeometryPool {
    uint page_words[];
} geometry_pool;

layout(set = 7, binding = 1) readonly buffer PageTable {
    uint page_slots[];
} page_table;

layout(set = 7, binding = 2) readonly buffer Clusters {
    uint cluster_words[];
} clusters;

layout(set = 7, binding = 3) readonly buffer VisibleClusters {
    uint visible[];
} visible_clusters;

layout(set = 7, binding = 4) readonly buffer ClusterIndexBase {
    uint cluster_index_base[];
} cluster_bases;

// Lane C.3b draw path. pc.info.z selects slot mode: the draw record's firstInstance is then an entry
// in the slot table, mapping the instance index to the (cluster, instance) pair the cut selected, and
// the model matrix comes from the per-instance list instead of the per-draw material block. With the
// flag clear neither buffer is read, so the single-instance page draw is unchanged.
layout(set = 7, binding = 5) readonly buffer SlotTable {
    uvec2 slot[];
} slot_table;

layout(set = 7, binding = 6) readonly buffer InstanceModels {
    mat4 model[];
} instance_models;

layout(push_constant) uniform PagePush {
    uvec4 info; // geometry slot words, fixed index count, reserved, reserved
} pc;

const uint kClusterWords = 22u;
const uint kHeaderWords = 24u; // 96-byte StrataGeometryPageHeader
const uint kQuantizationUnorm16 = 0u;

uint cluster_word(uint cluster, uint word) {
    return clusters.cluster_words[cluster * kClusterWords + word];
}

uint pool_word(uint base_word, uint byte_offset) {
    return geometry_pool.page_words[base_word + (byte_offset >> 2u)];
}

uint pool_u16(uint base_word, uint byte_offset) {
    return (pool_word(base_word, byte_offset) >> ((byte_offset & 3u) * 8u)) & 0xFFFFu;
}

uint pool_u8(uint base_word, uint byte_offset) {
    return (pool_word(base_word, byte_offset) >> ((byte_offset & 3u) * 8u)) & 0xFFu;
}

int pool_i16(uint base_word, uint byte_offset) {
    int value = int(pool_u16(base_word, byte_offset));
    return value >= 32768 ? value - 65536 : value;
}

float pool_f32(uint base_word, uint byte_offset) {
    return uintBitsToFloat(pool_word(base_word, byte_offset));
}

vec3 decode_normal(uint base_word, uint record) {
    vec2 e = vec2(float(pool_i16(base_word, record + 6u)), float(pool_i16(base_word, record + 8u))) /
             32767.0;
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
}

bool decode_vertex(uint cluster, out vec3 position, out vec3 normal, out vec2 uv,
                   out float tangent_sign, out uint base_word, out uint local_vertex) {
    position = vec3(0.0);
    normal = vec3(0.0, 0.0, 1.0);
    uv = vec2(0.0);
    tangent_sign = 1.0;
    base_word = 0u;
    local_vertex = 0u;

    const uint page = cluster_word(cluster, 3u);
    if (page >= uint(page_table.page_slots.length())) {
        return false;
    }
    const uint slot_plus_one = page_table.page_slots[page];
    if (slot_plus_one == 0u) {
        return false;
    }
    const uint base = (slot_plus_one - 1u) * pc.info.x;
    if (pool_word(base, 0u) != page) {
        return false;
    }
    const uint vertex_count = pool_word(base, 16u);
    const uint vertex_stride = pool_word(base, 24u);
    const uint index_width = pool_word(base, 28u);
    const uint quantization = pool_word(base, 32u);
    const uint vertex_offset = pool_word(base, 40u);
    const uint index_offset = pool_word(base, 44u);

    const uint page_index = cluster_bases.cluster_index_base[cluster] + gl_VertexIndex;
    if (index_width == 2u) {
        local_vertex = pool_u16(base, index_offset + page_index * 2u);
    } else {
        local_vertex = pool_word(base, index_offset + page_index * 4u);
    }
    if (local_vertex >= vertex_count) {
        return false;
    }
    base_word = base;
    const uint record = vertex_offset + local_vertex * vertex_stride;
    if (quantization == kQuantizationUnorm16) {
        const vec3 bounds_min = vec3(pool_f32(base, 52u), pool_f32(base, 56u), pool_f32(base, 60u));
        const vec3 bounds_max = vec3(pool_f32(base, 64u), pool_f32(base, 68u), pool_f32(base, 72u));
        const vec2 uv_min = vec2(pool_f32(base, 76u), pool_f32(base, 80u));
        const vec2 uv_max = vec2(pool_f32(base, 84u), pool_f32(base, 88u));
        const vec3 q = vec3(float(pool_u16(base, record + 0u)), float(pool_u16(base, record + 2u)),
                            float(pool_u16(base, record + 4u)));
        position = bounds_min + (q / 65535.0) * (bounds_max - bounds_min);
        normal = decode_normal(base, record);
        uv = uv_min + (vec2(float(pool_u16(base, record + 10u)),
                            float(pool_u16(base, record + 12u))) /
                       65535.0) *
                          (uv_max - uv_min);
        tangent_sign = pool_u16(base, record + 14u) != 0u ? 1.0 : -1.0;
    } else {
        position = vec3(pool_f32(base, record + 0u), pool_f32(base, record + 4u),
                        pool_f32(base, record + 8u));
        vec2 e = vec2(float(pool_i16(base, record + 12u)), float(pool_i16(base, record + 14u))) / 32767.0;
        vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
        if (n.z < 0.0) {
            n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        }
        normal = normalize(n);
        const vec2 uv_min = vec2(pool_f32(base, 76u), pool_f32(base, 80u));
        const vec2 uv_max = vec2(pool_f32(base, 84u), pool_f32(base, 88u));
        uv = uv_min + (vec2(float(pool_u16(base, record + 16u)),
                            float(pool_u16(base, record + 18u))) /
                       65535.0) *
                          (uv_max - uv_min);
        tangent_sign = pool_u16(base, record + 20u) != 0u ? 1.0 : -1.0;
    }
    return true;
}

#ifdef SKINNING
// Four u16 joints followed by four UNORM8 weights. Returns false for a page or
// blob without a skin stream; the caller then keeps the decoded bind pose.
bool decode_skin(uint base_word, uint local_vertex, out vec4 joints, out vec4 weights) {
    joints = vec4(0.0);
    weights = vec4(0.0);
    const uint kSkinnedFlag = 4u; // kStrataGeometryFlagSkinned
    if ((pool_word(base_word, 36u) & kSkinnedFlag) == 0u) {
        return false;
    }
    const uint skin_offset = pool_word(base_word, 92u);
    if (skin_offset == 0u) {
        return false;
    }
    const uint record = skin_offset + local_vertex * 12u;
    joints = vec4(float(pool_u16(base_word, record + 0u)), float(pool_u16(base_word, record + 2u)),
                  float(pool_u16(base_word, record + 4u)), float(pool_u16(base_word, record + 6u)));
    weights = vec4(float(pool_u8(base_word, record + 8u)), float(pool_u8(base_word, record + 9u)),
                   float(pool_u8(base_word, record + 10u)), float(pool_u8(base_word, record + 11u))) /
              255.0;
    return true;
}
#endif

void main() {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    v_world_position = vec3(0.0);
    v_normal = vec3(0.0);
    v_uv = vec2(0.0);
    v_tangent = vec4(1.0, 0.0, 0.0, 1.0);
    v_view_depth = 0.0;
    v_velocity = vec2(0.0);

    // Slot mode resolves the pair the cut wrote; otherwise the visible list already holds the
    // cluster index, exactly as before C.3b.
    const bool instanced = pc.info.z != 0u;
    uint cluster = visible_clusters.visible[gl_InstanceIndex];
    uint instance = 0u;
    if (instanced) {
        const uvec2 pair = slot_table.slot[gl_InstanceIndex];
        cluster = pair.x;
        instance = pair.y;
    }
    if (gl_VertexIndex >= cluster_word(cluster, 1u) || gl_VertexIndex >= pc.info.y) {
        return;
    }
    vec3 position;
    vec3 normal;
    vec2 uv;
    float tangent_sign;
    uint base_word;
    uint local_vertex;
    if (!decode_vertex(cluster, position, normal, uv, tangent_sign, base_word, local_vertex)) {
        return;
    }

    // Tangent basis from the reconstructed normal; the page stores only the
    // handedness sign, so normal-mapped detail is derived rather than authored.
    const vec3 reference = abs(normal.z) < 0.99 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    vec3 tangent = normalize(cross(reference, normal)) * tangent_sign;

#ifdef SKINNING
    // Same affine 128-bone blend as pbr.vert's whale_skin_matrix(). A zero weight
    // sum is the bind-pose fallback, matching gpu_skin_cache.comp; an absent or
    // malformed skin record keeps the decoded bind pose rather than reading a
    // palette entry the cooker never validated.
    vec4 joints;
    vec4 weights;
    vec3 bind_position = position;
#ifdef WHALE_PREV_PALETTE
    vec3 previous_position = bind_position;
#endif
    if (decode_skin(base_word, local_vertex, joints, weights)) {
        const float weight_sum = dot(weights, vec4(1.0));
        if (weight_sum > 1.0e-6) {
#ifdef WHALE_PREV_PALETTE
            previous_position = (whale_prev_skin_matrix(joints, weights) *
                                 vec4(bind_position, 1.0)).xyz;
#endif
            const mat4 skin = whale_skin_matrix(joints, weights);
            position = (skin * vec4(position, 1.0)).xyz;
            normal = mat3(skin) * normal;
            tangent = mat3(skin) * tangent;
        }
    }
#endif

    // Instanced draws take the transform from the instance list; the material block still carries the
    // shared material parameters, and its model is the fallback for the single-instance path. An
    // instanced item is static here (the cut does not track instance motion), so the previous model is
    // the current one and the reprojection velocity stays zero.
    const mat4 model = instanced ? instance_models.model[instance] : material.model;
    const mat4 prev_model = instanced ? model : material.prev_model;
    const mat3 normal_matrix =
        instanced ? transpose(inverse(mat3(model))) : mat3(material.normal_matrix);
    const vec4 world = model * vec4(position, 1.0);
    v_world_position = world.xyz;
    v_normal = normal_matrix * normal;
    v_tangent = vec4(normal_matrix * tangent, tangent_sign);
    v_uv = uv;
    v_view_depth = -(camera.view * world).z;

    const vec4 current_clip = camera.view_projection_unjittered * world;
#ifdef WHALE_PREV_PALETTE
    const vec4 previous_clip =
        camera.prev_view_projection * (prev_model * vec4(previous_position, 1.0));
#else
    const vec4 previous_clip = camera.prev_view_projection * (prev_model * vec4(position, 1.0));
#endif
    if (current_clip.w <= 1.0e-5 || previous_clip.w <= 1.0e-5) {
        v_velocity = vec2(0.0);
    } else {
        const vec2 current_ndc = current_clip.xy / current_clip.w;
        const vec2 previous_ndc = previous_clip.xy / previous_clip.w;
        v_velocity = 0.5 * (current_ndc - previous_ndc) * vec2(1.0, -1.0);
    }
    gl_Position = camera.view_projection * world;
}
