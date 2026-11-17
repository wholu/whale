#include "PbrMeshes.h"
#include "whale/renderer/SkinPalette.h"

#include "whale/math/Math.h"
#include "whale/renderer/PbrMath.h"

#include <algorithm>
#include <cmath>

namespace whale::pbr_sample {

whale::renderer::MeshVertex make_vertex(const whale::Vec3& position, const whale::Vec3& normal, const whale::Vec2& uv,
                                      const whale::Vec4& tangent) {
    return {position, normal, uv, tangent, {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
}

void build_chart_quad(std::vector<whale::renderer::MeshVertex>& vertices,
                      std::vector<whale::u32>& indices, whale::f32 size) {
    // Unit quad facing +Z (towards the chart camera), with a UV square for material sampling.
    const whale::f32 half = size * 0.5f;
    const whale::Vec3 normal{0.0f, 0.0f, 1.0f};
    const whale::Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    vertices.push_back(make_vertex({-half, -half, 0.0f}, normal, {0.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half, -half, 0.0f}, normal, {1.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half, half, 0.0f}, normal, {1.0f, 1.0f}, tangent));
    vertices.push_back(make_vertex({-half, half, 0.0f}, normal, {0.0f, 1.0f}, tangent));
    indices = {0, 1, 2, 0, 2, 3};
}

void build_uv_sphere(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
                     whale::u32 segments, whale::u32 rings) {
    for (whale::u32 ring = 0; ring <= rings; ++ring) {
        const whale::f32 v = static_cast<whale::f32>(ring) / static_cast<whale::f32>(rings);
        const whale::f32 phi = v * whale::renderer::pbr::kPi;
        for (whale::u32 segment = 0; segment <= segments; ++segment) {
            const whale::f32 u = static_cast<whale::f32>(segment) / static_cast<whale::f32>(segments);
            const whale::f32 theta = u * 2.0f * whale::renderer::pbr::kPi;
            const whale::f32 sin_phi = std::sin(phi);
            const whale::Vec3 normal{sin_phi * std::cos(theta), std::cos(phi), sin_phi * std::sin(theta)};
            const whale::Vec3 tangent{-std::sin(theta), 0.0f, std::cos(theta)};
            vertices.push_back(make_vertex(normal * 0.5f, normal, {u, v}, {tangent, 1.0f}));
        }
    }

    for (whale::u32 ring = 0; ring < rings; ++ring) {
        for (whale::u32 segment = 0; segment < segments; ++segment) {
            const whale::u32 a = ring * (segments + 1) + segment;
            const whale::u32 b = a + segments + 1;
            indices.push_back(a);
            indices.push_back(b);
            indices.push_back(a + 1);
            indices.push_back(a + 1);
            indices.push_back(b);
            indices.push_back(b + 1);
        }
    }
}

void build_plane(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
                 whale::f32 half_extent, whale::f32 tile_scale) {
    const whale::Vec3 normal{0.0f, 1.0f, 0.0f};
    const whale::Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    vertices.push_back(make_vertex({-half_extent, 0.0f, -half_extent}, normal, {0.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half_extent, 0.0f, -half_extent}, normal, {tile_scale, 0.0f}, tangent));
    vertices.push_back(
        make_vertex({half_extent, 0.0f, half_extent}, normal, {tile_scale, tile_scale}, tangent));
    vertices.push_back(make_vertex({-half_extent, 0.0f, half_extent}, normal, {0.0f, tile_scale}, tangent));
    indices = {0, 2, 3, 0, 1, 2};
}

void build_box(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
               whale::f32 half_extent) {
    const whale::f32 h = half_extent;
    struct Face {
        whale::Vec3 normal;
        whale::Vec3 corners[4];
    };
    const Face faces[6] = {
        {{0, 0, 1}, {{-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}}},
        {{0, 0, -1}, {{h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h}}},
        {{1, 0, 0}, {{h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h}}},
        {{-1, 0, 0}, {{-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h}}},
        {{0, 1, 0}, {{-h, h, h}, {h, h, h}, {h, h, -h}, {-h, h, -h}}},
        {{0, -1, 0}, {{-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {-h, -h, h}}},
    };
    for (const Face& face : faces) {
        const whale::u32 base = static_cast<whale::u32>(vertices.size());
        for (whale::u32 corner = 0; corner < 4; ++corner) {
            const whale::f32 u = (corner == 1 || corner == 2) ? 1.0f : 0.0f;
            const whale::f32 v = corner >= 2 ? 1.0f : 0.0f;
            vertices.push_back(make_vertex(face.corners[corner], face.normal, {u, v}, {1, 0, 0, 1}));
        }
        indices.insert(indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
}

// Deterministic A/B fixture: a grid of untextured quad cells in front of the camera. The same
// vertices feed renderer::Mesh (mesh GBuffer path) and the cooked Strata geometry pages
// (visibility GBuffer path), so both captures describe exactly the same triangles. Flat per-cell
// normals give the lighting pass a visible gradient without any texture dependency.
//
// `skinned` assigns a two-bone blend across X. Both bones are pure translations, so the mesh
// path's `mat3(skin) * normal` equals the bind normal and the visibility record can keep the same
// normal while the positions move. The weights are the same values the visibility fixture uploads.
void build_strata_sw_ab_mesh(std::vector<whale::renderer::MeshVertex>& vertices,
                             std::vector<whale::u32>& indices, bool skinned) {
    constexpr whale::u32 cells_x = 6u;
    constexpr whale::u32 cells_y = 4u;
    constexpr whale::f32 half_width = 1.55f;
    constexpr whale::f32 half_height = 0.95f;
    const whale::f32 cell_width = (2.0f * half_width) / static_cast<whale::f32>(cells_x);
    const whale::f32 cell_height = (2.0f * half_height) / static_cast<whale::f32>(cells_y);
    for (whale::u32 y = 0; y < cells_y; ++y) {
        for (whale::u32 x = 0; x < cells_x; ++x) {
            const whale::f32 x0 = -half_width + static_cast<whale::f32>(x) * cell_width;
            const whale::f32 y0 = half_height - static_cast<whale::f32>(y) * cell_height;
            const whale::f32 x1 = x0 + cell_width;
            const whale::f32 y1 = y0 - cell_height;
            const whale::f32 tilt_x = (static_cast<whale::f32>(x) + 0.5f) /
                                        static_cast<whale::f32>(cells_x) * 2.0f - 1.0f;
            const whale::f32 tilt_y = (static_cast<whale::f32>(y) + 0.5f) /
                                        static_cast<whale::f32>(cells_y) * 2.0f - 1.0f;
            const whale::Vec3 normal = whale::normalize(
                whale::Vec3{tilt_x * 0.35f, tilt_y * 0.35f, 1.0f});
            const whale::u32 base = static_cast<whale::u32>(vertices.size());
            const whale::Vec3 corners[4] = {{x0, y0, 0.0f},
                                          {x1, y0, 0.0f},
                                          {x0, y1, 0.0f},
                                          {x1, y1, 0.0f}};
            const whale::Vec2 uvs[4] = {
                {static_cast<whale::f32>(x) / cells_x, static_cast<whale::f32>(y) / cells_y},
                {static_cast<whale::f32>(x + 1u) / cells_x,
                 static_cast<whale::f32>(y) / cells_y},
                {static_cast<whale::f32>(x) / cells_x,
                 static_cast<whale::f32>(y + 1u) / cells_y},
                {static_cast<whale::f32>(x + 1u) / cells_x,
                 static_cast<whale::f32>(y + 1u) / cells_y}};
            for (whale::u32 corner = 0; corner < 4u; ++corner) {
                vertices.push_back(make_vertex(corners[corner], normal, uvs[corner],
                                               {1.0f, 0.0f, 0.0f, 1.0f}));
            }
            // Screen space grows down. This order is a front face for a top-left-origin quad.
            indices.insert(indices.end(),
                           {base, base + 1u, base + 2u, base + 2u, base + 1u, base + 3u});
        }
    }

    // A ground plane below the grid so the capture shows a lit surface, not only the sky. It is
    // part of the same CookedMesh and therefore part of both A/B paths. Its UVs are pinned to a
    // solid texel of the alpha mask so the cutout stays confined to the grid cells and the A/B
    // boundary does not wrap a large plane.
    {
        const whale::u32 base = static_cast<whale::u32>(vertices.size());
        const whale::Vec3 corners[4] = {{-1.8f, -1.0f, -2.0f},
                                      {1.8f, -1.0f, -2.0f},
                                      {-1.8f, -1.0f, 2.0f},
                                      {1.8f, -1.0f, 2.0f}};
        const whale::Vec2 uvs[4] = {{0.03f, 0.03f},
                                  {0.03f, 0.03f},
                                  {0.03f, 0.03f},
                                  {0.03f, 0.03f}};
        for (whale::u32 corner = 0; corner < 4u; ++corner) {
            vertices.push_back(make_vertex(corners[corner], {0.0f, 1.0f, 0.0f}, uvs[corner],
                                           {1.0f, 0.0f, 0.0f, 1.0f}));
        }
        indices.insert(indices.end(),
                       {base, base + 1u, base + 2u, base + 2u, base + 1u, base + 3u});
    }

    if (skinned) {
        for (whale::renderer::MeshVertex& vertex : vertices) {
            const whale::f32 t = std::clamp(vertex.position.x / 3.10f + 0.5f, 0.0f, 1.0f);
            vertex.joints = {0.0f, 1.0f, 0.0f, 0.0f};
            vertex.weights = {1.0f - t, t, 0.0f, 0.0f};
        }
    }
}

// Shared two-bone fixture palette and world-position offset. The mesh path receives the same
// matrices through Material::update_palette() and the same offset through its model translation;
// the visibility path receives them in the per-triangle skin record. Both are pure translations.
whale::Mat4 strata_sw_ab_bone0() {
    return whale::Mat4::translation({-0.18f, 0.10f, 0.18f});
}

whale::Mat4 strata_sw_ab_bone1() {
    return whale::Mat4::translation({0.18f, -0.10f, 0.18f});
}

whale::Vec3 strata_sw_ab_wpo() {
    return {0.10f, 0.02f, 0.15f};
}

std::vector<whale::Mat4> strata_sw_ab_mesh_palette() {
    std::vector<whale::Mat4> palette(whale::renderer::kMaxSkinBones, whale::Mat4::identity());
    palette[0] = strata_sw_ab_bone0();
    palette[1] = strata_sw_ab_bone1();
    return palette;
}

whale::renderer::strata::StrataSwSkinPalette strata_sw_ab_visibility_palette() {
    whale::renderer::strata::StrataSwSkinPalette palette =
        whale::renderer::strata::StrataSwSkinPalette::identity();
    palette.bone_count = 2u;
    palette.bones[0] = strata_sw_ab_bone0();
    palette.bones[1] = strata_sw_ab_bone1();
    return palette;
}

// Builds visibility triangles from the same bind-pose vertices the mesh path draws. This is the
// skinned/WPO A/B fixture's bridge; it deliberately does not use the quantized page decoder because
// that format carries no joint/weight stream. The material id is 0 for every triangle.
void build_strata_sw_skin_triangles(const std::vector<whale::renderer::MeshVertex>& vertices,
                                    const std::vector<whale::u32>& indices,
                                    std::vector<whale::renderer::strata::StrataSwTriangle>& out) {
    using whale::renderer::strata::kStrataSwNoSkinPalette;
    using whale::renderer::strata::kStrataSwTriangleSkinned;
    using whale::renderer::strata::kStrataSwTriangleWorldPositionOffset;
    for (whale::usize index = 0; index + 2u < indices.size(); index += 3u) {
        whale::renderer::strata::StrataSwTriangle triangle;
        bool valid = true;
        for (whale::u32 corner = 0; corner < 3u; ++corner) {
            const whale::u32 source_index = indices[index + corner];
            if (source_index >= vertices.size()) {
                valid = false;
                break;
            }
            const whale::renderer::MeshVertex& source = vertices[source_index];
            triangle.position[corner] = source.position;
            triangle.normal[corner] = source.normal;
            triangle.uv[corner] = source.uv;
            triangle.tangent[corner] = source.tangent;
            triangle.skin_joints[corner] = source.joints;
            triangle.skin_weights[corner] = source.weights;
        }
        if (!valid) {
            continue;
        }
        triangle.flags = kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset;
        triangle.skin_palette = 0u;
        triangle.prev_skin_palette = kStrataSwNoSkinPalette;
        triangle.wpo_offset = strata_sw_ab_wpo();
        triangle.wpo_prev_offset = strata_sw_ab_wpo();
        triangle.cluster_id = 0u;
        triangle.material_id = 0u;
        triangle.color = 0x00FFFFFFu;
        out.push_back(triangle);
    }
}

// Textured material set for the deterministic A/B fixture: one sRGB albedo, one tangent-space
// normal map, one ORM map (R = AO, G = roughness, B = metallic) and one alpha mask, matching
// gbuffer.frag's channel order. The alpha payload also fills the albedo texture's alpha channel,
// so the mesh GBuffer (which tests base-colour alpha) and the visibility raster (which samples the
// dedicated alpha slot) cut exactly the same texels. Both RGBA8 payloads feed the mesh material
// (GPU textures) and the visibility resolve (CPU mirror plus its own GPU upload), so both paths
// sample identical data.
} // namespace whale::pbr_sample
