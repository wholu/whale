#include "whale/asset/MeshAsset.h"

#include <string>

namespace whale::asset {

u64 MeshAsset::measured_bytes(u32 bytes_per_vertex, u32 bytes_per_index) const {
    return static_cast<u64>(vertex_count) * bytes_per_vertex +
           static_cast<u64>(index_count) * bytes_per_index;
}

bool MeshAsset::validate(std::string_view* error) {
    if (index_count == 0u || vertex_count == 0u) {
        if (error != nullptr) {
            *error = "mesh has no geometry";
        }
        return false;
    }
    for (const SubmeshAsset& submesh : submeshes) {
        // Overflow-safe: compare the far edge as a 64-bit value instead of `first + count`.
        if (static_cast<u64>(submesh.first_index) + submesh.index_count > index_count) {
            if (error != nullptr) {
                *error = "submesh range runs past the index buffer";
            }
            return false;
        }
        if (submesh.index_count % 3u != 0u) {
            if (error != nullptr) {
                *error = "submesh index count is not a triangle list";
            }
            return false;
        }
    }
    if (!bounds.is_valid()) {
        if (error != nullptr) {
            *error = "mesh bounds are empty";
        }
        return false;
    }
    return true;
}

bool MeshAsset::valid() const {
    return index_count != 0u && vertex_count != 0u && bounds.is_valid();
}

} // namespace whale::asset
