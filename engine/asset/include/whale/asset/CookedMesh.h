#pragma once

#include "whale/asset/CookedFormat.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Hash.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// Graphics-independent cooked mesh record. Vertices use the same 80-byte
// layout as renderer::MeshVertex; the renderer can upload this directly once
// AssetUpload lands. Meshlets are stored but intentionally not consumed yet.
//
// v2 carries an LOD chain in `lods`. LOD0 starts at the first vertex/index/
// submesh; higher levels append their own non-overlapping ranges, and the last
// level ends at the end of every array. Encoders always emit at least one
// record, and parsers reject non-contiguous or non-monotonic chains.
struct CookedMesh {
    u16 version_major = kCookedMeshMajor;
    u16 version_minor = kCookedMeshMinor;
    u32 flags = 0;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    std::vector<MeshVertex> vertices;
    std::vector<u32> indices;
    std::vector<CookedSubmesh> submeshes;
    std::vector<CookedMeshLod> lods;
    std::vector<CookedMeshlet> meshlets;
    std::vector<u32> meshlet_vertices;
    std::vector<u8> meshlet_triangles;
    // In-memory hint from the importer, not part of the .kmesh bytes. The
    // Strata builder writes a page skin stream only when this is set, so a
    // static mesh's .kstrata product stays byte-identical across this change.
    bool skinned = false;

    [[nodiscard]] bool valid() const { return !vertices.empty() && !indices.empty() && !submeshes.empty(); }
    [[nodiscard]] bool has_meshlets() const {
        return (flags & kCookedMeshFlagsMeshlets) != 0 && !meshlets.empty();
    }
    [[nodiscard]] bool has_lods() const { return !lods.empty(); }
    [[nodiscard]] bool is_hlod_proxy() const { return (flags & kCookedMeshFlagsHlodProxy) != 0; }

    // Convenience accessor for tooling and tests. Returns a zeroed record when
    // `index` is out of range so callers must not use it as a validity check.
    [[nodiscard]] const CookedMeshLod& lod(u32 index) const;
    [[nodiscard]] u32 triangle_count(u32 lod_index) const;
};

// Serializes a cooked mesh to the .kmesh byte layout. The output is
// deterministic: zero padding, fixed section order, and a payload hash that
// covers the header (with the hash field zeroed) and every section.
[[nodiscard]] std::vector<u8> encode_cooked_mesh(const CookedMesh& mesh);

// Parses and validates a .kmesh image. Rejects unknown majors, bad magic,
// truncated sections, mismatched strides, non-finite bounds, submesh ranges
// outside the index buffer, and out-of-range indices.
[[nodiscard]] bool parse_cooked_mesh(std::span<const u8> bytes, CookedMesh& mesh,
                                     std::string* error = nullptr);
[[nodiscard]] bool load_cooked_mesh(const std::filesystem::path& path, CookedMesh& mesh,
                                    std::string* error = nullptr);

} // namespace whale::asset
