#pragma once

#include "whale/math/Vec.h"
#include "whale/navigation/NavMesh.h"

#include <string>
#include <vector>

namespace ai_test {

using whale::Vec3;

struct MeshData {
    std::vector<Vec3> positions;
    std::vector<whale::u32> indices;

    void triangle(const Vec3& a, const Vec3& b, const Vec3& c) {
        const auto base = static_cast<whale::u32>(positions.size());
        positions.push_back(a);
        positions.push_back(b);
        positions.push_back(c);
        indices.push_back(base);
        indices.push_back(base + 1u);
        indices.push_back(base + 2u);
    }

    // a, b, c, d run clockwise when viewed from above; the split preserves the
    // upward-facing winding Recast expects for walkable ground.
    void quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
        triangle(a, c, b);
        triangle(a, d, c);
    }
};

inline MeshData make_ground(whale::f32 half_extent) {
    MeshData mesh;
    const whale::f32 x0 = -half_extent;
    const whale::f32 x1 = half_extent;
    const whale::f32 z0 = -half_extent;
    const whale::f32 z1 = half_extent;
    mesh.quad({x0, 0.0f, z0}, {x1, 0.0f, z0}, {x1, 0.0f, z1}, {x0, 0.0f, z1});
    return mesh;
}

inline whale::navigation::NavMeshBuildSettings test_settings() {
    whale::navigation::NavMeshBuildSettings settings;
    settings.cell_size = 0.3f;
    settings.cell_height = 0.2f;
    settings.agent_radius = 0.4f;
    settings.agent_height = 1.8f;
    settings.agent_max_climb = 0.4f;
    settings.agent_max_slope_deg = 45.0f;
    return settings;
}

inline whale::navigation::NavMesh build_ground_navmesh(whale::f32 half_extent = 20.0f) {
    const MeshData mesh = make_ground(half_extent);
    std::string error;
    whale::navigation::NavMesh navmesh =
        whale::navigation::NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    return navmesh;
}

} // namespace ai_test
