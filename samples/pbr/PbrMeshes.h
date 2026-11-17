#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/SkinPalette.h"
#include "strata/StrataSwPass.h"

#include <vector>

namespace whale::pbr_sample {

whale::renderer::MeshVertex make_vertex(const whale::Vec3& position, const whale::Vec3& normal, const whale::Vec2& uv,
                                      const whale::Vec4& tangent);
void build_chart_quad(std::vector<whale::renderer::MeshVertex>& vertices,
                      std::vector<whale::u32>& indices, whale::f32 size);
void build_uv_sphere(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
                     whale::u32 segments, whale::u32 rings);
void build_plane(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
                 whale::f32 half_extent, whale::f32 tile_scale);
void build_box(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
               whale::f32 half_extent);
void build_strata_sw_ab_mesh(std::vector<whale::renderer::MeshVertex>& vertices,
                             std::vector<whale::u32>& indices, bool skinned = false);
whale::Mat4 strata_sw_ab_bone0();
whale::Mat4 strata_sw_ab_bone1();
whale::Vec3 strata_sw_ab_wpo();
std::vector<whale::Mat4> strata_sw_ab_mesh_palette();
whale::renderer::strata::StrataSwSkinPalette strata_sw_ab_visibility_palette();
void build_strata_sw_skin_triangles(const std::vector<whale::renderer::MeshVertex>& vertices,
                                    const std::vector<whale::u32>& indices,
                                    std::vector<whale::renderer::strata::StrataSwTriangle>& out);

} // namespace whale::pbr_sample
