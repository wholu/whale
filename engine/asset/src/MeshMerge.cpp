#include "whale/asset/MeshMerge.h"

#include "whale/asset/CookedFormat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] MeshVertex make_vertex(const Vec3& position, const Vec3& normal, const Vec2& uv) {
    MeshVertex vertex;
    vertex.position = position;
    vertex.normal = normal;
    vertex.uv = uv;
    vertex.tangent = Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    vertex.joints = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    vertex.weights = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    return vertex;
}

// A cooked v2 mesh appends LOD1..N after LOD0 in the same vertex/index arrays. The group proxy
// must contribute exactly LOD0: merging every level would overlap N copies of the geometry in one
// submesh (z-fighting plus an inflated product). Legacy meshes without a chain use the whole array.
struct LodZeroRange {
    usize vertex_begin = 0;
    usize vertex_count = 0;
    usize index_begin = 0;
    usize index_count = 0;
    bool valid = false;
};

[[nodiscard]] LodZeroRange lod_zero_range(const CookedMesh& mesh) {
    LodZeroRange range;
    if (mesh.lods.empty()) {
        range.vertex_count = mesh.vertices.size();
        range.index_count = mesh.indices.size();
        range.valid = true;
        return range;
    }
    const CookedMeshLod& lod = mesh.lods.front();
    const usize vertex_begin = lod.first_vertex;
    const usize index_begin = lod.first_index;
    if (vertex_begin > mesh.vertices.size() || lod.vertex_count > mesh.vertices.size() - vertex_begin ||
        index_begin > mesh.indices.size() || lod.index_count > mesh.indices.size() - index_begin) {
        return range;
    }
    range.vertex_begin = vertex_begin;
    range.vertex_count = lod.vertex_count;
    range.index_begin = index_begin;
    range.index_count = lod.index_count;
    range.valid = true;
    return range;
}

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    if (length_squared(value) > 1.0e-12f) {
        return normalize(value);
    }
    return fallback;
}

void hash_bytes(Hasher& hasher, const void* data, usize size) {
    hasher.update(std::span<const u8>(static_cast<const u8*>(data), size));
}

} // namespace

