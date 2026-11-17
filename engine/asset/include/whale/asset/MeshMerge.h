#pragma once

#include "whale/asset/CookedMesh.h"
#include "whale/asset/Hash.h"
#include "whale/math/Mat4.h"

#include <functional>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// One source of a merged mesh. The caller supplies the source mesh, the
// source-local -> world transform, and a stable identity for hashing. The
// identity must survive unload/reload and sibling churn: use a stable actor
// name or the product path plus transform, never a recycled entity handle or an
// unstable ordinal. Two different sets of meshes must not collide even when
// their triangles match.
struct MeshMergeItem {
    const CookedMesh* mesh = nullptr;
    Mat4 transform = Mat4::identity();
    std::string identity;
    std::string material;
    // v2: optional UV rect (u0, v0, u1, v1) from a texture atlas. The default
    // identity rect keeps v1 output byte-for-byte identical; a non-identity
    // rect remaps this source's UVs into its atlas footprint.
    Vec4 uv_rect{0.0f, 0.0f, 1.0f, 1.0f};
};

struct MeshMergeStats {
    usize source_count = 0;
    usize vertices = 0;
    usize indices = 0;
    usize triangles = 0;
    // Source vertices removed by opt-in welding; zero on the v1 path.
    usize welded_vertices = 0;
};

// v2 options. The default keeps the v1 merge byte-for-byte identical, including
// its content hash. Welding is conservative: two vertices collapse only when
// every attribute (position, normal, tangent, uv, joints, weights) is identical
// after transformation, so shading never changes. The first occurrence wins and
// emission order is preserved, making the result deterministic. Welded products
// use a separate hash domain and cannot collide with unwelded ones.
struct MeshMergeOptions {
    bool weld_vertices = false;
    // Optional position transform supplied by an external accelerator (e.g. a
    // GPU compute pass). Receives 4 floats per emitted vertex (xyz + padding),
    // the source-item index per vertex, and the per-item transforms. The
    // callback writes world-space xyz back in place. Setting it selects a
    // separate hash domain; leaving it empty keeps v1 byte-for-byte identical.
    using PositionTransform = std::function<void(f32*, u32, const u32*, const Mat4*, u32)>;
    PositionTransform transform_positions;
};

// Deterministic mesh merge. Items are consumed in the supplied order; the
// caller sorts them before calling. Positions, normals and tangents are
// transformed into world space, UVs and skin attributes are copied unchanged,
// and every triangle of every source is retained. The result has one submesh
// with material index 0: the material policy for a group proxy is one material
// per group, chosen by the caller, not one submesh per source material.
//
// The returned content hash covers the item identities, materials, transforms
// and every transformed vertex/index. Equal inputs in equal order produce the
// same hash and byte-identical mesh arrays.
[[nodiscard]] bool merge_meshes(std::span<const MeshMergeItem> items, CookedMesh& out, Hash128& content_hash,
                                MeshMergeStats* stats = nullptr, std::string* error = nullptr,
                                const MeshMergeOptions& options = {});

// Unit cube with a 1 m edge centred on the origin, clockwise winding matching
// the renderer's built-in fallback box. Callers use it for detail actors that
// have no cooked mesh, so a group merge does not silently drop their volume.
[[nodiscard]] const CookedMesh& unit_box_mesh();

} // namespace whale::asset
