#include "whale/renderer/AssetStreamer.h"

namespace whale::renderer {

UploadCandidate cooked_mesh_candidate(const asset::AssetId& id, u32 revision,
                                      const asset::CookedMesh& mesh) {
    UploadCandidate candidate;
    candidate.id = id;
    candidate.revision = revision;
    candidate.usable = mesh.valid();
    // Payload, not bookkeeping: the vertex stream, the index stream and one record per submesh. A cooked mesh
    // that failed validation reports zero bytes so an unusable id never inflates the budget.
    if (candidate.usable) {
        candidate.byte_size = static_cast<u64>(mesh.vertices.size()) * sizeof(asset::MeshVertex) +
                              static_cast<u64>(mesh.indices.size()) * sizeof(u32) +
                              static_cast<u64>(mesh.submeshes.size()) * sizeof(asset::CookedSubmesh);
    }
    return candidate;
}

} // namespace whale::renderer
