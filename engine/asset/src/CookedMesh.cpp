#include "whale/asset/CookedMesh.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <type_traits>

namespace whale::asset {
namespace {

constexpr u64 kSectionAlignment = 16;
constexpr u64 kMaxCookedMeshBytes = 512ull * 1024ull * 1024ull;

static_assert(std::is_trivially_copyable_v<CookedMeshHeader>);
static_assert(std::is_trivially_copyable_v<CookedSubmesh>);
static_assert(std::is_trivially_copyable_v<CookedMeshLod>);
static_assert(std::is_trivially_copyable_v<CookedMeshlet>);

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

[[nodiscard]] bool range_ok(u64 offset, u64 count, u64 element_size, u64 size) {
    if (offset > size) {
        return false;
    }
    const u64 available = size - offset;
    if (element_size != 0 && count > available / element_size) {
        return false;
    }
    return true;
}

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(const MeshVertex& vertex) {
    return finite(vertex.position) && finite(vertex.normal) && std::isfinite(vertex.uv.x) &&
           std::isfinite(vertex.uv.y) && std::isfinite(vertex.tangent.x) && std::isfinite(vertex.tangent.y) &&
           std::isfinite(vertex.tangent.z) && std::isfinite(vertex.tangent.w) &&
           std::isfinite(vertex.joints.x) && std::isfinite(vertex.joints.y) &&
           std::isfinite(vertex.joints.z) && std::isfinite(vertex.joints.w) &&
           std::isfinite(vertex.weights.x) && std::isfinite(vertex.weights.y) &&
           std::isfinite(vertex.weights.z) && std::isfinite(vertex.weights.w);
}

[[nodiscard]] Hash128 payload_hash(std::span<const u8> bytes) {
    constexpr usize hash_offset = offsetof(CookedMeshHeader, payload_hash_hi);
    constexpr usize hash_size = sizeof(u64) * 2;
    const u8 zeros[hash_size] = {};
    Hasher hasher;
    hasher.update(bytes.first(hash_offset));
    hasher.update(std::span<const u8>(zeros, hash_size));
    hasher.update(bytes.subspan(hash_offset + hash_size));
    return hasher.finish();
}

[[nodiscard]] bool close(f32 a, f32 b) {
    const f32 scale = std::max({1.0f, std::fabs(a), std::fabs(b)});
    return std::fabs(a - b) <= scale * 1.0e-4f;
}

} // namespace

std::vector<u8> encode_cooked_mesh(const CookedMesh& mesh) {
    // Every v2 image carries a LOD table. A caller that builds a single-level
    // mesh by hand gets an implicit LOD0 rather than an unparseable file.
    std::vector<CookedMeshLod> lods = mesh.lods;
    if (lods.empty()) {
        CookedMeshLod lod0;
        lod0.vertex_count = static_cast<u32>(mesh.vertices.size());
        lod0.index_count = static_cast<u32>(mesh.indices.size());
        lod0.submesh_count = static_cast<u32>(mesh.submeshes.size());
        lods.push_back(lod0);
    }

    CookedMeshHeader header;
    header = {}; // padding must never depend on stack contents
    header.magic = kCookedMeshMagic;
    header.major = kCookedMeshMajor;
    header.minor = kCookedMeshMinor;
    header.header_size = kCookedMeshHeaderSize;
    header.vertex_layout = kCookedVertexLayout;
    header.vertex_stride = kCookedVertexStride;
    header.flags = mesh.flags;
    header.vertex_count = static_cast<u32>(mesh.vertices.size());
    header.index_count = static_cast<u32>(mesh.indices.size());
    header.submesh_count = static_cast<u32>(mesh.submeshes.size());
    header.meshlet_count = static_cast<u32>(mesh.meshlets.size());
    header.meshlet_vertex_count = static_cast<u32>(mesh.meshlet_vertices.size());
    header.meshlet_triangle_count = static_cast<u32>(mesh.meshlet_triangles.size());
    header.lod_count = static_cast<u32>(lods.size());
    header.bounds_min = {mesh.bounds_min.x, mesh.bounds_min.y, mesh.bounds_min.z};
    header.bounds_max = {mesh.bounds_max.x, mesh.bounds_max.y, mesh.bounds_max.z};

    u64 offset = kCookedMeshHeaderSize;
    header.submesh_offset = align_up(offset, kSectionAlignment);
    offset = header.submesh_offset + static_cast<u64>(mesh.submeshes.size()) * sizeof(CookedSubmesh);

    header.lod_offset = align_up(offset, kSectionAlignment);
    offset = header.lod_offset + static_cast<u64>(lods.size()) * sizeof(CookedMeshLod);

    header.vertex_offset = align_up(offset, kSectionAlignment);
    offset = header.vertex_offset + static_cast<u64>(mesh.vertices.size()) * sizeof(MeshVertex);

    header.index_offset = align_up(offset, kSectionAlignment);
    offset = header.index_offset + static_cast<u64>(mesh.indices.size()) * sizeof(u32);

    header.meshlet_offset = align_up(offset, kSectionAlignment);
    offset = header.meshlet_offset + static_cast<u64>(mesh.meshlets.size()) * sizeof(CookedMeshlet);

    header.meshlet_vertex_offset = align_up(offset, kSectionAlignment);
    offset = header.meshlet_vertex_offset + static_cast<u64>(mesh.meshlet_vertices.size()) * sizeof(u32);

    header.meshlet_triangle_offset = align_up(offset, kSectionAlignment);
    offset = header.meshlet_triangle_offset + mesh.meshlet_triangles.size();

    header.file_size = offset;

    std::vector<u8> bytes(static_cast<usize>(offset), 0);
    auto write_at = [&](u64 at, const void* source, usize size) {
        std::memcpy(bytes.data() + static_cast<usize>(at), source, size);
    };

    if (!mesh.submeshes.empty()) {
        write_at(header.submesh_offset, mesh.submeshes.data(), mesh.submeshes.size() * sizeof(CookedSubmesh));
    }
    write_at(header.lod_offset, lods.data(), lods.size() * sizeof(CookedMeshLod));
    if (!mesh.vertices.empty()) {
        write_at(header.vertex_offset, mesh.vertices.data(), mesh.vertices.size() * sizeof(MeshVertex));
    }
    if (!mesh.indices.empty()) {
        write_at(header.index_offset, mesh.indices.data(), mesh.indices.size() * sizeof(u32));
    }
    if (!mesh.meshlets.empty()) {
        write_at(header.meshlet_offset, mesh.meshlets.data(), mesh.meshlets.size() * sizeof(CookedMeshlet));
    }
    if (!mesh.meshlet_vertices.empty()) {
        write_at(header.meshlet_vertex_offset, mesh.meshlet_vertices.data(),
                 mesh.meshlet_vertices.size() * sizeof(u32));
    }
    if (!mesh.meshlet_triangles.empty()) {
        write_at(header.meshlet_triangle_offset, mesh.meshlet_triangles.data(),
                 mesh.meshlet_triangles.size());
    }

    // Hash the header with the hash fields zeroed plus every section. The
    // header carries file_size and all offsets, so padding and layout are
    // covered as well.
    header.payload_hash_hi = 0;
    header.payload_hash_lo = 0;
    write_at(0, &header, sizeof(header));
    const Hash128 hash = payload_hash(bytes);
    header.payload_hash_hi = hash.hi;
    header.payload_hash_lo = hash.lo;
    write_at(0, &header, sizeof(header));

    return bytes;
}

bool parse_cooked_mesh(std::span<const u8> bytes, CookedMesh& mesh, std::string* error) {
    mesh = CookedMesh{};

    if (bytes.size() < sizeof(CookedMeshHeader)) {
        set_error(error, "cooked mesh is smaller than its header");
        return false;
    }
    if (static_cast<u64>(bytes.size()) > kMaxCookedMeshBytes) {
        set_error(error, "cooked mesh exceeds the size budget");
        return false;
    }

    CookedMeshHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));

    if (header.magic != kCookedMeshMagic) {
        set_error(error, "cooked mesh magic mismatch");
        return false;
    }
    if (header.major != kCookedMeshMajor) {
        set_error(error, "unsupported cooked mesh major version " + std::to_string(header.major));
        return false;
    }
    if (header.minor > kCookedMeshMinor) {
        set_error(error, "unsupported cooked mesh minor version " + std::to_string(header.minor));
        return false;
    }
    if (header.header_size != kCookedMeshHeaderSize) {
        set_error(error, "cooked mesh header size mismatch");
        return false;
    }
    if (header.vertex_layout != kCookedVertexLayout || header.vertex_stride != kCookedVertexStride) {
        set_error(error, "unsupported cooked mesh vertex layout");
        return false;
    }
    if (header.file_size != bytes.size()) {
        set_error(error, "cooked mesh file size mismatch");
        return false;
    }
    if (header.vertex_count == 0 || header.index_count == 0 || header.submesh_count == 0) {
        set_error(error, "cooked mesh has no geometry");
        return false;
    }
    if (header.index_count % 3 != 0) {
        set_error(error, "cooked mesh index count is not a triangle multiple");
        return false;
    }
    u64 previous_end = kCookedMeshHeaderSize;
    const auto section = [&](u64 offset, u64 count, u64 element_size, const char* name) -> bool {
        if (offset % kSectionAlignment != 0 || offset < kCookedMeshHeaderSize) {
            set_error(error, std::string("cooked mesh ") + name + " offset is invalid");
            return false;
        }
        if (offset < previous_end) {
            set_error(error, std::string("cooked mesh ") + name + " section is out of order or overlaps");
            return false;
        }
        if (!range_ok(offset, count, element_size, header.file_size)) {
            set_error(error, std::string("cooked mesh ") + name + " section is truncated");
            return false;
        }
        const u64 end = offset + count * element_size;
        if (end < offset || end > header.file_size) {
            set_error(error, std::string("cooked mesh ") + name + " section overflows");
            return false;
        }
        previous_end = end;
        return true;
    };

    if (header.lod_count == 0 || header.lod_count > kCookedMeshMaxLods) {
        set_error(error, "cooked mesh LOD count is out of range");
        return false;
    }
    if (!section(header.submesh_offset, header.submesh_count, sizeof(CookedSubmesh), "submesh") ||
        !section(header.lod_offset, header.lod_count, sizeof(CookedMeshLod), "lod") ||
        !section(header.vertex_offset, header.vertex_count, sizeof(MeshVertex), "vertex") ||
        !section(header.index_offset, header.index_count, sizeof(u32), "index")) {
        return false;
    }
    if (header.meshlet_count != 0 &&
        !section(header.meshlet_offset, header.meshlet_count, sizeof(CookedMeshlet), "meshlet")) {
        return false;
    }
    if (header.meshlet_vertex_count != 0 &&
        !section(header.meshlet_vertex_offset, header.meshlet_vertex_count, sizeof(u32), "meshlet vertex")) {
        return false;
    }
    if (header.meshlet_triangle_count != 0 &&
        !section(header.meshlet_triangle_offset, header.meshlet_triangle_count, 1, "meshlet triangle")) {
        return false;
    }

    const Hash128 stored{header.payload_hash_hi, header.payload_hash_lo};
    if (payload_hash(bytes) != stored) {
        set_error(error, "cooked mesh payload hash mismatch");
        return false;
    }

    mesh.version_major = header.major;
    mesh.version_minor = header.minor;
    mesh.flags = header.flags;
    mesh.bounds_min = {header.bounds_min[0], header.bounds_min[1], header.bounds_min[2]};
    mesh.bounds_max = {header.bounds_max[0], header.bounds_max[1], header.bounds_max[2]};
    if (!finite(mesh.bounds_min) || !finite(mesh.bounds_max) || mesh.bounds_min.x > mesh.bounds_max.x ||
        mesh.bounds_min.y > mesh.bounds_max.y || mesh.bounds_min.z > mesh.bounds_max.z) {
        set_error(error, "cooked mesh bounds are invalid");
        return false;
    }

    mesh.submeshes.resize(header.submesh_count);
    std::memcpy(mesh.submeshes.data(), bytes.data() + header.submesh_offset,
                mesh.submeshes.size() * sizeof(CookedSubmesh));

    mesh.lods.resize(header.lod_count);
    std::memcpy(mesh.lods.data(), bytes.data() + header.lod_offset,
                mesh.lods.size() * sizeof(CookedMeshLod));

    mesh.vertices.resize(header.vertex_count);
    std::memcpy(mesh.vertices.data(), bytes.data() + header.vertex_offset,
                mesh.vertices.size() * sizeof(MeshVertex));

    mesh.indices.resize(header.index_count);
    std::memcpy(mesh.indices.data(), bytes.data() + header.index_offset, mesh.indices.size() * sizeof(u32));

    for (const MeshVertex& vertex : mesh.vertices) {
        if (!finite(vertex)) {
            set_error(error, "cooked mesh contains a non-finite vertex");
            return false;
        }
    }
    for (const u32 index : mesh.indices) {
        if (index >= mesh.vertices.size()) {
            set_error(error, "cooked mesh index is out of range");
            return false;
        }
    }
    for (const CookedSubmesh& submesh : mesh.submeshes) {
        if (submesh.first_index > mesh.indices.size() ||
            submesh.index_count > mesh.indices.size() - submesh.first_index || submesh.index_count % 3 != 0) {
            set_error(error, "cooked mesh submesh range is invalid");
            return false;
        }
    }

    // LOD table: levels tile the arrays from zero, are ordered coarse-to-fine,
    // never overlap, and each level only references its own vertices. For a
    // single-level mesh this means LOD0 spans the whole file.
    const CookedMeshLod& lod0 = mesh.lods.front();
    if (lod0.first_vertex != 0 || lod0.first_index != 0 || lod0.first_submesh != 0 ||
        lod0.screen_size != 1.0f || lod0.geometric_error != 0.0f) {
        set_error(error, "cooked mesh LOD0 does not start at the first range");
        return false;
    }
    for (usize level = 0; level < mesh.lods.size(); ++level) {
        const CookedMeshLod& lod = mesh.lods[level];
        if (lod.vertex_count == 0 || lod.index_count == 0 || lod.submesh_count == 0 ||
            lod.index_count % 3 != 0 || !std::isfinite(lod.screen_size) ||
            !std::isfinite(lod.geometric_error) || lod.screen_size <= 0.0f || lod.screen_size > 1.0f ||
            lod.geometric_error < 0.0f) {
            set_error(error, "cooked mesh LOD record is invalid");
            return false;
        }
        if (lod.first_vertex > mesh.vertices.size() ||
            lod.vertex_count > mesh.vertices.size() - lod.first_vertex || lod.first_index > mesh.indices.size() ||
            lod.index_count > mesh.indices.size() - lod.first_index ||
            lod.first_submesh > mesh.submeshes.size() ||
            lod.submesh_count > mesh.submeshes.size() - lod.first_submesh) {
            set_error(error, "cooked mesh LOD range is truncated");
            return false;
        }
        if (level != 0) {
            const CookedMeshLod& previous = mesh.lods[level - 1];
            if (lod.first_vertex != previous.first_vertex + previous.vertex_count ||
                lod.first_index != previous.first_index + previous.index_count ||
                lod.first_submesh != previous.first_submesh + previous.submesh_count ||
                lod.vertex_count > previous.vertex_count || lod.index_count > previous.index_count ||
                !(lod.screen_size < previous.screen_size) || lod.geometric_error < previous.geometric_error) {
                set_error(error, "cooked mesh LOD chain is not contiguous and monotonic");
                return false;
            }
        }
        for (u32 offset = 0; offset < lod.index_count; ++offset) {
            const u32 index = mesh.indices[lod.first_index + offset];
            if (index < lod.first_vertex || index >= lod.first_vertex + lod.vertex_count) {
                set_error(error, "cooked mesh LOD index leaves its own vertex range");
                return false;
            }
        }
        for (u32 offset = 0; offset < lod.submesh_count; ++offset) {
            const CookedSubmesh& submesh = mesh.submeshes[lod.first_submesh + offset];
            if (submesh.first_index < lod.first_index ||
                submesh.index_count > lod.index_count - (submesh.first_index - lod.first_index)) {
                set_error(error, "cooked mesh LOD submesh leaves its index range");
                return false;
            }
        }
    }
    // No stray tail: the coarsest level must end at the end of every array.
    const CookedMeshLod& last = mesh.lods.back();
    if (mesh.vertices.size() - last.first_vertex != last.vertex_count ||
        mesh.indices.size() - last.first_index != last.index_count ||
        mesh.submeshes.size() - last.first_submesh != last.submesh_count) {
        set_error(error, "cooked mesh LOD chain does not cover its arrays");
        return false;
    }

    Vec3 computed_min = mesh.vertices.front().position;
    Vec3 computed_max = mesh.vertices.front().position;
    for (const MeshVertex& vertex : mesh.vertices) {
        computed_min = {std::min(computed_min.x, vertex.position.x),
                        std::min(computed_min.y, vertex.position.y),
                        std::min(computed_min.z, vertex.position.z)};
        computed_max = {std::max(computed_max.x, vertex.position.x),
                        std::max(computed_max.y, vertex.position.y),
                        std::max(computed_max.z, vertex.position.z)};
    }
    if (!close(computed_min.x, mesh.bounds_min.x) || !close(computed_min.y, mesh.bounds_min.y) ||
        !close(computed_min.z, mesh.bounds_min.z) || !close(computed_max.x, mesh.bounds_max.x) ||
        !close(computed_max.y, mesh.bounds_max.y) || !close(computed_max.z, mesh.bounds_max.z)) {
        set_error(error, "cooked mesh bounds do not match its vertices");
        return false;
    }

    const bool expects_meshlets = (header.flags & kCookedMeshFlagsMeshlets) != 0;
    if (expects_meshlets && header.meshlet_count == 0) {
        set_error(error, "cooked mesh declares meshlets but contains none");
        return false;
    }
    if (header.meshlet_count != 0) {
        mesh.meshlets.resize(header.meshlet_count);
        std::memcpy(mesh.meshlets.data(), bytes.data() + header.meshlet_offset,
                    mesh.meshlets.size() * sizeof(CookedMeshlet));

        mesh.meshlet_vertices.resize(header.meshlet_vertex_count);
        if (!mesh.meshlet_vertices.empty()) {
            std::memcpy(mesh.meshlet_vertices.data(), bytes.data() + header.meshlet_vertex_offset,
                        mesh.meshlet_vertices.size() * sizeof(u32));
        }

        mesh.meshlet_triangles.resize(header.meshlet_triangle_count);
        if (!mesh.meshlet_triangles.empty()) {
            std::memcpy(mesh.meshlet_triangles.data(), bytes.data() + header.meshlet_triangle_offset,
                        mesh.meshlet_triangles.size());
        }

        for (const CookedMeshlet& meshlet : mesh.meshlets) {
            if (meshlet.vertex_offset > mesh.meshlet_vertices.size() ||
                meshlet.vertex_count > mesh.meshlet_vertices.size() - meshlet.vertex_offset ||
                meshlet.triangle_offset > mesh.meshlet_triangles.size() ||
                meshlet.triangle_count > mesh.meshlet_triangles.size() - meshlet.triangle_offset ||
                meshlet.triangle_count % 3 != 0 || !std::isfinite(meshlet.bounds_radius) ||
                !std::isfinite(meshlet.bounds_center[0]) || !std::isfinite(meshlet.bounds_center[1]) ||
                !std::isfinite(meshlet.bounds_center[2])) {
                set_error(error, "cooked meshlet range is invalid");
                return false;
            }
            for (u32 index = meshlet.vertex_offset; index < meshlet.vertex_offset + meshlet.vertex_count;
                 ++index) {
                if (mesh.meshlet_vertices[index] >= mesh.vertices.size()) {
                    set_error(error, "cooked meshlet vertex is out of range");
                    return false;
                }
            }
            for (u32 triangle = meshlet.triangle_offset;
                 triangle < meshlet.triangle_offset + meshlet.triangle_count; ++triangle) {
                if (mesh.meshlet_triangles[triangle] >= meshlet.vertex_count) {
                    set_error(error, "cooked meshlet micro-index is out of range");
                    return false;
                }
            }
        }
    }

    return true;
}

const CookedMeshLod& CookedMesh::lod(u32 index) const {
    static const CookedMeshLod kEmpty{};
    return index < lods.size() ? lods[index] : kEmpty;
}

u32 CookedMesh::triangle_count(u32 lod_index) const {
    const CookedMeshLod& level = lod(lod_index);
    return level.index_count / 3;
}

bool load_cooked_mesh(const std::filesystem::path& path, CookedMesh& mesh, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open cooked mesh " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size cooked mesh " + path.string());
        return false;
    }
    if (static_cast<u64>(size) > kMaxCookedMeshBytes) {
        set_error(error, "cooked mesh exceeds the size budget " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read cooked mesh " + path.string());
            return false;
        }
    }
    return parse_cooked_mesh(bytes, mesh, error);
}

} // namespace whale::asset