const CookedMesh& unit_box_mesh() {
    static const CookedMesh mesh = [] {
        CookedMesh box;
        const Vec3 corners[8] = {
            {-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, 0.5f}, {-0.5f, -0.5f, 0.5f},
            {-0.5f, 0.5f, -0.5f},  {0.5f, 0.5f, -0.5f},  {0.5f, 0.5f, 0.5f},  {-0.5f, 0.5f, 0.5f},
        };
        struct Face {
            u32 indices[4];
            Vec3 normal;
            Vec2 uvs[4];
        };
        const Face faces[6] = {
            {{3, 2, 6, 7}, {0.0f, 0.0f, 1.0f}, {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
            {{1, 0, 4, 5}, {0.0f, 0.0f, -1.0f}, {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
            {{2, 1, 5, 6}, {1.0f, 0.0f, 0.0f}, {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
            {{0, 3, 7, 4}, {-1.0f, 0.0f, 0.0f}, {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
            {{7, 6, 5, 4}, {0.0f, 1.0f, 0.0f}, {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}},
            {{0, 1, 2, 3}, {0.0f, -1.0f, 0.0f}, {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}},
        };
        for (const Face& face : faces) {
            const u32 base = static_cast<u32>(box.vertices.size());
            for (u32 corner = 0; corner < 4; ++corner) {
                box.vertices.push_back(
                    make_vertex(corners[face.indices[corner]], face.normal, face.uvs[corner]));
            }
            box.indices.insert(box.indices.end(), {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
        }
        box.submeshes.push_back({0, static_cast<u32>(box.indices.size()), 0, 0});
        box.bounds_min = Vec3{-0.5f, -0.5f, -0.5f};
        box.bounds_max = Vec3{0.5f, 0.5f, 0.5f};
        return box;
    }();
    return mesh;
}

// Exact attribute key: every field is appended by value, so padding bytes never
// take part in the comparison. Welding only collapses vertices that are truly
// identical in all channels, which keeps normals/UVs/seams intact.
void append_key_field(std::string& key, const void* data, usize size) {
    key.append(static_cast<const char*>(data), size);
}

void append_vertex_key(std::string& key, const MeshVertex& vertex) {
    append_key_field(key, &vertex.position, sizeof(vertex.position));
    append_key_field(key, &vertex.normal, sizeof(vertex.normal));
    append_key_field(key, &vertex.tangent, sizeof(vertex.tangent));
    append_key_field(key, &vertex.uv, sizeof(vertex.uv));
    append_key_field(key, &vertex.joints, sizeof(vertex.joints));
    append_key_field(key, &vertex.weights, sizeof(vertex.weights));
}

bool merge_meshes(std::span<const MeshMergeItem> items, CookedMesh& out, Hash128& content_hash,
                  MeshMergeStats* stats, std::string* error, const MeshMergeOptions& options) {
    out = CookedMesh{};
    content_hash = Hash128{};
    if (items.empty()) {
        set_error(error, "mesh merge has no sources");
        return false;
    }
    for (const MeshMergeItem& item : items) {
        if (item.mesh == nullptr || !item.mesh->valid()) {
            set_error(error, "mesh merge source is missing or invalid");
            return false;
        }
        if (!lod_zero_range(*item.mesh).valid) {
            set_error(error, "mesh merge source has an invalid LOD0 range");
            return false;
        }
        for (const f32 value : item.transform.m) {
            if (!std::isfinite(value)) {
                set_error(error, "mesh merge source transform is not finite");
                return false;
            }
        }
    }

    const bool weld = options.weld_vertices;
    const bool external_positions = static_cast<bool>(options.transform_positions);
    if (weld && external_positions) {
        set_error(error, "welding and an external position transform cannot be combined");
        return false;
    }
    Hasher hasher;
    // Separate domains: products whose bytes came from different transforms must
    // not share a content address.
    const std::string_view hash_domain = external_positions
                                             ? "whale.mesh-merge.v2-gpu-positions"
                                             : (weld ? "whale.mesh-merge.v2-weld" : "whale.mesh-merge.v1");
    hasher.update(hash_domain);

    usize vertex_total = 0;
    usize index_total = 0;
    for (const MeshMergeItem& item : items) {
        const LodZeroRange range = lod_zero_range(*item.mesh);
        vertex_total += range.vertex_count;
        index_total += range.index_count;
    }
    out.vertices.reserve(vertex_total);
    out.indices.reserve(index_total);
    // remap is indexed by the global source-vertex ordinal; on the v1 path it is
    // the identity. This keeps index rewriting identical for both paths.
    std::vector<u32> remap;
    remap.reserve(vertex_total);
    std::unordered_map<std::string, u32> welded;
    if (weld) {
        welded.reserve(vertex_total);
    }
    bool bounds_valid = false;
    usize source_base = 0;
    std::vector<f32> external_position_input;
    std::vector<u32> external_sources;
    std::vector<Mat4> external_transforms;
    if (external_positions) {
        external_position_input.reserve(vertex_total * 4u);
        external_sources.reserve(vertex_total);
        external_transforms.reserve(items.size());
    }

    for (const MeshMergeItem& item : items) {
        const LodZeroRange range = lod_zero_range(*item.mesh);
        // Length-prefix the strings: without it ("x", "group") and ("xgroup", "") would hash the
        // same bytes even though they describe different sources.
        hasher.update_u64(static_cast<u64>(item.identity.size()));
        hasher.update(item.identity);
        hasher.update_u64(static_cast<u64>(item.material.size()));
        hasher.update(item.material);
        hash_bytes(hasher, item.transform.m, sizeof(item.transform.m));
        const bool remap_uv = item.uv_rect.x != 0.0f || item.uv_rect.y != 0.0f || item.uv_rect.z != 1.0f ||
                              item.uv_rect.w != 1.0f;
        if (remap_uv) {
            hash_bytes(hasher, &item.uv_rect, sizeof(item.uv_rect));
        }

        if (external_positions) {
            external_transforms.push_back(item.transform);
        }
        const Mat4 inverse = item.transform.inverse();
        bool invertible = true;
        for (const f32 value : inverse.m) {
            if (!std::isfinite(value)) {
                invertible = false;
                break;
            }
        }
        const Mat4 normal_matrix = inverse.transposed();
        if (out.vertices.size() > static_cast<usize>(std::numeric_limits<u32>::max()) - range.vertex_count) {
            set_error(error, "mesh merge vertex count exceeds 32-bit indices");
            out = CookedMesh{};
            return false;
        }
        for (usize offset = 0; offset < range.vertex_count; ++offset) {
            const MeshVertex& source = item.mesh->vertices[range.vertex_begin + offset];
            MeshVertex vertex = source;
            if (external_positions) {
                // The external accelerator applies the transform; keep the raw
                // source position for now and write the result back afterwards.
                vertex.position = source.position;
                external_position_input.push_back(source.position.x);
                external_position_input.push_back(source.position.y);
                external_position_input.push_back(source.position.z);
                external_position_input.push_back(1.0f);
                external_sources.push_back(static_cast<u32>(external_transforms.size()) - 1u);
            } else {
                vertex.position = item.transform.transform_point(source.position);
            }
            if (remap_uv) {
                vertex.uv = Vec2{item.uv_rect.x + source.uv.x * (item.uv_rect.z - item.uv_rect.x),
                                 item.uv_rect.y + source.uv.y * (item.uv_rect.w - item.uv_rect.y)};
            }
            if (invertible) {
                vertex.normal = safe_normalize(
                    normal_matrix.transform_direction(source.normal),
                    safe_normalize(item.transform.transform_direction(source.normal), Vec3::unit_y()));
                const Vec3 tangent = normal_matrix.transform_direction(source.tangent.xyz());
                const Vec3 transformed_tangent = safe_normalize(
                    tangent,
                    safe_normalize(item.transform.transform_direction(source.tangent.xyz()), Vec3::unit_x()));
                vertex.tangent = Vec4{transformed_tangent.x, transformed_tangent.y, transformed_tangent.z,
                                      source.tangent.w};
            } else {
                vertex.normal =
                    safe_normalize(item.transform.transform_direction(source.normal), Vec3::unit_y());
            }
            u32 output_index = static_cast<u32>(out.vertices.size());
            if (weld) {
                std::string key;
                key.reserve(80u);
                append_vertex_key(key, vertex);
                const auto [found, inserted] = welded.emplace(std::move(key), output_index);
                if (!inserted) {
                    // Duplicate: keep the first occurrence and do not emit, hash
                    // or extend bounds a second time.
                    remap.push_back(found->second);
                    continue;
                }
            }
            out.vertices.push_back(vertex);
            remap.push_back(output_index);
            if (!bounds_valid) {
                out.bounds_min = vertex.position;
                out.bounds_max = vertex.position;
                bounds_valid = true;
            } else {
                out.bounds_min.x = std::min(out.bounds_min.x, vertex.position.x);
                out.bounds_min.y = std::min(out.bounds_min.y, vertex.position.y);
                out.bounds_min.z = std::min(out.bounds_min.z, vertex.position.z);
                out.bounds_max.x = std::max(out.bounds_max.x, vertex.position.x);
                out.bounds_max.y = std::max(out.bounds_max.y, vertex.position.y);
                out.bounds_max.z = std::max(out.bounds_max.z, vertex.position.z);
            }
            // Hash the fields explicitly: hashing sizeof(MeshVertex) would include any
            // indeterminate padding and make equal meshes hash differently.
            if (!external_positions) {
                hash_bytes(hasher, &vertex.position, sizeof(vertex.position));
                hash_bytes(hasher, &vertex.normal, sizeof(vertex.normal));
                hash_bytes(hasher, &vertex.tangent, sizeof(vertex.tangent));
                hash_bytes(hasher, &vertex.uv, sizeof(vertex.uv));
                hash_bytes(hasher, &vertex.joints, sizeof(vertex.joints));
                hash_bytes(hasher, &vertex.weights, sizeof(vertex.weights));
            }
        }
        for (usize offset = 0; offset < range.index_count; ++offset) {
            const u32 source_index = item.mesh->indices[range.index_begin + offset];
            if (source_index < range.vertex_begin ||
                source_index >= range.vertex_begin + range.vertex_count) {
                set_error(error, "mesh merge LOD0 index is out of range");
                out = CookedMesh{};
                return false;
            }
            const usize source_ordinal = source_base + (source_index - static_cast<u32>(range.vertex_begin));
            const u32 merged = remap[source_ordinal];
            out.indices.push_back(merged);
            hash_bytes(hasher, &merged, sizeof(merged));
        }
        source_base += range.vertex_count;
    }
    if (external_positions) {
        options.transform_positions(external_position_input.data(),
                                    static_cast<u32>(external_position_input.size() / 4u),
                                    external_sources.data(), external_transforms.data(),
                                    static_cast<u32>(external_transforms.size()));
        for (usize index = 0; index < out.vertices.size(); ++index) {
            MeshVertex& vertex = out.vertices[index];
            vertex.position =
                Vec3{external_position_input[index * 4u], external_position_input[index * 4u + 1u],
                     external_position_input[index * 4u + 2u]};
            hash_bytes(hasher, &vertex.position, sizeof(vertex.position));
            hash_bytes(hasher, &vertex.normal, sizeof(vertex.normal));
            hash_bytes(hasher, &vertex.tangent, sizeof(vertex.tangent));
            hash_bytes(hasher, &vertex.uv, sizeof(vertex.uv));
            hash_bytes(hasher, &vertex.joints, sizeof(vertex.joints));
            hash_bytes(hasher, &vertex.weights, sizeof(vertex.weights));
        }
        bounds_valid = !out.vertices.empty();
        if (bounds_valid) {
            out.bounds_min = out.vertices.front().position;
            out.bounds_max = out.vertices.front().position;
            for (const MeshVertex& vertex : out.vertices) {
                out.bounds_min.x = std::min(out.bounds_min.x, vertex.position.x);
                out.bounds_min.y = std::min(out.bounds_min.y, vertex.position.y);
                out.bounds_min.z = std::min(out.bounds_min.z, vertex.position.z);
                out.bounds_max.x = std::max(out.bounds_max.x, vertex.position.x);
                out.bounds_max.y = std::max(out.bounds_max.y, vertex.position.y);
                out.bounds_max.z = std::max(out.bounds_max.z, vertex.position.z);
            }
        }
    }
    if (!bounds_valid || out.vertices.empty() || out.indices.empty()) {
        set_error(error, "mesh merge produced no geometry");
        out = CookedMesh{};
        return false;
    }

    out.flags = kCookedMeshFlagsHlodProxy;
    out.submeshes.push_back({0, static_cast<u32>(out.indices.size()), 0, 0});
    content_hash = hasher.finish();

    if (stats != nullptr) {
        stats->source_count = items.size();
        stats->vertices = out.vertices.size();
        stats->indices = out.indices.size();
        stats->triangles = out.indices.size() / 3u;
        stats->welded_vertices = vertex_total - out.vertices.size();
    }
    return true;
}

} // namespace whale::asset
