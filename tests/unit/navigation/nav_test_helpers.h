// Shared fixtures for the navigation tests. Extracted so the robustness cases can build the same
// courtyard and jump worlds as the behavioural tests instead of duplicating a triangle soup builder.
#pragma once

#include "whale/navigation/NavMesh.h"
#include "whale/navigation/NavMeshTypes.h"

#include <cstdio>
#include <span>
#include <string>
#include <vector>

// Header-only fixtures: every free function is `inline` so two test translation units can share them.
namespace nav_test {


using whale::Vec3;
using whale::navigation::NavMesh;
using whale::navigation::NavMeshBuildSettings;
using whale::navigation::NavOffMeshLink;
using whale::navigation::NavPath;
using whale::navigation::NavPathQuerySettings;
using whale::navigation::NavPathStatus;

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

    // a, b, c, d run around a planar face. The two triangles are wound so the
    // face normal points out of the order used by the helpers below.
    void quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
        triangle(a, c, b);
        triangle(a, d, c);
    }
};

inline void add_ground(MeshData& mesh, whale::f32 half_extent) {
    const whale::f32 x0 = -half_extent;
    const whale::f32 x1 = half_extent;
    const whale::f32 z0 = -half_extent;
    const whale::f32 z1 = half_extent;
    mesh.quad({x0, 0.0f, z0}, {x1, 0.0f, z0}, {x1, 0.0f, z1}, {x0, 0.0f, z1});
}

inline void add_ground_rect(MeshData& mesh, whale::f32 x0, whale::f32 x1, whale::f32 z0, whale::f32 z1, whale::f32 y) {
    mesh.quad({x0, y, z0}, {x1, y, z0}, {x1, y, z1}, {x0, y, z1});
}

inline void add_box(MeshData& mesh, const Vec3& min, const Vec3& max) {
    const whale::f32 x0 = min.x;
    const whale::f32 y0 = min.y;
    const whale::f32 z0 = min.z;
    const whale::f32 x1 = max.x;
    const whale::f32 y1 = max.y;
    const whale::f32 z1 = max.z;

    mesh.quad({x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}); // +Y
    mesh.quad({x0, y0, z0}, {x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}); // -Y
    mesh.quad({x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0}); // -Z
    mesh.quad({x1, y0, z1}, {x0, y0, z1}, {x0, y1, z1}, {x1, y1, z1}); // +Z
    mesh.quad({x0, y0, z1}, {x0, y0, z0}, {x0, y1, z0}, {x0, y1, z1}); // -X
    mesh.quad({x1, y0, z0}, {x1, y0, z1}, {x1, y1, z1}, {x1, y1, z0}); // +X
}

inline MeshData make_courtyard() {
    MeshData mesh;
    add_ground(mesh, 20.0f);
    // A wall through the middle of the courtyard. It is tall enough that the
    // top is a separate island and cannot shortcut the path.
    add_box(mesh, {-0.5f, -1.0f, -4.0f}, {0.5f, 3.0f, 4.0f});
    return mesh;
}

inline NavMeshBuildSettings test_settings() {
    NavMeshBuildSettings settings;
    settings.cell_size = 0.3f;
    settings.cell_height = 0.2f;
    settings.agent_radius = 0.4f;
    settings.agent_height = 1.8f;
    settings.agent_max_climb = 0.4f;
    settings.agent_max_slope_deg = 45.0f;
    return settings;
}

inline NavMeshBuildSettings tiled_test_settings() {
    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 8.0f;
    return settings;
}

inline MeshData make_large_ground() {
    MeshData mesh;
    add_ground(mesh, 12.0f);
    return mesh;
}

inline MeshData make_jump_world() {
    MeshData mesh;
    add_ground_rect(mesh, -3.0f, 3.0f, -8.0f, -2.0f, 0.0f);
    add_ground_rect(mesh, -3.0f, 3.0f, 2.0f, 8.0f, 3.0f);
    return mesh;
}

inline NavOffMeshLink jump_link(bool bidirectional = true) {
    NavOffMeshLink link;
    link.start = {0.0f, 0.0f, -3.0f};
    link.end = {0.0f, 3.0f, 3.0f};
    link.radius = 0.8f;
    link.bidirectional = bidirectional;
    link.type = whale::navigation::NavOffMeshType::Jump;
    return link;
}

inline NavMesh build_test_navmesh() {
    const MeshData mesh = make_courtyard();
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    if (!navmesh.valid()) {
        std::printf("    navmesh build failed: %s\n", error.c_str());
    }
    return navmesh;
}

inline void write_u32_le(whale::Array<whale::u8>& bytes, whale::usize offset, whale::u32 value) {
    bytes[offset] = static_cast<whale::u8>(value & 0xFFu);
    bytes[offset + 1] = static_cast<whale::u8>((value >> 8u) & 0xFFu);
    bytes[offset + 2] = static_cast<whale::u8>((value >> 16u) & 0xFFu);
    bytes[offset + 3] = static_cast<whale::u8>((value >> 24u) & 0xFFu);
}

inline bool segment_enters_wall(const Vec3& a, const Vec3& b) {
    // The wall occupies x in [-0.5, 0.5] and z in [-4, 4]. Sample the segment
    // in XZ so a shortcut through the obstacle is detected.
    constexpr int kSamples = 32;
    for (int sample = 0; sample <= kSamples; ++sample) {
        const whale::f32 t = static_cast<whale::f32>(sample) / static_cast<whale::f32>(kSamples);
        const Vec3 point = a + (b - a) * t;
        if (point.x > -0.45f && point.x < 0.45f && point.z > -3.95f && point.z < 3.95f && point.y < 2.9f) {
            return true;
        }
    }
    return false;
}


} // namespace nav_test
